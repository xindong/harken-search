#include "platform/system.h"

#include <chrono>
#include <iostream>
#include <thread>

int main() {
    using namespace std::chrono_literals;

    const auto start = Platform::QueryCurrentProcessCpuTime();
    std::this_thread::sleep_for(250ms);
    const auto idle = Platform::QueryCurrentProcessCpuTime();
    const auto deadline = std::chrono::steady_clock::now() + 250ms;
    volatile uint64_t work = 1;
    while (std::chrono::steady_clock::now() < deadline) {
        work = work * 31 + 1;
    }
    const auto busy = Platform::QueryCurrentProcessCpuTime();
    const auto memory = Platform::QueryCurrentProcessMemoryUsage();
    bool ok = true;
    if (!start || !idle || !busy) {
        std::cerr << "FAIL: native process CPU time is unavailable\n";
        ok = false;
    } else if (start->logicalProcessorCount == 0 || idle->logicalProcessorCount == 0 ||
               busy->logicalProcessorCount == 0 || idle->userAndKernel100ns < start->userAndKernel100ns ||
               busy->userAndKernel100ns < idle->userAndKernel100ns) {
        std::cerr << "FAIL: cumulative CPU time or logical processor count is invalid\n";
        ok = false;
    } else {
        const auto idleDelta = idle->userAndKernel100ns - start->userAndKernel100ns;
        const auto busyDelta = busy->userAndKernel100ns - idle->userAndKernel100ns;
        std::cout << "idle_100ns=" << idleDelta << " busy_100ns=" << busyDelta
                  << " logical_processors=" << busy->logicalProcessorCount << '\n';
        if (busyDelta <= idleDelta || busyDelta < 100000) {
            std::cerr << "FAIL: short workload did not increase measured CPU time\n";
            ok = false;
        }
    }
    if (memory.status != Platform::ProcessMemoryUsageStatus::Success || memory.privateUsageBytes == 0) {
        std::cerr << "FAIL: native process memory is unavailable or zero\n";
        ok = false;
    } else {
        std::cout << "memory_footprint_bytes=" << memory.privateUsageBytes << '\n';
    }
    return ok ? 0 : 1;
}
