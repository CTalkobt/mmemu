#pragma once

#include "libdevices/main/io_handler.h"
#include "libdevices/main/iport_device.h"
#include "libdevices/main/isignal_line.h"
#include "libmem/main/ibus.h"
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class MOS6502;
class VIA6522;
class CIA6526;
class Wd17xx;
class SharedIrqManager;

/**
 * A true Commodore drive: a 1541 (#341), 1571 or 1581 (#425) with its own
 * 6502 running the DOS ROM. The wiring follows the C64 Ultimate's
 * cpu_part_1571.vhd and cpu_part_1581.vhd.
 *
 * 1541: 2K of RAM, VIA1 at $1800 (the serial bus) and VIA2 at $1C00 (the
 * disk head), a disk as GCR tracks under a rotating head, 1 MHz.
 *  - The serial bus: VIA1 PB1/PB3 pull DATA/CLK low through 7406s, PB0/PB2/
 *    PB7 read DATA, CLK and ATN (1 = low), PB5/PB6 the device number
 *    jumpers; ATN also goes to CA1. DATA is pulled low too while ATN and
 *    the ATN acknowledge (PB4) differ, the XOR gate that answers an ATN
 *    before the DOS does. The computer's side is an IPortDevice for a CIA
 *    port, as IecDrive's: bits 3-5 out (ATN, CLK, DATA), 6-7 in (CLK, DATA).
 *  - The disk: VIA2 PB0/PB1 the stepper's phase (half-tracks 0-83), PB2 the
 *    motor, PB3 the LED, PB4 write protect (0 = protected), PB5/PB6 the
 *    speed zone, PB7 SYNC (0 = found); PA the byte under the head, CA2 the
 *    byte-ready enable to the CPU's SO pin, CB2 read (1) or write (0). The
 *    disk turns once every 200 ms (300 rpm), and the head reads or writes
 *    the track's bit cells as they pass: ten 1 bits are a SYNC, and a byte
 *    is ready every 8 bits after one, setting V when SO is enabled. The
 *    head follows the stepper with inertia, and keeps its angle.
 *
 * 1571: the 1541's VIAs and head, the 32K ROM at $8000, a WD1770 at $2000
 * (MFM disks: none are mounted) and a 6526 CIA at $4000 (fast serial: its
 * SP and CNT; FLAG is ATN; its IRQ reaches the CPU, as on the real board and
 * not the Ultimate's). VIA1 port A: PA0 track 0 sensor (0 = on track 1),
 * PA1 the fast serial direction (1 = out), PA2 the side, PA5 2 MHz, PA7
 * byte ready (0 = a byte, held until VIA2's port A is read or written; with
 * SO enabled). Double-sided: the side picks the head. $0800-$17FF read $FF.
 *
 * 1581: 8K of RAM, a CIA at $4000 and a WD1772 at $6000 (MFM, D81), 2 MHz,
 * $2000-$3FFF read $FF. CIA port A: PA0 side (0 = side 0: the D81's
 * sectors 0-19, on the real drive's head 1), PA1 ready (0 =
 * motor on and a disk in), PA2 motor (0 = on), PA3-4 the device number
 * jumpers, PA5 power LED, PA6 activity LED, PA7 disk change (0 = the disk
 * was changed; a step with a disk in clears it). Port B: PB0 DATA in, PB1
 * DATA out, PB2 CLK in, PB3 CLK out, PB4 ATN acknowledge (DATA is pulled
 * while it and ATN are both asserted), PB5 fast serial direction, PB6 write
 * protect (0 = protected), PB7 ATN in; FLAG is ATN, and the CIA's IRQ the
 * CPU's.
 *
 * Images: D64 (35-42 tracks, with or without error bytes) encoded with
 * VICE's layout and skew; G64 as stored; P64 as bit cells. A 1571 also
 * takes D71 (side 1's headers numbered 36-70) and G71; a 1581 D81. Writes
 * go back to a D64/D71 when the head leaves the track or on eject, and to
 * a D81 half a second after the controller last wrote, or on eject.
 *
 * Fast serial (the C128): bytes, not bits. setFastSerialOut() gets each
 * byte the CIA shifts out while the direction is out; fastByteFromHost()
 * shifts one into it while the direction is in.
 *
 * Time: tick() is in the host's cycles (setClockHz). The drive counts half
 * microseconds: a CPU cycle is 2 of them at 1 MHz, 1 at 2 MHz. It runs its
 * instructions up to the host's time, its chips and head a CPU cycle at a
 * time.
 */
class ImdDisk;

class Drive1541 : public IOHandler, public IPortDevice {
public:
    explicit Drive1541(int unit = 8, int model = 1541);

    /** The 1541-II: the 1541's hardware with its own ROM (251968-03, as
     *  VICE's DRIVE_TYPE_1541II). Models are 1541, MODEL_1541II, 1571, 1581. */
    static constexpr int MODEL_1541II = 15412;
    static bool validModel(int m) { return m == 1541 || m == MODEL_1541II || m == 1571 || m == 1581; }
    static std::string modelName(int m) { return m == MODEL_1541II ? "1541-II" : std::to_string(m); }
    /** "1541", "1541-II" (or "1541ii", "15412"), "1571", "1581"; 0 if none */
    static int parseModel(const std::string& s);
    ~Drive1541() override;

    const char* name() const override { return m_name.c_str(); }
    void        setName(const std::string& n) override { m_name = n; }
    uint32_t    baseAddr() const override { return 0; }
    uint32_t    addrMask() const override { return 0; }
    bool ioRead(IBus*, uint32_t, uint8_t*) override { return false; }
    bool ioWrite(IBus*, uint32_t, uint8_t) override { return false; }
    void reset() override;
    void tick(uint64_t cycles) override;
    void setClockHz(uint32_t hz) override { m_hostHz = hz ? hz : 985248; }
    void getDeviceInfo(DeviceInfo& out) const override;

    bool mountDisk(int unit, const std::string& path) override;
    int defaultDiskUnit() const override { return m_unit; }
    /** The device number jumpers (8-11); the DOS reads them at reset. */
    void setUnit(int unit) { m_unit = unit; }
    int unit() const { return m_unit; }
    void ejectDisk(int unit) override;
    bool getDiskStatus(int unit, int& track, int& sector, bool& led) override;
    std::string getMountedDiskPath(int unit) override { return unit == m_unit ? m_path : ""; }

    /** 1541, 1571 or 1581: loads that DOS ROM (romPath) and resets; the
     *  disk is ejected. False (nothing changed) for another number or a
     *  ROM that can't be read. */
    bool setModel(int model);
    int model() const { return m_model; }
    /** Whether the model takes an image (by its extension, lower case, no dot). */
    static bool takesImage(int model, const std::string& ext);
    /** The DOS ROM (16K for the 1541, 32K for the others); false if it can't be read. */
    bool loadRom(const std::string& path);
    bool romLoaded() const { return m_romLoaded; }
    static std::string romPath(int model);

    // IPortDevice: the computer's CIA port
    uint8_t readPort() override;
    void writePort(uint8_t v) override { m_hostPra = v; hostLines(); }
    void setDdr(uint8_t d) override { m_hostDdr = d; hostLines(); }
    uint8_t peekPort() override { return hostView(); }

    /** Fast serial (1571, 1581): bytes the drive shifts out to the computer. */
    void setFastSerialOut(std::function<void(uint8_t)> out) { m_fastOut = std::move(out); }
    /** The parallel cable (1541, 1541-II): on or off; the computer's user
     *  port output (its effective byte), PC2 strobe and read; the drive's
     *  handshake pulses `flag` (the computer's CIA FLAG). */
    void setParallelCable(bool on) { m_parallel = on; }
    bool parallelCable() const { return m_parallel; }
    void parallelWrite(uint8_t out);
    void parallelStrobe();
    uint8_t parallelRead();
    uint8_t parallelPeek() const;
    void setParallelFlag(std::function<void()> flag) { m_parallelFlag = std::move(flag); }
    /** A byte the computer shifted out on fast serial. */
    void fastByteFromHost(uint8_t b);

    /** The drive's CPU, bus and chips (inspection, tests). */
    MOS6502* cpu() const { return m_cpu.get(); }
    IBus* bus() const;
    Wd17xx* fdc() const { return m_wd.get(); }
    int halfTrack() const { return m_halfTrack; }
    int side() const { return m_side; }
    /** 1 or 2 (MHz). */
    int cpuMhz() const { return cpuUnits() == 1 ? 2 : 1; }
    /** CPU cycles run. */
    uint64_t driveCycles() const { return m_cycles; }

private:
    class Bus;
    class Via1Port;
    class Via1PortA;
    class Via2PortA;
    class Via2PortB;
    class CiaPortA;
    class CiaPortB;
    struct Line : public ISignalLine {
        bool level = true;
        bool get() const override { return level; }
        void set(bool l) override { level = l; }
        void pulse() override {}
    };

    void hostLines();
    void driveLines(bool clk, bool data, bool atna);
    void catchUp();
    void stepCpu();
    uint8_t hostView() const;
    bool ackPulls(bool atn, bool atna) const {
        return m_model == 1581 ? (atn && atna) : (atn != atna);
    }
    void runDevicesTo(uint64_t t);
    void diskStep(uint32_t units);
    void stepper(uint8_t phase);
    void headMotion();
    std::vector<uint8_t>& track(int halfTrack) { return m_tracks[(size_t)(m_side * 84 + halfTrack)]; }
    const std::vector<uint8_t>& track(int halfTrack) const { return m_tracks[(size_t)(m_side * 84 + halfTrack)]; }
    size_t trackSize(int halfTrack) const;
    void loadTrack();
    void flushTrack();
    void flushD81();
    void setSide(int side);
    uint8_t via1Pins() const;
    uint8_t ciaPbPins() const;
    uint8_t ciaPaPins() const;
    int cpuUnits() const;
    bool fastDirOut() const;
    bool mountGcr(const std::string& ext, std::vector<uint8_t>& data, bool& protect);
    bool mountD81(std::vector<uint8_t>& data);

    std::string m_name = "Drive8";
    int m_unit = 8;
    int m_model = 1541;
    uint32_t m_hostHz = 985248;
    // Time in half microseconds ("units"): the host's cycles in units (a
    // remainder in host cycles * 2e6 mod hostHz), what the CPU has run, and
    // what the chips and head have run
    uint64_t m_frac = 0;
    uint64_t m_target = 0;
    uint64_t m_clock = 0;
    uint64_t m_devClock = 0;
    uint64_t m_instrStart = 0;
    uint32_t m_instrUnits = 2;     // units a CPU cycle takes in this instruction
    uint64_t m_cycles = 0;         // CPU cycles run
    uint64_t m_hostCycles = 0;     // host cycles ticked
    // Exact time for the serial bus: a host cycle is 2,000,000 units, a
    // drive unit m_hostHz; an access is stamped with its cycle's end
    uint64_t hostNow() const { return m_hostCycles * 2000000ULL; }
    uint64_t driveAt(uint64_t devClock) const { return devClock * (uint64_t)m_hostHz; }

    std::unique_ptr<MOS6502> m_cpu;
    std::unique_ptr<Bus> m_bus;
    std::unique_ptr<VIA6522> m_via1, m_via2;
    std::unique_ptr<CIA6526> m_cia;
    std::unique_ptr<Wd17xx> m_wd;
    std::unique_ptr<SharedIrqManager> m_irq;
    std::unique_ptr<Via1Port> m_via1Port;
    std::unique_ptr<Via1PortA> m_via1A;
    std::unique_ptr<Via2PortA> m_via2A;
    std::unique_ptr<Via2PortB> m_via2B;
    std::unique_ptr<CiaPortA> m_ciaA;
    std::unique_ptr<CiaPortB> m_ciaB;
    Line m_soe, m_mode;            // VIA2 CA2 (SO enable), CB2 (1 = read)
    uint8_t m_ram[0x2000] = {};
    uint8_t m_rom[0x8000] = {};
    bool m_romLoaded = false;
    std::function<void(uint8_t)> m_fastOut;

    // The serial bus (true = pulled low). Each side's changes are stamped
    // with the time (in drive units) they happen and seen by the other side
    // from that time: the drive runs a little behind and catches up when the
    // computer reads or writes the port, so the fast loaders' 2-bit
    // transfers, timed to the cycle, come out right.
    struct HostLines { bool atn = false, clk = false, data = false; uint8_t par = 0xFF; uint32_t strobes = 0; };
    struct DriveLines { bool clk = false, data = false, atna = false; };
    uint8_t m_hostPra = 0, m_hostDdr = 0;
    HostLines m_host;                          // the computer's, now
    HostLines m_hostSeen;                      // ... as the drive sees them
    DriveLines m_drive;                        // the drive's, now
    DriveLines m_driveSeen;                    // ... as the computer sees them
    std::deque<std::pair<uint64_t, HostLines>> m_hostEvents;
    std::deque<std::pair<uint64_t, DriveLines>> m_driveEvents;
    bool m_atnSeen = false;                    // ATN as VIA1 CA1 / CIA FLAG last got it
    // The parallel cable (#552, VICE's standard cable): the computer's user
    // port (stamped, in HostLines) and VIA1 port A, wired-AND; the
    // computer's PC2 pulses VIA1 CB1, VIA1 CA2's handshake pulse its FLAG
    bool m_parallel = false;
    uint32_t m_strobesSeen = 0;
    std::function<void()> m_parallelFlag;
    struct Ca2Line : ISignalLine {
        Drive1541* d = nullptr;
        bool level = true;
        bool get() const override { return level; }
        void set(bool l) override { if (level && !l && d->m_parallel && d->m_parallelFlag) d->m_parallelFlag(); level = l; }
        void pulse() override { set(false); set(true); }
    } m_via1Ca2;
    void pushHost(const HostLines& h);

    // The disk
    std::string m_path;
    enum class Image { None, Gcr, D64, D71, D81, Mfm };   // Mfm: a 1571's IMG or DMK
    Image m_kind = Image::None;
    bool m_d64Errors = false;
    int m_d64Tracks = 0;                       // tracks a side of the D64/D71
    std::vector<uint8_t> m_image;              // the D64's / D71's bytes
    std::vector<std::vector<uint8_t>> m_tracks; // GCR by side * 84 + half-track
    std::vector<bool> m_dirty;
    bool m_writeProtect = false;
    int m_side = 0;                            // 1571: the head (VIA1 PA2)
    int m_halfTrack = 34;                      // track 18
    uint8_t m_phase = 0;                       // the phase the head is at
    uint8_t m_coil = 0;                        // the stepper coil's phase (VIA2 PB0-1)
    uint64_t m_coilSince = 0;                  // when the coil last changed
    static constexpr uint64_t STEP_UNITS = 2000;          // 1 ms
    // The head: the bit cell under it, the rotation (a turn is
    // ROTATION_UNITS, the track's 8 * size cells pass in it), and the
    // read/write shift register
    static constexpr uint32_t ROTATION_UNITS = 400000;    // 300 rpm
    size_t m_pos = 0;                          // bit cell under the head
    uint32_t m_rot = 0;                        // the rotation's remainder
    uint16_t m_readShift = 0;                  // the last 10 bits read
    uint8_t m_writeShift = 0;                  // the byte being written
    int m_bitCount = 0;                        // bits since the byte (or SYNC)
    uint8_t m_noCell = 0;                      // no disk: no flux
    // The read circuit (VICE rotation.c): the 16 MHz clock divided by UE7
    // (reloaded with the speed zone, carries at 16) clocks UF4; UF4's stage
    // B shifts a bit in, 1 only at its count 2, so the zone sets the read
    // clock. A flux reversal resets both. With no flux for 18 us the
    // amplifier's noise starts giving random reversals.
    static constexpr uint32_t REF_PER_REV = ROTATION_UNITS * 8;   // 16 MHz clocks a turn
    int m_ue7 = 0, m_uf4 = 0;
    bool m_writeFlux = false;
    void writeCell(std::vector<uint8_t>& t);                  // writing: the bit the head puts down
    uint32_t m_noiseIn = 300;                  // 16 MHz clocks to a random reversal
    uint32_t m_rng = 0x1541;
    uint32_t noise(uint32_t span, uint32_t base) {
        m_rng = m_rng * 1103515245u + 12345u;
        return ((m_rng >> 16) % span) + base;
    }
    void readBit(int bit);                     // a bit from the read circuit
    void byteReady();
    uint8_t m_readByte = 0;                    // VIA2 PA's input
    bool m_sync = false;
    bool m_byteReady = false;                  // 1571: VIA1 PA7's latch (true = a byte)
    // 1581
    bool m_diskChanged = true;                 // CIA PA7 low
    uint64_t m_d81FlushAt = 0;                 // drive units: write the D81 (or 1571 MFM image) back
    int m_wdCyl = -1;                          // 1571: the cylinder the WD1770's head was put on
    bool m_wdMotor = false;                    // 1571: VIA2 PB2 as the WD1770's drive motor
    bool mountMfm(const std::string& ext, std::vector<uint8_t>& data);
    std::unique_ptr<ImdDisk> m_imd;            // 1571: an IMD's file (its sectors go back through it)
    bool mountImd(const std::string& path);
};
