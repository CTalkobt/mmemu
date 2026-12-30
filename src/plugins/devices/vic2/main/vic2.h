#pragma once

#include "libdevices/main/c64_cartridge.h"

#include <algorithm>
#include <vector>

#include "libdevices/main/io_handler.h"
#include "libdevices/main/ivideo_output.h"
#include "libdevices/main/ivideo_inspect.h"
#include "libdevices/main/isignal_line.h"
#include "libdevices/main/iba_source.h"
#include <cstdint>
#include <string>

/**
 * MOS 6567/6569 VIC-II Video Interface Chip.
 *
 * Implements the video and interrupt logic for the Commodore 64.
 *   - 6567: NTSC, 65 cycles/line × 263 lines, 504 pixels/line total.
 *   - 6569: PAL,  63 cycles/line × 312 lines.
 *
 * Supported video modes (selected by $D011 ECM/BMM and $D016 MCM bits):
 *   Standard text, Multicolor text, Standard bitmap, Multicolor bitmap,
 *   Extended background color (ECB).
 *
 * Sprite engine: 8 hardware sprites, 24×21 pixels each, monochrome or
 *   multicolor, with independent X/Y expansion, priority control, and
 *   hardware sprite-sprite / sprite-background collision detection.
 *
 * VIC-II banking: all DMA accesses use a dedicated IBus* whose address space
 *   matches the 16 KB VIC bank selected by CIA #2 port A bits 0–1 (inverted).
 *   The machine factory sets m_dmaBus and calls setBankBase() when CIA2 changes.
 *   Within the bank, the character ROM is always visible at offsets $1000–$1FFF
 *   and $9000–$9FFF regardless of CPU banking (see setCharRom()).
 *
 * Raster IRQ: fires via ISignalLine when the raster counter matches $D012
 *   (plus bit 8 from $D011 bit 7).  The IRQ flag is in $D019 bit 0; the host
 *   clears it by writing 1 to that bit.
 *
 * renderFrame() renders a complete NTSC or PAL frame (FRAME_W × FRAME_H pixels,
 *   RGBA8888) at the point it is called — typically once per emulated frame from
 *   the GUI timer.  The raster is advanced independently in tick().
 *
 * Usage:
 *   vic2->setDmaBus(systemBus);
 *   vic2->setCharRom(charRomPtr, 4096);
 *   vic2->setIrqLine(irq);
 *   vic2->setBankBase(0x0000);   // default; updated by CIA2 port-A change
 *   ioRegistry->registerHandler(vic2);
 */
class VIC2 : public IOHandler, public IVideoOutput, public IVideoInspect, public IBaSource {
public:
    // Total rendered frame dimensions (includes border).
    static constexpr int FRAME_W    = 384;
    static constexpr int FRAME_H    = 272;
    // Visible display area start within the frame.
    static constexpr int DISPLAY_X  = 32;  // left border width in pixels
    static constexpr int DISPLAY_Y  = 36;  // top border height in lines
    static constexpr int DISPLAY_W  = 320; // 40 columns × 8 pixels
    static constexpr int DISPLAY_H  = 200; // 25 rows × 8 pixels

    // Timing defaults (PAL 6569).  Call setPal(false) for NTSC 6567.
    static constexpr int PAL_CYCLES_PER_LINE  = 63;
    static constexpr int PAL_LINES_PER_FRAME  = 312;
    static constexpr int NTSC_CYCLES_PER_LINE = 65;
    static constexpr int NTSC_LINES_PER_FRAME = 263;

    // ---------------------------------------------------------------------------

    VIC2() : m_name("VIC-II"), m_baseAddr(0xD000) { VIC2::reset(); }
    VIC2(const std::string& name, uint32_t baseAddr);
    ~VIC2() override = default;

    // -----------------------------------------------------------------------
    // Configuration
    // -----------------------------------------------------------------------

    void setName(const std::string& name) override { m_name = name; }
    void setBaseAddr(uint32_t addr) override       { m_baseAddr = addr; }

    /** Bus used for all DMA reads (screen RAM, bitmap, sprite data). */
    void setDmaBus(IBus* bus)      override { m_dmaBus = bus; }

    /** Pointer to the 4 KB character ROM image (always visible at VIC bank
     *  offsets $1000–$1FFF and $9000–$9FFF regardless of CPU banking). */
    void setCharRom(const uint8_t* data, uint32_t size) override { m_charRom = data; m_charRomSize = size; }
    /** In Ultimax mode (GAME low, EXROM high) the VIC-II sees the cartridge's
     *  ROMH ($F000-$FFFF half) at $3000-$3FFF of each bank, and no character
     *  ROM (VICE c64mem.c). */
    bool setCartridge(IC64Cartridge* cart) override {
        m_ultimax = cart && cart->game() && !cart->exrom();
        m_ultimaxCart = m_ultimax ? cart : nullptr;
        return true;
    }

    /** Direct pointer to the 1 KB × 4-bit color RAM (1024 bytes, lower nibble
     *  used).  Mirrors the real VIC-II's dedicated 4-bit color RAM connection —
     *  bypasses the DMA bus so CPU banking / overlays don't affect rendering. */
    void setColorRam(const uint8_t* data) override { m_colorRam = data; }

    /** The C128's 8564/8566 VIC-IIe: $D02F drives the extra keyboard lines
     *  K0-K2 (bits 0-2, low = selected), $D030 bit 0 selects 2 MHz and bit 1
     *  the test mode; unused bits read 1 (VICE vicii-mem.c). */
    void setVicIIe(bool on) { m_vicIIe = on; }
    /** $D02F bits 0-2: the K0-K2 outputs (low = that line selected). */
    uint8_t keyboardLines() const { return m_vicIIe ? m_keyLines : 0x07; }
    /** $D030 bit 0: the CPU runs at 2 MHz. */
    bool fastMode() const { return m_vicIIe && (m_d030 & 1); }

    /** 16 KB VIC bank base address in system memory (0x0000/0x4000/0x8000/0xC000). */
    void setBankBase(uint32_t base) override { m_bankBase = base & 0xC000; }

    void setIrqLine(ISignalLine* line) override { m_irqLine = line; }

    /** Select PAL (true, default) or NTSC (false) timing. */
    void setPal(bool pal) {
        m_cyclesPerLine = pal ? PAL_CYCLES_PER_LINE : NTSC_CYCLES_PER_LINE;
        m_linesPerFrame = pal ? PAL_LINES_PER_FRAME : NTSC_LINES_PER_FRAME;
    }
    bool isPal() const { return m_cyclesPerLine == PAL_CYCLES_PER_LINE; }

    /** Current raster beam position (#27). */
    uint16_t rasterLine() const { return m_rasterLine; }
    uint16_t rasterCycle() const { return (uint16_t)(m_cycleAccum % m_cyclesPerLine); }
    int cyclesPerLine() const { return m_cyclesPerLine; }
    int linesPerFrame() const { return m_linesPerFrame; }
    bool rasterNow(int& line, int& cycleInLine, int& cyclesPerLine, int& linesPerFrame) const override {
        line = m_rasterLine;
        cycleInLine = rasterCycle();
        cyclesPerLine = m_cyclesPerLine;
        linesPerFrame = m_linesPerFrame;
        return true;
    }

    /** BA (#266), after VICE's viciisc cycle tables (vicii-chip-model.c):
     *  low on cycles 12-54 of a badline, and from 3 cycles before each
     *  sprite's fetches through them while its DMA is on (sprite 0's on
     *  cycles 55-59 of a PAL line, sprite 7's on 6-10 of the next). */
    bool baLow(int ahead) const override;
    bool baLowForDma(int ahead) const override;
    /** BA on raster line `line`, cycle `cycle` (from 0: the line's first). */
    bool baAt(int line, int cycle) const;
    void cycleAhead(int ahead, int& line, int& cycle) const;
    /** A badline: lines $30-$F7 whose low 3 bits are YSCROLL, once DEN was
     *  set on line $30 (VICE vicii-badline.c). */
    bool isBadline(int line) const;

    /** Set shared stall backlog counter for bus contention (#20).
     *  When a badline occurs, the VIC adds ~40 cycles to this counter.
     *  The machine scheduler stalls the CPU while backlog > 0. */
    void setStallBacklog(int* backlog) { m_stallBacklog = backlog; }

    /** Set extra badline cost (0-3, matching MEGA65 $D710 bits 4-5). */
    void setBadlineExtraCycles(int extra) { m_badlineExtra = extra & 3; }

    /** Enable/disable badline emulation (MEGA65 $D710 bit 0). */
    void setBadlineEnable(bool en) { m_badlineEnable = en; }

    void setLogger(void* handle, void (*logFn)(void*, int, const char*)) {
        m_logger = handle;
        m_logNamed = logFn;
    }

    void log(int level, const char* msg) const;

    // -----------------------------------------------------------------------
    // IOHandler interface  ($D000–$D02E, 47 registers, with $D02F–$D3FF mirrored)
    // -----------------------------------------------------------------------

    const char* name()     const override { return m_name.c_str(); }
    uint32_t    baseAddr() const override { return m_baseAddr; }
    uint32_t    addrMask() const override { return 0x003F; } // 64-byte window

    bool ioRead (IBus* bus, uint32_t addr, uint8_t* val) override;
    /** ioRead without clearing the collision registers ($D01E/$D01F); covers VIC-III/IV too. */
    bool ioPeek (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t  val) override;
    void reset()  override;
    void tick(uint64_t cycles) override;
    void getDeviceInfo(DeviceInfo& out) const override;

    // -----------------------------------------------------------------------
    // IVideoOutput interface
    // -----------------------------------------------------------------------

    uint64_t videoFrameNumber() const override { return m_frames; }
    VideoDimensions getDimensions() const override {
        return {FRAME_W, FRAME_H, DISPLAY_W, DISPLAY_H};
    }
    void renderFrame(uint32_t* buffer) override;

    /** Manual DMA peek for testing and diagnostics. */
    virtual uint8_t dmaPeek(uint32_t offset) const;

    // -----------------------------------------------------------------------
    // IVideoInspect interface (#28): addresses are 16-bit, bank included
    // -----------------------------------------------------------------------
    int      paletteSize() const override { return 16; }
    uint32_t paletteColor(int index) const override { return palette((uint8_t)index); }
    uint8_t  peekVideo(uint32_t addr) const override;
    int      spriteCount() const override { return 8; }
    bool     spriteInfo(int n, SpriteInfo& out) const override;
    bool     charsetInfo(CharsetInfo& out) const override;
    void     setPixelSourceTracking(bool on) override;
    bool     pixelSource(int x, int y, PixelSource& out) const override;
    /** Address the chip fetches for an internal (bank-relative) offset. */
    virtual uint32_t videoAddr(uint32_t offset) const { return (m_bankBase + (offset & 0x3FFF)) & 0xFFFF; }

    // -----------------------------------------------------------------------
    // Register indices (relative to base address)
    // -----------------------------------------------------------------------
    enum Reg {
        // Sprites 0–7 X/Y ($D000–$D00F)
        SP0X = 0x00, SP0Y = 0x01, SP1X = 0x02, SP1Y = 0x03,
        SP2X = 0x04, SP2Y = 0x05, SP3X = 0x06, SP3Y = 0x07,
        SP4X = 0x08, SP4Y = 0x09, SP5X = 0x0A, SP5Y = 0x0B,
        SP6X = 0x0C, SP6Y = 0x0D, SP7X = 0x0E, SP7Y = 0x0F,
        MSIGX = 0x10, // Sprite X MSBs
        SCR1  = 0x11, // Control 1: scroll-Y, 24/25 rows, display en, BMM, ECM, raster bit 8
        RASTER= 0x12, // Raster counter/compare
        LPX   = 0x13,
        LPY   = 0x14,
        SPENA = 0x15, // Sprite enable
        SCR2  = 0x16, // Control 2: scroll-X, 38/40 cols, MCM
        YXPAND= 0x17, // Sprite Y expansion
        VMEM  = 0x18, // Memory pointers: VM[14:11] bits 7-4, CB[13:11] bits 3-1
        IRQ   = 0x19, // IRQ status (write 1 to clear bits)
        IRQEN = 0x1A, // IRQ enable mask
        SPBGPR= 0x1B, // Sprite-BG priority
        SPMC  = 0x1C, // Sprite multicolor enable
        XXPAND= 0x1D, // Sprite X expansion
        SSCOL = 0x1E, // Sprite-sprite collision
        SBCOL = 0x1F, // Sprite-BG collision
        EXTCOL= 0x20, // Border color
        BGCOL0= 0x21, BGCOL1= 0x22, BGCOL2= 0x23, BGCOL3= 0x24,
        SPMC0 = 0x25, SPMC1 = 0x26,
        SP0COL= 0x27, SP1COL= 0x28, SP2COL= 0x29, SP3COL= 0x2A,
        SP4COL= 0x2B, SP5COL= 0x2C, SP6COL= 0x2D, SP7COL= 0x2E
    };

    // SCR1 bit masks
    static constexpr uint8_t SCR1_RASTER8 = 0x80;
    static constexpr uint8_t SCR1_ECM     = 0x40;
    static constexpr uint8_t SCR1_BMM     = 0x20;
    static constexpr uint8_t SCR1_DEN     = 0x10;
    static constexpr uint8_t SCR1_RSEL    = 0x08; // 1=25 rows, 0=24 rows
    static constexpr uint8_t SCR1_YSCROLL = 0x07;

    // SCR2 bit masks
    static constexpr uint8_t SCR2_CSEL    = 0x08; // 1=40 cols, 0=38 cols
    static constexpr uint8_t SCR2_MCM     = 0x10;

    // IRQ bits
    static constexpr uint8_t IRQ_RST  = 0x01; // raster
    static constexpr uint8_t IRQ_MBC  = 0x02; // sprite-BG collision
    static constexpr uint8_t IRQ_MMC  = 0x04; // sprite-sprite collision
    static constexpr uint8_t IRQ_LP   = 0x08; // light pen
    static constexpr uint8_t IRQ_ANY  = 0x80; // set when any enabled IRQ fires

protected:
    bool m_peeking = false;   // ioPeek in progress: reads change nothing
    // Rendering helpers
    uint32_t palette(uint8_t index) const;
    uint8_t  charRomByte(uint32_t offset) const;
    uint8_t  ultimaxPeek(uint32_t addr) const;   // the VIC's view in Ultimax mode

    virtual uint32_t screenBase() const;
    virtual uint32_t charBitmapBase() const;

    void renderBackground(uint32_t* buf);
    /**
     * Draw the enabled sprites over buf (FRAME_W x FRAME_H), clipped to the
     * display window: hires or multicolour ($D01C, shared colours $D025/$D026),
     * X/Y expansion, lower sprite numbers on top. With fgMask (one byte per
     * frame pixel, non-zero = background foreground), sprites whose $D01B bit
     * is set appear behind foreground pixels.
     */
    void renderSprites(uint32_t* buf, const uint8_t* fgMask = nullptr);

    /** Sprite coordinates of the top-left display pixel (C64 PRG: X=24, Y=50). */
    static constexpr int SPRITE_X_ORIGIN = 24;
    static constexpr int SPRITE_Y_ORIGIN = 50;

    std::vector<uint8_t> m_fgMask;  ///< filled by renderBackground for sprite priority

    // What drew each pixel (#467), recorded only while tracking is on
    bool m_srcTracking = false;
    /** Where the frame being drawn records its pixels' sources (stride
     *  m_srcStride), or null: renderFrame points it at m_srcFrame; the
     *  VIC-IV at its own frame's. */
    PixelFetch* m_src = nullptr;
    int m_srcStride = FRAME_W;
    std::vector<PixelFetch> m_srcFrame;     ///< the VIC-II's last frame
    std::vector<PixelFetch> m_sprSrc;       ///< renderSprites' scratch: the winning sprite's pixel
    void noteSrc(int x, int y, const PixelFetch& f) { if (m_src) m_src[(size_t)y * m_srcStride + x] = f; }
    void noteSrcFill(size_t from, size_t to, const PixelFetch& f) { if (m_src) std::fill(m_src + from, m_src + to, f); }
    static PixelFetch srcColour(PixelFetch::Kind k, uint8_t colour) { PixelFetch f; f.kind = k; f.color = colour; return f; }
    /** Frame rows the renderers draw, [m_clipY0, m_clipY1): a frame drawn in
     *  bands of lines (the VIC-IV's line-by-line registers). */
    int m_clipY0 = 0, m_clipY1 = FRAME_H;
    bool clipRow(int y) const { return y < m_clipY0 || y >= m_clipY1; }
    /** The display window in frame pixels: 25 rows / 40 columns, or with
     *  RSEL / CSEL clear the 24 / 38 the border leaves ($D011 bit 3, $D016 bit 3). */
    void displayWindow(int& x0, int& x1, int& y0, int& y1) const {
        const bool rsel = m_regs[SCR1] & SCR1_RSEL, csel = m_regs[SCR2] & SCR2_CSEL;
        x0 = DISPLAY_X + (csel ? 0 : 7);  x1 = DISPLAY_X + DISPLAY_W - (csel ? 0 : 9);
        y0 = DISPLAY_Y + (rsel ? 0 : 4);  y1 = DISPLAY_Y + DISPLAY_H - (rsel ? 0 : 4);
    }
    /** Called as each raster line starts (m_rasterLine is the new line). */
    virtual void onLineStart() {}
    std::vector<uint32_t> m_sprCol;   ///< renderSprites' scratch: the winning sprite's colour
    std::vector<int8_t>   m_sprOwner; ///< and the sprite (-1 none)
    void updateIrq();
    /** Sprite collisions on raster line `line` ($D01E/$D01F and their IRQs)
     *  for its pixels from m_collT up to pixel time `tTo` (8 per cycle, 0 at
     *  the line's first cycle), from the registers and memory as they are. */
    void evalCollisions(int line, int tTo);
    void evalCollisionsRaw(int line, int tTo);
    int  m_collT = 0;               ///< pixel time of this line evaluated for collisions
    /** A $D01E / $D01F read clears its register only after the next cycle's
     *  pixels have been drawn (VICE vicii-cycle.c clear_collisions), so a
     *  collision in those pixels is lost: the pixel time on this line at
     *  which each pending clear takes effect, -1 for none. */
    int  m_collClearAt[2] = {-1, -1};
    static constexpr int COLL_CLEAR_DELAY = 12;
    /** DMA delay (#344, VICE testprogs VICII/vsp-tester): a badline started
     *  by a $D011 write while the VIC-II is idle, in a g-access cycle. The
     *  first g-access after the write (the next cycle's Phi1, as in VICE
     *  vicii-cycle.c, where the badline check follows the cycle's fetch)
     *  reads $38FF instead of the idle $3FFF (6569 and 6567R8 measured; some
     *  8565s read $3807). The line and column of that g-access, -1 for none. */
    int  m_dmaDelayLine = -1, m_dmaDelayCol = -1;
    static constexpr int DMA_DELAY_COL_OFFSET = 1;
    static constexpr uint16_t DMA_DELAY_ADDR = 0x38FF;
    void applyCollClear(int k) { if (k == 0) m_sprSprColl = 0; else m_sprBgColl = 0; m_collClearAt[k] = -1; }
    /** VICE's sprite sequencer state (viciisc vicii-draw-cycle.c). */
    struct SpriteSeq {
        uint32_t sbuf[8] = {};      ///< shift registers (24 bits)
        uint8_t  pixel[8] = {};     ///< the pixel each puts out (0-3)
        int      xPipe[8] = {};     ///< X as the register was a cycle ago
        uint8_t  pending = 0, active = 0, halt = 0;
        uint8_t  expxFlops = 0, mcFlops = 0;
        uint8_t  mc = 0, pri = 0, expx = 0;
    } m_seq;
    int  cycleXpos(int c) const;
    // Fetches taken as their cycles pass (sprites on): this line's g-accesses
    // (bit 8: multicolour; -1: not yet) and sprite data (-1: none yet)
    int16_t m_gCap[40] = {-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
                          -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1};
    int32_t m_sCap[8] = {-1,-1,-1,-1,-1,-1,-1,-1};
    bool    m_vborder = true;           ///< the vertical border flip-flop
    uint32_t m_decodeMask = 0;          ///< "decode": a wider window than addrMask() (0: none)
    // The light pen (VICE vicii-lightpen.c)
    uint64_t m_ticks = 0;               ///< cycles run
    bool     m_lpLow = false;           ///< the line is low
    bool     m_lpPending = false;       ///< it fell: trigger at m_lpAt
    uint64_t m_lpAt = 0;
    bool     m_lpTriggered = false;     ///< once a frame
    void     triggerLightPen(bool retrigger);
    bool     m_frameStartPending = false; ///< line 0 began; the frame starts in its cycle 1
    void     frameStart();
    void     rasterCompare();
    /** The raster line as read: the last line through cycle 0 of line 0. */
    int      visibleLine() const { return reportedLine(m_frameStartPending ? m_linesPerFrame - 1 : m_rasterLine); }
    /**
     * The raster line $D011/$D012 read and the raster compare matches, for
     * the counter's line `line` (the VIC-II: the same; the VIC-IV maps its
     * frame onto the VHDL's counter).
     */
    virtual int reportedLine(int line) const { return line; }
    /** Change cycles per line and lines per frame (the VIC-IV's frame differs from the VIC-II's). */
    void setFrameGeometry(int cyclesPerLine, int linesPerFrame) {
        m_cyclesPerLine = cyclesPerLine;
        m_linesPerFrame = linesPerFrame;
        if (m_rasterLine >= (uint16_t)linesPerFrame) m_rasterLine = 0;
    }
    void nextLine();
    void captureFetch(int c);
    bool gfxFetch(int line, int col, uint8_t& g, bool& mc) const;
public:
    int  phi1Value() const override;
    /** Cycles ticked since reset. */
    uint64_t cyclesRun() const { return m_ticks; }
    void setPhi2Source(std::function<int()> src) override { m_phi2 = std::move(src); }
private:
    std::function<int()> m_phi2;        ///< the CPU's last bus value (sprite fetches without DMA)
public:
    bool setOption(const std::string& key, const std::string& value, std::string& err) override;
    void setLightPen(bool low) override;
protected:
    int  sprDma0In(int c) const;
    int  lineDots() const { return m_cyclesPerLine * 8; }
    /** The pixel time a CPU read in the current cycle sees collisions up to:
     *  the pixels of the cycles before it (VICE testprogs VICII/spritecollisions
     *  sprite-*-collision-cycle, PAL). */
    int  collReadT() const { return (int)(m_cycleAccum % (uint64_t)m_cyclesPerLine) * 8; }
    /** Pixel time (8 per cycle from the line's first) of sprite X `x`: VICE's
     *  cycle tables, X rounded down to 8 per cycle; PAL's first cycle draws
     *  X $190-$197, its 13th $1F0-$1F7 and its 14th $000-$007, so X $1F8-$1FF
     *  never comes (VICE testprogs VICII/spritegap). */
    int  xToT(int x) const {
        const int x0 = m_cyclesPerLine == NTSC_CYCLES_PER_LINE ? 0x198 : 0x190;
        return ((x - x0) % lineDots() + lineDots()) % lineDots();
    }

    std::string  m_name;
    uint32_t     m_baseAddr;
    void*        m_logger = nullptr;
    void         (*m_logNamed)(void*, int, const char*) = nullptr;

    uint8_t  m_regs[64];            // 47 used, rest pad to 64
    // The cycle of the line last ticked, from 0 (cycle 1): the line moves on
    // as its first cycle is ticked, so a CPU access in that cycle (the
    // machine ticks through it first) sees the new line, as on the chip
    uint64_t m_cycleAccum = 0;
    uint16_t m_rasterLine = 0;      // current raster line
    int      m_cyclesPerLine = PAL_CYCLES_PER_LINE;
    int      m_linesPerFrame = PAL_LINES_PER_FRAME;

    // Bus contention (#20)
    int*     m_stallBacklog = nullptr;   // shared counter with scheduler
    bool     m_denOnLine30 = false;      // DEN seen on line $30 this frame: badlines allowed
    /** Sprite n's DMA for the fetches of `row` (this line's, or the last
     *  one's at the start of this line): the state machine below, with the
     *  DMA checks still to come this line foreseen; other rows from Y. */
    bool     spriteDma(int n, int row) const;
    // Sprite DMA and display (VICE viciisc vicii-cycle.c): stepped each
    // cycle while a sprite is enabled or its DMA runs
    uint8_t  m_sprDma = 0;               ///< DMA on (bit per sprite)
    uint8_t  m_sprDisp = 0;              ///< display on (ChkSprDisp)
    uint8_t  m_expFlop = 0xFF;           ///< the Y-expansion flip-flops
    uint8_t  m_mc[8] = {}, m_mcbase[8] = {};
    /** The sprite steps of cycle c (from 0) of this line. */
    void     spriteCycle(int c);
    int      m_badlineExtra = 0;         // extra cycles per badline (0-3)
    bool     m_badlineEnable = true;     // badline emulation enabled

    // DMA and ROM
    IBus*           m_dmaBus     = nullptr;
    uint32_t        m_bankBase   = 0x0000;
    const uint8_t*  m_charRom    = nullptr;
    IC64Cartridge*  m_ultimaxCart = nullptr;
    bool            m_vicIIe = false;
    uint8_t         m_keyLines = 0x07, m_d030 = 0;
    bool            m_ultimax = false;
    uint32_t        m_charRomSize = 0;
    const uint8_t*  m_colorRam   = nullptr;  // direct 4-bit color RAM connection

    ISignalLine*    m_irqLine    = nullptr;

    // Collision state (cleared on read)
    uint8_t m_sprSprColl = 0;
    uint8_t m_sprBgColl  = 0;
    uint64_t m_frames = 1;   ///< videoFrameNumber(): frames finished, from 1 (0 = not counted)
};
