/* protocol_link.h - the link (ProtocolLink in protocol_link.hpp), callable from C */
#ifndef PROTOCOL_LINK_H
#define PROTOCOL_LINK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Attach the link's node to UART_TX_LEVEL (main.h) and start it: it sends RST, then
 * waits for SYN. Call once, before UART_RX_Init() and kernel_port_start().
 * now_us: the kernel's clock (TIM2->CNT).
 */
void PROTOCOL_LINK_Init(uint32_t now_us);

#ifdef __cplusplus
}
#endif

#endif /* PROTOCOL_LINK_H */
