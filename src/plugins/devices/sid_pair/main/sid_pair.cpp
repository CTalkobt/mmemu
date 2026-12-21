#include "sid_pair.h"
#include <algorithm>
#include <cstring>

namespace {
// $D63C mode bit and reset pans of each SID (multisid.vhdl)
const int     MODE_BIT[SidPair::MAX_SIDS]  = {1, 3, 0, 2};
const uint8_t PAN_LEFT[SidPair::MAX_SIDS]  = {0x00, 0x00, 0xFF, 0xFF};
const uint8_t PAN_RIGHT[SidPair::MAX_SIDS] = {0xFF, 0xFF, 0x00, 0x00};
}

SidPair::SidPair() {
    for (int i = 0; i < MAX_SIDS; i++) {
        m_sids[i].setName("SID" + std::to_string(i + 1));
        m_sids[i].setBaseAddr(m_baseAddr + 0x20 * i);
    }
    resetPans();
}

void SidPair::resetPans() {
    for (int i = 0; i < MAX_SIDS; i++) {
        m_panL[i].store(PAN_LEFT[i], std::memory_order_relaxed);
        m_panR[i].store(PAN_RIGHT[i], std::memory_order_relaxed);
    }
}

void SidPair::setQuad(bool quad) {
    m_count = quad ? 4 : 2;
    if (quad) m_name = "MEGA65 SIDs";
}

void SidPair::setBaseAddr(uint32_t addr) {
    m_baseAddr = addr;
    for (int i = 0; i < MAX_SIDS; i++) m_sids[i].setBaseAddr(addr + 0x20 * i);
}

void SidPair::setClockHz(uint32_t hz) {
    for (auto& s : m_sids) s.setClockHz(hz);
}

void SidPair::setSampleRate(int hz) {
    for (auto& s : m_sids) s.setSampleRate(hz);
}

void SidPair::setPan(float sid1Right, float sid2Right) {
    m_sid1Right = sid1Right;
    m_sid1Left  = 1.0f - sid1Right;
    m_sid2Right = sid2Right;
    m_sid2Left  = 1.0f - sid2Right;
}

int SidPair::decode(uint32_t addr, uint32_t& reg) const {
    if (m_count == 2) {
        const uint32_t off = addr - m_baseAddr;
        if (off >= 64) return -1;
        reg = off & 0x1F;
        return (int)(off >> 5);
    }
    const uint32_t page = addr & 0xFF00, a = addr & 0xFF;
    reg = a & 0x1F;
    const int slot = (int)((a >> 5) & 3);              // bit 7 ignored: the repeats
    if (page == (m_baseAddr & 0xFF00)) return slot;
    // $D5xx in C64 I/O: 3, 4, 1, 2
    if (page == (m_baseAddr & 0xFF00) + 0x100 && m_c64Io && m_c64Io()) return slot ^ 2;
    return -1;
}

bool SidPair::ioRead(IBus* bus, uint32_t addr, uint8_t* val) {
    if (quad() && (addr & 0xFFFF) == 0xD63C) { *val = m_sidMode; return true; }   // bits 7-5: reset source 0
    uint32_t reg;
    const int n = decode(addr, reg);
    if (n < 0) return false;
    if (quad() && (m_sidMode & 0x10) && (reg == 0x1D || reg == 0x1E)) {
        *val = reg == 0x1D ? panLeft(n) : panRight(n);
        return true;
    }
    return m_sids[n].ioRead(bus, m_sids[n].baseAddr() + reg, val);
}

bool SidPair::ioPeek(IBus* bus, uint32_t addr, uint8_t* val) {
    if (quad() && (addr & 0xFFFF) == 0xD63C) { *val = m_sidMode; return true; }
    uint32_t reg;
    const int n = decode(addr, reg);
    if (n < 0) return false;
    if (quad() && (m_sidMode & 0x10) && (reg == 0x1D || reg == 0x1E)) {
        *val = reg == 0x1D ? panLeft(n) : panRight(n);
        return true;
    }
    return m_sids[n].ioPeek(bus, m_sids[n].baseAddr() + reg, val);
}

bool SidPair::ioWrite(IBus* bus, uint32_t addr, uint8_t val) {
    if (quad() && (addr & 0xFFFF) == 0xD63C) {
        // c65uart.vhdl: bits 0-3 SIDMODE (1 = 8580), bit 4 SID!EX!ENA
        m_sidMode = val & 0x1F;
        for (int i = 0; i < MAX_SIDS; i++) m_sids[i].setFilterVariant((m_sidMode >> MODE_BIT[i]) & 1);
        return false;                                   // the stub keeps its copy too
    }
    uint32_t reg;
    const int n = decode(addr, reg);
    if (n < 0) return false;
    if (quad() && (m_sidMode & 0x10) && (reg == 0x1D || reg == 0x1E)) {
        (reg == 0x1D ? m_panL : m_panR)[n].store(val, std::memory_order_relaxed);
        return true;
    }
    return m_sids[n].ioWrite(bus, m_sids[n].baseAddr() + reg, val);
}

void SidPair::reset() {
    for (auto& s : m_sids) s.reset();
    resetPans();
}

void SidPair::tick(uint64_t cycles) {
    for (int i = 0; i < m_count; i++) m_sids[i].tick(cycles);
    // They synthesize a batch at a time anyway: the registry hands the cycles
    // over in chunks of at least 1024 (~1 ms; parking costs a little each
    // time), and before any access, which then sees them exactly (#490)
    if (m_batch) parkTicksFor(m_batch > PARK_CYCLES ? m_batch : PARK_CYCLES);
}

void SidPair::combinedNow(float& left, float& right) {
    catchUpTicks();
    left = right = 0.0f;
    for (int i = 0; i < m_count; i++) {
        const float v = m_sids[i].currentOutput();
        left  = std::clamp(left  + panScale(v, panLeft(i)),  -1.0f, 1.0f);
        right = std::clamp(right + panScale(v, panRight(i)), -1.0f, 1.0f);
    }
}

int SidPair::pullSamples(float* buffer, int maxSamples) {
    // Each SID produces mono samples; they are mixed to stereo.
    // maxSamples counts floats: L, R, L, R, ...
    int maxFrames = maxSamples / 2;
    if (maxFrames <= 0) return 0;

    float mono[MAX_SIDS][512];
    int totalFrames = 0;
    float* out = buffer;

    while (totalFrames < maxFrames) {
        const int batch = std::min(maxFrames - totalFrames, 512);
        int n = batch;
        for (int s = 0; s < m_count; s++) n = std::min(n, m_sids[s].pullSamples(mono[s], batch));
        if (n <= 0) break;

        float pcm[1024];
        int np = m_pcm ? m_pcm(pcm, n) : 0;
        for (int i = np; i < n; i++) pcm[2 * i] = pcm[2 * i + 1] = 0.0f;
        if (m_mix && quad()) {
            uint8_t pl[MAX_SIDS], pr[MAX_SIDS];
            for (int s = 0; s < MAX_SIDS; s++) { pl[s] = panLeft(s); pr[s] = panRight(s); }
            for (int i = 0; i < n; i++, out += 2) {
                float l = 0.0f, r = 0.0f;
                for (int s = 0; s < MAX_SIDS; s++) {
                    l = std::clamp(l + panScale(mono[s][i], pl[s]), -1.0f, 1.0f);
                    r = std::clamp(r + panScale(mono[s][i], pr[s]), -1.0f, 1.0f);
                }
                m_mix(l, r, pcm[2 * i], pcm[2 * i + 1], out);
            }
        } else if (m_mix) {
            for (int i = 0; i < n; i++, out += 2) m_mix(mono[0][i], mono[1][i], pcm[2 * i], pcm[2 * i + 1], out);
        } else {
            for (int i = 0; i < n; i++) {
                *out++ = std::clamp(mono[0][i] * m_sid1Left  + mono[1][i] * m_sid2Left  + pcm[2 * i],     -1.0f, 1.0f);
                *out++ = std::clamp(mono[0][i] * m_sid1Right + mono[1][i] * m_sid2Right + pcm[2 * i + 1], -1.0f, 1.0f);
            }
        }
        totalFrames += n;
    }

    return totalFrames * 2; // return total float samples written
}

void SidPair::getDeviceInfo(DeviceInfo& out) const {
    out.name = name();
    out.baseAddr = m_baseAddr;
    out.addrMask = addrMask();

    if (quad()) {
        out.registers.push_back({"SIDMODE", 0, m_sidMode, "$D63C: bits 0-3 8580, bit 4 pan registers"});
        for (int i = 0; i < MAX_SIDS; i++) {
            const std::string n = "SID" + std::to_string(i + 1);
            out.registers.push_back({n + " pan L", (uint32_t)(0x20 * i + 0x1D), panLeft(i), ""});
            out.registers.push_back({n + " pan R", (uint32_t)(0x20 * i + 0x1E), panRight(i), ""});
        }
    } else {
        out.registers.push_back({"SID1 base", 0, (uint8_t)(m_baseAddr & 0xFF), ""});
        out.registers.push_back({"SID2 base", 0x20, (uint8_t)((m_baseAddr + 0x20) & 0xFF), ""});
        out.registers.push_back({"Pan SID1 R%", 0, (uint8_t)(m_sid1Right * 100), ""});
        out.registers.push_back({"Pan SID2 R%", 0, (uint8_t)(m_sid2Right * 100), ""});
    }
    for (int i = 0; i < m_count; i++) {
        DeviceInfo info;
        m_sids[i].getDeviceInfo(info);
        for (auto& r : info.registers)
            out.registers.push_back({"SID" + std::to_string(i + 1) + "." + r.name, r.offset, r.value, r.description});
    }
}
