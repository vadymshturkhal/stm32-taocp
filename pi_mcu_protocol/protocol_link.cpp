#include "protocol_link.hpp"
#include <algorithm>
#include <charconv>
#include "kernel.hpp"
#include "kernel_port_priorities.hpp"
#include "seal.hpp"
#include "uart_tx.h"

constinit ProtocolLink proto_link;

void ProtocolLink::init(std::uint32_t now) noexcept
{

}

bool ProtocolLink::send_data(std::span<const std::uint32_t> fields, std::string_view text) noexcept
{

}

void ProtocolLink::line_received() noexcept
{

}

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

void ProtocolLink::go(WaitNode::NextInst state, std::uint32_t now) noexcept
{
    node_.set_next_inst(state);
    kernel.start(node_, now);   // immed: another line may be waiting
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
