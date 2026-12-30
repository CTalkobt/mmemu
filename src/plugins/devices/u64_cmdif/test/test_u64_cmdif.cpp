#include "test_harness.h"
#include "plugins/devices/u64_cmdif/main/u64_cmdif.h"
#include "plugins/devices/reu/main/reu.h"
#include "plugins/devices/iec_drive/main/iec_drive.h"
#include "plugins/devices/u64_cmdif/main/cbm_image_dir.h"
#include "plugins/devices/u64_cmdif/main/http_target.h"
#include "plugins/cbm-loader/main/d64_parser.h"
#include "libdevices/main/simple_signal_line.h"
#include "libmem/main/memory_bus.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <atomic>
#include <mutex>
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
    // A deferred command (the network target): Command Busy until it is done
    void waitIdle() {
        for (int i = 0; i < 5000 && (r(0xDF1C) & 0x30) == 0x10; ++i) usleep(1000);
    }
    void run(const std::vector<uint8_t>& cmd) {
        push(cmd);
        waitIdle();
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
    EXPECT_EQ(t.r(0xDF1B), 31);                             // no Software IEC drive (KERNAL_DEVICE_NONE)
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
    t.run(Rig::cmd({0x0E, 0x01}));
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

// The network target (target 3, network_target.cc) on the host's loopback
namespace {
std::vector<uint8_t> netCmd(uint8_t op, std::initializer_list<uint8_t> args, const std::string& tail = "") {
    std::vector<uint8_t> v{0x03, op};
    v.insert(v.end(), args);
    v.insert(v.end(), tail.begin(), tail.end());
    return v;
}
int boundSocket(int type, uint16_t* port) {
    const int fd = socket(AF_INET, type, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(fd, (sockaddr*)&a, sizeof a);
    socklen_t len = sizeof a;
    getsockname(fd, (sockaddr*)&a, &len);
    *port = ntohs(a.sin_port);
    return fd;
}
void sendUdp(int fd, uint16_t port, const std::string& s) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    sendto(fd, s.data(), s.size(), 0, (sockaddr*)&a, sizeof a);
}
std::string recvAll(int fd, size_t n, uint16_t* fromPort = nullptr) {
    std::string out;
    while (out.size() < n) {
        pollfd p{fd, POLLIN, 0};
        if (poll(&p, 1, 2000) <= 0) break;
        char buf[4096];
        sockaddr_in a{};
        socklen_t len = sizeof a;
        const ssize_t k = recvfrom(fd, buf, sizeof buf, 0, (sockaddr*)&a, &len);
        if (k <= 0) break;
        if (fromPort) *fromPort = ntohs(a.sin_port);
        out.append(buf, (size_t)k);
    }
    return out;
}
uint8_t lo(int v) { return (uint8_t)(v & 0xFF); }
uint8_t hi(int v) { return (uint8_t)((v >> 8) & 0xFF); }
// A read until data came (the loopback is quick, but not instant)
void readUntil(Rig& t, uint8_t handle, int length) {
    for (int i = 0; i < 200; ++i) {
        t.run(netCmd(0x10, {handle, lo(length), hi(length)}));
        if (t.status.rfind("02,", 0) != 0) return;
        usleep(5000);
    }
}
}  // namespace

TEST_CASE(u64_cmdif_network_identity) {
    Rig t;
    t.run(netCmd(0x01, {}));
    EXPECT_EQ(t.all, std::string("ULTIMATE-II NETWORK INTERFACE V1.0"));
    // Off by default: no interface, no names, no route
    t.run(netCmd(0x02, {}));
    EXPECT_EQ(t.all, std::string("\x00", 1));
    t.run(netCmd(0x05, {0}));
    EXPECT_EQ(t.status, std::string("82,PARAMETER(S) OUT OF RANGE"));
    t.run(netCmd(0x07, {80, 0}, "localhost"));
    EXPECT_EQ(t.status, std::string("84,UNRESOLVED HOST"));
    t.run(netCmd(0x07, {80, 0}, "127.0.0.1"));
    EXPECT_EQ(t.status, std::string("11,ERROR ON CONNECT: 118"));
    EXPECT_TRUE(t.uci.setOption("network", "on", t.err));
    t.run(netCmd(0x02, {}));
    EXPECT_EQ(t.all, std::string("\x01", 1));
    t.run(netCmd(0x05, {}));
    EXPECT_EQ(t.status, std::string("81,INVALID PARAMS"));
    t.run(netCmd(0x05, {1}));
    EXPECT_EQ(t.status, std::string("82,PARAMETER(S) OUT OF RANGE"));
    t.run(netCmd(0x05, {0}));
    if (t.status == "00,OK") {
        EXPECT_EQ(t.all.size(), 12u);
        t.run(netCmd(0x06, {0, 10, 0, 0, 64, 255, 255, 255, 0, 10, 0, 0, 1}));
        EXPECT_EQ(t.status, std::string("00,OK"));
        t.run(netCmd(0x05, {0}));
        EXPECT_EQ(t.all, std::string("\x0A\x00\x00\x40\xFF\xFF\xFF\x00\x0A\x00\x00\x01", 12));
        t.run(netCmd(0x04, {0}));
        EXPECT_EQ(t.all.size(), 6u);
    } else {
        EXPECT_EQ(t.status, std::string("83,INTERFACE NOT AVAILABLE"));   // a host with no network
    }
    t.run(netCmd(0x55, {}));
    EXPECT_EQ(t.status, std::string("21,UNKNOWN COMMAND"));
    t.run(netCmd(0x09, {7}));
    EXPECT_EQ(t.status, std::string("12,ERROR ON CLOSE: 9"));
    // A refused connect is lwIP's ERR_RST
    uint16_t free = 0;
    close(boundSocket(SOCK_STREAM, &free));
    t.run(netCmd(0x07, {lo(free), hi(free)}, "127.0.0.1"));
    EXPECT_EQ(t.status, std::string("11,ERROR ON CONNECT: 104"));
}

TEST_CASE(u64_cmdif_network_tcp) {
    Rig t;
    t.uci.setOption("network", "on", t.err);
    uint16_t port = 0;
    const int server = boundSocket(SOCK_STREAM, &port);
    listen(server, 4);
    // OPEN: Command Busy, then the handle
    t.push(netCmd(0x07, {lo(port), hi(port)}, "127.0.0.1"));
    t.waitIdle();
    t.readPart();
    EXPECT_EQ(t.status, std::string("00,OK"));
    ASSERT(t.data.size() == 1);
    const uint8_t h = (uint8_t)t.data[0];
    t.w(0xDF1C, 0x02);
    const int peer = accept(server, nullptr, nullptr);
    // Nothing queued: FFFF and NO DATA, at once
    t.run(netCmd(0x10, {h, 0x00, 0x02}));
    EXPECT_EQ(t.all, std::string("\xFF\xFF", 2));
    EXPECT_EQ(t.status, std::string("02,NO DATA: 11"));
    // WRITE
    t.run(netCmd(0x11, {h}, "HELLO"));
    EXPECT_EQ(t.all, std::string("\x05\x00", 2));
    EXPECT_EQ(recvAll(peer, 5), std::string("HELLO"));
    // A read longer than a reply block: two blocks, the count first, the status last
    std::string big(2000, 'x');
    for (size_t i = 0; i < big.size(); ++i) big[i] = (char)('A' + i % 26);
    send(peer, big.data(), big.size(), 0);
    usleep(20000);
    t.push(netCmd(0x10, {h, lo(1472), hi(1472)}));
    t.waitIdle();
    t.readPart();
    EXPECT_EQ(t.data.size(), 895u);
    EXPECT_EQ(t.status, std::string(""));
    EXPECT_EQ(t.r(0xDF1C) & 0x30, 0x30);            // more
    std::string all = t.data;
    t.w(0xDF1C, 0x02);
    t.readPart();
    all += t.data;
    EXPECT_EQ(t.status, std::string("00,OK"));
    EXPECT_EQ(t.r(0xDF1C) & 0x30, 0x20);
    t.w(0xDF1C, 0x02);
    EXPECT_EQ(all.size(), 2u + 1472);
    EXPECT_EQ(all.substr(0, 2), std::string("\xC0\x05", 2));
    for (size_t i = 2; i < all.size(); ++i) if (all[i] != big[i - 2]) { printf("diff at %zu: %02X vs %02X, len %zu\n", i, (uint8_t)all[i], (uint8_t)big[i-2], all.size()); break; }
    EXPECT_EQ(all.substr(2), big.substr(0, 1472));
    readUntil(t, h, 1472);
    EXPECT_EQ(t.all.substr(2), big.substr(1472));
    // The peer closes: CONNECTION CLOSED, and the handle is gone
    close(peer);
    readUntil(t, h, 100);
    EXPECT_EQ(t.status, std::string("01,CONNECTION CLOSED BY HOST"));
    t.run(netCmd(0x10, {h, 100, 0}));
    EXPECT_EQ(t.status, std::string("02,NO DATA: 9"));
    // A C64 reset closes the program's sockets
    t.run(netCmd(0x07, {lo(port), hi(port)}, "127.0.0.1"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    const int peer3 = accept(server, nullptr, nullptr);
    t.uci.reset();
    EXPECT_EQ(recvAll(peer3, 1), std::string(""));  // EOF
    close(peer3);
    // The UDP commands refuse a TCP handle
    t.run(netCmd(0x07, {lo(port), hi(port)}, "127.0.0.1"));
    const uint8_t h2 = (uint8_t)t.all[0];
    t.run(netCmd(0x18, {h2, 10, 0}));
    EXPECT_EQ(t.status, std::string("81,INVALID PARAMS"));
    t.run(netCmd(0x09, {h2}));
    EXPECT_EQ(t.status, std::string("00,OK"));
    close(server);
}

TEST_CASE(u64_cmdif_network_udp) {
    Rig t;
    t.uci.setOption("network", "on", t.err);
    uint16_t p = 0, q = 0;
    const int a = boundSocket(SOCK_DGRAM, &p), b = boundSocket(SOCK_DGRAM, &q);
    // OPEN_UDP_LOCAL: the handle and the port bound
    t.run(netCmd(0x0A, {lo(p), hi(p), 0, 0}, "127.0.0.1"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    ASSERT(t.all.size() == 3);
    const uint8_t h = (uint8_t)t.all[0];
    const uint16_t local = (uint16_t)((uint8_t)t.all[1] | ((uint8_t)t.all[2] << 8));
    EXPECT_TRUE(local != 0);
    t.run(netCmd(0x11, {h}, "PING"));
    EXPECT_EQ(t.all, std::string("\x04\x00", 2));
    uint16_t from = 0;
    EXPECT_EQ(recvAll(a, 4, &from), std::string("PING"));
    EXPECT_EQ(from, local);
    sendUdp(a, local, "PONG");
    readUntil(t, h, 100);
    EXPECT_EQ(t.all, std::string("\x04\x00PONG", 6));
    // A datagram longer than the read: the rest is gone, and the status says so
    sendUdp(a, local, "0123456789");
    readUntil(t, h, 4);
    EXPECT_EQ(t.all, std::string("\x04\x00" "0123", 6));
    EXPECT_EQ(t.status, std::string("04,DATAGRAM TRUNCATED: 10"));
    // The connected socket takes only its peer's datagrams
    sendUdp(b, local, "NOPE");
    usleep(20000);
    t.run(netCmd(0x10, {h, 100, 0}));
    EXPECT_EQ(t.status, std::string("02,NO DATA: 11"));
    // RECV_FROM: the count, the source, the data
    sendUdp(a, local, "XY");
    for (int i = 0; i < 200; ++i) {
        t.run(netCmd(0x18, {h, 100, 0}));
        if (t.status == "00,OK") break;
        usleep(5000);
    }
    EXPECT_EQ(t.all, std::string("\x02\x00\x7F\x00\x00\x01", 6) + (char)lo(p) + (char)hi(p) + "XY");
    // SEND_TO another address; the peer stays
    t.run(netCmd(0x17, {h, 127, 0, 0, 1, lo(q), hi(q)}, "TO-B"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    EXPECT_EQ(recvAll(b, 4), std::string("TO-B"));
    t.run(netCmd(0x17, {h, 0, 0, 0, 0, lo(q), hi(q)}, "X"));
    EXPECT_EQ(t.status, std::string("82,PARAMETER(S) OUT OF RANGE"));
    // SET_PEER none: any source, WRITE refused (EDESTADDRREQ = 121 in newlib)
    t.run(netCmd(0x19, {h, 0, 0, 0, 0, 0, 0}));
    EXPECT_EQ(t.status, std::string("00,OK"));
    EXPECT_EQ(t.all, std::string(1, (char)h) + (char)lo(local) + (char)hi(local));
    t.run(netCmd(0x11, {h}, "X"));
    EXPECT_EQ(t.all, std::string("\xFF\xFF", 2));
    EXPECT_EQ(t.status, std::string("12,SEND ERROR: 121"));
    sendUdp(b, local, "ANY");
    readUntil(t, h, 100);
    EXPECT_EQ(t.all, std::string("\x03\x00" "ANY", 5));
    t.run(netCmd(0x19, {h, 127, 0, 0, 1, 0, 0}));
    EXPECT_EQ(t.status, std::string("82,PARAMETER(S) OUT OF RANGE"));
    t.run(netCmd(0x09, {h}));
    // OPEN_UDP_LOCAL's refusals
    t.run(netCmd(0x0A, {0, 0, 0, 0}, "127.0.0.1"));
    EXPECT_EQ(t.status, std::string("82,PARAMETER(S) OUT OF RANGE"));
    t.run(netCmd(0x0A, {lo(p), hi(p), 64, 0}, "127.0.0.1"));
    EXPECT_EQ(t.status, std::string("89,PORT IN USE"));
    t.run(netCmd(0x0A, {lo(p), hi(p), lo(q), hi(q)}, "127.0.0.1"));
    EXPECT_EQ(t.status, std::string("89,PORT IN USE"));
    t.run(netCmd(0x0A, {lo(p), hi(p), 0, 0}));
    EXPECT_EQ(t.status, std::string("81,INVALID PARAMS"));
    // 0.0.0.0: receives from any address with the given source port, sends nothing
    t.run(netCmd(0x0A, {lo(p), hi(p), 0, 0}, std::string("0.0.0.0\0", 8)));
    EXPECT_EQ(t.status, std::string("00,OK"));
    const uint8_t r0 = (uint8_t)t.all[0];
    const uint16_t l0 = (uint16_t)((uint8_t)t.all[1] | ((uint8_t)t.all[2] << 8));
    sendUdp(b, l0, "WRONG");
    sendUdp(a, l0, "RIGHT");
    readUntil(t, r0, 100);
    EXPECT_EQ(t.all, std::string("\x05\x00RIGHT", 7));
    t.run(netCmd(0x11, {r0}, "X"));
    EXPECT_EQ(t.status, std::string("12,SEND ERROR: 121"));
    t.run(netCmd(0x09, {r0}));
    EXPECT_EQ(t.status, std::string("00,OK"));
    close(a);
    close(b);
}

// The Software IEC target (target 5, softiec_target.cc) on an IecDrive
// serving a host folder, with the C64's RAM behind the DMA bus
TEST_CASE(u64_cmdif_softiec) {
    Rig t;
    const std::string root = tempDir();
    ASSERT(!root.empty());
    IecDrive soft(11);
    FlatMemoryBus mem("system", 16);
    t.uci.setDmaBus(&mem);
    t.uci.setLinkedDevice("softiec", &soft);
    ASSERT(soft.mountDisk(11, root));
    {
        std::ofstream f(root + "/HELLO.PRG", std::ios::binary);
        f << std::string("\x01\x08" "ABCDEF", 8);
        std::ofstream g(root + "/DATA.SEQ", std::ios::binary);
        for (int i = 0; i < 300; ++i) g.put((char)i);
    }
    auto sic = [](uint8_t op, std::initializer_list<uint8_t> args, const std::string& tail = "") {
        std::vector<uint8_t> v{0x05, op};
        v.insert(v.end(), args);
        v.insert(v.end(), tail.begin(), tail.end());
        return v;
    };
    // UCI only by default: the target serves it; $DF1B has its number
    EXPECT_EQ(t.r(0xDF1B), 11);
    EXPECT_TRUE(!soft.powered());                           // not on the bus
    t.run(sic(0x01, {}));
    EXPECT_EQ(t.all, std::string("SOFTWARE IEC TARGET V1.0"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    EXPECT_TRUE(t.uci.setOption("softiec", "off", t.err));
    EXPECT_EQ(t.r(0xDF1B), 31);
    t.run(sic(0x01, {}));
    EXPECT_EQ(t.status, std::string("\x05", 1));            // the drive isn't there
    EXPECT_TRUE(t.uci.setOption("softiec", "on", t.err));
    EXPECT_TRUE(soft.powered());
    EXPECT_TRUE(t.uci.setOption("softiec", "uci", t.err));

    // LOAD: the file's address, then the rest into RAM; the end address
    t.run(sic(0x10, {1, 0, 0, 0, 0, 0}, "HELLO"));
    EXPECT_EQ(t.all, std::string("\x01\x08", 2));
    EXPECT_EQ(t.status, std::string("\x00", 1));
    t.run(sic(0x11, {1, 0}));
    EXPECT_EQ(t.status, std::string("\x00\x07\x08", 3));
    EXPECT_EQ(mem.read8(0x0801), 'A');
    EXPECT_EQ(mem.read8(0x0806), 'F');
    // LOAD ...,8,0: at the address given
    t.run(sic(0x10, {0, 0, 0x00, 0xC0, 0, 0}, "HELLO"));
    EXPECT_EQ(t.all, std::string("\x01\x08", 2));           // still the file's own
    t.run(sic(0x11, {0, 0}));
    EXPECT_EQ(t.status, std::string("\x00\x06\xC0", 3));
    EXPECT_EQ(mem.read8(0xC000), 'A');
    // VERIFY
    t.run(sic(0x10, {1, 1, 0, 0, 0, 0}, "HELLO"));
    t.run(sic(0x11, {1, 1}));
    EXPECT_EQ(t.status, std::string("\x00", 1));
    mem.write8(0x0803, 'x');
    t.run(sic(0x10, {1, 1, 0, 0, 0, 0}, "HELLO"));
    t.run(sic(0x11, {1, 1}));
    EXPECT_EQ(t.status, std::string("\x80", 1));
    t.run(sic(0x10, {1, 0, 0, 0, 0, 0}, "NOPE"));
    EXPECT_EQ(t.status, std::string("\x01", 1));

    // SAVE: the address, then the memory; a second SAVE without @ fails
    for (int i = 0; i < 4; ++i) mem.write8((uint32_t)(0x1000 + i), (uint8_t)(i + 1));
    t.run(sic(0x12, {0, 1, 0x00, 0x10, 0x04, 0x10}, "OUT.PRG"));
    EXPECT_EQ(t.status, std::string("\x00", 1));
    {
        std::ifstream f(root + "/OUT.PRG", std::ios::binary);
        std::string got((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        EXPECT_EQ(got, std::string("\x00\x10\x01\x02\x03\x04", 6));
    }
    t.run(sic(0x12, {0, 1, 0x00, 0x10, 0x04, 0x10}, "OUT.PRG"));
    EXPECT_EQ(t.status, std::string("\x02", 1));

    // CHKIN: 32 bytes first; an abort after 10 leaves the rest for the next CHKIN
    t.run(sic(0x13, {2, 0}, "DATA.SEQ"));
    EXPECT_EQ(t.status, std::string(""));
    t.push(sic(0x15, {2}));
    EXPECT_EQ(t.r(0xDF1C) & 0x30, 0x30);                    // more to come
    std::string got;
    for (int i = 0; i < 10; ++i) got += (char)t.r(0xDF1E);
    t.w(0xDF1C, 0x04);                                      // abort: 10 taken
    EXPECT_EQ(t.r(0xDF1C) & 0x30, 0x00);
    t.push(sic(0x15, {2}));
    t.readPart();
    EXPECT_EQ(t.data.size(), 32u);
    EXPECT_EQ((uint8_t)t.data[0], 10);                      // byte 10 next
    EXPECT_EQ(t.status, std::string(""));
    t.w(0xDF1C, 0x02);                                      // accepted: the next 256
    t.readPart();
    EXPECT_EQ(t.data.size(), 256u);
    EXPECT_EQ((uint8_t)t.data[0], 42);
    EXPECT_EQ(t.status, std::string("\x00", 1));
    t.w(0xDF1C, 0x02);
    t.readPart();                                           // the last 2 (298, 299)
    EXPECT_EQ(t.data, std::string("\x2A\x2B", 2));
    EXPECT_EQ(t.r(0xDF1C) & 0x30, 0x20);                    // the last part
    t.w(0xDF1C, 0x04);                                      // ended by an abort, all taken
    t.run(sic(0x14, {2}));
    EXPECT_EQ(t.status, std::string("00,OK"));

    // CHKOUT: open a SEQ for writing on 3, data, close
    t.run(sic(0x16, {0xF3, 0}, "NOTE.SEQ,S,W"));
    t.run(sic(0x16, {3, 0}, "HI THERE"));
    EXPECT_EQ(t.status, std::string("00,OK"));
    t.run(sic(0x16, {0xE3, 0}));
    {
        std::ifstream f(root + "/NOTE.SEQ", std::ios::binary);
        std::string note((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        EXPECT_EQ(note, std::string("HI THERE"));
    }
    // The command channel: a scratch, then its status by CHKIN 15
    t.run(sic(0x16, {15, 0}, "S:NOTE.SEQ"));
    t.push(sic(0x15, {15}));
    t.readPart();
    EXPECT_EQ(t.data.substr(0, 3), std::string("01,"));      // FILES SCRATCHED
    t.w(0xDF1C, 0x04);
    EXPECT_TRUE(!fs::exists(root + "/NOTE.SEQ"));
    // Not modelled: the partition and name commands
    t.run(sic(0x20, {3}, "GAMES:/Usb0/games"));
    EXPECT_EQ(t.status, std::string("\x04", 1));
    fs::remove_all(root);
}

// The HTTP target (http_target.cc, doc/uci_http_target): handles, the body
// builder and its paths, then exchanges with a server on the loopback
namespace {
std::vector<uint8_t> httpCmd(uint8_t op, std::initializer_list<uint8_t> args, const std::string& tail = "") {
    std::vector<uint8_t> v{0x06, op};
    v.insert(v.end(), args);
    v.insert(v.end(), tail.begin(), tail.end());
    return v;
}
// A key or value with its length byte first
std::string lv(const std::string& s) { return std::string(1, (char)s.size()) + s; }

// Answers each connection with the next canned response, keeping the requests
struct HttpServer {
    int fd = -1;
    uint16_t port = 0;
    std::vector<std::string> responses;
    std::vector<std::string> requests;
    int delayMs = 0;
    std::thread th;
    std::atomic<bool> stop{false};
    std::mutex mx;
    HttpServer() {
        fd = boundSocket(SOCK_STREAM, &port);
        listen(fd, 8);
    }
    void start() { th = std::thread([this] { serve(); }); }
    void serve() {
        for (size_t n = 0; !stop; ) {
            pollfd p{fd, POLLIN, 0};
            if (poll(&p, 1, 50) <= 0) continue;
            const int c = accept(fd, nullptr, nullptr);
            if (c < 0) continue;
            std::string req;
            char buf[4096];
            size_t want = std::string::npos;
            while (!stop) {
                const size_t end = req.find("\r\n\r\n");
                if (end != std::string::npos && want == std::string::npos) {
                    want = end + 4;
                    const size_t cl = req.find("Content-Length: ");
                    if (cl != std::string::npos && cl < end) want += (size_t)atoi(req.c_str() + cl + 16);
                }
                if (want != std::string::npos && req.size() >= want) break;
                pollfd q{c, POLLIN, 0};
                if (poll(&q, 1, 2000) <= 0) break;
                const ssize_t k = recv(c, buf, sizeof buf, 0);
                if (k <= 0) break;
                req.append(buf, (size_t)k);
            }
            std::string resp;
            {
                std::lock_guard<std::mutex> l(mx);
                requests.push_back(req);
                resp = n < responses.size() ? responses[n] : "";
                ++n;
            }
            for (int i = 0; i < delayMs / 10 && !stop; ++i) usleep(10000);
            send(c, resp.data(), resp.size(), MSG_NOSIGNAL);
            close(c);
        }
    }
    std::string request(size_t i) {
        std::lock_guard<std::mutex> l(mx);
        return i < requests.size() ? requests[i] : "";
    }
    ~HttpServer() {
        stop = true;
        if (th.joinable()) th.join();
        close(fd);
    }
};
}  // namespace

TEST_CASE(u64_cmdif_http_builder) {
    Rig t;
    t.run(httpCmd(0x01, {}));
    EXPECT_EQ(t.all, std::string("ULTIMATE HTTP TARGET V1.0"));
    EXPECT_EQ(t.status, std::string("000 OK"));
    // A header from a URL: the host (without its port) becomes the Host line
    t.run(httpCmd(0x11, {0x03}, "http://example.com:8080/api/v1"));
    EXPECT_EQ(t.status, std::string("000 OK"));
    EXPECT_EQ(t.all, std::string("\x00", 1));
    t.run(httpCmd(0x15, {0x00, 0x00}));
    EXPECT_EQ(t.all, std::string("Host: example.com\r"));
    t.run(httpCmd(0x13, {0x00}, "Accept: application/json"));
    EXPECT_EQ(t.status, std::string("000 OK"));
    t.run(httpCmd(0x14, {0x00}, "accept"));         // keys compare without case
    EXPECT_EQ(t.all, std::string("application/json"));
    t.run(httpCmd(0x13, {0x00}, "ACCEPT: text/plain"));   // replaces it in place
    t.run(httpCmd(0x15, {0x00, 0x02}));
    EXPECT_EQ(t.all, std::string("Accept: text/plain\r"));
    t.run(httpCmd(0x15, {0x00, 0x03}));
    EXPECT_EQ(t.status, std::string("400 INDEX OUT OF BOUNDS"));
    t.run(httpCmd(0x14, {0x00}, "Cookie"));
    EXPECT_EQ(t.status, std::string("404 KEY NOT PRESENT"));
    t.run(httpCmd(0x13, {0x00}, "NoColonHere"));
    EXPECT_EQ(t.status, std::string("500 BAD FORMAT"));
    t.run(httpCmd(0x11, {0x0A}, "example.com"));    // verbs are 1-9
    EXPECT_EQ(t.status, std::string("400 BAD COMMAND"));
    t.run(httpCmd(0x14, {0x07}, "Host"));           // a free handle
    EXPECT_EQ(t.status, std::string("400 BAD COMMAND"));

    // A JSON object body, built as the document's examples build it
    t.run(httpCmd(0x21, {0x05}));
    EXPECT_EQ(t.status, std::string("500 BAD FORMAT"));
    t.run(httpCmd(0x21, {0x02}));
    ASSERT(t.all.size() == 1);
    const uint8_t b = (uint8_t)t.all[0];
    t.run(httpCmd(0x23, {b}, lv("width") + std::string("\xF4\x01", 2)));
    EXPECT_EQ(t.status, std::string("000 OK"));
    t.run(httpCmd(0x24, {b}, lv("visible") + "\x01"));
    t.run(httpCmd(0x25, {b}, lv("title") + lv("Commodore Intl")));
    t.run(httpCmd(0x26, {b}, lv("user")));
    t.run(httpCmd(0x27, {b}, lv("cars")));
    for (const char* car : {"Opel", "Renault", "Toyota"}) t.run(httpCmd(0x25, {b}, lv("") + lv(car)));
    t.run(httpCmd(0x23, {b}, lv("neg") + "\xFF"));  // one byte, signed
    t.run(httpCmd(0x28, {b}));
    t.run(httpCmd(0x28, {b}));
    t.run(httpCmd(0x28, {b}));                      // at the root already: no error
    EXPECT_EQ(t.status, std::string("000 OK"));
    t.run(httpCmd(0x2A, {b}, "width"));
    EXPECT_EQ(t.all, std::string("\x01\xF4\x01\x00\x00", 5));
    t.run(httpCmd(0x2A, {b}, "user/cars%2"));
    EXPECT_EQ(t.all, std::string("\x03\x06Toyota"));
    t.run(httpCmd(0x2A, {b}, "user/cars[0]"));
    EXPECT_EQ(t.all, std::string("\x03\x04Opel"));
    t.run(httpCmd(0x2A, {b}, "user/cars%3"));       // the list's -1 went in at the end
    EXPECT_EQ(t.all, std::string("\x01\xFF\xFF\xFF\xFF", 5));
    t.run(httpCmd(0x2A, {b}, "user/cars%9"));
    EXPECT_EQ(t.status, std::string("400 BAD FORMAT: INDEX 9 OUT OF BOUNDS"));
    t.run(httpCmd(0x2A, {b}, "visible"));
    EXPECT_EQ(t.all, std::string("\x02\x01", 2));
    t.run(httpCmd(0x2A, {b}, "nope"));
    EXPECT_EQ(t.status, std::string("400 BAD FORMAT: ELEMENT nope NOT FOUND"));
    t.run(httpCmd(0x2A, {b}, "user/"));
    EXPECT_EQ(t.status, std::string("400 BAD FORMAT: EMPTY SEARCH STRING"));
    t.run(httpCmd(0x2A, {b}, "user"));              // an object: a count, then name and value pairs
    EXPECT_EQ(t.all, std::string("\x04\x01\x04" "cars" "\x05\x04\x03\x04Opel\x03\x07Renault\x03\x06Toyota\x01\xFF\xFF\xFF\xFF", 37));
    // REMOVE and MOVE
    t.run(httpCmd(0x29, {b}, "user/cars%3"));
    EXPECT_EQ(t.status, std::string("000 OK"));
    t.run(httpCmd(0x2B, {b}, "user"));
    t.run(httpCmd(0x25, {b}, lv("name") + lv("Peri")));
    t.run(httpCmd(0x2A, {b}, "user/name"));
    EXPECT_EQ(t.all, std::string("\x03\x04Peri"));
    // BODY_ADD: encoded values into the current level; the same name replaces
    t.run(httpCmd(0x2D, {b}, lv("name") + std::string("\x03", 1) + lv("Bart") + lv("id") + std::string("\x01\x2A\x00\x00\x00", 5)));
    EXPECT_EQ(t.status, std::string("000 OK"));
    t.run(httpCmd(0x2A, {b}, "user"));
    EXPECT_EQ(t.all.substr(0, 2), std::string("\x04\x03", 2));
    t.run(httpCmd(0x2A, {b}, "user/name"));
    EXPECT_EQ(t.all, std::string("\x03\x04" "Bart"));
    t.run(httpCmd(0x2A, {b}, "user/id"));
    EXPECT_EQ(t.all, std::string("\x01\x2A\x00\x00\x00", 5));
    t.run(httpCmd(0x2D, {b}, lv("x") + "\x09"));
    EXPECT_EQ(t.status, std::string("400 BAD FORMAT: UNKNOWN DATA TYPE"));
    t.run(httpCmd(0x2D, {b}, lv("x") + "\x01\x01"));
    EXPECT_EQ(t.status, std::string("400 BAD FORMAT: INTEGER OUT OF BOUNDS"));
    // A free handle: BAD REQUEST for the path commands, BAD COMMAND for the rest
    t.run(httpCmd(0x2A, {9}, "width"));
    EXPECT_EQ(t.status, std::string("400 BAD REQUEST"));
    t.run(httpCmd(0x23, {9}, lv("a") + "\x01"));
    EXPECT_EQ(t.status, std::string("400 BAD COMMAND"));
    // A binary body takes bytes, and nothing else
    t.run(httpCmd(0x21, {0x01}));
    const uint8_t bin = (uint8_t)t.all[0];
    t.run(httpCmd(0x2C, {bin}, std::string("\x00\x01\x02", 3)));
    EXPECT_EQ(t.status, std::string("000 OK"));
    t.run(httpCmd(0x23, {bin}, lv("a") + "\x01"));
    EXPECT_EQ(t.status, std::string("500 BAD FORMAT"));
    t.run(httpCmd(0x2C, {b}, "xyz"));
    EXPECT_EQ(t.status, std::string("400 BAD REQUEST"));
    // 16 header slots
    for (int i = 1; i < 16; ++i) t.run(httpCmd(0x11, {0x01}, "example.com"));
    EXPECT_EQ(t.status, std::string("000 OK"));
    t.run(httpCmd(0x11, {0x01}, "example.com"));
    EXPECT_EQ(t.status, std::string("507 NO HEADER SLOT"));
    // Off, the network isn't reached
    t.run(httpCmd(0x31, {0x00, b}));
    EXPECT_EQ(t.status, std::string("503 SERVICE UNAVAILABLE"));
    // FREE_ALL, and a C64 reset, free every handle
    t.run(httpCmd(0x10, {}));
    t.run(httpCmd(0x14, {0x00}, "Host"));
    EXPECT_EQ(t.status, std::string("400 BAD COMMAND"));
    t.run(httpCmd(0x21, {0x02}));
    EXPECT_EQ(t.all, std::string("\x00", 1));
    t.uci.reset();
    t.run(httpCmd(0x2A, {0x00}, ""));
    EXPECT_EQ(t.status, std::string("400 BAD REQUEST"));
}

TEST_CASE(u64_cmdif_http_exchange) {
    Rig t;
    t.uci.setOption("network", "on", t.err);
    HttpServer s;
    const std::string json = "{\"user\":{\"name\":\"Peri\",\"cars\":[\"Opel\",\"Toyota\"]},\"n\":5}";
    std::string big(2000, 'x');
    for (size_t i = 0; i < big.size(); ++i) big[i] = (char)('A' + i % 26);
    const std::string rawHead = "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n";
    s.responses = {
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nX-Test: yes\r\nContent-Length: " +
            std::to_string(json.size()) + "\r\n\r\n" + json,
        "HTTP/1.1 404 Not Found\r\nTransfer-Encoding: chunked\r\n\r\n6\r\n{\"e\":1\r\n1\r\n}\r\n0\r\n\r\n",
        rawHead + big,
        "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 201 Created\r\nContent-Length: 2\r\n\r\nok",
        "HTTP/1.1 200 OK\r\nContent-Length: 1000\r\n\r\n",
        "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello",
        "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello",
    };
    s.start();
    const std::string base = "127.0.0.1:" + std::to_string(s.port);

    // An object exchange: the response's header and body as two new handles
    t.run(httpCmd(0x11, {0x01}, base + "/api?q=1"));
    const uint8_t get = (uint8_t)t.all[0];
    t.run(httpCmd(0x31, {get, 0xFF}));
    EXPECT_EQ(t.status, std::string("200 OK"));
    ASSERT(t.all.size() == 2);
    EXPECT_EQ(s.request(0), std::string("GET /api?q=1 HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n"));
    const uint8_t rh = (uint8_t)t.all[0], rb = (uint8_t)t.all[1];
    t.run(httpCmd(0x14, {rh}, "x-test"));
    EXPECT_EQ(t.all, std::string("yes"));
    t.run(httpCmd(0x14, {rh}, "Host"));             // the response's own lines only
    EXPECT_EQ(t.status, std::string("404 KEY NOT PRESENT"));
    t.run(httpCmd(0x2A, {rb}, "user/cars%1"));
    EXPECT_EQ(t.all, std::string("\x03\x06Toyota"));
    t.run(httpCmd(0x2A, {rb}, "n"));
    EXPECT_EQ(t.all, std::string("\x01\x05\x00\x00\x00", 5));

    // A body goes with its type and length; a 404 still gives handles
    t.run(httpCmd(0x11, {0x03}, base + "/post"));
    const uint8_t post = (uint8_t)t.all[0];
    t.run(httpCmd(0x21, {0x02}));
    const uint8_t body = (uint8_t)t.all[0];
    t.run(httpCmd(0x23, {body}, lv("width") + std::string("\xF4\x01", 2)));
    t.run(httpCmd(0x25, {body}, lv("t") + lv("a\"b")));
    t.run(httpCmd(0x31, {post, body}));
    EXPECT_EQ(t.status, std::string("404 Not Found"));
    EXPECT_EQ(t.all.size(), 2u);
    const std::string sent = "{ \n  \"width\" : 500,\n  \"t\" : \"a\\\"b\"\n}\n";
    EXPECT_EQ(s.request(1), "POST /post HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nContent-Length: " +
                            std::to_string(sent.size()) + "\r\n\r\n" + sent);
    t.run(httpCmd(0x2A, {(uint8_t)t.all[1]}, "e"));
    EXPECT_EQ(t.all, std::string("\x01\x01\x00\x00\x00", 5));

    // A raw exchange: the body in parts, the response header as the status
    // (get_more_data's parts say 000 OK)
    t.push(httpCmd(0x32, {get, 0xFF}));
    t.waitIdle();
    t.readPart();
    EXPECT_EQ(t.status, rawHead);
    EXPECT_EQ(t.data.size(), 895u);
    std::string raw = t.data;
    int rawParts = 1;
    while ((t.r(0xDF1C) & 0x30) == 0x30) {
        t.w(0xDF1C, 0x02);
        t.readPart();
        EXPECT_EQ(t.status, std::string("000 OK"));
        raw += t.data;
        ++rawParts;
    }
    t.w(0xDF1C, 0x02);
    EXPECT_EQ(rawParts, 3);                         // 895 + 895 + 210, read to the close
    EXPECT_EQ(raw, big);
    // An interim response is passed over
    t.run(httpCmd(0x32, {get, 0xFF}));
    EXPECT_EQ(t.status, std::string("HTTP/1.1 201 Created\r\nContent-Length: 2\r\n\r\n"));
    EXPECT_EQ(t.all, std::string("ok"));
    // A body cut short fails
    t.run(httpCmd(0x32, {get, 0xFF}));
    EXPECT_EQ(t.status, std::string("503 SERVICE UNAVAILABLE"));
    // Not JSON
    t.run(httpCmd(0x31, {get, 0xFF}));
    EXPECT_EQ(t.status, std::string("400 NO VALID JSON"));
    // A URL encoded body
    t.run(httpCmd(0x21, {0x04}));
    const uint8_t form = (uint8_t)t.all[0];
    t.run(httpCmd(0x25, {form}, lv("title") + lv("Commodore Intl")));
    t.run(httpCmd(0x23, {form}, lv("w") + "\x05"));
    t.run(httpCmd(0x32, {post, form}));
    EXPECT_EQ(t.all, std::string("hello"));
    const std::string formSent = "title=Commodore%20Intl&w=5\n";
    EXPECT_EQ(s.request(6), "POST /post HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x-www-form-urlencoded\r\nContent-Length: " +
                            std::to_string(formSent.size()) + "\r\n\r\n" + formSent);

    // Nobody listening
    uint16_t free = 0;
    close(boundSocket(SOCK_STREAM, &free));
    t.run(httpCmd(0x11, {0x01}, "127.0.0.1:" + std::to_string(free) + "/"));
    t.run(httpCmd(0x31, {(uint8_t)t.all[0], 0xFF}));
    EXPECT_EQ(t.status, std::string("503 SERVICE UNAVAILABLE"));

    // An abort while the server takes its time: the target is free at once
    s.delayMs = 1000;
    t.push(httpCmd(0x31, {get, 0xFF}));
    EXPECT_EQ(t.r(0xDF1C) & 0x30, 0x10);            // Command Busy
    t.w(0xDF1C, 0x04);
    t.run(httpCmd(0x01, {}));
    EXPECT_EQ(t.all, std::string("ULTIMATE HTTP TARGET V1.0"));
}

#ifdef MMEMU_HAVE_OPENSSL
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

// https:// over TLS (built with OpenSSL): a server on the loopback with a
// certificate made here for localhost
namespace {
// A self-signed certificate and its key, as PEM files in `dir`
bool makeCert(const std::string& dir) {
    EVP_PKEY* key = EVP_EC_gen("P-256");
    X509* x = X509_new();
    if (!key || !x) return false;
    ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
    X509_gmtime_adj(X509_getm_notBefore(x), -60);
    X509_gmtime_adj(X509_getm_notAfter(x), 3600);
    X509_set_pubkey(x, key);
    X509_NAME* name = X509_get_subject_name(x);
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const unsigned char*)"localhost", -1, -1, 0);
    X509_set_issuer_name(x, name);
    X509V3_CTX v3;
    X509V3_set_ctx_nodb(&v3);
    X509V3_set_ctx(&v3, x, x, nullptr, nullptr, 0);
    X509_EXTENSION* san = X509V3_EXT_conf_nid(nullptr, &v3, NID_subject_alt_name, "DNS:localhost");
    X509_EXTENSION* bc = X509V3_EXT_conf_nid(nullptr, &v3, NID_basic_constraints, "critical,CA:TRUE");
    X509_add_ext(x, san, -1);
    X509_add_ext(x, bc, -1);
    X509_EXTENSION_free(san);
    X509_EXTENSION_free(bc);
    X509_sign(x, key, EVP_sha256());
    FILE* f = fopen((dir + "/cert.pem").c_str(), "w");
    PEM_write_X509(f, x);
    fclose(f);
    f = fopen((dir + "/key.pem").c_str(), "w");
    PEM_write_PrivateKey(f, key, nullptr, nullptr, 0, nullptr, nullptr);
    fclose(f);
    X509_free(x);
    EVP_PKEY_free(key);
    return true;
}

// Answers each TLS connection with `response`, keeping the requests
struct TlsServer {
    int fd = -1;
    uint16_t port = 0;
    std::string response;
    std::vector<std::string> requests;
    SSL_CTX* ctx = nullptr;
    std::thread th;
    std::atomic<bool> stop{false};
    std::mutex mx;
    explicit TlsServer(const std::string& dir) {
        ctx = SSL_CTX_new(TLS_server_method());
        SSL_CTX_use_certificate_file(ctx, (dir + "/cert.pem").c_str(), SSL_FILETYPE_PEM);
        SSL_CTX_use_PrivateKey_file(ctx, (dir + "/key.pem").c_str(), SSL_FILETYPE_PEM);
        fd = boundSocket(SOCK_STREAM, &port);
        listen(fd, 8);
        th = std::thread([this] { serve(); });
    }
    void serve() {
        while (!stop) {
            pollfd p{fd, POLLIN, 0};
            if (poll(&p, 1, 50) <= 0) continue;
            const int c = accept(fd, nullptr, nullptr);
            if (c < 0) continue;
            timeval tv{2, 0};
            setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            SSL* ssl = SSL_new(ctx);
            SSL_set_fd(ssl, c);
            if (SSL_accept(ssl) == 1) {
                std::string req;
                char buf[4096];
                while (req.find("\r\n\r\n") == std::string::npos) {
                    const int k = SSL_read(ssl, buf, sizeof buf);
                    if (k <= 0) break;
                    req.append(buf, (size_t)k);
                }
                {
                    std::lock_guard<std::mutex> l(mx);
                    requests.push_back(req);
                }
                SSL_write(ssl, response.data(), (int)response.size());
                SSL_shutdown(ssl);
            }
            SSL_free(ssl);
            close(c);
        }
    }
    std::string request(size_t i) {
        std::lock_guard<std::mutex> l(mx);
        return i < requests.size() ? requests[i] : "";
    }
    ~TlsServer() {
        stop = true;
        th.join();
        close(fd);
        SSL_CTX_free(ctx);
    }
};
}  // namespace

TEST_CASE(u64_cmdif_http_tls) {
    const std::string dir = tempDir();
    ASSERT(makeCert(dir));
    Rig t;
    t.uci.setOption("network", "on", t.err);
    TlsServer s(dir);
    s.response = "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nsecure";
    const std::string port = std::to_string(s.port);
    // Not among the host's trusted certificates: refused
    t.run(httpCmd(0x11, {0x01}, "https://localhost:" + port + "/x"));
    const uint8_t byName = (uint8_t)t.all[0];
    t.run(httpCmd(0x32, {byName, 0xFF}));
    EXPECT_EQ(t.status, std::string("503 SERVICE UNAVAILABLE"));
    // Trusted
    auto* http = t.uci.httpTarget();
    ASSERT(http != nullptr);
    http->setCaFile(dir + "/cert.pem");
    t.run(httpCmd(0x32, {byName, 0xFF}));
    EXPECT_EQ(t.status, std::string("HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\n"));
    EXPECT_EQ(t.all, std::string("secure"));
    EXPECT_EQ(s.request(0), std::string("GET /x HTTP/1.1\r\nHost: localhost\r\n\r\n"));
    // The same server by an address its certificate doesn't name: refused,
    // whatever the Host line says
    t.run(httpCmd(0x11, {0x01}, "https://127.0.0.1:" + port + "/z"));
    const uint8_t ip = (uint8_t)t.all[0];
    t.run(httpCmd(0x13, {ip}, "Host: localhost"));
    t.run(httpCmd(0x32, {ip, 0xFF}));
    EXPECT_EQ(t.status, std::string("503 SERVICE UNAVAILABLE"));
    EXPECT_EQ(s.request(1), std::string(""));       // nothing was sent
    fs::remove_all(dir);
}
#endif
