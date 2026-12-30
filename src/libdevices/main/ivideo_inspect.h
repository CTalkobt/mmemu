#pragma once

#include <cstdint>

/**
 * Optional interface for video chips whose graphics can be inspected by
 * debugger tools such as the GUI Graphics pane (#28). Obtain it with
 * dynamic_cast from the chip's IOHandler.
 *
 * Addresses are the ones the chip fetches from: 16-bit CPU-style addresses
 * for a VIC-II (bank base included), 28-bit physical addresses for a VIC-IV
 * in MEGA65 mode.
 */
class IVideoInspect {
public:
    virtual ~IVideoInspect();

    struct SpriteInfo {
        bool     enabled = false;
        uint32_t dataAddr = 0;
        int      height = 21;
        bool     multicolor = false;
        bool     wide64 = false;        ///< VIC-IV SPRX64EN (8 bytes per row)
        bool     sixteenColor = false;  ///< VIC-IV 16-colour sprite
        uint8_t  color = 0;             ///< sprite colour register
        uint8_t  mc0 = 0, mc1 = 0;      ///< sprite multicolour registers
        int      paletteBase = 0;       ///< 16-colour sprites: index added to each nibble
        /** The palette bank the sprite is drawn from (VIC-IV $D070 SPRPALSEL),
         *  for paletteColorInBank(); -1 = paletteColor()'s. */
        int      paletteBank = -1;
        bool     playerMissile = false; ///< ANTIC/GTIA player or missiles: 8 pixels, 1 byte per row
        int      width = 0;             ///< VERA: width in pixels (8-64); 0 for the others
        int      bitsPerPixel = 0;      ///< VERA: 4 or 8
    };

    struct CharsetInfo {
        uint32_t addr = 0;              ///< character set (or bitmap) base
        /** The text screen (screen RAM, VERA tile map) the chip fetches from,
         *  in the same address space as addr; NO_SCREEN if it has none (ANTIC
         *  follows its display list). VIC-II: the $DD00 bank + the $D018
         *  screen bits; VIC-IV: SCRNPTR ($D060-$D063), or as the VIC-II when
         *  locked. */
        uint32_t screenAddr = NO_SCREEN;
        static constexpr uint32_t NO_SCREEN = 0xFFFFFFFFu;
        bool     multicolor = false;
        bool     bitmap = false;
        bool     fullColor = false;     ///< VIC-IV FCM for characters <= $FF
        uint8_t  bg[4] = {0, 0, 0, 0};  ///< background colour registers 0-3
        /** ANTIC text modes: 2 colours (modes 2/3, 6/7) or 4 (modes 4/5, multicolor);
         *  bg[0..2] then give pixel values 0-2 and fg value 3 (or 1 in 2 colours). */
        bool     antic = false;
        /** TED: bg[0..3] are $FF15-$FF18 (colour bytes, luminance in bits 4-6);
         *  multicolour characters use bg[0..2] and the attribute colour (fg). */
        bool     ted = false;
        int      fg = -1;               ///< foreground palette index; -1 = VIC colour RAM (shown as colour 1)
        int      bitsPerPixel = 0;      ///< VERA tile layer: 1, 2, 4 or 8 (0 for the others)
        int      tileW = 8, tileH = 8;  ///< VERA tile size
        /** VIC-IV $D070: the bank text, bitmaps, bitplanes and the border are
         *  drawn from (BTPALSEL, paletteColor()'s) and the alternate palette's
         *  (ABTPALSEL); -1 for chips with one palette. */
        int      paletteBank = -1;
        int      altPaletteBank = -1;
    };

    /**
     * What drew one pixel of the last frame renderFrame() returned (#467).
     * x/y are that frame's pixel coordinates (getDimensions().width/height).
     * Addresses are in the same space as SpriteInfo/CharsetInfo; NO_ADDR
     * where a field does not apply.
     */
    struct PixelFetch {
        static constexpr uint32_t NO_ADDR = 0xFFFFFFFFu;
        enum Kind : uint8_t {
            NONE = 0,       ///< not recorded (tracking off, or not drawn yet)
            BORDER,         ///< the border colour
            BACKGROUND,     ///< the background colour where no cell is drawn
            TEXT,           ///< a character cell (a 0 pixel of it too)
            BITMAP,         ///< a VIC-II bitmap cell
            BITPLANE,       ///< VIC-III/IV bitplanes
            SPRITE,         ///< sprite `sprite`
        };
        enum Mode : uint8_t {
            HIRES = 0,      ///< 1 bit per pixel
            MULTICOLOR,     ///< VIC-II multicolour: 2 bits per pixel
            ECM,            ///< extended background colour text
            FCM,            ///< VIC-IV full colour: a byte per pixel
            NCM,            ///< VIC-IV nibble colour: 4 bits per pixel
            SIXTEEN,        ///< VIC-IV 16-colour sprite: 4 bits per pixel
        };
        Kind     kind = NONE;
        Mode     mode = HIRES;
        int8_t   sprite = -1;           ///< SPRITE: the sprite number
        uint8_t  color = 0;             ///< the palette index drawn
        /** The pixel's bits in the byte at dataAddr: the lowest bit and how
         *  many (hires 7..0 and 1; multicolour 6,4,2,0 and 2; NCM 4/0 and 4;
         *  FCM 0 and 8). */
        uint8_t  bit = 0, bits = 0;
        uint16_t column = 0, row = 0;   ///< TEXT/BITMAP: the cell; SPRITE: the sprite pixel and row
        uint8_t  charRow = 0;           ///< TEXT/BITMAP: the glyph or cell row fetched
        uint16_t charNum = 0;           ///< TEXT: the character number used
        uint32_t screenAddr = NO_ADDR;  ///< TEXT/BITMAP: the screen RAM byte (first of two with CHR16)
        uint32_t colorAddr = NO_ADDR;   ///< TEXT/BITMAP: the colour RAM offset (first of two with CHR16)
        uint32_t dataAddr = NO_ADDR;    ///< the byte holding the pixel (glyph, bitmap or sprite byte; BITPLANE: the first plane on)
    };
    /** PixelFetch, with each bitplane's byte. */
    struct PixelSource : PixelFetch {
        /** BITPLANE: the byte each plane fetched (NO_ADDR for a plane that is off). */
        uint32_t planeAddr[8] = {NO_ADDR, NO_ADDR, NO_ADDR, NO_ADDR, NO_ADDR, NO_ADDR, NO_ADDR, NO_ADDR};
    };
    /**
     * Record what draws each pixel from the next frame on (off by default:
     * it costs time and a frame-sized buffer). A debugger turns it on while
     * it shows the screen and off when it is done.
     */
    virtual void setPixelSourceTracking(bool /*on*/) {}
    /** What drew pixel (x, y) of the last frame; false if it isn't known. */
    virtual bool pixelSource(int /*x*/, int /*y*/, PixelSource& /*out*/) const { return false; }

    /** Number of palette entries (16 for a VIC-II, 256 for a VIC-III/IV, 128 for a TED). */
    virtual int paletteSize() const = 0;
    /** Palette entry as 0xAARRGGBB, as the chip draws text and bitmaps with
     *  it (VIC-IV: the $D070 BTPALSEL bank, colours 0-15 as the VHDL picks them). */
    virtual uint32_t paletteColor(int index) const = 0;
    /** Palette banks (4 for a VIC-IV, 1 for the others). */
    virtual int paletteBankCount() const { return 1; }
    /** Entry `index` as drawn from bank `bank` (SpriteInfo/CharsetInfo name
     *  the banks in use); paletteColor() for chips with one bank. */
    virtual uint32_t paletteColorInBank(int index, int /*bank*/) const { return paletteColor(index); }
    /** Read memory as the chip sees it (e.g. the character ROM shadow). */
    virtual uint8_t peekVideo(uint32_t addr) const = 0;

    virtual int  spriteCount() const { return 0; }
    virtual bool spriteInfo(int /*n*/, SpriteInfo& /*out*/) const { return false; }
    virtual bool charsetInfo(CharsetInfo& /*out*/) const { return false; }
    /** Tile layers with their own character/tile set (VERA: 2). */
    virtual int  layerCount() const { return 1; }
    /** A layer's character/tile set; layer 0 is charsetInfo() unless overridden. */
    virtual bool layerCharsetInfo(int layer, CharsetInfo& out) const { return layer == 0 && charsetInfo(out); }
    /** The raster now: the line being drawn, the cycles into it, the frame's geometry (in the chip's
     *  own cycles). False if the chip doesn't say. A machine's rasterPosition is built on it. */
    virtual bool rasterNow(int& /*line*/, int& /*cycleInLine*/, int& /*cyclesPerLine*/, int& /*linesPerFrame*/) const {
        return false;
    }
};
