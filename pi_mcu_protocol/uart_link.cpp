/* uart_link.cpp - what the link UART's two directions share: its interrupts
 *
 * One UART interrupt serves both directions: TX completion (TC -> HAL_UART_TxCpltCallback
 * in uart_tx.cpp), RX bytes (HAL_UART_RxCpltCallback in uart_rx.cpp), and the errors of
 * both (HAL_UART_ErrorCallback, here).
 *
 * One priority, UART_LINK_PRIORITY, for the UART and the TX DMA interrupts. RX's producer
 * runs in both (the DMA one after a TX DMA error, if ErrorCode still holds an RX error),
 * so both must be at the same priority: neither preempts the other, one level.
 * See knuth_kernel/README.md, "Across priority levels".
 *
 * LINK_OVER_STLINK (main.h) picks the UART:
 *   1: LPUART1 (the BSP's COM1) and DMA1 channel 2 (set up by UART_TX_Init()). The BSP
 *      enables no interrupt, so UART_LINK_Init() enables both, and this file supplies
 *      LPUART1_IRQHandler(). uart_tx.cpp supplies DMA1_Channel2_IRQHandler().
 *   0: USART1. CubeMX enables its interrupts and generates USART1_IRQHandler() in
 *      stm32g4xx_it.c: give the UART and its TX DMA the same priority there.
 *
 * Removing HAL replaces this file first: a register-level handler for both directions.
 */
#include <cstdint>
#include "main.h"                  /* LINK_HUART, LINK_OVER_STLINK, HAL */
#include "uart_link.h"
#include "uart_rx.h"               /* UART_RX_OnError() */
#include "uart_tx.h"               /* UART_TX_OnError() */

/* The link's interrupts; main.h may set its own */
#ifndef UART_LINK_PRIORITY
#define UART_LINK_PRIORITY 0
#endif

void UART_LINK_Init(void)
{
#if LINK_OVER_STLINK
    HAL_NVIC_SetPriority(DMA1_Channel2_IRQn, UART_LINK_PRIORITY, 0);
    HAL_NVIC_SetPriority(LPUART1_IRQn, UART_LINK_PRIORITY, 0);
    HAL_NVIC_EnableIRQ(DMA1_Channel2_IRQn);
    HAL_NVIC_EnableIRQ(LPUART1_IRQn);
#endif
}

#if LINK_OVER_STLINK
extern "C" void LPUART1_IRQHandler(void)
{
    HAL_UART_IRQHandler(LINK_HUART);
}
#endif

extern "C" void HAL_UART_ErrorCallback(UART_HandleTypeDef* huart)
{
    if (huart != LINK_HUART) return;

    /* The TX DMA failed: its error code is reset at every start, so this is the current line */
    if (huart->hdmatx != nullptr && (HAL_DMA_GetError(huart->hdmatx) & HAL_DMA_ERROR_TE)) UART_TX_OnError();

    /* The receiver's line errors; they never stop the TX */
    if (huart->ErrorCode & (HAL_UART_ERROR_PE | HAL_UART_ERROR_NE | HAL_UART_ERROR_FE |
                            HAL_UART_ERROR_ORE | HAL_UART_ERROR_RTO))
        UART_RX_OnError(huart->ErrorCode);
}
