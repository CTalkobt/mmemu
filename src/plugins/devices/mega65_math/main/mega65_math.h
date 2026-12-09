#pragma once
#include "libdevices/main/io_handler.h"
#include <cstring>
#include <string>

/**
 * MEGA65 Hardware Math Accelerator + RNG + Cycle Counters
 *
 * Register map (base $D700, 256 bytes):
 *
 *   $D70F        MATHBUSY — bit 7: DIVBUSY (0 = result valid, always 0 in emu)
 *
 *   $D768-$D76F  DIVOUT   — MULTINA / MULTINB as 32.32 fixed point ($D768-$D76B
 *                           the fraction, $D76C-$D76F the whole part), as
 *                           fast_divide.vhdl computes it (Goldschmidt, with its
 *                           rounding); a zero divisor leaves the last result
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

    // Update frame counter (called at start of each video frame)
    void resetFrameCounter() { m_frameCounter = 0; }

    std::vector<std::string> deviceAliases() const override { return {"MEGA65MATH", "MATH"}; }

private:
    void computeMultiply();
    void computeDivide();
public:
    /** fast_divide.vhdl's 32.32 quotient of n / d (d non-zero). */
    static uint64_t hardwareDivide(uint32_t n, uint32_t d);
private:
    void advanceRng();
    void updateCycleCounters();

    uint32_t m_base;
    std::string m_name{"MEGA65 Math"};
    uint8_t m_regs[256];
    uint32_t m_rngState;        // LFSR state
    uint32_t m_phiCounter;      // Total PHI cycles ($D7F2-$D7F5)
    uint32_t m_frameCounter;    // Frame cycle counter ($D7F6-$D7F9)
};
