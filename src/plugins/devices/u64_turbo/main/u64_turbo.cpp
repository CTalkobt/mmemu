#include "u64_turbo.h"
#include <cstdlib>

// u64_config.cc speeds_u64ii: the U64 Elite-II's (and C64U's) table
static const int kSpeedMHz[16] = { 1, 2, 3, 4, 6, 8, 10, 12, 14, 16, 20, 24, 32, 40, 48, 64 };
static const char* const kControlNames[] = { "off", "manual", "registers", "enable-bit" };

U64Turbo::U64Turbo() {
    setTickNeeded(false);
    reset();
}

int U64Turbo::speedMHz(int index) { return kSpeedMHz[index & 15]; }

int U64Turbo::speedIndex(int mhz) {
    for (int i = 0; i < 16; ++i)
        if (kSpeedMHz[i] == mhz) return i;
    return -1;
}

int U64Turbo::speed() const {
    switch (m_control) {
        case Control::Off:       return 0;
        case Control::Manual:    return m_menuSpeed;
        case Control::Registers: return m_d031 & 15;
        case Control::EnableBit: return m_enabled ? (m_d031 & 15) : 0;
    }
    return 0;
}

bool U64Turbo::badlines() const {
    switch (m_control) {
        case Control::Off:       return true;
        case Control::Manual:    return m_menuBadlines;
        case Control::Registers: return !(m_d031 & 0x80);
        case Control::EnableBit: return m_enabled ? !(m_d031 & 0x80) : true;
    }
    return true;
}

void U64Turbo::reset() {
    m_d031 = menuD031();
    m_enabled = true;
}

bool U64Turbo::ioRead(IBus*, uint32_t addr, uint8_t* val) {
    if (!registersOn()) return false;
    switch (addr) {
        case 0xD031:
            *val = (uint8_t)(m_d031 | 0x70);
            return true;
        case 0xD030:
            if (m_control != Control::EnableBit) return false;
            *val = (uint8_t)(0xFE | (speed() != 0 || !badlines() ? 1 : 0));
            return true;
    }
    return false;
}

bool U64Turbo::ioWrite(IBus*, uint32_t addr, uint8_t val) {
    if (!registersOn()) return false;
    switch (addr) {
        case 0xD031: m_d031 = (uint8_t)(val & 0x8F); return true;
        case 0xD07A: m_d031 = (uint8_t)(m_d031 & 0x80); return true;                 // 1 MHz
        case 0xD07B: m_d031 = (uint8_t)((m_d031 & 0x80) | speedIndex(20)); return true;
        case 0xD030:
            if (m_control != Control::EnableBit) return false;
            m_enabled = val & 1;
            return true;
    }
    return false;
}

bool U64Turbo::setOption(const std::string& key, const std::string& value, std::string& err) {
    if (key == "control") {
        for (int i = 0; i < 4; ++i)
            if (value == kControlNames[i]) { m_control = (Control)i; reset(); return true; }
        err = "control: off, manual, registers or enable-bit";
        return false;
    }
    if (key == "speed") {
        std::string v = value;
        if (v.size() > 3 && v.compare(v.size() - 3, 3, "MHz") == 0) v.resize(v.size() - 3);
        char* end = nullptr;
        const long mhz = std::strtol(v.c_str(), &end, 10);
        const int idx = (end && *end == 0) ? speedIndex((int)mhz) : -1;
        if (idx < 0) { err = "speed: 1 2 3 4 6 8 10 12 14 16 20 24 32 40 48 64 (MHz)"; return false; }
        m_menuSpeed = idx;
        reset();
        return true;
    }
    if (key == "badlines") {
        if (value == "on" || value == "true" || value == "1") m_menuBadlines = true;
        else if (value == "off" || value == "false" || value == "0") m_menuBadlines = false;
        else { err = "badlines: on or off"; return false; }
        reset();
        return true;
    }
    err = "no such option (control, speed, badlines)";
    return false;
}

bool U64Turbo::deviceCommand(const std::string& verb, const std::vector<std::string>& args, std::string& out) {
    if (verb != "turbo") return false;
    if (args.size() == 2) {
        std::string err;
        if (!setOption(args[0], args[1], err)) { out = err + "\n"; return true; }
    } else if (!args.empty()) {
        out = "turbo [control|speed|badlines <value>]\n";
        return true;
    }
    out = "Turbo control: " + std::string(kControlNames[(int)m_control]) +
          ", menu " + std::to_string(speedMHz(m_menuSpeed)) + " MHz bad lines " + (m_menuBadlines ? "on" : "off") +
          "; now " + std::to_string(speedMHz(speed())) + " MHz bad lines " + (badlines() ? "on" : "off") + "\n";
    return true;
}

void U64Turbo::getDeviceInfo(DeviceInfo& out) const {
    out.name = name();
    out.baseAddr = baseAddr();
    out.addrMask = addrMask();
    out.registers.push_back({"D031", 0x31, m_d031, "speed index (bits 0-3), bit 7 = bad lines off", {}});
    out.registers.push_back({"D030", 0x30, (uint8_t)(m_enabled ? 1 : 0), "turbo enable (enable-bit mode)", {}});
    out.state.push_back({"Control", kControlNames[(int)m_control]});
    out.state.push_back({"Speed", std::to_string(speedMHz(speed())) + " MHz"});
    out.state.push_back({"Bad lines", badlines() ? "on" : "off"});
}
