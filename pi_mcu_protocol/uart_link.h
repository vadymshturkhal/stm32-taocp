/* uart_link.h - what the link UART's two directions share: its interrupts */
#ifndef UART_LINK_H
#define UART_LINK_H

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Turn on the link UART's interrupts, both at UART_LINK_PRIORITY (main.h may set it,
 * default 0): the UART's own (TX completion, RX bytes, errors) and the TX DMA's.
 * Call once, last: after UART_TX_Init() (and UART_RX_Init(), if the program receives),
 * before kernel_port_start(). With USART1 (LINK_OVER_STLINK 0) CubeMX turns them on,
 * and this does nothing.
 */
void UART_LINK_Init(void);

#ifdef __cplusplus
}
#endif

#endif /* UART_LINK_H */
