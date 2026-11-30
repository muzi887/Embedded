# JSON 打印链路与内存池 realloc 解读

> 主题：一条 JSON 从"组包"到"打印"在内存池里走过的完整链路——cJSON 钩子、print 缓冲区、ensure 扩容、myrealloc 搬家，以及自测代码为什么这样设计。
> 行号均指本工程 `HARDWARE/cJSON/cJSON.c`（2026-11-26 实测），`mymalloc.c` 指 `HARDWARE/MALLOC/mymalloc.c`。

## 1. 全景调用链

```
【入口】cJSON_Print(item)                :1303
        cJSON_PrintUnformatted(item)     :1308
            │ 两个入口都转进同一个底层函数
            ▼
【print()】                              :1235
        ├─ hooks->allocate(256)          :1244  mymalloc 造起步缓冲区（256B）
        └─ print_value(item, buffer)     :1254  ← print() 调 print_value()，链条从这里展开
            ▼
【print_value()】按节点类型分发            :1419
        ├─ cJSON_Number → print_number   :1458
        ├─ cJSON_String → print_string   :1479
        ├─ cJSON_Array  → print_array    :1482
        └─ cJSON_Object → print_object   :1485
            ▼
【print_object / print_array】           :1771 / :1591
        └─ 对每个子节点再调 print_value   → 递归，直到叶子类型
```

注意：cJSON.c 里 `print_value` 出现三处——:1079 是前置声明、:1254 是 print() 里的真调用、:1419 是函数本体，看调用关系别被前两处声明绕进去。

## 2. 缓冲区从哪来：起步 256 字节

`print()` 开头的写死常量（cJSON.c:1237）：

```c
static const size_t default_buffer_size = 256;
buffer->buffer = (unsigned char*) hooks->allocate(default_buffer_size);  /* :1244 */
buffer->length  = default_buffer_size;                                    /* :1245 */
```

- 256 是上游 cJSON 作者选的"起步价"：小到不浪费、大到多数小 JSON 装得下；
- `cJSON_PrintBuffered(item, buf_size, ...)` 的起步大小由调用方传参，不走这个 256；
- 本工程自测走无参打印路径，起点固定 256。

## 3. 扩容守门员：ensure()

凡往缓冲区写内容，写之前必先调 `ensure(p, needed)`（:486）：空间够就直接返回写入位置；不够就扩容——

```c
newsize = needed * 2;                                        /* :533 需求量翻倍 */
if (p->hooks.reallocate != NULL)
    newbuffer = (unsigned char*)p->hooks.reallocate(p->buffer, newsize);  /* :539 */
else
    newbuffer = (unsigned char*)p->hooks.allocate(newsize);  /* :552 手动搬家备胎 */
```

- **翻倍策略**：新尺寸 = 所需量 ×2，摊薄扩容次数，N 次扩容总代价 O(输出长度)；
- **:539 是 realloc 的唯一触发点**：`hooks.reallocate` 非空走钩子（本工程挂的是 myrealloc）；否则走 else 手动"分配→memcpy→释放"（给没有 realloc 的环境留的备胎）；
- 调用者共 16 处，全在**打印侧**（print_string :636、print_number :1431~、print_object :1784~、print_array :1864 等），每处的模式都一样：**先 ensure 拿到空间，再动手写**；解析侧（cJSON_Parse）不碰 ensure。

## 4. 钩子：cJSON 怎么接到内存池上

`cJSON_Init` 把池函数注册进钩子表（cJSON.c:215~237）：

```c
global_hooks.allocate   = mymalloc;
global_hooks.deallocate = myfree;
global_hooks.reallocate = myrealloc;
```

cJSON 不规定内存从哪来，三个函数指针交给使用者——所以 :539 那行"实际执行的是 myrealloc"，内存池的搬家三步就是从这里被踩到的。

## 5. mymalloc 与 myrealloc 的分工

| | mymalloc | myrealloc |
| --- | --- | --- |
| 输入 | 字节数 | 旧地址 + 新字节数 |
| 池内动作 | 找 1 块空块 | 新块 + 拷贝 + 释放旧块（3 步） |
| 返回内容 | 残留值 | 前 size 字节为旧内容 |
| 失败 | 返回 NULL | 返回 NULL，旧块完好（失败发生在分配步，拷贝/释放未执行） |

myrealloc 的契约是照 cJSON 用法裁剪的：**ptr 非 NULL 且为池内地址**——cJSON 的路径天然满足（ensure :491 先挡住 buffer==NULL，buffer 最初必由 allocate 产生）。因此 `myrealloc(NULL, n)` 这类标准 realloc 分支没有实现，也不需要实现。

拷贝行的两个细节（mymalloc.c myrealloc 内）：

```c
mymemcpy((void *)((u32)s_pool + offset), ptr, size);
```

- `(u32)s_pool + offset`：offset 是池内偏移，加基址换算真实地址；先转整数再相加是因为 armcc 下 `void*` 不能做指针算术；
- 拷贝长度是 **size（新尺寸）**而非旧块长度——扩容时会越界读旧块尾部的池内残留值。无害的前提是 cJSON 拿到新块后马上覆盖尾部，这是"够用"而非标准 realloc 的 `min(旧长,新长)` 语义。

## 6. 自测代码的设计动机（main.c ①②③ 段）

自测每一项都在验一条确定性的失败/成功路径：

- **① 分配/写满/读回**（`mymalloc(100)`，写 `p1[i]=i` 再读回）：分配是好的；
- **free/reuse**（myfree 后再申请同尺寸拿回同一地址）：释放真的生效，且 free 不擦内容；
- **超池请求**（`mymalloc(MEM1_MAX_SIZE + 1)` → NULL）：池满走"干净失败"，调用方能判 NULL 兜底，不野指针；
- **② realloc 指纹验证**（`p1 = myrealloc(p2, 300)` 后 `p1[99] == 99`）：300 没有出处，唯一要求"比旧块 100 大、比池小"；p2 复用 p1 释放的块，残留 0~99，搬家后第 100 字节仍为 99，证明"数据跟着搬过来了"。若实现有误（忘拷贝/拷贝长度错/返回已释放地址），此处 FAIL；
- **③ 填充字段逼出 realloc**（`for (i = 0; i < 60; i++)` 添加 `pad00~pad59`，每项约 40B ≈ 2400B）：只有 deviceKey/productKey 时输出 40B 左右，256B 起步缓冲区装得下，ensure 一次不触发、realloc 形同虚设。塞 60 个配重把输出撑到 2.4KB，打印缓冲区被迫连续翻倍扩容数次，myrealloc 的完整三步实机踩一遍；解析回读确认扩容搬家的数据没坏。

## 7. 与工程其它部分的关联

- 池本体见《叶子模块重构.md》§2：10KB 定长块池、320 块、u16 管理表、表尾向前分配；
- `myrealloc` 的 4 行钩子补丁与 cJSON 内存接入见《叶子模块重构.md》§cJSON 部分；
- 生产路径：gprs_rx.c 收到平台 MQTT 回包 → cJSON_Parse 解析（malloc 侧）；组包上报走 cJSON_Print（ensure/realloc 侧）——两条路径都压在这块 10KB 池上。
