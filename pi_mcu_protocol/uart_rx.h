/* uart_rx.h - lines received on the link UART (LINK_HUART in main.h), one interrupt per byte */
#ifndef UART_RX_H
#define UART_RX_H

#include <stddef.h>
#include <stdint.h>

/* Lines the circle holds; main.h may set its own */
#ifndef UART_RX_LINES
#define UART_RX_LINES 4
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* The longest line kept, '\r' and the "*XXXX" seal included ('\n' is not stored). */
#define UART_RX_LINE_SIZE 64

/*
 * Call once after BSP_COM_Init() / MX_USART1_UART_Init(). Starts receiving: the bytes
 * come once UART_LINK_Init() (uart_link.h) turns the interrupt on.
 */
void UART_RX_Init(void);

/*
 * Called from the RX interrupt each time a line is complete. Weak and empty here;
 * the reader defines it to wake itself.
 */
void UART_RX_OnLine(void);

/*
 * The oldest complete line, without its '\n' (a '\r' before it stays), or NULL if none.
 * *len gets its length (1...UART_RX_LINE_SIZE). The line stays valid until
 * UART_RX_Done(). One line at a time: a second Take before Done returns NULL.
 * Take and Done: from ONE level only (one reader). A reader on a second level could
 * get the same line twice. See knuth_kernel/README.md, "Across priority levels".
 */
const char* UART_RX_Take(size_t *len);

/* Give back the line UART_RX_Take() gave. Without a Take it does nothing (counted, see below). */
void UART_RX_Done(void);

/*
 * Lines lost so far: longer than UART_RX_LINE_SIZE, all lines full, or damaged by an
 * overrun. Each is skipped up to its '\n'. Lines damaged by noise, framing or parity
 * errors are still delivered: their seal rejects them.
 */
uint32_t UART_RX_Dropped(void);

/* Done without a Take: 0 in a correct program. */
uint32_t UART_RX_Refused(void);

/*
 * From HAL_UART_ErrorCallback (uart_link.cpp) on the receiver's line errors (HAL's
 * ErrorCode): an overrun drops the line in progress; receiving restarts.
 */
void UART_RX_OnError(uint32_t error);

#ifdef __cplusplus
}
#endif

#endif /* UART_RX_H */
