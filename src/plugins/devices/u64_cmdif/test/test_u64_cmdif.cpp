#include "test_harness.h"
#include "plugins/devices/u64_cmdif/main/u64_cmdif.h"
#include "plugins/devices/reu/main/reu.h"
#include "plugins/devices/iec_drive/main/iec_drive.h"
#include "plugins/devices/u64_cmdif/main/cbm_image_dir.h"
#include "plugins/cbm-loader/main/d64_parser.h"
#include "libdevices/main/simple_signal_line.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

// The C64 Ultimate's command interface (#425) against command_protocol.vhd,
// command_intf.cc, dos.cc and control_target.cc, driven as a C64 program
// drives it: bytes into $DF1D, a push through $DF1C, the replies from
// $DF1E/$DF1F while $DF1C says they are there, then a data accept
namespace {
namespace fs = std::filesystem;

struct Rig {
    U64CommandInterface uci;
    SimpleSignalLine irq;
    std::string err;
    Rig() {
        irq.set(false);
        uci.setIrqLine(&irq);
        uci.setOption("enabled", "on", err);
    }
    uint8_t r(uint32_t a) { uint8_t v = 0; uci.ioRead(nullptr, a, &v); return v; }
    void w(uint32_t a, uint8_t v) { uci.ioWrite(nullptr, a, v); }
    void push(const std::vector<uint8_t>& cmd, uint8_t ctl = 0x01) {
        for (uint8_t b : cmd) w(0xDF1D, b);
        w(0xDF1C, ctl);
    }
    // One part: the data and status queues read out
    std::string data, status;
    void readPart() {
        data.clear();
        status.clear();
        while (r(0xDF1C) & 0x80) data += (char)r(0xDF1E);
        while (r(0xDF1C) & 0x40) status += (char)r(0xDF1F);
    }
    // A whole command: every part, accepting each; the last status
    std::string all;
    int parts = 0;
    void run(const std::vector<uint8_t>& cmd) {
        push(cmd);
        all.clear();
        parts = 0;
        std::string st;
        for (;;) {
            readPart();
            ++parts;
            all += data;
            if (!status.empty()) st = status;
            const bool more = (r(0xDF1C) & 0x30) == 0x30;
            w(0xDF1C, 0x02);
            if (!more) break;
        }
        status = st;
    }
    static std::vector<uint8_t> cmd(std::initializer_list<uint8_t> head, const std::string& tail = "") {
        std::vector<uint8_t> v(head);
        v.insert(v.end(), tail.begin(), tail.end());
        return v;
    }
};

std::string tempDir() {
    char tmpl[] = "/tmp/mmsim-uci-XXXXXX";
    const char* d = mkdtemp(tmpl);
    return d ? d : "";
}
}  // namespace

TEST_CASE(u64_cmdif_protocol) {
    Rig t;
    U64CommandInterface off;
    uint8_t v = 0;
    EXPECT_TRUE(!off.ioRead(nullptr, 0xDF1D, &v));          // the menu's setting: off by default
    EXPECT_EQ(t.r(0xDF1D), 0xC9);
    EXPECT_EQ(t.r(0xDF1C), 0x00);
    EXPECT_EQ(t.r(0xDF1B), 0x00);                           // SoftIEC off
    EXPECT_EQ(t.r(0xDF18), 0xFF);
    EXPECT_EQ(t.r(0xDF1E), 0x00);                           // nothing to read
    // DOS identify: data last, data and status there
    t.push(Rig::cmd({0x01, 0x01}));
    EXPECT_EQ(t.r(0xDF1C), 0xE0);
    t.readPart();
    EXPECT_EQ(t.data, std::string("ULTIMATE-II DOS V1.2"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    EXPECT_EQ(t.r(0xDF1C), 0x20);
    EXPECT_EQ(t.r(0xDF1E), 0x00);
    // A push before the accept: the error bit, cleared by CLR_ERR
    t.push(Rig::cmd({0x01, 0x01}));
    EXPECT_EQ(t.r(0xDF1C), 0x28);
    t.w(0xDF1C, 0x08);
    EXPECT_EQ(t.r(0xDF1C), 0x20);
    t.w(0xDF1C, 0x02);                                      // accepted: idle
    EXPECT_EQ(t.r(0xDF1C), 0x00);
    // The IRQ: with the push, on in the data state; a queue read ends it
    t.push(Rig::cmd({0x04, 0x01}), 0x21);
    EXPECT_TRUE(t.irq.get());
    EXPECT_EQ(t.r(0xDF1D), 0x49);
    t.r(0xDF1E);
    EXPECT_TRUE(!t.irq.get());
    EXPECT_EQ(t.r(0xDF1D), 0xC9);
    t.w(0xDF1C, 0x02);
    // Targets: control, an absent one, an unknown command
    t.run(Rig::cmd({0x04, 0x01}));
    EXPECT_EQ(t.all, std::string("CONTROL TARGET V1.1"));
    t.run(Rig::cmd({0x04, 0x28, 0x00}));
    EXPECT_EQ(t.all, std::string("Ultimate 64-II"));
    t.run(Rig::cmd({0x03, 0x01}));
    EXPECT_EQ(t.all, std::string("NO TARGET"));
    t.run(Rig::cmd({0x01, 0x77}));
    EXPECT_EQ(t.status, std::string("21,UNKNOWN COMMAND"));
    t.run(Rig::cmd({0x01, 0xF0, 'H', 'I'}));                // echo
    EXPECT_EQ(t.all, std::string("\x01\xF0HI"));
    // No reply (target bit 7): straight back to idle
    t.push(Rig::cmd({0x81, 0x01}));
    EXPECT_EQ(t.r(0xDF1C), 0x00);
    // A null command: an empty reply
    t.w(0xDF1C, 0x01);
    EXPECT_EQ(t.r(0xDF1C), 0x20);
    t.w(0xDF1C, 0x02);
    // Abort in the data state: idle
    t.push(Rig::cmd({0x01, 0x01}));
    t.w(0xDF1C, 0x04);
    EXPECT_EQ(t.r(0xDF1C), 0x00);
    // The CPU bus: the REU's $DF18-$DF1F writes reach the command interface
    Reu reu(512 * 1024);
    EXPECT_TRUE(reu.setOption("model", "ultimate", t.err));
    EXPECT_TRUE(!reu.ioWrite(nullptr, 0xDF1D, 0x01));
}

TEST_CASE(u64_cmdif_dos_files) {
    const std::string root = tempDir();
    ASSERT(!root.empty());
    Rig t;
    t.uci.setOption("root", root, t.err);
    t.run(Rig::cmd({0x01, 0x12}));
    EXPECT_EQ(t.all, std::string("/"));
    t.run(Rig::cmd({0x01, 0x13}));                          // the root holds the volume
    t.run(Rig::cmd({0x01, 0x14}));
    EXPECT_EQ(t.all, std::string("\x10Usb0"));
    t.run(Rig::cmd({0x01, 0x11}, "/usb0/nothere"));
    EXPECT_EQ(t.status, std::string("83,NO SUCH DIRECTORY"));
    t.run(Rig::cmd({0x01, 0x11}, "/usb0"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    t.run(Rig::cmd({0x01, 0x12}));
    EXPECT_EQ(t.all, std::string("/usb0/"));
    // Write 1000 bytes in two commands, read them in 512-byte parts
    t.run(Rig::cmd({0x01, 0x02, 0x06}, "TEST.PRG"));        // write, create new
    EXPECT_EQ(t.status, std::string("00,OK"));
    std::string payload;
    for (int i = 0; i < 1000; ++i) payload += (char)('A' + i % 26);
    t.run(Rig::cmd({0x01, 0x05, 0, 0}, payload.substr(0, 600)));
    EXPECT_EQ(t.status, std::string("00,OK"));
    t.run(Rig::cmd({0x01, 0x05, 0, 0}, payload.substr(600)));
    t.run(Rig::cmd({0x01, 0x03}));
    t.run(Rig::cmd({0x01, 0x03}));
    EXPECT_EQ(t.status, std::string("84,NO FILE TO CLOSE"));
    EXPECT_TRUE(fs::file_size(root + "/TEST.PRG") == 1000);
    t.run(Rig::cmd({0x01, 0x02, 0x01}, "test.prg"));        // case-blind
    t.run(Rig::cmd({0x01, 0x04, 0xE8, 0x03}));              // 1000
    EXPECT_EQ(t.parts, 2);
    EXPECT_EQ(t.all, payload);
    t.run(Rig::cmd({0x01, 0x06, 0xF4, 0x01, 0, 0}));        // seek 500
    t.run(Rig::cmd({0x01, 0x04, 0x04, 0x00}));
    EXPECT_EQ(t.all, payload.substr(500, 4));
    t.run(Rig::cmd({0x01, 0x05, 0, 0}, "X"));               // opened to read
    EXPECT_EQ(t.status, std::string("ACCESS DENIED"));
    t.run(Rig::cmd({0x01, 0x07}));                          // file info
    EXPECT_EQ(t.all.size(), 12u + 8);
    EXPECT_EQ((uint8_t)t.all[0] | (uint8_t)t.all[1] << 8, 1000);
    EXPECT_EQ(t.all.substr(8, 3), std::string("PRG"));
    EXPECT_EQ((uint8_t)t.all[11], 0x20);
    EXPECT_EQ(t.all.substr(12), std::string("TEST.PRG"));
    // Errors from the file system
    t.run(Rig::cmd({0x01, 0x02, 0x01}, "MISSING"));
    EXPECT_EQ(t.status, std::string("FILE DOESN'T EXIST"));
    t.run(Rig::cmd({0x01, 0x04, 0x10, 0x00}));
    EXPECT_EQ(t.status, std::string("85,NO FILE OPEN"));
    t.run(Rig::cmd({0x01, 0x02, 0x0E}, "TEST.PRG"));        // CREATE_NEW wins (fopen_impl)
    EXPECT_EQ(t.status, std::string("FILE EXISTS"));
    t.run(Rig::cmd({0x01, 0x02, 0x0A}, "TEST.PRG"));        // CREATE_ALWAYS: truncated
    EXPECT_EQ(t.status, std::string("00,OK"));
    t.run(Rig::cmd({0x01, 0x03}));
    EXPECT_TRUE(fs::file_size(root + "/TEST.PRG") == 0);
    // Directories, rename, copy, stat, delete
    t.run(Rig::cmd({0x01, 0x16}, "SUB"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    t.run(Rig::cmd({0x01, 0x16}, "sub"));
    EXPECT_EQ(t.status, std::string("FILE EXISTS"));
    t.run(Rig::cmd({0x01, 0x0A}, std::string("TEST.PRG") + '\0' + "NEW.PRG"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    t.run(Rig::cmd({0x01, 0x0B}, std::string("NEW.PRG") + '\0' + "SUB"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    EXPECT_TRUE(fs::exists(root + "/SUB/NEW.PRG"));
    t.run(Rig::cmd({0x01, 0x0B}, std::string("NEW.PRG") + '\0' + "SUB"));
    EXPECT_EQ(t.status, std::string("FILE EXISTS"));
    t.run(Rig::cmd({0x01, 0x08}, "sub/new.prg"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    EXPECT_EQ(t.all.substr(12), std::string("NEW.PRG"));
    t.run(Rig::cmd({0x01, 0x08}, "NONE"));
    EXPECT_EQ(t.status, std::string("82,FILE NOT FOUND"));
    t.run(Rig::cmd({0x01, 0x13}));
    t.run(Rig::cmd({0x01, 0x14}));
    EXPECT_EQ(t.parts, 2);
    EXPECT_EQ(t.all, std::string("\x20NEW.PRG\x10SUB"));
    t.run(Rig::cmd({0x01, 0x09}, "SUB"));
    EXPECT_EQ(t.status, std::string("DIRECTORY NOT EMPTY"));
    t.run(Rig::cmd({0x01, 0x09}, "NEW.PRG"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    EXPECT_TRUE(!fs::exists(root + "/NEW.PRG"));
    // Each DOS target has its own path; ".." stops at the root
    t.run(Rig::cmd({0x01, 0x11}, "SUB"));
    t.run(Rig::cmd({0x02, 0x12}));
    EXPECT_EQ(t.all, std::string("/"));
    t.run(Rig::cmd({0x01, 0x11}, "../../../.."));
    t.run(Rig::cmd({0x01, 0x12}));
    EXPECT_EQ(t.all, std::string("/"));
    t.run(Rig::cmd({0x01, 0x17}));                          // home
    EXPECT_EQ(t.all, std::string("/Usb0/"));
    // The clock
    t.run(Rig::cmd({0x01, 0x27, 125, 6, 15, 12, 30, 0}));   // 2025-06-15 12:30:00, a Sunday
    EXPECT_EQ(t.all.substr(0, 20), std::string("SUN 2025/06/15 12:30"));
    t.run(Rig::cmd({0x01, 0x26}));
    EXPECT_EQ(t.all.substr(0, 16), std::string("2025/06/15 12:30"));
    // A reset closes the file
    t.run(Rig::cmd({0x01, 0x02, 0x01}, "SUB/NEW.PRG"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    t.uci.reset();
    t.run(Rig::cmd({0x01, 0x03}));
    EXPECT_EQ(t.status, std::string("84,NO FILE TO CLOSE"));
    fs::remove_all(root);
}

TEST_CASE(u64_cmdif_dos_reu) {
    const std::string root = tempDir();
    ASSERT(!root.empty());
    Rig t;
    Reu reu(512 * 1024);
    t.uci.setOption("root", root, t.err);
    t.uci.setLinkedDevice("reu", &reu);
    {
        std::ofstream f(root + "/DATA.BIN", std::ios::binary);
        for (int i = 0; i < 300; ++i) f.put((char)i);
    }
    t.run(Rig::cmd({0x01, 0x11}, "/Usb0"));
    t.run(Rig::cmd({0x01, 0x02, 0x01}, "DATA.BIN"));
    t.run(Rig::cmd({0x01, 0x21, 0x00, 0x10, 0x02, 0x00, 0x00, 0x10, 0x00, 0x00}));   // 4096 to $021000
    EXPECT_EQ(t.all, std::string("$00012C BYTES LOADED TO REU $021000"));
    EXPECT_EQ(reu.ram()[0x021000 + 299], 299 & 0xFF);
    t.run(Rig::cmd({0x01, 0x03}));
    t.run(Rig::cmd({0x01, 0x02, 0x0A}, "OUT.BIN"));
    t.run(Rig::cmd({0x01, 0x22, 0x00, 0x10, 0x02, 0x00, 0x10, 0x00, 0x00, 0x00}));   // 16 from $021000
    EXPECT_EQ(t.all, std::string("$000010 BYTES SAVED FROM REU $021000"));
    t.run(Rig::cmd({0x01, 0x22, 0xF0, 0xFF, 0xFF, 0x00, 0x20, 0x00, 0x00, 0x00}));   // past 16 MB
    EXPECT_EQ(t.status, std::string("02,REQUEST TRUNCATED"));
    t.run(Rig::cmd({0x01, 0x03}));
    EXPECT_TRUE(fs::file_size(root + "/OUT.BIN") == 32);
    fs::remove_all(root);
}

// Mount, unmount and swap (c1541.cc) on drives A and B: by ID among the
// powered drives, ID 0 the last mounted on; the image's type is the drive's
TEST_CASE(u64_cmdif_dos_drives) {
    const std::string root = tempDir();
    ASSERT(!root.empty());
    auto blank = [&](const std::string& n, size_t size) {
        std::ofstream f(root + "/" + n, std::ios::binary);
        std::string z(size, '\0');
        f.write(z.data(), (std::streamsize)z.size());
    };
    blank("GAME1.D64", 174848);
    blank("GAME2.D64", 174848);
    blank("DISKA.D64", 174848);
    blank("DISKB.D64", 174848);
    blank("BIG.D81", 819200);
    blank("TAPE.G64", 1000);
    blank("NOTES.TXT", 10);
    Rig t;
    IecDrive a(8), b(9);
    std::string err;
    ASSERT(b.setOption("power", "off", err));
    t.uci.setOption("root", root, t.err);
    t.uci.setLinkedDevice("driveA", &a);
    t.uci.setLinkedDevice("driveB", &b);
    t.run(Rig::cmd({0x01, 0x11}, "/Usb0"));
    t.run(Rig::cmd({0x01, 0x23, 9}, "GAME1.D64"));       // B is off
    EXPECT_EQ(t.status, std::string("90,DRIVE NOT PRESENT"));
    t.run(Rig::cmd({0x01, 0x23, 8}, "GAME1.D64"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    EXPECT_TRUE(a.imageMounted());
    EXPECT_TRUE(a.getMountedDiskPath(8).find("GAME1.D64") != std::string::npos);
    t.run(Rig::cmd({0x01, 0x23, 8}, "NONE.D64"));
    EXPECT_EQ(t.status, std::string("82,FILE NOT FOUND"));
    t.run(Rig::cmd({0x01, 0x23, 8}, "NOTES.TXT"));
    EXPECT_EQ(t.status, std::string("89,NOT A DISK IMAGE"));
    t.run(Rig::cmd({0x01, 0x23, 8}, "TAPE.G64"));
    EXPECT_EQ(t.status, std::string("91,INCOMPATIBLE IMAGE"));
    // Swap: the next of the set, then round to 1 again
    t.run(Rig::cmd({0x01, 0x25, 0}));
    EXPECT_TRUE(a.getMountedDiskPath(8).find("GAME2.D64") != std::string::npos);
    t.run(Rig::cmd({0x01, 0x25, 8}));
    EXPECT_TRUE(a.getMountedDiskPath(8).find("GAME1.D64") != std::string::npos);
    // The firmware's quirk: from B it never comes back to A
    ASSERT(b.setOption("power", "on", err));
    t.run(Rig::cmd({0x01, 0x23, 9}, "diskb.d64"));
    t.run(Rig::cmd({0x01, 0x25, 0}));                     // ID 0: B, the last mounted on
    EXPECT_TRUE(b.getMountedDiskPath(9).find("DISKB.D64") != std::string::npos);
    // A D81 makes the drive a 1581; unmount
    t.run(Rig::cmd({0x01, 0x23, 9}, "BIG.D81"));
    EXPECT_EQ(b.driveType(), 1581);
    t.run(Rig::cmd({0x01, 0x24, 9}));
    EXPECT_EQ(t.status, std::string("00,OK"));
    EXPECT_TRUE(!b.imageMounted());
    fs::remove_all(root);
}

// A true 1541 (mode true) takes D64 and G64; D81 is no image for it
TEST_CASE(u64_cmdif_dos_true_drive) {
    IecDrive a(8);
    std::string err;
    if (!a.setOption("mode", "true", err)) { printf("  (skipped: %s)\n", err.c_str()); return; }
    const std::string root = tempDir();
    ASSERT(!root.empty());
    {
        std::ofstream f(root + "/BIG.D81", std::ios::binary);
        std::string z(819200, '\0');
        f.write(z.data(), (std::streamsize)z.size());
    }
    {
        // A G64 with no tracks: the signature, version, 84 half-tracks, size
        std::ofstream f(root + "/COPY.G64", std::ios::binary);
        std::string g("GCR-1541");
        g += '\0'; g += (char)84; g += (char)0xF8; g += (char)0x1E;
        g += std::string(84 * 8, '\0');
        f.write(g.data(), (std::streamsize)g.size());
    }
    Rig t;
    t.uci.setOption("root", root, t.err);
    t.uci.setLinkedDevice("driveA", &a);
    t.run(Rig::cmd({0x01, 0x11}, "/Usb0"));
    // A true drive takes any of them, becoming the model the image needs
    t.run(Rig::cmd({0x01, 0x23, 8}, "BIG.D81"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    EXPECT_EQ(a.driveType(), 1581);
    EXPECT_TRUE(a.getMountedDiskPath(8).find("BIG.D81") != std::string::npos);
    t.run(Rig::cmd({0x01, 0x23, 8}, "COPY.G64"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    EXPECT_EQ(a.driveType(), 1541);
    EXPECT_TRUE(a.imageMounted());
    EXPECT_TRUE(a.getMountedDiskPath(8).find("COPY.G64") != std::string::npos);
    fs::remove_all(root);
}

namespace {
// An empty, formatted D64: "TESTDISK", ID "AB", every sector free but the
// BAM and the first directory block
void blankD64(const std::string& path) {
    std::vector<uint8_t> d(174848, 0);
    auto spt = [](int t) { return t <= 17 ? 21 : t <= 24 ? 19 : t <= 30 ? 18 : 17; };
    auto at = [&](int t, int s) { size_t o = 0; for (int k = 1; k < t; ++k) o += (size_t)spt(k) * 256; return o + (size_t)s * 256; };
    uint8_t* bam = &d[at(18, 0)];
    bam[0] = 18; bam[1] = 1; bam[2] = 'A';
    for (int t = 1; t <= 35; ++t) {
        uint8_t* e = &bam[4 * t];
        uint32_t bits = (1u << spt(t)) - 1;
        if (t == 18) bits &= ~3u;
        e[0] = 0;
        for (int s = 0; s < spt(t); ++s) e[0] += (bits >> s) & 1;
        e[1] = (uint8_t)bits; e[2] = (uint8_t)(bits >> 8); e[3] = (uint8_t)(bits >> 16);
    }
    for (int i = 0x90; i < 0xAB; ++i) bam[i] = 0xA0;
    memcpy(&bam[0x90], "TESTDISK", 8);
    bam[0xA2] = 'A'; bam[0xA3] = 'B'; bam[0xA5] = '2'; bam[0xA6] = 'A';
    d[at(18, 1) + 1] = 0xFF;
    std::ofstream o(path, std::ios::binary);
    o.write((const char*)d.data(), (std::streamsize)d.size());
}
}  // namespace

// The firmware's name mapping (pattern.cc, cbmname.h)
TEST_CASE(u64_cmdif_cbm_names) {
    EXPECT_EQ(cbmdir::petsciiToFat("HELLO"), std::string("HELLO"));
    EXPECT_EQ(cbmdir::petsciiToFat("A/B*C"), std::string("A{2F}B{2A}C"));
    EXPECT_EQ(cbmdir::petsciiToFat(".X"), std::string("{2E}X"));
    EXPECT_EQ(cbmdir::petsciiToFat("CON"), std::string("{}CON"));
    EXPECT_EQ(cbmdir::petsciiToFat("GAME.PRG"), std::string("GAME.PRG{}"));
    EXPECT_EQ(cbmdir::petsciiToFat(std::string("\xC1\xC2")), std::string("{C1C2}"));
    EXPECT_EQ(cbmdir::fatToPetscii("hello.prg", true), std::string("HELLO"));
    EXPECT_EQ(cbmdir::fatToPetscii("a{2F}b.seq", true), std::string("A/B"));
    EXPECT_EQ(cbmdir::fatToPetscii("{C1C2}", false), std::string("\xC1\xC2"));
    bool cut;
    EXPECT_EQ(cbmdir::typeFromName("x.seq", cut), 1);
    EXPECT_TRUE(cut);
    EXPECT_EQ(cbmdir::typeFromName("x.txt", cut), 2);
    EXPECT_TRUE(!cut);
    EXPECT_TRUE(cbmdir::patternMatch("hel*", "HELLO.prg"));
    EXPECT_TRUE(cbmdir::patternMatch("h?llo.prg", "HELLO.prg"));
    EXPECT_TRUE(!cbmdir::patternMatch("hello", "HELLO.prg"));
}

// Disk images as directories (filesystem_d64.cc): into one, its listing
// (the volume first), files written, read, stat'd, renamed, copied and
// deleted, the image itself changed as CBM DOS would
TEST_CASE(u64_cmdif_dos_disk_images) {
    const std::string root = tempDir();
    ASSERT(!root.empty());
    blankD64(root + "/WORK.D64");
    {
        std::ofstream f(root + "/NOTE.SEQ", std::ios::binary);
        f << "HI THERE";
    }
    Rig t;
    t.uci.setOption("root", root, t.err);
    t.run(Rig::cmd({0x01, 0x11}, "/Usb0/work.d64"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    t.run(Rig::cmd({0x01, 0x12}));
    EXPECT_EQ(t.all, std::string("/Usb0/work.d64/"));
    t.run(Rig::cmd({0x01, 0x13}));
    t.run(Rig::cmd({0x01, 0x14}));
    // The volume: AM_VOL and 24 bytes from the disk's name (padding, ID, DOS type)
    std::string vol = "\x08" "TESTDISK";
    vol += std::string(8, '\xA0') + "\xA0\xA0" "AB" "\xA0" "2A" "\xA0";        // $90-$A7
    EXPECT_EQ(t.all, vol);
    // A new PRG: its bytes go into the image on close
    t.run(Rig::cmd({0x01, 0x02, 0x06}, "hello.prg"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    std::string payload = std::string("\x01\x08", 2);
    for (int i = 0; i < 600; ++i) payload += (char)(i * 7);
    t.run(Rig::cmd({0x01, 0x05, 0, 0}, payload));
    t.run(Rig::cmd({0x01, 0x03}));
    EXPECT_EQ(t.status, std::string("00,OK"));
    {
        D64Parser d;
        ASSERT(d.open(root + "/WORK.D64"));
        std::vector<uint8_t> got;
        ASSERT(d.readFile("HELLO", got));
        EXPECT_TRUE(std::string(got.begin(), got.end()) == payload);
    }
    // Listed with no extension, its size in blocks of 254
    t.run(Rig::cmd({0x01, 0x13}));
    t.run(Rig::cmd({0x01, 0x14}));
    EXPECT_TRUE(t.all.size() > vol.size());
    EXPECT_EQ(t.all.substr(vol.size()), std::string("\x00HELLO", 6));
    t.run(Rig::cmd({0x01, 0x08}, "HELLO.PRG"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    EXPECT_EQ((uint8_t)t.all[0] | (uint8_t)t.all[1] << 8, 3 * 254);
    EXPECT_EQ(t.all.substr(8, 3), std::string("PRG"));
    EXPECT_EQ(t.all.substr(12), std::string("HELLO"));
    t.run(Rig::cmd({0x01, 0x08}, "HELLO"));                  // the extension is part of the name
    EXPECT_EQ(t.status, std::string("82,FILE NOT FOUND"));
    // Read back, by a pattern, with a seek
    t.run(Rig::cmd({0x01, 0x02, 0x01}, "hel*"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    t.run(Rig::cmd({0x01, 0x04, 0x00, 0x04}));
    EXPECT_EQ(t.all, payload);
    t.run(Rig::cmd({0x01, 0x06, 0x02, 0, 0, 0}));
    t.run(Rig::cmd({0x01, 0x04, 0x03, 0x00}));
    EXPECT_EQ(t.all, payload.substr(2, 3));
    t.run(Rig::cmd({0x01, 0x07}));                          // file info: the entry
    EXPECT_EQ(t.all.substr(12), std::string("HELLO"));
    t.run(Rig::cmd({0x01, 0x03}));
    t.run(Rig::cmd({0x01, 0x02, 0x06}, "HELLO.PRG"));        // create new: it exists
    EXPECT_EQ(t.status, std::string("FILE EXISTS"));
    t.run(Rig::cmd({0x01, 0x02, 0x06}, "DATA.REL"));         // REL files aren't created here
    EXPECT_EQ(t.status, std::string("ACCESS DENIED"));
    t.run(Rig::cmd({0x01, 0x16}, "SUB"));
    EXPECT_EQ(t.status, std::string("ACCESS DENIED"));
    // Copy out to the volume and in from it; rename and delete in the image
    t.run(Rig::cmd({0x01, 0x0B}, std::string("HELLO.PRG") + '\0' + "/Usb0"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    EXPECT_TRUE(fs::file_size(root + "/HELLO.prg") == payload.size());   // generate_fat_name
    t.run(Rig::cmd({0x01, 0x0B}, std::string("/Usb0/NOTE.SEQ") + '\0' + "/Usb0/WORK.D64"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    t.run(Rig::cmd({0x01, 0x02, 0x01}, "note.seq"));
    t.run(Rig::cmd({0x01, 0x04, 0x20, 0x00}));
    EXPECT_EQ(t.all, std::string("HI THERE"));
    t.run(Rig::cmd({0x01, 0x03}));
    t.run(Rig::cmd({0x01, 0x0A}, std::string("NOTE.SEQ") + '\0' + "MEMO.SEQ"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    t.run(Rig::cmd({0x01, 0x08}, "MEMO.SEQ"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    t.run(Rig::cmd({0x01, 0x09}, "HELLO.PRG"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    t.run(Rig::cmd({0x01, 0x13}));
    t.run(Rig::cmd({0x01, 0x14}));
    EXPECT_EQ(t.all.substr(vol.size()), std::string("\x00MEMO", 5));
    // Out of the image again; a read-only image refuses writes
    t.run(Rig::cmd({0x01, 0x11}, ".."));
    t.run(Rig::cmd({0x01, 0x12}));
    EXPECT_EQ(t.all, std::string("/Usb0/"));
    fs::permissions(root + "/WORK.D64", fs::perms::owner_read, fs::perm_options::replace);
    if (access((root + "/WORK.D64").c_str(), W_OK) != 0) {     // (root ignores it)
        t.run(Rig::cmd({0x01, 0x02, 0x06}, "WORK.D64/NEW.PRG"));
        EXPECT_EQ(t.status, std::string("WRITE PROTECTED"));
    }
    fs::permissions(root + "/WORK.D64", fs::perms::owner_all, fs::perm_options::replace);
    fs::remove_all(root);
}

// A real disk (tests/resources/1541-demo.d64): the volume, then every file
// reading as many bytes as its blocks hold; "COPY/ALL" as COPY{2F}ALL.prg
TEST_CASE(u64_cmdif_dos_real_image) {
    auto disk = cbmdir::open("tests/resources/1541-demo.d64");
    ASSERT(disk != nullptr);
    const auto l = cbmdir::list(*disk);
    ASSERT(l.size() == 16);
    EXPECT_EQ(l[0].attrib, 0x08);
    EXPECT_EQ(cbmdir::fatName(l[6]), std::string("COPY{2F}ALL.prg"));
    for (size_t i = 1; i < l.size(); ++i) {
        const size_t n = cbmdir::read(*disk, l[i]).size(), blocks = l[i].size / 254;
        EXPECT_TRUE(n > (blocks - 1) * 254 && n <= blocks * 254);
    }
}
