#pragma once

#include <cstdint>

/**
 * The MEGA65's control port input stage (mega65-core src/vhdl/
 * mouse_input.vhdl), between the two control ports and the CIA and pots:
 *
 * - The pots are sampled every 514 cycles of the NTSC phi clock (a count
 *   of 0-255 for each), then de-jittered: a 1351's values must move by
 *   more than 2, or keep moving the same way, before they show. With
 *   $D61B's "assume Amiga mouse" bit the de-jitter is off.
 * - With $D61B's Amiga mouse enable, a port whose pots sit at an edge
 *   (upper nybble $0 or $F) and whose lines show up+down or left+right
 *   together is taken for an Amiga mouse. Its quadrature lines then count
 *   a 7-bit X and Y that stand in for a 1351's pots, its direction lines
 *   are hidden from the CIA, and its right button (on POTX) shows as up.
 *   About 6 seconds with every line released ends the Amiga mode.
 *
 * Lines are active low: bit 0 up, 1 down, 2 left, 3 right, 4 fire. The
 * clock is the CPU's 40.5 MHz clock; the stage catches up on it when a
 * line changes or an output is read.
 */
class Mega65MouseInput {
public:
    static constexpr uint64_t TIMEOUT = 250000000;      // ma_amiga_mode_timeout
    static constexpr uint64_t SAMPLE_CLOCKS = 20354;    // 514 NTSC phi (1022727 Hz) at 40.5 MHz

    void setClock(const uint64_t* clocks) { m_clocks = clocks; }

    /** $D61B write: bits 0/1 Amiga mouse on port 1/2, bits 2/3 assume it. */
    void writeControl(uint8_t v);
    /** $D61B read (mouse_debug): bit 0 port 1's pots at an edge, 1 its
     *  Amiga mode, 2-3 the same for port 2, 4-5 port 2's last up/left, 6-7
     *  its last down/right. */
    uint8_t debug();

    /** A port's lines as the joystick and the device on it drive them. */
    void setLines(int port, uint8_t lines);
    /** A port's pots as its device presents them (255: nothing there). */
    void setRawPots(int port, uint8_t x, uint8_t y);

    /** The lines the CIA sees. */
    uint8_t lines(int port);
    /** pota_x/pota_y/potb_x/potb_y: what $D620-$D623 and the SIDs read. */
    uint8_t pot(int port, int n);

    bool amigaMode(int port) { catchUp(); return m_p[port & 1].mode; }

private:
    struct Port {
        uint8_t raw = 0x1F;
        uint8_t rawPot[2] = {255, 255};
        bool enable = false, lastEnable = false, assume = false;
        bool mode = false, pots = false;
        bool held = false;                  // a line low in Amiga mode: the timeout restarts
        uint64_t deadline = 0;              // when the Amiga mode ends (0: not counting)
        uint8_t rflags = 0;
        uint8_t x = 0x7F, y = 0x7F;         // the integrated position, 7 bits
        uint8_t internal[2] = {0, 0};       // pot*_internal: the last sample
        uint8_t stab[2] = {0, 0};           // pot*_internal_stabilised
        bool hist[2] = {false, false};
        bool atEdge = false;
        uint8_t lastLU = 3, lastRD = 3;     // (left, up), (right, down)
        uint8_t out = 0x0F;                 // the direction lines out
    };

    uint64_t now() const { return m_clocks ? *m_clocks : 0; }
    void catchUp();
    void clock();                           // one clock of the line logic, both ports
    void settle();                          // the clocks an event takes to settle
    void sample();                          // the end of a pot sampling period

    Port m_p[2];
    const uint64_t* m_clocks = nullptr;
    uint64_t m_nextSample = SAMPLE_CLOCKS;
};
