#ifndef __TJC_UART_H
#define __TJC_UART_H

/* TJC4827T143 串口层（USART3）：TX 指令自动补 FF FF FF；RX 中断进环形缓冲。
 * USART1=调试口、USART2=4G 模块，本模块独占 USART3（PB10=TX, PB11=RX）。 */
#include <stdint.h>

void     TJC_UART_Init(uint32_t baud);   /* 115200 8N1 */
void     TJC_SendStr(const char *cmd);   /* 发送 cmd + FF FF FF（阻塞式） */
uint16_t TJC_UART_Pop(uint8_t *b);       /* 取 1 字节：1=取到，0=缓冲空 */

#endif /* __TJC_UART_H */
