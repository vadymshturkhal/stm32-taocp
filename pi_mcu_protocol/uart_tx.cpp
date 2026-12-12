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

/*
 * The link's TX: one producer (begin, commit, send) on its level, and the TX
 * interrupt (on_complete, on_error) at priority 0.
 */
class UartTx
{
public:
    char* begin() noexcept;
    int commit(std::size_t len) noexcept;
    int send(const char* data, std::size_t len) noexcept;
    void on_complete() noexcept;
    void on_error() noexcept;
    std::uint32_t dropped() const noexcept;
    std::uint32_t hal_refused() const noexcept;
    std::uint32_t errors_ignored() const noexcept;

private:
    void start() noexcept;
    CircleOfBuffers<TxLine, 3> circle_;
    std::uint32_t dropped_ = 0;  // producer only
    
    /*
     * Both 0 in a correct run. 
     * Atomic: tx.start() runs at two priorities.
     * Commit on the producer's level, TxCplt/OnError in the TX interrupt.
     */
    std::atomic<std::uint32_t> hal_refused_{0};      // HAL_UART_Transmit_DMA refused
    std::atomic<std::uint32_t> errors_ignored_{0};   // UART_TX_OnError while the TX ran
};

constinit UartTx tx;

#if LINK_OVER_STLINK
DMA_HandleTypeDef hdma_link_tx;    // LPUART1 TX on DMA1 channel 2
#endif
}  // namespace ends

/*
 * Start DMA on the oldest red line if the device is idle.
 *
 * Called from commit() (the producer's level) and from the TX interrupt
 * (on_complete, on_error; priority 0). start_operation() is a load of
 * DEVICE_BUFFER, then a store, not one atomic step, and that is still safe: the
 * interrupt runs only while a line is in flight, so DEVICE_BUFFER is already set and the
 * producer's start_operation() returns nullptr; when DEVICE_BUFFER is empty no transfer
 * is out, so no TX interrupt can come between the load and the store. The interrupt
 * can't be preempted by the producer. Anything that frees a line from the producer's side
 * (a watchdog's abort) breaks this and must mask the TX interrupt while it does.
 *
 * HAL refusing is not expected: HAL sets gState to READY before it calls
 * on_complete(), and the producer only gets here with the device idle.
 * If it happens, the line stays first and the next Commit or completion retries it.
 */
void UartTx::start() noexcept
{
    if (TxLine* buffer = circle_.start_operation())
    {
        if (HAL_UART_Transmit_DMA(LINK_HUART, buffer->data, static_cast<std::uint16_t>(buffer->len)) != HAL_OK)
        {
            circle_.cancel_operation();
            hal_refused_.fetch_add(1, std::memory_order_relaxed);
        }
        else
        {
            __HAL_DMA_DISABLE_IT(LINK_HUART->hdmatx, DMA_IT_HT);   // the UART driver turns it on; nothing uses it
            // node.watch(now());  // tx node
        }
    }
}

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

char* UartTx::begin() noexcept
{
    TxLine* buffer = circle_.assign();
    return buffer == nullptr ? nullptr : reinterpret_cast<char*>(buffer->data);
}

/*
 * Needs its own length check for UART_TX_Commit callers.
 */
int UartTx::commit(std::size_t len) noexcept
{
    TxLine* buffer = circle_.yellow();
    if (buffer == nullptr) return UART_TX_NOT_BEGUN;                     // Commit twice, or without Begin
    if (len == 0 || len > UART_TX_LINE_SIZE) return UART_TX_BAD_LENGTH;
    buffer->len = len;
    circle_.release();
    start();
    return UART_TX_OK;
}

int UartTx::send(const char* data, std::size_t len) noexcept
{
    if (len == 0 || len > UART_TX_LINE_SIZE) return UART_TX_BAD_LENGTH;

    char* buffer = begin();
    if (buffer == nullptr)
    {
        ++dropped_;
        return UART_TX_FULL;
    }

    std::memcpy(buffer, data, len);
    return commit(len);
}

void UartTx::on_complete() noexcept
{
    circle_.operation_is_completed();
    start();
    UART_TX_OnLineDone();
}

/*
 * HAL ends a TX transfer that failed (UART_EndTxTransfer: gState = READY). 
 * If the TX still runs, this call is wrong:
 * HAL_UART_ErrorCallback only calls it on a TX DMA error. 
 * Keep the line, and count it. 
 * With no line in flight, operation_is_completed() refuses and counts instead.
 */
void UartTx::on_error() noexcept
{
    if (LINK_HUART->gState != HAL_UART_STATE_READY)
    {
        errors_ignored_.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    on_complete();
}

std::uint32_t UartTx::dropped() const noexcept
{
    return dropped_;
}

std::uint32_t UartTx::hal_refused() const noexcept
{ 
    return hal_refused_.load(std::memory_order_relaxed); 
}

std::uint32_t UartTx::errors_ignored() const noexcept
{ 
    return errors_ignored_.load(std::memory_order_relaxed); 
}

/*
 * C adapters.
 */
char* UART_TX_Begin(void) { return tx.begin(); }
int UART_TX_Commit(std::size_t len) { return tx.commit(len); }
int UART_TX_Send(const char* data, std::size_t len) { return tx.send(data, len); }
void UART_TX_OnError(void) { tx.on_error(); }
std::uint32_t UART_TX_Dropped(void) { return tx.dropped(); }
std::uint32_t UART_TX_HalRefused(void) { return tx.hal_refused(); }
std::uint32_t UART_TX_ErrorsIgnored(void) { return tx.errors_ignored(); }

extern "C" void HAL_UART_TxCpltCallback(UART_HandleTypeDef* huart)
{
    if (huart != LINK_HUART) return;
    tx.on_complete();
}
