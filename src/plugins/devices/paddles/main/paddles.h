#pragma once

#include "libdevices/main/ipointer.h"
#include <cstdint>

/**
 * A pair of paddles on a Commodore control port: paddle X on POTX, paddle
 * Y on POTY, each a count of 0-255 (the time the pot takes to charge its
 * line), their fire buttons on the left and right lines. The host mouse
 * turns them: moving right raises X, moving up raises Y; the left button
 * is X's fire, the right button Y's. One host picture pixel is one count.
 */
class Paddles : public IPotSource {
public:
    void pointer(int dx, int dy, uint8_t buttons) {
        m_v[0] = clamp(m_v[0] + dx);
        m_v[1] = clamp(m_v[1] - dy);
        m_buttons = buttons;
    }
    /** Active low: bit 2 (left) paddle X's fire, bit 3 (right) paddle Y's. */
    uint8_t lines() const {
        return (uint8_t)(0x1F & ~((m_buttons & 1) ? 0x04 : 0) & ~((m_buttons & 2) ? 0x08 : 0));
    }
    uint8_t pot(int n) const override { return (uint8_t)m_v[n & 1]; }
    void set(int n, int v) { m_v[n & 1] = clamp(v); }

private:
    static int clamp(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
    int m_v[2] = {128, 128};
    uint8_t m_buttons = 0;
};
