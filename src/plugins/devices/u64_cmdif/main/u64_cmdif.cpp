#include "u64_cmdif.h"
#include "ultimate_dos.h"
#include "http_target.h"
#include "network_target.h"
#include "softiec_target.h"
#include "plugins/devices/reu/main/reu.h"
#include "plugins/devices/iec_drive/main/iec_drive.h"
#include <cstdio>
#include <cstdlib>

namespace {
const char* const STATES[4] = {"idle", "busy", "data (last)", "data (more)"};

void setText(UciReply& r, const std::string& s) { r.data.assign(s.begin(), s.end()); }

// The control target (software/io/command_interface/control_target.cc):
// identify and the hardware info; the rest acts on the Ultimate's own
// hardware (freeze, reboot, drives, palettes ...) and isn't modelled
class ControlTarget : public UciTarget {
public:
    void command(const std::vector<uint8_t>& cmd, UciReply& r) override {
        r.data.clear();
        r.last = true;
        r.status = "21,UNKNOWN COMMAND";
        const uint8_t op = cmd.size() > 1 ? cmd[1] : 0;
        if (op == 0x01) {                               // CTRL_CMD_IDENTIFY
            setText(r, "CONTROL TARGET V1.1");
            r.status = "00,OK";
        } else if (op == 0x28 && (cmd.size() < 3 || cmd[2] == 0)) {   // CTRL_CMD_GET_HWINFO, the product
            setText(r, "Ultimate 64-II");               // product.cc product_name (the Elite-II board)
            r.status = "00,OK";
        }
    }
};
}  // namespace

// CommandTarget (command_target.h): the empty target
void UciTarget::command(const std::vector<uint8_t>& cmd, UciReply& r) {
    r.data.clear();
    r.last = true;
    if (cmd.size() > 1 && cmd[1] == 0x01) {
        setText(r, "NO TARGET");
        r.status = "00,OK";
    } else {
        r.status = "21,UNKNOWN COMMAND";
    }
}

U64CommandInterface::U64CommandInterface() {
    setTickNeeded(false);
    for (auto& t : m_targets) t = std::make_unique<UciTarget>();
    m_targets[1] = std::make_unique<UltimateDos>(m_host);
    m_targets[2] = std::make_unique<UltimateDos>(m_host);
    auto net = std::make_unique<NetworkTarget>();
    m_net = net.get();
    m_targets[3] = std::move(net);
    m_targets[4] = std::make_unique<ControlTarget>();
    m_targets[5] = std::make_unique<SoftIecTarget>(m_host);
    auto http = std::make_unique<HttpTarget>([this] { return m_net->enabled(); });
    m_http = http.get();
    m_targets[6] = std::move(http);
    m_host.reuRam = [this]() -> std::vector<uint8_t>* {
        auto* reu = dynamic_cast<Reu*>(m_reu);
        return reu ? &reu->ram() : nullptr;
    };
}

U64CommandInterface::~U64CommandInterface() = default;

void U64CommandInterface::setLinkedDevice(const char* as, IOHandler* dev) {
    const std::string a(as);
    if (a == "reu") m_reu = dev;
    else if (a == "driveA") m_host.drives[0] = dynamic_cast<IecDrive*>(dev);
    else if (a == "driveB") m_host.drives[1] = dynamic_cast<IecDrive*>(dev);
    else if (a == "softiec") {
        m_host.softIec = dynamic_cast<IecDrive*>(dev);
        std::string err;
        setSoftIec(m_host.softIecMode == 1 ? "on" : m_host.softIecMode == 2 ? "off" : "uci", err);
    }
}

// command_protocol.vhd's reset; the menu's setting stays (the firmware
// writes it again), and each target forgets the program (c64_reset)
void U64CommandInterface::reset() {
    m_cmdPtr = m_respPtr = m_statPtr = m_respLen = m_statLen = 0;
    m_state = 0;
    m_error = m_hsNew = m_hsAcc = m_hsAbort = false;
    m_irqEn = m_freeze = m_trigger = false;
    m_target = -1;
    m_deferred = false;
    setTickNeeded(false);
    for (auto& t : m_targets) t->c64Reset();
    updateIrq();
}

uint8_t U64CommandInterface::statusRegister() const {
    return (uint8_t)((responseValid() ? 0x80 : 0) | (statusValid() ? 0x40 : 0) | (m_state << 4) | (m_error ? 0x08 : 0) |
                     (m_hsAbort ? 0x04 : 0) | (m_hsAcc ? 0x02 : 0) | (m_hsNew ? 0x01 : 0));
}

bool U64CommandInterface::ioPeek(IBus*, uint32_t addr, uint8_t* val) {
    if (!active() || (addr & 0xFFF8) != m_base) return false;
    switch (addr & 7) {
        case 3: *val = softIecId(); break;                                  // the Software IEC drive's number
        case 4: *val = statusRegister(); break;
        case 5: *val = irqActive() ? 0x49 : 0xC9; break;
        case 6: *val = responseValid() ? m_resp[(size_t)m_respPtr] : 0x00; break;
        case 7: *val = statusValid() ? m_stat[(size_t)m_statPtr] : 0x00; break;
        default: *val = 0xFF; break;
    }
    return true;
}

bool U64CommandInterface::ioRead(IBus* bus, uint32_t addr, uint8_t* val) {
    finishDeferred();
    if (!ioPeek(bus, addr, val)) return false;
    // A read of a queue moves it on (to its last byte) and ends the IRQ
    if ((addr & 7) == 6) {
        m_irqEn = false;
        if (m_respPtr != RESP_SIZE - 1) ++m_respPtr;
        updateIrq();
    } else if ((addr & 7) == 7) {
        m_irqEn = false;
        if (m_statPtr != STAT_SIZE - 1) ++m_statPtr;
        updateIrq();
    }
    return true;
}

bool U64CommandInterface::ioWrite(IBus* bus, uint32_t addr, uint8_t v) {
    if (!active() || (addr & 0xFFF8) != m_base) return false;
    if (bus && !m_dmaGiven) m_host.dma = bus;
    switch (addr & 7) {
        case 4:
            control(v);
            break;
        case 5:                                 // the command queue: its last byte takes the rest
            m_cmd[(size_t)m_cmdPtr] = v;
            if (m_cmdPtr != CMD_SIZE - 1) ++m_cmdPtr;
            break;
        default:
            break;
    }
    return true;
}

// command_protocol.vhd's control register write, then the firmware
void U64CommandInterface::control(uint8_t v) {
    if (v & 0x08) m_error = false;                          // CLR_ERR
    if (v & 0x01) {                                         // PUSH_CMD
        m_freeze = (v & 0x80) != 0;
        m_trigger = (v & 0x40) != 0;
        if (m_state == 0) {
            m_state = 1;
            m_hsNew = true;
        } else {
            m_error = true;
        }
        m_irqEn = (v & 0x20) != 0;
    }
    if ((v & 0x02) && dataState()) {                        // DATA_ACC
        m_hsAcc = (m_state & 1) != 0;                       // only after "more" does the firmware hear
        m_state &= 1;
        m_irqEn = false;
    }
    if (v & 0x04) m_hsAbort = true;                         // ABORT
    service();
    updateIrq();
}

void U64CommandInterface::handshakeReset() {
    m_hsNew = m_hsAcc = m_hsAbort = false;
    m_cmdPtr = 0;
    m_freeze = m_trigger = false;
    m_respPtr = m_statPtr = 0;
    m_state = 0;
}

// The reply into the queues (copy_result), then HANDSHAKE_VALIDATE_LAST
// or _MORE: the state goes to 10 or 11
void U64CommandInterface::copyResult(const UciReply& r) {
    m_respLen = (int)std::min(r.data.size(), (size_t)RESP_SIZE);
    std::copy(r.data.begin(), r.data.begin() + m_respLen, m_resp.begin());
    m_statLen = (int)std::min(r.status.size(), (size_t)STAT_SIZE - 1);
    std::copy(r.status.begin(), r.status.begin() + m_statLen, m_stat.begin());
    m_freeze = m_trigger = false;
    m_state = r.last ? 2 : 3;
    m_respPtr = m_statPtr = 0;
}

// CommandInterface::handle_event: an abort, then data accepted, then a new command
void U64CommandInterface::service() {
    if (m_hsAbort) {
        const int taken = m_respPtr;                        // read before the reset rewinds it
        handshakeReset();
        m_deferred = false;
        setTickNeeded(false);
        if (m_target >= 0) m_targets[(size_t)m_target]->abort(taken);
    }
    if (m_hsAcc) {
        if (m_target >= 0) {
            UciReply r;
            m_targets[(size_t)m_target]->more(r);
            copyResult(r);
        }
        m_hsAcc = false;                                    // HANDSHAKE_ACCEPT_NEXTDATA
    }
    if (m_hsNew) {
        const int length = m_cmdPtr;
        if (length) {
            std::vector<uint8_t> cmd(m_cmd.begin(), m_cmd.begin() + length);
            m_target = cmd[0] & 0x0F;
            const bool noReply = (cmd[0] & 0x80) != 0;
            ++m_commands;
            UciReply r;
            m_targets[(size_t)m_target]->command(cmd, r);
            m_hsNew = false;                                // HANDSHAKE_ACCEPT_COMMAND
            m_cmdPtr = 0;
            if (r.deferred) {                               // Command Busy until the target has it
                m_deferred = true;
                m_deferredNoReply = noReply;
                setTickNeeded(true);
                finishDeferred();
            } else if (noReply) {
                handshakeReset();
            } else {
                copyResult(r);
            }
        } else {                                            // a null command: an empty reply
            m_hsNew = false;
            m_cmdPtr = 0;
            copyResult(UciReply{});
            m_statLen = 0;
        }
    }
}

// The firmware's deferred_reply, as command_deferred_done wakes it: the
// reply goes into the queues (or the handshake resets, for no reply)
void U64CommandInterface::finishDeferred() {
    if (!m_deferred || m_target < 0) return;
    UciReply r;
    if (!m_targets[(size_t)m_target]->poll(r)) return;
    m_deferred = false;
    setTickNeeded(false);
    if (m_deferredNoReply) handshakeReset();
    else copyResult(r);
    updateIrq();
}

// announce_kernal_device: the drive's number while the command interface
// serves it (UCI only or enabled), else 31 (KERNAL_DEVICE_NONE)
uint8_t U64CommandInterface::softIecId() const {
    if (!m_host.softIec || m_host.softIecMode == 2) return 31;
    return (uint8_t)(m_host.softIec->unit() & 0x1F);
}

// The menu's "IEC Drive": UCI only (the target serves the drive, the bus
// doesn't see it), enabled (on the bus too) or disabled
bool U64CommandInterface::setSoftIec(const std::string& mode, std::string& err) {
    int m;
    if (mode == "uci") m = 0;
    else if (mode == "on" || mode == "enabled") m = 1;
    else if (mode == "off" || mode == "disabled") m = 2;
    else { err = "the Software IEC drive is uci (UCI only), on or off"; return false; }
    m_host.softIecMode = m;
    if (m_host.softIec) m_host.softIec->setOption("power", m == 1 ? "on" : "off", err);
    return true;
}

bool U64CommandInterface::setCartridge(IC64Cartridge* cart) {
    using namespace c64cart_io;
    const uint16_t require = cart ? cart->ioRequire() : 0, prohibit = cart ? cart->ioProhibit() : 0;
    m_cartNeeds = (require & (UCI | UCI_DFFC | UCI_DE1C)) != 0;
    m_base = (require & UCI_DE1C) ? 0xDE18 : 0xDF18;
    // A cartridge that needs it has it at its address; the prohibit only
    // rules out the others (EasyFlash: required at $DE1C, prohibited at $DF1C)
    m_cartOff = !m_cartNeeds && (prohibit & (UCI | UCI_DFFC | UCI_DE1C)) != 0;
    updateIrq();
    return true;
}

void U64CommandInterface::updateIrq() {
    if (m_irq) m_irq->set(irqActive() && active());
}

bool U64CommandInterface::setOption(const std::string& key, const std::string& value, std::string& err) {
    if (key == "enabled") {
        if (value == "on" || value == "1" || value == "enabled") m_enabled = true;
        else if (value == "off" || value == "0" || value == "disabled") m_enabled = false;
        else { err = "the command interface is on or off"; return false; }
        updateIrq();
        return true;
    }
    if (key == "root") {
        // "~/..." is the user's home (the CLI passes it unexpanded)
        const char* home = getenv("HOME");
        m_host.root = (value.rfind("~/", 0) == 0 && home) ? std::string(home) + value.substr(1) : value;
        return true;
    }
    if (key == "volume") {
        if (value.empty() || value.find('/') != std::string::npos) { err = "a volume name has no '/'"; return false; }
        m_host.volume = value;
        return true;
    }
    if (key == "home") { m_host.home = value; return true; }
    if (key == "network") {
        if (value == "on" || value == "1") m_net->setEnabled(true);
        else if (value == "off" || value == "0") m_net->setEnabled(false);
        else { err = "the network target is on or off"; return false; }
        return true;
    }
    if (key == "softiec") return setSoftIec(value, err);
    if (key == "softiecFolder" || key == "softiecUnit") {
        if (!m_host.softIec) { err = "this machine has no Software IEC drive"; return false; }
        if (key == "softiecUnit") return m_host.softIec->setOption("unit", value, err);
        const char* home = getenv("HOME");
        const std::string dir = (value.rfind("~/", 0) == 0 && home) ? std::string(home) + value.substr(1) : value;
        if (!m_host.softIec->mountDisk(m_host.softIec->unit(), dir)) { err = "no such folder: " + dir; return false; }
        return true;
    }
    err = "the command interface's options are enabled (on, off), root (a host directory), volume, home, network (on, off), softiec (uci, on, off), softiecFolder and softiecUnit";
    return false;
}

std::string U64CommandInterface::summary() const {
    char buf[160];
    char at[40];
    snprintf(at, sizeof at, "on ($%04X-$%04X)", (unsigned)m_base + 4, (unsigned)m_base + 7);
    std::string s = std::string("Command interface: ") + (active() ? at : "off") +
                    (m_cartNeeds ? " (the cartridge needs it there)" : m_cartOff ? " (the cartridge rules it out)" : "") + "\n";
    snprintf(buf, sizeof buf, "  State: %s, status $%02X, %llu commands\n", STATES[m_state & 3], statusRegister(),
             (unsigned long long)m_commands);
    s += buf;
    s += "  DOS volume: /" + m_host.volume + "/ = " + (m_host.root.empty() ? "(no host directory: uci root <dir>)" : m_host.root) + "\n";
    s += "  Home: " + m_host.home + "\n";
    for (int t : {1, 2}) {
        auto* d = dynamic_cast<UltimateDos*>(m_targets[(size_t)t].get());
        if (d) s += "  DOS " + std::to_string(t) + " path: " + d->path() + "\n";
    }
    s += "  Network: " + m_net->summary() + "\n";
    s += "  HTTP: " + m_http->summary() + "\n";
    if (m_host.softIec) {
        static const char* const MODES[3] = {"UCI only", "on (and on the bus)", "off"};
        s += std::string("  Software IEC: ") + MODES[m_host.softIecMode] + ", unit " + std::to_string(m_host.softIec->unit()) +
             ", " + m_host.softIec->getMountedDiskPath(m_host.softIec->unit()) + "\n";
    }
    s += std::string("  REU: ") + (m_reu ? "fitted" : "none") + "\n";
    for (int i = 0; i < 2; ++i)
        if (m_host.drives[i]) s += "  " + m_host.drives[i]->statusLine();
    return s;
}

bool U64CommandInterface::deviceCommand(const std::string& verb, const std::vector<std::string>& args, std::string& out) {
    if (verb != "uci") return false;
    std::string err;
    if (args.empty()) {
        out = summary();
    } else if (args.size() == 1 && (args[0] == "on" || args[0] == "off")) {
        setOption("enabled", args[0], err);
        out = summary();
    } else if (args.size() == 2 && args[0] == "softiec") {
        if (setSoftIec(args[1], err)) out = summary();
        else out = "Error: " + err + "\n";
    } else if (args.size() == 3 && args[0] == "softiec" && (args[1] == "folder" || args[1] == "unit")) {
        if (setOption(args[1] == "folder" ? "softiecFolder" : "softiecUnit", args[2], err)) out = summary();
        else out = "Error: " + err + "\n";
    } else if (args.size() == 2 && (args[0] == "root" || args[0] == "volume" || args[0] == "home" || args[0] == "network")) {
        if (setOption(args[0], args[1], err)) out = summary();
        else out = "Error: " + err + "\n";
    } else {
        out = "Usage: uci [on|off] | uci root <host directory> | uci volume <name> | uci home <path> | uci network on|off\n"
              "       uci softiec uci|on|off | uci softiec folder <host dir> | uci softiec unit <8-30>\n";
    }
    return true;
}

void U64CommandInterface::getDeviceInfo(DeviceInfo& out) const {
    out.name = name();
    out.baseAddr = baseAddr();
    out.addrMask = addrMask();
    out.registers.push_back({"STATUS", 4, statusRegister(), "data, status, state (2), error, abort, accepted, new command", {}});
    out.registers.push_back({"ID", 5, (uint8_t)(irqActive() ? 0x49 : 0xC9), "$C9 ($49 with the IRQ on)", {}});
    out.state.push_back({"Enabled", active() ? "yes" : m_enabled ? "no (the cartridge rules it out)" : "no"});
    out.state.push_back({"State", STATES[m_state & 3]});
    out.state.push_back({"Response", std::to_string(m_respPtr) + "/" + std::to_string(m_respLen)});
    out.state.push_back({"Status", std::to_string(m_statPtr) + "/" + std::to_string(m_statLen)});
    out.state.push_back({"Target", m_target < 0 ? "-" : std::to_string(m_target)});
    out.state.push_back({"Network", m_net->summary()});
    out.state.push_back({"HTTP", m_http->summary()});
    out.state.push_back({"Volume", "/" + m_host.volume + "/ = " + (m_host.root.empty() ? "-" : m_host.root)});
}
