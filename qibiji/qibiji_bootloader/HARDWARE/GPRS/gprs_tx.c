/* GPRS 发送模块：信封组装 + USART2 发出 + 在途请求缓存
   cjson_pub_* 填信封业务字段；gprs_send_datas 刷新 id/ts、缓存最近一次可重发请求并发送；
   掉线/超时后的重发由 gprs_resend_last_request 消费缓存完成 */

#include "usart.h"      /* Usart2_Send：4G 口发送；printf：调试输出 */
#include "gprs.h"       /* CJsonPara / 消息类型宏 / gprs_next_msg_id / gprs_rx_frame_reset */
#include <stdio.h>      /* sprintf / snprintf / snprintf 的 %llu */

/* ---- 消息标识：id 与 ts 每次发送（含超时重发）都重新生成 ----
   协议要求 id 在单设备时间窗内不重复、平台回包原样带回该 id（升级记录里的 MsgId 也取它）；
   A1 应用特意用"新的时间戳 id"重发，就是为了不让平台把重发当成同一条请求。。 */
#define GPRS_UNIX_BASE_2000  946684800UL   /* 2000-01-01 00:00:00 UTC */
#define GPRS_TZ_OFFSET_SEC   28800UL       /* DS1302 存东八区本地时，换算 UTC 用 */

/* ---- 在途请求缓存：版本请求 / 下载请求可重发 ---- */
static u8 g_last_sta = 0;        /* 缓存的消息类型（SVERSION / UPGRADE） */
static CJsonPara g_last_para;    /* 缓存的完整信封字段 */
static u8 g_last_valid = 0;      /* 1 = 缓存有效（resend 的前提） */

/* DS1302 日历（ds1302_dataread 已转十进制）→ Unix 秒；字段越界（RTC 未对时/损坏）返回 0；
   换算规则：2000..2099 年能被 4 整除即闰年（该区间不涉及 100/400 年规则） */
static u32 Gprs_UnixSecNow(void)
{
    static const u8 dim[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    char t[7];
    u32 days = 0, local_sec;
    u8 year, month, day, hour, min, sec, leap;
    int y, m;

    ds1302_dataread(t);
    year  = (u8)t[6];
    month = (u8)t[4];
    day   = (u8)t[3];
    hour  = (u8)t[2];
    min   = (u8)t[1];
    sec   = (u8)t[0];

    if (month < 1u || month > 12u) return 0;
    if (day < 1u || day > 31u) return 0;
    if (hour > 23u || min > 59u || sec > 59u) return 0;

    for (y = 0; y < (int)year; y++)                       /* 累加整年天数 */
        days += (u32)(((y & 3) == 0) ? 366 : 365);
    leap = ((year & 3u) == 0u) ? 1u : 0u;
    for (m = 1; m < (int)month; m++)                      /* 累加整月天数 */
    {
        days += dim[m - 1];
        if (m == 2) days += leap;
    }
    days += (u32)(day - 1u);

    local_sec = days * 86400UL + (u32)hour * 3600UL + (u32)min * 60UL + (u32)sec;
    if (local_sec < GPRS_TZ_OFFSET_SEC) return 0;         /* 本地时不够减：日历可疑 */
    return local_sec - GPRS_TZ_OFFSET_SEC + GPRS_UNIX_BASE_2000;
}

/* 13 位 Unix 毫秒时间戳（信封 ts 用）；RTC 未对时/不可用时退化到 2000 基准值，保证报文可发 */
int64_t gprs_unix_ms_now(void)
{
    u32 s = Gprs_UnixSecNow();

    if (s < GPRS_UNIX_BASE_2000)
        s = GPRS_UNIX_BASE_2000;
    return (int64_t)s * 1000LL;
}

/* 生成本次发送的消息 id（信封 id 用）：同一秒内连续发送时单调 +1，保证递增不重复 */
void gprs_next_msg_id(char *buf, u16 buflen)
{
    static int64_t s_last_ms = 0;
    int64_t ms = gprs_unix_ms_now();

    if (ms <= s_last_ms)
        ms = s_last_ms + 1;
    s_last_ms = ms;
    snprintf(buf, buflen, "%llu", (unsigned long long)ms);
}

/* 发一条 AT 握手命令测模块串口通道；OK 由 gprs_rx_datas 在握手态识别（见 gprs_rx.c） */
void At_init(void)
{
    printf("Sending AT command\r\n");
    Usart2_Send("usr.cn#AT\r\n", 11);
}

/* 组 JSON 信封发 4G 口：①SVERSION/UPGRADE/PUTERROR 每次刷新 id/ts（重发≠同一条请求）；
   ②发新请求/重发前 frame_reset 丢弃卡住的半帧；③版本/下载请求缓存到 g_last_* 供重发 */
void gprs_send_datas(u8 sta, CJsonPara para)
{
    u16 length = 0;
    static char json_str[512] = {'\0'};   /* 组包缓冲 512B：静态化，不放栈上 */

    /* 每次发送（含超时重发）都刷新 id / ts */
    if (sta == SVERSION || sta == UPGRADE || sta == PUTERROR)
    {
        gprs_next_msg_id(para.id, bid);
        para.ts = gprs_unix_ms_now();
    }

    /* 新请求/超时重发前丢弃可能卡住的半帧，避免旧数据被拼进下一帧 */
    if (sta == SVERSION || sta == UPGRADE)
        gprs_rx_frame_reset();

    /* 缓存最近一次可重发请求（版本请求/下载请求） */
    if (sta == SVERSION || sta == UPGRADE)
    {
        g_last_sta = sta;
        g_last_para = para;
        g_last_valid = 1;
    }

    switch (sta)
    {
        case UPGRADE:   /* 请求 bin 文件块序号 */
            sprintf(json_str,
                "%d,{"
                "\"id\":\"%s\","
                "\"ver\":\"%s\","
                "\"ts\":%llu,"
                "\"productKey\":\"%s\","
                "\"deviceKey\":\"%s\","
                "\"type\":\"%s\","
                "\"body\":{"
                "\"OTACode\":\"%s\","
                "\"paras\":{"
                "\"offset\":%d"
                "}"
                "}"
                "}"
                ,7,para.id,para.ver,para.ts,para.productKey,para.deviceKey,para.type,para.OTACode,para.offset
             );
            break;
        case PUTERROR:  /* 上报 OTA 结果 */
            sprintf(json_str,
                "%d,{"
                "\"id\":\"%s\","
                "\"ver\":\"%s\","
                "\"ts\":%llu,"
                "\"productKey\":\"%s\","
                "\"deviceKey\":\"%s\","
                "\"type\":\"%s\","
                "\"body\":{"
                "\"OTACode\":\"%s\","
                "\"paras\":{"
                "\"code\":\"%s\","
                "\"message\":\"%s\""
                "}"
                "}"
                "}"
                ,7,para.id,para.ver,para.ts,para.productKey,para.deviceKey,para.type,para.OTACode,para.code,para.message
             );
            break;
        case SVERSION:  /* 版本号上报（服务器据此决定是否允许升级） */
            sprintf(json_str,
                "%d,{"
                "\"id\":\"%s\","
                "\"ver\":\"%s\","
                "\"ts\":%llu,"
                "\"productKey\":\"%s\","
                "\"deviceKey\":\"%s\","
                "\"type\":\"%s\","
                "\"body\":{"
                "\"OTACode\":\"%s\","
                "\"paras\":{"
                "\"version\":\"%s\""
                "}"
                "}"
                "}"
                ,7,para.id,para.ver,para.ts,para.productKey,para.deviceKey,para.type,para.OTACode,para.version
             );
            break;
    }

    length = strlen(json_str);           /* 首个数字是 MQTT 主题号（7 = OTA 主题） */
    printf("\ncJSON: %d, %s\n", length, json_str);
    Usart2_Send(json_str, length);
}

/* 重发最近一次缓存的请求（掉线重连/超时路径）；1=已重发，0=无缓存（调用方打印提示） */
int gprs_resend_last_request(void)
{
    if (!g_last_valid)
        return 0;
    gprs_send_datas(g_last_sta, g_last_para);   /* 内部会刷新 id/ts：重发是新请求 */
    return 1;
}
