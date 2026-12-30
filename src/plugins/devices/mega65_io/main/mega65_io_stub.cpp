#include "mega65_io_stub.h"
#include "mega65_key_tables.h"
#include "include/util/logging.h"
#include <cstring>

/** "mega65io" logger: hardware keyboard queue ($D610) reads at debug. */
static spdlog::logger* ioLog() {
    static auto logger = LogRegistry::instance().getLogger("mega65io");
    return logger.get();
}

Mega65IoStub::Mega65IoStub() {
    reset();
}

void Mega65IoStub::reset() {
    std::memset(m_regs, 0, sizeof(m_regs));
    std::memset(m_colorRam, 0, sizeof(m_colorRam));
    m_keyQueue.clear();
    m_queueHeldEmpty = false;
    m_disableMods = false;
    m_matrixSegment = 0;
    m_clockAcc = m_stepClocks = 0;
    m_scanPos = 0;
    m_repeatKey = -1;
    m_repeatTimer = 0;
    m_repeatExpired = false;
    m_lastEventKey = m_lastAcceptedKey = -1;
    m_debounce = 0;
    for (int i = 0; i < 3; i++) {
        if (m_virtKey[i] < M65_KEY_COUNT && m_kbd.virtualKey) m_kbd.virtualKey(m_virtKey[i], false);
        m_virtKey[i] = 0x7F;
    }

    // $D600: UART/VDC status — bit 7 = READY (data available / transmit ready)
    m_regs[0x00] = 0x80;

    // $D630-$D631: FPGA date stamp (days since 2020-01-01) — pick a reasonable value
    m_regs[0x30] = 0x00;
    m_regs[0x31] = 0x08; // ~2048 days ≈ 2025

    // $D632-$D635: FPGA firmware ID — "MMSM" (our emulator tag)
    m_regs[0x32] = 'M';
    m_regs[0x33] = 'M';
    m_regs[0x34] = 'S';
    m_regs[0x35] = 'M';

    // $D629: Model ID — MEGA65 R3 = $03
    m_regs[0x29] = 0x03;

    // $D612 (c65uart.vhdl): widget, PS/2, physical and virtual keyboards
    // and the keyboard joysticks enabled; no joystick swap or rotation
    m_regs[0x12] = 0x1F;

    // $D6C5: FPGA reconfiguration status — bit 0 = FPGA has been configured
    // HYPPO's dont_launch_flash_menu checks this to branch to
    // fpga_has_been_reconfigured path (normalboot → go64)
    m_regs[0xC5] = 0x01;

    // $D67F: Hypervisor status — 'U' (user mode) or 'H' (hypervisor)
    // This is handled by HypervisorRegs, but as fallback return 'U'
    m_regs[0x7F] = 'U';
}

void Mega65IoStub::pushKey(uint8_t ascii, uint8_t petscii, uint8_t mods) {
    if (m_typedHook) m_typedHook(ascii);
    // Held empty ($D60A.7 = 0) or full: the event is lost, as in iomapper.vhdl
    if (m_queueHeldEmpty || m_keyQueue.size() >= KEY_QUEUE_DEPTH) return;
    m_keyQueue.push_back({ascii ? ascii : (uint8_t)0xFF, petscii, (uint8_t)(mods & 0x7F)});
}

void Mega65IoStub::typeKey(int keyNum) {
    catchUpTicks();   // the debounce and scan position up to now (#490)
    uint8_t mods = m_kbd.modifiers ? m_kbd.modifiers() : 0;
    bool upLeft  = m_kbd.cursorLeftUp ? (m_kbd.cursorLeftUp() & 3) != 0 : false;
    Mega65TypingCode tc = mega65TypingCode(keyNum, mods, upLeft, m_disableMods);
    if (!tc.valid) return;

    // matrix_to_ascii.vhdl: a press within cherry_mx_debounce_time of the
    // last accepted one is a glitch, unless the last event was itself refused
    // and was another key (prev_key_num /= cur_key_num)
    int lastEvent = m_lastEventKey;
    m_lastEventKey = keyNum;
    if (m_lastAcceptedKey == lastEvent && m_debounce != 0) {
        ioLog()->debug("key {} ignored: within the debounce time", keyNum);
        return;
    }
    m_lastAcceptedKey = keyNum;
    m_debounce        = DEBOUNCE_CLOCKS;
    m_repeatKey       = keyNum;
    m_repeatTimer     = REPEAT_START_STEPS;
    m_repeatExpired   = false;
    setTickNeeded(true);

    ioLog()->debug("key {} -> ascii=${:02X} petscii=${:02X} mods=${:02X}", keyNum, tc.ascii, tc.petscii, mods);
    pushKey(tc.ascii, tc.petscii, mods);
}

void Mega65IoStub::tick(uint64_t phiCycles) {
    // phi cycles to 40.5 MHz CPU clocks, keeping the remainder
    // (divisions only when a remainder or a whole scan is due)
    uint64_t clocks = phiCycles * m_clocksPerPhi;
    m_clockAcc += phiCycles * m_clocksPerPhiRem;
    if (m_clockAcc >= m_phiHz) {
        const uint64_t q = m_clockAcc / m_phiHz;
        clocks += q;
        m_clockAcc -= q * m_phiHz;
    }
    m_debounce = clocks >= m_debounce ? 0 : m_debounce - clocks;

    // Nothing repeats: skip whole scans (the position still advances)
    if (m_repeatKey < 0) {
        constexpr uint64_t SCAN = SCAN_STEP_CLOCKS * M65_KEY_COUNT;
        m_stepClocks += clocks;
        if (m_stepClocks >= SCAN) m_stepClocks %= SCAN;
        // Nothing to time until a key is typed (#490)
        if (m_debounce == 0) setTickNeeded(false);
        return;
    }
    m_stepClocks += clocks;
    while (m_stepClocks >= SCAN_STEP_CLOCKS) {
        m_stepClocks -= SCAN_STEP_CLOCKS;
        scanStep();
    }
}

void Mega65IoStub::scanStep() {
    // One key_num of matrix_to_ascii.vhdl's scan, for a key whose state has
    // not changed (presses arrive through typeKey)
    int pos = (int)m_scanPos;
    if (m_repeatTimer != 0) {
        m_repeatTimer--;
    } else if (m_repeatExpired && pos == m_repeatKey &&
               m_kbd.keyDown && m_kbd.keyDown(pos)) {
        // Republished with the modifiers held now; CAPS LOCK's case change
        // is applied only to the first event
        uint8_t mods = m_kbd.modifiers ? m_kbd.modifiers() : 0;
        bool upLeft  = m_kbd.cursorLeftUp ? (m_kbd.cursorLeftUp() & 3) != 0 : false;
        Mega65TypingCode tc = mega65TypingCode(pos, mods & ~M65_BUCKY_CAPS, upLeft, m_disableMods);
        if (tc.valid) {
            // The PETSCII code still follows CAPS LOCK's table
            Mega65TypingCode capsTc = mega65TypingCode(pos, mods, upLeft, m_disableMods);
            ioLog()->debug("key {} repeats -> ascii=${:02X}", pos, tc.ascii);
            pushKey(tc.ascii, capsTc.valid ? capsTc.petscii : tc.petscii, mods);
        }
    }
    if (pos == M65_KEY_COUNT - 1) {
        if (m_repeatExpired) {
            m_repeatTimer = REPEAT_AGAIN_STEPS;
            m_repeatExpired = false;
        } else if (m_repeatTimer == 0) {
            m_repeatExpired = true;
        }
        m_scanPos = 0;
    } else {
        m_scanPos++;
    }
}

bool Mega65IoStub::ioRead(IBus* /*bus*/, uint32_t addr, uint8_t* val) {

    // F011 FDC registers $D080-$D09F: F011Fdc (sdcard plugin directory)

    // Colour RAM window ($D800-$DFFF)
    if (addr >= 0xD800 && addr <= 0xDFFF) {
        bool cram2k = m_cram2kQuery ? m_cram2kQuery() : false;
        if (addr <= 0xDBFF || cram2k) {
            *val = m_colorRam[addr - 0xD800];
            return true;
        }
    }

    // $D600-$D6FF system registers
    if (addr >= 0xD600 && addr <= 0xD6FF) {
        // Skip ranges handled by dedicated handlers:
        // $D640-$D67F: HypervisorRegs
        // $D680-$D693: SdCardDevice
        if (addr >= 0xD640 && addr <= 0xD67F) return false;
        if (addr >= 0xD680 && addr <= 0xD693) return false;
        if (addr >= 0xD6A0 && addr <= 0xD6A1) return false;   // the floppy lines, $D6A1: the SD card's
        // $D6F4/$D6F5, $D6F8-$D6FD: the audio mixer
        if ((addr >= 0xD6F4 && addr <= 0xD6F5) || (addr >= 0xD6F8 && addr <= 0xD6FD)) return false;

        // $D620-$D623: the control ports' pots, read without the SID/CIA
        // selection (c65uart.vhdl pota_x/pota_y/potb_x/potb_y)
        if (addr >= 0xD620 && addr <= 0xD623 && m_potQuery) {
            *val = m_potQuery((int)(addr - 0xD620));
            return true;
        }
        // $D61B reads the Amiga mouse detection's state (mouse_debug)
        if (addr == 0xD61B && m_mouseDebug) {
            *val = m_mouseDebug();
            return true;
        }

        // --- Keyboard buffer registers ---

        // $D60A: bit 7 = an event is presented, bits 6-0 = its modifiers
        if (addr == 0xD60A) {
            *val = m_keyQueue.empty() ? 0x00 : (uint8_t)(0x80 | m_keyQueue.front().mods);
            return true;
        }

        // $D60F: cursor LEFT (bit 0) / UP (bit 1) held; bit 5 = real hardware
        // (0 here, as in xemu); bits 6-7 as written
        if (addr == 0xD60F) {
            uint8_t lu = m_kbd.cursorLeftUp ? (uint8_t)(m_kbd.cursorLeftUp() & 3) : 0;
            *val = (uint8_t)((m_regs[0x0F] & 0xC0) | lu);
            return true;
        }

        // $D610: ASCII key at top of queue ($00 if empty)
        if (addr == 0xD610) {
            *val = m_keyQueue.empty() ? 0x00 : m_keyQueue.front().ascii;
            if (!m_keyQueue.empty())
                ioLog()->debug("$D610 read: ascii=${:02X} petscii=${:02X}",
                               m_keyQueue.front().ascii, m_keyQueue.front().petscii);
            return true;
        }

        // $D611: modifier keys now (bits 0-6), bit 7 = modifiers disabled
        if (addr == 0xD611) {
            uint8_t mods = m_kbd.modifiers ? (uint8_t)(m_kbd.modifiers() & 0x7F) : 0;
            *val = (uint8_t)(mods | (m_disableMods ? 0x80 : 0x00));
            return true;
        }

        // $D613: segment $D614 of the combined keyboard matrix (keys n*8 to
        // n*8+7, a 0 bit is down); segments past 8 read $FF (keyboard_complex.vhdl)
        if (addr == 0xD613) {
            uint8_t v = 0xFF;
            if (m_matrixSegment < 9 && m_kbd.keyDown)
                for (int b = 0; b < 8; b++)
                    if (m_kbd.keyDown(m_matrixSegment * 8 + b)) v &= (uint8_t)~(1u << b);
            *val = v;
            return true;
        }
        // $D614: the segment number, read back as written
        if (addr == 0xD614) {
            *val = m_matrixSegment;
            return true;
        }
        // $D615-$D617: virtual keys, read back as written
        if (addr >= 0xD615 && addr <= 0xD617) {
            *val = m_virtKey[addr - 0xD615];
            return true;
        }

        // $D619: PETSCII key at top of queue ($FF if empty)
        if (addr == 0xD619) {
            *val = m_keyQueue.empty() ? 0xFF : m_keyQueue.front().petscii;
            return true;
        }

        uint8_t off = addr & 0xFF;
        *val = m_regs[off];
        return true;
    }

    return false;
}

bool Mega65IoStub::ioWrite(IBus* /*bus*/, uint32_t addr, uint8_t val) {
    // Colour RAM window ($D800-$DFFF)
    if (addr >= 0xD800 && addr <= 0xDFFF) {
        bool cram2k = m_cram2kQuery ? m_cram2kQuery() : false;
        if (addr <= 0xDBFF || cram2k) {
            m_colorRam[addr - 0xD800] = val;
            return true;
        }
    }

    // $D600-$D6FF system registers
    if (addr >= 0xD600 && addr <= 0xD6FF) {
        // Skip ranges handled by dedicated handlers
        if (addr >= 0xD640 && addr <= 0xD67F) return false;
        if (addr >= 0xD680 && addr <= 0xD693) return false;
        if (addr >= 0xD6A0 && addr <= 0xD6A1) return false;   // the floppy lines, $D6A1: the SD card's
        // $D6F4/$D6F5, $D6F8-$D6FD: the audio mixer
        if ((addr >= 0xD6F4 && addr <= 0xD6F5) || (addr >= 0xD6F8 && addr <= 0xD6FD)) return false;

        // $D60A: bit 7 = 0 empties the queue and keeps it empty until a
        // write with bit 7 = 1 (key_queue_flush is a level in c65uart.vhdl)
        if (addr == 0xD60A) {
            m_queueHeldEmpty = !(val & 0x80);
            if (m_queueHeldEmpty) flushKeyQueue();
            return true;
        }

        // $D610 / $D619: a write moves on to the next event
        if (addr == 0xD610 || addr == 0xD619) {
            if (!m_keyQueue.empty()) m_keyQueue.pop_front();
            return true;
        }

        // $D61B: the Amiga mouse enables (bits 0-3), write only
        if (addr == 0xD61B) {
            m_regs[0x1B] = val;
            if (m_mouseWrite) m_mouseWrite(val);
            return true;
        }

        // $D611: bit 7 disables the modifiers' table selection
        if (addr == 0xD611) {
            m_disableMods = (val & 0x80) != 0;
            m_regs[0x11] = val;
            return true;
        }

        // $D612: bit 4 reads joykey_enable, which nothing writes (1)
        if (addr == 0xD612) {
            m_regs[0x12] = (uint8_t)(val | 0x10);
            return true;
        }

        // $D614: choose the matrix segment $D613 reads
        if (addr == 0xD614) {
            m_matrixSegment = val;
            return true;
        }
        // $D615-$D617: hold the key with this number ($7F or any number past
        // the 72 keys: none). Bit 7 is the on-screen keyboard's (stored only).
        if (addr >= 0xD615 && addr <= 0xD617) {
            int slot = (int)(addr - 0xD615);
            uint8_t oldKey = m_virtKey[slot] & 0x7F;
            uint8_t newKey = val & 0x7F;
            m_virtKey[slot] = val;
            if (oldKey != newKey && m_kbd.virtualKey) {
                if (oldKey < M65_KEY_COUNT || oldKey == 0x52 || oldKey == 0x72) m_kbd.virtualKey(oldKey, false);
                if (newKey < M65_KEY_COUNT || newKey == 0x52 || newKey == 0x72) m_kbd.virtualKey(newKey, true);
            }
            return true;
        }

        uint8_t off = addr & 0xFF;
        m_regs[off] = val;
        return true;
    }

    return false;
}
