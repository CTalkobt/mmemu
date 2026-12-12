#pragma once
#include "libdevices/main/io_handler.h"
#include "libdevices/main/device_info.h"
#include "libdevices/main/disk_file.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class SdCardDevice;

/**
 * MEGA65 / C65 F011 floppy controller ($D080-$D09F), drives 0 and 1.
 *
 * Follows xemu's f011_core.c: commands complete at once (BUSY clears before
 * the next instruction), and a read or write moves a whole 512-byte sector
 * between the disk and the controller's buffer at $FFD6C00 (the SD card
 * device's disk buffer + $C00), at the FDC buffer pointer.
 *
 * Each drive reads one of:
 *  - a host .d81 file attached as unit 8 (drive 0) or 9 (drive 1) with
 *    mountDisk (CLI `disk mount`, GUI drive pane, MCP), plain or as
 *    `.d81.gz` / a `.zip` (#233): held in memory, a plain file patched per
 *    sector, an archive saved once writes stop (diskfile::WriteBack), or
 *  - the D81 image HYPPO mounted inside the SD card image: $D68B bits
 *    0+1 / 3+4 (image enabled, present), start sector $D68C-$D68F /
 *    $D690-$D693. Bit 2 / 5 is set when the image may be written: the
 *    VHDL returns "not write protected" there, whatever the book's D0WP
 *    label suggests.
 * A host file takes precedence. Physical track 0-79, side 0-1 and sector
 * 1-10 map to offset track*10240 + side*5120 + (sector-1)*512.
 *
 * Registers: $D080 CONTROL, $D081 COMMAND, $D082 STATUS A, $D083 STATUS B,
 * $D084 TRACK, $D085 SECTOR, $D086 SIDE, $D087 DATA, $D088 CLOCK, $D089 STEP,
 * $D08A P CODE.
 */
class F011Fdc : public IOHandler {
public:
    explicit F011Fdc(SdCardDevice* sd);
    ~F011Fdc() override;

    const char* name() const override { return m_name.c_str(); }
    uint32_t    baseAddr() const override { return 0xD080; }
    uint32_t    addrMask() const override { return 0x1F; }
    void setName(const std::string& n) override { m_name = n; }
    void setBaseAddr(uint32_t) override {}

    void reset() override;
    bool ioRead (IBus* bus, uint32_t addr, uint8_t* val) override;
    /**
     * The registers as they are now: no media refresh, no pending command
     * run, no buffer pointer or flag change (a read of $D087 advances the
     * CPU pointer; ioRead also runs a command left BUSY).
     */
    bool ioPeek (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) override;
    void tick(uint64_t) override;
    void getDeviceInfo(DeviceInfo& out) const override;

    /** Units 8 and 9 are drives 0 and 1: attach a host .d81 (800 KB). */
    bool mountDisk(int unit, const std::string& path) override;
    void ejectDisk(int unit) override;
    bool getDiskStatus(int unit, int& track, int& sector, bool& led) override;
    std::string getMountedDiskPath(int unit) override;

    /** The FDC buffer pointer (disk side), for $D689/$D688 reads. */
    uint16_t fdcPointer() const { return m_ptrFdc; }
    /** STATUS A of the selected drive (for $D689 bit 1). */
    uint8_t statusA() const { return m_drv[m_drive & 1].statA; }

    /**
     * The drive's read line (f_rdata, for the DMA's floppy modes): the disk
     * the selected drive reads, spinning at 300 rpm, with its motor on
     * (CONTROL bit 5), under the head's track on the side CONTROL bit 3
     * picks. The track is MFM as the C65 / 1581 format has it (10 sectors
     * of 512 bytes, IDAM and DAM after three $A1 syncs, CRC-16; 100000
     * cells of 2 us = 81 clocks of 40.5 MHz a turn). Gives the clock of
     * the next falling edge after `now` (40.5 MHz clocks) and the gap
     * counter's value then (floppy_gap: clocks since the last edge - 1).
     * False with no flux: no disk, the motor off, an unformatted track.
     */
    bool nextFlux(uint64_t now, uint64_t& at, uint16_t& gap);

    /**
     * $D6A0 written (sdcardio.vhdl): the drive's lines, active low. Bit 6
     * motor, 4 step direction (1 out), 3 step (a falling edge steps), 1
     * write gate, 0 side 1. $D080 drives the motor and side too: the last
     * write wins. Closing the write gate stores what was written.
     */
    void writeLines(uint8_t val);
    /** $D6A0 read: bit 7 index, 6 track 0, 5 write protect (all active
     *  low), 4 read data (high between pulses), 3 disk changed (high). */
    uint8_t readLines();
    /**
     * A write pulse (the DMA's floppy-write COPY, f_wdata) at clock `at`.
     * With the write gate open, the motor on and a writable disk in, it is
     * a flux transition under the head. When the gate closes the track is
     * decoded: each sector with good ID and data CRCs for this track and
     * side goes to the disk. The written flux stays under the head until
     * the track is left; the image keeps only the sectors.
     */
    void writePulse(uint64_t at);
    /** The machine's 40.5 MHz clock, for $D6A0's index line. */
    void setClock(std::function<uint64_t()> now) { m_now = std::move(now); }
    /** MFM decode of a track's transition cells (one turn, FLUX_CELLS):
     *  each sector found with good CRCs. */
    struct FluxSector { int track, side, sector; uint32_t at; uint8_t data[512]; };   // at: its data mark's cell
    static std::vector<FluxSector> decodeFlux(const std::vector<uint32_t>& flux);
    static constexpr uint32_t FLUX_CELLS = 100000, FLUX_CELL_CLOCKS = 81;

    static constexpr uint32_t D81_SIZE = 819200;

private:
    struct Drive {
        uint8_t statA = 0, statB = 0, headTrack = 0;
        bool haveDisk = false, canWrite = false;
        bool         attached = false;  // a host .d81
        std::vector<uint8_t> image;     // its contents
        std::string  path;
        bool         fileReadOnly = false;
        diskfile::WriteBack writeBack;  // an archive's pending save
        uint64_t     source = 0;    // which disk: 0 none, 1 + SD start sector, or a host file serial
        uint64_t     fileSerial = 0;
    };

    void refreshMedia();
    void saveImage(Drive& v);
    void setDisk(int d, bool haveDisk, bool canWrite);
    bool diskOffset(uint32_t& off) const;
    bool readDisk(int d, uint32_t off, uint8_t* buf);
    bool writeDisk(int d, uint32_t off, const uint8_t* buf);
    void readSector();
    void writeSector();
    void executeCommand();
    uint8_t* buffer() const;

    SdCardDevice* m_sd;
    std::string   m_name{"F011 FDC"};
    Drive    m_drv[2];
    int      m_drive = 0;           // selected drive (CONTROL bits 0-2; only 0 and 1 exist)
    uint8_t  m_control = 0, m_cmd = 0, m_track = 0, m_sector = 0, m_side = 0;
    uint8_t  m_clock = 0xFF, m_step = 0xFF;
    int      m_curCmd = -1;         // -1 none, 0x100 control write only
    uint16_t m_ptrCpu = 0, m_ptrFdc = 0;
    uint16_t m_swapMask = 0;
    uint64_t m_nextSerial = 1ull << 40;     // host-file sources, above any SD sector
    // The MFM track under the head: its flux cells, and which track it is
    std::vector<uint32_t> m_flux;
    uint64_t m_fluxSource = 0, m_fluxWrites = ~0ull, m_writes = 0;
    int      m_fluxDrive = -1, m_fluxTrack = -1, m_fluxHead = -1;
    void buildFlux(int d, int track, int head);
    bool ensureFlux();              // the track under the head built; false with none
    // The drive's lines: motor and side (from $D080 or $D6A0), $D6A0's last write
    bool     m_motorOn = false;
    int      m_headSide = 0;
    uint8_t  m_lines = 0xFF;
    std::vector<uint64_t> m_written;    // write pulses since the gate opened
    std::function<uint64_t()> m_now;
    void commitWrite();
};
