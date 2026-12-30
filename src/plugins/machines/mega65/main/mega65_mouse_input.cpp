#include "mega65_mouse_input.h"

// mouse_input.vhdl. Each step reads the old state (`o`) and writes the new
// one, as the VHDL's signals do; of two assignments to one signal in a
// clock, the later one wins.

void Mega65MouseInput::settle() {
    // The VHDL runs every clock; between events three clocks settle it
    // (the mode, then the lines it masks, then the right button's flags)
    // and more change nothing: a quadrature count needs a change of lines
    for (int i = 0; i < 3; ++i) clock();
}

void Mega65MouseInput::catchUp() {
    const uint64_t t = now();
    if (t >= m_nextSample) {
        // Constant inputs settle within a few samples: run at most four
        const uint64_t n = (t - m_nextSample) / SAMPLE_CLOCKS + 1;
        const uint64_t run = n > 4 ? 4 : n;
        for (uint64_t i = 0; i < run; ++i) { sample(); settle(); }
        m_nextSample += n * SAMPLE_CLOCKS;
    }
    for (auto& p : m_p) {
        if (p.mode && !p.held && p.deadline && t >= p.deadline) {
            p.mode = false;                         // timeout = 1: the mode only
            p.deadline = 0;
        }
    }
}

void Mega65MouseInput::clock() {
    const Port old[2] = {m_p[0], m_p[1]};
    const uint64_t t = now();
    for (int i = 0; i < 2; ++i) {
        const Port& o = old[i];
        Port& n = m_p[i];
        const uint8_t raw = o.raw;
        const bool allHigh = (raw & 0x0F) == 0x0F;

        if (o.enable && !o.lastEnable) {
            n.mode = !allHigh && o.assume;
            n.pots = o.assume;
        }
        n.lastEnable = o.enable;
        if (!o.enable) {
            n.mode = n.pots = false;
            n.held = false;
            n.deadline = 0;
        }
        bool restart = !allHigh && o.mode;

        auto edge = [](uint8_t v) { return (v >> 4) == 0xF || (v >> 4) == 0; };
        if (edge(o.internal[0]) && edge(o.internal[1])) {
            n.atEdge = true;
        } else {
            n.atEdge = false;
            n.mode = n.pots = false;
        }
        const bool upDown = !(raw & 1) && !(raw & 2);
        const bool leftRight = !(raw & 4) && !(raw & 8);
        if ((upDown || leftRight) && o.atEdge) {
            n.mode = n.pots = o.enable;
            restart = restart || o.enable;
            if (!o.pots) {                          // no jump from the 1351's position
                n.x = (uint8_t)((o.internal[0] & 0x3F) | (~o.internal[0] & 0x40));
                n.y = (uint8_t)((o.internal[1] & 0x3F) | (~o.internal[1] & 0x40));
            }
        }
        if (restart) {
            n.held = true;
        } else if (o.held) {
            n.held = false;
            n.deadline = t + TIMEOUT - 1;
        }

        const uint8_t rd = (uint8_t)((((raw >> 3) & 1) << 1) | ((raw >> 1) & 1));
        const uint8_t lu = (uint8_t)((((raw >> 2) & 1) << 1) | (raw & 1));
        n.lastRD = rd;
        n.lastLU = lu;

        if (!o.mode) {
            n.rflags = 0;
        } else {
            if (o.internal[0] > 200) n.rflags |= 1;
            if (o.internal[0] > 40) n.rflags |= 2;
        }

        if (o.mode) {
            // Port 2 checks port 1's right button flags, as the VHDL does
            const uint8_t flags = old[0].rflags;
            uint8_t up = o.out & 1;
            if ((i == 0 ? o.rflags : flags) == 3) {
                if (o.internal[0] > 200) up = 1;
                else if (o.internal[0] < 40) up = 0;
            } else {
                up = 1;
            }
            n.out = (uint8_t)(0x0E | up);
            const uint8_t jx = (uint8_t)(rd << 2 | o.lastRD);
            if (jx == 0x2 || jx == 0xB || jx == 0xD || jx == 0x4) n.x = (uint8_t)((o.x + 1) & 0x7F);
            else if (jx == 0xE || jx == 0x7 || jx == 0x1 || jx == 0x8) n.x = (uint8_t)((o.x - 1) & 0x7F);
            const uint8_t jy = (uint8_t)(lu << 2 | o.lastLU);
            if (jy == 0xE || jy == 0x7 || jy == 0x1 || jy == 0x8) n.y = (uint8_t)((o.y + 1) & 0x7F);
            else if (jy == 0x2 || jy == 0xB || jy == 0xD || jy == 0x4) n.y = (uint8_t)((o.y - 1) & 0x7F);
        } else {
            n.out = raw & 0x0F;
        }
    }
}

void Mega65MouseInput::sample() {
    for (auto& n : m_p) {
        const Port o = n;
        for (int k = 0; k < 2; ++k) {
            const int c = o.rawPot[k];
            const int s = o.stab[k];
            const int in = o.internal[k];
            n.internal[k] = (uint8_t)c;
            if (o.mode || o.assume) n.stab[k] = o.internal[k];
            if (c < s - 2) n.hist[k] = false;
            if (c > s + 2) n.hist[k] = true;
            if (c < s && (c < in - 2 || !o.hist[k])) n.stab[k] = (uint8_t)c;
            if (c > s && (c > in + 2 || o.hist[k])) n.stab[k] = (uint8_t)c;
        }
    }
}

void Mega65MouseInput::writeControl(uint8_t v) {
    catchUp();
    for (int i = 0; i < 2; ++i) {
        m_p[i].enable = (v >> i) & 1;
        m_p[i].assume = (v >> (i + 2)) & 1;
    }
    settle();
}

uint8_t Mega65MouseInput::debug() {
    catchUp();
    return (uint8_t)((m_p[0].atEdge ? 1 : 0) | (m_p[0].mode ? 2 : 0) | (m_p[1].atEdge ? 4 : 0) |
                     (m_p[1].mode ? 8 : 0) | (m_p[1].lastLU << 4) | (m_p[1].lastRD << 6));
}

void Mega65MouseInput::setLines(int port, uint8_t v) {
    catchUp();
    m_p[port & 1].raw = v & 0x1F;
    settle();
}

void Mega65MouseInput::setRawPots(int port, uint8_t x, uint8_t y) {
    catchUp();
    m_p[port & 1].rawPot[0] = x;
    m_p[port & 1].rawPot[1] = y;
}

uint8_t Mega65MouseInput::lines(int port) {
    catchUp();
    const Port& p = m_p[port & 1];
    return (uint8_t)((p.raw & 0x10) | p.out);
}

uint8_t Mega65MouseInput::pot(int port, int n) {
    catchUp();
    const Port& p = m_p[port & 1];
    if (!p.pots) return p.stab[n & 1];
    const uint8_t v = n & 1 ? p.y : p.x;
    return (uint8_t)((v & 0x3F) | ((~v & 0x40)) | ((v & 0x40) << 1));
}
