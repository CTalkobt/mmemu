#include "gdb_server.h"
#include "machine_step.h"
#include "cli_interpreter.h"
#include "libcore/main/icore.h"
#include "libcore/main/machine_desc.h"
#include "libcore/main/machine_speed.h"
#include "libmem/main/ibus.h"
#include "libdebug/main/debug_context.h"
#include "libdevices/main/ivideo_output.h"
#include "libdevices/main/io_registry.h"
#include "libdebug/main/breakpoint_list.h"
#include "libtoolchain/main/variable_symbol.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <sstream>
#include <iomanip>
#include <cstring>
#include <cerrno>
#include <cctype>
#include <fnmatch.h>

#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// PacketSize and other qSupported numbers are hex, with no leading zeros
static std::string hexNumber(uint32_t v) {
    char b[12];
    std::snprintf(b, sizeof b, "%x", v);
    return b;
}

std::string GdbServer::toHexByte(uint8_t v) {
    char buf[3];
    std::snprintf(buf, sizeof(buf), "%02x", v);
    return buf;
}

std::string GdbServer::toHex16LE(uint16_t v) {
    // GDB expects little-endian byte order in hex
    return toHexByte(v & 0xFF) + toHexByte((v >> 8) & 0xFF);
}

uint8_t GdbServer::fromHex(char hi, char lo) {
    auto nibble = [](char c) -> uint8_t {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + c - 'a';
        if (c >= 'A' && c <= 'F') return 10 + c - 'A';
        return 0;
    };
    return (nibble(hi) << 4) | nibble(lo);
}

// ---------------------------------------------------------------------------
// Register layout: by the CPU (GDB's 6502 order, the SM83's and 8085's as GDB's Z80, else the core's)
// ---------------------------------------------------------------------------

int GdbServer::findCoreReg(const char* name) const {
    const int rc = m_cpu->regCount();
    for (int i = 0; i < rc; ++i) {
        if (std::strcmp(m_cpu->regDescriptor(i)->name, name) == 0) return i;
    }
    return -1;
}

bool GdbServer::is6502Family() const {
    const std::string isa = m_cpu->isaName();
    return isa == "6502" || isa == "65C02" || isa == "45GS02";
}

std::vector<GdbServer::GdbReg> GdbServer::regLayout() const {
    std::vector<GdbReg> out;
    const std::string isa = m_cpu->isaName();
    if (is6502Family()) {
        for (const char* n : {"A", "X", "Y", "SP", "PC", "P"})
            out.push_back({n, findCoreReg(n), std::strcmp(n, "PC") == 0 ? 2 : 1});
        if (isa == "45GS02") {
            // After GDB's 6502 registers, so clients of that layout still read it (#446)
            out.push_back({"Z", findCoreReg("Z"), 1});
            out.push_back({"B", findCoreReg("B"), 1});
            out.push_back({"SPH", findCoreReg("SP"), 1, 8});
        }
    } else if (isa == "sm83" || isa == "8085") {
        for (const char* n : {"AF", "BC", "DE", "HL", "SP", "PC"}) out.push_back({n, findCoreReg(n), 2});
    } else {
        const int rc = m_cpu->regCount();
        for (int i = 0; i < rc; ++i) {
            const RegDescriptor* d = m_cpu->regDescriptor(i);
            if (d->flags & REGFLAG_INTERNAL) continue;
            out.push_back({d->name, i, (int)d->width});
        }
    }
    return out;
}

std::string GdbServer::targetXml() const {
    std::string x = "<?xml version=\"1.0\"?><!DOCTYPE target SYSTEM \"gdb-target.dtd\"><target version=\"1.0\">"
                    "<feature name=\"org.mmemu." + std::string(m_cpu->isaName()) + "\">";
    for (const auto& r : regLayout()) {
        std::string name = r.name;
        for (auto& c : name) c = (char)std::tolower((unsigned char)c);
        const bool pc = r.coreIdx >= 0 && r.shift == 0 && (m_cpu->regDescriptor(r.coreIdx)->flags & REGFLAG_PC);
        const bool sp = r.coreIdx >= 0 && r.shift == 0 && (m_cpu->regDescriptor(r.coreIdx)->flags & REGFLAG_SP);
        x += "<reg name=\"" + name + "\" bitsize=\"" + std::to_string(r.bytes * 8) + "\"" +
             (pc ? " type=\"code_ptr\"" : sp ? " type=\"data_ptr\"" : "") + "/>";
    }
    return x + "</feature></target>";
}

// ---------------------------------------------------------------------------
// RSP packet framing
// ---------------------------------------------------------------------------

void GdbServer::quickAck(int fd) {
#ifdef TCP_QUICKACK
    // Linux turns quick ACKs off again by itself: set it before each read
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_QUICKACK, &one, sizeof(one));
#else
    (void)fd;
#endif
}

std::string GdbServer::recvPacket(int fd) {
    // Read until we get a complete $...#xx packet
    // Also handle bare 0x03 (Ctrl+C interrupt)
    std::string buf;
    char c;

    // Skip until '$' or 0x03
    while (true) {
        if (m_stopRequested) return "";
        struct pollfd pfd = {fd, POLLIN, 0};
        int pr = poll(&pfd, 1, 100); // 100ms timeout for stop checking
        if (pr <= 0) continue;
        quickAck(fd);
        int n = read(fd, &c, 1);
        if (n <= 0) return "";
        if (c == 0x03) return "\x03"; // Interrupt
        if (c == '$') break;
    }

    // Read payload until '#'
    while (true) {
        if (m_stopRequested) return "";
        int n = read(fd, &c, 1);
        if (n <= 0) return "";
        if (c == '#') break;
        buf += c;
    }

    // Read 2-char checksum (we don't validate it, just consume)
    char cs[2];
    if (read(fd, cs, 2) != 2) return "";

    // Send ACK
    char ack = '+';
    if (!m_noAck && send(fd, &ack, 1, MSG_NOSIGNAL) < 0) return "";

    return buf;
}

uint32_t GdbServer::readReg(const GdbReg& r) const {
    return r.coreIdx >= 0 ? m_cpu->regRead(r.coreIdx) >> r.shift : 0;
}

void GdbServer::writeReg(const GdbReg& r, uint32_t val) {
    if (r.coreIdx < 0) return;
    const uint32_t mask = (r.bytes >= 4 ? 0xFFFFFFFFu : ((1u << (8 * r.bytes)) - 1)) << r.shift;
    const uint32_t old = m_cpu->regRead(r.coreIdx);
    m_cpu->regWrite(r.coreIdx, (old & ~mask) | ((val << r.shift) & mask));
}

IBus* GdbServer::busFor(uint32_t& addr) const {
    if (!(addr & PHYS_FLAG)) return m_bus;
    addr &= ~PHYS_FLAG;
    return (m_machine && !m_machine->buses.empty() && m_machine->buses[0].bus) ? m_machine->buses[0].bus : m_bus;
}

bool GdbServer::hasTargetXml() const {
    return !is6502Family() || std::string(m_cpu->isaName()) == "45GS02";
}

void GdbServer::sendPacket(int fd, const std::string& data) {
    // Compute checksum
    uint8_t cksum = 0;
    for (char c : data) cksum += (uint8_t)c;

    std::string pkt = "$" + data + "#" + toHexByte(cksum);
    // MSG_NOSIGNAL: a client that has gone away gets no reply, and the
    // emulator isn't killed by SIGPIPE (#449)
    if (send(fd, pkt.c_str(), pkt.size(), MSG_NOSIGNAL) < 0) return;
    if (m_noAck) return;

    // Wait up to a second for the client's ack. Only an ack is taken: '+'
    // ends the wait and '-' asks for the packet again. A Ctrl-C that crossed
    // the reply is dropped, as gdbserver does, because the target has
    // already stopped and this reply answers it. Anything else, such as the
    // '$' of the next packet, stays for recvPacket.
    for (int resends = 0;;) {
        quickAck(fd);
        struct pollfd pfd = {fd, POLLIN, 0};
        if (poll(&pfd, 1, 1000) <= 0) return;
        char c;
        if (recv(fd, &c, 1, MSG_PEEK) <= 0) return;
        if (c != '+' && c != '-' && c != 0x03) return;
        if (read(fd, &c, 1) <= 0) return;
        if (c == '+') return;
        if (c == '-') {
            if (++resends > 3) return;
            if (send(fd, pkt.c_str(), pkt.size(), MSG_NOSIGNAL) < 0) return;
        }
    }
}

void GdbServer::sendError(int fd, int code) {
    sendPacket(fd, "E" + toHexByte(code));
}

// ---------------------------------------------------------------------------
// Command handlers
// ---------------------------------------------------------------------------

std::string GdbServer::handleQuery(const std::string& pkt) {
    if (pkt.find("qSupported") == 0) {
        // Advertise mmemu-specific extensions for metadata; a register description for CPUs other than the 6502's
        return std::string("PacketSize=" + hexNumber(MAX_PACKET) + ";swbreak+;hwbreak-;mmemu-symbols+;mmemu-variables+;mmemu-frame+;"
                           "mmemu-physical+;mmemu-video+;QStartNoAckMode+") +
               (hasTargetXml() ? ";qXfer:features:read+" : "");
    }
    if (pkt.find("qXfer:features:read:target.xml:") == 0 && hasTargetXml()) {
        // qXfer:features:read:target.xml:offset,length
        const std::string range = pkt.substr(31);
        const size_t comma = range.find(',');
        if (comma == std::string::npos) return "E01";
        const size_t off = std::stoul(range.substr(0, comma), nullptr, 16);
        const size_t len = std::stoul(range.substr(comma + 1), nullptr, 16);
        const std::string xml = targetXml();
        if (off >= xml.size()) return "l";
        const std::string part = xml.substr(off, len);
        return (off + part.size() >= xml.size() ? "l" : "m") + part;
    }
    if (pkt == "QStartNoAckMode") {
        m_noAck = true;   // from the next packet on; this OK is still acked
        return "OK";
    }
    if (pkt == "qAttached") {
        return "1"; // Attached to existing process
    }
    if (pkt == "qC") {
        return "QC1"; // Thread ID 1
    }
    if (pkt.find("qfThreadInfo") == 0) {
        return "m1";
    }
    if (pkt.find("qsThreadInfo") == 0) {
        return "l"; // End of list
    }
    // mmemu-specific metadata queries (Issue #100)
    if (pkt.find("qMmemuSymbols:") == 0) {
        return handleQuerySymbols(pkt.substr(14)); // Skip "qMmemuSymbols:"
    }
    if (pkt.find("qMmemuVariables:") == 0) {
        return handleQueryVariables(pkt.substr(16)); // Skip "qMmemuVariables:"
    }
    if (pkt == "qMmemuFrame") {
        return handleQueryFrameInfo();
    }
    if (pkt == "qMmemuVideo" || pkt.rfind("qMmemuVideo:", 0) == 0) {
        return handleQueryVideo(pkt.size() > 12 ? pkt.substr(12) : "");
    }
    if (pkt.rfind("qXfer:mmemu-video:read::", 0) == 0) {
        return handleReadVideo(pkt.substr(24));
    }
    return ""; // Empty = unsupported
}

std::string GdbServer::handleReadRegs() {
    std::string result;
    for (const auto& r : regLayout()) {
        const uint32_t val = readReg(r);
        for (int i = 0; i < r.bytes; ++i) result += toHexByte((uint8_t)(val >> (8 * i)));
    }
    return result;
}

std::string GdbServer::handleWriteRegs(const std::string& data) {
    size_t pos = 0;
    for (const auto& r : regLayout()) {
        if (pos + 2 * r.bytes > data.size()) break;
        uint32_t val = 0;
        for (int i = 0; i < r.bytes; ++i) val |= (uint32_t)fromHex(data[pos + 2 * i], data[pos + 2 * i + 1]) << (8 * i);
        writeReg(r, val);
        pos += 2 * r.bytes;
    }
    return "OK";
}

std::string GdbServer::handleReadReg(const std::string& params) {
    // Format: n (hex register number)
    const auto layout = regLayout();
    const size_t n = std::stoul(params, nullptr, 16);
    if (n >= layout.size()) return "E01";
    const uint32_t val = readReg(layout[n]);
    std::string result;
    for (int i = 0; i < layout[n].bytes; ++i) result += toHexByte((uint8_t)(val >> (8 * i)));
    return result;
}

std::string GdbServer::handleWriteReg(const std::string& params) {
    // Format: n=value (hex register number, value little-endian)
    const size_t eq = params.find('=');
    if (eq == std::string::npos) return "E01";
    const auto layout = regLayout();
    const size_t n = std::stoul(params.substr(0, eq), nullptr, 16);
    const std::string hex = params.substr(eq + 1);
    if (n >= layout.size() || hex.size() < (size_t)(2 * layout[n].bytes)) return "E01";
    uint32_t val = 0;
    for (int i = 0; i < layout[n].bytes; ++i) val |= (uint32_t)fromHex(hex[2 * i], hex[2 * i + 1]) << (8 * i);
    writeReg(layout[n], val);
    return "OK";
}

std::string GdbServer::handleReadMem(const std::string& params) {
    // Format: addr,length (hex)
    size_t comma = params.find(',');
    if (comma == std::string::npos) return "E01";
    uint32_t addr = std::stoul(params.substr(0, comma), nullptr, 16);
    uint32_t len = std::stoul(params.substr(comma + 1), nullptr, 16);
    if (len > MAX_MEM_READ) len = MAX_MEM_READ;   // a shorter reply is allowed
    IBus* bus = busFor(addr);

    std::string result;
    result.reserve(len * 2);
    for (uint32_t i = 0; i < len; ++i)
        result += toHexByte(bus->peek8(addr + i));
    return result;
}

std::string GdbServer::handleWriteMem(const std::string& params) {
    // Format: addr,length:hex_data
    size_t comma = params.find(',');
    size_t colon = params.find(':');
    if (comma == std::string::npos || colon == std::string::npos) return "E01";
    uint32_t addr = std::stoul(params.substr(0, comma), nullptr, 16);
    std::string hexData = params.substr(colon + 1);
    IBus* bus = busFor(addr);

    for (size_t i = 0; i + 1 < hexData.size(); i += 2) {
        bus->write8(addr++, fromHex(hexData[i], hexData[i+1]));
    }
    return "OK";
}

void GdbServer::stepOnce() {
    machine_step::tick(m_machine, m_cpu);
}

std::string GdbServer::handleStep() {
    stepInstruction();
    return stopReply(); // SIGTRAP (a watchpoint the step hit named)
}

std::string GdbServer::stopReply() {
    if (!m_dbg || !m_dbg->isPaused() || m_dbg->lastWatchHit() == DebugContext::WatchHit::None) return "S05";
    const uint32_t a = m_dbg->lastWatchAddr();
    const bool write = m_dbg->lastWatchHit() == DebugContext::WatchHit::Write;
    const char* kind = write ? "watch" : "rwatch";
    for (const auto& w : m_clientWatches)   // an access watchpoint is reported as one
        if (w.type == 4 && a >= w.addr && a < w.addr + w.len) kind = "awatch";
    char buf[48];
    snprintf(buf, sizeof(buf), "T05%s:%x;", kind, a);
    return buf;
}

void GdbServer::addWatch(const ClientWatch& w) {
    // a watchpoint matches one address: one per byte watched
    for (uint32_t i = 0; i < w.len; ++i) {
        if (w.type == 2 || w.type == 4) m_dbg->breakpoints().add(w.addr + i, BreakpointType::WRITE_WATCH);
        if (w.type == 3 || w.type == 4) m_dbg->breakpoints().add(w.addr + i, BreakpointType::READ_WATCH);
    }
}

void GdbServer::stepInstruction() {
    machine_step::instruction(m_machine, m_cpu, m_dbg, &m_stopRequested);
}

std::string GdbServer::handleContinue(int fd) {
    // The instruction at PC runs first, a breakpoint there or not: the client
    // continues from where it stopped, however it got there (#444)
    stepInstruction();
    const bool stopOnBrk = is6502Family() || std::string(m_cpu->isaName()) == "65816";
    if ((m_dbg && m_dbg->isPaused()) || (stopOnBrk && m_bus->peek8(m_cpu->pc()) == 0x00)) return stopReply();

    // Set fd to non-blocking so we can check for interrupt (0x03)
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    // No step limit: run until a breakpoint, a BRK, Ctrl-C, the client going
    // away or the server stopping. A limit stopped long runs with an S05 for a
    // breakpoint that wasn't there (#449).
    uint64_t steps = 0;
    bool interrupted = false;
    bool clientGone = false;
    // A Ctrl-C (0x03) from the client, or the connection closing
    auto pollClient = [&]() {
        char c;
        const ssize_t n = read(fd, &c, 1);
        if (n > 0 && c == 0x03) interrupted = true;
        if (n == 0) clientGone = true;
        return interrupted || clientGone;
    };
    // Real time, as the CLI's `run` (#169, #451): sleep while emulated time is ahead
    // of the wall clock, unless the machine runs at max speed (`--speed max`)
    machine_speed::RealTimePacer pacer;

    while (!m_stopRequested) {
        // The CLI is waiting to replace the machine: stop and let it (#453)
        if (m_ctx.machineSwitchPending) break;
        if (m_machine && (steps & 255) == 0) {
            const auto now = machine_speed::RealTimePacer::Clock::now();
            if (pacer.ahead(*m_machine, now)) {
                const auto wait = pacer.waitTime(machine_speed::deviceCycles(*m_machine), now);
                std::this_thread::sleep_for(std::min<decltype(wait)>(wait, std::chrono::milliseconds(5)));
                if (pollClient()) break;
                continue;
            }
        }
        stepOnce();
        ++steps;

        // Check for breakpoint hit
        if (m_dbg && m_dbg->isPaused()) break;

        // Check for BRK (the 65xx's; $00 is NOP on the Z80 and SM83)
        if (stopOnBrk && m_bus->peek8(m_cpu->pc()) == 0x00) break;

        // Periodically check for interrupt from GDB (every 1024 steps)
        if ((steps & 0x3FF) == 0 && pollClient()) break;
    }

    // Restore blocking mode
    fcntl(fd, F_SETFL, flags);

    if (interrupted) return "S02"; // SIGINT
    return stopReply(); // SIGTRAP (breakpoint, BRK or watchpoint)
}

std::string GdbServer::handleInsertBreakpoint(const std::string& params) {
    // Format: type,addr,kind
    // type 0 = software breakpoint
    size_t c1 = params.find(',');
    size_t c2 = params.find(',', c1 + 1);
    if (c1 == std::string::npos || c2 == std::string::npos) return "E01";

    int type = std::stoi(params.substr(0, c1));
    uint32_t addr = std::stoul(params.substr(c1 + 1, c2 - c1 - 1), nullptr, 16);
    if (type >= 2 && type <= 4) {   // watchpoints: write, read, access; kind = the length in bytes
        const uint32_t len = std::stoul(params.substr(c2 + 1), nullptr, 16);
        if (len == 0 || len > 256) return "E01";
        if (m_dbg) {
            const ClientWatch w{type, addr & ~PHYS_FLAG, len};
            addWatch(w);
            m_clientWatches.push_back(w);
        }
        return "OK";
    }
    if (type != 0) return ""; // no hardware breakpoints (Z1)

    if (m_dbg) {
        // With PHYS_FLAG: matches the physical address of the instruction, so
        // ROM mapped at the same CPU address doesn't fire it (#443)
        const bool physical = addr & PHYS_FLAG;
        m_dbg->breakpoints().add(addr & ~PHYS_FLAG, BreakpointType::EXEC, physical);
        m_clientBps.emplace_back(addr & ~PHYS_FLAG, physical);
    }
    return "OK";
}

std::string GdbServer::handleRemoveBreakpoint(const std::string& params) {
    size_t c1 = params.find(',');
    size_t c2 = params.find(',', c1 + 1);
    if (c1 == std::string::npos || c2 == std::string::npos) return "E01";

    int type = std::stoi(params.substr(0, c1));
    uint32_t addr = std::stoul(params.substr(c1 + 1, c2 - c1 - 1), nullptr, 16);
    if (type >= 2 && type <= 4) {
        const uint32_t len = std::stoul(params.substr(c2 + 1), nullptr, 16);
        addr &= ~PHYS_FLAG;
        for (auto it = m_clientWatches.begin(); it != m_clientWatches.end(); ++it) {
            if (it->type != type || it->addr != addr || it->len != len) continue;
            m_clientWatches.erase(it);
            if (m_dbg)   // its watchpoints, one of each kind per byte (another client watch may share a byte)
                for (uint32_t i = 0; i < len; ++i)
                    for (BreakpointType bt : {BreakpointType::WRITE_WATCH, BreakpointType::READ_WATCH}) {
                        if ((bt == BreakpointType::WRITE_WATCH && type == 3) || (bt == BreakpointType::READ_WATCH && type == 2)) continue;
                        for (const auto& bp : m_dbg->breakpoints().breakpoints())
                            if (bp.addr == addr + i && bp.type == bt) { m_dbg->breakpoints().remove(bp.id); break; }
                    }
            break;
        }
        return "OK";
    }
    if (type != 0) return "";

    if (m_dbg) {
        // Find and remove breakpoint at this address
        const bool physical = addr & PHYS_FLAG;
        addr &= ~PHYS_FLAG;
        for (auto it = m_clientBps.begin(); it != m_clientBps.end(); ++it)
            if (it->first == addr && it->second == physical) { m_clientBps.erase(it); break; }
        for (const auto& bp : m_dbg->breakpoints().breakpoints()) {
            if (bp.addr == addr && bp.type == BreakpointType::EXEC && bp.physical == physical) {
                m_dbg->breakpoints().remove(bp.id);
                break;
            }
        }
    }
    return "OK";
}

// ---------------------------------------------------------------------------
// Server lifecycle
// ---------------------------------------------------------------------------

GdbServer::GdbServer(CliContext& ctx) : m_ctx(ctx) {
    std::lock_guard<std::recursive_mutex> lock(m_ctx.machineLock);
    syncTarget();
}

bool GdbServer::syncTarget() {
    // By the generation, not the pointers: a new machine or debugger can be
    // allocated where the deleted one was
    if (m_ctx.machineGeneration == m_generation) return false;
    m_generation = m_ctx.machineGeneration;
    m_cpu = m_ctx.cpu;
    m_bus = m_ctx.bus;
    m_dbg = m_ctx.dbg;
    m_machine = m_ctx.machine;
    // A new debugger (`create`) starts empty: put the client's breakpoints
    // back. A `cpu` switch keeps the debugger and its breakpoints.
    if (m_dbg) {
        for (const auto& w : m_clientWatches) addWatch(w);   // (a new machine has none)
        for (const auto& [addr, physical] : m_clientBps) {
            bool present = false;
            for (const auto& bp : m_dbg->breakpoints().breakpoints())
                if (bp.addr == addr && bp.type == BreakpointType::EXEC && bp.physical == physical) present = true;
            if (!present) m_dbg->breakpoints().add(addr, BreakpointType::EXEC, physical);
        }
    }
    return true;
}

GdbServer::~GdbServer() {
    stop();
}

bool GdbServer::start(uint16_t port) {
    m_listenFd = socket(AF_INET, SOCK_STREAM, 0);
    if (m_listenFd < 0) return false;

    int opt = 1;
    setsockopt(m_listenFd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);

    if (bind(m_listenFd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        close(m_listenFd);
        m_listenFd = -1;
        return false;
    }

    if (listen(m_listenFd, 1) < 0) {
        close(m_listenFd);
        m_listenFd = -1;
        return false;
    }

    m_stopRequested = false;
    m_running = true;
    m_thread = std::thread(&GdbServer::serverLoop, this);
    return true;
}

void GdbServer::stop() {
    m_stopRequested = true;
    if (m_clientFd >= 0) { close(m_clientFd); m_clientFd = -1; }
    if (m_listenFd >= 0) { close(m_listenFd); m_listenFd = -1; }
    if (m_thread.joinable()) m_thread.join();
    m_running = false;
}

void GdbServer::serverLoop() {
    while (!m_stopRequested) {
        // Wait for connection with timeout
        struct pollfd pfd = {m_listenFd, POLLIN, 0};
        int pr = poll(&pfd, 1, 500);
        if (pr <= 0) continue;

        struct sockaddr_in clientAddr{};
        socklen_t clientLen = sizeof(clientAddr);
        int clientFd = accept(m_listenFd, (struct sockaddr*)&clientAddr, &clientLen);
        if (clientFd < 0) continue;
        // The ack and the reply are separate writes: without this, Nagle holds
        // the reply until the client's delayed ACK, 40 ms an exchange (#445)
        int nodelay = 1;
        setsockopt(clientFd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

        m_clientFd = clientFd;
        handleClient(clientFd);
        close(clientFd);
        m_clientFd = -1;
    }
}

void GdbServer::handleClient(int fd) {
    m_noAck = false;   // each connection starts with acks
    while (!m_stopRequested) {
        std::string pkt = recvPacket(fd);
        if (pkt.empty()) break;

        // The CLI can't replace the machine while a request uses it (#453)
        std::unique_lock<std::recursive_mutex> lock(m_ctx.machineLock);
        syncTarget();
        std::string reply;

        if (!m_cpu || !m_bus) {
            if (pkt == "D" || pkt == "k") break;
            reply = "E01";   // no machine
        } else if (pkt == "\x03") {
            // Ctrl+C interrupt — report current state
            reply = "S02"; // SIGINT
        } else if (pkt[0] == 'q' || pkt[0] == 'Q') {
            reply = handleQuery(pkt);
        } else if (pkt == "?") {
            reply = "S05"; // Halted (SIGTRAP)
        } else if (pkt == "g") {
            reply = handleReadRegs();
        } else if (pkt[0] == 'G') {
            reply = handleWriteRegs(pkt.substr(1));
        } else if (pkt[0] == 'p') {
            reply = handleReadReg(pkt.substr(1));
        } else if (pkt[0] == 'P') {
            reply = handleWriteReg(pkt.substr(1));
        } else if (pkt[0] == 'm') {
            reply = handleReadMem(pkt.substr(1));
        } else if (pkt[0] == 'M') {
            reply = handleWriteMem(pkt.substr(1));
        } else if (pkt == "s") {
            reply = handleStep();
        } else if (pkt[0] == 'c') {
            reply = handleContinue(fd);
        } else if (pkt[0] == 'Z') {
            reply = handleInsertBreakpoint(pkt.substr(1));
        } else if (pkt[0] == 'z') {
            reply = handleRemoveBreakpoint(pkt.substr(1));
        } else if (pkt == "D") {
            // Detach
            sendOk(fd);
            break;
        } else if (pkt == "k") {
            // Kill — just disconnect
            break;
        } else if (pkt[0] == 'H') {
            // Set thread — we only have one, always OK
            reply = "OK";
        } else if (pkt == "vMustReplyEmpty") {
            reply = "";
        } else {
            reply = ""; // Unsupported = empty response
        }

        lock.unlock();
        sendPacket(fd, reply);
    }
}

// mmemu-specific metadata handlers (Issue #100 - IDE integration)

namespace {
// A JSON string's contents: quotes, backslashes and control characters escaped
std::string jsonEscape(const std::string& in) {
    std::string out;
    for (unsigned char c : in) {
        if (c == '"' || c == '\\') { out += '\\'; out += (char)c; }
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
        else out += (char)c;
    }
    return out;
}

std::string hexEncode(const std::string& in) {
    std::string out;
    for (unsigned char c : in) { char h[3]; snprintf(h, sizeof(h), "%02x", c); out += h; }
    return out;
}

// qMmemuSymbols' pattern: empty = all; with * or ? a glob over the whole
// label; otherwise a substring. Case is ignored either way
bool symbolMatches(const std::string& label, const std::string& pattern) {
    if (pattern.empty()) return true;
    auto lower = [](std::string t) { for (auto& c : t) c = (char)std::tolower((unsigned char)c); return t; };
    const std::string l = lower(label), p = lower(pattern);
    if (p.find_first_of("*?") == std::string::npos) return l.find(p) != std::string::npos;
    return fnmatch(p.c_str(), l.c_str(), 0) == 0;
}
} // namespace

std::string GdbServer::handleQuerySymbols(const std::string& params) {
    if (!m_dbg) return "";

    // qMmemuSymbols:<pattern>, the pattern as text (empty: every symbol).
    // Reply: hex-encoded JSON,
    // {"symbols":[{"name":"main","addr":"0x2000"},{"name":"loop","addr":"0x2010"}]}
    std::string response = "{\"symbols\":[";
    bool first = true;
    for (const auto& [addr, label] : m_dbg->symbols().symbols()) {
        if (!symbolMatches(label, params)) continue;
        if (!first) response += ",";
        char buf[16];
        snprintf(buf, sizeof(buf), "%04x", addr);
        response += "{\"name\":\"" + jsonEscape(label) + "\",\"addr\":\"0x" + buf + "\"}";
        first = false;
    }
    response += "]}";
    return hexEncode(response);
}

std::string GdbServer::handleQueryVariables(const std::string& params) {
    if (!m_dbg) return "";

    // Return variable information as hex-encoded JSON
    // Format: qMmemuVariables:function_name
    // Response: JSON with variables array
    // Example: {"variables":[{"name":"x","addr":"0x10","size":2,"type":"int16"}]}

    std::string response = "{\"variables\":[";
    auto vars = m_dbg->variables().getVariablesInFunction(params);
    bool first = true;
    for (const auto* var : vars) {
        if (!first) response += ",";
        response += "{\"name\":\"" + jsonEscape(var->displayName) + "\",\"addr\":\"0x";
        char buf[16];
        snprintf(buf, sizeof(buf), "%04x", var->address);
        response += buf;
        response += "\",\"size\":" + std::to_string(var->size) + ",\"type\":\"" + formatVariableType(var->type) + "\"}";
        first = false;
    }
    response += "]}";
    return hexEncode(response);
}

std::string GdbServer::handleQueryFrameInfo() {
    if (!m_dbg || !m_dbg->cpu()) return "";
    ICore* cpu = m_dbg->cpu();

    // Hex-encoded JSON: {"pc":"0x2000","sp":"0xbeff","frameSize":0}. SP is
    // the core's stack pointer register (16 bits on the 45GS02, SPH
    // included); frameSize is the bytes in use on SP's page ($FF - its low
    // byte; 8-bit stacks live on one page)
    int spIdx = -1;
    for (int i = 0; i < cpu->regCount(); ++i)
        if (cpu->regDescriptor(i)->flags & REGFLAG_SP) { spIdx = i; break; }
    const uint32_t sp = spIdx >= 0 ? cpu->regRead(spIdx) : 0;
    const int spDigits = spIdx >= 0 ? 2 * (int)cpu->regDescriptor(spIdx)->width : 2;

    char buf[96];
    snprintf(buf, sizeof(buf), "{\"pc\":\"0x%04x\",\"sp\":\"0x%0*x\",\"frameSize\":%u}",
             (unsigned)cpu->pc(), spDigits, (unsigned)sp, 0xFFu - (sp & 0xFFu));
    return hexEncode(buf);
}

// ---------------------------------------------------------------------------
// The picture (#497)
// ---------------------------------------------------------------------------

// qMmemuVideo or qMmemuVideo:<frame>. Takes a snapshot of the machine's
// video output, 3 bytes (R, G, B) a pixel, row by row, and replies with its
// header as hex-encoded JSON:
//   {"width":720,"height":576,"frame":1234,"format":"rgb24","size":1244160}
// With <frame> (decimal) equal to the chip's current frame number, the
// picture is the same: {"width":..,"height":..,"frame":1234,"unchanged":true}
// and the snapshot stays as it was. frame 0: the chip doesn't count frames.
// The bytes come from qXfer:mmemu-video:read::<offset>,<length>.
std::string GdbServer::handleQueryVideo(const std::string& since) {
    IVideoOutput* video = nullptr;
    if (m_machine && m_machine->ioRegistry) {
        std::vector<IOHandler*> handlers;
        m_machine->ioRegistry->enumerate(handlers);
        for (auto* h : handlers)
            if ((video = dynamic_cast<IVideoOutput*>(h))) break;
    }
    if (!video) return "E01";
    const IVideoOutput::VideoDimensions dim = video->getDimensions();
    if (dim.width <= 0 || dim.height <= 0) return "E01";
    const uint64_t frame = video->videoFrameNumber();
    char head[160];
    bool unchanged = false;
    if (!since.empty() && frame != 0) {
        char* end = nullptr;
        const unsigned long long want = std::strtoull(since.c_str(), &end, 10);
        unchanged = end && *end == '\0' && want == frame && !m_videoSnap.empty();
    }
    if (unchanged) {
        snprintf(head, sizeof(head), "{\"width\":%d,\"height\":%d,\"frame\":%llu,\"unchanged\":true}",
                 dim.width, dim.height, (unsigned long long)frame);
    } else {
        std::vector<uint32_t> argb((size_t)dim.width * dim.height);
        video->renderFrame(argb.data());
        m_videoSnap.resize(argb.size() * 3);
        for (size_t i = 0; i < argb.size(); ++i) {
            m_videoSnap[i * 3]     = (char)(argb[i] >> 16);
            m_videoSnap[i * 3 + 1] = (char)(argb[i] >> 8);
            m_videoSnap[i * 3 + 2] = (char)argb[i];
        }
        snprintf(head, sizeof(head),
                 "{\"width\":%d,\"height\":%d,\"frame\":%llu,\"format\":\"rgb24\",\"size\":%zu}",
                 dim.width, dim.height, (unsigned long long)frame, m_videoSnap.size());
    }
    std::string out;
    for (const char* p = head; *p; ++p) out += toHexByte((uint8_t)*p);
    return out;
}

// qXfer:mmemu-video:read::<offset>,<length> (hex): 'm' and up to <length>
// bytes of the snapshot, 'l' with the last of them, binary with $ # } *
// escaped as } and the byte xor $20, as qXfer replies are
std::string GdbServer::handleReadVideo(const std::string& range) {
    const size_t comma = range.find(',');
    if (comma == std::string::npos) return "E01";
    const size_t off = std::strtoul(range.substr(0, comma).c_str(), nullptr, 16);
    size_t len = std::strtoul(range.substr(comma + 1).c_str(), nullptr, 16);
    len = std::min(len, (size_t)MAX_PACKET / 2 - 1);      // every byte may double
    if (off >= m_videoSnap.size()) return "l";
    const size_t n = std::min(len, m_videoSnap.size() - off);
    std::string out = off + n >= m_videoSnap.size() ? "l" : "m";
    out.reserve(1 + n * 2);
    for (size_t i = off; i < off + n; ++i) {
        const char c = m_videoSnap[i];
        if (c == '$' || c == '#' || c == '}' || c == '*') { out += '}'; out += (char)(c ^ 0x20); }
        else out += c;
    }
    return out;
}
