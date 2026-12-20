#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <span>
#include "wait_list.hpp"

// Without default numbers it will init SYN,ACK...BEAT with 0,1..7
enum class Msg : std::uint8_t
{
    SYN = 0,
    ACK = 1,
    DATA = 2,
    FIN = 3,
    SYNACK = 4,
    FINACK = 5,
    RST = 6,
    BEAT = 7
};

// rest: the fields after the type
struct Message { Msg type; std::string_view rest; };

/*
 * The link is its own kernel node (a WakeNode base, not a node_ member). The kernel
 * hands a step the WaitNode& it runs, and that node IS this link, so step<S> gets the
 * link back with a downcast (as PrimesNode does) and calls state S on it. The states
 * are ordinary member functions: no global inside, and more than one link can exist.
 * The base is private: nobody outside can hold, cancel or restart the link.
 */
class ProtocolLink : private WakeNode
{
public:
    constexpr ProtocolLink() noexcept : WakeNode{&step<&ProtocolLink::boot>, 0} {}

    // attach to UART_TX_LEVEL + kernel.start, before kernel_port_start
    void init(std::uint32_t now) noexcept;

    // DATA fields after <seq>: EVENT has 12 (kind + 11); as in the C spec
    static constexpr std::size_t MAX_DATA_FIELDS = 15;

    // false: no session / more than MAX_DATA_FIELDS / too long / TX full. UART_TX_LEVEL only.
    [[nodiscard]] bool send_data(std::span<const std::uint32_t> fields, std::string_view text = {}) noexcept;

    // RX ISR on '\n': kernel_add_operation<UART_TX_LEVEL>(*this, wake)
    void line_received() noexcept;

private:
    // A state: a member function the kernel runs through step<S>
    using State = void (ProtocolLink::*)(std::uint32_t now) noexcept;

    /*
     * The NEXTINST of state S. node is this link's own WakeNode base: two downcasts
     * (WaitNode -> WakeNode -> ProtocolLink) get the link back. One function per state,
     * each with its own address, so get_next_inst() still tells the state.
     */
    template <State S>
    static void step(WaitNode& node, std::uint32_t now) noexcept
    {
        ProtocolLink& link = static_cast<ProtocolLink&>(static_cast<WakeNode&>(node));
        (link.*S)(now);
    }

    // The states
    void boot(std::uint32_t now) noexcept;
    void listen(std::uint32_t now) noexcept;
    void syn_rcvd(std::uint32_t now) noexcept;
    void established(std::uint32_t now) noexcept;
    void last_ack(std::uint32_t now) noexcept;

    // next_message will skip bad lines in a loop
    std::optional<Message> next_message(std::uint32_t now) noexcept;
    void go(NextInst state, std::uint32_t now) noexcept;
    void wait() noexcept;

    // Handlers
    // false: SYNACK refused (TX full), stay in the state; the Pi sends SYN again
    [[nodiscard]] bool on_syn() noexcept;
    void on_data(std::string_view rest) noexcept;
    [[nodiscard]] bool on_fin() noexcept;  // FINACK -> last_ack
    void lose_session() noexcept;

    // Output
    // UART_TX_Begin, write, seal in place
    bool send(Msg type, std::span<const std::uint32_t> fields, std::string_view text = {}) noexcept;
    [[nodiscard]] std::uint32_t wire_ack() const noexcept;

    std::uint32_t last_heard_ = 0;
    std::uint32_t ack_ = 0;              // lines taken, good and bad; the wire ack adds UART_RX_Dropped()
    std::uint32_t bad_ = 0;
    std::uint32_t tx_refused_ = 0;

    // FINACK reports the counts since SYN
    std::uint32_t bad_at_syn_ = 0;
    std::uint32_t dropped_at_syn_ = 0;
    bool delivered_any_ = false;         // a DATA was delivered: a resend of seq - 1 gets its ACK again

    // NOTE: Check uint16_t to UXTH
    std::uint16_t rx_expected_ = 0;
    std::uint16_t tx_seq_ = 0;

    static constexpr std::uint32_t TIMEOUT_US = 4'000'000;

    // In SYNACK. 3: the window counts lines (UART_RX_LINES), not bytes
    static constexpr std::uint32_t VERSION = 3;
};
