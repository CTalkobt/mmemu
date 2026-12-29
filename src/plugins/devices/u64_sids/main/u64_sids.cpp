#include "u64_sids.h"
#include "libdevices/main/ipointer.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>

// u64_config.cc: u64_sid_offsets (A11-A4 of $D400..$D7E0, $DE00..$DFE0),
// stereo_bits, split_bits, filter_sel
static uint8_t sidOffset(int index) {
    if (index <= 0) return 0x01;                               // UNMAPPED_BASE
    if (index <= 32) return (uint8_t)(0x40 + 2 * (index - 1));  // $D400-$D7E0
    return (uint8_t)(0xE0 + 2 * (index - 33));                  // $DE00-$DFE0
}
static const uint8_t kStereoBits[] = { 0x00, 0x02, 0x04, 0x08, 0x10, 0x20 };
static const uint8_t kSplitBits[]  = { 0x00, 0x02, 0x04, 0x08, 0x10, 0x06, 0x12, 0x18 };
static const char* const kStereoNames[] = { "off", "a5", "a6", "a7", "a8", "a9" };
static const char* const kSplitNames[]  = { "off", "a5", "a6", "a7", "a8", "a5a6", "a5a8", "a7a8" };
static const char* const kFilterNames[] = { "8580lo", "8580hi", "6581", "6581alt", "u2low", "u2mid", "u2high" };
static const char* const kDecodeNames[] = { "Socket 1", "Socket 2", "UltiSID 1", "UltiSID 2" };
static const char* const kDecodeKeys[]  = { "socket1", "socket2", "ultisid1", "ultisid2" };

static std::string lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

// The engine a split picks: the split's address bits packed, low bit first
static int packBits(uint8_t value, uint8_t split) {
    int e = 0, out = 0;
    for (int b = 0; b < 8; ++b)
        if (split & (1 << b)) { if (value & (1 << b)) e |= 1 << out; ++out; }
    return e;
}

static int popcount8(uint8_t v) { int n = 0; for (; v; v &= v - 1) ++n; return n; }

U64Sids::U64Sids() {
    for (int d = 0; d < DECODES; ++d)
        for (int e = 0; e < ENGINES; ++e) {
            m_sids[d][e].setName(std::string(kDecodeNames[d]) + (char)('A' + e));
            m_sids[d][e].setBaseAddr(0xD400);
        }
    applyMap();
}

void U64Sids::applyMap() {
    // get_sid_addresses + fix_splits
    for (int d = 0; d < DECODES; ++d) {
        m_base[d] = sidOffset(m_addrIndex[d]);
        m_mask[d] = 0xFE;
        m_split[d] = d < 2 ? kStereoBits[m_socketSplit] : kSplitBits[m_ultiSplit];
        m_base[d] &= (uint8_t)~m_split[d];
        m_mask[d] &= (uint8_t)~m_split[d];
    }
    // auto_mirror: A5-A9 become don't care where every decode in $D400-$D7FF
    // has the same base and mask bit (all four, enabled or not, as there)
    if (m_mirroring) {
        for (int a = 5; a <= 9; ++a) {
            const int s = a - 4;
            bool same = true, set = false;
            int bit = 0;
            for (int d = 0; d < DECODES; ++d) {
                if (m_base[d] < 0x40 || m_base[d] >= 0x80) continue;
                const int t = (((m_base[d] >> s) & 1) << 1) | ((m_mask[d] >> s) & 1);
                if (!set) { bit = t; set = true; }
                else if (t != bit) same = false;
            }
            if (same)
                for (int d = 0; d < DECODES; ++d) {
                    if (m_base[d] < 0x40 || m_base[d] >= 0x80) continue;
                    m_mask[d] &= (uint8_t)~(1 << s);
                    m_base[d] &= (uint8_t)~(1 << s);
                }
        }
    }
    // The UltiSIDs' filter curves: the 6581 ones, else the 8580's
    for (int u = 0; u < 2; ++u)
        for (auto& s : m_sids[2 + u]) s.setFilterVariant(m_ultiFilter[u] == 2 || m_ultiFilter[u] == 3 ? 0 : 1);
    for (int k = 0; k < 2; ++k)
        if (m_socketChip[k])
            for (auto& s : m_sids[k]) s.setFilterVariant(m_socketChip[k] == 2 ? 1 : 0);
    m_active.clear();
    for (int d = 0; d < DECODES; ++d)
        for (int e = 0; e < ENGINES; ++e)
            if (active(d, e)) m_active.push_back({d, e});
}

bool U64Sids::active(int d, int e) const {
    if (d < 2 && !m_socketChip[d]) return false;
    if (m_addrIndex[d] <= 0) return false;
    return e < (1 << popcount8(m_split[d]));
}

int U64Sids::engineAt(int d, uint32_t addr) const {
    if (!((addr >= 0xD400 && addr < 0xD800) || (addr >= 0xDE00 && addr < 0xE000))) return -1;
    const uint8_t b = (uint8_t)(addr >> 4);
    if ((b & m_mask[d]) != m_base[d]) return -1;
    return packBits(b, m_split[d]);
}

bool U64Sids::ioRead(IBus* bus, uint32_t addr, uint8_t* val) {
    for (int d = 0; d < DECODES; ++d) {
        const int e = engineAt(d, addr);
        if (e < 0 || !active(d, e)) continue;
        return m_sids[d][e].ioRead(bus, 0xD400 + (addr & 0x1F), val);
    }
    return false;
}

bool U64Sids::ioPeek(IBus* bus, uint32_t addr, uint8_t* val) {
    for (int d = 0; d < DECODES; ++d) {
        const int e = engineAt(d, addr);
        if (e < 0 || !active(d, e)) continue;
        return m_sids[d][e].ioPeek(bus, 0xD400 + (addr & 0x1F), val);
    }
    return false;
}

bool U64Sids::ioWrite(IBus* bus, uint32_t addr, uint8_t val) {
    bool hit = false;
    for (int d = 0; d < DECODES; ++d) {
        const int e = engineAt(d, addr);
        if (e < 0 || !active(d, e)) continue;
        m_sids[d][e].ioWrite(bus, 0xD400 + (addr & 0x1F), val);
        hit = true;
    }
    return hit;
}

void U64Sids::reset() {
    for (auto& dec : m_sids)
        for (auto& s : dec) s.reset();
}

void U64Sids::tick(uint64_t cycles) {
    for (const auto& r : m_active) m_sids[r.d][r.e].tick(cycles);
}

void U64Sids::setClockHz(uint32_t hz) {
    for (auto& dec : m_sids)
        for (auto& s : dec) s.setClockHz(hz);
}

void U64Sids::setLinkedDevice(const char* role, IOHandler* dev) {
    if (std::string(role) != "pots") return;
    const auto* p = dynamic_cast<const IPotSource*>(dev);
    for (auto& dec : m_sids)
        for (auto& s : dec) s.setPotSource(p);
}

// u64_config.cc: the pan law, 0 (one side only) to 256
static const uint16_t kPanCtrl[11] = {0, 40, 79, 116, 150, 181, 207, 228, 243, 253, 256};
static const char* const kPanNames[11] = {"left5", "left4", "left3", "left2", "left1", "center",
                                          "right1", "right2", "right3", "right4", "right5"};

// Stereo frames: each engine at its decode's volume and pan
int U64Sids::pullSamples(float* buffer, int maxSamples) {
    const int frames = maxSamples / 2;
    if (m_active.empty()) {
        std::fill(buffer, buffer + frames * 2, 0.0f);
        return frames * 2;
    }
    int done = 0;
    float tmp[512];
    while (done < frames) {
        const int want = std::min(frames - done, 512);
        // (the engines are ticked together, so they hold the same samples)
        const int n = want;
        float* out = buffer + done * 2;
        std::fill(out, out + n * 2, 0.0f);
        int got = n;
        for (const auto& r : m_active) {
            const int k = m_sids[r.d][r.e].pullSamples(tmp, n);
            got = std::min(got, k);
            const float g = m_gain[r.d] * 0.5f / (float)kPanCtrl[5];
            const float gl = g * kPanCtrl[10 - m_pan[r.d]], gr = g * kPanCtrl[m_pan[r.d]];
            for (int i = 0; i < k; ++i) {
                out[2 * i] += tmp[i] * gl;
                out[2 * i + 1] += tmp[i] * gr;
            }
        }
        for (int i = 0; i < got * 2; ++i) out[i] = std::clamp(out[i], -1.0f, 1.0f);
        done += got;
        if (got < want) break;
    }
    return done * 2;
}

bool U64Sids::chipRef(int chip, Ref& r) const {
    if (chip < 0 || chip >= (int)m_active.size()) return false;
    r = m_active[chip];
    return true;
}

std::string U64Sids::chipName(int chip) const {
    Ref r;
    if (!chipRef(chip, r)) return "";
    std::string n = kDecodeNames[r.d];
    if (popcount8(m_split[r.d])) n += (char)('A' + r.e);
    return n;
}

bool U64Sids::voiceInfo(int chip, int voice, VoiceInfo& out) const {
    Ref r;
    return chipRef(chip, r) && m_sids[r.d][r.e].voiceInfo(0, voice, out);
}

bool U64Sids::filterInfo(int chip, FilterInfo& out) const {
    Ref r;
    return chipRef(chip, r) && m_sids[r.d][r.e].filterInfo(0, out);
}

int U64Sids::scopeSamples(int chip, int channel, float* out, int n) const {
    Ref r;
    return chipRef(chip, r) ? m_sids[r.d][r.e].scopeSamples(0, channel, out, n) : 0;
}

uint64_t U64Sids::scopeTotal(int chip) const {
    Ref r;
    return chipRef(chip, r) ? m_sids[r.d][r.e].scopeTotal(0) : 0;
}

static int addrIndexOf(const std::string& v) {
    std::string s = lower(v);
    if (s == "unmapped" || s == "off") return 0;
    std::string h;
    for (char c : s) if (c != '$') h += c;
    if (h.rfind("0x", 0) == 0) h = h.substr(2);
    char* end = nullptr;
    const unsigned long a = std::strtoul(h.c_str(), &end, 16);
    if (!end || *end || (a & 0x1F)) return -1;
    if (a >= 0xD400 && a < 0xD800) return 1 + (int)((a - 0xD400) >> 5);
    if (a >= 0xDE00 && a < 0xE000) return 33 + (int)((a - 0xDE00) >> 5);
    return -1;
}

static std::string addrName(int index) {
    if (index <= 0) return "unmapped";
    const unsigned a = index <= 32 ? 0xD400 + 32 * (index - 1) : 0xDE00 + 32 * (index - 33);
    char buf[8];
    std::snprintf(buf, sizeof buf, "$%04X", a);
    return buf;
}

bool U64Sids::setOption(const std::string& keyIn, const std::string& valueIn, std::string& err) {
    const std::string key = lower(keyIn), value = lower(valueIn);
    for (int d = 0; d < DECODES; ++d) {
        const std::string k = kDecodeKeys[d];
        if (key == k + "addr") {
            const int i = addrIndexOf(value);
            if (i < 0) { err = key + ": unmapped, or $D400-$D7E0 / $DE00-$DFE0 in steps of $20"; return false; }
            m_addrIndex[d] = i;
            applyMap();
            return true;
        }
        if (key == k + "pan") {
            // left5 .. left1, center, right1 .. right5, or -5 .. 5
            for (int i = 0; i < 11; ++i)
                if (value == kPanNames[i] || value == std::to_string(i - 5)) { m_pan[d] = i; return true; }
            if (value == "centre") { m_pan[d] = 5; return true; }
            err = key + ": left5 .. left1, center, right1 .. right5 (or -5 .. 5)";
            return false;
        }
        if (key == k + "vol") {
            if (value == "off") { m_gain[d] = 0.0f; m_vol[d] = "off"; return true; }
            char* end = nullptr;
            const long db = std::strtol(value.c_str(), &end, 10);
            if (!end || *end || db < -42 || db > 6) { err = key + ": off, or -42 to 6 (dB)"; return false; }
            m_gain[d] = std::pow(10.0f, (float)db / 20.0f);
            m_vol[d] = std::to_string(db);
            return true;
        }
    }
    for (int k = 0; k < 2; ++k)
        if (key == kDecodeKeys[k]) {
            if (value == "off") m_socketChip[k] = 0;
            else if (value == "6581") m_socketChip[k] = 1;
            else if (value == "8580") m_socketChip[k] = 2;
            else { err = key + ": off, 6581 or 8580"; return false; }
            applyMap();
            return true;
        }
    for (int u = 0; u < 2; ++u)
        if (key == std::string(kDecodeKeys[2 + u]) + "filter") {
            for (int i = 0; i < 7; ++i)
                if (value == kFilterNames[i]) { m_ultiFilter[u] = i; applyMap(); return true; }
            err = key + ": 8580lo, 8580hi, 6581, 6581alt, u2low, u2mid, u2high";
            return false;
        }
    if (key == "socketsplit") {
        for (int i = 0; i < 6; ++i)
            if (value == kStereoNames[i]) { m_socketSplit = i; applyMap(); return true; }
        err = "socketsplit: off, a5, a6, a7, a8, a9";
        return false;
    }
    if (key == "ultisidsplit") {
        for (int i = 0; i < 8; ++i)
            if (value == kSplitNames[i]) { m_ultiSplit = i; applyMap(); return true; }
        err = "ultisidsplit: off, a5, a6, a7, a8, a5a6, a5a8, a7a8";
        return false;
    }
    if (key == "mirroring") {
        if (value == "on") m_mirroring = true;
        else if (value == "off") m_mirroring = false;
        else { err = "mirroring: on or off"; return false; }
        applyMap();
        return true;
    }
    err = "no such option (socket1|2, socket1|2addr, ultisid1|2addr, *vol, *pan, ultisid1|2filter, socketsplit, ultisidsplit, mirroring)";
    return false;
}

std::string U64Sids::summary() const {
    std::string s;
    for (int d = 0; d < DECODES; ++d) {
        char buf[128];
        std::snprintf(buf, sizeof buf, "%-9s %-8s base $%02X mask $%02X split $%02X vol %s pan %s",
                      kDecodeNames[d], addrName(m_addrIndex[d]).c_str(), m_base[d], m_mask[d], m_split[d], m_vol[d].c_str(),
                      kPanNames[m_pan[d]]);
        s += buf;
        if (d < 2) s += std::string("  ") + (m_socketChip[d] == 0 ? "off" : m_socketChip[d] == 1 ? "6581" : "8580");
        else s += std::string("  filter ") + kFilterNames[m_ultiFilter[d - 2]];
        s += "\n";
    }
    s += std::string("Mirroring ") + (m_mirroring ? "on" : "off") + ", socket split " + kStereoNames[m_socketSplit] +
         ", UltiSID split " + kSplitNames[m_ultiSplit] + "; " + std::to_string(m_active.size()) + " SID(s) playing\n";
    return s;
}

bool U64Sids::deviceCommand(const std::string& verb, const std::vector<std::string>& args, std::string& out) {
    if (verb != "sids") return false;
    if (args.size() == 2) {
        std::string err;
        if (!setOption(args[0], args[1], err)) { out = err + "\n"; return true; }
    } else if (!args.empty()) {
        out = "sids [<option> <value>]\n";
        return true;
    }
    out = summary();
    return true;
}

void U64Sids::getDeviceInfo(DeviceInfo& out) const {
    out.name = name();
    out.baseAddr = baseAddr();
    out.addrMask = addrMask();
    for (int d = 0; d < DECODES; ++d) {
        out.state.push_back({std::string(kDecodeNames[d]) + " address", addrName(m_addrIndex[d])});
        char buf[32];
        std::snprintf(buf, sizeof buf, "$%02X / $%02X / $%02X", m_base[d], m_mask[d], m_split[d]);
        out.state.push_back({std::string(kDecodeNames[d]) + " base/mask/split", buf});
    }
    out.state.push_back({"Playing", std::to_string(m_active.size()) + " SID(s)"});
}
