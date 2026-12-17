#pragma once
#include <atomic>
#include <cstdint>
#include "libcore/main/icore.h"
#include "libcore/main/machine_desc.h"
#include "libdebug/main/debug_context.h"

/**
 * Stepping shared by the CLI's debug servers (GDB, serial and VICE monitors).
 */
namespace machine_step {

/** Scheduler ticks one instruction may take before giving up (a halted CPU). */
constexpr int MAX_STEP_TICKS = 10000000;

/** One tick: the machine's schedulerStep, so its chips keep time with the
 *  CPU as in a normal run, else the CPU alone (#439). */
inline void tick(MachineDescriptor* machine, ICore* cpu) {
    if (machine && machine->schedulerStep) machine->schedulerStep(*machine);
    else cpu->step();
}

/**
 * One instruction (#444). Leaving the pause skips a breakpoint at PC for this
 * instruction, as `c` does (#438). A scheduler tick can run only the devices
 * (a DMA byte, a badline), so it ticks until the CPU has run: its cycles or PC
 * moved. `stop`, if given, ends the wait early.
 */
inline void instruction(MachineDescriptor* machine, ICore* cpu, DebugContext* dbg,
                        const std::atomic<bool>* stop = nullptr) {
    if (!cpu) return;
    if (dbg) dbg->resume();
    const uint32_t pc0 = cpu->pc();
    const uint64_t cycles0 = cpu->cycles();
    bool resumed = false;
    for (int i = 0; i < MAX_STEP_TICKS && !(stop && *stop); ++i) {
        tick(machine, cpu);
        if (cpu->cycles() != cycles0 || cpu->pc() != pc0) break;
        if (dbg && dbg->isPaused()) {
            // A breakpoint at PC set since the stop: it pauses once, then the
            // resume skips it for the instruction
            if (resumed) break;
            dbg->resume();
            resumed = true;
        }
    }
}

}  // namespace machine_step
