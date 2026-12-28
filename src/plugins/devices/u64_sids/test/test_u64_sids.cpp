#include "test_harness.h"
#include "plugins/devices/u64_sids/main/u64_sids.h"
#include <cmath>
#include <string>
#include <vector>

// The C64 Ultimate's SID address map, against the Ultimate firmware's
// u64_config.cc (get_sid_addresses, fix_splits, auto_mirror) and the
// examples in 1541u-documentation config/multi_sid.rst

static void opt(U64Sids& s, const char* k, const char* v) {
    std::string err;
    if (!s.setOption(k, v, err)) { fprintf(stderr, "%s=%s: %s\n", k, v, err.c_str()); ASSERT(false); }
}

// Which engine of decode d an address reaches, as "d:e", or "-"
static std::string at(U64Sids& s, int d, uint32_t a) {
    const int e = s.engineAt(d, a);
    return e < 0 || !s.active(d, e) ? "-" : std::to_string(e);
}

TEST_CASE(u64_sids_default_fills_d400_d7ff) {
    U64Sids s;                                       // all four at $D400, sockets off
    EXPECT_EQ(s.decodeBase(2), 0x40);
    EXPECT_EQ(s.decodeMask(2), 0xC0);                // mirroring: A5-A9 don't care
    EXPECT_EQ(at(s, 2, 0xD400), "0");
    EXPECT_EQ(at(s, 2, 0xD7E0), "0");
    EXPECT_EQ(at(s, 3, 0xD5A0), "0");
    EXPECT_EQ(at(s, 0, 0xD400), "-");                // socket off
    EXPECT_EQ(at(s, 2, 0xDE00), "-");
    EXPECT_EQ(at(s, 2, 0xD800), "-");
    // A write reaches both UltiSIDs; a read comes from UltiSID 1
    EXPECT_TRUE(s.ioWrite(nullptr, 0xD5F8 + 0x18, 0x0F));   // $D418 mirror
    uint8_t v = 0;
    EXPECT_TRUE(s.ioPeek(nullptr, 0xD418, &v));
    EXPECT_TRUE(!s.ioWrite(nullptr, 0xDC00, 0));     // not a SID: the CIA's
}

TEST_CASE(u64_sids_doc_example_splits) {
    // multi_sid.rst: sockets unmapped, UltiSID 1 $D400, UltiSID 2 $D420
    U64Sids s;
    opt(s, "socket1Addr", "unmapped");
    opt(s, "socket2Addr", "unmapped");
    opt(s, "ultisid2Addr", "$D420");
    // Mirroring on: A5 differs, A6-A9 don't: UltiSID 1 on even $20s, 2 on odd
    EXPECT_EQ(at(s, 2, 0xD440), "0");
    EXPECT_EQ(at(s, 3, 0xD460), "0");
    EXPECT_EQ(at(s, 2, 0xD420), "-");
    opt(s, "mirroring", "off");
    EXPECT_EQ(at(s, 2, 0xD440), "-");
    // "S": split on A6: B at $D440 and $D460
    opt(s, "ultisidSplit", "a6");
    EXPECT_EQ(at(s, 2, 0xD400), "0");
    EXPECT_EQ(at(s, 2, 0xD440), "1");
    EXPECT_EQ(at(s, 3, 0xD420), "0");
    EXPECT_EQ(at(s, 3, 0xD460), "1");
    // Split on A7: the second half $80 on
    opt(s, "ultisidSplit", "a7");
    EXPECT_EQ(at(s, 2, 0xD480), "1");
    EXPECT_EQ(at(s, 2, 0xD440), "-");
    // A7 and A8: $D400 A, $D480 B, $D500 C, $D580 D; UltiSID 2 at +$20
    opt(s, "ultisidSplit", "a7a8");
    EXPECT_EQ(at(s, 2, 0xD400), "0");
    EXPECT_EQ(at(s, 2, 0xD480), "1");
    EXPECT_EQ(at(s, 2, 0xD500), "2");
    EXPECT_EQ(at(s, 2, 0xD580), "3");
    EXPECT_EQ(at(s, 3, 0xD420), "0");
    EXPECT_EQ(at(s, 3, 0xD4A0), "1");
    EXPECT_EQ(at(s, 3, 0xD520), "2");
    EXPECT_EQ(at(s, 3, 0xD5A0), "3");
    EXPECT_EQ(s.chipName(0), "UltiSID 1A");          // 8 SIDs, in decode order
    EXPECT_EQ(s.chipName(7), "UltiSID 2D");
    EXPECT_EQ(s.chipName(8), "");
    // Each engine is its own SID
    EXPECT_TRUE(s.ioWrite(nullptr, 0xD500 + 0x18, 0x0F));
    EXPECT_TRUE(s.ioWrite(nullptr, 0xD400 + 0x18, 0x03));
    DeviceInfo a, c;
    s.engine(2, 0).getDeviceInfo(a);
    s.engine(2, 2).getDeviceInfo(c);
    auto vol = [](const DeviceInfo& i) { for (auto& r : i.registers) if (r.offset == 0x18) return (int)r.value; return -1; };
    EXPECT_EQ(vol(a), 0x03);
    EXPECT_EQ(vol(c), 0x0F);
}

TEST_CASE(u64_sids_sockets_and_io_pages) {
    U64Sids s;
    opt(s, "socket1", "8580");                       // a chip in socket 1
    EXPECT_EQ(at(s, 0, 0xD400), "0");
    EXPECT_EQ(at(s, 2, 0xD400), "0");                // the UltiSIDs there too
    // An UltiSID at $DE00: mirroring leaves the I/O pages alone
    opt(s, "ultisid2Addr", "$DE00");
    EXPECT_EQ(at(s, 3, 0xDE00), "0");
    EXPECT_EQ(at(s, 3, 0xDE1F), "0");
    EXPECT_EQ(at(s, 3, 0xDE20), "-");
    EXPECT_EQ(at(s, 3, 0xD400), "-");
    // Socket split (a dual SID in the socket) on A5
    opt(s, "socketSplit", "a5");
    opt(s, "mirroring", "off");
    opt(s, "socket2Addr", "unmapped");
    opt(s, "ultisid1Addr", "unmapped");
    EXPECT_EQ(at(s, 0, 0xD400), "0");
    EXPECT_EQ(at(s, 0, 0xD420), "1");
    EXPECT_EQ(at(s, 2, 0xD400), "-");                // unmapped never matches
    std::string err;
    EXPECT_TRUE(!s.setOption("ultisid1Addr", "$D410", err));   // not a $20 step
    EXPECT_TRUE(!s.setOption("ultisid1Addr", "$D800", err));
    EXPECT_TRUE(!s.setOption("socket1", "6582", err));
    EXPECT_TRUE(!s.setOption("ultisid1Vol", "7", err));
}

// A tone through the mixer: volume off silences its source
TEST_CASE(u64_sids_mixer_volume) {
    auto play = [](U64Sids& s) {
        s.setClockHz(985248);
        auto w = [&](uint32_t a, uint8_t v) { s.ioWrite(nullptr, a, v); };
        w(0xD418, 0x0F);
        w(0xD400, 0x00); w(0xD401, 0x20);            // voice 1 frequency
        w(0xD405, 0x00); w(0xD406, 0xF0);            // sustain full
        w(0xD404, 0x21);                             // sawtooth, gate
        s.tick(985248 / 10);
        std::vector<float> buf(4096);
        const int n = s.pullSamples(buf.data(), (int)buf.size());
        float peak = 0;
        for (int i = n / 2; i < n; ++i) peak = std::max(peak, std::fabs(buf[i]));
        return peak;
    };
    U64Sids a;
    const float both = play(a);
    EXPECT_TRUE(both > 0.05f);
    U64Sids b;
    opt(b, "ultisid1Vol", "off");
    opt(b, "ultisid2Vol", "off");
    EXPECT_TRUE(play(b) < 0.001f);
    U64Sids c;
    opt(c, "ultisid2Vol", "off");                    // one of the two: about half
    const float one = play(c);
    EXPECT_TRUE(one > both * 0.35f && one < both * 0.65f);
}

// Stereo (U64Config::setMixer's pan law): a source panned hard left plays
// only on the left; centred it plays on both at its mono level; right 3
// leans right by pan_ctrl[8] / pan_ctrl[2] = 243 / 79
TEST_CASE(u64_sids_mixer_pan) {
    auto play = [](U64Sids& s, float& left, float& right) {
        s.setClockHz(985248);
        auto w = [&](uint32_t a, uint8_t v) { s.ioWrite(nullptr, a, v); };
        w(0xD418, 0x0F);
        w(0xD400, 0x00); w(0xD401, 0x20);
        w(0xD405, 0x00); w(0xD406, 0xF0);
        w(0xD404, 0x21);
        s.tick(985248 / 10);
        std::vector<float> buf(4096);
        const int n = s.pullSamples(buf.data(), (int)buf.size());
        left = right = 0;
        for (int i = n / 2; i + 1 < n; i += 2) {
            left = std::max(left, std::fabs(buf[(size_t)i]));
            right = std::max(right, std::fabs(buf[(size_t)i + 1]));
        }
    };
    U64Sids probe;
    EXPECT_EQ(probe.channels(), 2);
    EXPECT_EQ(probe.pan(0), 2);                      // the firmware's defaults
    EXPECT_EQ(probe.pan(1), 8);
    EXPECT_EQ(probe.pan(2), 5);
    // UltiSID 1 alone at $D400 (UltiSID 2 moved away)
    float l, r;
    U64Sids a;
    opt(a, "ultisid2Addr", "$D420");
    play(a, l, r);                                   // centred: equal sides
    EXPECT_TRUE(l > 0.02f && std::fabs(l - r) < l * 0.01f);
    const float centre = l;
    U64Sids b;
    opt(b, "ultisid2Addr", "$D420");
    opt(b, "ultisid1Pan", "left5");
    play(b, l, r);
    EXPECT_TRUE(r < 0.0001f);
    EXPECT_TRUE(l > centre * 1.35f && l < centre * 1.48f);   // 256 / 181
    U64Sids c;
    opt(c, "ultisid2Addr", "$D420");
    opt(c, "ultisid1Pan", "3");                      // right 3
    play(c, l, r);
    EXPECT_TRUE(r > l * 2.9f && r < l * 3.3f);
    std::string err;
    EXPECT_TRUE(!c.setOption("ultisid1Pan", "6", err));
    EXPECT_TRUE(!c.setOption("ultisid1Pan", "middle", err));
}
