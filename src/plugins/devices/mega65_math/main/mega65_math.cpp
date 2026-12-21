#include "mega65_math.h"
#include "include/mmemu_plugin_api.h"
#include <cstring>

// Offsets from base ($D700)
static constexpr int OFF_MATHBUSY = 0x0F; // $D70F — bit 7 = DIVBUSY
// $D711-$D75F are the audio DMA's (gs4510.vhdl)
static bool isAudioDma(uint32_t off) { return off >= 0x11 && off <= 0x5F; }

static constexpr int OFF_DIVOUT   = 0x68; // $D768-$D76F: MULTINA / MULTINB, 32.32
static constexpr int OFF_MULTINA  = 0x70; // $D770-$D773 (also the dividend)
static constexpr int OFF_MULTINB  = 0x74; // $D774-$D777
static constexpr int OFF_MULTOUT  = 0x78; // $D778-$D77F (8 bytes)
static constexpr int OFF_RNDREG   = 0xEF; // $D7EF — random byte
static constexpr int OFF_RNGSTAT  = 0xFE; // $D7FE — bit 7 = RNG not ready
static constexpr int OFF_PHICYC   = 0xF2; // $D7F2-$D7F5 — PHI cycle counter (32-bit LE)
static constexpr int OFF_FRMECY   = 0xF6; // $D7F6-$D7F9 — Frame cycle counter (32-bit LE)

static void store64(uint8_t* dst, uint64_t val) {
    for (int i = 0; i < 8; ++i)
        dst[i] = (val >> (i * 8)) & 0xFF;
}

static uint32_t load32(const uint8_t* src) {
    return src[0] | (uint32_t(src[1]) << 8)
         | (uint32_t(src[2]) << 16) | (uint32_t(src[3]) << 24);
}

Mega65MathDevice::Mega65MathDevice(uint32_t base)
    : m_base(base), m_rngState(0xACE1u), m_phiCounter(0), m_frameCounter(0) {
    std::memset(m_regs, 0, sizeof(m_regs));
    m_regs[0x10] = CPU_CONTROL_RESET;
    advanceRng();
    updateCycleCounters();
    // Its ticks only count: the registry hands them over before a read (#490)
    setTickNeeded(false);
}

void Mega65MathDevice::reset() {
    catchUpTicks();
    std::memset(m_regs, 0, sizeof(m_regs));
    m_rngState = 0xACE1u;
    m_phiCounter = 0;
    m_frameCounter = 0;
    m_divRunning = false;
    m_divDoneAt = 0;
    m_divResult = 0;
    m_cycleSeen = m_cycleSrc ? *m_cycleSrc : 0;
    advanceRng();
    updateCycleCounters();
    m_regs[0x10] = CPU_CONTROL_RESET;
    if (m_cpuControlHook) m_cpuControlHook(m_regs[0x10]);
}

void Mega65MathDevice::advanceRng() {
    // 32-bit Galois LFSR (maximal-length, taps: 32,22,2,1)
    uint32_t lsb = m_rngState & 1;
    m_rngState >>= 1;
    if (lsb) m_rngState ^= 0xD0000001u;
    m_regs[OFF_RNDREG] = (uint8_t)(m_rngState & 0xFF);
    m_regs[OFF_RNGSTAT] = 0; // always ready in emulator
}

void Mega65MathDevice::updateCycleCounters() {
    // Update $D7F2-$D7F5 (PHI cycle counter, 32-bit LE)
    m_regs[OFF_PHICYC]     = (m_phiCounter >> 0) & 0xFF;
    m_regs[OFF_PHICYC + 1] = (m_phiCounter >> 8) & 0xFF;
    m_regs[OFF_PHICYC + 2] = (m_phiCounter >> 16) & 0xFF;
    m_regs[OFF_PHICYC + 3] = (m_phiCounter >> 24) & 0xFF;

    // Update $D7F6-$D7F9 (Frame cycle counter, 32-bit LE)
    m_regs[OFF_FRMECY]     = (m_frameCounter >> 0) & 0xFF;
    m_regs[OFF_FRMECY + 1] = (m_frameCounter >> 8) & 0xFF;
    m_regs[OFF_FRMECY + 2] = (m_frameCounter >> 16) & 0xFF;
    m_regs[OFF_FRMECY + 3] = (m_frameCounter >> 24) & 0xFF;
}

void Mega65MathDevice::syncCycleCounters() {
    if (!m_cycleSrc) return;
    const uint64_t now = *m_cycleSrc;
    tick(now - m_cycleSeen);
    m_cycleSeen = now;
}

void Mega65MathDevice::tick(uint64_t cycles) {
    // Increment cycle counters
    m_phiCounter += (uint32_t)cycles;
    m_frameCounter += (uint32_t)cycles;

    // Update register shadows
    updateCycleCounters();
}

void Mega65MathDevice::computeMultiply() {
    uint64_t a = load32(&m_regs[OFF_MULTINA]);
    uint64_t b = load32(&m_regs[OFF_MULTINB]);
    store64(&m_regs[OFF_MULTOUT], a * b);
}

// The divider (mega65-core fast_divide.vhdl): not a long division but six
// Goldschmidt steps on 68-bit fixed point numbers, rounding at each, so the
// 32.32 result is usually the rounded quotient and sometimes one more than
// the truncated one where that is not the nearest. Numbers are three 32-bit
// words, least significant first (as xemu's model of the same VHDL).
namespace {

void fdivMul(const uint32_t* a, const uint32_t* b, uint32_t* p) {   // p[6] = a[3] * b[3]
    for (int i = 0; i < 6; i++) p[i] = 0;
    for (int i = 0; i < 3; i++) {
        uint64_t carry = 0;
        for (int j = 0; j < 3; j++) {
            uint64_t t = (uint64_t)a[i] * b[j] + p[i + j] + carry;
            p[i + j] = (uint32_t)t;
            carry = t >> 32;
        }
        p[i + 3] = (uint32_t)carry;
    }
}

// x = bits 135..68 of x * f, plus 1 if bit 67 is set (for dd, not when the
// result is all ones)
void fdivMulRound(uint32_t* x, const uint32_t* f, bool checkOnes) {
    uint32_t p[6];
    fdivMul(x, f, p);
    for (int i = 0; i < 3; i++) x[i] = (p[i + 2] >> 4) | (p[i + 3] << 28);
    x[2] &= 0xF;
    if ((p[2] >> 3) & 1) {
        if (checkOnes && x[0] == 0xFFFFFFFFu && x[1] == 0xFFFFFFFFu && x[2] == 0xF) return;
        if (!++x[0] && !++x[1]) x[2]++;
        x[2] &= 0xF;
    }
}

} // namespace

uint64_t Mega65MathDevice::hardwareDivide(uint32_t n, uint32_t d, int* stepsTaken) {
    // Normalise: dd = d shifted to bits 67..36, nn = n << (4 + leading zeros of d)
    uint32_t nn[3] = {0, 0, 0}, dd[3], f[3];
    int lz = 0;
    while (!(d & (0x80000000u >> lz))) lz++;
    dd[0] = 0;
    dd[1] = (d << lz) << 4;
    dd[2] = (d << lz) >> 28;
    const int sh = 4 + lz;
    nn[sh >> 5] = n << (sh & 31);
    if (sh & 31) nn[(sh >> 5) + 1] = n >> (32 - (sh & 31));
    int taken = 0;
    for (int steps = 5;; steps--) {
        taken++;
        // The end test looks at dd before this step's update
        const bool done = !steps || (dd[0] == 0xFFFFFFFFu && dd[1] == 0xFFFFFFFFu && dd[2] == 0xF);
        // f = 2 - dd (70 bits)
        f[0] = (uint32_t)-dd[0];
        f[1] = (uint32_t)(-dd[1] - (dd[0] != 0));
        f[2] = 0x20 - dd[2] - ((dd[0] != 0 || dd[1] != 0) ? 1 : 0);
        fdivMulRound(nn, f, false);
        fdivMulRound(dd, f, true);
        if (done) break;
    }
    if (stepsTaken) *stepsTaken = taken;
    // Output: (nn + 8) >> 4
    if ((nn[0] += 8) < 8 && !++nn[1]) nn[2]++;
    return ((uint64_t)(nn[2] & 0xF) << 60) | ((uint64_t)nn[1] << 28) | (nn[0] >> 4);
}

void Mega65MathDevice::computeDivide() {
    // gs4510.vhdl: every write to $D770-$D777 restarts the divider with
    // MULTINA / MULTINB; a restart with a zero divisor is ignored, so DIVOUT
    // keeps the last result. Nothing is written back to MULTINA.
    uint32_t n = load32(&m_regs[OFF_MULTINA]);
    uint32_t d = load32(&m_regs[OFF_MULTINB]);
    if (d == 0) return;
    // fast_divide.vhdl: the start is latched a clock after the write, then
    // one clock a step, then a clock to output q and drop busy
    int steps = 0;
    m_divResult = hardwareDivide(n, d, &steps);
    m_divRunning = true;
    m_divDoneAt = (m_now ? m_now() : 0) + 2 + steps;
    settleDivide();
}

void Mega65MathDevice::settleDivide() {
    if (m_divRunning && (!m_now || m_now() >= m_divDoneAt)) {
        store64(&m_regs[OFF_DIVOUT], m_divResult);
        m_divRunning = false;
    }
}

bool Mega65MathDevice::divBusy() {
    settleDivide();
    return m_divRunning;
}

bool Mega65MathDevice::ioPeek(IBus* /*bus*/, uint32_t addr, uint8_t* val) {
    uint32_t off = addr - m_base;
    if (off >= 256 || off <= 0x0F || isAudioDma(off)) return false;
    if (off >= OFF_DIVOUT && off < OFF_DIVOUT + 8) settleDivide();
    if (off >= OFF_PHICYC && off < OFF_FRMECY + 4) syncCycleCounters();
    *val = m_regs[off];
    return true;
}

bool Mega65MathDevice::ioRead(IBus* /*bus*/, uint32_t addr, uint8_t* val) {
    uint32_t off = addr - m_base;
    if (off >= 256) return false;
    // $D700-$D70F belong to the F018B DMA controller — don't claim them
    if (off <= 0x0F) return false; // $D700-$D70F reserved for F018B DMA
    if (isAudioDma(off)) return false;
    if (off >= OFF_DIVOUT && off < OFF_DIVOUT + 8) settleDivide();
    if (off >= OFF_PHICYC && off < OFF_FRMECY + 4) syncCycleCounters();
    if (off == OFF_RNDREG) {
        *val = m_regs[OFF_RNDREG];
        advanceRng(); // next read gets a new value
        return true;
    }
    *val = m_regs[off];
    return true;
}

bool Mega65MathDevice::ioWrite(IBus* /*bus*/, uint32_t addr, uint8_t val) {
    uint32_t off = addr - m_base;
    if (off >= 256) return false;
    // $D700-$D70F belong to the F018B DMA controller — don't claim them
    if (off <= 0x0F) return false; // $D700-$D70F reserved for F018B DMA
    if (isAudioDma(off)) return false;
    if (off == OFF_RNDREG || off == OFF_RNGSTAT)
        return true; // read-only registers, ignore writes
    if (off == 0x10) {
        m_regs[off] = val & 0x3F;
        if (m_cpuControlHook) m_cpuControlHook(m_regs[off]);
        return true;
    }

    m_regs[off] = val;

    // A write to the inputs ($D770-$D777) recomputes the product and
    // restarts the divider
    if (off >= OFF_MULTINA && off < OFF_MULTINB + 4) {
        computeMultiply();
        computeDivide();
    }

    return true;
}
