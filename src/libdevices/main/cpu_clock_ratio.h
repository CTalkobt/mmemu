#pragma once

/**
 * A device that sets how fast a machine's CPU runs against its device
 * clock (the C64 Ultimate's turbo, u64_turbo). The JSON loader's
 * BA-aware scheduler (step_tick with a baSource) asks it on every CPU cycle:
 * the CPU runs cpuCyclesPerPhi() cycles in each phi cycle, and waits out
 * the cycles the VIC-II holds BA low only while cpuWaitsForBa().
 */
class ICpuClockRatio {
public:
    virtual ~ICpuClockRatio() = default;
    /** CPU cycles in one phi (device) cycle: 1 for a stock C64. */
    virtual int cpuCyclesPerPhi() const = 0;
    /** Whether the CPU halts while BA is low (bad lines, sprite fetches). */
    virtual bool cpuWaitsForBa() const = 0;
};
