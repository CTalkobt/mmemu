#include "test_harness.h"
#include "plugins/devices/sdcard/main/f011.h"
#include "plugins/devices/sdcard/main/sdcard.h"
#include "plugins/devices/map_mmu/main/map_mmu.h"
#include "plugins/devices/map_mmu/main/c64_bank_controller.h"
#include "libmem/main/sparse_memory_bus.h"
#include "libdebug/main/execution_observer.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>

namespace {

// A D81 where each 512-byte physical sector starts with its (track, side, sector)
std::string makeD81(const char* tag) {
    std::string path = std::string("/tmp/mmemu_f011_") + tag + "_" + std::to_string(getpid()) + ".d81";
    std::vector<uint8_t> img(F011Fdc::D81_SIZE, 0);
    for (int t = 0; t < 80; t++)
        for (int side = 0; side < 2; side++)
            for (int s = 1; s <= 10; s++) {
                size_t off = (size_t)t * 10240 + side * 5120 + (s - 1) * 512;
                img[off] = (uint8_t)t; img[off + 1] = (uint8_t)side; img[off + 2] = (uint8_t)s;
                img[off + 511] = 0xA5;
            }
    FILE* f = fopen(path.c_str(), "wb");
    fwrite(img.data(), 1, img.size(), f);
    fclose(f);
    return path;
}

std::vector<uint8_t> readFile(const std::string& path, size_t off, size_t n) {
    std::vector<uint8_t> b(n);
    FILE* f = fopen(path.c_str(), "rb");
    fseek(f, (long)off, SEEK_SET);
    size_t got = fread(b.data(), 1, n, f);
    fclose(f);
    b.resize(got);
    return b;
}

uint8_t rd(F011Fdc& f, uint32_t a) { uint8_t v = 0; f.ioRead(nullptr, a, &v); return v; }
void    wr(F011Fdc& f, uint32_t a, uint8_t v) { f.ioWrite(nullptr, a, v); }

// The C65 DOS sequence: reset buffer pointers, set track/sector/side, read
void readSector(F011Fdc& f, int track, int side, int sector) {
    wr(f, 0xD081, 0x01);                 // reset buffer pointers
    wr(f, 0xD084, (uint8_t)track);
    wr(f, 0xD085, (uint8_t)sector);
    wr(f, 0xD086, (uint8_t)side);
    wr(f, 0xD081, 0x40);                 // read sector
}

} // namespace

TEST_CASE(f011_reads_host_d81_into_buffer) {
    std::string path = makeD81("rd");
    SdCardDevice sd;
    sd.reset();
    F011Fdc fdc(&sd);
    ASSERT_EQ((int)(rd(fdc, 0xD083) & 0x08), 0);          // no disk
    ASSERT(fdc.mountDisk(8, path));
    ASSERT_EQ((int)(rd(fdc, 0xD083) & 0x08), 0x08);       // DSKIN
    ASSERT_EQ((int)(rd(fdc, 0xD082) & 0x02), 0);          // not write protected

    readSector(fdc, 39, 1, 3);
    ASSERT_EQ((int)(rd(fdc, 0xD082) & 0x90), 0);          // not BUSY, no RNF
    ASSERT_EQ((int)(rd(fdc, 0xD083) & 0x80), 0x80);       // RDREQ
    const uint8_t* buf = sd.fdcBuffer();
    ASSERT_EQ((int)buf[0], 39);
    ASSERT_EQ((int)buf[1], 1);
    ASSERT_EQ((int)buf[2], 3);
    ASSERT_EQ((int)buf[511], 0xA5);
    // The data register reads the same bytes from the CPU pointer
    ASSERT_EQ((int)rd(fdc, 0xD087), 39);
    ASSERT_EQ((int)rd(fdc, 0xD087), 1);
    unlink(path.c_str());
}

TEST_CASE(f011_record_not_found_without_disk_or_bad_sector) {
    SdCardDevice sd;
    sd.reset();
    F011Fdc fdc(&sd);
    readSector(fdc, 0, 0, 1);
    ASSERT_EQ((int)(rd(fdc, 0xD082) & 0x10), 0x10);       // RNF: no disk

    std::string path = makeD81("rnf");
    ASSERT(fdc.mountDisk(8, path));
    readSector(fdc, 0, 0, 0);                              // sectors start at 1
    ASSERT_EQ((int)(rd(fdc, 0xD082) & 0x10), 0x10);
    readSector(fdc, 0, 0, 1);
    ASSERT_EQ((int)(rd(fdc, 0xD082) & 0x10), 0);
    unlink(path.c_str());
}

TEST_CASE(f011_write_second_half_with_swap) {
    std::string path = makeD81("wr");
    SdCardDevice sd;
    sd.reset();
    F011Fdc fdc(&sd);
    ASSERT(fdc.mountDisk(8, path));
    // Read-modify-write of the second 256-byte half, as WriteSector does
    readSector(fdc, 10, 0, 4);
    wr(fdc, 0xD080, 0x10);                                 // SWAP: CPU side addresses the 2nd half
    for (int i = 0; i < 256; i++) wr(fdc, 0xD087, (uint8_t)(0x40 + (i & 0x3F)));
    wr(fdc, 0xD080, 0x00);
    wr(fdc, 0xD081, 0x01);                                 // reset pointers
    wr(fdc, 0xD081, 0x80);                                 // write sector
    ASSERT_EQ((int)(rd(fdc, 0xD082) & 0x10), 0);
    auto b = readFile(path, 10 * 10240 + 3 * 512, 512);
    ASSERT_EQ((int)b[0], 10);                              // first half kept
    ASSERT_EQ((int)b[2], 4);
    ASSERT_EQ((int)b[256], 0x40);                          // second half written
    ASSERT_EQ((int)b[511], 0x40 + 63);
    unlink(path.c_str());
}

TEST_CASE(f011_disk_change_on_swap_and_eject) {
    std::string a = makeD81("dca"), b = makeD81("dcb");
    SdCardDevice sd;
    sd.reset();
    F011Fdc fdc(&sd);
    ASSERT(fdc.mountDisk(8, a));
    ASSERT_EQ((int)(rd(fdc, 0xD083) & 0x01), 0x01);       // DSKCHG
    wr(fdc, 0xD080, 0x01);                                 // select drive 1 ...
    wr(fdc, 0xD080, 0x00);                                 // ... and back: clears drive 0's DSKCHG
    ASSERT_EQ((int)(rd(fdc, 0xD083) & 0x01), 0);
    ASSERT(fdc.mountDisk(8, b));                           // another writable disk: still a change
    ASSERT_EQ((int)(rd(fdc, 0xD083) & 0x01), 0x01);
    fdc.ejectDisk(8);
    ASSERT_EQ((int)(rd(fdc, 0xD083) & 0x08), 0);
    ASSERT(!fdc.mountDisk(10, a));                         // only units 8 and 9
    unlink(a.c_str());
    unlink(b.c_str());
}

// The D81 HYPPO mounts inside the SD card image: $D68B flags, start sector at
// $D68C; bit 2 means writable (sdcardio.vhdl reads "not write protected").
TEST_CASE(f011_reads_d81_inside_sd_image) {
    std::string d81 = makeD81("sdsrc");
    std::string img = std::string("/tmp/mmemu_f011_sdimg_") + std::to_string(getpid()) + ".img";
    const uint32_t startSector = 100;
    {
        std::vector<uint8_t> pre(startSector * 512, 0xEE);
        auto disk = readFile(d81, 0, F011Fdc::D81_SIZE);
        FILE* f = fopen(img.c_str(), "wb");
        fwrite(pre.data(), 1, pre.size(), f);
        fwrite(disk.data(), 1, disk.size(), f);
        fclose(f);
    }
    SdCardDevice sd;
    sd.reset();
    bool hyper = true;
    sd.setHypervisorQuery([&hyper]() { return hyper; });
    ASSERT(sd.mountImage(img));
    F011Fdc fdc(&sd);
    sd.ioWrite(nullptr, 0xD68C, startSector & 0xFF);
    sd.ioWrite(nullptr, 0xD68D, startSector >> 8);
    sd.ioWrite(nullptr, 0xD68B, 0x03);                     // image enabled + present, not writable
    ASSERT_EQ((int)(rd(fdc, 0xD083) & 0x08), 0x08);
    ASSERT_EQ((int)(rd(fdc, 0xD082) & 0x02), 0x02);       // write protected
    readSector(fdc, 5, 1, 7);
    ASSERT_EQ((int)sd.fdcBuffer()[0], 5);
    ASSERT_EQ((int)sd.fdcBuffer()[1], 1);
    ASSERT_EQ((int)sd.fdcBuffer()[2], 7);
    wr(fdc, 0xD081, 0x80);                                 // write refused
    ASSERT_EQ((int)(rd(fdc, 0xD082) & 0x10), 0);          // (no command run: write protected)

    sd.ioWrite(nullptr, 0xD68B, 0x07);                     // + writable
    ASSERT_EQ((int)(rd(fdc, 0xD082) & 0x02), 0);

    // Outside the hypervisor the mount registers do not change
    hyper = false;
    sd.ioWrite(nullptr, 0xD68B, 0x00);
    uint8_t v = 0;
    sd.ioRead(nullptr, 0xD68B, &v);
    ASSERT_EQ((int)v, 0x07);
    ASSERT_EQ((int)(rd(fdc, 0xD083) & 0x08), 0x08);
    unlink(d81.c_str());
    unlink(img.c_str());
}

TEST_CASE(f011_de00_window_follows_bufsel_outside_hypervisor) {
    SdCardDevice sd;
    sd.reset();
    bool hyper = false;
    sd.setHypervisorQuery([&hyper]() { return hyper; });
    sd.fdcBuffer()[5] = 0x11;
    sd.sectorBuffer()[5] = 0x22;
    sd.ioWrite(nullptr, 0xD680, 0x81);                     // map the buffer at $DE00
    uint8_t v = 0;
    sd.ioWrite(nullptr, 0xD689, 0x00);                     // BUFSEL = F011
    sd.ioRead(nullptr, 0xDE05, &v);
    ASSERT_EQ((int)v, 0x11);
    sd.ioWrite(nullptr, 0xD689, 0x80);                     // BUFSEL = SD card
    sd.ioRead(nullptr, 0xDE05, &v);
    ASSERT_EQ((int)v, 0x22);
    sd.ioWrite(nullptr, 0xD689, 0x00);
    hyper = true;                                          // the hypervisor always sees the SD buffer
    sd.ioRead(nullptr, 0xDE05, &v);
    ASSERT_EQ((int)v, 0x22);
}

namespace {
struct WriteWatcher : ExecutionObserver {
    int writes = 0;
    void onMemoryWrite(IBus*, uint32_t, uint8_t, uint8_t) override { writes++; }
};
}

// With an observer (the debugger) attached, a write to an I/O register must
// not also read it: reading $D087 advances the F011 buffer pointer.
TEST_CASE(map_mmu_io_write_does_not_read_with_observer) {
    SparseMemoryBus phys("phys", 28);
    MapMmu mmu("mmu", &phys);
    int ioReads = 0, ioWrites = 0;
    mmu.setIoHooks(
        [&](IBus*, uint32_t a, uint8_t* v) { if (a != 0xD087) return false; ioReads++; *v = 0; return true; },
        [&](IBus*, uint32_t a, uint8_t)    { if (a != 0xD087) return false; ioWrites++; return true; });
    WriteWatcher w;
    mmu.setObserver(&w);
    mmu.write8(0xD087, 0x55);
    ASSERT_EQ(ioWrites, 1);
    ASSERT_EQ(ioReads, 0);
    ASSERT_EQ(w.writes, 1);
    mmu.write8(0x1234, 0x66);                              // RAM write still recorded
    ASSERT_EQ((int)phys.peek8(0x1234), 0x66);
    ASSERT_EQ(w.writes, 2);
    mmu.setObserver(nullptr);
}

// gs4510.vhdl: the CPU port is at $00/$01 only while block 0 is not MAP'd
// (the C65 DOS maps its RAM there and keeps a pointer at $00/$01).
TEST_CASE(bank_ctrl_port_hidden_when_block0_mapped) {
    SparseMemoryBus phys("phys", 28);
    MapMmu mmu("mmu", &phys);
    C64BankController bc(&phys);
    bc.setMapMmu(&mmu);
    bc.reset();
    uint8_t v = 0;
    ASSERT(bc.ioRead(nullptr, 0x0001, &v));
    MapState ms = {};
    ms.enables = 0x01;
    ms.offsets[0] = 0x10000;
    mmu.setMapState(ms);
    ASSERT(!bc.ioRead(nullptr, 0x0000, &v));
    ASSERT(!bc.ioRead(nullptr, 0x0001, &v));
    ASSERT(!bc.ioWrite(nullptr, 0x0001, 0x00));
    ASSERT(bc.ioRead(nullptr, 0x0002, &v) == false);
}

namespace {
// Decode one turn of the drive's flux: the cells between edges, then MFM
// bytes after each $A1 sync run; returns the sectors' (header, data) found
struct FluxSector { uint8_t track, side, sector; std::vector<uint8_t> data; bool crcOk; };
std::vector<FluxSector> decodeTurn(F011Fdc& f, uint64_t start) {
    std::vector<uint8_t> cells;
    uint64_t now = start, at;
    uint16_t gap;
    while (now < start + (uint64_t)F011Fdc::FLUX_CELLS * F011Fdc::FLUX_CELL_CLOCKS) {
        if (!f.nextFlux(now, at, gap)) break;
        const int n = (gap + 1) / (int)F011Fdc::FLUX_CELL_CLOCKS;
        for (int i = 1; i < n; i++) cells.push_back(0);
        cells.push_back(1);
        now = at;
    }
    auto crc16 = [](uint16_t crc, uint8_t b) {
        crc ^= (uint16_t)(b << 8);
        for (int i = 0; i < 8; i++) crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
        return crc;
    };
    std::vector<FluxSector> out;
    auto byteAt = [&](size_t p) { uint8_t b = 0; for (int i = 0; i < 8; i++) b = (uint8_t)(b << 1 | cells[p + 2 * i + 1]); return b; };
    size_t p = 0;
    FluxSector cur{};
    bool haveHeader = false;
    while (p + 16 * 3 + 16 * 520 < cells.size() || (p + 64 < cells.size())) {
        uint16_t w = 0;
        for (int i = 0; i < 16; i++) w = (uint16_t)(w << 1 | cells[p + i]);
        if (w != 0x4489) { ++p; continue; }
        while (p + 16 <= cells.size()) {         // past the run of syncs
            uint16_t x = 0;
            for (int i = 0; i < 16; i++) x = (uint16_t)(x << 1 | cells[p + i]);
            if (x != 0x4489) break;
            p += 16;
        }
        if (p + 16 * 520 > cells.size()) break;
        uint16_t crc = 0xFFFF;
        for (int i = 0; i < 3; i++) crc = crc16(crc, 0xA1);
        const uint8_t mark = byteAt(p);
        if (mark == 0xFE) {
            uint8_t h[6];
            for (int i = 0; i < 6; i++) h[i] = byteAt(p + 16 * (1 + i));
            crc = crc16(crc, 0xFE);
            for (int i = 0; i < 4; i++) crc = crc16(crc, h[i]);
            cur = FluxSector{h[0], h[1], h[2], {}, crc == (uint16_t)(h[4] << 8 | h[5])};
            haveHeader = true;
            p += 16 * 7;
        } else if (mark == 0xFB && haveHeader) {
            crc = crc16(crc, 0xFB);
            for (int i = 0; i < 512; i++) { cur.data.push_back(byteAt(p + 16 * (1 + i))); crc = crc16(crc, cur.data.back()); }
            const uint16_t c = (uint16_t)(byteAt(p + 16 * 513) << 8 | byteAt(p + 16 * 514));
            cur.crcOk = cur.crcOk && crc == c;
            out.push_back(cur);
            haveHeader = false;
            p += 16 * 515;
        } else {
            ++p;
        }
    }
    return out;
}
}

// The drive's read line: with the motor on, the track under the head turns
// as MFM (C65 / 1581: 10 sectors of 512 bytes, CRCs), every edge 2, 3 or 4
// cells (81 clocks) after the last
TEST_CASE(f011_flux_track_decodes) {
    std::string path = makeD81("flux");
    F011Fdc fdc(nullptr);
    ASSERT(fdc.mountDisk(8, path));
    uint64_t at;
    uint16_t gap;
    ASSERT(!fdc.nextFlux(0, at, gap));                     // motor off: no flux
    wr(fdc, 0xD080, 0x28);                                 // motor, side (head) 1, drive 0
    for (int i = 0; i < 5; i++) wr(fdc, 0xD081, 0x18);     // step in to track 5
    ASSERT(fdc.nextFlux(12345, at, gap));
    ASSERT(at > 12345);
    ASSERT(gap == 161 || gap == 242 || gap == 323);
    auto secs = decodeTurn(fdc, 1000);
    ASSERT_EQ((int)secs.size(), 10);
    for (const auto& s : secs) {
        ASSERT(s.crcOk);
        ASSERT_EQ((int)s.track, 5);
        ASSERT_EQ((int)s.side, 1);
        ASSERT_EQ((int)s.data[0], 5);                       // the image's own tag
        ASSERT_EQ((int)s.data[1], 1);
        ASSERT_EQ((int)s.data[2], (int)s.sector);
        ASSERT_EQ((int)s.data[511], 0xA5);
    }
    wr(fdc, 0xD080, 0x00);                                 // motor off
    ASSERT(!fdc.nextFlux(0, at, gap));
    unlink(path.c_str());
}

#include "plugins/devices/f018b_dma/main/f018b_dma.h"

// A floppy-read DMA ($0F, FILL) from the drive: after the first byte each
// takes the next edge's gap / 2 (floppy_last_gap(8 downto 1)): 80, 121 or 161
TEST_CASE(f011_flux_dma_reads_gaps) {
    std::string path = makeD81("fluxdma");
    F011Fdc fdc(nullptr);
    ASSERT(fdc.mountDisk(8, path));
    wr(fdc, 0xD080, 0x20);                                 // motor on, head 0
    SparseMemoryBus bus("dma", 28);
    F018bDmaDevice dma;
    dma.setDmaBus(&bus);
    uint64_t clocks = 777;
    dma.setClockSource(&clocks);
    dma.setFloppyFlux([&](uint64_t now, uint64_t& at, uint16_t& gap) { return fdc.nextFlux(now, at, gap); });
    uint32_t a = 0x1000;
    for (uint8_t b : {0x0F, 0x00, 0x03, 0x40, 0x00, 0x77, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00})
        bus.write8(a++, b);                                // $0F; FILL 64 bytes of $77 at $4000
    dma.ioWrite(nullptr, 0xD703, 0x01);
    dma.ioWrite(nullptr, 0xD701, 0x10);
    dma.ioWrite(nullptr, 0xD702, 0x00);
    dma.ioWrite(nullptr, 0xD705, 0x00);
    while (dma.isHaltRequested() && clocks < 100000) { dma.tick(1); ++clocks; }
    ASSERT(!dma.isHaltRequested());
    ASSERT_EQ((int)bus.read8(0x4000), 0x77);
    int counts[3] = {};
    for (int i = 1; i < 64; i++) {
        const int v = bus.read8(0x4000 + i);
        ASSERT(v == 80 || v == 121 || v == 161);
        counts[v == 80 ? 0 : v == 121 ? 1 : 2]++;
    }
    ASSERT(counts[0] > 0);                                 // gap 4a's $4E: 2, 3 and 4 cells
    ASSERT(clocks > 777 + 63 * 162 && clocks < 777 + 63 * 324 + 400);
    unlink(path.c_str());
}
