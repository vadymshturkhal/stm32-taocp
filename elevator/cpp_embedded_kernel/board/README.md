# The elevator on the STM32G4 board

The [C++ elevator](..) on the [Knuth kernel](../../../knuth_kernel), as
applications for a NUCLEO-G431RB CubeIDE project. Each folder is one variant;
they share the elevator sources, the kernel and its
[STM32G4 port](../../../knuth_kernel/port/stm32g4).

| Folder | Variant | Numbers |
|--------|---------|---------|
| [`pendsv/`](pendsv) | Kernel-Elevator's application: the kernel on two levels, woken by TIM2's compares, SysTick off (`HAL_GetTick()` from TIM2). The name is from its first version, one level in PendSV | [RESULTS.md](../../../knuth_kernel/RESULTS.md); the first version's in [its README](pendsv) |

Each variant's README says which file goes where in the project, how to set it
up and how to read the results.
