#pragma once
#include <algorithm>
#include <functional>
#include <memory>

#include "plugins/devices/vic3/main/vic3.h"
#include <vector>

/**
 * VIC-IV Video Interface Chip for MEGA65.
 *
 * Extends the VIC-III (CSG 4567) with:
 * - VIC-IV specific registers ($D048–$D07F)
 * - 32 KB internal color RAM
 * - 28-bit physical addressing for screen/char/color data
 * - Full Color Mode (FCM) and Nibble Color Mode (NCM)
 * - Variable display geometry (columns, rows, line step, borders)
 * - Extended sprites (height, 16-colour, 64-wide, pointer relocation)
 * - Palette banks, system flags, 16-colour bitplanes
 *
 * Inheritance: VIC2 → VIC3 → VIC4
 */
class VIC4 : public VIC3 {
public:
    // MEGA65 dimensions: 640x200 (or more) in 320x200 window, so we double the width.
    static constexpr int V4_FRAME_W    = 768; // 384 * 2
    static constexpr int V4_DISPLAY_W  = 640; // 320 * 2
    static constexpr int V4_DISPLAY_X  = 64;  // 32 * 2
    // Two lines per raster line: viciv.vhdl's output is physical lines, two
    // per VIC-II line (one per line in V400)
    static constexpr int V4_FRAME_H    = 544; // FRAME_H * 2
    static constexpr int V4_DISPLAY_Y  = 72;  // DISPLAY_Y * 2
    static constexpr int V4_DISPLAY_H  = 400; // DISPLAY_H * 2

    VIC4();
    ~VIC4() override;

    /**
     * Draw the live frame's pixels on a thread of their own (on by default;
     * the environment variable MMSIM_VIC4_RENDER_THREAD=0 turns it off).
     * Each line's memory is still read as the line starts, on the emulation
     * thread, so the frames are the same either way.
     */
    void setRenderThread(bool on);
    bool renderThread() const { return m_threadEnabled; }

    // IOHandler overrides
    const char* name() const override { return "VIC-IV"; }

    bool ioRead (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t  val) override;
    void reset() override;
    void tick(uint64_t cycles) override;

    // IVideoOutput overrides
    VideoDimensions getDimensions() const override {
        return {V4_FRAME_W, V4_FRAME_H, V4_DISPLAY_W, V4_DISPLAY_H};
    }
    void renderFrame(uint32_t* buffer) override;

    // --- $D054 bit constants ---
    static constexpr uint8_t D054_CHR16  = 0x01; // 16-bit character numbers
    static constexpr uint8_t D054_FCLRLO = 0x02; // FCM for char ≤ $FF
    static constexpr uint8_t D054_FCLRHI = 0x04; // FCM for char > $FF
    static constexpr uint8_t D054_SMTH   = 0x08; // Horizontal smoothing
    static constexpr uint8_t D054_SPRH640= 0x10; // Sprite H640 mode
    static constexpr uint8_t D054_PALEMU = 0x20; // PAL CRT emulation (viciv.vhdl $D054.5)
    static constexpr uint8_t D054_VFAST  = 0x40; // 40.5 MHz mode   (viciv.vhdl $D054.6)
    static constexpr uint8_t D054_ALPHEN = 0x80; // Alpha compositor enable

    // Extended register accessors
    uint32_t screenBase() const override;
    uint32_t charBitmapBase() const override;
    /**
     * The VIC-II bank from CIA2 $DD00 (viciv.vhdl dd00_bits). A change counts
     * as a legacy register write: with hot registers ($D05D.7) the screen,
     * character set and sprite pointers take the new bank at once (#457).
     */
    void setBankBase(uint32_t base) override;
    uint16_t getColBase() const;
    uint8_t  d054() const { return m_extRegs[0x14]; }

    uint8_t dmaPeek(uint32_t addr) const override;
    /** $D060-$D063 SCRNPTR and $D068-$D06A CHARPTR, locked or not (the renderer's pointers). */
    uint32_t screenPtr() const;
    uint32_t charPtr() const;
    /** The VIC-IV renderer's fetch: the full address, character ROM at $1000/$9000 (locked or not). */
    uint8_t vicivPeek(uint32_t addr) const;

    // IVideoInspect palette (#494): the banks $D070 selects for drawing
    uint32_t paletteColor(int index) const override;
    int      paletteBankCount() const override { return 4; }
    uint32_t paletteColorInBank(int index, int bank) const override;

    // IVideoInspect: 28-bit physical addresses unless the VIC-IV is locked
    uint8_t  peekVideo(uint32_t addr) const override;
    bool     spriteInfo(int n, SpriteInfo& out) const override;
    bool     charsetInfo(CharsetInfo& out) const override;
    void     setPixelSourceTracking(bool on) override;
    bool     pixelSource(int x, int y, PixelSource& out) const override;
    uint32_t videoAddr(uint32_t offset) const override {
        return isLocked() ? VIC2::videoAddr(offset) : offset;
    }

    uint8_t getEditPalBank() const override { return getMapEdPalBank(); }

    // Display geometry accessors
    int getChrCount() const;       // $D05E: characters per row
    int getDispRows() const;       // $D07B: text rows (the register holds rows - 1)
    uint16_t getLineStep() const;  // $D058-$D059: bytes between rows

    // Border positions
    uint16_t getTopBorder() const;    // $D048-$D049
    uint16_t getBottomBorder() const; // $D04A-$D04B
    uint16_t getTextXPos() const;     // $D04C-$D04D
    uint16_t getTextYPos() const;     // $D04E-$D04F
    uint16_t getSideBorderWidth() const; // $D05C-$D05D

    // Palette bank ($D070)
    uint8_t getAltPalBank() const;      // bits 1-0 ABTPALSEL: the alternate palette
    uint8_t getSprPalBank() const;      // bits 3-2 SPRPALSEL
    uint8_t getChargenPalBank() const;  // bits 5-4 BTPALSEL: text, bitmap, bitplanes, border
    uint8_t getMapEdPalBank() const;    // bits 7-6 MAPEDPAL: the bank $D100-$D3FF edits
    /** Palette entry `c` of `bank` as drawn: colours 0-15 from bank 3
     *  unless $D030 bit 2 (PALROM) is set (viciv.vhdl). */
    uint32_t paletteRgb(uint8_t c, uint8_t bank) const {
        // viciv.vhdl: colours 0-15 come from bank 3 (the C64 colours) unless
        // $D030 bit 2 (PALROM) is set
        if (c < 16 && !(m_regs[REG_D030] & D030_PAL)) bank = 3;
        return getPaletteRGBA(c, bank);
    }

    // System flags
    bool isVfast() const { return (d054() & D054_VFAST) != 0; }   // $D054.6

    /**
     * CPU speed select bits as gs4510.vhdl combines them:
     * bit 2 = vicii_2mhz (1 = C128 2 MHz bit NOT set), bit 1 = $D031.6 FAST,
     * bit 0 = $D054.6 VFAST.
     */
    int cpuSpeedSelect() const {
        return (m_c128Fast ? 0 : 4) | ((m_regs[0x31] & D031_FAST) ? 2 : 0) | (isVfast() ? 1 : 0);
    }
    /** Set the three speed-select bits directly (no hot-register side effects). */
    void setCpuSpeedSelect(int sel);
    bool isPalNtsc() const;         // $D06F.7 (0=PAL, 1=NTSC)

    /**
     * The frame by $D06F bit 7 (viciv.vhdl): PAL 63 cycles x 313 lines, the
     * raster reading 0-312; NTSC 65 x 263, the raster counting from line 7
     * and held at 262, so $D012 reads 6-261 (a MEGA65's, measured by cc45
     * #955; xemu has 0-311 and 0-262).
     */
    void applyVideoStandard();
    /** Called with true for NTSC, false for PAL when the standard is applied. */
    void setStandardHook(std::function<void(bool ntsc)> hook) { m_onStandard = std::move(hook); }
    /** Whether the CPU is in the hypervisor: viciv.vhdl skips the side
     *  border recompute of a $D06F write there (so as not to upset freezing). */
    void setHypervisorQuery(std::function<bool()> q) { m_inHypervisor = std::move(q); }
    static constexpr int PAL_FRAME_LINES  = 313;
    static constexpr int NTSC_FRAME_LINES = 263;
    static constexpr int NTSC_FIRST_READ  = 6;    // vicii_first_raster 7, read one line behind
    static constexpr int NTSC_LAST_READ   = 261;  // vicii_max_raster 262, read one line behind

    // Override VIC2 sprite rendering with VIC-IV extensions
    /**
     * Draw the enabled sprites over a V4_FRAME_W x V4_FRAME_H frame, clipped to
     * the display window. Mono, multicolour ($D01C, 8-bit $D025/$D026) and
     * 16-colour sprites (palette sprite*16+nibble); 24/64 wide, variable
     * height, X/Y expansion, SPR640. X is placed as in viciv.vhdl: physical
     * pixel $D067+1+2X (SPR640: X), relative to TEXTXPOS ($D04C), so with the
     * defaults X=24 meets the text area; Y=50 is its top line. Lower sprite numbers are
     * on top; $D01B puts a sprite behind foreground pixels in m_fgMaskV4.
     */
    void renderSpritesV4(uint32_t* buf);
    /** Foreground pixels of the last background render (for $D01B); empty = none. */
    std::vector<uint8_t> m_fgMaskV4;
    /** The frame lines being drawn: the raster rows m_clipY0-m_clipY1, two lines each. */
    int pClip0() const { return m_clipY0 * 2; }
    int pClip1() const { return m_clipY1 * 2; }
    bool clipLine(int y) const { return y < pClip0() || y >= pClip1(); }
    /** Clear the lines being drawn of m_fgMaskV4. */
    void clearFgMaskV4() {
        if (m_fgMaskV4.size() != (size_t)V4_FRAME_W * V4_FRAME_H) m_fgMaskV4.assign((size_t)V4_FRAME_W * V4_FRAME_H, 0);
        std::fill(m_fgMaskV4.begin() + (size_t)pClip0() * V4_FRAME_W, m_fgMaskV4.begin() + (size_t)pClip1() * V4_FRAME_W, 0);
    }
    /** The raster line drawn at frame row 0 (the text area's top, $33, is row DISPLAY_Y). */
    static constexpr int FIRST_FRAME_LINE = 0x33 - DISPLAY_Y;

    std::vector<std::pair<std::string, uint32_t>> getDerivedValues() const override;
    std::vector<std::string> deviceAliases() const override { return {"VIC4", "VICIV", "VIC-IV"}; }

private:
    std::function<void(bool)> m_onStandard;
    std::function<bool()> m_inHypervisor;

    /** $D012 / raster compare line for the counter's line (see applyVideoStandard). */
    int reportedLine(int line) const override;

    bool m_c128Fast = false;  // C128 2 MHz bit ($D030.0 in VIC-II I/O mode)
    void interpretLegacyRegisters();
    /** Sprite n's data address from the sprite pointer address $D06C-$D06E (viciv.vhdl). */
    uint32_t spriteDataAddr(int n) const;
    /** The legacy registers' text position, borders and rows (viciv.vhdl
     *  viciv_interpret_legacy_mode_registers): $D04C-$D04F, $D048-$D04B, $D07B. */
    void legacyGeometry();
    /** viciv_update_side_border_dimensions: border_x_left/right from the
     *  side border width and CSEL, recomputed only when the VHDL does (a
     *  $D05C/$D05D or $D06F write, or the hot registers' legacy update). */
    void updateSideBorders();
    int m_borderLeft = 80, m_borderRight = 720;   // physical X

    // viciv.vhdl coordinates: physical pixels across (800 wide, the text at
    // the side border, 80, by default), physical lines down (two per VIC-II
    // line). The frame shows physical X 16-783 and VIC-II raster lines from
    // FIRST_FRAME_LINE; the top border's edge for 25 rows (raster $33) is
    // physical line 104 in PAL, 42 in NTSC.
    static constexpr int DEFAULT_SIDE_BORDER = 80;
    static constexpr int PHYS_DISPLAY_W = 800;
    static int frameXOf(int physX) { return physX - (DEFAULT_SIDE_BORDER - V4_DISPLAY_X); }
    int legacyTop() const;         // raster_correction + single_top_border_200 - vicii_first_raster * 2
    int frameYOf(int physY) const;
    /** Where the text starts and the window the border leaves, in frame pixels and lines. */
    struct Geometry { int textX, textY, x0, x1, y0, y1; };
    Geometry geometry() const;
    /** Each frame line's span inside the border (x0 == x1: all border). */
    using Span = std::pair<int16_t, int16_t>;
    Span borderSpan(int y) const;
    std::vector<Span> m_liveWin;
    /** The character generator's lines (viciv.vhdl chargen_y, stepped by
     *  CHRYSCL $D05B: physical lines per character line - 1) from TEXTYPOS:
     *  each text row's frame lines, and each frame line's character line. */
    void charLineMap(int textY, int rows);
    std::vector<int16_t> m_rowStart, m_rowEnd;
    std::vector<int8_t>  m_charLine;
    int m_clmTextY = 0, m_clmRows = -1, m_clmScale = -1;   // what the map was built for
    void renderBitplanes16(uint32_t* buf);
    /** Text and bitmap modes, line by line through the raster buffer (#467). */
    void renderTextModes(uint32_t* buf);
    // renderTextModes in its parts: the fetch reads memory and fills the
    // raster buffer (the emulation thread), the fill and compose make
    // pixels from registers, palette and raster buffer only (either thread)
    struct TextFetch {
        int rows = 0, row = 0, fy0 = 0, fy1 = 0;
        bool canReplay = false;         ///< the last paint was with these registers
        PixelFetch bgSrc;
    };
    static constexpr int RRB_SIZE = 1024;
    struct RrbPixel {
        uint8_t colour = 0, bg = 0;     ///< the pixel and the cell's background (for alpha)
        uint8_t alpha = 0xFF;
        bool    fg = false;             ///< foreground, for sprite priority
        bool    alt = false;            ///< the alternate palette
    };
    /** One half of viciv.vhdl's raster buffer: a line is painted into one
     *  half while the other is shown, and a pixel nothing paints keeps what
     *  the half held before (#467). */
    struct RrbHalf {
        RrbPixel px[RRB_SIZE];
        std::vector<PixelFetch> src;    ///< each pixel's source, while tracking
        int max = -1;                   ///< raster_buffer_max_write_address: the last pixel painted
    };
    /** The raster buffer and what carries from line to line in a frame. */
    struct RasterBuffer {
        RrbHalf half[2];
        std::vector<int> rowAdv;        ///< bytes to the next row a short ($FFFF) row gave, or -1
        int  lastRow = -1, lastCy = -1, lastHalf = -1;
        bool lastCut = false;           ///< the last paint ran out of raster time
        std::vector<int16_t> written;   ///< the pixels the last paint wrote
        void reset(const RrbPixel& fill);
    };
    /** Clocks of the 81 MHz pixel clock from one line's fetch start to the
     *  next (864 or 858 pixels at 27 MHz): what a line has to paint in. */
    static constexpr int RASTER_CLOCKS_PAL = 864 * 3, RASTER_CLOCKS_NTSC = 858 * 3;
    /** Paint text row `row`'s character line `cy` into `h` as viciv.vhdl's
     *  character generator does, clock by clock: what isn't painted when the
     *  next line's fetch starts is lost. `badline` adds the screen row fetch.
     *  True if the line ran out of time. */
    bool paintCharLine(int row, int cy, bool badline, RrbHalf& h);
    void textFill(uint32_t* buf);
    TextFetch beginTextFetch();
    const RrbHalf* fetchTextLine(int fy, TextFetch& tf);
    void composeTextLine(uint32_t* buf, int fy, const RrbHalf& h);

    /** A sprite's rows in frame lines (the same for fetching and drawing). */
    struct SpriteShape {
        int fy0 = 0, pxH = 2, height = 21, bpr = 3;
        bool rowInClip(int r, int clip0, int clip1) const;
    };
    SpriteShape spriteShape(int sp) const;

    // The render thread (setRenderThread): a live line becomes a job, what
    // the emulation thread read for it (registers, the raster buffer halves
    // it shows, the sprites' rows) and the palette then; a second VIC4
    // without memory draws it into the live frame. A frame is complete
    // once the thread has drawn all its lines (drainRenderThread).
    struct TextLineCopy { int fy = 0; RrbHalf h; };
    struct SpriteRows { uint32_t addr = 0; int r0 = 0, r1 = 0; std::vector<uint8_t> bytes; };
    struct LineJob;
    struct RenderThread;
    void fetchSprites(LineJob& j) const;
    void queueLiveLine();
    void composeJob(const LineJob& j);
    void drainRenderThread();
    void stopRenderThread();
    const LineJob* m_job = nullptr;     ///< the job being drawn (the render thread's VIC4)
    std::unique_ptr<RenderThread> m_rt;
    bool m_threadEnabled = true;
    std::shared_ptr<const std::vector<uint32_t>> m_palSnap;   ///< the palette as the jobs see it
    uint32_t m_palSnapVersion = 0;
    /** Characters per row: CHRCOUNT ($D05E, $D063 bits 5-4); 0 = 40 or 80. */
    int  rowChars() const;
    RasterBuffer  m_rbShown, m_rbLive;  ///< the recorded frame's and the live line renderer's
    RasterBuffer* m_rb = &m_rbShown;
    bool m_blinkPhase = false;          ///< viciv.vhdl viciii_blink_phase
    int  m_blinkFrames = 0;
    /** renderFrame's work for the registers as they are, rows m_clipY0-m_clipY1. */
    void renderWithRegisters(uint32_t* buf);

    // viciv.vhdl draws each raster line into a line buffer while the line
    // before is shown, from the registers and memory then: a register
    // written during a line shows from the next. The border colour ($D020)
    // is applied as each pixel goes out, so it changes mid-line. A frame is
    // recorded as the register state each line started with (a new entry
    // only when it changes) and the $D020 writes with their position.
    struct LineRegs {
        uint8_t  regs[64];
        uint8_t  ext[64];
        uint32_t bank;
        bool     locked;
        int16_t  borderLeft, borderRight;
        /** The same for drawing: but for $D020 (drawn from the border
         *  writes) and the registers the VIC changes itself. */
        bool sameBut20(const LineRegs& o) const;
    };
    struct BorderWrite { uint16_t line; int16_t x; uint8_t val; };
    struct FrameRegs {
        std::vector<LineRegs>    states;
        std::vector<uint16_t>    lineState;   // per raster line from 0: index into states
        std::vector<BorderWrite> borders;
        uint8_t                  border0 = 0; // $D020 as line 0 started
        bool                     fromTop = false;
        void clear() { states.clear(); lineState.clear(); borders.clear(); fromTop = false; }
    };
    FrameRegs m_frames[2];       // [0] being recorded, [1] the last whole frame
    void onLineStart() override;
    void captureRegs(LineRegs& r) const;
    void loadRegs(const LineRegs& r);
    /** Frame X (V4 pixels) of the beam in the current cycle. */
    int  beamFrameX() const;
    /** Paint the border pixels of frame rows y0-y1 from the border writes. */
    void paintBorderRows(uint32_t* buf, const FrameRegs& f, size_t& next, uint8_t& colour, int y0, int y1,
                         const Span* win, PixelFetch* src);
    /** Pixel sources (#467) of the frame drawn line by line, of the frame
     *  shown. A BITPLANE pixel keeps
     *  the byte offset in dataAddr, the planes' scan sets (3 bits each from
     *  plane 0) and the $D07C bank (bits 26-24) in screenAddr and the planes
     *  on in colorAddr: pixelSource() turns them into addresses. */
    std::vector<PixelFetch> m_srcLive, m_srcShown;
    /** While paintCharLine paints with CHARY16 ($D07A bit 4): 1 on a repeated character line, 0 on a first; -1 otherwise. */
    int m_charY16 = -1;
    /** Point m_src at `v` (sized for a frame) while tracking, else at nothing. */
    void srcTarget(std::vector<PixelFetch>& v);

    // While something shows the frames (renderFrame was called in the last
    // LIVE_FRAMES frames), each line is drawn as it starts, from the
    // registers and memory then: what viciv.vhdl puts in its line buffer.
    // A whole frame of them is what renderFrame shows; with no new frame
    // since the last few calls (the machine stopped) it draws the registers
    // and memory as they are.
    static constexpr int LIVE_FRAMES = 50;
    static constexpr int STALE_CALLS = 3;
    int  m_liveFrames = 0;             // frames left to draw line by line
    bool m_liveFromTop = false;        // the frame being drawn started at line 0
    std::vector<uint32_t> m_liveFrame, m_shownFrame;
    bool m_shownValid = false;
    uint64_t m_framesDone = 0, m_framesSeen = 0;
    int  m_staleCalls = 0;
    /** renderFrame from the registers recorded line by line (or as they are). */
    void renderRecorded(uint32_t* buffer);

    // Extended registers $D048-$D07F (indexed as $D0xx - $D040)
    uint8_t m_extRegs[64];

    // A legacy register ($D011/$D016/$D018/$D031) was written; applied while
    // HOTREG ($D05D.7) is set (viciv.vhdl viciv_legacy_mode_registers_touched)
    bool m_legacyTouched = false;

    // Internal color RAM (32 KB)
    std::vector<uint8_t> m_colorRamExt;
};
