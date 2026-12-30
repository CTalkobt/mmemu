#pragma once

#include <string>
#include <thread>
#include <atomic>
#include <memory>
#include <sstream>
#include "libcore/main/machine_speed.h"

class ICore;
class IBus;
class DebugContext;
struct MachineDescriptor;
struct CliContext;

/**
 * Serial Monitor Server - MEGA65 Compatible
 *
 * Implements a virtual serial monitor interface matching the MEGA65's
 * serial monitor protocol, exposed as a TCP loopback port.
 *
 * This enables compatibility with MEGA65 development tools (m65 CLI, etc.)
 * and allows them to interact with the emulator.
 *
 * Protocol: Text-based commands over TCP (matching hardware)
 * Default port: configurable via --serial-monitor-port CLI flag
 * Baud rate simulation: 2,000,000 bps default (controllable via + command)
 */
class SerialMonitorServer {
public:
    /**
     * Serves the CLI's current machine: each command takes ctx.machineLock and
     * re-reads ctx.cpu/bus/dbg, so a `create` or `cpu` switch is followed
     * instead of leaving freed pointers behind.
     */
    explicit SerialMonitorServer(CliContext& ctx);
    ~SerialMonitorServer();

    /**
     * Start listening on the specified TCP port.
     * Runs in background thread.
     *
     * @param port TCP port to listen on
     * @return true if successfully started, false on error
     */
    bool start(uint16_t port);

    /**
     * Stop the server and close all connections.
     */
    void stop();

    /**
     * Check if server is running.
     */
    bool isRunning() const { return m_running; }

    /**
     * Get the port the server is listening on.
     */
    uint16_t getPort() const { return m_port; }

private:
    CliContext& m_ctx;
    // The CLI's machine, re-read under machineLock for each command
    ICore* m_cpu = nullptr;
    IBus* m_bus = nullptr;
    DebugContext* m_dbg = nullptr;
    MachineDescriptor* m_machine = nullptr;

    uint16_t m_port = 0;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_stopRequested{false};
    std::unique_ptr<std::thread> m_listenerThread;
    int m_listenSocket = -1;

    // Running (#571): the server runs the machine while the client hasn't
    // stopped it (`T0` runs, `T1`/`T2` stop, as the MEGA65's monitor does).
    // It starts stopped. A breakpoint or watch hit stops it and announces
    // itself unprompted: "!" and the registers.
    std::atomic<bool> m_cpuRunning{false};
    machine_speed::RealTimePacer m_pacer;
    /** Runs the machine for a few milliseconds; a stop's notice, or "". */
    std::string runSlice();
    /** Starts or stops the machine. */
    std::string setRunning(bool run);

    // Current UART divisor (affects baud rate simulation)
    uint32_t m_uartDivisor = 20; // Default 2,000,000 bps

    // Background thread entry point
    void listenLoop();

    // Handle a single client connection
    void handleClient(int clientSocket);

    // Parse and execute a command, return response
    std::string executeCommand(const std::string& cmdLine);

    // Command handlers
    std::string cmd_registers();                                  // R
    std::string cmd_memory(uint32_t addr = 0xFFFFFFFF);          // M
    std::string cmd_memory_raw(uint32_t addr, uint32_t size);    // X
    std::string cmd_setmemory(uint32_t addr, uint8_t value);    // S
    std::string cmd_disassemble(uint32_t addr, int count = 16);  // D
    std::string cmd_setpc(uint32_t addr);                        // G
    std::string cmd_step(uint32_t count = 1);                    // N
    std::string cmd_breakpoint(uint32_t addr = 0xFFFFFFFF);     // B
    std::string cmd_help();                                      // ?
    std::string cmd_trace(const std::string& mode);              // T
    std::string cmd_watchpoint(uint32_t addr = 0xFFFFFFFF);     // W
    std::string cmd_history();                                   // Z
    std::string cmd_uart_divisor(uint32_t divisor);             // +
    std::string cmd_loadmemory(uint32_t start, uint32_t end);   // L
    std::string cmd_flagwatch(const std::string& flag);          // E
    std::string cmd_interrupts(const std::string& cmd);          // I
    std::string cmd_cpu_memory();                                // @
    std::string cmd_reset();                                     // !

    // Addresses (#570): typed with more than 4 hex digits, a 28-bit address
    // on the machine's widest bus (the MEGA65's physical bus, where
    // $FFD3xxx is I/O, as on the hardware's monitor); else the CPU's view
    bool parseAddr(std::istringstream& ss, uint32_t& addr);
    IBus* busFor(uint32_t addr) const;
    bool m_lastWide = false;              // the last parsed address was 28-bit
    bool m_memWide = false;               // M's continuation address is

    // Helper: format address for 28-bit display
    std::string formatAddr(uint32_t addr);

    // Helper: parse hex/decimal/binary address
    bool parseAddress(const std::string& str, uint32_t& addr);

    // Helper: read last PC from debug context
    uint32_t getLastPC();

    // Helper: send raw bytes to client with error checking
    bool sendToClient(int socket, const std::string& data);

    // Last memory dump address (for continuation)
    uint32_t m_lastMemAddr = 0x0000;
};
