#pragma once
#include "libdevices/main/io_handler.h"
#include <cstring>
#include <deque>
#include <functional>
#include <string>

/**
 * MEGA65 System I/O Stub Handler
 *
 * Catch-all for unimplemented MEGA65-specific I/O registers in the
 * $D600-$D6FF range. Absorbs reads/writes with sensible defaults
 * so HYPPO can proceed through initialization without reading garbage.
 *
 * Specific sub-ranges handled:
 *   $D600-$D60F  UART / VDC emulation (returns READY on status)
 *   $D60A        Keyboard queue status + modifier state at event time
 *                (write bit 7 = 0: the queue is held empty until bit 7 = 1)
 *   $D60F        Cursor LEFT/UP held (bits 0-1); bit 5 = 0 (not real hardware)
 *   $D610        ASCII key at top of typing event queue (write: next event)
 *   $D611        Modifier keys now (bits 0-6); bit 7 disables modifiers
 *   $D615-$D617  Virtual keys: a key number holds that key, $7F none
 *   $D619        PETSCII key at top of typing event queue (write: next event)
 *   $D620-$D63F  FPGA info, model ID, firmware dates
 *   $D640-$D67F  Hypervisor regs (handled by HypervisorRegs — excluded)
 *   $D680-$D6FF  SD card handled by SdCardDevice — partially excluded
 *   $D6Fx        Ethernet, misc system registers
 *
 * Also handles colour RAM at $D800-$DBFF.
 *
 * This handler is registered with LOW priority (checked after specific
 * handlers) to act as a fallback.
 */
class Mega65IoStub : public IOHandler {
public:
    Mega65IoStub();
    ~Mega65IoStub() override = default;

    const char* name() const override { return "MEGA65 I/O"; }
    uint32_t    baseAddr() const override { return 0xD600; }
    uint32_t    addrMask() const override { return 0x7FFF; } // $D600-$DFFF range

    bool ioRead (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) override;
    void reset() override;
    /** Device-clocked (phi, ~1 MHz): runs the scanner's key repeat and debounce timers. */
    void tick(uint64_t phiCycles) override;
    /** The phi clock tick() counts: 984375 Hz in PAL, 1022727 in NTSC. */
    void setClockHz(uint32_t hz) override {
        if (!hz) return;
        m_phiHz = hz; m_clockAcc = 0;
        m_clocksPerPhi = CPU_CLOCK_HZ / hz; m_clocksPerPhiRem = CPU_CLOCK_HZ % hz;
    }

    /// Access the colour RAM buffer (32KB, shared with VIC4 for rendering)
    uint8_t* colorRam() { return m_colorRam; }

    /// Set callback to query if 2KB Color RAM view ($D800-$DFFF) is enabled.
    void setCram2kQuery(std::function<bool()> q) { m_cram2kQuery = q; }

    /** $D620-$D623 (c65uart.vhdl): port A paddle X/Y, port B paddle X/Y, 0-3. */
    void setPotQuery(std::function<uint8_t(int)> q) { m_potQuery = std::move(q); }
    /** $D61B: a write's bits 0-3 go to the control port input stage
     *  (mouse_input.vhdl), a read gives its debug byte. */
    void setMouseControl(std::function<void(uint8_t)> w, std::function<uint8_t()> r) {
        m_mouseWrite = std::move(w);
        m_mouseDebug = std::move(r);
    }

    // -----------------------------------------------------------------------
    // Hardware keyboard scanner (c65uart.vhdl, iomapper.vhdl, matrix_to_ascii.vhdl)
    // -----------------------------------------------------------------------

    /** What the scanner needs from the keyboard matrix. */
    struct KeyboardHooks {
        std::function<uint8_t()> modifiers;     ///< Mega65Bucky bits held now (incl. CAPS LOCK)
        std::function<uint8_t()> cursorLeftUp;  ///< bit 0 cursor LEFT, bit 1 cursor UP held
        /// A virtual key register ($D615-$D617) presses (true) or releases a key number
        std::function<void(uint8_t keyNum, bool down)> virtualKey;
        /// Is key number keyNum (0-71) down in the combined matrix now?
        std::function<bool(int keyNum)> keyDown;
    };
    void setKeyboardHooks(KeyboardHooks hooks) { m_kbd = std::move(hooks); }
    /** $D612 bit 1 (PS2KEY): PS/2 keyboard and joystick input enabled. */
    bool ps2Enabled() const { return m_regs[0x12] & 0x02; }

    /**
     * Key number `keyNum` went down: queue its typing event, converted with
     * the modifier state now, as the scanner does (nothing for a modifier).
     */
    void typeKey(int keyNum);

    // matrix_to_ascii.vhdl timing, in scan steps (one key checked per step;
    // keyscan_delay = 50 MHz / 72 kHz = 694, a step every 695 clocks of the
    // 40.5 MHz CPU clock) and CPU clocks
    static constexpr uint32_t SCAN_STEP_CLOCKS    = 695;
    static constexpr uint32_t REPEAT_START_STEPS  = 18269; // 50e6/1000/2*19/26: ~0.31 s
    static constexpr uint32_t REPEAT_AGAIN_STEPS  = 2500;  // 50e6/1000/20: ~44 ms with the scan
    static constexpr uint32_t DEBOUNCE_CLOCKS     = 20000; // cherry_mx_debounce_time: ~0.49 ms
    static constexpr uint64_t CPU_CLOCK_HZ        = 40500000;

    /** Queue a typing event as-is (ASCII $00 is stored as $FF). */
    void pushKey(uint8_t ascii, uint8_t petscii, uint8_t mods);

    /** Each typing event the scanner makes (key_valid), queued or not:
     *  iomapper.vhdl toggles the etherload enable on ASCII $E0. */
    void setTypedHook(std::function<void(uint8_t ascii)> fn) { m_typedHook = std::move(fn); }

    /** Empty the typing event queue. */
    void flushKeyQueue() { m_keyQueue.clear(); }

    /** Events waiting, including the one presented at $D610 (at most 5). */
    size_t keyQueueSize() const { return m_keyQueue.size(); }

private:
    struct KeyEvent {
        uint8_t ascii;
        uint8_t petscii;
        uint8_t mods;    // modifier state at time of event
    };

    uint8_t m_regs[256];     // Shadow for $D600-$D6FF
    uint8_t m_colorRam[32768]; // Colour RAM (32KB total)
    std::function<bool()> m_cram2kQuery;
    std::function<uint8_t(int)> m_potQuery;
    std::function<void(uint8_t)> m_mouseWrite;
    std::function<uint8_t()> m_mouseDebug;
    std::function<void(uint8_t)> m_typedHook;

    // The event presented at $D610/$D619 plus four buffered (iomapper.vhdl)
    static constexpr size_t KEY_QUEUE_DEPTH = 5;
    std::deque<KeyEvent> m_keyQueue;
    bool    m_queueHeldEmpty = false;  // $D60A bit 7 written 0
    bool    m_disableMods = false;     // $D611 bit 7
    uint8_t m_virtKey[3] = {0x7F, 0x7F, 0x7F}; // $D615-$D617 as written
    uint8_t m_matrixSegment = 0;               // $D614: segment $D613 reads

    // Key repeat and debounce (matrix_to_ascii.vhdl)
    void scanStep();
    uint64_t m_phiHz = 984375;
    uint64_t m_clockAcc = 0;        // phi cycles * CPU_CLOCK_HZ, remainder below m_phiHz
    uint64_t m_clocksPerPhi = CPU_CLOCK_HZ / 984375;      // CPU_CLOCK_HZ / m_phiHz
    uint64_t m_clocksPerPhiRem = CPU_CLOCK_HZ % 984375;   // and its remainder
    uint64_t m_stepClocks = 0;      // clocks towards the next scan step
    uint32_t m_scanPos = 0;         // key_num: the key the scanner looks at
    int      m_repeatKey = -1;      // repeat_key
    uint32_t m_repeatTimer = 0;     // repeat_key_timer, in steps
    bool     m_repeatExpired = false;
    int      m_lastEventKey = -1;   // cur_key_num
    int      m_lastAcceptedKey = -1;// prev_key_num
    uint64_t m_debounce = 0;        // key_num_timeout, in clocks
    KeyboardHooks m_kbd;
};
