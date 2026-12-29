#pragma once

#include "libdevices/main/io_handler.h"
#include "libdevices/main/c64_cartridge.h"
#include <cstdint>
#include <string>
#include <vector>

/**
 * GeoRAM / NeoRAM (Berkeley Softworks' RAM expansion for GEOS): its RAM seen
 * a 256-byte page at a time through I/O1 ($DE00-$DEFF). After VICE's
 * src/c64/cart/georam.c (GPL-2.0-or-later, the VICE team).
 *
 * - $DFFE: the page within a 16 KB block (0-63); $DFFF: the block (taken
 *   modulo the blocks fitted). Both are write-only (reads aren't driven) and
 *   repeat in pairs from $DF80.
 * - Sizes 512K, 1M, 2M, 4M (VICE: smaller units never existed).
 * - A reset clears the two registers; the RAM stays (VICE georam_reset).
 *
 * The Ultimate's GeoRAM ("model" "ultimate"; 1541ultimate
 * fpga/cart_slot/vhdl_source/all_carts_v5.vhd, c_georam) takes the REU's
 * size, 128K-16M. A write is ANDed with the size's mask: $DFFE bits 0-5 are
 * the page and bits 6-7 the bank's top two bits (8M and 16M), $DFFF the
 * 16 KB block (bank bits 6-13).
 */
class GeoRam : public IOHandler {
public:
    explicit GeoRam(uint32_t sizeBytes = 512 * 1024);

    /** 512K, 1M, 2M or 4M (the Ultimate's: 128K-16M); false otherwise. Clears the RAM. */
    bool setSize(uint32_t bytes);
    uint32_t size() const { return (uint32_t)m_ram.size(); }
    bool loadImage(const std::string& path, std::string& err);
    bool saveImage(const std::string& path, std::string& err) const;
    std::vector<uint8_t>& ram() { return m_ram; }
    uint8_t page() const { return m_ultimate ? (uint8_t)((m_bank & 0x3F) | ((m_bank >> 8) & 0xC0)) : m_page; }
    uint8_t block() const { return m_ultimate ? (uint8_t)(m_bank >> 6) : m_block; }
    bool ultimate() const { return m_ultimate; }

    // IOHandler
    void setName(const std::string& n) override { m_name = n; }
    const char* name() const override { return m_name.c_str(); }
    uint32_t baseAddr() const override { return 0xDE00; }
    uint32_t addrMask() const override { return 0x1FF; }
    bool ioRead(IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioPeek(IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) override;
    void reset() override { m_page = m_block = 0; m_bank = 0; }
    /** The Ultimate's GeoRAM mode is its REU setting: off while a cartridge
     *  that rules out the REU is plugged in. */
    bool setCartridge(IC64Cartridge* cart) override {
        if (!m_ultimate) return false;
        m_cartOff = cart && (cart->ioProhibit() & (c64cart_io::REU | c64cart_io::MAXREU));
        return true;
    }
    bool cartridgeOff() const { return m_cartOff; }
    void tick(uint64_t) override {}
    bool setOption(const std::string& key, const std::string& value, std::string& err) override;
    bool saveDeviceImage(const std::string& path, std::string& err) override { return saveImage(path, err); }
    void getDeviceInfo(DeviceInfo& out) const override;

private:
    size_t offset(uint32_t addr) const {
        if (m_ultimate) return (size_t)m_bank * 256 + (addr & 0xFF);
        return (size_t)m_block * 16384 + (size_t)m_page * 256 + (addr & 0xFF);
    }
    bool validSize(uint32_t bytes) const;
    std::string sizesText() const { return m_ultimate ? "128K, 256K, 512K, 1M, 2M, 4M, 8M or 16M" : "512K, 1M, 2M or 4M"; }

    std::string m_name = "GeoRAM";
    std::vector<uint8_t> m_ram;
    uint8_t m_page = 0, m_block = 0;
    bool m_cartOff = false;
    bool m_ultimate = false;
    uint16_t m_bank = 0;        // the Ultimate's 256-byte page number
};
