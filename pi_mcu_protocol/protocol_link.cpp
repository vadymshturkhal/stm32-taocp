#include "protocol_link.h" 
#include "protocol_link.hpp"
#include <algorithm>
#include <charconv>
#include "main.h"
#include "kernel.hpp"
#include "kernel_port_priorities.hpp"
#include "seal.hpp"
#include "uart_tx.h"
#include "uart_rx.h"

#ifndef UART_TX_LEVEL
#error "UART_TX_LEVEL (main.h): the kernel level that runs the link"
#endif

constinit ProtocolLink proto_link;

void ProtocolLink::init(std::uint32_t now) noexcept
{
    kernel.attach<UART_TX_LEVEL>(node_);
    kernel.start(node_, now);
}

bool ProtocolLink::send_data(std::span<const std::uint32_t> fields, std::string_view text) noexcept
{

}

void ProtocolLink::line_received() noexcept
{
    kernel_add_operation<UART_TX_LEVEL>(node_, Operation::wake());
}

/* ----The states are steps (NEXTINST)---- */

/* Send RST->listen. */
void ProtocolLink::boot(WaitNode&, std::uint32_t now) noexcept
{
    proto_link.send(Msg::RST, {});   // refused: counted in tx_refused_
    proto_link.go(&listen, now);
}

void ProtocolLink::listen(WaitNode&, std::uint32_t now) noexcept
{

}

void ProtocolLink::syn_rcvd(WaitNode&, std::uint32_t now) noexcept
{

}
void ProtocolLink::established(WaitNode&, std::uint32_t now) noexcept
{

}
void ProtocolLink::last_ack(WaitNode&, std::uint32_t now) noexcept
{

}

/*
 * The next good line from RX, or nullopt when none is waiting. A bad line (seal or type)
 * is counted in bad_ and given back here. A good line stays taken: rest points into the
 * RX buffer, so the caller calls UART_RX_Done() after handling it.
 */
std::optional<Message> ProtocolLink::next_message(std::uint32_t now) noexcept
{
    std::size_t len = 0;
    while (const char* const raw = UART_RX_Take(&len))
    {
        if (const std::optional<std::string_view> body = unseal({raw, len}))
        {
            // The type: a number up to BEAT, then the end or a space
            unsigned type = 0;
            const char* const end = body->data() + body->size();
            const auto [after, ec] = std::from_chars(body->data(), end, type);

            if (ec == std::errc{} && type <= static_cast<unsigned>(Msg::BEAT)
                && (after == end || *after == ' '))
            {
                std::string_view rest = body->substr(static_cast<std::size_t>(after - body->data()));
                if (!rest.empty()) rest.remove_prefix(1);   // the space

                last_heard_ = now;
                return Message{static_cast<Msg>(type), rest};
            }
        }

        ++bad_;
        UART_RX_Done();
    }

    return std::nullopt;
}

void ProtocolLink::go(WaitNode::NextInst state, std::uint32_t now) noexcept
{
    node_.set_next_inst(state);
    kernel.start(node_, now);   // immed: another line may be waiting
}

void ProtocolLink::wait(std::uint32_t now) noexcept
{

}

/* ----Handlers----*/

void ProtocolLink::on_syn(std::uint32_t now) noexcept
{

}

void ProtocolLink::on_data(std::string_view rest) noexcept
{

}

/* FINACK -> last_ack. */
void ProtocolLink::on_fin(std::uint32_t now) noexcept
{

}

void ProtocolLink::lose_session() noexcept
{

}

bool ProtocolLink::send(Msg type, std::span<const std::uint32_t> fields, std::string_view text) noexcept
{
    char* const buf = UART_TX_Begin();
    if (!buf)
    {
        ++tx_refused_;
        return false;
    }

    // Leave room for "*XXXX\r\n". A return before Commit loses nothing: the next Begin gets the same buffer
    char* p = buf;
    char* const end = buf + UART_TX_LINE_SIZE - SEAL_SIZE;

    // The type is a number too
    const auto [after_type, type_ec] = std::to_chars(p, end, static_cast<unsigned>(type));
    if (type_ec != std::errc{}) return false;
    p = after_type;

    for (const std::uint32_t field : fields)
    {
        if (p == end) return false;
        *p++ = ' ';
        const auto [next, ec] = std::to_chars(p, end, field);
        if (ec != std::errc{}) return false;
        p = next;
    }

    if (!text.empty())
    {
        if (static_cast<std::size_t>(end - p) < 1 + text.size()) return false;
        *p++ = ' ';
        p = std::ranges::copy(text, p).out;
    }

    // seal refuses '\r', '\n' and non-ASCII in the body
    const std::string_view line = seal(std::span{buf, UART_TX_LINE_SIZE}, static_cast<std::size_t>(p - buf));
    if (line.empty()) return false;

    return UART_TX_Commit(line.size()) == UART_TX_OK;
}

/*
 * C adapters.
 */

void PROTOCOL_LINK_Init(uint32_t now_us)
{
    proto_link.init(now_us);
}

void UART_RX_OnLine()
{
    proto_link.line_received();
}
