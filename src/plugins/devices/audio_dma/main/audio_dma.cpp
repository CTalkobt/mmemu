#include "audio_dma.h"
#include "libdevices/main/device_info.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {

constexpr double   CLOCK_HZ = 40500000.0;
constexpr uint32_t MASK24 = 0xFFFFFF;
constexpr uint64_t NEVER = ~0ull;

// gs4510.vhdl sine_table: 32 steps, signed
const int8_t SINE[32] = {
    0, 24, 48, 70, 89, 105, 117, 124, 127, 124, 117, 105, 89, 70, 48, 24,
    0, -25, -49, -71, -90, -106, -118, -125, -127, -125, -118, -106, -90, -71, -49, -25,
};

// multiply_by_volume_coefficient: (value * volume)(23 downto 8)
int32_t scaled(int16_t value, uint8_t volume) {
    return (int16_t)(uint16_t)((((int32_t)value * volume) >> 8) & 0xFFFF);
}

int16_t clip(int32_t v, bool* clipped) {
    if (v > 32767)  { if (clipped) *clipped = true; return 32767; }
    if (v < -32768) { if (clipped) *clipped = true; return -32768; }
    if (clipped) *clipped = false;
    return (int16_t)v;
}

} // namespace

AudioDmaDevice::AudioDmaDevice(uint32_t baseAddr) : m_base(baseAddr) {
    // Power-on values; reset() then does what the CPU's reset does
    reset();
}

void AudioDmaDevice::setSampleRate(int hz) {
    if (hz <= 0) return;
    m_sampleRate = hz;
    m_clocksPerSample = CLOCK_HZ / hz;
    m_sampleClock = 0;
}

void AudioDmaDevice::reset() {
    // gs4510.vhdl's reset disables the channels and clears stop, the pending
    // fetches, the timing counters and the IRQ state. The addresses,
    // volumes, $D711 and sample_valid stay.
    for (auto& c : m_ch) {
        c.enabled = false;
        c.stop = false;
        c.pending = c.pendingMsb = false;
        c.counter = 0;
        c.carry = false;
        c.irqEnable = c.irqFlag = false;
        c.irqOffset = 0;
    }
    m_fetch = Fetch{};
    for (auto& w : m_win) w = BusWindow{};
    m_winHead = 0;
    m_clockSeen = false;
    m_nextEvent = 0;
    m_sampleClock = 0;
    m_out.clear();
    for (int i = 0; i < 4; i++) checkTop(i);
}

// ---------------------------------------------------------------------------
// Registers

void AudioDmaDevice::readReg(uint32_t off, uint8_t* val) const {
    switch (off) {
        case 0x01:
            *val = (m_enable ? 0x80 : 0) | (m_fetch.active ? 0x40 : 0) | (m_disableWrites ? 0x20 : 0) |
                   (m_noMix ? 0x10 : 0) | (m_pwm ? 0x08 : 0);
            return;
        case 0x02: {
            int32_t l, r;
            mix(l, r);
            bool lc, rc;
            clip(l, &lc);
            clip(r, &rc);
            *val = (lc ? 0x80 : 0) | (rc ? 0x40 : 0) | (m_swap ? 0x02 : 0);
            return;
        }
        case 0x03:
            *val = 0;
            for (int i = 0; i < 4; i++) {
                if (m_ch[i].irqFlag)   *val |= 0x80 >> i;
                if (m_ch[i].irqEnable) *val |= 0x08 >> i;
            }
            return;
        case 0x04: case 0x05: case 0x06: case 0x07:
            *val = m_ch[off - 0x04].irqOffset;
            return;
        case 0x08: case 0x09:            // irqdebuga/b: never set
            *val = 0;
            return;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F:
            *val = m_ch[off - 0x0C].panVolume;
            return;
        default: break;
    }
    if (off < 0x10) { *val = 0xFF; return; }
    const Channel& c = m_ch[(off - 0x10) >> 4];
    switch (off & 0x0F) {
        case 0x0: *val = (c.enabled ? 0x80 : 0) | (c.repeat ? 0x40 : 0) | (c.isSigned ? 0x20 : 0) |
                         (c.sine ? 0x10 : 0) | (c.stop ? 0x08 : 0) | (c.valid ? 0x04 : 0) | c.width;
                  return;
        case 0x1: *val = c.base & 0xFF; return;
        case 0x2: *val = (c.base >> 8) & 0xFF; return;
        case 0x3: *val = (c.base >> 16) & 0xFF; return;
        case 0x4: *val = c.timeBase & 0xFF; return;
        case 0x5: *val = (c.timeBase >> 8) & 0xFF; return;
        case 0x6: *val = (c.timeBase >> 16) & 0xFF; return;
        case 0x7: *val = c.top & 0xFF; return;
        case 0x8: *val = c.top >> 8; return;
        case 0x9: *val = c.volume; return;
        case 0xA: *val = c.addr & 0xFF; return;
        case 0xB: *val = (c.addr >> 8) & 0xFF; return;
        case 0xC: *val = (c.addr >> 16) & 0xFF; return;
        case 0xD: *val = c.counter & 0xFF; return;
        case 0xE: *val = (c.counter >> 8) & 0xFF; return;
        default:  *val = (c.counter >> 16) & 0xFF; return;
    }
}

bool AudioDmaDevice::ioRead(IBus*, uint32_t addr, uint8_t* val) {
    const uint32_t off = addr - m_base;
    // $D710 is the CPU's; $D760- the math unit's
    if (off == 0 || off >= 0x50) return false;
    if (m_clockSrc) sync();
    settle();
    readReg(off, val);
    return true;
}

bool AudioDmaDevice::ioPeek(IBus*, uint32_t addr, uint8_t* val) {
    const uint32_t off = addr - m_base;
    if (off == 0 || off >= 0x50) return false;
    // (while idle the catching up only adds silence to the output)
    if (m_clockSrc) sync();
    readReg(off, val);
    return true;
}

bool AudioDmaDevice::ioWrite(IBus* bus, uint32_t addr, uint8_t val) {
    const uint32_t off = addr - m_base;
    if (off == 0 || off >= 0x50) return false;
    if (m_clockSrc) sync();
    const bool claimed = writeReg(bus, off, val);
    // a write may start a channel: then sync() runs every tick
    if (m_clockSrc && !idle()) m_nextEvent = m_lastClock;
    return claimed;
}

void AudioDmaDevice::writePcm(int reg, uint8_t val) {
    if (m_clockSrc) sync();                 // the old value up to now
    int16_t& v = reg < 2 ? m_pcmL : m_pcmR;
    const int sh = (reg & 1) * 8;
    v = (int16_t)(((uint16_t)v & ~(0xFF << sh)) | (val << sh));
}

bool AudioDmaDevice::writeReg(IBus* bus, uint32_t off, uint8_t val) {
    if (!m_bus) m_bus = bus;
    settle();
    switch (off) {
        case 0x01:
            m_enable = val & 0x80;
            m_disableWrites = val & 0x20;
            m_noMix = val & 0x10;
            m_pwm = val & 0x08;
            return true;
        case 0x02: m_swap = val & 0x02; return true;
        case 0x03:
            for (int i = 0; i < 4; i++) {
                m_ch[i].irqFlag = val & (0x80 >> i);
                m_ch[i].irqEnable = val & (0x08 >> i);
                checkIrq(i);
            }
            return true;
        case 0x04: case 0x05: case 0x06: case 0x07:
            m_ch[off - 0x04].irqOffset = val;
            checkIrq(off - 0x04);
            return true;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F:
            m_ch[off - 0x0C].panVolume = val;
            return true;
        default: break;
    }
    if (off < 0x10) return true;
    const int ch = (off - 0x10) >> 4;
    Channel& c = m_ch[ch];
    switch (off & 0x0F) {
        case 0x0:
            c.enabled = val & 0x80;
            c.repeat = val & 0x40;
            c.isSigned = val & 0x20;
            c.sine = val & 0x10;
            c.stop = val & 0x08;
            c.width = val & 0x03;
            break;
        case 0x1: c.base = (c.base & 0xFFFF00) | val; break;
        case 0x2: c.base = (c.base & 0xFF00FF) | (val << 8); break;
        case 0x3: c.base = (c.base & 0x00FFFF) | (val << 16); break;
        case 0x4: c.timeBase = (c.timeBase & 0xFFFF00) | val; break;
        case 0x5: c.timeBase = (c.timeBase & 0xFF00FF) | (val << 8); break;
        case 0x6: c.timeBase = (c.timeBase & 0x00FFFF) | (val << 16); break;
        case 0x7: c.top = (c.top & 0xFF00) | val; break;
        case 0x8: c.top = (c.top & 0x00FF) | (val << 8); break;
        case 0x9: c.volume = val; break;
        case 0xA: c.addrSet = (c.addrSet & 0xFFFF00) | val; break;
        case 0xB: c.addrSet = (c.addrSet & 0xFF00FF) | (val << 8); break;
        case 0xC: c.addrSet = (c.addrSet & 0x00FFFF) | (val << 16); c.addr = c.addrSet; break;
        case 0xD: c.counterSet = (c.counterSet & 0xFFFF00) | val; break;
        case 0xE: c.counterSet = (c.counterSet & 0xFF00FF) | (val << 8); break;
        default:
            c.counterSet = (c.counterSet & 0x00FFFF) | (val << 16);
            c.counter = c.counterSet;
            c.carry = false;
            break;
    }
    checkTop(ch);
    checkIrq(ch);
    return true;
}

// ---------------------------------------------------------------------------
// The channels

// Every clock: at the top address, restart at the base (repeat) or stop;
// stop disables the channel. This runs whether the channel is enabled or not.
void AudioDmaDevice::checkTop(int ch) {
    Channel& c = m_ch[ch];
    if ((c.addr & 0xFFFF) == c.top) {
        if (c.repeat) c.addr = c.base;
        else          c.stop = true;
    }
    if (c.stop) c.enabled = false;
}

// The "dengland" audio IRQ: once the current address's low 16 bits reach
// (top - offset * 256) & $FF00, set the flag, clear the enable, and raise
// the CPU's internal IRQ
void AudioDmaDevice::checkIrq(int ch) {
    Channel& c = m_ch[ch];
    if (!c.enabled || !c.irqEnable) return;
    const uint16_t at = (uint16_t)((((c.top >> 8) - c.irqOffset) & 0xFF) << 8);
    if ((c.addr & 0xFFFF) >= at) {
        c.irqFlag = true;
        c.irqEnable = false;
        if (m_irq) m_irq();
    }
}

void AudioDmaDevice::dueSample(int ch) {
    Channel& c = m_ch[ch];
    if (c.sine) {
        const int8_t s = SINE[c.addr & 0x1F];
        c.value = (int16_t)(uint16_t)(((uint8_t)s << 8) | (uint8_t)s);
        c.valid = true;
        c.addr = (c.addr + 1) & MASK24;
    } else {
        c.pending = true;
        if (c.width == 3) c.pendingMsb = true;
    }
}

// Start the next background fetch, if none is in flight (channel 0, 2, 3, 1)
void AudioDmaDevice::schedule() {
    if (m_fetch.active) return;
    static const int ORDER[4] = {0, 2, 3, 1};
    for (int ch : ORDER) {
        Channel& c = m_ch[ch];
        if (!c.pending) continue;
        if (c.width == 3 && c.pendingMsb) {
            // a 16-bit sample: the LSB first
            c.valid = false;
            c.pendingMsb = false;
            m_fetch = {true, ch, false, c.addr, m_clk + 2};
        } else {
            // channel 0 invalidates only for a 16-bit sample, the others always
            if (ch != 0 || c.width == 3) c.valid = false;
            c.pending = false;
            m_fetch = {true, ch, true, c.addr, m_clk + 2};
        }
        c.addr = (c.addr + 1) & MASK24;
        checkTop(ch);
        return;
    }
}

// The fetched byte arrives
void AudioDmaDevice::complete() {
    Channel& c = m_ch[m_fetch.ch];
    const uint8_t b = m_bus ? m_bus->read8(m_fetch.addr) : 0;
    uint16_t v = (uint16_t)c.value;
    if (!m_fetch.msb) {
        v = (v & 0xFF00) | b;
    } else {
        const bool flip = c.isSigned;
        switch (c.width) {
            case 0:  v = (uint16_t)(((b & 0x07) << 12) | ((((b >> 3) & 1) ^ flip) << 15)); break;
            case 1:  v = (uint16_t)((((b >> 4) & 0x07) << 12) | ((((b >> 7) & 1) ^ flip) << 15)); break;
            default: v = (uint16_t)((v & 0x00FF) | ((b & 0x7F) << 8) | ((((b >> 7) & 1) ^ flip) << 15)); break;
        }
        c.valid = true;
        c.pending = false;
        c.pendingMsb = false;
    }
    c.value = (int16_t)v;
    m_fetch.active = false;
    checkIrq(m_fetch.ch);
}

// Run the fetches as far as the CPU's speed lets them (only at 40 MHz): each
// completes on the first clock from its posting the CPU left chip RAM free
void AudioDmaDevice::settle() {
    for (int guard = 0; guard < 16; guard++) {
        schedule();
        if (!m_fetch.active || (m_fullSpeed && !m_fullSpeed())) return;
        if (firstFree(m_fetch.postAt, m_clk) >= m_clk) return;
        complete();
    }
}

void AudioDmaDevice::addCpuBus(uint32_t clocks, uint32_t freeMask) {
    if (idle()) return;
    const uint64_t start = m_clk + (m_clockSeen ? now() - m_lastClock : 0);
    m_win[m_winHead] = {start, std::min<uint32_t>(clocks, 32), freeMask};
    m_winHead = (m_winHead + 1) % BUS_WINDOWS;
}

bool AudioDmaDevice::busFreeAt(uint64_t clk) const {
    for (size_t i = 0; i < BUS_WINDOWS; i++) {            // the newest first
        const BusWindow& w = m_win[(m_winHead + BUS_WINDOWS - 1 - i) % BUS_WINDOWS];
        if (w.len && clk >= w.start && clk < w.start + w.len) return (w.free >> (clk - w.start)) & 1;
    }
    return true;
}

// The first free clock in [from, until), or until
uint64_t AudioDmaDevice::firstFree(uint64_t from, uint64_t until) const {
    for (uint64_t c = from; c < until; c++)
        if (busFreeAt(c)) return c;
    return until;
}

uint64_t AudioDmaDevice::clocksToDue(const Channel& c) const {
    if (!c.enabled) return NEVER;
    if (c.carry) return 1;
    if (c.timeBase == 0) return NEVER;
    const uint64_t k = ((1ull << 24) - c.counter + c.timeBase - 1) / c.timeBase;
    return k + 1;
}

bool AudioDmaDevice::idle() const {
    if (m_fetch.active) return false;
    for (const auto& c : m_ch)
        if (c.enabled || c.pending) return false;
    return true;
}

void AudioDmaDevice::advance(uint64_t clocks) {
    // Idle (no channel enabled, no fetch waiting): only the output runs. The
    // per-clock top check is idempotent then, and the IRQ check needs a
    // channel enabled.
    if (idle()) {
        m_clk += clocks;
        m_sampleClock -= (double)clocks;
        while (m_sampleClock <= 0) {
            m_sampleClock += m_clocksPerSample;
            const size_t cap = (size_t)m_sampleRate * 2 * 2;
            m_out.push(m_enable ? 0.0f : m_pcmL / 32768.0f, cap);
            m_out.push(m_enable ? 0.0f : m_pcmR / 32768.0f, cap);
        }
        return;
    }
    while (clocks > 0) {
        // the next event: a sample due on some channel, or an output sample
        uint64_t step = clocks;
        for (const auto& c : m_ch) step = std::min(step, clocksToDue(c));
        const bool full = !(m_fullSpeed && !m_fullSpeed());
        if (m_fetch.active && full) {
            // run to the clock after the fetch's free clock, when its byte arrives
            const uint64_t f = firstFree(std::max(m_fetch.postAt, m_clk), m_clk + step);
            if (f < m_clk + step) step = std::min(step, f + 1 - m_clk);
            else m_fetch.postAt = std::max(m_fetch.postAt, m_clk + step);   // those clocks were busy
        }
        const uint64_t toOut = (uint64_t)std::max(1.0, std::ceil(m_sampleClock));
        step = std::min(step, toOut);

        for (int i = 0; i < 4; i++) {
            Channel& c = m_ch[i];
            if (!c.enabled) continue;
            const uint64_t due = clocksToDue(c);
            if (due == step) {
                // the clock the sample is due: the counter adds, its carry lost
                const uint64_t before = c.carry ? c.counter : c.counter + (step - 1) * (uint64_t)c.timeBase;
                c.counter = (uint32_t)((before & MASK24) + c.timeBase) & MASK24;
                c.carry = false;
                dueSample(i);
            } else {
                const uint64_t sum = c.counter + step * (uint64_t)c.timeBase;
                c.carry = sum >> 24;
                c.counter = (uint32_t)(sum & MASK24);
            }
        }
        m_clk += step;
        // a fetch held while the CPU is not at 40 MHz waits that long more
        if (m_fetch.active && !full) m_fetch.postAt = std::max(m_fetch.postAt, m_clk);
        settle();
        for (int i = 0; i < 4; i++) { checkTop(i); checkIrq(i); }

        m_sampleClock -= (double)step;
        if (m_sampleClock <= 0) {
            m_sampleClock += m_clocksPerSample;
            float l = m_pcmL / 32768.0f, r = m_pcmR / 32768.0f;
            if (m_enable) { l = left() / 32768.0f; r = right() / 32768.0f; }
            const size_t cap = (size_t)m_sampleRate * 2 * 2;   // 2 s of stereo
            m_out.push(l, cap);
            m_out.push(r, cap);
        }
        clocks -= step;
    }
}

void AudioDmaDevice::sync() {
    const uint64_t t = now();
    const uint64_t clocks = m_clockSeen ? t - m_lastClock : 0;
    m_lastClock = t;
    m_clockSeen = true;
    if (clocks) advance(clocks);
    // Idle, nothing changes but the output's zeros: catch up a millisecond
    // at a time (a register access catches up first)
    m_nextEvent = idle() ? t + (uint64_t)CLOCK_HZ / 1000 : t;
}

void AudioDmaDevice::tick(uint64_t cycles) {
    if (m_clockSrc) { if (now() >= m_nextEvent) sync(); return; }
    uint64_t clocks = cycles;
    if (m_now) {
        const uint64_t now = m_now();
        clocks = m_clockSeen ? now - m_lastClock : 0;
        m_lastClock = now;
        m_clockSeen = true;
    }
    if (clocks) advance(clocks);
}

// ---------------------------------------------------------------------------
// The mix (gs4510.vhdl audio_dma_left / right)

void AudioDmaDevice::mix(int32_t& l, int32_t& r) const {
    int32_t vol[4], pan[4];
    for (int i = 0; i < 4; i++) {
        const Channel& c = m_ch[i];
        vol[i] = c.enabled ? scaled(c.value, c.volume) : 0;
        pan[i] = c.enabled ? scaled(c.value, c.panVolume) : 0;
    }
    l = vol[0] + vol[1] + pan[2] + pan[3];
    r = vol[2] + vol[3] + pan[0] + pan[1];
}

int16_t AudioDmaDevice::left() const {
    int32_t l, r;
    mix(l, r);
    return clip(m_swap ? r : l, nullptr);
}

int16_t AudioDmaDevice::right() const {
    int32_t l, r;
    mix(l, r);
    return clip(m_swap ? l : r, nullptr);
}

int AudioDmaDevice::pullStereo(float* buffer, int frames) {
    return m_out.pull(buffer, frames * 2) / 2;
}

void AudioDmaDevice::getDeviceInfo(DeviceInfo& out) const {
    out.name = m_name;
    out.baseAddr = m_base;
    out.addrMask = addrMask();
    for (int ch = 0; ch < 4; ++ch) {
        const Channel& c = m_ch[ch];
        char buf[128];
        std::snprintf(buf, sizeof(buf),
                      "Ch%d: EN=%d REP=%d SINE=%d STOP=%d W=%d Vol=%3d Pan=%3d Addr=$%06X Top=$%04X",
                      ch, c.enabled, c.repeat, c.sine, c.stop, c.width, c.volume, c.panVolume, c.addr, c.top);
        out.state.push_back({std::string(buf), ""});
    }
    out.state.push_back({"Output", m_enable ? "on" : "off"});
    out.dependencies.push_back({"Audio Bus", m_bus ? "connected" : "none"});
}
