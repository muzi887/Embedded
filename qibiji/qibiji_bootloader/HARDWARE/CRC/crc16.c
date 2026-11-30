/* CRC16 校验模块：只保留 CRC16_CCITT_FALSE（固件块校验唯一在用算法）。 */

#include "crc16.h"

/* CRC16_CCITT_FALSE：逐字节移位法。512 字节包约 4096 次单步循环（毫秒级），
   相比查表法省 512B Flash 与两张表的维护，包级校验频率下耗时无感 */
u16 CRC16_CCITT_FALSE(u8 *puchMsg, u16 usDataLen)
{
    u16 wCRCin = 0xFFFF;   /* 初值 */
    u16 wCPoly = 0x1021;   /* 生成多项式 */
    u8  wChar, i;

    while (usDataLen--)
    {
        wChar = *(puchMsg++);
        wCRCin ^= ((u16)wChar << 8);

        for (i = 0; i < 8; i++)
        {
            if (wCRCin & 0x8000)
                wCRCin = (u16)(wCRCin << 1) ^ wCPoly;
            else
                wCRCin = (u16)(wCRCin << 1);
        }
    }
    return (wCRCin);
}