#include "gfx_view.h"
#include "libcore/main/machine_desc.h"
#include "libdevices/main/io_handler.h"
#include "libdevices/main/io_registry.h"
#include "libdevices/main/ivideo_inspect.h"
#include "libmem/main/ibus.h"
#include <vector>

namespace gfx {

std::vector<const FormatInfo*> machineFormats(const MachineDescriptor* desc, const char* family) {
    std::vector<const FormatInfo*> out;
    auto want = [family](const FormatInfo& f) { return !family || std::string(f.family) == family; };
    if (desc && !desc->hasPane("graphics-vic") && !desc->hasPane("graphics-antic") &&
        !desc->hasPane("graphics-vera") && !desc->hasPane("graphics-ted")) return out;
    if (desc && !desc->graphicsFormats.empty()) {
        for (const auto& id : desc->graphicsFormats) {
            Format f;
            if (formatById(id, f) && want(info(f))) out.push_back(&info(f));
        }
    } else {
        // A machine that lists none: the VIC family (the original viewer)
        for (const auto& f : formats())
            if (want(f) && std::string(f.family) == "vic") out.push_back(&f);
    }
    return out;
}

bool machineHasFormat(const MachineDescriptor* desc, Format f) {
    for (const auto* fi : machineFormats(desc))
        if (fi->format == f) return true;
    return false;
}

IVideoInspect* findVideoInspect(MachineDescriptor* desc) {
    if (!desc || !desc->ioRegistry) return nullptr;
    std::vector<IOHandler*> handlers;
    desc->ioRegistry->enumerate(handlers);
    for (auto* h : handlers)
        if (auto* v = dynamic_cast<IVideoInspect*>(h)) return v;
    return nullptr;
}

View buildView(const ViewRequest& req, IBus* cpuBus, IVideoInspect* video) {
    View v;
    if (!cpuBus) { v.error = "No machine."; return v; }
    if (req.source != Source::Address && !video) {
        v.error = "This machine's video chip can't be inspected.";
        return v;
    }

    auto color = [video](int i) {
        return (video && i >= 0 && i < video->paletteSize()) ? video->paletteColor(i) : c64Palette(i);
    };
    Colors colors;
    colors.palette = color;

    IVideoInspect::CharsetInfo ci;
    bool haveCs = video && video->charsetInfo(ci);
    IVideoInspect::SpriteInfo si0;
    bool haveSp = video && video->spriteInfo(0, si0);
    int bg0 = haveCs ? ci.bg[0] : 6;

    Format fmt = req.format;
    uint32_t start = req.addr;
    uint32_t stride = req.stride;
    int rows = 0;
    int palBase = req.paletteBase >= 0 ? req.paletteBase : 0;

    if (req.source == Source::Sprite) {
        IVideoInspect::SpriteInfo si;
        if (!video->spriteInfo(req.sprite, si)) { v.error = "No such sprite."; return v; }
        start = si.dataAddr;
        // 16-colour sprites are 16 pixels wide only with SPRX64EN; otherwise
        // 3 bytes per row give 6 pixels (MEGA65 book, Full-Colour Sprite Mode)
        fmt = si.width > 0     ? veraSpriteFormat(si.width, si.bitsPerPixel)
            : si.playerMissile ? (si.height > 128 ? Format::Player : Format::Player2Line)
            : si.sixteenColor ? (si.wide64 ? Format::Sprite16 : Format::Sprite16Narrow)
            : si.wide64       ? Format::Sprite64
            : si.multicolor   ? Format::SpriteMulti
                              : Format::SpriteHires;
        if (si.height != info(fmt).height) rows = si.height;
        if (req.paletteBase < 0) palBase = si.paletteBase;
        // a sprite's colours come from its own palette bank (VIC-IV SPRPALSEL)
        auto sprColor = [video, bank = si.paletteBank, color](int i) {
            return (bank >= 0 && i >= 0 && i < video->paletteSize()) ? video->paletteColorInBank(i, bank) : color(i);
        };
        colors.palette = sprColor;
        colors.slot[1] = sprColor(fmt == Format::SpriteMulti ? si.mc0 : si.color);
        colors.slot[2] = sprColor(si.color);
        colors.slot[3] = sprColor(si.mc1);
        colors.slot[0] = colors.transparent = color(bg0);
    } else if (req.source == Source::Charset) {
        if (req.layer >= 0) {
            if (req.layer >= video->layerCount()) { v.error = "No such layer."; return v; }
            haveCs = video->layerCharsetInfo(req.layer, ci);
            if (!haveCs) { v.error = "That layer has no tiles (bitmap mode)."; return v; }
        }
        if (!haveCs) { v.error = "The video chip has no character set."; return v; }
        start = ci.addr;
        if (ci.bitsPerPixel > 0) {             // VERA tiles
            fmt = veraTileFormat(ci.tileW, ci.bitsPerPixel);
            if (ci.tileH != info(fmt).height) rows = ci.tileH;
            if (!stride) stride = (uint32_t)(info(fmt).bytesPerRow * ci.tileH);
        }
        else
        fmt = ci.ted       ? (ci.multicolor ? Format::TedCharMulti : Format::TedChar)
            : ci.antic     ? (ci.multicolor ? Format::AnticChar4 : Format::AnticChar)
            : ci.fullColor ? Format::CharFCM : ci.multicolor ? Format::CharMulti : Format::CharHires;
        int fg = ci.fg >= 0 ? ci.fg : 1;
        colors.slot[0] = color(ci.bg[0]);
        colors.slot[1] = ci.multicolor ? color(ci.bg[1]) : color(fg);
        colors.slot[2] = color(ci.bg[2]);
        colors.slot[3] = color(fg);
        colors.transparent = color(ci.bg[0]);
    } else {
        const FormatInfo& fi = info(fmt);
        colors.slot[0] = colors.transparent = color(bg0);
        if (fi.isSprite) {
            // sprite 0's palette bank (VIC-IV SPRPALSEL)
            auto sprColor = [video, bank = haveSp ? si0.paletteBank : -1, color](int i) {
                return (bank >= 0 && i >= 0 && i < video->paletteSize()) ? video->paletteColorInBank(i, bank) : color(i);
            };
            colors.palette = sprColor;
            colors.slot[1] = sprColor(haveSp ? (fi.bitsPerPixel == 2 ? si0.mc0 : si0.color) : 1);
            colors.slot[2] = sprColor(haveSp ? si0.color : 2);
            colors.slot[3] = sprColor(haveSp ? si0.mc1 : 7);
        } else {
            int fg = haveCs && ci.fg >= 0 ? ci.fg : 1;
            colors.slot[1] = color(fi.bitsPerPixel == 2 ? (haveCs ? ci.bg[1] : 2) : fg);
            colors.slot[2] = color(haveCs ? ci.bg[2] : 7);
            colors.slot[3] = color(fg);
        }
    }
    colors.paletteBase = palBase;

    ReadFn read;
    // VERA formats are in VRAM, which is not on the CPU bus
    bool viaVideo = req.videoView || std::string(info(fmt).family) == "vera";
    if (viaVideo && video) read = [video](uint32_t a) { return video->peekVideo(a); };
    else                        read = [cpuBus](uint32_t a) { return cpuBus->peek8(a); };

    v.sheet = renderSheet(fmt, read, start, req.count, req.columns, stride, colors,
                          req.swapNibbles, 1, 0xFF303030, rows);
    v.format = fmt;
    v.start = start;
    v.paletteBase = palBase;
    return v;
}

std::string asciiArt(Format f, const ReadFn& read, uint32_t addr, bool swapNibbles, int rows) {
    const FormatInfo& fi = info(f);
    int height = rows > 0 ? rows : fi.height;
    auto px = decode(f, read, addr, swapNibbles, height);
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < fi.width; ++x) {
            uint8_t val = px[(size_t)y * fi.width + x];
            char c;
            if (val == 0) c = '.';
            else if (fi.bitsPerPixel == 1) c = '#';
            else if (fi.bitsPerPixel <= 4) c = hex[val];
            else c = hex[val >> 4];   // 8 bpp: high nibble only, to keep one char per pixel
            for (int k = 0; k < fi.pixelWidth; ++k) out += c;
        }
        out += '\n';
    }
    return out;
}

} // namespace gfx
