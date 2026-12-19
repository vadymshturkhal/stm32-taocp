/* protocol_link.h - the link (ProtocolLink in protocol_link.hpp), callable from C */
#ifndef PROTOCOL_LINK_H
#define PROTOCOL_LINK_H

#include <stddef.h>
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

/*
 * Called by the link for each new DATA from the Pi: once per seq, before its ACK, so a
 * reply sent here goes first. Runs on UART_TX_LEVEL. Weak and empty in protocol_link.cpp;
 * the app defines it.
 * seq: the DATA's <seq>, for the reply's <pi_seq>.
 * payload: points into the RX buffer, valid only during the call; not '\0'-terminated.
 */
void PROTOCOL_LINK_OnData(uint16_t seq, const char *payload, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* PROTOCOL_LINK_H */
