#include "test_harness.h"
#include "plugins/devices/keyboard/main/mega65_ps2_keys.h"
#include <vector>

namespace {
struct Rig {
    Mega65Ps2Keys p;
    std::vector<std::pair<int, bool>> keys;
    uint8_t joy[2] = {0x1F, 0x1F};
    int caps = 0, restores = 0;
    bool enabled = true;
    Rig() {
        p.setEnabled([this]() { return enabled; });
        p.setOutputs({
            [this](int k, bool d) { keys.push_back({k, d}); },
            [this](bool d) { if (d) restores++; },
            [this]() { caps++; },
            [this](int port, uint8_t b) { joy[port] = b; },
        });
    }
    void code(uint16_t c) { p.keycode(c); }
    void tap(uint16_t c) { code(c); code((uint16_t)(c | 0x1000)); }
};
}

// ps2_to_matrix.vhdl's table: scan code -> matrix key, bit 12 = released;
// repeats of a held key change nothing
TEST_CASE(mega65_ps2_keys_table) {
    Rig r;
    r.code(0x01C);                                           // A: key 10
    r.code(0x01C);                                           // typematic repeat
    r.code(0x11C);                                           // (extended $11C: not A)
    r.code(0x101C);
    ASSERT_EQ((int)r.keys.size(), 2);
    ASSERT(r.keys[0] == std::make_pair(10, true));
    ASSERT(r.keys[1] == std::make_pair(10, false));
    r.keys.clear();
    r.tap(0x170);                                            // extended $70: POUND, 48
    r.tap(0x112);                                            // extended $12: ESC, 71
    ASSERT_EQ(r.keys[0].first, 48);
    ASSERT_EQ(r.keys[2].first, 71);
    r.keys.clear();
    r.code(0x0F0);                                           // prefixes alone: nothing
    r.code(0x0E0);
    ASSERT(r.keys.empty());
    r.enabled = false;                                       // $D612 bit 1 clear
    r.tap(0x01C);
    ASSERT(r.keys.empty());
}

// UP is CRSR DOWN + right SHIFT, LEFT is CRSR RIGHT + right SHIFT (the
// idle-cycle state machine); a key stays down while any of its sources is
TEST_CASE(mega65_ps2_keys_cursors_combine) {
    Rig r;
    r.code(0x175);                                           // UP
    ASSERT(r.p.keyDown(7));
    ASSERT(r.p.keyDown(52));
    r.code(0x172);                                           // DOWN as well
    r.code(0x1175);                                          // UP up: CRSR DOWN stays, SHIFT goes
    ASSERT(r.p.keyDown(7));
    ASSERT(!r.p.keyDown(52));
    r.code(0x1172);
    ASSERT(!r.p.keyDown(7));
    r.code(0x059);                                           // right SHIFT
    r.code(0x16B);                                           // LEFT
    ASSERT(r.p.keyDown(2));
    r.code(0x1059);
    ASSERT(r.p.keyDown(52));                                 // held by LEFT
    r.code(0x116B);
    ASSERT(!r.p.keyDown(52));
    ASSERT(!r.p.keyDown(2));
}

// NUM LOCK (HELP) toggles the joystick lock on release: W/A/S/D and left
// SHIFT then drive joystick A, the cursor keys and SPACE joystick B. CAPS
// LOCK toggles on release, PAGE UP is RESTORE.
TEST_CASE(mega65_ps2_keys_joystick_lock) {
    Rig r;
    r.code(0x077);
    ASSERT(r.p.keyDown(67));
    ASSERT(!r.p.joylock());
    r.code(0x1077);
    ASSERT(r.p.joylock());
    r.keys.clear();
    r.code(0x01D);                                           // W: joystick A up
    ASSERT_EQ((int)r.joy[0], 0x1E);
    r.code(0x029);                                           // SPACE: joystick B fire
    ASSERT_EQ((int)r.joy[1], 0x0F);
    r.code(0x174);                                           // RIGHT: joystick B right
    ASSERT_EQ((int)r.joy[1], 0x07);
    ASSERT(r.keys.empty());
    r.code(0x101D); r.code(0x1029); r.code(0x1174);
    ASSERT_EQ((int)r.joy[0], 0x1F);
    ASSERT_EQ((int)r.joy[1], 0x1F);
    r.tap(0x077);                                            // lock off: W is a key again
    r.code(0x01D);
    ASSERT(r.p.keyDown(9));
    r.code(0x070);                                           // keypad 0: joystick A fire, always
    ASSERT_EQ((int)r.joy[0], 0x0F);
    r.code(0x058);
    ASSERT_EQ(r.caps, 0);
    r.code(0x1058);
    ASSERT_EQ(r.caps, 1);
    r.code(0x17D);
    ASSERT_EQ(r.restores, 1);
}
