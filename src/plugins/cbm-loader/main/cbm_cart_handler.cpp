#include "cbm_cart_handler.h"
#include "crt_parser.h"
#include "libcore/main/machine_desc.h"
#include "libdevices/main/io_registry.h"
#include "libmem/main/ibus.h"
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
