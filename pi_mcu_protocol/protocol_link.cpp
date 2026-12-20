/*
 * protocol_link.cpp - the link on the kernel. The link is its own WakeNode on
 * UART_TX_LEVEL; its states are member functions, each run as a kernel step through
 * step<S> (protocol_link.hpp), so NEXTINST is the state.
 */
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

/* Weak and empty here; the app defines it (protocol_link.h). */
extern "C" __attribute__((weak)) void PROTOCOL_LINK_OnData(std::uint16_t, const char*, std::size_t) {}

void ProtocolLink::init(std::uint32_t now) noexcept
{
    kernel.attach<UART_TX_LEVEL>(*this);
    kernel.start(*this, now);
}

/*
 * Calls only from UART_TX_LEVEL.
 */
bool ProtocolLink::send_data(std::span<const std::uint32_t> fields, std::string_view text) noexcept
{
    if (get_next_inst() != &step<&ProtocolLink::established>) return false;   // no session
    if (fields.size() > MAX_DATA_FIELDS) return false;

    // <seq> goes first, then the caller's fields
    std::uint32_t all[1 + MAX_DATA_FIELDS];
    all[0] = tx_seq_;
    std::ranges::copy(fields, all + 1);

    if (!send(Msg::DATA, std::span{all, 1 + fields.size()}, text)) return false;

    tx_seq_ = static_cast<std::uint16_t>(tx_seq_ + 1);
    return true;
}

void ProtocolLink::line_received() noexcept
{
    kernel_add_operation<UART_TX_LEVEL>(*this, Operation::wake());
}

/* ----The states are steps (NEXTINST)---- */

/* Send RST->listen. */
void ProtocolLink::boot(std::uint32_t now) noexcept
{
    send(Msg::RST, {});   // refused: counted in tx_refused_
    go(&step<&ProtocolLink::listen>, now);
}

/*
 * Listen for a new session: wait for SYN.
 *
 * 1. Look at next_message(), and return if it's empty;
 * 2. If Message type is SYN: create a new session;
 * 3. If Message type is DATA, FIN or BEAT, Pi thinks a session is open while MCU has none.
 * Either
 *  - the MCU reset in the middle of a session (power, flash, the watchdog), or
 *  - the MCU dropped the session after a timeout, and the Pi hasn't noticed yet.
 * The RST tells the Pi at once to send SYN, instead of resending DATA until its own timeout;
 * 4. Give the msg->rest's buffer back to RX;
 * 5. Set the next state and put the node back on WAIT list.
 */
void ProtocolLink::listen(std::uint32_t now) noexcept
{
    // 1. 
    const std::optional<Message> msg = next_message(now);
    if (!msg) return;

    NextInst next = &step<&ProtocolLink::listen>;

    switch (msg->type)
    {
        // 2.
        case Msg::SYN:
            if (on_syn()) next = &step<&ProtocolLink::syn_rcvd>; 
            break;
        
        // 3.
        case Msg::DATA:
        case Msg::FIN:
        case Msg::BEAT: 
            send(Msg::RST, {}); 
            break;
        // ACK, SYNACK, FINACK, RST
        default: 
            break;
    }

    // 4. Give the msg->rest's buffer back to RX
    UART_RX_Done();

    // 5. Set the next state and put the node back on WAIT list
    go(next, now);
}

/* 
 * TCP's SYN-RECEIVED.
 * 1. Look at next_message(), and if it is empty:
 *  - If timeout expires: send reset signal and go to listen;
 *  - Else re-hold;
 * 2. If ACK or DATA received: connection established and DATA goes to on_data();
 * 3. If SYN: call on_syn; If FIN, BEAT: send RST and set next state to listen;
 * 4. Give the msg->rest's buffer back to RX;
 * 5. Set the next state and put the node back on WAIT list.
 */
void ProtocolLink::syn_rcvd(std::uint32_t now) noexcept
{
    // 1. 
    const std::optional<Message> msg = next_message(now);
    if (!msg)
    {
        // Timeout branch
        if (now - last_heard_ >= TIMEOUT_US)
        {
            send(Msg::RST, {});
            go(&step<&ProtocolLink::listen>, now);
        }
        else
        {
            wait();
        }
        return;
    }

    NextInst next = &step<&ProtocolLink::syn_rcvd>;

    switch (msg->type)
    {
        // 2.
        case Msg::ACK:
            next = &step<&ProtocolLink::established>;
            break;
        case Msg::DATA:
            next = &step<&ProtocolLink::established>;
            set_next_inst(next);   // open before on_data: the app's reply needs it
            on_data(msg->rest);
            break;
        // 3.
        case Msg::SYN:
            (void) on_syn();
            break;
        case Msg::FIN:
        case Msg::BEAT:
            send(Msg::RST, {});
            next = &step<&ProtocolLink::listen>;
            break;
        // SYNACK, FINACK, RST
        default:
            break;
    }

    // 4.
    UART_RX_Done();

    // 5.
    go(next, now);
}

/*
 * 1. Look at next_message(), and if it is empty:
 *  - If timeout expires: call lose_session() and set next state to listen;
 *  - Else wait;
 * 2. If DATA received: go to on_data();
 * 3. If BEAT: send beat and flow-control credit;
 * 4. Check on_fin and if it is true: set next state to last_ack;
 * 5. Check on_syn() and if it is true: set next state to syn_rcvd;
 * 6. Give the msg->rest's buffer back to RX;
 * 7. Set the next state and put the node back on WAIT list.
 */
void ProtocolLink::established(std::uint32_t now) noexcept
{
    // 1. 
    const std::optional<Message> msg = next_message(now);
    if (!msg)
    {
        // Timeout branch
        if (now - last_heard_ >= TIMEOUT_US)
        {
            lose_session();
            go(&step<&ProtocolLink::listen>, now);
        }
        else
        {
            wait();
        }
        return;
    }

    NextInst next = &step<&ProtocolLink::established>;

    switch (msg->type)
    {
        // 2.
        case Msg::DATA:
            on_data(msg->rest);
            break;
        // 3.
        case Msg::BEAT:
        {
            const std::uint32_t fields[] = {wire_ack()};
            send(Msg::BEAT, fields);
            break;
        }
        // 4.
        case Msg::FIN:
            if (on_fin()) next = &step<&ProtocolLink::last_ack>;
            break;
        // 5.
        case Msg::SYN:
            if (on_syn()) next = &step<&ProtocolLink::syn_rcvd>;
            break;
        // Others
        default:
            break;
    }

    // 6.
    UART_RX_Done();

    // 7.
    go(next, now);
}

/* 
 * Shows how many of the Pi's lines no longer take up a slot in the MCU's RX buffer.
 */
std::uint32_t ProtocolLink::wire_ack() const noexcept 
{ 
    return ack_ + UART_RX_Dropped(); 
}

/*
 * 1. Look at next_message(), and if it is empty:
 *  - If timeout expires: go to listen;
 *  - Else wait;
 * 2. If ACK received: set next state to listen();
 * 3. If FIN: invoke on_fin();
 * 4. Check on_syn() and if it is true: set next state to syn_rcvd;
 * 5. Give the msg->rest's buffer back to RX;
 * 6. Set the next state and put the node back on WAIT list.
 */
void ProtocolLink::last_ack(std::uint32_t now) noexcept
{
    // 1. 
    const std::optional<Message> msg = next_message(now);
    if (!msg)
    {
        // Timeout branch
        if (now - last_heard_ >= TIMEOUT_US) go(&step<&ProtocolLink::listen>, now);
        else wait();
        return;
    }

    NextInst next = &step<&ProtocolLink::last_ack>;

    switch (msg->type)
    {
        // 2.
        case Msg::ACK:
            next = &step<&ProtocolLink::listen>;
            break;
        // 3.
        case Msg::FIN:
            (void)on_fin();
            break;
        // 4.
        case Msg::SYN:
            if (on_syn()) next = &step<&ProtocolLink::syn_rcvd>;
            break;
        // Others
        default:
            break;
    }

    // 5.
    UART_RX_Done();

    // 6.
    go(next, now);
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
        ++ack_;   // good or bad, this line is taken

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

void ProtocolLink::go(NextInst state, std::uint32_t now) noexcept
{
    set_next_inst(state);
    kernel.start(*this, now);   // immed: another line may be waiting
}

void ProtocolLink::wait() noexcept
{
    kernel.hold_until(*this, last_heard_ + TIMEOUT_US);
}

/* ----Handlers----*/

/* A new session: SYN is taken in any state. */
bool ProtocolLink::on_syn() noexcept
{
    dropped_at_syn_ = UART_RX_Dropped();
    bad_at_syn_ = bad_;
    rx_expected_ = 0;
    tx_seq_ = 0;
    delivered_any_ = false;

    const std::uint32_t fields[] = {ack_ + dropped_at_syn_, UART_RX_LINES, VERSION};
    return send(Msg::SYNACK, fields);
}

void ProtocolLink::on_data(std::string_view rest) noexcept
{
    std::uint16_t seq = 0;
    const char* const end = rest.data() + rest.size();
    const auto [after, ec] = std::from_chars(rest.data(), end, seq);
    if (ec != std::errc{} || (after != end && *after != ' ')) return;

    std::string_view payload = rest.substr(static_cast<std::size_t>(after - rest.data()));
    if (!payload.empty()) payload.remove_prefix(1);   // the space

    if (seq == rx_expected_)
    {
        PROTOCOL_LINK_OnData(seq, payload.data(), payload.size());
        rx_expected_ = static_cast<std::uint16_t>(rx_expected_ + 1);
        delivered_any_ = true;
    }
    else if (!(delivered_any_ && seq == static_cast<std::uint16_t>(rx_expected_ - 1)))
    {
        return;
    }
    
    const std::uint32_t fields[] = {seq, wire_ack()};
    send(Msg::ACK, fields);
}

/* FINACK -> last_ack. */
bool ProtocolLink::on_fin() noexcept
{
    const std::uint32_t fields[] = {wire_ack(), UART_RX_Dropped() - dropped_at_syn_, bad_ - bad_at_syn_};
    return send(Msg::FINACK, fields);
}

void ProtocolLink::lose_session() noexcept
{
    send(Msg::RST, {});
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
