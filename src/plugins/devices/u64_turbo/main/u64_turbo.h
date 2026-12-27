#pragma once

#include "libdevices/main/io_handler.h"
#include "libdevices/main/cpu_clock_ratio.h"
#include <cstdint>
#include <string>

/**
 * The C64 Ultimate's (and Ultimate 64 Elite-II's) turbo: the CPU runs 1 to
 * 64 cycles per phi cycle, with or without bad lines. From the Ultimate's
 * documentation (1541u-documentation config/turbo_mode.rst) and firmware
 * (1541ultimate software/u64/u64_config.cc setCpuSpeed); the C64 core's
 * HDL isn't public.
 *
 * Its menu settings are options: "control" (off, manual, registers,
 * enable-bit: the firmware's Turbo Control), "speed" (MHz: 1 2 3 4 6 8 10
 * 12 14 16 20 24 32 40 48 64) and "badlines" (on/off).
 *
 * - Off: 1 MHz with bad lines. Manual: the menu's speed and bad lines; the
 *   registers read as the VIC-II's ($FF).
 * - Registers: $D031 bits 0-3 the speed (an index into the table above),
 *   bit 7 = 1 bad lines off. It starts (and a reset returns it) at the
 *   menu's settings. $D07A (write) selects 1 MHz, $D07B 20 MHz, as a
 *   SuperCPU's speed registers do.
 * - Enable-bit: as Registers, and $D030 bit 0 switches it: 0 = 1 MHz with
 *   bad lines, 1 = $D031's settings; reads 1 while the turbo is on.
 *
 * Not modelled: the SuperCPU detect register ($D0BC), and the 1 MHz the
 * cartridge port and SID sockets keep (no external devices here). Unused
 * register bits read 1 (not documented).
 */
class U64Turbo : public IOHandler, public ICpuClockRatio {
public:
    enum class Control { Off, Manual, Registers, EnableBit };

    U64Turbo();

    /** The speed table's MHz (U64 Elite-II / C64U), index 0-15. */
    static int speedMHz(int index);
    /** The index of a speed in MHz, or -1. */
    static int speedIndex(int mhz);

    void setControl(Control c) { m_control = c; }
    Control control() const { return m_control; }
    /** The menu's speed (an index) and bad line setting. */
    void setMenuSpeed(int index) { m_menuSpeed = index & 15; }
    void setMenuBadlines(bool on) { m_menuBadlines = on; }
    int menuSpeed() const { return m_menuSpeed; }
    /** The speed index and bad lines in force now. */
    int speed() const;
    bool badlines() const;

    // ICpuClockRatio
    int cpuCyclesPerPhi() const override { return speedMHz(speed()); }
    bool cpuWaitsForBa() const override { return badlines(); }

    // IOHandler
    void setName(const std::string& n) override { m_name = n; }
    const char* name() const override { return m_name.c_str(); }
    uint32_t baseAddr() const override { return 0xD000; }
    uint32_t addrMask() const override { return 0xFF; }
    bool ioRead(IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioPeek(IBus* bus, uint32_t addr, uint8_t* val) override { return ioRead(bus, addr, val); }
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) override;
    void reset() override;
    void tick(uint64_t) override {}
    bool setOption(const std::string& key, const std::string& value, std::string& err) override;
    bool deviceCommand(const std::string& verb, const std::vector<std::string>& args, std::string& out) override;
    void getDeviceInfo(DeviceInfo& out) const override;

private:
    bool registersOn() const { return m_control == Control::Registers || m_control == Control::EnableBit; }
    uint8_t menuD031() const { return (uint8_t)(m_menuSpeed | (m_menuBadlines ? 0 : 0x80)); }

    std::string m_name = "Turbo";
    Control m_control = Control::Off;
    int m_menuSpeed = 0;
    bool m_menuBadlines = true;
    uint8_t m_d031 = 0;     // bits 0-3 speed index, bit 7 bad lines off
    bool m_enabled = true;  // $D030 bit 0 (enable-bit mode)
};
