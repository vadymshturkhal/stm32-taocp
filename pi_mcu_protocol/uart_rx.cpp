/* uart_rx.cpp - lines received on the link UART (LINK_HUART), one interrupt per byte
 *
 * Each line goes into one buffer of a circle of buffers (TAOCP 1.4.4): uart_tx.cpp's
 * circle with the roles swapped. The RX interrupt is the producer: it fills the
 * yellow line byte by byte and releases it at '\n', then calls UART_RX_OnLine(). The
 * reader is the consumer: UART_RX_Take() gives it the oldest red line, UART_RX_Done()
 * gives it back. The interrupt copies each byte once; the reader reads the line in place.
 *
 * A line that can't be kept (too long, all lines full, or an overrun lost a byte of it)
 * is skipped up to its '\n' and counted (UART_RX_Dropped()). Empty lines are ignored.
 *
 * LINK_OVER_STLINK (main.h) picks the UART:
 *   1: LPUART1, set up by BSP_COM_Init(). The BSP enables no interrupt, so
 *      UART_RX_Init() enables it. This file supplies LPUART1_IRQHandler(), which the
 *      TX needs too (TC -> HAL_UART_TxCpltCallback -> the next line): link this file
 *      also in a program that only sends, and enable LPUART1_IRQn there.
 *   0: USART1, set up by CubeMX, which also enables its interrupt and
 *      generates USART1_IRQHandler() in stm32g4xx_it.c.
 *
 * HAL_UART_ErrorCallback() here serves both directions: a TX DMA error goes to
 * UART_TX_OnError(), the receiver's line errors to UartRx::on_error().
 */
#include <atomic>
#include <cstddef>
#include <cstdint>
#include "main.h"                  /* LINK_HUART, LINK_OVER_STLINK, HAL */
#include "uart_rx.h"
#include "uart_tx.h"               /* UART_TX_OnError() */
#include "circle_of_buffers.hpp"

/* Lines the circle holds; main.h may set its own */
#ifndef UART_RX_LINES
#define UART_RX_LINES 4
#endif

/*
 * Called from the RX interrupt each time a line is complete.
 * Weak and empty here; the reader defines it to wake itself.
 */
extern "C" __attribute__((weak)) void UART_RX_OnLine(void) {}

/* Private to the file instead of a static on every line. */
namespace {
struct RxLine
{
    char          data[UART_RX_LINE_SIZE];
    std::size_t   len;
};

/*
 * The link's RX: the RX interrupt (on_byte, on_error) at priority 0 fills the lines,
 * one reader (take, done) on its level takes them out. N: the lines the circle holds.
 *
 * Levels (knuth_kernel/README.md, "Across priority levels"): each side of the circle on
 * one level.
 *   - The producer (on_byte, on_error, drop; line_ and skipping_ too) runs in the UART
 *     interrupt, and on_error also in the TX DMA interrupt: HAL_UART_ErrorCallback after
 *     a TX DMA error, if ErrorCode still holds an RX error. Both are at priority 0
 *     (UART_RX_Init, UART_TX_Init), so neither preempts the other: one level. With
 *     USART1, CubeMX must give its UART and DMA interrupts the same priority.
 *   - The consumer (take, done) is one reader on one level. Unlike the TX's consumer,
 *     whose device interrupt keeps its callers apart, nothing orders two readers here:
 *     a second reader level needs masking or posting.
 */
template <std::size_t N>
class UartRx
{
public:
    void on_byte(std::uint8_t byte) noexcept;
    void on_error(std::uint32_t error) noexcept;
    const char* take(std::size_t* len) noexcept;
    void done() noexcept;
    std::uint32_t dropped() const noexcept;
    std::uint32_t refused() const noexcept;

private:
    void drop() noexcept;
    CircleOfBuffers<RxLine, N> circle_;

    /* The interrupt only */
    RxLine* line_ = nullptr;   // the yellow line being filled, or none yet
    bool skipping_ = false;    // dropping bytes up to the next '\n'

    /* Atomic: the interrupt counts, the reader reads */
    std::atomic<std::uint32_t> dropped_{0};
};

constinit UartRx<UART_RX_LINES> rx;
std::uint8_t rx_byte;          // the byte HAL receives into
}  // namespace ends

void UART_RX_Init(void)
{
#if LINK_OVER_STLINK
    HAL_NVIC_SetPriority(LPUART1_IRQn, 0, 0);
    HAL_NVIC_EnableIRQ(LPUART1_IRQn);
#endif
    HAL_UART_Receive_IT(LINK_HUART, &rx_byte, 1);
}

/*
 * The RX interrupt, one byte. A line gets its buffer at its first byte: assign() gives
 * the same yellow buffer until release(), so a dropped line's buffer is kept for the
 * next one. '\n' releases a line that has bytes; an empty one is ignored.
 */
template <std::size_t N>
void UartRx<N>::on_byte(std::uint8_t byte) noexcept
{
    if (skipping_)
    {
        if (byte == '\n') skipping_ = false;   // the next byte starts a new line
        return;
    }

    if (byte == '\n')
    {
        if (line_ == nullptr || line_->len == 0) return;
        circle_.release();
        line_ = nullptr;
        UART_RX_OnLine();
        return;
    }

    if (line_ == nullptr)
    {
        line_ = circle_.assign();
        if (line_ == nullptr)                  // all lines full: lose this one
        {
            drop();
            return;
        }
        line_->len = 0;
    }

    if (line_->len == UART_RX_LINE_SIZE)       // too long: lose it
    {
        drop();
        return;
    }

    line_->data[line_->len++] = static_cast<char>(byte);
}

/*
 * The RX interrupt, from HAL_UART_ErrorCallback. An overrun lost a byte, so the line in
 * progress is damaged: skip it. Noise, framing and parity errors keep the byte (HAL goes on
 * receiving): the seal rejects the line. HAL stops receiving after an overrun, so restart;
 * while it still receives, the restart returns HAL_BUSY and changes nothing.
 */
template <std::size_t N>
void UartRx<N>::on_error(std::uint32_t error) noexcept
{
    if (error & HAL_UART_ERROR_ORE) drop();
    HAL_UART_Receive_IT(LINK_HUART, &rx_byte, 1);
}

/*
 * The interrupt: lose the line in progress and skip up to its '\n'. Counted once per
 * line. The yellow buffer, if any, is kept (emptied) for the next line.
 */
template <std::size_t N>
void UartRx<N>::drop() noexcept
{
    if (skipping_) return;
    skipping_ = true;
    if (line_ != nullptr) line_->len = 0;
    dropped_.fetch_add(1, std::memory_order_relaxed);
}

template <std::size_t N>
const char* UartRx<N>::take(std::size_t* len) noexcept
{
    const RxLine* line = circle_.start_operation();
    if (line == nullptr) return nullptr;
    *len = line->len;
    return line->data;
}

/* Without a take, operation_is_completed() refuses and counts */
template <std::size_t N>
void UartRx<N>::done() noexcept
{
    circle_.operation_is_completed();
}

template <std::size_t N>
std::uint32_t UartRx<N>::dropped() const noexcept
{
    return dropped_.load(std::memory_order_relaxed);
}

template <std::size_t N>
std::uint32_t UartRx<N>::refused() const noexcept
{
    return circle_.refused_operations();
}

/*
 * C adapters.
 */
const char* UART_RX_Take(std::size_t* len) { return rx.take(len); }
void UART_RX_Done(void) { rx.done(); }
std::uint32_t UART_RX_Dropped(void) { return rx.dropped(); }
std::uint32_t UART_RX_Refused(void) { return rx.refused(); }

#if LINK_OVER_STLINK
extern "C" void LPUART1_IRQHandler(void)
{
    HAL_UART_IRQHandler(LINK_HUART);
}
#endif

extern "C" void HAL_UART_RxCpltCallback(UART_HandleTypeDef* huart)
{
    if (huart != LINK_HUART) return;
    rx.on_byte(rx_byte);
    HAL_UART_Receive_IT(LINK_HUART, &rx_byte, 1);
}

extern "C" void HAL_UART_ErrorCallback(UART_HandleTypeDef* huart)
{
    if (huart != LINK_HUART) return;

    /* The TX DMA failed: its error code is reset at every start, so this is the current line */
    if (huart->hdmatx != nullptr &&(HAL_DMA_GetError(huart->hdmatx) & HAL_DMA_ERROR_TE)) UART_TX_OnError();

    /* The receiver's line errors; they never stop the TX */
    if (huart->ErrorCode & (HAL_UART_ERROR_PE | HAL_UART_ERROR_NE | HAL_UART_ERROR_FE |
                            HAL_UART_ERROR_ORE | HAL_UART_ERROR_RTO))
        rx.on_error(huart->ErrorCode);
}
