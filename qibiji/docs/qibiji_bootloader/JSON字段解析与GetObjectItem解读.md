# JSON 字段解析与 GetObjectItem 解读

> 主题：cJSON 的**解析侧**——一段 JSON 文本怎么变成节点树、object 的字段怎么挂上链表、以及 `cJSON_GetObjectItem` 按名字取字段的完整过程。打印侧（Print/缓冲区/realloc）见《JSON打印链路与内存池realloc解读.md》。
> 行号均指本工程 `HARDWARE/cJSON/cJSON.c`（2026-11-26 实测）。

## 1. 全景调用链（解析侧）

```
【入口】cJSON_Parse(text)                        :1223
        cJSON_ParseWithLength(text, len)         :1228
            │ 都转进同一个底层函数
            ▼
cJSON_ParseWithLengthOpts(...)                   :1143
        ├─ cJSON_New_Item(hooks)                 :242   mymalloc 建根节点
        └─ parse_value(item, skip_utf8_bom(...)) :1168  跳过 BOM/空白后进入分发
            ▼
【parse_value()】按首字符分发                     :1364
        ├─ '"'  → parse_string                   :1397  字符串值
        ├─ '-'或'0'~'9' → parse_number           :1402  数字值
        ├─ '['  → parse_array                    :1407  数组
        └─ '{'  → parse_object                   :1412  对象
            ▼
【parse_object()】逐字段建兄弟链表                :1653
        ├─ parse_string(字段名)                   :1717
        ├─ string ← valuestring（名/值换位）      :1723
        ├─ parse_value(字段值)                    :1735  ← 递归回分发，任意类型
        └─ 逗号 → 继续下一字段；'}' → 结束
```

## 2. 入口层：cJSON_Parse 家族

- `cJSON_Parse(text)`（:1223）只是薄封装，转 `cJSON_ParseWithOpts(value, 0, 0)`（:1127）再转 `cJSON_ParseWithLengthOpts`（:1143）；
- 真正干活的 :1143：先 `cJSON_New_Item`（:242，走 `hooks->allocate` = mymalloc）建根节点，然后剥 UTF-8 BOM、跳过空白，把文本交给 `parse_value`（:1168）；
- 解析失败（JSON 不合法/内存不足）中途 goto fail，已建节点全部释放，返回 NULL——**调用方必须判 NULL**。

## 3. parse_value：按首字符识别类型（:1364~1412）

不看内容先看第一个字符，就是 JSON 语法的字面分发：

| 首字符 | 类型 | 转给 | 节点里存到哪 |
| --- | --- | --- | --- |
| `"` | 字符串 | parse_string :1397 | `valuestring` |
| `-` / `0`~`9` | 数字 | parse_number :1402 | `valuedouble`（`valueint` 是它的截断视图） |
| `[` | 数组 | parse_array :1407 | `child` 指第一个元素 |
| `{` | 对象 | parse_object :1412 | `child` 指第一个字段 |
| `t`/`f`/`n` | true/false/null | 直接置 type | 无载荷 |

数组和对象的元素/字段值又回 `parse_value`——**整棵树就是这一个分发函数递归长出来的**。

## 4. parse_object：字段是怎么挂进链表的（:1653）

每读到一个字段（`"name": value`），走四步：

1. **建节点**：`cJSON_New_Item` 分配一个 cJSON 节点，接到兄弟链表尾部（:1696~1707，`head/current_item/next/prev` 三指针维护）；
2. **解析字段名**：字段名本质也是字符串，复用 `parse_string`（:1717）解析进 `valuestring`；
3. **名/值换位**（:1723~1725）：cJSON 节点的字段名存在 `string` 成员，但 parse_string 只会往 `valuestring` 里写——所以解析完直接交换两个指针：
   ```c
   current_item->string    = current_item->valuestring;  /* 名字归位 string */
   current_item->valuestring = NULL;                     /* 腾出来准备装值 */
   ```
4. **解析字段值**：跳过冒号后 `parse_value`（:1735）按值的类型递归——值的载荷（`valuestring`/`valuedouble`/子树 `child`）填进同一节点。

逗号就再来一轮，`}` 收工。**object 的全部字段串成一条 child→next 链表**，这就是后面能"按名字找"的数据结构基础。

## 5. 取字段：GetObjectItem 与 get_object_item（:1937）

```c
cJSON_GetObjectItem(object, "deviceKey")          :1969 → case_sensitive=false
cJSON_GetObjectItemCaseSensitive(object, "x")     :1974 → case_sensitive=true
        ▼
get_object_item(object, name, case_sensitive)     :1937
```

查找算法就是**遍历兄弟链表**：

```
current = object->child          /* 第一个字段节点 */
循环：
    current->string 与 name 逐字符比较（大小写按 case_sensitive 开关）
    相等   → 返回 current（找到）
    不等   → current = current->next，走下一个字段
    走到 NULL → 返回 NULL（字段不存在）
```

要点：

- **返回的是节点，不是值**——值要用配套宏/成员取：`item->valuestring`（字符串）、`cJSON_GetNumberValue(item)` 或 `item->valueint`（数字）、`item->child`（嵌套对象的第一个子字段，继续 GetObjectItem 往下钻）；
- **找不到返回 NULL**，直接 `item->valuestring` 解引用即野指针——判 NULL 是使用纪律；
- 返回的节点**仍属于解析树**：树被 `cJSON_Delete` 后节点一起失效，长期保存要拷贝字符串；
- 大小写不敏感版（本工程用的这个）比较前对每个字符做 tolower——字段名匹配更宽容，但同名不同大小写的字段会命中第一个。

## 6. 取值的成员速查

| 成员 | 装什么 | 什么时候有值 |
| --- | --- | --- |
| `item->string` | 字段名 | 仅当该节点是 object 的字段（parse_object :1723 填） |
| `item->valuestring` | 字符串值 | parse_string 解析的值；非字符串类型为 NULL |
| `item->valueint` / `valuedouble` | 数字 | parse_number 填 valuedouble，valueint 为 (int) 截断 |
| `item->child` | 第一个子节点 | 数组/对象类型才有 |
| `item->next/prev` | 兄弟链表 | 同层遍历用 |
| `item->type` | 类型标记 | 用 `cJSON_IsString(item)` 等宏判断更安全 |

## 7. 本工程现场

**自测回读链（main.c:87~93）**：

```c
printed = cJSON_PrintUnformatted(root);          /* 打印出 JSON 文本 */
parsed   = cJSON_Parse(printed);                 /* 解析：走 allocate 侧 */
item     = cJSON_GetObjectItem(parsed, "deviceKey");  /* 取字段 */
strcmp(item->valuestring, "dev001") == 0          /* 验值没坏 */
```

组包 → 打印 → 重新解析 → 取字段 → 比对，一条链把"打印侧（realloc 搬家）+ 解析侧（树重建）+ 取值（链表查找）"全部验一遍。

**生产路径**：gprs_rx.c 收到平台 MQTT 回包 → `cJSON_Parse` 重建树 → `GetObjectItem` 取 `cmd`/参数字段 → 分发处理 → `cJSON_Delete` 归还池子。解析期间的每个节点、每段字符串都从 10KB 池里出（见《叶子模块重构.md》§2）。

## 8. 易错点小结

1. `GetObjectItem` 返回 NULL 必须先判再解引用；
2. 字段名的匹配发生在 `string` 成员上——嵌套取值要一层层 `GetObjectItem(item->child... )` 或直接对中间节点再 GetObjectItem；
3. 数字统一存 valuedouble，大整数（如 32 位固件长度 OTA_size）先 `valuedouble` 再转回 u32，别指望 valueint 精度；
4. 解析失败/字段缺失/树已删除，三种来源的"空"都表现成 NULL 或失效指针——生命周期以 `cJSON_Delete` 为界。
