# TJC 当前逻辑说明与流程图

> 本文只描述**现在代码怎么跑**，不含改造建议。
> 对应代码：`qibiji_zxl/HARDWARE/TJC/tjc_pages.c`、`tjc_uart.c`、`USER/main.c`。
> 与旧屏的对照见 `TJC介绍与数据流及LCD对比.md`，屏端工程细节见 `TJC设计文件.md`。

## 0. 一句话总览

屏端负责“页面 + 触摸 + 页面加载上报”，MCU 负责“确认值 + 参数 + 状态权威”；两边通过 USART3 用 ASCII 文本互相递话：

- **下行**：MCU 发 `控件名.属性=值`，每条以 `FF FF FF` 结尾，改的是屏内 RAM。
- **上行**：屏端事件脚本用 `printh` 发 `PGn` / `W0=` / `W1=` / `W2=1`，每条以 `\r\n` 结尾。

## 1. 分层结构

```mermaid
flowchart LR
    subgraph MCU["MCU（qibiji_zxl）"]
        MAIN["while(1) 主循环<br/>10ms 节拍 + 每圈刷新"]
        PAGES["tjc_pages.c 业务层<br/>TJC_Tick / Refresh / Process"]
        UART["tjc_uart.c 串口层<br/>TX 阻塞补 FF FF FF<br/>RX 中断 + 128B 环形缓冲"]
        MAIN --> PAGES
        PAGES --> UART
    end

    subgraph TJC["TJC4827T143（SoC）"]
        PARSER["指令解析器<br/>按 FF FF FF 切帧"]
        PE["页面引擎<br/>page 命令"]
        EV["事件解释器<br/>触摸 / 页面加载"]
        RAM["SRAM<br/>控件当前值 + vaCal 等全局变量"]
        FLASH["Flash<br/>页面定义 / 默认值 / 图片 / 字库"]
        GFX["图形引擎<br/>局部重绘"]
        PARSER --> RAM
        PE -- "载入默认值" --> RAM
        FLASH -- "读页面模板" --> PE
        EV --> RAM
        RAM --> GFX
    end

    UART -- "USART3 115200<br/>PB10=TX / PB11=RX" --> PARSER
    EV -- "printh 上报" --> UART
```

关键点：

- 屏的 **Flash 只在下载工程时写**，存的是模板和默认值；
- 运行中的控件当前值在 **SRAM**，MCU 的串口指令只改 SRAM；
- 切页时页面引擎从 Flash 载入默认值，会覆盖 SRAM 里的当前值——这是“进页必须全量推送”的根本原因。

## 2. 上电与首次对齐

```mermaid
sequenceDiagram
    participant MCU
    participant TJC
    Note over MCU: TJC_Init()
    MCU->>TJC: 初始化 USART3 115200
    MCU->>TJC: 全量推 main（屏可能未就绪，可能丢失）
    Note over TJC: 屏上电，加载 main 页
    TJC->>MCU: PG0（页面加载事件）
    MCU->>TJC: 全量推 main（兜底对齐）
```

说明：

- `TJC_Init()` 在 `ADC1_Init / GATEIO_Init / DCMOTOR_Init` 之前执行，第一次推送读到的多是不确定值；
- 屏上电加载 main 页后会主动发 `PG0`，MCU 收到再全量推一遍，覆盖掉第一次的无效值；
- 所以“第一次推送丢失/不准”不影响最终显示。

## 3. 主循环里的 TJC 位置

```mermaid
flowchart TB
    LOOP["while(1)"] --> WDG["WDG_Feed()"]
    WDG --> TICK{"Tick_10ms_Take()"}
    TICK -- "是" --> T1["KEY_Tick()"]
    T1 --> T2["TJC_Tick()<br/>收字节 → 切行 → 分发"]
    T2 --> T3["ADC_Tick / GATEIO_Tick<br/>DCMOTOR_Tick / LED_Tick"]
    TICK -- "否" --> KEY["KEY_Pop() → APP_DispatchKey()<br/>物理按键"]
    T3 --> KEY
    KEY --> REF["TJC_PAGES_Refresh()<br/>当前页变化才发"]
    REF --> MOT["DCMOTOR_Process()"]
    MOT --> NET["GPRS / 网络 / 上报调度"]
    NET --> LOOP
```

- `TJC_Tick()`：每 10ms 一次，只负责收上行报文；
- `TJC_PAGES_Refresh()`：每圈一次，负责下行刷新；
- 两者解耦：收报文不依赖当前页，发数据才看当前页。

## 4. 上行报文处理（屏 → MCU）

```mermaid
flowchart TD
    RX["USART3 RX 中断"] --> BUF["128B 环形缓冲"]
    BUF --> TICK["TJC_Tick() 每 10ms"]
    TICK --> LINE["拼行：CR 跳过，LF 结束<br/>超过 23B 丢弃重同步"]
    LINE --> Q{"整行内容"}

    Q -- "PG0~PG4" --> P1["记 s_page<br/>s_PushPage() 全量推该页<br/>绝不回发 page"]
    Q -- "W0=数值" --> P2["钳位 ≤9999 → RAM<br/>保存 EEPROM<br/>回显 set.xMax"]
    Q -- "W1=数值" --> P3["钳位 ≤999<br/>保存 EEPROM（0.1A→mA）<br/>ADC_SetStallThresholdMa<br/>回显 set.xStall"]
    Q -- "W2=1" --> P4["DCMOTOR_StartCalibration()"]
    Q -- "其它" --> P9["忽略"]

    P4 --> P5{"启动成功?"}
    P5 -- "否" --> P6["回发 vaCal=0<br/>bCal.txt=启动校准"]
    P5 -- "是" --> P7["进入校准中<br/>收尾由 Refresh 负责"]
```

要点：

- `PGn` 是**页面加载事件**触发的，不是轮询来的；收到只记账 + 全量推，不回发 `page`，避免回环；
- `W0/W1` 的钳位在 MCU 侧，屏端只负责输入；
- `W2` 没有取消语义，校准期间屏端用 `vaCal` 自锁；
- 上行没有 ACK，MCU 也不回确认，只有 `W0/W1` 会回显钳位后的值。

## 5. 切页的两条通道与防回环

```mermaid
flowchart LR
    subgraph PHYS["物理按键通道"]
        K1["KEY_Tick → KEY_Pop"] --> K2["APP_DispatchKey"]
        K2 --> K3["TJC_PAGES_Process<br/>SET 上一页 / CANCEL 下一页 / STOP 回 main"]
        K3 --> K4["s_GotoPage() 发 page x"]
    end

    subgraph TOUCH["触摸页签通道"]
        T1["屏端 page xxx"] --> T2["屏加载新页"]
    end

    K4 --> T2
    T2 --> PG["页面加载事件<br/>printh PGn"]
    PG --> M["MCU 记 s_page<br/>s_PushPage() 全量推"]
    M -. "绝不回发 page" .-> T2
```

两条通道最终都汇合到 `PGn → 全量推送`：

- 物理按键：MCU 主动发 `page x`，屏加载后回 `PGn`；
- 触摸页签：屏自己翻页，回 `PGn`，MCU 只记账；
- 首页的 UP/DOWN/STOP 仍由 `main.c` 经 `TJC_PAGES_IsHome()` 闸门控制电机。

## 6. 稳态刷新（MCU → 屏）

```mermaid
flowchart TD
    R["TJC_PAGES_Refresh() 每圈"] --> CAL["校准收尾<br/>任何页都执行"]
    CAL --> SW{"当前页 s_page"}

    SW -- "main" --> M1["电流 / 电压 / 开度 / 状态<br/>各自 static 缓存比对<br/>变了才发"]
    SW -- "set" --> M2["只比对校准态<br/>xMax / xStall 不刷（防覆盖输入）"]
    SW -- "net" --> M3["信号档位 / 在线 / ICCID<br/>按档位或字符串比对"]
    SW -- "limit" --> M4["上/下限位合成状态比对"]
    SW -- "dev" --> M5["静态页，不刷"]
```

细节：

- 每个量一个 `static` 缓存，初值 `0xFFFF / 0xFF`，保证上电后第一圈强制同步一次；
- `main` 页开度变化会同时发 `main.nKaidu` 和 `main.jKaidu`；
- `net` 页 RSSI 比的是**信号格档位**，不是原始值，避免小幅抖动刷屏；
- 校准收尾不受当前页限制：检测到“校准中 → 非校准中”，就复位 `set.bCal` 文字和 `set.vaCal`。

## 7. 五个页面

| 页面 | 页号 | 内容 | 进页全量 | 稳态刷新 |
| --- | --- | --- | --- | --- |
| main | PG0 | 电流、电压、开度、状态字（颜色） | 是 | 变化才发 |
| set | PG1 | 上限位、堵转阈值、校准状态 | 是 | 只刷校准态 |
| net | PG2 | 信号格、CSQ、在线/离线、ICCID | 是 | 变化才发 |
| dev | PG3 | 设备号、固件版本、OTA 状态 | 是 | 不刷（静态） |
| limit | PG4 | 上/下限位双态图 | 是 | 变化才发 |

## 8. 存储分层与参数链路

```mermaid
flowchart LR
    FLASH["屏 Flash<br/>页面 / 默认值 / 图片 / 字库"] -- "切页载入默认值" --> SRAM["屏 SRAM<br/>控件当前值 / vaCal"]
    MCU["MCU 串口指令"] -- "改属性（只写 RAM）" --> SRAM
    SRAM -- "掉电清空" --> DEF["回到 Flash 默认值"]

    MCU -- "W0 / W1 参数" --> EE["MCU 板 AT24CXX EEPROM"]
    EE -- "上电 dcmotor_param_load" --> G["g_gate_maxheight<br/>g_motor_warning_curr_upper"]
    G -. "现状：未回灌 s_param" .-> SRAM
```

要点：

- 串口指令**不写屏的 Flash**，所以不存在 Flash 磨损；
- 屏重启/切页后当前值回到默认，必须由 MCU 重新推；
- 参数真正落盘在 **MCU 板的 AT24CXX EEPROM**，不是屏里；
- 现状缺陷：`s_param` 初值是写死的 `{2000, 300}`，上电没有从 `g_gate_maxheight / g_motor_warning_curr_upper` 回灌，所以 EEPROM 改了值后，set 页仍显示默认值，直到用户重新输入。

## 9. 校准时序

```mermaid
sequenceDiagram
    participant U as 用户
    participant T as TJC
    participant M as MCU
    participant D as DCMOTOR

    U->>T: 按 bCal
    T->>T: vaCal=1，bCal.txt=校准中
    T->>M: W2=1
    M->>D: DCMOTOR_StartCalibration()

    alt 被拒（非 STOP / ADC 未就绪）
        M->>T: vaCal=0，bCal.txt=启动校准
    else 启动成功
        M->>T: set.tCal.txt=校准中，pco=红
        D-->>M: 校准结束
        M->>T: bCal.txt=启动校准，vaCal=0
        M->>T: set.tCal 显示已校准 / 未校准
    end
```

- 屏端按下是“乐观置位”：先把按钮变成“校准中”并自锁；
- 启动被拒时由 MCU 当场撤销，按钮恢复；
- 正常结束由 `TJC_PAGES_Refresh()` 的收尾逻辑复位屏侧影子。

## 10. 当前实现的边界

| 项 | 现状 |
| --- | --- |
| 发送方式 | 阻塞忙等，切页全量约 11.6ms |
| 刷新范围 | 只刷当前页；静态 dev 页仅进页推一次 |
| 定时推送 | 无；只有“进页全量 + 稳态变化才发” |
| 可靠性 | 无 ACK、无重传；丢帧靠下次变化或 `PGn` 全量恢复 |
| 参数恢复 | `s_param` 上电不从 EEPROM 回读 |
| 初始化顺序 | `TJC_Init()` 早于 ADC/GATEIO/DCMOTOR，首次推送值不确定，靠 `PG0` 覆盖 |
| 防回环 | MCU 收到 `PGn` 只记账 + 推数据，绝不回发 `page` |
| 控件作用域 | 默认局部，跨页写会报 `1A`；只有 `vaCal` 是全局 |
