#include "test_harness.h"
#include "plugins/devices/u64_turbo/main/u64_turbo.h"
#include <string>

// The C64 Ultimate's turbo registers (1541u-documentation turbo_mode.rst,
// u64_config.cc): $D031 speed index + bad line bit, $D030 enable bit,
// $D07A/$D07B SuperCPU speed selects; the menu's control mode gates them

static uint8_t rd(U64Turbo& t, uint32_t a, bool* hit = nullptr) {
    uint8_t v = 0xEE;
    const bool h = t.ioRead(nullptr, a, &v);
    if (hit) *hit = h;
    return v;
}

TEST_CASE(u64_turbo_off_is_a_c64) {
    U64Turbo t;
    std::string err;
    EXPECT_TRUE(t.setOption("speed", "48", err));
    bool hit = true;
    rd(t, 0xD031, &hit);
    EXPECT_TRUE(!hit);                       // the VIC-II's $FF answers
    EXPECT_TRUE(!t.ioWrite(nullptr, 0xD031, 0x0F));
    EXPECT_EQ(t.cpuCyclesPerPhi(), 1);
    EXPECT_TRUE(t.cpuWaitsForBa());
}

TEST_CASE(u64_turbo_manual_uses_the_menu) {
    U64Turbo t;
    std::string err;
    EXPECT_TRUE(t.setOption("control", "manual", err));
    EXPECT_TRUE(t.setOption("speed", "64MHz", err));
    EXPECT_TRUE(t.setOption("badlines", "off", err));
    EXPECT_EQ(t.cpuCyclesPerPhi(), 64);
    EXPECT_TRUE(!t.cpuWaitsForBa());
    bool hit = true;
    rd(t, 0xD031, &hit);
    EXPECT_TRUE(!hit);                       // registers can't change it
    EXPECT_TRUE(!t.setOption("speed", "5", err));   // not in the C64U's table
    EXPECT_TRUE(!t.setOption("control", "fast", err));
}

TEST_CASE(u64_turbo_registers) {
    U64Turbo t;
    std::string err;
    EXPECT_TRUE(t.setOption("speed", "8", err));
    EXPECT_TRUE(t.setOption("control", "registers", err));
    EXPECT_EQ(t.cpuCyclesPerPhi(), 8);       // starts at the menu's settings
    EXPECT_EQ(rd(t, 0xD031), 0x75);          // index 5, bad lines on
    EXPECT_TRUE(t.ioWrite(nullptr, 0xD031, 0x83));
    EXPECT_EQ(t.cpuCyclesPerPhi(), 4);
    EXPECT_TRUE(!t.cpuWaitsForBa());
    EXPECT_EQ(rd(t, 0xD031), 0xF3);
    EXPECT_TRUE(t.ioWrite(nullptr, 0xD07B, 0));      // SuperCPU turbo: 20 MHz
    EXPECT_EQ(t.cpuCyclesPerPhi(), 20);
    EXPECT_TRUE(!t.cpuWaitsForBa());                 // (bad line bit kept)
    EXPECT_TRUE(t.ioWrite(nullptr, 0xD07A, 0));      // SuperCPU normal: 1 MHz
    EXPECT_EQ(t.cpuCyclesPerPhi(), 1);
    bool hit = true;
    rd(t, 0xD07A, &hit);
    EXPECT_TRUE(!hit);                               // write-only
    rd(t, 0xD030, &hit);
    EXPECT_TRUE(!hit);                               // enable-bit mode only
    t.reset();
    EXPECT_EQ(t.cpuCyclesPerPhi(), 8);               // back to the menu's
    EXPECT_TRUE(t.cpuWaitsForBa());
}

TEST_CASE(u64_turbo_enable_bit) {
    U64Turbo t;
    std::string err;
    EXPECT_TRUE(t.setOption("speed", "40", err));
    EXPECT_TRUE(t.setOption("badlines", "off", err));
    EXPECT_TRUE(t.setOption("control", "enable-bit", err));
    EXPECT_EQ(t.cpuCyclesPerPhi(), 40);
    EXPECT_EQ(rd(t, 0xD030) & 1, 1);
    EXPECT_TRUE(t.ioWrite(nullptr, 0xD030, 0));      // 1 MHz + bad lines
    EXPECT_EQ(t.cpuCyclesPerPhi(), 1);
    EXPECT_TRUE(t.cpuWaitsForBa());
    EXPECT_EQ(rd(t, 0xD030) & 1, 0);
    EXPECT_TRUE(t.ioWrite(nullptr, 0xD031, 0x06));   // kept for when it's on
    EXPECT_EQ(t.cpuCyclesPerPhi(), 1);
    EXPECT_TRUE(t.ioWrite(nullptr, 0xD030, 1));
    EXPECT_EQ(t.cpuCyclesPerPhi(), 10);
    EXPECT_TRUE(t.cpuWaitsForBa());
}
