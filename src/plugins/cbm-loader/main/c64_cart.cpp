// The C64's cartridges, after the 1541 Ultimate firmware: the cartridge logic
// of fpga/cart_slot/vhdl_source/all_carts_v5.vhd (and slot_slave.vhd's Epyx
// timer) and the CRT loader of software/io/c64/c64_crt.cc (GPL-3.0,
// Gideon Zweijtzer).

#include "c64_cart.h"
#include "eapi_ultimate.h"
#include "libcore/main/icore.h"
#include "libdevices/main/io_registry.h"
#include "libdevices/main/isignal_line.h"
#include <algorithm>

namespace c64cart {

namespace {

// The firmware's c_recognized_c64_carts, less those it doesn't implement
struct Known { uint16_t type; const char* name; };
const Known kKnown[] = {
    { 0, "Normal cartridge" },   { 1, "Action Replay" },     { 2, "KCS Power Cartridge" },
    { 3, "Final Cartridge III" }, { 4, "Simons Basic" },     { 5, "Ocean type 1" },
    { 9, "Atomic Power" },       { 13, "Final Cartridge I" }, { 20, "Super Snapshot 5" },
    { 36, "Retro Replay" },
    { 8, "Super Games" },        { 10, "Epyx Fastload" },    { 11, "Westermann" },
    { 15, "C64 Game System" },   { 18, "Zaxxon" },           { 19, "Magic Desk, Domark, HES Australia" },
    { 21, "COMAL 80" },          { 32, "EasyFlash" },        { 53, "Pagefox" },
    { 64, "Blackbox V8" },       { 65, "Blackbox V3" },      { 66, "Blackbox V4" },
    { 44, "EXOS" },              { 54, "Kingsoft Business Basic" }, { 60, "GMod2" },
    { 87, "Magic Desk Plus" },
    { 71, "Blackbox V9" },       { 86, "Protovision Megabyter" }, { 88, "Protovision TwoMegabyter" },
};

// The cartridge memory the firmware fills (C64::get_cartridge_rom_addr's
// area); a CHIP past it is "ROM image too large"
constexpr uint32_t kMaxCart = 4u << 20;
// An EasyFlash's flash: 64 banks of 16 KB (regenerate_easyflash_chunks)
constexpr uint32_t kEasyFlashSize = 1u << 20;

}  // namespace

namespace {
// configure_cart's prohibit/require: what of the Ultimate's I/O each type
// leaves no room for, and what it needs
void ioRules(const Header& hdr, uint16_t& prohibit, uint16_t& require) {
    using namespace c64cart_io;
    prohibit = require = 0;
    switch (hdr.type) {
    case 1: case 2: case 9: case 10: case 11: case 13: case 65: case 66: case 87:
        prohibit = PROHIBIT_IO; break;          // AR, KCS, Atomic Power, Epyx, Westermann, FC I, Blackbox V3/V4, MDP
    case 4: case 5: case 15: case 19: case 20: case 21: case 36: case 54: case 60: case 71: case 86: case 88:
        prohibit = PROHIBIT_DEXX; break;        // Simons, Ocean, System 3, Magic Desk, SS5, COMAL, RR, BBasic, GMod2, ...
    case 8: case 64:
        prohibit = PROHIBIT_DFXX; break;        // Super Games, Blackbox V8
    case 3:
        prohibit = hdr.subtype == 1 ? PROHIBIT_ALL_BUT_REU : PROHIBIT_IO; break;   // FC III
    case 32:                                    // EasyFlash: its RAM is $DF00
        prohibit = hdr.subtype == 1 ? PROHIBIT_ALL_BUT_REU : PROHIBIT_IO;
        require = UCI_DE1C;
        break;
    default: break;                             // Normal, Zaxxon, Pagefox, EXOS
    }
}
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
    const Chip* eeprom = nullptr;
    for (const auto& c : chips) {
        if (c.load == 0xDE00) {                          // GMod2's EEPROM
            if (c.data.size() > 0x800) { err = "EEPROM too large"; return nullptr; }
            if (eeprom) { err = "EEPROM already defined"; return nullptr; }
            eeprom = &c;
            continue;
        }
        // A Magic Desk Plus keeps its store in files beside the image
        if (hdr.type == 87 && c.load == 0xDF00) {
            err = "Magic Desk Plus store in the CRT; it belongs in .sram and .eeprom files beside it";
            return nullptr;
        }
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

    // EasyFlash: the Ultimate's EAPI over the image's own (patch_easyflash_eapi),
    // then auto_mirror copies the banks through the 1 MB of flash, so that
    // each bank keeps what is written to it
    std::vector<uint8_t> origEapi;
    if (hdr.type == 32) {
        static const uint8_t sig[4] = { 0x65, 0x61, 0x70, 0x69 };     // "eapi"
        if (rom.size() >= 0x3800 + sizeof kUltimateEapi && std::equal(sig, sig + 4, rom.begin() + 0x3800)) {
            origEapi.assign(rom.begin() + 0x3800, rom.begin() + 0x3800 + sizeof kUltimateEapi);
            std::copy(kUltimateEapi, kUltimateEapi + sizeof kUltimateEapi, rom.begin() + 0x3800);
        }
        const size_t have = rom.size();
        if (have < kEasyFlashSize) rom.resize(kEasyFlashSize);
        for (size_t at = have; at < kEasyFlashSize; at += have)
            std::copy(rom.begin(), rom.begin() + have, rom.begin() + at);
    }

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
    case 1:  logic = Logic::ActionReplay; break;
    case 2:  logic = Logic::Kcs; break;
    case 3:  logic = Logic::FinalCartridge3; variant = total > 65536; break;   // FC3+: 256 KB
    case 8:  logic = Logic::SuperGames; break;
    case 9:  logic = Logic::ActionReplay; variant = 2; break;             // Nordic Power
    case 13: logic = Logic::FinalCartridge; break;
    case 20: logic = Logic::SuperSnapshot5; variant = total > 65536; break;   // 128 KB
    case 36:                                                  // Retro Replay
        // Subtype 1 is the Nordic Replay: a Retro Replay with the Nordic
        // Power's mode $22 (the Ultimate reads no subtype here)
        logic = Logic::ActionReplay;
        variant = hdr.subtype == 1 ? 3 : 1;
        break;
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
    case 60: logic = Logic::Ocean8K; variant = 2; break;      // GMod2: bit 6 off, EEPROM
    case 87:
        // The revision says which of SRAM and EEPROM (8 or 32 KB) it has
        if (hdr.subtype > 4) {
            err = "Magic Desk Plus revision " + std::to_string(hdr.subtype) + "; it must be 0 to 4";
            return nullptr;
        }
        logic = Logic::MagicDeskPlus;
        variant = hdr.subtype == 0 || hdr.subtype == 2;       // 32 KB EEPROM: 128 pages
        break;
    case 54: {
        // Three 8 KB chips (banks 0-2 at $8000) for $8000, $A000 (16 KB
        // mode) and $E000 (Ultimax), as VICE's kingsoft.c reads them. The
        // VHDL addresses 32 KB (A14-A13 from the bus); the firmware's loader
        // leaves the chips at bank x 16 KB, where it never looks ("the CRT
        // files are usually wrong"), so they go where the VHDL reads them.
        logic = Logic::BusinessBasic;
        std::vector<uint8_t> r(0x8000, 0xFF);
        const uint32_t to[3] = { 0x0000, 0x2000, 0x6000 };
        for (uint32_t b = 0; b < 3; b++)
            if (b * 0x4000 + 0x2000 <= rom.size())
                std::copy(rom.begin() + b * 0x4000, rom.begin() + b * 0x4000 + 0x2000, r.begin() + to[b]);
        rom = std::move(r);
        break;
    }
    case 44: {
        // The firmware copies the image to the KERNAL's place (CART_KERNAL);
        // VICE takes the first chip, whatever its load address
        logic = Logic::Exos;
        std::vector<uint8_t> r(0x2000, 0xFF);
        for (const auto& c : chips)
            if (c.load != 0xDE00 && !c.data.empty() && (c.type == 0 || c.type == 2)) {
                for (uint32_t i = 0; i < 0x2000; i++) r[i] = c.data[i % c.data.size()];
                break;
            }
        rom = std::move(r);
        break;
    }
    }
    auto* cart = new Cartridge(logic, variant, typeName, std::move(rom));
    cart->m_subtype = hdr.subtype;
    ioRules(hdr, cart->m_prohibit, cart->m_require);
    cart->m_origEapi = std::move(origEapi);
    if (eeprom) std::copy(eeprom->data.begin(), eeprom->data.end(), cart->m_eeprom.mem.begin());
    return cart;
}

Cartridge::Cartridge(Logic logic, int variant, std::string typeName, std::vector<uint8_t> rom)
    : m_logic(logic), m_variant(variant), m_typeName(std::move(typeName)), m_rom(std::move(rom)) {
    if (logic == Logic::EasyFlash) m_ram.assign(0x100, 0x00);
    if (logic == Logic::Pagefox) m_ram.assign(0x8000, 0x00);
    if (logic == Logic::ActionReplay) m_ram.assign(0x8000, 0x00);     // 4 x 8 KB
    if (logic == Logic::SuperSnapshot5 || logic == Logic::Kcs) m_ram.assign(0x2000, 0x00);
    if (logic == Logic::MagicDeskPlus) m_store.assign(kMdpSramOffset + kMdpSramSize, 0xFF);
    switch (logic) {
    case Logic::Ocean8K: case Logic::System3: case Logic::ActionReplay: case Logic::MagicDeskPlus:
        m_romMode = 0; break;                                         // 8 KB banks
    case Logic::BusinessBasic: m_romMode = 3; break;                  // 32 KB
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
    reg->setWriteBroadcast(0xDE00, 0xDFFF);       // the REU or command interface sees its writes too
    if (m_logic != Logic::Epyx) reg->setUnticked(this);       // only Epyx counts time
    return true;
}

void Cartridge::unplug() {
    if (m_cpu) m_cpu->setVectorPullHook(nullptr);
    m_cpu = nullptr;
    if (m_irqLine && m_irqOut) m_irqLine->set(false);
    if (m_nmiLine && m_nmiOut) m_nmiLine->set(false);
    m_irqLine = m_nmiLine = nullptr;
    m_irqOut = m_nmiOut = false;
    for (auto* p : m_ports) p->setCartridge(nullptr);
    m_ports.clear();
    if (m_reg) {
        m_reg->setWriteBroadcast(1, 0);
        m_reg->unregisterHandler(this);
    }
    m_reg = nullptr;
}

bool Cartridge::hasFreezer() const {
    switch (m_logic) {
    case Logic::FinalCartridge: case Logic::FinalCartridge3: case Logic::SuperSnapshot5:
    case Logic::ActionReplay: case Logic::Kcs:
        return true;
    default:
        return false;
    }
}

bool Cartridge::connectFreezer(ICore* cpu, ISignalLine* irq, ISignalLine* nmi) {
    if (!hasFreezer() || !cpu || !nmi) return false;
    if (!cpu->setVectorPullHook([this]() { vectorPull(); })) return false;
    m_cpu = cpu;
    m_irqLine = irq;
    m_nmiLine = nmi;
    updateInterrupts();
    return true;
}

bool Cartridge::pressFreeze() {
    if (!m_cpu) return false;
    if (m_freeze == Freeze::Idle) {
        m_freeze = Freeze::Triggered;            // freeze_trig: NMI (and IRQ)
        updateInterrupts();
    }
    return true;
}

void Cartridge::vectorPull() {
    if (m_freeze != Freeze::Triggered) return;
    m_freeze = Freeze::Active;
    // The rising edge of freeze_act
    m_bankBits = 0;
    m_ramBank = 0;
    m_mode = m_logic == Logic::Kcs ? 2 : 0;      // KCS: "010" while frozen
    m_oceanOff = false;
    m_cartEn = true;
    m_holdNmi = true;
    updateLines();
    updateInterrupts();
}

void Cartridge::unfreeze() {
    if (m_freeze == Freeze::Active) m_freeze = Freeze::Idle;
}

void Cartridge::updateInterrupts() {
    const bool trig = m_freeze != Freeze::Idle;  // freeze_trig or freeze_act
    bool nmi = false, irq = false;
    switch (m_logic) {
    case Logic::FinalCartridge3: nmi = trig || m_holdNmi; break;
    case Logic::ActionReplay: case Logic::SuperSnapshot5: nmi = irq = trig; break;
    case Logic::Kcs: case Logic::FinalCartridge: nmi = trig; break;
    default: break;
    }
    if (m_nmiLine && nmi != m_nmiOut) { m_nmiOut = nmi; m_nmiLine->set(nmi); }
    if (m_irqLine && irq != m_irqOut) { m_irqOut = irq; m_irqLine->set(irq); }
}

void Cartridge::reset() {
    // The VHDL's reset branch (and freezer.vhd's)
    m_freeze = Freeze::Idle;
    m_holdNmi = false;
    m_allowBank = false;
    m_doIo2 = true;
    m_mode = 0;
    m_oceanOff = false;
    m_bankBits = 0;
    m_ramBank = 0;
    m_efWrite = false;
    m_cartEn = true;
    m_mdpPage = 0;
    m_mdpHalf = m_mdpSram = false;                            // the EEPROM at power-up
    m_eeprom.reset();
    m_eeprom.pins(false, false, false);
    if (m_logic == Logic::BlackboxV9) m_bankBits = 0x4000;    // starts in the last bank
    if (m_logic == Logic::Epyx) {
        m_epyxLeft = 512;
        m_epyxOut = false;
    }
    updateLines();
    updateInterrupts();
}

uint32_t Cartridge::romAddr(uint16_t addr) const {
    uint32_t a = (m_bankBits & ~0x1FFFu) | (addr & 0x1FFFu);
    if (m_romMode & 1) a = (a & ~0x2000u) | (addr & 0x2000u);
    if (m_romMode & 2) a = (a & ~0x4000u) | (addr & 0x4000u);
    return a;
}

int Cartridge::ramAt(uint16_t addr) const {
    const bool roml = addr >= 0x8000 && addr < 0xA000;
    switch (m_logic) {
    case Logic::Pagefox:
        if ((m_mode & 3) == 2 && addr >= 0x8000 && addr < 0xC000)
            return (int)(((uint32_t)m_ramBank << 14) | (addr & 0x3FFFu));
        break;
    case Logic::ActionReplay:
        if (!(m_mode & 4)) break;
        // Atomic Power's mode "110": ROM at $8000, the RAM at $A000
        if ((m_variant & 2) && (m_mode & 3) == 2)
            return addr >= 0xA000 && addr < 0xC000 ? (int)actionRam(addr) : -1;
        if (roml) return (int)actionRam(addr);
        break;
    case Logic::SuperSnapshot5:
        if ((m_mode & 3) == 0 && roml) return addr & 0x1FFF;
        break;
    default:
        break;
    }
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
    case Logic::MagicDeskPlus: exromN = m0; break;           // bit 7 takes only the ROM away
    case Logic::BusinessBasic: gameN = exromN = !m0; break;  // else Ultimax per access (ultimaxAt)
    case Logic::Exos:        break;                          // the KERNAL only (kernalRead)
    case Logic::FinalCartridge3:
        if (frozen()) { gameN = false; exromN = true; }     // Ultimax
        else { gameN = m0; exromN = m1; }
        break;
    case Logic::ActionReplay:
        if (frozen()) { gameN = false; exromN = true; }
        // Atomic Power's "110": 16 KB for reads, Ultimax for writes to
        // $A000-$BFFF (romWrite)
        else if ((m_variant & 2) && m_mode == 6) { gameN = false; exromN = false; }
        else { gameN = !m0; exromN = m1; }
        break;
    case Logic::SuperSnapshot5: gameN = m0; exromN = !m1; break;
    case Logic::Kcs:            gameN = m0; exromN = m1; break;
    case Logic::FinalCartridge:
        if (frozen()) { gameN = false; exromN = true; }
        else gameN = exromN = m0;
        break;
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

bool Cartridge::dynamicUltimax() const {
    return m_logic == Logic::BusinessBasic && !(m_mode & 1);
}

bool Cartridge::ultimaxAt(uint16_t addr) const {
    // Business Basic switched off by an IO1 write: Ultimax for $8000-$BFFF
    // and $E000-$FFFF, the C64's own map elsewhere
    return dynamicUltimax() && addr >= 0x8000 && (addr < 0xC000 || addr >= 0xE000);
}

bool Cartridge::kernalRead(uint16_t addr, uint8_t& val) {
    if (m_logic != Logic::Exos) return false;
    val = m_rom[addr & 0x1FFF];
    return true;
}

uint32_t Cartridge::mdpAddr(uint8_t a) const {
    // mdp_page_m: the EEPROM's pages masked to its size (32 KB: 128, 8 KB: 32)
    const uint32_t page = m_mdpSram ? m_mdpPage : m_mdpPage & ((m_variant & 1) ? 0x7F : 0x1F);
    return (m_mdpSram ? kMdpSramOffset : 0) | ((m_mdpSram && m_mdpHalf) ? 0x10000u : 0) | (page << 8) | a;
}

void Cartridge::ramRead(uint16_t addr, uint8_t& val) {
    // A real Action Replay drives its RAM at $8000-$9FFF whenever the RAM is
    // selected, also in mode $22 with ROML unmapped: the read collides with
    // the C64's RAM, which VICE models as an OR (nordicpower/artest.crt,
    // arramwrite.crt). The clones and the Ultimate decode ROML.
    if (m_logic == Logic::ActionReplay && m_variant == 0 && m_cartEn &&
        !frozen() && (m_mode & 4) && addr < 0xA000)
        val |= m_ram[actionRam(addr)];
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

bool Cartridge::romWrite(uint16_t addr, uint8_t val) {
    const int r = ramAt(addr);
    // A real Retro Replay takes its RAM's writes on ROML, which the C64's PLA
    // gives a write only in Ultimax mode (VICE's aracidtest test-arramtest2);
    // the Action Replay, the Nordic Replay and the Ultimate decode $8000
    // themselves
    if (r >= 0 && m_logic == Logic::ActionReplay && (m_variant & 3) == 1 &&
        addr < 0xA000 && !(m_game && !m_exrom))
        return false;
    if (r >= 0) {
        m_ram[r] = val;
        return m_logic == Logic::ActionReplay && (m_variant & 2) && m_mode == 6 && addr >= 0xA000;
    }
    // EasyFlash on the Ultimate: with $DE09 = $65 and Ultimax mode (mode 5)
    // the ROM is written directly (its EAPI replacement)
    if (m_logic == Logic::EasyFlash && m_efWrite && m_mode == 5 &&
        ((addr >= 0x8000 && addr < 0xA000) || addr >= 0xE000)) {
        m_rom[romAddr(addr) & (m_rom.size() - 1)] = val;
        m_flashDirty = true;
    }
    return false;
}

bool Cartridge::ioServe(uint16_t addr, uint8_t& out) const {
    const bool io1 = addr < 0xDF00;
    const uint8_t a = addr & 0xFF;
    // Atomic Power: the register reads back at $DE00/$DE01 (reg_output,
    // which slot_slave.vhd puts out whatever allow_serve says). A real
    // Retro Replay reads it there too with the REU compatible mapping, where
    // bit 6 says so (VICE's nordicpower/rr2ramwrite test); the Ultimate has
    // that read commented out.
    if (m_logic == Logic::ActionReplay && io1 && a < 2 &&
        ((m_variant & 2) || ((m_variant & 1) && !m_doIo2))) {
        out = (uint8_t)((((m_bankBits >> 16) & 1) << 7) | 0x40 | (((m_bankBits >> 15) & 1) << 4) |
                        (((m_bankBits >> 14) & 1) << 3) | (m_allowBank ? 2 : 0));
        return true;
    }
    // GMod2: the EEPROM's DO in bit 7 of $DExx (reg_output, served always)
    if (hasEeprom() && io1) {
        out = m_eeprom.dataOut() ? 0x80 : 0x00;
        return true;
    }
    if (!m_cartEn) return false;                 // allow_serve
    switch (m_logic) {
    case Logic::MagicDeskPlus:
        if (io1) return false;
        out = m_store[mdpAddr(a)];               // served with the ROM off too
        return true;
    case Logic::Epyx:
        if (io1) return false;
        out = romAt(addr);
        return true;
    case Logic::BlackboxV9:
        if (!io1) return false;
        out = romAt(addr);
        return true;
    case Logic::EasyFlash:
        if (io1) return false;
        out = m_ram[a];
        return true;
    case Logic::FinalCartridge: case Logic::FinalCartridge3:
        out = romAt(addr);                       // $1Exx/$1Fxx of the bank
        return true;
    case Logic::SuperSnapshot5:
        if (!io1) return false;
        out = romAt(addr);
        return true;
    case Logic::Kcs:
        // IO2: 128 bytes of RAM (ram_addr bit 7 forced to 0)
        out = io1 ? romAt(addr) : m_ram[0x1F00 | (a & 0x7F)];
        return true;
    case Logic::ActionReplay: {
        if (frozen()) return false;              // only ROM while frozen
        static const uint8_t kServeIo = 0xF5;    // c_serve_io_rr "10101111", mode 0 first
        if (!((kServeIo >> m_mode) & 1) || (!io1 && !m_doIo2)) return false;
        out = (m_mode & 4) ? m_ram[actionRam(addr)] : romAt(addr);
        return true;
    }
    default:
        return false;
    }
}

bool Cartridge::io(uint32_t addr, const uint8_t* wr, uint8_t* rd, bool peek) {
    addr &= 0xFFFF;
    if (addr < 0xDE00 || addr > 0xDFFF) return false;
    const bool io1 = addr < 0xDF00;
    const uint8_t a = addr & 0xFF;
    const uint8_t d = wr ? *wr : 0;

    // What the cartridge drives on a read
    bool served = false;
    if (rd) {
        uint8_t out = 0xFF;
        if (ioServe((uint16_t)addr, out)) { *rd = out; served = true; }
    }
    if (peek) return served;
    bool unfreezeNow = false;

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
            if (m_variant & 2) {                                             // GMod2
                m_mode = (uint8_t)(((d >> 7) & 1) << 1 | ((d >> 6) & 1));    // flash write, off
                m_eeprom.pins(d & 0x40, d & 0x20, d & 0x10);                 // CS, CLK, DI
            }
        }
        break;
    case Logic::MagicDeskPlus:
        if (wr && io1) {
            switch (a) {
            case 0: m_bankBits = (uint32_t)(d & 0x7F) << 14; m_mode = d >> 7; break;
            case 1: m_mdpPage = d; break;
            case 3: m_mdpHalf = d & 1; m_mdpSram = (d & 0x20) != 0; break;
            default: break;
            }
        }
        if (wr && !io1) {
            m_store[mdpAddr(a)] = d;
            m_storeDirty = true;
            served = true;
        }
        break;
    case Logic::BusinessBasic:
        // An IO1 write switches it off (Ultimax per access), a read on (16 KB)
        if (wr && io1) m_mode &= ~1;
        else if (rd && io1) m_mode |= 1;
        break;
    case Logic::Exos:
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
    case Logic::FinalCartridge3:
        if (wr && addr == 0xDFFF && m_cartEn) {
            m_bankBits = (uint32_t)(d & ((m_variant & 1) ? 0x0F : 0x03)) << 14;
            m_mode = (uint8_t)((((d >> 4) & 1) << 1) | ((d >> 5) & 1));
            unfreezeNow = true;
            m_cartEn = !(d & 0x80);
            m_holdNmi = !(d & 0x40);
        }
        break;
    case Logic::ActionReplay:
        // Retro Replay: registers at $DE00/$DE01 only, the rest RAM
        if (wr && io1 && m_cartEn && (a < 2 || !(m_variant & 1))) {
            if (!(a & 1) || !(m_variant & 1)) {
                m_bankBits = (uint32_t)((((d >> 7) & 1) << 2) | (((d >> 4) & 1) << 1) | ((d >> 3) & 1)) << 14;
                m_mode = (uint8_t)((((d >> 5) & 1) << 2) | (d & 3));
                unfreezeNow = (d & 0x40) != 0;
                m_cartEn = !(d & 0x04);
            } else {                             // $DE01, Retro Replay
                if (d & 0x40) m_doIo2 = false;
                if (d & 0x02) m_allowBank = true;
            }
        } else if (wr && (m_mode & 4) && (io1 ? (m_variant & 1) && a >= 2 : m_doIo2)) {
            m_ram[actionRam((uint16_t)addr)] = d;
            served = true;
        }
        break;
    case Logic::SuperSnapshot5:
        if (wr && io1 && m_cartEn) {
            uint32_t bank = (((d >> 4) & 1) << 1) | ((d >> 2) & 1);
            if (m_variant & 1) bank |= ((d >> 5) & 1) << 2;
            m_bankBits = bank << 14;
            m_mode = (uint8_t)((((d >> 3) & 1) << 2) | (((d >> 1) & 1) << 1) | (d & 1));
            unfreezeNow = !(d & 1);
            m_cartEn = !(d & 0x08);
        }
        break;
    case Logic::Kcs:
        if (rd && io1) m_mode = (uint8_t)(1 | (((a >> 1) & 1) << 1));   // 8 KB, or off with A1
        if (wr && io1 && a >= 0x80) m_mode = 0;                         // 16 KB
        if (wr && io1 && a < 0x80) {
            if (m_mode == 0) m_mode = 6;                                // Ultimax
            else if (m_mode == 2 || m_mode == 7) m_mode = (a >> 1) & 1;
        }
        if (rd && !io1 && a >= 0x80) unfreezeNow = true;
        if (frozen()) m_mode = 2;
        if (wr && !io1) { m_ram[0x1F00 | (a & 0x7F)] = d; served = true; }
        break;
    case Logic::FinalCartridge:
        // Any access: IO1 switches it off, IO2 on (16 KB); both unfreeze
        if (io1) m_mode |= 1;
        else m_mode &= ~1;
        unfreezeNow = true;
        break;
    }
    if (unfreezeNow) unfreeze();
    updateLines();
    updateInterrupts();
    // The PLA hands us a write only while the I/O is mapped, and then the
    // C64's RAM under $DE00-$DFFF never sees it
    return served || wr;
}

}  // namespace c64cart
