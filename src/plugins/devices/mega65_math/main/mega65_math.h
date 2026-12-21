#pragma once
#include "libdevices/main/io_handler.h"
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>

/**
 * MEGA65 Hardware Math Accelerator + RNG + Cycle Counters
 *
 * Register map (base $D700, 256 bytes):
 *
 *   $D70F        MATHBUSY — bit 7: DIVBUSY, decoded by the DMA plugin (divBusy())
 *
 *   $D768-$D76F  DIVOUT   — MULTINA / MULTINB as 32.32 fixed point ($D768-$D76B
 *                           the fraction, $D76C-$D76F the whole part), as
 *                           fast_divide.vhdl computes it (Goldschmidt, with its
 *                           rounding); a zero divisor leaves the last result.
 *                           The divider is busy for 2 + its steps (up to 6)
 *                           clocks of 40.5 MHz after a write to $D770-$D777,
 *                           and DIVOUT keeps the last result till it is done
 *                           (setClock; without a clock it is done at once)
 *
 *   $D770-$D773  MULTINA  — Multiplicand and dividend (32-bit LE)
 *   $D774-$D777  MULTINB  — Multiplier and divisor (32-bit LE)
 *   $D778-$D77F  MULTOUT  — Product (64-bit LE, always valid)
 *
 *   $D7EF        RNDREG   — Random byte (read advances LFSR)
 *   $D7FE        RNGSTAT  — bit 7: 1 = RNG not ready (always 0 in emu)
 *
 *   $D7F2-$D7F5  PHICYC   — Total PHI cycles (32-bit LE, read-only)
 *   $D7F6-$D7F9  FRMECY   — Frame cycle counter (32-bit LE, read-only)
 */
class Mega65MathDevice : public IOHandler {
public:
    explicit Mega65MathDevice(uint32_t base = 0xD700);
    virtual ~Mega65MathDevice() = default;

    const char* name() const override { return m_name.c_str(); }
    uint32_t    baseAddr() const override { return m_base; }
    uint32_t    addrMask() const override { return 0xFF; } // 256 bytes

    void setName(const std::string& n) override { m_name = n; }
    void setBaseAddr(uint32_t a) override { m_base = a; }

    void reset() override;
    bool ioRead (IBus* bus, uint32_t addr, uint8_t* val) override;
    /** ioRead without advancing the random number generator ($D7EF). */
    bool ioPeek (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) override;
    void tick(uint64_t cycles) override;

    /** The machine's clock in 40.5 MHz cycles, which times the divider. */
    void setClock(std::function<uint64_t()> now) { m_now = std::move(now); }
    /** The machine's count of CPU cycles: the cycle counters follow it when
     *  read, and the device needs no tick. */
    void setCycleSource(const uint64_t* cycles) { m_cycleSrc = cycles; m_cycleSeen = cycles ? *cycles : 0; }
    /** $D710, the CPU's control (gs4510.vhdl): bit 0 BADLEN (badlines stall
     *  the CPU), 1 SLIEN (7-cycle interrupts below full speed), 2 VDCSEN,
     *  3 BRCOST (taken branches cost at 1/2 MHz), 4-5 BADEXTRA (a badline is
     *  40 + this). Reset $3B; reads 0 in bits 6-7. */
    static constexpr uint8_t CPU_CONTROL_RESET = 0x3B;
    uint8_t cpuControl() const { return m_regs[0x10]; }
    /** Called with $D710's value on each write and at reset. */
    void setCpuControlHook(std::function<void(uint8_t)> fn) { m_cpuControlHook = std::move(fn); }
    /** $D70F bit 7: a divide is in progress. */
    bool divBusy();

    // Update frame counter (called at start of each video frame)
    void resetFrameCounter() { catchUpTicks(); m_frameCounter = 0; updateCycleCounters(); }

    std::vector<std::string> deviceAliases() const override { return {"MEGA65MATH", "MATH"}; }

private:
    void computeMultiply();
    void computeDivide();
public:
    /** fast_divide.vhdl's 32.32 quotient of n / d (d non-zero). */
    static uint64_t hardwareDivide(uint32_t n, uint32_t d, int* steps = nullptr);
private:
    void settleDivide();
    void advanceRng();
    void updateCycleCounters();
    void syncCycleCounters();

    uint32_t m_base;
    std::string m_name{"MEGA65 Math"};
    uint8_t m_regs[256];
    uint32_t m_rngState;        // LFSR state
    uint32_t m_phiCounter;      // Total PHI cycles ($D7F2-$D7F5)
    uint32_t m_frameCounter;    // Frame cycle counter ($D7F6-$D7F9)
    std::function<uint64_t()> m_now;
    std::function<void(uint8_t)> m_cpuControlHook;
    const uint64_t* m_cycleSrc = nullptr;
    uint64_t m_cycleSeen = 0;   // *m_cycleSrc as the counters last took it
    bool     m_divRunning = false;
    uint64_t m_divDoneAt = 0;   // clock the running divide outputs at
    uint64_t m_divResult = 0;   // its quotient
};
