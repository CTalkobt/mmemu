#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "libmem/main/ibus.h"

/**
 * READY detection for Commodore KERNALs (C64, VIC-20, PET, C128, C16/Plus/4),
 * as VICE's autostart does it: "READY." on the screen line above the cursor,
 * the cursor in column 0 and shown, and the keyboard buffer empty. Read
 * through the CPU's bus: the KERNAL's variables and the screen are in RAM.
 * The MEGA65 has its own check (screen scan, machine_mega65.cpp). inject()
 * puts a PRG into memory at READY and, for a BASIC program, sets BASIC's end
 * pointer as LOAD does.
 */
struct CbmReadyPrompt {
    uint16_t linePtr = 0;        ///< KERNAL pointer to the cursor's screen line (PNT)
    uint16_t column = 0;         ///< cursor column (PNTR)
    int      blink = -1;         ///< blink switch (BLNSW): 0 = cursor on; -1 = not checked
    int      keys = -1;          ///< keyboard buffer count (NDX); -1 = not checked
    int      lineLength = 40;    ///< physical screen line length
    int      lineLengthAddr = -1;///< or: address of the line length - 1 (PET LNMX: 39 or 79)
    int      mode80Addr = -1;    ///< C128 MODE: bit 7 = the 80-column (VDC) screen, not CPU-visible
    bool     tedCursor = false;  ///< C16/Plus/4: the cursor is shown when TED $FF0C/$FF0D < 1000
    int      txtTab = -1;        ///< BASIC's start-of-program pointer (TXTTAB); -1 = no inject()
    int      varTab = -1;        ///< BASIC's end-of-program pointer (VARTAB; C128 TEXT_TOP $1210)

    /** True if BASIC waits at READY. */
    bool atReady(IBus* bus) const {
        if (!bus) return false;
        if (keys >= 0 && bus->peek8((uint32_t)keys) != 0) return false;
        if (bus->peek8(column) != 0) return false;
        if (blink >= 0 && bus->peek8((uint32_t)blink) != 0) return false;
        if (tedCursor) {
            const unsigned pos = ((bus->peek8(0xFF0C) & 3u) << 8) | bus->peek8(0xFF0D);
            if (pos >= 1000) return false;
        }
        // The VDC's screen isn't in CPU memory: the cursor state has to do
        if (mode80Addr >= 0 && (bus->peek8((uint32_t)mode80Addr) & 0x80)) return true;
        const int len = lineLengthAddr >= 0 ? bus->peek8((uint32_t)lineLengthAddr) + 1 : lineLength;
        const uint16_t line = (uint16_t)(bus->peek8(linePtr) | (bus->peek8((uint16_t)(linePtr + 1)) << 8));
        static const uint8_t READY[] = { 0x12, 0x05, 0x01, 0x04, 0x19, 0x2E };   // screen codes
        const uint16_t above = (uint16_t)(line - len);
        for (int i = 0; i < 6; ++i)
            if (bus->peek8((uint16_t)(above + i)) != READY[i]) return false;
        return true;
    }

    /** Whether inject() is available (both pointers known). */
    bool canInject() const { return txtTab >= 0 && varTab >= 0; }

    /**
     * Copy a PRG (load address first) into memory through the CPU's bus. A
     * program loading at BASIC's start is a BASIC program: VARTAB is set to
     * its end, so LIST and RUN see it.
     */
    bool inject(IBus* bus, const std::vector<uint8_t>& prg, bool* basicProgram, std::string& err) const {
        if (!bus || !canInject()) { err = "no BASIC pointers for this machine"; return false; }
        if (prg.size() < 3) { err = "PRG too short"; return false; }
        const uint32_t load = prg[0] | (prg[1] << 8);
        const uint32_t end = load + (uint32_t)(prg.size() - 2);
        if (end > 0x10000) { err = "PRG runs past $FFFF"; return false; }
        for (size_t i = 2; i < prg.size(); ++i) bus->write8(load + (uint32_t)(i - 2), prg[i]);
        const uint32_t start = bus->peek8((uint32_t)txtTab) | (bus->peek8((uint32_t)txtTab + 1) << 8);
        const bool basic = load == start;
        if (basic) {
            bus->write8((uint32_t)varTab, (uint8_t)(end & 0xFF));
            bus->write8((uint32_t)varTab + 1, (uint8_t)(end >> 8));
        }
        if (basicProgram) *basicProgram = basic;
        return true;
    }
};
