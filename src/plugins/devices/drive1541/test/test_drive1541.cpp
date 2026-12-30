#include "test_harness.h"
#include "plugins/devices/drive1541/main/gcr.h"
#include <cstdlib>
#include <vector>

// GCR (#341): a track encoded as the 1541 formats it decodes back to its
// sectors; four bytes are five GCR bytes
TEST_CASE(gcr_track_round_trip) {
    for (int track : {1, 18, 25, 35}) {
        const int n = gcr::sectorsOnTrack(track);
        std::vector<uint8_t> sectors((size_t)n * 256);
        for (size_t i = 0; i < sectors.size(); ++i) sectors[i] = (uint8_t)(i * 7 + track);
        const auto t = gcr::encodeTrack(track, sectors.data(), 'A', 'B');
        ASSERT_EQ((int)t.size(), gcr::trackBytes(track));
        std::vector<uint8_t> out;
        std::vector<bool> found;
        gcr::decodeTrack(track, t, out, found);
        for (int s = 0; s < n; ++s) ASSERT(found[(size_t)s]);
        ASSERT(out == sectors);
    }
    const uint8_t in[4] = {0x08, 0x12, 0x00, 0x01};
    uint8_t g[5], back[4];
    gcr::encode4(in, g);
    ASSERT_EQ((int)g[0], 0x52);                     // $0 -> 01010, $8 -> 01001
    ASSERT(gcr::decode4(g, back));
    ASSERT(back[0] == 0x08 && back[1] == 0x12 && back[2] == 0x00 && back[3] == 0x01);
}

#include "plugins/devices/drive1541/main/drive1541.h"
#include "libmem/main/ibus.h"
#include "plugins/6502/main/cpu6502.h"
#include <cstdio>
#include <fstream>
#include <string>

namespace {
// A 35-track D64 with an error map: every sector of track t has the error
// byte codes[t] (1 if none), and its bytes are (track, sector, i)
std::string writeErrorD64(const std::string& path, const std::vector<std::pair<int, uint8_t>>& codes) {
    std::vector<uint8_t> img, err;
    for (int t = 1; t <= 35; ++t) {
        uint8_t code = 1;
        for (auto& c : codes) if (c.first == t) code = c.second;
        for (int s = 0; s < gcr::sectorsOnTrack(t); ++s) {
            for (int i = 0; i < 256; ++i) img.push_back((uint8_t)(t * 16 + s + i));
            err.push_back(code);
        }
    }
    const size_t bam = 357 * 256;
    img[bam + 0xA2] = 'A';
    img[bam + 0xA3] = 'B';
    img.insert(img.end(), err.begin(), err.end());
    std::ofstream(path, std::ios::binary).write((const char*)img.data(), (std::streamsize)img.size());
    return path;
}

// Run a DOS job on the drive (buffer 0-4, at $0300 + buffer * $100); its
// result code
int runJob(Drive1541& d, uint8_t job, int track, int sector, int buffer = 0) {
    IBus* b = d.bus();
    b->write8((uint32_t)(0x06 + buffer * 2), (uint8_t)track);
    b->write8((uint32_t)(0x07 + buffer * 2), (uint8_t)sector);
    b->write8((uint32_t)buffer, job);
    for (int i = 0; i < 400; ++i) {
        d.tick(10000);
        const uint8_t r = b->peek8((uint32_t)buffer);
        if (r < 0x80) return r;
    }
    return -1;
}
}  // namespace

// The D64 error map (#360): a read job on a sector with an error byte gets
// that code back from the DOS, as VICE's drive/scanner*e expect
TEST_CASE(drive1541_error_map_job_codes) {
    Drive1541 d;
    if (!d.romLoaded()) return;                     // no DOS ROM: nothing to run
    const std::vector<std::pair<int, uint8_t>> codes = {{2, 2}, {3, 3}, {4, 4}, {5, 5}, {9, 9}, {11, 11}};
    const char* tmp = std::getenv("TMPDIR");
    const std::string path = writeErrorD64(std::string(tmp ? tmp : "/tmp") + "/mmemu_errmap.d64", codes);
    ASSERT(d.mountDisk(8, path));
    d.reset();
    d.setDdr(0x3F);
    d.writePort(0x00);                              // the computer holds no line
    d.tick(2000000);                                // the DOS starts up
    ASSERT_EQ(runJob(d, 0xB0, 18, 0), 1);           // SEEK: the disk ID from a header
    // As drive/scanner35e: sector 16 of each track in turn, into buffer 4.
    // Errors 20, 21, 27 and 29 lose the sector; 22 and 23 still read it
    IBus* b = d.bus();
    for (int t = 1; t <= 12; ++t) {
        uint8_t code = 1;
        for (auto& c : codes) if (c.first == t) code = c.second;
        for (int i = 0; i < 256; ++i) b->write8((uint32_t)(0x0700 + i), 0);
        const int r = runJob(d, 0x80, t, 16, 4);
        bool same = true;
        for (int i = 0; i < 256; ++i) same &= b->peek8((uint32_t)(0x0700 + i)) == (uint8_t)(t * 16 + 16 + i);
        printf("    track %d: error byte %d, job code %d, data %s\n", t, code, r, same ? "ok" : "wrong");
        ASSERT_EQ(r, (int)code);
        if (code == 1 || code == 4 || code == 5) ASSERT(same);
    }
    std::remove(path.c_str());
}

// The speed zone sets the read clock (#552, VICE rotation.c): track 1 is
// written in zone 3 (52 16 MHz clocks a cell); with zone 0's clock (64) a
// run of two 0s reads as one and the sectors are lost. A zone apart still
// reads, as the counters restart at each flux reversal.
TEST_CASE(drive1541_speed_zone_read_clock) {
    Drive1541 d;
    if (!d.romLoaded()) return;
    const char* tmp = std::getenv("TMPDIR");
    const std::string path = writeErrorD64(std::string(tmp ? tmp : "/tmp") + "/mmemu_zone.d64", {});
    ASSERT(d.mountDisk(8, path));
    d.reset();
    d.setDdr(0x3F);
    d.writePort(0x00);
    d.tick(2000000);
    ASSERT_EQ(runJob(d, 0xB0, 1, 0), 1);
    IBus* b = d.bus();
    ASSERT_EQ((b->peek8(0x1C00) >> 5) & 3, 3);
    ASSERT_EQ(runJob(d, 0x80, 1, 5, 4), 1);
    // The DOS sets the zone for each job; between jobs (the motor still on)
    // count the headers that pass in a turn: the first byte after a SYNC is
    // $52 ($08 in GCR)
    auto headers = [&](int zone) {
        b->write8(0x1C00, (uint8_t)((b->peek8(0x1C00) & ~0x60) | (zone << 5)));
        int n = 0;
        bool synced = false;
        for (int i = 0; i < 200000; ++i) {
            d.tick(1);
            uint8_t pb = b->peek8(0x1C00), ifr = b->peek8(0x1C0D);
            if (!(pb & 0x80)) { synced = true; continue; }
            if (!(ifr & 0x02)) continue;
            b->write8(0x1C0D, 0x02);
            if (synced && b->peek8(0x1C01) == 0x52) ++n;
            synced = false;
        }
        return n;
    };
    ASSERT((b->peek8(0x1C00) & 0x04) != 0);         // the motor runs
    const int right = headers(3), near = headers(2), wrong = headers(0);
    printf("    track 1 headers in a turn: zone 3 %d, zone 2 %d, zone 0 %d\n", right, near, wrong);
    ASSERT(right >= 20);
    ASSERT(near >= 20);                              // a zone apart still reads
    ASSERT(wrong <= 5);
    std::remove(path.c_str());
}

// The 1541-II (#552): the 1541's hardware with its own ROM (251968-03)
TEST_CASE(drive1541_ii_model) {
    ASSERT_EQ(Drive1541::parseModel("1541-II"), Drive1541::MODEL_1541II);
    ASSERT_EQ(Drive1541::parseModel("1541ii"), Drive1541::MODEL_1541II);
    ASSERT_EQ(Drive1541::parseModel("1541"), 1541);
    ASSERT_EQ(Drive1541::parseModel("1551"), 0);
    ASSERT(Drive1541::modelName(Drive1541::MODEL_1541II) == "1541-II");
    Drive1541 one, two(8, Drive1541::MODEL_1541II);
    if (!one.romLoaded() || !two.romLoaded()) return;
    ASSERT_EQ(two.model(), Drive1541::MODEL_1541II);
    bool differ = false;
    for (uint32_t a = 0xC000; a < 0x10000; ++a) differ |= one.bus()->peek8(a) != two.bus()->peek8(a);
    ASSERT(differ);                                 // its own ROM
    const char* tmp = std::getenv("TMPDIR");
    const std::string path = writeErrorD64(std::string(tmp ? tmp : "/tmp") + "/mmemu_1541ii.d64", {});
    ASSERT(two.mountDisk(8, path));
    two.reset();
    two.setDdr(0x3F);
    two.writePort(0x00);
    two.tick(2000000);
    ASSERT_EQ(runJob(two, 0xB0, 18, 0), 1);
    ASSERT_EQ(runJob(two, 0x80, 1, 3, 4), 1);
    std::remove(path.c_str());
}

#include "plugins/devices/drive1541/main/p64.h"

// P64: pulses at the cell centres of a GCR track (as VICE's
// P64PulseStreamConvertFromGCR places them) come back as the same bits;
// data that isn't a P64 is refused
TEST_CASE(p64_pulses_to_gcr_round_trip) {
    const int track = 18;
    const int n = gcr::sectorsOnTrack(track);
    std::vector<uint8_t> sectors((size_t)n * 256);
    for (size_t i = 0; i < sectors.size(); ++i) sectors[i] = (uint8_t)(i * 13 + 5);
    const auto t = gcr::encodeTrack(track, sectors.data(), 'A', 'B');
    const uint32_t len = (uint32_t)t.size() * 8;
    std::vector<uint32_t> pulses;
    const uint64_t R = p64::SAMPLES_PER_ROTATION;
    for (uint32_t b = 0; b < len; ++b)
        if (t[b >> 3] & (0x80 >> (b & 7))) pulses.push_back((uint32_t)((R / 2 + (uint64_t)b * R) / len));
    ASSERT(p64::toGcr(pulses, len) == t);

    std::vector<std::vector<uint32_t>> ht;
    std::vector<uint8_t> notP64(64, 0);
    ASSERT(!p64::readPulses(notP64, ht));
    std::vector<uint8_t> badCrc = {'P', '6', '4', '-', '1', '5', '4', '1', 0, 0, 0, 0, 0, 0, 0, 0,
                                   4, 0, 0, 0, 1, 2, 3, 4, 'D', 'O', 'N', 'E'};
    ASSERT(!p64::readPulses(badCrc, ht));
}

// The first ATN after power-on (#546): a computer whose port releases the
// bus from the start (the Plus/4's 7501) still interrupts the drive, which
// answers under ATN: its ATN service runs ($E85B-) and it holds DATA itself
TEST_CASE(drive1541_first_atn_interrupts) {
    Drive1541 d(8);
    if (!d.romLoaded()) { printf("  (skipped: no 1541 DOS ROM)\n"); return; }
    d.setClockHz(1000000);
    d.setDdr(0x38);
    d.writePort(0x00);                       // ATN, CLK, DATA released
    d.reset();
    for (int i = 0; i < 2000; ++i) d.tick(1000);   // DOS initialised (2 s)
    ASSERT_EQ((int)(d.readPort() & 0xC0), 0xC0);
    d.writePort(0x18);                       // ATN and CLK: a computer about to talk
    bool service = false;
    for (int i = 0; i < 5000 && !service; ++i) {
        d.tick(1);
        const uint32_t pc = d.cpu()->pc();
        service = pc >= 0xE85B && pc < 0xE900;
    }
    ASSERT(service);
    for (int i = 0; i < 100; ++i) d.tick(10);
    ASSERT_EQ((int)(d.readPort() & 0x80), 0);      // DATA held low: present
}
