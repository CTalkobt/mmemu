#include "test_harness.h"
#include "plugins/devices/vic4/main/vic4.h"
#include "plugins/devices/map_mmu/main/key_register.h"
#include "libmem/main/memory_bus.h"
#include "libdebug/main/gfx_view.h"
#include <vector>
#include <algorithm>

TEST_CASE(vic4_personality_lock) {
    VIC4 vic;
    uint8_t val = 0;

    // Initially locked
    ASSERT(vic.isLocked());

    // Extended registers should read $FF when locked
    ASSERT(vic.ioRead(nullptr, 0xD040, &val));
    ASSERT_EQ(val, 0xFF);

    // Unlock
    vic.setLocked(false);
    ASSERT(!vic.isLocked());

    // Now should read internal state (default 0)
    ASSERT(vic.ioRead(nullptr, 0xD040, &val));
    ASSERT_EQ(val, 0x00);
}

TEST_CASE(vic4_extended_registers) {
    VIC4 vic;
    vic.setLocked(false);
    uint8_t val = 0;

    // Write to $D040
    vic.ioWrite(nullptr, 0xD040, 0x42);
    ASSERT(vic.ioRead(nullptr, 0xD040, &val));
    ASSERT_EQ(val, 0x42);

    // Write to $D07F
    vic.ioWrite(nullptr, 0xD07F, 0x7F);
    ASSERT(vic.ioRead(nullptr, 0xD07F, &val));
    ASSERT_EQ(val, 0x7F);
}

TEST_CASE(vic4_palette_access) {
    VIC4 vic;
    vic.setLocked(false);
    uint8_t val = 0;

    // $D101: Palette 1 Red
    vic.ioWrite(nullptr, 0xD101, 0xAA);
    ASSERT(vic.ioRead(nullptr, 0xD101, &val));
    ASSERT_EQ(val, 0xAA);

    // $D201: Palette 1 Green
    vic.ioWrite(nullptr, 0xD201, 0xBB);
    ASSERT(vic.ioRead(nullptr, 0xD201, &val));
    ASSERT_EQ(val, 0xBB);

    // $D301: Palette 1 Blue
    vic.ioWrite(nullptr, 0xD301, 0xCC);
    ASSERT(vic.ioRead(nullptr, 0xD301, &val));
    ASSERT_EQ(val, 0xCC);
}

TEST_CASE(vic4_key_integration) {
    VIC4 vic;
    KeyRegister keyReg;

    // Wire them via callback as in factory
    keyReg.setPersonalityChangeCallback([&vic](IopersonalityMode mode) {
        vic.setLocked(mode != IopersonalityMode::MEGA65);
    });

    ASSERT(vic.isLocked());

    // Switch to MEGA65 personality
    keyReg.ioWrite(nullptr, 0xD02F, 0x47);
    keyReg.ioWrite(nullptr, 0xD02F, 0x53);
    
    ASSERT(!vic.isLocked());

    // Switch back to C64
    keyReg.ioWrite(nullptr, 0xD02F, 0x00);
    keyReg.ioWrite(nullptr, 0xD02F, 0x00);

    ASSERT(vic.isLocked());
}

// --- Rendering tests ---

namespace {

struct Vic4Fixture {
    FlatMemoryBus bus{"system", 20};     // bitplanes reach past 64 KB
    std::vector<uint8_t> charRom = std::vector<uint8_t>(4096, 0);
    std::vector<uint8_t> colorRam = std::vector<uint8_t>(32768, 0);   // the MEGA65's 32 KB
    VIC4 vic;

    Vic4Fixture() {
        vic.setDmaBus(&bus);
        vic.setCharRom(charRom.data(), charRom.size());
        vic.setColorRam(colorRam.data());
        vic.reset();
    }

    void unlock() { vic.setLocked(false); }
};

} // namespace

TEST_CASE(vic4_render_locked) {
    Vic4Fixture f;
    f.vic.ioWrite(nullptr, 0xD020, 0x01); // white border

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);
    ASSERT_EQ(buf[0], (uint32_t)0xFFFFFFFF); // VIC2 rendering
}

TEST_CASE(vic4_render_unlocked_vic3_fallback) {
    Vic4Fixture f;
    f.unlock();

    // No FCM bits → falls through to VIC3
    f.vic.ioWrite(nullptr, 0xD054, 0x00);
    f.vic.ioWrite(nullptr, 0xD020, 0x01);

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);
    ASSERT_EQ(buf[0], f.vic.getPaletteRGBA(1));
}

TEST_CASE(vic4_tick) {
    Vic4Fixture f;
    // Tick should advance raster via VIC3→VIC2
    f.vic.tick(VIC2::PAL_CYCLES_PER_LINE);
    uint8_t val;
    f.vic.ioRead(nullptr, 0xD012, &val);
    ASSERT_EQ(val, (uint8_t)1);
}

TEST_CASE(vic4_screen_base_register) {
    Vic4Fixture f;
    f.unlock();

    // $D060-$D063: SCRNPTR
    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD062, 0x00);
    f.vic.ioWrite(nullptr, 0xD063, 0x00);
    ASSERT_EQ(f.vic.screenBase(), (uint32_t)0x0400);

    // 28-bit address
    f.vic.ioWrite(nullptr, 0xD063, 0x01);
    ASSERT_EQ(f.vic.screenBase(), (uint32_t)0x01000400);
}

TEST_CASE(vic4_char_base_register) {
    Vic4Fixture f;
    f.unlock();

    // $D068-$D06A: CHARPTR
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x10);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);
    ASSERT_EQ(f.vic.charBitmapBase(), (uint32_t)0x1000);
}

TEST_CASE(vic4_col_base_register) {
    Vic4Fixture f;
    f.unlock();

    f.vic.ioWrite(nullptr, 0xD064, 0x00);
    f.vic.ioWrite(nullptr, 0xD065, 0x08);
    ASSERT_EQ(f.vic.getColBase(), (uint16_t)0x0800);
}

TEST_CASE(vic4_d054_bits) {
    Vic4Fixture f;
    f.unlock();

    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_CHR16 | VIC4::D054_FCLRLO);
    ASSERT_EQ(f.vic.d054(), (uint8_t)(VIC4::D054_CHR16 | VIC4::D054_FCLRLO));
}

// --- FCM tests ---

TEST_CASE(vic4_fcm_basic) {
    Vic4Fixture f;
    f.unlock();

    // Enable FCLRLO (FCM for char ≤ $FF)
    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_FCLRLO);

    // Set border/bg
    f.vic.ioWrite(nullptr, 0xD020, 0x00); // black border
    f.vic.ioWrite(nullptr, 0xD021, 0x00); // black bg

    // SCRNPTR at $0400 (default VIC-II screen area)
    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD062, 0x00);
    f.vic.ioWrite(nullptr, 0xD063, 0x00);

    // CHARPTR at $2000
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);

    // Screen RAM: char 1 at position (0,0)
    // viciv.vhdl: full-colour glyphs come from glyph * 64, not CHARPTR ($81 * 64 = $2040)
    f.bus.write8(0x0400, 0x81);

    // FCM char data: char 1 at $2000 + 1*64 = $2040
    // Row 0, pixel 0 = palette index 5 (green)
    f.bus.write8(0x2040, 5);
    // Row 0, pixel 1 = palette index 0 (bg)
    f.bus.write8(0x2041, 0);

    // Color RAM: fg color for $FF substitution (not used here)
    f.colorRam[0] = 0x01;

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);

    int px = VIC4::V4_DISPLAY_X;
    int py = VIC4::V4_DISPLAY_Y;

    // Pixel 0 = palette 5 (green), doubled in 40-col mode
    ASSERT_EQ(buf[py * VIC4::V4_FRAME_W + px], f.vic.getPaletteRGBA(5));
    ASSERT_EQ(buf[py * VIC4::V4_FRAME_W + px + 1], f.vic.getPaletteRGBA(5));
    // Pixel 1 = palette 0 (bg = black), at px+2 due to doubling
    ASSERT_EQ(buf[py * VIC4::V4_FRAME_W + px + 2], f.vic.getPaletteRGBA(0));
}

TEST_CASE(vic4_fcm_ff_uses_color_ram) {
    Vic4Fixture f;
    f.unlock();

    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);

    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD062, 0x00);
    f.vic.ioWrite(nullptr, 0xD063, 0x00);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);

    // Screen: char 0
    f.bus.write8(0x0400, 0x80);   // $80 * 64 = $2000

    // FCM char data for char 0: row 0, pixel 0 = $FF
    f.bus.write8(0x2000, 0xFF);

    // Color RAM: fg = palette index 7 (yellow)
    f.colorRam[0] = 7;

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);

    int px = VIC4::V4_DISPLAY_X;
    int py = VIC4::V4_DISPLAY_Y;

    // $FF pixel → uses colour RAM fg (index 7)
    ASSERT_EQ(buf[py * VIC4::V4_FRAME_W + px], f.vic.getPaletteRGBA(7));
}

TEST_CASE(vic4_fcm_chr16) {
    Vic4Fixture f;
    f.unlock();

    // CHR16 + FCLRHI (FCM for char > $FF)
    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_CHR16 | VIC4::D054_FCLRHI);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);

    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD062, 0x00);
    f.vic.ioWrite(nullptr, 0xD063, 0x00);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x00);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);

    // 16-bit char number: $0100 (> $FF → FCLRHI applies)
    f.bus.write8(0x0400, 0x00); // lo byte
    f.bus.write8(0x0401, 0x01); // hi byte → char 256

    // FCM data for char 256: at charBase + 256*64 = $0000 + $4000 = $4000
    f.bus.write8(0x4000, 3); // pixel 0 = palette 3 (cyan)

    f.colorRam[0] = 0x01;

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);

    int px = VIC4::V4_DISPLAY_X;
    int py = VIC4::V4_DISPLAY_Y;
    ASSERT_EQ(buf[py * VIC4::V4_FRAME_W + px], f.vic.getPaletteRGBA(3));
}

TEST_CASE(vic4_fcm_fclrlo_only) {
    Vic4Fixture f;
    f.unlock();

    // FCLRLO only — char > $FF should NOT be rendered as FCM
    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_CHR16 | VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);

    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);

    // 16-bit char $0100 (> $FF, FCLRHI not set → not FCM)
    f.bus.write8(0x0400, 0x00);
    f.bus.write8(0x0401, 0x01);

    // Put something visible in FCM data
    f.bus.write8(0x2000 + 256 * 64, 5);

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);

    int px = VIC4::V4_DISPLAY_X;
    int py = VIC4::V4_DISPLAY_Y;
    // Should be border (black), not palette 5 — FCM skipped this char
    ASSERT_EQ(buf[py * VIC4::V4_FRAME_W + px], f.vic.getPaletteRGBA(0));
}

// --- NCM tests ---

TEST_CASE(vic4_ncm_basic) {
    Vic4Fixture f;
    f.unlock();

    // CHR16 + FCLRLO → enables per-char NCM via colour RAM bit 3
    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_CHR16 | VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);

    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD062, 0x00);
    f.vic.ioWrite(nullptr, 0xD063, 0x00);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);

    // 16-bit screen RAM: char 0 (lo=0, hi=0)
    f.bus.write8(0x0400, 0x80);   // glyph $80: data at $2000
    f.bus.write8(0x0401, 0x00);

    // CHR16: colour byte 0 bit 3 = NCM, byte 1 = the colour ($A0)
    f.colorRam[0] = 0x08;
    f.colorRam[1] = 0xA0;

    // NCM char data at $2000 + 0*64 = $2000
    // Row 0, byte 0: the low nibble is the left pixel (viciv.vhdl
    // Paint4bitColourPixels): $A5, then $A3
    f.bus.write8(0x2000, 0x35);

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);

    int px = VIC4::V4_DISPLAY_X;
    int py = VIC4::V4_DISPLAY_Y;

    // Left pixel: upper 4 bits from colour RAM ($A0) | low nibble (5) = $A5
    // Doubled in 40-col mode: px+0 and px+1
    ASSERT_EQ(buf[py * VIC4::V4_FRAME_W + px], f.vic.getPaletteRGBA(0xA5));
    ASSERT_EQ(buf[py * VIC4::V4_FRAME_W + px + 1], f.vic.getPaletteRGBA(0xA5));
    // Right pixel: $A0 | high nibble (3) = $A3, at px+2 and px+3
    ASSERT_EQ(buf[py * VIC4::V4_FRAME_W + px + 2], f.vic.getPaletteRGBA(0xA3));
    ASSERT_EQ(buf[py * VIC4::V4_FRAME_W + px + 3], f.vic.getPaletteRGBA(0xA3));
}

TEST_CASE(vic4_ncm_nibble_f_uses_color_ram) {
    Vic4Fixture f;
    f.unlock();

    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_CHR16 | VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);

    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);

    f.bus.write8(0x0400, 0x80);
    f.bus.write8(0x0401, 0x00);

    // Colour RAM: NCM flag set (bit 3), full value = 0x78
    f.colorRam[0] = 0x08;
    f.colorRam[1] = 0x78;

    // NCM data: byte = $FF → high nibble=$F, low nibble=$F
    f.bus.write8(0x2000, 0xFF);

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);

    int px = VIC4::V4_DISPLAY_X;
    int py = VIC4::V4_DISPLAY_Y;

    // Nibble $F → use full colour RAM value (0x78) as palette index
    ASSERT_EQ(buf[py * VIC4::V4_FRAME_W + px], f.vic.getPaletteRGBA(0x78));
    ASSERT_EQ(buf[py * VIC4::V4_FRAME_W + px + 1], f.vic.getPaletteRGBA(0x78));
}

TEST_CASE(vic4_ncm_zero_nibble_is_bg) {
    Vic4Fixture f;
    f.unlock();

    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_CHR16 | VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x02); // bg = red (palette 2)

    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);

    f.bus.write8(0x0400, 0x80);
    f.bus.write8(0x0401, 0x00);

    f.colorRam[0] = 0x08; // NCM flag set
    f.colorRam[1] = 0xA0;

    // NCM data: $00 → both nibbles = 0 → background
    f.bus.write8(0x2000, 0x00);

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);

    int px = VIC4::V4_DISPLAY_X;
    int py = VIC4::V4_DISPLAY_Y;
    ASSERT_EQ(buf[py * VIC4::V4_FRAME_W + px], f.vic.getPaletteRGBA(2));
}

// --- Variable columns/rows and line step ---

TEST_CASE(vic4_chrcount_default) {
    Vic4Fixture f;
    f.unlock();
    // Default CHRCOUNT = 0 → getChrCount returns -1 (use default)
    ASSERT_EQ(f.vic.getChrCount(), -1);
}

TEST_CASE(vic4_chrcount_custom) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD05E, 60); // 60 columns
    ASSERT_EQ(f.vic.getChrCount(), 60);
}

TEST_CASE(vic4_disprows_default) {
    Vic4Fixture f;
    f.unlock();
    // DISPROWS holds the last row's number (viciv.vhdl display_row_count): 24 → 25
    ASSERT_EQ(f.vic.getDispRows(), 25);
}

TEST_CASE(vic4_disprows_custom) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD07B, 49); // 50 rows
    ASSERT_EQ(f.vic.getDispRows(), 50);
}

TEST_CASE(vic4_linestep_default) {
    Vic4Fixture f;
    f.unlock();
    // Default = 0 → auto
    ASSERT_EQ(f.vic.getLineStep(), (uint16_t)0);
}

TEST_CASE(vic4_linestep_custom) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD058, 0x80); // LSB
    f.vic.ioWrite(nullptr, 0xD059, 0x00); // MSB → 128 bytes per row
    ASSERT_EQ(f.vic.getLineStep(), (uint16_t)128);
}

TEST_CASE(vic4_fcm_variable_rows) {
    Vic4Fixture f;
    f.unlock();

    // FCM with only 2 rows
    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD07B, 1); // 2 rows
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);

    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);

    // Char 1 at row 0 col 0
    f.bus.write8(0x0400, 0x81);   // glyph * 64: $2040
    // Char 1 FCM data: pixel 0 = palette 5
    f.bus.write8(0x2040, 5);
    f.colorRam[0] = 0x01;

    // Char 2 at row 1 col 0
    f.bus.write8(0x0400 + 40, 0x82);
    f.bus.write8(0x2080, 7); // char 2 pixel 0 = palette 7
    f.colorRam[40] = 0x01;

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);

    int px = VIC4::V4_DISPLAY_X;
    // Row 0
    ASSERT_EQ(buf[VIC4::V4_DISPLAY_Y * VIC4::V4_FRAME_W + px], f.vic.getPaletteRGBA(5));
    // Row 1 (8 pixels down)
    ASSERT_EQ(buf[(VIC4::V4_DISPLAY_Y + 16) * VIC4::V4_FRAME_W + px], f.vic.getPaletteRGBA(7));
    // Row 2 should NOT have been rendered (only 2 rows) — stays as border (black)
    ASSERT_EQ(buf[(VIC4::V4_DISPLAY_Y + 32) * VIC4::V4_FRAME_W + px], f.vic.getPaletteRGBA(0));
}

TEST_CASE(vic4_fcm_linestep) {
    Vic4Fixture f;
    f.unlock();

    // FCM with custom line step (64 bytes between rows instead of default 40)
    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD058, 64); // LINESTEP LSB = 64
    f.vic.ioWrite(nullptr, 0xD059, 0);  // LINESTEP MSB = 0
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);

    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);

    // Row 0, col 0: char 1
    f.bus.write8(0x0400, 0x81);   // glyph * 64: $2040
    f.bus.write8(0x2040, 3); // char 1 pixel 0 = palette 3
    f.colorRam[0] = 0x01;

    // Row 1 starts at scrBase + lineStep = $0400 + 64 = $0440
    f.bus.write8(0x0440, 0x82);
    f.bus.write8(0x2080, 9); // char 2 pixel 0 = palette 9
    f.colorRam[64] = 0x01; // colour RAM rows step by LINESTEP too (first_card_of_row)

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);

    int px = VIC4::V4_DISPLAY_X;
    ASSERT_EQ(buf[VIC4::V4_DISPLAY_Y * VIC4::V4_FRAME_W + px], f.vic.getPaletteRGBA(3));
    ASSERT_EQ(buf[(VIC4::V4_DISPLAY_Y + 16) * VIC4::V4_FRAME_W + px], f.vic.getPaletteRGBA(9));
}

TEST_CASE(vic4_ncm_without_chr16_is_fcm) {
    Vic4Fixture f;
    f.unlock();

    // FCLRLO but no CHR16 → NCM flag in colour RAM is ignored, all chars are FCM
    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);

    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);

    f.bus.write8(0x0400, 0x80); // glyph $80: $2000

    // Colour RAM has bit 3 set, but CHR16 is off → treated as FCM
    f.colorRam[0] = 0x08;

    // FCM data: pixel 0 = palette 5
    f.bus.write8(0x2000, 5);

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);

    int px = VIC4::V4_DISPLAY_X;
    int py = VIC4::V4_DISPLAY_Y;
    // Should render as FCM (byte=5 → palette 5), not NCM
    ASSERT_EQ(buf[py * VIC4::V4_FRAME_W + px], f.vic.getPaletteRGBA(5));
}

// --- Sprite extension tests ---

// Frame position of VIC-IV sprite coordinates (VIC-II resolution): X=24, Y=50
// is the display's top-left, each sprite pixel two physical pixels wide.
static int sprFx(int x) { return VIC4::V4_DISPLAY_X + (x - 24) * 2; }
static int sprFy(int y) { return VIC4::V4_DISPLAY_Y + (y - 50) * 2; }   // two frame lines per VIC-II line

TEST_CASE(vic4_sprite_extended_height) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD016, 0xC8);   // legacy write: TEXTXPOS = $D05C + 0 = 80

    // FCM mode so renderFCM calls renderSpritesV4
    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);
    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);

    // Enable sprite 0
    f.vic.ioWrite(nullptr, 0xD015, 0x01);
    f.vic.ioWrite(nullptr, 0xD000, 50); // X
    f.vic.ioWrite(nullptr, 0xD001, 60); // Y
    f.vic.ioWrite(nullptr, 0xD027, 0x01); // color = white

    // Default pointer: screen=$0400, ptr at $07F8
    f.bus.write8(0x07F8, 0x0D); // data at $0340

    // Enable extended height for sprite 0: 30 pixels tall
    f.vic.ioWrite(nullptr, 0xD055, 0x01); // SPRHGTEN sprite 0
    f.vic.ioWrite(nullptr, 0xD056, 30);   // SPRHGHT = 30

    // Fill all 30 rows of sprite data (3 bytes/row) with $FF
    for (int r = 0; r < 30; r++) {
        f.bus.write8(0x0340 + r * 3, 0xFF);
        f.bus.write8(0x0340 + r * 3 + 1, 0xFF);
        f.bus.write8(0x0340 + r * 3 + 2, 0xFF);
    }

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);

    int fx = sprFx(50), fy = sprFy(60);
    // Row 0 should be white
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx], f.vic.getPaletteRGBA(1));
    // Row 21 (beyond VIC-II limit) should also be white
    ASSERT_EQ(buf[(fy + 42) * VIC4::V4_FRAME_W + fx], f.vic.getPaletteRGBA(1));
    // Row 29 (last) should be white
    ASSERT_EQ(buf[(fy + 58) * VIC4::V4_FRAME_W + fx], f.vic.getPaletteRGBA(1));
    // Row 30 should NOT be sprite (background = black)
    ASSERT_EQ(buf[(fy + 60) * VIC4::V4_FRAME_W + fx], f.vic.getPaletteRGBA(0));
}

TEST_CASE(vic4_sprite_16colour) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD016, 0xC8);   // legacy write: TEXTXPOS = $D05C + 0 = 80

    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);
    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);

    // Enable sprite 0
    f.vic.ioWrite(nullptr, 0xD015, 0x01);
    f.vic.ioWrite(nullptr, 0xD000, 50);
    f.vic.ioWrite(nullptr, 0xD001, 60);

    f.bus.write8(0x07F8, 0x0D); // data at $0340

    // Enable 16-colour for sprite 0
    f.vic.ioWrite(nullptr, 0xD06B, 0x01);

    // 16-colour: 4 bits/pixel, 3 bytes/row = 6 pixels per row
    // Byte 0 of row 0: high nibble=5, low nibble=3
    f.bus.write8(0x0340, 0x53);

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);

    // Color = sprite# * 16 + nibble. Sprite 0 → 0*16+5=5, 0*16+3=3; each pixel doubled
    int fx = sprFx(50), fy = sprFy(60);
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx], f.vic.getPaletteRGBA(5));
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx + 2], f.vic.getPaletteRGBA(3));
}

TEST_CASE(vic4_sprite_16colour_transparent) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD016, 0xC8);   // legacy write: TEXTXPOS = $D05C + 0 = 80

    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD020, 0x06); // blue border/bg
    f.vic.ioWrite(nullptr, 0xD021, 0x06);
    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);

    f.vic.ioWrite(nullptr, 0xD015, 0x01);
    f.vic.ioWrite(nullptr, 0xD000, 50);
    f.vic.ioWrite(nullptr, 0xD001, 60);
    f.bus.write8(0x07F8, 0x0D);

    f.vic.ioWrite(nullptr, 0xD06B, 0x01); // 16-colour sprite 0

    // Nibble 0 = transparent
    f.bus.write8(0x0340, 0x05); // high=0 (transparent), low=5

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);

    // First pixel: transparent → background (blue)
    int fx = sprFx(50), fy = sprFy(60);
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx], f.vic.getPaletteRGBA(6));
    // Second pixel: nibble 5 → palette 0*16+5=5 (doubled)
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx + 2], f.vic.getPaletteRGBA(5));
}

TEST_CASE(vic4_sprite_y_msb) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD016, 0xC8);   // legacy write: TEXTXPOS = $D05C + 0 = 80

    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);
    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);

    f.vic.ioWrite(nullptr, 0xD015, 0x01);
    f.vic.ioWrite(nullptr, 0xD000, 50);
    f.vic.ioWrite(nullptr, 0xD001, 100);  // Y low = 100

    f.bus.write8(0x07F8, 0x0D);
    f.vic.ioWrite(nullptr, 0xD027, 0x01);

    f.bus.write8(0x0340, 0xFF);
    f.bus.write8(0x0341, 0xFF);
    f.bus.write8(0x0342, 0xFF);

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);
    int fx = sprFx(50), fy = sprFy(100);
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx], f.vic.getPaletteRGBA(1));

    // SPRYMSBS: sprite 0 bit 8 set → Y = 356, below the display window
    f.vic.ioWrite(nullptr, 0xD077, 0x01);
    f.vic.renderFrame(buf);
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx], f.vic.getPaletteRGBA(0));
}

TEST_CASE(vic4_sprite_pointer_relocation) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD016, 0xC8);   // legacy write: TEXTXPOS = $D05C + 0 = 80

    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);
    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);

    f.vic.ioWrite(nullptr, 0xD015, 0x01);
    f.vic.ioWrite(nullptr, 0xD000, 50);
    f.vic.ioWrite(nullptr, 0xD001, 60);
    f.vic.ioWrite(nullptr, 0xD027, 0x01);

    // Relocate sprite pointers to $0800
    f.vic.ioWrite(nullptr, 0xD06C, 0x00); // SPRPTRADRLSB
    f.vic.ioWrite(nullptr, 0xD06D, 0x08); // SPRPTRADRMSB
    f.vic.ioWrite(nullptr, 0xD06E, 0x00); // SPRPTRBNK (no SPRPTR16)

    // Sprite 0 pointer at $0800: value $0E → data at $0E*64 = $0380
    f.bus.write8(0x0800, 0x0E);

    // Sprite data at $0380
    f.bus.write8(0x0380, 0xFF);
    f.bus.write8(0x0381, 0xFF);
    f.bus.write8(0x0382, 0xFF);

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);

    ASSERT_EQ(buf[sprFy(60) * VIC4::V4_FRAME_W + sprFx(50)], f.vic.getPaletteRGBA(1));
}

// #159 follow-up: VIC-IV multicolour sprites, 8-bit colours
TEST_CASE(vic4_sprite_multicolor) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD016, 0xC8);   // legacy write: TEXTXPOS = $D05C + 0 = 80
    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);
    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);

    f.vic.ioWrite(nullptr, 0xD015, 0x01);
    f.vic.ioWrite(nullptr, 0xD000, 100);
    f.vic.ioWrite(nullptr, 0xD001, 100);
    f.vic.ioWrite(nullptr, 0xD01C, 0x01);   // multicolour
    f.vic.ioWrite(nullptr, 0xD025, 0x25);   // 8-bit palette indexes
    f.vic.ioWrite(nullptr, 0xD026, 0x47);
    f.vic.ioWrite(nullptr, 0xD027, 0x83);
    f.bus.write8(0x07F8, 0x0D);
    f.bus.write8(0x0340, 0x1B);             // pairs 00 01 10 11

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);
    int fx = sprFx(100), fy = sprFy(100);
    // Each sprite pixel is 2 physical pixels; a multicolour pair is 4
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx + 0],  f.vic.getPaletteRGBA(0));
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx + 4],  f.vic.getPaletteRGBA(0x25));
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx + 7],  f.vic.getPaletteRGBA(0x25));
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx + 8],  f.vic.getPaletteRGBA(0x83));
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx + 12], f.vic.getPaletteRGBA(0x47));
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx + 15], f.vic.getPaletteRGBA(0x47));
}

// SPR640: X counts physical pixels from the raster's left (viciv.vhdl), so
// X = TEXTXPOS (80) is the display's left edge; pixels 1 wide
TEST_CASE(vic4_sprite_spr640_and_clipping) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD016, 0xC8);   // legacy write: TEXTXPOS = $D05C + 0 = 80
    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_FCLRLO | VIC4::D054_SPRH640);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);
    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);
    f.vic.ioWrite(nullptr, 0xD015, 0x01);
    f.vic.ioWrite(nullptr, 0xD000, 72);     // SPR640: X counts from pixel 0; display at 80
    f.vic.ioWrite(nullptr, 0xD001, 100);
    f.vic.ioWrite(nullptr, 0xD027, 0x01);
    f.bus.write8(0x07F8, 0x0D);
    f.bus.write8(0x0340, 0xFF); f.bus.write8(0x0341, 0xFF); f.bus.write8(0x0342, 0xFF);

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    f.vic.renderFrame(buf);
    int fy = sprFy(100);
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + VIC4::V4_DISPLAY_X - 1], f.vic.getPaletteRGBA(0));  // border
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + VIC4::V4_DISPLAY_X],      f.vic.getPaletteRGBA(1));
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + VIC4::V4_DISPLAY_X + 15], f.vic.getPaletteRGBA(1));  // 24-8 px
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + VIC4::V4_DISPLAY_X + 16], f.vic.getPaletteRGBA(0));
}

// $D01B: behind-background sprites are covered by FCM pixels that are not 0
TEST_CASE(vic4_sprite_background_priority) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD016, 0xC8);   // legacy write: TEXTXPOS = $D05C + 0 = 80
    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);
    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);
    // Top-left cell shows FCM character $C0 ($C0 * 64 = $3000): first pixel 2, rest 0
    f.bus.write8(0x0400, 0xC0);
    f.bus.write8(0x3000, 0x02);

    f.vic.ioWrite(nullptr, 0xD015, 0x01);
    f.vic.ioWrite(nullptr, 0xD000, 24);
    f.vic.ioWrite(nullptr, 0xD001, 50);
    f.vic.ioWrite(nullptr, 0xD027, 0x01);
    f.bus.write8(0x07F8, 0x0D);
    f.bus.write8(0x0340, 0xFF);

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    int fx = sprFx(24), fy = sprFy(50);
    f.vic.renderFrame(buf);
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx], f.vic.getPaletteRGBA(1));      // in front
    f.vic.ioWrite(nullptr, 0xD01B, 0x01);
    f.vic.renderFrame(buf);
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx], f.vic.getPaletteRGBA(2));      // FCM pixel covers it
    // viciv.vhdl: an FCM pixel 0 is foreground too (PaintFullColourPixels
    // writes force_chars_foreground, 1 by default; xemu has it background)
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx + 2], f.vic.getPaletteRGBA(0));
    // A hires character's 0 pixels are background: the sprite shows
    f.vic.ioWrite(nullptr, 0xD054, 0);
    f.bus.write8(0x2000 + 0xC0 * 8, 0x80);
    f.vic.renderFrame(buf);
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + fx + 2], f.vic.getPaletteRGBA(1));
}

// viciv.vhdl: legacy register writes set TEXTXPOS from the side border and
// $D016 X scroll, and sprites are placed relative to $D067 and TEXTXPOS
TEST_CASE(vic4_textxpos_and_sprite_first_x) {
    Vic4Fixture f;
    f.unlock();
    ASSERT_EQ(f.vic.getSideBorderWidth(), 80);
    f.vic.ioWrite(nullptr, 0xD016, 0xC8);
    ASSERT_EQ(f.vic.getTextXPos(), 80);
    f.vic.ioWrite(nullptr, 0xD016, 0xCB);           // X scroll 3: 2 physical pixels each
    ASSERT_EQ(f.vic.getTextXPos(), 86);
    f.vic.ioWrite(nullptr, 0xD031, 0x80);           // H640: VIC-III compatibility delta -2
    ASSERT_EQ(f.vic.getTextXPos(), 84);
    f.vic.ioWrite(nullptr, 0xD031, 0x00);
    f.vic.ioWrite(nullptr, 0xD016, 0xC8);

    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);
    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);
    f.vic.ioWrite(nullptr, 0xD015, 0x01);
    f.vic.ioWrite(nullptr, 0xD000, 100);
    f.vic.ioWrite(nullptr, 0xD001, 100);
    f.vic.ioWrite(nullptr, 0xD027, 0x01);
    f.bus.write8(0x07F8, 0x0D);
    f.bus.write8(0x0340, 0x80);                     // one sprite pixel

    uint32_t buf[VIC4::V4_FRAME_W * VIC4::V4_FRAME_H];
    int fy = sprFy(100);
    f.vic.renderFrame(buf);
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + sprFx(100)], f.vic.getPaletteRGBA(1));

    f.vic.ioWrite(nullptr, 0xD067, 41);             // sprite X counting starts 10 pixels later
    f.vic.renderFrame(buf);
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + sprFx(100)], f.vic.getPaletteRGBA(0));
    ASSERT_EQ(buf[fy * VIC4::V4_FRAME_W + sprFx(100) + 10], f.vic.getPaletteRGBA(1));
}

// --- Display geometry accessors ---

TEST_CASE(vic4_border_positions) {
    Vic4Fixture f;
    f.unlock();

    // Top border: $D048-$D049
    f.vic.ioWrite(nullptr, 0xD048, 0x24);
    f.vic.ioWrite(nullptr, 0xD049, 0x01); // low nibble only
    ASSERT_EQ(f.vic.getTopBorder(), (uint16_t)0x124);

    // Bottom border: $D04A-$D04B
    f.vic.ioWrite(nullptr, 0xD04A, 0xC8);
    f.vic.ioWrite(nullptr, 0xD04B, 0x00);
    ASSERT_EQ(f.vic.getBottomBorder(), (uint16_t)0xC8);

    // Text X: $D04C-$D04D
    f.vic.ioWrite(nullptr, 0xD04C, 0x20);
    f.vic.ioWrite(nullptr, 0xD04D, 0x00);
    ASSERT_EQ(f.vic.getTextXPos(), (uint16_t)0x20);

    // Text Y: $D04E-$D04F
    f.vic.ioWrite(nullptr, 0xD04E, 0x33);
    f.vic.ioWrite(nullptr, 0xD04F, 0x00);
    ASSERT_EQ(f.vic.getTextYPos(), (uint16_t)0x33);

    // Side border: $D05C-$D05D
    f.vic.ioWrite(nullptr, 0xD05C, 0x18);
    f.vic.ioWrite(nullptr, 0xD05D, 0x00);
    ASSERT_EQ(f.vic.getSideBorderWidth(), (uint16_t)0x18);
}

// --- Palette banks ---

TEST_CASE(vic4_palette_banks) {
    Vic4Fixture f;
    f.unlock();

    // $D070 (viciv.vhdl): MAPEDPAL(7-6) | BTPALSEL(5-4) | SPRPALSEL(3-2) | ABTPALSEL(1-0)
    f.vic.ioWrite(nullptr, 0xD070, 0xE4); // 11 10 01 00

    ASSERT_EQ(f.vic.getAltPalBank(), (uint8_t)0);
    ASSERT_EQ(f.vic.getSprPalBank(), (uint8_t)1);
    ASSERT_EQ(f.vic.getChargenPalBank(), (uint8_t)2);
    ASSERT_EQ(f.vic.getEditPalBank(), (uint8_t)3);
}

// --- System flags ---

TEST_CASE(vic4_vfast_flag) {
    Vic4Fixture f;
    f.unlock();

    // viciv.vhdl reset sets VFAST ($D054.6) and FAST ($D031.6): 40.5 MHz
    ASSERT(f.vic.isVfast());
    ASSERT_EQ(f.vic.cpuSpeedSelect(), 7);
    f.vic.ioWrite(nullptr, 0xD054, 0x00);
    ASSERT(!f.vic.isVfast());
    ASSERT_EQ(f.vic.cpuSpeedSelect(), 6);          // FAST only: 3.5 MHz
    f.vic.ioWrite(nullptr, 0xD054, 0x40);
    ASSERT(f.vic.isVfast());
    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_PALEMU);  // bit 5 is PALEMU, not VFAST
    ASSERT(!f.vic.isVfast());
}

TEST_CASE(vic4_pal_ntsc) {
    Vic4Fixture f;
    f.unlock();

    // Default = PAL (bit 7 clear)
    ASSERT(!f.vic.isPalNtsc());

    // Set NTSC
    f.vic.ioWrite(nullptr, 0xD06F, 0x80);
    ASSERT(f.vic.isPalNtsc());
}

// The raster as a MEGA65 reads it (viciv.vhdl; measured on hardware by cc45
// #955): PAL 0-312, NTSC 6-261 (the counter starts at 7, holds at 262 and is
// read a line behind). xemu has 0-311 and 0-262.
namespace {
int rasterNow(VIC4& v) {
    uint8_t lo = 0, hi = 0;
    v.ioRead(nullptr, 0xD012, &lo);
    v.ioRead(nullptr, 0xD011, &hi);
    return ((hi & 0x80) << 1) | lo;
}
/** The lowest and highest raster read over two frames, a read per cycle. */
std::pair<int, int> rasterRange(VIC4& v, int cyclesPerLine, int lines) {
    int lo = 999, hi = -1;
    for (int c = 0; c < 2 * cyclesPerLine * lines; c++) {
        v.tick(1);
        int r = rasterNow(v);
        lo = std::min(lo, r);
        hi = std::max(hi, r);
    }
    return {lo, hi};
}
} // namespace

TEST_CASE(vic4_raster_frame_pal_ntsc) {
    Vic4Fixture f;
    f.unlock();
    ASSERT(f.vic.isPal());
    ASSERT_EQ(f.vic.linesPerFrame(), 313);
    auto pal = rasterRange(f.vic, 63, 313);
    ASSERT_EQ(pal.first, 0);
    ASSERT_EQ(pal.second, 312);

    f.vic.ioWrite(nullptr, 0xD06F, 0x80);     // NTSC
    ASSERT(!f.vic.isPal());
    ASSERT_EQ(f.vic.linesPerFrame(), 263);
    ASSERT_EQ(f.vic.cyclesPerLine(), 65);
    auto ntsc = rasterRange(f.vic, 65, 263);
    ASSERT_EQ(ntsc.first, 6);
    ASSERT_EQ(ntsc.second, 261);

    f.vic.ioWrite(nullptr, 0xD06F, 0x00);
    ASSERT_EQ(f.vic.linesPerFrame(), 313);
}

// The raster IRQ matches the line as read: PAL line 312 interrupts; in NTSC a
// compare of 0-5 or 262 never matches, and 261 once a frame
TEST_CASE(vic4_raster_irq_follows_the_frame) {
    auto irqsPerTwoFrames = [](bool ntsc, int line) {
        Vic4Fixture f;
        f.unlock();
        if (ntsc) f.vic.ioWrite(nullptr, 0xD06F, 0x80);
        uint8_t d011 = 0;
        f.vic.ioRead(nullptr, 0xD011, &d011);
        f.vic.ioWrite(nullptr, 0xD011, (uint8_t)((d011 & 0x7F) | ((line >> 1) & 0x80)));
        f.vic.ioWrite(nullptr, 0xD012, (uint8_t)line);
        for (int c = 0; c < 10 * f.vic.cyclesPerLine(); c++) f.vic.tick(1);   // off line 0
        f.vic.ioWrite(nullptr, 0xD019, 0xFF);
        int n = 0, cycles = 2 * f.vic.cyclesPerLine() * f.vic.linesPerFrame();
        for (int c = 0; c < cycles; c++) {
            f.vic.tick(1);
            uint8_t irq = 0;
            f.vic.ioRead(nullptr, 0xD019, &irq);
            if (irq & 0x01) { n++; f.vic.ioWrite(nullptr, 0xD019, 0x01); }
        }
        return n;
    };
    ASSERT_EQ(irqsPerTwoFrames(false, 312), 2);
    ASSERT_EQ(irqsPerTwoFrames(false, 0), 2);
    ASSERT_EQ(irqsPerTwoFrames(true, 3), 0);
    ASSERT_EQ(irqsPerTwoFrames(true, 262), 0);
    ASSERT_EQ(irqsPerTwoFrames(true, 261), 2);
    ASSERT_EQ(irqsPerTwoFrames(true, 6), 2);
}

// $D05D bit 6 (raster delay, on at reset): off, the raster reads and matches
// one line on
TEST_CASE(vic4_raster_delay_bit) {
    Vic4Fixture f;
    f.unlock();
    uint8_t v = 0;
    f.vic.ioRead(nullptr, 0xD05D, &v);
    ASSERT_EQ((int)(v & 0x40), 0x40);
    for (int c = 0; c < 63 * 100 + 10; c++) f.vic.tick(1);
    int withDelay = rasterNow(f.vic);
    f.vic.ioWrite(nullptr, 0xD05D, (uint8_t)(v & ~0x40));
    ASSERT_EQ(rasterNow(f.vic), withDelay + 1);
}

// --- 16-colour bitplanes ---

// bitplanes.vhdl: the pixel starts as the border colour; planes 0-7 in turn
// set their bit (the complement when disabled); a 16-colour plane ($D071)
// sets bits (i mod 4)+3..(i mod 4) to its 4-bit pixel unless it is 0.
// bitplane.vhdl's 16-colour stream gives a byte's low nibble, then 0.
namespace {
struct Planes {
    Vic4Fixture f;
    std::vector<uint32_t> buf = std::vector<uint32_t>((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    explicit Planes(uint8_t enable, uint8_t sixteen, uint8_t border) {
        f.unlock();
        f.vic.ioWrite(nullptr, 0xD031, VIC3::D031_BPM);
        f.vic.ioWrite(nullptr, 0xD020, border);
        f.vic.ioWrite(nullptr, 0xD032, enable);
        for (int i = 0; i < 8; ++i) f.vic.ioWrite(nullptr, 0xD033 + i, 0x00);   // scan set 0
        f.vic.ioWrite(nullptr, 0xD03B, 0);
        f.vic.ioWrite(nullptr, 0xD03C, 0);
        f.vic.ioWrite(nullptr, 0xD03D, 0);
        f.vic.ioWrite(nullptr, 0xD071, sixteen);
    }
    /** Plane bp's byte at offset off (odd planes from the second 64 KB). */
    void byte(int bp, uint32_t off, uint8_t v) { f.bus.write8((uint32_t)(bp & 1) << 16 | off, v); }
    void render() { f.vic.renderFrame(buf.data()); }
    uint32_t at(int x, int y = 0) const { return buf[(size_t)(VIC4::V4_DISPLAY_Y + 2 * y) * VIC4::V4_FRAME_W + VIC4::V4_DISPLAY_X + 2 * x]; }
    uint32_t pal(uint8_t c) const { return f.vic.getPaletteRGBA(c, c < 16 ? 3 : f.vic.getChargenPalBank()); }
};
} // namespace

TEST_CASE(vic4_bitplane16_low_nibble_then_border) {
    Planes t(0x80, 0x80, 0x8F);                      // plane 7 only, 16-colour
    t.byte(7, 0, 0xA5);                              // pixels 0-1: nibble 5, then 0
    t.byte(7, 8, 0x0C);                              // pixels 2-3: the next byte, 8 on
    t.render();
    // planes 0-6 disabled: bits 0-6 their complements (0); bit 7 the border's;
    // plane 7's nibble in bits 6-3
    ASSERT_EQ(t.at(0), t.pal(0x80 | (0x05 << 3)));
    ASSERT_EQ(t.at(1), t.pal(0x80));                 // nibble 0: what is under it
    ASSERT_EQ(t.at(2), t.pal(0x80 | (0x0C << 3)));
    ASSERT_EQ(t.at(3), t.pal(0x80));
}

TEST_CASE(vic4_bitplane16_later_planes_win) {
    // Plane 0 16-colour sets bits 3-0, then planes 1-3 (disabled, complement
    // 0) clear bits 1-3 again: only bit 0 is left of its nibble
    Planes t(0x01, 0x01, 0x00);
    t.byte(0, 0, 0x0F);
    t.render();
    ASSERT_EQ(t.at(0), t.pal(0x01));
    // With the complements set, bits 1-3 come from them
    t.f.vic.ioWrite(nullptr, 0xD03B, 0x0E);
    t.byte(0, 0, 0x00);
    t.render();
    ASSERT_EQ(t.at(0), t.pal(0x0E));                 // nibble 0, border 0, complements
}

TEST_CASE(vic4_bitplane_plane2_is_foreground) {
    Planes t(0x04, 0x00, 0x00);                      // plane 2 only
    for (int y = 0; y < 8; ++y) t.byte(2, (uint32_t)y, 0xF0);   // plane 2: pixels 0-3 of the first card
    t.f.vic.ioWrite(nullptr, 0xD015, 0x01);
    t.f.vic.ioWrite(nullptr, 0xD000, 24);
    t.f.vic.ioWrite(nullptr, 0xD001, 50);
    t.f.vic.ioWrite(nullptr, 0xD027, 0x01);
    t.f.vic.ioWrite(nullptr, 0xD01B, 0x01);          // behind the foreground
    t.f.bus.write8(0x07F8, 0x0D);
    for (int i = 0; i < 63; ++i) t.f.bus.write8(0x0340 + i, 0xFF);
    t.render();
    ASSERT_EQ(t.at(0, 3), t.pal(0x04));              // plane 2 set: the bitplane covers the sprite
    ASSERT_EQ(t.at(5, 3), t.pal(0x01));              // plane 2 clear: the sprite shows
}

// ---------------------------------------------------------------------------
// Hot registers (viciv.vhdl viciv_interpret_legacy_mode_registers)
// ---------------------------------------------------------------------------

TEST_CASE(vic4_hotreg_d031_sets_line_step) {
    VIC4 vic;
    vic.setLocked(false);
    vic.ioWrite(nullptr, 0xD058, 0x28);       // stale 40-column line step
    vic.ioWrite(nullptr, 0xD018, 0x24);       // screen $0800, charset $1000
    vic.ioWrite(nullptr, 0xD031, 0x80);       // H640: 80 columns

    ASSERT_EQ((int)vic.getLineStep(), 80);
    ASSERT_EQ(vic.getChrCount(), 80);
    ASSERT_EQ((int)vic.screenBase(), 0x0800);

    vic.ioWrite(nullptr, 0xD031, 0x00);       // back to 40 columns
    ASSERT_EQ((int)vic.getLineStep(), 40);
    ASSERT_EQ((int)vic.screenBase(), 0x0800); // $D018 bits 7-4 = 2 -> 2 * 1KB
}

TEST_CASE(vic4_d018_sets_charptr) {
    VIC4 vic;
    vic.setLocked(false);
    vic.ioWrite(nullptr, 0xD068, 0x55);
    vic.ioWrite(nullptr, 0xD069, 0xD0);
    vic.ioWrite(nullptr, 0xD06A, 0x00);
    vic.ioWrite(nullptr, 0xD018, 0x24);       // CB = 2 -> $1000
    ASSERT_EQ((int)vic.charBitmapBase(), 0x1000);

    vic.ioWrite(nullptr, 0xD06A, 0x02);       // bits 23-16 are not touched by $D018
    vic.ioWrite(nullptr, 0xD018, 0x14);       // CB = 2 again
    ASSERT_EQ((int)vic.charBitmapBase(), 0x021000);
}

TEST_CASE(vic4_hotreg_disabled_defers_until_enabled) {
    VIC4 vic;
    vic.setLocked(false);
    vic.ioWrite(nullptr, 0xD05D, 0x00);       // HOTREG off
    vic.ioWrite(nullptr, 0xD058, 0x28);
    vic.ioWrite(nullptr, 0xD031, 0x80);
    ASSERT_EQ((int)vic.getLineStep(), 0x28);  // not applied yet

    vic.ioWrite(nullptr, 0xD05D, 0x80);       // enabling applies the pending write
    ASSERT_EQ((int)vic.getLineStep(), 80);

    vic.ioWrite(nullptr, 0xD05D, 0x00);
    vic.ioWrite(nullptr, 0xD031, 0x00);
    vic.ioWrite(nullptr, 0xD05D, 0x00);       // writing 0 cancels the pending write
    vic.ioWrite(nullptr, 0xD05D, 0x80);
    ASSERT_EQ((int)vic.getLineStep(), 80);
}

// --- IVideoInspect (#28) ---

TEST_CASE(vic4_inspect_sprites) {
    Vic4Fixture f;
    f.unlock();
    IVideoInspect* insp = &f.vic;
    ASSERT_EQ(insp->paletteSize(), 256);
    // Palette entries come back as 0xAARRGGBB: entry 1 is white
    ASSERT_EQ(insp->paletteColor(1) & 0xFFFFFFu, 0xFFFFFFu);

    // Relocated 8-bit pointers at $0800 (same setup as the render test)
    f.vic.ioWrite(nullptr, 0xD06C, 0x00);
    f.vic.ioWrite(nullptr, 0xD06D, 0x08);
    f.vic.ioWrite(nullptr, 0xD06E, 0x00);
    f.bus.write8(0x0801, 0x0E);
    f.vic.ioWrite(nullptr, 0xD06B, 0x02);   // sprite 1 16-colour
    f.vic.ioWrite(nullptr, 0xD057, 0x02);   // sprite 1 64-wide
    f.vic.ioWrite(nullptr, 0xD055, 0x02);   // sprite 1 extended height
    f.vic.ioWrite(nullptr, 0xD056, 32);
    IVideoInspect::SpriteInfo si;
    ASSERT(insp->spriteInfo(1, si));
    ASSERT_EQ(si.dataAddr, 0x0380u);
    ASSERT(si.sixteenColor);
    ASSERT(si.wide64);
    ASSERT_EQ(si.height, 32);
    ASSERT_EQ(si.paletteBase, 16);

    // The Graphics view picks the matching layout: 16 wide with SPRX64EN,
    // otherwise 6 pixels from 3 bytes per row
    gfx::ViewRequest req;
    req.source = gfx::Source::Sprite;
    req.sprite = 1;
    gfx::View view = gfx::buildView(req, &f.bus, insp);
    ASSERT(view.error.empty());
    ASSERT(view.format == gfx::Format::Sprite16);
    f.vic.ioWrite(nullptr, 0xD057, 0x00);
    view = gfx::buildView(req, &f.bus, insp);
    ASSERT(view.format == gfx::Format::Sprite16Narrow);
    ASSERT_EQ(view.sheet.cellW, 6);
    f.vic.ioWrite(nullptr, 0xD057, 0x02);

    // 16-bit pointers
    f.vic.ioWrite(nullptr, 0xD06E, 0x80);
    f.bus.write8(0x0802, 0x34);
    f.bus.write8(0x0803, 0x12);
    ASSERT(insp->spriteInfo(1, si));
    ASSERT_EQ(si.dataAddr, 0x1234u * 64);

    // Charset pointer is the 24-bit CHARPTR
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x01);
    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_FCLRLO);
    IVideoInspect::CharsetInfo ci;
    ASSERT(insp->charsetInfo(ci));
    ASSERT_EQ(ci.addr, 0x012000u);
    ASSERT(ci.fullColor);
}

// --- Frame pixel format: every personality renders 0xAARRGGBB ---

TEST_CASE(vic4_frame_pixel_format_matches_vic2) {
    // White is the same in any channel order, so use blue and red, which aren't.
    for (uint8_t col : {(uint8_t)6, (uint8_t)2}) {
        // Plain VIC-II
        FlatMemoryBus bus2{"system", 16};
        std::vector<uint8_t> charRom2(4096, 0), colorRam2(1024, 0);
        VIC2 vic2;
        vic2.setDmaBus(&bus2);
        vic2.setCharRom(charRom2.data(), charRom2.size());
        vic2.setColorRam(colorRam2.data());
        vic2.reset();
        vic2.ioWrite(nullptr, 0xD020, col);
        std::vector<uint32_t> b2(VIC2::FRAME_W * VIC2::FRAME_H);
        vic2.renderFrame(b2.data());

        // VIC-IV locked (VIC-II personality) and unlocked (VIC-III/IV rendering)
        Vic4Fixture locked;
        locked.vic.ioWrite(nullptr, 0xD020, col);
        std::vector<uint32_t> bl(VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
        locked.vic.renderFrame(bl.data());

        Vic4Fixture unlocked;
        unlocked.unlock();
        unlocked.vic.ioWrite(nullptr, 0xD054, 0x00);
        unlocked.vic.ioWrite(nullptr, 0xD020, col);
        std::vector<uint32_t> bu(VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
        unlocked.vic.renderFrame(bu.data());

        ASSERT_EQ(bl[0], b2[0]);
        ASSERT_EQ(bu[0], b2[0]);
        // Blue has more blue than red in the 0x00RRGGBB layout (and red the reverse)
        uint32_t r = (b2[0] >> 16) & 0xFF, b = b2[0] & 0xFF;
        ASSERT(col == 6 ? b > r : r > b);
    }
}

// --- Line by line (viciv.vhdl's line buffer) ---

namespace {
// Tick to `cycle` of raster line `line` (the next time it comes round)
void tickTo(VIC4& vic, int line, int cycle) {
    while (vic.rasterLine() != line) vic.tick(1);
    while ((int)vic.rasterCycle() < cycle) vic.tick(1);
}
// Run into the next frame, so the one recorded is whole
void finishFrame(VIC4& vic) {
    while (vic.rasterLine() == 0) vic.tick(1);
    while (vic.rasterLine() != 0) vic.tick(1);
    vic.tick(1);
}
constexpr int ROW_OF = VIC4::FIRST_FRAME_LINE;   // raster line of frame row 0
// The first frame line of raster row y (frame lines are two to a raster line)
uint32_t px(const std::vector<uint32_t>& b, int x, int y) { return b[(size_t)y * 2 * VIC4::V4_FRAME_W + x]; }
} // namespace

// A register written during a raster line shows from the next line: the
// line was already in the line buffer
TEST_CASE(vic4_line_buffer_register_split) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD021, 0x02);
    finishFrame(f.vic);                          // recording from line 0
    tickTo(f.vic, 100, 20);
    f.vic.ioWrite(nullptr, 0xD021, 0x05);
    finishFrame(f.vic);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    f.vic.renderFrame(buf.data());
    const int x = VIC4::V4_DISPLAY_X + 100;
    ASSERT_EQ(px(buf, x, 60), f.vic.getPaletteRGBA(2));
    ASSERT_EQ(px(buf, x, 100 - ROW_OF), f.vic.getPaletteRGBA(2));      // the line written in
    ASSERT_EQ(px(buf, x, 101 - ROW_OF), f.vic.getPaletteRGBA(5));      // the next
    ASSERT_EQ(px(buf, x, 200), f.vic.getPaletteRGBA(5));
}

// The border colour goes out pixel by pixel: a $D020 write mid-line changes
// the right border of that line, not the left
TEST_CASE(vic4_border_changes_mid_line) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD020, 0x01);
    finishFrame(f.vic);
    tickTo(f.vic, 100, 30);                      // the beam in the text area
    f.vic.ioWrite(nullptr, 0xD020, 0x07);
    finishFrame(f.vic);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    f.vic.renderFrame(buf.data());
    const int y = 100 - ROW_OF, right = VIC4::V4_FRAME_W - 1;
    ASSERT_EQ(px(buf, 0, y - 1), f.vic.getPaletteRGBA(1));
    ASSERT_EQ(px(buf, right, y - 1), f.vic.getPaletteRGBA(1));
    ASSERT_EQ(px(buf, 0, y), f.vic.getPaletteRGBA(1));
    ASSERT_EQ(px(buf, right, y), f.vic.getPaletteRGBA(7));
    ASSERT_EQ(px(buf, 0, y + 1), f.vic.getPaletteRGBA(7));
    ASSERT_EQ(px(buf, 0, 0), f.vic.getPaletteRGBA(1));
    ASSERT_EQ(px(buf, 0, VIC2::FRAME_H - 1), f.vic.getPaletteRGBA(7));
    // the text area keeps the background
    f.vic.ioWrite(nullptr, 0xD021, 0x03);   // (drawn from the recorded frame: still the old one)
    f.vic.renderFrame(buf.data());
    ASSERT(px(buf, VIC4::V4_DISPLAY_X + 8, y + 1) != f.vic.getPaletteRGBA(7));
}

// Locked (C64 mode) draws from the line buffer too
TEST_CASE(vic4_line_buffer_locked_split) {
    Vic4Fixture f, ref;
    f.vic.ioWrite(nullptr, 0xD021, 0x02);
    finishFrame(f.vic);
    tickTo(f.vic, 150, 10);
    f.vic.ioWrite(nullptr, 0xD021, 0x05);
    finishFrame(f.vic);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H), before(buf.size()), after(buf.size());
    f.vic.renderFrame(buf.data());
    ref.vic.ioWrite(nullptr, 0xD021, 0x02);
    ref.vic.renderFrame(before.data());
    ref.vic.ioWrite(nullptr, 0xD021, 0x05);
    ref.vic.renderFrame(after.data());
    const int x = VIC4::V4_DISPLAY_X + 40;
    ASSERT_EQ(px(buf, x, 150 - ROW_OF), px(before, x, 150 - ROW_OF));
    ASSERT_EQ(px(buf, x, 151 - ROW_OF), px(after, x, 151 - ROW_OF));
    ASSERT(px(before, x, 150 - ROW_OF) != px(after, x, 150 - ROW_OF));
}

// A frame without changes during it is drawn from the registers as they
// are, so a register poked while the machine stands shows at once
TEST_CASE(vic4_line_buffer_paused_poke_shows) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD021, 0x02);
    finishFrame(f.vic);
    finishFrame(f.vic);
    f.vic.ioWrite(nullptr, 0xD021, 0x09);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(px(buf, VIC4::V4_DISPLAY_X + 100, 60), f.vic.getPaletteRGBA(9));
    ASSERT_EQ(px(buf, VIC4::V4_DISPLAY_X + 100, 200), f.vic.getPaletteRGBA(9));
}

// While frames are being shown, each line is drawn as it starts, from the
// memory then (viciv.vhdl fetches it into the line buffer): screen memory
// written mid-frame shows from the next line
TEST_CASE(vic4_line_buffer_memory_split) {
    Vic4Fixture f, ref;
    for (Vic4Fixture* x : {&f, &ref}) {
        for (int i = 8; i < 16; ++i) x->charRom[i] = 0xFF;      // character 1: solid
        x->vic.ioWrite(nullptr, 0xD018, 0x14);   // CHARPTR resets to $0000 (viciv.vhdl): the KERNAL's $1000
    }
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H), blank(buf.size()), solid(buf.size());
    ref.vic.renderFrame(blank.data());
    for (int i = 0; i < 1000; ++i) ref.bus.write8(0x0400 + i, 1);
    ref.vic.tick(1);
    // (ref: a stopped machine draws memory as it is)
    for (int k = 0; k < 4; ++k) ref.vic.renderFrame(solid.data());

    f.vic.renderFrame(buf.data());                // someone watches: line by line
    finishFrame(f.vic);
    tickTo(f.vic, 120, 20);
    for (int i = 0; i < 1000; ++i) f.bus.write8(0x0400 + i, 1);
    finishFrame(f.vic);
    f.vic.renderFrame(buf.data());
    const int x = VIC4::V4_DISPLAY_X + 10;
    ASSERT(px(blank, x, 110 - ROW_OF) != px(solid, x, 110 - ROW_OF));
    ASSERT_EQ(px(buf, x, 110 - ROW_OF), px(blank, x, 110 - ROW_OF));
    ASSERT_EQ(px(buf, x, 120 - ROW_OF), px(blank, x, 120 - ROW_OF));   // the line written in
    ASSERT_EQ(px(buf, x, 121 - ROW_OF), px(solid, x, 121 - ROW_OF));
    ASSERT_EQ(px(buf, x, 200), px(solid, x, 200));
    // Stopped: after a few calls with no new frame, memory as it is
    for (int k = 0; k < 4; ++k) f.vic.renderFrame(buf.data());
    ASSERT_EQ(px(buf, x, 110 - ROW_OF), px(solid, x, 110 - ROW_OF));
}

// viciv_interpret_legacy_mode_registers: the hot registers set the text's
// rows, its first line and the top and bottom border (physical lines; PAL's
// 25 rows start at 104)
TEST_CASE(vic4_legacy_vertical_geometry) {
    Vic4Fixture f;
    f.unlock();
    ASSERT_EQ(f.vic.getTopBorder(), (uint16_t)104);
    ASSERT_EQ(f.vic.getBottomBorder(), (uint16_t)504);
    ASSERT_EQ(f.vic.getTextYPos(), (uint16_t)104);
    ASSERT_EQ(f.vic.getTextXPos(), (uint16_t)80);
    ASSERT_EQ(f.vic.getDispRows(), 25);
    f.vic.ioWrite(nullptr, 0xD011, 0x10);            // 24 rows, Y scroll 0
    ASSERT_EQ(f.vic.getTopBorder(), (uint16_t)112);
    ASSERT_EQ(f.vic.getBottomBorder(), (uint16_t)496);
    ASSERT_EQ(f.vic.getTextYPos(), (uint16_t)98);
    f.vic.ioWrite(nullptr, 0xD031, 0x08);            // V400: 50 rows
    ASSERT_EQ(f.vic.getDispRows(), 50);
}

// The text is drawn at TEXTXPOS/TEXTYPOS, inside the border that $D05C and
// TBDRPOS/BBDRPOS leave
TEST_CASE(vic4_render_text_position_and_borders) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD020, 0x02);
    f.vic.ioWrite(nullptr, 0xD021, 0x06);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);            // CHARPTR $2000
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);
    for (int i = 8; i < 16; ++i) f.bus.write8(0x2000 + i, 0xFF);   // character 1: solid
    f.bus.write8(0x0400, 1);
    f.colorRam[0] = 1;
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    const int X0 = VIC4::V4_DISPLAY_X, Y0 = VIC2::DISPLAY_Y;
    f.vic.renderFrame(buf.data());
    const uint32_t border = px(buf, 0, 0), fg = px(buf, X0, Y0), bg = px(buf, X0 + 16, Y0);
    ASSERT(border != fg && fg != bg && bg != border);
    ASSERT_EQ(px(buf, X0 - 1, Y0), border);
    ASSERT_EQ(px(buf, X0, Y0 - 1), border);

    f.vic.ioWrite(nullptr, 0xD04C, 80 + 16);         // 16 physical pixels right
    f.vic.ioWrite(nullptr, 0xD04E, 104 + 16);        // 16 physical lines (8 frame rows) down
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(px(buf, X0, Y0), bg);
    ASSERT_EQ(px(buf, X0 + 15, Y0 + 8), bg);
    ASSERT_EQ(px(buf, X0 + 16, Y0 + 7), bg);
    ASSERT_EQ(px(buf, X0 + 16, Y0 + 8), fg);
    ASSERT_EQ(px(buf, X0 + 31, Y0 + 15), fg);

    f.vic.ioWrite(nullptr, 0xD05C, 100);             // side border 20 physical pixels wider
    f.vic.ioWrite(nullptr, 0xD048, 120);             // top border 8 frame rows lower
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(px(buf, X0 + 19, Y0 + 50), border);
    ASSERT_EQ(px(buf, X0 + 20, Y0 + 50), bg);
    ASSERT_EQ(px(buf, X0 + VIC4::V4_DISPLAY_W - 21, Y0 + 50), bg);
    ASSERT_EQ(px(buf, X0 + VIC4::V4_DISPLAY_W - 20, Y0 + 50), border);
    ASSERT_EQ(px(buf, X0 + 100, Y0 + 7), border);
    ASSERT_EQ(px(buf, X0 + 100, Y0 + 8), bg);
    ASSERT_EQ(px(buf, X0 + 20, Y0 + 8), fg);
}

// bitplanes.vhdl: bitplanes (without 16-colour pairs too) start at the
// display's top-left, moved by $D03C/$D03D, are clipped by the border, and
// are in 8x8 cards; H640 shows all 640 pixels
TEST_CASE(vic4_bitplanes_position_and_cards) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD020, 0x02);
    f.vic.ioWrite(nullptr, 0xD031, VIC3::D031_BPM);
    f.vic.ioWrite(nullptr, 0xD032, 0x01);            // plane 0 at $0000
    f.vic.ioWrite(nullptr, 0xD033, 0x00);
    f.vic.ioWrite(nullptr, 0xD03B, 0);
    f.bus.write8(0x0000, 0x80);                      // line 0, the first pixel
    f.bus.write8(0x0001, 0x40);                      // line 1 (same card), the second
    f.bus.write8(0x0008, 0x80);                      // line 0, the next card: pixel 8
    f.bus.write8(320, 0x80);                         // line 8: the next card row
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    const int X0 = VIC4::V4_DISPLAY_X, Y0 = VIC2::DISPLAY_Y;
    const uint32_t one = f.vic.getPaletteRGBA(1), zero = f.vic.getPaletteRGBA(0);
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(px(buf, X0, Y0), one);
    ASSERT_EQ(px(buf, X0 + 1, Y0), one);
    ASSERT_EQ(px(buf, X0 + 2, Y0), zero);
    ASSERT_EQ(px(buf, X0 + 2, Y0 + 1), one);
    ASSERT_EQ(px(buf, X0 + 16, Y0), one);
    ASSERT_EQ(px(buf, X0, Y0 + 8), one);
    ASSERT_EQ(px(buf, X0 - 1, Y0), px(buf, 0, 0));   // border

    f.vic.ioWrite(nullptr, 0xD03C, 4);               // 4 VIC-II pixels right
    f.vic.ioWrite(nullptr, 0xD03D, 2);               // 2 lines down
    f.vic.renderFrame(buf.data());
    ASSERT(px(buf, X0, Y0) != one);
    ASSERT_EQ(px(buf, X0 + 8, Y0 + 2), one);
    f.vic.ioWrite(nullptr, 0xD03C, 0);
    f.vic.ioWrite(nullptr, 0xD03D, 0);

    f.vic.ioWrite(nullptr, 0xD031, VIC3::D031_BPM | VIC3::D031_H640);
    f.bus.write8(79 * 8, 0x01);                      // the last card of line 0: pixel 639
    f.vic.ioWrite(nullptr, 0xD05C, 80);              // (the side border as it was)
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(px(buf, X0 + 639, Y0), one);
    ASSERT_EQ(px(buf, X0 + 638, Y0), zero);
}

// V400 bitplanes: the frame's two lines of a raster line come from the odd
// ($D033 bits 7-5) and even (bits 3-1) address sets; without V400 both from
// the even set
TEST_CASE(vic4_bitplanes_v400_interlace) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD031, VIC3::D031_BPM);
    f.vic.ioWrite(nullptr, 0xD032, 0x01);
    f.vic.ioWrite(nullptr, 0xD033, 0x20);            // even set $0000, odd set $2000
    f.vic.ioWrite(nullptr, 0xD03B, 0);
    f.bus.write8(0x0000, 0x80);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    const int X0 = VIC4::V4_DISPLAY_X, L0 = VIC4::V4_DISPLAY_Y;
    auto at = [&](int x, int y) { return buf[(size_t)y * VIC4::V4_FRAME_W + x]; };
    const uint32_t one = f.vic.getPaletteRGBA(1), zero = f.vic.getPaletteRGBA(0);
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(at(X0, L0), one);
    ASSERT_EQ(at(X0, L0 + 1), one);
    f.vic.ioWrite(nullptr, 0xD031, VIC3::D031_BPM | VIC3::D031_V400);
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(at(X0, L0), zero);                     // the odd set: nothing there
    ASSERT_EQ(at(X0, L0 + 1), one);
}

// V400 text: 50 rows, each character line one frame line
TEST_CASE(vic4_v400_text_rows) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD068, 0x00);            // CHARPTR $2000
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);
    f.bus.write8(0x2008, 0xFF);                      // character 1: its first line only
    f.bus.write8(0x0400, 1);
    f.bus.write8(0x0400 + 40 * 49, 1);               // row 49
    f.colorRam[0] = 1;
    f.colorRam[40 * 49] = 1;
    f.vic.ioWrite(nullptr, 0xD031, VIC3::D031_V400);
    ASSERT_EQ(f.vic.getDispRows(), 50);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    const int X0 = VIC4::V4_DISPLAY_X, L0 = VIC4::V4_DISPLAY_Y;
    auto at = [&](int x, int y) { return buf[(size_t)y * VIC4::V4_FRAME_W + x]; };
    f.vic.renderFrame(buf.data());
    const uint32_t fg = at(X0, L0), bg = at(X0, L0 + 1);
    ASSERT(fg != bg);
    ASSERT_EQ(at(X0, L0 + 8 * 49), fg);              // row 49 starts 392 lines down
    ASSERT_EQ(at(X0, L0 + 8 * 49 + 1), bg);
    ASSERT_EQ(at(X0, L0 + VIC4::V4_DISPLAY_H), at(0, 0));   // then the border
}

// border_x_left/right change only when the VHDL recomputes them: a $D05C
// write, or a legacy register with the hot registers on
TEST_CASE(vic4_side_borders_recomputed_when_written) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD020, 0x02);
    f.vic.ioWrite(nullptr, 0xD021, 0x06);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    const int X0 = VIC4::V4_DISPLAY_X, Y0 = VIC2::DISPLAY_Y;
    f.vic.renderFrame(buf.data());
    const uint32_t border = px(buf, 0, 0), bg = px(buf, X0 + 100, Y0 + 100);
    ASSERT_EQ(px(buf, X0, Y0 + 50), bg);

    f.vic.ioWrite(nullptr, 0xD05D, 0x40);            // hot registers off
    f.vic.ioWrite(nullptr, 0xD016, 0xC0);            // 38 columns: not yet
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(px(buf, X0, Y0 + 50), bg);
    f.vic.ioWrite(nullptr, 0xD05C, 80);              // the side border written: now
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(px(buf, X0 + 13, Y0 + 50), border);
    ASSERT_EQ(px(buf, X0 + 14, Y0 + 50), bg);
    ASSERT_EQ(px(buf, X0 + VIC4::V4_DISPLAY_W - 19, Y0 + 50), bg);
    ASSERT_EQ(px(buf, X0 + VIC4::V4_DISPLAY_W - 18, Y0 + 50), border);

    f.vic.ioWrite(nullptr, 0xD05D, 0xC0);            // hot registers on
    f.vic.ioWrite(nullptr, 0xD016, 0xC8);            // 40 columns at once
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(px(buf, X0, Y0 + 50), bg);
}

// A $D06F write recomputes the side borders, but not in the hypervisor
// (viciv.vhdl: "only if not in hypervisor mode, so that we don't mess up
// freezing")
TEST_CASE(vic4_d06f_side_borders_not_in_hypervisor) {
    Vic4Fixture f;
    f.unlock();
    bool hyper = true;
    f.vic.setHypervisorQuery([&]() { return hyper; });
    f.vic.ioWrite(nullptr, 0xD020, 0x02);
    f.vic.ioWrite(nullptr, 0xD021, 0x06);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    const int X0 = VIC4::V4_DISPLAY_X, Y0 = VIC2::DISPLAY_Y;
    f.vic.ioWrite(nullptr, 0xD05D, 0x40);            // hot registers off
    f.vic.ioWrite(nullptr, 0xD016, 0xC0);            // 38 columns, pending
    f.vic.ioWrite(nullptr, 0xD06F, 0x00);            // in the hypervisor: no recompute
    f.vic.renderFrame(buf.data());
    const uint32_t border = px(buf, 0, 0);
    ASSERT(px(buf, X0, Y0 + 50) != border);
    hyper = false;
    f.vic.ioWrite(nullptr, 0xD06F, 0x00);            // outside it: recomputed
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(px(buf, X0, Y0 + 50), border);
    ASSERT(px(buf, X0 + 14, Y0 + 50) != border);
}

// CHRYSCL ($D05B): physical lines per character line - 1, set by the hot
// registers to 1 (200 lines) or 0 (V400); written, it stretches the text
TEST_CASE(vic4_chryscl_text_height) {
    Vic4Fixture f;
    f.unlock();
    uint8_t v = 0xFF;
    f.vic.ioRead(nullptr, 0xD05B, &v);
    ASSERT_EQ(v, 1);
    f.vic.ioWrite(nullptr, 0xD031, VIC3::D031_V400);
    f.vic.ioRead(nullptr, 0xD05B, &v);
    ASSERT_EQ(v, 0);
    f.vic.ioWrite(nullptr, 0xD031, 0x00);

    f.vic.ioWrite(nullptr, 0xD068, 0x00);            // CHARPTR $2000
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);
    f.bus.write8(0x2008, 0xFF);                      // character 1: its first line only
    f.bus.write8(0x0400, 1);
    f.bus.write8(0x0400 + 40, 1);                    // row 1 too
    f.colorRam[0] = 1;
    f.colorRam[40] = 1;
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    const int X0 = VIC4::V4_DISPLAY_X, L0 = VIC4::V4_DISPLAY_Y;
    auto at = [&](int y) { return buf[(size_t)y * VIC4::V4_FRAME_W + X0]; };
    f.vic.renderFrame(buf.data());
    const uint32_t fg = at(L0), bg = at(L0 + 2);
    ASSERT(fg != bg);
    ASSERT_EQ(at(L0 + 1), fg);
    ASSERT_EQ(at(L0 + 16), fg);                      // row 1: 16 lines on

    f.vic.ioWrite(nullptr, 0xD05B, 3);               // 4 lines a character line
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(at(L0 + 3), fg);
    ASSERT_EQ(at(L0 + 4), bg);
    ASSERT_EQ(at(L0 + 31), bg);
    ASSERT_EQ(at(L0 + 32), fg);                      // row 1: 32 lines on

    f.vic.ioWrite(nullptr, 0xD05B, 2);               // the VHDL's 3, 3, 2, 3, 2, 3, 2, 3
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(at(L0 + 2), fg);
    ASSERT_EQ(at(L0 + 3), bg);
    ASSERT_EQ(at(L0 + 20), bg);
    ASSERT_EQ(at(L0 + 21), fg);                      // row 1: 21 lines on
}

// ---------------------------------------------------------------------------
// Pixel sources (#467): what drew each pixel of the last frame
// ---------------------------------------------------------------------------

namespace {
using PS = IVideoInspect::PixelSource;

void fcmScreen(Vic4Fixture& f) {
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_FCLRLO);
    f.vic.ioWrite(nullptr, 0xD020, 0x02);
    f.vic.ioWrite(nullptr, 0xD021, 0x00);
    f.vic.ioWrite(nullptr, 0xD060, 0x00);
    f.vic.ioWrite(nullptr, 0xD061, 0x04);
    f.vic.ioWrite(nullptr, 0xD062, 0x00);
    f.vic.ioWrite(nullptr, 0xD063, 0x00);
    f.vic.ioWrite(nullptr, 0xD068, 0x00);
    f.vic.ioWrite(nullptr, 0xD069, 0x20);
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);
    f.bus.write8(0x0400, 1);
    f.bus.write8(0x0040, 5);                          // glyph * 64
    f.bus.write8(0x0041, 0);
    f.colorRam[0] = 0x01;
}
} // namespace

TEST_CASE(vic4_pixel_source_off_by_default) {
    Vic4Fixture f;
    fcmScreen(f);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    f.vic.renderFrame(buf.data());
    PS s;
    ASSERT(!f.vic.pixelSource(VIC4::V4_DISPLAY_X, VIC4::V4_DISPLAY_Y, s));
}

TEST_CASE(vic4_pixel_source_fcm_text) {
    Vic4Fixture f;
    fcmScreen(f);
    f.vic.setPixelSourceTracking(true);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    f.vic.renderFrame(buf.data());

    PS s;
    ASSERT(f.vic.pixelSource(0, 0, s));
    ASSERT_EQ(s.kind, PS::BORDER);
    ASSERT_EQ(s.color, 2);

    const int px = VIC4::V4_DISPLAY_X, py = VIC4::V4_DISPLAY_Y;
    ASSERT(f.vic.pixelSource(px + 1, py, s));
    ASSERT_EQ(s.kind, PS::TEXT);
    ASSERT_EQ(s.mode, PS::FCM);
    ASSERT_EQ(s.screenAddr, 0x0400u);
    ASSERT_EQ(s.colorAddr, 0u);
    ASSERT_EQ(s.dataAddr, 0x0040u);   // glyph * 64
    ASSERT_EQ(s.charNum, 1);
    ASSERT_EQ(s.color, 5);
    ASSERT_EQ(s.bits, 8);
    ASSERT(f.vic.pixelSource(px + 2, py + 2, s));     // row 1, pixel 1
    ASSERT_EQ(s.dataAddr, 0x0049u);
    ASSERT_EQ(s.charRow, 1);
    ASSERT(f.vic.pixelSource(px + 16, py, s));        // the next cell
    ASSERT_EQ(s.column, 1);
    ASSERT_EQ(s.screenAddr, 0x0401u);
    ASSERT_EQ(s.colorAddr, 1u);

    f.vic.setPixelSourceTracking(false);
    ASSERT(!f.vic.pixelSource(px, py, s));
}

TEST_CASE(vic4_pixel_source_sprite_over_text) {
    Vic4Fixture f;
    fcmScreen(f);
    f.vic.ioWrite(nullptr, 0xD016, 0xC8);
    f.vic.ioWrite(nullptr, 0xD015, 0x01);
    f.vic.ioWrite(nullptr, 0xD000, 50);
    f.vic.ioWrite(nullptr, 0xD001, 60);
    f.bus.write8(0x07F8, 0x0D);                       // data at $0340
    f.vic.ioWrite(nullptr, 0xD06B, 0x01);             // 16 colours
    f.bus.write8(0x0340, 0x53);
    f.bus.write8(0x0341, 0x00);
    f.vic.setPixelSourceTracking(true);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    f.vic.renderFrame(buf.data());

    const int fx = sprFx(50), fy = sprFy(60);
    PS s;
    ASSERT(f.vic.pixelSource(fx, fy, s));
    ASSERT_EQ(s.kind, PS::SPRITE);
    ASSERT_EQ(s.sprite, 0);
    ASSERT_EQ(s.mode, PS::SIXTEEN);
    ASSERT_EQ(s.dataAddr, 0x0340u);
    ASSERT_EQ(s.bit, 4);
    ASSERT_EQ(s.color, 5);
    ASSERT(f.vic.pixelSource(fx + 2, fy + 1, s));
    ASSERT_EQ(s.bit, 0);
    ASSERT_EQ(s.color, 3);
    ASSERT_EQ(s.column, 1);
    ASSERT(f.vic.pixelSource(fx + 4, fy, s));         // transparent: what is under it
    ASSERT(s.kind != PS::SPRITE);
}

TEST_CASE(vic4_pixel_source_bitplanes) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD031, VIC3::D031_BPM);
    f.vic.ioWrite(nullptr, 0xD032, 0x03);
    f.vic.ioWrite(nullptr, 0xD033, 0x00);
    f.vic.ioWrite(nullptr, 0xD034, 0x02);             // plane 1's even scan set 1: $12000
    f.vic.ioWrite(nullptr, 0xD03B, 0);
    f.vic.ioWrite(nullptr, 0xD03C, 0);
    f.vic.ioWrite(nullptr, 0xD03D, 0);
    f.vic.ioWrite(nullptr, 0xD071, 0x00);
    f.bus.write8(0x0008, 0x80);                       // the second card's first pixel
    f.bus.write8(0x12008, 0x80);
    f.vic.setPixelSourceTracking(true);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    f.vic.renderFrame(buf.data());

    PS s;
    ASSERT(f.vic.pixelSource(VIC4::V4_DISPLAY_X + 16, VIC4::V4_DISPLAY_Y, s));
    ASSERT_EQ(s.kind, PS::BITPLANE);
    ASSERT_EQ(s.color, 3);
    ASSERT_EQ(s.planeAddr[0], 0x0008u);
    ASSERT_EQ(s.planeAddr[1], 0x12008u);
    ASSERT_EQ(s.planeAddr[2], PS::NO_ADDR);
    ASSERT_EQ(s.dataAddr, 0x0008u);
    ASSERT_EQ(s.bit, 7);
    ASSERT_EQ(s.column, 8);
}

TEST_CASE(vic4_pixel_source_locked_text) {
    Vic4Fixture f;                                    // locked: the VIC-II personality
    f.vic.ioWrite(nullptr, 0xD011, 0x1B);
    f.vic.ioWrite(nullptr, 0xD016, 0x08);
    f.vic.ioWrite(nullptr, 0xD018, 0x14);             // screen $0400, characters $1000 (ROM)
    f.bus.write8(0x0400, 1);
    f.charRom[8] = 0x80;
    f.colorRam[0] = 7;
    f.vic.setPixelSourceTracking(true);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    f.vic.renderFrame(buf.data());

    PS s;
    const int x = 2 * VIC2::DISPLAY_X + 1, y = 2 * VIC2::DISPLAY_Y + 1;
    ASSERT(f.vic.pixelSource(x, y, s));
    ASSERT_EQ(s.kind, PS::TEXT);
    ASSERT_EQ(s.mode, PS::HIRES);
    ASSERT_EQ(s.screenAddr, 0x0400u);
    ASSERT_EQ(s.dataAddr, 0x1008u);
    ASSERT_EQ(s.bit, 7);
    ASSERT_EQ(s.color, 7);
    ASSERT(f.vic.pixelSource(x + 2, y, s));
    ASSERT_EQ(s.bit, 6);
    ASSERT_EQ(s.color, 6);                            // the background, $D021's reset blue
}

TEST_CASE(vic4_pixel_source_follows_the_frame_drawn_line_by_line) {
    Vic4Fixture f;
    fcmScreen(f);
    f.vic.setPixelSourceTracking(true);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    f.vic.renderFrame(buf.data());                    // a viewer: frames are drawn line by line
    f.bus.write8(0x0400, 2);                          // the cell now shows character 2
    for (int i = 0; i < 3 * 313 * 63; ++i) f.vic.tick(1);
    f.vic.renderFrame(buf.data());
    PS s;
    ASSERT(f.vic.pixelSource(VIC4::V4_DISPLAY_X, VIC4::V4_DISPLAY_Y, s));
    ASSERT_EQ(s.charNum, 2);
    ASSERT_EQ(s.dataAddr, 0x0080u);
}

// ---------------------------------------------------------------------------
// Text modes through the raster buffer (#467): viciv.vhdl's CHR16 fields,
// GOTOX / RRB, attributes, unlocked VIC-II modes
// ---------------------------------------------------------------------------

namespace {
// 40 columns, screen $0400, character set $2000, CHR16 (two bytes a cell)
struct Chr16 {
    Vic4Fixture f;
    std::vector<uint32_t> buf = std::vector<uint32_t>((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    explicit Chr16(uint8_t d054 = VIC4::D054_CHR16) {
        f.unlock();
        f.vic.ioWrite(nullptr, 0xD054, d054);
        f.vic.ioWrite(nullptr, 0xD020, 0x00);
        f.vic.ioWrite(nullptr, 0xD021, 0x06);
        f.vic.ioWrite(nullptr, 0xD058, 80);              // LINESTEP: 40 cells of 2 bytes
        f.vic.ioWrite(nullptr, 0xD059, 0);
        f.vic.ioWrite(nullptr, 0xD060, 0x00);
        f.vic.ioWrite(nullptr, 0xD061, 0x04);
        f.vic.ioWrite(nullptr, 0xD068, 0x00);
        f.vic.ioWrite(nullptr, 0xD069, 0x20);
        f.vic.ioWrite(nullptr, 0xD06A, 0x00);
        for (int i = 0; i < 40; ++i) cell(i, 0x20, 0, 0, 0);   // blank glyph $20
    }
    /** Cell n of row 0: screen bytes and colour bytes. */
    void cell(int n, uint8_t lo, uint8_t hi, uint8_t c0, uint8_t c1, int row = 0) {
        f.bus.write8(0x0400 + row * 80 + n * 2, lo);
        f.bus.write8(0x0401 + row * 80 + n * 2, hi);
        f.colorRam[row * 80 + n * 2] = c0;
        f.colorRam[row * 80 + n * 2 + 1] = c1;
    }
    void glyph(uint32_t num, int row, uint8_t bits) { f.bus.write8(0x2000 + num * 8 + row, bits); }
    void render() { f.vic.renderFrame(buf.data()); }
    /** Buffer pixel x (two physical pixels in 40 columns), character line y of row 0. */
    uint32_t at(int x, int y = 0) const { return buf[(size_t)(VIC4::V4_DISPLAY_Y + 2 * y) * VIC4::V4_FRAME_W + VIC4::V4_DISPLAY_X + 2 * x]; }
    uint32_t pal(uint8_t c, uint8_t bank = 0) const { return f.vic.getPaletteRGBA(c, c < 16 ? 3 : bank); }
};
} // namespace

TEST_CASE(vic4_chr16_13bit_glyph_and_trim) {
    Chr16 t;
    t.cell(0, 0x34, 0x12, 0, 5);                     // glyph $1234 (screen 1 bits 4-0)
    t.glyph(0x1234, 0, 0xFF);
    t.cell(1, 0x01, 0x60, 0, 7);                     // glyph 1, trimmed by 3 (bits 7-5): 5 wide
    t.glyph(1, 0, 0xFF);
    t.cell(2, 0x02, 0, 0, 2);
    t.glyph(2, 0, 0xFF);
    t.render();
    ASSERT_EQ(t.at(0), t.pal(5));
    ASSERT_EQ(t.at(7), t.pal(5));
    ASSERT_EQ(t.at(8), t.pal(7));
    ASSERT_EQ(t.at(12), t.pal(7));
    ASSERT_EQ(t.at(13), t.pal(2));                   // the next cell follows the trimmed one
}

TEST_CASE(vic4_chr16_reverse_is_a_colour_attribute) {
    Chr16 t;
    t.f.vic.ioWrite(nullptr, 0xD031, VIC3::D031_ATTR);
    t.cell(0, 0x01, 0x20, 0, 0x25);                  // screen 1 bits 7-5 trim (1), not reverse; colour 1 bit 5 = reverse
    t.glyph(1, 0, 0xF0);
    t.cell(1, 0x02, 0, 0, 2);
    t.glyph(2, 0, 0xFF);
    t.render();
    ASSERT_EQ(t.at(0), t.pal(6));                    // reversed: the set bits show the background
    ASSERT_EQ(t.at(4), t.pal(5));
    ASSERT_EQ(t.at(6), t.pal(5));
    ASSERT_EQ(t.at(7), t.pal(2));                    // 7 pixels wide: the next cell starts
}

TEST_CASE(vic4_gotox_overdraws_and_transparency) {
    Chr16 t;
    t.glyph(1, 0, 0xFF);
    t.glyph(2, 0, 0x0F);                             // left half clear
    t.cell(0, 0x01, 0, 0, 5);                        // pixels 0-7 colour 5
    t.cell(1, 0x01, 0, 0, 5);                        // 8-15
    t.cell(2, 0x04, 0, 0x10, 0);                     // GOTOX 4
    t.cell(3, 0x02, 0, 0, 7);                        // 4-11: clear left half painted with the background
    t.cell(4, 0x0C, 0, 0x90, 0);                     // GOTOX 12, background pixels not painted
    t.cell(5, 0x02, 0, 0, 2);                        // 12-19: left half transparent
    t.cell(6, 0x40, 0x01, 0x10, 0);                  // GOTOX 320: the line runs to the edge
    t.render();
    ASSERT_EQ(t.at(3), t.pal(5));
    ASSERT_EQ(t.at(4), t.pal(6));                    // char 2's 0 pixel, background painted
    ASSERT_EQ(t.at(8), t.pal(7));
    ASSERT_EQ(t.at(12), t.pal(5));                   // transparent: cell 1 shows through
    ASSERT_EQ(t.at(15), t.pal(5));
    ASSERT_EQ(t.at(16), t.pal(2));
    ASSERT_EQ(t.at(19), t.pal(2));

    // Without the last GOTOX the line ends where painting did
    t.cell(6, 0x20, 0, 0, 0);
    t.render();
    ASSERT_EQ(t.at(16), t.pal(2));
}

TEST_CASE(vic4_gotox_line_ends_at_the_last_pixel_painted) {
    Chr16 t;
    t.f.vic.ioWrite(nullptr, 0xD05E, 7);             // CHRCOUNT: cells 0-6
    t.glyph(1, 0, 0xFF);
    for (int i = 0; i < 4; ++i) t.cell(i, 0x01, 0, 0, 5);   // 0-31
    t.cell(4, 0x00, 0, 0x10, 0);                     // GOTOX 0
    t.cell(5, 0x01, 0, 0, 7);                        // 0-7 again
    t.cell(6, 0x40, 0x01, 0x10, 0);                  // GOTOX 320, the last cell: paints nothing
    t.render();
    ASSERT_EQ(t.at(0), t.pal(7));
    ASSERT_EQ(t.at(7), t.pal(7));
    ASSERT_EQ(t.at(8), t.pal(6));                    // beyond the last write: the screen colour
    ASSERT_EQ(t.at(20), t.pal(6));
}

// $FFFF ends a 16-bit text row (viciv.vhdl FetchTextCell short_line, then
// PaintMemWait3): the cell isn't painted, the line ends at the last pixel
// painted, and the next row starts after the $FFFF (#467)
TEST_CASE(vic4_ffff_ends_a_chr16_text_row) {
    Chr16 t;
    t.glyph(1, 0, 0xFF);
    t.glyph(0x1FFF, 0, 0xFF);
    for (int i = 0; i < 4; ++i) t.cell(i, 0x01, 0, 0, 5);   // 0-31
    t.cell(4, 0x00, 0, 0x90, 0);                     // GOTOX 0, transparent
    t.cell(5, 0x01, 0, 0, 7);                        // 0-7 again
    t.cell(6, 0x40, 0x01, 0x10, 0);                  // GOTOX 320
    t.cell(7, 0xFF, 0xFF, 0, 2);                     // $FFFF
    t.cell(8, 0x01, 0, 0, 3);                        // after the end: not painted
    t.render();
    ASSERT_EQ(t.at(7), t.pal(7));
    ASSERT_EQ(t.at(8), t.pal(6));                    // past the last pixel painted
    ASSERT_EQ(t.at(31), t.pal(6));

    // A cell after the closing GOTOX paints off the edge, so the line runs on
    t.cell(7, 0x01, 0, 0, 3);
    t.cell(8, 0xFF, 0xFF, 0, 0);
    t.render();
    ASSERT_EQ(t.at(8), t.pal(5));
    ASSERT_EQ(t.at(31), t.pal(5));
}

TEST_CASE(vic4_ffff_short_row_moves_the_next_row) {
    Chr16 t;
    t.glyph(1, 0, 0xFF);
    t.cell(0, 0x01, 0, 0, 5);
    t.cell(1, 0xFF, 0xFF, 0, 0);                     // row 0 ends: 4 bytes
    t.cell(2, 0x01, 0, 0, 7);                        // row 1 starts here
    t.cell(0, 0x01, 0, 0, 2, 1);                     // where LINESTEP would start it
    t.render();
    ASSERT_EQ(t.at(0), t.pal(5));
    ASSERT_EQ(t.at(8), t.pal(6));
    ASSERT_EQ(t.at(0, 8), t.pal(7));                 // row 1, from screen and colour byte 4
    t.cell(1, 0x20, 0, 0, 0);
    t.render();
    ASSERT_EQ(t.at(0, 8), t.pal(2));
}

// The raster buffer has two halves, one painted while the other is shown: a
// pixel no cell paints shows what the half held two lines before (#467)
TEST_CASE(vic4_unpainted_pixels_keep_an_earlier_line) {
    Chr16 t;
    t.glyph(1, 0, 0xFF);                             // character line 0 set, line 1 clear
    t.cell(0, 0x00, 0, 0x90, 0);                     // GOTOX 0: background pixels not painted
    t.cell(1, 0x01, 0, 0, 5);
    t.cell(2, 0x02, 0, 0, 7);
    t.glyph(2, 0, 0xFF);
    t.glyph(2, 1, 0xFF);
    t.render();
    ASSERT_EQ(t.at(0, 0), t.pal(5));
    ASSERT_EQ(t.at(0, 1), t.pal(5));                 // line 1 painted nothing there
    ASSERT_EQ(t.at(8, 1), t.pal(7));
    t.render();                                      // the same again
    ASSERT_EQ(t.at(0, 1), t.pal(5));
}

// A line has the time from its fetch start to the next line's (2592 clocks
// of 81 MHz in PAL) to paint in; a badline's screen row fetch takes its
// share. Pairs of GOTOX 0 and a character take 20 clocks (#467).
TEST_CASE(vic4_line_runs_out_of_raster_time) {
    Chr16 t;
    t.glyph(1, 0, 0xFF);
    t.glyph(1, 1, 0xFF);
    t.f.vic.ioWrite(nullptr, 0xD05E, 0x90);          // CHRCOUNT 400
    t.f.vic.ioWrite(nullptr, 0xD063, 0x10);
    auto pairs = [&](int from) {
        for (int k = 0; k < 200; ++k) {
            t.cell(2 * k, 0x00, 0, 0x10, 0);
            t.cell(2 * k + 1, 0x01, 0, 0, k >= from ? 7 : 5);
        }
    };
    pairs(110);
    t.render();
    ASSERT_EQ(t.at(0, 1), t.pal(7));                 // pair 110 paints in time
    ASSERT_EQ(t.at(0, 0), t.pal(5));                 // not after the badline's 800-byte fetch
    pairs(130);
    t.render();
    ASSERT_EQ(t.at(0, 1), t.pal(5));                 // pair 130 is too late
}

TEST_CASE(vic4_gotox_rowmask) {
    Chr16 t;
    t.glyph(1, 0, 0xFF);
    t.glyph(1, 1, 0xFF);
    t.cell(0, 0x00, 0, 0x18, 0x01);                  // GOTOX 0, row mask: only character line 0
    t.cell(1, 0x01, 0, 0, 5);
    t.render();
    ASSERT_EQ(t.at(0, 0), t.pal(5));
    ASSERT_EQ(t.at(0, 1), t.pal(6));
}

TEST_CASE(vic4_chr16_flips) {
    Chr16 t;
    t.glyph(1, 0, 0x80);
    t.glyph(1, 7, 0x01);
    t.cell(0, 0x01, 0, 0x40, 5);                     // horizontal flip
    t.cell(1, 0x01, 0, 0x80, 5);                     // vertical flip: line 0 shows glyph line 7
    t.render();
    ASSERT_EQ(t.at(0), t.pal(6));
    ASSERT_EQ(t.at(7), t.pal(5));
    ASSERT_EQ(t.at(15), t.pal(5));
    ASSERT_EQ(t.at(8), t.pal(6));
}

TEST_CASE(vic4_fcm_y_offset_from_gotox) {
    Chr16 t(VIC4::D054_CHR16 | VIC4::D054_FCLRLO);
    // glyph $80 at $2000; line 2 of it at $2010
    t.f.bus.write8(0x2010, 0x09);
    t.f.bus.write8(0x2000, 0x03);
    t.cell(0, 0x00, 0x40, 0x10, 0);                  // GOTOX 0, Y offset 2 (screen 1 bits 7-5)
    t.cell(1, 0x80, 0, 0, 1);
    t.render();
    ASSERT_EQ(t.at(0, 0), t.pal(9));                 // line 0 shows glyph line 2
    t.cell(0, 0x00, 0x50, 0x10, 0);                  // bit 4: downward
    t.f.bus.write8(0x2000 + 2 * 8, 0x00);
    t.render();
    ASSERT_EQ(t.at(0, 2), t.pal(3));                 // line 2 shows glyph line 0
}

TEST_CASE(vic4_ncm_hflip_and_width) {
    Chr16 t(VIC4::D054_CHR16 | VIC4::D054_FCLRLO);
    t.f.bus.write8(0x2000, 0x21);                    // pixels 1, 2
    t.f.bus.write8(0x2007, 0x43);                    // pixels 3, 4 (the last two)
    t.cell(0, 0x80, 0, 0x08, 0x50);                  // NCM: 16 pixels
    t.cell(1, 0x80, 0, 0x48, 0x50);                  // NCM, flipped
    t.render();
    ASSERT_EQ(t.at(0), t.pal(0x51));
    ASSERT_EQ(t.at(1), t.pal(0x52));
    ASSERT_EQ(t.at(14), t.pal(0x53));
    ASSERT_EQ(t.at(16), t.pal(0x54));                // flipped: the last byte first, nibbles swapped
    ASSERT_EQ(t.at(17), t.pal(0x53));
    ASSERT_EQ(t.at(31), t.pal(0x51));
}

TEST_CASE(vic4_attr_bold_underline_blink) {
    Chr16 t;
    t.f.vic.ioWrite(nullptr, 0xD031, VIC3::D031_ATTR);
    t.glyph(1, 0, 0xFF);
    t.cell(0, 0x01, 0, 0, 0x43);                     // bold: colour + 16
    t.cell(1, 0x20, 0, 0, 0x83);                     // underline: line 7 only
    t.cell(2, 0x01, 0, 0, 0x13);                     // blink: hidden in the first phase
    t.render();
    ASSERT_EQ(t.at(0), t.pal(0x13));
    ASSERT_EQ(t.at(8, 0), t.pal(6));
    ASSERT_EQ(t.at(8, 7), t.pal(3));
    ASSERT_EQ(t.at(16), t.pal(6));
}

TEST_CASE(vic4_bold_reverse_selects_the_alternate_palette) {
    Chr16 t;
    t.f.vic.ioWrite(nullptr, 0xD031, VIC3::D031_ATTR);
    t.f.vic.ioWrite(nullptr, 0xD030, VIC3::D030_PAL);         // colours 0-15 from the banks
    t.f.vic.ioWrite(nullptr, 0xD070, 0x41);                  // edit bank 1; alternate = bank 1
    t.f.vic.ioWrite(nullptr, 0xD106, 0x0F);                  // bank 1 colour 6: red
    t.f.vic.ioWrite(nullptr, 0xD206, 0x00);
    t.f.vic.ioWrite(nullptr, 0xD306, 0x00);
    t.glyph(1, 0, 0x00);
    t.cell(0, 0x01, 0, 0, 0x65);                     // bold + reverse: no inversion, the alternate palette
    t.cell(1, 0x01, 0, 0, 0x05);
    t.render();
    ASSERT(t.f.vic.getPaletteRGBA(6, 1) != t.f.vic.getPaletteRGBA(6, 0));
    ASSERT_EQ(t.at(0), t.f.vic.getPaletteRGBA(6, 1));   // the background, from bank 1
    ASSERT_EQ(t.at(8), t.f.vic.getPaletteRGBA(6, 0));   // a plain cell: bank 0
}

TEST_CASE(vic4_unlocked_bitmap_modes) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD011, 0x3B);            // bitmap (a legacy write: 40 columns, screen from $D018)
    f.vic.ioWrite(nullptr, 0xD018, 0x18);            // screen $0400, bitmap $2000
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);            // CHARPTR bits 23-16 (mmsim resets them to $02)
    f.vic.ioWrite(nullptr, 0xD020, 0);
    f.vic.ioWrite(nullptr, 0xD021, 0);
    f.bus.write8(0x0401, 0x15);                      // cell 1: 1 on 5
    f.bus.write8(0x2008, 0xC0);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    f.vic.renderFrame(buf.data());
    auto at = [&](int x, int y) { return buf[(size_t)(VIC4::V4_DISPLAY_Y + 2 * y) * VIC4::V4_FRAME_W + VIC4::V4_DISPLAY_X + 2 * x]; };
    ASSERT_EQ(at(8, 0), f.vic.getPaletteRGBA(1, 3));
    ASSERT_EQ(at(10, 0), f.vic.getPaletteRGBA(5, 3));

    f.vic.ioWrite(nullptr, 0xD016, 0xD8);            // multicolour
    f.colorRam[1] = 0x0E;
    f.bus.write8(0x2008, 0x1B);                      // 00 01 10 11
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(at(8, 0), f.vic.getPaletteRGBA(0, 3));
    ASSERT_EQ(at(10, 0), f.vic.getPaletteRGBA(1, 3));   // 01: screen high nibble
    ASSERT_EQ(at(12, 0), f.vic.getPaletteRGBA(5, 3));   // 10: screen low nibble
    ASSERT_EQ(at(14, 0), f.vic.getPaletteRGBA(0x0E, 3));// 11: colour RAM
}

TEST_CASE(vic4_unlocked_multicolour_and_ecm_text) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD018, 0x18);            // screen $0400, characters $2000
    f.vic.ioWrite(nullptr, 0xD06A, 0x00);
    f.vic.ioWrite(nullptr, 0xD016, 0xD8);            // multicolour
    f.vic.ioWrite(nullptr, 0xD020, 0);
    f.vic.ioWrite(nullptr, 0xD021, 1);
    f.vic.ioWrite(nullptr, 0xD022, 2);
    f.vic.ioWrite(nullptr, 0xD023, 3);
    f.vic.ioWrite(nullptr, 0xD024, 4);
    f.bus.write8(0x0400, 0x41);
    f.bus.write8(0x2000 + 0x41 * 8, 0x1B);           // 00 01 10 11
    f.colorRam[0] = 0x0D;                            // colour 8+: multicolour, 11 = colour 5
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    f.vic.renderFrame(buf.data());
    auto at = [&](int x) { return buf[(size_t)VIC4::V4_DISPLAY_Y * VIC4::V4_FRAME_W + VIC4::V4_DISPLAY_X + 2 * x]; };
    ASSERT_EQ(at(0), f.vic.getPaletteRGBA(1, 3));
    ASSERT_EQ(at(2), f.vic.getPaletteRGBA(2, 3));
    ASSERT_EQ(at(4), f.vic.getPaletteRGBA(3, 3));
    ASSERT_EQ(at(6), f.vic.getPaletteRGBA(5, 3));

    f.vic.ioWrite(nullptr, 0xD016, 0xC8);            // ECM: $41 = glyph 1 on $D022
    f.vic.ioWrite(nullptr, 0xD011, 0x5B);
    f.bus.write8(0x2008, 0x80);
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(at(0), f.vic.getPaletteRGBA(0x0D, 3));
    ASSERT_EQ(at(1), f.vic.getPaletteRGBA(2, 3));
}

TEST_CASE(vic4_chrxscl_scales_the_buffer) {
    Chr16 t;
    t.f.vic.ioWrite(nullptr, 0xD05A, 60);            // half the default: each buffer pixel twice as wide
    t.glyph(1, 0, 0x80);
    t.cell(0, 0x01, 0, 0, 5);
    t.render();
    const uint32_t* row = t.buf.data() + (size_t)VIC4::V4_DISPLAY_Y * VIC4::V4_FRAME_W + VIC4::V4_DISPLAY_X;
    ASSERT_EQ(row[3], t.pal(5));
    ASSERT_EQ(row[4], t.pal(6));
}

TEST_CASE(vic4_alpha_glyph_blends_with_alphen) {
    Chr16 t(VIC4::D054_CHR16 | VIC4::D054_FCLRLO);
    t.f.bus.write8(0x2000, 0xFF);
    t.f.bus.write8(0x2001, 0x80);
    t.cell(0, 0x80, 0, 0x20, 0x01);                  // alpha, colour 1 (white) on 6 (blue)
    t.render();
    ASSERT_EQ(t.at(0), t.pal(1));                    // ALPHEN off: solid foreground
    ASSERT_EQ(t.at(1), t.pal(1));
    t.f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_CHR16 | VIC4::D054_FCLRLO | VIC4::D054_ALPHEN);
    t.render();
    ASSERT_EQ(t.at(0), t.pal(1));
    const uint32_t mid = t.at(1), w = t.pal(1), b = t.pal(6);
    ASSERT(mid != w && mid != b);
    ASSERT_EQ((mid >> 16) & 0xFF, (((w >> 16) & 0xFF) * 0x80 + ((b >> 16) & 0xFF) * 0x7F) / 255);
}

TEST_CASE(vic4_palrom_colours_0_15_from_bank_3) {
    Chr16 t;
    t.f.vic.ioWrite(nullptr, 0xD070, 0x00);          // edit bank 0
    t.f.vic.ioWrite(nullptr, 0xD105, 0x0F);
    t.glyph(1, 0, 0xFF);
    t.cell(0, 0x01, 0, 0, 5);
    t.render();
    ASSERT_EQ(t.at(0), t.f.vic.getPaletteRGBA(5, 3));   // $D030 bit 2 clear: bank 3
    t.f.vic.ioWrite(nullptr, 0xD030, VIC3::D030_PAL);
    t.render();
    ASSERT_EQ(t.at(0), t.f.vic.getPaletteRGBA(5, 0));
    ASSERT(t.f.vic.getPaletteRGBA(5, 0) != t.f.vic.getPaletteRGBA(5, 3));
}

TEST_CASE(vic4_pixel_source_follows_gotox) {
    Chr16 t;
    t.glyph(1, 0, 0xFF);
    t.cell(0, 0x01, 0, 0, 5);
    t.cell(1, 0x04, 0, 0x10, 0);                     // GOTOX 4
    t.cell(2, 0x01, 0, 0, 7);
    t.cell(3, 0x40, 0x01, 0x10, 0);
    t.f.vic.setPixelSourceTracking(true);
    t.render();
    IVideoInspect::PixelSource s;
    ASSERT(t.f.vic.pixelSource(VIC4::V4_DISPLAY_X + 2 * 5, VIC4::V4_DISPLAY_Y, s));
    ASSERT_EQ(s.column, 2);
    ASSERT_EQ(s.screenAddr, 0x0404u);
    ASSERT_EQ(s.colorAddr, 4u);
    ASSERT_EQ(s.dataAddr, 0x2008u);
    ASSERT_EQ(s.bit, 6);
    ASSERT_EQ(s.color, 7);
    ASSERT(t.f.vic.pixelSource(VIC4::V4_DISPLAY_X + 2 * 2, VIC4::V4_DISPLAY_Y, s));
    ASSERT_EQ(s.column, 0);
}

// viciv.vhdl: character_set_address is 0 at power-on, and glyph addresses
// are 20 bits (CHARPTR bits 23-20 unused)
TEST_CASE(vic4_charptr_reset_and_20_bit_glyphs) {
    Chr16 t;
    VIC4 fresh;
    fresh.reset();
    fresh.setLocked(false);
    for (uint32_t a = 0xD068; a <= 0xD06A; ++a) {
        uint8_t v = 0xAA;
        ASSERT(fresh.ioRead(nullptr, a, &v));
        ASSERT_EQ(v, 0x00);
    }
    t.glyph(1, 0, 0xFF);                             // at $2000 + 8
    t.cell(0, 0x01, 0, 0, 5);
    t.f.vic.ioWrite(nullptr, 0xD06A, 0xF0);          // CHARPTR $F02000: read at $02000
    t.render();
    ASSERT_EQ(t.at(0), t.pal(5));
}

// The render thread draws the same frames, pixel sources included: text,
// sprites (multicolour, expanded, behind the text) and changes during the
// frame to the palette, screen memory, sprite data and registers
TEST_CASE(vic4_render_thread_draws_the_same_frames) {
    Vic4Fixture a, b;
    a.vic.setRenderThread(true);
    b.vic.setRenderThread(false);
    for (Vic4Fixture* x : {&a, &b}) {
        x->unlock();
        for (int i = 0; i < 4096; ++i) x->charRom[i] = (uint8_t)(i * 37 + (i >> 3));
        for (int i = 0; i < 1000; ++i) { x->bus.write8(0x0400 + i, (uint8_t)(i & 0x3F)); x->colorRam[i] = (uint8_t)(i & 15); }
        x->vic.ioWrite(nullptr, 0xD030, 0x04);               // PALROM: colours 0-15 from the bank edited
        x->vic.ioWrite(nullptr, 0xD06C, 0xF8);               // sprite pointers at $07F8
        x->vic.ioWrite(nullptr, 0xD06D, 0x07);
        x->vic.ioWrite(nullptr, 0xD06E, 0x00);
        x->vic.ioWrite(nullptr, 0xD015, 0xFF);               // all sprites
        for (int sp = 0; sp < 8; ++sp) {
            x->vic.ioWrite(nullptr, 0xD000 + sp * 2, (uint8_t)(30 + sp * 28));
            x->vic.ioWrite(nullptr, 0xD001 + sp * 2, (uint8_t)(60 + sp * 17));
            x->vic.ioWrite(nullptr, 0xD027 + sp, (uint8_t)(sp + 2));
            x->bus.write8(0x07F8 + sp, (uint8_t)(13 + sp));
        }
        for (int i = 0; i < 8 * 64; ++i) x->bus.write8(13 * 64 + i, (uint8_t)(i * 29 + 5));
        x->vic.ioWrite(nullptr, 0xD01C, 0x0F);               // multicolour
        x->vic.ioWrite(nullptr, 0xD017, 0x33);               // Y expanded
        x->vic.ioWrite(nullptr, 0xD01D, 0x55);               // X expanded
        x->vic.ioWrite(nullptr, 0xD01B, 0xA0);               // behind the text
        x->vic.setPixelSourceTracking(true);
    }
    std::vector<uint32_t> fa((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H), fb(fa.size());
    a.vic.renderFrame(fa.data());                            // someone watches: line by line
    b.vic.renderFrame(fb.data());
    long compared = 0, sprites = 0;
    for (int frame = 0; frame < 4; ++frame) {
        for (int line = 0; line < 313; ++line) {
            for (int c = 0; c < 63; ++c) { a.vic.tick(1); b.vic.tick(1); }
            for (Vic4Fixture* x : {&a, &b}) {
                const uint8_t k = (uint8_t)(line + frame * 7);
                if (line % 23 == 5) x->vic.ioWrite(nullptr, 0xD100 + (k & 15), k);   // palette red
                if (line % 31 == 9) x->vic.ioWrite(nullptr, 0xD021, k & 15);
                if (line % 17 == 3) x->bus.write8(0x0400 + (k * 7) % 1000, k);
                if (line % 19 == 2) x->bus.write8(13 * 64 + (k * 5) % 512, k);
                if (line % 41 == 7) x->vic.ioWrite(nullptr, 0xD000 + (k & 7) * 2, k);
            }
        }
        a.vic.renderFrame(fa.data());
        b.vic.renderFrame(fb.data());
        for (size_t i = 0; i < fa.size(); ++i)
            if (fa[i] != fb[i]) {
                printf("  frame %d: pixel %zu,%zu $%08X threaded, $%08X not\n", frame,
                       i % VIC4::V4_FRAME_W, i / VIC4::V4_FRAME_W, fa[i], fb[i]);
                ASSERT(false);
            }
        for (int y = 0; y < VIC4::V4_FRAME_H; ++y)
            for (int x = 0; x < VIC4::V4_FRAME_W; ++x) {
                IVideoInspect::PixelSource sa, sb;
                ASSERT(a.vic.pixelSource(x, y, sa) == b.vic.pixelSource(x, y, sb));
                ASSERT(sa.kind == sb.kind && sa.mode == sb.mode && sa.sprite == sb.sprite && sa.color == sb.color &&
                       sa.bit == sb.bit && sa.bits == sb.bits && sa.column == sb.column && sa.row == sb.row &&
                       sa.charRow == sb.charRow && sa.charNum == sb.charNum && sa.screenAddr == sb.screenAddr &&
                       sa.colorAddr == sb.colorAddr && sa.dataAddr == sb.dataAddr);
                if (sa.kind == IVideoInspect::PixelFetch::SPRITE) ++sprites;
                ++compared;
            }
    }
    ASSERT(compared > 0);
    ASSERT(sprites > 1000);                                  // (the sprites were drawn)

    // Stopped partway through a frame (a breakpoint): the pictures and their
    // sources, the recorded frame and then memory as it is, are the same
    for (int c = 0; c < 150 * 63 + 20; ++c) { a.vic.tick(1); b.vic.tick(1); }
    for (Vic4Fixture* x : {&a, &b}) x->bus.write8(0x0400 + 41, 0x2A);
    for (int call = 0; call < 5; ++call) {
        a.vic.renderFrame(fa.data());
        b.vic.renderFrame(fb.data());
        ASSERT(fa == fb);
        for (int y = 0; y < VIC4::V4_FRAME_H; y += 3)
            for (int x = 0; x < VIC4::V4_FRAME_W; x += 3) {
                IVideoInspect::PixelSource sa, sb;
                ASSERT(a.vic.pixelSource(x, y, sa) == b.vic.pixelSource(x, y, sb));
                ASSERT(sa.kind == sb.kind && sa.dataAddr == sb.dataAddr && sa.screenAddr == sb.screenAddr &&
                       sa.color == sb.color && sa.sprite == sb.sprite);
            }
    }
}

// Locked (#491): viciv.vhdl draws with the same pipeline whatever the I/O
// mode (viciii_iomode only chooses the registers a program sees), so the
// VIC-IV renderer draws locked mode too, from the registers the legacy
// writes derive. For the VIC-II's modes the picture is the VIC-II's.
namespace {
struct LockedVsVic2 {
    FlatMemoryBus bus2{"system", 16};
    std::vector<uint8_t> rom = std::vector<uint8_t>(4096, 0), cram2 = std::vector<uint8_t>(1024, 0);
    VIC2 v2;
    Vic4Fixture f4;
    LockedVsVic2() {
        for (int i = 0; i < 4096; i++) rom[i] = (uint8_t)((i * 37) ^ (i >> 3));
        f4.charRom = rom;
        f4.vic.setCharRom(f4.charRom.data(), f4.charRom.size());
        v2.setDmaBus(&bus2); v2.setCharRom(rom.data(), rom.size()); v2.setColorRam(cram2.data()); v2.reset();
        reg(0xD011, 0x1B); reg(0xD016, 0xC8); reg(0xD018, 0x14);   // as the KERNAL leaves them
        for (int i = 0; i < 1000; i++) { mem(0x0400 + i, (uint8_t)(i * 7)); cram(i, (uint8_t)(i % 16)); }
    }
    void mem(uint16_t a, uint8_t v) { bus2.write8(a, v); f4.bus.write8(a, v); }
    void cram(uint16_t a, uint8_t v) { cram2[a & 0x3FF] = v; f4.colorRam[a & 0x3FF] = v; }
    void reg(uint16_t a, uint8_t v) { v2.ioWrite(nullptr, a, v); f4.vic.ioWrite(nullptr, a, v); }
    // Pixels of the VIC-II frame that the VIC-IV frame (twice the size) differs in
    int differ() {
        std::vector<uint32_t> a((size_t)VIC2::FRAME_W * VIC2::FRAME_H), b((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
        v2.renderFrame(a.data());
        f4.vic.renderFrame(b.data());
        int n = 0;
        for (int y = 0; y < VIC2::FRAME_H; y++)
            for (int x = 0; x < VIC2::FRAME_W; x++)
                for (int h = 0; h < 4; h++)
                    if (a[y * VIC2::FRAME_W + x] != b[(size_t)(2 * y + (h >> 1)) * VIC4::V4_FRAME_W + 2 * x + (h & 1)]) { ++n; break; }
        return n;
    }
};
}

TEST_CASE(vic4_locked_draws_the_vic2_modes) {
    ASSERT(LockedVsVic2().f4.vic.isLocked());
    { LockedVsVic2 c; c.reg(0xD020, 2); c.reg(0xD021, 6); ASSERT_EQ(c.differ(), 0); }
    { LockedVsVic2 c; c.reg(0xD016, 0xD8); c.reg(0xD022, 3); c.reg(0xD023, 5); ASSERT_EQ(c.differ(), 0); }   // multicolour text
    { LockedVsVic2 c; c.reg(0xD011, 0x5B); c.reg(0xD022, 3); c.reg(0xD023, 5); c.reg(0xD024, 7); ASSERT_EQ(c.differ(), 0); }   // ECM
    for (uint8_t d016 : {(uint8_t)0xC8, (uint8_t)0xD8}) {   // bitmap, multicolour bitmap
        LockedVsVic2 c;
        for (int i = 0; i < 8000; i++) c.mem(0x2000 + i, (uint8_t)(i * 13));
        c.reg(0xD018, 0x18); c.reg(0xD011, 0x3B); c.reg(0xD016, d016);
        ASSERT_EQ(c.differ(), 0);
    }
    { LockedVsVic2 c; c.reg(0xD016, 0xC3); ASSERT_EQ(c.differ(), 0); }   // X scroll
    { LockedVsVic2 c; c.reg(0xD011, 0x1E); ASSERT_EQ(c.differ(), 0); }   // Y scroll
    { LockedVsVic2 c; c.reg(0xD016, 0xC0); ASSERT_EQ(c.differ(), 0); }   // 38 columns
    { LockedVsVic2 c; c.reg(0xD011, 0x13); ASSERT_EQ(c.differ(), 0); }   // 24 rows
    { LockedVsVic2 c; c.reg(0xD011, 0x0B); ASSERT_EQ(c.differ(), 0); }   // blanked
    {   // VIC bank 1 ($DD00): screen at $4400, glyphs from RAM at $5000
        LockedVsVic2 c;
        c.v2.setBankBase(0x4000); c.f4.vic.setBankBase(0x4000);
        for (int i = 0; i < 1000; i++) c.mem(0x4400 + i, (uint8_t)(i * 3));
        for (int i = 0; i < 2048; i++) c.mem(0x5000 + i, (uint8_t)(i * 11 + 1));
        c.reg(0xD018, 0x14);
        ASSERT_EQ(c.differ(), 0);
    }
    {   // sprites: multicolour, expanded, behind the text
        LockedVsVic2 c;
        for (int i = 0; i < 63; i++) c.mem(0x0340 + i, (uint8_t)(i * 29 + 1));
        for (int sp = 0; sp < 8; sp++) {
            c.mem(0x07F8 + sp, 0x0D);
            c.reg(0xD000 + 2 * sp, (uint8_t)(40 + sp * 30)); c.reg(0xD001 + 2 * sp, (uint8_t)(70 + sp * 18));
            c.reg(0xD027 + sp, (uint8_t)(sp + 1));
        }
        c.reg(0xD015, 0xFF); c.reg(0xD01C, 0x0F); c.reg(0xD017, 0x33); c.reg(0xD01D, 0x55); c.reg(0xD01B, 0xAA);
        c.reg(0xD025, 9); c.reg(0xD026, 10);
        ASSERT_EQ(c.differ(), 0);
    }
}

// Locked, colours come from the VIC-IV's palette as unlocked: 0-15 from
// bank 3 without PALROM (viciv.vhdl), not the VIC-II's fixed colours; an
// illegal mode (ECM + bitmap) paints palette entry 0, not black
TEST_CASE(vic4_locked_uses_the_viciv_palette) {
    Vic4Fixture f;
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD070, 0xFF);                    // edit bank 3
    f.vic.ioWrite(nullptr, 0xD102, 0x0F);                    // colour 2: red $F0 (nibble-swapped), green 1, blue 2
    f.vic.ioWrite(nullptr, 0xD202, 0x10);
    f.vic.ioWrite(nullptr, 0xD302, 0x20);
    f.vic.ioWrite(nullptr, 0xD100, 0x40);                    // colour 0: $04 red
    f.vic.ioWrite(nullptr, 0xD030, 0x00);                    // PALROM off
    const uint32_t c2 = f.vic.paletteRgb(2, 3), c0 = f.vic.paletteRgb(0, 3);
    ASSERT(c0 != 0xFF000000u);                               // not black
    f.vic.setLocked(true);
    ASSERT(f.vic.isLocked());
    f.vic.ioWrite(nullptr, 0xD020, 2);
    f.vic.ioWrite(nullptr, 0xD011, 0x7B);                    // ECM + bitmap: illegal
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(buf[0], c2);                                   // the border
    ASSERT_EQ(buf[(size_t)200 * VIC4::V4_FRAME_W + 300], c0);   // the display: entry 0
}

// Locked, glyphs come from CHARPTR's full address as unlocked: a pointer
// left above 64 KB (a $D018 write sets only bits 13-11) reads RAM there,
// not the character ROM the VIC-II would see at $1000
TEST_CASE(vic4_locked_glyphs_from_the_full_charptr) {
    Vic4Fixture f;
    for (int i = 0; i < 4096; i++) f.charRom[i] = 0x00;     // ROM glyphs empty
    for (int i = 0; i < 2048; i++) f.bus.write8(0x11000 + i, 0xFF);   // RAM glyphs solid
    for (int i = 0; i < 1000; i++) { f.bus.write8(0x0400 + i, 1); f.colorRam[i] = 2; }
    f.unlock();
    f.vic.ioWrite(nullptr, 0xD06A, 0x01);                    // CHARPTR bits 23-16
    f.vic.setLocked(true);
    f.vic.ioWrite(nullptr, 0xD011, 0x1B);
    f.vic.ioWrite(nullptr, 0xD016, 0xC8);
    f.vic.ioWrite(nullptr, 0xD018, 0x14);                    // screen $0400, chars $1000 -> CHARPTR $011000
    f.vic.ioWrite(nullptr, 0xD021, 6);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(buf[(size_t)200 * VIC4::V4_FRAME_W + 300], f.vic.paletteRgb(2, f.vic.getChargenPalBank()));
}

// Locked live frames go through the render thread too: the same pictures
// and pixel sources with it on and off, with raster-timed register writes
TEST_CASE(vic4_locked_render_thread_draws_the_same_frames) {
    Vic4Fixture a, b;
    a.vic.setRenderThread(true);
    b.vic.setRenderThread(false);
    for (Vic4Fixture* x : {&a, &b}) {
        for (int i = 0; i < 4096; ++i) x->charRom[i] = (uint8_t)(i * 37 + (i >> 3));
        for (int i = 0; i < 1000; ++i) { x->bus.write8(0x0400 + i, (uint8_t)(i & 0x3F)); x->colorRam[i] = (uint8_t)(i & 15); }
        x->vic.ioWrite(nullptr, 0xD011, 0x1B);
        x->vic.ioWrite(nullptr, 0xD016, 0xC8);
        x->vic.ioWrite(nullptr, 0xD018, 0x14);               // sprite pointers at $07F8
        x->vic.ioWrite(nullptr, 0xD015, 0xFF);
        for (int sp = 0; sp < 8; ++sp) {
            x->vic.ioWrite(nullptr, 0xD000 + sp * 2, (uint8_t)(30 + sp * 28));
            x->vic.ioWrite(nullptr, 0xD001 + sp * 2, (uint8_t)(60 + sp * 17));
            x->vic.ioWrite(nullptr, 0xD027 + sp, (uint8_t)(sp + 2));
            x->bus.write8(0x07F8 + sp, (uint8_t)(13 + sp));
        }
        for (int i = 0; i < 8 * 64; ++i) x->bus.write8(13 * 64 + i, (uint8_t)(i * 29 + 5));
        x->vic.ioWrite(nullptr, 0xD01C, 0x0F);
        x->vic.ioWrite(nullptr, 0xD017, 0x33);
        x->vic.ioWrite(nullptr, 0xD01D, 0x55);
        x->vic.ioWrite(nullptr, 0xD01B, 0xA0);
        x->vic.setPixelSourceTracking(true);
        ASSERT(x->vic.isLocked());
    }
    std::vector<uint32_t> fa((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H), fb(fa.size());
    a.vic.renderFrame(fa.data());
    b.vic.renderFrame(fb.data());
    long sprites = 0;
    for (int frame = 0; frame < 4; ++frame) {
        for (int line = 0; line < 313; ++line) {
            for (int c = 0; c < 63; ++c) { a.vic.tick(1); b.vic.tick(1); }
            for (Vic4Fixture* x : {&a, &b}) {
                const uint8_t k = (uint8_t)(line + frame * 7);
                if (line % 31 == 9) x->vic.ioWrite(nullptr, 0xD021, k & 15);
                if (line % 29 == 4) x->vic.ioWrite(nullptr, 0xD020, k & 15);
                if (line % 37 == 6) x->vic.ioWrite(nullptr, 0xD016, (uint8_t)(0xC8 | (k & 7)));
                if (line % 17 == 3) x->bus.write8(0x0400 + (k * 7) % 1000, k);
                if (line % 41 == 7) x->vic.ioWrite(nullptr, 0xD000 + (k & 7) * 2, k);
            }
        }
        a.vic.renderFrame(fa.data());
        b.vic.renderFrame(fb.data());
        ASSERT(fa == fb);
        for (int y = 0; y < VIC4::V4_FRAME_H; ++y)
            for (int x = 0; x < VIC4::V4_FRAME_W; ++x) {
                IVideoInspect::PixelSource sa, sb;
                ASSERT(a.vic.pixelSource(x, y, sa) == b.vic.pixelSource(x, y, sb));
                ASSERT(sa.kind == sb.kind && sa.mode == sb.mode && sa.sprite == sb.sprite && sa.color == sb.color &&
                       sa.screenAddr == sb.screenAddr && sa.colorAddr == sb.colorAddr && sa.dataAddr == sb.dataAddr);
                if (sa.kind == IVideoInspect::PixelFetch::SPRITE) ++sprites;
            }
    }
    ASSERT(sprites > 1000);
}

// $D07A bit 4 CHARY16 (viciv.vhdl charaddress): in V200 each character line
// is two physical lines; the first reads the character ROM's first 2 KB
// (address bits 10-0), the repeat its second 2 KB
TEST_CASE(vic4_chary16_rom_halves_on_alternate_lines) {
    for (bool y16 : {false, true}) {
        Vic4Fixture f;
        f.unlock();
        for (int r = 0; r < 8; ++r) { f.charRom[8 + r] = 0x00; f.charRom[0x808 + r] = 0xFF; }   // character 1
        for (int i = 0; i < 1000; ++i) { f.bus.write8(0x0400 + i, 1); f.colorRam[i] = 1; }
        f.vic.ioWrite(nullptr, 0xD021, 6);
        f.vic.ioWrite(nullptr, 0xD068, 0x00);                // CHARPTR $1000: the ROM
        f.vic.ioWrite(nullptr, 0xD069, 0x10);
        f.vic.ioWrite(nullptr, 0xD06A, 0x00);
        f.vic.ioWrite(nullptr, 0xD07A, y16 ? 0x10 : 0x00);
        std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
        f.vic.renderFrame(buf.data());
        const uint32_t fg = f.vic.paletteRgb(1, f.vic.getChargenPalBank()), bg = f.vic.paletteRgb(6, f.vic.getChargenPalBank());
        ASSERT(fg != bg);
        for (int k = 0; k < 16; ++k) {
            const uint32_t p = buf[(size_t)(VIC4::V4_DISPLAY_Y + k) * VIC4::V4_FRAME_W + VIC4::V4_DISPLAY_X + 2];
            ASSERT_EQ(p, (y16 && (k & 1)) ? fg : bg);
        }
    }
}

// CHARY16 with full-colour 16-bit text (#902, FetchCharHighByte): the
// repeated line of a character line shows the next glyph, so two glyphs
// interlace
TEST_CASE(vic4_chary16_interlaces_full_colour_glyphs) {
    for (bool y16 : {false, true}) {
        Vic4Fixture f;
        f.unlock();
        f.vic.ioWrite(nullptr, 0xD054, VIC4::D054_CHR16 | VIC4::D054_FCLRHI);
        f.vic.ioWrite(nullptr, 0xD021, 0x00);
        f.vic.ioWrite(nullptr, 0xD060, 0x00);
        f.vic.ioWrite(nullptr, 0xD061, 0x04);
        f.vic.ioWrite(nullptr, 0xD062, 0x00);
        f.vic.ioWrite(nullptr, 0xD063, 0x00);
        f.vic.ioWrite(nullptr, 0xD07A, y16 ? 0x10 : 0x00);
        f.bus.write8(0x0400, 0x00);                          // glyph $100
        f.bus.write8(0x0401, 0x01);
        for (int i = 0; i < 64; ++i) { f.bus.write8(0x4000 + i, 3); f.bus.write8(0x4040 + i, 5); }   // glyphs $100, $101
        f.colorRam[0] = 0x00;
        f.colorRam[1] = 0x01;
        std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
        f.vic.renderFrame(buf.data());
        for (int k = 0; k < 16; ++k) {
            const uint32_t p = buf[(size_t)(VIC4::V4_DISPLAY_Y + k) * VIC4::V4_FRAME_W + VIC4::V4_DISPLAY_X];
            ASSERT_EQ(p, f.vic.getPaletteRGBA((y16 && (k & 1)) ? 5 : 3));
        }
    }
}

// IVideoInspect's palette (#494): paletteColor() is the bank $D070 BTPALSEL
// draws text with, sprites name theirs (SPRPALSEL), and colours 0-15 come
// from bank 3 without PALROM, as drawn
TEST_CASE(vic4_inspect_palette_follows_the_drawn_banks) {
    Vic4Fixture f;
    f.unlock();
    for (int bank = 0; bank < 4; ++bank) {            // entry 20 differs in each bank
        f.vic.ioWrite(nullptr, 0xD070, (uint8_t)(bank << 6));   // MAPEDPAL
        f.vic.ioWrite(nullptr, 0xD100 + 20, (uint8_t)(0x10 + bank * 0x30));
        f.vic.ioWrite(nullptr, 0xD200 + 20, (uint8_t)(0x20 + bank * 0x10));
        f.vic.ioWrite(nullptr, 0xD300 + 20, 0x40);
    }
    f.vic.ioWrite(nullptr, 0xD070, 0x24);             // BTPALSEL 2, SPRPALSEL 1, ABTPALSEL 0
    ASSERT_EQ(f.vic.paletteBankCount(), 4);
    ASSERT_EQ(f.vic.paletteColor(20), f.vic.getPaletteRGBA(20, 2));
    ASSERT_EQ(f.vic.paletteColorInBank(20, 1), f.vic.getPaletteRGBA(20, 1));
    ASSERT(f.vic.getPaletteRGBA(20, 1) != f.vic.getPaletteRGBA(20, 2));
    ASSERT_EQ(f.vic.paletteColor(6), f.vic.getPaletteRGBA(6, 3));     // no PALROM: bank 3

    IVideoInspect::SpriteInfo si;
    ASSERT(f.vic.spriteInfo(0, si));
    ASSERT_EQ(si.paletteBank, 1);
    IVideoInspect::CharsetInfo ci;
    ASSERT(f.vic.charsetInfo(ci));
    ASSERT_EQ(ci.paletteBank, 2);
    ASSERT_EQ(ci.altPaletteBank, 0);

    // The frame agrees: the background drawn in colour 20
    f.vic.ioWrite(nullptr, 0xD021, 20);
    for (int i = 0; i < 1000; ++i) f.bus.write8(0x0400 + i, 0x20);
    std::vector<uint32_t> buf((size_t)VIC4::V4_FRAME_W * VIC4::V4_FRAME_H);
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(buf[(size_t)(VIC4::V4_DISPLAY_Y + 4) * VIC4::V4_FRAME_W + VIC4::V4_DISPLAY_X + 4], f.vic.paletteColor(20));

    // The graphics view colours a sprite from the sprite bank
    f.vic.ioWrite(nullptr, 0xD027, 20);
    gfx::ViewRequest req;
    req.source = gfx::Source::Sprite;
    req.sprite = 0;
    for (int i = 0; i < 63; ++i) f.bus.write8(si.dataAddr + i, 0xFF);
    const gfx::View v = gfx::buildView(req, &f.bus, &f.vic);
    ASSERT(v.error.empty());
    ASSERT_EQ(v.sheet.argb[(size_t)1 * v.sheet.width + 1], f.vic.paletteColorInBank(20, 1));

    // Locked (C64 mode) draws from the same banks
    f.vic.setLocked(true);
    ASSERT_EQ(f.vic.paletteColor(20), f.vic.getPaletteRGBA(20, 2));
    ASSERT_EQ(f.vic.paletteColor(6), f.vic.getPaletteRGBA(6, 3));
}
