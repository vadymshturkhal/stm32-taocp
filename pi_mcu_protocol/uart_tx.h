/* uart_tx.h - bytes sent on the link UART (LINK_HUART in main.h) using DMA. */
#ifndef UART_TX_H
#define UART_TX_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UART_TX_LINE_SIZE 300

/*
 * Called from the TX interrupt after a line is freed (complete or error). Weak and
 * empty in uart_tx.cpp; a producer that stops on a full circle defines it.
 */
void UART_TX_OnLineDone(void);

/*
 * Call once after BSP_COM_Init() / MX_USART1_UART_Init(), then UART_LINK_Init()
 * (uart_link.h), before the first send.
 */
void UART_TX_Init(void);

/*
 * UART_TX_Send(), UART_TX_Begin() and UART_TX_Commit(): from ONE level only (every
 * caller on the same kernel level), never from an interrupt or main. A caller on a
 * second level gets the same buffer as a line being built and corrupts it silently.
 * See knuth_kernel/README.md, "Across priority levels".
 */

/* What UART_TX_Send() and UART_TX_Commit() return. */
enum { UART_TX_OK = 0, UART_TX_BAD_LENGTH = 1, UART_TX_FULL = 2, UART_TX_NOT_BEGUN = 3 };

/*
 * Queue one line of len bytes (1...UART_TX_LINE_SIZE). Never waits. Returns UART_TX_OK,
 * UART_TX_BAD_LENGTH (a bug in the caller), or UART_TX_FULL (counted, see UART_TX_Dropped).
 */
int UART_TX_Send(const char *data, size_t len);

/* Lines refused because all buffers were busy, since start-up. */
uint32_t UART_TX_Dropped(void);

/*
 * Both 0 in a correct run:
 *   UART_TX_HalRefused():    HAL_UART_Transmit_DMA refused to start a line (it waits for a retry)
 *   UART_TX_ErrorsIgnored(): UART_TX_OnError() calls while the TX still ran (the line was kept)
 */
uint32_t UART_TX_HalRefused(void);
uint32_t UART_TX_ErrorsIgnored(void);

/* Lines aborted 20 ms after they started (the TX never finished them). 0 in a correct run. */
uint32_t UART_TX_Timeouts(void);

/*
 * From HAL_UART_ErrorCallback (uart_link.cpp) when the TX DMA failed (HAL_DMA_ERROR_TE on hdmatx):
 * drop the line, keep sending.
 */
void UART_TX_OnError(void);

/*
 * Create a line inside a DMA buffer.
 * Gives the free buffer, UART_TX_LINE_SIZE bytes, or NULL.
 */
char* UART_TX_Begin(void);

/*
 * Queue the line UART_TX_Begin() gave, len bytes (1...UART_TX_LINE_SIZE). Never waits.
 * Returns UART_TX_OK, UART_TX_BAD_LENGTH (a bug in the caller), or UART_TX_NOT_BEGUN
 * (a bug: no UART_TX_Begin() before it, or a second Commit; nothing is sent).
 */
int UART_TX_Commit(size_t len);

#ifdef __cplusplus
}
#endif

#endif /* UART_TX_H */
