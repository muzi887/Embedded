#ifndef __TJC_PAGES_H
#define __TJC_PAGES_H

/* TJC pages module (business layer) - 接替 lcd_pages.c。
 * 接口语义与 LCD_PAGES 一致：参数 RAM 镜像 + IsHome 闸门 + Process 按键。
 * 差异：后端是"发文本指令"，推送策略是"确认值变化才发 + 进页全量推"。 */
#include "key.h"  /* key_code_t */

typedef enum
{
    TJC_PARAM_GATE_MAX = 0,   /* 上限位，4 位十进制 */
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
