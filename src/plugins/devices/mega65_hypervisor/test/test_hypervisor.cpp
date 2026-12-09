#include "test_harness.h"
#include "plugins/devices/mega65_hypervisor/main/hypervisor_regs.h"
#include "plugins/devices/mega65_hypervisor/main/hdos_handler.h"
#include "plugins/45gs02/main/cpu45gs02.h"
#include "libmem/main/memory_bus.h"
#include "libmem/main/sparse_memory_bus.h"
#include "plugins/devices/map_mmu/main/map_mmu.h"
#include <cstring>
#include <vector>

struct HyperFixture {
    FlatMemoryBus bus{"test", 16};
    MOS45GS02 cpu;
    HypervisorRegs regs{&cpu};

    HyperFixture() {
        cpu.setDataBus(&bus);
        cpu.setCodeBus(&bus);
        cpu.reset();
    }
};

TEST_CASE(hypervisor_regs_user_read_returns_00) {
    HyperFixture f;
    // In user mode $D640-$D67F are not decoded (gs4510.vhdl) and read $00,
    // as a real MEGA65 reads $D67D (cc45 #951)
    uint8_t val = 0xAA;
    f.regs.ioRead(nullptr, 0xD640, &val);
    ASSERT_EQ((int)val, 0x00);
    val = 0xAA;
    f.regs.ioRead(nullptr, 0xD67D, &val);
    ASSERT_EQ((int)val, 0x00);
}

TEST_CASE(hypervisor_regs_hyper_mode_read_write) {
    HyperFixture f;
    f.cpu.enterHypervisor(0x8000);

    // In hypervisor mode, can read/write virtualisation registers
    auto& h = f.cpu.hyperState();
    h.regA = 0x42;

    uint8_t val;
    f.regs.ioRead(nullptr, 0xD640, &val);
    ASSERT_EQ((int)val, 0x42);

    // Write A register
    f.regs.ioWrite(nullptr, 0xD640, 0x99);
    ASSERT_EQ((int)h.regA, 0x99);
}

TEST_CASE(hypervisor_exit_via_d67f) {
    HyperFixture f;
    f.cpu.enterHypervisor(0x8000);
    ASSERT(f.cpu.isHypervisor());

    // Set return PC
    f.cpu.hyperState().pc = 0x1234;

    // Write to $D67F exits hypervisor
    f.regs.ioWrite(nullptr, 0xD67F, 0x00);
    ASSERT(!f.cpu.isHypervisor());
    ASSERT_EQ((int)f.cpu.pc(), 0x1234);
}

TEST_CASE(hypervisor_trap_requires_nop_or_clv) {
    HyperFixture f;
    // Write NOP ($EA) after the STA instruction location
    // The trap validator checks the byte at current PC
    f.cpu.regWrite(6, 0x1000);  // PC
    f.bus.write8(0x1000, 0xEA); // NOP at PC

    // Should accept the trap (NOP follows STA)
    f.regs.ioWrite(&f.bus, 0xD640, 0x00);
    // With no HDOS handler, it enters hypervisor at $8000
    // (or stays user mode if no hypervisor ROM)
}

TEST_CASE(hypervisor_trap_rejected_without_nop) {
    HyperFixture f;
    f.cpu.regWrite(6, 0x1000);
    f.bus.write8(0x1000, 0xA9); // LDA # (not NOP/CLV)

    bool wasBefore = f.cpu.isHypervisor();
    f.regs.ioWrite(&f.bus, 0xD640, 0x00);
    // Should be silently ignored — still in user mode
    ASSERT_EQ(f.cpu.isHypervisor(), wasBefore);
}

// HDOS handler tests
TEST_CASE(hdos_get_drive_returns_zero) {
    HyperFixture f;
    HdosHandler hdos;

    // Trap $02 = get default drive
    MOS45GS02 cpu;
    FlatMemoryBus bus("test", 16);
    cpu.setDataBus(&bus);
    cpu.reset();
    cpu.enterHypervisor(0x8000);

    bool handled = hdos.handleTrap(0x02, &cpu);
    ASSERT(handled);
    // Drive 0 returned in A
    ASSERT_EQ((int)cpu.hyperState().regA, 0);
}

TEST_CASE(hdos_close_all) {
    HdosHandler hdos;
    MOS45GS02 cpu;
    FlatMemoryBus bus("test", 16);
    cpu.setDataBus(&bus);
    cpu.reset();
    cpu.enterHypervisor(0x8000);

    bool handled = hdos.handleTrap(0x22, &cpu);
    ASSERT(handled);
    // Carry set = success
    ASSERT((cpu.hyperState().pflags & 0x01) != 0);
}

TEST_CASE(hdos_getdisksize) {
    HdosHandler hdos;
    MOS45GS02 cpu;
    FlatMemoryBus bus("test", 16);
    cpu.setDataBus(&bus);
    cpu.reset();
    cpu.enterHypervisor(0x8000);

    bool handled = hdos.handleTrap(0x08, &cpu);
    ASSERT(handled);
    // Carry set = success
    ASSERT((cpu.hyperState().pflags & 0x01) != 0);
}

TEST_CASE(hdos_unhandled_trap_returns_false) {
    HdosHandler hdos;
    MOS45GS02 cpu;
    FlatMemoryBus bus("test", 16);
    cpu.setDataBus(&bus);
    cpu.reset();
    cpu.enterHypervisor(0x8000);

    // Trap $00 = get version — not virtualized
    bool handled = hdos.handleTrap(0x00, &cpu);
    ASSERT(!handled);
}

// ============================================================================
// DMA State Hypervisor Registers ($D653-$D659) — Issue #111
// ============================================================================

TEST_CASE(hypervisor_dma_state_user_mode_read) {
    HyperFixture f;
    // In user mode, reads to DMA state registers return $00
    uint8_t val = 0xAA;
    ASSERT(f.regs.ioRead(nullptr, 0xD653, &val));
    ASSERT_EQ((int)val, 0x00);
}

TEST_CASE(hypervisor_dma_srcmb_register) {
    // Test $D653 (DMASRCMB) — Source megabyte
    HyperFixture f;
    f.cpu.enterHypervisor(0x8000);

    auto& h = f.cpu.hyperState();
    uint8_t val;

    // Write source MB
    ASSERT(f.regs.ioWrite(nullptr, 0xD653, 0x05));
    ASSERT_EQ((int)h.dmaSrcMB, 0x05);

    // Read it back
    ASSERT(f.regs.ioRead(nullptr, 0xD653, &val));
    ASSERT_EQ((int)val, 0x05);
}

TEST_CASE(hypervisor_dma_dstmb_register) {
    // Test $D654 (DMADSTMB) — Destination megabyte
    HyperFixture f;
    f.cpu.enterHypervisor(0x8000);

    auto& h = f.cpu.hyperState();
    uint8_t val;

    // Write destination MB
    ASSERT(f.regs.ioWrite(nullptr, 0xD654, 0x0A));
    ASSERT_EQ((int)h.dmaDstMB, 0x0A);

    // Read it back
    ASSERT(f.regs.ioRead(nullptr, 0xD654, &val));
    ASSERT_EQ((int)val, 0x0A);
}

TEST_CASE(hypervisor_dma_list_address_28bit) {
    // Test $D655-$D658 (DMALADDR) — DMA list address (28-bit)
    HyperFixture f;
    f.cpu.enterHypervisor(0x8000);

    auto& h = f.cpu.hyperState();
    uint8_t val;

    // Write 28-bit address 0x05100000 with bits clearly separated
    // Byte 0 (bits 7:0): 0x00
    // Byte 1 (bits 15:8): 0x00
    // Byte 2 (bits 23:16): 0x10
    // Nibble (bits 27:24): 0x05
    ASSERT(f.regs.ioWrite(nullptr, 0xD655, 0x00));
    ASSERT(f.regs.ioWrite(nullptr, 0xD656, 0x00));
    ASSERT(f.regs.ioWrite(nullptr, 0xD657, 0x10));
    ASSERT(f.regs.ioWrite(nullptr, 0xD658, 0x05));

    ASSERT_EQ((uint32_t)h.dmaListAddr, 0x05100000u);

    // Read back LSB
    ASSERT(f.regs.ioRead(nullptr, 0xD655, &val));
    ASSERT_EQ((int)val, 0x00);

    // Read back byte 1 (bits 15:8)
    ASSERT(f.regs.ioRead(nullptr, 0xD656, &val));
    ASSERT_EQ((int)val, 0x00);

    // Read back byte 2 (bits 23:16)
    ASSERT(f.regs.ioRead(nullptr, 0xD657, &val));
    ASSERT_EQ((int)val, 0x10);

    // Read back upper nibble (bits 27:24)
    ASSERT(f.regs.ioRead(nullptr, 0xD658, &val));
    ASSERT_EQ((int)val, 0x05);
}

TEST_CASE(hypervisor_dma_list_address_partial_write) {
    // Test partial writes to DMA list address preserve other bytes
    HyperFixture f;
    f.cpu.enterHypervisor(0x8000);

    auto& h = f.cpu.hyperState();

    // Set initial value
    h.dmaListAddr = 0x0FFFFFFF;

    // Write only LSB
    ASSERT(f.regs.ioWrite(nullptr, 0xD655, 0xAA));
    ASSERT_EQ((uint32_t)h.dmaListAddr, 0x0FFFFFAA);

    // Write only MSB byte (bits 23:16)
    ASSERT(f.regs.ioWrite(nullptr, 0xD657, 0xBB));
    ASSERT_EQ((uint32_t)h.dmaListAddr, 0x0FBBFFAA);

    // Write upper nibble (bits 27:24)
    ASSERT(f.regs.ioWrite(nullptr, 0xD658, 0x05));
    ASSERT_EQ((uint32_t)h.dmaListAddr, 0x05BBFFAA);
}

TEST_CASE(hypervisor_dma_list_address_28bit_mask) {
    // Test that upper address bits are masked to 28-bit
    HyperFixture f;
    f.cpu.enterHypervisor(0x8000);

    auto& h = f.cpu.hyperState();

    // Write all bits
    ASSERT(f.regs.ioWrite(nullptr, 0xD655, 0xFF));
    ASSERT(f.regs.ioWrite(nullptr, 0xD656, 0xFF));
    ASSERT(f.regs.ioWrite(nullptr, 0xD657, 0xFF));
    ASSERT(f.regs.ioWrite(nullptr, 0xD658, 0x0F));  // Upper nibble only

    // Should be 28-bit address $0FFFFFFF
    ASSERT_EQ((uint32_t)h.dmaListAddr, 0x0FFFFFFFU);
}

TEST_CASE(hypervisor_dma_state_all_registers) {
    // Test all DMA state registers together
    HyperFixture f;
    f.cpu.enterHypervisor(0x8000);

    auto& h = f.cpu.hyperState();
    uint8_t val;

    // Set complete DMA state
    ASSERT(f.regs.ioWrite(nullptr, 0xD653, 0x02));  // Src MB
    ASSERT(f.regs.ioWrite(nullptr, 0xD654, 0x03));  // Dst MB
    ASSERT(f.regs.ioWrite(nullptr, 0xD655, 0x00));  // List addr LSB
    ASSERT(f.regs.ioWrite(nullptr, 0xD656, 0x10));  // List addr mid
    ASSERT(f.regs.ioWrite(nullptr, 0xD657, 0x20));  // List addr high
    ASSERT(f.regs.ioWrite(nullptr, 0xD658, 0x04));  // List addr upper

    // Verify all values
    ASSERT_EQ((int)h.dmaSrcMB, 0x02);
    ASSERT_EQ((int)h.dmaDstMB, 0x03);
    ASSERT_EQ((uint32_t)h.dmaListAddr, 0x04201000u);

    // Read back all values
    ASSERT(f.regs.ioRead(nullptr, 0xD653, &val));
    ASSERT_EQ((int)val, 0x02);
    ASSERT(f.regs.ioRead(nullptr, 0xD654, &val));
    ASSERT_EQ((int)val, 0x03);
    ASSERT(f.regs.ioRead(nullptr, 0xD655, &val));
    ASSERT_EQ((int)val, 0x00);
    ASSERT(f.regs.ioRead(nullptr, 0xD656, &val));
    ASSERT_EQ((int)val, 0x10);
    ASSERT(f.regs.ioRead(nullptr, 0xD657, &val));
    ASSERT_EQ((int)val, 0x20);
    ASSERT(f.regs.ioRead(nullptr, 0xD658, &val));
    ASSERT_EQ((int)val, 0x04);
}

// ---------------------------------------------------------------------------
// $D64A-$D64F: MAP save registers (MAP A/X/Y/Z encoding, per gs4510.vhdl)
// ---------------------------------------------------------------------------

struct HyperMapFixture : HyperFixture {
    SparseMemoryBus physBus{"phys", 28};
    MapMmu mmu{"mmu", &physBus};
    HyperMapFixture() { cpu.setMapMmu(&mmu); }
};

TEST_CASE(hypervisor_map_save_register_layout) {
    HyperMapFixture f;
    MapState ms;
    memset(&ms, 0, sizeof(ms));
    for (int i = 0; i < 4; i++) ms.offsets[i] = 0x52300;  // MAP A=$23 X=$35
    for (int i = 4; i < 8; i++) ms.offsets[i] = 0x9AB00;  // MAP Y=$AB Z=$C9
    ms.enables      = 0xC3;
    ms.megabyteLow  = 0x01u << 20;
    ms.megabyteHigh = 0xFFu << 20;
    f.mmu.setMapState(ms);

    f.cpu.enterHypervisor(0x8000);

    uint8_t val;
    f.regs.ioRead(nullptr, 0xD64A, &val); ASSERT_EQ((int)val, 0x35);
    f.regs.ioRead(nullptr, 0xD64B, &val); ASSERT_EQ((int)val, 0x23);
    f.regs.ioRead(nullptr, 0xD64C, &val); ASSERT_EQ((int)val, 0xC9);
    f.regs.ioRead(nullptr, 0xD64D, &val); ASSERT_EQ((int)val, 0xAB);
    f.regs.ioRead(nullptr, 0xD64E, &val); ASSERT_EQ((int)val, 0x01);
    f.regs.ioRead(nullptr, 0xD64F, &val); ASSERT_EQ((int)val, 0xFF);
}

TEST_CASE(hypervisor_map_save_registers_restored_on_exit) {
    HyperMapFixture f;
    f.cpu.enterHypervisor(0x8000);

    f.regs.ioWrite(nullptr, 0xD64A, 0xF2);  // enables 0-3, offset bits 19:16 = 2
    f.regs.ioWrite(nullptr, 0xD64B, 0x40);
    f.regs.ioWrite(nullptr, 0xD64C, 0x81);  // enable block 7, offset bits 19:16 = 1
    f.regs.ioWrite(nullptr, 0xD64D, 0x20);
    f.regs.ioWrite(nullptr, 0xD64E, 0x80);
    f.regs.ioWrite(nullptr, 0xD64F, 0x02);
    f.regs.ioWrite(nullptr, 0xD67F, 0x00);  // leave hypervisor

    ASSERT(!f.cpu.isHypervisor());
    const MapState& ms = f.mmu.getMapState();
    ASSERT_EQ((int)ms.enables, 0x8F);
    for (int i = 0; i < 4; i++) ASSERT_EQ((int)ms.offsets[i], 0x24000);
    for (int i = 4; i < 8; i++) ASSERT_EQ((int)ms.offsets[i], 0x12000);
    ASSERT_EQ((int)(ms.megabyteLow >> 20), 0x80);
    ASSERT_EQ((int)(ms.megabyteHigh >> 20), 0x02);
}

TEST_CASE(hypervisor_entry_map_and_flags_per_vhdl) {
    HyperMapFixture f;
    MapState ms;
    memset(&ms, 0, sizeof(ms));
    for (int i = 0; i < 8; i++) ms.offsets[i] = 0x12300;
    ms.enables     = 0xFF;
    ms.megabyteLow = 0x04u << 20;
    f.mmu.setMapState(ms);

    f.cpu.enterHypervisor(0x8000);

    const MapState& h = f.mmu.getMapState();
    // Lower 32KB mapping kept; blocks 4-5 map to hypervisor memory at $FFF8000
    ASSERT_EQ((int)h.enables, 0x3F);
    ASSERT_EQ((int)h.offsets[0], 0x12300);
    ASSERT_EQ((int)h.megabyteLow, 0x04 << 20);
    ASSERT_EQ((int)f.mmu.resolvePhysical(0x8000), 0x0FFF8000);
    ASSERT_EQ((int)f.mmu.resolvePhysical(0xBFFF), 0x0FFFBFFF);
    // 8-bit stack at $BEFF, base page $BF, I set, D clear
    ASSERT((f.cpu.regRead(7) & 0x20) != 0);
    ASSERT((f.cpu.regRead(7) & 0x04) != 0);
    ASSERT((f.cpu.regRead(7) & 0x08) == 0);
    ASSERT_EQ((int)f.cpu.regRead(5), 0xBEFF);
    ASSERT_EQ((int)f.cpu.regRead(4), 0xBF);
}

TEST_CASE(hypervisor_entry_clears_megabyte_ff_low_mapping) {
    HyperMapFixture f;
    MapState ms;
    memset(&ms, 0, sizeof(ms));
    ms.megabyteLow = 0xFFu << 20;
    f.mmu.setMapState(ms);
    f.cpu.enterHypervisor(0x8000);
    ASSERT_EQ((int)f.mmu.getMapState().megabyteLow, 0);
}

TEST_CASE(hypervisor_tab_does_not_exit) {
    HyperFixture f;
    f.cpu.enterHypervisor(0x8000);
    f.bus.write8(0x9000, 0xA9); f.bus.write8(0x9001, 0x00);  // LDA #$00
    f.bus.write8(0x9002, 0x5B);                              // TAB
    f.cpu.setPc(0x9000);
    f.cpu.step(); f.cpu.step();
    ASSERT(f.cpu.isHypervisor());
    ASSERT_EQ((int)f.cpu.regRead(4), 0x00);
}

// NOP; STA [zp],Z in hypervisor mode: the 32-bit pointer is read from the
// hypervisor's base page ($BF, hypervisor RAM), not from physical $0BFxx.
// HYPPO loads MEGA65.ROM into $0020000 with this loop (dos_readfileintomemory).
TEST_CASE(gs02_flat_store_pointer_from_hypervisor_base_page) {
    SparseMemoryBus phys("phys", 28);
    std::vector<uint8_t> ram(0x40000, 0);
    phys.addRegion(0, (uint32_t)ram.size(), ram.data(), true);
    MapMmu mmu("mmu", &phys);
    std::vector<uint8_t> hyper(16384, 0);
    MOS45GS02 cpu;
    cpu.setDataBus(&mmu);
    cpu.setCodeBus(&mmu);
    cpu.setMapMmu(&mmu);
    cpu.setHypervisorRom(hyper.data(), (uint32_t)hyper.size());
    mmu.setHypervisorOverlay([&cpu]() { return cpu.isHypervisor(); }, cpu.hyperRam(), 0x8000, 16384);
    cpu.reset();                       // enters the hypervisor at $8100, B = $BF
    ASSERT(cpu.isHypervisor());

    uint8_t* h = cpu.hyperRam();
    const uint8_t code[] = { 0xA3, 0x05, 0xA9, 0x5A, 0xEA, 0x92, 0x18 };  // LDZ #5; LDA #$5A; STA [$18],Z
    std::memcpy(h + 0x100, code, sizeof code);
    h[0x3F18] = 0x00; h[0x3F19] = 0x00; h[0x3F1A] = 0x02; h[0x3F1B] = 0x00;  // $BF18 -> $0020000
    ram[0x0BF18] = 0x00; ram[0x0BF19] = 0x10; ram[0x0BF1A] = 0x00; ram[0x0BF1B] = 0x00;  // decoy at phys $0BF18

    for (int i = 0; i < 3; i++) cpu.step();
    ASSERT_EQ((int)ram[0x20005], 0x5A);
    ASSERT_EQ((int)ram[0x01005], 0x00);
}
