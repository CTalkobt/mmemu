#include "mega65_ps2_keys.h"

void Mega65Ps2Keys::reset() {
    for (int k = 0; k < 72; k++) if (m_down[k]) setKey(k, false);
    m_left = m_up = m_right = m_crsrDown = m_rshift = true;
    m_joylock = false;
    for (int p = 0; p < 2; p++) {
        if (m_joy[p] != 0x1F && m_out.joystick) m_out.joystick(p, 0x1F);
        m_joy[p] = 0x1F;
    }
}

void Mega65Ps2Keys::setKey(int keyNum, bool down) {
    if (keyNum < 0 || keyNum >= 72 || m_down[keyNum] == down) return;   // (typematic repeats change nothing)
    m_down[keyNum] = down;
    if (m_out.key) m_out.key(keyNum, down);
}

void Mega65Ps2Keys::setJoy(int port, int bit, bool released) {
    const uint8_t old = m_joy[port];
    m_joy[port] = released ? (uint8_t)(old | (1 << bit)) : (uint8_t)(old & ~(1 << bit));
    if (m_joy[port] != old && m_out.joystick) m_out.joystick(port, m_joy[port]);
}

// cursor_update_state: keys 7, 2 and 52 follow the cursor keys and right SHIFT
void Mega65Ps2Keys::combine() {
    setKey(7, !(m_crsrDown && m_up));
    setKey(2, !(m_left && m_right));
    setKey(52, !(m_rshift && m_up && m_left));
}

void Mega65Ps2Keys::keycode(uint16_t code) {
    if (m_enabled && !m_enabled()) return;
    const uint8_t scan = (uint8_t)code;
    const bool brk = code & 0x1000;              // 1: released
    if (scan == 0xF0 || scan == 0xE0) return;    // (the frame's own bits say break / extended)
    const int full = (code & 0x100) | scan;
    // The VHDL's table: matrix key numbers, then the special cases
    static const struct { uint16_t code; int8_t key; } TABLE[] = {
        {0x066, 0}, {0x05A, 1}, {0x083, 3}, {0x005, 4}, {0x004, 5}, {0x003, 6},
        {0x026, 8}, {0x025, 11}, {0x01A, 12}, {0x024, 14},
        {0x02E, 16}, {0x02D, 17}, {0x036, 19}, {0x021, 20}, {0x02B, 21}, {0x02C, 22}, {0x022, 23},
        {0x03D, 24}, {0x035, 25}, {0x034, 26}, {0x03E, 27}, {0x032, 28}, {0x033, 29}, {0x03C, 30}, {0x02A, 31},
        {0x046, 32}, {0x043, 33}, {0x03B, 34}, {0x045, 35}, {0x03A, 36}, {0x042, 37}, {0x044, 38}, {0x031, 39},
        {0x04E, 40}, {0x04D, 41}, {0x04B, 42}, {0x055, 43}, {0x049, 44}, {0x04C, 45}, {0x054, 46}, {0x041, 47},
        {0x170, 48}, {0x05B, 49}, {0x052, 50}, {0x16C, 51}, {0x05D, 53}, {0x171, 54}, {0x04A, 55},
        {0x016, 56}, {0x00E, 57}, {0x014, 58}, {0x01E, 59}, {0x11F, 61}, {0x127, 61}, {0x015, 62}, {0x076, 63},
        {0x07E, 64}, {0x00D, 65}, {0x011, 66}, {0x111, 66}, {0x001, 68}, {0x078, 69}, {0x007, 70}, {0x112, 71},
    };
    for (const auto& e : TABLE)
        if (e.code == full) { setKey(e.key, !brk); return; }

    // the joystick lock's keys: a key, or a joystick line
    auto lockable = [&](int key, int port, int bit) {
        if (m_joylock) setJoy(port, bit, brk); else setKey(key, !brk);
    };
    switch (full) {
        case 0x058: if (brk && m_out.capsLock) m_out.capsLock(); return;
        case 0x17D: if (m_out.restore) m_out.restore(!brk); return;
        case 0x07D: setJoy(0, 0, brk); return;
        case 0x07A: setJoy(0, 1, brk); return;
        case 0x06C: setJoy(0, 2, brk); return;
        case 0x069: setJoy(0, 3, brk); return;
        case 0x070: setJoy(0, 4, brk); return;
        case 0x073: setJoy(1, 4, brk); return;
        case 0x074: case 0x174:
            if (m_joylock) setJoy(1, 3, brk); else { m_right = brk; combine(); }
            return;
        case 0x072: case 0x0CD: case 0x172:
            if (m_joylock) setJoy(1, 1, brk); else { m_crsrDown = brk; combine(); }
            return;
        case 0x075: case 0x0C8: case 0x175:
            if (m_joylock) setJoy(1, 0, brk); else { m_up = brk; combine(); }
            return;
        case 0x06B: case 0x0CB: case 0x16B:
            if (m_joylock) setJoy(1, 2, brk); else { m_left = brk; combine(); }
            return;
        case 0x059: case 0x159: m_rshift = brk; combine(); return;
        case 0x01D: lockable(9, 0, 0); return;    // W
        case 0x01C: lockable(10, 0, 2); return;   // A
        case 0x01B: lockable(13, 0, 1); return;   // S
        case 0x023: lockable(18, 0, 3); return;   // D
        case 0x012: lockable(15, 0, 4); return;   // left SHIFT
        case 0x029: lockable(60, 1, 4); return;   // SPACE
        case 0x077:                               // NUM LOCK: HELP, and the joystick lock
            setKey(67, !brk);
            if (brk) m_joylock = !m_joylock;
            return;
        default: return;
    }
}
