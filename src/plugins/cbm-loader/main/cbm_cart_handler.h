#pragma once

#include "libcore/main/image_loader.h"
#include "c64_cart.h"
#include <memory>
#include <string>
#include <vector>
#include <cstdint>

/**
 * A C64 .crt. On a machine with an expansion port (the C64's PLA) it plugs
 * in a c64cart::Cartridge, whatever of the Ultimate's cartridge types it is;
 * elsewhere a plain ROM one (type 0) is laid over the bus at its load
 * addresses.
 */
class CbmCartridgeHandler : public ICartridgeHandler {
public:
    CbmCartridgeHandler(const std::string& path);
    ~CbmCartridgeHandler() override;

    bool attach(IBus* bus, MachineDescriptor* machine) override;
    void eject(IBus* bus) override;
    CartridgeMetadata metadata() const override;
    /** The freeze button of a freezer (Action Replay, Final Cartridge III, ...). */
    bool freeze() override;
    /** The file parsed as a C64 .crt ("C64 CARTRIDGE" header). */
    bool valid() const { return m_valid; }
    /** The plugged-in cartridge, or nullptr (not attached, or as overlays). */
    c64cart::Cartridge* cartridge() const { return m_onPort ? m_cart.get() : nullptr; }
    /** Why attach() failed, if it did. */
    const std::string& error() const { return m_error; }

private:
    std::string m_path;
    std::string m_displayName;
    std::string m_error;
    bool m_valid = false;
    c64cart::Header m_header;
    std::vector<c64cart::Chip> m_chips;

    bool loadCrt();
    /** Magic Desk Plus: its SRAM and EEPROM from the files beside the CRT. */
    void loadMdpStore();

    std::unique_ptr<c64cart::Cartridge> m_cart;
    bool m_onPort = false;
};
