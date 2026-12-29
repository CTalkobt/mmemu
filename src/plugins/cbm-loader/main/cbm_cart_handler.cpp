#include "cbm_cart_handler.h"
#include "crt_parser.h"
#include "libcore/main/machine_desc.h"
#include "libdevices/main/io_registry.h"
#include "libmem/main/ibus.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>

CbmCartridgeHandler::CbmCartridgeHandler(const std::string& path) : m_path(path) {
    m_valid = loadCrt();
}

CbmCartridgeHandler::~CbmCartridgeHandler() {
    // Not unplugged here: the machine may be gone already. eject() does it.
}

bool CbmCartridgeHandler::loadCrt() {
    CrtParser parser;
    if (!parser.parse(m_path)) return false;
    const auto& h = parser.header();
    m_displayName = std::string(h.cartName, strnlen(h.cartName, sizeof h.cartName));
    m_header.type = h.cartType;
    m_header.exrom = h.exrom;
    m_header.game = h.game;
    m_header.subtype = (uint8_t)h.reserved[0];          // $1A: hardware revision/subtype
    m_header.name = m_displayName;
    {
        std::ifstream f(m_path, std::ios::binary);
        m_rawHeader.assign(0x40, 0);
        f.read(reinterpret_cast<char*>(m_rawHeader.data()), 0x40);
    }
    for (const auto& chip : parser.chips()) {
        c64cart::Chip c;
        c.type = chip.chipType;
        c.bank = chip.bankNum;
        c.load = chip.loadAddr;
        c.data = chip.data;
        m_chips.push_back(std::move(c));
    }
    return true;
}

bool CbmCartridgeHandler::attach(IBus* bus, MachineDescriptor* machine) {
    if (!bus || !m_valid) return false;
    m_error.clear();
    if (machine && machine->ioRegistry) {
        m_cart.reset(c64cart::Cartridge::fromCrt(m_header, m_chips, m_error));
        if (!m_cart) {
            std::cerr << "CBM Loader: " << m_error << std::endl;
            return false;
        }
        if (m_cart->logic() == c64cart::Logic::MagicDeskPlus) loadMdpStore();
        if (m_cart->plug(machine->ioRegistry)) {
            m_onPort = true;
            // A freezer: the CPU's interrupt sequence and the port's IRQ/NMI
            if (m_cart->hasFreezer() && !machine->cpus.empty()) {
                auto line = [machine](const char* n) -> ISignalLine* {
                    auto it = machine->signalLines.find(n);
                    return it == machine->signalLines.end() ? nullptr : it->second;
                };
                if (!m_cart->connectFreezer(machine->cpus[0].cpu, line("cartridge_irq"), line("cartridge_nmi")))
                    std::cerr << "CBM Loader: no cartridge NMI on this machine; the freeze button does nothing" << std::endl;
            }
            return true;
        }
        m_cart.reset();
    }
    // No expansion port (no PLA): a plain ROM cartridge's chips as overlays
    if (m_header.type != 0) {
        m_error = "cartridge type " + std::to_string(m_header.type) + " needs a C64 expansion port";
        std::cerr << "CBM Loader: " << m_error << std::endl;
        return false;
    }
    for (const auto& c : m_chips)
        bus->addRomOverlay(c.load, (uint32_t)c.data.size(), c.data.data());
    return true;
}

void CbmCartridgeHandler::eject(IBus* bus) {
    if (m_onPort) {
        m_cart->unplug();
        m_cart.reset();
        m_onPort = false;
        return;
    }
    if (!bus) return;
    for (const auto& c : m_chips) bus->removeRomOverlay(c.load);
}

namespace {
// The CRT's name with its extension replaced (only a dot in the file name)
std::string storeName(const std::string& path, const char* ext) {
    const size_t slash = path.find_last_of('/');
    const size_t dot = path.find_last_of('.');
    const bool hasExt = dot != std::string::npos && (slash == std::string::npos || dot > slash);
    return (hasExt ? path.substr(0, dot) : path) + ext;
}

// A part of the store from its file: missing or the wrong size leaves it erased
void readPart(const std::string& name, uint8_t* dest, uint32_t size) {
    std::ifstream f(name, std::ios::binary | std::ios::ate);
    if (!f) return;
    if ((uint32_t)f.tellg() != size) {
        std::cerr << "CBM Loader: " << name << " is " << f.tellg() << " bytes, want " << size
                  << "; starting erased" << std::endl;
        return;
    }
    f.seekg(0);
    std::vector<char> buf(size);
    if (f.read(buf.data(), size)) std::copy(buf.begin(), buf.end(), dest);
}
}  // namespace

void CbmCartridgeHandler::loadMdpStore() {
    // The firmware's load_mdp_store, and VICE's SRAM/EEPROM image files:
    // GAME.CRT goes with GAME.SRAM (128 KB) and GAME.EEPROM (8 or 32 KB)
    auto& store = m_cart->store();
    if (m_cart->mdpHasSram())
        readPart(storeName(m_path, ".sram"), store.data() + c64cart::Cartridge::kMdpSramOffset,
                 c64cart::Cartridge::kMdpSramSize);
    if (m_cart->mdpEepromSize())
        readPart(storeName(m_path, ".eeprom"), store.data(), m_cart->mdpEepromSize());
}

namespace {
void put16(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back((uint8_t)(v >> 8));
    out.push_back((uint8_t)v);
}

void putChip(std::vector<uint8_t>& out, uint16_t type, uint16_t bank, uint16_t load,
             const uint8_t* data, uint32_t size) {
    const char sig[4] = { 'C', 'H', 'I', 'P' };
    out.insert(out.end(), sig, sig + 4);
    put16(out, (0x10 + size) >> 16);
    put16(out, 0x10 + size);
    put16(out, type);
    put16(out, bank);
    put16(out, load);
    put16(out, size);
    out.insert(out.end(), data, data + size);
}

// Write a file whole under a temporary name, then put it in place
bool writeTemp(const std::string& name, const uint8_t* data, size_t size, std::string& err) {
    const std::string temp = name + ".tmp";
    {
        std::ofstream f(temp, std::ios::binary | std::ios::trunc);
        if (!f || !f.write(reinterpret_cast<const char*>(data), (std::streamsize)size) || !f.flush()) {
            err = "can't write " + temp;
            std::remove(temp.c_str());
            return false;
        }
    }
    return true;
}

bool commitTemp(const std::string& name, std::string& err) {
    const std::string temp = name + ".tmp";
    if (std::rename(temp.c_str(), name.c_str()) != 0) {
        err = "can't replace " + name;
        std::remove(temp.c_str());
        return false;
    }
    return true;
}
}  // namespace

bool CbmCartridgeHandler::unsaved() const {
    return m_onPort && m_cart && m_cart->unsaved();
}

bool CbmCartridgeHandler::save(const std::string& path, std::string& err) {
    if (!m_onPort || !m_cart) {
        err = "the cartridge isn't plugged into an expansion port";
        return false;
    }
    const std::string dest = path.empty() ? m_path : path;
    std::vector<uint8_t> out(m_rawHeader);
    out[0x10] = out[0x11] = out[0x12] = 0;                  // the header is $40 bytes here
    out[0x13] = 0x40;

    const auto& rom = m_cart->rom();
    if (m_cart->logic() == c64cart::Logic::EasyFlash) {
        // regenerate_easyflash_chunks: the 1 MB of flash as 8 KB chips,
        // the erased ones left out; the image's EAPI in place of ours
        std::vector<uint8_t> chip(0x2000);
        const auto& eapi = m_cart->originalEapi();
        for (uint32_t i = 0; i < 128 && (i + 1) * 0x2000 <= rom.size(); i++) {
            std::copy(rom.begin() + i * 0x2000, rom.begin() + (i + 1) * 0x2000, chip.begin());
            if (i == 1 && !eapi.empty()) std::copy(eapi.begin(), eapi.end(), chip.begin() + 0x1800);
            if (std::all_of(chip.begin(), chip.end(), [](uint8_t b) { return b == 0xFF; })) continue;
            putChip(out, 0, (uint16_t)(i / 2), (i & 1) ? 0xA000 : 0x8000, chip.data(), 0x2000);
        }
    } else {
        // The chips as they came, a GMod2's EEPROM as it is now (find_eeprom
        // gives an image without one an erased 2 KB EEPROM)
        bool eepromSeen = false;
        for (const auto& c : m_chips) {
            if (c.load == 0xDE00 && m_cart->hasEeprom()) {
                eepromSeen = true;
                putChip(out, c.type, c.bank, c.load, m_cart->eeprom().mem.data(), (uint32_t)c.data.size());
            } else {
                putChip(out, c.type, c.bank, c.load, c.data.data(), (uint32_t)c.data.size());
            }
        }
        if (m_cart->hasEeprom() && !eepromSeen)
            putChip(out, 0, 0, 0xDE00, m_cart->eeprom().mem.data(), 0x800);
    }

    // Every file in full under its temporary name before any replaces the last save
    struct Part { std::string name; const uint8_t* data; size_t size; };
    std::vector<Part> parts{{dest, out.data(), out.size()}};
    if (m_cart->logic() == c64cart::Logic::MagicDeskPlus) {
        const auto& store = m_cart->store();
        if (m_cart->mdpHasSram())
            parts.push_back({storeName(dest, ".sram"), store.data() + c64cart::Cartridge::kMdpSramOffset,
                             c64cart::Cartridge::kMdpSramSize});
        if (m_cart->mdpEepromSize())
            parts.push_back({storeName(dest, ".eeprom"), store.data(), m_cart->mdpEepromSize()});
    }
    for (size_t i = 0; i < parts.size(); i++)
        if (!writeTemp(parts[i].name, parts[i].data, parts[i].size, err)) {
            for (size_t j = 0; j < i; j++) std::remove((parts[j].name + ".tmp").c_str());
            return false;
        }
    for (const auto& p : parts)
        if (!commitTemp(p.name, err)) return false;
    m_cart->markSaved();
    return true;
}

bool CbmCartridgeHandler::freeze() {
    return m_onPort && m_cart && m_cart->pressFreeze();
}

CartridgeMetadata CbmCartridgeHandler::metadata() const {
    CartridgeMetadata md;
    md.type = "C64 CRT Type " + std::to_string(m_header.type);
    if (m_onPort) {
        md.type += ", " + m_cart->typeName();
        if (m_header.type == 0)
            md.type += m_cart->variant() == 5 ? " (Ultimax)" : m_cart->variant() == 2 ? " (8 KB)" : " (16 KB)";
    }
    md.bankCount = (int)m_chips.size();
    if (!m_chips.empty()) {
        md.startAddr = m_chips[0].load;
        md.endAddr = md.startAddr + (uint32_t)m_chips[0].data.size() - 1;
    }
    md.imagePath = m_path;
    md.displayName = m_displayName;
    return md;
}
