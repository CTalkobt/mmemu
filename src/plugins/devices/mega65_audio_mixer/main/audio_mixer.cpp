#include "audio_mixer.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

Mega65AudioMixer::Mega65AudioMixer(uint32_t baseAddr) : m_base(baseAddr) {
    // The coefficients HYPPO's audiomix_setup and audio_set_stereo (the SD
    // card's default configuration) leave; HYPPO writes them again at boot.
    // A byte value b sets both halves of a 16-bit coefficient: $bbbb.
    uint8_t b[256] = {};
    auto set = [&](int x, uint8_t v, int n) { for (int i = 0; i < n; i++) b[(x + i) & 0xFF] = v; };
    set(0xFE, 0xFF, 2); set(0xDE, 0xFF, 2);           // master: headphones
    set(0x1E, 0xFF, 2); set(0x3E, 0xFF, 2);           // and speakers / HDMI
    for (int x : {0xC0, 0xD0, 0xE2, 0xF2, 0x00, 0x10, 0x22, 0x32}) set(x, 0xBE, 2);
    for (int x : {0xC2, 0xD2, 0xE0, 0xF0, 0x02, 0x12, 0x20, 0x30}) set(x, 0x40, 2);
    // the FM loop: X = $0C, then X + 1 + $20 while it doesn't carry
    for (int a = 0x0C; a < 0x100; a = a + 1 + 0x20) set(a, 0xFF, 2);
    // ... falling through into audio_set_mono
    for (int x : {0xC0, 0xD0, 0xF0, 0xE0, 0x00, 0x10, 0x20, 0x30}) set(x, 0xBE, 4);
    // then syspart's audio_set_stereo
    for (int x : {0xC0, 0xD0, 0xE2, 0xF2, 0x00, 0x10, 0x22, 0x32}) set(x, 0xBE, 2);
    for (int x : {0xC2, 0xD2, 0xE0, 0xF0, 0x02, 0x12, 0x20, 0x30}) set(x, 0x40, 2);
    for (int i = 0; i < 128; i++) m_coef[i].store((uint16_t)(b[2 * i] | (b[2 * i + 1] << 8)));
}

int16_t Mega65AudioMixer::scale(int16_t v, uint16_t coef) {
    const uint32_t mag = v < 0 ? (uint32_t)(-(int32_t)v) & 0xFFFF : (uint32_t)v;
    uint32_t r = (uint32_t)(((uint64_t)mag * ((uint32_t)coef + 1)) >> 16) & 0xFFFF;
    if (v < 0) r = (~r + 1) & 0xFFFF;
    return (int16_t)(uint16_t)r;
}

void Mega65AudioMixer::mix(const int16_t* src, int16_t* out, int count) const {
    for (int n = 0; n < count; n++) {
        const int base = n * 16;
        // sources 14 and 15 share source 14's coefficient
        int32_t sum = scale(src[15], coefficient(base + 14));
        for (int s = 0; s < 15; s++)
            sum = std::clamp(sum + (int32_t)scale(src[s], coefficient(base + s)), -32768, 32767);
        out[n] = scale((int16_t)sum, coefficient(base + 15));
    }
}

namespace {
int16_t toSample(float f) {
    return (int16_t)std::clamp((long)std::lround(f * 32768.0f), -32768L, 32767L);
}
}

void Mega65AudioMixer::mixFrame(float sidL, float sidR, float pcmL, float pcmR, float* out, float fm) const {
    int16_t src[SOURCES] = {};
    src[0] = toSample(sidL);               // leftsid_combined(17 downto 2)
    src[1] = toSample(sidR);
    src[8] = toSample(pcmL);
    src[9] = toSample(pcmR);
    src[15] = toSample(fm);
    int16_t o[2];
    mix(src, o, 2);
    out[0] = o[0] / 32768.0f;
    out[1] = o[1] / 32768.0f;
}

bool Mega65AudioMixer::ioRead(IBus*, uint32_t addr, uint8_t* val) {
    switch (addr & 0xFFFF) {
        case 0xD6F4: *val = m_reg; return true;
        case 0xD6F5: {
            const uint16_t c = coefficient(m_reg >> 1);
            *val = (uint8_t)((m_reg & 1) ? c >> 8 : c);
            return true;
        }
        case 0xD6F8: case 0xD6F9: case 0xD6FA: case 0xD6FB:
            *val = m_pcmRead ? m_pcmRead((int)(addr & 0xFFFF) - 0xD6F8) : 0;
            return true;
        case 0xD6FC: case 0xD6FD: {
            uint16_t v = 0xDEAD;
            if (m_reg < 24) {
                int16_t src[SOURCES] = {};
                if (m_sourcesNow) m_sourcesNow(src);
                if (m_reg < 16) v = (uint16_t)src[m_reg];
                else { int16_t o[OUTPUTS]; mix(src, o); v = (uint16_t)o[m_reg - 16]; }
            }
            *val = (uint8_t)((addr & 1) ? v >> 8 : v);
            return true;
        }
        default: return false;
    }
}

bool Mega65AudioMixer::ioWrite(IBus*, uint32_t addr, uint8_t val) {
    switch (addr & 0xFFFF) {
        case 0xD6F4: m_reg = val; return true;
        case 0xD6F5: {
            // the other half is kept (read back from the mixer's RAM)
            const uint16_t c = coefficient(m_reg >> 1);
            setCoefficient(m_reg >> 1, (m_reg & 1) ? (uint16_t)((c & 0x00FF) | (val << 8))
                                                    : (uint16_t)((c & 0xFF00) | val));
            return true;
        }
        case 0xD6F8: case 0xD6F9: case 0xD6FA: case 0xD6FB:
            if (m_pcmWrite) m_pcmWrite((int)(addr & 0xFFFF) - 0xD6F8, val);
            return true;
        default: return false;
    }
}

void Mega65AudioMixer::getDeviceInfo(DeviceInfo& out) const {
    out.name = name();
    out.baseAddr = m_base;
    out.addrMask = addrMask();
    out.registers.push_back({"MIXREGSEL", 0, m_reg, "$D6F4"});
    static const char* src[] = {"SIDL", "SIDR", "PCML", "PCMR"};
    static const int idx[] = {0, 1, 8, 9};
    for (int o = 0; o < 2; o++)
        for (int k = 0; k < 4; k++) {
            char n[32];
            std::snprintf(n, sizeof n, "%s>%s", src[k], o ? "R" : "L");
            out.registers.push_back({n, (uint32_t)(o * 32 + idx[k] * 2), (uint8_t)(coefficient(o * 16 + idx[k]) >> 8), ""});
        }
    out.registers.push_back({"MASTER L", 0x1E, (uint8_t)(coefficient(15) >> 8), ""});
    out.registers.push_back({"MASTER R", 0x3E, (uint8_t)(coefficient(31) >> 8), ""});
}
