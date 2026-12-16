#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <span>
#include "wait_list.hpp"
#include "line_reader.hpp"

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

class ProtocolLink
{
public:
    static constexpr std::size_t LINE_SIZE = 64;

    // attach node to UART_TX_LEVEL + kernel.start, before kernel_port_start
    void init(std::uint32_t now) noexcept;

    // false: no session / too long / TX full
    [[nodiscard]] bool send_data(std::span<const std::uint32_t> fields, std::string_view text) noexcept;

    // RX ISR on '\n': kernel_add_operation<UART_TX_LEVEL>(node, wake)
    void line_received() noexcept;

private:
    // The states are steps (NEXTINST)
    static void boot(WaitNode&, std::uint32_t now) noexcept;
    static void listen(WaitNode&, std::uint32_t now) noexcept;
    static void syn_rcvd(WaitNode&, std::uint32_t now) noexcept;
    static void established(WaitNode&, std::uint32_t now) noexcept;
    static void last_ack(WaitNode&, std::uint32_t now) noexcept;

    // Input: one line per run
    std::optional<Message> next_message(std::uint32_t now) noexcept;
    void go(WaitNode::NextInst state, std::uint32_t now) noexcept;
    void wait(std::uint32_t now) noexcept;

    // Handlers
    void on_syn(std::uint32_t now) noexcept;
    void on_data(std::string_view rest) noexcept;
    void on_fin(std::uint32_t now) noexcept;  // FINACK -> last_ack
    void lose_session() noexcept;

    // Output
    // UART_TX_Begin, write, seal in place
    bool send(Msg type, std::span<const std::uint32_t> fields, std::string_view text = {}) noexcept;

    WakeNode node_{&ProtocolLink::boot,0};
    LineReader<LINE_SIZE> reader_;
    std::uint32_t last_heard_ = 0;
    std::uint32_t ack_ = 0;
    std::uint32_t bad_ = 0;
    std::uint32_t tx_refused_ = 0;

    // Check to UXTH
    std::uint16_t rx_expected_ = 0;
    std::uint16_t tx_seq_ = 0;
};
