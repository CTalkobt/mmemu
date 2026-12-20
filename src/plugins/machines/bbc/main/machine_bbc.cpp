// BBC Micro Model A and B, after b-em (GPL-2.0-or-later): 6502.c (the memory map,
// the 1 MHz bus), sysvia.c (the slow data bus, IC32), keyboard.c (the
// matrix), mem.c (sideways ROMs).

#include "machine_bbc.h"
#include "bbc_via.h"
#include "bbc_disc.h"
#include "bbc_tape.h"
#include "bbc_tube.h"
#include "plugins/z80/main/cpu_z80.h"
#include "plugins/6809/main/cpu6809.h"
#include "plugins/arm/main/cpu_arm2.h"
#include "plugins/devices/sn76489/main/sn76489.h"
#include "libcore/main/machine_desc.h"
#include "libdevices/main/io_registry.h"
#include "libdevices/main/io_handler.h"
#include "libdevices/main/ivideo_output.h"
#include "libdevices/main/iaudio_output.h"
#include "libdevices/main/ikeyboard_matrix.h"
#include "libdebug/main/execution_observer.h"
#include "libmem/main/ibus.h"
#include "plugins/6502/main/cpu6502.h"
#include "plugins/6502/main/cpu65c02.h"
#include "plugins/devices/bbc_video/main/bbc_video.h"
#include <algorithm>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace bbc {

namespace {

constexpr uint32_t CPU_HZ = 2000000;

bool loadFile(const std::string& path, size_t size, std::vector<uint8_t>& out, std::string* err) {
    std::ifstream f(path, std::ios::binary);
    if (f) out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    if (!f || out.size() != size) {
        if (err) *err = "missing or wrong-size ROM " + path;
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// The keyboard matrix (keyboard.c): a key is row << 4 | column. Row 0 holds
// Shift (column 0), Ctrl (1) and the start-up links (2-9); the System VIA
// scans one key at a time through the slow data bus, or, in autoscan, the
// keyboard raises CA2 while any key in rows 1-7 is down.
// ---------------------------------------------------------------------------
constexpr int KEY_SHIFT = 0x00, KEY_CTRL = 0x01, KEY_CAPS_LOCK = 0x40;
constexpr uint16_t A2B_SHIFT = 0x100, A2B_CTRL = 0x200;

// b-em ascii2bbc for 0x20-0x7F: the key, and whether Shift is needed (for
// letters the key alone; the case comes from Caps Lock, see codeFor)
const uint16_t ASCII2BBC[96] = {
    0x62,           0x30|A2B_SHIFT, 0x31|A2B_SHIFT, 0x11|A2B_SHIFT,   // space ! " #
    0x12|A2B_SHIFT, 0x13|A2B_SHIFT, 0x34|A2B_SHIFT, 0x24|A2B_SHIFT,   // $ % & '
    0x15|A2B_SHIFT, 0x26|A2B_SHIFT, 0x48|A2B_SHIFT, 0x57|A2B_SHIFT,   // ( ) * +
    0x66,           0x17,           0x67,           0x68,             // , - . /
    0x27, 0x30, 0x31, 0x11, 0x12, 0x13, 0x34, 0x24, 0x15, 0x26,       // 0-9
    0x48,           0x57,           0x66|A2B_SHIFT, 0x17|A2B_SHIFT,   // : ; < =
    0x67|A2B_SHIFT, 0x68|A2B_SHIFT, 0x47,                             // > ? @
    0x41, 0x64, 0x52, 0x32, 0x22, 0x43, 0x53, 0x54, 0x25, 0x45, 0x46, 0x56, 0x65,   // A-M
    0x55, 0x36, 0x37, 0x10, 0x33, 0x51, 0x23, 0x35, 0x63, 0x21, 0x42, 0x44, 0x61,   // N-Z
    0x38,           0x78,           0x58,           0x18,             // [ \ ] ^
    0x28,           0x28|A2B_SHIFT,                                   // _ £ (`)
    0x41, 0x64, 0x52, 0x32, 0x22, 0x43, 0x53, 0x54, 0x25, 0x45, 0x46, 0x56, 0x65,   // a-m
    0x55, 0x36, 0x37, 0x10, 0x33, 0x51, 0x23, 0x35, 0x63, 0x21, 0x42, 0x44, 0x61,   // n-z
    0x38|A2B_SHIFT, 0x78|A2B_SHIFT, 0x58|A2B_SHIFT, 0x18|A2B_SHIFT,   // { | } ~
    0x59,                                                             // DEL
};

class BbcKeyboard : public IOHandler, public IKeyboardMatrix {
public:
    std::function<void()> onBreak;
    std::function<void()> onChange;             // the matrix changed: re-check CA2
    std::function<bool()> capsLockOn;

    const char* name() const override { return "Keyboard"; }
    uint32_t baseAddr() const override { return 0; }
    uint32_t addrMask() const override { return 0; }
    bool ioRead(IBus*, uint32_t, uint8_t*) override { return false; }
    bool ioWrite(IBus*, uint32_t, uint8_t) override { return false; }
    void reset() override {
        std::memset(m_matrix, 0, sizeof(m_matrix));
        m_queue.clear();
        m_typing = 0;
        m_wait = 0;
    }

    bool down(int col, int row) const { return m_matrix[col & 15][row & 15]; }
    void set(int code, bool d) {
        m_matrix[code & 15][(code >> 4) & 15] = d;
        if (onChange) onChange();
    }

    // Typed text, a key at a time: press (with Shift if needed) for 40 ms,
    // then release for 30 ms. The MOS scans the keyboard every 10 ms and
    // misses keys (and repeats of one) at 25/15 ms
    void tick(uint64_t cycles) override {
        while (cycles) {
            if (m_wait > cycles) { m_wait -= cycles; return; }
            cycles -= m_wait;
            m_wait = 0;
            if (m_typing) {                       // release the held key
                set(m_typing & 0xFF, false);
                if (m_typing & A2B_SHIFT) set(KEY_SHIFT, false);
                if (m_typing & A2B_CTRL) set(KEY_CTRL, false);
                m_typing = 0;
                m_wait = 60000;
                continue;
            }
            if (m_queue.empty()) return;
            const uint8_t ch = m_queue.front();
            uint16_t k;
            if (std::isalpha(ch) && std::islower(ch) && capsOn()) {
                // Lower case with Caps Lock on: press CAPS LOCK first (Shift
                // only reverses it in SHIFT+CAPS LOCK mode)
                k = KEY_CAPS_LOCK;
            } else {
                k = codeFor(ch);
                m_queue.pop_front();
                if (!k) continue;
            }
            if (k & A2B_SHIFT) set(KEY_SHIFT, true);
            if (k & A2B_CTRL) set(KEY_CTRL, true);
            set(k & 0xFF, true);
            m_typing = k;
            m_wait = 80000;
        }
    }

    // Keys by name: placed by position on the BBC keyboard (b-em's physical map)
    bool key(std::string n, bool d) {
        for (auto& c : n) c = (char)std::tolower((unsigned char)c);
        if (n == "break" || n == "f12") { if (d && onBreak) onBreak(); return true; }
        static const std::map<std::string, int> keys = {
            {"left_shift", KEY_SHIFT}, {"right_shift", KEY_SHIFT}, {"shift", KEY_SHIFT},
            {"control", KEY_CTRL}, {"ctrl", KEY_CTRL},
            {"q", 0x10}, {"3", 0x11}, {"4", 0x12}, {"5", 0x13}, {"f4", 0x14}, {"8", 0x15}, {"f7", 0x16},
            {"minus", 0x17}, {"kpeq", 0x18}, {"equal", 0x18}, {"equals", 0x18}, {"caret", 0x18}, {"left", 0x19},
            {"f10", 0x20}, {"f0", 0x20}, {"w", 0x21}, {"e", 0x22}, {"t", 0x23}, {"7", 0x24}, {"i", 0x25},
            {"9", 0x26}, {"0", 0x27}, {"grave", 0x28}, {"underscore", 0x28}, {"down", 0x29},
            {"1", 0x30}, {"2", 0x31}, {"d", 0x32}, {"r", 0x33}, {"6", 0x34}, {"u", 0x35}, {"o", 0x36},
            {"p", 0x37}, {"bracket_left", 0x38}, {"up", 0x39},
            {"caps_lock", 0x40}, {"a", 0x41}, {"x", 0x42}, {"f", 0x43}, {"y", 0x44}, {"j", 0x45},
            {"k", 0x46}, {"at", 0x47}, {"squote", 0x48}, {"colon", 0x48}, {"return", 0x49}, {"enter", 0x49},
            {"shift_lock", 0x50}, {"s", 0x51}, {"c", 0x52}, {"g", 0x53}, {"h", 0x54}, {"n", 0x55},
            {"l", 0x56}, {"semicolon", 0x57}, {"bracket_right", 0x58}, {"delete", 0x59}, {"backspace", 0x59},
            {"tab", 0x60}, {"z", 0x61}, {"space", 0x62}, {"v", 0x63}, {"b", 0x64}, {"m", 0x65},
            {"comma", 0x66}, {"period", 0x67}, {"slash", 0x68}, {"copy", 0x69}, {"home", 0x69}, {"end", 0x69},
            {"run_stop", 0x70}, {"escape", 0x70}, {"esc", 0x70}, {"f1", 0x71}, {"f2", 0x72}, {"f3", 0x73},
            {"f5", 0x74}, {"f6", 0x75}, {"f8", 0x76}, {"f9", 0x77}, {"backslash", 0x78}, {"right", 0x79},
        };
        auto it = keys.find(n);
        if (it == keys.end()) return false;
        set(it->second, d);
        return true;
    }

    // IKeyboardMatrix
    void keyDown(int col, int row) override { set((row << 4) | col, true); }
    void keyUp(int col, int row) override { set((row << 4) | col, false); }
    void clearKeys() override { reset(); if (onChange) onChange(); }
    bool pressKeyByName(const std::string& n, bool d) override { return key(n, d); }
    IPortDevice* getPort(int) override { return nullptr; }
    void enqueueText(const std::string& text) override {
        for (size_t i = 0; i < text.size(); ++i) {
            char c = text[i];
            if (c == '\\' && i + 1 < text.size() && text[i + 1] == 'n') { c = '\r'; ++i; }
            m_queue.push_back((uint8_t)c);
        }
    }
    bool typing() const { return m_typing || !m_queue.empty(); }

private:
    bool capsOn() const { return capsLockOn ? capsLockOn() : true; }
    uint16_t codeFor(uint8_t c) const {
        if (c == '\r' || c == '\n') return 0x49;
        if (c == 0x1B) return 0x70;
        if (c < 0x20 || c > 0x7F) return 0;
        uint16_t k = ASCII2BBC[c - 0x20];
        // Capitals: plain with Caps Lock on, else with Shift
        if (std::isupper(c) && !capsOn()) k |= A2B_SHIFT;
        return k;
    }

    bool m_matrix[16][16] = {};
    std::deque<uint8_t> m_queue;
    uint16_t m_typing = 0;
    uint64_t m_wait = 0;
};

// The video and sound, as the frontends find them
class BbcDisplay : public IOHandler, public IVideoOutput {
public:
    explicit BbcDisplay(BbcVideo* v) : m_video(v) {}
    const char* name() const override { return "Video"; }
    uint32_t baseAddr() const override { return 0; }
    uint32_t addrMask() const override { return 0; }
    bool ioRead(IBus*, uint32_t, uint8_t*) override { return false; }
    bool ioWrite(IBus*, uint32_t, uint8_t) override { return false; }
    void reset() override {}
    void tick(uint64_t) override {}
    VideoDimensions getDimensions() const override { return m_video->getDimensions(); }
    void renderFrame(uint32_t* buffer) override { m_video->renderFrame(buffer); }
private:
    BbcVideo* m_video;
};

class BbcSound : public IOHandler, public IAudioOutput {
public:
    explicit BbcSound(Sn76489* sn) : m_sn(sn) {}
    const char* name() const override { return "SN76489"; }
    uint32_t baseAddr() const override { return 0; }
    uint32_t addrMask() const override { return 0; }
    bool ioRead(IBus*, uint32_t, uint8_t*) override { return false; }
    bool ioWrite(IBus*, uint32_t, uint8_t) override { return false; }
    void reset() override {}
    void tick(uint64_t) override {}
    int nativeSampleRate() const override { return Sn76489::SAMPLE_RATE; }
    int pullSamples(float* buffer, int maxSamples) override { return m_sn->pull(buffer, maxSamples); }
private:
    Sn76489* m_sn;
};

// ---------------------------------------------------------------------------
// The bus (6502.c readmem/writemem, sysvia.c)
// ---------------------------------------------------------------------------
class BbcBus : public IBus {
public:
    std::function<void(bool)> onIrq;

    BbcBus(std::vector<uint8_t> os, BbcVideo* video, BbcKeyboard* kbd, Sn76489* sn, I8271* fdc,
           Acia6850& acia, UefTape* tape)
        : m_os(std::move(os)), m_video(video), m_kbd(kbd), m_sn(sn), m_fdc(fdc), m_acia(acia), m_tape(tape) {
        m_cfg = {16, 8, BusRole::DATA, true, 0xFFFF};
        m_ram.assign(0x8000, 0);
        for (auto& r : m_roms) r.clear();
        video->setMemory(m_ram.data());
        video->onVsync = [this](bool on) { m_sysvia.setCa1(on ? 1 : 0); };
        kbd->onChange = [this]() { keyUpdate(); };
        kbd->capsLockOn = [this]() { return !(m_ic32 & 0x40); };

        m_sysvia.readPortA = [this]() { updateSdb(); return m_sdb; };
        m_sysvia.writePortA = [this](uint8_t v) { m_sdbOut = v; updateSdb(); };
        m_sysvia.writePortB = [this](uint8_t v) { writeIc32(v); };
        m_sysvia.readPortB = [this]() {
            // Bits 4 and 5: the joystick fire buttons (low when pressed); 6-7: no speech chip
            uint8_t v = 0xFF;
            if (m_fire[0]) v &= ~0x10;
            if (m_fire[1]) v &= ~0x20;
            return v;
        };
        m_sysvia.setCb2Out = [this](int level) {
            if (level && !m_cb2) m_video->latchLightPen();
            m_cb2 = level;
        };
        powerOn();
    }

    void setRom(int slot, std::vector<uint8_t> rom) { m_roms[slot & 15] = std::move(rom); }
    bool hasRom(int slot) const { return !m_roms[slot & 15].empty() && !m_swram[slot & 15]; }
    /** Sideways RAM in a bank (b-em's swram[]): 16 KB at &8000-&BFFF that
     *  takes writes while ROMSEL picks it; off empties the bank. */
    void setSidewaysRam(int slot, bool on) {
        slot &= 15;
        m_swram[slot] = on;
        if (on) m_roms[slot].assign(0x4000, 0);
        else m_roms[slot].clear();
    }
    bool sidewaysRam(int slot) const { return m_swram[slot & 15]; }
    std::vector<uint8_t>& bank(int slot) { return m_roms[slot & 15]; }
    /** Model A: 16 KB of RAM seen at &0000 and &4000 (A14 not decoded: b-em
     *  maps both to the top half, where the video finds its screen); no
     *  User VIA, ADC or disc */
    void setModelA(bool a) { m_modelA = a; }
    /** A second processor on the Tube (&FEE0-&FEFF) */
    void setTube(TubeUla* t) { m_tube = t; }
    /** The parasite changed the Tube: the host's IRQ follows */
    void tubeChanged() { if (onIrq) onIrq(irqLine()); }
    /** BREAK (b-em main_key_break): the 6502, the video and the disc
     *  controller restart; the VIAs keep their state */
    void breakKey() { m_video->reset(); m_fdc->reset(); }

    void powerOn() {
        std::fill(m_ram.begin(), m_ram.end(), 0);
        m_romsel = 0;
        m_ic32 = 0;
        m_acia.reset();
        m_tape->reset();
        m_sdb = m_sdbOut = 0;
        m_cycles = m_devCycle = 0;
        m_adcStatus = 0x40;
        m_adcHigh = m_adcLow = 0;
        m_adcLeft = 0;
        m_sysvia.reset();
        m_uservia.reset();
        m_video->reset();
        m_sn->reset();
        m_fdc->reset();
        m_video->setScreenSize(0);
    }

    void setFire(int n, bool down) { m_fire[n & 1] = down; }
    /** An analogue channel (0-3: joystick 1 X, Y, joystick 2 X, Y), 0-65535:
     *  high for left and up, as the BBC's sticks read */
    void setAxis(int ch, uint16_t v) { m_axis[ch & 3] = v; }
    uint8_t adcStatus() const { return m_adcStatus; }

    // Instruction framing: accesses are counted so I/O happens on its cycle
    void begin() { m_access = 0; m_stretch = 0; }
    int end(int c) {
        const int total = c + m_stretch;
        m_cycles += (uint64_t)total;
        sync(m_cycles);
        return total;
    }
    uint64_t cycles() const { return m_cycles; }

    const BusConfig& config() const override { return m_cfg; }
    const char* name() const override { return "system"; }

    uint8_t read8(uint32_t addr) override {
        const uint16_t a = addr & 0xFFFF;
        uint8_t v;
        if (a >= 0xFC00 && a < 0xFF00) v = io(a, nullptr);
        else v = peekMem(a);
        ++m_access;
        if (m_readObserver) m_readObserver->onMemoryRead(this, a, v);
        return v;
    }
    uint8_t peek8(uint32_t addr) override {
        const uint16_t a = addr & 0xFFFF;
        if (a >= 0xFC00 && a < 0xFF00) return 0xFF;
        return peekMem(a);
    }
    void write8(uint32_t addr, uint8_t v) override {
        const uint16_t a = addr & 0xFFFF;
        if (m_observer) m_observer->onMemoryWrite(this, a, peek8(a), v);
        if (a < 0x8000) m_ram[ramIndex(a)] = v;
        else if (a < 0xC000 && m_swram[m_romsel]) m_roms[m_romsel][a - 0x8000] = v;   // sideways RAM
        else if (a >= 0xFC00 && a < 0xFF00) io(a, &v);
        ++m_access;
    }
    void reset() override {}
    size_t stateSize() const override { return 0; }
    void saveState(uint8_t*) const override {}
    void loadState(const uint8_t*) override {}
    int  writeCount() const override { return 0; }
    void getWrites(uint32_t*, uint8_t*, uint8_t*, int) const override {}
    void clearWriteLog() override {}

    uint8_t* ram() { return m_ram.data(); }
    int romsel() const { return m_romsel; }
    uint8_t ic32() const { return m_ic32; }
    BbcVia& sysvia() { return m_sysvia; }
    BbcVia& uservia() { return m_uservia; }

private:
    uint16_t ramIndex(uint16_t a) const { return m_modelA ? (uint16_t)(0x4000 | (a & 0x3FFF)) : a; }

    uint8_t peekMem(uint16_t a) const {
        if (a < 0x8000) return m_ram[ramIndex(a)];
        if (a < 0xC000) {
            const auto& r = m_roms[m_romsel];
            return r.empty() ? 0 : r[(a - 0x8000) % r.size()];
        }
        return m_os[a - 0xC000];
    }

    // The devices up to cycle `to`
    void sync(uint64_t to) {
        if (to <= m_devCycle) return;
        const uint64_t d = to - m_devCycle;
        m_devCycle = to;
        m_video->clock(d);
        m_sysvia.poll((int)d);
        m_uservia.poll((int)d);
        m_sn->advance(d);
        m_fdc->clock(d);
        m_tape->clock(d);
        for (m_aciaAcc += d; m_aciaAcc >= 128; m_aciaAcc -= 128) m_acia.poll(128);
        if (m_adcLeft > 0 && (m_adcLeft -= (int64_t)d) <= 0) adcDone();
        if (onIrq) onIrq(irqLine());
    }

    // &FC00-&FEFF. FRED, JIM and the slow parts of SHEILA are on the 1 MHz
    // bus: the access waits for the next 1 MHz edge, 1 or 2 more cycles
    uint8_t io(uint16_t a, const uint8_t* wr) {
        static const bool FE_SLOW[8] = {true, false, true, true, false, false, true, false};
        uint64_t at = m_cycles + (uint64_t)m_access + (uint64_t)m_stretch;
        if (a < 0xFE00 || FE_SLOW[(a >> 5) & 7]) {
            const int extra = (at & 1) ? 2 : 1;
            m_stretch += extra;
            at += (uint64_t)extra;
        }
        sync(at);
        uint8_t r = 0xFE;
        if (a < 0xFE00) r = 0xFF;                               // FRED, JIM: nothing fitted
        else switch (a & 0xFFE0) {
            case 0xFE00:
                if (a < 0xFE08) {                               // 6845
                    if (wr) m_video->crtcWrite(a, *wr); else r = m_video->crtcRead(a);
                } else if (a < 0xFE10) {                        // 6850 ACIA (cassette/RS423)
                    if (wr) m_acia.write(a, *wr); else r = m_acia.read(a);
                } else {                                        // serial ULA (write only)
                    // Reading it writes &FE (b-em serial_read)
                    serialUlaWrite(wr ? *wr : 0xFE);
                    r = 0;
                }
                break;
            case 0xFE20:
                if (a < 0xFE30) { if (wr) m_video->ulaWrite(a, *wr); }   // video ULA (write only)
                else if (wr) m_romsel = *wr & 15;                         // ROMSEL (write only)
                break;
            case 0xFE40:                                        // System VIA
                if (wr) m_sysvia.write(a, *wr); else r = m_sysvia.read(a);
                break;
            case 0xFE60:                                        // User VIA
                if (m_modelA) break;
                if (wr) m_uservia.write(a, *wr); else r = m_uservia.read(a);
                break;
            case 0xFEC0:                                        // uPD7002 ADC
                if (m_modelA) break;
                if (wr) adcWrite(a, *wr); else r = adcRead(a);
                break;
            case 0xFEE0:                                        // the Tube (host side)
                if (!m_tube) break;
                if (wr) m_tube->hostWrite(a, *wr); else r = m_tube->hostRead(a);
                break;
            case 0xFE80:                                        // 8271 disc controller
                if (m_modelA) break;
                if (wr) m_fdc->write(a, *wr); else r = m_fdc->read(a);
                break;
            default:
                break;
        }
        if (onIrq) onIrq(irqLine());
        return wr ? 0 : r;
    }

    // The uPD7002 ADC (b-em adc.c): writing &FEC0 starts a conversion of the
    // channel in bits 0-1, 10 ms for 10 bits (bit 3) else 4 ms; the status
    // has busy (bit 7), not-busy (bit 6) and the top two bits of the result;
    // end of conversion is the System VIA's CB1 (low when done)
    void adcWrite(uint16_t a, uint8_t v) {
        if (a & 3) return;
        m_adcLeft = (int64_t)((v & 8) ? 156 : 62) * 128;
        m_adcStatus = (uint8_t)((v & 0xF) | 0x80);
        m_sysvia.setCb1(1);
    }
    uint8_t adcRead(uint16_t a) const {
        switch (a & 3) {
            case 0: return m_adcStatus;
            case 1: return m_adcHigh;
            case 2: return m_adcLow;
        }
        return 0x40;
    }
    void adcDone() {
        m_adcLeft = 0;
        const uint16_t v = m_axis[m_adcStatus & 3];
        m_adcStatus = (uint8_t)((m_adcStatus & 0xF) | 0x40 | ((v & 0xC000) >> 10));
        m_adcHigh = (uint8_t)(v >> 8);
        m_adcLow = (uint8_t)(v & 0xFF);
        m_sysvia.setCb1(0);
    }

    // The serial ULA (b-em serial.c serial_write): bit 7 the motor relay;
    // bit 6 RS423 (DCD and CTS cleared) or cassette (CTS cleared)
    void serialUlaWrite(uint8_t v) {
        const bool cassette = !(v & 0x40);
        m_acia.clearStatus(cassette ? Acia6850::CTS : (Acia6850::DCD | Acia6850::CTS));
        m_acia.setCassette(cassette);
        m_tape->setMotor(v & 0x80, cassette);
    }

    bool irqLine() const {
        return m_sysvia.irq() || m_uservia.irq() || m_acia.irq() || (m_tube && m_tube->hostIrq());
    }

    // The slow data bus (sysvia.c): the System VIA's port A, the keyboard
    // pulling bit 7 low when the addressed key is up (with the keyboard enabled)
    void updateSdb() {
        m_sdb = m_sdbOut;
        m_keyRow = (m_sdb >> 4) & 7;
        m_keyCol = m_sdb & 0xF;
        keyUpdate();
        if (!(m_ic32 & 8) && !keyIsDown()) m_sdb &= 0x7F;
    }
    // IC32, the addressable latch on port B: bit 0 sound write enable, 3
    // keyboard autoscan, 4-5 the screen size, 6-7 the Caps/Shift Lock LEDs
    void writeIc32(uint8_t v) {
        const uint8_t old = m_ic32;
        if (v & 8) m_ic32 |= (uint8_t)(1 << (v & 7));
        else m_ic32 &= (uint8_t)~(1 << (v & 7));
        updateSdb();
        if (!(m_ic32 & 1) && (old & 1)) m_sn->write(m_sdb);
        m_video->setScreenSize(((m_ic32 & 0x10) ? 2 : 0) | ((m_ic32 & 0x20) ? 1 : 0));
    }
    // keyboard.c key_update: CA2 while a key in rows 1-7 is down (autoscan:
    // any column; else the addressed one)
    void keyUpdate() {
        auto colDown = [&](int col) {
            for (int row = 1; row < 8; row++) if (m_kbd->down(col, row)) return true;
            return false;
        };
        bool any = false;
        if (m_ic32 & 8) {
            for (int col = 0; col < 10 && !any; col++) any = colDown(col);
        } else if (m_keyCol < 10) {
            any = colDown(m_keyCol);
        }
        m_sysvia.setCa2(any ? 1 : 0);
    }
    // key_is_down: row 0 columns 2-9 are the start-up links (all open: Mode 7)
    bool keyIsDown() const {
        if (m_keyRow == 0 && m_keyCol >= 2 && m_keyCol <= 9) return false;
        return m_kbd->down(m_keyCol, m_keyRow);
    }

    BusConfig m_cfg;
    std::vector<uint8_t> m_os, m_ram;
    std::vector<uint8_t> m_roms[16];
    bool m_swram[16] = {};
    BbcVideo* m_video;
    BbcKeyboard* m_kbd;
    Sn76489* m_sn;
    I8271* m_fdc;
    Acia6850& m_acia;
    UefTape* m_tape;
    uint64_t m_aciaAcc = 0;
    BbcVia m_sysvia, m_uservia;
    int m_romsel = 0;
    uint8_t m_ic32 = 0, m_sdb = 0, m_sdbOut = 0;
    int m_keyRow = 0, m_keyCol = 0, m_cb2 = 0;
    bool m_fire[2] = {};
    bool m_modelA = false;
    TubeUla* m_tube = nullptr;
    uint16_t m_axis[4] = {0x7FF8, 0x7FF8, 0x7FF8, 0x7FF8};
    uint8_t m_adcStatus = 0x40, m_adcHigh = 0, m_adcLow = 0;
    int64_t m_adcLeft = 0;
    uint64_t m_cycles = 0, m_devCycle = 0;
    int m_access = 0, m_stretch = 0;
};

}  // namespace

MachineDescriptor* create(Model model, std::string* err) {
    const bool modelA = model == Model::A;
    const bool tubed = model == Model::BTube || model == Model::BZ80 || model == Model::B6809 || model == Model::BArm;
    std::vector<uint8_t> os, basic, dfs, tubeRom;
    if (!loadFile("roms/bbc/os12.rom", 0x4000, os, err)) return nullptr;
    if (!loadFile("roms/bbc/basic2.rom", 0x4000, basic, err)) return nullptr;
    if (tubed) {
        // DNFS 1.00 (DFS 1.00 and NFS 3.40): DFS 0.90 has no Tube host code
        if (!loadFile("roms/bbc/dnfs100.rom", 0x4000, dfs, err)) return nullptr;
        if (model == Model::BTube && !loadFile("roms/bbc/6502tube.rom", 0x800, tubeRom, err)) return nullptr;
        if (model == Model::BZ80 && !loadFile("roms/bbc/z80tube121.rom", 0x1000, tubeRom, err)) return nullptr;
        if (model == Model::B6809 && !loadFile("roms/bbc/6809tube.rom", 0x800, tubeRom, err)) return nullptr;
        if (model == Model::BArm && !loadFile("roms/bbc/armeval100.rom", 0x4000, tubeRom, err)) return nullptr;
    } else if (!modelA) {
        // DFS 0.90 is an 8 KB ROM: it appears twice in its 16 KB slot
        if (!loadFile("roms/bbc/dfs09.rom", 0x2000, dfs, err)) return nullptr;
    }

    auto* desc = new MachineDescriptor();
    desc->machineId = modelA ? "bbca" : model == Model::BTube ? "bbcb-6502" : model == Model::BZ80 ? "bbcb-z80"
                    : model == Model::B6809 ? "bbcb-6809" : model == Model::BArm ? "bbcb-arm" : "bbcb";
    desc->displayName = modelA ? "BBC Micro Model A"
                      : model == Model::BTube ? "BBC Micro Model B with 6502 Second Processor"
                      : model == Model::BZ80 ? "BBC Micro Model B with Z80 Second Processor"
                      : model == Model::B6809 ? "BBC Micro Model B with 6809 Second Processor"
                      : model == Model::BArm ? "BBC Micro Model B with ARM Evaluation System"
                      : "BBC Micro Model B";
    desc->licenseClass = "proprietary";
    desc->uiPanesSet = true;
    desc->uiPanes = modelA ? std::vector<std::string>{"tape"} : std::vector<std::string>{"drive", "tape"};
    desc->clockHz = CPU_HZ;

    auto* video = new BbcVideo();
    if (!video->loadTeletextFont("roms/bbc/saa5050.fnt", err)) { delete video; delete desc; return nullptr; }
    auto* kbd = new BbcKeyboard();
    auto* sn = new Sn76489();
    auto* display = new BbcDisplay(video);
    auto* sound = new BbcSound(sn);
    auto* fdc = new I8271();
    auto* acia = new Acia6850();
    auto* tape = new UefTape();
    tape->onCarrier = [acia]() { acia->dcdHigh(); };
    tape->onDataStart = [acia]() { acia->dcdLow(); };
    tape->onByte = [acia](uint8_t v) { acia->receive(v); };
    acia->onTransmit = [tape](uint8_t v) { tape->transmitted(v); };
    auto* bus = new BbcBus(std::move(os), video, kbd, sn, fdc, *acia, tape);
    bus->setModelA(modelA);
    bus->setRom(15, std::move(basic));
    if (!modelA) bus->setRom(14, std::move(dfs));   // Acorn DFS 0.90 (or DNFS) for the 8271
    desc->buses.push_back({"system", bus});
    auto* cpu = new MOS6502();
    cpu->setDataBus(bus);
    cpu->setCodeBus(bus);
    desc->cpus.push_back({"main", cpu, bus, bus, nullptr, true, 1});
    bus->onIrq = [cpu](bool on) { cpu->setIrqLine(on); };
    fdc->onNmi = [cpu](bool on) { cpu->setNmiLine(on); };

    auto* io = new IORegistry();
    desc->ioRegistry = io;
    io->registerHandler(display);
    io->registerHandler(kbd);
    io->registerHandler(sound);
    if (!modelA) io->registerHandler(fdc);
    io->registerHandler(tape);
    desc->deleters.push_back([video, display, kbd, sn, sound, fdc, tape, acia]() {
        delete display; delete video; delete kbd; delete sound; delete sn; delete fdc;
        delete tape; delete acia;
    });

    // A second processor on the Tube (b-em model.c tube_defaults: cycles per
    // BBC cycle = speed multiplier / 2):
    //  - 6502: a 65C02 at 3 MHz with 64 KB (6502tube.c);
    //  - Z80: 6 MHz, 64 KB, the client ROM until it runs above $7FFF (z80.c)
    //  - 6809: 1.5 cycles a BBC cycle, 64 KB, the ROM at $F800 until the Tube
    //    is touched, the vectors at $FEF0, the Tube's IRQ on FIRQ and its NMI
    //    on IRQ (6809tube.c)
    //  - ARM: the ARM Evaluation System, an ARM1 at about 2.4 cycles a BBC
    //    cycle, 4 MB, the ROM copied to 0 at reset, the Tube at $1000000,
    //    its IRQ on IRQ and its NMI on FIQ (arm.c)
    struct Parasite {
        ICore* cpu = nullptr;
        std::function<void()> powerOn, reset, beforeStep;
        std::function<void()> setLines;              // the Tube's IRQ/NMI to the CPU (default: /IRQ, /NMI)
        double ratio = 1.5;
    };
    std::shared_ptr<Parasite> par;
    TubeUla* tube = nullptr;
    if (tubed) {
        tube = new TubeUla();
        par = std::make_shared<Parasite>();
        if (model == Model::BTube) {
            auto* pbus = new TubeParasiteBus(tube, std::move(tubeRom));
            auto* pcpu = new MOS65C02();
            pcpu->setDataBus(pbus);
            pcpu->setCodeBus(pbus);
            desc->buses.push_back({"tube", pbus});
            desc->cpus.push_back({"tube", pcpu, pbus, pbus, nullptr, false, 1});
            par->cpu = pcpu;
            par->powerOn = [pbus, pcpu]() { pbus->powerOn(); pcpu->reset(); };
            par->reset = [pbus, pcpu]() { pbus->reset(); pcpu->reset(); };
            par->ratio = 1.5;
        } else if (model == Model::BArm) {
            auto* pbus = new ArmParasiteBus(tube, std::move(tubeRom));
            auto* pcpu = new Arm2(true);                                // the ARM1: no MUL
            pcpu->setDataBus(pbus);
            desc->buses.push_back({"tube", pbus});
            desc->cpus.push_back({"tube", pcpu, pbus, pbus, nullptr, false, 1});
            par->cpu = pcpu;
            par->powerOn = [pbus, pcpu]() { pbus->powerOn(); pcpu->reset(); };
            par->reset = [pbus, pcpu]() { pbus->reset(); pcpu->reset(); };
            par->ratio = 4.83 / 2;
        } else if (model == Model::B6809) {
            auto* pbus = new M6809ParasiteBus(tube, std::move(tubeRom));
            auto* pcpu = new M6809();
            pcpu->setDataBus(pbus);
            pcpu->setVectorBase(0xFEF0);
            desc->buses.push_back({"tube", pbus});
            desc->cpus.push_back({"tube", pcpu, pbus, pbus, nullptr, false, 1});
            par->cpu = pcpu;
            par->powerOn = [pbus, pcpu]() { pbus->powerOn(); pcpu->reset(); };
            par->reset = [pbus, pcpu]() { pbus->reset(); pcpu->reset(); };
            par->setLines = [pcpu, tube]() {
                pcpu->setFirqLine(tube->parasiteIrq());
                pcpu->setIrqLine(tube->parasiteNmi());
            };
            par->ratio = 1.5;
        } else {
            auto* pbus = new Z80ParasiteBus(std::move(tubeRom));
            auto* pio = new Z80TubeIo(tube);
            auto* pcpu = new Z80();
            pcpu->setDataBus(pbus);
            pcpu->setIoBus(pio);
            desc->buses.push_back({"tube", pbus});
            desc->buses.push_back({"tube-io", pio});
            desc->cpus.push_back({"tube", pcpu, pbus, pbus, pio, false, 1});
            par->cpu = pcpu;
            par->powerOn = [pbus, pcpu]() { pbus->powerOn(); pcpu->reset(); };
            par->reset = [pbus, pcpu]() { pbus->reset(); pcpu->reset(); };
            pcpu->setInterruptVector(0xFE);                      // IM 2 (I = $FF): the vector at $FFFE
            // The ROM pages in when an NMI is taken (its handler is at $0066)
            // and out once the Z80 runs above $7FFF (b-em z80_exec)
            auto lastNmi = std::make_shared<bool>(false);
            par->beforeStep = [pbus, pcpu, tube, lastNmi]() {
                if (pcpu->pc() & 0x8000) pbus->romOut();
                const bool nmi = tube->parasiteNmi();       // taken at the start of this step
                if (nmi && !*lastNmi) pbus->reset();
                *lastNmi = nmi;
            };
            par->ratio = 3.0;
        }
        bus->setTube(tube);
        tube->onParasiteReset = [par]() { par->reset(); };
        desc->deleters.push_back([tube]() { delete tube; });
    }

    // BREAK: the 6502, the video, the disc controller and a second
    // processor restart (b-em main_key_break). The MOS tells it from
    // power-on by the System VIA's IER, which keeps its value
    kbd->onBreak = [cpu, bus, par]() {
        bus->breakKey();
        cpu->reset();
        if (par) par->reset();
    };
    desc->onKey = [kbd](const std::string& n, bool down) { return kbd->key(n, down); };
    desc->screenButtons = {{"BREAK", {"break"}, "BREAK: the 6502 restarts (a soft reset; the program in memory stays)."}};

    // Joysticks: the fire buttons on the System VIA, the sticks on the ADC
    desc->joystickPorts = modelA ? 0 : 2;          // the Model A has no analogue port
    desc->primaryJoystickPort = 0;
    // Digital sticks drive the analogue channels to their ends
    desc->onJoystick = [bus](int port, uint8_t bits) {
        const int p = (port & 1) * 2;
        bus->setAxis(p, !(bits & 0x04) ? 0xFFF0 : !(bits & 0x08) ? 0x0000 : 0x7FF8);
        bus->setAxis(p + 1, !(bits & 0x01) ? 0xFFF0 : !(bits & 0x02) ? 0x0000 : 0x7FF8);
        bus->setFire(port, !(bits & 0x10));
    };

    // Sideways RAM in the free banks, fitted at run time (a 16 KB board per
    // bank, as Watford's and Solidisk's; b-em's swram)
    {
        MachineDescriptor::ExpansionSlot sw;
        sw.name = "swram";
        sw.description = "Sideways RAM: 16 KB banks at &8000-&BFFF paged by ROMSEL (&FE30), in banks without a ROM";
        sw.devices = {{"ram", "Sideways RAM banks: a size (16K = bank 7, 32K = 6-7, 64K = 4-7, 128K = 0-7) or a list such as 4,5",
                       {"16K", "32K", "64K", "128K"}, "64K"}};
        sw.install = [bus](const std::string& device, const std::string& option, std::string& err) {
            if (!device.empty() && device != "ram") { err = "no device '" + device + "' for the swram slot (ram)"; return false; }
            std::vector<int> banks;
            if (!device.empty()) {
                std::string o = option.empty() ? "64K" : option;
                for (auto& c : o) c = (char)toupper((unsigned char)c);
                if (o == "16K") banks = {7};
                else if (o == "32K") banks = {6, 7};
                else if (o == "64K") banks = {4, 5, 6, 7};
                else if (o == "128K") banks = {0, 1, 2, 3, 4, 5, 6, 7};
                else {
                    std::string cur;
                    for (char c : o + ",") {
                        if (c == ',' || c == ' ') {
                            if (!cur.empty()) {
                                char* end = nullptr;
                                const long b = std::strtol(cur.c_str(), &end, 16);   // 0-9, A-F as *ROMS shows them
                                if (*end || b < 0 || b > 15) { err = "'" + cur + "' isn't a bank (0-F)"; return false; }
                                banks.push_back((int)b);
                            }
                            cur.clear();
                        } else cur += c;
                    }
                    if (banks.empty()) { err = "a size (16K, 32K, 64K, 128K) or banks such as 4,5"; return false; }
                }
                for (int b : banks)
                    if (bus->hasRom(b)) { err = "bank " + std::to_string(b) + " holds a ROM (BASIC is 15, the DFS 14)"; return false; }
            }
            for (int b = 0; b < 16; ++b) {
                const bool want = std::find(banks.begin(), banks.end(), b) != banks.end();
                if (want != bus->sidewaysRam(b)) bus->setSidewaysRam(b, want);
            }
            return true;
        };
        sw.info = [bus]() -> std::string {
            std::string list;
            int n = 0;
            for (int b = 0; b < 16; ++b)
                if (bus->sidewaysRam(b)) { list += (list.empty() ? "" : ","); list += "0123456789ABCDEF"[b]; ++n; }
            return n ? "ram (" + std::to_string(n * 16) + "K: banks " + list + ")" : "";
        };
        desc->expansionSlots.push_back(std::move(sw));
    }

    desc->onReset = [bus, io, cpu, tube, par](MachineDescriptor&) {     // power on
        bus->powerOn();
        io->resetAll();
        cpu->reset();
        if (tube) {
            tube->reset();
            par->powerOn();
        }
    };
    // The second processor runs its share of cycles for each of the BBC's,
    // unless the Tube holds it in reset
    auto budget = std::make_shared<double>(0.0);
    desc->schedulerStep = [bus, cpu, io, tube, par, budget](MachineDescriptor&) -> int {
        bus->begin();
        const int c = bus->end(cpu->step());
        io->tickAll((uint64_t)c);
        if (tube) {
            if (tube->parasiteHeld()) {
                *budget = 0;
            } else {
                *budget += c * par->ratio;
                while (*budget > 0) {
                    if (par->setLines) par->setLines();
                    else {
                        par->cpu->setIrqLine(tube->parasiteIrq());
                        par->cpu->setNmiLine(tube->parasiteNmi());
                    }
                    if (par->beforeStep) par->beforeStep();
                    *budget -= par->cpu->step();
                }
                bus->tubeChanged();
            }
        }
        return c;
    };
    if (desc->onReset) desc->onReset(*desc);
    return desc;
}

}  // namespace bbc
