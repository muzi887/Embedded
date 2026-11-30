#ifndef _CRC16_H_
#define _CRC16_H_

#include "stm32f10x.h"

/* CRC16_CCITT_FALSE：固件块校验（多项式 0x1021、初值 0xFFFF、不反射）。
   线上 CRC 字节序为低字节在前（message[Size]=低、message[Size+1]=高），比对端在 gprs_rx.c */
u16 CRC16_CCITT_FALSE(u8 *puchMsg, u16 usDataLen);

#endif  /* _CRC16_H_ */
