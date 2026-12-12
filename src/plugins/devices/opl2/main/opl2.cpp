#include "opl2.h"
#include "opl2_tables.h"
#include <algorithm>
#include <cstdio>

namespace {
// opl2.v's operator slots: the channel, and a carrier's modulator (-1: a
// modulator, which takes feedback instead)
constexpr int CHANNEL_OF[18]   = {0, 1, 2, 0, 1, 2, 3, 4, 5, 3, 4, 5, 6, 7, 8, 6, 7, 8};
constexpr int MODULATOR_OF[18] = {-1, -1, -1, 0, 1, 2, -1, -1, -1, 6, 7, 8, -1, -1, -1, 12, 13, 14};
// the registers $20-$35 etc.: operators 0-5, 6-11 (+2), 12-17 (+4)
constexpr int REG_OFFSET[18]   = {0, 1, 2, 3, 4, 5, 8, 9, 10, 11, 12, 13, 16, 17, 18, 19, 20, 21};
// calc_phase_inc.v
constexpr uint8_t MULT[16] = {1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 10, 12, 12, 15, 15};
// ksl_add_rom.v
constexpr uint8_t KSL_ROM[16] = {0, 32, 40, 45, 48, 51, 53, 55, 56, 58, 59, 60, 61, 62, 63, 64};
constexpr uint32_t PHASE_MASK = 0xFFFFF;           // 20 bits
constexpr uint16_t SILENCE = 511;

int16_t sext13(int32_t v) { v &= 0x1FFF; return (int16_t)(v & 0x1000 ? v - 0x2000 : v); }
}

Opl2::Opl2(uint32_t baseAddr) : m_base(baseAddr) { reset(); }

uint64_t Opl2::now() const { return m_clockSrc ? *m_clockSrc : m_ownClock; }

void Opl2::setSampleRate(int hz) {
    if (hz <= 0) return;
    m_sampleRate = hz;
    m_clocksPerOut = (double)CLOCK_HZ / hz;
    m_outFrac = 0;
    m_nextOut = now();
}

void Opl2::reset() {
    m_reg.fill(0);
    for (int i = 0xC0; i <= 0xC8; i++) m_reg[i] = 240;
    m_sfx = false;
    m_sfxAdr = m_rdata = m_wdata = 0;
    m_op = {};
    for (int c = 0; c < CHANNELS; c++) {
        m_fnum[c] = 0; m_block[c] = m_fb[c] = 0;
        m_cha[c] = m_chb[c] = m_cnt[c] = false;
    }
    m_kon = 0;
    m_nts = m_dam = m_dvb = m_ryt = false;
    m_bd = m_sd = m_tom = m_tc = m_hh = false;
    for (int i = 0; i < OPERATORS; i++) {
        m_state[i] = RELEASE;
        m_envInt[i] = SILENCE;
        m_counter[i] = 0;
        m_phaseAcc[i] = 0;
        m_fb1[i] = m_fb2[i] = 0;
        m_opOut[i] = 0;
        m_konEdge[i] = m_koffEdge[i] = Edge{};
    }
    m_bdEdge = m_sdEdge = m_tomEdge = m_tcEdge = m_hhEdge = Edge{};
    m_vibIndex = m_tremIndex = 0;
    m_rand = 1;
    m_accA = m_accB = 0;
    m_channelA = m_channelB = 0;
    // cntr is 0 at the first clock out of reset; sample_clk_en the next
    m_epoch = now();
    m_nextSample = m_epoch + 1;
    m_nextOut = m_epoch;
    m_outFrac = 0;
    m_out.clear();
}

void Opl2::writeReg(uint8_t adr, uint8_t v) {
    sync();
    if (adr >= 0xC0 && adr <= 0xC8) m_reg[adr] = (uint8_t)((m_reg[adr] & 0xF0) | (v & 0x0F));
    else m_reg[adr] = v;
}

// ---------------------------------------------------------------- access

bool Opl2::slowRead(uint32_t addr, uint8_t* val) {
    addr &= 0x0FFFFFFF;
    if (addr == 0x7FEFFFF) {
        sync();
        const uint32_t cntr = (uint32_t)((now() - m_epoch) % SAMPLE_CLOCKS);
        m_rdata = (uint8_t)((m_sfx ? 1 : 0) | ((cntr & 0x200) ? 0 : 2) | ((cntr & 1) ? 0 : 4));
    } else if (addr == 0x7FFDF40 && m_sfx) {
        m_rdata = m_sfxAdr;
        m_sfxAdr = m_wdata;            // (the VHDL stores the write data either way)
    } else if (addr == 0x7FFDF50 && m_sfx) {
        // opl_we = 0: nothing written; slow_access_rdata is left as it was
    } else if (addr == 0x7FFDF60 && m_sfx) {
        m_rdata = (uint8_t)m_kon;
    } else if ((addr >> 20) == 0xFE && ((addr >> 8) & 0xFFF) == 0) {
        m_rdata = (addr & 1) ? (uint8_t)(0xFE | ((m_kon >> 8) & 1)) : (uint8_t)m_kon;
    } else {
        return false;
    }
    *val = m_rdata;
    return true;
}

bool Opl2::slowPeek(uint32_t addr, uint8_t* val) const {
    addr &= 0x0FFFFFFF;
    if (addr == 0x7FEFFFF) {
        const uint32_t cntr = (uint32_t)((now() - m_epoch) % SAMPLE_CLOCKS);
        *val = (uint8_t)((m_sfx ? 1 : 0) | ((cntr & 0x200) ? 0 : 2) | ((cntr & 1) ? 0 : 4));
    } else if (addr == 0x7FFDF40 && m_sfx) *val = m_sfxAdr;
    else if (addr == 0x7FFDF50 && m_sfx) *val = m_rdata;
    else if (addr == 0x7FFDF60 && m_sfx) *val = (uint8_t)m_kon;
    else if ((addr >> 20) == 0xFE && ((addr >> 8) & 0xFFF) == 0)
        *val = (addr & 1) ? (uint8_t)(0xFE | ((m_kon >> 8) & 1)) : (uint8_t)m_kon;
    else return false;
    return true;
}

bool Opl2::slowWrite(uint32_t addr, uint8_t val) {
    addr &= 0x0FFFFFFF;
    if (addr == 0x7FEFFFF) {
        m_wdata = val;
        m_sfx = val & 1;
        const uint32_t cntr = (uint32_t)((now() - m_epoch) % SAMPLE_CLOCKS);
        m_rdata = (uint8_t)((m_sfx ? 1 : 0) | ((cntr & 0x200) ? 0 : 2) | ((cntr & 1) ? 0 : 4));
    } else if (addr == 0x7FFDF40 && m_sfx) {
        m_wdata = val;
        m_rdata = m_sfxAdr;
        m_sfxAdr = val;
    } else if (addr == 0x7FFDF50 && m_sfx) {
        m_wdata = val;
        writeReg(m_sfxAdr, val);
    } else if (addr == 0x7FFDF60 && m_sfx) {
        m_wdata = val;
        m_rdata = (uint8_t)m_kon;
    } else if ((addr >> 20) == 0xFE && ((addr >> 8) & 0xFFF) == 0) {
        m_wdata = val;
        writeReg((uint8_t)addr, val);
        m_rdata = (addr & 1) ? (uint8_t)(0xFE | ((m_kon >> 8) & 1)) : (uint8_t)m_kon;
    } else {
        return false;
    }
    return true;
}

bool Opl2::ioRead(IBus*, uint32_t addr, uint8_t* val) {
    addr &= 0xFFFF;
    if (addr < 0xDF40 || addr > 0xDF60 || (m_ioActive && !m_ioActive())) return false;
    return slowRead(0x7FF0000 | addr, val);
}

bool Opl2::ioPeek(IBus*, uint32_t addr, uint8_t* val) {
    addr &= 0xFFFF;
    if (addr < 0xDF40 || addr > 0xDF60 || (m_ioActive && !m_ioActive())) return false;
    return slowPeek(0x7FF0000 | addr, val);
}

bool Opl2::ioWrite(IBus*, uint32_t addr, uint8_t val) {
    addr &= 0xFFFF;
    if (addr < 0xDF40 || addr > 0xDF60 || (m_ioActive && !m_ioActive())) return false;
    return slowWrite(0x7FF0000 | addr, val);
}

// ---------------------------------------------------------------- timing

void Opl2::advance(uint64_t clocks) {
    m_ownClock += clocks;
    sync();
}

void Opl2::sync() {
    const uint64_t t = now();
    const size_t cap = (size_t)m_sampleRate * 2;      // 2 s
    while (true) {
        const uint64_t next = nextEvent();
        if (next > t) break;
        if (m_nextOut == next) {
            m_out.push(m_channelB / 32768.0f, cap);
            m_outFrac += m_clocksPerOut;
            const uint64_t whole = (uint64_t)m_outFrac;
            m_outFrac -= (double)whole;
            m_nextOut += whole ? whole : 1;
        }
        if (m_nextSample == next) {
            step();
            m_nextSample += SAMPLE_CLOCKS;
        }
    }
}

// ---------------------------------------------------------------- the chip

void Opl2::latch() {
    m_nts = m_reg[0x08] & 0x40;
    const uint8_t bd = m_reg[0xBD];
    m_dam = bd & 0x80; m_dvb = bd & 0x40; m_ryt = bd & 0x20;
    m_bd = bd & 0x10; m_sd = bd & 0x08; m_tom = bd & 0x04; m_tc = bd & 0x02; m_hh = bd & 0x01;
    for (int i = 0; i < OPERATORS; i++) {
        const int o = REG_OFFSET[i];
        OpParams& p = m_op[i];
        const uint8_t r20 = m_reg[0x20 + o], r40 = m_reg[0x40 + o];
        const uint8_t r60 = m_reg[0x60 + o], r80 = m_reg[0x80 + o];
        p.am = r20 & 0x80; p.vib = r20 & 0x40; p.egt = r20 & 0x20; p.ksr = r20 & 0x10;
        p.mult = r20 & 0x0F;
        p.ksl = r40 >> 6; p.tl = r40 & 0x3F;
        p.ar = r60 >> 4; p.dr = r60 & 0x0F;
        p.sl = r80 >> 4; p.rr = r80 & 0x0F;
        p.ws = m_reg[0xE0 + o] & 3;
    }
    m_kon = 0;
    for (int c = 0; c < CHANNELS; c++) {
        const uint8_t b0 = m_reg[0xB0 + c], c0 = m_reg[0xC0 + c];
        m_fnum[c] = (uint16_t)(m_reg[0xA0 + c] | ((b0 & 3) << 8));
        if (b0 & 0x20) m_kon |= (uint16_t)(1u << c);
        m_block[c] = (b0 >> 2) & 7;
        m_chb[c] = c0 & 0x20;
        m_cha[c] = c0 & 0x10;
        m_fb[c] = (c0 >> 1) & 7;
        m_cnt[c] = c0 & 1;
    }
}

uint8_t Opl2::requestedRate(int op) const {
    switch (m_state[op]) {
        case ATTACK:  return m_op[op].ar;
        case DECAY:   return m_op[op].dr;
        case SUSTAIN: return 0;
        default:      return m_op[op].rr;
    }
}

// env_rate_counter.v: (4 | rof) << rate_value
uint32_t Opl2::rateIncrement(int op, uint8_t rate) const {
    const int ch = CHANNEL_OF[op];
    const uint32_t t0 = m_nts ? (m_fnum[ch] >> 8) & 1 : (m_fnum[ch] >> 9) & 1;
    const uint32_t t1 = (t0 | ((uint32_t)m_block[ch] << 1)) & 0xFF;
    const uint32_t t2 = m_op[op].ksr ? t1 : t1 >> 2;
    const uint32_t eff = std::min<uint32_t>(60, t2 + ((uint32_t)rate << 2));
    return (4u | (eff & 3)) << (eff >> 2);
}

// ksl_add_rom.v
uint16_t Opl2::kslAdd(int op) const {
    const int ch = CHANNEL_OF[op];
    const int t = (int)KSL_ROM[m_fnum[ch] >> 6] + ((int)m_block[ch] - 8) * 8;
    switch (m_op[op].ksl) {
        case 1:  return t <= 0 ? 0 : (uint16_t)((t << 1) & 0xFF);
        case 2:  return t <= 0 ? 0 : (uint16_t)t;
        case 3:  return t <= 0 ? 0 : (uint16_t)((t << 2) & 0xFF);
        default: return 0;
    }
}

void Opl2::step() {
    // The outputs take the sums made over the last sample; the sums for this
    // one are made from the operators' outputs as they stand (the channel
    // pass runs in the first clocks, before any operator slot finishes)
    m_channelA = (int16_t)std::clamp(m_accA, -32768, 32767);
    m_channelB = (int16_t)std::clamp(m_accB, -32768, 32767);
    latch();
    const int16_t* o = m_opOut;
    int32_t ch2op[CHANNELS];
    for (int c = 0; c < 6; c++) {
        const int m = c < 3 ? c : c + 3, k = m + 3;      // 0/3, 1/4, 2/5, 6/9, 7/10, 8/11
        ch2op[c] = m_cnt[c] ? o[m] + o[k] : o[k];
    }
    if (m_ryt) ch2op[6] = m_cnt[6] ? o[15] : o[12];
    else       ch2op[6] = m_cnt[6] ? o[12] + o[15] : o[15];
    ch2op[7] = (m_cnt[7] || m_ryt) ? o[13] + o[16] : o[16];
    ch2op[8] = (m_cnt[8] || m_ryt) ? o[14] + o[17] : o[17];
    m_accA = m_accB = 0;
    for (int c = 0; c < CHANNELS; c++) {
        if (m_cha[c]) m_accA += ch2op[c];
        if (m_chb[c]) m_accB += ch2op[c];
    }
    for (int op = 0; op < OPERATORS; op++) runOperator(op);
}

void Opl2::runOperator(int op) {
    const int ch = CHANNEL_OF[op];
    const OpParams& p = m_op[op];
    const bool rhythmSlot = m_ryt && op >= 12;
    uint8_t type = OP_NORMAL;
    if (rhythmSlot) {
        switch (op) {
            case 12: case 15: type = OP_BASS_DRUM; break;
            case 13: type = OP_HI_HAT; break;
            case 16: type = OP_SNARE_DRUM; break;
            case 14: type = OP_TOM_TOM; break;
            case 17: type = OP_TOP_CYMBAL; break;
        }
    }
    Edge* rhythm = nullptr;
    bool rhythmIn = false;
    switch (type) {
        case OP_BASS_DRUM:  rhythm = &m_bdEdge;  rhythmIn = m_bd;  break;
        case OP_SNARE_DRUM: rhythm = &m_sdEdge;  rhythmIn = m_sd;  break;
        case OP_TOM_TOM:    rhythm = &m_tomEdge; rhythmIn = m_tom; break;
        case OP_TOP_CYMBAL: rhythm = &m_tcEdge;  rhythmIn = m_tc;  break;
        case OP_HI_HAT:     rhythm = &m_hhEdge;  rhythmIn = m_hh;  break;
        default: break;
    }

    // ---- the slot's first clock edge (sample_clk_en)
    {
        const bool keyOn = m_konEdge[op].pulse() || (rhythm && rhythm->pulse());
        const bool keyOff = m_koffEdge[op].fall();
        uint8_t& st = m_state[op];
        if (keyOn) st = ATTACK;
        else if (keyOff) st = RELEASE;
        else {
            switch (st) {
                case ATTACK:  if (m_envInt[op] == 0) st = DECAY; break;
                case DECAY:   if ((m_envInt[op] >> 4) >= p.sl) st = SUSTAIN; break;
                case SUSTAIN: if (!p.egt) st = RELEASE; break;
                default: break;
            }
        }
        const bool kon = (m_kon >> ch) & 1;
        m_konEdge[op].r1 = m_konEdge[op].r0; m_konEdge[op].r0 = kon;
        if (type == OP_NORMAL) { m_koffEdge[op].r1 = m_koffEdge[op].r0; m_koffEdge[op].r0 = kon; }
        if (rhythm) { rhythm->r1 = rhythm->r0; rhythm->r0 = rhythmIn; }
        if (op == 0) {
            m_tremIndex = m_tremIndex == 13 * 1024 - 1 ? 0 : (uint16_t)(m_tremIndex + 1);
            m_rand = (m_rand & 1) ? ((m_rand ^ 0x800302u) >> 1) : (m_rand >> 1);
        }
        m_vibIndex = (m_vibIndex + 1) & 0x1FFF;
    }
    const bool keyOnPulse = m_konEdge[op].pulse() || (rhythm && rhythm->pulse());
    const bool keyOffPulse = m_koffEdge[op].fall();

    // ---- second edge: the rate counter, then the new key edge's state
    {
        const uint8_t rate = requestedRate(op);
        if (rate) m_counter[op] = (uint16_t)((m_counter[op] + rateIncrement(op, rate)) & 0x7FFF);
        if (keyOnPulse) m_state[op] = ATTACK;
        else if (keyOffPulse) m_state[op] = RELEASE;
    }

    // ---- third edge: the envelope and the phase
    {
        const uint32_t overflow = (m_counter[op] + rateIncrement(op, requestedRate(op))) >> 15;
        uint16_t& env = m_envInt[op];
        const uint8_t st = m_state[op];
        if (st == ATTACK && overflow != 0 && env != 0)
            env = (uint16_t)(env - (((env * overflow) >> 3) + 1));
        else if (st == DECAY || st == RELEASE)
            env = (uint16_t)std::min<uint32_t>(SILENCE, env + overflow);
    }
    uint32_t finalPhase = 0;
    {
        // calc_phase_inc.v / vibrato.v
        const uint32_t fnum = m_fnum[ch];
        const uint32_t pre = (fnum << m_block[ch]) & PHASE_MASK;
        uint32_t inc = p.mult == 0 ? pre >> 1 : (pre * MULT[p.mult]) & PHASE_MASK;
        if (p.vib) {
            uint32_t d = fnum >> 7;
            if (((m_vibIndex >> 10) & 3) == 3) d >>= 1;
            if (!m_dvb) d >>= 1;
            const int32_t vib = ((m_vibIndex >> 10) & 4) ? -(int32_t)d - 1 : (int32_t)d;
            inc = (uint32_t)((int32_t)inc + vib) & PHASE_MASK;
        }
        // operator.v: feedback for a modulator, else the modulator's output
        // (the hi-hat and tom-tom take neither in rhythm mode)
        int32_t mod;
        if (MODULATOR_OF[op] < 0) {
            const bool useFeedback = !(rhythmSlot && (op == 13 || op == 14));
            const uint8_t fb = m_fb[ch];
            const int32_t p0 = !useFeedback || fb == 0 ? 0 : ((int32_t)m_fb1[op] + m_fb2[op]) * (1 << fb);
            mod = sext13(p0 >> 9);
        } else {
            const bool none = m_cnt[ch] || ((op == 16 || op == 17) && m_ryt);
            mod = none ? 0 : m_opOut[MODULATOR_OF[op]];
        }
        if (keyOnPulse) {
            m_phaseAcc[op] = 0;
            finalPhase = 0;
        } else {
            // calc_rhythm_phase.v
            const uint32_t acc = m_phaseAcc[op];
            uint32_t rp = acc;
            if (type == OP_HI_HAT || type == OP_SNARE_DRUM || type == OP_TOP_CYMBAL) {
                const uint32_t up = (acc >> 10) & 0x3FF;
                uint32_t friendPh = 0;
                if (type == OP_HI_HAT) friendPh = (m_phaseAcc[17] >> 10) & 0x3FF;
                if (type == OP_TOP_CYMBAL) friendPh = (m_phaseAcc[13] >> 10) & 0x3FF;
                const uint32_t bit = ((((up & 0x88) ^ ((up << 5) & 0x80)) | ((friendPh ^ (friendPh << 2)) & 0x20)) != 0) ? 2 : 0;
                uint32_t noise = 0;
                if (type == OP_HI_HAT) noise = (m_rand & 1) << 1;
                if (type == OP_SNARE_DRUM) noise = (m_rand & 1) << 8;
                if (type == OP_HI_HAT) rp = ((bit << 8) | (0x34u << (bit ^ noise))) << 10;
                else if (type == OP_SNARE_DRUM) rp = ((0x100 + (up & 0x100)) ^ noise) << 10;
                else rp = ((1 + bit) << 8) << 10;
                rp &= PHASE_MASK;
            }
            m_phaseAcc[op] = (acc + inc) & PHASE_MASK;
            finalPhase = (uint32_t)(rp + inc + ((uint32_t)mod << 10)) & PHASE_MASK;
        }
    }

    // ---- the envelope's output: env_int + TL + KSL + tremolo, clamped
    uint32_t env = m_envInt[op] + ((uint32_t)p.tl << 2) + kslAdd(op);
    if (p.am) {
        const uint32_t t0 = m_tremIndex >> 8;
        const uint32_t t1 = t0 > 26 ? 51 - t0 : t0;
        env += m_dam ? t1 : t1 >> 2;
    }
    if (env > SILENCE) env = SILENCE;

    // ---- phase_generator.v: log-sine, exp, waveform
    const uint32_t theta = (finalPhase & 0x40000) ? (~(finalPhase >> 10)) & 0xFF : (finalPhase >> 10) & 0xFF;
    const uint32_t lspg = (opl2::LOG_SINE[theta] + (env << 3)) & 0x1FFF;
    const uint32_t t0 = ((1024u + opl2::EXP[(~lspg) & 0xFF]) << 1) & 0x1FFF;
    const int32_t v = (int32_t)(t0 >> (lspg >> 8));
    const int32_t t1 = (finalPhase & 0x80000) ? ~v : v;
    int32_t t2;
    switch (p.ws) {
        case 0:  t2 = t1; break;
        case 1:  t2 = t1 < 0 ? 0 : t1; break;
        case 2:  t2 = t1 < 0 ? ~t1 : t1; break;
        default: t2 = (finalPhase & 0x40000) ? 0 : (t1 < 0 ? ~t1 : t1); break;
    }
    const int16_t out = (type == OP_NORMAL || type == OP_BASS_DRUM) ? sext13(t2) : sext13(t2 << 1);

    // ---- the last edge: the output and the feedback registers
    m_opOut[op] = out;
    m_fb2[op] = m_fb1[op];
    m_fb1[op] = out;
}

void Opl2::getDeviceInfo(DeviceInfo& out) const {
    out.name = m_name;
    out.baseAddr = m_base;
    out.addrMask = 0x3F;
    char buf[96];
    out.state.push_back({"SFX emulation", m_sfx ? "on ($DF40/$DF50)" : "off"});
    std::snprintf(buf, sizeof buf, "$%02X", m_sfxAdr);
    out.state.push_back({"Address", buf});
    std::snprintf(buf, sizeof buf, "%03X", m_kon);
    out.state.push_back({"Key on", buf});
    out.state.push_back({"Rhythm", m_ryt ? "on" : "off"});
    std::snprintf(buf, sizeof buf, "%d / %d", m_channelA, m_channelB);
    out.state.push_back({"Output A / B", buf});
    for (int c = 0; c < CHANNELS; c++) {
        std::snprintf(buf, sizeof buf, "fnum %03X block %d %s%s%s", m_fnum[c], m_block[c],
                      (m_kon >> c) & 1 ? "on" : "off", m_cnt[c] ? " AM" : " FM",
                      m_cha[c] && m_chb[c] ? " A+B" : m_cha[c] ? " A" : m_chb[c] ? " B" : "");
        char n[16];
        std::snprintf(n, sizeof n, "Channel %d", c);
        out.state.push_back({n, buf});
    }
}
