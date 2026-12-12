#include "test_harness.h"
#include "plugins/devices/opl2/main/opl2.h"
#include <cmath>
#include <cstdlib>

namespace {
// Channel 0, carrier only (additive with a silent modulator), full volume
void sineVoice(Opl2& o, uint16_t fnum, uint8_t block) {
    o.writeReg(0x20, 0x01); o.writeReg(0x40, 0x3F);       // modulator: silent
    o.writeReg(0x23, 0x21); o.writeReg(0x43, 0x00);       // carrier: sustain, mult 1, TL 0
    o.writeReg(0x63, 0xF0); o.writeReg(0x83, 0x0F);       // AR 15, DR 0, SL 0, RR 15
    o.writeReg(0xC0, 0x00);                               // FM; (A and B kept: reset 240)
    o.writeReg(0xA0, (uint8_t)fnum);
    o.writeReg(0xB0, (uint8_t)(0x20 | (block << 2) | (fnum >> 8)));
}
int crossings(Opl2& o, int samples) {
    int n = 0, prev = o.channelB();
    for (int i = 0; i < samples; i++) {
        o.step();
        const int v = o.channelB();
        if (prev < 0 && v >= 0) n++;
        prev = v;
    }
    return n;
}
}

// opl2.v: registers reset to 0, $C0-$C8 to 240; writes there keep bits 7-4
TEST_CASE(opl2_register_reset) {
    Opl2 o;
    ASSERT_EQ((int)o.reg(0x20), 0);
    ASSERT_EQ((int)o.reg(0xC4), 240);
    o.writeReg(0xC4, 0x0B);
    ASSERT_EQ((int)o.reg(0xC4), 0xFB);
    o.writeReg(0xB4, 0xFF);
    ASSERT_EQ((int)o.reg(0xB4), 0xFF);
}

// slow_devices.vhdl: $FE000xx writes register xx; reads give the latched
// key-on bits (channel 8 in bit 0 at an odd address, bits 7-1 set)
TEST_CASE(opl2_direct_access) {
    Opl2 o;
    ASSERT(o.slowWrite(0xFE000B0, 0x20));
    ASSERT(o.slowWrite(0xFE000B8, 0x20));
    ASSERT_EQ((int)o.reg(0xB0), 0x20);
    uint8_t v = 0;
    o.slowRead(0xFE00000, &v);
    ASSERT_EQ((int)v, 0);                                 // not latched yet
    o.step();
    o.slowRead(0xFE00000, &v);
    ASSERT_EQ((int)v, 0x01);
    o.slowRead(0xFE00001, &v);
    ASSERT_EQ((int)v, 0xFF);
    ASSERT(!o.slowWrite(0xFE00100, 0));                   // another slow device
}

// $7FEFFFF bit 0 enables the SFX registers at $DF40/$DF50/$DF60
TEST_CASE(opl2_sfx_emulation) {
    Opl2 o;
    uint8_t v = 0;
    ASSERT(!o.ioWrite(nullptr, 0xDF40, 0xB3));            // off: the expansion port
    ASSERT(o.slowWrite(0x7FEFFFF, 1));
    o.slowRead(0x7FEFFFF, &v);
    ASSERT_EQ(v & 1, 1);
    ASSERT(o.ioWrite(nullptr, 0xDF40, 0xB3));
    ASSERT(o.ioWrite(nullptr, 0xDF50, 0x3F));
    ASSERT_EQ((int)o.reg(0xB3), 0x3F);
    o.ioRead(nullptr, 0xDF40, &v);
    ASSERT_EQ((int)v, 0xB3);                              // the address reads back
    o.step();
    o.ioRead(nullptr, 0xDF60, &v);
    ASSERT_EQ((int)v, 0x08);
    ASSERT(!o.ioRead(nullptr, 0xDF41, &v));
    o.setIoActive([]() { return false; });                // Ethernet I/O
    ASSERT(!o.ioRead(nullptr, 0xDF60, &v));
}

// The phase: fnum << block x mult a sample in 20 bits, at 49754 Hz:
// fnum $244 block 4 is 440 Hz
TEST_CASE(opl2_tone_frequency) {
    Opl2 o;
    sineVoice(o, 0x244, 4);
    const int n = crossings(o, 49754);
    ASSERT(std::abs(n - 440) <= 1);
    // full scale of one operator: about 4084
    int peak = 0;
    for (int i = 0; i < 200; i++) { o.step(); peak = std::max(peak, std::abs((int)o.channelB())); }
    ASSERT(peak > 4000 && peak <= 4095);
    ASSERT_EQ((int)o.channelA(), (int)o.channelB());     // both outputs on at reset
}

// $C0 bits 4/5 pick the outputs; they reset on (240) and writes can't clear them
TEST_CASE(opl2_output_select_sticks) {
    Opl2 o;
    sineVoice(o, 0x244, 4);
    o.writeReg(0xC0, 0x00);
    for (int i = 0; i < 100; i++) o.step();
    ASSERT(o.channelA() != 0 || o.channelB() != 0);
}

// The envelope: attack to 0, then release to silence (511) on key off
TEST_CASE(opl2_envelope_attack_release) {
    Opl2 o;
    sineVoice(o, 0x244, 4);
    ASSERT_EQ((int)o.envelope(3), 511);
    for (int i = 0; i < 100; i++) o.step();
    ASSERT_EQ((int)o.envelope(3), 0);
    o.writeReg(0xB0, 0x10 | 0x02);                        // key off
    for (int i = 0; i < 2000; i++) o.step();
    ASSERT_EQ((int)o.envelope(3), 511);
    int peak = 0;
    for (int i = 0; i < 200; i++) { o.step(); peak = std::max(peak, std::abs((int)o.channelB())); }
    ASSERT(peak <= 2);                                    // (-1s from the ~ of a silent wave)
}

// Rhythm mode: the bass drum bit starts both bass-drum operators; $B6's
// key-off doesn't stop them (they have no key-off edge)
TEST_CASE(opl2_rhythm_bass_drum) {
    Opl2 o;
    o.writeReg(0x33, 0x01); o.writeReg(0x53, 0x00);       // operator 15 (carrier)
    o.writeReg(0x73, 0xF0); o.writeReg(0x93, 0x0F);
    o.writeReg(0xA6, 0x44); o.writeReg(0xB6, 0x08);       // fnum, block 2, key off
    o.writeReg(0xBD, 0x20);                               // rhythm on
    for (int i = 0; i < 10; i++) o.step();
    ASSERT_EQ((int)o.envelope(15), 511);
    o.writeReg(0xBD, 0x30);                               // BD
    for (int i = 0; i < 20; i++) o.step();
    ASSERT(o.envelope(15) < 511);
    o.writeReg(0x30, 0x01); o.writeReg(0x70, 0xF0);       // operator 12 too
    o.writeReg(0xBD, 0x20);
    for (int i = 0; i < 2; i++) o.step();
    o.writeReg(0xBD, 0x30);
    for (int i = 0; i < 20; i++) o.step();
    ASSERT_EQ((int)o.envelope(12), 0);
}

// sync() runs the samples the clock source has reached; the output queue
// holds channel_b at the output rate
TEST_CASE(opl2_clocked_output) {
    Opl2 o;
    uint64_t clocks = 0;
    o.setClockSource(&clocks);
    o.setSampleRate(48000);
    o.reset();
    sineVoice(o, 0x244, 4);
    clocks = Opl2::CLOCK_HZ / 10;                         // 0.1 s
    o.sync();
    float buf[6000];
    const int n = o.pull(buf, 6000);
    ASSERT(std::abs(n - 4800) <= 2);
    int cross = 0;
    for (int i = 1; i < n; i++) if (buf[i - 1] < 0 && buf[i] >= 0) cross++;
    ASSERT(std::abs(cross - 44) <= 1);
}
