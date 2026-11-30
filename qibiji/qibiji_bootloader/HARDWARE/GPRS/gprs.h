#ifndef __GPRS_H
#define __GPRS_H

#include "stm32f10x.h"
#include "cJSON.h"      /* JSON 解析（内存钩子挂 mymalloc） */
#include "mymalloc.h"   /* cJSON 的内存池 */
#include "reg.h"        /* OTA_Info / OTA_A*_FLAG / OTA_ADDR / OTA_OFF_* / g_mqtt_*（REG 属主） */
#include "main.h"       /* OTA_STATE_* / g_ota_state（gprs_rx 握手窗口判定用） */
#include "4G.h"         /* GPRS_LINK_STATUS：联网电平宏 */
#include "stmflash.h"   /* Flash_Write：固件块写 A2 */
#include "24cxx.h"      /* AT24CXX_Write / AT24CXX_OK：OTA 状态块落盘 */
#include "ds1302.h"     /* ds1302_dataread：时间戳源（gprs_tx 组信封 ts） */
#include <string.h>
#include <stdlib.h>

/* ---- 报文类型（发送侧 switch 用）：OTACode 的取值在 pub_* 函数内填写 ---- */
#define SVERSION  5    /* 版本号上报（OTACode = putVersion） */
#define UPGRADE   4    /* 请求固件块（OTACode = getFirmware） */
#define PUTERROR  6    /* OTA 结果回报（OTACode = otaError） */

#define BYTESIZE  512  /* 固件分包大小（字节/包） */

/* 信封字段长度（含 '\0'） */
#define bid          16    /* id（13 位毫秒时间戳字符串） */
#define bver         16    /* 协议版本（固定 "v1.0"） */
#define bproductKey  32    /* 产品标识（24C02 MQTT 键，与 A1 应用同源） */
#define bdeviceKey   32    /* 设备标识（同上） */
#define btype        8     /* 报文大类（固定 "OTA"） */
#define bOTACode     16    /* 具体命令码 */
#define bversion     16    /* 固件版本串 */
#define bcode        8     /* 结果码（putError） */
#define bmessage     32    /* 结果消息（putError） */

/* ---- gprs_rx_datas() 返回码 ----
   非负值：状态机迁移信号（main 按名判定）；负值：透传的错误码，由 main 计数。
   删除 MQTTCID_OK / NET_ONLINE / JSON_MIN / JSON_MAX。 */
#define OTA_RX_RET_PARSE_FAILED          0    /* 帧无效 / JSON 解析失败（main 按超时计） */
#define OTA_RX_RET_NO_UPDATE             1    /* 平台判定无需升级 */
#define OTA_RX_RET_START_UPDATE          2    /* 开始升级（size/ver 已填 OtaParas） */
#define OTA_RX_RET_DOWNLOAD_DONE         3    /* 全部包收完且收尾校验通过 */
#define OTA_RX_RET_DOWNLOAD_CONTINUE     4    /* 一包写完，继续下一包 */
#define OTA_RX_RET_AT_OK                 5    /* AT 握手应答（仅 WAIT_NET/AT_OK 态产出） */
#define OTA_RX_RET_NO_DATA            -100    /* 本轮无数据（常态返回） */

/* 负值错误码：cjson_upgrade / cjson_download_reply 透传 */
#define OTA_RX_ERR_CRC_RETRY_EXCEEDED  -19   /* CRC 连续失败重发已到上限（5 次） */
#define OTA_RX_ERR_EEPROM_WRITE        -20   /* 状态块落盘失败 */
#define OTA_RX_ERR_PACKET_SHORT        -42   /* 帧比声明的包长短 */
#define OTA_RX_ERR_PACKET_SIZE         -43   /* 单包长度非法（0 或超过 512） */
#define OTA_RX_ERR_LENGTH_OVERFLOW     -44   /* 累计写入将越过协议声明的固件大小 */
#define OTA_RX_ERR_SEQ_RETRY_EXCEEDED  -45   /* 包序号不符重发超限（重复/乱序包） */

/* putVersion 回包解析出的固件信息：升级全程的依据（包数换算/收尾校验） */
typedef struct {
    u32  size;              /* 固件总字节数（平台声明） */
    char ver[32];           /* 固件版本号（末包写入 OTA_ver 落盘） */
    char signMethod[16];    /* 签名方法（协议保留字段，当前未用） */
    char dProtocol[16];     /* 传输协议（协议保留字段，当前未用） */
    u32  streamId;          /* MQTT 传输流标识（协议保留字段，当前未用） */
    u16  count;             /* 总包数（按 512 字节/包向上取整） */
    u16  remaining;         /* 末包实际字节数 */
} OtaPara;

/* 发送信封字段容器：pub_* 函数填写，gprs_send_datas 组包发送，resend 缓存整份 */
typedef struct {
    char id[bid];               /* 消息 id（13 位毫秒时间戳，每次发送/重发刷新） */
    char ver[bver];             /* 协议版本 */
    int64_t ts;                 /* 13 位 Unix 毫秒时间戳（每次发送/重发刷新） */
    char productKey[bproductKey];
    char deviceKey[bdeviceKey];
    char type[btype];           /* 固定 "OTA" */
    char OTACode[bOTACode];     /* putVersion / getFirmware / otaError */
    char version[bversion];     /* 上报的已安装版本 */
    char code[bcode];           /* putError 结果码 */
    char message[bmessage];     /* putError 结果消息 */
    u16 offset;                 /* 固件块序号（getFirmware 用） */
} CJsonPara;

extern OtaPara    OtaParas;   /* 固件信息（rx 填写，download_reply 消费） */
extern CJsonPara  CParas;     /* 发送信封（tx 组包消费） */

/* ---- 接收（gprs_rx.c） ---- */
int  gprs_rx_datas(void);                /* 每轮取一个完整帧并分派处理，返回 OTA_RX_* */
void gprs_rx_frame_reset(void);          /* 丢弃未完成帧：清环形缓冲 + 复位等待状态 */
u8   gprs_rx_defer_pending(void);        /* 掉线窗口是否暂存了 putVersion 回包 */
u8   gprs_download_pending(void);        /* 是否有一轮下载在途（收到过包且未收尾） */
void gprs_download_context_reset(void);  /* 清零下载上下文（写指针/序号/重试计数/暂存回包） */
int  cjson_upgrade(cJSON *root);         /* putVersion 回包处理：升级判定 + 包数换算 */
int   cjson_download_reply(cJSON *root, char *message, u16 message_len);  /* 固件块处理 */
char *find_json_end_by_bracket_matching(char *start, u16 max_len);       /* JSON 括号匹配 */
u8   str_contains(const char *str, const char *substr);                  /* 子串检查 */

/* ---- 发送（gprs_tx.c） ---- */
void At_init(void);                      /* 发 AT 握手命令（等网阶段周期调用） */
void cjson_pub_version(void);            /* 上报已安装版本（putVersion） */
void cjson_pub_getbin(u16 offset);       /* 请求固件块（getFirmware） */
void cjson_pub_putError(void);           /* OTA 结果回报（otaError） */
void gprs_send_datas(u8 sta, CJsonPara para);  /* 信封组包 + id/ts 刷新 + 缓存 + 发送 */
int  gprs_resend_last_request(void);     /* 重发最近一次缓存请求（无缓存返回 0） */
int64_t gprs_unix_ms_now(void);          /* 13 位 Unix 毫秒时间戳（DS1302 日历推出） */
void gprs_next_msg_id(char *buf, u16 buflen);  /* 生成本次发送的消息 id（保证递增不重复） */

#endif
