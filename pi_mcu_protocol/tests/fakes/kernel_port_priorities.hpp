// kernel_port_priorities.hpp for the PC tests: the kernel object and kernel_add_operation,
// without the NVIC. A post only goes on the level's stack; the test runs the level itself
// (run_level in test_protocol_link.cpp), as PendSV would after the ring.
// The kernel is the real one: kernel.hpp, wait_list.hpp (levels 14 and 15 on the PC).
#pragma once
#include <cstdint>
#include "kernel.hpp"

constinit inline Kernel kernel;

template <std::uint8_t P>
inline bool kernel_add_operation(WakeNode& node, Operation op) noexcept
{
    return kernel.add_operation<P>(node, op);
}
