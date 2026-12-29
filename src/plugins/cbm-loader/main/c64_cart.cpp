// The C64's cartridges, after the 1541 Ultimate firmware: the cartridge logic
// of fpga/cart_slot/vhdl_source/all_carts_v5.vhd (and slot_slave.vhd's Epyx
// timer) and the CRT loader of software/io/c64/c64_crt.cc (GPL-3.0,
// Gideon Zweijtzer).

#include "c64_cart.h"
#include "libdevices/main/io_registry.h"
#include <algorithm>

namespace c64cart {

namespace {

// The firmware's c_recognized_c64_carts, less those it doesn't implement and
// those this doesn't yet (the freezers, GMod2, Magic Desk Plus, Business
// Basic, EXOS)
struct Known { uint16_t type; const char* name; };
const Known kKnown[] = {
    { 0, "Normal cartridge" },   { 4, "Simons Basic" },      { 5, "Ocean type 1" },
    { 8, "Super Games" },        { 10, "Epyx Fastload" },    { 11, "Westermann" },
    { 15, "C64 Game System" },   { 18, "Zaxxon" },           { 19, "Magic Desk, Domark, HES Australia" },
    { 21, "COMAL 80" },          { 32, "EasyFlash" },        { 53, "Pagefox" },
    { 64, "Blackbox V8" },       { 65, "Blackbox V3" },      { 66, "Blackbox V4" },
    { 71, "Blackbox V9" },       { 86, "Protovision Megabyter" }, { 88, "Protovision TwoMegabyter" },
};

// The cartridge memory the firmware fills (C64::get_cartridge_rom_addr's
// area); a CHIP past it is "ROM image too large"
constexpr uint32_t kMaxCart = 4u << 20;

}  // namespace

Cartridge* Cartridge::fromCrt(const Header& hdr, const std::vector<Chip>& chips, std::string& err) {
    const char* typeName = nullptr;
    for (const auto& k : kKnown)
        if (k.type == hdr.type) typeName = k.name;
    if (!typeName) {
        err = "cartridge type " + std::to_string(hdr.type) + " is not supported";
        return nullptr;
    }

    // read_chip_packet: bank * 16 KB, + 8 KB for $A000/$E000; short ROMs
    // mirrored up to 8 KB; RAM chips and the EEPROM ($DE00) not in the ROM
    std::vector<uint8_t> rom;
    uint32_t highest = 0, total = 0;
    bool a000 = false;
    for (const auto& c : chips) {
        if (c.load == 0xDE00) continue;                  // GMod2's EEPROM
        if (c.load == 0xA000) a000 = true;
        if (c.data.empty() || (c.type != 0 && c.type != 2)) continue;
        const uint32_t off = (uint32_t)c.bank * 0x4000 + (c.load & 0x2000);
        if (off >= kMaxCart) { err = "ROM image too large"; return nullptr; }
        uint32_t len = (uint32_t)c.data.size(), span = len;
        if (span < 0x2000) {
            uint32_t p = 256;
            while (p < span) p <<= 1;
            span = std::min<uint32_t>(p, 0x2000);
        }
        const uint32_t room = std::max(span, 0x2000u);
        if (rom.size() < off + room) rom.resize(off + room, 0xFF);
        std::copy(c.data.begin(), c.data.end(), rom.begin() + off);
        for (uint32_t m = span; m < 0x2000; m += span)       // mirror to 8 KB
            std::copy(rom.begin() + off, rom.begin() + off + span, rom.begin() + off + m);
        highest = std::max<uint32_t>(highest, c.bank);
        total += len;
    }
    if (rom.empty()) { err = "no ROM in the image"; return nullptr; }
    // auto_mirror: a power of two of 16 KB banks (the cartridge's address
    // lines wrap past it)
    uint32_t banks = 1;
    while (banks <= highest) banks <<= 1;
    rom.resize((size_t)banks * 0x4000, 0xFF);

    // configure_cart
    Logic logic = Logic::Normal;
    int variant = 0;
    switch (hdr.type) {
    case 0:
        if (hdr.exrom == 1 && hdr.game == 0)      variant = 5;   // Ultimax (+ serve VIC)
        else if (hdr.exrom == 0 && hdr.game == 0) variant = 0;   // 16 KB
        else if (hdr.exrom == 0 && hdr.game == 1) variant = 2;   // 8 KB
        else { err = "a normal cartridge with EXROM and GAME high"; return nullptr; }
        break;
    case 4:  logic = Logic::SimonsBasic; break;
    case 5:
        if (a000) { logic = Logic::Ocean16K; variant = 3; }      // 16 banks of 16 KB
        else logic = Logic::Ocean8K;
        break;
    case 8:  logic = Logic::SuperGames; break;
    case 10: logic = Logic::Epyx; break;
    case 11: logic = Logic::Westermann; variant = 2; break;
    case 15: logic = Logic::System3; break;
    case 18:
        // The first chip (4 KB, mirrored to 8 KB) in both banks
        logic = Logic::Zaxxon;
        if (rom.size() < 0x8000) rom.resize(0x8000, 0xFF);
        std::copy(rom.begin(), rom.begin() + 0x2000, rom.begin() + 0x4000);
        break;
    case 19: logic = Logic::Ocean8K; variant = 1; break;      // Domark: bit 7 off
    case 21:
        logic = Logic::Ocean16K;
        variant = hdr.subtype == 1 ? 2 : total > 65536 ? 1 : 0;
        break;
    case 32: logic = Logic::EasyFlash; break;
    case 53: logic = Logic::Pagefox; break;
    case 64: logic = Logic::BlackboxV8; break;
    case 65: logic = Logic::BlackboxV3; break;
    case 66: logic = Logic::Westermann; variant = 1; break;   // Blackbox V4
    case 71: logic = Logic::BlackboxV9; break;
    case 86: logic = Logic::Megabyter; break;
    case 88: logic = Logic::Megabyter; variant = 1; break;
    }
    return new Cartridge(logic, variant, typeName, std::move(rom));
}

Cartridge::Cartridge(Logic logic, int variant, std::string typeName, std::vector<uint8_t> rom)
    : m_logic(logic), m_variant(variant), m_typeName(std::move(typeName)), m_rom(std::move(rom)) {
    if (logic == Logic::EasyFlash) m_ram.assign(0x100, 0x00);
    if (logic == Logic::Pagefox) m_ram.assign(0x8000, 0x00);
    switch (logic) {
    case Logic::Ocean8K: case Logic::System3: m_romMode = 0; break;   // 8 KB banks
    case Logic::Megabyter: m_romMode = variant ? 1 : 0; break;
    default: m_romMode = 1; break;                                    // 16 KB banks
    }
    reset();
}

bool Cartridge::plug(IORegistry* reg) {
    if (!reg) return false;
    std::vector<IOHandler*> handlers;
    reg->enumerate(handlers);
    for (auto* h : handlers)
        if (h != this && h->setCartridge(this)) m_ports.push_back(h);
    if (m_ports.empty()) return false;
    m_reg = reg;
    reg->registerHandler(this);
    reg->setClaimRanges(this, {{0xDE00, 0xDFFF}});
    if (m_logic != Logic::Epyx) reg->setUnticked(this);       // only Epyx counts time
    return true;
}

void Cartridge::unplug() {
    for (auto* p : m_ports) p->setCartridge(nullptr);
    m_ports.clear();
    if (m_reg) m_reg->unregisterHandler(this);
    m_reg = nullptr;
}

void Cartridge::reset() {
    // The VHDL's reset branch
    m_mode = 0;
    m_oceanOff = false;
    m_bankBits = 0;
    m_ramBank = 0;
    m_efWrite = false;
    m_cartEn = true;
    if (m_logic == Logic::BlackboxV9) m_bankBits = 0x4000;    // starts in the last bank
    if (m_logic == Logic::Epyx) {
        m_epyxLeft = 512;
        m_epyxOut = false;
    }
    updateLines();
}

uint32_t Cartridge::romAddr(uint16_t addr) const {
    uint32_t a = (m_bankBits & ~0x1FFFu) | (addr & 0x1FFFu);
    if (m_romMode & 1) a = (a & ~0x2000u) | (addr & 0x2000u);
    if (m_romMode & 2) a = (a & ~0x4000u) | (addr & 0x4000u);
    return a;
}

int Cartridge::ramAt(uint16_t addr) const {
    if (m_logic == Logic::Pagefox && (m_mode & 3) == 2 && addr >= 0x8000 && addr < 0xC000)
        return (int)(((uint32_t)m_ramBank << 14) | (addr & 0x3FFFu));
    return -1;
}

void Cartridge::updateLines() {
    // game_n / exrom_n as the VHDL drives them (true = high)
    bool gameN = true, exromN = true;
    const bool m0 = m_mode & 1, m1 = m_mode & 2, m2 = m_mode & 4;
    switch (m_logic) {
    case Logic::Normal:      gameN = m_variant & 2; exromN = m_variant & 1; break;
    case Logic::Epyx:        exromN = m_epyxOut; break;
    case Logic::Westermann:  gameN = m0; exromN = (m_variant & 2) ? false : m0; break;
    case Logic::SimonsBasic: gameN = !m0; exromN = false; break;
    case Logic::BlackboxV3:  exromN = m0; break;
    case Logic::Ocean8K:     exromN = m0; m_cartEn = !m0; break;
    case Logic::Ocean16K:    gameN = exromN = m_oceanOff; break;
    case Logic::System3:     exromN = m0; break;
    case Logic::SuperGames:  gameN = exromN = m0; break;
    case Logic::BlackboxV8:  gameN = m1; exromN = m0; break;
    case Logic::BlackboxV9:  gameN = m1; exromN = !m0; break;
    case Logic::Zaxxon:      gameN = exromN = false; break;
    case Logic::Megabyter:   gameN = m_variant ? m0 : !m0; exromN = m1; break;
    case Logic::Pagefox:     gameN = exromN = m2; break;
    case Logic::EasyFlash:   gameN = !(m0 || !m2); exromN = !m1; break;
    }
    // slot_server_v4.vhd: the lines only while the cartridge is active
    const bool ex = m_cartEn && !exromN, ga = m_cartEn && !gameN;
    if (ex == m_exrom && ga == m_game) return;
    m_exrom = ex;
    m_game = ga;
    for (auto* p : m_ports) p->setCartridge(this);
}

// Epyx is ticked all along (never parked): its EXROM line changes the PLA's
// map with no access of the cartridge's own to catch it up first
void Cartridge::epyxTouch() {
    m_epyxLeft = 512;
    if (m_epyxOut) {
        m_epyxOut = false;
        updateLines();
    }
}

void Cartridge::tick(uint64_t cycles) {
    if (m_logic != Logic::Epyx || m_epyxOut) return;
    if (cycles >= m_epyxLeft) {
        m_epyxLeft = 0;
        m_epyxOut = true;                    // discharged: EXROM goes high
        updateLines();
        return;
    }
    m_epyxLeft -= (uint32_t)cycles;
}

uint8_t Cartridge::romlRead(uint16_t addr, bool peek) {
    const int r = ramAt(addr);
    const uint8_t v = r >= 0 ? m_ram[r] : romAt(addr);
    if (!peek) {
        if (m_logic == Logic::Epyx) epyxTouch();
        // A read of $8000-$8FFF selects ROMH bank 0, of $9000-$9FFF bank 1
        if (m_logic == Logic::Zaxxon) m_bankBits = (addr & 0x1000) ? 0x4000 : 0;
    }
    return v;
}

uint8_t Cartridge::romhRead(uint16_t addr, bool) {
    const int r = ramAt(addr);
    return r >= 0 ? m_ram[r] : romAt(addr);
}

void Cartridge::romWrite(uint16_t addr, uint8_t val) {
    const int r = ramAt(addr);
    if (r >= 0) { m_ram[r] = val; return; }
    // EasyFlash on the Ultimate: with $DE09 = $65 and Ultimax mode (mode 5)
    // the ROM is written directly (its EAPI replacement)
    if (m_logic == Logic::EasyFlash && m_efWrite && m_mode == 5 &&
        ((addr >= 0x8000 && addr < 0xA000) || addr >= 0xE000))
        m_rom[romAddr(addr) & (m_rom.size() - 1)] = val;
}

bool Cartridge::io(uint32_t addr, const uint8_t* wr, uint8_t* rd, bool peek) {
    addr &= 0xFFFF;
    if (addr < 0xDE00 || addr > 0xDFFF) return false;
    const bool io1 = addr < 0xDF00;
    const uint8_t a = addr & 0xFF;
    const uint8_t d = wr ? *wr : 0;

    // What the cartridge drives on a read
    bool served = false;
    uint8_t out = 0xFF;
    if (rd) {
        if (m_logic == Logic::Epyx && !io1) { served = true; out = romAt((uint16_t)addr); }
        if (m_logic == Logic::BlackboxV9 && io1) { served = true; out = romAt((uint16_t)addr); }
        if (m_logic == Logic::EasyFlash && !io1) { served = true; out = m_ram[a]; }
        if (served) *rd = out;
    }
    if (peek) return served;

    // The registers
    switch (m_logic) {
    case Logic::Normal:
        if (wr && addr == 0xDFFF && m_cartEn && (d & 0xC0) == 0x40) m_cartEn = false;   // off for good
        break;
    case Logic::Epyx:
        if (io1) epyxTouch();
        break;
    case Logic::Westermann:
        if (rd && !io1) m_mode |= 1;
        else if (rd && io1 && (m_variant & 1)) m_mode &= ~1;
        break;
    case Logic::SimonsBasic:
        if (wr && io1) m_mode |= 1;
        else if (rd && io1) m_mode &= ~1;
        break;
    case Logic::BlackboxV3:
        if (wr && io1) m_mode |= 1;
        else if (wr) m_mode &= ~1;
        break;
    case Logic::Ocean8K:
        if (wr && io1) {
            m_bankBits = (uint32_t)(d & 0x3F) << 14;
            if (m_variant & 1) m_mode = (uint8_t)((m_mode & ~1) | (d >> 7));   // Domark
        }
        break;
    case Logic::Ocean16K:
        if (wr && io1) {
            m_bankBits = (uint32_t)d << 14;
            m_oceanOff = (d & 0x40) && !(m_variant & 2);
        }
        break;
    case Logic::System3:
        if (io1) { m_bankBits = (uint32_t)(a & 0x3F) << 14; m_mode &= ~1; }
        break;
    case Logic::Megabyter:
        if (wr && io1) {
            if (!(a & 2)) m_bankBits = (uint32_t)d << 14;
            else m_mode = (uint8_t)((m_mode & ~3) | (d & 3));
        }
        break;
    case Logic::SuperGames:
        if (wr && !io1 && !(m_mode & 2)) {
            m_bankBits = (uint32_t)(d & 3) << 14;
            m_mode = (uint8_t)((m_mode & ~3) | ((d >> 2) & 3));
        }
        if ((m_mode & 3) == 3) m_cartEn = false;
        break;
    case Logic::BlackboxV8:
        if (wr && !io1) {
            m_bankBits = (uint32_t)((d >> 2) & 3) << 14;
            m_mode = (uint8_t)((m_mode & ~3) | (d & 3));
        }
        break;
    case Logic::BlackboxV9:
        if (io1) {
            const bool hi = (a & 0x80) != 0;
            m_bankBits = (wr ? !hi : hi) ? 0x4000 : 0;
            m_mode = (uint8_t)((m_mode & ~3) | ((a & 1) << 1) | ((a & 0x40) ? 0 : 1));
        }
        break;
    case Logic::Zaxxon:
        break;
    case Logic::Pagefox:
        if (wr && io1 && a >= 0x80) {
            m_mode = (uint8_t)((d >> 2) & 7);
            m_bankBits = (uint32_t)((d >> 1) & 3) << 14;
            m_ramBank = (d >> 1) & 1;
        }
        break;
    case Logic::EasyFlash:
        if (wr && io1 && m_cartEn) {
            m_efWrite = false;
            switch (a & 0x0F) {
            case 0x0: m_bankBits = (uint32_t)d << 14; break;
            case 0x2: m_mode = d & 7; break;
            case 0x9: m_efWrite = d == 0x65; break;
            default: break;
            }
        }
        if (wr && !io1) { m_ram[a] = d; served = true; }
        break;
    }
    updateLines();
    return served;
}

}  // namespace c64cart
