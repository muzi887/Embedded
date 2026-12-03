/* ===========================================================================
 * TJC serial layer on USART3 
 * RX 用逐字节中断（TJC 上行流量稀疏，不需要 DMA/IDLE 那套）。C90。
 * =========================================================================== */
#include "tjc_uart.h"
#include "stm32f10x.h"

#define TJC_RX_BUF_SIZE  128u

static volatile uint8_t  s_rx[TJC_RX_BUF_SIZE];
static volatile uint16_t s_rx_head = 0u;   /* ISR 写 */
static volatile uint16_t s_rx_tail = 0u;   /* 主循环读 */

/* ------------------------------------------------------------------------ */
void TJC_UART_Init(uint32_t baud)
{
    GPIO_InitTypeDef  GPIO_InitStructure;
    USART_InitTypeDef USART_InitStructure;
    NVIC_InitTypeDef  NVIC_InitStructure;

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOD | RCC_APB2Periph_AFIO, ENABLE);
    RCC_APB1PeriphClockCmd(RCC_APB1Periph_USART3, ENABLE);
    /* PD8/PD9 = USART3 完全重映射（默认在 PB10/PB11，必须显式重映射） */
    GPIO_PinRemapConfig(GPIO_FullRemap_USART3, ENABLE);

    /* PD8 = USART3_TX，复用推挽 */
    GPIO_InitStructure.GPIO_Pin   = GPIO_Pin_8;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_InitStructure.GPIO_Mode  = GPIO_Mode_AF_PP;
    GPIO_Init(GPIOD, &GPIO_InitStructure);
    /* PD9 = USART3_RX，浮空输入 */
    GPIO_InitStructure.GPIO_Pin  = GPIO_Pin_9;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    GPIO_Init(GPIOD, &GPIO_InitStructure);

    USART_DeInit(USART3);
    USART_InitStructure.USART_BaudRate            = baud;
    USART_InitStructure.USART_WordLength          = USART_WordLength_8b;
    USART_InitStructure.USART_StopBits            = USART_StopBits_1;
    USART_InitStructure.USART_Parity              = USART_Parity_No;
    USART_InitStructure.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
    USART_InitStructure.USART_Mode                = USART_Mode_Rx | USART_Mode_Tx;
    USART_Init(USART3, &USART_InitStructure);

    NVIC_InitStructure.NVIC_IRQChannel                   = USART3_IRQn;
    NVIC_InitStructure.NVIC_IRQChannelPreemptionPriority = 0u;
    NVIC_InitStructure.NVIC_IRQChannelSubPriority        = 0u;
    NVIC_InitStructure.NVIC_IRQChannelCmd                = ENABLE;
    NVIC_Init(&NVIC_InitStructure);

    USART_ITConfig(USART3, USART_IT_RXNE, ENABLE);
    USART_Cmd(USART3, ENABLE);
}

static void s_PutByte(uint16_t d)
{
    while (USART_GetFlagStatus(USART3, USART_FLAG_TXE) == RESET)
    {
        /* 等 TX 空 */
    }
    USART_SendData(USART3, d);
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
