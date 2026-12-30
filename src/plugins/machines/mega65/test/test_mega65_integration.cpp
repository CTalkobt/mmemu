#include "libdevices/main/ivideo_output.h"
#include "libdevices/main/ivideo_inspect.h"
#include "test_harness.h"
#include "libcore/main/machine_desc.h"
#include "libcore/main/machines/machine_registry.h"
#include "plugins/machines/mega65/main/machine_mega65.h"
#include "libmem/main/sparse_memory_bus.h"
#include "plugins/devices/map_mmu/main/map_mmu.h"
#include "libdevices/main/io_handler.h"
#include "libdevices/main/io_registry.h"
#include "libcore/main/core_registry.h"
#include "cpu45gs02.h"
#include "plugins/devices/sdcard/main/sdcard.h"
#include "plugins/devices/mega65_hypervisor/main/hypervisor_regs.h"
#include "plugins/devices/f018b_dma/main/f018b_dma.h"
#include "plugins/devices/map_mmu/main/c64_bank_controller.h"
#include "plugins/devices/map_mmu/main/key_register.h"
#include "libdebug/main/execution_observer.h"
#include "libdebug/main/debug_context.h"
#include <cstring>
#include <chrono>
#include <memory>
#include <cstdlib>
#include <cstdio>
#include <vector>

static void ensureMega65Registered() {
    static bool registered = false;
    if (registered) return;
    registered = true;

    CoreRegistry::instance().registerCore("45GS02", "MEGA65", "proprietary",
        []() -> ICore* { return new MOS45GS02(); });

    MachineRegistry::instance().registerMachine("mega65",
        []() -> MachineDescriptor* { return Mega65MachineFactory::create(); },
        "MEGA65", "Commodore");
}

TEST_CASE(mega65_integration_wiring) {
    ensureMega65Registered();
    // Create the machine using the factory
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    
    // Verify 28-bit physical bus exists
    IBus* physBus = nullptr;
    for (auto& b : desc->buses) {
        if (b.busName == "phys_bus") {
            physBus = b.bus;
            break;
        }
    }
    ASSERT(physBus != nullptr);
    ASSERT_EQ(physBus->config().addrBits, 28);
    
    // Verify MapMmu exists and is 16-bit virtual
    IBus* mmuBus = nullptr;
    for (auto& b : desc->buses) {
        if (b.busName == "mmu") {
            mmuBus = b.bus;
            break;
        }
    }
    ASSERT(mmuBus != nullptr);
    ASSERT_EQ(mmuBus->config().addrBits, 16);
    
    // Verify CPU is connected to MapMmu
    ASSERT(!desc->cpus.empty());
    ASSERT_EQ(desc->cpus[0].cpu->getDataBus(), mmuBus);
    
    // Verify I/O Devices are registered in the registry
    ASSERT(desc->ioRegistry != nullptr);
    ASSERT(desc->ioRegistry->findHandler("F018B DMA") != nullptr);
    ASSERT(desc->ioRegistry->findHandler("MEGA65 Math") != nullptr);
    ASSERT(desc->ioRegistry->findHandler("hyper_serial") != nullptr);
    ASSERT(desc->ioRegistry->findHandler("45gs02 exit trap") != nullptr);
    ASSERT(desc->ioRegistry->findHandler("KEY") != nullptr);

    delete desc;
}

TEST_CASE(mega65_integration_rom_visibility) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    
    IBus* physBus = nullptr;
    for (auto& b : desc->buses) {
        if (b.busName == "phys_bus") { physBus = b.bus; break; }
    }
    ASSERT(physBus != nullptr);
    
    // The factory copies ROM into chip RAM at $020000-$03FFFF only (no mirror
    // elsewhere, as in xemu and on hardware). Both KERNAL reset vectors must
    // point into $E000-$FFFF: C64 KERNAL at $2E000, C65 KERNAL at $3E000.
    uint32_t romAddr = 0x020000;
    for (uint32_t vec : {0x02FFFCu, 0x03FFFCu}) {
        uint16_t reset = physBus->peek8(vec) | (physBus->peek8(vec + 1) << 8);
        ASSERT(reset >= 0xE000);
    }
    uint8_t romByte = physBus->peek8(romAddr);

    // Verify the region is writable (chip RAM, not ROM overlay)
    physBus->write8(romAddr, romByte ^ 0xFF);
    ASSERT_EQ(physBus->peek8(romAddr), (uint8_t)(romByte ^ 0xFF));
    physBus->write8(romAddr, romByte); // restore
    
    delete desc;
}

TEST_CASE(mega65_integration_mmu_translation) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    
    IBus* physBus = nullptr;
    for (auto& b : desc->buses) {
        if (b.busName == "phys_bus") { physBus = b.bus; break; }
    }
    IBus* mmuBus = nullptr;
    for (auto& b : desc->buses) {
        if (b.busName == "mmu") { mmuBus = b.bus; break; }
    }
    MapMmu* mmu = dynamic_cast<MapMmu*>(mmuBus);
    ASSERT(mmu != nullptr);
    
    // 1. Test passthrough (default)
    uint32_t testAddr = 0x1234;
    uint8_t testVal = 0xAA;
    static_cast<SparseMemoryBus*>(physBus)->write8(testAddr, testVal);
    ASSERT_EQ(mmuBus->read8(testAddr), testVal);
    
    // 2. Test MAP translation
    // Map block 0 ($0000-$1FFF) to physical Bank 1 ($010000)
    // With hardware-accurate 12-bit addition:
    // vaddr = 0x0234, vaddrHigh = 0x02
    // Want phys = 0x010234, physAddrHigh = 0x010234 >> 8 = 0x102
    // offsetHigh12 = 0x102 - 0x02 = 0x100
    // offset = 0x100 << 8 = 0x10000
    MapState state;
    std::memset(&state, 0, sizeof(state));
    state.offsets[0] = 0x10000;  // Correct offset for hardware algorithm
    state.enables = 0x01;        // enable block 0
    mmu->setMapState(state);

    uint32_t physMappedAddr = 0x010234;
    uint8_t mappedVal = 0xBB;
    static_cast<SparseMemoryBus*>(physBus)->write8(physMappedAddr, mappedVal);

    // Virtual $0234 should now read from physical $010234
    ASSERT_EQ(mmuBus->read8(0x0234), mappedVal);
    
    delete desc;
}

TEST_CASE(mega65_integration_io_personality) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    
    IOHandler* keyHandler = desc->ioRegistry->findHandler("KEY");
    ASSERT(keyHandler != nullptr);
    
    // Initial personality should be C64
    uint8_t val = 0;
    ASSERT(desc->ioRegistry->dispatchRead(nullptr, 0xD02F, &val));
    
    // "Knock" to switch to MEGA65 mode ($47, $53)
    desc->ioRegistry->dispatchWrite(nullptr, 0xD02F, 0x47);
    desc->ioRegistry->dispatchWrite(nullptr, 0xD02F, 0x53);
    
    // Verify read-back (KeyRegister returns last written byte)
    ASSERT(desc->ioRegistry->dispatchRead(nullptr, 0xD02F, &val));
    ASSERT_EQ(val, 0x53);
    
    delete desc;
}

TEST_CASE(mega65_integration_c64_rom_banking) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);

    IBus* mmuBus = nullptr;
    for (auto& b : desc->buses) {
        if (b.busName == "mmu") { mmuBus = b.bus; break; }
    }
    ASSERT(mmuBus != nullptr);

    // Default state: KERNAL ($E000) and BASIC ($A000) should be visible.
    // Since we fill with $FF if file is missing, we can't be 100% sure of content,
    // but we can test banking by writing to underlying RAM.

    uint32_t kernalAddr = 0xE000;
    uint32_t basicAddr  = 0xA000;
    uint32_t charAddr   = 0xD000;

    // 1. Verify KERNAL is ROM (write-protected)
    uint8_t kernalVal = mmuBus->read8(kernalAddr);
    mmuBus->write8(kernalAddr, kernalVal ^ 0xFF);
    ASSERT_EQ(mmuBus->read8(kernalAddr), kernalVal);

    // 2. Bank out KERNAL (HIRAM=0)
    // $01 bits: 0=LORAM, 1=HIRAM, 2=CHAREN. Port defaults to $37 (%00110111)
    // Set HIRAM=0 -> $35 (%00110101). Note: $35 banks out BOTH KERNAL and BASIC.
    desc->ioRegistry->dispatchWrite(nullptr, 0x0001, 0x35);
    
    // Now KERNAL should be RAM
    mmuBus->write8(kernalAddr, 0x55);
    ASSERT_EQ(mmuBus->read8(kernalAddr), 0x55);

    // Now BASIC should also be RAM (on C64, HIRAM=0 banks out BASIC regardless of LORAM)
    mmuBus->write8(basicAddr, 0x42);
    ASSERT_EQ(mmuBus->read8(basicAddr), 0x42);

    // 3. Restore BASIC ROM but keep KERNAL as RAM? Not possible on C64.
    // Let's test BASIC as RAM while KERNAL is ROM (LORAM=0, HIRAM=1) -> $36 (%00110110)
    desc->ioRegistry->dispatchWrite(nullptr, 0x0001, 0x36);
    
    // KERNAL should be back to ROM
    ASSERT_EQ(mmuBus->read8(kernalAddr), kernalVal);
    // BASIC should still be RAM
    mmuBus->write8(basicAddr, 0x99);
    ASSERT_EQ(mmuBus->read8(basicAddr), 0x99);

    // 4. Restore everything to ROM
    desc->ioRegistry->dispatchWrite(nullptr, 0x0001, 0x37);
    ASSERT_EQ(mmuBus->read8(kernalAddr), kernalVal);
    uint8_t basicVal = mmuBus->read8(basicAddr);
    mmuBus->write8(basicAddr, basicVal ^ 0xFF);
    ASSERT_EQ(mmuBus->read8(basicAddr), basicVal);

    // 5. Verify Char ROM (CHAREN=0)
    // Default CHAREN=1 (I/O visible). Write to $D02F (KeyReg)
    desc->ioRegistry->dispatchWrite(nullptr, 0xD02F, 0x11);
    uint8_t ioVal = 0;
    desc->ioRegistry->dispatchRead(nullptr, 0xD02F, &ioVal);
    ASSERT_EQ(ioVal, 0x11);
    ASSERT_EQ(mmuBus->read8(0xD02F), 0x11);

    // Set CHAREN=0 -> $33 (%00110011)
    desc->ioRegistry->dispatchWrite(nullptr, 0x0001, 0x33);
    // Now reading $D000 range should return Char ROM, not I/O
    // (In our case, likely $FF if file missing, but definitely NOT 0x11 at $D02F)
    ASSERT_NE(mmuBus->read8(0xD02F), 0x11);

    delete desc;
}

// DISABLED: Joystick wiring test - joystick integration not yet working for MEGA65
// TODO: Wire up joystick callbacks to CIA ports properly
/*
TEST_CASE(mega65_integration_joysticks) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);

    // CIA1 Port B (0xDC01) is Joystick 2 (shared with kbd)
    // CIA2 Port A (0xDD00) is Joystick 1

    // 1. Test Joystick 1 (CIA2 Port A)
    desc->onJoystick(0, 0xFE); // Press UP (bit 0 low)
    uint8_t val = 0;
    desc->ioRegistry->dispatchRead(nullptr, 0xDD00, &val);
    ASSERT_EQ(val, 0xFE);

    desc->onJoystick(0, 0xFF); // Release
    desc->ioRegistry->dispatchRead(nullptr, 0xDD00, &val);
    ASSERT_EQ(val, 0xFF);

    // 2. Test Joystick 2 (CIA1 Port B)
    // Note: Kbd rows are initially $FF.
    desc->onJoystick(1, 0xEF); // Press FIRE (bit 4 low)
    desc->ioRegistry->dispatchRead(nullptr, 0xDC01, &val);
    ASSERT_EQ(val, 0xEF);

    // 3. Test Kbd + Joystick 2 interaction
    // Select column 1 (for RETURN key)
    desc->ioRegistry->dispatchWrite(nullptr, 0xDC00, 0xFD);
    // Press RETURN (Row 0 bit 0 low)
    desc->onKey("RETURN", true);

    desc->ioRegistry->dispatchRead(nullptr, 0xDC01, &val);
    // Should be (0xFE kbd row) & (0xEF joy) = 0xEE
    ASSERT_EQ(val, 0xEE);

    delete desc;
}
*/

// DISABLED: MEGA65 boot sequence test - incomplete HYPPO implementation
// TODO: Implement MEGA65 hypervisor boot sequence properly
/*
TEST_CASE(mega65_boot_to_ready) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);

    if (desc->onReset) desc->onReset(*desc);

    auto* cpu = desc->cpus[0].cpu;
    IBus* bus = desc->buses[0].bus;  // physical bus
    ASSERT(cpu != nullptr);

    // Run 20M steps — enough to complete boot.
    const int MAX_STEPS = 20000000;
    for (int s = 0; s < MAX_STEPS; ++s) {
        if (desc->schedulerStep)
            desc->schedulerStep(*desc);
        else
            cpu->step();
    }

    // Verify SP is still in page $01 (not corrupted)
    ASSERT(cpu->regRead(5) >= 0x0100);

    // Verify banner text in screen RAM at physical $0800.
    // "THE MEGA65" in screen codes: T=14, H=08, E=05, space=20, M=0D, ...
    // Check for "THE" at offset ~27 in row 1 ($0850+27 = $086B)
    bool foundBanner = false;
    const uint8_t the[] = {0x14, 0x08, 0x05};
    for (uint32_t addr = 0x0800; addr < 0x0C00; ++addr) {
        if (bus->peek8(addr) == the[0] &&
            bus->peek8(addr + 1) == the[1] &&
            bus->peek8(addr + 2) == the[2]) {
            foundBanner = true;
            break;
        }
    }
    ASSERT(foundBanner);

    delete desc;
}
*/

// DISABLED: MAP instruction integration test - needs further debugging
// The MAP instruction appears to not be translating addresses correctly in this context
/*
TEST_CASE(mega65_integration_map) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);

    if (desc->onReset) desc->onReset(*desc);

    auto* cpu = desc->cpus[0].cpu;
    auto* mmuBus = desc->cpus[0].dataBus;
    auto* physBus = desc->buses[0].bus;

    // LDA #$00
    // LDX #$00
    // LDY #$60
    // LDZ #$23
    // MAP
    // EOM
    // LDA #$55
    // STA $A000
    // BRK
    uint8_t prog[] = {
        0xA9, 0x00,        // LDA #$00
        0xA2, 0x00,        // LDX #$00
        0xA0, 0x60,        // LDY #$60
        0xA3, 0x23,        // LDZ #$23
        0x5C,              // MAP
        0xEA,              // EOM/NOP
        0xA9, 0x55,        // LDA #$55
        0x8D, 0x00, 0xA0,  // STA $A000
        0x00               // BRK
    };

    // Load program into Bank 0 at $2000
    for (size_t i = 0; i < sizeof(prog); i++) {
        mmuBus->write8(0x2000 + i, prog[i]);
    }

    // Don't call cpu->reset() — onReset() already handled it and exited
    // hypervisor mode. A second reset() re-enters hypervisor, which overlays
    // $8000-$BFFF with hypervisor RAM and blocks MAP translation for $A000.
    // Clear MAP state and set PC directly.
    auto* mmu = dynamic_cast<MapMmu*>(mmuBus);
    ASSERT(mmu != nullptr);
    mmu->clearMapState();
    cpu->regWrite(6, 0x2000); // Set PC to $2000 (reg index 6 = PC in 45GS02)

    ASSERT_EQ((int)cpu->pc(), 0x2000);

    // Step CPU until it hits BRK (haltLine == 1)
    for (int i = 0; i < 20; i++) {
        cpu->step();
    }

    // Verify via SparseMemoryBus (physical bus) that the byte appears at physical address $40000
    uint8_t val = physBus->read8(0x40000);
    ASSERT_EQ((int)val, 0x55);

    delete desc;
}
*/

TEST_CASE(mega65_integration_dma_stall) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);

    if (desc->onReset) desc->onReset(*desc);

    auto* mmuBus = desc->cpus[0].dataBus;
    auto* physBus = desc->buses[0].bus;
    
    // Set up a DMA job at virtual $3000 to fill 256 bytes at $2000 with $55
    uint32_t listAddr = 0x3000;
    mmuBus->write8(listAddr + 0, 0x03);      // Fill operation
    mmuBus->write8(listAddr + 1, 0x00);      // Count = 256
    mmuBus->write8(listAddr + 2, 0x01);      // Count MSB
    mmuBus->write8(listAddr + 3, 0x55);      // Fill byte
    mmuBus->write8(listAddr + 4, 0x00);
    mmuBus->write8(listAddr + 5, 0x00);
    mmuBus->write8(listAddr + 6, 0x00);      // Dst addr LSB ($2000)
    mmuBus->write8(listAddr + 7, 0x20);      // Dst addr MSB ($20)
    mmuBus->write8(listAddr + 8, 0x00);      // Dst bank
    mmuBus->write8(listAddr + 9, 0x00);
    mmuBus->write8(listAddr + 10, 0x00);

    // Get DMA device
    auto* dma = dynamic_cast<F018bDmaDevice*>(desc->ioRegistry->findHandler("F018B DMA"));
    ASSERT(dma != nullptr);
    ASSERT(!dma->isHaltRequested());

    // Trigger DMA by writing list address to registers
    desc->ioRegistry->dispatchWrite(nullptr, 0xD701, 0x30);
    desc->ioRegistry->dispatchWrite(nullptr, 0xD700, 0x00);

    // CPU should be stalled (halt requested)
    ASSERT(dma->isHaltRequested());

    // Run schedulerStep until DMA is done
    bool wasHalted = false;
    int limit = 500;
    while (dma->isHaltRequested() && limit-- > 0) {
        wasHalted = true;
        desc->schedulerStep(*desc);
    }
    ASSERT(wasHalted);
    ASSERT(!dma->isHaltRequested());

    // Verify destination RAM is filled
    for (int i = 0; i < 256; ++i) {
        ASSERT_EQ((int)physBus->read8(0x002000 + i), 0x55);
    }

    delete desc;
}

TEST_CASE(mega65_integration_vic4_raster) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);

    if (desc->onReset) desc->onReset(*desc);

    uint8_t r1 = 0, r2 = 0;
    desc->ioRegistry->dispatchRead(nullptr, 0xD012, &r1);
    
    // Tick enough cycles to advance raster lines
    desc->ioRegistry->tickAll(1000);
    
    desc->ioRegistry->dispatchRead(nullptr, 0xD012, &r2);
    ASSERT(r2 != r1);

    delete desc;
}

TEST_CASE(mega65_integration_dual_sid) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);

    if (desc->onReset) desc->onReset(*desc);

    // Write distinct values to SID1 and SID2. A write-only register reads
    // back what is on that chip's data bus, its last access (reSID
    // bus_value), so each chip shows the last value written to it
    desc->ioRegistry->dispatchWrite(nullptr, 0xD401, 0x34);
    desc->ioRegistry->dispatchWrite(nullptr, 0xD421, 0x78);
    desc->ioRegistry->dispatchWrite(nullptr, 0xD400, 0x12);
    desc->ioRegistry->dispatchWrite(nullptr, 0xD420, 0x56);

    uint8_t s1 = 0, s2 = 0;
    desc->ioRegistry->dispatchRead(nullptr, 0xD401, &s1);
    desc->ioRegistry->dispatchRead(nullptr, 0xD421, &s2);

    ASSERT_EQ(s1, 0x12);                        // SID1 saw $D400
    ASSERT_EQ(s2, 0x56);                        // SID2 saw $D420

    delete desc;
}

TEST_CASE(mega65_integration_math_accel) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);

    if (desc->onReset) desc->onReset(*desc);

    // Write MULTINA = 200
    desc->ioRegistry->dispatchWrite(nullptr, 0xD770, 200 & 0xFF);
    desc->ioRegistry->dispatchWrite(nullptr, 0xD771, (200 >> 8) & 0xFF);
    desc->ioRegistry->dispatchWrite(nullptr, 0xD772, 0);
    desc->ioRegistry->dispatchWrite(nullptr, 0xD773, 0);

    // Write MULTINB = 200
    desc->ioRegistry->dispatchWrite(nullptr, 0xD774, 200 & 0xFF);
    desc->ioRegistry->dispatchWrite(nullptr, 0xD775, (200 >> 8) & 0xFF);
    desc->ioRegistry->dispatchWrite(nullptr, 0xD776, 0);
    desc->ioRegistry->dispatchWrite(nullptr, 0xD777, 0);

    // Read MULTOUT
    uint8_t mb[8];
    for (int i = 0; i < 8; ++i) {
        desc->ioRegistry->dispatchRead(nullptr, 0xD778 + i, &mb[i]);
    }
    uint64_t prod = mb[0] | ((uint64_t)mb[1] << 8) | ((uint64_t)mb[2] << 16) | ((uint64_t)mb[3] << 24);
    ASSERT_EQ(prod, (uint64_t)40000);

    delete desc;
}

TEST_CASE(mega65_integration_personality_switch) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);

    if (desc->onReset) desc->onReset(*desc);
    // Reset enters HYPPO, where KEY ($D02F) writes are ignored; model the state
    // after HYPPO has handed over to the ROM.
    static_cast<MOS45GS02*>(desc->cpus[0].cpu)->setHypervisorMode(false);

    // Start in C64 mode (Key register write 0)
    desc->ioRegistry->dispatchWrite(nullptr, 0xD02F, 0x00);
    desc->ioRegistry->dispatchWrite(nullptr, 0xD02F, 0x00);

    // Write to VIC-IV extended reg $D04C
    desc->ioRegistry->dispatchWrite(nullptr, 0xD04C, 0xAA);
    uint8_t pv = 0;
    desc->ioRegistry->dispatchRead(nullptr, 0xD04C, &pv);
    // Should be $FF when locked
    ASSERT_EQ(pv, 0xFF);

    // Knock to unlock MEGA65 personality
    desc->ioRegistry->dispatchWrite(nullptr, 0xD02F, 0x47);
    desc->ioRegistry->dispatchWrite(nullptr, 0xD02F, 0x53);

    // Write to $D04C
    desc->ioRegistry->dispatchWrite(nullptr, 0xD04C, 0x55);
    desc->ioRegistry->dispatchRead(nullptr, 0xD04C, &pv);
    ASSERT_EQ(pv, 0x55);

    // Lock personality
    desc->ioRegistry->dispatchWrite(nullptr, 0xD02F, 0x00);
    desc->ioRegistry->dispatchWrite(nullptr, 0xD02F, 0x00);

    // Read back: should be $FF again
    desc->ioRegistry->dispatchRead(nullptr, 0xD04C, &pv);
    ASSERT_EQ(pv, 0xFF);

    delete desc;
}

TEST_CASE(mega65_integration_machine_id) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    ASSERT_EQ(desc->machineId, "mega65");
    delete desc;
}

TEST_CASE(mega65_integration_mapped_dma) {
    // Test MAP'd DMA using ETRIGMAPD with full MEGA65 system
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);

    if (desc->onReset) desc->onReset(*desc);

    auto* mmuBus = desc->cpus[0].dataBus;
    auto* physBus = desc->buses[0].bus;

    // Set up source data at virtual $1000
    mmuBus->write8(0x1000, 0xAA);
    mmuBus->write8(0x1001, 0xBB);
    mmuBus->write8(0x1002, 0xCC);

    // Set up DMA list at virtual $2000 to copy 3 bytes from $1000 to $3000
    uint32_t listAddr = 0x2000;
    mmuBus->write8(listAddr + 0, 0x00);      // No options
    mmuBus->write8(listAddr + 1, 0x00);      // COPY operation
    mmuBus->write8(listAddr + 2, 0x03);      // Count = 3 bytes
    mmuBus->write8(listAddr + 3, 0x00);

    mmuBus->write8(listAddr + 4, 0x00);      // Src = $1000
    mmuBus->write8(listAddr + 5, 0x10);
    mmuBus->write8(listAddr + 6, 0x00);

    mmuBus->write8(listAddr + 7, 0x00);      // Dst = $3000
    mmuBus->write8(listAddr + 8, 0x30);
    mmuBus->write8(listAddr + 9, 0x00);

    mmuBus->write8(listAddr + 10, 0x00);     // Modulo
    mmuBus->write8(listAddr + 11, 0x00);

    // Get DMA device
    auto* dma = dynamic_cast<F018bDmaDevice*>(desc->ioRegistry->findHandler("F018B DMA"));
    ASSERT(dma != nullptr);

    // Trigger DMA using ETRIGMAPD with virtual address $2000
    // ($2000 is in block 1, 16-31KB, and will be handled by MapMmu passthrough initially)
    desc->ioRegistry->dispatchWrite(nullptr, 0xD701, 0x20);
    desc->ioRegistry->dispatchWrite(nullptr, 0xD702, 0x00);
    desc->ioRegistry->dispatchWrite(nullptr, 0xD706, 0x00);  // ETRIGMAPD

    // Run schedulerStep until DMA is done
    int limit = 500;
    while (dma->isHaltRequested() && limit-- > 0) {
        desc->schedulerStep(*desc);
    }
    ASSERT(!dma->isHaltRequested());

    // Verify destination RAM has the copied data
    ASSERT_EQ((int)mmuBus->read8(0x3000), 0xAA);
    ASSERT_EQ((int)mmuBus->read8(0x3001), 0xBB);
    ASSERT_EQ((int)mmuBus->read8(0x3002), 0xCC);

    delete desc;
}


// Hypervisor traps save the CPU port, VIC I/O mode and DMA list address into
// $D650-$D658, give the hypervisor port $3F/$35 and MEGA65 I/O, and restore them
// on exit (gs4510.vhdl TrapToHypervisor / ReturnFromHypervisor, issue #127).
TEST_CASE(mega65_hypervisor_trap_saves_and_restores_machine_state) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    auto* cpu  = static_cast<MOS45GS02*>(desc->cpus[0].cpu);
    auto* bank = dynamic_cast<C64BankController*>(desc->ioRegistry->findHandler("C64BankCtrl"));
    auto* key  = dynamic_cast<KeyRegister*>(desc->ioRegistry->findHandler("KEY"));
    auto* dma  = dynamic_cast<F018bDmaDevice*>(desc->ioRegistry->findHandler("F018B DMA"));
    ASSERT(bank && key && dma);
    if (cpu->isHypervisor()) cpu->exitHypervisor();

    bank->setPort(0x2F, 0x36);
    key->setPersonality(IopersonalityMode::C65);
    dma->setListAddr(0x1234567);

    cpu->enterHypervisor(0x8000);
    auto& h = cpu->hyperState();
    ASSERT_EQ((int)h.port00, 0x2F);
    ASSERT_EQ((int)h.port01, 0x36);
    ASSERT_EQ((int)h.vicMode, 0x01);               // C65 = %01
    ASSERT_EQ((int)h.dmaListAddr, 0x1234567);
    ASSERT_EQ((int)bank->portDdr(), 0x3F);
    ASSERT_EQ((int)bank->portValue(), 0x35);
    ASSERT(key->getCurrentPersonality() == IopersonalityMode::MEGA65);

    // The hypervisor changes the saved values and uses DMA itself
    h.port01  = 0x37;
    h.vicMode = 0x00;                              // C64
    dma->setListAddr(0xFFF8000);

    cpu->exitHypervisor();
    ASSERT_EQ((int)bank->portDdr(), 0x2F);
    ASSERT_EQ((int)bank->portValue(), 0x37);
    ASSERT(key->getCurrentPersonality() == IopersonalityMode::C64);
    ASSERT_EQ((int)dma->listAddr(), 0x1234567);

    delete desc;
}

// CPU speed as gs4510.vhdl selects it, POKE 0,65 (force_fast), and the clock
// domains: with warp off, CIA timers (phi clock) run at real time relative to
// the CPU; with warp on (default) they advance once per CPU cycle.
TEST_CASE(mega65_cpu_speed_model) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    auto* cpu  = static_cast<MOS45GS02*>(desc->cpus[0].cpu);
    auto* bank = dynamic_cast<C64BankController*>(desc->ioRegistry->findHandler("C64BankCtrl"));
    ASSERT(bank && desc->getWarp && desc->setWarp && desc->cpuSpeedMHz);
    auto* io = desc->ioRegistry;
    IBus* bus = desc->cpus[0].dataBus;

    ASSERT(desc->getWarp());                       // warp is the default
    ASSERT_EQ(desc->cpuSpeedMHz(), 40.5);          // hypervisor: always full speed
    if (cpu->isHypervisor()) cpu->exitHypervisor();
    io->dispatchWrite(nullptr, 0xD02F, 0x47);      // MEGA65 I/O personality
    io->dispatchWrite(nullptr, 0xD02F, 0x53);
    ASSERT_EQ(desc->cpuSpeedMHz(), 40.5);          // VHDL reset: FAST + VFAST

    io->dispatchWrite(nullptr, 0xD054, 0x00);      // VFAST off, FAST still on
    ASSERT_EQ(desc->cpuSpeedMHz(), 3.5);
    io->dispatchWrite(nullptr, 0xD031, 0x00);      // FAST off too
    ASSERT_EQ(desc->cpuSpeedMHz(), 1.0);

    // POKE 0,65 forces full speed without touching the DDR; POKE 0,64 clears it
    uint8_t ddr = bank->portDdr();
    io->dispatchWrite(nullptr, 0x0000, 0x41);
    ASSERT_EQ(desc->cpuSpeedMHz(), 40.5);
    ASSERT_EQ((int)bank->portDdr(), (int)ddr);
    io->dispatchWrite(nullptr, 0x0000, 0x40);
    ASSERT_EQ(desc->cpuSpeedMHz(), 1.0);

    // Timing: count CIA1 timer A down while the CPU spins in JMP *. Blank the
    // screen so VIC badline stalls (CPU paused, devices running) stay out of it.
    io->dispatchWrite(nullptr, 0xD011, 0x0B);
    bus->write8(0x2000, 0x4C); bus->write8(0x2001, 0x00); bus->write8(0x2002, 0x20);
    auto ciaTicksPer = [&](uint64_t cpuCycles) {
        io->dispatchWrite(nullptr, 0xDC04, 0xFF);
        io->dispatchWrite(nullptr, 0xDC05, 0xFF);
        io->dispatchWrite(nullptr, 0xDC0E, 0x11);  // force load + start
        cpu->setPc(0x2000);
        uint64_t start = cpu->cycles();
        while (cpu->cycles() - start < cpuCycles) desc->schedulerStep(*desc);
        uint8_t lo = 0, hi = 0;
        io->dispatchRead(nullptr, 0xDC04, &lo);
        io->dispatchRead(nullptr, 0xDC05, &hi);
        return 0xFFFF - (lo | (hi << 8));
    };

    int warp1 = ciaTicksPer(8100);                 // warp, 1 MHz: one tick per cycle
    ASSERT(warp1 >= 8090 && warp1 <= 8110);

    desc->setWarp(false);
    int real1 = ciaTicksPer(8100);                 // 1 MHz: still one tick per cycle
    ASSERT(real1 >= 8090 && real1 <= 8110);
    io->dispatchWrite(nullptr, 0x0000, 0x41);      // 40.5 MHz
    // 8100 clocks of 40.5 MHz are 197 ticks of PAL's 984375 Hz phi, less the
    // timer's start
    int real40 = ciaTicksPer(8100);
    ASSERT(real40 >= 190 && real40 <= 198);

    desc->setWarp(true);
    int warp40 = ciaTicksPer(8100);                // warp ignores the speed
    ASSERT(warp40 >= 8090 && warp40 <= 8110);
    delete desc;
}

#include "cli/main/cli_interpreter.h"

// CLI `speed`: report max (warp) or MHz, select 1/2/3.5/40.5 MHz the way
// software does (speed bits, force_fast cleared), reject other values.
TEST_CASE(mega65_cli_speed_command) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    auto* cpu  = static_cast<MOS45GS02*>(desc->cpus[0].cpu);
    auto* bank = dynamic_cast<C64BankController*>(desc->ioRegistry->findHandler("C64BankCtrl"));
    ASSERT(bank != nullptr);
    if (cpu->isHypervisor()) cpu->exitHypervisor();

    CliContext ctx;
    ctx.machine = desc;
    ctx.cpu = cpu;
    std::string out;
    CliInterpreter cli(ctx, [&](const std::string& s) { out += s; });
    auto run = [&](const std::string& line) { out.clear(); cli.processLine(line); return out; };

    ASSERT(run("speed").find("Speed: max") != std::string::npos);      // warp is the default

    ASSERT(run("speed 1").find("Speed: 1 MHz") != std::string::npos);
    ASSERT(!desc->getWarp());
    ASSERT_EQ(desc->cpuSpeedMHz(), 1.0);
    ASSERT(run("speed 2mhz").find("Speed: 2 MHz") != std::string::npos);
    ASSERT(run("speed 3.5").find("Speed: 3.5 MHz") != std::string::npos);

    desc->ioRegistry->dispatchWrite(nullptr, 0x0000, 0x41);            // POKE 0,65
    ASSERT_EQ(desc->cpuSpeedMHz(), 40.5);
    ASSERT(run("speed 40").find("Speed: 40.5 MHz") != std::string::npos);
    ASSERT(run("speed 1").find("Speed: 1 MHz") != std::string::npos);  // clears force_fast
    ASSERT(!bank->forceFast());

    ASSERT(run("speed 7").find("Syntax: speed [1|2|3.5|40.5|real|max]") != std::string::npos);
    ASSERT_EQ(desc->cpuSpeedMHz(), 1.0);                               // unchanged

    ASSERT(run("speed max").find("Speed: max") != std::string::npos);
    ASSERT(desc->getWarp());

    // "real" leaves warp at the current clock (#169)
    ASSERT(run("speed real").find("Speed: 1 MHz, real time") != std::string::npos);
    ASSERT(!desc->getWarp());
    delete desc;
}

// Real-time pacing (#169): the MEGA65 paces its ~1 MHz phi clock, which
// deviceCycles() counts: one per CPU cycle at 1 MHz or in warp, fewer at 3.5 MHz.
TEST_CASE(mega65_device_cycles_follow_phi_clock) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    auto* cpu = static_cast<MOS45GS02*>(desc->cpus[0].cpu);
    if (cpu->isHypervisor()) cpu->exitHypervisor();
    ASSERT_EQ(desc->clockHz, 984375.0);           // PAL phi (pixel_driver.vhdl)
    ASSERT(desc->deviceCycles);

    // Count the cycles schedulerStep() reports (CPU steps plus DMA/badline stalls)
    auto runCycles = [&](uint64_t n) {
        uint64_t total = 0, phi0 = desc->deviceCycles();
        while (total < n) total += (uint64_t)desc->schedulerStep(*desc);
        return std::make_pair(total, desc->deviceCycles() - phi0);
    };
    auto warp = runCycles(7000);                       // warp (default): phi = CPU cycles
    ASSERT_EQ(warp.second, warp.first);

    ASSERT(desc->setCpuSpeedMHz(3.5));
    desc->setWarp(false);
    auto fast = runCycles(7000);                       // 3.5 CPU cycles per phi cycle
    ASSERT(fast.second * 35 >= fast.first * 10 - 35);
    ASSERT(fast.second * 35 <= fast.first * 10 + 35);
    delete desc;
}

// #172: the missing SD card warning is recorded on the machine (for the GUI
// notice bar and MCP), exactly when no image was mounted.
TEST_CASE(mega65_sd_card_warning_recorded) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    SdCardDevice* sd = nullptr;
    std::vector<IOHandler*> handlers;
    desc->ioRegistry->enumerate(handlers);
    for (IOHandler* h : handlers)
        if ((sd = dynamic_cast<SdCardDevice*>(h))) break;
    ASSERT(sd != nullptr);
    bool warned = false;
    for (const auto& w : desc->warnings)
        if (w.find("No SD card image found") != std::string::npos) warned = true;
    ASSERT_EQ(warned, !sd->isMounted());
    delete desc;
}

// ROM banking ($01 / $D030) and the CPU's view of $E000-$FFFF read the ROM
// from RAM at physical $20000-$3FFFF, where HYPPO loads MEGA65.ROM, not from
// the host's ROM file.
TEST_CASE(mega65_rom_banking_reads_physical_rom_ram) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    auto* phys = desc->buses[0].bus;
    auto* mmu = dynamic_cast<MapMmu*>(desc->cpus[0].dataBus);
    ASSERT(mmu != nullptr);
    mmu->clearMapState();
    phys->write8(0x2E010, 0xAB);          // KERNAL ($01 HIRAM: CPU $E010)
    phys->write8(0x2A020, 0xCD);          // BASIC ($01 HIRAM+LORAM: CPU $A020)
    ASSERT_EQ((int)desc->cpus[0].dataBus->peek8(0xE010), 0xAB);
    ASSERT_EQ((int)desc->cpus[0].dataBus->peek8(0xA020), 0xCD);
    delete desc;
}

// Full boot through HYPPO to BASIC 65's READY, with no host traps (KERNAL
// HLE is not part of the test binary): HYPPO loads MEGA65.ROM from the SD
// card and the ROM's autoboot finds no disk in the F011 drive. Needs
// HICKUP.M65 and an SD card image (see machines/mega65.json); passes
// trivially without them.
TEST_CASE(mega65_hyppo_boot_to_ready) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    if (!desc->warnings.empty()) {
        printf("  (skipped: %s)\n", desc->warnings[0].c_str());
        delete desc;
        return;
    }
    if (desc->onReset) desc->onReset(*desc);
    auto* phys = desc->buses[0].bus;
    const uint8_t ready[] = { 0x12, 0x05, 0x01, 0x04, 0x19, 0x2E };   // "READY." screen codes
    bool found = false;
    for (long s = 0; s < 10000000 && !found; s++) {
        desc->schedulerStep(*desc);
        if (s % 100000 == 0) {
            for (uint32_t a = 0x0800; a < 0x1000 && !found; a++) {
                bool m = true;
                for (int k = 0; k < 6 && m; k++) m = phys->peek8(a + k) == ready[k];
                found = m;
            }
        }
    }
    ASSERT(found);
    // HYPPO write-protects the ROM's RAM through $D67D before starting it
    auto* hv = dynamic_cast<HypervisorRegs*>(desc->ioRegistry->findHandler("HypervisorRegs"));
    ASSERT(hv != nullptr);
    ASSERT(hv->romWriteProtected());
    uint8_t before = phys->peek8(0x2A000);
    phys->write8(0x2A000, (uint8_t)~before);
    ASSERT_EQ((int)phys->peek8(0x2A000), (int)before);
    delete desc;
}

#include "libdevices/main/ikeyboard_matrix.h"
#include "plugins/devices/sdcard/main/f011.h"
#include <unistd.h>

// A minimal D81: header, BAM and one directory entry for "HI", a BASIC
// program at $2001: 10 PRINT "D81 OK"
static std::string makeTestD81() {
    std::vector<uint8_t> d(819200, 0);
    auto ls = [&](int t, int s) { return d.data() + ((t - 1) * 40 + s) * 256; };
    uint8_t* h = ls(40, 0);
    h[0] = 40; h[1] = 3; h[2] = 'D';
    const char* name = "MMEMU TEST";
    for (int i = 0; i < 16; i++) h[4 + i] = name[i] && i < (int)strlen(name) ? name[i] : 0xA0;
    h[0x14] = h[0x15] = 0xA0; h[0x16] = 'M'; h[0x17] = 'T'; h[0x18] = 0xA0; h[0x19] = '3'; h[0x1A] = 'D';
    for (int b = 0; b < 2; b++) {
        uint8_t* bam = ls(40, 1 + b);
        bam[0] = b ? 0 : 40; bam[1] = b ? 0xFF : 2; bam[2] = 'D'; bam[3] = 0xBB;
        bam[4] = 'M'; bam[5] = 'T'; bam[6] = 0xC0;
        for (int i = 0; i < 40; i++) {
            int t = b * 40 + i + 1;
            uint8_t* e = bam + 16 + i * 6;
            e[0] = 40; e[1] = e[2] = e[3] = e[4] = e[5] = 0xFF;
            if (t == 40) { e[0] = 36; e[1] = 0xF0; }        // header, 2 BAM, 1 dir
            if (t == 1)  { e[0] = 39; e[1] = 0xFE; }        // the file
        }
    }
    uint8_t* dir = ls(40, 3);
    dir[0] = 0; dir[1] = 0xFF;
    uint8_t* e = dir + 2;
    e[0] = 0x82; e[1] = 1; e[2] = 0;
    for (int i = 0; i < 16; i++) e[3 + i] = i < 2 ? "HI"[i] : 0xA0;
    e[28] = 1;
    const uint8_t prg[] = { 0x01, 0x20, 0x10, 0x20, 0x0A, 0x00, 0x99, 0x20, '"', 'D', '8', '1', ' ', 'O', 'K', '"', 0x00, 0x00, 0x00 };
    uint8_t* f = ls(1, 0);
    f[0] = 0; f[1] = (uint8_t)(1 + sizeof prg);
    memcpy(f + 2, prg, sizeof prg);
    std::string path = "/tmp/mmemu_m65_dload_" + std::to_string(getpid()) + ".d81";
    FILE* o = fopen(path.c_str(), "wb");
    fwrite(d.data(), 1, d.size(), o);
    fclose(o);
    return path;
}

static bool screenHas(IBus* phys, const std::vector<uint8_t>& codes) {
    for (uint32_t a = 0x0800; a < 0x1000; a++) {
        bool m = true;
        for (size_t k = 0; k < codes.size() && m; k++) m = phys->peek8(a + (uint32_t)k) == codes[k];
        if (m) return true;
    }
    return false;
}

// BASIC 65's DLOAD reads a host D81 attached as unit 8 through the F011 and
// the ROM's own DOS (no KERNAL traps in the test binary). Skipped without
// HICKUP.M65 and an SD card image.
TEST_CASE(mega65_dload_from_host_d81) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    if (!desc->warnings.empty()) {
        printf("  (skipped: %s)\n", desc->warnings[0].c_str());
        delete desc;
        return;
    }
    if (desc->onReset) desc->onReset(*desc);
    auto* phys = desc->buses[0].bus;
    auto run = [&](long n) { for (long s = 0; s < n; s++) desc->schedulerStep(*desc); };
    // The card's configuration (sector 1, $DE02) may choose NTSC, which HYPPO
    // sets in $D06F: the VIC-IV then runs NTSC's frame and the boot takes
    // longer
    run(10000000);
    ASSERT(screenHas(phys, { 0x12, 0x05, 0x01, 0x04, 0x19, 0x2E }));   // READY.

    std::string d81 = makeTestD81();
    std::vector<IOHandler*> hs;
    desc->ioRegistry->enumerate(hs);
    IKeyboardMatrix* kbd = nullptr;
    bool mounted = false;
    for (auto* h : hs) {
        if (!kbd) kbd = dynamic_cast<IKeyboardMatrix*>(h);
        if (dynamic_cast<F011Fdc*>(h)) mounted = h->mountDisk(8, d81);
    }
    ASSERT(mounted);
    ASSERT(kbd != nullptr);
    kbd->enqueueText("DLOAD\"HI\"\n");
    run(6000000);
    kbd->enqueueText("RUN\n");
    run(2000000);
    ASSERT(screenHas(phys, { 0x04, 0x38, 0x31, 0x20, 0x0F, 0x0B }));   // "D81 OK"
    unlink(d81.c_str());
    delete desc;
}

// A reset after a program used bank 5: the reset reloads HYPPO, whose
// first-boot flag then runs the flash utility again (copied from $50000 to
// $0801, entered at $080D). onReset writes the BRAM contents back, so the
// machine returns to READY instead of running what the program left there.
// Skipped without HICKUP.M65 and an SD card image.
TEST_CASE(mega65_reset_after_program_used_bank5_reaches_ready) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    if (!desc->warnings.empty()) {
        printf("  (skipped: %s)\n", desc->warnings[0].c_str());
        delete desc;
        return;
    }
    ASSERT(desc->atReadyPrompt && desc->onReset);
    auto* phys = desc->buses[0].bus;
    auto bootToReady = [&]() {
        desc->onReset(*desc);
        long steps = 0;
        while (steps < 15000000 && !desc->atReadyPrompt()) {
            for (int i = 0; i < 10000; ++i) desc->schedulerStep(*desc);
            steps += 10000;
        }
        return desc->atReadyPrompt();
    };
    ASSERT(bootToReady());
    for (uint32_t a = 0x050000; a < 0x057800; ++a) phys->write8(a, 0x3C);   // as a program's data
    ASSERT(bootToReady());
    ASSERT(screenHas(phys, { 0x12, 0x05, 0x01, 0x04, 0x19, 0x2E }));   // READY.
    delete desc;
}

// What the GUI's -i needs (#455): READY detection (the boot clears a program
// loaded before it), a PRG put in at READY with BASIC's pointers set, and a
// disk image on the default drive, unit 8. Skipped without HICKUP.M65 and an
// SD card image.
TEST_CASE(mega65_ready_prompt_inject_and_default_drive) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    if (!desc->warnings.empty()) {
        printf("  (skipped: %s)\n", desc->warnings[0].c_str());
        delete desc;
        return;
    }
    ASSERT(desc->atReadyPrompt && desc->injectPrg);
    if (desc->onReset) desc->onReset(*desc);
    ASSERT(!desc->atReadyPrompt());
    auto* phys = desc->buses[0].bus;
    long steps = 0;
    while (steps < 15000000 && !desc->atReadyPrompt()) {
        for (int i = 0; i < 10000; ++i) desc->schedulerStep(*desc);
        steps += 10000;
    }
    ASSERT(desc->atReadyPrompt());
    ASSERT(screenHas(phys, { 0x12, 0x05, 0x01, 0x04, 0x19, 0x2E }));   // READY.

    ASSERT_EQ(desc->ioRegistry->defaultDiskUnit(), 8);
    std::string d81 = makeTestD81();
    int unit = 0;
    IOHandler* drive = desc->ioRegistry->mountDiskDefault(d81, &unit);
    ASSERT(drive != nullptr && dynamic_cast<F011Fdc*>(drive) != nullptr);
    ASSERT_EQ(unit, 8);

    // 10 PRINT "INJ OK"
    const std::vector<uint8_t> prg = { 0x01, 0x20, 0x10, 0x20, 0x0A, 0x00, 0x99, 0x20, '"', 'I', 'N', 'J', ' ', 'O', 'K', '"', 0x00, 0x00, 0x00 };
    bool basic = false;
    std::string err;
    ASSERT(desc->injectPrg(prg, &basic, err));
    ASSERT(basic);
    ASSERT_EQ((int)phys->peek8(0x2001), 0x10);
    ASSERT_EQ((int)(phys->peek8(0x82) | phys->peek8(0x83) << 8), 0x2001 + (int)prg.size() - 2);
    std::vector<IOHandler*> hs;
    desc->ioRegistry->enumerate(hs);
    IKeyboardMatrix* kbd = nullptr;
    for (auto* h : hs) if (!kbd) kbd = dynamic_cast<IKeyboardMatrix*>(h);
    ASSERT(kbd != nullptr);
    kbd->enqueueText("RUN\n");
    for (long s = 0; s < 3000000; s++) desc->schedulerStep(*desc);
    ASSERT(screenHas(phys, { 0x09, 0x0E, 0x0A, 0x20, 0x0F, 0x0B }));   // "INJ OK"

    // What drew the "I" (#467): its screen cell and glyph bytes
    IOHandler* vh = desc->ioRegistry->findHandler("VIC-IV");
    auto* vin = dynamic_cast<IVideoInspect*>(vh);
    auto* vout = dynamic_cast<IVideoOutput*>(vh);
    ASSERT(vin != nullptr && vout != nullptr);
    IVideoInspect::CharsetInfo ci;
    ASSERT(vin->charsetInfo(ci));
    uint32_t cellI = 0;
    for (uint32_t a = ci.screenAddr; a < ci.screenAddr + 2000 && !cellI; ++a)
        if (phys->peek8(a) == 0x09 && phys->peek8(a + 1) == 0x0E && phys->peek8(a + 2) == 0x0A) cellI = a;
    ASSERT(cellI != 0);
    vin->setPixelSourceTracking(true);
    const auto dim = vout->getDimensions();
    std::vector<uint32_t> frame((size_t)dim.width * dim.height);
    vout->renderFrame(frame.data());
    int hits = 0;
    for (int y = 0; y < dim.height; ++y)
        for (int x = 0; x < dim.width; ++x) {
            IVideoInspect::PixelSource ps;
            if (!vin->pixelSource(x, y, ps) || ps.screenAddr != cellI) continue;
            ASSERT_EQ(ps.kind, IVideoInspect::PixelSource::TEXT);
            ASSERT_EQ(ps.charNum, 0x09);
            ASSERT_EQ(ps.dataAddr, ci.addr + 0x09 * 8 + ps.charRow);
            ++hits;
        }
    ASSERT_EQ(hits, 8 * 8 * 2);        // 80 columns: 8x8 pixels, each two lines high
    vin->setPixelSourceTracking(false);
    unlink(d81.c_str());
    delete desc;
}

#include "plugins/devices/vic4/main/vic4.h"
// CIA2 $DD00 PA1-0 choose the VIC-II bank (iomapper.vhdl dd00_bits; viciv.vhdl
// applies not-bits to bits 15-14 of the screen, character set and sprite
// pointers, re-deriving them with hot registers), in either order with $D018,
// unlocked or locked (cc45's raster_split_hw part 4; #457)
// VIC-IV sprites fetch from the $DD00 bank: the legacy registers set the
// sprite pointer address $D06C-$D06E to bank | screen | $3F8, and an 8-bit
// pointer's data takes bits 15-14 from it (viciv.vhdl, #461). CharsetInfo
// reports the screen in both personalities.
TEST_CASE(mega65_vic4_sprites_and_screen_follow_bank) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    auto* vic = dynamic_cast<VIC4*>(desc->ioRegistry->findHandler("VIC-IV"));
    IOHandler* cia2 = desc->namedDevices["cia2"];
    IBus* physBus = nullptr;
    for (auto& b : desc->buses) if (b.busName == "phys_bus") physBus = b.bus;
    ASSERT(vic != nullptr && cia2 != nullptr && physBus != nullptr);
    IBus* bus = desc->buses[0].bus;
    vic->setLocked(false);

    ASSERT(cia2->ioWrite(bus, 0xDD02, 0x3F));
    ASSERT(cia2->ioWrite(bus, 0xDD00, 0x02));          // bank 1
    ASSERT(vic->ioWrite(bus, 0xD018, 0x2E));           // screen $4800
    physBus->write8(0x4BF8, 0x40);                     // sprite 0's pointer
    physBus->write8(0x4BF9, 0x41);
    IVideoInspect::SpriteInfo si;
    ASSERT(vic->spriteInfo(0, si));
    ASSERT_EQ(si.dataAddr, 0x5000u);
    ASSERT(vic->spriteInfo(1, si));
    ASSERT_EQ(si.dataAddr, 0x5040u);
    uint8_t lo = 0, hi = 0, bk = 0xFF;                 // $D06C-$D06E read back
    ASSERT(vic->ioRead(bus, 0xD06C, &lo) && vic->ioRead(bus, 0xD06D, &hi) && vic->ioRead(bus, 0xD06E, &bk));
    ASSERT_EQ((unsigned)(lo | hi << 8 | bk << 16), 0x4BF8u);

    IVideoInspect::CharsetInfo ci;
    ASSERT(vic->charsetInfo(ci));
    ASSERT_EQ(ci.screenAddr, 0x4800u);

    // 16-bit pointers at $6000: LSB * 64 | (MSB bits 5-0) << 14
    ASSERT(vic->ioWrite(bus, 0xD06C, 0x00) && vic->ioWrite(bus, 0xD06D, 0x60) && vic->ioWrite(bus, 0xD06E, 0x80));
    physBus->write8(0x6000, 0x10);
    physBus->write8(0x6001, 0x05);
    ASSERT(vic->spriteInfo(0, si));
    ASSERT_EQ(si.dataAddr, 0x14400u);

    // Locked (VIC-II personality): the screen is still reported
    vic->setLocked(true);
    ASSERT(vic->charsetInfo(ci));
    ASSERT_EQ(ci.screenAddr, 0x4800u);
    ASSERT(vic->spriteInfo(0, si));
    ASSERT_EQ(si.dataAddr, 0x5000u);
    delete desc;
}

TEST_CASE(mega65_cia2_selects_vic_bank) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    auto* vic = dynamic_cast<VIC4*>(desc->ioRegistry->findHandler("VIC-IV"));
    IOHandler* cia2 = desc->namedDevices["cia2"];
    ASSERT(vic != nullptr && cia2 != nullptr);
    IBus* bus = desc->buses[0].bus;
    vic->setLocked(false);   // VIC-IV registers (the $D02F knock's device does this)

    // $DD00 = bank 1, then $D018 = $2E: screen $4800, characters $7800
    ASSERT(cia2->ioWrite(bus, 0xDD02, 0x3F));
    ASSERT(cia2->ioWrite(bus, 0xDD00, 0x02));
    ASSERT(vic->ioWrite(bus, 0xD018, 0x2E));
    ASSERT_EQ(vic->screenBase(), 0x4800u);
    // Only CHARPTR bits 15-11 follow $D018 and $DD00; bits 23-16 stay
    ASSERT_EQ(vic->charBitmapBase() & 0xFFFF, 0x7800u);

    // The other order: $D018 in bank 0, then bank 2 ($DD00 PA = 01)
    ASSERT(cia2->ioWrite(bus, 0xDD00, 0x03));
    ASSERT(vic->ioWrite(bus, 0xD018, 0x2E));
    ASSERT_EQ(vic->screenBase(), 0x0800u);
    ASSERT(cia2->ioWrite(bus, 0xDD00, 0x01));
    ASSERT_EQ(vic->screenBase(), 0x8800u);
    ASSERT_EQ(vic->charBitmapBase() & 0xFFFF, 0xB800u);

    // An input line reads 1: PA1-0 as inputs are bank 0
    ASSERT(cia2->ioWrite(bus, 0xDD02, 0x3C));
    ASSERT_EQ(vic->screenBase(), 0x0800u);

    // Locked (VIC-II personality, $D02F = 0), bank 1
    ASSERT(cia2->ioWrite(bus, 0xDD02, 0x3F));
    ASSERT(cia2->ioWrite(bus, 0xDD00, 0x02));
    vic->setLocked(true);    // $D02F = 0
    ASSERT_EQ(vic->videoAddr(vic->screenBase()), 0x4800u);
    ASSERT_EQ(vic->videoAddr(vic->charBitmapBase()), 0x7800u);
    delete desc;
}

#include "libcore/main/intercept.h"
// machines/mega65.json installs the HYPPO DOS call intercept ("mega65.hdos")
TEST_CASE(mega65_installs_hdos_intercept_from_config) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    IIntercept* h = findIntercept(*desc, "hdos");
    ASSERT(h != nullptr);
    ASSERT_EQ(h->type(), std::string("mega65.hdos"));
    ASSERT(h->enabled());
    auto* c = dynamic_cast<ICallIntercept*>(h);
    ASSERT(c && c->selects(0x00, 0x34) && c->selects(0x00, 0x2E) && !c->selects(0x00, 0x00));
    delete desc;
}

// A SwiftLink on the MEGA65's expansion port with the Hayes modem behind it:
// "AT" out through $DE00, "OK" (PETSCII) back at the line rate, ticking with
// the 1 MHz devices whatever the CPU speed
#include "plugins/devices/acia6551/main/acia6551.h"
#include "plugins/devices/acia6551/main/hayes_modem.h"
TEST_CASE(mega65_swiftlink_modem) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    auto* slot = desc->expansionSlot("rs232");
    ASSERT(slot != nullptr);
    std::string err;
    ASSERT(slot->install("turbo232", "D700", err));
    EXPECT_EQ(slot->info(), std::string("turbo232 (Turbo232, D700)"));
    ASSERT(slot->install("swiftlink", "", err));
    EXPECT_EQ(slot->info(), std::string("swiftlink (SwiftLink, DE00)"));
    EXPECT_TRUE(desc->ioRegistry->findHandler("Turbo232") == nullptr);
    auto* acia = dynamic_cast<Acia6551*>(desc->ioRegistry->findHandler("SwiftLink"));
    ASSERT(acia != nullptr);
    ASSERT(acia->attachSerial("modem"));
    IORegistry* io = desc->ioRegistry;
    io->dispatchWrite(nullptr, 0xDE03, 0x1F);       // 38400
    io->dispatchWrite(nullptr, 0xDE02, 0x0B);       // DTR, transmitter on, no IRQs
    uint8_t ctrl = 0;
    io->dispatchPeek(nullptr, 0xDE03, &ctrl);
    EXPECT_EQ(ctrl, 0x1F);                          // the SwiftLink answers (C64 personality, CRAM2K off)
    // ...and the CIAs answer at $DC00 (CRAM2K comes from $D030 itself, not
    // the $FF a locked VIC-IV reads there)
    io->dispatchWrite(nullptr, 0xDC03, 0x5A);       // CIA1 DDRB
    uint8_t ddrb = 0;
    io->findHandler("CIA1")->ioPeek(nullptr, 0xDC03, &ddrb);
    EXPECT_EQ(ddrb, 0x5A);
    std::string got;
    auto run = [&](int steps) {
        for (int i = 0; i < steps; ++i) {
            desc->schedulerStep(*desc);
            uint8_t st = 0;
            io->dispatchPeek(nullptr, 0xDE01, &st);
            if (st & 0x08) { uint8_t v = 0; io->dispatchRead(nullptr, 0xDE00, &v); got += (char)HayesModem::petsciiToAscii(v); }
        }
    };
    // At 40 MHz (the hypervisor at boot) a character takes ~10,000 CPU cycles
    for (uint8_t b : {0x41, 0x54, 0x0D}) { io->dispatchWrite(nullptr, 0xDE00, b); run(20000); }
    run(200000);
    if (got.find("OK") == std::string::npos) printf("  got %zu bytes: '%s'\n", got.size(), got.c_str());
    EXPECT_TRUE(got.find("OK") != std::string::npos);
    ASSERT(slot->install("", "", err));
    EXPECT_TRUE(desc->ioRegistry->findHandler("SwiftLink") == nullptr);
    delete desc;
}

// A fast read (#480) tells the observers what the slow path would: the
// physical bus's for RAM, then the CPU bus's. Two machines boot side by
// side, one without fast reads, each with an observer on both buses; their
// reads, in order, must be the same. Passes trivially without HICKUP.M65.
namespace {
struct ReadLog : ExecutionObserver {
    IBus* phys = nullptr;
    uint64_t hash = 1469598103934665603ull, reads = 0, physReads = 0;
    void onMemoryRead(IBus* bus, uint32_t addr, uint8_t val) override {
        const bool p = bus == phys;
        physReads += p;
        ++reads;
        for (uint32_t x : {(uint32_t)p, addr, (uint32_t)val}) { hash ^= x; hash *= 1099511628211ull; }
    }
};
}

TEST_CASE(mega65_fast_reads_tell_observers_as_slow_reads) {
    ensureMega65Registered();
    MachineDescriptor* d[2] = {MachineRegistry::instance().createMachine("mega65"),
                               MachineRegistry::instance().createMachine("mega65")};
    ASSERT(d[0] && d[1]);
    if (!d[0]->warnings.empty()) {
        printf("  (skipped: %s)\n", d[0]->warnings[0].c_str());
        delete d[0]; delete d[1];
        return;
    }
    ReadLog log[2];
    for (int i = 0; i < 2; i++) {
        if (d[i]->onReset) d[i]->onReset(*d[i]);
        auto* cpu = static_cast<MOS45GS02*>(d[i]->cpus[0].cpu);
        log[i].phys = d[i]->buses[0].bus;
        log[i].phys->setObserver(&log[i]);
        auto* mmu = dynamic_cast<MapMmu*>(cpu->getMapMmu());
        ASSERT(mmu != nullptr);
        mmu->setObserver(&log[i]);
    }
    static_cast<MOS45GS02*>(d[1]->cpus[0].cpu)->setFastReadPages(nullptr, nullptr);
    // To the READY prompt: the hypervisor, then the KERNAL and BASIC from ROM
    const uint8_t ready[] = { 0x12, 0x05, 0x01, 0x04, 0x19, 0x2E };
    bool found = false;
    for (long s = 0; s < 10000000 && !found; s++) {
        for (auto* m : d) m->schedulerStep(*m);
        if (s % 100000 == 0)
            for (uint32_t a = 0x0800; a < 0x1000 && !found; a++) {
                bool m = true;
                for (int k = 0; k < 6 && m; k++) m = log[0].phys->peek8(a + k) == ready[k];
                found = m;
            }
    }
    ASSERT(found);
    printf("  %llu reads (%llu physical)\n", (unsigned long long)log[0].reads,
           (unsigned long long)log[0].physReads);
    ASSERT(log[0].reads > 100000);
    ASSERT(log[0].physReads > 0);
    ASSERT_EQ(log[0].reads, log[1].reads);
    ASSERT_EQ(log[0].physReads, log[1].physReads);
    ASSERT(log[0].hash == log[1].hash);
    for (auto* m : d) delete m;
}

// Separate read and write observers (#501): a machine whose buses report
// reads to one observer and writes to another hears the same reads as one
// with a single observer, and the writes-only observer no reads at all
// (the CPU's fast reads included). Passes trivially without HICKUP.M65.
namespace {
struct WriteLog : ExecutionObserver {
    uint64_t reads = 0, writes = 0;
    void onMemoryRead(IBus*, uint32_t, uint8_t) override { ++reads; }
    void onMemoryWrite(IBus*, uint32_t, uint8_t, uint8_t) override { ++writes; }
};
struct BothLog : ReadLog {
    uint64_t writes = 0;
    void onMemoryWrite(IBus*, uint32_t, uint8_t, uint8_t) override { ++writes; }
};
}

TEST_CASE(mega65_separate_read_and_write_observers) {
    ensureMega65Registered();
    MachineDescriptor* d[2] = {MachineRegistry::instance().createMachine("mega65"),
                               MachineRegistry::instance().createMachine("mega65")};
    ASSERT(d[0] && d[1]);
    if (!d[0]->warnings.empty()) {
        printf("  (skipped: %s)\n", d[0]->warnings[0].c_str());
        delete d[0]; delete d[1];
        return;
    }
    BothLog both, reads;          // machine 0: one observer; machine 1: reads here...
    WriteLog writes;              // ...writes here
    for (int i = 0; i < 2; i++) {
        if (d[i]->onReset) d[i]->onReset(*d[i]);
        auto* mmu = dynamic_cast<MapMmu*>(static_cast<MOS45GS02*>(d[i]->cpus[0].cpu)->getMapMmu());
        ASSERT(mmu != nullptr);
        IBus* phys = d[i]->buses[0].bus;
        if (i == 0) { both.phys = phys; phys->setObserver(&both); mmu->setObserver(&both); }
        else { reads.phys = phys; phys->setObservers(&reads, &writes); mmu->setObservers(&reads, &writes); }
    }
    for (long s = 0; s < 3000000; s++) for (auto* m : d) m->schedulerStep(*m);
    printf("  %llu reads, %llu writes\n", (unsigned long long)both.reads, (unsigned long long)both.writes);
    ASSERT(both.reads > 10000 && both.writes > 1000);
    ASSERT_EQ(reads.reads, both.reads);
    ASSERT(reads.hash == both.hash);
    ASSERT_EQ(reads.writes, (uint64_t)0);
    ASSERT_EQ(writes.writes, both.writes);
    ASSERT_EQ(writes.reads, (uint64_t)0);
    for (auto* m : d) delete m;
}

// A debugger with nothing to do on a read lets the CPU skip the call and use
// its fast read path (ExecutionObserver::readsWanted); a read watch added
// while it runs still stops it at the next read of that address: here the
// fetch of the next opcode, through the fast-read table.
TEST_CASE(mega65_debugger_reads_wanted_follows_read_watches) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    if (!desc->warnings.empty()) {
        printf("  (skipped: %s)\n", desc->warnings[0].c_str());
        delete desc;
        return;
    }
    if (desc->onReset) desc->onReset(*desc);
    ICore* cpu = desc->cpus[0].cpu;
    IBus* phys = desc->buses[0].bus;
    auto* mmu = dynamic_cast<MapMmu*>(static_cast<MOS45GS02*>(cpu)->getMapMmu());
    ASSERT(mmu != nullptr);
    DebugContext dbg(cpu, phys);                    // as a front end attaches it
    cpu->setObserver(&dbg);
    phys->setObserver(&dbg);
    mmu->setObserver(&dbg);
    dbg.onMachineLoad(desc);
    bool ready = false;
    for (long s = 0; s < 20000000 && !ready; s++) {
        desc->schedulerStep(*desc);
        if (s % 100000 == 0) ready = desc->atReadyPrompt && desc->atReadyPrompt();
    }
    ASSERT(ready);
    ASSERT(!dbg.readsWanted());
    ASSERT(!dbg.isPaused());
    const uint32_t pc = cpu->pc();
    const int id = dbg.breakpoints().add(pc, BreakpointType::READ_WATCH);
    desc->schedulerStep(*desc);                     // fetches the opcode at pc
    ASSERT(dbg.readsWanted());
    ASSERT(dbg.isPaused());
    dbg.breakpoints().remove(id);
    dbg.resume();
    desc->schedulerStep(*desc);
    ASSERT(!dbg.readsWanted());
    cpu->setObserver(nullptr);
    phys->setObserver(nullptr);
    mmu->setObserver(nullptr);
    delete desc;
}

// A debugger's view of each instruction (#490): decodeEntry reads the
// instruction bytes from the fast-read table, not through a peek. Through a
// HYPPO boot to READY, every decoded entry must be the same as with the
// table off (every byte peeked through the MAP unit). Passes trivially
// without HICKUP.M65.
namespace {
struct DecodeLog : ExecutionObserver {
    uint64_t hash = 1469598103934665603ull, steps = 0;
    void mix(uint32_t x) { hash ^= x; hash *= 1099511628211ull; }
    bool onStep(ICore*, IBus*, const DisasmEntry& e) override {
        ++steps;
        mix(e.addr); mix((uint32_t)e.bytes); mix(e.targetAddr); mix(e.rawLen);
        mix((uint32_t)e.isCall | (uint32_t)e.isReturn << 1 | (uint32_t)e.isBranch << 2 | (uint32_t)e.stackOp << 3);
        for (int i = 0; i < e.rawLen; ++i) mix(e.raw[i]);
        return true;
    }
};
}

TEST_CASE(mega65_decoded_entries_same_without_fast_reads) {
    ensureMega65Registered();
    MachineDescriptor* d[2] = {MachineRegistry::instance().createMachine("mega65"),
                               MachineRegistry::instance().createMachine("mega65")};
    ASSERT(d[0] && d[1]);
    if (!d[0]->warnings.empty()) {
        printf("  (skipped: %s)\n", d[0]->warnings[0].c_str());
        delete d[0]; delete d[1];
        return;
    }
    DecodeLog log[2];
    for (int i = 0; i < 2; i++) {
        if (d[i]->onReset) d[i]->onReset(*d[i]);
        d[i]->cpus[0].cpu->setObserver(&log[i]);
    }
    static_cast<MOS45GS02*>(d[1]->cpus[0].cpu)->setFastReadPages(nullptr, nullptr);
    const uint8_t ready[] = { 0x12, 0x05, 0x01, 0x04, 0x19, 0x2E };
    IBus* phys = d[0]->buses[0].bus;
    bool found = false;
    for (long s = 0; s < 10000000 && !found; s++) {
        for (auto* m : d) m->schedulerStep(*m);
        if (s % 100000 == 0)
            for (uint32_t a = 0x0800; a < 0x1000 && !found; a++) {
                bool m = true;
                for (int k = 0; k < 6 && m; k++) m = phys->peek8(a + k) == ready[k];
                found = m;
            }
    }
    ASSERT(found);
    // and a while at READY at 40.5 MHz (the KERNAL's ROM pages)
    for (auto* m : d) if (m->setWarp) m->setWarp(false);
    for (long s = 0; s < 500000; s++) for (auto* m : d) m->schedulerStep(*m);
    printf("  %llu instructions decoded\n", (unsigned long long)log[0].steps);
    ASSERT(log[0].steps > 1000000);
    ASSERT_EQ(log[0].steps, log[1].steps);
    ASSERT(log[0].hash == log[1].hash);
    for (auto* m : d) { m->cpus[0].cpu->setObserver(nullptr); delete m; }
}

// The MAP unit's fast-read table against the full read path, all through a
// HYPPO boot (MAP, $01, $D030, the hypervisor and its traps all change)
// and then at 40.5 MHz at the READY prompt: every cached page must read
// exactly as the slow path does. Passes trivially without HICKUP.M65.
TEST_CASE(mega65_fast_reads_match_through_a_boot) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    if (!desc->warnings.empty()) {
        printf("  (skipped: %s)\n", desc->warnings[0].c_str());
        delete desc;
        return;
    }
    if (desc->onReset) desc->onReset(*desc);
    auto* cpu = static_cast<MOS45GS02*>(desc->cpus[0].cpu);
    auto* mmu = dynamic_cast<MapMmu*>(cpu->getMapMmu());
    ASSERT(mmu != nullptr);
    auto* phys = desc->buses[0].bus;
    long checks = 0, cached = 0, mismatches = 0;
    auto check = [&]() {
        for (int page = 0; page < 256; page++) {
            const uint8_t* p = mmu->fastPages()[page];
            if (!p) continue;
            cached++;
            for (int i = page ? 0 : 2; i < 256; i++) {
                const uint16_t a = (uint16_t)((page << 8) | i);
                if (p[i] != mmu->read8(a)) {
                    if (mismatches++ < 5)
                        printf("  mismatch at $%04X: fast $%02X, slow $%02X (pc $%04X)\n",
                               a, p[i], mmu->read8(a), cpu->pc());
                }
            }
        }
        checks++;
    };
    const uint8_t ready[] = { 0x12, 0x05, 0x01, 0x04, 0x19, 0x2E };
    bool found = false;
    for (long s = 0; s < 10000000 && !found; s++) {
        desc->schedulerStep(*desc);
        if (s % 2500 == 0) check();
        if (s % 100000 == 0)
            for (uint32_t a = 0x0800; a < 0x1000 && !found; a++) {
                bool m = true;
                for (int k = 0; k < 6 && m; k++) m = phys->peek8(a + k) == ready[k];
                found = m;
            }
    }
    ASSERT(found);
    desc->setWarp(false);
    desc->setCpuSpeedMHz(40.5);
    for (long s = 0; s < 2000000; s++) {
        desc->schedulerStep(*desc);
        if (s % 2500 == 0) check();
    }
    ASSERT(checks > 0);
    ASSERT(cached > 0);
    ASSERT_EQ(mismatches, 0L);
    delete desc;
}

// resolvePhysical()'s page cache (#500) against the uncached answer, at every
// instruction's PC and every 2500 instructions for all 256 pages, through a
// HYPPO boot and then at 40.5 MHz at READY. Passes trivially without HICKUP.M65.
TEST_CASE(mega65_resolve_physical_cache_matches_through_a_boot) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    if (!desc->warnings.empty()) {
        printf("  (skipped: %s)\n", desc->warnings[0].c_str());
        delete desc;
        return;
    }
    if (desc->onReset) desc->onReset(*desc);
    auto* cpu = static_cast<MOS45GS02*>(desc->cpus[0].cpu);
    auto* mmu = dynamic_cast<MapMmu*>(cpu->getMapMmu());
    ASSERT(mmu != nullptr);
    auto* phys = desc->buses[0].bus;
    long checks = 0, mismatches = 0;
    auto checkAt = [&](uint16_t a) {
        if (cpu->isHypervisor() && a >= 0x8000 && a < 0xC000) return;   // the overlay isn't cached
        ++checks;
        const uint32_t c = mmu->resolvePhysical(a), u = mmu->resolvePhysicalUncached(a);
        if (c != u && mismatches++ < 5)
            printf("  mismatch at $%04X: cached $%07X, uncached $%07X (pc $%04X)\n", a, c, u, cpu->pc());
    };
    const uint8_t ready[] = { 0x12, 0x05, 0x01, 0x04, 0x19, 0x2E };
    bool found = false;
    auto step = [&](long s) {
        desc->schedulerStep(*desc);
        checkAt((uint16_t)cpu->pc());
        if (s % 2500 == 0) for (int page = 0; page < 256; page++) checkAt((uint16_t)((page << 8) | 0x37));
    };
    for (long s = 0; s < 10000000 && !found; s++) {
        step(s);
        if (s % 100000 == 0)
            for (uint32_t a = 0x0800; a < 0x1000 && !found; a++) {
                bool m = true;
                for (int k = 0; k < 6 && m; k++) m = phys->peek8(a + k) == ready[k];
                found = m;
            }
    }
    ASSERT(found);
    desc->setWarp(false);
    desc->setCpuSpeedMHz(40.5);
    for (long s = 0; s < 1000000; s++) step(s);
    printf("  %ld lookups\n", checks);
    ASSERT(checks > 1000000);
    ASSERT_EQ(mismatches, 0L);
    delete desc;
}

// Physical breakpoints (#443): an instruction's physical address follows the
// ROM that $01 and $D030 bank in (gs4510.vhdl resolve_address_to_long: KERNAL
// $2E000, BASIC $2A000, $D030 $28000/$2A000/$2C000/$2E000, reads only), the
// MAP'd blocks over both, and the hypervisor's memory at $FFF8000.
#include "libdebug/main/debug_context.h"
#include "libdebug/main/breakpoint_list.h"
TEST_CASE(mega65_physical_address_follows_rom_banking) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    auto* cpu  = static_cast<MOS45GS02*>(desc->cpus[0].cpu);
    auto* bank = dynamic_cast<C64BankController*>(desc->ioRegistry->findHandler("C64BankCtrl"));
    ASSERT(bank);
    IMapController* mmu = cpu->getMapMmu();
    ASSERT(mmu != nullptr);
    auto* io = desc->ioRegistry;

    if (cpu->isHypervisor()) {                     // reset enters HYPPO (if installed)
        ASSERT_EQ(mmu->resolvePhysical(0x8123), 0xFFF8123u);
        cpu->exitHypervisor();
    }
    mmu->clearMapState();
    io->dispatchWrite(nullptr, 0xD02F, 0x47);      // MEGA65 I/O: $D030 banks
    io->dispatchWrite(nullptr, 0xD02F, 0x53);
    io->dispatchWrite(nullptr, 0xD030, 0x00);

    bank->setPort(0x2F, 0x37);                     // BASIC + KERNAL + I/O
    ASSERT_EQ(mmu->resolvePhysical(0xE123), 0x2E123u);
    ASSERT_EQ(mmu->resolvePhysical(0xA456), 0x2A456u);
    ASSERT_EQ(mmu->resolvePhysical(0x8000), 0x8000u);
    ASSERT_EQ(mmu->resolvePhysical(0x2010), 0x2010u);
    bank->setPort(0x2F, 0x33);                     // character ROM at $D000
    ASSERT_EQ(mmu->resolvePhysical(0xD010), 0x2D010u);
    bank->setPort(0x2F, 0x34);                     // all RAM
    ASSERT_EQ(mmu->resolvePhysical(0xE123), 0xE123u);
    ASSERT_EQ(mmu->resolvePhysical(0xA456), 0xA456u);
    ASSERT_EQ(mmu->resolvePhysical(0xD010), 0xD010u);

    io->dispatchWrite(nullptr, 0xD030, 0xB8);      // ROM8 + ROMA + ROMC + ROME
    ASSERT_EQ(mmu->resolvePhysical(0x8001), 0x28001u);
    ASSERT_EQ(mmu->resolvePhysical(0xA001), 0x2A001u);
    ASSERT_EQ(mmu->resolvePhysical(0xC001), 0x2C001u);
    ASSERT_EQ(mmu->resolvePhysical(0xF001), 0x2F001u);

    MapState ms{};                                 // MAP block 7 to $3E000
    ms.enables = 0x80;
    ms.offsets[7] = 0x30000;
    mmu->setMapState(ms);
    ASSERT_EQ(mmu->resolvePhysical(0xF001), 0x3F001u);
    ASSERT_EQ(mmu->resolvePhysical(0xC001), 0x2C001u);

    // A physical breakpoint on the KERNAL fires for the ROM, not the RAM under it
    mmu->clearMapState();
    io->dispatchWrite(nullptr, 0xD030, 0x00);
    DebugContext dbg(cpu, desc->cpus[0].dataBus);
    BreakpointList bps;
    bps.add(0x2E123, BreakpointType::EXEC, true);
    bank->setPort(0x2F, 0x37);
    ASSERT(bps.checkExec(0xE123, &dbg) != nullptr);
    bank->setPort(0x2F, 0x34);
    ASSERT(bps.checkExec(0xE123, &dbg) == nullptr);
    bps.add(0xE123, BreakpointType::EXEC, true);
    ASSERT(bps.checkExec(0xE123, &dbg) != nullptr);

    delete desc;
}

// The debugger's per-step decode copies an instruction straight from the
// CPU's fast-read page when it lies inside one (#490): it must agree with
// the full disassembly there, at a page's last bytes and across into the next.
TEST_CASE(mega65_decode_entry_through_fast_pages) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    if (desc->onReset) desc->onReset(*desc);
    auto* cpu = static_cast<MOS45GS02*>(desc->cpus[0].cpu);
    auto* mmu = dynamic_cast<MapMmu*>(cpu->getMapMmu());
    ASSERT(mmu != nullptr);
    IBus* bus = cpu->getDataBus();
    const uint8_t operands[][3] = { {0x00, 0x00, 0x00}, {0x7F, 0x12, 0x34}, {0x80, 0xFF, 0x80} };
    const uint16_t starts[] = { 0x2040, 0x20F8, 0x20FB, 0x20FD, 0x20FE, 0x20FF };
    long fastChecked = 0;
    for (int op = 0; op < 256; op++) {
        if (op == 0x42 || op == 0xEA) continue;   // prefixes: the full path
        for (const auto& o : operands)
            for (uint16_t a : starts) {
                bus->write8(a, (uint8_t)op);
                for (int i = 0; i < 3; i++) bus->write8((uint16_t)(a + 1 + i), o[i]);
                (void)mmu->read8(a);                 // a read through the MAP unit fills the page's fast pointer
                (void)mmu->read8((uint16_t)(a + 3));
                if (mmu->fastPages()[a >> 8]) fastChecked++;
                DisasmEntry full, lite;
                cpu->disassembleEntry(bus, a, &full);
                cpu->decodeEntry(bus, a, &lite);
                if (lite.bytes != full.bytes || lite.targetAddr != full.targetAddr)
                    printf("    $%04X op=$%02X '%s': bytes %d/%d target $%X/$%X\n", a, op, full.complete.c_str(),
                           lite.bytes, full.bytes, lite.targetAddr, full.targetAddr);
                ASSERT_EQ(lite.bytes, full.bytes);
                ASSERT_EQ(lite.targetAddr, full.targetAddr);
                ASSERT_EQ(lite.isCall, full.isCall);
                ASSERT_EQ(lite.isReturn, full.isReturn);
                ASSERT(lite.stackOp == full.stackOp);
                ASSERT_EQ((int)lite.rawLen, full.bytes);
                for (int i = 0; i < full.bytes; i++)
                    ASSERT_EQ(lite.raw[i], bus->peek8((uint16_t)(a + i)));
            }
    }
    ASSERT(fastChecked > 0);   // the fast path ran, not only the peeks
    delete desc;
}

// The debugger's execution history (#490) at the READY prompt, attached as
// m65ide attaches its debugger: every instruction and write recorded, in
// order, matching the machine, the trace and the CPU's interrupts.
TEST_CASE(mega65_execution_history_at_ready) {
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    if (!desc->warnings.empty()) {
        printf("  (skipped: %s)\n", desc->warnings[0].c_str());
        delete desc;
        return;
    }
    if (desc->onReset) desc->onReset(*desc);
    IBus* phys = desc->buses[0].bus;
    const uint8_t ready[] = { 0x12, 0x05, 0x01, 0x04, 0x19, 0x2E };
    bool found = false;
    for (long s = 0; s < 20000000 && !found; s++) {
        desc->schedulerStep(*desc);
        if (s % 100000 == 0)
            for (uint32_t a = 0x0800; a < 0x1000 && !found; a++) {
                bool m = true;
                for (int k = 0; k < 6 && m; k++) m = phys->peek8(a + k) == ready[k];
                found = m;
            }
    }
    ASSERT(found);
    desc->setWarp(false);
    auto* cpu = static_cast<MOS45GS02*>(desc->cpus[0].cpu);
    IBus* cpuBus = cpu->getDataBus();
    ASSERT(cpuBus != phys);
    DebugContext dbg(cpu, phys);
    cpu->setObserver(&dbg);
    phys->setObserver(&dbg);
    cpuBus->setObserver(&dbg);
    dbg.onMachineLoad(desc);
    dbg.history().enable(1 << 20, 1 << 20);

    // Three frames: the KERNAL's raster IRQ runs at least twice
    const uint64_t end = desc->deviceCycles() + desc->clockHz * 3 / 50;
    while (desc->deviceCycles() < end) desc->schedulerStep(*desc);

    HistorySpan<HistoryInstr> s[2];
    uint64_t dropped = 99;
    const int n = dbg.history().readInstrs(0, cpu->pc(), s, &dropped);
    ASSERT_EQ(dropped, (uint64_t)0);
    ASSERT(n >= 1);
    std::vector<HistoryInstr> recs;
    for (int k = 0; k < n; k++) recs.insert(recs.end(), s[k].data, s[k].data + s[k].count);
    ASSERT_EQ((uint64_t)recs.size(), dbg.history().nextInstrSeq());
    ASSERT(recs.size() > 10000);

    auto* mmu = dynamic_cast<MapMmu*>(cpu->getMapMmu());
    ASSERT(mmu != nullptr);
    const uint16_t irqVec = (uint16_t)(cpuBus->peek8(0xFFFE) | (cpuBus->peek8(0xFFFF) << 8));
    int irqs = 0, takenBad = 0, cycleBad = 0;
    for (size_t i = 0; i < recs.size(); i++) {
        const HistoryInstr& r = recs[i];
        ASSERT(r.len >= 1 && r.len <= 8);
        if (i && r.cycles < recs[i - 1].cycles) cycleBad++;
        if (r.interruptKind() == 1) {
            irqs++;
            ASSERT_EQ(r.pc, (uint32_t)irqVec);
        }
        if (i + 1 < recs.size() && recs[i + 1].interruptKind() == 0) {
            const bool seq = ((recs[i + 1].pc - r.pc) & 0xFFFF) == r.len;
            if (seq == ((r.flags & HistoryInstr::TAKEN) != 0)) takenBad++;
        }
    }
    ASSERT_EQ(cycleBad, 0);
    ASSERT_EQ(takenBad, 0);
    ASSERT(irqs >= 2);

    // Stamps: the device clock, rising; placed on the raster through
    // rasterPosition, the KERNAL's IRQ handler starts on the raster IRQ's line
    RasterPosition rp;
    ASSERT(desc->rasterPosition && desc->rasterPosition(rp));
    ASSERT_EQ(rp.clock, desc->deviceCycles());
    ASSERT(rp.cyclesPerLine == 63 || rp.cyclesPerLine == 65);
    const int irqLine = 255;   // the KERNAL's raster IRQ
    auto lineOf = [&](uint64_t stamp) {
        const int64_t c = (int64_t)rp.cycleInLine + (int64_t)stamp - (int64_t)rp.clock;
        int64_t lines = c >= 0 ? c / rp.cyclesPerLine : -((-c + rp.cyclesPerLine - 1) / rp.cyclesPerLine);
        int64_t l = (rp.line + lines) % rp.linesPerFrame;
        return (int)(l < 0 ? l + rp.linesPerFrame : l);
    };
    int clockBad = 0;
    for (size_t i = 1; i < recs.size(); i++) if (recs[i].clock < recs[i - 1].clock) clockBad++;
    ASSERT_EQ(clockBad, 0);
    int onLine = 0, irqSeen = 0;
    for (const auto& r : recs)
        if (r.interruptKind() == 1) {
            irqSeen++;
            const int l = lineOf(r.clock);
            if (l == irqLine) onLine++;
        }
    ASSERT_EQ(onLine, irqSeen);   // every one (they all start within a line of the IRQ)

    // A memory map change: the history keeps the map before it, from the
    // next instruction on; a loaded state counts too
    HistorySpan<HistoryMapChange> mc[2];
    const uint64_t mapSeq0 = dbg.history().nextMapSeq();
    const MapState oldMap = mmu->getMapState();
    MapState newMap = oldMap;
    newMap.enables ^= 0x04;
    newMap.offsets[2] = 0x34500;
    mmu->setMapState(newMap);
    mmu->setMapState(newMap);   // no change: nothing recorded
    std::vector<uint8_t> saved(mmu->stateSize());
    std::memcpy(saved.data(), &oldMap, sizeof(MapState));
    mmu->loadState(saved.data());
    ASSERT_EQ(dbg.history().readMapChanges(mapSeq0, mc, &dropped), 1);
    ASSERT_EQ(mc[0].count, (size_t)2);
    ASSERT_EQ(mc[0].data[0].instrSeq, dbg.history().nextInstrSeq());
    ASSERT_EQ(mc[0].data[0].before.enables, oldMap.enables);
    ASSERT_EQ(mc[0].data[0].before.offsets[2], oldMap.offsets[2]);
    ASSERT_EQ(mc[0].data[1].before.enables, newMap.enables);
    ASSERT_EQ(mc[0].data[1].before.offsets[2], (uint32_t)0x34500);
    ASSERT_EQ(mc[0].data[1].clock, desc->deviceCycles());

    // The newest record against the trace and the machine as it is now
    const HistoryInstr& last = recs.back();
    const TraceEntry& te = dbg.trace().at(dbg.trace().size() - 1);
    ASSERT_EQ(last.pc, te.addr);
    ASSERT_EQ(last.cycles, te.cycles);
    ASSERT_EQ((uint32_t)last.regs.a, te.regs.at("A"));
    ASSERT_EQ((uint32_t)last.regs.x, te.regs.at("X"));
    ASSERT_EQ((uint32_t)last.regs.y, te.regs.at("Y"));
    ASSERT_EQ((uint32_t)last.regs.z, te.regs.at("Z"));
    ASSERT_EQ((uint32_t)last.regs.p, te.regs.at("P"));
    ASSERT_EQ(last.physPc, mmu->resolvePhysical(last.pc));
    for (int i = 0; i < last.len && i < 4; i++) ASSERT_EQ(last.bytes[i], te.instr[i]);

    // Writes: from both buses, each after the instruction it names
    HistorySpan<HistoryWrite> w[2];
    const int nw = dbg.history().readWrites(0, w, &dropped);
    ASSERT_EQ(dropped, (uint64_t)0);
    ASSERT(nw >= 1);
    int cpuWrites = 0, physWrites = 0, paired = 0;
    uint64_t prevSeq = 0;
    for (int k = 0; k < nw; k++)
        for (size_t i = 0; i < w[k].count; i++) {
            const HistoryWrite& h = w[k].data[i];
            ASSERT(h.instrSeq < recs.size());
            ASSERT(h.instrSeq >= prevSeq);   // in order
            prevSeq = h.instrSeq;
            if (h.bus == HistoryWrite::BUS_CPU) {
                cpuWrites++;
                ASSERT(h.addr < 0x10000);
                // A RAM write: the physical bus reported it just before (the
                // MAP unit's own report follows the write it passes on)
                const HistoryWrite* pv = i ? &w[k].data[i - 1] : nullptr;
                if (pv && pv->bus == HistoryWrite::BUS_PHYS && pv->instrSeq == h.instrSeq &&
                    pv->addr == mmu->resolvePhysical(h.addr) && pv->after == h.after)
                    paired++;
            } else {
                physWrites++;
            }
        }
    ASSERT(cpuWrites > 0);
    ASSERT(physWrites > 0);
    ASSERT(paired > 0);

    cpu->setObserver(nullptr);
    phys->setObserver(nullptr);
    cpuBus->setObserver(nullptr);
    delete desc;
}

// Benchmark (#490), run only with MMSIM_BENCH set: the READY prompt at
// 40.5 MHz, unpaced, with the screen watched (a frame drawn every 20 ms of
// emulated time) as a front end does. Prints emulated time / wall time.
TEST_CASE(mega65_bench_real_time_headroom) {
    const char* env = std::getenv("MMSIM_BENCH");
    if (!env || !*env) { printf("  (skipped: set MMSIM_BENCH to run)\n"); return; }
    ensureMega65Registered();
    auto* desc = MachineRegistry::instance().createMachine("mega65");
    ASSERT(desc != nullptr);
    if (!desc->warnings.empty()) {
        printf("  (skipped: %s)\n", desc->warnings[0].c_str());
        delete desc;
        return;
    }
    if (desc->onReset) desc->onReset(*desc);
    IBus* phys = desc->buses[0].bus;
    const uint8_t ready[] = { 0x12, 0x05, 0x01, 0x04, 0x19, 0x2E };
    bool found = false;
    for (long s = 0; s < 20000000 && !found; s++) {
        desc->schedulerStep(*desc);
        if (s % 100000 == 0)
            for (uint32_t a = 0x0800; a < 0x1000 && !found; a++) {
                bool m = true;
                for (int k = 0; k < 6 && m; k++) m = phys->peek8(a + k) == ready[k];
                found = m;
            }
    }
    ASSERT(found);
    desc->setWarp(false);
    ASSERT_EQ(desc->cpuSpeedMHz(), 40.5);
    // MMSIM_BENCH_DEBUG: a debugger attached as a front end does (CPU, MAP and physical bus)
    std::unique_ptr<DebugContext> dbg;
    const char* dbgEnv = std::getenv("MMSIM_BENCH_DEBUG");
    if (dbgEnv && *dbgEnv) {
        ICore* cpu = desc->cpus[0].cpu;
        IBus* cpuBus = desc->cpus[0].dataBus ? desc->cpus[0].dataBus : phys;
        dbg = std::make_unique<DebugContext>(cpu, phys);
        cpu->setObserver(dbg.get());
        phys->setObserver(dbg.get());
        if (cpuBus != phys) cpuBus->setObserver(dbg.get());
        dbg->onMachineLoad(desc);
    }
    // MMSIM_BENCH_RECORDER: and a write-only observer that does nothing, as
    // m65ide attaches its history recorder (setObservers(debugger, recorder))
    struct NullRecorder : ExecutionObserver {
        uint64_t writes = 0;
        void onMemoryWrite(IBus*, uint32_t, uint8_t, uint8_t) override { ++writes; }
    } recorder;
    const char* recEnv = std::getenv("MMSIM_BENCH_RECORDER");
    const bool withRecorder = recEnv && *recEnv;
    if (withRecorder) {
        IBus* cpuBus = desc->cpus[0].dataBus ? desc->cpus[0].dataBus : phys;
        phys->setObservers(dbg.get(), &recorder);
        if (cpuBus != phys) cpuBus->setObservers(dbg.get(), &recorder);
    }
    // MMSIM_BENCH_HISTORY: the debugger's execution history on (#490), read
    // out after every slice as m65ide reads it (copied into its own buffers)
    const char* histEnv = std::getenv("MMSIM_BENCH_HISTORY");
    const bool withHistory = dbg && histEnv && *histEnv;
    std::vector<HistoryInstr> histInstrs;
    std::vector<HistoryWrite> histWrites;
    uint64_t histInstrSeq = 0, histWriteSeq = 0, histDropped = 0;
    // (a frame at 40.5 MHz is about 270k instructions and 50k writes)
    if (withHistory) dbg->history().enable(1 << 19, 1 << 17);
    // MMSIM_BENCH_NOTRACE: and the debugger's own trace off, as a front end
    // that keeps the history instead would run it
    const char* noTraceEnv = std::getenv("MMSIM_BENCH_NOTRACE");
    if (dbg && noTraceEnv && *noTraceEnv) dbg->setTraceEnabled(false);
    auto drainHistory = [&]() {
        HistorySpan<HistoryInstr> si[2];
        HistorySpan<HistoryWrite> sw[2];
        uint64_t d = 0;
        histInstrs.clear();
        histWrites.clear();
        for (int k = 0, n = dbg->history().readInstrs(histInstrSeq, desc->cpus[0].cpu->pc(), si, &d); k < n; k++) {
            histInstrs.insert(histInstrs.end(), si[k].data, si[k].data + si[k].count);
            histInstrSeq = si[k].firstSeq + si[k].count;
        }
        histDropped += d;
        for (int k = 0, n = dbg->history().readWrites(histWriteSeq, sw, &d); k < n; k++) {
            histWrites.insert(histWrites.end(), sw[k].data, sw[k].data + sw[k].count);
            histWriteSeq = sw[k].firstSeq + sw[k].count;
        }
        histDropped += d;
    };
    auto* vout = dynamic_cast<IVideoOutput*>(desc->ioRegistry->findHandler("VIC-IV"));
    ASSERT(vout != nullptr);
    const auto dim = vout->getDimensions();
    std::vector<uint32_t> frame((size_t)dim.width * dim.height);
    const double seconds = std::atof(env) > 0 ? std::atof(env) : 2.0;
    const uint64_t frameCycles = desc->clockHz / 50;
    const uint64_t c0 = desc->deviceCycles();
    uint64_t nextFrame = c0 + frameCycles;
    const uint64_t end = c0 + (uint64_t)(seconds * desc->clockHz);
    const uint64_t i0 = desc->cpus[0].cpu->cycles();
    const auto t0 = std::chrono::steady_clock::now();
    for (;;) {
        for (int k = 0; k < 256; k++) desc->schedulerStep(*desc);
        const uint64_t c = desc->deviceCycles();
        if (c >= nextFrame) {
            vout->renderFrame(frame.data());
            nextFrame += frameCycles;
            if (withHistory) drainHistory();   // a slice: one frame
        }
        if (c >= end) break;
    }
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const double emu = (double)(desc->deviceCycles() - c0) / desc->clockHz;
    printf("  %.2f s emulated in %.2f s: %.0f%% of real time, %.1f M CPU cycles/s\n", emu, wall,
           100.0 * emu / wall, (desc->cpus[0].cpu->cycles() - i0) / wall / 1e6);
    if (withRecorder) printf("  recorder heard %llu writes\n", (unsigned long long)recorder.writes);
    if (withHistory)
        printf("  history: %llu instructions, %llu writes, %llu dropped\n",
               (unsigned long long)histInstrSeq, (unsigned long long)histWriteSeq,
               (unsigned long long)histDropped);
    if (dbg) {
        desc->cpus[0].cpu->setObserver(nullptr);
        phys->setObserver(nullptr);
        if (desc->cpus[0].dataBus) desc->cpus[0].dataBus->setObserver(nullptr);
    }
    delete desc;
}
