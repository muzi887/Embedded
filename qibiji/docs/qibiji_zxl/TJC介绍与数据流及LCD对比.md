# TJC 串口屏介绍、在 qibiji_zxl 中的数据流及与 LCD12864 的对比

> 设计与代码见 `TJC设计文件.md`（控件清单/事件代码/协议/MCU 参考代码），视觉稿见 `TJC4827T143页面设计.html`。
> 对照的旧屏数据流见 `LCD12864介绍与数据流.md`。

---

## 1. 它是什么

TJC4827T143 是陶晶驰的 **480×272 串口屏**，屏内不是 ST7920 那种纯逻辑控制器，而是**一整颗 SoC（片上系统）**：CPU 核心 + SRAM + Flash + LCD 控制器 + 触摸 ADC + UART 全在一颗芯片上，跑着陶晶驰的固件解释器。

它"思考"的方式：USART HMI 编辑器里搭的页面、写的触摸事件代码，编译后被变成**字节码包**（图片 + 字库 + 页面描述 + 事件脚本）通过下载写进屏的 Flash。运行时固件逐块解释执行：

- **串口指令解析**：UART 收到字节流按 FF FF FF 切成指令，查「页面 → 控件名」改属性（报错码 1A=变量名无效、1B=页面无效就是这层发的）。
- **事件解释器**：触摸/定时器/页面加载触发事件字节码执行——bCal 按钮能独立发 `W2=1`，就是小半个程序跑在屏上。
- **页面引擎 + 触摸采样**：维护控件表（坐标/颜色/vscope），电阻屏 ADC 扫坐标命中控件矩形触发事件；内置 keypad 键盘页由输入控件的「弹出键盘」属性自动调度。
- **图形引擎**：控件变量变化只重绘那块"脏区域"——发 `main.nCur.val=16` 只重画 100×48 像素，不闪屏。

一句话：**12864 的 ST7920 是"放映员"，每帧画面都要 MCU 亲口念给它；TJC 是"带剧本的小剧场"，MCU 只递纸条，翻页、道具、现场互动它自己完成。**

## 2. 项目中的数据流（规划态，待 MCU 侧代码落盘）

### 2.1 总览

```
传感器/执行器          确认层（五道过滤，全部在 MCU 内）              对外取值接口（确认值）
────────────          ─────────────────────────────                ─────────────────
电流采样 ────────→  链路自检 → 零点跟踪 → 25点滑窗(500ms)  ──→  ADC_GetCurrentMa()  ─┐
电池电压 ────────→  ADC 慢路径(500ms 才更新)               ──→  ADC_GetBatMv()      ─┤
堵转判定 ────────→  超阈值连续 10 槽(200ms) 才置标志        ──→  ADC_PopStall()      ─┤
限位开关 ────────→  GATEIO 连续2拍去抖 + DCMOTOR 方向锁存  ──→  GATEIO_IsOpen/CloseLimit ─┤→ TJC_PAGES_Refresh()
编码器   ────────→  DCMOTOR 开度判据                       ──→  (kaidu 计算)         ─┤   (主循环每圈)
4G 链路  ────────→  LINKA 引脚上/下沿独立去抖              ──→  gprs_is_ready()/rssi/iccid ┘
校准状态 ────────→  DCMOTOR_IsCalibrating/IsCalibrated 三态 ──→ (校准行专用)          ─┘
                                                │
        ┌───────────────────────────────────────┤ 主循环 TJC_PAGES_Refresh()
        │                                       ▼ 变化才发
   USART3 TX (PB10) ──→ TJC 屏：指令解析 → 改控件属性 → 图形引擎局部重绘
   USART3 RX (PB11) ←── TJC 屏：触摸事件 → 屏侧脚本(printh) ──→ "W0=…/W1=…/W2=…/PGn"
                                                │
                                                ▼
        MCU RX 解析（tjc_uart）→ SetParam+EEPROM 落盘 / StartCalibration / 记页号+全量推该页
```

### 2.2 三条通路（对照 12864 的三条）

**通路 A：触屏输入（新增，与物理按键并行）**

```
手指点 bCal → 屏端事件脚本 vaCal 切换 + printh "W2=1\r\n"
  → USART3 RX → MCU 行解析 → DCMOTOR_StartCalibration()（守门条件不变）
点 xMax → 屏弹 keypad 输入 → OK 回传 → 屏脚本发 "W0=1500\r\n"
  → MCU SetParam(GATE_MAX) + EEPROM 落盘（钳位在 MCU 把守）→ 回发显示值
页签点击 → 屏端 `page xxx` 翻页 → 页面加载事件发 "PGn\r\n"
  → MCU 记页号 + 全量推送该页（不回发 page，防回环）
```

物理按键路径原样保留：KEY_Tick → LCD_PAGES_Process 换成 TJC_PAGES_Process，按键语义（SET/CANCEL 翻页、STOP 回首页、首页 UP/DOWN/STOP 控电机）不变。

**通路 B：动态刷新（输出，主循环轮询）**

```
while(1): TJC_Tick()（RX 字节进缓冲）
          …
          TJC_PAGES_Refresh()：读确认层 Get 函数
            ADC_GetCurrentMa()/GetBatMv()
            GATEIO_IsOpenLimit()/IsCloseLimit()
            gprs_get_rssi()/is_ready()/get_iccid()
            DCMOTOR_IsCalibrating()/IsCalibrated()
          → 与静态缓存比对，变了才 tjc_send("main.nCur.val=…")
          → 屏只重绘脏区域
```

关键性质：**屏上显示的值 = 确认层输出 = 记录/上送平台的值**，三方同源。12864 时代手动实现的行缓存比对和 500ms 兜底刷新，在这里退化为简单的「变化才发」比对（屏自己维持画面，不需要兜底重画；可选保留一个低频心跳证明链路活着）。

**通路 C：参数与校准（双向，权威在 MCU）**

```
屏（set 页）                MCU（权威）                    EEPROM
──────────                ──────────                    ──────
W0=1500  ──────────────→ SetParam(GATE_MAX)+落盘 ─────────→ AT24CXX
W1=300   ──────────────→ SetParam(STALL_010A)+落盘 ───────→ AT24CXX
W2=1     ──────────────→ DCMOTOR_StartCalibration()
校准中   ←────────────── set.tCal.txt="校准中"+pco=63488
校准结束 ←────────────── txt="已校准"+pco=11886
                          + set.bCal.txt="启动校准" + set.vaCal.val=0   ← 复位屏侧影子
```

`LCD_PAGES_GetParam/SetParam` 的 RAM 参数语义原样保留（AUTO_FLAG 消费模式不变，main.c:130-133 同款逻辑迁入 TJC_PAGES）。

### 2.3 上电时序注意

屏可能先于 MCU 就绪，`PG0` 在串口初始化完成前就到达：**收到即用、收不到按默认 main 页处理**，不影响功能。

## 3. 与 LCD12864 的对比

### 3.1 硬件与分工

| 维度 | LCD12864（ST7920） | TJC4827T143 |
| --- | --- | --- |
| 屏内大脑 | 纯逻辑控制器，查表执行固定指令 | SoC + 固件解释器，解释执行页面/事件字节码 |
| 接口 | 3 线串行时序（CS/SID/SCLK = PE3/PE4/PE5）+ PA0 背光，**非 UART** | 标准 UART 115200，**独占 USART3**（PB10/PB11） |
| 占用资源 | 4 个 GPIO + CPU 阻塞翻转 | 1 个 USART + 中断/DMA 后台收发 |
| 谁画屏 | MCU 逐行画（内容/位置/字模全 MCU 管） | 屏自持页面，MCU 只发变化的值 |
| 刷新机制 | 行 RAM 缓存比对 + 500ms 兜底刷新 | 脏区域局部重绘，屏自动维护画面 |
| 交互 | 5 个物理按键 | 电阻触屏 + 物理按键并行 |
| 显示能力 | 4 行文本（GB2312 字库）+ GDRAM 位图（8 段进度条） | 全彩图片、任意字体字号、进度条、双态图、弹出键盘 |
| 中文 | 发 GB2312 编码查 CGROM 字库 | 一样是编码查字库（GB2312/GBK），**源文件转 UTF-8 必乱码**——同源的坑 |

### 3.2 数据流形态对比

| 环节 | 12864 | TJC |
| --- | --- | --- |
| 输入 | 仅物理按键 → LCD_PAGES_Process | 触屏事件（屏端脚本发 W0/W1/W2）+ PGn 上报 + 物理按键，两通道并行 |
| 参数下发 | 按键+光标编辑 → SetParam（RAM） | 屏 keypad 输入 → ASCII 行 → SetParam + EEPROM（校验仍在 MCU） |
| 校准触发 | set 页 AUTO_FLAG 置位 → 主循环消费 | bCal → W2=1 → StartCalibration（守门条件同）；收尾须复位屏侧 vaCal/bCal.txt |
| 状态显示 | 文本行反白/三态字 | 彩字徽标、双态图、信号格分档 |
| 页面切换 | MCU 状态机内部变量 + 重画 | 屏端 `page` 命令 / 触屏页签 → PGn 回报，MCU 只记账 |
| 上行带宽 | 无（屏不会说话） | 稀疏 ASCII 行（只在人操作时产生） |
| 确认层 | 完整（GATEIO 去抖+锁存、ADC 五关、GPRS 非对称去抖） | **原封不动复用**——这是换屏不动采集/决策层的根本原因 |

### 3.3 迁移得失清单

**得到**：显示能力跃升（图片/彩字/进度条/键盘）；MCU 画屏负担清零；配置页从「光标+按键步进」变成触屏直输；CCID 完整显示、限位状态远处可辨；页签化导航。

**付出**：多占一个 USART；引入屏端脚本这个新故障面（引号全角、GBK 编码、FF FF FF 结尾、vscope 局部/全局、图片 ID 稳定性）；调试面从串口助手扩展到 USART HMI 调试窗口 + SSCOM + 虚拟串口组合。

**不变**：确认层全部代码、DCMOTOR 决策层、EEPROM 语义、物理按键语义、参数权威在 MCU 的原则。
