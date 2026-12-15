#pragma once

#include <cstdint>
#include <functional>

/**
 * PS/2 scan codes into the MEGA65's keyboard (ps2_to_matrix.vhdl), as the
 * Ethernet controller's keycode frames deliver them: bits 7-0 the scan code,
 * bit 8 extended (an $E0 code), bit 12 break (the key went up). The $F0 and
 * $E0 prefix codes do nothing on their own: each frame brings its own flags.
 *
 * Keys go to the matrix (key numbers 0-71, the VHDL's table, which a
 * C64-style PS/2 layout follows). The cursor keys and right SHIFT combine as
 * the VHDL's idle-cycle state machine does: CRSR DOWN (7) is held while DOWN
 * or UP is, CRSR RIGHT (2) while RIGHT or LEFT is, right SHIFT (52) while it,
 * UP or LEFT is. NUM LOCK ($77, the HELP key) toggles the joystick lock on
 * its release: then the cursor keys and keypad drive joystick 2, W/A/S/D and
 * left SHIFT joystick 1, SPACE joystick 2's fire. The keypad codes $7D, $7A,
 * $6C, $69, $70 and $73 are joystick lines always. CAPS LOCK ($58) toggles on
 * release; PAGE UP ($17D) is RESTORE.
 */
class Mega65Ps2Keys {
public:
    struct Outputs {
        std::function<void(int keyNum, bool down)> key;     ///< a matrix key changed
        std::function<void(bool down)> restore;             ///< RESTORE
        std::function<void()> capsLock;                     ///< CAPS LOCK toggles
        /** Joystick A (0) or B (1): bits 0-4 up, down, left, right, fire, 0 = pressed. */
        std::function<void(int port, uint8_t bits)> joystick;
    };
    void setOutputs(Outputs o) { m_out = std::move(o); }
    /** $D612 bit 1 (c65uart.vhdl PS2KEY): with it clear the codes are ignored. */
    void setEnabled(std::function<bool()> fn) { m_enabled = std::move(fn); }

    /** An Ethernet keycode (not $8000, the hyperrupt). */
    void keycode(uint16_t code);
    /** Everything released, the joystick lock off (power-on). */
    void reset();

    bool joylock() const { return m_joylock; }
    /** The PS/2 joystick lines of port 0 (A) or 1 (B), active low. */
    uint8_t joystick(int port) const { return m_joy[port & 1]; }
    /** Is key 0-71 held by PS/2 codes? */
    bool keyDown(int keyNum) const { return keyNum >= 0 && keyNum < 72 && m_down[keyNum]; }

private:
    void setKey(int keyNum, bool down);
    void setJoy(int port, int bit, bool released);
    void combine();

    Outputs m_out;
    std::function<bool()> m_enabled;
    bool m_down[72] = {};
    // the VHDL's cursor_* / right_shift: true = released
    bool m_left = true, m_up = true, m_right = true, m_crsrDown = true, m_rshift = true;
    bool m_joylock = false;
    uint8_t m_joy[2] = {0x1F, 0x1F};
};
