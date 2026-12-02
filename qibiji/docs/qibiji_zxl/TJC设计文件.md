# TJC4827T143 串口屏设计文件（qibiji_zxl 换屏方案）

> 配套视觉稿：`docs/qibiji_zxl/TJC4827T143页面设计.html`（480×272 分页 mockup + 坐标）。
> 本文是该设计的**落地总纲**：控件清单、颜色参数、事件代码、串口协议、MCU 侧参考代码。
> 依据的业务现状：qibiji_zxl `HARDWARE/LCD12864/lcd_pages.c`（5 页业务层）+ 确认层取值接口。

---

## 1. 工程总览

| 项 | 值 |
| --- | --- |
| 屏型号 | 陶晶驰 TJC4827T143（T 系列，480×272，电阻触屏） |
| 编辑器 | USART HMI 最新版 |
| 通信 | UART 115200 8N1，指令以 FF FF FF 结尾 |
| MCU 接口 | **USART3**：PB10=TX → 屏 RX，PB11=RX ← 屏 TX，共地；屏独立 5V ≥1A 供电 |
| 页面 | `main`（控制）/ `set`（配置）/ `net`（网络）/ `dev`（设备）/ `limit`（限位）+ 内置 `keypad` 数字键盘页 |

设计原则：**屏只是 MCU 里「确认值」的镜像**。所有数据经 MCU 确认层（GATEIO 去抖、ADC 滑窗/堵转判据、GPRS 链路去抖）后才推送，屏端不做任何过滤判断。

---

## 2. 页面与控件清单（坐标均为 x,y,w,h）

### 2.1 公共：页签栏（每页都有）

| 控件 | 类型 | 坐标 | 属性 |
| --- | --- | --- | --- |
| `bTab0`~`bTab4` | 按钮 | (0/96/192/288/384, 0, 96, 44) | `bco`/`bco2`=2212；当前页字色 `pco`=65535（白），未选中=31959（灰蓝）。按下事件见 §3.1 |
| `jTabN`（黄底条） | 进度条 | (当前页签 x, 40, 96, 4) | `sta`=单色；`pco`/`pco2`=65024（琥珀黄）；`bco`/`bco2`=2212；`val`=100。每页只放一根，压在当前页签下；进度条不占触控 |

### 2.2 main 页（控制）

三件套 = 名字（静态文本）+ 数值（数字）+ 单位（静态文本）。

| 控件 | 类型 | 坐标 | 属性 / 数据来源 |
| --- | --- | --- | --- |
| `tLCur` | 文本·名字 | (20, 56, 100, 22) | "电机电流"，`pco`=36184，`bco`=4489 |
| `nCur` | 数字 xfloat | (20, 82, 100, 48) | `vval0`=0.1；MCU 发 `main.nCur.val=16`（内部 0.1A）；`pco`=65024 |
| `tUCur` | 文本·单位 | (—) | "A"，`pco`=36184，`bco`=4489 |
| `tLVol` / `nVol` / `tUVol` | 同上三件套 | (136, 56/82, …) | `main.nVol.val=126`（0.1V）；`pco`=13983（青）；单位 "V" |
| `tLKaidu` / `nKaidu` / `tUKaidu` | 同上三件套 | (256, 56/80, …) | `main.nKaidu.val=100`（0~100）；`pco`=11886（绿）；单位 "%" |
| `jKaidu` | 进度条 | (256, 128, 200, 12) | 与 nKaidu 同源；`pco`/`pco2`=11886，`bco`/`bco2`=4489 |
| `tLState` | 文本·名字 | (20, 172, 100, 22) | "运行状态"，灰色 |
| `tState` | 文本 | (20, 198, 180, 50) | txt+pco 成对发：上升=11886 / 下降=65024 / 全开=11886 / 全关=33 / 停止=33840 |
| `tLFlow` | 文本·名字 | (226, 172, 100, 22) | "流量"，灰色 |
| `nFlow` | 数字 xfloat | (226, 198, 130, 48) | 预留，静态 0.0；`vval0`=0.1；未接入时 `pco`=21393（灰），接入后发 `main.nFlow.val=xx` 并点亮成 13983 |
| `tUFlow` | 文本·单位 | (348, 226, 70, 22) | "m³/s"（字库缺 ³ 就改 "m3/s"），灰色 |

### 2.3 set 页（配置）

| 控件 | 类型 | 坐标 | 属性 |
| --- | --- | --- | --- |
| `xMax` | 数字输入 | — | 上限位 mm；开启「弹出键盘」→ 内置 keypad 页输入；MCU 收 `W0=` 落盘 |
| `xStall` | 数字输入 | — | 堵转阈值 0.1A；MCU 收 `W1=` 落盘 |
| （标签） | 文本 | (24, 206, 100, 36) | "自动校准"，垫底添加 |
| `tCal` | 文本 | (150, 206, 110, 36) | 校准状态彩字：`bco` 设死为页面背景 2278，颜色随状态发 `pco`——未校准=33840（灰）/ 校准中=63488（红）/ 已校准=11886（绿）。**纯显示，不写事件** |
| `bCal` | 按钮 | (330, 206, 126, 36) | `bco`=2212，`bco2`=4489（按压反馈），`pco`/`pco2`=65535；事件见 §3.2 |
| `vaCal` | 变量 | — | 屏侧校准开关标志，**vscope 必须设全局** |

布局红线：校准行三件控件矩形两两不相交；添加顺序 = 标签 → tCal → bCal（后加在顶层，标签必须垫底）。

### 2.4 net 页（网络）

| 控件 | 类型 | 坐标 | 属性 |
| --- | --- | --- | --- |
| `tLSig` | 文本·名字 | (20, 58, 100, 22) | "信号强度"，灰色 |
| `zSig` | 图片 | (24, 92, 170, 62) | 5 张等尺寸帧图 `img/zSig_0~4.png`（170×62，亮格 0/1/2/3/5 根）。**T 系列没有多帧切图**，MCU 发 `net.zSig.pic=图片ID` 切换。RSSI 分档：<10→帧0（并让 tCsq 显示 "--"）；10~15→1；16~19→2；20~25→3；≥26→4 |
| `tCsq` | 文本 | (150, 60, 60, 20) | "CSQ 24"，`pco`=31959，调试用 |
| `tLNet` | 文本·名字 | (228, 58, 100, 22) | "平台连接"，灰色 |
| `zNet` | 双态按钮 | (230, 92, 22, 22) | `sta`=图片；`pic`=netLamp_0（红点），`picc`=netLamp_1（绿点）；MCU 发 `val=0/1`，来源 `gprs_is_ready()` |
| `tNet` | 文本 | (264, 86, 180, 44) | 在线 txt+pco=11886 / 离线=57959 |
| `tLCcid` | 文本·名字 | (20, 178, 120, 22) | "SIM 卡 CCID"，灰色 |
| `tCcid` | 文本 | (20, 212, 440, 36) | 完整 20 位，`gprs_get_iccid()` 空时发 "--" |

### 2.5 dev 页（设备，静态量）

| 控件 | 内容 | 来源 |
| --- | --- | --- |
| `tNum` | 设备编号 | `GPRS_DEVICE_KEY` |
| `tVer` | 固件版本 | `APP_FW_VERSION` |
| `tOta` | OTA 状态 | 进页刷新一次（修掉 12864 时代云端改了不刷的问题） |

### 2.6 limit 页（限位）

| 控件 | 类型 | 坐标 | 属性 |
| --- | --- | --- | --- |
| `zOpen` | 双态按钮 | (24, 78, 204, 118) | `sta`=**图片**（不要选切图）；`pic`=zOpen_0（灰蓝"上限位"），`picc`=zOpen_1（红底"上限位 到位"）；`val=0/1`，来源 `GATEIO_IsOpenLimit()` |
| `zClose` | 双态按钮 | (252, 78, 204, 118) | 同款，`GATEIO_IsCloseLimit()` |
| `tLim` | 文本（可选） | — | 三态文字，判据沿用 lcd_pages.c 的 positionState |

图片素材在 `docs/qibiji_zxl/img/`：zOpen_0/1、zClose_0/1（204×118）、netLamp_0/1（22×22）、zSig_0~4（170×62）。**图片 ID 以后 5 张 zSig 放最后连续导入为准，之后勿在前面插删图片**，否则 MCU 的 pic 映射要跟着改。

---

## 3. 事件代码（HMI 侧，逐字可用）

### 3.1 页签按下事件

每页 5 个页签按钮，当前页那个不写代码（或点了不动），其余写 `page xxx`：

```basic
// bTab1 在 main 页的按下事件
page set
```

### 3.2 每页「页面加载事件」（上报页号，防回环约定的一半）

```basic
// main 页加载事件
printh 50 47 30 0D 0A    // "PG0\r\n"
// set 页：printh 50 47 31 0D 0A    "PG1\r\n"
// net 页：printh 50 47 32 0D 0A    "PG2\r\n"
// dev 页：printh 50 47 33 0D 0A    "PG3\r\n"
// limit 页：printh 50 47 34 0D 0A  "PG4\r\n"
```

约定：MCU 收到 `PGx` 只更新当前页号并全量推送该页数据，**不回发 `page` 命令**——两个通道随便用都不会死循环。

### 3.3 bCal 按下事件（先添加全局变量 `vaCal`）

**设计决定：不提供取消。** 校准是「下→上」两个短行程的固定动作，中途取消价值低、风险大——dcmotor 无取消接口，`Request(STOP)` 不清 `s_cal_active`，会造成僵尸校准（屏上「校准中」永不消失、无法重新校准、僵尸态下撞限位会写错 `s_max_turns`）。所以按钮语义收窄为**只启动**，校准期间按下无效（屏端用 `vaCal` 自锁）：

```basic
if(vaCal.val==0)
{
    vaCal.val=1
    bCal.txt="校准中"
    printh 57 32 3D 31 0D 0A    // "W2=1\r\n" 启动校准
}
```

按下时乐观置位 `vaCal` 并改文案；如果 MCU 侧启动被拒（电机非 STOP / ADC 未就绪），MCU 立即回发复位（见 §5.4 case '2'），按钮恢复可按。校准正常结束（成功或失败）的复位由 Refresh 收尾逻辑负责（§5.4「校准收尾」）。**`W2=0` 报文彻底废止**——屏端永远不会发出，MCU 收到也忽略。

### 3.4 tCal——不写任何代码

MCU 在状态迁移时回发（已实测验证的指令原文）：

```
set.tCal.txt="校准中"
set.tCal.pco=63488
set.tCal.txt="已校准"
set.tCal.pco=11886
```

MCU 收尾两种情形都要复位屏侧影子（`set.bCal.txt="启动校准"` + `set.vaCal.val=0`）——**状态权威在 MCU**：① 校准结束（成功或失败）由 Refresh 收尾逻辑发；② 启动被拒（电机非 STOP / ADC 未就绪）由 W2 分支当场撤销乐观置位。

---

## 4. 串口协议

### 4.1 MCU → 屏（TJC 文本指令）

- 每条指令以 FF FF FF 结尾；多条指令背靠背连续发、**每条各带结尾**，中间不加延时，红线是不能共用一个结尾。
- 中文按 GB2312/GBK 编码发（屏字库按 GB2312 取字）。工程现状是 UTF-8 文件，所以 MCU 侧发中文一律用 `\x` 十六进制字节转义（见 §5.4 的 `s_SendCtrlTxt` 调用），**不要在字符串里直接写中文**。
- 引号必须英文半角直引号，全角引号屏端报 1A「变量名无效」。

| 时机 | 指令示例 |
| --- | --- |
| 数值变化才发 | `main.nCur.val=16`、`main.jKaidu.val=88` |
| 状态迁移 | `main.tState.txt="下降"` + `main.tState.pco=65024`（txt+pco 成对） |
| 信号分档 | `net.zSig.pic=41`（图片 ID 按工程实际） |
| 进页全量刷 | 收到 PGn 后把该页当前值推一遍 |
| 物理按键切页 | MCU 发 `page net` + FF FF FF |

### 4.2 屏 → MCU（ASCII 行，\r\n 结尾）

| 报文 | 含义 | MCU 动作 |
| --- | --- | --- |
| `W0=2000` | 上限位 mm | SetParam(GATE_MAX) + EEPROM 落盘（钳位在 MCU 侧把守） |
| `W1=300` | 堵转阈值 0.1A | SetParam(STALL_010A) + EEPROM 落盘 |
| `W2=1` | 校准启动（**无取消语义**：校准期间屏端按钮自锁禁用，`W2=0` 废止；启动被拒时 MCU 回发复位撤销乐观置位） | DCMOTOR_StartCalibration()（非 STOP 或 ADC 未就绪时内部忽略） |
| `PG0`~`PG4` | 当前页号上报 | 记页号 + 全量推送该页，不回发 page |

### 4.3 vscope 口径

默认全部**局部**。必须全局的只有 `vaCal`；想在后台提前写值（不等切页）或跨页复位的控件才设全局。原理：局部控件被其它页跨页写会报 1A；「收到 PGn 才推该页」策略下推送必在当前页。

---

## 5. MCU 侧完整代码（`HARDWARE/TJC/` 四件，落盘由用户执行）

> 接口名均已对照 qibiji_zxl 现有头文件核实：`dcmotor.h`（MOTOR_UP=0x01/MOTOR_DOWN=0x02/MOTOR_STOP=0x03、GetOpening/GetDir/GetState、StartCalibration）、`dcmotor_param.h`（save_maxheight(mm)/save_warn_curr(mA)）、`adc.h`（GetCurrentMa/GetBatMv/SetStallThresholdMa）、`gate_io.h`、`gprs_at.h`。**文件编码跟工程现状走（UTF-8）即可**：两个 .c 的屏显中文全部写成 `\x` 十六进制 GB2312 字节转义（与 lcd_pages.c 的 `0xc9,0xcf...` 字节数组同一套路），编码无关；注释里的中文 UTF-8 直接写，工程现有 `--no-multibyte-chars` 选项会让编译器跳过这些字节。唯一红线：**不要在字符串字面量里直接写中文**（UTF-8 存盘后发出的是 UTF-8 字节，屏端 GB2312 字库取字必乱码）。

### 5.1 `tjc_uart.h`

```c
#ifndef __TJC_UART_H
#define __TJC_UART_H

/* TJC4827T143 串口层（USART3）：TX 指令自动补 FF FF FF；RX 中断进环形缓冲。
 * USART1=调试口、USART2=4G 模块，本模块独占 USART3（PB10=TX, PB11=RX）。 */
#include <stdint.h>

void     TJC_UART_Init(uint32_t baud);   /* 115200 8N1 */
void     TJC_SendStr(const char *cmd);   /* 发送 cmd + FF FF FF（阻塞式） */
uint16_t TJC_UART_Pop(uint8_t *b);       /* 取 1 字节：1=取到，0=缓冲空 */

#endif /* __TJC_UART_H */
```

### 5.2 `tjc_uart.c`

```c
/* ===========================================================================
 * TJC serial layer on USART3 - qibiji_zxl
 * RX 用逐字节中断（TJC 上行流量稀疏，不需要 DMA/IDLE 那套）。C90。
 * =========================================================================== */
#include "tjc_uart.h"
#include "stm32f10x.h"

#define TJC_RX_BUF_SIZE  128u

static volatile uint8_t  s_rx[TJC_RX_BUF_SIZE];
static volatile uint16_t s_rx_head = 0u;   /* ISR 写 */
static volatile uint16_t s_rx_tail = 0u;   /* 主循环读 */

/* ------------------------------------------------------------------------ */
static void s_PutByte(uint16_t d)
{
    while (USART_GetFlagStatus(USART3, USART_FLAG_TXE) == RESET)
    {
        /* 等 TX 空 */
    }
    USART_SendData(USART3, d);
}

void TJC_UART_Init(uint32_t baud)
{
    GPIO_InitTypeDef  GPIO_InitStructure;
    USART_InitTypeDef USART_InitStructure;
    NVIC_InitTypeDef  NVIC_InitStructure;

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOB | RCC_APB2Periph_AFIO, ENABLE);
    RCC_APB1PeriphClockCmd(RCC_APB1Periph_USART3, ENABLE);

    /* PB10 = USART3_TX，复用推挽 */
    GPIO_InitStructure.GPIO_Pin   = GPIO_Pin_10;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_InitStructure.GPIO_Mode  = GPIO_Mode_AF_PP;
    GPIO_Init(GPIOB, &GPIO_InitStructure);
    /* PB11 = USART3_RX，浮空输入 */
    GPIO_InitStructure.GPIO_Pin  = GPIO_Pin_11;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    GPIO_Init(GPIOB, &GPIO_InitStructure);

    USART_DeInit(USART3);
    USART_InitStructure.USART_BaudRate            = baud;
    USART_InitStructure.USART_WordLength          = USART_WordLength_8b;
    USART_InitStructure.USART_StopBits            = USART_StopBits_1;
    USART_InitStructure.USART_Parity              = USART_Parity_No;
    USART_InitStructure.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
    USART_InitStructure.USART_Mode                = USART_Mode_Rx | USART_Mode_Tx;
    USART_Init(USART3, &USART_InitStructure);

    NVIC_InitStructure.NVIC_IRQChannel                   = USART3_IRQn;
    NVIC_InitStructure.NVIC_IRQChannelPreemptionPriority = 2u;
    NVIC_InitStructure.NVIC_IRQChannelSubPriority        = 2u;
    NVIC_InitStructure.NVIC_IRQChannelCmd                = ENABLE;
    NVIC_Init(&NVIC_InitStructure);

    USART_ITConfig(USART3, USART_IT_RXNE, ENABLE);
    USART_Cmd(USART3, ENABLE);
}

/* 发送整条指令文本并自动补 FF FF FF 结尾，发完等 TC 才返回 */
void TJC_SendStr(const char *cmd)
{
    uint8_t i;

    while (*cmd != '\0')
    {
        s_PutByte((uint16_t)(uint8_t)(*cmd));
        cmd++;
    }
    for (i = 0u; i < 3u; i++)            /* 指令结尾 FF FF FF */
    {
        s_PutByte(0xFFu);
    }
    while (USART_GetFlagStatus(USART3, USART_FLAG_TC) == RESET)
    {
        /* 等最后一字节移出 */
    }
}

uint16_t TJC_UART_Pop(uint8_t *b)
{
    if (s_rx_tail == s_rx_head)
        return 0u;
    *b = s_rx[s_rx_tail];
    s_rx_tail = (uint16_t)((s_rx_tail + 1u) % TJC_RX_BUF_SIZE);
    return 1u;
}

/* RXNE 中断：收到的字节压入环形缓冲，缓冲满则丢最新字节 */
void USART3_IRQHandler(void)
{
    if (USART_GetITStatus(USART3, USART_IT_RXNE) != RESET)
    {
        uint16_t next = (uint16_t)((s_rx_head + 1u) % TJC_RX_BUF_SIZE);
        uint8_t  d    = (uint8_t)USART_ReceiveData(USART3);

        if (next != s_rx_tail)           /* 满：丢最新字节保旧数据 */
        {
            s_rx[s_rx_head] = d;
            s_rx_head = next;
        }
    }
}
```

### 5.3 `tjc_pages.h`

```c
#ifndef __TJC_PAGES_H
#define __TJC_PAGES_H

/* TJC pages module (business layer) - 接替 lcd_pages.c。
 * 接口语义与 LCD_PAGES 一致：参数 RAM 镜像 + IsHome 闸门 + Process 按键。
 * 差异：后端是"发文本指令"，推送策略是"确认值变化才发 + 进页全量推"。 */
#include "key.h"  /* key_code_t */

typedef enum
{
    TJC_PARAM_GATE_MAX = 0,   /* 上限位，4 位十进制（同旧 LCD_PARAM_GATE_MAX） */
    TJC_PARAM_STALL_010A,     /* 堵转阈值 0.1A */
    TJC_PARAM_COUNT
} tjc_param_t;

void     TJC_Init(void);                     /* USART3 初始化 + 推 main 页 */
void     TJC_Tick(void);                     /* 10ms tick：RX 字节 → 行解析 */
void     TJC_PAGES_Process(key_code_t key);  /* 物理按键语义同 LCD_PAGES_Process */
void     TJC_PAGES_Refresh(void);            /* 主循环每圈：变化才发 */
uint8_t  TJC_PAGES_IsHome(void);             /* 1 = 当前 main 页（电机按键闸门） */
uint16_t TJC_PAGES_GetParam(tjc_param_t p);
void     TJC_PAGES_SetParam(tjc_param_t p, uint16_t v);

#endif /* __TJC_PAGES_H */
```

### 5.4 `tjc_pages.c`

```c
/* ===========================================================================
 * TJC pages module - qibiji_zxl (business layer, round 3)
 * 依赖（均已存在于工程）：dcmotor / dcmotor_param / adc / gate_io /
 *                         gprs_at / gprs_config / app_info / key / tjc_uart。
 * 防回环：MCU 切页发 "page x"；屏任何来源切页都会发 "PGn" 上报，
 *         MCU 收到只记账 + 全量推该页，绝不回发 page。
 * 屏端图片 ID 依赖：zSig_0..zSig_4 五张图连续导入且放在图片库最后，
 *         基址 TJC_PIC_SIG0 按实际分配修改，改动图片库后必须同步。
 * 中文约定（同 lcd_pages.c 现状）：文件编码 UTF-8，屏显文本一律
 *         \x 十六进制 GB2312 字节转义，字符串里不直接写中文。C90。 */
#include "tjc_pages.h"
#include "tjc_uart.h"
#include "dcmotor.h"
#include "dcmotor_param.h"
#include "adc.h"
#include "gate_io.h"
#include "gprs_at.h"
#include "gprs_config.h"
#include "app_info.h"
#include <string.h>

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

/* --------------------- 参数 RAM 镜像（语义同 lcd_pages） ------------------ */
static uint16_t       s_param[TJC_PARAM_COUNT] = { 2000u, 300u };
static const uint16_t s_param_max[TJC_PARAM_COUNT] = { 9999u, 999u };

/* --------------- zSig 信号帧图基址（按图片库实际分配修改！） -------------- */
#define TJC_PIC_SIG0   40u          /* zSig_0 的图片 ID，5 张连续 40..44 */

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
/* 0 未校准(灰 33840) 1 校准中(红 63488) 2 已校准(绿 11886) —— 已实测口径 */
static uint8_t s_CalState(void)
{
    if (DCMOTOR_IsCalibrating()) return 1u;
    if (DCMOTOR_IsCalibrated())  return 2u;
    return 0u;
}

/* 回发 set.tCal 的 txt+pco（三态彩字：灰/红/绿，实测指令口径） */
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

void TJC_PAGES_SetParam(tjc_param_t p, uint16_t v)
{
    if (p >= TJC_PARAM_COUNT)
        return;
    if (v > s_param_max[p])
        v = s_param_max[p];              /* 钳位在 MCU，屏端只输入 */
    s_param[p] = v;
}

/* 初始化 USART3 并推送 main 页（屏未就绪收不到也无碍，靠上电 PG0 兜底） */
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
        if (b == (uint8_t)'\n')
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

/* 物理按键：语义与 LCD_PAGES_Process 一致（SET 上一页 / CANCEL 下一页 /
 * STOP 回首页；首页的 UP/DOWN/STOP 控电机仍由 main.c 经 IsHome 闸门处理） */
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
```

### 5.5 main.c 挂接点（共四处）

1. `LCD12864_Init()` → `TJC_Init()`（含 USART3 初始化），main.c:84；同步删去 `LCD_BACKLIGHT_Init()`（TJC 无背光控制线）与 `LCD_PAGES_Init()`，main.c:85-86
2. 10ms tick 分支加 `TJC_Tick()`（RX 字节进行缓冲），main.c:116 附近；`LCD_BACKLIGHT_Tick()` 一并移除
3. main.c:53 `LCD_PAGES_Process(key)` → `TJC_PAGES_Process(key)`；main.c:57 `LCD_PAGES_IsHome()` → `TJC_PAGES_IsHome()`；main.c:130-136 的 `LCD_PAGES_GetParam/SetParam(AUTO_FLAG)` 消费逻辑删除（校准改走屏上 bCal→W2 通路），`LCD_PAGES_Refresh()` → `TJC_PAGES_Refresh()`
4. Keil 工程：新增 TJC 组（tjc_uart.c、tjc_pages.c），移除 LCD12864 组（旧目录先留着不删，跑稳再清理）

### 5.6 LCD ↔ TJC 函数对照表（按功能）

> 左列 = qibiji_zxl 现状（`lcd12864.c` 驱动层 + `lcd_pages.c` 业务层），右列 = 本方案落盘后的 TJC 侧。驱动层/业务层两层结构两代屏一致。

**驱动层（lcd12864.c ↔ tjc_uart.c）**

| 功能 | LCD12864 侧 | TJC 侧 | 说明 |
| --- | --- | --- | --- |
| 硬件初始化 | `LCD12864_Init()` | `TJC_UART_Init()` | GPIO 位翻转时序 → USART3 115200 |
| 输出字节 | （`s_SendByte` 位翻转，lcd12864.c 内部） | `s_PutByte()`（tjc_uart.c 内部） | 逐字节等待外设就绪的思路相同，介质不同 |
| 清屏 | `LCD12864_Clear()` / `LCD12864_ClearGDRAM()` / `LCD12864_FillBlock()` | **无对应函数** | 屏自持页面，切页即整屏更换，MCU 永不清屏 |
| 显示文本 | `LCD12864_ShowString()` / `LCD12864_ShowHanzi()` | **无**（由业务层指令替代） | MCU 不再管"字写到哪"，只发 `ctrl.txt=` |
| 绘图（GDRAM 位图） | `LCD12864_DrawRow()` / `LCD12864_DrawStrip()` | **无对应函数** | 进度条/信号格都改成控件，MCU 只发数值 |
| 背光开关 | `LCD12864_SetBacklight()` | 无专用函数，可用 `TJC_SendStr("dim=0")` 替代 | TJC 无背光控制线，但固件支持 `dim=0~100` 亮度指令（dim=0 背光灭、触摸仍正常响应）；超时熄屏如需保留，由 MCU 统计无操作后发 `dim=0`、收到触摸上报后发 `dim=100` 恢复。`dims` 为上电默认亮度（写 flash，勿设 0） |
| 中断 | 无（纯发不收） | `USART3_IRQHandler()` | TJC 双向通信新增的 RX 通路 |

**业务层（lcd_pages.c ↔ tjc_pages.c）**

| 功能 | LCD12864 侧 | TJC 侧 | 说明 |
| --- | --- | --- | --- |
| 模块初始化 | `LCD_PAGES_Init()` | `TJC_Init()` | TJC 版多干一件事：推一次 main 页 |
| 数字→ASCII 工具 | `s_RowClear()` / `s_BytesCopy()`（行缓冲搬运） | `s_U16ToDec()` / `s_ParseU16()` | 从"填行缓冲"换成"拼指令 / 解析上行" |
| 发文本 | `s_DrawLeftString()`（写行缓冲） | `s_SendCtrlTxt()` | 写 GDRAM 行 → 发 `ctrl.txt="..."` |
| 发数值 | `s_FormatSetRow()`（数值拼进文本行） | `s_SendAttrU16()` / `s_SendCtrlU16()` | 文本数字 → 独立数字控件属性 |
| 状态判据 | lcd_pages 内 positionState 判据 | `s_StateIndex()` | 全开/全关优先于方向的逻辑保持一致 |
| 校准状态显示 | `LCD_PARAM_AUTO_FLAG` 双态（开/关） | `s_CalState()` / `s_SendCalState()` | 双态开关 → 三态徽标（未/中/已），实测口径 |
| 进度条绘制 | `s_ProgressDraw()`（GDRAM 8 段位图） | 无函数（发 `jKaidu.val`） | 手画位图 → 控件自绘 |
| 顶部横幅 | `s_DrawTopZone()`（手做字模 + 反白条） | 无函数（屏端页签静态画好） | 整块职责移交屏端 |
| 整页绘制 | `s_DrawHomePage()` / `s_SetPageDrawAll()` / `s_DevPageDrawAll()` / `s_OpPageDrawAll()` / `s_DrawPage()` | `s_PushMain()` / `s_PushSet()` / `s_PushNet()` / `s_PushDev()` / `s_PushLimit()` / `s_PushPage()` | 一对一替换；重画像素 → 发属性指令 |
| 限位指示 | `s_OpPageHighlight()` / `s_OpPageClearBlocks()`（局部反白） | `s_PushLimit()`（发 zOpen/zClose 的 val） | 反白块 → 双态图 val 切换 |
| 配置页编辑 | `s_SetPageBrowseKey()` / `s_SetPageEditKey()` / `s_SetMoveCursor()` / `s_FlushSetRow()`（光标+编辑态+闪烁） | **无对应函数** | 触屏 keypad 输入 + W0/W1 上行，整套光标机制退役 |
| 页面加载回调 | 无（MCU 主动画） | `s_GotoPage()` + `s_HandleLine()` 的 PGn 分支 | 新增：屏切页要上报 PGn、MCU 收到才推数据 |
| 上行解析 | **无**（12864 单向显示） | `TJC_Tick()` / `s_HandleLine()` | 整个 RX 通路是新增职责 |
| 按键分发 | `LCD_PAGES_Process()` | `TJC_PAGES_Process()` | 语义一致（SET/CANCEL 翻页、STOP 回首页） |
| 周期刷新 | `LCD_PAGES_Refresh()`（行缓存比对 + 500ms 兜底重画） | `TJC_PAGES_Refresh()`（确认值变化才发 + 校准收尾复位） | 比对对象从"行文本"变成"确认值"；多出校准收尾职责 |
| 参数读写 | `LCD_PAGES_GetParam()` / `SetParam()` | `TJC_PAGES_GetParam()` / `SetParam()` | 语义一致；枚举少一项 `AUTO_FLAG` |
| 首页闸门 | `LCD_PAGES_IsHome()` | `TJC_PAGES_IsHome()` | 完全一致，main.c 调用处无缝替换 |


### 5.7 分阶段验收

1. init 末尾手工发 `page set` → 屏翻页 = TX 通
2. dev 页全量推送 = 静态数据上屏
3. main 页动态值上屏（全部来自确认层 Get 函数）
4. TJC 调试窗口模拟屏发 `W0=1500` → EEPROM 回读验证落盘 + 收到回显 `set.xMax.val=1500`
5. 点 bCal → 按钮变「校准中」、MCU 收 `W2=1` → 校准跑完 → 收到 `set.bCal.txt="启动校准"` + `set.vaCal.val=0`（收尾复位）；校准中再点按钮 → 无 `W2` 报文（屏端自锁生效）；电机运行中点 bCal → 立即收到复位回发（启动被拒撤销）

---

## 6. 遗留与风险

- `LCD_PAGES_GetParam` 的 RAM 参数语义（GATE_MAX/STALL_010A/AUTO_FLAG）必须原样保留，参数状态不进屏；AUTO_FLAG 消费模式见 main.c:130-133。
- 屏先上电时 `PG0` 可能早于串口初始化到达：收到即用，收不到按默认 main 页处理，不影响功能。
- 首页动态数据当前在 lcd_pages.c 的 PAGE_HOME 分支是静态占位，新屏控件位已按真实数据源留好；MCU 侧补发送逻辑待用户发话再动。
