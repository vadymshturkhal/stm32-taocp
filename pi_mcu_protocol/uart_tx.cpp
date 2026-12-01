/* uart_tx.cpp - lines sent on the link UART (LINK_HUART) using DMA
 *
 * Each line goes into one buffer of a circle of buffers (TAOCP 1.4.4). The caller
 * builds it in place (UART_TX_Begin(), UART_TX_Commit()) or copies a finished one
 * (UART_TX_Send()). DMA sends one whole buffer at a time, and
 * HAL_UART_TxCpltCallback() gives it back and starts the next one.
 * Nothing waits: a full circle refuses the line (UART_TX_Send() counts it in
 * UART_TX_Dropped()).
 *
 * LINK_OVER_STLINK (main.h) picks the UART:
 *   1: LPUART1. CubeMX knows nothing about its DMA, so UART_TX_Init() sets up
 *      DMA1 channel 2 and this file supplies DMA1_Channel2_IRQHandler().
 *      (Channel 1 belongs to USART1 in CubeMX.)
 *   0: USART1. CubeMX sets up its DMA (hdma_usart1_tx, DMA1 channel 1), links
 *      it to huart1 and generates DMA1_Channel1_IRQHandler().
 */
#include <atomic>
#include <cstring>
#include <cstdint>
#include "main.h"                  /* LINK_HUART, LINK_OVER_STLINK, HAL */
#include "uart_tx.h"
#include "circle_of_buffers.hpp"

/*
 * Both 0 in a correct run. Atomic: tx_start() runs at two priorities (Commit on the
 * producer's level, TxCplt/OnError in the TX interrupt), so a plain ++ could lose one.
 */
std::atomic<std::uint32_t> tx_hal_refused{0};      // HAL_UART_Transmit_DMA refused
std::atomic<std::uint32_t> tx_errors_ignored{0};   // UART_TX_OnError while the TX ran

/*
 * Called from the TX interrupt after a line is freed (complete or error).
 * Weak and empty here; a producer that stops on a full circle defines it.
 */
extern "C" __attribute__((weak)) void UART_TX_OnLineDone(void) {}

/* Private to the file instead of a static on every line. */
namespace {
struct TxLine
{
    std::uint8_t  data[UART_TX_LINE_SIZE];
    std::size_t   len;
};
static_assert(UART_TX_LINE_SIZE <= UINT16_MAX, "HAL takes a 16-bit length");

CircleOfBuffers<TxLine, 3> tx_circle;
std::uint32_t tx_dropped = 0;
#if LINK_OVER_STLINK
DMA_HandleTypeDef hdma_link_tx;    // LPUART1 TX on DMA1 channel 2
#endif

/*
 * Start DMA on the oldest red line if the device is idle.
 *
 * Called from UART_TX_Commit() (the producer's level) and from the TX interrupt
 * (HAL_UART_TxCpltCallback, UART_TX_OnError; priority 0). start_operation() is a load of
 * DEVICE_BUFFER, then a store, not one atomic step, and that is still safe: the
 * interrupt runs only while a line is in flight, so DEVICE_BUFFER is already set and the
 * producer's start_operation() returns nullptr; when DEVICE_BUFFER is empty no transfer
 * is out, so no TX interrupt can come between the load and the store. The interrupt
 * can't be preempted by the producer. Anything that frees a line from the producer's side
 * (a watchdog's abort) breaks this and must mask the TX interrupt while it does.
 *
 * HAL refusing is not expected: HAL sets gState to READY before it calls
 * HAL_UART_TxCpltCallback(), and the producer only gets here with the device idle.
 * If it happens, the line stays first and the next Commit or completion retries it.
 */
void tx_start()
{
    if (TxLine* buffer = tx_circle.start_operation())
    {
        if (HAL_UART_Transmit_DMA(LINK_HUART, buffer->data, static_cast<std::uint16_t>(buffer->len)) != HAL_OK)
        {
            tx_circle.cancel_operation();
            tx_hal_refused.fetch_add(1, std::memory_order_relaxed);
        }
        else
        {
            __HAL_DMA_DISABLE_IT(LINK_HUART->hdmatx, DMA_IT_HT);   // the UART driver turns it on; nothing uses it
        }
    }
}
}  // namespace ends

void UART_TX_Init(void)
{
#if LINK_OVER_STLINK
    __HAL_RCC_DMAMUX1_CLK_ENABLE();
    __HAL_RCC_DMA1_CLK_ENABLE();

    hdma_link_tx.Instance                 = DMA1_Channel2;
    hdma_link_tx.Init.Request             = DMA_REQUEST_LPUART1_TX;
    hdma_link_tx.Init.Direction           = DMA_MEMORY_TO_PERIPH;
    hdma_link_tx.Init.PeriphInc           = DMA_PINC_DISABLE;   /* always the UART data register */
    hdma_link_tx.Init.MemInc              = DMA_MINC_ENABLE;    /* walk through the line */
    hdma_link_tx.Init.PeriphDataAlignment = DMA_PDATAALIGN_BYTE;
    hdma_link_tx.Init.MemDataAlignment    = DMA_MDATAALIGN_BYTE;
    hdma_link_tx.Init.Mode                = DMA_NORMAL;
    hdma_link_tx.Init.Priority            = DMA_PRIORITY_LOW;
    if (HAL_DMA_Init(&hdma_link_tx) != HAL_OK)
    {
        Error_Handler();
    }

    /* Tell the UART driver which DMA channel to use for sending */
    __HAL_LINKDMA(LINK_HUART, hdmatx, hdma_link_tx);

    HAL_NVIC_SetPriority(DMA1_Channel2_IRQn, 0, 0);
    HAL_NVIC_EnableIRQ(DMA1_Channel2_IRQn);
#endif
}

#if LINK_OVER_STLINK
extern "C" void DMA1_Channel2_IRQHandler(void)
{
    HAL_DMA_IRQHandler(&hdma_link_tx);
}
#endif

std::uint32_t UART_TX_Dropped(void) { return tx_dropped; }

std::uint32_t UART_TX_HalRefused(void) { return tx_hal_refused.load(std::memory_order_relaxed); }

std::uint32_t UART_TX_ErrorsIgnored(void) { return tx_errors_ignored.load(std::memory_order_relaxed); }

int UART_TX_Send(const char* data, std::size_t len)
{
    if (len == 0 || len > UART_TX_LINE_SIZE) return UART_TX_BAD_LENGTH;  // a bug

    char* buffer = UART_TX_Begin();
    if (buffer == nullptr)
    {
        ++tx_dropped;
        return UART_TX_FULL;
    }

    std::memcpy(buffer, data, len);
    return UART_TX_Commit(len);
}

char* UART_TX_Begin(void)
{
    TxLine* buffer = tx_circle.assign();
    return buffer == nullptr ? nullptr : reinterpret_cast<char*>(buffer->data);
}

int UART_TX_Commit(std::size_t len)
{
    TxLine* buffer = tx_circle.yellow();
    if (buffer == nullptr) return UART_TX_NOT_BEGUN;  // a bug: Commit twice, or without Begin
    if (len == 0 || len > UART_TX_LINE_SIZE) return UART_TX_BAD_LENGTH;  // a bug
    buffer->len = len;
    tx_circle.release();
    tx_start();
    return UART_TX_OK;
}

void UART_TX_OnError(void)
{
    /*
     * HAL ends a TX transfer that failed (UART_EndTxTransfer: gState = READY). If the TX
     * still runs, this call is wrong (HAL_UART_ErrorCallback only calls it on a TX DMA
     * error): keep the line, and count it. With no line in flight, operation_is_completed()
     * refuses and counts instead.
     */
    if (LINK_HUART->gState != HAL_UART_STATE_READY)
    {
        tx_errors_ignored.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    tx_circle.operation_is_completed();
    tx_start();
    UART_TX_OnLineDone();
}

extern "C" void HAL_UART_TxCpltCallback(UART_HandleTypeDef* huart)
{
    if (huart != LINK_HUART) return;

    tx_circle.operation_is_completed();
    tx_start();
    UART_TX_OnLineDone();
}
