/* mega65_rrb_screen.c: a VIC-IV CHR16 / raster rewrite buffer test screen
 * (#467), to compare mmsim's picture with xemu's or a real MEGA65's.
 *
 * Rows: 0 arrows in 16 colours; 1 horizontal / vertical / both flips and
 * trims; 2 reverse, bold, underline, bold + reverse (ATTR); 3-5 balls over
 * a checker layer (transparent GOTOX, Y offset 0-2); 6 a row mask; 7 NCM
 * and NCM flipped; 8 a GOTOX back to 0, a cell, then $FFFF, which ends the
 * row (viciv.vhdl short_line), so only pixels 0-7 show and the rest is the
 * screen colour; xemu ignores $FFFF. Colours 0-15 only, so palettes don't differ.
 *
 * Build with cc45 (../m65compiler):
 *   bin/cc45 -O2 -c mega65_rrb_screen.c -o s.o45
 *   bin/ln45 -basic -o s.prg lib/build/crt0.o45 s.o45 lib/build/c45.lib
 * mmsim:  printf 'run 60000000\nload s.prg\ntype RUN\\n\nrun 20000000\nscreenshot m.png\nquit\n' | bin/mmemu-cli -m mega65 --speed max
 * xemu:   timeout -s INT 12 xemu-xmega65 -headless -sleepless -prgmode 65 -prg s.prg -screenshot x.png
 * xemu's picture is the physical 800 pixels: mmsim's x + 16, y + 32.
 */
#include <dma.h>

#define REG(a) (*(volatile unsigned char *)(a))
#define CELLS 48
#define STEP (CELLS * 2)
#define SCREEN 0x8000UL
#define CHARS 0xA000UL
#define COLOUR 0xFF80000UL

static unsigned char scr[STEP], col[STEP], buf[64];

static void cell(unsigned char n, unsigned int glyph, unsigned char hi, unsigned char c0, unsigned char c1) {
    scr[n * 2] = glyph & 0xFF;
    scr[n * 2 + 1] = (unsigned char)((glyph >> 8) & 0x1F) | hi;
    col[n * 2] = c0;
    col[n * 2 + 1] = c1;
}
static void gotox(unsigned char n, unsigned int x, unsigned char hi, unsigned char c0, unsigned char c1) {
    scr[n * 2] = x & 0xFF;
    scr[n * 2 + 1] = (unsigned char)((x >> 8) & 0x03) | hi;
    col[n * 2] = c0 | 0x10;
    col[n * 2 + 1] = c1;
}
static void blank(void) {
    unsigned char i;
    for (i = 0; i < CELLS; ++i) cell(i, 0, 0, 0, 1);
}
static void row(unsigned char r) {
    dma_copy_far(SCREEN + (unsigned long)r * STEP, (unsigned long)(unsigned int)scr, STEP);
    dma_copy_far(COLOUR + (unsigned long)r * STEP, (unsigned long)(unsigned int)col, STEP);
}
static void glyph8(unsigned int n, const unsigned char *rows) {
    dma_copy_far(CHARS + (unsigned long)n * 8, (unsigned long)(unsigned int)rows, 8);
}

static const unsigned char g_checker[8] = {0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55};
static const unsigned char g_solid[8]   = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static const unsigned char g_left[8]    = {0xF0, 0xF0, 0xF0, 0xF0, 0xF0, 0xF0, 0xF0, 0xF0};
static const unsigned char g_arrow[8]   = {0x80, 0xC0, 0xE0, 0xF0, 0xF8, 0xFC, 0xFE, 0x01};
static const unsigned char g_zero[8]    = {0, 0, 0, 0, 0, 0, 0, 0};

int main(void) {
    unsigned char i, x, y;

    /* Glyphs: mono at CHARS + n * 8, full colour at n * 64 */
    glyph8(0, g_zero);
    glyph8(1, g_checker);
    glyph8(2, g_solid);
    glyph8(3, g_left);
    glyph8(4, g_arrow);
    for (y = 0; y < 8; ++y)                       /* $2C0: a ramp, 0 transparent */
        for (x = 0; x < 8; ++x) buf[y * 8 + x] = (x + y) & 15;
    dma_copy_far(0x2C0UL * 64, (unsigned long)(unsigned int)buf, 64);
    for (y = 0; y < 8; ++y)                       /* $2C1: a ball, corners clear */
        for (x = 0; x < 8; ++x) {
            signed char dx = (signed char)(2 * x) - 7, dy = (signed char)(2 * y) - 7;
            buf[y * 8 + x] = (dx * dx + dy * dy <= 52) ? (y < 3 ? 1 : 7) : 0;
        }
    dma_copy_far(0x2C1UL * 64, (unsigned long)(unsigned int)buf, 64);
    for (y = 0; y < 8; ++y)                       /* $2C2: nibbles 1..15 */
        for (x = 0; x < 8; ++x) buf[y * 8 + x] = (unsigned char)(((2 * x + 2 + y) & 15) << 4) | ((2 * x + 1 + y) & 15);
    dma_copy_far(0x2C2UL * 64, (unsigned long)(unsigned int)buf, 64);

    /* Row 0: arrows in 16 colours */
    blank();
    for (i = 0; i < 40; ++i) cell(i, 4, 0, 0, i & 15);
    gotox(40, 320, 0, 0, 0);
    row(0);
    /* Row 1: flips and trims */
    blank();
    for (i = 0; i < 10; ++i) cell(i, 4, 0, 0x40, 3);
    for (i = 10; i < 20; ++i) cell(i, 4, 0, 0x80, 5);
    for (i = 20; i < 30; ++i) cell(i, 4, 0, 0xC0, 7);
    for (i = 30; i < 40; ++i) cell(i, 2, (unsigned char)((i & 7) << 5), 0, (i & 1) ? 2 : 13);
    gotox(40, 320, 0, 0, 0);
    row(1);
    /* Row 2: VIC-III attributes */
    blank();
    for (i = 0; i < 10; ++i) cell(i, 3, 0, 0, 0x20 | 1);
    for (i = 10; i < 20; ++i) cell(i, 3, 0, 0, 0x40 | 3);
    for (i = 20; i < 30; ++i) cell(i, 1, 0, 0, 0x80 | 7);
    for (i = 30; i < 40; ++i) cell(i, 3, 0, 0, 0x60 | 4);
    gotox(40, 320, 0, 0, 0);
    row(2);
    /* Rows 3-5: a checker layer, then balls over it (transparent GOTOX) */
    for (y = 3; y <= 5; ++y) {
        blank();
        for (i = 0; i < 40; ++i) cell(i, 1, 0, 0, 5);
        gotox(40, 100 + 30 * (y - 3), (unsigned char)((y - 3) << 5), 0x80, 0);   /* Y offset 0..2 */
        cell(41, 0x2C1, 0, 0, 1);
        cell(42, 0x2C0, 0, 0, 1);
        gotox(43, 320, 0, 0, 0);
        row(y);
    }
    /* Row 6: row mask */
    blank();
    for (i = 0; i < 40; ++i) cell(i, 1, 0, 0, 5);
    gotox(40, 200, 0, 0x88, 0x55);
    cell(41, 2, 0, 0, 2);
    cell(42, 2, 0, 0, 2);
    gotox(43, 320, 0, 0, 0);
    row(6);
    /* Row 7: NCM, then flipped */
    blank();
    for (i = 0; i < 10; ++i) cell(i, 0x2C2, 0, 0x08, 0x00);
    for (i = 10; i < 20; ++i) cell(i, 0x2C2, 0, 0x48, 0x00);
    gotox(20, 320, 0, 0, 0);
    row(7);
    /* Row 8: $FFFF ends the row after the overlay: the line stops at pixel 7 */
    blank();
    for (i = 0; i < 4; ++i) cell(i, 2, 0, 0, 7);
    gotox(4, 0, 0, 0, 0);
    cell(5, 3, 0, 0, 2);
    cell(6, 0xFFFF, 0xFF, 0, 0);
    scr[13] = 0xFF;
    row(8);
    /* The rest blank */
    blank();
    gotox(0, 320, 0, 0, 0);
    for (y = 9; y < 25; ++y) row(y);

    /* VIC-IV: 40 columns, CHR16 (FCM above $FF), the screen above */
    REG(0xD02F) = 0x47;
    REG(0xD02F) = 0x53;
    REG(0xD031) = (unsigned char)((REG(0xD031) & 0x40) | 0x20);   /* FAST kept, ATTR, 40 columns */
    REG(0xD05D) &= 0x7F;                                          /* no hot registers from here */
    REG(0xD054) = (unsigned char)((REG(0xD054) & 0xC0) | 0x05);   /* CHR16, FCLRHI */
    REG(0xD058) = STEP;
    REG(0xD059) = 0;
    REG(0xD05E) = CELLS;
    REG(0xD060) = SCREEN & 0xFF;
    REG(0xD061) = (SCREEN >> 8) & 0xFF;
    REG(0xD062) = 0;
    REG(0xD063) = 0;
    REG(0xD064) = 0;
    REG(0xD065) = 0;
    REG(0xD068) = CHARS & 0xFF;
    REG(0xD069) = (CHARS >> 8) & 0xFF;
    REG(0xD06A) = 0;
    REG(0xD020) = 0;
    REG(0xD021) = 6;
    REG(0xD015) = 0;
    for (;;) { }
    return 0;
}
