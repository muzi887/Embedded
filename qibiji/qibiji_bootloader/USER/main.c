/* OTA 主状态机（bootloader 的最高层调度）
    上电决策链：时基/串口 → EEPROM 状态块读入 → Boot_Branch 三分支（安装/自愈/返回）
    → 外设初始化 → 补显示引导期登记错误 → 升级闸判定（直接跳 A1 或进 OTA 状态机）。
    状态机只在 UPDATE_flag=1 时运行：等 AT 握手 → 等联网 → 问版本 → 下载写 A2 → 复位进安装分支。 */

#include "stm32f10x.h"
#include "sys.h"          /* NVIC_Configuration：中断分组 */
#include "delay.h"        /* delay_init / delay_ms */
#include "led.h"          /* LED_Init / LED_CLOSE / LED_ERR 心跳灯 */
#include "usart.h"        /* uart1_init（调试口 printf）+ uart2_init（4G 口） */
#include "24cxx.h"        /* AT24CXX_Init：I²C 引脚就绪 */
#include "reg.h"          /* Reg_ReadOtaInfo + OTA_Info（状态块属主，REG 阶段产物） */
#include "flash_layout.h" /* ST32_A1_SADDR：跳转地址（分区宏属主，阶段 4 产物） */
#include "4G.h"           /* Gprs4G_Init / GPRS_LINK_STATUS */
#include "wdg.h"          /* WDG_Init / WDG_Feed / g_wdg_reset_cause */
#include "boot.h"         /* Boot_Branch / Boot_JumpToA1 / g_ota_lcd_err */
#include "ds1302.h"       /* ds1302_init：gprs_tx 的 JSON 时间戳依赖（不可省，见 §8） */
#include "Display.h"      /* Ota_Show* / OTA_ERR_*（LCD 阶段产物） */
#include "ProgressBar.h"  /* ProgressBar_Setup */
#include "gprs.h"         /* gprs_rx_datas / OTA_RX_* 返回码 / 会话恢复接口（阶段 10 产物，
                              函数名以《GPRS重构.md》定稿为准） */
#include "main.h"         /* OTA_STATE_* 状态码 */

u8 g_ota_state = OTA_STATE_WAIT_NET;   /* OTA 状态机当前状态：上电先等 4G 握手
                                           （全局：gprs_rx.c 握手窗口判定也读写它，见改名表） */
int gprs_return;                     /* gprs_rx_datas() 每轮返回码（OTA_RX_*） */

/* ---- 分片喂狗等待 ---- */

static u32 blink_cnt = 0;   /* 心跳计数：每次喂狗 +1 并翻转 LED_ERR；程序卡死时灯 1~2s 内停住 */

/* 把长延时切成 ≤1s 的片，每片结束喂一次狗 + 翻灯；ms = 等待总时长（毫秒）。
   delay_ms(3000) 三重问题：超 2123ms 最坏窗口、SysTick 24 位 LOAD 溢出（72MHz 上限 ≈1864ms，
   实际只停 ≈1.14s，delay.c:104）、中途无喂狗点；故 ≤1s 节拍用 delay_ms（循环顶兜底，§5.1），>1s 一律走本函数 */
static void s_WaitFeed(u16 ms)
{
    while (ms >= 1000u) { delay_ms(1000); WDG_Feed(); LED_ERR = !LED_ERR; blink_cnt++; ms -= 1000u; }
    if (ms > 0u)        { delay_ms(ms);   WDG_Feed(); LED_ERR = !LED_ERR; blink_cnt++; }
}

/* OTA 放弃升级：显示错误类型 → 停留 3 秒 → 跳 A1 应用，不返回；kind = OTA_ERR_* 错误码。
   沿用 boot 原版语义，名称按各阶段文档更新：
   ① 失败不改升级标志——UPDATE_flag 保持 1，平台/应用下次仍可继续升级；
      「关升级闸」只保留给两个成功路径（安装校验通过、自愈成功，见 boot.c）；
   ② 不复位、不写 EEPROM——复位会让 B 区重新进 OTA 状态机 → 再失败 → 再复位，
      平台长期不可用时设备永远进不了应用（复位循环）；直接跳转没有这个问题；
   ③ 3 秒停留用 s_WaitFeed 分片喂狗（原版 1500ms+喂+1500ms 的等价形式）；
   ④ 代价：不复位 ⇒ Gprs4G_Init 的 PA1 脉冲不执行，4G 模组不被硬复位（与
      「无需升级 → 跳 A1」路径一致）；USART1/2 由 Boot_Clear 复位、LCD 由
      LCD12864_Clear 清屏，其余外设（DMA/EXTI/IWDG/SysTick）保持 B 区状态交 A1 初始化；
   ⑤ Boot_JumpToA1 自带栈顶合法性保护：A1 不可运行时只打印失败并返回，
      落回 while(1) 状态机继续联网重试（自愈语义保留） */
static void OtaGiveUpAndRunApp(u8 kind)
{
    Ota_ShowError(kind);                    /* 第3行"更新出错"、第4行具体类型 */
    s_WaitFeed(3000);                       /* 停留 3 秒让现场看清原因 */
    Boot_JumpToA1((u32)(ST32_A1_SADDR));    /* 跳 A1：不关升级闸、不复位；函数不返回 */
}

int main(void)
{
    u8 crc_fail_count = 0;               /* CRC 连续失败计数（收到好包清零） */
    const u8 crc_fail_max = 5;           /* 上限：超过放弃升级 */
    u8 rx_err_count = 0;                 /* 接收错误计数（收到正常返回清零） */
    const u8 rx_err_max = 5;             /* 上限：超过放弃升级 */
    u8 req_timeout_tick = 0;             /* 等平台回包超时节拍（100ms/拍） */
    u8 req_retry_count = 0;              /* 请求超时重发次数 */
    const u8 req_timeout_tick_max = 50;  /* 50 拍 × 100ms = 5s 无有效回包判超时 */
    const u8 req_retry_max = 5;          /* 连续超时 5 次放弃升级 */
    u16 at_wait_tick = 0;                /* AT 应答等待计数（300ms/拍） */
    const u16 at_wait_max = 200;         /* 200 拍 × 300ms = 60s 无 AT 应答判模块异常 */
    u8 online_tick = 0;                  /* 等上线计数（200ms/拍；200 拍 = 40s 未上线放弃） */
    u8 link_loss_count = 0;              /* 升级过程掉线次数（会话级预算，START_UPDATE 清零） */
    const u8 link_loss_max = 5;          /* 掉线 5 次仍失败 → 放弃升级，引导旧程序 */

    delay_init();          /* SysTick 延时初始化（按 72MHz 系统时钟配节拍） */
    NVIC_Configuration();  /* 中断分组 2：2 位抢占优先级 + 2 位响应优先级 */
    uart1_init(115200);    /* 调试口：printf + PC 命令接收 */
    uart2_init(115200);    /* 4G 口 */

    AT24CXX_Init();          /* I²C 引脚就绪 */
    Reg_ReadOtaInfo();       /* 读 OTA 状态块 → OTA_Info（含播种/故障三态分派） */
    ds1302_init();           /* 外部 RTC：gprs_tx 组 JSON 时间戳要用（§8 联动表） */
    Boot_Branch();     /* 三分支：安装 / 自愈 / 返回——前两者成功路径直接跳 A1 不返回 */

    LED_Init();              /* LED 引脚初始化 */
    LED_CLOSE();             /* 全灭，建立干净基准 */
    LCD12864_Init();         /* GPIO + 1.5s 稳定期（内含 3 处 WDG_Feed）+ 清两层 + 背光；
                                 原 Lcd_Gpio_Init + CLEARGDRAMH(0x00) 的等价替代 */
    Gprs4G_Init();           /* EXTI + PA1 点火脉冲（热重启保护：仅 LINK=0 才脉冲） */

    printf("bootloader is running!\r\n");

    /* 引导/EEPROM 检查阶段（LCD 就绪前）登记的 OTA 错误：在这里补显示。
       hold=1 → 停 3 秒再尝试运行应用；hold=0（如 EEPROM 异常）→ 只显示不等。 */
    if (g_ota_lcd_err != 0)
    {
        Ota_ShowError(g_ota_lcd_err);
        if (g_ota_lcd_hold)
        {
            s_WaitFeed(3000);                    /* 此时尚未开狗，喂狗为无害写（统一等待规则） */
            g_ota_lcd_err = 0;
            Boot_JumpToA1((u32)(ST32_A1_SADDR));
        }
        else
            g_ota_lcd_err = 0;
    }

    /* 升级闸判定：UPDATE_flag=1 才进 OTA 状态机，否则直接进应用 */
//    if (OTA_Info.UPDATE_flag == 1)
//    {
//        Ota_ShowConnecting();                /* 第1行「在线升级」+ 第2行「连接服务器中」 */
//        printf("OTA is running!\r\n");
//    }
//    else
//    {
        printf("j------------------------------------------------------------------------- r\n");
        Boot_JumpToA1((u32)(ST32_A1_SADDR)); /* 正常路径：狗不开，外设清理交给 Boot_Clear */
//    }

    WDG_Init();   /* 开狗：仅 OTA 状态机运行期。跳 A1 的路径到不了这里，IWDG 由 A1 应用
                      自己的 WDG_Init 接管；若在此前开狗，每次正常跳转都要靠跳转前喂狗续命 */
    printf("OTA state machine start, wdg reset cause=%u\r\n",
           (unsigned int)g_wdg_reset_cause);

    while (1)
    {
        WDG_Feed();                        /* 每圈首喂；圈内长等待由 s_WaitFeed 分片覆盖 */
        gprs_return = gprs_rx_datas();     /* 收包/解析（返回码 OTA_RX_*） */

        /* 升级过程中掉线：计入会话级预算，重连后从在途 offset 重发请求
           （见 case OTA_STATE_ONLINE），掉线次数超限才放弃并引导旧程序。
           WAIT_NET / AT_OK 两态本身就是在等网络，不占用掉线预算。 */
        if (GPRS_LINK_STATUS == 0
            && g_ota_state != OTA_STATE_WAIT_NET && g_ota_state != OTA_STATE_AT_OK)
        {
            if (g_ota_state == OTA_STATE_SEND_VERSION || g_ota_state == OTA_STATE_HANDLE_REPLY)
            {
                link_loss_count++;
                printf("link lost during update, retry %d/%d\r\n",
                       link_loss_count, link_loss_max);
                if (link_loss_count >= link_loss_max)
                {
                    Ota_ShowErrorHint();           /* 第3行"更新出错" */
                    printf("link lost too many times, boot old program\r\n");
                    OtaGiveUpAndRunApp(OTA_ERR_LINK);
                }
            }
            g_ota_state = OTA_STATE_WAIT_NET;    /* 回到等网状态重新握手 */
            req_timeout_tick = 0;              /* 在途请求预算作废（会随重连重新计） */
            req_retry_count = 0;
            rx_err_count = 0;
            continue;
        }

        if (g_ota_state == OTA_STATE_WAIT_NET)
        {
            if (gprs_return == OTA_RX_RET_AT_OK)       /* 模块应答 AT：进入等上线 */
            {
                g_ota_state = OTA_STATE_AT_OK;
                continue;
            }
            /* 模组无应答保护：未插卡 / 天线断 / 模组坏时不能无限等下去，
               否则应用永远起不来。60s 无 AT 应答 → 先尝试直接运行应用；
               若应用不可运行（Boot_JumpToA1 返回），约 30s 后再试一次。 */
            if (at_wait_tick >= at_wait_max)
            {
                printf("AT timeout\r\n");
                OtaGiveUpAndRunApp(OTA_ERR_NET);
                at_wait_tick = at_wait_max - 100;      /* 返回后的冷却：再等 30s 才重判超时 */
                delay_ms(500);                         /* 限速，避免空转刷屏 */
                continue;
            }
            at_wait_tick++;
            At_init();         /* 周期性发 AT；应答经环形缓冲由 gprs_rx 解析回报 */
            delay_ms(500);
            continue;
        }

        if (g_ota_state == OTA_STATE_AT_OK)
        {
            if (GPRS_LINK_STATUS == 0)
            {
                delay_ms(200);
                online_tick++;
                if (online_tick >= 200)                /* 40s 未上线：放弃联网，引导旧应用 */
                {
                    online_tick = 0;
                    Ota_ShowErrorHint();
                    printf("GPRS not online after waiting, give up, jump to A1\r\n");
                    OtaGiveUpAndRunApp(OTA_ERR_NET);
                }
                continue;
            }
            g_ota_state = OTA_STATE_ONLINE;              /* LINK=1：MQTT 服务器已连接 */
            printf("GPRS is online!\r\n");
        }

        switch (g_ota_state)
        {
            case OTA_STATE_ONLINE:
                /* 掉线重连时若已暂存平台回包（putVersion 回执），直接消费：
                   不重新协商、不重发 putVersion（gprs_rx_datas 下一轮解析暂存帧） */
                if (gprs_rx_defer_pending() && !gprs_download_pending())
                {
                    printf("use stashed version reply\r\n");
                    Ota_ShowRequestVer();              /* 「连接成功 / 申请最新固件」 */
                    g_ota_state = OTA_STATE_HANDLE_REPLY;
                    break;
                }
                /* 下载会话在途（例如掉线后重连）：直接重发在途 offset 请求，
                   不重新协商、不从 0 重来 */
                if (gprs_download_pending() && gprs_resend_last_request())
                {
                    printf("resume pending offset request\r\n");
                    g_ota_state = OTA_STATE_HANDLE_REPLY;
                }
                else
                {
                    Ota_ShowRequestVer();              /* 发送版本询问前的画面 */
                    delay_ms(1000);
                    g_ota_state = OTA_STATE_SEND_VERSION;
                }
                break;

            case OTA_STATE_SEND_VERSION:
                cjson_pub_version();                   /* 组 putVersion JSON 并发送 */
                g_ota_state = OTA_STATE_HANDLE_REPLY;
                break;

            case OTA_STATE_HANDLE_REPLY:
                if (gprs_return == OTA_RX_RET_NO_DATA
                    || gprs_return == OTA_RX_RET_PARSE_FAILED)
                {
                    /* 5s 无有效回包重发在途请求；连续 5 次放弃升级 */
                    req_timeout_tick++;
                    if (req_timeout_tick >= req_timeout_tick_max)
                    {
                        req_timeout_tick = 0;
                        req_retry_count++;
                        if (gprs_resend_last_request())
                        {
                            printf("request timeout, resend last request (%d/%d)\r\n",
                                   req_retry_count, req_retry_max);
                        }
                        else
                        {
                            printf("request timeout, no cached request (%d/%d)\r\n",
                                   req_retry_count, req_retry_max);
                        }
                        if (req_retry_count >= req_retry_max)
                        {
                            printf("request timeout too many times, give up, jump to A1\r\n");
                            OtaGiveUpAndRunApp(OTA_ERR_TIMEOUT);
                        }
                    }
                    delay_ms(100);
                    break;
                }
                else
                {
                    req_timeout_tick = 0;              /* 收到有效回包：超时预算清零 */
                    req_retry_count = 0;
                }

                if (gprs_return == OTA_RX_ERR_CRC_RETRY_EXCEEDED)
                {
                    crc_fail_count++;
                    Ota_ShowError(OTA_ERR_DATA);       /* 每次 CRC 失败都提示类型（不延时） */
                    printf("crc failed, retry=%d/%d\r\n", crc_fail_count, crc_fail_max);
                    if (crc_fail_count >= crc_fail_max)
                    {
                        printf("crc failed too many times, give up, jump to A1\r\n");
                        OtaGiveUpAndRunApp(OTA_ERR_DATA);
                    }
                    break;
                }
                else if (gprs_return == OTA_RX_RET_DOWNLOAD_CONTINUE)
                {
                    crc_fail_count = 0;                /* 当前包写入成功：CRC 失败计数清零 */
                }

                if (gprs_return < 0
                    && gprs_return != OTA_RX_RET_NO_DATA
                    && gprs_return != OTA_RX_ERR_CRC_RETRY_EXCEEDED)
                {
                    rx_err_count++;
                    Ota_ShowError(OTA_ERR_DATA);       /* 每次接收错误都提示类型（不延时） */
                    printf("rx error=%d, retry=%d/%d\r\n",
                           gprs_return, rx_err_count, rx_err_max);
                    if (rx_err_count >= rx_err_max)
                    {
                        printf("rx error too many times, give up, jump to A1\r\n");
                        OtaGiveUpAndRunApp(OTA_ERR_DATA);
                    }
                    break;
                }
                else if (gprs_return >= 0)
                {
                    rx_err_count = 0;                  /* 正常返回：接收错误计数清零 */
                }

                if (gprs_return == OTA_RX_RET_NO_UPDATE)       /* 平台：已是最新版本 */
                {
                    crc_fail_count = 0;
                    Ota_ShowNoUpdate();                /* 「无新版本」 */
                    delay_ms(1000);
                    Boot_JumpToA1((u32)(ST32_A1_SADDR));   /* 进应用（不返回） */
                }
                if (gprs_return == OTA_RX_RET_START_UPDATE)    /* 平台：有新固件，开始下载 */
                {
                    crc_fail_count = 0;
                    link_loss_count = 0;               /* 新一轮下载会话：重置掉线预算 */
                    Ota_ShowUpdating();                /* 「开始更新」 */
                    ProgressBar_Setup();               /* 清图形层 + 底框 + 0% */
                }
                if (gprs_return == OTA_RX_RET_DOWNLOAD_DONE)   /* 全部包收完且逐包校验过 */
                {
                    crc_fail_count = 0;
                    Ota_ShowDone();                    /* 「更新完毕」 */
                    delay_ms(1000);
                    Ota_ClearText();                   /* 四行清空（原 ota_step7） */
                    delay_ms(500);
                    NVIC_SystemReset();                /* 复位 → 下次上电走 Branch 安装分支 */
                }
                /* OTA_RX_RET_DOWNLOAD_CONTINUE（下载进行中）无附加动作 */
                break;
        }
    }
}