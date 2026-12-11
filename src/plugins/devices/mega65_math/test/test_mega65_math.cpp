#include "test_harness.h"
#include "plugins/devices/mega65_math/main/mega65_math.h"

namespace {

void write32(Mega65MathDevice& dev, uint32_t addr, uint32_t val) {
    dev.ioWrite(nullptr, addr,     val & 0xFF);
    dev.ioWrite(nullptr, addr + 1, (val >> 8) & 0xFF);
    dev.ioWrite(nullptr, addr + 2, (val >> 16) & 0xFF);
    dev.ioWrite(nullptr, addr + 3, (val >> 24) & 0xFF);
}

uint32_t read32(Mega65MathDevice& dev, uint32_t addr) {
    uint8_t b[4];
    for (int i = 0; i < 4; ++i) dev.ioRead(nullptr, addr + i, &b[i]);
    return b[0] | (uint32_t(b[1]) << 8) | (uint32_t(b[2]) << 16) | (uint32_t(b[3]) << 24);
}

uint64_t read64(Mega65MathDevice& dev, uint32_t addr) {
    uint8_t b[8];
    for (int i = 0; i < 8; ++i) dev.ioRead(nullptr, addr + i, &b[i]);
    uint64_t lo = b[0] | (uint64_t(b[1]) << 8) | (uint64_t(b[2]) << 16) | (uint64_t(b[3]) << 24);
    uint64_t hi = b[4] | (uint64_t(b[5]) << 8) | (uint64_t(b[6]) << 16) | (uint64_t(b[7]) << 24);
    return lo | (hi << 32);
}

} // namespace

TEST_CASE(mega65_math_multiply_basic) {
    Mega65MathDevice dev(0xD700);
    write32(dev, 0xD770, 100);
    write32(dev, 0xD774, 200);
    ASSERT_EQ(read64(dev, 0xD778), (uint64_t)20000);
}

TEST_CASE(mega65_math_multiply_large) {
    Mega65MathDevice dev(0xD700);
    write32(dev, 0xD770, 0x10000);
    write32(dev, 0xD774, 0x10000);
    ASSERT_EQ(read64(dev, 0xD778), (uint64_t)0x100000000ULL);
}

TEST_CASE(mega65_math_multiply_zero) {
    Mega65MathDevice dev(0xD700);
    write32(dev, 0xD770, 12345);
    write32(dev, 0xD774, 0);
    ASSERT_EQ(read64(dev, 0xD778), (uint64_t)0);
}

// The divider (fast_divide.vhdl) divides MULTINA by MULTINB on every write to
// them: DIVOUT is 32.32 fixed point, $D76C-$D76F the whole part
TEST_CASE(mega65_math_divide_with_remainder) {
    Mega65MathDevice dev(0xD700);
    write32(dev, 0xD770, 1000);
    write32(dev, 0xD774, 3);
    ASSERT_EQ(read64(dev, 0xD768), 0x0000014D55555555ULL);   // 333.333...
    ASSERT_EQ(read32(dev, 0xD770), (uint32_t)1000);         // inputs unchanged
    ASSERT_EQ(read64(dev, 0xD778), (uint64_t)3000);         // and the product
}

TEST_CASE(mega65_math_divide_exact) {
    Mega65MathDevice dev(0xD700);
    write32(dev, 0xD770, 42);
    write32(dev, 0xD774, 6);
    ASSERT_EQ(read64(dev, 0xD768), (uint64_t)7 << 32);
}

// Goldschmidt with rounding at each step: 2/3 gives $AAAAAAAB, not the
// truncated $AAAAAAAA (checked against a model written from the VHDL)
TEST_CASE(mega65_math_divide_rounds_as_the_vhdl) {
    ASSERT_EQ(Mega65MathDevice::hardwareDivide(2, 3), 0x00000000AAAAAAABULL);
    ASSERT_EQ(Mega65MathDevice::hardwareDivide(1, 3), 0x0000000055555555ULL);
    // ...and $FFFFFFFF / 1 comes out just below $FFFFFFFF
    ASSERT_EQ(Mega65MathDevice::hardwareDivide(0xFFFFFFFF, 1), 0xFFFFFFFEFFFFFFFFULL);
    ASSERT_EQ(Mega65MathDevice::hardwareDivide(1, 0xFFFFFFFF), 0x0000000000000001ULL);
}

// A zero divisor is ignored: DIVOUT keeps the last result
TEST_CASE(mega65_math_divide_by_zero) {
    Mega65MathDevice dev(0xD700);
    write32(dev, 0xD770, 42);
    write32(dev, 0xD774, 6);
    write32(dev, 0xD774, 0);
    ASSERT_EQ(read64(dev, 0xD768), (uint64_t)7 << 32);
    ASSERT_EQ(read32(dev, 0xD770), (uint32_t)42);
}

// fast_divide.vhdl: busy for 2 + steps clocks after the write; the old
// quotient stays in $D768-$D76F till then
TEST_CASE(mega65_math_divider_takes_clocks) {
    Mega65MathDevice dev(0xD700);
    uint64_t now = 100;
    dev.setClock([&now]() { return now; });
    int steps = 0;
    ASSERT_EQ(Mega65MathDevice::hardwareDivide(2, 3, &steps), 0x00000000AAAAAAABULL);
    ASSERT_EQ(steps, 6);
    write32(dev, 0xD770, 2);
    write32(dev, 0xD774, 3);
    ASSERT(dev.divBusy());
    ASSERT_EQ(read64(dev, 0xD768), (uint64_t)0);
    now += 7;
    ASSERT(dev.divBusy());
    ASSERT_EQ(read64(dev, 0xD768), (uint64_t)0);
    now += 1;
    ASSERT(!dev.divBusy());
    ASSERT_EQ(read64(dev, 0xD768), 0x00000000AAAAAAABULL);
    // A write while busy starts over: the first result never shows
    write32(dev, 0xD774, 4);
    now += 4;
    write32(dev, 0xD770, 1);
    now += 7;
    ASSERT_EQ(read64(dev, 0xD768), 0x00000000AAAAAAABULL);
    now += 1;
    ASSERT_EQ(read64(dev, 0xD768), 0x0000000040000000ULL);
    // A zero divisor leaves a running divide alone
    write32(dev, 0xD770, 3);
    dev.ioWrite(nullptr, 0xD777, 0);     // still 4: restarts 3 / 4
    now += 8;
    ASSERT_EQ(read64(dev, 0xD768), 0x00000000C0000000ULL);
}

TEST_CASE(mega65_math_divbusy_zero) {
    // $D70F is in the $D700-$D70F range claimed by the F018B DMA controller,
    // so the math device correctly rejects reads there (returns false).
    // In the real hardware, DIVBUSY is readable via the DMA register shadow.
    // Just verify the math device doesn't claim that address.
    Mega65MathDevice dev(0xD700);
    uint8_t val = 0xFF;
    ASSERT(!dev.ioRead(nullptr, 0xD70F, &val));
}

TEST_CASE(mega65_math_rng_advances) {
    Mega65MathDevice dev(0xD700);
    uint8_t v1, v2, v3;
    dev.ioRead(nullptr, 0xD7EF, &v1);
    dev.ioRead(nullptr, 0xD7EF, &v2);
    dev.ioRead(nullptr, 0xD7EF, &v3);
    ASSERT(v1 != v2 || v2 != v3);
}

TEST_CASE(mega65_math_rng_stat_ready) {
    Mega65MathDevice dev(0xD700);
    uint8_t val = 0xFF;
    dev.ioRead(nullptr, 0xD7FE, &val);
    ASSERT_EQ(val & 0x80, (uint8_t)0);
}

TEST_CASE(mega65_math_rng_readonly) {
    Mega65MathDevice dev(0xD700);
    dev.ioWrite(nullptr, 0xD7EF, 0x42);
    dev.ioWrite(nullptr, 0xD7FE, 0x80);
    uint8_t val = 0xFF;
    dev.ioRead(nullptr, 0xD7FE, &val);
    ASSERT_EQ(val & 0x80, (uint8_t)0);
}

TEST_CASE(mega65_math_reset) {
    Mega65MathDevice dev(0xD700);
    write32(dev, 0xD770, 100);
    write32(dev, 0xD774, 200);
    dev.reset();
    ASSERT_EQ(read64(dev, 0xD778), (uint64_t)0);
}

TEST_CASE(mega65_math_out_of_range) {
    Mega65MathDevice dev(0xD700);
    uint8_t val = 0x42;
    ASSERT(!dev.ioRead(nullptr, 0xD800, &val));
    ASSERT(!dev.ioWrite(nullptr, 0xD800, 0x00));
}

TEST_CASE(mega65_math_name_and_base) {
    Mega65MathDevice dev(0xD700);
    ASSERT(std::string(dev.name()) == "MEGA65 Math");
    ASSERT_EQ(dev.baseAddr(), (uint32_t)0xD700);
    ASSERT_EQ(dev.addrMask(), (uint32_t)0xFF);
    dev.setName("CustomMath");
    ASSERT(std::string(dev.name()) == "CustomMath");
    dev.setBaseAddr(0xDF00);
    ASSERT_EQ(dev.baseAddr(), (uint32_t)0xDF00);
}

// With a cycle source the counters ($D7F2-$D7F9) are taken when read, as
// ticking the device by the same cycles gives them; a reset starts them at 0
TEST_CASE(mega65_math_cycle_source_counters) {
    Mega65MathDevice ticked(0xD700), lazy(0xD700);
    uint64_t cycles = 1000;
    lazy.setCycleSource(&cycles);
    ticked.tick(123456); cycles += 123456;
    ASSERT_EQ(read32(lazy, 0xD7F2), read32(ticked, 0xD7F2));
    ASSERT_EQ(read32(lazy, 0xD7F6), read32(ticked, 0xD7F6));
    ASSERT_EQ(read32(lazy, 0xD7F2), 123456u);
    lazy.reset(); ticked.reset();
    ticked.tick(77); cycles += 77;
    ASSERT_EQ(read32(lazy, 0xD7F2), 77u);
    uint8_t v = 0;
    lazy.ioPeek(nullptr, 0xD7F2, &v);
    ASSERT_EQ((int)v, 77);
}
