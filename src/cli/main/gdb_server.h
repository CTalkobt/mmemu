#pragma once
#include <cstdint>
#include <string>
#include <atomic>
#include <thread>
#include <vector>

class ICore;
class IBus;
class DebugContext;
struct MachineDescriptor;
struct CliContext;

/**
 * GDB Remote Serial Protocol server.
 *
 * Listens on a TCP port and translates GDB RSP commands to emulator
 * operations (register read/write, memory access, step, continue,
 * breakpoints). Runs in a background thread.
 *
 * Supports the minimal command set needed for basic debugging:
 *   ? g G p P m M s c Z0 z0 qSupported qAttached qXfer:features:read D k
 *
 * An address with bit 31 set (PHYS_FLAG) in m, M, Z0 and z0 is a physical
 * address on the machine's first bus (the MEGA65's 28-bit memory), whatever
 * the CPU's MAP shows at the moment (#442, #443).
 */
class GdbServer {
public:
    /** Marks an m/M/Z0/z0 address as physical (qSupported: mmemu-physical+). */
    static constexpr uint32_t PHYS_FLAG = 0x80000000u;
    /** The largest `m` read: replies are 2 hex digits a byte */
    static constexpr uint32_t MAX_MEM_READ = 0x10000;
    /** qSupported's PacketSize: the largest packet either way, with its $, # and checksum */
    static constexpr uint32_t MAX_PACKET = 2 * MAX_MEM_READ + 4;
    /** Most scheduler ticks one `s` runs while waiting for an instruction to retire. */

    /**
     * Serves the CLI's current machine: each request takes ctx.machineLock and
     * follows a `create` or `cpu` switch, putting the client's breakpoints into
     * the new debugger (#453). When the machine has a scheduler, step and
     * continue run the whole machine (video, CIAs, DMA, timers) through
     * schedulerStep; otherwise only the CPU steps (#439).
     */
    explicit GdbServer(CliContext& ctx);
    ~GdbServer();

    /** Start listening on the given port. Returns false on bind failure. */
    bool start(uint16_t port);

    /** Stop the server and close all connections. */
    void stop();

    bool isRunning() const { return m_running; }

private:
    CliContext& m_ctx;
    // The machine being served: the CLI's, as of the last syncTarget()
    ICore* m_cpu = nullptr;
    IBus* m_bus = nullptr;
    DebugContext* m_dbg = nullptr;
    MachineDescriptor* m_machine = nullptr;
    uint64_t m_generation = ~0ull;   ///< CliContext::machineGeneration served
    /** The client's Z0 breakpoints (address, physical), put back after a machine switch. */
    std::vector<std::pair<uint32_t, bool>> m_clientBps;
    /** The client's Z2 / Z3 / Z4 watchpoints (type 2 write, 3 read, 4 access; CPU address, length), put back too. */
    struct ClientWatch { int type; uint32_t addr, len; };
    std::vector<ClientWatch> m_clientWatches;
    void addWatch(const ClientWatch& w);
    /** S05, or T05watch:/rwatch:/awatch:<addr>; when a watchpoint made the stop. */
    std::string stopReply();
    /** Follow the CLI's machine (call with machineLock held). True if it changed. */
    bool syncTarget();

    int m_listenFd = -1;
    int m_clientFd = -1;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_stopRequested{false};
    bool m_noAck = false;   ///< QStartNoAckMode: no '+' acks either way (#445)
    std::thread m_thread;

    void serverLoop();
    void handleClient(int fd);

    // RSP packet I/O
    /** Ask the kernel to ACK what the client sends at once, so its next small write isn't held by Nagle (#445). */
    static void quickAck(int fd);
    std::string recvPacket(int fd);
    void sendPacket(int fd, const std::string& data);
    void sendOk(int fd) { sendPacket(fd, "OK"); }
    void sendError(int fd, int code);
    void sendEmpty(int fd) { sendPacket(fd, ""); }

    // Command handlers
    std::string handleQuery(const std::string& pkt);
    std::string handleReadRegs();
    std::string handleWriteRegs(const std::string& data);
    std::string handleReadMem(const std::string& params);
    std::string handleWriteMem(const std::string& params);
    /** One step: the machine's schedulerStep if it has one, else the CPU's (#439). */
    void stepOnce();
    /**
     * Run one instruction: a breakpoint at PC doesn't stop it, and scheduler
     * ticks that run only devices don't count (#444). `s`, and the start of `c`.
     */
    void stepInstruction();
    std::string handleStep();
    std::string handleContinue(int fd);
    std::string handleInsertBreakpoint(const std::string& params);
    std::string handleRemoveBreakpoint(const std::string& params);

    // Metadata handlers (Issue #100)
    std::string handleQuerySymbols(const std::string& params);
    std::string handleQueryVariables(const std::string& params);
    std::string handleQueryFrameInfo();
    /** qMmemuVideo[:<frame>]: snapshot the picture, reply with its header (#497). */
    std::string handleQueryVideo(const std::string& since);
    /** qXfer:mmemu-video:read::<offset>,<length>: the snapshot's bytes. */
    std::string handleReadVideo(const std::string& range);
    std::string m_videoSnap;          ///< the last qMmemuVideo picture, RGB bytes

    // Helpers
    static std::string toHexByte(uint8_t v);
    static std::string toHex16LE(uint16_t v);
    static uint8_t fromHex(char hi, char lo);

    /**
     * One register of the `g` packet: its ICore index (-1: none, sent as
     * zeros), its size in bytes and the bit it starts at in the core's
     * register (SPH: the stack pointer's bits 8-15).
     */
    struct GdbReg {
        std::string name;
        int coreIdx;
        int bytes;
        int shift = 0;
    };
    uint32_t readReg(const GdbReg& r) const;
    /** Writes the register's bits only: the rest of the core's register stays (SP's high byte). */
    void writeReg(const GdbReg& r, uint32_t val);
    /** The bus for an m/M address: the physical bus with PHYS_FLAG, else the CPU's. */
    IBus* busFor(uint32_t& addr) const;
    /** Whether the layout goes out as a target description (not for GDB's plain 6502 layout). */
    bool hasTargetXml() const;
    /**
     * The `g` packet's registers for the current CPU, little-endian each:
     *  - the 6502 family (6502, 65C02, 45GS02): A, X, Y, SP, PC (16-bit), P, as GDB's 6502,
     *    and for the 45GS02 then Z, B and SPH (the stack pointer's high byte; #446);
     *  - the SM83: AF, BC, DE, HL, SP, PC (16-bit each), the start of GDB's Z80 order;
     *  - any other CPU: its registers in the core's order, less the internal ones.
     */
    std::vector<GdbReg> regLayout() const;
    /** The layout as a GDB target description (qXfer:features:read:target.xml), for CPUs other than the 6502/65C02. */
    std::string targetXml() const;
    /** The 6502 family's: `c` also stops on BRK ($00), which is NOP or another instruction elsewhere. */
    bool is6502Family() const;
    int findCoreReg(const char* name) const;
    std::string handleReadReg(const std::string& params);
    std::string handleWriteReg(const std::string& params);
};
