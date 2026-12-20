#include "test_harness.h"
#include "plugins/devices/vic2/main/vic2.h"
#include "libmem/main/memory_bus.h"
#include "libdevices/main/isignal_line.h"
#include <cstring>
#include <vector>
#include <utility>
#include <string>

namespace {

class MockIrqLine : public ISignalLine {
public:
    bool get() const override { return m_level; }
    void set(bool v) override { m_level = v; m_setCount++; }
    void pulse() override { set(!m_level); set(!m_level); }
    bool m_level = false;
    int  m_setCount = 0;
};

struct VicFixture {
    FlatMemoryBus bus{"system", 16};
    std::vector<uint8_t> charRom = std::vector<uint8_t>(4096, 0);
    std::vector<uint8_t> colorRam = std::vector<uint8_t>(1024, 0);
    MockIrqLine irq;
    VIC2 vic;

    VicFixture() {
        vic.setDmaBus(&bus);
        vic.setCharRom(charRom.data(), charRom.size());
        vic.setColorRam(colorRam.data());
        vic.setIrqLine(&irq);
        vic.reset();
    }
};

} // namespace

// --- Register read/write ---

TEST_CASE(vic2_default_colors) {
    VicFixture f;
    uint8_t val;
    f.vic.ioRead(nullptr, 0xD020, &val);
    ASSERT_EQ(val & 0x0F, (uint8_t)14); // light blue border
    f.vic.ioRead(nullptr, 0xD021, &val);
    ASSERT_EQ(val & 0x0F, (uint8_t)6);  // blue background
}

TEST_CASE(vic2_color_reg_high_bits) {
    VicFixture f;
    // Color registers: writing 0x01, reading should return 0xF1 (high nibble is 1)
    f.vic.ioWrite(nullptr, 0xD020, 0x01);
    uint8_t val;
    f.vic.ioRead(nullptr, 0xD020, &val);
    ASSERT_EQ(val, (uint8_t)0xF1);
}

TEST_CASE(vic2_unused_regs_read_ff) {
    VicFixture f;
    uint8_t val = 0;
    f.vic.ioRead(nullptr, 0xD02F, &val);
    ASSERT_EQ(val, (uint8_t)0xFF);
    f.vic.ioRead(nullptr, 0xD03F, &val);
    ASSERT_EQ(val, (uint8_t)0xFF);
}

TEST_CASE(vic2_sprite_position) {
    VicFixture f;
    // Set sprite 0 position
    f.vic.ioWrite(nullptr, 0xD000, 100);  // SP0X lo
    f.vic.ioWrite(nullptr, 0xD001, 50);   // SP0Y
    f.vic.ioWrite(nullptr, 0xD010, 0x01); // MSIGX bit 0 = sprite 0 X MSB

    uint8_t xlo, y, msb;
    f.vic.ioRead(nullptr, 0xD000, &xlo);
    f.vic.ioRead(nullptr, 0xD001, &y);
    f.vic.ioRead(nullptr, 0xD010, &msb);
    ASSERT_EQ(xlo, (uint8_t)100);
    ASSERT_EQ(y, (uint8_t)50);
    ASSERT_EQ(msb & 0x01, (uint8_t)1);
}

TEST_CASE(vic2_irq_write_clears) {
    VicFixture f;
    // Enable raster IRQ
    f.vic.ioWrite(nullptr, 0xD01A, 0x01); // IRQEN = raster

    // Simulate raster match by ticking
    f.vic.ioWrite(nullptr, 0xD012, 1);     // RASTER compare = line 1
    f.vic.tick(VIC2::PAL_CYCLES_PER_LINE);     // Advance to line 1

    uint8_t irqStatus;
    f.vic.ioRead(nullptr, 0xD019, &irqStatus);
    ASSERT(irqStatus & 0x01); // RST bit set
    ASSERT(irqStatus & 0x80); // ANY bit set
    ASSERT(f.irq.m_level);    // IRQ line asserted

    // Clear by writing 1 to bit 0
    f.vic.ioWrite(nullptr, 0xD019, 0x01);
    f.vic.ioRead(nullptr, 0xD019, &irqStatus);
    ASSERT(!(irqStatus & 0x01));
    ASSERT(!f.irq.m_level);
}

TEST_CASE(vic2_collision_regs_clear_on_read) {
    VicFixture f;
    uint8_t val;

    // Read SSCOL — should be 0 and cleared
    f.vic.ioRead(nullptr, 0xD01E, &val);
    ASSERT_EQ(val, (uint8_t)0);

    // Read SBCOL
    f.vic.ioRead(nullptr, 0xD01F, &val);
    ASSERT_EQ(val, (uint8_t)0);

    // Writes to collision regs should be ignored
    f.vic.ioWrite(nullptr, 0xD01E, 0xFF);
    f.vic.ioWrite(nullptr, 0xD01F, 0xFF);
    f.vic.ioRead(nullptr, 0xD01E, &val);
    ASSERT_EQ(val, (uint8_t)0);
}

// --- Raster and timing ---

TEST_CASE(vic2_raster_counter) {
    VicFixture f;

    uint8_t lo;
    f.vic.ioRead(nullptr, 0xD012, &lo);
    ASSERT_EQ(lo, (uint8_t)0); // starts at 0

    // Tick one scanline
    f.vic.tick(VIC2::PAL_CYCLES_PER_LINE);
    f.vic.ioRead(nullptr, 0xD012, &lo);
    ASSERT_EQ(lo, (uint8_t)1);

    // Tick to line 255
    for (int i = 1; i < 255; i++) f.vic.tick(VIC2::PAL_CYCLES_PER_LINE);
    f.vic.ioRead(nullptr, 0xD012, &lo);
    ASSERT_EQ(lo, (uint8_t)255);

    // Tick to line 256 — raster bit 8 in SCR1
    f.vic.tick(VIC2::PAL_CYCLES_PER_LINE);
    f.vic.ioRead(nullptr, 0xD012, &lo);
    ASSERT_EQ(lo, (uint8_t)0); // low 8 bits wrap to 0
    uint8_t scr1;
    f.vic.ioRead(nullptr, 0xD011, &scr1);
    ASSERT(scr1 & 0x80); // bit 8 of raster in SCR1 bit 7
}

TEST_CASE(vic2_raster_wraps) {
    VicFixture f;
    // Tick through a full frame
    for (int i = 0; i < VIC2::PAL_LINES_PER_FRAME; i++)
        f.vic.tick(VIC2::PAL_CYCLES_PER_LINE);

    // Cycle 0 of line 0 still reads the last line, 311 (VICE: the frame
    // starts in cycle 1; testprogs VICII/split-tests/lightpen)
    uint8_t lo, hi;
    f.vic.ioRead(nullptr, 0xD012, &lo);
    f.vic.ioRead(nullptr, 0xD011, &hi);
    ASSERT_EQ(lo, (uint8_t)(311 & 0xFF));
    ASSERT(hi & 0x80);
    f.vic.tick(1);
    f.vic.ioRead(nullptr, 0xD012, &lo);
    f.vic.ioRead(nullptr, 0xD011, &hi);
    ASSERT_EQ(lo, (uint8_t)0);                  // wrapped back to 0
    ASSERT(!(hi & 0x80));
}

TEST_CASE(vic2_raster_irq) {
    VicFixture f;
    f.vic.ioWrite(nullptr, 0xD01A, 0x01); // enable raster IRQ
    f.vic.ioWrite(nullptr, 0xD012, 10);    // compare at line 10

    // Tick to line 9 — no IRQ
    for (int i = 0; i < 10; i++) f.vic.tick(VIC2::PAL_CYCLES_PER_LINE);
    ASSERT(f.irq.m_level); // line 10 reached, IRQ fires
}

TEST_CASE(vic2_raster_irq_disabled) {
    VicFixture f;
    f.vic.ioWrite(nullptr, 0xD01A, 0x00); // IRQ disabled
    f.vic.ioWrite(nullptr, 0xD012, 1);

    f.vic.tick(VIC2::PAL_CYCLES_PER_LINE);
    ASSERT(!f.irq.m_level); // no IRQ even though raster matches
}

// --- Rendering ---

TEST_CASE(vic2_render_border_only) {
    VicFixture f;
    f.vic.ioWrite(nullptr, 0xD020, 0x01); // white border

    uint32_t buf[VIC2::FRAME_W * VIC2::FRAME_H];
    f.vic.renderFrame(buf);

    // Top-left corner is border
    ASSERT_EQ(buf[0], (uint32_t)0xFFFFFFFF); // white
}

TEST_CASE(vic2_render_standard_text) {
    VicFixture f;
    // Set char ROM: character 'A' (code 1) has bit pattern 0xFF at row 0
    f.charRom[1 * 8 + 0] = 0xFF;
    // Write screen code 1 at position (0,0)
    uint32_t scrBase = 0x0400; // default screen base
    f.bus.write8(scrBase, 1);
    // Set color RAM: foreground = white (1)
    f.colorRam[0] = 0x01;

    uint32_t buf[VIC2::FRAME_W * VIC2::FRAME_H];
    f.vic.renderFrame(buf);

    // First pixel of display area should be white (foreground)
    int px = VIC2::DISPLAY_X;
    int py = VIC2::DISPLAY_Y;
    ASSERT_EQ(buf[py * VIC2::FRAME_W + px], (uint32_t)0xFFFFFFFF);
}

TEST_CASE(vic2_render_sprite) {
    VicFixture f;
    // Enable sprite 0
    f.vic.ioWrite(nullptr, 0xD015, 0x01);
    // Position at sprite coordinates (50, 60)
    f.vic.ioWrite(nullptr, 0xD000, 50);
    f.vic.ioWrite(nullptr, 0xD001, 60);
    // Color = white (1)
    f.vic.ioWrite(nullptr, 0xD027, 0x01);

    // Sprite pointer: screen base $0400, pointer at $07F8
    // Default VMEM=$14 → screen at $0400, sprite pointers at $07F8
    f.bus.write8(0x07F8, 0x0D); // pointer = $0D → data at $0D * 64 = $0340

    // Write solid first row of sprite data
    f.bus.write8(0x0340, 0xFF);
    f.bus.write8(0x0341, 0xFF);
    f.bus.write8(0x0342, 0xFF);

    uint32_t buf[VIC2::FRAME_W * VIC2::FRAME_H];
    f.vic.renderFrame(buf);

    // Sprite (X, Y) lands at frame (X - 24 + DISPLAY_X, Y - 50 + DISPLAY_Y)
    int fx = 50 - 24 + VIC2::DISPLAY_X, fy = 60 - 50 + VIC2::DISPLAY_Y;
    ASSERT_EQ(buf[fy * VIC2::FRAME_W + fx], (uint32_t)0xFFFFFFFF);
    ASSERT_EQ(buf[fy * VIC2::FRAME_W + fx + 23], (uint32_t)0xFFFFFFFF);
    ASSERT_NE(buf[fy * VIC2::FRAME_W + fx + 24], (uint32_t)0xFFFFFFFF);
    ASSERT_NE(buf[fy * VIC2::FRAME_W + fx - 1], (uint32_t)0xFFFFFFFF);
}

namespace {
// Sprite 0 with data at $0340, colour cyan (3); returns the frame position of its top-left pixel.
std::pair<int,int> setupSprite0(VicFixture& f, int x, int y) {
    f.vic.ioWrite(nullptr, 0xD015, 0x01);
    f.vic.ioWrite(nullptr, 0xD000, (uint8_t)x);
    f.vic.ioWrite(nullptr, 0xD010, x > 255 ? 1 : 0);
    f.vic.ioWrite(nullptr, 0xD001, (uint8_t)y);
    f.vic.ioWrite(nullptr, 0xD027, 0x03);
    f.bus.write8(0x07F8, 0x0D);
    return {x - 24 + VIC2::DISPLAY_X, y - 50 + VIC2::DISPLAY_Y};
}
uint32_t pal(VicFixture& f, int idx) {
    // Read a palette colour through the border
    f.vic.ioWrite(nullptr, 0xD020, (uint8_t)idx);
    std::vector<uint32_t> b(VIC2::FRAME_W * VIC2::FRAME_H);
    f.vic.renderFrame(b.data());
    return b[0];
}
}

// #159: multicolour sprites use pixel pairs: 01 = $D025, 10 = sprite colour, 11 = $D026
TEST_CASE(vic2_render_multicolor_sprite) {
    VicFixture f;
    uint32_t c5 = pal(f, 5), c3 = pal(f, 3), c7 = pal(f, 7);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    auto [fx, fy] = setupSprite0(f, 100, 100);
    f.vic.ioWrite(nullptr, 0xD01C, 0x01);   // sprite 0 multicolour
    f.vic.ioWrite(nullptr, 0xD025, 0x05);   // MC0 = green
    f.vic.ioWrite(nullptr, 0xD026, 0x07);   // MC1 = yellow
    f.bus.write8(0x0340, 0x1B);             // pairs 00 01 10 11

    std::vector<uint32_t> buf(VIC2::FRAME_W * VIC2::FRAME_H);
    f.vic.renderFrame(buf.data());
    uint32_t bg = buf[fy * VIC2::FRAME_W + fx - 1];
    const uint32_t want[8] = {bg, bg, c5, c5, c3, c3, c7, c7};
    for (int i = 0; i < 8; ++i)
        ASSERT_EQ(buf[fy * VIC2::FRAME_W + fx + i], want[i]);

    // The same data as a hires sprite: every set bit in the sprite colour
    f.vic.ioWrite(nullptr, 0xD01C, 0x00);
    f.vic.renderFrame(buf.data());
    ASSERT_EQ(buf[fy * VIC2::FRAME_W + fx + 3], c3);   // bit 4 of $1B set
    ASSERT_EQ(buf[fy * VIC2::FRAME_W + fx + 2], bg);   // bit 5 clear
}

// Sprites are covered by the border (it is drawn over them on the VIC-II)
TEST_CASE(vic2_sprite_clipped_by_border) {
    VicFixture f;
    uint32_t c3 = pal(f, 3);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    auto [fx, fy] = setupSprite0(f, 12, 100);          // starts 12 px left of the display
    f.bus.write8(0x0340, 0xFF); f.bus.write8(0x0341, 0xFF); f.bus.write8(0x0342, 0xFF);
    std::vector<uint32_t> buf(VIC2::FRAME_W * VIC2::FRAME_H);
    f.vic.renderFrame(buf.data());
    ASSERT_NE(buf[fy * VIC2::FRAME_W + fx], c3);       // in the border
    ASSERT_EQ(buf[fy * VIC2::FRAME_W + VIC2::DISPLAY_X], c3);
}

// $D01B: a behind-background sprite is hidden by foreground pixels only
TEST_CASE(vic2_sprite_background_priority) {
    VicFixture f;
    uint32_t c3 = pal(f, 3);
    f.vic.ioWrite(nullptr, 0xD020, 0x00);
    // Character 1 at the top-left cell: left half set (hires text, colour RAM 1)
    f.charRom[1 * 8 + 0] = 0xF0;
    f.bus.write8(0x0400, 0x01);
    f.colorRam[0] = 0x01;
    auto [fx, fy] = setupSprite0(f, 24, 50);            // exactly over that cell
    f.bus.write8(0x0340, 0xFF);
    std::vector<uint32_t> buf(VIC2::FRAME_W * VIC2::FRAME_H);

    f.vic.renderFrame(buf.data());
    ASSERT_EQ(buf[fy * VIC2::FRAME_W + fx], c3);        // in front by default
    ASSERT_EQ(buf[fy * VIC2::FRAME_W + fx + 5], c3);

    f.vic.ioWrite(nullptr, 0xD01B, 0x01);               // behind background
    f.vic.renderFrame(buf.data());
    ASSERT_NE(buf[fy * VIC2::FRAME_W + fx], c3);        // char pixel set: covered
    ASSERT_EQ(buf[fy * VIC2::FRAME_W + fx + 5], c3);    // char pixel clear: visible
}

TEST_CASE(vic2_bank_select) {
    VicFixture f;
    f.vic.setBankBase(0x4000);

    // DMA read should come from bank 1
    f.bus.write8(0x4400, 0xAA);
    ASSERT_EQ(f.vic.dmaPeek(0x0400), (uint8_t)0xAA);
}

TEST_CASE(vic2_char_rom_shadow) {
    VicFixture f;
    // In bank 0, offsets $1000-$1FFF should read from char ROM
    f.charRom[0] = 0x42;
    ASSERT_EQ(f.vic.dmaPeek(0x1000), (uint8_t)0x42);

    // In bank 1, char ROM is NOT visible
    f.vic.setBankBase(0x4000);
    f.bus.write8(0x5000, 0xBB);
    ASSERT_EQ(f.vic.dmaPeek(0x1000), (uint8_t)0xBB);
}

TEST_CASE(vic2_memory_pointers) {
    VicFixture f;
    // Default VMEM=$14 → screen=$0400, char=$1000
    f.vic.ioWrite(nullptr, 0xD018, 0x14);
    // Screen: (0x14 >> 4) * $400 = 1 * $400 = $0400 ✓
    // Char:   (0x14 >> 1 & 7) * $800 = 2 * $800 = $1000 ✓

    // Change to screen=$0800, char=$2000
    f.vic.ioWrite(nullptr, 0xD018, 0x24);
    // (0x24 >> 4) * $400 = 2 * $400 = $0800
    // (0x24 >> 1 & 7) * $800 = 2 * $800 = $1000
    // That's actually char=$1000. For char=$2000: (4 << 1) = 0x08 → VMEM = 0x28
    f.vic.ioWrite(nullptr, 0xD018, 0x28);

    uint8_t vmem;
    f.vic.ioRead(nullptr, 0xD018, &vmem);
    ASSERT_EQ(vmem, (uint8_t)0x29);                   // bit 0 isn't there: reads 1
}

TEST_CASE(vic2_device_info) {
    VicFixture f;
    f.vic.ioWrite(nullptr, 0xD015, 0x01); // enable sprite 0

    DeviceInfo info;
    f.vic.getDeviceInfo(info);

    ASSERT(info.name == "VIC-II");
    ASSERT_EQ(info.baseAddr, (uint32_t)0xD000);
    ASSERT(!info.registers.empty());
    ASSERT(!info.state.empty());
    ASSERT(!info.bitmaps.empty()); // sprite bitmaps

    // Check sprite 0 is reported as enabled
    bool found = false;
    for (auto& kv : info.state) {
        if (kv.first == "Sprite 0 Enabled" && kv.second == "yes") found = true;
    }
    ASSERT(found);
}

TEST_CASE(vic2_reset_clears_irq) {
    VicFixture f;
    f.vic.ioWrite(nullptr, 0xD01A, 0x01);
    f.vic.ioWrite(nullptr, 0xD012, 1);
    f.vic.tick(VIC2::PAL_CYCLES_PER_LINE);
    ASSERT(f.irq.m_level);

    f.vic.reset();
    ASSERT(!f.irq.m_level);

    uint8_t val;
    f.vic.ioRead(nullptr, 0xD019, &val);
    ASSERT_EQ(val & 0x0F, (uint8_t)0);
}

TEST_CASE(vic2_dimensions) {
    VIC2 vic;
    auto dims = vic.getDimensions();
    ASSERT_EQ(dims.width, VIC2::FRAME_W);
    ASSERT_EQ(dims.height, VIC2::FRAME_H);
    ASSERT_EQ(dims.displayWidth, VIC2::DISPLAY_W);
    ASSERT_EQ(dims.displayHeight, VIC2::DISPLAY_H);
}

TEST_CASE(vic2_name_and_base) {
    VIC2 vic;
    vic.setName("CustomVIC");
    ASSERT(std::string(vic.name()) == "CustomVIC");
    vic.setBaseAddr(0xD400);
    ASSERT_EQ(vic.baseAddr(), (uint32_t)0xD400);
    ASSERT_EQ(vic.addrMask(), (uint32_t)0x003F);
}

// --- Bitmap modes ---

TEST_CASE(vic2_render_standard_bitmap) {
    VicFixture f;

    // Enable bitmap mode: SCR1 BMM=1, DEN=1, RSEL=1
    f.vic.ioWrite(nullptr, 0xD011, VIC2::SCR1_BMM | VIC2::SCR1_DEN | VIC2::SCR1_RSEL | 0x03);
    // MCM=0 (standard bitmap)
    f.vic.ioWrite(nullptr, 0xD016, VIC2::SCR2_CSEL);

    // VMEM: screen at $0400, bitmap at $2000
    // screen = (V >> 4) * $400; bitmap = (V >> 1 & 7) * $800
    // For screen=$0400: V>>4 = 1; For bitmap=$2000: (V>>1&7) = 4 → V bit1-3 = 0b100 → 0x08
    // V = 0x18
    f.vic.ioWrite(nullptr, 0xD018, 0x18);

    // Screen RAM at $0400 holds color info: high nibble=fg, low nibble=bg
    // Cell (0,0): fg=white(1), bg=black(0)
    f.bus.write8(0x0400, 0x10);

    // Bitmap data at $2000: first row of cell (0,0) = all fg pixels
    f.bus.write8(0x2000, 0xFF);

    uint32_t buf[VIC2::FRAME_W * VIC2::FRAME_H];
    f.vic.renderFrame(buf);

    // First pixel of display area should be white (fg)
    int px = VIC2::DISPLAY_X;
    int py = VIC2::DISPLAY_Y;
    ASSERT_EQ(buf[py * VIC2::FRAME_W + px], (uint32_t)0xFFFFFFFF);

    // Second row of cell (0,0) = all bg pixels (0x00)
    f.bus.write8(0x2001, 0x00);
    f.vic.renderFrame(buf);
    // Row 1 of cell should be black (bg)
    ASSERT_EQ(buf[(py + 1) * VIC2::FRAME_W + px], (uint32_t)0xFF000000);
}

TEST_CASE(vic2_render_multicolor_bitmap) {
    VicFixture f;

    // BMM=1, MCM=1
    f.vic.ioWrite(nullptr, 0xD011, VIC2::SCR1_BMM | VIC2::SCR1_DEN | VIC2::SCR1_RSEL | 0x03);
    f.vic.ioWrite(nullptr, 0xD016, VIC2::SCR2_CSEL | VIC2::SCR2_MCM);

    // VMEM: screen=$0400, bitmap=$2000
    f.vic.ioWrite(nullptr, 0xD018, 0x18);

    // BGCOL0 = black (0)
    f.vic.ioWrite(nullptr, 0xD021, 0x00);

    // Screen RAM cell (0,0): high=fg1 (1=white), low=fg2 (2=red)
    f.bus.write8(0x0400, 0x12);

    // Color RAM cell (0,0): fg3 = cyan (3)
    f.colorRam[0] = 0x03;

    // Bitmap row 0: bit pairs select colors: 00=bg, 01=hi nibble, 10=lo nibble, 11=colorRam
    // Byte: 0b01_10_11_00 = 0x6C → pixels: white, red, cyan, black
    f.bus.write8(0x2000, 0x6C);

    uint32_t buf[VIC2::FRAME_W * VIC2::FRAME_H];
    f.vic.renderFrame(buf);

    int px = VIC2::DISPLAY_X;
    int py = VIC2::DISPLAY_Y;

    // MC bitmap: 2 bits per pixel, each pixel is 2 screen pixels wide
    // Pair 0 (bits 7-6 = 01): white at px+0, px+1
    ASSERT_EQ(buf[py * VIC2::FRAME_W + px], (uint32_t)0xFFFFFFFF);     // white
    ASSERT_EQ(buf[py * VIC2::FRAME_W + px + 1], (uint32_t)0xFFFFFFFF);
    // Pair 1 (bits 5-4 = 10): red at px+2, px+3
    ASSERT_EQ(buf[py * VIC2::FRAME_W + px + 2], (uint32_t)0xFF68372B); // red
    // Pair 2 (bits 3-2 = 11): cyan at px+4, px+5
    ASSERT_EQ(buf[py * VIC2::FRAME_W + px + 4], (uint32_t)0xFF70A4B2); // cyan
    // Pair 3 (bits 1-0 = 00): black at px+6, px+7
    ASSERT_EQ(buf[py * VIC2::FRAME_W + px + 6], (uint32_t)0xFF000000); // black
}

// --- Extended background color text ---

TEST_CASE(vic2_render_ecm_text) {
    VicFixture f;

    // ECM=1, BMM=0
    f.vic.ioWrite(nullptr, 0xD011, VIC2::SCR1_ECM | VIC2::SCR1_DEN | VIC2::SCR1_RSEL | 0x03);
    f.vic.ioWrite(nullptr, 0xD016, VIC2::SCR2_CSEL);

    // Set 4 background colors
    f.vic.ioWrite(nullptr, 0xD021, 0x00); // BGCOL0 = black
    f.vic.ioWrite(nullptr, 0xD022, 0x01); // BGCOL1 = white
    f.vic.ioWrite(nullptr, 0xD023, 0x02); // BGCOL2 = red
    f.vic.ioWrite(nullptr, 0xD024, 0x03); // BGCOL3 = cyan

    // Default VMEM: screen=$0400, char=$1000 (char ROM)
    f.vic.ioWrite(nullptr, 0xD018, 0x14);

    // Screen code: top 2 bits select BG color, low 6 bits = char code
    // 0xC1 = bg_sel=3 (cyan), char_code=1
    f.bus.write8(0x0400, 0xC1);

    // Char ROM: char 1, row 0 = 0x00 (all background pixels)
    f.charRom[1 * 8 + 0] = 0x00;

    // Color RAM: fg = white (1)
    f.colorRam[0] = 0x01;

    uint32_t buf[VIC2::FRAME_W * VIC2::FRAME_H];
    f.vic.renderFrame(buf);

    int px = VIC2::DISPLAY_X;
    int py = VIC2::DISPLAY_Y;
    // All bg pixels → should be BGCOL3 (cyan, index 3)
    ASSERT_EQ(buf[py * VIC2::FRAME_W + px], (uint32_t)0xFF70A4B2); // cyan
}

// --- Multicolor text mode ---

TEST_CASE(vic2_render_multicolor_text) {
    VicFixture f;

    // MCM=1, BMM=0, ECM=0
    f.vic.ioWrite(nullptr, 0xD011, VIC2::SCR1_DEN | VIC2::SCR1_RSEL | 0x03);
    f.vic.ioWrite(nullptr, 0xD016, VIC2::SCR2_CSEL | VIC2::SCR2_MCM);

    // Default VMEM: screen=$0400, char=$1000 (char ROM)
    f.vic.ioWrite(nullptr, 0xD018, 0x14);

    f.vic.ioWrite(nullptr, 0xD021, 0x00); // BGCOL0 = black
    f.vic.ioWrite(nullptr, 0xD022, 0x01); // BGCOL1 = white
    f.vic.ioWrite(nullptr, 0xD023, 0x02); // BGCOL2 = red

    // Screen code = char 1 at cell (0,0)
    f.bus.write8(0x0400, 1);

    // Color RAM nibble with bit 3 set → enables MC for this cell
    // Low 3 bits = color index for pair 11
    f.colorRam[0] = 0x0B; // bit3=1, color=3 (cyan)

    // Char ROM: char 1, row 0 = 0b01_10_11_00 = 0x6C
    // Pair 0=01 → BGCOL1(white), Pair 1=10 → BGCOL2(red), Pair 2=11 → colorRam(cyan), Pair 3=00 → BGCOL0(black)
    f.charRom[1 * 8 + 0] = 0x6C;

    uint32_t buf[VIC2::FRAME_W * VIC2::FRAME_H];
    f.vic.renderFrame(buf);

    int px = VIC2::DISPLAY_X;
    int py = VIC2::DISPLAY_Y;

    // MC text: 2 bits → double-wide pixels
    ASSERT_EQ(buf[py * VIC2::FRAME_W + px], (uint32_t)0xFFFFFFFF);     // white (pair 01)
    ASSERT_EQ(buf[py * VIC2::FRAME_W + px + 1], (uint32_t)0xFFFFFFFF);
    ASSERT_EQ(buf[py * VIC2::FRAME_W + px + 2], (uint32_t)0xFF68372B); // red (pair 10)
    ASSERT_EQ(buf[py * VIC2::FRAME_W + px + 4], (uint32_t)0xFF70A4B2); // cyan (pair 11)
    ASSERT_EQ(buf[py * VIC2::FRAME_W + px + 6], (uint32_t)0xFF000000); // black (pair 00)
}

// --- DMA-based character fetch (non-char-ROM address) ---

TEST_CASE(vic2_render_text_dma_chars) {
    VicFixture f;

    // Standard text, but place char data in RAM instead of char ROM shadow
    // Bank 1 ($4000) — char ROM is NOT visible here
    f.vic.setBankBase(0x4000);

    // VMEM: screen at offset $0400 → $4400, char at offset $0000 → $4000
    // V = (1 << 4) | (0 << 1) = 0x10
    f.vic.ioWrite(nullptr, 0xD018, 0x10);
    f.vic.ioWrite(nullptr, 0xD011, VIC2::SCR1_DEN | VIC2::SCR1_RSEL | 0x03);
    f.vic.ioWrite(nullptr, 0xD016, VIC2::SCR2_CSEL);

    // Screen RAM at $4400: char code 2
    f.bus.write8(0x4400, 2);

    // Character data in RAM at $4000 + 2*8 = $4010
    f.bus.write8(0x4010, 0xFF); // row 0: all foreground

    // Color RAM: fg = white (1)
    f.colorRam[0] = 0x01;

    uint32_t buf[VIC2::FRAME_W * VIC2::FRAME_H];
    f.vic.renderFrame(buf);

    int px = VIC2::DISPLAY_X;
    int py = VIC2::DISPLAY_Y;
    ASSERT_EQ(buf[py * VIC2::FRAME_W + px], (uint32_t)0xFFFFFFFF); // white fg from RAM chars
}

// --- Sprite Y expansion row duplication ---

TEST_CASE(vic2_sprite_y_expansion) {
    VicFixture f;

    // Enable sprite 0, Y-expanded
    f.vic.ioWrite(nullptr, 0xD015, 0x01); // SPENA
    f.vic.ioWrite(nullptr, 0xD017, 0x01); // YXPAND sprite 0
    f.vic.ioWrite(nullptr, 0xD000, 50);   // SP0X
    f.vic.ioWrite(nullptr, 0xD001, 60);   // SP0Y
    f.vic.ioWrite(nullptr, 0xD027, 0x01); // SP0COL = white

    // Sprite pointer at default screen base + $3F8
    f.bus.write8(0x07F8, 0x0D); // data at $0340

    // First row of sprite data: all pixels set
    f.bus.write8(0x0340, 0xFF);
    f.bus.write8(0x0341, 0xFF);
    f.bus.write8(0x0342, 0xFF);

    uint32_t buf[VIC2::FRAME_W * VIC2::FRAME_H];
    f.vic.renderFrame(buf);

    // Y-expanded: row 0 of sprite data covers two frame lines
    int fx = 50 - 24 + VIC2::DISPLAY_X, fy = 60 - 50 + VIC2::DISPLAY_Y;
    ASSERT_EQ(buf[fy * VIC2::FRAME_W + fx], (uint32_t)0xFFFFFFFF);
    ASSERT_EQ(buf[(fy + 1) * VIC2::FRAME_W + fx], (uint32_t)0xFFFFFFFF); // duplicated row

    // Sprite row 1 (frame lines fy+2, fy+3) should NOT be white (data is 0)
    ASSERT_NE(buf[(fy + 2) * VIC2::FRAME_W + fx], (uint32_t)0xFFFFFFFF);
}

// --- Logger callback ---

TEST_CASE(vic2_log_callback) {
    VicFixture f;

    int logCount = 0;
    f.vic.setLogger(&logCount, [](void* ctx, int level, const char* msg) {
        (*(int*)ctx)++;
    });

    f.vic.log(0, "test message");
    ASSERT_EQ(logCount, 1);
}

// --- IVideoInspect (#28) ---

TEST_CASE(vic2_inspect_sprites_and_charset) {
    VicFixture f;
    IVideoInspect* insp = &f.vic;
    ASSERT_EQ(insp->paletteSize(), 16);
    ASSERT_EQ(insp->spriteCount(), 8);

    // Bank 0, screen at $0400 (VMEM $15 default), sprite 2 pointer $0400+$3FA = $80 -> $2000
    f.vic.ioWrite(nullptr, 0xD018, 0x14);
    f.bus.write8(0x07FA, 0x80);
    f.vic.ioWrite(nullptr, 0xD015, 0x04);
    f.vic.ioWrite(nullptr, 0xD01C, 0x04);
    f.vic.ioWrite(nullptr, 0xD029, 0x07);
    f.vic.ioWrite(nullptr, 0xD025, 0x02);
    f.vic.ioWrite(nullptr, 0xD026, 0x03);
    IVideoInspect::SpriteInfo si;
    ASSERT(insp->spriteInfo(2, si));
    ASSERT(si.enabled);
    ASSERT(si.multicolor);
    ASSERT_EQ(si.dataAddr, 0x2000u);
    ASSERT_EQ(si.color, (uint8_t)7);
    ASSERT_EQ(si.mc0, (uint8_t)2);
    ASSERT_EQ(si.mc1, (uint8_t)3);
    ASSERT(!insp->spriteInfo(8, si));

    // Bank 1 ($4000): pointer and data addresses include the bank
    f.vic.setBankBase(0x4000);
    f.bus.write8(0x47FA, 0x10);
    ASSERT(insp->spriteInfo(2, si));
    ASSERT_EQ(si.dataAddr, 0x4400u);

    // Charset base from $D018 bits 3-1 ($14 -> $1000), multicolour from $D016
    f.vic.setBankBase(0x0000);
    f.vic.ioWrite(nullptr, 0xD016, 0x18);
    IVideoInspect::CharsetInfo ci;
    ASSERT(insp->charsetInfo(ci));
    ASSERT_EQ(ci.addr, 0x1000u);
    ASSERT(ci.multicolor);

    // peekVideo sees the character ROM at $1000 in bank 0, RAM elsewhere
    f.charRom[0x0008] = 0x5A;
    f.bus.write8(0x1008, 0x11);
    f.bus.write8(0x5008, 0x22);
    ASSERT_EQ(insp->peekVideo(0x1008), (uint8_t)0x5A);
    ASSERT_EQ(insp->peekVideo(0x9008), (uint8_t)0x5A);
    ASSERT_EQ(insp->peekVideo(0x5008), (uint8_t)0x22);
}

TEST_CASE(video_output_rgba_bytes) {
    // 0xAARRGGBB words become R,G,B,A bytes for PNG export
    const uint32_t px[2] = {0xFF352879u, 0x80112233u};
    auto bytes = IVideoOutput::toRgbaBytes(px, 2);
    ASSERT_EQ(bytes.size(), (size_t)8);
    ASSERT_EQ(bytes[0], (uint8_t)0x35);
    ASSERT_EQ(bytes[1], (uint8_t)0x28);
    ASSERT_EQ(bytes[2], (uint8_t)0x79);
    ASSERT_EQ(bytes[3], (uint8_t)0xFF);
    ASSERT_EQ(bytes[4], (uint8_t)0x11);
    ASSERT_EQ(bytes[7], (uint8_t)0x80);
}

// --- Sprite collisions (VICE's sprite sequencer) ---

namespace {
// Sprite n at (x, y) showing one pixel (bit 7 of its first byte), data at $2000
void oneDotSprite(VicFixture& f, int n, int x, int y) {
    f.bus.write8(0x07F8 + n, 0x80);
    f.bus.write8(0x2000, 0x80);
    f.vic.ioWrite(nullptr, 0xD000 + 2 * n, (uint8_t)(x & 0xFF));
    uint8_t msb = 0;
    f.vic.ioRead(nullptr, 0xD010, &msb);
    f.vic.ioWrite(nullptr, 0xD010, (uint8_t)((x & 0x100) ? (msb | (1 << n)) : (msb & ~(1 << n))));
    f.vic.ioWrite(nullptr, 0xD001 + 2 * n, (uint8_t)y);
}
void runFrame(VicFixture& f) { f.vic.tick((uint64_t)VIC2::PAL_CYCLES_PER_LINE * 312); }
} // namespace

TEST_CASE(vic2_sprite_sprite_collision) {
    VicFixture f;
    oneDotSprite(f, 0, 100, 100);
    oneDotSprite(f, 1, 100, 100);
    f.vic.ioWrite(nullptr, 0xD01A, 0x04);             // sprite-sprite IRQ
    f.vic.ioWrite(nullptr, 0xD015, 0x03);
    runFrame(f);
    uint8_t v;
    f.vic.ioRead(nullptr, 0xD019, &v);
    ASSERT(v & 0x04);
    ASSERT(f.irq.m_level);
    f.vic.ioRead(nullptr, 0xD01E, &v);
    ASSERT_EQ(v, (uint8_t)0x03);
    f.vic.ioRead(nullptr, 0xD01E, &v);                // cleared a cycle after the read
    ASSERT_EQ(v, (uint8_t)0x03);
    f.vic.tick(2);
    f.vic.ioRead(nullptr, 0xD01E, &v);
    ASSERT_EQ(v, (uint8_t)0x00);
    // One pixel apart: no collision
    oneDotSprite(f, 1, 101, 100);
    runFrame(f);
    f.vic.ioRead(nullptr, 0xD01E, &v);
    ASSERT_EQ(v, (uint8_t)0x00);
}

// A $D01E read clears it only after the next cycle's pixels (#343, VICE
// testprogs VICII/spritevssprite): a collision just after the read is lost,
// one later than that is kept
TEST_CASE(vic2_collision_clear_delay) {
    for (int gap : {0, 1}) {
        VicFixture f;
        oneDotSprite(f, 0, 100, 100);
        oneDotSprite(f, 1, 100, 100);
        f.vic.ioWrite(nullptr, 0xD015, 0x03);
        runFrame(f);                                  // a collision latched
        // To the sprites' first line (101), `gap` cycles before the one
        // drawing their pixel, read; a line later, read again
        int c = 13 + (100 - 0) / 8;                   // PAL: X 0 in cycle 13
        while (!(f.vic.rasterLine() == 101 && f.vic.rasterCycle() == c - gap)) f.vic.tick(1);
        uint8_t v;
        f.vic.ioRead(nullptr, 0xD01E, &v);
        ASSERT_EQ(v, (uint8_t)0x03);
        f.vic.tick((uint64_t)VIC2::PAL_CYCLES_PER_LINE);
        f.vic.ioRead(nullptr, 0xD01E, &v);
        ASSERT_EQ(v, gap == 0 ? (uint8_t)0x00 : (uint8_t)0x03);   // an immediate clear kept both
    }
}

// PAL puts out no X from $1F8 to $1FF: a sprite there never starts
TEST_CASE(vic2_sprite_gap_pal) {
    VicFixture f;
    oneDotSprite(f, 0, 0x1F8, 100);
    oneDotSprite(f, 1, 0x1F8, 100);
    f.vic.ioWrite(nullptr, 0xD015, 0x03);
    runFrame(f);
    uint8_t v;
    f.vic.ioRead(nullptr, 0xD01E, &v);
    ASSERT_EQ(v, (uint8_t)0x00);
    oneDotSprite(f, 0, 0x1F7, 100);
    oneDotSprite(f, 1, 0x1F7, 100);
    runFrame(f);
    f.vic.ioRead(nullptr, 0xD01E, &v);
    ASSERT_EQ(v, (uint8_t)0x03);
}

// A sprite pixel on a character's foreground pixel: text row 0 starts on
// line $33 (YSCROLL 3), its first pixel at X 24
TEST_CASE(vic2_sprite_background_collision) {
    VicFixture f;
    f.charRom[0] = 0x80;                               // screen code 0, row 0: leftmost pixel
    oneDotSprite(f, 0, 24, 0x32);                      // shown from line $33
    f.vic.ioWrite(nullptr, 0xD015, 0x01);
    runFrame(f);
    runFrame(f);                                       // DEN seen on line $30
    uint8_t v;
    f.vic.ioRead(nullptr, 0xD01F, &v);
    ASSERT_EQ(v, (uint8_t)0x01);
    oneDotSprite(f, 0, 25, 0x32);
    f.vic.ioRead(nullptr, 0xD01F, &v);
    runFrame(f);
    f.vic.ioRead(nullptr, 0xD01F, &v);
    ASSERT_EQ(v, (uint8_t)0x00);
}

// "decode": the C64 decodes the VIC-II through $D000-$D3FF, its 64 registers
// repeating (testprogs GEO-RAM/newtest-auto reads $D0FE as $FF)
TEST_CASE(vic2_decode_window) {
    VicFixture f;
    uint8_t v = 0;
    ASSERT(!f.vic.ioRead(nullptr, 0xD0FE, &v));          // not without the option
    std::string err;
    ASSERT(f.vic.setOption("decode", "0x3FF", err));
    ASSERT(f.vic.ioRead(nullptr, 0xD0FE, &v));
    ASSERT_EQ(v, (uint8_t)0xFF);                         // unused register $3E
    ASSERT(f.vic.ioWrite(nullptr, 0xD360, 0x02));        // $D020 through a mirror
    f.vic.ioRead(nullptr, 0xD020, &v);
    ASSERT_EQ(v, (uint8_t)0xF2);
    ASSERT(!f.vic.ioRead(nullptr, 0xD400, &v));          // the SID's
    ASSERT(!f.vic.setOption("decode", "0x100", err));
}

// Bits that aren't there read 1 (VICE vicii-mem.c): $D016 bits 6-7, $D018
// bit 0, $D019 bits 4-6, $D01A bits 4-7
TEST_CASE(vic2_unused_bits_read_one) {
    VicFixture f;
    uint8_t v;
    f.vic.ioWrite(nullptr, 0xD016, 0x08); f.vic.ioRead(nullptr, 0xD016, &v); ASSERT_EQ(v, (uint8_t)0xC8);
    f.vic.ioWrite(nullptr, 0xD018, 0x14); f.vic.ioRead(nullptr, 0xD018, &v); ASSERT_EQ(v, (uint8_t)0x15);
    f.vic.ioWrite(nullptr, 0xD019, 0x0F); f.vic.ioRead(nullptr, 0xD019, &v); ASSERT_EQ(v, (uint8_t)0x70);
    f.vic.ioWrite(nullptr, 0xD01A, 0x00); f.vic.ioRead(nullptr, 0xD01A, &v); ASSERT_EQ(v, (uint8_t)0xF0);
}

// The light pen (the C64: CIA1 PB4): the line falling triggers a cycle later,
// latching $D013/$D014 and the IRQ flag, once a frame (testprogs VICII/lplatency)
TEST_CASE(vic2_light_pen) {
    VicFixture f;
    uint8_t v;
    f.vic.ioWrite(nullptr, 0xD01A, 0x08);                 // light pen IRQ on
    f.vic.tick(VIC2::PAL_CYCLES_PER_LINE * 100 + 20);     // line 100, cycle 20
    f.vic.setLightPen(true);
    f.vic.ioRead(nullptr, 0xD019, &v);
    ASSERT_EQ(v & 0x08, 0);                               // not yet
    f.vic.tick(1);
    f.vic.ioRead(nullptr, 0xD019, &v);
    ASSERT_EQ(v, (uint8_t)0xF8);                          // flag, IRQ, unused bits
    ASSERT(f.irq.m_level);
    f.vic.ioRead(nullptr, 0xD014, &v);
    ASSERT_EQ(v, (uint8_t)100);
    f.vic.ioWrite(nullptr, 0xD019, 0x08);
    f.vic.setLightPen(false);
    f.vic.setLightPen(true);                              // again this frame: nothing
    f.vic.tick(2);
    f.vic.ioRead(nullptr, 0xD019, &v);
    ASSERT_EQ(v & 0x08, 0);
}

// Sprite DMA as VICE's state machine (#342): it starts in cycle 55/56 of the
// line whose low byte is Y, runs its 21 lines whatever Y does after, ends at
// MCBASE 63 in cycle 16, and can start again at once; disabling the sprite
// doesn't stop it (testprogs VICII/spriterestart, fuxxortest ef2-inst2)
TEST_CASE(vic2_sprite_dma_state_machine) {
    VicFixture f;
    const int L = VIC2::PAL_CYCLES_PER_LINE;
    auto at = [&](int line, int cycle) { f.vic.tick((uint64_t)(line * L + cycle) - f.vic.cyclesRun()); };
    f.vic.ioWrite(nullptr, 0xD001, 100);
    f.vic.ioWrite(nullptr, 0xD015, 0x01);
    at(100, 50);
    ASSERT(f.vic.baAt(100, 54));                       // foreseen: the check is to come
    at(100, 60);
    f.vic.ioWrite(nullptr, 0xD001, 50);                // Y moves away: DMA runs on
    at(110, 50);
    ASSERT(f.vic.baAt(110, 54));
    at(120, 50);
    ASSERT(f.vic.baAt(120, 54));                       // the 21st line's fetches
    at(121, 20);
    ASSERT(!f.vic.baAt(121, 54));                      // MCBASE 63 in cycle 16: off
    f.vic.ioWrite(nullptr, 0xD001, 121);               // and on again in this line
    ASSERT(f.vic.baAt(121, 54));
    at(125, 20);
    f.vic.ioWrite(nullptr, 0xD015, 0x00);              // disabled: DMA runs on
    at(126, 20);
    ASSERT(f.vic.baAt(126, 54));
    at(142, 20);
    ASSERT(!f.vic.baAt(142, 54));
}

// The Y-expansion flip-flop: an expanded sprite's MCBASE moves every other
// line, so its DMA lasts 42 lines
TEST_CASE(vic2_sprite_dma_y_expanded) {
    VicFixture f;
    const int L = VIC2::PAL_CYCLES_PER_LINE;
    auto at = [&](int line, int cycle) { f.vic.tick((uint64_t)(line * L + cycle) - f.vic.cyclesRun()); };
    f.vic.ioWrite(nullptr, 0xD001, 100);
    f.vic.ioWrite(nullptr, 0xD017, 0x01);
    f.vic.ioWrite(nullptr, 0xD015, 0x01);
    at(141, 50);
    ASSERT(f.vic.baAt(141, 54));
    at(142, 20);
    ASSERT(!f.vic.baAt(142, 54));
}

// --- Scrolling and the 24-row / 38-column window ---

namespace {
// Character 1 solid, at screen position 0 only; the rest blank
struct ScrollFixture : VicFixture {
    std::vector<uint32_t> buf = std::vector<uint32_t>((size_t)VIC2::FRAME_W * VIC2::FRAME_H);
    ScrollFixture() {
        for (int i = 8; i < 16; ++i) charRom[i] = 0xFF;
        bus.write8(0x0400, 1);
        colorRam[0] = 1;                                     // white
        vic.ioWrite(nullptr, 0xD020, 0x00);
        vic.ioWrite(nullptr, 0xD021, 0x06);
    }
    uint32_t at(int x, int y) { vic.renderFrame(buf.data()); return buf[(size_t)y * VIC2::FRAME_W + x]; }
};
constexpr int X0 = VIC2::DISPLAY_X, Y0 = VIC2::DISPLAY_Y;
} // namespace

// YSCROLL 3 puts the first row at the window's top; each step moves it a line
TEST_CASE(vic2_render_yscroll) {
    ScrollFixture f;
    const uint32_t white = f.vic.paletteColor(1), blue = f.vic.paletteColor(6);
    f.vic.ioWrite(nullptr, 0xD011, 0x1B);                    // YSCROLL 3
    ASSERT_EQ(f.at(X0, Y0), white);
    ASSERT_EQ(f.at(X0, Y0 + 8), blue);
    f.vic.ioWrite(nullptr, 0xD011, 0x1D);                    // YSCROLL 5: two lines down
    ASSERT_EQ(f.at(X0, Y0), blue);                           // uncovered: background
    ASSERT_EQ(f.at(X0, Y0 + 2), white);
    ASSERT_EQ(f.at(X0, Y0 + 9), white);
    ASSERT_EQ(f.at(X0, Y0 + 10), blue);
}

// XSCROLL moves the cells right; the pixels it uncovers are background
TEST_CASE(vic2_render_xscroll) {
    ScrollFixture f;
    const uint32_t white = f.vic.paletteColor(1), blue = f.vic.paletteColor(6);
    f.vic.ioWrite(nullptr, 0xD016, 0x0B);                    // CSEL, XSCROLL 3
    ASSERT_EQ(f.at(X0, Y0), blue);
    ASSERT_EQ(f.at(X0 + 2, Y0), blue);
    ASSERT_EQ(f.at(X0 + 3, Y0), white);
    ASSERT_EQ(f.at(X0 + 10, Y0), white);
    ASSERT_EQ(f.at(X0 + 11, Y0), blue);
}

// RSEL/CSEL clear: the border covers 4 lines top and bottom and 7 pixels
// left, 9 right
TEST_CASE(vic2_render_24_rows_38_columns) {
    ScrollFixture f;
    const uint32_t black = f.vic.paletteColor(0), blue = f.vic.paletteColor(6);
    f.vic.ioWrite(nullptr, 0xD011, 0x13);                    // 24 rows
    f.vic.ioWrite(nullptr, 0xD016, 0x00);                    // 38 columns
    ASSERT_EQ(f.at(X0 + 10, Y0 + 3), black);
    ASSERT_EQ(f.at(X0 + 7, Y0 + 4), f.vic.paletteColor(1));    // character 0, inside
    ASSERT_EQ(f.at(X0 + 6, Y0 + 5), black);
    ASSERT_EQ(f.at(X0 + 100, VIC2::DISPLAY_Y + VIC2::DISPLAY_H - 5), blue);
    ASSERT_EQ(f.at(X0 + 100, VIC2::DISPLAY_Y + VIC2::DISPLAY_H - 4), black);
    ASSERT_EQ(f.at(X0 + VIC2::DISPLAY_W - 10, Y0 + 100), blue);
    ASSERT_EQ(f.at(X0 + VIC2::DISPLAY_W - 9, Y0 + 100), black);
}

// What drew each pixel (#467)
TEST_CASE(vic2_pixel_source_bitmap_and_sprite) {
    VicFixture f;
    using PS = IVideoInspect::PixelSource;
    f.vic.ioWrite(nullptr, 0xD011, 0x3B);           // bitmap, 25 rows
    f.vic.ioWrite(nullptr, 0xD016, 0x18);           // multicolour, 40 columns
    f.vic.ioWrite(nullptr, 0xD018, 0x18);           // screen $0400, bitmap $2000
    f.bus.write8(0x0401, 0x5A);                     // cell 1: 01 = 5, 10 = $A
    f.bus.write8(0x2008, 0x60);                     // 01 10 00 00
    f.vic.ioWrite(nullptr, 0xD015, 0x01);
    f.vic.ioWrite(nullptr, 0xD000, 100);
    f.vic.ioWrite(nullptr, 0xD001, 100);
    f.vic.ioWrite(nullptr, 0xD027, 3);
    f.bus.write8(0x07F8, 0x0D);                     // $0340
    f.bus.write8(0x0341, 0x01);                     // the 16th pixel of row 0

    std::vector<uint32_t> buf((size_t)VIC2::FRAME_W * VIC2::FRAME_H);
    PS s;
    f.vic.renderFrame(buf.data());
    ASSERT(!f.vic.pixelSource(VIC2::DISPLAY_X, VIC2::DISPLAY_Y, s));
    f.vic.setPixelSourceTracking(true);
    f.vic.renderFrame(buf.data());

    const int x = VIC2::DISPLAY_X + 8, y = VIC2::DISPLAY_Y;
    ASSERT(f.vic.pixelSource(x, y, s));
    ASSERT_EQ(s.kind, PS::BITMAP);
    ASSERT_EQ(s.mode, PS::MULTICOLOR);
    ASSERT_EQ(s.screenAddr, 0x0401u);
    ASSERT_EQ(s.dataAddr, 0x2008u);
    ASSERT_EQ(s.bit, 6);
    ASSERT_EQ(s.color, 5);
    ASSERT(f.vic.pixelSource(x + 2, y, s));
    ASSERT_EQ(s.color, 0x0A);
    ASSERT_EQ(s.bit, 4);

    const int sx = VIC2::DISPLAY_X + 100 - 24 + 15, sy = VIC2::DISPLAY_Y + 100 - 50;
    ASSERT(f.vic.pixelSource(sx, sy, s));
    ASSERT_EQ(s.kind, PS::SPRITE);
    ASSERT_EQ(s.sprite, 0);
    ASSERT_EQ(s.dataAddr, 0x0341u);
    ASSERT_EQ(s.bit, 0);
    ASSERT_EQ(s.color, 3);
    ASSERT(f.vic.pixelSource(0, 0, s));
    ASSERT_EQ(s.kind, PS::BORDER);
}

// The invalid modes (ECM with MCM, BMM or both: VIC-II article 3.7.3) put
// out black, the border and sprites aside; the graphics still decode, so
// their foreground covers a sprite behind it
TEST_CASE(vic2_invalid_modes_draw_black) {
    for (uint8_t mode : {(uint8_t)0x50, (uint8_t)0x60, (uint8_t)0x70}) {   // ECM|MCM, ECM|BMM, ECM|BMM|MCM
        VicFixture f;
        const uint32_t black = pal(f, 0), c3 = pal(f, 3), cE = pal(f, 0x0E);
        f.vic.ioWrite(nullptr, 0xD020, 0x0E);
        for (int i = 0; i < 1000; ++i) { f.bus.write8(0x0400 + i, 0x41); f.colorRam[i] = 0x0F; }   // ECM bg 1, colours
        for (int i = 0; i < 8; ++i) f.charRom[1 * 8 + i] = 0xF0;
        for (int i = 0; i < 8000; ++i) f.bus.write8(0x2000 + i, 0xF0);
        f.vic.ioWrite(nullptr, 0xD018, 0x18);              // bitmap at $2000 (text: glyphs from RAM $2000 too)
        f.vic.ioWrite(nullptr, 0xD021, 0x06);
        f.vic.ioWrite(nullptr, 0xD022, 0x02);
        f.vic.ioWrite(nullptr, 0xD023, 0x05);
        f.vic.ioWrite(nullptr, 0xD024, 0x07);
        f.vic.ioWrite(nullptr, 0xD011, (uint8_t)(0x1B | (mode & 0x60)));
        f.vic.ioWrite(nullptr, 0xD016, (uint8_t)(0x08 | (mode & 0x10)));
        auto [fx, fy] = setupSprite0(f, 24 + 80, 50 + 40);
        f.bus.write8(0x0340, 0xFF);
        f.vic.ioWrite(nullptr, 0xD01B, 0x01);              // behind the background
        std::vector<uint32_t> buf(VIC2::FRAME_W * VIC2::FRAME_H);
        f.vic.renderFrame(buf.data());
        for (int y = VIC2::DISPLAY_Y; y < VIC2::DISPLAY_Y + 200; y += 7)
            for (int x = VIC2::DISPLAY_X; x < VIC2::DISPLAY_X + 320; x += 3)
                if (y != fy) ASSERT_EQ(buf[(size_t)y * VIC2::FRAME_W + x], black);
        ASSERT_EQ(buf[0], cE);                             // the border keeps its colour
        // the glyph's left half is foreground (hires 1s, multicolour 11 pairs): it covers the sprite
        ASSERT_EQ(buf[(size_t)fy * VIC2::FRAME_W + fx], black);
        ASSERT_EQ(buf[(size_t)fy * VIC2::FRAME_W + fx + 5], c3);   // background: the sprite shows
    }
}

// ECM holds address lines 9 and 10 low in bitmap mode too: cell 64 (offset
// $200) reads cell 0's bitmap, for the picture and for collisions
TEST_CASE(vic2_ecm_bitmap_address_lines) {
    for (bool ecm : {false, true}) {
        VicFixture f;
        f.bus.write8(0x2000, 0x80);                        // cell 0, row 0: leftmost pixel
        f.bus.write8(0x2200, 0x00);                        // cell 64 (row 1, column 24)
        f.vic.ioWrite(nullptr, 0xD018, 0x18);
        f.vic.ioWrite(nullptr, 0xD011, (uint8_t)(0x3B | (ecm ? 0x40 : 0)));
        oneDotSprite(f, 0, 24 + 24 * 8, 0x32 + 8);          // cell 64's first pixel, from line $3B
        f.vic.ioWrite(nullptr, 0xD015, 0x01);
        runFrame(f);
        runFrame(f);
        uint8_t v;
        f.vic.ioRead(nullptr, 0xD01F, &v);
        ASSERT_EQ(v, (uint8_t)(ecm ? 0x01 : 0x00));
    }
}
