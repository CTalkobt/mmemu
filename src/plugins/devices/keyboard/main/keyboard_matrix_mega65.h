#pragma once

#include "libdevices/main/io_handler.h"
#include "libdevices/main/ikeyboard_matrix.h"
#include "libdevices/main/iport_device.h"
#include "libdevices/main/isignal_line.h"
#include <functional>
#include <map>
#include <string>
#include <vector>
#include <cstring>

/**
 * MEGA65 Keyboard Matrix: the C64's 8x8 plus the C65 row, 72 keys.
 *
 * Wired to CIA1 like a C64's (port A drives a line low, port B reads the
 * pressed keys). Key numbers are port A line * 8 + port B bit for the C64
 * keys, then the C65 row: NO SCROLL 64, TAB 65, ALT 66, HELP 67, F9 68,
 * F11 69, F13 70, ESC 71 (matrix_to_ascii.vhdl). The C65 row isn't seen
 * through the CIA. CAPS LOCK is a locking key on its own line.
 */
class KbdMega65 : public IOHandler, public IKeyboardMatrix {
public:
    KbdMega65();
    ~KbdMega65() override;

    // IOHandler
    const char* name()     const override { return "Mega65Keyboard"; }
    uint32_t    baseAddr() const override { return 0; }
    uint32_t    addrMask() const override { return 0; }
    bool ioRead (IBus*, uint32_t, uint8_t*) override { return false; }
    bool ioWrite(IBus*, uint32_t, uint8_t)  override { return false; }
    void reset() override;
    void tick(uint64_t cycles) override;

    // IKeyboardMatrix
    void keyDown(int row, int col) override;
    void keyUp(int row, int col) override;
    void clearKeys() override;
    bool pressKeyByName(const std::string& keyName, bool down) override;
    void enqueueText(const std::string& text) override;
    IPortDevice* getPort(int index) override;

    /** Press or release key number 0-71. False for any other number. */
    bool setKey(int keyNum, bool down);
    /** True while key number `keyNum` is held. */
    bool isKeyDown(int keyNum) const;
    /**
     * The key number `keyName` types: its own, or for a combination (F2 is
     * SHIFT + F1, "!" is SHIFT + 1) the non-modifier key's. -1 if none.
     */
    int keyNumber(const std::string& keyName) const;
    /** Modifiers held now, as $D611 reports them (Mega65Bucky bits). */
    uint8_t modifiers() const;
    /** Bit 0: cursor LEFT held, bit 1: cursor UP held ($D60F). */
    uint8_t cursorLeftUp() const { return m_cursorLeftUp; }
    bool capsLock() const { return m_capsLock; }

    // RESTORE and CAPS logic
    void setRestoreLine(ISignalLine* line) { m_sigRestore = line; }
    void setCapsLockLedLine(ISignalLine* line) { m_sigCapsLockLed = line; }

    /**
     * Route typed-text key events (from enqueueText) through the machine's key
     * handler, so they also reach the $D610 key queue that BASIC 65 reads.
     * Without a sink, events only drive the CIA matrix.
     */
    void setKeySink(std::function<bool(const std::string&, bool)> sink) { m_keySink = std::move(sink); }

private:
    class ColumnPort : public IPortDevice {
    public:
        explicit ColumnPort(KbdMega65* p) : m_parent(p) {}
        // Lines set as inputs float high (cia6526.vhdl portaout = reg_porta_out
        // or not reg_porta_ddr): only outputs at 0 select a column
        uint8_t driven() const { return (uint8_t)(m_val | ~m_ddr); }
        uint8_t readPort() override { return driven(); }
        void    writePort(uint8_t v) override;
        void    setDdr(uint8_t ddr) override;
        uint8_t m_val = 0xFF;
        uint8_t m_ddr = 0;
    private:
        KbdMega65* m_parent;
    };

    class RowPort : public IPortDevice {
    public:
        explicit RowPort(KbdMega65* p) : m_parent(p) {}
        uint8_t readPort() override;
        void    writePort(uint8_t v) override { m_val = v; }
        void    setDdr(uint8_t ddr) override { m_ddr = ddr; }
        uint8_t m_val = 0xFF;
        uint8_t m_ddr = 0;
    private:
        KbdMega65* m_parent;
    };

    void updateRowVal();
    bool pressCombo(const std::vector<std::string>& keys, bool down);
    void queueKey(const std::string& keyName, bool shifted);

    struct TypeEvent {
        std::string keyName;
        bool        down;
    };
    std::vector<TypeEvent> m_typeQueue;
    uint64_t               m_typeTimer = 0;
    std::function<bool(const std::string&, bool)> m_keySink;

    uint8_t    m_matrix[8]; // Each byte is a column (bits are rows)
    uint8_t    m_c65Row = 0xFF; // keys 64-71, active low
    bool       m_capsLock = false;
    uint8_t    m_cursorLeftUp = 0;
    uint8_t    m_rowVal = 0xFF;
    ColumnPort m_colPort;
    RowPort    m_rowPort;

    ISignalLine* m_sigRestore = nullptr;
    ISignalLine* m_sigCapsLockLed = nullptr;

    std::map<std::string, std::pair<int,int>> m_keyMap; // {port A line (8 = C65 row), port B bit}
    std::map<std::string, std::vector<std::string>> m_combos; // keys typed as SHIFT + another
};
