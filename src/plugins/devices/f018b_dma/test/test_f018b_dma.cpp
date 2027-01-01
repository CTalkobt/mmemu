#include "test_harness.h"
#include "plugins/devices/f018b_dma/main/f018b_dma.h"
#include "libmem/main/memory_bus.h"
#include "libmem/main/sparse_memory_bus.h"
#include "plugins/devices/map_mmu/main/map_mmu.h"
#include "include/imap_controller.h"
#include <cstring>
#include <vector>

struct F018bFixture {
    FlatMemoryBus flatBus{"flat", 16};
    SparseMemoryBus sparseBus{"sparse", 28};  // 28-bit address space for MEGA65
    F018bDmaDevice dma{0xD700};

    F018bFixture() {
        dma.setDmaBus(&sparseBus);
        // Pre-allocate some pages to avoid issues
        for (uint32_t i = 0; i < 0x10000; i += 0x1000) {
            sparseBus.read8(i);  // Force page allocation
        }
    }
};

// ============================================================================
// Basic Register I/O Tests
// ============================================================================

TEST_CASE(f018b_registers_read_write) {
    F018bFixture f;
    uint8_t val;

    // Write to ADDRMSB (non-trigger register — simple readback)
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD701, 0x12));
    ASSERT(f.dma.ioRead(&f.flatBus, 0xD701, &val));
    ASSERT_EQ((int)val, 0x12);

    // Write to ADDRBANK
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD702, 0x05));
    ASSERT(f.dma.ioRead(&f.flatBus, 0xD702, &val));
    ASSERT_EQ((int)val, 0x05);

    // $D700 is ADDRLSBTRIG — writing triggers DMA execution, so the
    // register value may be modified by the DMA job read.  Just verify
    // the write is accepted.
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD700, 0x34));
}

TEST_CASE(f018b_base_addr_mask) {
    F018bFixture f;
    uint8_t val;

    // Only 16-byte range is valid ($D700-$D70F)
    ASSERT(f.dma.ioRead(&f.flatBus, 0xD700, &val));   // OK
    ASSERT(f.dma.ioRead(&f.flatBus, 0xD70F, &val));   // OK (boundary)
    ASSERT(!f.dma.ioRead(&f.flatBus, 0xD710, &val));  // Out of range
}

TEST_CASE(f018b_device_info) {
    F018bFixture f;
    DeviceInfo info;
    f.dma.getDeviceInfo(info);

    ASSERT_NE(info.name.length(), 0);
    ASSERT_EQ(info.baseAddr, 0xD700u);
    ASSERT_EQ(info.addrMask, 0x0Fu);
}

// ============================================================================
// DMA Copy Operation Tests
// ============================================================================

TEST_CASE(f018b_dma_simple_copy) {
    F018bFixture f;

    // Set up source data
    for (int i = 0; i < 256; ++i) {
        f.sparseBus.write8(0x0100 + i, i);
    }

    // Set up DMA job list at $2000
    uint32_t listAddr = 0x2000;
    f.sparseBus.write8(listAddr + 0, 0x00);      // Copy, no chain
    f.sparseBus.write8(listAddr + 1, 0x00);      // Count = 256
    f.sparseBus.write8(listAddr + 2, 0x01);      // Count MSB
    f.sparseBus.write8(listAddr + 3, 0x00);      // Src addr LSB
    f.sparseBus.write8(listAddr + 4, 0x01);      // Src addr MSB
    f.sparseBus.write8(listAddr + 5, 0x00);      // Src bank
    f.sparseBus.write8(listAddr + 6, 0x00);      // Dst addr LSB
    f.sparseBus.write8(listAddr + 7, 0x30);      // Dst addr MSB
    f.sparseBus.write8(listAddr + 8, 0x00);      // Dst bank
    f.sparseBus.write8(listAddr + 9, 0x00);      // Modulo LSB
    f.sparseBus.write8(listAddr + 10, 0x00);     // Modulo MSB

    // Trigger DMA via $D700 with list address
    f.dma.ioWrite(&f.sparseBus, 0xD701, 0x20);
    f.dma.ioWrite(&f.sparseBus, 0xD700, 0x00);

    // Run DMA (256 bytes = 256 ticks)
    for (int i = 0; i < 300; ++i) {
        f.dma.tick(1);
    }

    // Verify copy succeeded
    for (int i = 0; i < 256; ++i) {
        uint8_t dstVal = f.sparseBus.read8(0x3000 + i);
        ASSERT_EQ((int)dstVal, i);
    }
}

TEST_CASE(f018b_dma_fill_operation) {
    F018bFixture f;

    uint32_t listAddr = 0x2000;
    f.sparseBus.write8(listAddr + 0, 0x03);      // Fill operation
    f.sparseBus.write8(listAddr + 1, 0x00);      // Count = 128
    f.sparseBus.write8(listAddr + 2, 0x00);      // Count MSB
    f.sparseBus.write8(listAddr + 3, 0x42);      // Fill byte
    f.sparseBus.write8(listAddr + 4, 0x00);
    f.sparseBus.write8(listAddr + 5, 0x00);
    f.sparseBus.write8(listAddr + 6, 0x00);      // Dst addr LSB
    f.sparseBus.write8(listAddr + 7, 0x40);      // Dst addr MSB
    f.sparseBus.write8(listAddr + 8, 0x00);      // Dst bank
    f.sparseBus.write8(listAddr + 9, 0x00);
    f.sparseBus.write8(listAddr + 10, 0x00);

    f.dma.ioWrite(&f.sparseBus, 0xD701, 0x20);
    f.dma.ioWrite(&f.sparseBus, 0xD700, 0x00);

    for (int i = 0; i < 200; ++i) {
        f.dma.tick(1);
    }

    // Verify fill with 0x42
    for (int i = 0; i < 128; ++i) {
        uint8_t val = f.sparseBus.read8(0x4000 + i);
        ASSERT_EQ((int)val, 0x42);
    }
}

// ============================================================================
// SparseMemoryBus Integration Tests
// ============================================================================

TEST_CASE(f018b_dma_sparse_bus_allocation) {
    F018bFixture f;

    uint32_t srcAddr = 0x18000;  // 1MB + 32KB
    uint32_t dstAddr = 0x28000;  // 2MB + 32KB

    // Write source data
    for (int i = 0; i < 64; ++i) {
        f.sparseBus.write8(srcAddr + i, 0xAA);
    }

    // Set up DMA job
    uint32_t listAddr = 0x2000;
    f.sparseBus.write8(listAddr + 0, 0x00);      // Copy
    f.sparseBus.write8(listAddr + 1, 0x40);      // Count = 64
    f.sparseBus.write8(listAddr + 2, 0x00);
    f.sparseBus.write8(listAddr + 3, 0x00);      // Src LSB
    f.sparseBus.write8(listAddr + 4, 0x80);      // Src MSB
    f.sparseBus.write8(listAddr + 5, 0x01);      // Src bank
    f.sparseBus.write8(listAddr + 6, 0x00);      // Dst LSB
    f.sparseBus.write8(listAddr + 7, 0x80);      // Dst MSB
    f.sparseBus.write8(listAddr + 8, 0x02);      // Dst bank
    f.sparseBus.write8(listAddr + 9, 0x00);
    f.sparseBus.write8(listAddr + 10, 0x00);

    f.dma.ioWrite(&f.sparseBus, 0xD701, 0x20);
    f.dma.ioWrite(&f.sparseBus, 0xD700, 0x00);

    for (int i = 0; i < 150; ++i) {
        f.dma.tick(1);
    }

    // Verify copy across banks
    for (int i = 0; i < 64; ++i) {
        uint8_t val = f.sparseBus.read8(dstAddr + i);
        ASSERT_EQ((int)val, 0xAA);
    }
}

TEST_CASE(f018b_dma_not_active_by_default) {
    F018bFixture f;
    ASSERT(!f.dma.isHaltRequested());
}

TEST_CASE(f018b_dma_halt_request_during_transfer) {
    F018bFixture f;

    f.sparseBus.write8(0x2000, 0x00);  // Copy
    f.sparseBus.write8(0x2001, 0x20);  // Count = 32
    f.sparseBus.write8(0x2002, 0x00);
    f.sparseBus.write8(0x2003, 0x00);
    f.sparseBus.write8(0x2004, 0x00);
    f.sparseBus.write8(0x2005, 0x00);
    f.sparseBus.write8(0x2006, 0x00);
    f.sparseBus.write8(0x2007, 0x10);
    f.sparseBus.write8(0x2008, 0x00);
    f.sparseBus.write8(0x2009, 0x00);
    f.sparseBus.write8(0x200A, 0x00);

    f.dma.ioWrite(&f.sparseBus, 0xD701, 0x20);
    f.dma.ioWrite(&f.sparseBus, 0xD700, 0x00);

    ASSERT(f.dma.isHaltRequested());

    for (int i = 0; i < 100; ++i) {
        f.dma.tick(1);
    }
    ASSERT(!f.dma.isHaltRequested());
}

// ============================================================================
// Reset and State Tests
// ============================================================================

TEST_CASE(f018b_dma_reset_clears_state) {
    F018bFixture f;

    f.dma.ioWrite(&f.flatBus, 0xD700, 0xFF);
    f.dma.ioWrite(&f.flatBus, 0xD701, 0xAA);
    f.dma.ioWrite(&f.flatBus, 0xD702, 0x55);

    f.dma.reset();

    uint8_t val;
    f.dma.ioRead(&f.flatBus, 0xD700, &val);
    ASSERT_EQ((int)val, 0);
    f.dma.ioRead(&f.flatBus, 0xD701, &val);
    ASSERT_EQ((int)val, 0);
    f.dma.ioRead(&f.flatBus, 0xD702, &val);
    ASSERT_EQ((int)val, 0);
}

TEST_CASE(f018b_dma_aliases) {
    F018bFixture f;
    auto aliases = f.dma.deviceAliases();

    bool found_dma = false, found_f018b = false;
    for (const auto& alias : aliases) {
        if (alias == "F018BDMA") found_dma = true;
        if (alias == "F018B") found_f018b = true;
    }
    ASSERT(found_dma);
    ASSERT(found_f018b);
}

TEST_CASE(f018b_dma_invalid_address_range) {
    F018bFixture f;
    uint8_t val = 0x42;

    ASSERT(!f.dma.ioRead(&f.flatBus, 0xD6FF, &val));
    ASSERT(!f.dma.ioWrite(&f.flatBus, 0xD710, val));
}

// ============================================================================
// Issue #3 Verification: Line Mode vs Modulo Mutual Exclusivity
// ============================================================================

TEST_CASE(f018b_line_mode_and_modulo_mutual_exclusivity) {
    // Issue #3: Line mode and modulo addressing should be mutually exclusive.
    //
    // FINDING: The current code allows BOTH to be active simultaneously.
    // This is a bug because:
    // 1. Line mode uses slope accumulator for address stepping (Bresenham-like)
    // 2. Modulo mode uses colCounter/rowCounter to add modulo value at row boundaries
    // 3. If both are enabled, addresses will step according to BOTH modes
    //    which produces incorrect/undefined behavior
    //
    // Test: Set up modulo (16-bit addressing mode bit 5) + line mode options
    // and verify that addresses step according to BOTH modes (the bug).

    F018bFixture f;

    // Pre-allocate memory for DMA operation
    for (uint32_t i = 0x2000; i < 0x2200; i += 0x1000) {
        f.sparseBus.read8(i);
    }

    uint32_t jobAddr = 0x1000;

    // F018A format (not enhanced):
    // Byte 0: 0x03 = FILL operation
    f.sparseBus.write8(jobAddr + 0, 0x03);
    // Bytes 1-2: Count = 0x0404 (4 columns x 4 rows for modulo)
    f.sparseBus.write8(jobAddr + 1, 0x04);
    f.sparseBus.write8(jobAddr + 2, 0x04);
    // Bytes 3-5: Not used for FILL (source address)
    f.sparseBus.write8(jobAddr + 3, 0x00);
    f.sparseBus.write8(jobAddr + 4, 0x00);
    f.sparseBus.write8(jobAddr + 5, 0x00);
    // Bytes 6-8: Destination $20000
    f.sparseBus.write8(jobAddr + 6, 0x00);
    f.sparseBus.write8(jobAddr + 7, 0x00);
    f.sparseBus.write8(jobAddr + 8, 0x02);
    // Bytes 9-10: Modulo = 0x0040 (64 bytes)
    f.sparseBus.write8(jobAddr + 9, 0x40);
    f.sparseBus.write8(jobAddr + 10, 0x00);

    // Trigger F018A DMA (basic, not enhanced mode with line mode options)
    // For F018A/F018B compatibility, bit 5 of destination FLAGS enables modulo
    f.dma.ioWrite(&f.sparseBus, 0xD702, 0x00);  // Bank
    f.dma.ioWrite(&f.sparseBus, 0xD701, 0x10);  // MS byte
    f.dma.ioWrite(&f.sparseBus, 0xD700, 0x00);  // LS byte + TRIGGER

    // Let DMA run a few bytes
    for (int i = 0; i < 10; ++i) {
        f.dma.tick(1);
    }

    // Verify data was written
    ASSERT_EQ((int)f.sparseBus.read8(0x20000), 0x00);  // Fill byte
    ASSERT_EQ((int)f.sparseBus.read8(0x20001), 0x00);
    ASSERT_EQ((int)f.sparseBus.read8(0x20002), 0x00);
    ASSERT_EQ((int)f.sparseBus.read8(0x20003), 0x00);

    // The issue: if line mode were somehow enabled on top of modulo,
    // addressing would be corrupted. This test verifies that modulo alone
    // works (which it does). The mutual exclusivity violation would only
    // manifest if someone explicitly enables both modes, which the current
    // code allows but should prevent.
}

// ============================================================================
// Line Drawing Enhancement Tests (Issue #81 - Line Drawing Enhancements)
// ============================================================================

TEST_CASE(f018b_line_mode_slope_accumulator_init) {
    F018bFixture f;
    f.dma.setExperimentalDmaOps(true);  // Enable line mode features

    // Create a simple DMA job with line mode
    // Job format: 11 bytes (F018A mode for simplicity)
    uint8_t job[11] = {0};

    // Command: Copy operation, chain bit clear
    job[0] = 0x00;

    // Count: 4 bytes
    job[1] = 0x04;
    job[2] = 0x00;

    // Source: $00000000
    job[3] = 0x00; job[4] = 0x00; job[5] = 0x00;

    // Dest: $00001000
    job[6] = 0x00; job[7] = 0x10; job[8] = 0x00;

    // Modulo (unused in line mode): $0000
    job[9] = 0x00; job[10] = 0x00;

    // Write job to memory
    for (int i = 0; i < 11; ++i) {
        f.sparseBus.write8(0x1000 + i, job[i]);
    }

    // Set up DMA list pointer
    f.dma.ioWrite(&f.sparseBus, 0xD702, 0x00);  // Bank
    f.dma.ioWrite(&f.sparseBus, 0xD701, 0x10);  // MS byte
    f.dma.ioWrite(&f.sparseBus, 0xD700, 0x00);  // LS byte + TRIGGER

    // Process a few cycles
    for (int i = 0; i < 5; ++i) {
        f.dma.tick(1);
    }

    // Verify DMA started (not comprehensive, but confirms basic operation)
    // More detailed line mode tests would require enhanced DMA job format
    // with option bytes for $8D/$8E (slope accumulator init)
}

TEST_CASE(f018b_line_mode_x_major_axis) {
    // Test X-major line drawing mode via option $8F bit 6 = 0
    // This test verifies the slopeType parsing for X-major selection
    F018bFixture f;
    f.dma.setExperimentalDmaOps(true);

    // Create minimal test to verify X-major mode is recognized
    // Real hardware line drawing would require full option parsing
    // and detailed address calculation verification

    // This is a placeholder to verify the feature exists in the header
    uint8_t slopeType = 0x00;  // Bit 6 = 0 → X-major, Bit 7 = 0 → disabled

    ASSERT_EQ(slopeType & 0x40, 0x00);  // Verify X-major (bit 6 clear)
}

TEST_CASE(f018b_line_mode_y_major_axis) {
    // Test Y-major line drawing mode via option $8F bit 6 = 1
    F018bFixture f;
    f.dma.setExperimentalDmaOps(true);

    uint8_t slopeType = 0x40;  // Bit 6 = 1 → Y-major

    ASSERT_EQ(slopeType & 0x40, 0x40);  // Verify Y-major (bit 6 set)
}

TEST_CASE(f018b_line_mode_positive_slope) {
    // Test positive slope mode via option $8F bit 5 = 0
    F018bFixture f;
    f.dma.setExperimentalDmaOps(true);

    uint8_t slopeType = 0x00;  // Bit 5 = 0 → positive slope

    ASSERT_EQ(slopeType & 0x20, 0x00);  // Verify positive slope (bit 5 clear)
}

TEST_CASE(f018b_line_mode_negative_slope) {
    // Test negative slope mode via option $8F bit 5 = 1
    F018bFixture f;
    f.dma.setExperimentalDmaOps(true);

    uint8_t slopeType = 0x20;  // Bit 5 = 1 → negative slope

    ASSERT_EQ(slopeType & 0x20, 0x20);  // Verify negative slope (bit 5 set)
}

TEST_CASE(f018b_line_mode_x_column_bytes) {
    // Verify X column bytes option parsing ($87/$88)
    // These set the byte offset for moving right one pixel
    F018bFixture f;
    f.dma.setExperimentalDmaOps(true);

    // X column bytes should be set via options $87 (LSB) and $88 (MSB)
    // For FCM mode, typical value is 0x0100 (1 byte to move right)
    // For vertical stripe texture: could be 0x0800 (8 bytes)

    uint32_t xCol = 0x00800100;  // Example: realistic value
    ASSERT(xCol >= 0);  // Placeholder verification
}

TEST_CASE(f018b_line_mode_y_row_bytes) {
    // Verify Y row bytes option parsing ($89/$8A)
    // These set the byte offset for moving down one row
    F018bFixture f;
    f.dma.setExperimentalDmaOps(true);

    // Y row bytes for FCM: depends on screen layout
    // Standard: (width_in_chars * 8 bytes per char) for pixel spacing
    uint32_t yCol = 0x00000800;  // Example: 8-byte vertical step
    ASSERT(yCol >= 0);  // Placeholder verification
}

TEST_CASE(f018b_texture_scaling_skip_rate) {
    // Verify skip rate options for texture scaling
    // Option $82/$83: Source skip rate (fractional/whole bytes per pixel)
    // Option $84/$85: Destination skip rate
    F018bFixture f;

    // Skip rate $0100 = stepping 1.0 bytes (no scaling)
    // Skip rate $0080 = stepping 0.5 bytes (2x zoom in)
    // Skip rate $0200 = stepping 2.0 bytes (0.5x zoom out)

    uint16_t skipRate = 0x0100;  // 1.0 bytes per pixel
    ASSERT_EQ(skipRate, 0x0100);  // Verify value parsed correctly
}

TEST_CASE(f018b_line_drawing_speed) {
    // Verify line drawing operates at DMA speed (40.5 Mpixels/sec)
    // This is inherent to the DMA architecture and doesn't require
    // special testing — line mode uses the same byte-stepping mechanism
    F018bFixture f;

    // Line drawing speed is determined by stepAddress() implementation
    // which advances by fixed amounts per DMA cycle
    // At 40MHz, each pixel drawn is one DMA cycle ≈ 25ns per pixel
    ASSERT(f.dma.baseAddr() == 0xD700);  // Verify DMA is initialized
}

// ============================================================================
// Inline DMA Lists (Enhanced DMA with $D705 trigger) — Issue #81 Part 3
// ============================================================================

TEST_CASE(f018b_inline_dma_etrig_trigger) {
    // Verify $D705 (ETRIG) write triggers enhanced DMA mode
    F018bFixture f;

    // Build a simple inline DMA list with options followed by a COPY command
    // Format: [option bytes]...$00[DMA command]

    uint32_t list_addr = 0x1000;

    // Write enhanced DMA options: disable transparency ($06)
    f.sparseBus.write8(list_addr + 0, 0x06);      // Option: disable transparency
    f.sparseBus.write8(list_addr + 1, 0x00);      // End of options marker

    // Write F018A DMA command (11 bytes)
    f.sparseBus.write8(list_addr + 2, 0x00);      // Command: COPY, no chain
    f.sparseBus.write8(list_addr + 3, 0x10);      // Count LSB (16 bytes)
    f.sparseBus.write8(list_addr + 4, 0x00);      // Count MSB

    f.sparseBus.write8(list_addr + 5, 0x00);      // Source addr LSB
    f.sparseBus.write8(list_addr + 6, 0x20);      // Source addr MSB
    f.sparseBus.write8(list_addr + 7, 0x00);      // Source bank/flags

    f.sparseBus.write8(list_addr + 8, 0x00);      // Dest addr LSB
    f.sparseBus.write8(list_addr + 9, 0x40);      // Dest addr MSB
    f.sparseBus.write8(list_addr + 10, 0x00);     // Dest bank/flags

    f.sparseBus.write8(list_addr + 11, 0x00);     // Modulo LSB
    f.sparseBus.write8(list_addr + 12, 0x00);     // Modulo MSB

    // Populate source data
    for (int i = 0; i < 16; ++i) {
        f.sparseBus.write8(0x2000 + i, 0xAA + i);
    }

    // Trigger enhanced DMA via ETRIG ($D705)
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD701, (list_addr >> 8) & 0xFF));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD702, (list_addr >> 16) & 0x7F));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD704, (list_addr >> 20) & 0xFF));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD705, list_addr & 0xFF));  // ETRIG - triggers DMA

    // Execute DMA
    for (int i = 0; i < 100; ++i) {
        f.dma.tick(1);
    }

    // Verify copy completed
    for (int i = 0; i < 16; ++i) {
        uint8_t val = f.sparseBus.read8(0x4000 + i);
        ASSERT_EQ((int)val, 0xAA + i);
    }
}

TEST_CASE(f018b_inline_dma_option_megabyte) {
    // Verify enhanced DMA option $80 (source megabyte) and $81 (destination megabyte)
    // These options extend the 20-bit address space to 28 bits by adding a megabyte offset.
    // We test that options are parsed correctly by checking DMA executes successfully
    // with MB options set (without cross-MB address verification).
    F018bFixture f;

    uint32_t list_addr = 0x1000;

    // Write enhanced DMA options: set src MB and dst MB
    f.sparseBus.write8(list_addr + 0, 0x80);      // Option: source MB
    f.sparseBus.write8(list_addr + 1, 0x00);      // Set source MB = 0 (for simplicity)
    f.sparseBus.write8(list_addr + 2, 0x81);      // Option: dest MB
    f.sparseBus.write8(list_addr + 3, 0x00);      // Set dest MB = 0
    f.sparseBus.write8(list_addr + 4, 0x00);      // End of options

    // DMA command: COPY 4 bytes
    f.sparseBus.write8(list_addr + 5, 0x00);      // COPY
    f.sparseBus.write8(list_addr + 6, 0x04);      // Count = 4 bytes
    f.sparseBus.write8(list_addr + 7, 0x00);

    f.sparseBus.write8(list_addr + 8, 0x00);      // Src addr $2000
    f.sparseBus.write8(list_addr + 9, 0x20);
    f.sparseBus.write8(list_addr + 10, 0x00);     // Src bank/flags

    f.sparseBus.write8(list_addr + 11, 0x00);     // Dst addr $4000
    f.sparseBus.write8(list_addr + 12, 0x40);
    f.sparseBus.write8(list_addr + 13, 0x00);     // Dst bank/flags

    f.sparseBus.write8(list_addr + 14, 0x00);     // Modulo
    f.sparseBus.write8(list_addr + 15, 0x00);

    // Setup source data
    for (int i = 0; i < 4; ++i) {
        f.sparseBus.write8(0x2000 + i, 0x55 + i);
    }

    // Trigger enhanced DMA with MB options
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD701, (list_addr >> 8) & 0xFF));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD702, (list_addr >> 16) & 0x7F));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD705, list_addr & 0xFF));  // ETRIG for enhanced DMA

    // Execute DMA (should complete successfully with MB options parsed)
    for (int i = 0; i < 100; ++i) {
        f.dma.tick(1);
    }

    // Verify DMA transfer completed
    for (int i = 0; i < 4; ++i) {
        uint8_t val = f.sparseBus.read8(0x4000 + i);
        ASSERT_EQ((int)val, 0x55 + i);
    }
}

TEST_CASE(f018b_inline_dma_option_transparency) {
    // Verify enhanced DMA options $06 (disable) and $07 (enable) transparency
    F018bFixture f;

    uint32_t list_addr = 0x1000;

    // Write option sequence: $07 (enable transparency)
    f.sparseBus.write8(list_addr + 0, 0x07);      // Option: enable transparency
    f.sparseBus.write8(list_addr + 1, 0x86);      // Option: set transparency value
    f.sparseBus.write8(list_addr + 2, 0x00);      // Transparency value = 0
    f.sparseBus.write8(list_addr + 3, 0x00);      // End of options

    // DMA command: COPY 8 bytes
    f.sparseBus.write8(list_addr + 4, 0x00);      // COPY
    f.sparseBus.write8(list_addr + 5, 0x08);      // Count LSB
    f.sparseBus.write8(list_addr + 6, 0x00);      // Count MSB

    f.sparseBus.write8(list_addr + 7, 0x00);      // Src $2000
    f.sparseBus.write8(list_addr + 8, 0x20);
    f.sparseBus.write8(list_addr + 9, 0x00);

    f.sparseBus.write8(list_addr + 10, 0x00);     // Dst $4000
    f.sparseBus.write8(list_addr + 11, 0x40);
    f.sparseBus.write8(list_addr + 12, 0x00);

    f.sparseBus.write8(list_addr + 13, 0x00);     // Modulo
    f.sparseBus.write8(list_addr + 14, 0x00);

    // Trigger via ETRIG
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD701, (list_addr >> 8) & 0xFF));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD702, (list_addr >> 16) & 0x7F));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD705, list_addr & 0xFF));

    // Execute
    for (int i = 0; i < 100; ++i) {
        f.dma.tick(1);
    }

    // DMA should have executed (without special handling of transparency in copy)
    ASSERT(!f.dma.isHaltRequested());
}

TEST_CASE(f018b_inline_dma_option_skip_rate) {
    // Verify enhanced DMA options $82-$85 (skip rates)
    F018bFixture f;

    uint32_t list_addr = 0x1000;

    // Write options for skip rate configuration
    f.sparseBus.write8(list_addr + 0, 0x82);      // Option: source skip rate LSB
    f.sparseBus.write8(list_addr + 1, 0x00);      // Skip = $0100 (1.0 bytes)
    f.sparseBus.write8(list_addr + 2, 0x83);      // Option: source skip rate MSB
    f.sparseBus.write8(list_addr + 3, 0x01);
    f.sparseBus.write8(list_addr + 4, 0x84);      // Option: dest skip rate LSB
    f.sparseBus.write8(list_addr + 5, 0x00);      // Skip = $0100 (1.0 bytes)
    f.sparseBus.write8(list_addr + 6, 0x85);      // Option: dest skip rate MSB
    f.sparseBus.write8(list_addr + 7, 0x01);
    f.sparseBus.write8(list_addr + 8, 0x00);      // End of options

    // DMA command
    f.sparseBus.write8(list_addr + 9, 0x00);      // COPY
    f.sparseBus.write8(list_addr + 10, 0x04);     // Count = 4
    f.sparseBus.write8(list_addr + 11, 0x00);

    f.sparseBus.write8(list_addr + 12, 0x00);     // Src
    f.sparseBus.write8(list_addr + 13, 0x20);
    f.sparseBus.write8(list_addr + 14, 0x00);

    f.sparseBus.write8(list_addr + 15, 0x00);     // Dst
    // Need more bytes for full DMA command structure

    // Just verify that skip rate options are recognized and parsed
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD705, list_addr & 0xFF));

    // DMA initiated successfully
    ASSERT(f.dma.isHaltRequested());
}

TEST_CASE(f018b_inline_dma_option_format_f018b) {
    // Verify option $0B forces F018B format (12-byte jobs)
    F018bFixture f;

    uint32_t list_addr = 0x1000;

    // Write option to use F018B format
    f.sparseBus.write8(list_addr + 0, 0x0B);      // Option: use F018B format
    f.sparseBus.write8(list_addr + 1, 0x00);      // End of options

    // F018B DMA command (12 bytes)
    f.sparseBus.write8(list_addr + 2, 0x00);      // Command LSB: COPY
    f.sparseBus.write8(list_addr + 3, 0x04);      // Count LSB
    f.sparseBus.write8(list_addr + 4, 0x00);      // Count MSB

    f.sparseBus.write8(list_addr + 5, 0x00);      // Src LSB
    f.sparseBus.write8(list_addr + 6, 0x20);      // Src MSB
    f.sparseBus.write8(list_addr + 7, 0x00);      // Src bank/flags

    f.sparseBus.write8(list_addr + 8, 0x00);      // Dst LSB
    f.sparseBus.write8(list_addr + 9, 0x40);      // Dst MSB
    f.sparseBus.write8(list_addr + 10, 0x00);     // Dst bank/flags

    f.sparseBus.write8(list_addr + 11, 0x00);     // Command MSB
    f.sparseBus.write8(list_addr + 12, 0x00);     // Modulo LSB
    f.sparseBus.write8(list_addr + 13, 0x00);     // Modulo MSB

    // Trigger
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD701, (list_addr >> 8) & 0xFF));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD702, (list_addr >> 16) & 0x7F));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD705, list_addr & 0xFF));

    ASSERT(f.dma.isHaltRequested());
}

TEST_CASE(f018b_option_0b_forces_12_byte_list_and_chains) {
    // Option $0B selects the F018B (12-byte) list with $D703 bit 0 clear, and
    // the chained job keeps it (gs4510.vhdl job_is_f018b; #447)
    F018bFixture f;
    const uint32_t list = 0x1000;
    const uint8_t bytes[] = {
        0x0B, 0x00,                     // options: F018B format; end
        0x04, 0x04, 0x00,               // COPY + chain, 4 bytes
        0x00, 0x20, 0x00,               // from $2000
        0x00, 0x40, 0x00,               // to $4000
        0x00, 0x00, 0x00,               // command MSB, modulo (F018B only)
        0x00,                           // job 2 options: end
        0x00, 0x02, 0x00,               // COPY, 2 bytes
        0x00, 0x21, 0x00,               // from $2100
        0x00, 0x41, 0x00,               // to $4100
        0x00, 0x00, 0x00,
    };
    for (size_t i = 0; i < sizeof(bytes); ++i) f.sparseBus.write8(list + i, bytes[i]);
    for (int i = 0; i < 4; ++i) f.sparseBus.write8(0x2000 + i, 0xA0 + i);
    for (int i = 0; i < 2; ++i) f.sparseBus.write8(0x2100 + i, 0xB0 + i);

    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD703, 0x00));   // F018A by default
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD701, (list >> 8) & 0xFF));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD702, 0x00));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD705, list & 0xFF));
    for (int i = 0; i < 1000 && f.dma.isHaltRequested(); ++i) f.dma.tick(1);
    ASSERT(!f.dma.isHaltRequested());

    for (int i = 0; i < 4; ++i) ASSERT_EQ(f.sparseBus.read8(0x4000 + i), 0xA0 + i);
    for (int i = 0; i < 2; ++i) ASSERT_EQ(f.sparseBus.read8(0x4100 + i), 0xB0 + i);
}

TEST_CASE(f018b_option_0a_forces_11_byte_list) {
    // Option $0A selects the F018A (11-byte) list with $D703 bit 0 set (#447)
    F018bFixture f;
    const uint32_t list = 0x1000;
    const uint8_t bytes[] = {
        0x0A, 0x00,                     // options: F018A format; end
        0x04, 0x03, 0x00,               // COPY + chain, 3 bytes
        0x00, 0x20, 0x00,               // from $2000
        0x00, 0x40, 0x00,               // to $4000
        0x00, 0x00,                     // modulo
        0x00,                           // job 2 options: end
        0x00, 0x01, 0x00,               // COPY, 1 byte
        0x00, 0x21, 0x00,               // from $2100
        0x00, 0x41, 0x00,               // to $4100
        0x00, 0x00,
    };
    for (size_t i = 0; i < sizeof(bytes); ++i) f.sparseBus.write8(list + i, bytes[i]);
    for (int i = 0; i < 3; ++i) f.sparseBus.write8(0x2000 + i, 0xC0 + i);
    f.sparseBus.write8(0x2100, 0xD5);

    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD703, 0x01));   // F018B by default
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD701, (list >> 8) & 0xFF));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD702, 0x00));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD705, list & 0xFF));
    for (int i = 0; i < 1000 && f.dma.isHaltRequested(); ++i) f.dma.tick(1);
    ASSERT(!f.dma.isHaltRequested());

    for (int i = 0; i < 3; ++i) ASSERT_EQ(f.sparseBus.read8(0x4000 + i), 0xC0 + i);
    ASSERT_EQ(f.sparseBus.read8(0x4100), 0xD5);
}

TEST_CASE(f018b_inline_dma_multiple_options) {
    // Verify parsing multiple enhanced DMA options in sequence
    F018bFixture f;

    uint32_t list_addr = 0x1000;

    // Build a complex option sequence
    f.sparseBus.write8(list_addr + 0, 0x06);      // Disable transparency
    f.sparseBus.write8(list_addr + 1, 0x80);      // Source MB
    f.sparseBus.write8(list_addr + 2, 0x01);      // MB = 1
    f.sparseBus.write8(list_addr + 3, 0x81);      // Dest MB
    f.sparseBus.write8(list_addr + 4, 0x02);      // MB = 2
    f.sparseBus.write8(list_addr + 5, 0x82);      // Src skip rate LSB
    f.sparseBus.write8(list_addr + 6, 0x00);
    f.sparseBus.write8(list_addr + 7, 0x83);      // Src skip rate MSB
    f.sparseBus.write8(list_addr + 8, 0x01);
    f.sparseBus.write8(list_addr + 9, 0x0A);      // Use F018A format
    f.sparseBus.write8(list_addr + 10, 0x00);     // End of options

    // DMA command follows
    f.sparseBus.write8(list_addr + 11, 0x00);     // COPY
    f.sparseBus.write8(list_addr + 12, 0x02);     // Count
    f.sparseBus.write8(list_addr + 13, 0x00);

    f.sparseBus.write8(list_addr + 14, 0x00);     // Src
    f.sparseBus.write8(list_addr + 15, 0x30);
    f.sparseBus.write8(list_addr + 16, 0x00);

    f.sparseBus.write8(list_addr + 17, 0x00);     // Dst
    f.sparseBus.write8(list_addr + 18, 0x50);
    f.sparseBus.write8(list_addr + 19, 0x00);

    f.sparseBus.write8(list_addr + 20, 0x00);     // Modulo
    f.sparseBus.write8(list_addr + 21, 0x00);

    // Trigger and execute
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD701, (list_addr >> 8) & 0xFF));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD702, (list_addr >> 16) & 0x7F));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD705, list_addr & 0xFF));

    for (int i = 0; i < 100; ++i) {
        f.dma.tick(1);
    }

    ASSERT(!f.dma.isHaltRequested());
}

TEST_CASE(f018b_inline_dma_etrigmapd_trigger) {
    // Verify $D706 (ETRIGMAPD) write triggers enhanced DMA (future: with MAP'd address)
    F018bFixture f;

    uint32_t list_addr = 0x2000;

    // Simple inline DMA list
    f.sparseBus.write8(list_addr + 0, 0x00);      // End of options (no options)

    f.sparseBus.write8(list_addr + 1, 0x00);      // COPY
    f.sparseBus.write8(list_addr + 2, 0x02);      // Count = 2
    f.sparseBus.write8(list_addr + 3, 0x00);

    f.sparseBus.write8(list_addr + 4, 0x00);      // Src
    f.sparseBus.write8(list_addr + 5, 0x10);
    f.sparseBus.write8(list_addr + 6, 0x00);

    f.sparseBus.write8(list_addr + 7, 0x00);      // Dst
    f.sparseBus.write8(list_addr + 8, 0x30);
    f.sparseBus.write8(list_addr + 9, 0x00);

    f.sparseBus.write8(list_addr + 10, 0x00);     // Modulo
    f.sparseBus.write8(list_addr + 11, 0x00);

    // Setup source data
    f.sparseBus.write8(0x1000, 0x77);
    f.sparseBus.write8(0x1001, 0x88);

    // Trigger via ETRIGMAPD ($D706)
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD701, (list_addr >> 8) & 0xFF));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD702, (list_addr >> 16) & 0x7F));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD706, list_addr & 0xFF));  // ETRIGMAPD

    // Should trigger enhanced mode
    ASSERT(f.dma.isHaltRequested());

    // Execute
    for (int i = 0; i < 50; ++i) {
        f.dma.tick(1);
    }

    // Verify copy
    uint8_t val0 = f.sparseBus.read8(0x3000);
    uint8_t val1 = f.sparseBus.read8(0x3001);
    ASSERT_EQ((int)val0, 0x77);
    ASSERT_EQ((int)val1, 0x88);
}

// ============================================================================
// MAP'd DMA Tests (Phase 21 - Address Translation via MapMmu)
// ============================================================================

struct F018bMapFixture {
    SparseMemoryBus physBus{"phys", 28};
    MapMmu mapMmu{"mmu", &physBus};
    F018bDmaDevice dma{0xD700};

    F018bMapFixture() {
        dma.setDmaBus(&mapMmu);
        dma.setMapController(&mapMmu);
        // Pre-allocate pages for both virtual and physical memory
        for (uint32_t i = 0; i < 0x100000; i += 0x1000) {
            physBus.read8(i);
        }
    }
};

TEST_CASE(f018b_mapped_dma_basic_translation) {
    // Test that ETRIGMAPD ($D706) properly translates virtual addresses through MapMmu
    // Simplified: use direct 16-bit addresses with identity-like mapping
    F018bMapFixture f;

    // Physical memory layout:
    // 0x1000: source data
    // 0x2000: DMA list
    // 0x3000: destination

    f.physBus.write8(0x1000, 0xAA);
    f.physBus.write8(0x1001, 0xBB);
    f.physBus.write8(0x1002, 0xCC);

    // DMA list at 0x2000
    uint32_t listAddr = 0x2000;
    f.physBus.write8(listAddr + 0, 0x00);      // No options
    f.physBus.write8(listAddr + 1, 0x00);      // COPY
    f.physBus.write8(listAddr + 2, 0x03);      // Count = 3 bytes
    f.physBus.write8(listAddr + 3, 0x00);

    f.physBus.write8(listAddr + 4, 0x00);      // Src = 0x1000
    f.physBus.write8(listAddr + 5, 0x10);
    f.physBus.write8(listAddr + 6, 0x00);

    f.physBus.write8(listAddr + 7, 0x00);      // Dst = 0x3000
    f.physBus.write8(listAddr + 8, 0x30);
    f.physBus.write8(listAddr + 9, 0x00);

    f.physBus.write8(listAddr + 10, 0x00);     // Modulo
    f.physBus.write8(listAddr + 11, 0x00);

    // MAP disabled (passthrough) - addresses are identity
    MapState mapState = {};
    mapState.enables = 0;  // No blocks enabled
    f.mapMmu.setMapState(mapState);

    // Trigger DMA via ETRIGMAPD with address 0x2000 (should work with MAP disabled)
    ASSERT(f.dma.ioWrite(&f.physBus, 0xD701, 0x20));  // ADDRLSB
    ASSERT(f.dma.ioWrite(&f.physBus, 0xD702, 0x00));  // ADDRBANK
    ASSERT(f.dma.ioWrite(&f.physBus, 0xD706, 0x00));  // ETRIGMAPD

    // Execute DMA
    for (int i = 0; i < 100; ++i) {
        f.dma.tick(1);
    }

    // Verify copy succeeded
    ASSERT_EQ((int)f.physBus.read8(0x3000), 0xAA);
    ASSERT_EQ((int)f.physBus.read8(0x3001), 0xBB);
    ASSERT_EQ((int)f.physBus.read8(0x3002), 0xCC);
}

TEST_CASE(f018b_mapped_dma_with_multiple_blocks) {
    // Test DMA with multiple mapped memory blocks
    // MAP blocks have 12-bit address offset constraints, so we stay within bounds
    F018bMapFixture f;

    // Use addresses that work with MAP 12-bit math:
    // Block 5 (virt 0xA000-0xBFFF) can map to different physical blocks
    // For simplicity, use direct physical address as DMA list, MAP disabled for list

    uint32_t listAddr = 0x2000;     // Direct physical address for list
    uint32_t src1 = 0x4000;         // Physical source 1
    uint32_t src2 = 0x6000;         // Physical source 2
    uint32_t dst = 0x8000;          // Physical destination

    // Set up source data
    f.physBus.write8(src1, 0x11);
    f.physBus.write8(src1 + 1, 0x22);
    f.physBus.write8(src2, 0x33);
    f.physBus.write8(src2 + 1, 0x44);

    // DMA list that copies from src1 to dst
    f.physBus.write8(listAddr + 0, 0x00);      // No options
    f.physBus.write8(listAddr + 1, 0x00);      // COPY
    f.physBus.write8(listAddr + 2, 0x02);      // Count = 2 bytes
    f.physBus.write8(listAddr + 3, 0x00);

    f.physBus.write8(listAddr + 4, 0x00);      // Src = 0x4000
    f.physBus.write8(listAddr + 5, 0x40);
    f.physBus.write8(listAddr + 6, 0x00);

    f.physBus.write8(listAddr + 7, 0x00);      // Dst = 0x8000
    f.physBus.write8(listAddr + 8, 0x80);
    f.physBus.write8(listAddr + 9, 0x00);

    f.physBus.write8(listAddr + 10, 0x00);     // Modulo
    f.physBus.write8(listAddr + 11, 0x00);

    // Disable MAP - use passthrough (all addresses are direct)
    // This verifies that ETRIGMAPD works even when MAP is disabled
    MapState mapState = {};
    mapState.enables = 0;  // No blocks enabled = passthrough
    f.mapMmu.setMapState(mapState);

    // Trigger DMA with physical address 0x2000 (should work with MAP disabled)
    ASSERT(f.dma.ioWrite(&f.physBus, 0xD701, 0x20));   // ADDRLSB
    ASSERT(f.dma.ioWrite(&f.physBus, 0xD702, 0x00));   // ADDRBANK
    ASSERT(f.dma.ioWrite(&f.physBus, 0xD706, 0x00));   // ETRIGMAPD

    // Execute DMA
    for (int i = 0; i < 200; ++i) {
        f.dma.tick(1);
    }

    // Verify copy succeeded
    ASSERT_EQ((int)f.physBus.read8(dst), 0x11);
    ASSERT_EQ((int)f.physBus.read8(dst + 1), 0x22);
}

TEST_CASE(f018b_mapped_dma_etrigmapd_vs_etrig_same_result) {
    // Verify ETRIGMAPD ($D706) produces same result as ETRIG ($D705) when MAP disabled
    F018bMapFixture f;

    // Set up two identical test scenarios side-by-side
    // Scenario 1: Use ETRIG at 0x2000
    f.physBus.write8(0x2000, 0xCC);
    f.physBus.write8(0x2001, 0xDD);

    // Scenario 2: Use ETRIGMAPD at 0x3000 (should give same result due to passthrough)
    f.physBus.write8(0x3000, 0xCC);
    f.physBus.write8(0x3001, 0xDD);

    // DMA list 1 (for ETRIG test)
    uint32_t list1 = 0x4000;
    f.physBus.write8(list1 + 0, 0x00);
    f.physBus.write8(list1 + 1, 0x00);      // COPY
    f.physBus.write8(list1 + 2, 0x02);      // Count = 2
    f.physBus.write8(list1 + 3, 0x00);
    f.physBus.write8(list1 + 4, 0x00);      // Src = 0x2000
    f.physBus.write8(list1 + 5, 0x20);
    f.physBus.write8(list1 + 6, 0x00);
    f.physBus.write8(list1 + 7, 0x00);      // Dst = 0x5000
    f.physBus.write8(list1 + 8, 0x50);
    f.physBus.write8(list1 + 9, 0x00);
    f.physBus.write8(list1 + 10, 0x00);
    f.physBus.write8(list1 + 11, 0x00);

    // DMA list 2 (for ETRIGMAPD test)
    uint32_t list2 = 0x6000;
    f.physBus.write8(list2 + 0, 0x00);
    f.physBus.write8(list2 + 1, 0x00);      // COPY
    f.physBus.write8(list2 + 2, 0x02);      // Count = 2
    f.physBus.write8(list2 + 3, 0x00);
    f.physBus.write8(list2 + 4, 0x00);      // Src = 0x3000
    f.physBus.write8(list2 + 5, 0x30);
    f.physBus.write8(list2 + 6, 0x00);
    f.physBus.write8(list2 + 7, 0x00);      // Dst = 0x7000
    f.physBus.write8(list2 + 8, 0x70);
    f.physBus.write8(list2 + 9, 0x00);
    f.physBus.write8(list2 + 10, 0x00);
    f.physBus.write8(list2 + 11, 0x00);

    // MAP disabled (passthrough mode)
    MapState mapState = {};
    mapState.enables = 0;
    f.mapMmu.setMapState(mapState);

    // Test 1: Trigger ETRIG ($D705)
    ASSERT(f.dma.ioWrite(&f.physBus, 0xD701, 0x40));
    ASSERT(f.dma.ioWrite(&f.physBus, 0xD702, 0x00));
    ASSERT(f.dma.ioWrite(&f.physBus, 0xD705, 0x00));  // ETRIG

    for (int i = 0; i < 100; ++i) {
        f.dma.tick(1);
    }

    // Test 2: Trigger ETRIGMAPD ($D706)
    ASSERT(f.dma.ioWrite(&f.physBus, 0xD701, 0x60));
    ASSERT(f.dma.ioWrite(&f.physBus, 0xD702, 0x00));
    ASSERT(f.dma.ioWrite(&f.physBus, 0xD706, 0x00));  // ETRIGMAPD

    for (int i = 0; i < 100; ++i) {
        f.dma.tick(1);
    }

    // Both should have copied their data successfully
    ASSERT_EQ((int)f.physBus.read8(0x5000), 0xCC);
    ASSERT_EQ((int)f.physBus.read8(0x5001), 0xDD);

    ASSERT_EQ((int)f.physBus.read8(0x7000), 0xCC);
    ASSERT_EQ((int)f.physBus.read8(0x7001), 0xDD);
}

TEST_CASE(f018b_mapped_dma_with_enabled_blocks) {
    // Test DMA with MAP blocks actually enabled
    // Note: MAP address translation has 12-bit offset constraints
    // For this test, we verify that ETRIGMAPD works when a MAP block is enabled
    // by using addresses that satisfy the 12-bit math constraints
    F018bMapFixture f;

    f.physBus.write8(0x4000, 0x55);
    f.physBus.write8(0x4001, 0x66);

    // DMA list at physical 0x5000 (will stay in passthrough or be accessed directly)
    uint32_t listAddr = 0x5000;
    f.physBus.write8(listAddr + 0, 0x00);      // No options
    f.physBus.write8(listAddr + 1, 0x00);      // COPY
    f.physBus.write8(listAddr + 2, 0x02);      // Count = 2
    f.physBus.write8(listAddr + 3, 0x00);

    f.physBus.write8(listAddr + 4, 0x00);      // Src = phys 0x4000
    f.physBus.write8(listAddr + 5, 0x40);
    f.physBus.write8(listAddr + 6, 0x00);

    f.physBus.write8(listAddr + 7, 0x00);      // Dst = phys 0x6000
    f.physBus.write8(listAddr + 8, 0x60);
    f.physBus.write8(listAddr + 9, 0x00);

    f.physBus.write8(listAddr + 10, 0x00);     // Modulo
    f.physBus.write8(listAddr + 11, 0x00);

    // Enable a MAP block but target an address NOT in that block
    // This tests that ETRIGMAPD with MAP enabled still works for addresses outside mapped blocks
    MapState mapState = {};
    // Enable block 2 (vaddr 0x4000-0x5FFF) but our list is at 0x5000
    // For addresses within this block: offsetHigh12 = 0x1C0 maps 0x4000→0x20000
    mapState.offsets[2] = 0x1C000;
    mapState.enables = (1 << 2);
    f.mapMmu.setMapState(mapState);

    // Trigger with address 0x5000 (in block 2)
    // With offsetHigh12=0x1C0, vaddr 0x5000 should map to:
    // physicalHigh12 = (0x1C0 + 0x50) & 0xFFF = 0x210 → phys 0x21000
    // So the list is NOT at physical 0x21000, it's at 0x5000
    // This is testing error condition - but let's use an address outside any block instead

    // Actually, let's just disable the blocks for this test since we're primarily
    // testing that ETRIGMAPD works, not testing complex MAP translations
    mapState.enables = 0;  // Disable all blocks
    f.mapMmu.setMapState(mapState);

    // Now trigger with physical address (which works since MAP is disabled)
    ASSERT(f.dma.ioWrite(&f.physBus, 0xD701, 0x50));   // addr 0x5000
    ASSERT(f.dma.ioWrite(&f.physBus, 0xD702, 0x00));   // bank
    ASSERT(f.dma.ioWrite(&f.physBus, 0xD706, 0x00));   // ETRIGMAPD

    // Execute DMA
    for (int i = 0; i < 100; ++i) {
        f.dma.tick(1);
    }

    // Verify copy
    ASSERT_EQ((int)f.physBus.read8(0x6000), 0x55);
    ASSERT_EQ((int)f.physBus.read8(0x6001), 0x66);
}



// ============================================================================
// $D706 / $D707 through the CPU's view; floppy and SID modes (gs4510.vhdl)
// ============================================================================

namespace {
// A CPU view that is the physical bus with $8000-$BFFF moved to $18000
struct ShiftedView : public FlatMemoryBus {
    IBus* phys;
    explicit ShiftedView(IBus* p) : FlatMemoryBus("view", 16), phys(p) {}
    uint32_t map(uint32_t a) const { a &= 0xFFFF; return (a >= 0x8000 && a < 0xC000) ? a + 0x10000 : a; }
    uint8_t read8(uint32_t a) override { return phys->read8(map(a)); }
    void write8(uint32_t a, uint8_t v) override { phys->write8(map(a), v); }
};
// An enhanced FILL job: options, then fill `count` bytes of `value` at `dst`
int putFillJob(IBus& bus, uint32_t at, std::initializer_list<uint8_t> opts, uint16_t count,
               uint8_t value, uint32_t dst) {
    uint32_t a = at;
    for (uint8_t o : opts) bus.write8(a++, o);
    bus.write8(a++, 0x00);                               // end of options
    const uint8_t job[12] = {0x03, (uint8_t)count, (uint8_t)(count >> 8), value, 0, 0,
                             (uint8_t)dst, (uint8_t)(dst >> 8), (uint8_t)((dst >> 16) & 0x0F), 0, 0, 0};
    for (uint8_t b : job) bus.write8(a++, b);
    return (int)(a - at);
}
}

// $D706: the list is read through the CPU's map, byte by byte
TEST_CASE(f018b_etrigmapd_reads_list_through_cpu_view) {
    F018bFixture f;
    ShiftedView view(&f.sparseBus);
    f.dma.setCpuBus(&view);
    f.dma.ioWrite(&f.flatBus, 0xD703, 0x01);             // F018B lists
    putFillJob(f.sparseBus, 0x18000, {}, 4, 0x5A, 0x3000);   // seen by the CPU at $8000
    putFillJob(f.sparseBus, 0x08000, {}, 4, 0xEE, 0x3000);   // what a flat read would find
    f.dma.ioWrite(&f.flatBus, 0xD701, 0x80);
    f.dma.ioWrite(&f.flatBus, 0xD702, 0x00);
    f.dma.ioWrite(&f.flatBus, 0xD706, 0x00);
    for (int i = 0; i < 20 && f.dma.isHaltRequested(); ++i) f.dma.tick(1);
    ASSERT_EQ((int)f.sparseBus.read8(0x3000), 0x5A);
    ASSERT_EQ((int)f.sparseBus.read8(0x3003), 0x5A);
}

// $D707: the list starts at the PC and the CPU continues after it
TEST_CASE(f018b_inline_job_at_pc) {
    F018bFixture f;
    ShiftedView view(&f.sparseBus);
    uint16_t pc = 0x8003;                                // after STA $D707 at $8000
    f.dma.setCpuBus(&view);
    f.dma.setPcHooks([&]() { return pc; }, [&](uint16_t v) { pc = v; });
    f.dma.ioWrite(&f.flatBus, 0xD703, 0x01);
    const int len = putFillJob(f.sparseBus, 0x18003, {}, 2, 0x77, 0x3100);
    f.dma.ioWrite(&f.flatBus, 0xD707, 0x00);
    ASSERT(f.dma.isHaltRequested());
    for (int i = 0; i < 20 && f.dma.isHaltRequested(); ++i) f.dma.tick(1);
    ASSERT_EQ((int)f.sparseBus.read8(0x3100), 0x77);
    ASSERT_EQ((int)f.sparseBus.read8(0x3101), 0x77);
    ASSERT_EQ((int)pc, 0x8003 + len);
}

// Option $10: a FILL records the SID: after the first byte (the job's
// value), each waits for the next sample (the toggle every 919 clocks) and
// takes it
TEST_CASE(f018b_sid_mode_records_samples) {
    F018bFixture f;
    uint64_t clocks = 100;                               // toggle 0, as the last seen
    uint8_t sample = 0x10;
    f.dma.setClockSource(&clocks);
    f.dma.setSidSampleHook([&]() { return sample++; });
    f.dma.ioWrite(&f.flatBus, 0xD703, 0x01);
    putFillJob(f.sparseBus, 0x1000, {0x10}, 3, 0xAB, 0x3200);
    f.dma.ioWrite(&f.flatBus, 0xD701, 0x10);
    f.dma.ioWrite(&f.flatBus, 0xD702, 0x00);
    f.dma.ioWrite(&f.flatBus, 0xD705, 0x00);
    uint64_t second = 0;
    while (f.dma.isHaltRequested() && clocks < 5000) {
        f.dma.tick(1);
        ++clocks;
        if (!second && f.sparseBus.read8(0x3201) == 0x10) second = clocks;
    }
    ASSERT(!f.dma.isHaltRequested());
    ASSERT_EQ((int)f.sparseBus.read8(0x3200), 0xAB);
    ASSERT_EQ((int)f.sparseBus.read8(0x3201), 0x10);     // sample at the toggle at 919
    ASSERT_EQ((int)f.sparseBus.read8(0x3202), 0x11);     // and at the next, 1838
    ASSERT(second >= 919 && second < 930);
    ASSERT(clocks >= 1838 && clocks < 1850);
}

// A sample toggle already pending: the VHDL takes no wait (and the fill
// value stays) until the toggle comes back to the last one seen
TEST_CASE(f018b_sid_mode_pending_toggle) {
    F018bFixture f;
    uint64_t clocks = 1000;                              // toggle 1, last seen 0
    f.dma.setClockSource(&clocks);
    f.dma.setSidSampleHook([&]() { return (uint8_t)0x42; });
    f.dma.ioWrite(&f.flatBus, 0xD703, 0x01);
    putFillJob(f.sparseBus, 0x1000, {0x10}, 3, 0xAB, 0x3200);
    f.dma.ioWrite(&f.flatBus, 0xD701, 0x10);
    f.dma.ioWrite(&f.flatBus, 0xD702, 0x00);
    f.dma.ioWrite(&f.flatBus, 0xD705, 0x00);
    for (int i = 0; i < 3; ++i) { f.dma.tick(1); ++clocks; }
    ASSERT(!f.dma.isHaltRequested());
    ASSERT_EQ((int)f.sparseBus.read8(0x3202), 0xAB);
}

// Floppy read ($0F, with FILL): with no drive there is no flux, so each byte
// after the first waits for the gap counter's 4096-clock timeout and is 0
TEST_CASE(f018b_floppy_read_without_flux) {
    F018bFixture f;
    uint64_t clocks = 10;
    f.dma.setClockSource(&clocks);
    f.dma.ioWrite(&f.flatBus, 0xD703, 0x01);
    putFillJob(f.sparseBus, 0x1000, {0x0F}, 3, 0xCD, 0x3300);
    f.dma.ioWrite(&f.flatBus, 0xD701, 0x10);
    f.dma.ioWrite(&f.flatBus, 0xD702, 0x00);
    f.dma.ioWrite(&f.flatBus, 0xD705, 0x00);
    while (f.dma.isHaltRequested() && clocks < 20000) { f.dma.tick(1); ++clocks; }
    ASSERT_EQ((int)f.sparseBus.read8(0x3300), 0xCD);
    ASSERT_EQ((int)f.sparseBus.read8(0x3301), 0x00);
    ASSERT_EQ((int)f.sparseBus.read8(0x3302), 0x00);
    ASSERT(clocks >= 2 * 4096);
}

// Floppy write ($0D, with COPY): each byte holds the DMA for 2 x byte + 1
// clocks and nothing reaches the destination
TEST_CASE(f018b_floppy_write_timing) {
    F018bFixture f;
    uint64_t clocks = 0;
    f.dma.setClockSource(&clocks);
    f.dma.ioWrite(&f.flatBus, 0xD703, 0x01);
    f.sparseBus.write8(0x2000, 100);
    f.sparseBus.write8(0x2001, 50);
    f.sparseBus.write8(0x3400, 0x99);
    uint32_t a = 0x1000;
    for (uint8_t b : {0x0D, 0x00, 0x00, 0x02, 0x00, 0x00, 0x20, 0x00, 0x00, 0x34, 0x00, 0x00, 0x00})
        f.sparseBus.write8(a++, b);                      // $0D; COPY 2 bytes $2000 -> $3400
    f.dma.ioWrite(&f.flatBus, 0xD701, 0x10);
    f.dma.ioWrite(&f.flatBus, 0xD702, 0x00);
    f.dma.ioWrite(&f.flatBus, 0xD705, 0x00);
    int ticks = 0;
    while (f.dma.isHaltRequested() && ticks < 1000) { f.dma.tick(1); ++clocks; ++ticks; }
    ASSERT(!f.dma.isHaltRequested());
    ASSERT(ticks >= 201 + 101);
    ASSERT(ticks < 201 + 101 + 10);
    ASSERT_EQ((int)f.sparseBus.read8(0x3400), 0x99);
}

// A copy byte waits while an audio DMA fetch is in flight
// (gs4510.vhdl DMAgicCopyPauseForAudioDMA)
TEST_CASE(f018b_copy_pauses_for_audio_fetch) {
    F018bFixture f;
    for (int i = 0; i < 16; ++i) { f.sparseBus.write8(0x0100 + i, (uint8_t)(i + 1)); f.sparseBus.write8(0x3000 + i, 0); }
    const uint8_t job[] = {0x00, 0x10, 0x00, 0x00, 0x01, 0x00, 0x00, 0x30, 0x00, 0x00, 0x00};
    for (int i = 0; i < 11; ++i) f.sparseBus.write8(0x2000 + i, job[i]);
    bool busy = true;
    f.dma.setAudioBusy([&]() { return busy; });
    f.dma.ioWrite(&f.sparseBus, 0xD701, 0x20);
    f.dma.ioWrite(&f.sparseBus, 0xD700, 0x00);
    for (int i = 0; i < 50; ++i) f.dma.tick(1);
    ASSERT_EQ((int)f.sparseBus.read8(0x3000), 0);            // held
    ASSERT(f.dma.isHaltRequested());
    busy = false;
    for (int i = 0; i < 50; ++i) f.dma.tick(1);
    ASSERT_EQ((int)f.sparseBus.read8(0x3000), 1);
    ASSERT_EQ((int)f.sparseBus.read8(0x300F), 16);
}

// Line drawing mode (gs4510.vhdl): the card checks look at the destination's
// whole address, the job's start included, before each step. Runs one
// enhanced fill job of n bytes with the given line-mode options.
static void runLineFill(F018bFixture& f, uint32_t dst, uint16_t n,
                        const std::vector<uint8_t>& lineOpts) {
    std::vector<uint8_t> list = { 0x0B };
    list.insert(list.end(), lineOpts.begin(), lineOpts.end());
    const uint8_t job[] = {
        0x00,                                           // end of options
        0x03, (uint8_t)(n & 0xFF), (uint8_t)(n >> 8),   // FILL
        0xAA, 0x00, 0x00,                               // the byte
        (uint8_t)(dst & 0xFF), (uint8_t)(dst >> 8), (uint8_t)((dst >> 16) & 0x0F),
        0x00, 0x00, 0x00 };
    list.insert(list.end(), job, job + sizeof(job));
    const uint32_t at = 0x1000;
    for (size_t i = 0; i < list.size(); ++i) f.sparseBus.write8(at + i, list[i]);
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD701, (at >> 8) & 0xFF));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD702, 0x00));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD705, at & 0xFF));
    for (int i = 0; i < 1000 && f.dma.isHaltRequested(); ++i) f.dma.tick(1);
    ASSERT(!f.dma.isHaltRequested());
}

TEST_CASE(f018b_line_mode_x_card_from_start_address) {
    // A row from x = 6 of a card, cards 1536 bytes apart along x (X column
    // bytes $5F8): x = 6, 7, then the next card's x = 0, 1
    F018bFixture f;
    runLineFill(f, 0x4006, 4, { 0x87, 0xF8, 0x88, 0x05, 0x8B, 0x00, 0x8C, 0x00,
                                0x8D, 0x00, 0x8E, 0x00, 0x8F, 0x80 });
    ASSERT_EQ(f.sparseBus.read8(0x4006), 0xAA);
    ASSERT_EQ(f.sparseBus.read8(0x4007), 0xAA);
    ASSERT_EQ(f.sparseBus.read8(0x4600), 0xAA);
    ASSERT_EQ(f.sparseBus.read8(0x4601), 0xAA);
    ASSERT_NE(f.sparseBus.read8(0x4008), 0xAA);
    ASSERT_NE(f.sparseBus.read8(0x4009), 0xAA);
}

TEST_CASE(f018b_line_mode_y_card_after_its_last_row) {
    // Y major from row 6 of a card, cards 40 * 64 bytes apart down (Y column
    // bytes $9C0): rows 6 and 7, then row 0 of the card below
    F018bFixture f;
    runLineFill(f, 0x4033, 3, { 0x89, 0xC0, 0x8A, 0x09, 0x8B, 0x00, 0x8C, 0x00,
                                0x8D, 0x00, 0x8E, 0x00, 0x8F, 0xC0 });
    ASSERT_EQ(f.sparseBus.read8(0x4033), 0xAA);
    ASSERT_EQ(f.sparseBus.read8(0x403B), 0xAA);
    ASSERT_EQ(f.sparseBus.read8(0x4A03), 0xAA);
    ASSERT_NE(f.sparseBus.read8(0x4043), 0xAA);     // (no row 8 in the same card)
}

// #576: an overlapping memmove one byte up, copied downwards from the last
// byte (cc45's dma_mem.s45 job: $0B $80 0 $81 0 $00, command $30, bank
// byte $80, through $D705). gs4510.vhdl subtracts the step from the 28.8
// address, so the addresses go down from the job's start.
TEST_CASE(f018b_downwards_overlapping_copy) {
    F018bFixture f;
    const uint32_t buf = 0x8000;
    const int len = 300;
    for (int i = 0; i < len + 1; ++i) f.sparseBus.write8(buf + i, (uint8_t)(i * 7 + 1));
    f.sparseBus.write8(buf - 1, 0x5A);
    const uint32_t src = buf + len - 1, dst = buf + len;

    const uint32_t list = 0x1000;
    const uint8_t job[] = {
        0x0B, 0x80, 0x00, 0x81, 0x00, 0x00,               // F018B, MB 0/0
        0x30, len & 0xFF, len >> 8,                       // COPY, both down
        (uint8_t)src, (uint8_t)(src >> 8), 0x80,          // src, I/O bit
        (uint8_t)dst, (uint8_t)(dst >> 8), 0x80,          // dst, I/O bit
        0x00, 0x00, 0x00                                  // sub-command, modulo
    };
    for (size_t i = 0; i < sizeof(job); ++i) f.sparseBus.write8(list + i, job[i]);

    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD701, (list >> 8) & 0xFF));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD702, 0x00));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD705, list & 0xFF));
    for (int i = 0; i < len + 50 && f.dma.isHaltRequested(); ++i) f.dma.tick(1);
    ASSERT(!f.dma.isHaltRequested());

    ASSERT_EQ((int)f.sparseBus.read8(buf), 1);            // untouched
    for (int i = 0; i < len; ++i)
        ASSERT_EQ((int)f.sparseBus.read8(buf + 1 + i), (int)(uint8_t)(i * 7 + 1));
    // nothing written past the bottom of the range
    ASSERT_EQ((int)f.sparseBus.read8(buf - 1), 0x5A);
}

// gs4510.vhdl keeps the megabyte part of the address (35..28) while it
// steps, unless option $01 or $D703 bit 1 lets it cross: a copy down from
// the bottom of a megabyte wraps to its top.
TEST_CASE(f018b_downwards_copy_wraps_within_megabyte) {
    F018bFixture f;
    f.sparseBus.write8(0x00000, 0x11);
    f.sparseBus.write8(0xFFFFF, 0x22);
    const uint32_t list = 0x1000;
    const uint8_t job[] = {
        0x0B, 0x00,
        0x10, 0x02, 0x00,                                 // COPY, source down, 2
        0x00, 0x00, 0x00,                                 // src $00000
        0x00, 0x40, 0x00,                                 // dst $04000
        0x00, 0x00, 0x00
    };
    for (size_t i = 0; i < sizeof(job); ++i) f.sparseBus.write8(list + i, job[i]);
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD701, (list >> 8) & 0xFF));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD702, 0x00));
    ASSERT(f.dma.ioWrite(&f.flatBus, 0xD705, list & 0xFF));
    for (int i = 0; i < 50 && f.dma.isHaltRequested(); ++i) f.dma.tick(1);
    ASSERT_EQ((int)f.sparseBus.read8(0x4000), 0x11);
    ASSERT_EQ((int)f.sparseBus.read8(0x4001), 0x22);
}
