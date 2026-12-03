/* ===========================================================================
 * TJC pages module (business layer) 。
 * 防回环：MCU 切页发 "page x"；屏任何来源切页都会发 "PGn" 上报，
 *         MCU 收到只记账 + 全量推该页，绝不回发 page。
 * 屏端图片 ID 依赖：zSig_0..zSig_4 五张图连续导入且放在图片库最后，
 *         基址 TJC_PIC_SIG0 按实际分配修改，改动图片库后必须同步。C90。         */
#include "tjc_pages.h"
#include "tjc_uart.h"
#include "gate_io.h"
#include "dcmotor.h"
#include "dcmotor_param.h"
#include "gprs_config.h"
#include "app_info.h"
#include "adc.h"
#include "gprs_at.h"

/* ----------------------------- 页面定义 ---------------------------------- */
typedef enum
{
    PG_HOME = 0,    /* main  控制 */
    PG_SET,         /* set   配置 */
    PG_NET,         /* net   网络 */
    PG_DEV,         /* dev   设备 */
    PG_LIMIT,       /* limit 限位 */
    PG_COUNT
} page_id_t;

static const char *const s_page_name[PG_COUNT] =
    { "main", "set", "net", "dev", "limit" };

static page_id_t s_page = PG_HOME;

/* 前瞻声明（C90 要求先声明后使用） */
static uint16_t s_ParseU16(const char *s);
static void     s_HandleLine(const char *ln);

/* --------------------- 参数 RAM 镜像：上限位设定值 & 堵转阈值 ------------------ */
static uint16_t       s_param[TJC_PARAM_COUNT] = { 2000u, 300u };
static const uint16_t s_param_max[TJC_PARAM_COUNT] = { 9999u, 999u };

/* --------------- zSig 信号帧图基址 -------------- */
#define TJC_PIC_SIG0   6u          /* zSig_0 的图片 ID，5 张连续 40..44 */

/* --------------------------- 发送小工具 ---------------------------------- */
/* 无符号数 → 十进制 ASCII，返回长度 */
static uint8_t s_U16ToDec(uint16_t v, char *dst)
{
    char   tmp[5];
    uint8_t n = 0u;
    uint8_t i;

    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v = (uint16_t)(v / 10u);
    } while (v != 0u);
    for (i = 0u; i < n; i++)
        dst[i] = tmp[n - 1u - i];
    return n;
}

/* 发 "ctrl.attr=v"，如 main.nCur.val=16 */
static void s_SendAttrU16(const char *ctrl, const char *attr, uint16_t v)
{
    char   buf[48];
    uint8_t i = 0u;
    uint8_t n;

    while ((*ctrl != '\0') && (i < 24u)) { buf[i++] = *ctrl; ctrl++; }
    buf[i++] = '.';
    while ((*attr != '\0') && (i < 30u)) { buf[i++] = *attr; attr++; }
    buf[i++] = '=';
    n = s_U16ToDec(v, &buf[i]);
    buf[i + n] = '\0';
    TJC_SendStr(buf);
}

#define s_SendCtrlU16(c, v)   s_SendAttrU16((c), "val", (v))

/* 发 ctrl.txt="txt"（中文文本按 GB2312 字面量编码） */
static void s_SendCtrlTxt(const char *ctrl, const char *txt)
{
    char   buf[64];
    uint8_t i = 0u;

    while ((*ctrl != '\0') && (i < 24u)) { buf[i++] = *ctrl; ctrl++; }
    buf[i++] = '.';
    buf[i++] = 't';
    buf[i++] = 'x';
    buf[i++] = 't';
    buf[i++] = '=';
    buf[i++] = '"';
    while ((*txt != '\0') && (i < 58u)) { buf[i++] = *txt; txt++; }
    buf[i++] = '"';
    buf[i] = '\0';
    TJC_SendStr(buf);
}

/* --------------------------- 状态映射（main.tState） --------------------- */
/* 0 上升(绿) 1 下降(黄) 2 全开(绿) 3 全关(蓝) 4 停止(灰) */
static const char *const s_state_txt[5] =
    { "\xc9\xcf\xc9\xfd",                     /* 上升 */
      "\xcf\xc2\xbd\xb5",                     /* 下降 */
      "\xc8\xab\xbf\xaa",                     /* 全开 */
      "\xc8\xab\xb9\xd8",                     /* 全关 */
      "\xcd\xa3\xd6\xb9" };                   /* 停止 */
static const uint16_t s_state_pco[5] =
    { 11886u, 65024u, 11886u, 33u, 33840u };

static uint8_t s_StateIndex(void)
{
    if (GATEIO_IsOpenLimit() != 0u)              return 2u;   /* 全开优先 */
    if (GATEIO_IsCloseLimit() != 0u)             return 3u;
    if (DCMOTOR_GetState() == MOTOR_STOP)        return 4u;
    if (DCMOTOR_GetDir() == MOTOR_UP)            return 0u;
    if (DCMOTOR_GetDir() == MOTOR_DOWN)          return 1u;
    return 4u;
}

/* --------------------------- 校准状态（set 页） --------------------------- */
/* 0 未校准(灰 33840) 1 校准中(红 63488) 2 已校准(绿 11886)  */
static uint8_t s_CalState(void)
{
    if (DCMOTOR_IsCalibrating()) return 1u;
    if (DCMOTOR_IsCalibrated())  return 2u;
    return 0u;
}

/* 回发 set.tCal 的 txt+pco（三态彩字：灰/红/绿） */
static void s_SendCalState(void)
{
    static const char *const txt[3] =
        { "\xce\xb4\xd0\xa3\xd7\xbc",            /* 未校准 */
          "\xd0\xa3\xd7\xbc\xd6\xd0",            /* 校准中 */
          "\xd2\xd1\xd0\xa3\xd7\xbc" };          /* 已校准 */
    static const uint16_t pco[3] = { 33840u, 63488u, 11886u };
    uint8_t st = s_CalState();

    s_SendCtrlTxt("set.tCal", txt[st]);
    s_SendAttrU16("set.tCal", "pco", pco[st]);
}

/* --------------------------- RSSI 分档（net.zSig） ------------------------ */
/* <10 无信号=0 格；10~15=1；16~19=2；20~25=3；>=26=4；负数=未取到=0 格 */
static uint8_t s_RssiFrame(int8_t rssi)
{
    if (rssi < 0)   return 0u;
    if (rssi < 10)  return 0u;
    if (rssi < 16)  return 1u;
    if (rssi < 20)  return 2u;
    if (rssi < 26)  return 3u;
    return 4u;
}

/* --------------------------- 各页全量推送 --------------------------------- */
static void s_PushMain(void)
{
    s_SendCtrlU16("main.nCur",   (uint16_t)(ADC_GetCurrentMa() / 10u));  /* mA→0.1A */
    s_SendCtrlU16("main.nVol",   (uint16_t)(ADC_GetBatMv() / 100u));     /* mV→0.1V */
    s_SendCtrlU16("main.nKaidu", DCMOTOR_GetOpening());
    s_SendCtrlU16("main.jKaidu", DCMOTOR_GetOpening());
    s_SendCtrlTxt("main.tState", s_state_txt[s_StateIndex()]);
    s_SendAttrU16("main.tState", "pco", s_state_pco[s_StateIndex()]);
}

static void s_PushSet(void)
{
    s_SendCtrlU16("set.xMax",   s_param[TJC_PARAM_GATE_MAX]);
    s_SendCtrlU16("set.xStall", s_param[TJC_PARAM_STALL_010A]);
    s_SendCalState();
}

static void s_PushNet(void)
{
    int8_t      rssi = gprs_get_rssi();
    uint8_t     ready = (gprs_is_ready() != 0u) ? 1u : 0u;
    const char *iccid = gprs_get_iccid();
    char        buf[12];

    s_SendAttrU16("net.zSig", "pic", (uint16_t)(TJC_PIC_SIG0 + s_RssiFrame(rssi)));
    if (rssi < 0)
    {
        s_SendCtrlTxt("net.tCsq", "--");
    }
    else
    {
        buf[0] = 'C'; buf[1] = 'S'; buf[2] = 'Q'; buf[3] = ' ';
        buf[4 + s_U16ToDec((uint16_t)rssi, &buf[4])] = '\0';
        s_SendCtrlTxt("net.tCsq", buf);
    }
    s_SendCtrlU16("net.zNet", ready);
    s_SendCtrlTxt("net.tNet", (ready != 0u) ? "\xd4\xda\xcf\xdf"      /* 在线 */
                                            : "\xc0\xeb\xcf\xdf");    /* 离线 */
    s_SendAttrU16("net.tNet", "pco", (ready != 0u) ? 11886u : 57959u);
    s_SendCtrlTxt("net.tCcid", (iccid[0] == '\0') ? "--" : iccid);
}

/* dev 页全量推送：设备编号/固件版本/OTA 状态（静态量） */
static void s_PushDev(void)
{
    s_SendCtrlTxt("dev.tNum", GPRS_DEVICE_KEY);
    s_SendCtrlTxt("dev.tVer", APP_FW_VERSION);
    s_SendCtrlTxt("dev.tOta", "\xce\xb4\xc6\xf4\xd3\xc3");               /* 未启用 */
}

/* limit 页全量推送：上/下限位双态图 */
static void s_PushLimit(void)
{
    s_SendCtrlU16("limit.zOpen",  (GATEIO_IsOpenLimit()  != 0u) ? 1u : 0u);
    s_SendCtrlU16("limit.zClose", (GATEIO_IsCloseLimit() != 0u) ? 1u : 0u);
}

static void s_PushPage(page_id_t pg)
{
    switch (pg)
    {
    case PG_SET:   s_PushSet();   break;
    case PG_NET:   s_PushNet();   break;
    case PG_DEV:   s_PushDev();   break;
    case PG_LIMIT: s_PushLimit(); break;
    case PG_HOME:
    default:       s_PushMain();  break;
    }
}

/* MCU 发起切页：发 "page x"，屏加载后回 PGn，由解析端推数据 */
static void s_GotoPage(page_id_t pg)
{
    char buf[16];
    uint8_t i = 0u;
    const char *p = s_page_name[pg];

    buf[i++] = 'p'; buf[i++] = 'a'; buf[i++] = 'g'; buf[i++] = 'e'; buf[i++] = ' ';
    while ((*p != '\0') && (i < 14u)) { buf[i++] = *p; p++; }
    buf[i] = '\0';
    s_page = pg;
    TJC_SendStr(buf);
}

/* --------------------------- 公共 API ------------------------------------- */
/* 读参数 RAM 镜像（非法枚举返回 0） */
uint16_t TJC_PAGES_GetParam(tjc_param_t p)
{
    if (p >= TJC_PARAM_COUNT)
        return 0u;
    return s_param[p];
}

/* 往 RAM 参数镜像里写一个参数：p 是写哪个参数（0=上限位 mm，1=堵转 0.1A），v 是想写入的新值。 */
void TJC_PAGES_SetParam(tjc_param_t p, uint16_t v)
{
    if (p >= TJC_PARAM_COUNT)
        return;
    if (v > s_param_max[p])
        v = s_param_max[p];              /* 钳位在 MCU，屏端只输入 */
    s_param[p] = v;
}

/* 初始化 USART3 并推送 main 页（屏未就绪收不到也无碍，靠上电 PG0 兜底，屏主动发出 PG0\r\n） */
void TJC_Init(void)
{
    TJC_UART_Init(115200u);
    s_page = PG_HOME;
    s_PushPage(PG_HOME);                 /* 屏可能还没上电完，收不到也无碍 */
}

/* 10ms tick：RX 字节 → 行缓冲 → 整行分发 */
void TJC_Tick(void)
{
    static char   line[24];
    static uint8_t len = 0u;
    uint8_t b;

    while (TJC_UART_Pop(&b) != 0u)
    {
        if (b == (uint8_t)'\n')         /*  行结束 */
        {
            line[len] = '\0';
            s_HandleLine(line);
            len = 0u;
        }
        else if (b == (uint8_t)'\r')
        {
            /* 显式跳过：\r\n 的搭头，不占 line、不触发重同步 */
        }
        else if (len < 23u)
        {
            line[len++] = (char)b;
        }
        else
        {
            len = 0u;                    /* 超长行：丢弃重同步（仅溢出时到达） */
        }
    }
}

/* 整行分发："PG0".."PG4" / "W0=1500" / "W1=300" / "W2=1" */
static void s_HandleLine(const char *ln)
{
    uint16_t v;

    if ((ln[0] == 'P') && (ln[1] == 'G') &&
        (ln[2] >= '0') && (ln[2] < (char)('0' + PG_COUNT)) && (ln[3] == '\0'))
    {
        page_id_t pg = (page_id_t)(ln[2] - '0');
        s_page = pg;                     /* 屏侧切页：只记账，不回发 page */
        s_PushPage(pg);                  /* 全量推该页（首次上电 PG0 也靠这） */
        return;
    }

    if ((ln[0] == 'W') && (ln[2] == '='))
    {
        v = s_ParseU16(&ln[3]);
        switch (ln[1])
        {
        case '0':                        /* 上限位：RAM + EEPROM + 回显钳位值 */
            TJC_PAGES_SetParam(TJC_PARAM_GATE_MAX, v);
            dcmotor_param_save_maxheight(TJC_PAGES_GetParam(TJC_PARAM_GATE_MAX));
            s_SendCtrlU16("set.xMax", TJC_PAGES_GetParam(TJC_PARAM_GATE_MAX));
            break;

        case '1':                        /* 堵转 0.1A：RAM + EEPROM + ADC 阈值 */
            TJC_PAGES_SetParam(TJC_PARAM_STALL_010A, v);
            v = TJC_PAGES_GetParam(TJC_PARAM_STALL_010A);
            dcmotor_param_save_warn_curr((uint16_t)(v * 100u));   /* 0.1A→mA */
            ADC_SetStallThresholdMa((uint16_t)(v * 100u));
            s_SendCtrlU16("set.xStall", v);
            break;

        case '2':                        /* 校准启动（无取消语义） */
            DCMOTOR_StartCalibration();  /* 非 STOP / ADC 未就绪时内部忽略 */
            if (DCMOTOR_IsCalibrating() == 0u)
            {
                /* 启动被拒：撤销屏端乐观置位，恢复按钮可按 */
                s_SendCtrlU16("set.vaCal", 0u);
                s_SendCtrlTxt("set.bCal", "\xc6\xf4\xb6\xaf\xd0\xa3\xd7\xbc"); /* 启动校准 */
            }
            /* 校准成功启动的收尾复位由 Refresh 的校准收尾逻辑负责 */
            break;

        default:
            break;
        }
    }
}

/* 无符号 ASCII → u16："1500" → 1500，遇非数字停 */
static uint16_t s_ParseU16(const char *s)
{
    uint16_t v = 0u;
    while ((*s >= '0') && (*s <= '9'))
    {
        v = (uint16_t)(v * 10u + (uint16_t)(*s - '0'));
        s++;
    }
    return v;
}

/* 物理按键：SET 上一页 / CANCEL 下一页 / STOP 回首页；
 * 首页的 UP/DOWN/STOP 控电机仍由 main.c 经 IsHome 闸门处理） */
void TJC_PAGES_Process(key_code_t key)
{
    page_id_t old = s_page;

    switch (key)
    {
    case KEY_SET:
        s_page = (page_id_t)(((int)s_page + (int)PG_COUNT - 1) % (int)PG_COUNT);
        break;
    case KEY_CANCEL:
        s_page = (page_id_t)(((int)s_page + 1) % (int)PG_COUNT);
        break;
    case KEY_STOP:
        s_page = PG_HOME;
        break;
    case KEY_UP:
    case KEY_DOWN:
    case KEY_NONE:
    default:
        break;
    }

    if (s_page != old)
        s_GotoPage(s_page);
}

/* 主循环每圈：确认值变化才发 + 校准收尾复位 */
void TJC_PAGES_Refresh(void)
{
    static uint16_t s_cur    = 0xFFFFu;   /* 0xFFFF = 强制首次同步 */
    static uint16_t s_vol    = 0xFFFFu;
    static uint16_t s_open   = 0xFFFFu;
    static uint8_t  s_state  = 0xFFu;
    static uint8_t  s_cal    = 0xFFu;
    static uint8_t  s_limit  = 0xFFu;
    static uint8_t  s_ready  = 0xFFu;
    static uint8_t  s_sigf   = 0xFFu;
    static char     s_ccid[22] = { '\0' };
    static uint8_t  s_was_cal = 0u;
    uint16_t cur, vol, open;
    uint8_t  st, cal, ready, sigf;
    const char *iccid;

    /* 校准收尾：无论在哪个页，都要复位屏侧影子（按钮文字 + vaCal） */
    cal = s_CalState();
    if ((s_was_cal != 0u) && (cal != 1u))
    {
        s_was_cal = 0u;
        s_SendCtrlTxt("set.bCal", "\xc6\xf4\xb6\xaf\xd0\xa3\xd7\xbc");   /* 启动校准 */
        s_SendCtrlU16("set.vaCal", 0u);
    }
    if (cal == 1u)
        s_was_cal = 1u;

    switch (s_page)
    {
    case PG_HOME:
        cur  = (uint16_t)(ADC_GetCurrentMa() / 10u);
        vol  = (uint16_t)(ADC_GetBatMv() / 100u);
        open = DCMOTOR_GetOpening();
        st   = s_StateIndex();
        if (cur != s_cur)  { s_cur = cur;   s_SendCtrlU16("main.nCur", cur); }
        if (vol != s_vol)  { s_vol = vol;   s_SendCtrlU16("main.nVol", vol); }
        if (open != s_open){ s_open = open; s_SendCtrlU16("main.nKaidu", open);
                              s_SendCtrlU16("main.jKaidu", open); }
        if (st != s_state) { s_state = st;
                              s_SendCtrlTxt("main.tState", s_state_txt[st]);
                              s_SendAttrU16("main.tState", "pco", s_state_pco[st]); }
        break;

    case PG_SET:
        if (cal != s_cal) { s_cal = cal; s_SendCalState(); }
        break;

    case PG_NET:
        ready = (gprs_is_ready() != 0u) ? 1u : 0u;
        sigf  = s_RssiFrame(gprs_get_rssi());
        iccid = gprs_get_iccid();
        if (sigf != s_sigf)
        {
            s_sigf = sigf;
            s_SendAttrU16("net.zSig", "pic", (uint16_t)(TJC_PIC_SIG0 + sigf));
        }
        if (ready != s_ready)
        {
            s_ready = ready;
            s_SendCtrlU16("net.zNet", ready);
            s_SendCtrlTxt("net.tNet", (ready != 0u) ? "\xd4\xda\xcf\xdf"
                                                    : "\xc0\xeb\xcf\xdf");
            s_SendAttrU16("net.tNet", "pco", (ready != 0u) ? 11886u : 57959u);
        }
        if (strncmp(iccid, s_ccid, 21u) != 0)
        {
            strncpy(s_ccid, iccid, 21u);
            s_ccid[21] = '\0';
            s_SendCtrlTxt("net.tCcid", (iccid[0] == '\0') ? "--" : iccid);
        }
        break;

    case PG_LIMIT:
        st = (uint8_t)((GATEIO_IsOpenLimit() != 0u) ? 1u
                     : ((GATEIO_IsCloseLimit() != 0u) ? 2u : 0u));
        if (st != s_limit)
        {
            s_limit = st;
            s_SendCtrlU16("limit.zOpen",  (st == 1u) ? 1u : 0u);
            s_SendCtrlU16("limit.zClose", (st == 2u) ? 1u : 0u);
        }
        break;

    case PG_DEV:
    default:
        break;                           /* 静态页，无动态内容 */
    }
}

/* 当前是否 main 页（1=是，电机物理按键闸门用） */
uint8_t TJC_PAGES_IsHome(void)
{
    return (s_page == PG_HOME) ? 1u : 0u;
}