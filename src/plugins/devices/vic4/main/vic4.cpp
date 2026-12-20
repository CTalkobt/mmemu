#include "vic4.h"
#include "libmem/main/ibus.h"
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

// ---------------------------------------------------------------------------
// The render thread: jobs, one per live line, in a ring the emulation thread
// fills and the render thread empties
// ---------------------------------------------------------------------------

struct VIC4::LineJob {
    LineRegs regs{};
    int clipY0 = 0;                     ///< the raster row (two frame lines)
    uint32_t* buf = nullptr;            ///< the live frame
    PixelFetch* src = nullptr;          ///< its pixel sources, while tracking
    std::shared_ptr<const std::vector<uint32_t>> palette;
    int nText = 0;
    TextLineCopy text[2];               ///< the raster buffer halves the text lines show
    SpriteRows spr[8];
};

struct VIC4::RenderThread {
    static constexpr uint32_t SLOTS = 8;
    VIC4 vic;                           ///< draws the jobs: no memory, the jobs' registers and palette
    LineJob slot[SLOTS];
    std::atomic<uint32_t> published{0}, done{0};
    std::atomic<bool> workerSleeping{false}, mainWaiting{false}, quit{false};
    std::mutex mx;
    std::condition_variable cvWork, cvDone;
    std::thread th;

    RenderThread() {
        vic.m_threadEnabled = false;
        th = std::thread([this] { run(); });
    }
    ~RenderThread() {
        quit = true;
        { std::lock_guard<std::mutex> lk(mx); cvWork.notify_one(); }
        th.join();
    }
    static void relax() {
#if defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#else
        std::this_thread::yield();
#endif
    }
    void run() {
        uint32_t d = 0;
        for (;;) {
            uint32_t p = published.load();
            for (int i = 0; i < 4000 && p == d; ++i) { relax(); p = published.load(); }
            if (p == d) {
                // Every flag and count is sequentially consistent: either the
                // emulation thread sees workerSleeping or this sees its job
                std::unique_lock<std::mutex> lk(mx);
                workerSleeping = true;
                cvWork.wait(lk, [&] { return quit.load() || published.load() != d; });
                workerSleeping = false;
                if (published.load() == d) return;   // quit, nothing left
                continue;
            }
            vic.composeJob(slot[d % SLOTS]);
            done = ++d;
            if (mainWaiting.load()) { std::lock_guard<std::mutex> lk(mx); cvDone.notify_one(); }
        }
    }
    /** Wait until `target` jobs are drawn. */
    void waitDone(uint32_t target) {
        auto reached = [&] { return (int32_t)(done.load() - target) >= 0; };
        for (int i = 0; i < 4000 && !reached(); ++i) relax();
        if (reached()) return;
        std::unique_lock<std::mutex> lk(mx);
        mainWaiting = true;
        cvDone.wait(lk, reached);
        mainWaiting = false;
    }
    LineJob& acquire() {
        const uint32_t p = published.load();
        waitDone(p - SLOTS + 1);            // a slot the thread is done with
        return slot[p % SLOTS];
    }
    void publish() {
        published = published.load() + 1;
        if (workerSleeping.load()) { std::lock_guard<std::mutex> lk(mx); cvWork.notify_one(); }
    }
    void drain() { waitDone(published.load()); }
};

VIC4::VIC4()
    : VIC3("VIC-IV", 0xD000)
{
    m_colorRamExt.resize(32768, 0); // 32 KB internal color RAM
    const char* env = std::getenv("MMSIM_VIC4_RENDER_THREAD");
    m_threadEnabled = !(env && std::strcmp(env, "0") == 0);
    reset();
}

VIC4::~VIC4() {
    stopRenderThread();
}

void VIC4::setRenderThread(bool on) {
    if (!on) stopRenderThread();
    m_threadEnabled = on;
}

void VIC4::drainRenderThread() {
    if (m_rt) m_rt->drain();
}

void VIC4::stopRenderThread() {
    if (!m_rt) return;
    m_rt->drain();
    m_rt.reset();
}

// A live line, the emulation thread's part: what viciv.vhdl reads from
// memory for it, now, and the registers and palette it is drawn with
void VIC4::queueLiveLine() {
    if (!m_rt) m_rt = std::make_unique<RenderThread>();
    LineJob& j = m_rt->acquire();
    if (m_clipY0 == 0) m_rb->reset(RrbPixel{m_regs[BGCOL0], m_regs[BGCOL0], 0xFF, false, false});
    captureRegs(j.regs);
    j.clipY0 = m_clipY0;
    j.buf = m_liveFrame.data();
    j.src = m_src;
    if (!m_palSnap || m_palSnapVersion != m_paletteVersion) {
        m_palSnap = std::make_shared<const std::vector<uint32_t>>(std::begin(m_paletteRgba), std::end(m_paletteRgba));
        m_palSnapVersion = m_paletteVersion;
    }
    j.palette = m_palSnap;
    j.nText = 0;
    TextFetch tf = beginTextFetch();
    for (int fy = tf.fy0; fy < tf.fy1; ++fy) {
        const RrbHalf* h = fetchTextLine(fy, tf);
        if (!h) continue;
        TextLineCopy& c = j.text[j.nText++];      // a raster row is two frame lines
        c.fy = fy;
        c.h.max = h->max;
        const int n = std::min(h->max + 1, RRB_SIZE);
        if (n > 0) std::copy(h->px, h->px + n, c.h.px);
        if (m_src && h->src.size() == RRB_SIZE) {
            c.h.src.resize(RRB_SIZE);
            if (n > 0) std::copy(h->src.begin(), h->src.begin() + n, c.h.src.begin());
        } else {
            c.h.src.clear();
        }
    }
    fetchSprites(j);
    m_rt->publish();
}

// A live line, the render thread's part (this VIC4 is the thread's)
void VIC4::composeJob(const LineJob& j) {
    loadRegs(j.regs);
    if (j.palette != m_palSnap) {
        m_palSnap = j.palette;              // held: its address isn't reused while compared
        std::copy(j.palette->begin(), j.palette->end(), m_paletteRgba);
    }
    m_clipY0 = j.clipY0; m_clipY1 = j.clipY0 + 1;
    m_src = j.src;
    m_srcStride = V4_FRAME_W;
    textFill(j.buf);
    for (int k = 0; k < j.nText; ++k) composeTextLine(j.buf, j.text[k].fy, j.text[k].h);
    m_job = &j;
    renderSpritesV4(j.buf);
    m_job = nullptr;
    m_src = nullptr;
}

void VIC4::reset() {
    drainRenderThread();
    VIC3::reset();
    std::memset(m_extRegs, 0, sizeof(m_extRegs));
    m_frames[0].clear();
    m_frames[1].clear();
    m_liveFrames = 0;
    m_liveFromTop = false;
    m_shownValid = false;
    m_staleCalls = 0;

    // viciv.vhdl reset: "Set CPU to 40.5MHz" (FAST, VFAST set, C128 2 MHz clear)
    m_regs[0x31] |= D031_FAST;
    m_extRegs[0x14] |= D054_VFAST;
    m_c128Fast = false;

    // Default VIC-IV extended registers (indexed as $D0xx - $D040)
    // $D060-$D063: SCRNPTR — screen RAM base (28-bit)
    // VHDL default: x"0000400" (C64 standard screen at $0400)
    m_extRegs[0x20] = 0x00; // SCRNPTRLSB  ($D060)
    m_extRegs[0x21] = 0x04; // SCRNPTRMSB  ($D061) = $04 → screen at $0400
    m_extRegs[0x22] = 0x00; // SCRNPTRBNK  ($D062)
    m_extRegs[0x23] = 0x00; // SCRNPTRMB   ($D063)

    // $D064-$D065: COLPTR — colour RAM base, default $0000
    m_extRegs[0x24] = 0x00; // COLPTRLSB
    m_extRegs[0x25] = 0x00; // COLPTRMSB

    // $D068-$D06A: CHARPTR, character_set_address: 0 at power-on
    // (viciv.vhdl); bits 15-14 follow the VIC-II bank, $D018 sets 13-11
    m_extRegs[0x28] = 0x00; // CHARPTRLSB
    m_extRegs[0x29] = 0x00; // CHARPTRMSB
    m_extRegs[0x2A] = 0x00; // CHARPTRBNK

    // $D06C-$D06E: sprite pointer address (viciv.vhdl vicii_sprite_pointer_address
    // reset x"00013F8"); re-derived by the legacy registers below
    m_extRegs[0x2C] = 0xF8;
    m_extRegs[0x2D] = 0x13;
    m_extRegs[0x2E] = 0x00;

    // $D05D.7 HOTREG: VIC-II hot registers enabled by default; .6 RST_DELEN
    // (raster delay) on (viciv.vhdl enable_raster_delay = '1')
    m_extRegs[0x1D] = 0xC0;
    // viciv.vhdl defaults: single_side_border = 80 ($D05C), sprite_first_x = 31 ($D067)
    m_extRegs[0x1C] = 80;
    m_extRegs[0x27] = 31;
    m_extRegs[0x1A] = 120;      // $D05A CHRXSCL (chargen_x_scale)
    m_blinkPhase = false;
    m_blinkFrames = 0;
    m_legacyTouched = false;
    applyVideoStandard();
    legacyGeometry();       // as the registers are: 25 rows, 40 columns
    updateSideBorders();
}

void VIC4::applyVideoStandard() {
    if (isPalNtsc()) setFrameGeometry(NTSC_CYCLES_PER_LINE, NTSC_FRAME_LINES);
    else             setFrameGeometry(PAL_CYCLES_PER_LINE, PAL_FRAME_LINES);
    if (m_onStandard) m_onStandard(isPalNtsc());
}

// viciv.vhdl: $D011.7/$D012 read vicii_ycounter_minus_one and the raster
// IRQ matches vicii_raster_compare + 1 when $D05D bit 6 (raster delay) is
// set, as the display runs a line behind: what a program reads is the line
// being shown, and this emulation draws the line it counts. NTSC: the
// counter starts at 7 and holds at 262 to the end of the frame. Without the
// delay the reads and the compare are one line on.
int VIC4::reportedLine(int line) const {
    int r;
    if (isPalNtsc()) r = (line >= NTSC_FIRST_READ && line <= NTSC_LAST_READ) ? line : NTSC_LAST_READ;
    else             r = line;
    if (!(m_extRegs[0x1D] & 0x40)) r = isPalNtsc() ? r + 1 : (r + 1) % PAL_FRAME_LINES;
    return r;
}

// viciv.vhdl viciv_interpret_legacy_mode_registers: re-derive the VIC-IV row
// geometry and screen/colour pointers from the legacy VIC-II/III registers.
// The character set pointer is deliberately left alone, as in the VHDL.
void VIC4::interpretLegacyRegisters() {
    bool h640 = (d031() & D031_H640) != 0;
    uint8_t width = h640 ? 80 : 40;
    m_extRegs[0x18] = width;  // $D058/$D059 LINESTEP
    m_extRegs[0x19] = 0;
    m_extRegs[0x1E] = width;  // $D05E CHRCOUNT

    // Screen RAM: $D018 screen bits (2KB steps in H640) within the $DD00 bank
    uint8_t scr = (m_regs[0x18] >> 4) & 0x0F;
    uint32_t base = m_bankBase | (h640 ? (uint32_t)(scr >> 1) << 11 : (uint32_t)scr << 10);
    m_extRegs[0x20] = base & 0xFF;          // $D060-$D062 SCRNPTR
    m_extRegs[0x21] = (base >> 8) & 0xFF;
    m_extRegs[0x22] = 0;
    m_extRegs[0x23] &= 0xC0;                // $D063: SCRNPTR bits 27-24, CHRCOUNT MSBs

    m_extRegs[0x24] = 0;                    // $D064/$D065 COLPTR
    m_extRegs[0x25] = 0;

    // Character set: only the VIC-II bank bits 15-14 follow $DD00
    m_extRegs[0x29] = (m_extRegs[0x29] & 0x3F) | ((m_bankBase >> 8) & 0xC0);

    // Sprite pointers: bank | $D018 screen bits 13-10 (bit 10 set in H640 or
    // V400) | $3F8; bits 27-16 clear, so 16-bit pointers ($D06E.7) go off
    uint32_t spr = m_bankBase | ((uint32_t)scr << 10) | 0x3F8;
    if (h640 || (d031() & D031_V400)) spr |= 0x400;
    m_extRegs[0x2C] = spr & 0xFF;
    m_extRegs[0x2D] = (spr >> 8) & 0xFF;
    m_extRegs[0x2E] = 0;

    legacyGeometry();
    updateSideBorders();
}

void VIC4::updateSideBorders() {
    // The side border, 7 / 9 VIC-II pixels (14 / 18 physical) more with CSEL clear
    const int side = (int)getSideBorderWidth();
    const bool csel = (m_regs[0x16] & 0x08) != 0;
    m_borderLeft = side + (csel ? 0 : 14);
    m_borderRight = PHYS_DISPLAY_W - side - (csel ? 0 : 18);
}

void VIC4::legacyGeometry() {
    const bool h640 = (d031() & D031_H640) != 0;
    const bool v400 = (d031() & D031_V400) != 0;
    // $D04C/$D04D TEXTXPOS (x_chargen_start) = side border + 2 x $D016 X scroll
    // (VIC-II pixels are two physical pixels); H640 subtracts the VIC-III
    // compatibility delta of 2 (bug_compat_vic_iii_d016_delta).
    int textX = (int)getSideBorderWidth() + 2 * (m_regs[0x16] & 0x07) - (h640 ? 2 : 0);
    if (textX < 0) textX = 0;
    m_extRegs[0x0C] = textX & 0xFF;
    m_extRegs[0x0D] = (m_extRegs[0x0D] & 0xF0) | ((textX >> 8) & 0x0F);

    // Rows, top and bottom border, and the text's first line: 25 rows from
    // the top border's edge, 4 VIC-II lines (8 physical) in from each with
    // RSEL clear; the text starts 3 lines up, moved by the Y scroll (two
    // physical lines each)
    const int top = legacyTop();
    const bool rsel = (m_regs[0x11] & 0x08) != 0;
    const int bTop = top + (rsel ? 0 : 8);
    const int bBot = top + 400 - (rsel ? 0 : 8);
    const int textY = top - 3 * 2 + 2 * (m_regs[0x11] & 0x07);
    m_extRegs[0x3B] = v400 ? 50 - 1 : 25 - 1;
    m_extRegs[0x1B] = v400 ? 1 - 1 : 2 - 1;   // $D05B CHRYSCL: chargen_y_scale_400/200 - 1
    auto set12 = [&](int lo, int v) {
        m_extRegs[lo] = v & 0xFF;
        m_extRegs[lo + 1] = (m_extRegs[lo + 1] & 0xF0) | ((v >> 8) & 0x0F);
    };
    set12(0x08, bTop);                       // $D048/$D049 TBDRPOS
    set12(0x0A, bBot);                       // $D04A/$D04B BBDRPOS
    set12(0x0E, textY);                      // $D04E/$D04F TEXTYPOS
}

void VIC4::charLineMap(int textY, int rows) {
    // viciv.vhdl: chargen_y shows; each line it takes chargen_y_next, which
    // steps when chargen_y_sub (5 bits) reaches chargen_y_scale; a row ends
    // when the character line wraps from 7. Scale 2 restarts the count at 1
    // after an odd line (lines of 3 and 2).
    const int scale = m_extRegs[0x1B];
    // The live renderer asks once a line: rebuild only when an input changed
    if (textY == m_clmTextY && rows == m_clmRows && scale == m_clmScale) return;
    m_clmTextY = textY; m_clmRows = rows; m_clmScale = scale;
    m_rowStart.assign(rows, 0);
    m_rowEnd.assign(rows, 0);
    m_charLine.assign(V4_FRAME_H, 0);
    int cy = 0, next = scale == 0 ? 1 : 0, sub = scale == 0 ? 0 : 1, row = 0;
    if (rows > 0) m_rowStart[0] = m_rowEnd[0] = (int16_t)std::clamp(textY, 0, (int)V4_FRAME_H);
    for (int fy = textY; fy < V4_FRAME_H && row < rows; ++fy) {
        if (fy >= 0) {
            m_charLine[fy] = (int8_t)cy;
            m_rowEnd[row] = (int16_t)(fy + 1);
        }
        const int oldCy = cy;
        cy = next;
        if (sub == scale) {
            next = (next + 1) & 7;
            sub = (scale == 2 && (oldCy & 1)) ? 1 : 0;
        } else {
            sub = (sub + 1) & 31;
        }
        if (oldCy == 7 && cy == 0 && ++row < rows)
            m_rowStart[row] = m_rowEnd[row] = (int16_t)std::clamp(fy + 1, 0, (int)V4_FRAME_H);
    }
    for (int r = row + 1; r < rows; ++r) m_rowStart[r] = m_rowEnd[r] = V4_FRAME_H;
}

int VIC4::legacyTop() const {
    // display_height (623 or 526, less 20) less the 400-line text, halved;
    // NTSC's VIC-II rasters start at 7
    const bool ntsc = isPalNtsc();
    const int single = ((ntsc ? 526 - 20 : 623 - 20) - 400) / 2;
    return 3 + single - (ntsc ? 7 : 0) * 2;
}

int VIC4::frameYOf(int physY) const {
    return V4_DISPLAY_Y + physY - legacyTop();
}

VIC4::Geometry VIC4::geometry() const {
    Geometry g;
    g.x0 = std::clamp(frameXOf(m_borderLeft), 0, (int)V4_FRAME_W);
    g.x1 = std::clamp(frameXOf(m_borderRight), g.x0, (int)V4_FRAME_W);
    g.y0 = std::clamp(frameYOf(getTopBorder()), 0, (int)V4_FRAME_H);
    g.y1 = std::clamp(frameYOf(getBottomBorder()), g.y0, (int)V4_FRAME_H);
    g.textX = frameXOf(getTextXPos());
    g.textY = frameYOf(getTextYPos());
    return g;
}

VIC4::Span VIC4::borderSpan(int y) const {
    const Geometry g = geometry();
    const int x0 = g.x0, x1 = g.x1, y0 = g.y0, y1 = g.y1;
    if (y < y0 || y >= y1) return {0, 0};
    return {(int16_t)x0, (int16_t)x1};
}

void VIC4::tick(uint64_t cycles) {
    VIC3::tick(cycles);
}

bool VIC4::ioRead(IBus* bus, uint32_t addr, uint8_t* val) {
    if ((addr & ~addrMask()) != baseAddr()) return false;

    uint16_t offset = addr & 0x03FF;

    // $D048-$D07F: VIC-IV specific extended registers
    if (offset >= 0x0048 && offset <= 0x007F) {
        if (isLocked()) { *val = 0xFF; return true; }
        *val = m_extRegs[offset - 0x0040];
        return true;
    }

    // Everything else ($D000-$D047, $D080-$D3FF) handled by VIC3
    return VIC3::ioRead(bus, addr, val);
}

bool VIC4::ioWrite(IBus* bus, uint32_t addr, uint8_t val) {
    if ((addr & ~addrMask()) != baseAddr()) return false;

    uint16_t offset = addr & 0x03FF;

    // $D048-$D07F: VIC-IV specific extended registers
    if (offset >= 0x0048 && offset <= 0x007F) {
        if (isLocked()) return true;
        const uint8_t old = m_extRegs[offset - 0x0040];
        m_extRegs[offset - 0x0040] = val;
        if (offset == 0x006F && ((old ^ val) & 0x80)) applyVideoStandard();
        if (offset == 0x005C || offset == 0x005D) updateSideBorders();
        if (offset == 0x006F && !(m_inHypervisor && m_inHypervisor())) updateSideBorders();
        if (offset == 0x005D) {
            // HOTREG: enabling applies a pending legacy write, disabling cancels it
            if (!(val & 0x80)) m_legacyTouched = false;
            else if (m_legacyTouched) { interpretLegacyRegisters(); m_legacyTouched = false; }
        }
        return true;
    }

    // In VIC-II I/O mode $D030 is the C128 2 MHz register (viciv.vhdl register 255)
    if (offset == 0x30 && isLocked()) m_c128Fast = (val & 0x01) != 0;

    // Everything else handled by VIC3
    bool handled = VIC3::ioWrite(bus, addr, val);

    // The border colour goes out pixel by pixel: where the beam is now
    if (offset == 0x20 && m_frames[0].fromTop)
        m_frames[0].borders.push_back({ m_rasterLine, (int16_t)beamFrameX(), m_regs[EXTCOL] });

    // $D018 CB bits 3-1 set CHARPTR bits 13-11 and clear bits 10-0 (viciv.vhdl)
    if (offset == 0x18) {
        m_extRegs[0x28] = 0;
        m_extRegs[0x29] = (m_extRegs[0x29] & 0xC0) | ((val & 0x0E) << 2);
    }

    // Hot registers: $D011/$D016/$D018 always, $D031 when VIC-III registers are visible
    if (offset == 0x11 || offset == 0x16 || offset == 0x18 || (offset == 0x31 && !isLocked())) {
        m_legacyTouched = true;
        if (m_extRegs[0x1D] & 0x80) { interpretLegacyRegisters(); m_legacyTouched = false; }
    }
    return handled;
}

void VIC4::setBankBase(uint32_t base) {
    const uint32_t old = m_bankBase;
    VIC3::setBankBase(base);
    // viciv.vhdl: last_dd00_bits /= dd00_bits sets
    // viciv_legacy_mode_registers_touched, interpreted with hot registers
    if (m_bankBase == old) return;
    m_legacyTouched = true;
    if (m_extRegs[0x1D] & 0x80) { interpretLegacyRegisters(); m_legacyTouched = false; }
}

// Locked, the VIC-II's own code asks for its 14-bit offsets; the renderer
// uses the VIC-IV's pointers (screenPtr, charPtr) locked or not
uint32_t VIC4::screenBase() const {
    return isLocked() ? VIC2::screenBase() : screenPtr();
}

uint32_t VIC4::charBitmapBase() const {
    return isLocked() ? VIC2::charBitmapBase() : charPtr();
}

uint32_t VIC4::screenPtr() const {
    // $D060-$D063: SCRNPTR (28-bit physical address)
    return ((uint32_t)(m_extRegs[0x23] & 0x0F) << 24) |
           ((uint32_t)m_extRegs[0x22] << 16) |
           ((uint32_t)m_extRegs[0x21] << 8) |
           (uint32_t)m_extRegs[0x20];
}

uint32_t VIC4::charPtr() const {
    // $D068-$D06A: CHARPTR (24-bit physical address)
    return ((uint32_t)m_extRegs[0x2A] << 16) |
           ((uint32_t)m_extRegs[0x29] << 8) |
           ((uint32_t)m_extRegs[0x28]);
}

uint8_t VIC4::dmaPeek(uint32_t addr) const {
    // Locked, the VIC-II's own code (collisions, sprite DMA) asks with its
    // 14-bit offsets into the $DD00 bank
    if (isLocked()) return VIC2::dmaPeek(addr);
    return vicivPeek(addr);
}

// The VIC-IV's fetch (viciv.vhdl FetchTextCellColourAndSource): a glyph at
// $1000-$1FFF or $9000-$9FFF comes from the character ROM, anything else
// from memory, at the full address, locked or not
uint8_t VIC4::vicivPeek(uint32_t addr) const {
    if (!m_dmaBus) return 0xFF;

    // Handle Char ROM shadow in standard 64KB space (banks 0 and 2)
    if (m_charRom && addr < 0x10000) {
        uint32_t bank = addr & 0xC000;
        uint32_t offset = addr & 0x3FFF;
        if ((bank == 0x0000 || bank == 0x8000) && (offset >= 0x1000 && offset <= 0x1FFF)) {
            // CHARY16 (charaddress): address bits 10-0, in the ROM's first
            // 2 KB, or its second on a repeated character line
            if (m_charY16 >= 0) return m_charRom[(m_charY16 ? 0x800 : 0) | (offset & 0x07FF)];
            return m_charRom[offset & 0x0FFF];
        }
    }

    return m_dmaBus->peek8(addr);
}

uint8_t VIC4::peekVideo(uint32_t addr) const {
    if (isLocked()) return VIC2::peekVideo(addr);
    return dmaPeek(addr);
}

// The colours come from the banks $D070 selects, locked or not (#494, #491)
uint32_t VIC4::paletteColor(int index) const {
    return paletteRgb((uint8_t)index, getChargenPalBank());
}

uint32_t VIC4::paletteColorInBank(int index, int bank) const {
    return paletteRgb((uint8_t)index, (uint8_t)(bank & 3));
}

bool VIC4::spriteInfo(int n, SpriteInfo& out) const {
    if (n < 0 || n > 7) return false;
    if (isLocked()) return VIC2::spriteInfo(n, out);
    out = SpriteInfo{};
    // Same pointer and mode logic as renderSpritesV4()
    out.enabled      = (m_regs[SPENA] >> n) & 1;
    out.multicolor   = (m_regs[SPMC] >> n) & 1;
    out.wide64       = (m_extRegs[0x17] >> n) & 1;   // $D057 SPRX64EN
    out.sixteenColor = (m_extRegs[0x2B] >> n) & 1;   // $D06B SPR16EN
    if ((m_extRegs[0x15] >> n) & 1)                  // $D055 SPRHGTEN
        out.height = m_extRegs[0x16];                // $D056 SPRHGHT
    out.color       = m_regs[SP0COL + n];
    out.mc0         = m_regs[SPMC0];
    out.mc1         = m_regs[SPMC1];
    out.paletteBase = n * 16;
    out.paletteBank = getSprPalBank();

    out.dataAddr = spriteDataAddr(n);
    return true;
}

// viciv.vhdl SpritePointerFetch..SpritePointerComputeMSB. The pointer comes
// from RAM at $D06C-$D06E (bits 19-0) with the sprite number in its low bits.
// 8-bit pointers: bits 15-14 of the data address are the pointer address's
// (the $DD00 bank for the default pointers), bits 13-0 the pointer * 64,
// bit 16 and up clear. 16-bit pointers: LSB * 64 | (MSB bits 5-0) << 14.
uint32_t VIC4::spriteDataAddr(int n) const {
    if (!m_dmaBus) return 0;
    const uint32_t ptrBase = ((uint32_t)m_extRegs[0x2C] | ((uint32_t)m_extRegs[0x2D] << 8)
                            | ((uint32_t)m_extRegs[0x2E] << 16)) & 0xFFFFF;
    if (m_extRegs[0x2E] & 0x80) {
        const uint32_t p = (ptrBase & ~0xFu) | (uint32_t)(n * 2);
        return ((uint32_t)m_dmaBus->peek8(p) << 6) | ((uint32_t)(m_dmaBus->peek8(p + 1) & 0x3F) << 14);
    }
    const uint32_t p = (ptrBase & ~0x7u) | (uint32_t)n;
    return (p & 0xC000) | ((uint32_t)m_dmaBus->peek8(p) << 6);
}

bool VIC4::charsetInfo(CharsetInfo& out) const {
    if (isLocked()) return VIC2::charsetInfo(out);
    out = CharsetInfo{};
    out.addr       = charBitmapBase();
    out.screenAddr = screenBase();
    out.multicolor = (m_regs[SCR2] & SCR2_MCM) != 0;
    out.bitmap     = (m_regs[SCR1] & SCR1_BMM) != 0;
    out.fullColor  = (d054() & D054_FCLRLO) != 0;
    for (int i = 0; i < 4; ++i) out.bg[i] = m_regs[BGCOL0 + i];
    out.paletteBank    = getChargenPalBank();
    out.altPaletteBank = getAltPalBank();
    return true;
}

uint16_t VIC4::getColBase() const {
    // $D064-$D065: COLPTR (16-bit offset into 32KB colour RAM)
    return ((uint16_t)m_extRegs[0x25] << 8) | m_extRegs[0x24];
}

int VIC4::getChrCount() const {
    // $D05E (offset 0x1E): characters per row. 0 = default (40 or 80).
    uint8_t v = m_extRegs[0x1E];
    return (v == 0) ? -1 : v; // -1 signals "use default"
}

int VIC4::getDispRows() const {
    // $D07B (offset 0x3B): display_row_count, the last row shown (viciv.vhdl
    // stops the character generator after row display_row_number = it)
    return (int)m_extRegs[0x3B] + 1;
}

uint16_t VIC4::getLineStep() const {
    // $D058-$D059 (offsets 0x18-0x19): bytes between each text row (16-bit LE).
    // 0 = auto-calculate from columns × bytes-per-char.
    return ((uint16_t)m_extRegs[0x19] << 8) | m_extRegs[0x18];
}

// --- Border / text position ---

uint16_t VIC4::getTopBorder() const {
    // $D048-$D049 (offsets 0x08-0x09): top border position (12-bit)
    return ((uint16_t)(m_extRegs[0x09] & 0x0F) << 8) | m_extRegs[0x08];
}

uint16_t VIC4::getBottomBorder() const {
    // $D04A-$D04B (offsets 0x0A-0x0B): bottom border position (12-bit)
    return ((uint16_t)(m_extRegs[0x0B] & 0x0F) << 8) | m_extRegs[0x0A];
}

uint16_t VIC4::getTextXPos() const {
    // $D04C-$D04D (offsets 0x0C-0x0D): text X position (12-bit)
    return ((uint16_t)(m_extRegs[0x0D] & 0x0F) << 8) | m_extRegs[0x0C];
}

uint16_t VIC4::getTextYPos() const {
    // $D04E-$D04F (offsets 0x0E-0x0F): text Y position (12-bit)
    return ((uint16_t)(m_extRegs[0x0F] & 0x0F) << 8) | m_extRegs[0x0E];
}

uint16_t VIC4::getSideBorderWidth() const {
    // $D05C-$D05D (offsets 0x1C-0x1D): side border width (low 6 bits of MSB)
    return ((uint16_t)(m_extRegs[0x1D] & 0x3F) << 8) | m_extRegs[0x1C];
}

// --- Palette banks ($D070, offset 0x30) ---

// viciv.vhdl: 7-6 MAPEDPAL (the bank $D100-$D3FF edits), 5-4 BTPALSEL (text,
// bitmap, bitplanes, border), 3-2 SPRPALSEL, 1-0 ABTPALSEL (the alternate)
uint8_t VIC4::getAltPalBank() const     { return m_extRegs[0x30] & 0x03; }
uint8_t VIC4::getSprPalBank() const     { return (m_extRegs[0x30] >> 2) & 0x03; }
uint8_t VIC4::getChargenPalBank() const { return (m_extRegs[0x30] >> 4) & 0x03; }
uint8_t VIC4::getMapEdPalBank() const   { return (m_extRegs[0x30] >> 6) & 0x03; }

// --- System flags ---

bool VIC4::isVfast() const   { return (d054() & D054_VFAST) != 0; }

void VIC4::setCpuSpeedSelect(int sel) {
    m_c128Fast = !(sel & 4);
    if (sel & 2) m_regs[0x31] |= D031_FAST;  else m_regs[0x31] &= ~D031_FAST;
    if (sel & 1) m_extRegs[0x14] |= D054_VFAST; else m_extRegs[0x14] &= ~D054_VFAST;
}

int VIC4::cpuSpeedSelect() const {
    return (m_c128Fast ? 0 : 4) | ((m_regs[0x31] & D031_FAST) ? 2 : 0) | (isVfast() ? 1 : 0);
}
bool VIC4::isPalNtsc() const { return (m_extRegs[0x2F] & 0x80) != 0; } // $D06F bit 7

// ---------------------------------------------------------------------------
// Text and bitmap modes (#467), as viciv.vhdl draws them: each raster line
// the character generator paints the row's characters, one after the
// other, into a raster buffer of 1024 pixels (FetchNextCharacter ..
// PaintDispatch and the paint FSM); the display then reads the buffer from
// TEXTXPOS, CHRXSCL ($D05A) buffer pixels per 120 physical ones (half that
// without H640).
//
// Per character (screen byte 0/1, colour byte 0/1 with CHR16):
//   glyph number: screen 0 | screen 1 bits 4-0 << 8 (13 bits)
//   width trim: screen 1 bits 7-5 (and colour 0 bit 2 for NCM)
//   colour 0: bit 7 vertical flip, 6 horizontal flip, 5 alpha, 4 GOTOX,
//             3 NCM (16 pixels of 4 bits)
//   colour 1: the colour; with ATTR (not MCM) bit 4 blink, 5 reverse,
//             6 bold, 7 underline
// A GOTOX token paints nothing: the next character goes to pixel
// glyph number bits 9-0, and for the rest of the line colour 0 bit 7 stops
// background pixels being painted, bit 6 / bit 2 force the characters to
// the background / unforce the foreground, bit 3 makes colour 1 the row
// mask (else bold + reverse swaps the palettes), screen 1 bits 7-5 are a
// full-colour glyph's Y offset, upward unless screen 1 bit 4.
// ---------------------------------------------------------------------------

void VIC4::RasterBuffer::reset(const RrbPixel& fill) {
    for (auto& h : half) {
        std::fill(std::begin(h.px), std::end(h.px), fill);
        h.src.clear();
        h.max = -1;
    }
    rowAdv.clear();
    lastRow = lastCy = lastHalf = -1;
    lastCut = false;
    written.clear();
}

bool VIC4::paintCharLine(int row, int cy, bool badline, RrbHalf& h) {
    RasterBuffer& rb = *m_rb;
    const uint8_t ctrl54 = d054();
    const bool chr16  = (ctrl54 & D054_CHR16) != 0;
    const bool fclrLo = (ctrl54 & D054_FCLRLO) != 0;
    const bool fclrHi = (ctrl54 & D054_FCLRHI) != 0;
    const uint8_t d031v = m_regs[REG_D031];
    const bool h640 = (d031v & D031_H640) != 0;
    const bool attr = (d031v & D031_ATTR) != 0;
    const bool text = !(m_regs[SCR1] & SCR1_BMM);
    const bool ecm  = (m_regs[SCR1] & SCR1_ECM) != 0;
    const bool mcm  = (m_regs[SCR2] & SCR2_MCM) != 0;
    const bool boldIsAlt = (m_extRegs[0x13] & 0x10) != 0;      // $D053 bit 4
    const bool fcolMcm   = (m_extRegs[0x23] & 0x40) != 0;      // $D063 bit 6
    const bool wrap      = !(m_extRegs[0x3C] & 0x08);          // $D07C bit 3 NORRBWRAP

    const int cols = rowChars();
    const uint32_t bpc = chr16 ? 2 : 1;
    uint32_t lineStep = getLineStep();
    if (lineStep == 0) lineStep = (uint32_t)cols * bpc;
    // first_card_of_row: each row before adds LINESTEP, or a short row's
    // length up to its $FFFF (viciv.vhdl row_advance)
    uint32_t rowOff = 0;
    for (int r = 0; r < row; ++r)
        rowOff += (r < (int)rb.rowAdv.size() && rb.rowAdv[r] >= 0) ? (uint32_t)rb.rowAdv[r] : lineStep;
    const uint32_t scr = screenPtr() + rowOff;
    const uint32_t colBase = (uint32_t)getColBase() + rowOff;
    // glyph_data_address is 20 bits: CHARPTR bits 23-20 aren't used
    const uint32_t charBase = charPtr() & 0xFFFFF;
    const uint32_t bitmapBase = charBase & (h640 ? ~0x3FFFu : ~0x1FFFu);
    const uint8_t screenCol = m_regs[BGCOL0];
    const uint8_t mc1Col = m_regs[BGCOL1], mc2Col = m_regs[BGCOL2], mc3Col = m_regs[BGCOL3];

    // The half keeps what it held: a pixel nothing paints shows what an
    // earlier line left there
    if (m_src && h.src.size() != RRB_SIZE) h.src.assign(RRB_SIZE, srcColour(PixelFetch::BACKGROUND, screenCol));
    int wr = RRB_SIZE - 1;          // raster_buffer_write_address: wraps to 0 for the first pixel
    h.max = -1;                     // nothing painted
    rb.written.clear();
    if ((int)rb.rowAdv.size() <= row) rb.rowAdv.resize(row + 1, -1);
    rb.rowAdv[row] = -1;

    // Raster time, in clocks of the 81 MHz pixel clock from the fetch start
    // (the FSM's states take one each): the screen row fetch on a badline
    // (FetchScreenRamLine, a clock per byte), FetchFirstCharacter, then per
    // character the fetch states up to PaintDispatch, which waits for the
    // paint FSM to be idle. The next line's fetch start ends the line.
    const int budget = isPalNtsc() ? RASTER_CLOCKS_NTSC : RASTER_CLOCKS_PAL;
    int clk = 1;
    if (badline) clk += 1 + cols * (int)bpc + 1;
    int dispatched = clk;           // FetchFirstCharacter's clock: the first FetchNextCharacter follows
    int readyAt = 0;                // paint_ready from this clock
    int pixClk = 0;                 // the clock of the next pixel the paint FSM writes
    bool cut = false;

    // GOTOX state for the rest of the line
    bool paintBg = true, altInv = false, forceFg = true, forceBg = false;
    uint8_t drawMask = 0xFF;
    int yOff = 0;
    bool yNeg = false;

    // The 32 KB colour RAM (the machine's; else the chip's own)
    auto colourRam = [&](uint32_t off) -> uint8_t {
        return m_colorRam ? m_colorRam[off & 0x7FFF] : m_colorRamExt[off & 0x7FFF];
    };

    for (int n = 0; n < cols && !cut; ++n) {
        const uint32_t scrAddr = scr + (uint32_t)n * bpc;
        const uint32_t colAddr = colBase + (uint32_t)n * bpc;
        const uint8_t lo = m_dmaBus ? m_dmaBus->peek8(scrAddr) : 0;
        const uint8_t hi = (chr16 && m_dmaBus) ? m_dmaBus->peek8(scrAddr + 1) : 0;
        const uint8_t c0 = chr16 ? colourRam(colAddr) : 0;
        const uint8_t c1 = colourRam(chr16 ? colAddr + 1 : colAddr);

        PixelFetch cell;
        cell.column = (uint16_t)n; cell.row = (uint16_t)row;
        cell.screenAddr = scrAddr; cell.colorAddr = colAddr & 0xFFFF;
        cell.kind = text ? PixelFetch::TEXT : PixelFetch::BITMAP;

        // --- The character's fields (FetchNextCharacter, FetchCharHighByte)
        uint16_t glyph = 0;
        int bgSel = 0;
        bool vflip = false, hflip = false, alpha = false, gotox = false, ncm = false;
        int deduct = 0;
        bool fullColour = false;
        if (text) {
            glyph = ecm ? (lo & 0x3F) : lo;
            if (ecm) bgSel = lo >> 6;
            if (chr16) {
                glyph |= (uint16_t)(hi & 0x1F) << 8;
                deduct = hi >> 5;
                vflip = c0 & 0x80; hflip = c0 & 0x40; alpha = c0 & 0x20; gotox = c0 & 0x10; ncm = c0 & 0x08;
                if (c0 & 0x04) deduct |= 8;
                fullColour = ((hi & 0x1F) == 0 ? fclrLo : fclrHi) || ncm;
                // CHARY16 on a repeated character line: the next glyph, for
                // FCLRLO, or FCLRHI above glyph 255, unless colour byte 0 bit 4
                // (viciv.vhdl FetchCharHighByte, #902)
                if (m_charY16 == 1 && ((fclrHi && (hi & 0x1F) != 0) || fclrLo) && !(c0 & 0x10))
                    glyph = (uint16_t)((glyph + 1) & 0x1FFF);
            } else {
                fullColour = fclrLo;
            }
        }

        // The fetch reaches PaintDispatch: FetchNextCharacter (and
        // FetchCharHighByte), FetchTextCell or FetchBitmapCell, the colour
        // state, PaintMemWait, PaintMemWait2, 8 glyph bytes for full colour,
        // PaintMemWait3; then it waits for paint_ready
        const int fetched = dispatched + (chr16 ? 8 : 7) + (fullColour ? 8 : 0);

        // $FFFF in a 16-bit text row: FetchTextCell marks the line short, so
        // the next row starts after this cell, and PaintMemWait3 ends the
        // line without painting it (viciv.vhdl short_line)
        if (text && chr16 && lo == 0xFF && hi == 0xFF) {
            if (dispatched + 3 < budget) rb.rowAdv[row] = (n + 1) * 2;
            break;
        }

        const int d = std::max(fetched, readyAt);
        if (d >= budget) { cut = true; break; }
        dispatched = d;

        if (gotox) {
            // PaintDispatch: a tab stop, painting nothing
            wr = ((glyph & 0x3FF) - 1) & (RRB_SIZE - 1);
            if (ncm) drawMask = c1;
            else { drawMask = 0xFF; altInv = (c1 & 0x60) == 0x60; }
            yOff = deduct & 7;
            yNeg = (glyph & 0x1000) != 0;
            paintBg = !vflip;
            forceFg = (deduct & 8) != 0;
            forceBg = hflip;
            continue;
        }

        // --- Colour and attributes (FetchTextCellColourAndSource, FetchBitmapData)
        uint8_t colour;
        bool visible = true, reverse = false, bold = false, underline = false;
        if (!text) {
            colour = attr ? c1 : (c1 & 0x0F);
        } else {
            colour = (fullColour && !attr) ? c1 : (c1 & 0x0F);
            if (mcm) {
                colour = (colour & 0x0F) | (c1 & 0xF0);
            } else if (attr) {
                const bool blinkAttr = (c1 & 0x10) != 0;
                const bool any = (c1 & 0xE0) != 0;
                if (!blinkAttr || (any && m_blinkPhase)) {
                    reverse = c1 & 0x20;
                    bold = c1 & 0x40;
                    if (!boldIsAlt && bold) colour |= 0x10;
                    underline = (c1 & 0x80) && cy == 7;
                } else if (!any) {
                    visible = m_blinkPhase;
                }
            }
        }
        const bool maskBlank = !((drawMask >> cy) & 1);
        const bool altPal = (boldIsAlt ? bold : (reverse && bold)) != altInv;
        const bool revVideo = reverse && (!bold || boldIsAlt);

        // The paint position: as the FSM, one pixel on before each is
        // written, a clock each, none once the line's time is up
        auto put = [&](uint8_t c, uint8_t bgc, uint8_t a, bool fg, bool write, bool alt, const PixelFetch* src) {
            if (cut) return;
            if (pixClk++ >= budget) { cut = true; return; }
            if (wr != RRB_SIZE - 2 || wrap) wr = (wr + 1) & (RRB_SIZE - 1);
            h.max = wr;
            if (!write) return;
            h.px[wr] = RrbPixel{c, bgc, a, fg, alt};
            rb.written.push_back((int16_t)wr);
            if (m_src && src) h.src[wr] = *src;
        };

        uint8_t bgColour = screenCol;
        switch (bgSel) { case 1: bgColour = mc1Col; break; case 2: bgColour = mc2Col; break; case 3: bgColour = mc3Col; break; }

        if (fullColour) {
            // --- FCM / NCM: 8 bytes from glyph * 64 (never CHARPTR), Y offset in rows
            const int gy = vflip ? 7 - cy : cy;
            uint32_t rowIdx = (uint32_t)glyph * 8 + (uint32_t)gy;
            rowIdx = (yNeg ? rowIdx - (uint32_t)yOff : rowIdx + (uint32_t)yOff) & 0xFFFF;
            const uint32_t rowAddr = (rowIdx << 3) & 0x7FFFF;
            uint8_t data[8];
            uint32_t addrOf[8];
            for (int i = 0; i < 8; ++i) {
                const int b = hflip ? 7 - i : i;
                addrOf[i] = rowAddr + (uint32_t)b;
                uint8_t v = m_dmaBus ? m_dmaBus->peek8(addrOf[i]) : 0;
                if (ncm && hflip) v = (uint8_t)((v << 4) | (v >> 4));
                if (!visible || maskBlank) v = 0;
                if (alpha && reverse) v ^= 0xFF;
                if (underline) v = 0xFF;
                data[i] = v;
            }
            // PaintFullColour: reverse shows the foreground through transparent pixels
            const bool revBg = revVideo && !alpha;
            const uint8_t transparent = revBg ? colour : bgColour;
            const int width = ncm ? 16 - deduct : 8 - (deduct & 7);
            // PaintFullColour, then a pixel a clock, then Idle
            pixClk = d + 2;
            readyAt = d + 3 + width;
            PixelFetch f = cell;
            f.mode = ncm ? PixelFetch::NCM : PixelFetch::FCM;
            f.charNum = glyph; f.charRow = (uint8_t)gy;
            for (int p = 0; p < width; ++p) {
                const int byte = ncm ? p >> 1 : p;
                const uint8_t v = data[byte & 7];
                const uint8_t pix = ncm ? ((p & 1) ? v >> 4 : v & 0x0F) : v;
                f.dataAddr = addrOf[byte & 7];
                f.bits = ncm ? 4 : 8;
                f.bit = ncm ? (uint8_t)((((p & 1) != 0) != hflip) ? 4 : 0) : 0;
                if (pix == 0) {
                    f.color = transparent;
                    put(transparent, bgColour, 0xFF, forceFg, paintBg, revBg ? false : altPal, &f);
                } else if (!alpha) {
                    const uint8_t c = ncm ? (pix == 0x0F ? colour : (uint8_t)((colour & 0xF0) | pix))
                                          : (pix == 0xFF ? colour : pix);
                    f.color = c;
                    put(c, bgColour, 0xFF, !forceBg, true, altPal, &f);
                } else {
                    const uint8_t a = ncm ? (uint8_t)((pix << 4) | ((pix & 1) ? 0x0F : 0)) : pix;
                    const bool top = ncm ? (pix & 0x08) : (pix & 0x80);
                    f.color = colour;
                    put(colour, bgColour, a, (top || forceFg) && !forceBg, true, altPal, &f);
                }
            }
            continue;
        }

        // --- One or two bits per pixel (PaintMono / PaintMultiColour)
        uint8_t fg, bg, mc1 = 0, mc2 = 0;
        bool multi = false;
        uint32_t dataAddr;
        if (text) {
            const int gy = vflip ? 7 - cy : cy;
            dataAddr = (charBase + (uint32_t)glyph * 8 + (uint32_t)gy) & 0xFFFFF;
            cell.charNum = glyph; cell.charRow = (uint8_t)gy;
            if (!mcm) {
                fg = colour; bg = ecm ? bgColour : screenCol;
            } else if (ecm) {
                fg = bg = 0; multi = true;                  // illegal: all black
            } else {
                fg = fcolMcm ? colour : (colour & 0x07);
                bg = screenCol; mc1 = mc2Col; mc2 = mc1Col;
                multi = (colour & 0x08) != 0;               // colours 8-15 only
            }
        } else {
            // Bitmap: the cell's 8 bytes at bitmap base + card * 8 (16-bit
            // screen RAM counts two cards a cell)
            dataAddr = (bitmapBase + ((uint32_t)n * bpc + rowOff) * 8 + (uint32_t)cy) & 0xFFFFF;
            cell.charRow = (uint8_t)cy;
            const uint8_t bfg = chr16 ? lo : (uint8_t)(lo >> 4);
            const uint8_t bbg = chr16 ? hi : (uint8_t)(lo & 0x0F);
            if (ecm) { fg = bg = mc1 = mc2 = 0; multi = mcm; }
            else if (!mcm) { fg = bfg; bg = bbg; }
            else { bg = screenCol; mc2 = bfg; mc1 = bbg; fg = colour; multi = true; }
        }
        uint8_t data = text ? vicivPeek(dataAddr) : (m_dmaBus ? m_dmaBus->peek8(dataAddr) : 0);
        if (revVideo) data ^= 0xFF;
        if (!visible || maskBlank) data = 0;
        if (underline) data = 0xFF;

        PixelFetch f = cell;
        f.dataAddr = dataAddr;
        if (!multi) {
            const int width = 8 - (deduct & 7);
            // PaintMono, PaintMonoDrive, a pixel a clock, then Idle
            pixClk = d + 3;
            readyAt = d + 4 + width;
            f.mode = (text && ecm) ? PixelFetch::ECM : PixelFetch::HIRES;
            f.bits = 1;
            for (int p = 0; p < width; ++p) {
                const int bit = hflip ? p : 7 - p;
                const bool on = (data >> bit) & 1;
                f.bit = (uint8_t)bit; f.color = on ? fg : bg;
                put(on ? fg : bg, bg, 0xFF, on ? !forceBg : !forceFg, on || paintBg, altPal, &f);
            }
        } else {
            const int pairs = (8 - (deduct & 7)) / 2;
            // PaintMultiColour, PaintMultiColourDrive, Bits and Hold a pixel each
            pixClk = d + 3;
            readyAt = d + 4 + 2 * pairs;
            f.mode = PixelFetch::MULTICOLOR;
            f.bits = 2;
            for (int k = 0; k < pairs; ++k) {
                // viciv.vhdl's paint buffer: without the flip the bits
                // reversed, two at a time from bit 0 ("01" = bit 7 set)
                int code, lowBit;
                if (!hflip) { lowBit = 6 - 2 * k; code = ((data >> (lowBit + 1)) & 1) | (((data >> lowBit) & 1) << 1); }
                else        { lowBit = 2 * k;     code = (data >> lowBit) & 3; }
                const uint8_t c = code == 0 ? bg : code == 1 ? mc1 : code == 2 ? mc2 : fg;
                f.bit = (uint8_t)lowBit; f.color = c;
                for (int h = 0; h < 2; ++h)
                    put(c, bg, 0xFF, code == 0 ? !forceFg : !forceBg, code != 0 || paintBg, altPal, &f);
            }
        }
    }
    return cut;
}

int VIC4::rowChars() const {
    // $D05E with $D063 bits 5-4 (CHRCOUNT, 10 bits); 0 reads as the
    // legacy width
    const int n = (int)m_extRegs[0x1E] | ((int)(m_extRegs[0x23] & 0x30) << 4);
    if (n) return n;
    return (m_regs[REG_D031] & D031_H640) ? 80 : 40;
}

void VIC4::renderTextModes(uint32_t* buf) {
    textFill(buf);
    TextFetch tf = beginTextFetch();
    for (int fy = tf.fy0; fy < tf.fy1; ++fy)
        if (const RrbHalf* h = fetchTextLine(fy, tf)) composeTextLine(buf, fy, *h);
}

// The border over the lines being drawn and the screen colour inside it:
// what a pixel no cell paints and the text doesn't reach shows
void VIC4::textFill(uint32_t* buf) {
    const uint8_t chBank = getChargenPalBank();
    const uint32_t borderCol = paletteRgb(m_regs[EXTCOL], chBank);
    const uint32_t bgCol     = paletteRgb(m_regs[BGCOL0], chBank);
    for (int i = pClip0() * V4_FRAME_W; i < pClip1() * V4_FRAME_W; ++i) buf[i] = borderCol;
    clearFgMaskV4();
    const Geometry geo = geometry();
    noteSrcFill((size_t)pClip0() * V4_FRAME_W, (size_t)pClip1() * V4_FRAME_W, srcColour(PixelFetch::BORDER, m_regs[EXTCOL]));
    const PixelFetch bgSrc = srcColour(PixelFetch::BACKGROUND, m_regs[BGCOL0]);
    for (int fy = std::max(geo.y0, pClip0()); fy < std::min(geo.y1, pClip1()); ++fy) {
        uint32_t* line = buf + (size_t)fy * V4_FRAME_W;
        std::fill(line + geo.x0, line + geo.x1, bgCol);
        noteSrcFill((size_t)fy * V4_FRAME_W + geo.x0, (size_t)fy * V4_FRAME_W + geo.x1, bgSrc);
    }
}

VIC4::TextFetch VIC4::beginTextFetch() {
    const Geometry geo = geometry();
    TextFetch tf;
    tf.rows = getDispRows();
    charLineMap(geo.textY, tf.rows);
    tf.fy0 = std::max(geo.y0, pClip0());
    tf.fy1 = std::min(geo.y1, pClip1());
    tf.bgSrc = srcColour(PixelFetch::BACKGROUND, m_regs[BGCOL0]);
    return tf;
}

// The fetch: what viciv.vhdl's character generator puts in the raster
// buffer for frame line `fy`, from memory as it is now. Nullptr above or
// below the text. (m_src only says whether sources are tracked here.)
const VIC4::RrbHalf* VIC4::fetchTextLine(int fy, TextFetch& tf) {
    while (tf.row < tf.rows && m_rowEnd[tf.row] <= fy) ++tf.row;
    if (tf.row >= tf.rows || fy < m_rowStart[tf.row]) return nullptr;   // above or below the text
    const int row = tf.row, cy = m_charLine[fy];
    // The raster buffer carries from line to line through the frame.
    // viciv.vhdl paints every physical line into the other half. A line
    // repeating the last one's row and character line paints the same
    // pixels, unless the last ran out of time (a badline's screen fetch
    // comes first), so those are copied across.
    RasterBuffer& rb = *m_rb;
    const int hi = fy & 1;
    RrbHalf& h = rb.half[hi];
    // $D07A bit 4 CHARY16: a line repeating the last one's character line
    // (charrow_repeated: the second physical line of a V200 row) reads the
    // character ROM's second 2 KB and, in 16-bit text, the glyph after a
    // full-colour one (#902), so it paints pixels of its own
    const bool y16 = (m_extRegs[0x3A] & 0x10) != 0;
    const bool repeated = row == rb.lastRow && cy == rb.lastCy;
    if (y16) {
        m_charY16 = repeated ? 1 : 0;
        rb.lastCut = paintCharLine(row, cy, row != rb.lastRow, h);
        m_charY16 = -1;
        rb.lastRow = row; rb.lastCy = cy;
        tf.canReplay = false;
    } else if (tf.canReplay && repeated && !rb.lastCut) {
        if (rb.lastHalf != hi) {
            const RrbHalf& o = rb.half[rb.lastHalf];
            for (int16_t i : rb.written) h.px[i] = o.px[i];
            if (m_src && o.src.size() == RRB_SIZE) {
                if (h.src.size() != RRB_SIZE) h.src.assign(RRB_SIZE, tf.bgSrc);
                for (int16_t i : rb.written) h.src[i] = o.src[i];
            }
            h.max = o.max;
        }
    } else {
        rb.lastCut = paintCharLine(row, cy, row != rb.lastRow, h);
        rb.lastRow = row; rb.lastCy = cy;
        tf.canReplay = true;
    }
    rb.lastHalf = hi;
    return &h;
}

// The display: frame line `fy` read out of a raster buffer half from TEXTXPOS
void VIC4::composeTextLine(uint32_t* buf, int fy, const RrbHalf& h) {
    const uint8_t chBank = getChargenPalBank(), altBank = getAltPalBank();
    const Geometry geo = geometry();
    const bool h640 = (m_regs[REG_D031] & D031_H640) != 0;
    const bool alphaOn = (d054() & D054_ALPHEN) != 0;
    const uint32_t scale = h640 ? m_extRegs[0x1A] : (uint32_t)(m_extRegs[0x1A] >> 1);   // CHRXSCL
    uint32_t* line = buf + (size_t)fy * V4_FRAME_W;
    // The display reads the buffer from TEXTXPOS while it holds pixels
    uint32_t sub = 0;
    int addr = 0;
    for (int x = std::max(geo.textX, geo.x0); x < geo.x1; ++x) {
        // pixels left of the window were read too
        if (x == std::max(geo.textX, geo.x0) && geo.textX < geo.x0) {
            const uint64_t k = (uint64_t)(geo.x0 - geo.textX) * scale;
            addr = (int)(k / 120); sub = (uint32_t)(k % 120);
        }
        if (addr > h.max) break;
        const RrbPixel& p = h.px[addr & (RRB_SIZE - 1)];
        const uint8_t bank = p.alt ? altBank : chBank;
        uint32_t rgb = paletteRgb(p.colour, bank);
        if (alphaOn && p.alpha != 0xFF) {
            const uint32_t b = paletteRgb(p.bg, bank);
            auto mix = [&](int sh) {
                const uint32_t f1 = (rgb >> sh) & 0xFF, f0 = (b >> sh) & 0xFF;
                return ((f1 * p.alpha + f0 * (255u - p.alpha)) / 255u) << sh;
            };
            rgb = 0xFF000000u | mix(16) | mix(8) | mix(0);
        }
        line[x] = rgb;
        m_fgMaskV4[(size_t)fy * V4_FRAME_W + x] = p.fg;
        if (m_src && h.src.size() == RRB_SIZE) m_src[(size_t)fy * V4_FRAME_W + x] = h.src[addr & (RRB_SIZE - 1)];
        sub += scale;
        while (sub >= 120) { sub -= 120; ++addr; }
    }
}
//
// Extensions over VIC-II:
//   $D055 SPRHGTEN:  per-sprite extended height enable
//   $D056 SPRHGHT:   shared extended height (0-255 pixels)
//   $D057 SPRX64EN:  per-sprite 64-pixel-wide mode (8 bytes/row)
//   $D06B SPR16EN:   per-sprite 16-colour mode (4 bits/pixel)
//   $D06C-$D06E SPRPTRADR: 24-bit sprite pointer base address
//   $D06E.7 SPRPTR16: 16-bit sprite pointers (2 bytes each)
//   $D077 SPRYMSBS:  per-sprite Y position bit 8
// ---------------------------------------------------------------------------

VIC4::SpriteShape VIC4::spriteShape(int sp) const {
    SpriteShape s;
    const int rawY = m_regs[SP0Y + sp * 2] | ((m_extRegs[0x37] & (1 << sp)) ? 0x100 : 0);   // $D077 Y bit 8
    s.fy0 = V4_DISPLAY_Y + (rawY - SPRITE_Y_ORIGIN) * 2;      // VIC-II lines: two frame lines
    s.pxH = (m_regs[YXPAND] & (1 << sp)) ? 4 : 2;             // frame lines per sprite row
    s.height = (m_extRegs[0x15] & (1 << sp)) ? (int)m_extRegs[0x16] : 21;   // $D055/$D056
    s.bpr = (m_extRegs[0x17] & (1 << sp)) ? 8 : 3;            // $D057: 64 wide
    return s;
}

bool VIC4::SpriteShape::rowInClip(int r, int clip0, int clip1) const {
    return !(fy0 + (r + 1) * pxH <= clip0 || fy0 + r * pxH >= clip1);
}

void VIC4::fetchSprites(LineJob& j) const {
    for (int sp = 0; sp < 8; ++sp) {
        SpriteRows& sr = j.spr[sp];
        sr.r0 = sr.r1 = 0;
        if (!m_dmaBus || !(m_regs[SPENA] & (1 << sp))) continue;
        const SpriteShape sh = spriteShape(sp);
        int r0 = -1, r1 = -1;
        for (int r = 0; r < sh.height; ++r)
            if (sh.rowInClip(r, pClip0(), pClip1())) { if (r0 < 0) r0 = r; r1 = r + 1; }
        if (r0 < 0) continue;
        sr.addr = spriteDataAddr(sp);
        sr.r0 = r0; sr.r1 = r1;
        sr.bytes.resize((size_t)(r1 - r0) * sh.bpr);
        for (size_t i = 0; i < sr.bytes.size(); ++i)
            sr.bytes[i] = m_dmaBus->peek8(sr.addr + (uint32_t)(r0 * sh.bpr) + (uint32_t)i);
    }
}

void VIC4::renderSpritesV4(uint32_t* buf) {
    if ((!m_dmaBus && !m_job) || !m_regs[SPENA]) return;

    uint8_t sprPalBank = getSprPalBank();
    uint8_t sprXSMsbs = m_extRegs[0x1F]; // $D05F: per-sprite X bit 9 (SPR640)
    uint8_t spr16En   = m_extRegs[0x2B]; // $D06B: per-sprite 16-colour

    // $D054 bit 4 SPR640: sprite X and pixels in physical (640) pixels;
    // otherwise VIC-II resolution, each sprite pixel two physical pixels wide.
    // viciv.vhdl: the sprite X counter starts one pixel after the physical
    // pixel counter reaches $D067 (sprite_first_x), or at pixel 0 with SPR640.
    // The frame draws the text area (physical TEXTXPOS) at V4_DISPLAY_X.
    bool spr640 = (d054() & D054_SPRH640) != 0;
    int  xScale = spr640 ? 1 : 2;
    int  xStart = spr640 ? 0 : (int)m_extRegs[0x27] + 1;
    const Geometry geo = geometry();       // the border covers sprites


    uint32_t mc0 = paletteRgb(m_regs[SPMC0], sprPalBank);
    uint32_t mc1 = paletteRgb(m_regs[SPMC1], sprPalBank);

    const size_t frame = (size_t)V4_FRAME_W * V4_FRAME_H;
    if (m_sprCol.size() < frame) { m_sprCol.assign(frame, 0); m_sprOwner.assign(frame, -1); }
    uint32_t* col = m_sprCol.data();
    int8_t* owner = m_sprOwner.data();
    const size_t from = (size_t)pClip0() * V4_FRAME_W, to = (size_t)pClip1() * V4_FRAME_W;
    std::fill(owner + from, owner + to, (int8_t)-1);
    if (m_src && m_sprSrc.size() < frame) m_sprSrc.resize(frame);

    for (int sp = 7; sp >= 0; --sp) {                       // 0 drawn last -> on top
        if (!(m_regs[SPENA] & (1 << sp))) continue;

        int rawX = m_regs[SP0X + sp * 2] | ((m_regs[MSIGX] & (1 << sp)) ? 0x100 : 0);
        if (spr640 && (sprXSMsbs & (1 << sp))) rawX |= 0x200;
        const SpriteShape sh = spriteShape(sp);
        int fx0 = frameXOf(xStart + rawX * xScale);
        const int fy0 = sh.fy0;

        bool xExp   = (m_regs[XXPAND] & (1 << sp)) != 0;
        bool is16   = (spr16En  & (1 << sp)) != 0;
        bool multi  = !is16 && (m_regs[SPMC] & (1 << sp)) != 0;
        const int height = sh.height;
        const int bytesPerRow = sh.bpr;
        // Logical pixels per row: 4 bits each in 16-colour mode (6 or 16 wide)
        int width = is16 ? bytesPerRow * 2 : bytesPerRow * 8;
        int pxW = xScale * (xExp ? 2 : 1);                   // physical pixels per sprite pixel
        const int pxH = sh.pxH;

        // $D06C-$D06E, the $DD00 bank (#461); on the render thread, as fetched
        const SpriteRows* fetched = m_job ? &m_job->spr[sp] : nullptr;
        const uint32_t dataAddr = fetched ? fetched->addr : spriteDataAddr(sp);

        uint32_t spColor = paletteRgb(m_regs[SP0COL + sp], sprPalBank);
        const uint32_t mcCols[4] = {0, mc0, spColor, mc1};

        for (int r = 0; r < height; ++r) {
            if (!sh.rowInClip(r, pClip0(), pClip1())) continue;
            uint8_t row[8];
            bool any = false;
            for (int i = 0; i < bytesPerRow; ++i) {
                row[i] = fetched ? fetched->bytes[(size_t)(r - fetched->r0) * bytesPerRow + i]
                                 : m_dmaBus->peek8(dataAddr + r * bytesPerRow + i);
                any |= row[i] != 0;
            }
            if (!any) continue;
            for (int x = 0; x < width; ++x) {
                uint32_t c;
                PixelFetch f;
                if (m_src) {
                    f.kind = PixelFetch::SPRITE; f.sprite = (int8_t)sp;
                    f.column = (uint16_t)x; f.row = (uint16_t)r;
                }
                if (is16) {
                    uint8_t byte = row[x >> 1];
                    uint8_t nib = (x & 1) ? (byte & 0x0F) : (byte >> 4);
                    if (!nib) continue;                      // 0 = transparent
                    c = paletteRgb((uint8_t)(sp * 16 + nib), sprPalBank);
                    f.mode = PixelFetch::SIXTEEN; f.dataAddr = dataAddr + r * bytesPerRow + (x >> 1);
                    f.bit = (x & 1) ? 0 : 4; f.bits = 4; f.color = (uint8_t)(sp * 16 + nib);
                } else if (multi) {
                    int pair = x & ~1;
                    int sel = (row[pair >> 3] >> (6 - (pair & 7))) & 3;
                    if (!sel) continue;
                    c = mcCols[sel];
                    const uint8_t idx[4] = {0, m_regs[SPMC0], m_regs[SP0COL + sp], m_regs[SPMC1]};
                    f.mode = PixelFetch::MULTICOLOR; f.dataAddr = dataAddr + r * bytesPerRow + (pair >> 3);
                    f.bit = (uint8_t)(6 - (pair & 7)); f.bits = 2; f.color = idx[sel];
                } else {
                    if (!((row[x >> 3] >> (7 - (x & 7))) & 1)) continue;
                    c = spColor;
                    f.mode = PixelFetch::HIRES; f.dataAddr = dataAddr + r * bytesPerRow + (x >> 3);
                    f.bit = (uint8_t)(7 - (x & 7)); f.bits = 1; f.color = m_regs[SP0COL + sp];
                }
                for (int dy = 0; dy < pxH; ++dy) {
                    int py = fy0 + r * pxH + dy;
                    if (py < geo.y0 || py >= geo.y1 || clipLine(py)) continue;
                    for (int dx = 0; dx < pxW; ++dx) {
                        int px = fx0 + x * pxW + dx;
                        if (px < geo.x0 || px >= geo.x1) continue;
                        col[(size_t)py * V4_FRAME_W + px] = c;
                        owner[(size_t)py * V4_FRAME_W + px] = (int8_t)sp;
                        if (m_src) m_sprSrc[(size_t)py * V4_FRAME_W + px] = f;
                    }
                }
            }
        }
    }

    bool haveMask = m_fgMaskV4.size() == frame;
    for (size_t i = from; i < to; ++i) {
        int sp = owner[i];
        if (sp < 0) continue;
        if (haveMask && (m_regs[SPBGPR] & (1 << sp)) && m_fgMaskV4[i]) continue;
        buf[i] = col[i];
        if (m_src) m_src[i] = m_sprSrc[i];
    }
}

// ---------------------------------------------------------------------------
// Line by line (viciv.vhdl's line buffer)
// ---------------------------------------------------------------------------

bool VIC4::LineRegs::sameBut20(const LineRegs& o) const {
    // Not compared: what drawing does not use and the VIC changes itself
    // (the light pen $D013/$D014, the IRQ flags and mask $D019/$D01A, the
    // collisions $D01E/$D01F), and $D020, drawn from the border writes
    static const bool SKIP[64] = {
        false, false, false, false, false, false, false, false,
        false, false, false, false, false, false, false, false,
        false, false, false, true,  true,  false, false, false,
        false, true,  true,  false, false, false, true,  true,
        true,
    };
    if (bank != o.bank || locked != o.locked || borderLeft != o.borderLeft || borderRight != o.borderRight ||
        std::memcmp(ext, o.ext, sizeof(ext)) != 0) return false;
    for (int i = 0; i < 64; ++i)
        if (!SKIP[i] && regs[i] != o.regs[i]) return false;
    return true;
}

void VIC4::captureRegs(LineRegs& r) const {
    std::memcpy(r.regs, m_regs, sizeof(r.regs));
    std::memcpy(r.ext, m_extRegs, sizeof(r.ext));
    r.bank = m_bankBase;
    r.locked = m_locked;
    r.borderLeft = (int16_t)m_borderLeft;
    r.borderRight = (int16_t)m_borderRight;
}

void VIC4::loadRegs(const LineRegs& r) {
    std::memcpy(m_regs, r.regs, sizeof(r.regs));
    std::memcpy(m_extRegs, r.ext, sizeof(r.ext));
    m_bankBase = r.bank;
    m_locked = r.locked;
    m_borderLeft = r.borderLeft;
    m_borderRight = r.borderRight;
}

void VIC4::onLineStart() {
    // Line `m_rasterLine` was assembled during the line before: the registers
    // as that one ended
    if (m_rasterLine == 0) {
        // The VIC-III blink attribute: viciv_blink_phase flips every 31 frames
        if (++m_blinkFrames == 31) { m_blinkFrames = 0; m_blinkPhase = !m_blinkPhase; }
        std::swap(m_frames[0], m_frames[1]);
        m_frames[0].clear();
        m_frames[0].fromTop = true;
        m_frames[0].border0 = m_regs[EXTCOL];
    }
    if (m_rasterLine == 0) {
        // A frame drawn line by line is complete (once the render thread
        // has drawn its last lines): its border, then shown
        if (m_liveFromTop) {
            drainRenderThread();
            size_t next = 0;
            uint8_t colour = m_frames[1].border0;
            const bool src = m_srcTracking && m_srcLive.size() == m_liveFrame.size();
            if (!m_frames[1].borders.empty())
                paintBorderRows(m_liveFrame.data(), m_frames[1], next, colour, 0, FRAME_H, m_liveWin.data(),
                                src ? m_srcLive.data() : nullptr);
            std::swap(m_liveFrame, m_shownFrame);
            if (src) std::swap(m_srcLive, m_srcShown);
            m_shownValid = true;
            ++m_framesDone;
        }
        if (m_liveFrames > 0 && --m_liveFrames == 0) m_shownValid = false;   // nobody watching
        m_liveFromTop = m_liveFrames > 0;
        if (m_liveFromTop) {
            m_liveFrame.resize((size_t)V4_FRAME_W * V4_FRAME_H);
            m_liveWin.assign(V4_FRAME_H, Span{0, 0});
        }
    }
    FrameRegs& f = m_frames[0];
    if (f.fromTop) {
        LineRegs now;
        captureRegs(now);
        if (f.states.empty() || !f.states.back().sameBut20(now)) f.states.push_back(now);
        f.lineState.push_back((uint16_t)(f.states.size() - 1));
    }
    if (m_liveFromTop) {
        const int y = (int)m_rasterLine - FIRST_FRAME_LINE;
        if (y >= 0 && y < FRAME_H) {
            m_clipY0 = y; m_clipY1 = y + 1;
            srcTarget(m_srcLive);
            m_rb = &m_rbLive;
            // Text and bitmap modes on the render thread, locked or not;
            // bitplanes here, after the lines queued
            if (m_threadEnabled && !(m_regs[REG_D031] & D031_BPM)) {
                queueLiveLine();
            } else {
                drainRenderThread();
                renderWithRegisters(m_liveFrame.data());
            }
            m_rb = &m_rbShown;
            m_src = nullptr;
            m_clipY0 = 0; m_clipY1 = FRAME_H;
            m_liveWin[2 * y] = borderSpan(2 * y);
            m_liveWin[2 * y + 1] = borderSpan(2 * y + 1);
        }
    }
}

int VIC4::beamFrameX() const {
    // The VIC-II X of this cycle (VICE's tables), frame X = X + 8, doubled
    int x = cycleXpos((int)rasterCycle());
    if (x >= 0x180) x -= 0x200;                 // the right border wraps to the left
    return std::clamp((x + 8) * 2, 0, (int)V4_FRAME_W);
}

void VIC4::paintBorderRows(uint32_t* buf, const FrameRegs& f, size_t& next, uint8_t& colour,
                           int y0, int y1, const Span* win, PixelFetch* src) {
    auto rgba = [&](uint8_t c) { return paletteRgb(c, getChargenPalBank()); };
    for (int y = y0; y < y1; ++y) {
        const int line = y + FIRST_FRAME_LINE;
        while (next < f.borders.size() && f.borders[next].line < line) colour = f.borders[next++].val;
        size_t n = next;
        uint8_t c = colour;
        for (int h = 0; h < 2; ++h) {               // the raster line's two frame lines
            const int fy = y * 2 + h;
            const int wx0 = win[fy].first, wx1 = win[fy].second;
            uint32_t* row = buf + (size_t)fy * V4_FRAME_W;
            n = next; c = colour;
            int x = 0;
            PixelFetch* srow = src ? src + (size_t)fy * V4_FRAME_W : nullptr;
            auto paint = [&](int to) {
                const uint32_t rgb = rgba(c);
                const PixelFetch b = srcColour(PixelFetch::BORDER, c);
                for (; x < to; ++x)
                    if (x < wx0 || x >= wx1) {
                        row[x] = rgb;
                        if (srow) srow[x] = b;
                    }
            };
            while (n < f.borders.size() && f.borders[n].line == line) {
                paint(f.borders[n].x);
                c = f.borders[n++].val;
            }
            paint(V4_FRAME_W);
        }
        next = n; colour = c;
    }
}

void VIC4::renderFrame(uint32_t* buffer) {
    // A frame is read with the render thread idle: the shown frame and its
    // sources are complete whatever the thread's timing (it never writes
    // them; this keeps it so for anything reading after a stop)
    drainRenderThread();
    m_liveFrames = LIVE_FRAMES;
    if (m_shownValid) {
        const bool fresh = m_framesDone != m_framesSeen;
        m_framesSeen = m_framesDone;
        m_staleCalls = fresh ? 0 : m_staleCalls + 1;
        if (m_staleCalls < STALE_CALLS) {
            std::copy(m_shownFrame.begin(), m_shownFrame.end(), buffer);
            return;
        }
    }
    renderRecorded(buffer);
}

void VIC4::renderRecorded(uint32_t* buffer) {
    // The last whole frame, line by line, if its registers changed during
    // it; otherwise the registers as they are now (as when paused)
    const FrameRegs& f = m_frames[1];
    srcTarget(m_srcShown);
    if (!f.fromTop || f.lineState.empty() || (f.states.size() <= 1 && f.borders.empty())) {
        m_clipY0 = 0; m_clipY1 = FRAME_H;
        renderWithRegisters(buffer);
        m_src = nullptr;
        return;
    }
    LineRegs live;
    captureRegs(live);
    auto stateOf = [&](int y) {
        const size_t line = (size_t)std::max(0, y + FIRST_FRAME_LINE);
        return f.lineState[std::min(line, f.lineState.size() - 1)];
    };
    size_t next = 0;
    uint8_t colour = f.border0;
    std::vector<Span> win(V4_FRAME_H);
    for (int y = 0; y < FRAME_H;) {
        const uint16_t s = stateOf(y);
        int y1 = y + 1;
        while (y1 < FRAME_H && stateOf(y1) == s) ++y1;
        loadRegs(f.states[s]);
        m_clipY0 = y; m_clipY1 = y1;
        renderWithRegisters(buffer);
        for (int r = 2 * y; r < 2 * y1; ++r) win[r] = borderSpan(r);
        if (!f.borders.empty()) paintBorderRows(buffer, f, next, colour, y, y1, win.data(), m_src);
        y = y1;
    }
    m_src = nullptr;
    loadRegs(live);
    m_clipY0 = 0; m_clipY1 = FRAME_H;
}

void VIC4::renderWithRegisters(uint32_t* buffer) {
    // The raster buffer starts each frame with the screen colour (the
    // hardware has what the lines above the text painted)
    if (m_clipY0 == 0) m_rb->reset(RrbPixel{m_regs[BGCOL0], m_regs[BGCOL0], 0xFF, false, false});

    // Check for bitplane mode with 16-colour extensions
    // Bitplanes (16-colour pairs per $D071, the others one bit per plane)
    if (m_regs[REG_D031] & D031_BPM) {
        renderBitplanes16(buffer);
        renderSpritesV4(buffer);
        return;
    }

    // Text and bitmap modes, every attribute and the raster rewrite buffer
    renderTextModes(buffer);
    renderSpritesV4(buffer);
}

// ---------------------------------------------------------------------------
// 16-colour bitplane rendering ($D071 BP16ENS)
//
// Each pair of enabled bitplanes (0+1, 2+3, 4+5, 6+7) forms a 4-bit layer.
// The lower plane in the pair provides the low 2 bits, the upper provides
// the high 2 bits, yielding a 4-bit colour index per layer.
// Layers are composited: higher-numbered layers on top, colour 0 transparent.
// ---------------------------------------------------------------------------

void VIC4::renderBitplanes16(uint32_t* buf) {
    const uint8_t bpPal = getChargenPalBank();   // bitplanes.vhdl: the character generator's pixels
    uint32_t borderCol = paletteRgb(m_regs[EXTCOL], bpPal);
    uint32_t bgCol     = paletteRgb(m_regs[BGCOL0], bpPal);
    for (int i = pClip0() * V4_FRAME_W; i < pClip1() * V4_FRAME_W; ++i) buf[i] = borderCol;
    clearFgMaskV4();
    // From the character generator's start, inside the border
    const Geometry geo = geometry();
    noteSrcFill((size_t)pClip0() * V4_FRAME_W, (size_t)pClip1() * V4_FRAME_W, srcColour(PixelFetch::BORDER, m_regs[EXTCOL]));
    for (int y = std::max(geo.y0, pClip0()); y < std::min(geo.y1, pClip1()); ++y) {
        std::fill(buf + (size_t)y * V4_FRAME_W + geo.x0, buf + (size_t)y * V4_FRAME_W + geo.x1, bgCol);
        noteSrcFill((size_t)y * V4_FRAME_W + geo.x0, (size_t)y * V4_FRAME_W + geo.x1, srcColour(PixelFetch::BACKGROUND, m_regs[BGCOL0]));
    }

    uint8_t bpEnable = m_regs[REG_BPEN];
    uint8_t bpComp   = m_regs[0x3B];
    uint8_t bp16ens  = m_extRegs[0x31];   // $D071
    const bool h640 = (m_regs[REG_D031] & D031_H640) != 0;
    const bool v400 = (m_regs[REG_D031] & D031_V400) != 0;
    const int pixScale = h640 ? 1 : 2;
    const int width = h640 ? 640 : 320;

    // bitplanes.vhdl: drawing starts at the display's top-left (sprite X 24,
    // raster $33), moved by $D03C/$D03D (signed; VIC-II pixels and lines,
    // physical pixels in H640). Memory is in 8x8 cards, as the C64 bitmap:
    // line r of the plane at (r mod 8) + (r div 8) * 320 (640 in H640), each
    // card 8 bytes across.
    const int left = V4_DISPLAY_X + (int8_t)m_regs[0x3C] * pixScale;
    const int top = DISPLAY_Y + (int8_t)m_regs[0x3D];        // raster row
    const int stride = width;
    // viciv.vhdl: address bits 19-17 from $D07C, bit 16 the plane's parity
    // (odd planes from the second 64 KB), bits 15-13 from the even scan set
    // (bits 3-1), or in V400 on even fine lines the odd set (bits 7-5)
    const uint32_t bankBase = (uint32_t)(m_extRegs[0x34] & 0x07) << 17;

    for (int fy = std::max(geo.y0, pClip0()); fy < std::min(geo.y1, pClip1()); ++fy) {
        const int line = fy / 2 - top;
        if (line < 0) continue;
        const bool oddSet = v400 && (fy & 1) == 0;
        const uint32_t lineOff = (uint32_t)(line & 7) + (uint32_t)(line >> 3) * stride;
        uint32_t addr[8];
        uint32_t sets = 0;                  // for the pixel sources (see m_srcLive)
        for (int bp = 0; bp < 8; ++bp) {
            const uint8_t reg = m_regs[0x33 + bp];
            const uint32_t set = oddSet ? (reg >> 5) & 0x07 : (reg >> 1) & 0x07;
            addr[bp] = bankBase | ((uint32_t)(bp & 1) << 16) | (set << 13);
            sets |= set << (3 * bp);
        }
        PixelFetch planes;
        planes.kind = PixelFetch::BITPLANE;
        planes.screenAddr = sets | (uint32_t)(m_extRegs[0x34] & 0x07) << 24;
        planes.colorAddr = bpEnable;
        planes.row = (uint16_t)line;
        uint32_t* row = buf + (size_t)fy * V4_FRAME_W;
        for (int x = 0; x < width; ++x) {
            const int fx = left + x * pixScale;
            if (fx + pixScale <= geo.x0 || fx >= geo.x1) continue;
            const uint32_t off = lineOff + (uint32_t)(x >> 3) * 8;
            const int bitIdx = 7 - (x & 7);
            // bitplanes.vhdl: the pixel starts as the border colour (viciv.vhdl
            // draws the border under bitplanes), then planes 0-7 in turn: a
            // plane sets its bit (its complement if disabled); a 16-colour
            // plane ($D071) sets bits (i mod 4)+3..(i mod 4) to its 4-bit
            // pixel unless that is 0. Plane 2 is the foreground flag.
            uint8_t finalColor = m_regs[EXTCOL];
            bool fg = false;
            for (int bp = 0; bp < 8; ++bp) {
                const uint8_t m = (uint8_t)(1 << bp);
                if (!(bpEnable & m)) {
                    finalColor = (uint8_t)((finalColor & ~m) | (bpComp & m));
                    if (bp == 2) fg = (bpComp & m) != 0;
                } else if (!(bp16ens & m)) {
                    const bool bit = (((vicivPeek(addr[bp] + off) >> bitIdx) & 1) != 0) != ((bpComp & m) != 0);
                    finalColor = (uint8_t)((finalColor & ~m) | (bit ? m : 0));
                    if (bp == 2) fg = bit;
                } else {
                    // bitplane.vhdl's 16-colour stream: a byte's low nibble,
                    // then 0 till the next byte (taken as one byte every two
                    // pixels, bytes 8 apart as the fetch steps them)
                    const uint8_t nib = (x & 1) ? 0 : (vicivPeek(addr[bp] + lineOff + (uint32_t)(x >> 1) * 8) & 0x0F);
                    const int sh = bp & 3;
                    if (nib) finalColor = (uint8_t)((finalColor & ~(0x0F << sh)) | (nib << sh));
                }
            }
            const uint32_t color = paletteRgb(finalColor, bpPal);
            planes.dataAddr = off; planes.column = (uint16_t)x;
            planes.bit = (uint8_t)bitIdx; planes.bits = 1; planes.color = finalColor;
            for (int s2 = 0; s2 < pixScale; ++s2)
                if (fx + s2 >= geo.x0 && fx + s2 < geo.x1) {
                    row[fx + s2] = color;
                    m_fgMaskV4[(size_t)fy * V4_FRAME_W + fx + s2] = fg;
                    noteSrc(fx + s2, fy, planes);
                }
        }
    }
}

// ---------------------------------------------------------------------------
// What drew each pixel (#467)
// ---------------------------------------------------------------------------

void VIC4::setPixelSourceTracking(bool on) {
    drainRenderThread();                    // (it may be writing sources)
    VIC2::setPixelSourceTracking(on);
    if (!on) {
        for (auto* v : {&m_srcLive, &m_srcShown}) { v->clear(); v->shrink_to_fit(); }
    }
}

void VIC4::srcTarget(std::vector<PixelFetch>& v) {
    if (!m_srcTracking) { m_src = nullptr; return; }
    if (v.size() != (size_t)V4_FRAME_W * V4_FRAME_H) {
        drainRenderThread();                // nothing may write the old one
        v.assign((size_t)V4_FRAME_W * V4_FRAME_H, PixelFetch{});
    }
    m_src = v.data();
    m_srcStride = V4_FRAME_W;
}

bool VIC4::pixelSource(int x, int y, PixelSource& out) const {
    if (x < 0 || y < 0 || x >= V4_FRAME_W || y >= V4_FRAME_H || m_srcShown.size() != (size_t)V4_FRAME_W * V4_FRAME_H)
        return false;
    out = PixelSource{};
    static_cast<PixelFetch&>(out) = m_srcShown[(size_t)y * V4_FRAME_W + x];
    if (out.kind == PixelFetch::BITPLANE) {
        // Unpack (see m_srcLive): address bits 19-17 the bank, 16 the plane's parity, 15-13 its scan set
        const uint32_t off = out.dataAddr, sets = out.screenAddr, on = out.colorAddr;
        const uint32_t bank = ((sets >> 24) & 0x07) << 17;
        out.dataAddr = out.screenAddr = out.colorAddr = PixelFetch::NO_ADDR;
        for (int bp = 0; bp < 8; ++bp) {
            if (!(on & (1u << bp))) continue;
            out.planeAddr[bp] = (bank | ((uint32_t)(bp & 1) << 16) | (((sets >> (3 * bp)) & 0x07) << 13)) + off;
            if (out.dataAddr == PixelFetch::NO_ADDR) out.dataAddr = out.planeAddr[bp];
        }
    }
    return out.kind != PixelFetch::NONE;
}

std::vector<std::pair<std::string, uint32_t>> VIC4::getDerivedValues() const {
    return {
        {"SCREEN",  screenBase()},
        {"CHARSET", charBitmapBase()},
        {"COLOR",   getColBase()},
        {"COLS",    (uint32_t)(getChrCount() < 0 ? ((m_regs[REG_D031] & D031_H640) ? 80 : 40) : getChrCount())},
        {"ROWS",    (uint32_t)getDispRows()},
        {"LOCKED",  isLocked() ? 1u : 0u},
        {"H640",    (m_regs[REG_D031] & D031_H640) ? 1u : 0u},
        {"FCM",     (d054() & (D054_FCLRLO | D054_FCLRHI)) ? 1u : 0u},
        {"RASTER",  (uint32_t)m_regs[0x12]},  // $D012 raster counter low
    };
}
