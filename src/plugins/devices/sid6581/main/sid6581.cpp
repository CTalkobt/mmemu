#include "sid6581.h"
#include "libdevices/main/ipointer.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <algorithm>

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------
// The synthesis follows reSID (Dag Lem): every clock cycle the oscillators,
// noise LFSR, envelope generators (reSIDfp's, sid_voice.h) and filter are
// clocked (#123),
// and the per-cycle output is averaged down to the audio sample rate. Voice
// and filter levels are in reSID's units (20-bit voice output >> 7), as floats.

namespace {

// One voice's full swing: 12-bit waveform x 8-bit envelope, >> 7
constexpr float VOICE_RANGE = 4095.0f * 255.0f / 128.0f;

// MOS 6581 DC offsets (reSID, measured): the waveform DAC's "zero" is 0x380,
// not 0x800, the envelope DAC adds 0x800 * 0xFF, and the mixer has its own
// offset. The master volume multiplies the DC too, which is why writing $D418
// alone makes sound (volume-register "digis", #122). The 8580 has none.
constexpr float WAVE_ZERO_6581 = 0x380;
constexpr float VOICE_DC_6581  = 0x800 * 0xFF / 128.0f;
constexpr float MIXER_DC_6581  = -(0xFFF * 0xFF / 18) / 128.0f;

// Filter cutoff (Hz) against the 11-bit FC register, measured on real chips
// (reSID 0.16 f0_points, Dag Lem). The 6581 curve is strongly nonlinear and
// drops at $400; the 8580 is close to linear. Linear interpolation between
// the points.
struct FcPoint { int fc; float hz; };
const FcPoint FC_6581[] = {
    {    0,   220 }, {  128,   230 }, {  256,   250 }, {  384,   300 }, {  512,   420 },
    {  640,   780 }, {  768,  1600 }, {  832,  2300 }, {  896,  3200 }, {  960,  4300 },
    {  992,  5000 }, { 1008,  5400 }, { 1016,  5700 }, { 1023,  6000 },
    { 1024,  4600 }, { 1032,  4800 }, { 1056,  5300 }, { 1088,  6000 }, { 1120,  6600 },
    { 1152,  7200 }, { 1280,  9500 }, { 1408, 12000 }, { 1536, 14500 }, { 1664, 16000 },
    { 1792, 17100 }, { 1920, 17700 }, { 2047, 18000 },
};
const FcPoint FC_8580[] = {
    {    0,     0 }, {  128,   800 }, {  256,  1600 }, {  384,  2500 }, {  512,  3300 },
    {  640,  4100 }, {  768,  4800 }, {  896,  5600 }, { 1024,  6500 }, { 1152,  7500 },
    { 1280,  8400 }, { 1408,  9200 }, { 1536,  9800 }, { 1664, 10500 }, { 1792, 11000 },
    { 1920, 11700 }, { 2047, 12500 },
};

template <size_t N>
float cutoffHz(const FcPoint (&pts)[N], int fc) {
    for (size_t i = 1; i < N; ++i) {
        if (fc <= pts[i].fc) {
            const FcPoint& a = pts[i - 1];
            const FcPoint& b = pts[i];
            if (b.fc == a.fc) return b.hz;
            return a.hz + (b.hz - a.hz) * (float)(fc - a.fc) / (float)(b.fc - a.fc);
        }
    }
    return pts[N - 1].hz;
}

// Op-amp headroom of the filter integrators (#121), from reSID 1.0's op-amp
// transfer curves measured on a 6581R4AR and an 8580R5: 6581 outputs swing
// 0.81-10.31 V around a 4.54 V working point with one voice spanning ~1.5 V;
// the 8580 1.30-8.91 V around ~4.81 V with ~1.0 V per voice. The smaller side
// gives the limit in voice ranges: 3.73 / 1.5 and 3.51 / 1.0.
constexpr float HEADROOM_6581 = 3.73f / 1.5f;
constexpr float HEADROOM_8580 = 3.51f / 1.0f;

// Soft limit: linear up to `knee`, then bending smoothly towards `limit`.
inline float saturate(float x, float knee, float limit) {
    float a = std::fabs(x);
    if (a <= knee) return x;
    float span = limit - knee;
    float y = knee + span * std::tanh((a - knee) / span);
    return x < 0 ? -y : y;
}

// External output stage of the C64 (reSID): 10k/1000pF low-pass (w0 = 1e5
// rad/s, ~16 kHz) and 10k/10uF high-pass (w0 = 100 rad/s, ~16 Hz).
constexpr float EXT_W0_LP = 100000.0f;
constexpr float EXT_W0_HP = 100.0f;

}  // namespace

SID6581::SID6581(const std::string& name, uint32_t baseAddr)
    : m_name(name), m_baseAddr(baseAddr)
{
    SID6581::reset();
}

// ---------------------------------------------------------------------------
// Reset
// ---------------------------------------------------------------------------

void SID6581::reset() {
    m_pending = 0;
    std::memset(m_regs, 0, sizeof(m_regs));
    for (int i = 0; i < 3; ++i) {
        Voice& v = m_voices[i];
        v.wave.setChip(chipModel());
        v.wave.setVoices(&m_voices[(i + 2) % 3].wave, &m_voices[(i + 1) % 3].wave);
        v.wave.reset();
        v.env.reset();
        v.freq = v.pw = 0;
        v.cr = v.ad = v.sr = 0;
    }
    m_busValue = 0;
    m_busTtl = 0;
    m_vhp = m_vbp = m_vlp = 0.0f;
    m_extLp = m_extHp = 0.0f;
    m_coeffValid = false;
    m_sampleFrac    = 0;
    m_sampleSum     = 0.0;
    m_sampleCycles  = 0;
    m_audioBufRead  = 0;
    m_audioBufWrite = 0;
    m_audioBufCount = 0;
    m_scopePos   = 0;
    m_scopeCount = 0;
    m_scopeTotal = 0;
}

// ---------------------------------------------------------------------------
// IOHandler: ioRead
// ---------------------------------------------------------------------------

// reSID 1.0 SID::read: the readable registers put their value on the data
// bus; a write-only or unused register returns what is on it, the last value
// written or read, which fades to 0 (bus_value_ttl; testprogs
// general/fuxxortest ef2-inst4b waits for it to change)
bool SID6581::readReg(uint32_t addr, uint8_t* val, bool peek) {
    if ((addr & ~addrMask()) != m_baseAddr) return false;
    flush();
    uint8_t reg = addr & 0x1F;
    int v = -1;

    switch (reg) {
        case POTX:
        case POTY:
            // A pot source (a 1351 mouse) or nothing there: $FF
            v = readPot(reg == POTY);
            break;
        case OSC3:
            // Voice 3's waveform output as last clocked (8580: a cycle late
            // for triangle and saw), or the floating DAC input fading
            v = m_voices[2].wave.readOsc();
            break;
        case ENV3:
            v = m_voices[2].env.readEnv();
            break;
        default:
            break;
    }
    if (!peek && v >= 0) { m_busValue = (uint8_t)v; m_busTtl = busTtl(); }
    *val = v >= 0 ? (uint8_t)v : m_busValue;
    // Reading a write-only register discharges the bus faster (reSIDfp
    // halves what is left; at 0 it is gone, which reSIDfp misses)
    if (!peek && v < 0 && m_busTtl && !(m_busTtl /= 2)) m_busValue = 0;
    return true;
}

bool SID6581::ioRead(IBus* /*bus*/, uint32_t addr, uint8_t* val) { return readReg(addr, val, false); }
bool SID6581::ioPeek(IBus* /*bus*/, uint32_t addr, uint8_t* val) { return readReg(addr, val, true); }


// ---------------------------------------------------------------------------
// IOHandler: ioWrite
// ---------------------------------------------------------------------------

bool SID6581::ioWrite(IBus* /*bus*/, uint32_t addr, uint8_t val) {
    if ((addr & ~addrMask()) != m_baseAddr) return false;
    flush();
    uint8_t reg = addr & 0x1F;

    m_busValue = val;                   // any write drives the data bus
    m_busTtl = busTtl();
    if (reg > 0x18) return true; // $D419–$D41F are read-only or unused

    m_regs[reg] = val;
    if (reg < 21) writeVoiceReg(m_voices[reg / 7], reg % 7, val);
    else m_coeffValid = false;   // cutoff or resonance may have changed
    return true;
}

void SID6581::writeVoiceReg(Voice& v, int reg, uint8_t val) {
    switch (reg) {
        case 0: v.freq = (uint16_t)((v.freq & 0xFF00) | val);        v.wave.writeFreqLo(val); break;
        case 1: v.freq = (uint16_t)((v.freq & 0x00FF) | (val << 8)); v.wave.writeFreqHi(val); break;
        case 2: v.pw   = (uint16_t)((v.pw & 0x0F00) | val);          v.wave.writePwLo(val);   break;
        case 3: v.pw   = (uint16_t)((v.pw & 0x00FF) | ((val & 0x0F) << 8)); v.wave.writePwHi(val); break;
        case 4: v.cr = val; v.wave.writeControl(val); v.env.writeControl(val); break;
        case 5: v.ad = val; v.env.writeAttackDecay(val); break;
        case 6: v.sr = val; v.env.writeSustainRelease(val); break;
    }
}

// ---------------------------------------------------------------------------
// IOHandler: tick — advance synthesis and push samples
// ---------------------------------------------------------------------------

void SID6581::tick(uint64_t cycles) {
    if (m_batch) {
        m_pending += cycles;
        if (m_pending >= m_batch) flush();
        return;
    }
    run(cycles);
}

void SID6581::run(uint64_t cycles) {
    synthesize(cycles);
    if (m_busTtl) {                     // the bus value fades (reSID clock)
        if (cycles >= m_busTtl) { m_busTtl = 0; m_busValue = 0; }
        else m_busTtl -= (uint32_t)cycles;
    }
}

SID6581::Voice::Env SID6581::Voice::envPhase() const {
    switch (env.state()) {
        case SidEnvelope::State::ATTACK: return Env::ATTACK;
        case SidEnvelope::State::DECAY_SUSTAIN:
            return env.output() == env.sustainLevel() ? Env::SUSTAIN : Env::DECAY;
        default:
            return env.output() == 0 ? Env::IDLE : Env::RELEASE;
    }
}

// ---------------------------------------------------------------------------
// Synthesis: every cycle (#123)
// ---------------------------------------------------------------------------

void SID6581::updateFilterCoeffs() {
    int fc = (m_regs[FC_LO] & 0x07) | (m_regs[FC_HI] << 3);
    int res = m_regs[RES_FILT] >> 4;
    bool is6581 = m_filterVariant == 0;
    float hz = is6581 ? cutoffHz(FC_6581, fc) : cutoffHz(FC_8580, fc);
    hz = std::min(hz, 16000.0f);                        // reSID's single-cycle ceiling
    m_w0dt = 2.0f * 3.14159265f * hz / (float)m_clockHz;
    m_invQ = 1.0f / (0.707f + (float)res / 15.0f);       // Q 0.707 .. 1.707
    float limit = (is6581 ? HEADROOM_6581 : HEADROOM_8580) * VOICE_RANGE;
    m_filterLo = 0.75f * limit;                          // knee
    m_filterHi = limit;
    m_coeffValid = true;
}

void SID6581::synthesize(uint64_t cycles) {
    if (!m_coeffValid) updateFilterCoeffs();

    const bool is6581 = m_filterVariant == 0;
    const float waveZero = is6581 ? WAVE_ZERO_6581 : 2048.0f;
    const float voiceDc  = is6581 ? VOICE_DC_6581 : 0.0f;
    const float mixerDc  = is6581 ? MIXER_DC_6581 : 0.0f;

    const uint8_t filt    = m_regs[RES_FILT] & 0x07;
    const uint8_t modeVol = m_regs[MODE_VOL];
    const float   vol     = (float)(modeVol & 0x0F);
    const bool    v3off   = (modeVol & MV_3OFF) && !(filt & 0x04);

    // DC of the filtered voices: the filter's steady state passes it
    // inverted on the low-pass output only (Vlp = -Vi), so it is added there
    // rather than run through the integrators.
    float filtDc = 0.0f;
    for (int i = 0; i < 3; ++i)
        if (filt & (1 << i)) filtDc += voiceDc;

    const float extLpK = EXT_W0_LP / (float)m_clockHz;
    const float extHpK = EXT_W0_HP / (float)m_clockHz;
    // Full scale: three voices at full volume, as reSID. (Two clipped loud
    // tunes such as Rob Hubbard's Commando.)
    const float outScale = 1.0f / (VOICE_RANGE * 3.0f * 15.0f);

    // Quiet: every envelope at 0, its gate off and not attacking (no write
    // comes during a run, so they stay there), the filter drained and the output stage
    // settled on its constant mix. Then the output is constant: only the
    // oscillators and envelopes (osc 3 / env 3, the phase and the ADSR
    // counters a later note starts from) need clocking.
    bool quiet = true;
    float vnfQuiet = 0.0f;
    for (int i = 0; i < 3; ++i) {
        const Voice& v = m_voices[i];
        // (a gate written takes effect at the envelope's next clock: the
        // gate bit itself must be clear)
        if (v.env.output() != 0 || v.env.state() == SidEnvelope::State::ATTACK ||
            (m_regs[i * 7 + 4] & 0x01)) { quiet = false; break; }
        if (!(filt & (1 << i)) && !(i == 2 && v3off)) vnfQuiet += voiceDc;
    }
    if (quiet) {
        const float vfQuiet = (modeVol & MV_LP) ? -filtDc : 0.0f;
        const float mixQuiet = (vnfQuiet + vfQuiet + mixerDc) * vol;
        const float fEps = VOICE_RANGE * 1e-5f, oEps = 1e-6f / outScale;
        quiet = std::fabs(m_vbp) < fEps && std::fabs(m_vlp) < fEps && std::fabs(m_vhp) < fEps &&
                std::fabs(m_extLp - mixQuiet) < oEps && std::fabs(m_extHp - m_extLp) < oEps;
    }
    if (quiet) {
        // The oscillators run a cycle at a time unless all three are idle
        // (after one real cycle, which settles any output side effects);
        // idle envelopes jump ahead
        uint64_t done = 0;
        bool wavesIdle = false;
        while (done < cycles) {
            if (done > 0 && !wavesIdle)
                wavesIdle = m_voices[0].wave.idle() && m_voices[1].wave.idle() && m_voices[2].wave.idle();
            if (wavesIdle) break;
            for (Voice& v : m_voices) v.wave.clock();
            for (Voice& v : m_voices) (void)v.wave.output();   // (noise writeback, the DAC's state)
            for (Voice& v : m_voices) v.wave.synchronize();
            ++done;
        }
        for (Voice& v : m_voices) {
            if (v.env.idle()) v.env.skip(cycles);
            else for (uint64_t c = 0; c < cycles; ++c) v.env.clock();
        }
        // The output is constant: whole samples at a time
        const uint32_t rate = (uint32_t)m_sampleRate;
        uint64_t left = cycles;
        while (left > 0) {
            const uint64_t k = rate ? std::max<uint64_t>(1, ((uint64_t)m_clockHz - m_sampleFrac + rate - 1) / rate)
                                    : left + 1;
            if (k > left) {
                m_sampleSum += (double)m_lastOut * (double)left;
                m_sampleCycles += (uint32_t)left;
                m_sampleFrac += (uint32_t)(left * rate);
                break;
            }
            m_sampleSum += (double)m_lastOut * (double)k;
            m_sampleCycles += (uint32_t)k;
            m_sampleFrac = (uint32_t)(m_sampleFrac + k * rate - m_clockHz);
            left -= k;
            const float smp = std::max(-1.0f, std::min(1.0f, (float)(m_sampleSum / m_sampleCycles)));
            m_sampleSum = 0.0;
            m_sampleCycles = 0;
            for (int i = 0; i < 3; ++i) m_scope[i][m_scopePos] = 0.0f;   // every envelope is 0
            m_scope[3][m_scopePos] = smp;
            m_scopePos = (m_scopePos + 1) & (SCOPE_LEN - 1);
            if (m_scopeCount < SCOPE_LEN) ++m_scopeCount;
            ++m_scopeTotal;
            pushSample(smp);
        }
        return;
    }

    for (uint64_t c = 0; c < cycles; ++c) {
        // 1. Oscillators, then envelopes, then the voice outputs, then hard
        //    sync, as reSIDfp clocks them
        for (Voice& v : m_voices) v.wave.clock();
        for (Voice& v : m_voices) v.env.clock();
        float vi = 0.0f, vnf = 0.0f;
        for (int i = 0; i < 3; ++i) {
            Voice& v = m_voices[i];
            const uint32_t wave = v.wave.output();
            const float env = (float)v.env.output();
            float ac = ((float)wave - waveZero) * env / 128.0f;
            if (filt & (1 << i))           vi += ac;
            else if (!(i == 2 && v3off))   vnf += ac + voiceDc;
        }
        for (Voice& v : m_voices) v.wave.synchronize();

        // 3. Filter (#120): state-variable filter, one step per cycle, the
        //    integrators limited by the op-amps' output swing (#121)
        m_vbp -= m_w0dt * m_vhp;
        m_vlp -= m_w0dt * m_vbp;
        m_vbp = saturate(m_vbp, m_filterLo, m_filterHi);
        m_vlp = saturate(m_vlp, m_filterLo, m_filterHi);
        m_vhp = m_vbp * m_invQ - m_vlp - vi;
        float vf = 0.0f;
        if (modeVol & MV_LP) vf += m_vlp - filtDc;
        if (modeVol & MV_BP) vf += m_vbp;
        if (modeVol & MV_HP) vf += m_vhp;

        // 4. Mixer and master volume (which also scales the DC: digis, #122),
        //    then the external RC filters
        float mix = (vnf + vf + mixerDc) * vol;
        m_extLp += extLpK * (mix - m_extLp);
        m_extHp += extHpK * (m_extLp - m_extHp);
        float out = (m_extLp - m_extHp) * outScale;
        m_lastOut = out;

        // 5. Resample: average the cycles of each output sample
        m_sampleSum += out;
        ++m_sampleCycles;
        m_sampleFrac += (uint32_t)m_sampleRate;
        if (m_sampleFrac >= m_clockHz) {
            m_sampleFrac -= m_clockHz;
            float s = (float)(m_sampleSum / m_sampleCycles);
            m_sampleSum = 0.0;
            m_sampleCycles = 0;
            s = std::max(-1.0f, std::min(1.0f, s));
            // the scope: each voice's swing this cycle, -1..1
            for (int i = 0; i < 3; ++i) {
                const Voice& v = m_voices[i];
                m_scope[i][m_scopePos] = ((float)v.wave.lastOutput() - 2048.0f) / 2048.0f *
                                         (float)v.env.output() / 255.0f;
            }
            m_scope[3][m_scopePos] = s;
            m_scopePos = (m_scopePos + 1) & (SCOPE_LEN - 1);
            if (m_scopeCount < SCOPE_LEN) ++m_scopeCount;
            ++m_scopeTotal;
            pushSample(s);
        }
    }
}

// ---------------------------------------------------------------------------
// Ring buffer
// ---------------------------------------------------------------------------

void SID6581::pushSample(float s) {
    if (m_audioBufCount >= AUDIO_BUF) return; // drop if full
    m_audioBuf[m_audioBufWrite] = s;
    m_audioBufWrite = (m_audioBufWrite + 1) & (AUDIO_BUF - 1);
    ++m_audioBufCount;
}

int SID6581::pullSamples(float* buffer, int maxSamples) {
    int n = (maxSamples < m_audioBufCount) ? maxSamples : m_audioBufCount;
    for (int i = 0; i < n; ++i) {
        buffer[i] = m_audioBuf[m_audioBufRead];
        m_audioBufRead = (m_audioBufRead + 1) & (AUDIO_BUF - 1);
    }
    m_audioBufCount -= n;
    if ((m_mix || m_mix2) && n > 0) {
        // The other SIDs' samples, as many as this one gave (same rate and
        // clock, so they keep step); each SID an equal share
        const float share = 1.0f / (float)(1 + (m_mix ? 1 : 0) + (m_mix2 ? 1 : 0));
        float other[1024];
        for (int done = 0; done < n;) {
            const int want = std::min(n - done, 1024);
            for (IAudioOutput* src : {m_mix, m_mix2}) {
                if (!src) continue;
                const int got = src->pullSamples(other, want);
                for (int i = 0; i < got; ++i) buffer[done + i] += other[i];
            }
            for (int i = 0; i < want; ++i) buffer[done + i] *= share;
            done += want;
        }
    }
    return n;
}

void SID6581::setLinkedDevice(const char* role, IOHandler* dev) {
    if (std::string(role) == "mix") m_mix = dynamic_cast<IAudioOutput*>(dev);
    else if (std::string(role) == "mix2") m_mix2 = dynamic_cast<IAudioOutput*>(dev);
    else if (std::string(role) == "pots") m_pots = dynamic_cast<const IPotSource*>(dev);
    else if (std::string(role) == "pots2") m_pots2 = dynamic_cast<const IPotSource*>(dev);
}

// The selected port's pot; with both selected the pots are in parallel and
// the line charges at the faster one's rate (the smaller count)
uint8_t SID6581::readPot(int n) const {
    const uint8_t sel = m_potSelect.lines();
    int v = 0xFF;
    if ((sel & 0x40) && m_pots) v = std::min(v, (int)m_pots->pot(n));
    if ((sel & 0x80) && m_pots2) v = std::min(v, (int)m_pots2->pot(n));
    return (uint8_t)v;
}

bool SID6581::setOption(const std::string& key, const std::string& value, std::string& err) {
    if (key != "base") { err = "the SID's option is its address ($D420, $D500, $DE00, $DF00)"; return false; }
    std::string v;
    for (char c : value) if (c != '$') v += (char)toupper((unsigned char)c);
    if (v.rfind("0X", 0) == 0) v = v.substr(2);
    char* end = nullptr;
    const unsigned long a = std::strtoul(v.c_str(), &end, 16);
    // Where stereo-SID cartridges and mods put it: the I/O pages but the VIC,
    // colour RAM and CIAs, on a 32-byte boundary
    const bool ok = !v.empty() && end && !*end && (a & 0x1F) == 0 &&
                    ((a >= 0xD420 && a < 0xD800) || (a >= 0xDE00 && a < 0xE000));
    if (!ok) { err = "a second SID goes at $D420-$D7E0 or $DE00-$DFE0, on a 32-byte boundary"; return false; }
    m_baseAddr = (uint32_t)a;
    return true;
}

void SID6581::getDeviceInfo(DeviceInfo& out) const {
    out.name = m_name;
    out.baseAddr = m_baseAddr;
    out.addrMask = addrMask();

    auto addReg = [&](const std::string& name, int reg, const std::string& desc = "") {
        out.registers.push_back({name, (uint32_t)reg, m_regs[reg], desc});
    };

    for (int i = 0; i < 3; ++i) {
        std::string v = "V" + std::to_string(i + 1) + "_";
        addReg(v + "FREQ_LO", i * 7 + 0);
        addReg(v + "FREQ_HI", i * 7 + 1);
        addReg(v + "PW_LO",   i * 7 + 2);
        addReg(v + "PW_HI",   i * 7 + 3);
        addReg(v + "CR",      i * 7 + 4);
        addReg(v + "AD",      i * 7 + 5);
        addReg(v + "SR",      i * 7 + 6);
    }
    addReg("FC_LO", 0x15);
    addReg("FC_HI", 0x16);
    addReg("RES_FILT", 0x17);
    addReg("MODE_VOL", 0x18);
    addReg("POTX", 0x19);
    addReg("POTY", 0x1A);
    addReg("OSC3", 0x1B);
    addReg("ENV3", 0x1C);

    for (int i = 0; i < 3; ++i) {
        const char* ph = "UNKNOWN";
        switch (m_voices[i].envPhase()) {
            case Voice::Env::IDLE: ph = "IDLE"; break;
            case Voice::Env::ATTACK: ph = "ATTACK"; break;
            case Voice::Env::DECAY: ph = "DECAY"; break;
            case Voice::Env::SUSTAIN: ph = "SUSTAIN"; break;
            case Voice::Env::RELEASE: ph = "RELEASE"; break;
        }
        std::string prefix = "Voice " + std::to_string(i+1);
        out.state.push_back({prefix + " Env Phase", ph});
        out.state.push_back({prefix + " Env Level", std::to_string(m_voices[i].envLevel())});
    }

    uint16_t fc = ((m_regs[FC_HI] << 3) | (m_regs[FC_LO] & 0x07));
    out.state.push_back({"Filter Cutoff", std::to_string(fc)});
    out.state.push_back({"Filter Res", std::to_string(m_regs[RES_FILT] >> 4)});
    out.state.push_back({"Main Volume", std::to_string(m_regs[MODE_VOL] & 0x0F)});
}

// ---------------------------------------------------------------------------
// IAudioInspect (#30)
// ---------------------------------------------------------------------------

std::string SID6581::chipName(int /*chip*/) const {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%s $%04X", m_name.c_str(), (unsigned)m_baseAddr);
    return buf;
}

bool SID6581::voiceInfo(int chip, int voice, VoiceInfo& out) const {
    if (chip != 0 || voice < 0 || voice > 2) return false;
    const Voice& v = m_voices[voice];
    out.freq       = v.freq;
    out.freqHz     = (double)v.freq * (double)m_clockHz / 16777216.0;
    out.pulseWidth = v.pw & 0x0FFF;
    out.control    = v.cr;
    out.attack     = v.ad >> 4;
    out.decay      = v.ad & 0x0F;
    out.sustain    = v.sr >> 4;
    out.release    = v.sr & 0x0F;
    switch (v.envPhase()) {
        case Voice::Env::IDLE:    out.envPhase = EnvPhase::Idle;    break;
        case Voice::Env::ATTACK:  out.envPhase = EnvPhase::Attack;  break;
        case Voice::Env::DECAY:   out.envPhase = EnvPhase::Decay;   break;
        case Voice::Env::SUSTAIN: out.envPhase = EnvPhase::Sustain; break;
        case Voice::Env::RELEASE: out.envPhase = EnvPhase::Release; break;
    }
    out.envLevel = v.envLevel();
    out.filtered = (m_regs[RES_FILT] >> voice) & 1;
    out.muted    = voice == 2 && (m_regs[MODE_VOL] & MV_3OFF);
    return true;
}

bool SID6581::filterInfo(int chip, FilterInfo& out) const {
    if (chip != 0) return false;
    out = FilterInfo{};
    out.cutoff    = (uint16_t)((m_regs[FC_HI] << 3) | (m_regs[FC_LO] & 0x07));
    out.resonance = m_regs[RES_FILT] >> 4;
    out.routing   = m_regs[RES_FILT] & 0x0F;
    out.lowPass   = m_regs[MODE_VOL] & MV_LP;
    out.bandPass  = m_regs[MODE_VOL] & MV_BP;
    out.highPass  = m_regs[MODE_VOL] & MV_HP;
    out.volume    = m_regs[MODE_VOL] & 0x0F;
    out.voice3Off = m_regs[MODE_VOL] & MV_3OFF;
    out.model     = m_filterVariant == 0 ? 6581 : 8580;
    return true;
}

int SID6581::scopeSamples(int chip, int channel, float* out, int n) const {
    if (chip != 0 || channel < 0 || channel > 3 || n <= 0 || !out) return 0;
    if (n > m_scopeCount) n = m_scopeCount;
    int start = (m_scopePos - n) & (SCOPE_LEN - 1);
    for (int i = 0; i < n; ++i)
        out[i] = m_scope[channel][(start + i) & (SCOPE_LEN - 1)];
    return n;
}
