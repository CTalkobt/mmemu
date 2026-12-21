#include "keyboard_matrix_mega65.h"
#include "plugins/devices/mega65_io/main/mega65_key_tables.h"
#include <algorithm>

KbdMega65::KbdMega65()
    : m_colPort(this), m_rowPort(this)
{
    clearKeys();

    // MEGA65 Key Mapping (8x8 Matrix)
    // Based on C65 / Mega65 specifications.
    // row 0: DEL, RETURN, CRSR RIGHT, F7, F1, F3, F5, CRSR DOWN
    // row 1: 3, W, A, 4, Z, S, E, SHIFT_L
    // row 2: 5, R, D, 6, C, F, T, X
    // row 3: 7, Y, G, 8, B, H, U, V
    // row 4: 9, I, J, 0, M, K, O, N
    // row 5: +, P, L, -, ., :, @, ,
    // row 6: POUND, *, ;, HOME, SHIFT_R, =, ^, /
    // row 7: 1, <- (left arrow), CTRL, 2, SPACE, MEGA, Q, RUNSTOP
    // row 8 (C65, not on the CIA): NO SCROLL, TAB, ALT, HELP, F9, F11, F13, ESC

    // Format: {port A line, port B bit}, as for the C64: the KERNAL drives one
    // CIA1 port A line ($DC00) low and reads the pressed keys on port B ($DC01).
    // e.g. 'A' = {1, 2}: $DC00 = $FD reads $DC01 bit 2 low.
    m_keyMap["DEL"]       = {0, 0}; m_keyMap["BACKSPACE"] = {0, 0};
    m_keyMap["RETURN"]    = {0, 1}; m_keyMap["ENTER"]     = {0, 1};
    // CRSR RIGHT and CRSR DOWN; LEFT and UP are these with Shift (below), as
    // the MEGA65 presents its cursor keys to C64-mode software
    m_keyMap["RIGHT"]     = {0, 2};
    m_keyMap["F7"]        = {0, 3};
    m_keyMap["F1"]        = {0, 4};
    m_keyMap["F3"]        = {0, 5};
    m_keyMap["F5"]        = {0, 6};
    m_keyMap["DOWN"]      = {0, 7};

    m_keyMap["3"]         = {1, 0}; m_keyMap["W"]         = {1, 1};
    m_keyMap["A"]         = {1, 2}; m_keyMap["4"]         = {1, 3};
    m_keyMap["Z"]         = {1, 4}; m_keyMap["S"]         = {1, 5};
    m_keyMap["E"]         = {1, 6}; m_keyMap["SHIFT_L"]   = {1, 7}; m_keyMap["LSHIFT"] = {1, 7};

    m_keyMap["5"]         = {2, 0}; m_keyMap["R"]         = {2, 1};
    m_keyMap["D"]         = {2, 2}; m_keyMap["6"]         = {2, 3};
    m_keyMap["C"]         = {2, 4}; m_keyMap["F"]         = {2, 5};
    m_keyMap["T"]         = {2, 6}; m_keyMap["X"]         = {2, 7};

    m_keyMap["7"]         = {3, 0}; m_keyMap["Y"]         = {3, 1};
    m_keyMap["G"]         = {3, 2}; m_keyMap["8"]         = {3, 3};
    m_keyMap["B"]         = {3, 4}; m_keyMap["H"]         = {3, 5};
    m_keyMap["U"]         = {3, 6}; m_keyMap["V"]         = {3, 7};

    m_keyMap["9"]         = {4, 0}; m_keyMap["I"]         = {4, 1};
    m_keyMap["J"]         = {4, 2}; m_keyMap["0"]         = {4, 3};
    m_keyMap["M"]         = {4, 4}; m_keyMap["K"]         = {4, 5};
    m_keyMap["O"]         = {4, 6}; m_keyMap["N"]         = {4, 7};

    m_keyMap["+"]         = {5, 0}; m_keyMap["P"]         = {5, 1};
    m_keyMap["L"]         = {5, 2}; m_keyMap["-"]         = {5, 3};
    m_keyMap["."]         = {5, 4}; m_keyMap[":"]         = {5, 5};
    m_keyMap["@"]         = {5, 6}; m_keyMap[","]         = {5, 7};

    m_keyMap["POUND"]     = {6, 0}; m_keyMap["*"]         = {6, 1};
    m_keyMap[";"]         = {6, 2}; m_keyMap["HOME"]      = {6, 3}; m_keyMap["CLR"] = {6, 3};
    m_keyMap["SHIFT_R"]   = {6, 4}; m_keyMap["RSHIFT"]    = {6, 4};
    m_keyMap["="]         = {6, 5}; m_keyMap["^"]         = {6, 6};
    m_keyMap["/"]         = {6, 7};

    m_keyMap["1"]         = {7, 0}; m_keyMap["_"]         = {7, 1};
    m_keyMap["LEFTARROW"] = {7, 1}; m_keyMap["BACKARROW"] = {7, 1};
    m_keyMap["CTRL"]      = {7, 2}; m_keyMap["2"]         = {7, 3};
    m_keyMap["SPACE"]     = {7, 4}; m_keyMap["COMMODORE"] = {7, 5}; m_keyMap["MEGA"] = {7, 5};
    m_keyMap["Q"]         = {7, 6}; m_keyMap["RUNSTOP"]   = {7, 7};

    m_keyMap["NOSCRL"]    = {8, 0}; m_keyMap["NO_SCROLL"] = {8, 0};
    m_keyMap["TAB"]       = {8, 1}; m_keyMap["ALT"]       = {8, 2};
    m_keyMap["HELP"]      = {8, 3}; m_keyMap["F9"]        = {8, 4};
    m_keyMap["F11"]       = {8, 5}; m_keyMap["F13"]       = {8, 6};
    m_keyMap["ESC"]       = {8, 7};

    // Keys typed as SHIFT + another key
    m_combos = {
        {"F2", {"LSHIFT", "F1"}}, {"F4", {"LSHIFT", "F3"}}, {"F6", {"LSHIFT", "F5"}},
        {"F8", {"LSHIFT", "F7"}}, {"F10", {"LSHIFT", "F9"}}, {"F12", {"LSHIFT", "F11"}},
        {"F14", {"LSHIFT", "F13"}},
        {"!", {"LSHIFT", "1"}}, {"\"", {"LSHIFT", "2"}}, {"#", {"LSHIFT", "3"}},
        {"$", {"LSHIFT", "4"}}, {"%", {"LSHIFT", "5"}}, {"&", {"LSHIFT", "6"}},
        {"'", {"LSHIFT", "7"}}, {"(", {"LSHIFT", "8"}}, {")", {"LSHIFT", "9"}},
        {"?", {"LSHIFT", "/"}}, {"<", {"LSHIFT", ","}}, {">", {"LSHIFT", "."}},
        {"[", {"LSHIFT", ":"}}, {"]", {"LSHIFT", ";"}}, {"CLR", {"LSHIFT", "HOME"}},
        {"UP", {"LSHIFT", "DOWN"}}, {"LEFT", {"LSHIFT", "RIGHT"}},
    };
}

KbdMega65::~KbdMega65() = default;

void KbdMega65::reset() {
    clearKeys();
}

void KbdMega65::tick(uint64_t cycles) {
    if (!m_typeQueue.empty()) {
        if (m_typeTimer > 0) {
            m_typeTimer--;
        } else {
            auto& ev = m_typeQueue.front();
            if (m_keySink) m_keySink(ev.keyName, ev.down);
            else           pressKeyByName(ev.keyName, ev.down);
            m_typeQueue.erase(m_typeQueue.begin());
            m_typeTimer = 20000; // Delay between key events
        }
    }
    if (m_typeQueue.empty()) setTickNeeded(false);   // until a key is typed (#490)
}

void KbdMega65::keyDown(int row, int col) {
    if (row >= 0 && row < 8) {
        if (col >= 0 && col < 8) m_matrix[col] &= ~(uint8_t)(1 << row);
        else if (col == 8)       m_c65Row     &= ~(uint8_t)(1 << row);
    }
    updateRowVal();
}

void KbdMega65::keyUp(int row, int col) {
    if (row >= 0 && row < 8) {
        if (col >= 0 && col < 8) m_matrix[col] |= (uint8_t)(1 << row);
        else if (col == 8)       m_c65Row     |= (uint8_t)(1 << row);
    }
    updateRowVal();
}

void KbdMega65::clearKeys() {
    std::memset(m_matrix, 0xFF, sizeof(m_matrix));
    m_c65Row = 0xFF;
    m_cursorLeftUp = 0;
    updateRowVal();
}

bool KbdMega65::setKey(int keyNum, bool down) {
    if (keyNum < 0 || keyNum >= M65_KEY_COUNT) return false;
    if (down) keyDown(keyNum & 7, keyNum >> 3);
    else      keyUp  (keyNum & 7, keyNum >> 3);
    return true;
}

bool KbdMega65::isKeyDown(int keyNum) const {
    if (keyNum < 0 || keyNum >= M65_KEY_COUNT) return false;
    uint8_t line = (keyNum >> 3) < 8 ? m_matrix[keyNum >> 3] : m_c65Row;
    return !(line & (1 << (keyNum & 7)));
}

int KbdMega65::keyNumber(const std::string& keyName) const {
    std::string name = keyName;
    std::transform(name.begin(), name.end(), name.begin(), ::toupper);
    auto it = m_keyMap.find(name);
    if (it != m_keyMap.end()) return it->second.first * 8 + it->second.second;
    auto c = m_combos.find(name);
    if (c != m_combos.end()) return keyNumber(c->second.back());
    return -1;
}

uint8_t KbdMega65::modifiers() const {
    uint8_t m = 0;
    for (int k : {15, 52, 58, 61, 66, 64})
        if (isKeyDown(k)) m |= mega65BuckyForKey(k);
    if (m_capsLock) m |= M65_BUCKY_CAPS;
    return m;
}

bool KbdMega65::pressKeyByName(const std::string& keyName, bool down) {
    std::string name = keyName;
    std::transform(name.begin(), name.end(), name.begin(), ::toupper);

    if (name == "RESTORE") {
        if (down && m_sigRestore) m_sigRestore->pulse();
        return true;
    }

    if (name == "CAPS" || name == "CAPS_LOCK" || name == "CAPSLOCK") {
        // CAPS LOCK locks down: each press toggles it. It is on its own line
        // (key_caps), not in the matrix.
        if (down) {
            m_capsLock = !m_capsLock;
            if (m_sigCapsLockLed) m_sigCapsLockLed->set(m_capsLock);
        }
        return true;
    }

    // The MEGA65's own cursor UP and LEFT keys ($D60F); in the matrix they
    // are SHIFT + CRSR DOWN / RIGHT
    if (name == "UP")   m_cursorLeftUp = down ? (m_cursorLeftUp | 2) : (m_cursorLeftUp & ~2);
    if (name == "LEFT") m_cursorLeftUp = down ? (m_cursorLeftUp | 1) : (m_cursorLeftUp & ~1);

    auto it = m_keyMap.find(name);
    if (it != m_keyMap.end()) {
        // keyDown(row, col) takes the port B bit as row and the port A line as col
        int paLine = it->second.first, pbBit = it->second.second;
        if (down) keyDown(pbBit, paLine);
        else      keyUp  (pbBit, paLine);
        return true;
    }

    auto combo = m_combos.find(name);
    if (combo != m_combos.end()) return pressCombo(combo->second, down);

    return false;
}

bool KbdMega65::pressCombo(const std::vector<std::string>& keys, bool down) {
    bool ok = true;
    for (const auto& k : keys) ok &= pressKeyByName(k, down);
    return ok;
}

void KbdMega65::queueKey(const std::string& keyName, bool shifted) {
    setTickNeeded(true);
    if (shifted) m_typeQueue.push_back({"LSHIFT", true});
    m_typeQueue.push_back({keyName, true});
    m_typeQueue.push_back({keyName, false});
    if (shifted) m_typeQueue.push_back({"LSHIFT", false});
}

void KbdMega65::enqueueText(const std::string& text) {
    // Shifted symbols are typed as LSHIFT + their base key, so the key handler
    // sees the same modifier state as a real key press.
    static const std::map<char, const char*> kShifted = {
        {'!', "1"}, {'"', "2"}, {'#', "3"}, {'$', "4"}, {'%', "5"}, {'&', "6"},
        {'\'', "7"}, {'(', "8"}, {')', "9"}, {'?', "/"}, {'<', ","}, {'>', "."},
        {'[', ":"}, {']', ";"},
    };
    for (size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (c == '\\' && i + 1 < text.size()) {
            // Escapes, as for the C64: \n / \r = RETURN, \t = SPACE
            char e = text[++i];
            if      (e == 'n' || e == 'r') { queueKey("RETURN", false); continue; }
            else if (e == 't')             { queueKey("SPACE", false);  continue; }
            c = e;
        }
        // Default charset is uppercase/graphics, as on the C64: ASCII uppercase
        // is the unshifted letter key, ASCII lowercase the shifted one.
        if (c >= 'A' && c <= 'Z') {
            queueKey(std::string(1, c), false);
        } else if (c >= 'a' && c <= 'z') {
            queueKey(std::string(1, (char)std::toupper(c)), true);
        } else if (auto it = kShifted.find(c); it != kShifted.end()) {
            queueKey(it->second, true);
        } else if (c == ' ' || c == '\t') {
            queueKey("SPACE", false);
        } else if (c == '\n' || c == '\r') {
            queueKey("RETURN", false);
        } else {
            std::string s(1, c);
            if (m_keyMap.count(s)) queueKey(s, false);
        }
    }
}

IPortDevice* KbdMega65::getPort(int index) {
    return index == 0 ? (IPortDevice*)&m_colPort : (IPortDevice*)&m_rowPort;
}

void KbdMega65::updateRowVal() {
    uint8_t colSelect = m_colPort.driven();
    uint8_t result = 0xFF;

    for (int i = 0; i < 8; ++i) {
        if (!(colSelect & (1 << i))) {
            result &= m_matrix[i];
        }
    }
    m_rowVal = result;
}

void KbdMega65::ColumnPort::writePort(uint8_t v) {
    m_val = v;
    m_parent->updateRowVal();
}

void KbdMega65::ColumnPort::setDdr(uint8_t ddr) {
    m_ddr = ddr;
    m_parent->updateRowVal();
}

uint8_t KbdMega65::RowPort::readPort() {
    return m_parent->m_rowVal;
}
