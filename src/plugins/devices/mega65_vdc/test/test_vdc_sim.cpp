#include "test_harness.h"
#include "plugins/devices/mega65_vdc/main/vdc_sim.h"
#include "libmem/main/sparse_memory_bus.h"

namespace {
struct Vdc {
    SparseMemoryBus mem{"phys", 28};
    Mega65VdcSim v{0xD600};
    bool on = true;
    Vdc() { v.setMemory(&mem); v.setActive([this]() { return on; }); }
    void sel(uint8_t r) { v.ioWrite(nullptr, 0xD600, r); }
    void put(uint8_t r, uint8_t d) { sel(r); v.ioWrite(nullptr, 0xD601, d); }
    uint8_t get(uint8_t r) { sel(r); uint8_t x = 0; v.ioRead(nullptr, 0xD601, &x); return x; }
};
}

// map: an 80-bytes-a-line bitmap byte to the VIC's character-cell order
TEST_CASE(vdc_sim_address_map) {
    ASSERT_EQ((int)Mega65VdcSim::mapAddress(0), 0);
    ASSERT_EQ((int)Mega65VdcSim::mapAddress(1), 8);         // next column: next cell
    ASSERT_EQ((int)Mega65VdcSim::mapAddress(80), 1);        // next line: next byte of the cell
    ASSERT_EQ((int)Mega65VdcSim::mapAddress(80 * 8), 640);  // the next cell row
    ASSERT_EQ((int)Mega65VdcSim::mapAddress(80 * 9 + 3), 640 + 1 + 24);
}

// $D600 reads "ready"; reg $1F writes and reads at the destination (the
// update address), which moves on either way; others read $FF
TEST_CASE(vdc_sim_data_port) {
    Vdc t;
    uint8_t s = 0;
    t.v.ioRead(nullptr, 0xD600, &s);
    ASSERT_EQ((int)s, 0x80);
    t.put(0x12, 0x00); t.put(0x13, 0x51);                   // destination 81
    t.sel(0x1F);
    t.v.ioWrite(nullptr, 0xD601, 0xAA);
    t.v.ioWrite(nullptr, 0xD601, 0xBB);
    ASSERT_EQ((int)t.mem.read8(0x40000 + Mega65VdcSim::mapAddress(81)), 0xAA);
    ASSERT_EQ((int)t.mem.read8(0x40000 + Mega65VdcSim::mapAddress(82)), 0xBB);
    ASSERT_EQ((int)t.v.destination(), 83);
    t.put(0x20, 0x00); t.put(0x21, 0x52);                   // source 82: not used by a read
    t.put(0x12, 0x00); t.put(0x13, 0x51);                   // destination 81
    uint8_t p = 0;
    t.sel(0x1F);
    t.v.ioPeek(nullptr, 0xD601, &p);
    ASSERT_EQ((int)p, 0xAA);
    ASSERT_EQ((int)t.v.destination(), 81);                  // a peek doesn't move it
    ASSERT_EQ((int)t.get(0x1F), 0xAA);
    ASSERT_EQ((int)t.get(0x1F), 0xBB);                      // the read moved it on
    ASSERT_EQ((int)t.v.destination(), 83);
    ASSERT_EQ((int)t.v.source(), 82);
    ASSERT_EQ((int)t.get(0x12), 0xFF);                      // the address doesn't read back
}

// reg $1E copies `count` bytes source -> destination (0 is 256)
TEST_CASE(vdc_sim_block_copy) {
    Vdc t;
    for (int i = 0; i < 300; i++) t.mem.write8(0x40000 + Mega65VdcSim::mapAddress((uint16_t)(1000 + i)), (uint8_t)(i + 1));
    t.put(0x20, 1000 >> 8); t.put(0x21, 1000 & 0xFF);
    t.put(0x12, 2000 >> 8); t.put(0x13, 2000 & 0xFF);
    t.put(0x1E, 5);
    for (int i = 0; i < 5; i++)
        ASSERT_EQ((int)t.mem.read8(0x40000 + Mega65VdcSim::mapAddress((uint16_t)(2000 + i))), i + 1);
    ASSERT_EQ((int)t.mem.read8(0x40000 + Mega65VdcSim::mapAddress(2005)), 0xFF);   // (unwritten)
    ASSERT_EQ((int)t.v.source(), 1005);
    ASSERT_EQ((int)t.v.destination(), 2005);
    t.put(0x1E, 0);                                         // 256 more
    ASSERT_EQ((int)t.v.source(), 1005 + 256);
    ASSERT_EQ((int)t.mem.read8(0x40000 + Mega65VdcSim::mapAddress(2005 + 255)), (int)(uint8_t)(260 + 1));
}

// Inactive: it claims nothing, so $D600/$D601 go to the devices behind it
TEST_CASE(vdc_sim_inactive_passes_through) {
    Vdc t;
    t.on = false;
    uint8_t x = 0;
    ASSERT(!t.v.ioRead(nullptr, 0xD600, &x));
    ASSERT(!t.v.ioWrite(nullptr, 0xD601, 1));
}
