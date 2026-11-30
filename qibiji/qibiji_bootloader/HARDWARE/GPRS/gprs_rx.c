/* GPRS 接收模块：USART2 环形缓冲取帧 → JSON/固件块解析 → 写 A2 / 状态块落盘
   gprs_rx_datas 每轮最多取一个完整帧（JSON 信封 + 可选固件块 + CRC），按 OTACode 分派；
   返回码 OTA_RX_* 交 main 状态机判定；进度条由本模块直接刷新 */

#include "main.h"         /* OTA_STATE_* / g_ota_state：握手窗口判定 */
#include "usart.h"        /* printf + Usart2_Rx* 环形缓冲 API */
#include "gprs.h"         /* OtaPara/CJsonPara/OTA_RX_* 返回码/工具函数声明 */
#include <stdio.h>
#include <string.h>
#include "crc16.h"        /* CRC16_CCITT_FALSE：固件块校验*/
#include "delay.h"        /* delay_ms：发包节奏 */
#include "stmflash.h"     /* Flash_Write：固件块写 A2 */
#include "flash_layout.h" /* ST32_A2_SADDR / ST32_A2_PAGE_NUM / ST32_PAGE_SIZE */
#include "reg.h"          /* OTA_Info / OTA_ADDR / OTA_OFF_* / OTA_A2_FLAG */
#include "24cxx.h"        /* AT24CXX_Write / AT24CXX_OK */
#include "ProgressBar.h"  /* ProgressBar_Setup / Update：下载进度 */
#include "Display.h"

OtaPara OtaParas;    /* putVersion 回包解析出的固件信息（升级全程依据） */
CJsonPara CParas;    /* 发送信封字段容器 */
u16 process = 0;     /* 进度条分母＝总包数，最大 400 包，必须 u16（u8 会截断，且 count=256 时会除零） */

/* ---- OTA 下载上下文（跨包保留，gprs_download_context_reset 统一清零） ---- */
static u32 s_dl_addr = ST32_A2_SADDR;        /* 下一包的 A2 写入字节地址 */
static u32 s_dl_lastaddr = ST32_A2_SADDR;    /* 当前包的 A2 写入字节地址 */
static u16 s_dl_last_offset = 0;             /* 最近一次 CRC 失败的包序号（失败计数按序号分段） */
static u8 s_dl_crc_retry_cnt = 0;            /* 同一包的 CRC 连续失败计数（上限 5） */
static u16 s_dl_expected_offset = 0;         /* 会话内期望收到的包序号 */
static u32 s_dl_written_bytes = 0;           /* 会话内已写入 A2 的字节数 */
static u8 s_dl_seq_retry_cnt = 0;            /* 序号不符（重复/乱序包）的连续重发次数 */

/* 掉线重连窗口（等 AT / 等网络上线）里到达的 putVersion 回执：先暂存，等状态机
   回到 HANDLE_REPLY 再解析。原实现把这类帧整帧丢弃，导致"请求已发、回包刚到就掉线"
   时平台回包白丢一次（现场表现为重连后一直 request timeout）。 */
#define GPRS_DEFER_BUF_LEN 512
static char s_defer_buf[GPRS_DEFER_BUF_LEN];
static u16 s_defer_len = 0;

/* 掉线窗口是否暂存了平台回包（main 在 ONLINE 态据此直接进 HANDLE_REPLY）；1=有 */
u8 gprs_rx_defer_pending(void)
{
    return (s_defer_len != 0) ? 1u : 0u;
}

/* 清零下载上下文 + 丢弃掉线窗口留下的旧回包（下载会话开始/收尾调用） */
void gprs_download_context_reset(void)
{
    s_dl_addr = ST32_A2_SADDR;
    s_dl_lastaddr = ST32_A2_SADDR;
    s_dl_last_offset = 0;
    s_dl_crc_retry_cnt = 0;
    s_dl_expected_offset = 0;
    s_dl_written_bytes = 0;
    s_dl_seq_retry_cnt = 0;
    s_defer_len = 0;                  /* 会话边界：旧回执不再有效 */
    gprs_rx_frame_reset();
}

/* 是否有一轮下载在途；以 expected_offset != 0 为标志（第 0 包请求发出即置起） */
u8 gprs_download_pending(void)
{
    return (s_dl_expected_offset != 0) ? 1 : 0;
}

/* ---- 取帧：从环形缓冲中只取一个完整帧，其余字节留给下一次调用 ----
   USART2 的 DMA 空闲帧不等于一条完整 OTA 报文。4G 模组可能把 JSON、512B
   固件块和 CRC 拆成多次空闲中断，也可能把连续报文一次送入。 */
#define GPRS_RX_FRAME_MAX       1024
#define GPRS_RX_PREFIX_SCAN     32
#define GPRS_RX_TAKE_NONE       0
#define GPRS_RX_TAKE_READY      1
#define GPRS_RX_TAKE_ERROR     -1

static char s_uart_rx2_frame[GPRS_RX_FRAME_MAX];   /* 帧组装缓冲 */
static char s_uart_rx2_json[GPRS_RX_FRAME_MAX];    /* JSON 抽取缓冲 */
static u32 s_rx_last_overflow_count = 0;           /* 上次见到的环形缓冲溢出累计 */
static u16 s_rx_last_wait_need = 0;                /* 上次打印的期望帧长（去重打印用） */
static u16 s_rx_last_wait_have = 0;                /* 上次打印的已有字节数（去重打印用） */
static u16 s_rx_frame_diag_count = 0;              /* 帧就绪诊断打印限流计数 */
static u16 s_rx_resync_count = 0;                  /* 噪声字节重对齐累计 */

/* 清空环形缓冲并复位等待状态（发新请求前调用，防旧字节拼进新帧） */
void gprs_rx_frame_reset(void)
{
    Usart2_RxClear();
    s_rx_last_wait_need = 0;
    s_rx_last_wait_have = 0;
}

/* 在帧头前缀里找 JSON 起点 '{'；返回起始下标，未找到返回 (u16)-1（只扫前 32 字节） */
static u16 gprs_rx_find_json_start(const char *buf, u16 len)
{
    u16 i;
    u16 limit = (len < GPRS_RX_PREFIX_SCAN) ? len : GPRS_RX_PREFIX_SCAN;

    if (buf == NULL)
        return (u16)-1;
    for (i = 0; i < limit; i++)
    {
        if (buf[i] == '{')
            return i;
    }
    return (u16)-1;
}

/* 解析 JSON 信封推算完整帧期望长度（JSON + 可选固件块 + 2 字节 CRC）；
   0=成功（出参填写），-1=JSON 非法；非法 size 只等 JSON 本身，交 download_reply 报错 */
static int gprs_rx_expected_len(
    const char *buf,
    u16 available,
    u16 json_offset,
    u16 json_len,
    u16 *expected_len,
    u16 *frame_offset,
    u8 *is_firmware)
{
    cJSON *root;
    cJSON *body;
    cJSON *ota_code;
    cJSON *paras;
    cJSON *size_item;
    cJSON *offset_item;
    u16 expected;

    *expected_len = 0;
    *frame_offset = 0;
    *is_firmware = 0;

    if (json_len == 0 || json_len >= sizeof(s_uart_rx2_json))
        return -1;
    if ((u32)json_offset + json_len > available)
        return -1;

    memcpy(s_uart_rx2_json, buf + json_offset, json_len);
    s_uart_rx2_json[json_len] = '\0';
    root = cJSON_Parse(s_uart_rx2_json);
    if (root == NULL)
        return -1;

    expected = (u16)(json_offset + json_len);
    body = cJSON_GetObjectItem(root, "body");
    ota_code = (body != NULL) ? cJSON_GetObjectItem(body, "OTACode") : NULL;
    if (ota_code != NULL && cJSON_IsString(ota_code) && ota_code->valuestring != NULL &&
        strcmp(ota_code->valuestring, "getFirmware") == 0)
    {
        *is_firmware = 1;
        paras = cJSON_GetObjectItem(body, "paras");
        size_item = (paras != NULL) ? cJSON_GetObjectItem(paras, "size") : NULL;
        offset_item = (paras != NULL) ? cJSON_GetObjectItem(paras, "offset") : NULL;
        if (offset_item != NULL && cJSON_IsNumber(offset_item))
            *frame_offset = (u16)cJSON_GetNumberValue(offset_item);

        /* 正常固件块长度固定为 1..512。非法长度只等 JSON 本身，随后交给
           cjson_download_reply 返回明确错误，避免为了不存在的负载无限等待。 */
        if (size_item != NULL && cJSON_IsNumber(size_item))
        {
            double size_value = cJSON_GetNumberValue(size_item);
            if (size_value > 0.0 && size_value <= BYTESIZE)
                expected = (u16)(expected + (u16)size_value + 2);
        }
    }

    cJSON_Delete(root);
    if (expected > GPRS_RX_FRAME_MAX)
        return -1;
    *expected_len = expected;
    return 0;
}

/* 从环形缓冲取一个完整帧（溢出重对齐 → 找 JSON → 推算帧长 → 等齐/取出）；返回 TAKE_* */
static int gprs_rx_take_frame(
    u16 *frame_len,
    u16 *json_offset_out,
    u16 *expected_out,
    u16 *offset_out,
    u8 *is_firmware)
{
    u16 available;
    u16 peek_len;
    u16 json_offset;
    u16 json_len;
    u16 expected;
    u16 frame_offset;
    char *json_end;
    u32 overflow_count;

    *frame_len = 0;
    *json_offset_out = 0;
    *expected_out = 0;
    *offset_out = 0;
    *is_firmware = 0;

    /* 环形缓冲溢出说明字节已丢：清缓冲重新对齐（丢弃比错位安全） */
    overflow_count = Usart2_RxOverflowCount();
    if (overflow_count != s_rx_last_overflow_count)
    {
        s_rx_last_overflow_count = overflow_count;
        Usart2_RxClear();
        s_rx_last_wait_need = 0;
        s_rx_last_wait_have = 0;
        printf("rx ring overflow: total=%u, resync\r\n", (unsigned)overflow_count);
        return GPRS_RX_TAKE_NONE;
    }

    available = Usart2_RxAvailable();
    if (available == 0)
        return GPRS_RX_TAKE_NONE;

    peek_len = (available > sizeof(s_uart_rx2_frame)) ?
        sizeof(s_uart_rx2_frame) : available;
    peek_len = Usart2_RxCopy(s_uart_rx2_frame, peek_len);   /* 拷出观察，不消费 */
    s_uart_rx2_frame[peek_len] = '\0';

    json_offset = gprs_rx_find_json_start(s_uart_rx2_frame, peek_len);
    if (json_offset == (u16)-1)
    {
        /* 只收到模组前缀时继续等待；明显是 URC/AT 噪声时逐字节重新对齐 */
        if (peek_len > 8)
        {
            Usart2_RxConsume(1);
            s_rx_resync_count++;
            if (s_rx_resync_count == 1 || (s_rx_resync_count % 64) == 0)
                printf("rx resync: dropped=%u, available=%u\r\n",
                    s_rx_resync_count, available);
        }
        return GPRS_RX_TAKE_NONE;
    }

    json_end = find_json_end_by_bracket_matching(
        s_uart_rx2_frame + json_offset,
        (u16)(peek_len - json_offset));
    if (json_end == NULL)
        return GPRS_RX_TAKE_NONE;        /* JSON 未闭合：还在传输中，继续等 */

    json_len = (u16)(json_end - (s_uart_rx2_frame + json_offset) + 1);
    if (gprs_rx_expected_len(
        s_uart_rx2_frame,
        peek_len,
        json_offset,
        json_len,
        &expected,
        &frame_offset,
        is_firmware) != 0)
    {
        Usart2_RxConsume((u16)(json_offset + json_len));   /* JSON 非法：丢弃 JSON 段 */
        printf("rx frame invalid: prefix=%u, json=%u, available=%u\r\n",
            json_offset, json_len, available);
        return GPRS_RX_TAKE_ERROR;
    }

    if (peek_len < expected)
    {
        /* 帧未到齐：打印去重（同长度同存量不重复刷屏），继续等 */
        if (expected != s_rx_last_wait_need || available != s_rx_last_wait_have)
        {
            s_rx_last_wait_need = expected;
            s_rx_last_wait_have = available;
            printf("rx frame wait: prefix=%u, need=%u, have=%u, offset=%u\r\n",
                json_offset, expected, available, frame_offset);
        }
        return GPRS_RX_TAKE_NONE;
    }

    s_uart_rx2_frame[expected] = '\0';
    Usart2_RxConsume(expected);          /* 帧到齐：整帧消费 */
    s_rx_last_wait_need = 0;
    s_rx_last_wait_have = 0;

    if (s_rx_frame_diag_count < 10 || *is_firmware == 0 || frame_offset == 5)
    {
        printf("rx frame ready: prefix=%u, expected=%u, available=%u, offset=%u\r\n",
            json_offset, expected, available, frame_offset);
    }
    s_rx_frame_diag_count++;

    *frame_len = expected;
    *json_offset_out = json_offset;
    *expected_out = expected;
    *offset_out = frame_offset;
    return GPRS_RX_TAKE_READY;
}

/* 握手窗口识别 AT 应答（只搜 "OK"，命中即消费到 OK 末尾）；1=识别到 */
static u8 gprs_rx_consume_at_ok(void)
{
    u16 available = Usart2_RxAvailable();
    u16 len;
    char *ok;

    if (available == 0)
        return 0;
    len = (available > 256) ? 256 : available;
    len = Usart2_RxCopy(s_uart_rx2_frame, len);
    s_uart_rx2_frame[len] = '\0';
    ok = strstr(s_uart_rx2_frame, "OK");
    if (ok == NULL)
        return 0;

    Usart2_RxConsume((u16)((ok - s_uart_rx2_frame) + 2));
    return 1;
}

/* 接收主入口：每轮最多处理一个完整帧，返回 OTA_RX_* 交 main 判定；
   putVersion → cjson_upgrade，getFirmware → cjson_download_reply；
   握手窗口只识别 AT OK 与暂存 putVersion 回包，不解析 */
int gprs_rx_datas(void)
{
    char *pos;
    u16 u2rxcnt = 0;
    u16 json_offset = 0;
    u16 expected = 0;
    u16 frame_offset = 0;
    u8 is_firmware = 0;
    cJSON *root;
    u16 cjson_len = 0;
    u16 message_len = 0;
    int txsta;
    int take_result;
    int rx_ret = OTA_RX_RET_PARSE_FAILED;
    cJSON *body_item;
    cJSON *ota_code;
    u8 from_defer = 0;
    u16 i;

    /* 掉线重连窗口暂存的 putVersion 回包优先处理（已回到在途态且无下载会话时） */
    if (s_defer_len != 0 && (gprs_download_pending() == 0)
        && g_ota_state != OTA_STATE_WAIT_NET && g_ota_state != OTA_STATE_AT_OK)
    {
        u2rxcnt = s_defer_len;
        s_defer_len = 0;
        from_defer = 1;
        memcpy(s_uart_rx2_frame, s_defer_buf, u2rxcnt);
        json_offset = gprs_rx_find_json_start(s_uart_rx2_frame, u2rxcnt);
        printf("parse stashed downlink frame (%u bytes)\r\n", u2rxcnt);
    }
    else
    {
        /* 握手窗口：识别 AT OK；WAIT_NET 命中回报 AT_OK，AT_OK 态命中只清字节 */
        if (g_ota_state == OTA_STATE_WAIT_NET || g_ota_state == OTA_STATE_AT_OK)
        {
            if (gprs_rx_consume_at_ok())
            {
                if (g_ota_state == OTA_STATE_WAIT_NET)
                {
                    g_ota_state = OTA_STATE_AT_OK;
                    printf("Received AT OK\r\n");
                    return OTA_RX_RET_AT_OK;
                }
                return OTA_RX_RET_NO_DATA;
            }
        }

        take_result = gprs_rx_take_frame(
            &u2rxcnt, &json_offset, &expected, &frame_offset, &is_firmware);
        if (take_result == GPRS_RX_TAKE_NONE)
            return OTA_RX_RET_NO_DATA;
        if (take_result == GPRS_RX_TAKE_ERROR)
            return OTA_RX_RET_PARSE_FAILED;
    }

    if (json_offset == (u16)-1 || json_offset >= u2rxcnt)
        return OTA_RX_RET_PARSE_FAILED;

    /* 握手期间仅暂存 putVersion 回包；完整下载帧在下载会话中正常处理 */
    if (g_ota_state == OTA_STATE_WAIT_NET || g_ota_state == OTA_STATE_AT_OK)
    {
        char head[17];
        u16 n = (u2rxcnt > 16) ? 16 : u2rxcnt;

        for (i = 0; i < n; i++)
            head[i] = s_uart_rx2_frame[i];
        head[n] = '\0';
        printf("rx handshake-window frame (%u bytes): %s\r\n", u2rxcnt, head);

        if (!from_defer && str_contains(s_uart_rx2_frame, "putVersion"))
        {
            if (s_defer_len == 0 && u2rxcnt <= sizeof(s_defer_buf))
            {
                memcpy(s_defer_buf, s_uart_rx2_frame, u2rxcnt);
                s_defer_len = u2rxcnt;
                printf("stash putVersion reply (%u bytes), parse after reconnect\r\n", u2rxcnt);
            }
            else
            {
                printf("stash busy, drop this putVersion reply\r\n");
            }
        }
        return OTA_RX_RET_NO_DATA;
    }

    pos = find_json_end_by_bracket_matching(
        s_uart_rx2_frame + json_offset,
        (u16)(u2rxcnt - json_offset));
    if (pos == NULL)
    {
        printf("s->c back JSON validation failed: offset=%u, bytes=%u\r\n",
            json_offset, u2rxcnt);
        return OTA_RX_RET_PARSE_FAILED;
    }

    cjson_len = (u16)(pos - (s_uart_rx2_frame + json_offset) + 1);
    if (cjson_len >= sizeof(s_uart_rx2_json))
    {
        printf("json payload too long: %u\r\n", cjson_len);
        return OTA_RX_RET_PARSE_FAILED;
    }
    memcpy(s_uart_rx2_json, s_uart_rx2_frame + json_offset, cjson_len);
    s_uart_rx2_json[cjson_len] = '\0';
    root = cJSON_Parse(s_uart_rx2_json);
    if (root == NULL)
    {
        printf("cJSON_Parse failed: prefix=%u, json=%u\r\n", json_offset, cjson_len);
        return OTA_RX_RET_PARSE_FAILED;
    }

    printf("rx json: %s\r\n", s_uart_rx2_json);
    body_item = cJSON_GetObjectItem(root, "body");
    ota_code = (body_item != NULL) ? cJSON_GetObjectItem(body_item, "OTACode") : NULL;
    if (ota_code != NULL && cJSON_IsString(ota_code) && ota_code->valuestring != NULL &&
        strcmp(ota_code->valuestring, "putVersion") == 0)
    {
        txsta = cjson_upgrade(root);
        if (txsta == 1)
        {
            ProgressBar_Setup();    /* 进度条装配（main 收到 START_UPDATE 后还会调一次，幂等） */
            printf("version: Firmware upgrade started, requesting first data block\r\n");
            rx_ret = OTA_RX_RET_START_UPDATE;
        }
        else if (txsta == 0)
        {
            printf("version: Version is same or upgrade not needed\r\n");
            rx_ret = OTA_RX_RET_NO_UPDATE;
        }
        else
        {
            rx_ret = txsta;         /* 负值错误码透传（-30：信封字段非法） */
        }
    }
    else if (ota_code != NULL && cJSON_IsString(ota_code) && ota_code->valuestring != NULL &&
        strcmp(ota_code->valuestring, "getFirmware") == 0)
    {
        message_len = (u16)(u2rxcnt - (u16)((pos + 1) - s_uart_rx2_frame));  /* JSON 之后 = 块 + CRC */
        txsta = cjson_download_reply(root, pos + 1, message_len);
        if (txsta == 1)
        {
            printf("download: Firmware download completed, ready to restart\r\n");
            rx_ret = OTA_RX_RET_DOWNLOAD_DONE;
        }
        else if (txsta == 0)
        {
            printf("download: Data block written successfully, continue downloading next block\r\n");
            rx_ret = OTA_RX_RET_DOWNLOAD_CONTINUE;
        }
        else
        {
            rx_ret = txsta;
        }
    }

    (void)expected;
    (void)frame_offset;
    (void)is_firmware;
    cJSON_Delete(root);
    return rx_ret;
}

/* ---- 服务器 -> 客户端 ----
   固件升级中只有客户端主动请求、服务器才回数据这一种模式，
   不存在服务器主动推送的情况。 */

/* putVersion 回包处理：平台允许 ∧ 版本闸不命中 → 换算包数 → 请求第 0 包；
   1=开始升级，0=无需升级，负值=信封非法（-30）；设备级 UPDATE_flag 已由 main 判过 */
int cjson_upgrade(cJSON * root)
{
    cJSON *para, *size, *ver, *upgrade, *body;
    size_t ver_len;
    u8 upgrade_flag = 0;   /* 条件1：平台标志（putVersion 回包 upgrade） */
    u8 version_same = 0;   /* 条件2：版本闸（本机 OTA_ver 是否已等于回包 version） */

    body = cJSON_GetObjectItem(root, "body");
    para = (body != NULL) ? cJSON_GetObjectItem(body, "paras") : NULL;
    size = (para != NULL) ? cJSON_GetObjectItem(para, "size") : NULL;
    ver = (para != NULL) ? cJSON_GetObjectItem(para, "version") : NULL;
    upgrade = (para != NULL) ? cJSON_GetObjectItem(para, "upgrade") : NULL;

    if (body == NULL || para == NULL || size == NULL || ver == NULL || upgrade == NULL
        || !cJSON_IsString(ver) || ver->valuestring == NULL
        || !cJSON_IsNumber(size) || !cJSON_IsNumber(upgrade))
    {
        printf("cjson_upgrade: body/paras/size/version/upgrade invalid\r\n");
        return -30;    /* 信封字段缺失/类型不对（main 计入 rx 错误） */
    }

    upgrade_flag = (cJSON_GetNumberValue(upgrade) != 0) ? 1 : 0;
    version_same = (strcmp((char *)OTA_Info.OTA_ver, ver->valuestring) == 0) ? 1 : 0;

    printf("cjson_upgrade: [1/3] platform upgrade = %d %s\r\n",
           (int)upgrade_flag,
           upgrade_flag ? "(allowed)" : "(not allowed: UpdateHardware=0 or fw not bound/loaded)");
    printf("cjson_upgrade: [2/3] ver->valuestring = %s (target version)\r\n", ver->valuestring);
    printf("cjson_upgrade: [3/3] OTA_Info.OTA_ver = %s (running version, %s target)\r\n",
           (char *)OTA_Info.OTA_ver, version_same ? "same as" : "differs from");
    printf("cjson_upgrade: size=%d\r\n", (int)cJSON_GetNumberValue(size));

    if (upgrade_flag && !version_same)
    {
        OtaParas.size = cJSON_GetNumberValue(size);
        memset(OtaParas.ver, 0, 32);
        ver_len = strlen(ver->valuestring);
        strncpy(OtaParas.ver, ver->valuestring, (ver_len < 31) ? ver_len : 31);
        OtaParas.ver[31] = '\0';

        /* 固件大小合法性：非 0，且不超过 A2 区容量（100 页 × 2KB = 200KB） */
        if (OtaParas.size == 0 || OtaParas.size > (u32)(ST32_A2_PAGE_NUM * ST32_PAGE_SIZE))
        {
            printf("invalid firmware size: %u, abort upgrade\r\n", OtaParas.size);
            return 0;   /* 视为无需升级 → main 跳回 A1（旧程序） */
        }

        /* offset = 包序号，count = 总包数：按 512 字节/包换算 */
        if ((OtaParas.size % BYTESIZE) != 0)
        {
            OtaParas.count = (u16)(OtaParas.size / BYTESIZE + 1);
            OtaParas.remaining = (u16)(OtaParas.size % BYTESIZE);
        }
        else
        {
            OtaParas.count = (u16)(OtaParas.size / BYTESIZE);
            OtaParas.remaining = BYTESIZE;
        }
        printf("upgrade is start -- size = %u bytes, count = %u packets, last = %u bytes\r\n",
               OtaParas.size, OtaParas.count, OtaParas.remaining);

        /* 新一轮下载会话：复位写指针与进度
           （掉线重连不会走到这里：ONLINE 态会先重发在途请求，见 main） */
        gprs_download_context_reset();

        process = OtaParas.count;
        ProgressBar_Update(0);   /* 0% 基准（随后 main 的 Setup 会重画底框，幂等） */
        delay_ms(100);

        printf("cjson_upgrade: DECISION = START_UPDATE (upgrade=1 and version differs)\r\n");
        cjson_pub_getbin(0);     /* 请求第 0 包 */
        return 1;
    }
    printf("cjson_upgrade: DECISION = NO_UPDATE (%s)\r\n",
           upgrade_flag ? "version already up to date" : "platform upgrade=0, upgrade not allowed");
    return 0;
}

/* getFirmware 固件块处理：四道闸门 → CRC 校验 → 写 A2 → 请求下一包 / 收尾落盘；
   1=全部收完且收尾通过，0=本包写入成功，负值=各闸门错误码（main 计数超限放弃） */
int cjson_download_reply(cJSON * root, char *message, u16 message_len)
{
    cJSON *para, *bOffset, *bsize, *body;
    u16 Offset = 0, Size = 0;
    u16 crc = 0;
    size_t ota_ver_len;
    u16 orig_size;

    body = cJSON_GetObjectItem(root, "body");
    para = (body != NULL) ? cJSON_GetObjectItem(body, "paras") : NULL;
    bsize = (para != NULL) ? cJSON_GetObjectItem(para, "size") : NULL;
    bOffset = (para != NULL) ? cJSON_GetObjectItem(para, "offset") : NULL;

    Offset = cJSON_GetNumberValue(bOffset);
    Size = cJSON_GetNumberValue(bsize);

    /* 闸门一（序号）：只接受本会话期望的那一包；重复包/乱序包一律丢弃，
       然后"重新申请同一个请求"（不是从 0 重来） */
    if (Offset != s_dl_expected_offset)
    {
        printf("packet offset mismatch: got %u, expect %u\r\n", Offset, s_dl_expected_offset);
        if (s_dl_seq_retry_cnt < 5)
        {
            s_dl_seq_retry_cnt++;
            cjson_pub_getbin(s_dl_expected_offset);
            return OTA_RX_RET_DOWNLOAD_CONTINUE;   /* 主流程按"仍在下载"处理，不报错 */
        }
        printf("packet offset mismatch too many times\r\n");
        return OTA_RX_ERR_SEQ_RETRY_EXCEEDED;      /* 交由 main 计数并最终放弃 */
    }
    s_dl_seq_retry_cnt = 0;

    /* 闸门二（包长）：单包不得为 0，且不得超过 512 字节 */
    if (Size == 0 || Size > BYTESIZE)
    {
        printf("invalid packet size: %u\r\n", Size);
        return OTA_RX_ERR_PACKET_SIZE;
    }

    /* 闸门三（累计）：已写字节 + 本包不得越过协议声明的固件大小 */
    if ((s_dl_written_bytes + Size) > OtaParas.size)
    {
        printf("download overflow: %u + %u > %u\r\n", s_dl_written_bytes, Size, OtaParas.size);
        return OTA_RX_ERR_LENGTH_OVERFLOW;
    }

    /* 闸门四（帧长）：JSON 之后必须真有 Size 字节块 + 2 字节 CRC */
    if ((u32)Size + 2 > message_len)
    {
        printf("download packet too short: need %u, have %u\r\n", (u16)(Size + 2), message_len);
        return OTA_RX_ERR_PACKET_SHORT;
    }

    printf("Offset = %d,size = %d\r\n", Offset, Size);

    /* CRC 校验（CCITT_FALSE）：低字节在前；失败则重申请本包（同一包连续失败限 5 次） */
    crc = CRC16_CCITT_FALSE((u8 *)&message[0], Size);
    if (((crc >> 8) & 0xff) != message[Size + 1] || (crc & 0xff) != message[Size])
    {
        if (s_dl_last_offset != Offset)     /* 换了包序号：失败计数重新分段 */
        {
            s_dl_crc_retry_cnt = 0;
            s_dl_last_offset = Offset;
        }
        else
        {
            s_dl_crc_retry_cnt++;
        }
        if (s_dl_crc_retry_cnt < 5)
            cjson_pub_getbin(Offset);
        else
            s_dl_crc_retry_cnt = 5;
        printf("download data error %d\n", s_dl_crc_retry_cnt);
        return OTA_RX_ERR_CRC_RETRY_EXCEEDED;
    }

    orig_size = Size;                /* 保存原始字节数（累计与打印用） */
    if ((Size % 2) != 0)             /* 字节数 → 半字数（奇数补足 1 个半字） */
        Size = Size / 2 + 1;
    else
        Size = Size / 2;

    /* 写 flash A2 区。Flash_Write 内部自带按页擦除；写地址按包推进必然跨页，
       硬依赖《STMFLASH与分区布局重构.md》§8 的跨页写单位修正——
       未落盘修正版（WriteAddr += secremain * 2）时此处会把镜像整段写错位。 */
    printf("write A2 zone-- %d --\r\n", Offset);
    s_dl_addr += Size * 2;           /* Size 此时是半字数：×2 = 本包字节数，推进到下一包起点 */
    Flash_Write(s_dl_lastaddr, (u16 *)&message[0], Size);
    s_dl_lastaddr = s_dl_addr;
    s_dl_written_bytes += orig_size; /* 累计已写入字节数 */
    s_dl_expected_offset++;          /* 推进会话进度：下一包必须是这个序号 */

    if (Offset < (OtaParas.count - 1))       /* 非末包：请求下一包 + 刷进度条 */
    {
        cjson_pub_getbin(Offset + 1);
        ProgressBar_Update(Offset * 100 / process);
        delay_ms(200);
        printf("request next data --\r\n");
    }
    else if (Offset == (OtaParas.count - 1)) /* 末包：收尾 */
    {
        /* 收尾一致性校验：累计写入必须等于协议声明的固件大小，
           否则不落盘 OTA_flag，交由 main 计数并放弃（引导旧程序） */
        if (s_dl_written_bytes != OtaParas.size)
        {
            printf("download size mismatch: written %u, expect %u\r\n",
                   s_dl_written_bytes, OtaParas.size);
            return OTA_RX_ERR_LENGTH_OVERFLOW;
        }

        /* 状态块落盘顺序：先写 OTA_size、再写 OTA_ver，最后才写 OTA_flag。
           24C02 是逐字节 I2C 写，中途掉电只会停在"flag 仍是 A1"的安全状态；
           若先写 flag，就可能留下 flag=A2 而 size=0 的坏状态，引导侧会搬运垃圾
           （护栏2 会拦，但风险不该留给引导侧）。 */
        gprs_download_context_reset();

        memset(&OTA_Info.OTA_ver, 0, 32);
        ota_ver_len = strlen(OtaParas.ver);
        strncpy((char *)OTA_Info.OTA_ver, OtaParas.ver, (ota_ver_len < 31) ? ota_ver_len : 31);
        OTA_Info.OTA_ver[31] = '\0';
        OTA_Info.OTA_size = OtaParas.size;
        printf("OTA_size = %d \r\n ", OTA_Info.OTA_size);

        if (AT24CXX_Write(OTA_ADDR + OTA_OFF_SIZE, (uint8_t *)&OTA_Info.OTA_size, 4) != AT24CXX_OK)
        {
            printf("write ota size to eeprom error --\r\n");
            return OTA_RX_ERR_EEPROM_WRITE;
        }
        if (AT24CXX_Write(OTA_ADDR + OTA_OFF_VER, (uint8_t *)&OTA_Info.OTA_ver[0], 32) != AT24CXX_OK)
        {
            printf("write ota ver to eeprom error --\r\n");
            return OTA_RX_ERR_EEPROM_WRITE;
        }

        OTA_Info.OTA_flag = OTA_A2_FLAG;     /* 最后写标志：此刻起 A2 才算"待安装" */
        if (AT24CXX_Write(OTA_ADDR + OTA_OFF_FLAG, (uint8_t *)&OTA_Info.OTA_flag, 4) != AT24CXX_OK)
        {
            printf("write ota flag to eeprom error --\r\n");
            return OTA_RX_ERR_EEPROM_WRITE;
        }

        cjson_pub_putError();                /* 上报升级结果（otacode=otaError, code=success） */
        printf("update is ok --\r\n");
        ProgressBar_Update(100);
        delay_ms(200);
        return 1;                            /* main 收到 DOWNLOAD_DONE 后复位进安装分支 */
    }

    return 0;
}

/* ---- 客户端 -> 服务器 ---- */

/* 上报已安装版本（putVersion）；仅 flag=A1 时 OTA_ver 才是运行版本，
   待安装期间（flag=A2）它是目标版本，不能当运行版本上报 */
void cjson_pub_version(void)
{
    snprintf(CParas.ver, bver, "%s", "v1.0");
    snprintf(CParas.productKey, bproductKey, "%s", g_mqtt_productKey);  /* 与 A1 同源（24C02） */
    snprintf(CParas.deviceKey, bdeviceKey, "%s", g_mqtt_deviceKey);
    snprintf(CParas.type, btype, "%s", "OTA");
    snprintf(CParas.OTACode, bOTACode, "%s", "putVersion");
    /* id / ts 由 gprs_send_datas() 每次发送时重新生成（含超时重发） */
    if (OTA_Info.OTA_flag == OTA_A1_FLAG && OTA_Info.OTA_ver[0] != '\0')
        snprintf(CParas.version, bversion, "%s", (char *)OTA_Info.OTA_ver);
    else
        snprintf(CParas.version, bversion, "%s", "v0.0.0");
    gprs_send_datas(SVERSION, CParas);
}

/* 请求固件块（getFirmware），offset 为包序号 */
void cjson_pub_getbin(u16 offset)
{
    CParas.offset = offset;
    snprintf(CParas.ver, bver, "%s", "v1.0");
    snprintf(CParas.productKey, bproductKey, "%s", g_mqtt_productKey);
    snprintf(CParas.deviceKey, bdeviceKey, "%s", g_mqtt_deviceKey);
    snprintf(CParas.type, btype, "%s", "OTA");
    snprintf(CParas.OTACode, bOTACode, "%s", "getFirmware");
    /* id / ts 由 gprs_send_datas() 每次发送时重新生成 */
    gprs_send_datas(UPGRADE, CParas);
}

/* OTA 结果回报（otaError，code=success）；名沿 boot 原名 putError，末包收尾时调用 */
void cjson_pub_putError(void)
{
    snprintf(CParas.ver, bver, "%s", "v1.0");
    snprintf(CParas.productKey, bproductKey, "%s", g_mqtt_productKey);
    snprintf(CParas.deviceKey, bdeviceKey, "%s", g_mqtt_deviceKey);
    snprintf(CParas.type, btype, "%s", "OTA");
    snprintf(CParas.OTACode, bOTACode, "%s", "otaError");
    /* id / ts 由 gprs_send_datas() 每次发送时重新生成 */
    snprintf(CParas.code, bcode, "%s", "success");
    snprintf(CParas.message, bmessage, "%s", "OTA IS OK");
    gprs_send_datas(PUTERROR, CParas);
}

/* ---- 工具函数 ---- */

/* 括号匹配法找完整 JSON 结束位置（'{'/'}' 深度归零即结束）；返回指向 '}' 的指针，
   未闭合/参数无效返回 NULL；不处理字符串内的括号字面量——本协议字符串值不含花括号，适用 */
char *find_json_end_by_bracket_matching(char *start, u16 max_len)
{
    int depth = 0;
    char *p = start;
    char *end = start + max_len;

    if (start == NULL || *p != '{')
        return NULL;

    depth = 1;
    p++;
    while (p < end && *p != '\0')
    {
        if (*p == '{')
            depth++;
        else if (*p == '}')
        {
            depth--;
            if (depth == 0)
                return p;
        }
        p++;
    }
    return NULL;
}

/* 子串检查（strstr 包装，NULL 安全）；1=包含 */
u8 str_contains(const char *str, const char *substr)
{
    if (str == NULL || substr == NULL)
        return 0;
    return (strstr(str, substr) != NULL) ? 1 : 0;
}
