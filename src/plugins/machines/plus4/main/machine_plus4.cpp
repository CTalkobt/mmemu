// Commodore Plus/4 and C16. Memory map, ROM banking, the 7501 I/O port and
// the keyboard after VICE (src/plus4/plus4mem.c, ted-mem.c ted08_store,
// data/PLUS4/gtk3_sym.vkm), GPL-2.0-or-later, VICE team.

#include "libcore/main/cbm_ready_prompt.h"
#include "machine_plus4.h"
#include "libcore/main/intercept.h"
#include "libcore/main/machine_desc.h"
#include "libdevices/main/io_registry.h"
#include "libdevices/main/io_handler.h"
#include "libdevices/main/ikeyboard_matrix.h"
#include "libdevices/main/shared_irq_manager.h"
#include "libdebug/main/execution_observer.h"
#include "libmem/main/ibus.h"
#include "plugins/6502/main/cpu6502.h"
#include "plugins/devices/ted/main/ted.h"
#include "plugins/devices/iec_drive/main/iec_drive.h"
#include "plugins/devices/datasette/main/datasette.h"
#include "plugins/devices/acia6551/main/acia6551.h"
#include "libdevices/main/isignal_line.h"
#include <functional>
#include "util/path_util.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <vector>

namespace plus4 {
namespace {

using Rom = std::vector<uint8_t>;

bool loadRom(const std::string& rel, Rom& out, std::string* err) {
    std::string path = PathUtil::findResource(rel);
    std::ifstream f(path, std::ios::binary);
    if (!f) { if (err) *err = "missing ROM " + rel; return false; }
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    if (out.size() != 0x4000) { if (err) *err = rel + ": not 16 KB"; return false; }
    return true;
}

// ---------------------------------------------------------------------------
// The bus (plus4mem.c)
// ---------------------------------------------------------------------------

/** A signal line backed by the bus's state. */
class FnLine : public ISignalLine {
public:
    FnLine(std::function<bool()> get, std::function<void(bool)> set = nullptr)
        : m_get(std::move(get)), m_set(std::move(set)) {}
    bool get() const override { return m_get ? m_get() : true; }
    void set(bool level) override { if (m_set) m_set(level); }
    void pulse() override { set(false); set(true); }
private:
    std::function<bool()> m_get;
    std::function<void(bool)> m_set;
};

class Plus4Bus : public IBus {
public:
    Plus4Bus(Model model, Rom basic, Rom kernal, Rom funcLo, Rom funcHi)
        : m_ramMask(model == Model::Plus4 ? 0xFFFF : 0x3FFF),
          m_basic(std::move(basic)), m_kernal(std::move(kernal)),
          m_funcLo(std::move(funcLo)), m_funcHi(std::move(funcHi)) {
        m_cfg = {16, 8, BusRole::DATA, true, 0xFFFF};
        powerOn();
    }
    void setTed(Ted* ted) { m_ted = ted; }
    void setAcia(IOHandler* acia) { m_acia = acia; }
    /** The serial bus's drive, on the same lines as a C64's CIA2 port A
     *  (bits 3-5 out, a 1 pulling ATN/CLK/DATA low; bits 6/7 in): so the
     *  true drive hears and answers too, not only the DOS-level one */
    void setDrive(IecDrive* d) {
        m_drive = d;
        if (d) { d->setDdr(0x38); portChanged(); }
    }

    /** The cartridge ROMs, C1 low/high (bank 2) and C2 low/high (bank 3),
     *  16 KB each; an empty one reads $FF (plus4cart.c c1lo/c1hi_read). */
    using CartRoms = std::array<Rom, 4>;
    /**
     * A bank-switching cartridge (VICE src/plus4/cart/): a register in I/O
     * picks a 16 KB bank of a large ROM for C1 low (and, Multi Cart, C1 high).
     * Magic Cart: $FDFE, 128 KB-2 MB; Multi Cart: $FDA0, two halves for low
     * and high; 1MB Cartridge (Jacint): $FE00, 64 banks. Power-on bank 0.
     */
    struct Banked {
        enum Kind { None, Magic, Multi, Jacint } kind = None;
        std::vector<uint8_t> lo, hi;    // hi: Multi Cart only
        uint32_t mask = 0;              // the offset's wrap (VICE's filesize - 1)
        uint16_t reg = 0;               // the register's address
        uint8_t bank = 0;
    };
    void setCartridge(CartRoms roms, std::string label) { setCartridge(std::move(roms), std::move(label), Banked()); }
    void setCartridge(CartRoms roms, std::string label, Banked banked) {
        m_cart = std::move(roms);
        m_banked = std::move(banked);
        m_cartLabel = std::move(label);
    }
    const std::string& cartridgeLabel() const { return m_cartLabel; }
    uint8_t cartridgeBank() const { return m_banked.bank; }
    /** The internal C2 sockets (the board's spare ROM sockets, e.g. the V364's
     *  speech software): read where a cartridge has no C2 ROM of its own. */
    void setInternalC2(Rom lo, Rom hi, std::string label) {
        m_c2Lo = std::move(lo);
        m_c2Hi = std::move(hi);
        m_c2Label = std::move(label);
    }
    const std::string& internalC2Label() const { return m_c2Label; }

    // The cassette port (plus4mem.c mem_proc_port_store/read, plus4pio1.c)
    /** Motor on: port bit 3 low (or an input). */
    bool tapeMotorOn() const { return !(m_portDir & m_portData & 0x08); }
    /** The write line: port bit 1 (shared with the serial CLK output). */
    bool tapeWrite() const { return (~m_portDir | m_portData) & 0x02; }
    void setTapeRead(bool level) { m_tapeRead = level; }
    /** The sense switch on the 6529 at $FD10, bit 2 (low = a button down). */
    void setTapeSense(bool level) { m_tapeSense = level; }
    bool tapeSense() const { return m_tapeSense; }

    // Banking state
    void setRomOn(bool on) { m_romOn = on; }
    bool romOn() const { return m_romOn; }
    uint8_t romBanks() const { return m_banks; }        // bits 0-1 low, 2-3 high
    uint8_t keyboardLatch() const { return m_kbdLatch; }
    void resetBanks() { m_romOn = true; m_banks = 0; m_kbdLatch = 0xFF; m_portDir = 0; m_portData = 0; m_banked.bank = 0; portChanged(); }
    void powerOn() {
        // VICE initialises RAM with a pattern; a fixed one keeps runs repeatable
        for (size_t i = 0; i < sizeof m_ram; ++i) m_ram[i] = (i & 0x40) ? 0xFF : 0x00;
        resetBanks();
    }

    uint8_t ramByte(uint16_t addr) const { return m_ram[addr & m_ramMask]; }
    /** 16, 32 or 64 KB (VICE's RamSize): the RAM repeats through the 64K map. */
    void setRamKb(int kb) { m_ramMask = (uint16_t)(kb * 1024 - 1); }
    int ramKb() const { return (m_ramMask + 1) / 1024; }
    /** What the TED sees: RAM, or ROM in the current banking (character data from ROM). */
    uint8_t tedFetch(uint16_t addr, bool fromRom) {
        if (fromRom && addr >= 0x8000) return romRead(addr);
        return m_ram[addr & m_ramMask];
    }

    const BusConfig& config() const override { return m_cfg; }
    const char* name() const override { return "system"; }

    uint8_t read8(uint32_t addr) override {
        addr &= 0xFFFF;
        uint8_t v = read((uint16_t)addr, false);
        if (m_readObserver) m_readObserver->onMemoryRead(this, addr, v);
        return v;
    }
    uint8_t peek8(uint32_t addr) override { return read((uint16_t)(addr & 0xFFFF), true); }

    void write8(uint32_t addr, uint8_t val) override {
        addr &= 0xFFFF;
        uint8_t before = m_observer ? read((uint16_t)addr, true) : 0;
        if (addr < 2) {
            if (addr == 0) m_portDir = val & 0xDF;
            else           m_portData = val;
            portChanged();
        }
        if (addr >= 0xFD00 && addr < 0xFF40 && io(addr, &val, true, false)) {
            // an I/O register
        } else {
            m_ram[addr & m_ramMask] = val;                  // writes under ROM go to RAM
        }
        if (m_observer) m_observer->onMemoryWrite(this, addr, before, val);
    }

    size_t stateSize() const override { return sizeof m_ram; }
    void saveState(uint8_t* buf) const override { std::memcpy(buf, m_ram, sizeof m_ram); }
    void loadState(const uint8_t* buf) override { std::memcpy(m_ram, buf, sizeof m_ram); }
    int  writeCount() const override { return 0; }
    void getWrites(uint32_t*, uint8_t*, uint8_t*, int) const override {}
    void clearWriteLog() override {}

private:
    uint8_t romRead(uint16_t addr) const {
        if (addr < 0xC000) {
            switch (m_banks & 3) {
                case 0: return m_basic[addr - 0x8000];
                case 1: return m_funcLo.empty() ? 0xFF : m_funcLo[addr - 0x8000];
                case 2: return cartByte(0, addr);           // C1 low
                default: return cartByte(2, addr);          // C2 low
            }
        }
        if (addr >= 0xFC00 && addr < 0xFD00) return m_kernal[addr - 0xC000];   // always the KERNAL
        switch ((m_banks >> 2) & 3) {
            case 0: return m_kernal[addr - 0xC000];
            case 1: return m_funcHi.empty() ? 0xFF : m_funcHi[addr - 0xC000];
            case 2: return cartByte(1, addr);               // C1 high
            default: return cartByte(3, addr);              // C2 high
        }
    }
    uint8_t cartByte(int rom, uint16_t addr) const {
        if (m_banked.kind != Banked::None && rom < 2) {
            const auto& r = rom == 0 ? m_banked.lo : m_banked.hi;
            if (r.empty()) return 0xFF;
            return r[(((uint32_t)addr & 0x3FFF) + (uint32_t)m_banked.bank * 0x4000) & m_banked.mask];
        }
        const Rom& r = m_cart[rom];
        if (r.empty() && rom >= 2) {                        // the internal C2 sockets
            const Rom& c2 = rom == 2 ? m_c2Lo : m_c2Hi;
            return c2.empty() ? 0xFF : c2[addr & 0x3FFF];
        }
        return r.empty() ? 0xFF : r[addr & 0x3FFF];
    }

    uint8_t read(uint16_t addr, bool peek) {
        if (addr < 2) {
            if (addr == 0) return m_portDir;
            // 7501 port (mem_proc_port_read): serial CLK/DATA in (bits 6/7,
            // high = released), cassette read (4), motor and write in (3, 1)
            // idle high; bit 5 absent
            uint8_t input = 0xFF;
            if (!m_tapeRead) input &= (uint8_t)~0x10;
            if (m_drive) {
                const uint8_t bus = peek ? m_drive->peekPort() : m_drive->readPort();
                input &= (uint8_t)(bus | 0x3F);
            }
            return (uint8_t)(((input & ~m_portDir) | (m_portData & m_portDir)) & 0xDF);
        }
        if (addr >= 0xFD00 && addr < 0xFF40) {
            uint8_t v = 0xFF;
            if (io(addr, &v, false, peek)) return v;
        }
        if (addr >= 0x8000 && m_romOn) return romRead(addr);
        return m_ram[addr & m_ramMask];
    }

    /** The serial bus outputs: bit 0 DATA, 1 CLK, 2 ATN; a 1 pulls the
     *  line low (through a 7406), an input bit leaves it released. */
    void portChanged() {
        if (!m_drive) return;
        const uint8_t out = m_portData & m_portDir;
        m_drive->writePort((uint8_t)((out & 0x04) << 1 | (out & 0x02) << 3 | (out & 0x01) << 5));
    }

    /** An I/O access at $FD00-$FF3F; false where the TED leaves it to the
     *  RAM/ROM underneath ($FF20-$FF3D, and reads of $FF3E/$FF3F with ROM
     *  selected: plus4mem.c ram_ffxx_read / rom_ffxx_read / *_ffxx_store). */
    bool io(uint16_t addr, uint8_t* v, bool write, bool peek) {
        if (addr >= 0xFF00) {                               // TED
            if (!m_ted) return true;
            if (write)     return m_ted->ioWrite(this, addr, *v);
            if (peek)      return m_ted->ioPeek(this, addr, v);
            return m_ted->ioRead(this, addr, v);
        }
        if (addr < 0xFD10) {                                // ACIA (Plus/4 only)
            if (m_acia) {
                if (write)     m_acia->ioWrite(this, addr, *v);
                else if (peek) m_acia->ioPeek(this, addr, v);
                else           m_acia->ioRead(this, addr, v);
            }
            return true;
        }
        if (addr < 0xFD20) {                                // 6529B user port
            // Quasi-bidirectional: a pin reads low if written low or pulled
            // low outside (bit 2: the cassette sense switch)
            if (write) m_userPort = *v;
            else       *v = (uint8_t)(m_userPort & (m_tapeSense ? 0xFF : ~0x04));
            return true;
        }
        if (addr >= 0xFD30 && addr < 0xFD40) {              // 6529B keyboard row latch
            if (write) m_kbdLatch = *v; else *v = m_kbdLatch;
            return true;
        }
        if (addr >= 0xFDD0 && addr < 0xFDE0) {              // ROM bank select (write only)
            if (write) m_banks = addr & 0x0F;
            return true;
        }
        if (m_banked.kind != Banked::None && addr == m_banked.reg) {   // the cartridge's bank (write only)
            if (write) m_banked.bank = *v;
            return true;
        }
        // $FE00-$FEFF (TCBM drives) and the rest: nothing there
        return true;
    }

    BusConfig m_cfg;
    uint16_t m_ramMask;
    uint8_t m_ram[0x10000];
    Rom m_basic, m_kernal, m_funcLo, m_funcHi;
    CartRoms m_cart;
    Banked m_banked;
    Rom m_c2Lo, m_c2Hi;
    std::string m_c2Label;
    std::string m_cartLabel;
    Ted* m_ted = nullptr;
    IOHandler* m_acia = nullptr;
    IecDrive* m_drive = nullptr;
    bool m_tapeRead = true, m_tapeSense = true;
    bool m_romOn = true;
    uint8_t m_banks = 0;
    uint8_t m_kbdLatch = 0xFF, m_userPort = 0xFF;
    uint8_t m_portDir = 0, m_portData = 0;
};

// ---------------------------------------------------------------------------
// The keyboard: an 8x8 matrix, rows selected by the $FD30 latch (active
// low), columns read at TED $FF08. Positions from VICE's data/PLUS4/gtk3_sym.vkm.
// ---------------------------------------------------------------------------

class Plus4Keyboard : public IOHandler, public IKeyboardMatrix {
public:
    Plus4Keyboard() {
        static const struct { const char* name; int row, col; } keys[] = {
            {"delete", 0, 0}, {"return", 0, 1}, {"pound", 0, 2}, {"help", 0, 3},
            {"f1", 0, 4}, {"f2", 0, 5}, {"f3", 0, 6}, {"at", 0, 7},
            {"3", 1, 0}, {"w", 1, 1}, {"a", 1, 2}, {"4", 1, 3}, {"z", 1, 4}, {"s", 1, 5}, {"e", 1, 6}, {"left_shift", 1, 7},
            {"5", 2, 0}, {"r", 2, 1}, {"d", 2, 2}, {"6", 2, 3}, {"c", 2, 4}, {"f", 2, 5}, {"t", 2, 6}, {"x", 2, 7},
            {"7", 3, 0}, {"y", 3, 1}, {"g", 3, 2}, {"8", 3, 3}, {"b", 3, 4}, {"h", 3, 5}, {"u", 3, 6}, {"v", 3, 7},
            {"9", 4, 0}, {"i", 4, 1}, {"j", 4, 2}, {"0", 4, 3}, {"m", 4, 4}, {"k", 4, 5}, {"o", 4, 6}, {"n", 4, 7},
            {"down", 5, 0}, {"p", 5, 1}, {"l", 5, 2}, {"up", 5, 3}, {"period", 5, 4}, {"colon", 5, 5}, {"minus", 5, 6}, {"comma", 5, 7},
            {"left", 6, 0}, {"asterisk", 6, 1}, {"semicolon", 6, 2}, {"right", 6, 3}, {"escape", 6, 4}, {"equal", 6, 5}, {"plus", 6, 6}, {"slash", 6, 7},
            {"1", 7, 0}, {"home", 7, 1}, {"control", 7, 2}, {"2", 7, 3}, {"space", 7, 4}, {"cbm", 7, 5}, {"q", 7, 6}, {"run_stop", 7, 7},
        };
        for (const auto& k : keys) m_map[k.name] = {k.row, k.col};
        m_map["right_shift"] = m_map["left_shift"];          // one SHIFT line
        // Other names for the same keys (GUI and other machines)
        m_alias = {{"alt", "cbm"}, {"commodore", "cbm"}, {"ctrl", "control"}, {"kpeq", "equal"},
                   {"backspace", "delete"}, {"shift", "left_shift"}, {"f8", "help"}, {"clr", "home"}};
        // Characters typed with SHIFT
        m_shifted = {{"exclaim", "1"}, {"dquote", "2"}, {"hash", "3"}, {"dollar", "4"}, {"percent", "5"},
                     {"ampersand", "6"}, {"squote", "7"}, {"lparen", "8"}, {"rparen", "9"},
                     {"question", "slash"}, {"less", "comma"}, {"greater", "period"},
                     {"bracket_left", "colon"}, {"bracket_right", "semicolon"},
                     {"f4", "f1"}, {"f5", "f2"}, {"f6", "f3"}, {"f7", "help"}, {"insert", "delete"}};
        clearKeys();
    }

    /** $FF08: the columns of the rows the latch selects, plus the joysticks (ted08_store). */
    uint8_t read(uint8_t latch, uint8_t ff08) const {
        uint8_t v = 0xFF;
        for (int r = 0; r < 8; ++r)
            if (!(latch & (1 << r))) v &= m_rows[r];
        if (!(ff08 & 0x04)) {                               // joystick 1
            v &= (uint8_t)~(m_joy[0] & 0x0F);
            if (m_joy[0] & 0x10) v &= (uint8_t)~0x40;
        }
        if (!(ff08 & 0x02)) {                               // joystick 2
            v &= (uint8_t)~(m_joy[1] & 0x0F);
            if (m_joy[1] & 0x10) v &= (uint8_t)~0x80;
        }
        return v;
    }
    /** Joystick port 0/1: active-low up, down, left, right, fire. */
    void setJoystick(int port, uint8_t activeLow) { if (port >= 0 && port < 2) m_joy[port] = (uint8_t)(~activeLow & 0x1F); }

    bool key(const std::string& name, bool down) {
        std::string n = name;
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        if (auto a = m_alias.find(n); a != m_alias.end()) n = a->second;
        auto it = m_map.find(n);
        if (it == m_map.end()) {
            auto s = m_shifted.find(n);
            if (s == m_shifted.end()) return false;
            set("left_shift", down);
            set(s->second, down);
            return true;
        }
        set(n, down);
        return true;
    }

    // IOHandler (ticks the typing queue)
    const char* name() const override { return "Keyboard"; }
    uint32_t baseAddr() const override { return 0; }
    uint32_t addrMask() const override { return 0; }
    bool ioRead(IBus*, uint32_t, uint8_t*) override { return false; }
    bool ioWrite(IBus*, uint32_t, uint8_t) override { return false; }
    void reset() override { m_queue.clear(); clearKeys(); }
    void tick(uint64_t cycles) override {
        if (m_queue.empty()) return;
        if (m_timer > cycles) { m_timer -= cycles; return; }
        auto ev = m_queue.front();
        m_queue.pop_front();
        if (ev.first.empty()) clearKeys(); else key(ev.first, ev.second);
        m_timer = 40000;                                    // ~23 ms at the TED clock
    }

    // IKeyboardMatrix
    void keyDown(int row, int col) override { if (row >= 0 && row < 8) m_rows[row] &= (uint8_t)~(1 << col); }
    void keyUp(int row, int col) override { if (row >= 0 && row < 8) m_rows[row] |= (uint8_t)(1 << col); }
    void clearKeys() override { std::memset(m_rows, 0xFF, sizeof m_rows); }
    bool pressKeyByName(const std::string& n, bool down) override { return key(n, down); }
    IPortDevice* getPort(int) override { return nullptr; }
    void enqueueText(const std::string& text) override {
        for (size_t i = 0; i < text.size(); ++i) {
            char c = text[i];
            std::string name;
            if (c == '\\' && i + 1 < text.size() && (text[i + 1] == 'n' || text[i + 1] == 'r')) { ++i; name = "return"; }
            else if (c == '\n' || c == '\r') name = "return";
            else if (std::isalpha((unsigned char)c)) name = std::string(1, (char)std::tolower((unsigned char)c));   // plain key: capitals
            else if (std::isdigit((unsigned char)c)) name = std::string(1, c);
            else {
                static const std::map<char, const char*> sym = {
                    {' ', "space"}, {'!', "exclaim"}, {'"', "dquote"}, {'#', "hash"}, {'$', "dollar"}, {'%', "percent"},
                    {'&', "ampersand"}, {'\'', "squote"}, {'(', "lparen"}, {')', "rparen"}, {'*', "asterisk"},
                    {'+', "plus"}, {',', "comma"}, {'-', "minus"}, {'.', "period"}, {'/', "slash"}, {':', "colon"},
                    {';', "semicolon"}, {'<', "less"}, {'=', "equal"}, {'>', "greater"}, {'?', "question"}, {'@', "at"},
                    {'[', "bracket_left"}, {']', "bracket_right"}};
                auto it = sym.find(c);
                if (it == sym.end()) continue;
                name = it->second;
            }
            m_queue.push_back({name, true});
            m_queue.push_back({name, false});
            m_queue.push_back({"", false});
        }
    }

private:
    void set(const std::string& n, bool down) {
        auto it = m_map.find(n);
        if (it == m_map.end()) return;
        if (down) keyDown(it->second.first, it->second.second);
        else      keyUp(it->second.first, it->second.second);
    }
    std::map<std::string, std::pair<int, int>> m_map;
    std::map<std::string, std::string> m_alias, m_shifted;
    uint8_t m_rows[8];
    uint8_t m_joy[2] = {0, 0};
    std::deque<std::pair<std::string, bool>> m_queue;
    uint64_t m_timer = 0;
};

/**
 * A cartridge image into the four 16 KB ROMs, after VICE (plus4cart.c
 * cartridge_detect, plus4-generic.c generic_bin_attach / generic_crt_attach):
 * a raw 8 or 16 KB image is C1 low, 32 KB C1 low and high; a .crt has the
 * header "PLUS4 CARTRIDGE ", hardware type 0 (generic) and CHIP packets with
 * bank 0 (C1) or 1 (C2) at $8000 (low) or $C000 (high), 4, 8 or 16 KB.
 * A short ROM is padded with $FF.
 */
bool parseCartridge(const std::vector<uint8_t>& img, Plus4Bus::CartRoms& roms, Plus4Bus::Banked& banked,
                    std::string& type, std::string& err) {
    auto put = [&](int rom, const uint8_t* data, size_t n) {
        roms[rom].assign(0x4000, 0xFF);
        std::memcpy(roms[rom].data(), data, std::min<size_t>(n, 0x4000));
    };
    auto be16 = [&](size_t o) { return (uint32_t)(img[o] << 8 | img[o + 1]); };
    auto be32 = [&](size_t o) { return be16(o) << 16 | be16(o + 2); };
    static const char kSig[] = "PLUS4 CARTRIDGE ";
    if (img.size() >= 0x40 && std::memcmp(img.data(), kSig, 16) == 0) {
        const uint32_t hw = be16(0x16);
        std::string name(img.begin() + 0x20, img.begin() + 0x40);
        name = name.substr(0, name.find('\0'));
        size_t o = std::max<uint32_t>(be32(0x10), 0x40);
        if (hw >= 1 && hw <= 3) {
            // Magic Cart (1), Multi Cart (2), 1MB Cartridge (3): 16 KB CHIPs by
            // bank (magiccart.c, multicart.c, jacint1mb.c *_crt_attach)
            static const char* kNames[] = {"", "Magic Cart", "Multi Cart", "1MB Cartridge"};
            const uint32_t half = 0x200000;                 // the Multi Cart's low/high halves
            banked.kind = hw == 1 ? Plus4Bus::Banked::Magic : hw == 2 ? Plus4Bus::Banked::Multi : Plus4Bus::Banked::Jacint;
            banked.reg = hw == 1 ? 0xFDFE : hw == 2 ? 0xFDA0 : 0xFE00;
            banked.lo.assign(hw == 2 ? half : hw == 3 ? 0x100000 : 0x200000, 0xFF);
            if (hw == 2) banked.hi.assign(half, 0xFF);
            const uint32_t maxBank = hw == 3 ? 64 : 128;
            int chips = 0;
            while (o + 16 <= img.size() && std::memcmp(&img[o], "CHIP", 4) == 0) {
                uint32_t len = be32(o + 4), bank = be16(o + 10), start = be16(o + 12), size = be16(o + 14);
                if (len < 16 + size || o + 16 + size > img.size()) { err = "truncated CHIP packet"; return false; }
                if (bank >= maxBank || size != 0x4000 || (hw != 2 && start != 0x8000)) { err = "unsupported CHIP packet for a " + std::string(kNames[hw]); return false; }
                auto& dest = (hw == 2 && start == 0xC000) ? banked.hi : banked.lo;
                std::memcpy(dest.data() + bank * 0x4000, &img[o + 16], 0x4000);
                ++chips;
                o += len;
            }
            if (hw == 1 && chips != 8 && chips != 16 && chips != 32 && chips != 64 && chips != 128) { err = "a Magic Cart has 8-128 CHIPs (a power of two)"; return false; }
            if (hw == 2 && chips != 128 && chips != 256) { err = "a Multi Cart has 128 or 256 CHIPs"; return false; }
            if (hw == 3 && !chips) { err = "no CHIP packets"; return false; }
            banked.mask = hw == 1 ? (uint32_t)chips * 0x4000 - 1 : hw == 2 ? ((uint32_t)chips * 0x4000 - 1) >> 1 : 0xFFFFF;
            type = std::string(kNames[hw]) + (name.empty() ? std::string() : ": " + name);
            return true;
        }
        if (hw != 0) { err = "unsupported .crt hardware type " + std::to_string(hw) + " (generic 0, Magic Cart 1, Multi Cart 2, 1MB Cartridge 3)"; return false; }
        int chips = 0;
        while (o + 16 <= img.size() && std::memcmp(&img[o], "CHIP", 4) == 0) {
            uint32_t len = be32(o + 4), bank = be16(o + 10), start = be16(o + 12), size = be16(o + 14);
            if (len < 16 + size || o + 16 + size > img.size()) { err = "truncated CHIP packet"; return false; }
            if (bank > 1 || (start != 0x8000 && start != 0xC000) ||
                (size != 0x1000 && size != 0x2000 && size != 0x4000)) {
                char msg[96];
                std::snprintf(msg, sizeof msg, "unsupported CHIP packet (bank %u, $%04X, %u bytes)",
                              (unsigned)bank, (unsigned)start, (unsigned)size);
                err = msg;
                return false;
            }
            put((int)bank * 2 + (start == 0xC000), &img[o + 16], size);
            ++chips;
            o += len;
        }
        if (!chips) { err = "no CHIP packets"; return false; }
        type = "Plus/4 .crt" + (name.empty() ? std::string() : ": " + name);
        return true;
    }
    if (img.size() == 0x2000 || img.size() == 0x4000) {
        put(0, img.data(), img.size());
        type = std::to_string(img.size() / 1024) + " KB C1 low";
        return true;
    }
    if (img.size() == 0x8000) {
        put(0, img.data(), 0x4000);
        put(1, img.data() + 0x4000, 0x4000);
        type = "32 KB C1 low/high";
        return true;
    }
    // Raw banked images (VICE takes their type from its command line): 128 KB-
    // 2 MB a Magic Cart, 4 MB a Multi Cart (its low half, then its high)
    const size_t n = img.size();
    if (n == 0x20000 || n == 0x40000 || n == 0x80000 || n == 0x100000 || n == 0x200000) {
        banked.kind = Plus4Bus::Banked::Magic;
        banked.reg = 0xFDFE;
        banked.lo = img;
        banked.mask = (uint32_t)n - 1;
        type = std::to_string(n >= 0x100000 ? n >> 20 : n >> 10) + (n >= 0x100000 ? " MB" : " KB") + " Magic Cart";
        return true;
    }
    if (n == 0x400000) {
        banked.kind = Plus4Bus::Banked::Multi;
        banked.reg = 0xFDA0;
        banked.lo.assign(img.begin(), img.begin() + 0x200000);
        banked.hi.assign(img.begin() + 0x200000, img.end());
        banked.mask = 0x1FFFFF;
        type = "4 MB Multi Cart";
        return true;
    }
    err = "not a Plus/4 cartridge (a raw 8, 16 or 32 KB image, a 128 KB-2 MB Magic Cart, a 4 MB Multi Cart, or a .crt with a PLUS4 CARTRIDGE header)";
    return false;
}

Plus4Bus* plus4Bus(MachineDescriptor* m) {
    if (!m) return nullptr;
    for (auto& b : m->buses)
        if (auto* p = dynamic_cast<Plus4Bus*>(b.bus)) return p;
    return nullptr;
}

} // namespace

bool insertCartridge(MachineDescriptor* m, const std::vector<uint8_t>& image,
                     const std::string& label, std::string& err) {
    auto* bus = plus4Bus(m);
    if (!bus) { err = "Not a Plus/4, C16 or C116."; return false; }
    Plus4Bus::CartRoms roms;
    Plus4Bus::Banked banked;
    std::string type;
    if (!parseCartridge(image, roms, banked, type, err)) return false;
    bus->setCartridge(std::move(roms), label + " (" + type + ")", std::move(banked));
    if (m->onReset) m->onReset(*m);   // the KERNAL polls the banks at reset
    return true;
}

void removeCartridge(MachineDescriptor* m) {
    auto* bus = plus4Bus(m);
    if (!bus) return;
    bus->setCartridge({}, "");
    if (m->onReset) m->onReset(*m);
}

std::string cartridgeInfo(MachineDescriptor* m) {
    auto* bus = plus4Bus(m);
    return bus ? bus->cartridgeLabel() : "";
}

MachineDescriptor* create(Model model, bool ntsc, std::string* err) {
    Rom basic, kernal, funcLo, funcHi;
    if (!loadRom("roms/plus4/basic.318006-01.bin", basic, err)) return nullptr;
    if (!loadRom(ntsc ? "roms/plus4/kernal.318005-05.bin" : "roms/plus4/kernal.318004-05.bin", kernal, err))
        return nullptr;
    if (model == Model::Plus4) {
        if (!loadRom("roms/plus4/3-plus-1.317053-01.bin", funcLo, err)) return nullptr;
        if (!loadRom("roms/plus4/3-plus-1.317054-01.bin", funcHi, err)) return nullptr;
    }

    auto* desc = new MachineDescriptor();
    const char* id = model == Model::C16 ? "c16" : model == Model::C116 ? "c116" : "plus4";
    desc->machineId = std::string(id) + (ntsc ? "-ntsc" : "");
    desc->displayName = model == Model::C16  ? "Commodore 16"
                      : model == Model::C116 ? "Commodore 116" : "Commodore Plus/4";
    if (ntsc) desc->displayName += " (NTSC)";
    desc->licenseClass = "proprietary";
    desc->uiPanesSet = true;
    desc->uiPanes = {"cartridge", "graphics-ted"};
    desc->graphicsFormats = {"ted-char", "ted-char-mc"};

    auto* bus = new Plus4Bus(model, std::move(basic), std::move(kernal), std::move(funcLo), std::move(funcHi));
    desc->buses.push_back({"system", bus});
    auto* cpu = new MOS6502();
    cpu->setDataBus(bus);
    cpu->setCodeBus(bus);
    desc->cpus.push_back({"main", cpu, bus, bus, nullptr, true, 1});

    auto* io = new IORegistry();
    desc->ioRegistry = io;
    auto* ted = new Ted(ntsc ? Ted::Standard::NTSC : Ted::Standard::PAL);
    auto* kbd = new Plus4Keyboard();
    io->registerHandler(ted);
    io->registerHandler(kbd);
    // Unit 8 on the serial bus: a host folder (the current directory) or a
    // disk image (`disk mount 8 <folder or image>`)
    auto* drive = new IecDrive(8);
    drive->setClockHz(Ted::clockHz(ntsc ? Ted::Standard::NTSC : Ted::Standard::PAL));
    io->registerHandler(drive);
    // The 1531 datasette on the cassette port (CLI `tape mount|play|record|save`)
    auto* tape = new Datasette();
    tape->setName("Tape");
    tape->setHalfWaveMode(true, ntsc);
    auto* motorLine = new FnLine([bus]() { return !bus->tapeMotorOn(); });   // low = running
    auto* writeLine = new FnLine([bus]() { return bus->tapeWrite(); });
    auto* readLine  = new FnLine(nullptr, [bus](bool l) { bus->setTapeRead(l); });
    auto* senseLine = new FnLine([bus]() { return bus->tapeSense(); }, [bus](bool l) { bus->setTapeSense(l); });
    tape->setMotorLine(motorLine);
    tape->setWriteLine(writeLine);
    tape->setReadPulseLine(readLine);
    tape->setSenseLine(senseLine);
    io->registerHandler(tape);
    desc->deleters.push_back([ted, kbd, drive, tape, motorLine, writeLine, readLine, senseLine]() {
        delete ted; delete kbd; delete drive; delete tape;
        delete motorLine; delete writeLine; delete readLine; delete senseLine;
    });
    bus->setTed(ted);
    bus->setDrive(drive);

    auto* irq = new SharedIrqManager(cpu);
    desc->deleters.push_back([irq]() { delete irq; });

    // The Plus/4's RS-232: a 6551 at $FD00 on the IRQ (the C16 has none;
    // CLI `serial loopback|tcp:PORT|none`)
    if (model == Model::Plus4) {
        auto* acia = new Acia6551(0xFD00);
        acia->setClockHz((uint32_t)Ted::clockHz(ntsc ? Ted::Standard::NTSC : Ted::Standard::PAL));
        acia->setIrqLine(irq->createLine());
        io->registerHandler(acia);
        bus->setAcia(acia);
        desc->deleters.push_back([acia]() { delete acia; });
    }
    ted->setIrqLine(irq->createLine());
    ted->setFetch([bus](uint16_t a, bool fromRom) { return bus->tedFetch(a, fromRom); });
    ted->setKeyboardRead([bus, kbd](uint8_t ff08) { return kbd->read(bus->keyboardLatch(), ff08); });
    ted->setRomSelect([bus](bool on) { bus->setRomOn(on); });

    desc->onKey = [kbd](const std::string& n, bool down) { return kbd->key(n, down); };
    // The KERNAL fetches file names and SAVE data from RAM under the ROMs
    // (BASIC 3.5 keeps strings at the top of RAM)
    desc->readRam = [bus](uint16_t a) { return bus->ramByte(a); };
    desc->joystickPorts = 2;
    desc->onJoystick = [kbd](int port, uint8_t bits) { kbd->setJoystick(port, bits); };

    // READY (TED KERNAL: PNT $C8, PNTR $CA, NDX $EF; no blink switch, so the
    // TED's hardware cursor, as VICE's plus4mem.c): -t waits for it (#455)
    {
        CbmReadyPrompt ready;
        ready.linePtr = 0xC8;
        ready.column = 0xCA;
        ready.keys = 0xEF;
        ready.lineLength = 40;
        ready.tedCursor = true;
        ready.txtTab = 0x2B;                 // BASIC 3.5: TXTTAB, VARTAB
        ready.varTab = 0x2D;
        desc->readyVector = 0x0302;          // BASIC 3.5's IMAIN (#531)
        desc->atReadyPrompt = [ready, bus]() { return ready.atReady(bus); };
        desc->injectPrg = [ready, bus](const std::vector<uint8_t>& prg, bool* basic, std::string& e) {
            return ready.inject(bus, prg, basic, e);
        };
    }

    desc->onReset = [bus, io, cpu](MachineDescriptor&) {
        bus->resetBanks();
        io->resetAll();
        cpu->reset();
    };

    // The RAM fitted: 16 KB (C16, C116), 32 KB (the C232 prototype; an
    // upgraded C16) or 64 KB (Plus/4, a C16 with a 64K board), repeating
    // through the map as VICE's RamSize. Changing it powers the machine on.
    {
        MachineDescriptor::ExpansionSlot s;
        s.name = "ram";
        s.description = "The RAM fitted: 16K, 32K or 64K (it repeats through the 64K map); a change powers the machine on";
        s.devices = {{"ram", "RAM: 16K (C16/C116), 32K, 64K (Plus/4)", {"16K", "32K", "64K"},
                      model == Model::Plus4 ? "64K" : "16K"}};
        s.canEmpty = false;
        MachineDescriptor* self = desc;
        s.install = [bus, self](const std::string& device, const std::string& option, std::string& err) {
            if (device != "ram") { err = "the slot's device is ram (16K, 32K, 64K)"; return false; }
            const uint64_t bytes = MachineDescriptor::parseMemorySize(option.empty() ? "64K" : option);
            if (bytes != 16384 && bytes != 32768 && bytes != 65536) { err = "16K, 32K or 64K"; return false; }
            bus->setRamKb((int)(bytes / 1024));
            bus->powerOn();
            if (self->onReset) self->onReset(*self);
            return true;
        };
        s.info = [bus]() { return "ram (" + std::to_string(bus->ramKb()) + "K)"; };
        desc->expansionSlots.push_back(std::move(s));
    }
    // The internal C2 sockets (VICE's c2lo/c2hi ROMs): bank 3 where a
    // cartridge has no C2 ROM of its own
    {
        MachineDescriptor::ExpansionSlot s;
        s.name = "c2";
        s.description = "The internal C2 ROM sockets (bank 3): a 16 KB image is C2 low, 32 KB low and high";
        s.devices = {{"rom", "A ROM image: 16 KB (C2 low, $8000) or 32 KB (low and high); option: its path", {}, ""}};
        s.install = [bus](const std::string& device, const std::string& option, std::string& err) {
            if (device.empty()) { bus->setInternalC2({}, {}, ""); return true; }
            if (device != "rom") { err = "the slot's device is rom (option: the image)"; return false; }
            std::ifstream f(option, std::ios::binary);
            if (!f) { err = "can't read " + option; return false; }
            std::vector<uint8_t> img((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (img.size() == 0x4002 || img.size() == 0x8002) img.erase(img.begin(), img.begin() + 2);   // a load address
            if (img.size() != 0x4000 && img.size() != 0x8000) { err = "a C2 image is 16 or 32 KB"; return false; }
            Rom lo(img.begin(), img.begin() + 0x4000), hi;
            if (img.size() == 0x8000) hi.assign(img.begin() + 0x4000, img.end());
            const size_t slash = option.find_last_of('/');
            bus->setInternalC2(std::move(lo), std::move(hi), slash == std::string::npos ? option : option.substr(slash + 1));
            return true;
        };
        s.info = [bus]() { return bus->internalC2Label().empty() ? std::string() : "rom (" + bus->internalC2Label() + ")"; };
        desc->expansionSlots.push_back(std::move(s));
    }

    // The CPU runs at the TED's single clock (half speed) while it says so
    // and loses the cycles TED takes for DMA; time is counted in TED cycles.
    desc->schedulerStep = [io, cpu, ted](MachineDescriptor&) -> int {
        int ticks = 0;
        while (ted->cpuBlocked()) {
            io->tickAll(1);
            ted->consumeBlockedCycle();
            ++ticks;
        }
        int c = cpu->step();
        int t = ted->cpuSingleClock() ? 2 * c : c;
        io->tickAll((uint64_t)t);
        return ticks + t;
    };
    desc->clockHz = Ted::clockHz(ntsc ? Ted::Standard::NTSC : Ted::Standard::PAL);

    // LOAD and SAVE from the host folder (KERNAL zero page from the ROM:
    // SETNAM $F40C stores $AB/$AF/$B0, SETLFS $F413 $AC/$AE/$AD, READST $90)
    installIntercepts(*desc, nlohmann::json::parse(R"({"intercepts":[
        {"type": "cbm.kernal.fileio", "name": "kernal-fileio", "load": "$FFD5", "save": "$FFD8", "path": ".",
         "zeroPage": {"status": "$90", "fnlen": "$AB", "sa": "$AD", "fa": "$AE", "fnadr": "$AF"}}]})"));
    return desc;
}

} // namespace plus4
