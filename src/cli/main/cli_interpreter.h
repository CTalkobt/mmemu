#pragma once

#include <string>
#include <sstream>
#include <utility>
#include <vector>
#include <iomanip>
#include <functional>
#include <atomic>
#include <mutex>
#include "libcore/main/machine_desc.h"
#include "libtoolchain/main/idisasm.h"
#include "libtoolchain/main/iassembler.h"
#include "libdebug/main/debug_context.h"
#include "libproject/main/project.h"
#include <memory>

struct CliContext {
    MachineDescriptor* machine = nullptr;
    ICore* cpu = nullptr;
    IBus* bus = nullptr;
    IDisassembler* disasm = nullptr;
    IAssembler* assem = nullptr;
    DebugContext* dbg = nullptr;
    uint32_t lastLoadAddr = 0;
    bool lastLoadBasic = false;     // the last `load` put a BASIC program in at READY: `RUN` starts it
    bool quit = false;
    std::string assemblerOverride;  // Set by "config assembler <name>"
    std::string startSpeed;         // applied to each created machine ("real", "max", MHz; "" = leave as created)
    /**
     * Held while `create` or `cpu` replaces the machine, CPU, bus or debugger,
     * and by the GDB, serial and VICE monitor servers while they serve a request, so it never uses a
     * machine being deleted (#453). Recursive: commands nest (scripts).
     */
    std::recursive_mutex machineLock;
    /** Set while a switch waits for machineLock: a running GDB `c` stops for it. */
    std::atomic<bool> machineSwitchPending{false};
    /** Bumped by each switch: a new machine or debugger can reuse the old one's address. */
    uint64_t machineGeneration = 0;
};

/** Takes CliContext::machineLock for a machine switch, flagging it pending till then. */
class MachineSwitchLock {
public:
    explicit MachineSwitchLock(CliContext& ctx) : m_ctx(ctx) {
        m_ctx.machineSwitchPending = true;
        m_ctx.machineLock.lock();
        m_ctx.machineSwitchPending = false;
        ++m_ctx.machineGeneration;
    }
    ~MachineSwitchLock() { m_ctx.machineLock.unlock(); }
    MachineSwitchLock(const MachineSwitchLock&) = delete;
    MachineSwitchLock& operator=(const MachineSwitchLock&) = delete;
private:
    CliContext& m_ctx;
};

class CliInterpreter {
public:
    using OutputFn = std::function<void(const std::string&)>;

    CliInterpreter(CliContext& ctx, OutputFn output) : m_ctx(ctx), m_output(std::move(output)) {}

    void processLine(const std::string& line);
    [[nodiscard]] bool isAssemblyMode() const { return m_asmMode; }
    [[nodiscard]] uint32_t getAsmAddr() const { return m_asmAddr; }

private:
    void handleNormalCommand(const std::string& line);
    void handleProjectCommand(std::stringstream& ss);
    std::unique_ptr<project::Config> m_project;   // open Makefile project (#148)
    void handleAssemblyLine(const std::string& line);
    void printHelp(const std::string& category = "");
    void printHelpOverview();
    void printHelpCategory(const std::string& category);
    void printDebuggingGuide();
    void dumpMemory(uint32_t addr, uint32_t len);
    void saveMemory(const std::string& path, uint32_t addr, uint32_t len);
    void showRegisters();
    void showLocals();
    void showFrameLayout();
    void printVariable(const std::string& varName);
    void showSourceLines(const std::string& file, int startLine, int endLine);
    void showCurrentSource();
    void handleListCommand(const std::string& args);
    [[nodiscard]] int addrWidth() const;

    CliContext& m_ctx;
    OutputFn m_output;
    bool m_asmMode = false;
    uint32_t m_asmAddr = 0;

    std::vector<uint8_t> m_lastSearchPattern;
    uint32_t m_lastSearchFoundAddr = 0xFFFFFFFF;
    std::string m_traceFilter = "all"; // all, calls, io
    std::map<std::string, std::vector<std::string>> m_sourceFileCache;  // filename -> lines
};
