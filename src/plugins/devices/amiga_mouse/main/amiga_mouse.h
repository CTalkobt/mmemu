#pragma once

#include "libdevices/main/ipointer.h"
#include <cstdint>
#include <functional>

/**
 * An Amiga mouse on a Commodore control port: two quadrature pairs on the
 * direction lines (horizontal on right/down, vertical on left/up), the
 * left button on fire and the right button on POTX. The pulse order is
 * the one the MEGA65's mouse_input.vhdl counts up for moving right and
 * up. The right button's POTX reads 12 pressed and 255 released (the
 * values mouse_input.vhdl expects, with a pull-up fitted); POTY is open
 * (255). One host picture pixel is one quadrature step.
 */
class AmigaMouse : public IPotSource {
public:
    /** Host motion (dy > 0 is down) and buttons (bit 0 left, 1 right);
     *  `step` runs after each change of the lines. */
    void pointer(int dx, int dy, uint8_t buttons, const std::function<void()>& step) {
        const bool buttonsChanged = buttons != m_buttons;
        m_buttons = buttons;
        if (buttonsChanged && step) step();
        for (; dx; dx += dx > 0 ? -1 : 1) {
            m_h = (m_h + (dx > 0 ? 1 : 3)) & 3;
            if (step) step();
        }
        for (; dy; dy += dy > 0 ? -1 : 1) {
            m_v = (m_v + (dy < 0 ? 1 : 3)) & 3;     // up counts up
            if (step) step();
        }
    }
    /** Active low: bit 0 up, 1 down, 2 left, 3 right, 4 fire. */
    uint8_t lines() const {
        static const uint8_t H[4] = {3, 2, 0, 1};   // (right, down)
        static const uint8_t V[4] = {3, 1, 0, 2};   // (left, up)
        const uint8_t rd = H[m_h], lu = V[m_v];
        uint8_t v = (uint8_t)((lu & 1) | ((rd & 1) << 1) | ((lu >> 1) << 2) | ((rd >> 1) << 3));
        return (uint8_t)(v | ((m_buttons & 1) ? 0 : 0x10));
    }
    uint8_t pot(int n) const override { return n == 0 && (m_buttons & 2) ? 12 : 255; }

private:
    int m_h = 0, m_v = 0;
    uint8_t m_buttons = 0;
};
