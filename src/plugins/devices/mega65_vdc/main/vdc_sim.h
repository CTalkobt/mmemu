#pragma once
#include "libdevices/main/io_handler.h"
#include "libdevices/main/device_info.h"
#include <cstdint>
#include <functional>
#include <string>

class IBus;

/**
 * The MEGA65's VDC simulation (gs4510.vhdl, $D710 bit 2 VDCSEN): the C128
 * VDC's register port at $D600/$D601, mapped onto a 640 x 200 VIC-IV
 * hires bitmap in chip RAM at $40000. Only while VDCSEN is set, outside
 * the hypervisor, in the MEGA65 or Ethernet I/O personality ($FFD3xxx /
 * $FFD2xxx); otherwise $D600/$D601 are the devices behind it.
 *
 *   $D600 write  register select;  read  $80 (always "ready")
 *   $D601 write  reg $12/$13 destination address high/low
 *                reg $20/$21 source address high/low
 *                reg $1F the byte at $40000 + map(destination), which
 *                    then increments
 *                reg $1E the count: the CPU copies that many bytes (0 is
 *                    256) from map(source) to map(destination), both
 *                    incrementing (always a copy: the VDC's fill mode,
 *                    register 24 bit 7, is not in the VHDL)
 *                others ignored
 *         read   reg $1F the byte at $40000 + map(source), nothing
 *                    incremented (the read path remaps the address to
 *                    $4xxxx before the read is decoded, so the VHDL's
 *                    destination-and-increment branch never matches)
 *                others $FF
 *
 * map(a) treats a VDC address as a byte of an 80-bytes-a-line bitmap and
 * gives its place in the VIC's character-cell order: line = a / 80,
 * column = a mod 80, (line / 8) x 640 + line mod 8 + column x 8, in 16 bits.
 * (The VHDL's copy takes 2 clocks a byte with the CPU held: not charged.)
 */
class Mega65VdcSim : public IOHandler {
public:
    explicit Mega65VdcSim(uint32_t baseAddr = 0xD600) : m_base(baseAddr) {}

    const char* name() const override { return m_name.c_str(); }
    uint32_t    baseAddr() const override { return m_base; }
    uint32_t    addrMask() const override { return 0x01; }
    void setName(const std::string& n) override { m_name = n; }
    void setBaseAddr(uint32_t a) override { m_base = a; }

    void reset() override;
    bool ioRead (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioPeek (IBus* bus, uint32_t addr, uint8_t* val) override { return ioRead(bus, addr, val); }
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) override;
    void tick(uint64_t) override {}
    void getDeviceInfo(DeviceInfo& out) const override;

    /** True while the simulation answers: VDCSEN, not the hypervisor, and
     *  the MEGA65 or Ethernet I/O personality. */
    void setActive(std::function<bool()> fn) { m_active = std::move(fn); }
    /** The physical bus (chip RAM at $40000). */
    void setMemory(IBus* phys) { m_mem = phys; }

    static constexpr uint32_t VDC_RAM = 0x40000;
    static uint16_t mapAddress(uint16_t vdcAddr);

    uint16_t destination() const { return m_dst; }
    uint16_t source() const { return m_src; }

private:
    bool active() const { return m_active && m_active(); }
    uint8_t  readRam(uint16_t vdcAddr) const;
    void     writeRam(uint16_t vdcAddr, uint8_t v);

    std::string m_name{"VDC (simulated)"};
    uint32_t m_base;
    std::function<bool()> m_active;
    IBus*    m_mem = nullptr;
    uint8_t  m_reg = 0, m_count = 0;
    uint16_t m_dst = 0, m_src = 0;
};
