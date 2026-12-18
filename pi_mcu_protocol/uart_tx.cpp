/* uart_tx.cpp - lines sent on the link UART (LINK_HUART) using DMA
 *
 * Each line goes into one buffer of a circle of buffers (TAOCP 1.4.4). The caller
 * builds it in place (UART_TX_Begin(), UART_TX_Commit()) or copies a finished one
 * (UART_TX_Send()). DMA sends one whole buffer at a time, and
 * HAL_UART_TxCpltCallback() gives it back and starts the next one.
 * A line that never finishes is aborted 20 ms after it started (UART_TX_Timeouts()) by
 * one kernel node on UART_TX_LEVEL (main.h), with a lazy deadline: see TxNode.
 * Nothing waits: a full circle refuses the line (UART_TX_Send() counts it in
 * UART_TX_Dropped()).
 *
 * LINK_OVER_STLINK (main.h) picks the UART:
 *   1: LPUART1. CubeMX knows nothing about its DMA, so UART_TX_Init() sets up
 *      DMA1 channel 2 and this file supplies DMA1_Channel2_IRQHandler().
 *      (Channel 1 belongs to USART1 in CubeMX.) UART_LINK_Init() (uart_link.cpp)
 *      turns on its interrupt and the UART's, which runs the completion.
 *   0: USART1. CubeMX sets up its DMA (hdma_usart1_tx, DMA1 channel 1), links
 *      it to huart1 and generates DMA1_Channel1_IRQHandler().
 */
#include <atomic>
#include <cstring>
#include <cstdint>
#include "main.h"                  /* LINK_HUART, LINK_OVER_STLINK, UART_TX_LEVEL, HAL */
#include "uart_tx.h"
#include "circle_of_buffers.hpp"
#include "kernel.hpp"
#include "kernel_port_priorities.hpp"

#ifndef UART_TX_LEVEL
#error "UART_TX_LEVEL (main.h): the kernel level that runs the TX timeout"
#endif

/* Lines the circle holds; main.h may set its own */
#ifndef UART_TX_BUFFERS
#define UART_TX_BUFFERS 3
#endif

static constexpr std::uint32_t TIMEOUT_US = 20'000;  // 20 ms; a full line takes 3.3 ms at 921,600 baud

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
 * The link's TX: one producer (begin, commit, send) on its level, the TX interrupt
 * (on_complete, on_error) at UART_LINK_PRIORITY (0), and the timeout (TxNode's step) on
 * UART_TX_LEVEL. N: the lines the circle holds.
 */
template <std::size_t N>
class UartTx
{
    static_assert(N >= 1, "UartTx needs at least one buffer");

public:
    char* begin() noexcept;
    int commit(std::size_t len) noexcept;
    int send(const char* data, std::size_t len) noexcept;
    void on_complete() noexcept;
    void on_error() noexcept;
    void timeout(std::uint32_t now) noexcept;
    std::uint32_t dropped() const noexcept;
    std::uint32_t hal_refused() const noexcept;
    std::uint32_t errors_ignored() const noexcept;
    std::uint32_t timeouts() const noexcept;

private:
    void start() noexcept;
    CircleOfBuffers<TxLine, N> circle_;
    std::uint32_t dropped_ = 0;  // producer only

    /*
     * All 0 in a correct run.
     * Atomic: tx.start() runs at two priorities.
     * Commit on the producer's level, TxCplt/OnError in the TX interrupt.
     */
    std::atomic<std::uint32_t> hal_refused_{0};      // HAL_UART_Transmit_DMA refused
    std::atomic<std::uint32_t> errors_ignored_{0};   // UART_TX_OnError while the TX ran
    std::atomic<std::uint32_t> timeouts_{0};         // lines aborted at their deadline
};

/*
 * The TX timeout: one node on UART_TX_LEVEL with a lazy deadline.
 *
 * Every line start stamps started_ (watch); only the first line of a burst posts a
 * hold, at its deadline. At that deadline the step (UartTx::timeout) aborts a line still
 * out past it, re-holds the node to the deadline of the line now in flight, or, with the
 * TX idle, stops: no hold, and the next line start posts again. No cancel is needed:
 * a burst costs one post and one step, plus one more step per TIMEOUT_US it lasts.
 *
 * watching_: the node is posted or held, so a line start needs no post. Set by the
 * post's exchange, cleared only by the step (masked), so the node is never posted and
 * held at once. Both atomics are relaxed: they carry only their own values, and the
 * post (kernel_add_operation) hands the node over to the level.
 */
class TxNode : public WakeNode
{
public:
    using WakeNode::WakeNode;

    static void step(WaitNode& node, std::uint32_t now) noexcept;   // a NextInst: forwards to tx.timeout()
    void watch(std::uint32_t now) noexcept;                          // a line starts: any priority
    void stop() noexcept { watching_.store(false, std::memory_order_relaxed); }   // the step: TX idle

    /* The deadline of the line in flight (the last one started) */
    [[nodiscard]] std::uint32_t deadline() const noexcept
    {
        return started_.load(std::memory_order_relaxed) + TIMEOUT_US;
    }

private:
    std::atomic<std::uint32_t> started_{0};   // TIM2 µs when the line in flight started
    std::atomic<bool> watching_{false};       // posted or held: see above
};

constinit UartTx<UART_TX_BUFFERS> tx;
constinit TxNode tx_node{&TxNode::step, 0};

#if LINK_OVER_STLINK
DMA_HandleTypeDef hdma_link_tx;    // LPUART1 TX on DMA1 channel 2
#endif
}  // namespace ends

/*
 * Start DMA on the oldest red line if the device is idle.
 *
 * Called from commit() (the producer's level) and from the TX interrupt
 * (on_complete, on_error; UART_LINK_PRIORITY, 0). start_operation() is a load of
 * DEVICE_BUFFER, then a store, not one atomic step, and that is still safe: the
 * interrupt runs only while a line is in flight, so DEVICE_BUFFER is already set and the
 * producer's start_operation() returns nullptr; when DEVICE_BUFFER is empty no transfer
 * is out, so no TX interrupt can come between the load and the store. The interrupt
 * can't be preempted by the producer. The timeout's abort frees a line from
 * UART_TX_LEVEL, so it masks interrupts while it does (UartTx::timeout).
 *
 * The line is watched before the DMA starts: no TX interrupt can come yet, so the stamp
 * is never later than the line's real start.
 *
 * HAL refusing is not expected: HAL sets gState to READY before it calls
 * on_complete(), and the producer only gets here with the device idle.
 * If it happens, the line stays first and the next Commit or completion retries it;
 * the node finds the TX idle at its deadline and stops.
 */
template <std::size_t N>
void UartTx<N>::start() noexcept
{
    if (TxLine* buffer = circle_.start_operation())
    {
        tx_node.watch(now());
        if (HAL_UART_Transmit_DMA(LINK_HUART, buffer->data, static_cast<std::uint16_t>(buffer->len)) != HAL_OK)
        {
            circle_.cancel_operation();
            hal_refused_.fetch_add(1, std::memory_order_relaxed);
        }
        else
        {
            __HAL_DMA_DISABLE_IT(LINK_HUART->hdmatx, DMA_IT_HT);   // the UART driver turns it on; nothing uses it
        }
    }
}

void UART_TX_Init(void)
{
    kernel.attach<UART_TX_LEVEL>(tx_node);   // before kernel_port_start(): rule 1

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
#endif
    /* The interrupts: UART_LINK_Init() */
}

#if LINK_OVER_STLINK
extern "C" void DMA1_Channel2_IRQHandler(void)
{
    HAL_DMA_IRQHandler(&hdma_link_tx);
}
#endif

template <std::size_t N>
char* UartTx<N>::begin() noexcept
{
    TxLine* buffer = circle_.assign();
    return buffer == nullptr ? nullptr : reinterpret_cast<char*>(buffer->data);
}

/*
 * Needs its own length check for UART_TX_Commit callers.
 */
template <std::size_t N>
int UartTx<N>::commit(std::size_t len) noexcept
{
    TxLine* buffer = circle_.yellow();
    if (buffer == nullptr) return UART_TX_NOT_BEGUN;                     // Commit twice, or without Begin
    if (len == 0 || len > UART_TX_LINE_SIZE) return UART_TX_BAD_LENGTH;
    buffer->len = len;
    circle_.release();
    start();
    return UART_TX_OK;
}

template <std::size_t N>
int UartTx<N>::send(const char* data, std::size_t len) noexcept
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

template <std::size_t N>
void UartTx<N>::on_complete() noexcept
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
template <std::size_t N>
void UartTx<N>::on_error() noexcept
{
    if (LINK_HUART->gState != HAL_UART_STATE_READY)
    {
        errors_ignored_.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    on_complete();
}

template <std::size_t N>
std::uint32_t UartTx<N>::dropped() const noexcept
{
    return dropped_;
}

template <std::size_t N>
std::uint32_t UartTx<N>::hal_refused() const noexcept
{ 
    return hal_refused_.load(std::memory_order_relaxed); 
}

template <std::size_t N>
std::uint32_t UartTx<N>::errors_ignored() const noexcept
{
    return errors_ignored_.load(std::memory_order_relaxed);
}

template <std::size_t N>
std::uint32_t UartTx<N>::timeouts() const noexcept
{
    return timeouts_.load(std::memory_order_relaxed);
}

/*
 * TxNode's step, on UART_TX_LEVEL: the deadline of the line that was in flight when the
 * node was held (or posted) has come.
 *   - A line still out past its deadline: abort it (it is lost), free it, start the next.
 *   - A line out (the next one, or a newer one than the deadline was for): re-hold the
 *     node to that line's deadline.
 *   - The TX idle: stop. The next line start posts a new hold.
 *
 * Interrupts are masked so the check, the abort, the next start and the stop are one
 * step for the TX interrupt and for watch(): HAL's TxCplt can't run inside HAL's abort,
 * and no line can start between "idle" and the stop (it would see watching_ still set
 * and post nothing). A TX interrupt that comes meanwhile runs after it and finds nothing
 * to do (the abort cleared its flags and enables).
 *
 * The mask stops the interrupt, not the hardware: a line that finishes inside the masked
 * section is counted as a timeout. Without flow control that can't happen (a line takes
 * at most 3.3 ms, or never ends). With RTS/CTS, test progress instead: abort only if the
 * DMA's remaining count (CNDTR) hasn't moved since the last deadline.
 */
template <std::size_t N>
void UartTx<N>::timeout(std::uint32_t now) noexcept
{
    bool aborted = false;
    const std::uint32_t primask = __get_PRIMASK();
    __disable_irq();

    if (circle_.device_buffer() != nullptr && !WaitList::is_less(now, tx_node.deadline()))
    {
        HAL_UART_AbortTransmit(LINK_HUART);
        circle_.operation_is_completed();
        timeouts_.fetch_add(1, std::memory_order_relaxed);
        aborted = true;
        start();    // the next line, if any: watch() stamps it; still watching, so no post
    }

    if (circle_.device_buffer() != nullptr) kernel.hold_until(tx_node, tx_node.deadline());
    else tx_node.stop();

    __set_PRIMASK(primask);

    if (aborted) UART_TX_OnLineDone();
}

/* The only TxNode is tx_node, so the step needs no cast */
void TxNode::step(WaitNode&, std::uint32_t now) noexcept
{
    tx.timeout(now);
}

/*
 * A line starts (UartTx::start: Commit's level, the TX interrupt, or the timeout).
 * Stamp it; post a hold at its deadline only if the node is neither posted nor held.
 */
void TxNode::watch(std::uint32_t now) noexcept
{
    started_.store(now, std::memory_order_relaxed);
    if (!watching_.exchange(true, std::memory_order_relaxed))
        kernel_add_operation<UART_TX_LEVEL>(*this, Operation::hold(now + TIMEOUT_US));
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
std::uint32_t UART_TX_Timeouts(void) { return tx.timeouts(); }

extern "C" void HAL_UART_TxCpltCallback(UART_HandleTypeDef* huart)
{
    if (huart != LINK_HUART) return;
    tx.on_complete();
}
