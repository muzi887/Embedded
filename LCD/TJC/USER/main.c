#include "sys.h"        /* NVIC_Configuration */
#include "delay.h"      /* delay_init */
#include "timer.h"      /* TIM3_10ms_Init / g_sys_ms */
#include "tjc_uart.h"   /* TJC_UART_Init / TJC_SendStr / TJC_UART_Pop */
#include <string.h>

/* ==================== USART3 单模块测试（TJC 串口层） ====================
 * 接线：
 *   PD8 = TX -> 屏 RX 或 USB-TTL RX
 *   PD9 = RX <- 屏 TX 或 USB-TTL TX
 *   115200 8N1
 * 现象：
 *   TX：上电发 "UART3 TX OK"，之后每 1 秒发一条 "TX N"（自动补 FF FF FF）
 *   RX：收到任意一行（\r\n 结尾），原样回发 "RX:那一行"
 *   调试器可观察 g_rx_bytes / g_tx_cnt 两个计数
 * ======================================================================== */

volatile uint32_t g_rx_bytes = 0u;   /* 累计收到字节数 */
volatile uint32_t g_tx_cnt   = 0u;   /* 累计发出心跳条数 */

// /* 无符号数 -> 十进制 ASCII，返回长度（与 tjc_pages.c 里的写法一致） */
// static uint8_t s_U32ToDec(uint32_t v, char *dst)
// {
//     char    tmp[10];
//     uint8_t n = 0u;
//     uint8_t i;

//     do {
//         tmp[n++] = (char)('0' + (v % 10u));
//         v /= 10u;
//     } while (v != 0u);
//     for (i = 0u; i < n; i++)
//         dst[i] = tmp[n - 1u - i];
//     return n;
// }

int main(void)
{
	char     line[24];      /* RX 行缓冲，与 TJC_Tick 的行宽一致 */
	char     buf[32];
	uint8_t  len = 0u;
	uint8_t  b;
	// uint32_t last_1s = 0u;

	NVIC_Configuration();								/* 配置NVIC中断分组2 */
	delay_init();
	TIM3_10ms_Init();                   /* g_sys_ms 每 10ms +1 */
	TJC_UART_Init(115200u);            	/* PD8=TX PD9=RX，RXNE 中断进环形缓冲 */

	TJC_SendStr("UART3 TX OK");         /* 上电第一条：串口助手/屏 能看到即 TX 正常 */

	while (1)
	{
			/* ---- RX 测试：字节出环形缓冲，凑成一行后回发 ---- */
			while (TJC_UART_Pop(&b) != 0u)
			{
					g_rx_bytes++;

					if (b == '\n')
					{
							line[len] = '\0';
							buf[0] = 'R'; buf[1] = 'X'; buf[2] = ':';
							memcpy(&buf[3], line, (size_t)len);
							buf[3 + len] = '\0';
							TJC_SendStr(buf);       /* 自动补 FF FF FF，屏端无碍 */
							len = 0u;
					}
					else if (b != '\r')         /* 跳过 \r\n 的搭头 */
					{
							if (len < 23u)
									line[len++] = (char)b;
							else
									len = 0u;           /* 超长行丢弃重同步 */
					}
			}
		// /* 1) 固定节拍：每 10ms 采样一次，去抖时间与主循环速度无关；消费式，取走即清 */
		// if (Tick_10ms_Take())
		// {
		// 	TJC_Tick();							/* RX 字节进环形缓冲 + 行解析 + 解析行推送到 TJC（SoC） */
		// }
		
		// TJC_PAGES_Refresh();  			/* 校准状态行 */
	}
}
