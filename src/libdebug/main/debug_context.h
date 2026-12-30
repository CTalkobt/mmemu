#pragma once

#include "execution_observer.h"
#include "breakpoint_list.h"
#include "trace_buffer.h"
#include "execution_history.h"
#include "stack_trace.h"
#include "memory_heatmap.h"
#include "lua_event_registry.h"
#include "libtoolchain/main/symbol_table.h"
#include "libtoolchain/main/variable_symbol.h"
#include "libtoolchain/main/source_map.h"
#include <vector>
#include <memory>
#include <spdlog/spdlog.h>
#include <memory>

// Forward declaration for Lua integration (Issue #24)
class LuaEngine;

struct SystemSnapshot {
    std::string label;
    std::vector<uint8_t> cpuState;
    std::vector<uint8_t> busState;
    std::string cartridgePath;
};

class DebugContext : public ExecutionObserver {
public:
    DebugContext(ICore* cpu, IBus* bus);

    bool needsDisasm() const override;
    bool onStep(ICore* cpu, IBus* bus, const DisasmEntry& entry) override;
    void onStepLite(ICore* cpu, uint32_t pc) override;
    void onMemoryWrite(IBus* bus, uint32_t addr, uint8_t before, uint8_t after) override;
    void onMemoryRead(IBus* bus, uint32_t addr, uint8_t val) override;
    void onMachineLoad(MachineDescriptor* desc) override;
    void onInterrupt(ICore* cpu, InterruptKind kind) override;
    void onMapChange(IBus* bus, const MapState& before) override;

    BreakpointList& breakpoints() { return m_breakpoints; }
    TraceBuffer&    trace()       { return m_trace; }
    /**
     * Fixed-size records of every instruction and memory write, read in bulk
     * (execution_history.h); off until history().enable(). Writes come from
     * the buses this context observes for writes.
     */
    ExecutionHistory& history()   { return m_history; }
    /**
     * The per-step trace (trace(), reverseStep()) on or off; on by default.
     * A front end that keeps its own history from history() can turn it off
     * and save its register snapshot and write list on every instruction.
     */
    /** The counter the history stamps records with (MachineDescriptor::
     *  deviceCycleCounter, taken from onMachineLoad); null stamps 0. */
    void setHistoryClock(const uint64_t* clock) { m_histClock = clock; }
    void setTraceEnabled(bool on) { if (!on) m_trace.clear(); m_traceEnabled = on; }   // off: nothing left to reverse
    bool isTraceEnabled() const   { return m_traceEnabled; }
    StackTrace&     stackTrace()  { return m_stackTrace; }
    SymbolTable&    symbols()     { return m_symbols; }
    VariableSymbolTable& variables() { return m_variables; }
    SourceMap&      sourceMap()   { return m_sourceMap; }
    MemoryHeatMap&  heatmap()     { return m_heatmap; }
    LuaEventRegistry& luaEvents() { return *m_luaEventRegistry; }

    /**
     * Load debug symbols from an .o45 object file.
     * Extracts OPT_DEBUG_SYMBOLS metadata and populates the VariableSymbolTable.
     *
     * @param path File path to .o45 object file
     * @return true if debug symbols were successfully loaded
     */
    bool loadDebugSymbolsFromO45(const std::string& path);

    int  saveSnapshot(const std::string& label);
    bool restoreSnapshot(int index);
    bool deleteSnapshot(int index);
    void clearSnapshots() { m_snapshots.clear(); }

    // Returns indices of snapshots
    const std::vector<SystemSnapshot>& snapshots() const { return m_snapshots; }

    /**
     * Compare two snapshots and return a list of memory addresses that differ.
     */
    std::vector<uint32_t> diffSnapshots(int idxA, int idxB);

    /** Reverse one step: undo the last traced instruction (restore registers + memory). */
    bool reverseStep() { return m_trace.reverseStep(m_cpu, m_bus); }

    bool isPaused() const { return m_paused; }
    /**
     * Leave the pause. When the CPU still sits on the breakpoint or BRK that
     * paused it, the next instruction runs without stopping there again; the
     * skip covers that one instruction only (#438).
     */
    void resume();
    const std::string& lastHitMessage() const { return m_lastHitMessage; }
    /** The watchpoint that made the last pause (for a GDB stop reply): none, or its kind and the address accessed. */
    enum class WatchHit { None, Read, Write };
    WatchHit lastWatchHit() const { return m_lastWatchHit; }
    uint32_t lastWatchAddr() const { return m_lastWatchAddr; }

    ICore* cpu() const { return m_cpu; }
    IBus*  bus() const { return m_bus; }

    void setIoRegistry(void* io) { m_ioRegistry = io; }
    void* ioRegistry() const { return m_ioRegistry; }

    bool isPauseOnBrkEnabled() const { return m_pauseOnBrk; }
    void setPauseOnBrk(bool enabled) { m_pauseOnBrk = enabled; }

private:
    void* m_ioRegistry = nullptr;
    struct KernalCall {
        std::string name;
        uint32_t    entrySp;
    };

    /** The stack trace's part of a step: most instructions touch no stack. */
    void trackStack(ICore* cpu, const DisasmEntry& entry) {
        if (entry.stackOp != StackOp::NONE || entry.isCall || entry.isReturn) trackStackOp(cpu, entry);
    }
    __attribute__((noinline)) void trackStackOp(ICore* cpu, const DisasmEntry& entry);
    void monitorKernal(ICore* cpu, const DisasmEntry& entry);
    void monitorBasic(ICore* cpu, const DisasmEntry& entry);
    std::string formatState(ICore* cpu);
    uint32_t stackReg(ICore* cpu, int which);   // A, X, Y, P or Z by index 0-4 (0 if absent)
    // The per-step and per-access hooks' rare paths, out of line so the hooks
    // stay small (they run on every instruction and memory access)
    __attribute__((noinline)) void forwardRead(IBus* bus, uint32_t addr, uint8_t val);
    __attribute__((noinline)) void forwardWrite(IBus* bus, uint32_t addr, uint8_t before, uint8_t after);
    __attribute__((noinline)) void checkReadWatch(uint32_t addr);
    __attribute__((noinline)) void checkWriteWatch(uint32_t addr);
    __attribute__((noinline)) void traceRegsFor(ICore* cpu);
    inline void recordHistory(ICore* cpu, IBus* bus, const DisasmEntry& entry, uint64_t cycles);
    // its rare paths, out of line
    __attribute__((noinline)) void historyCpuChanged(ICore* cpu);
    __attribute__((noinline)) uint32_t historyPhysNewPage(uint32_t pc);
    __attribute__((noinline)) void historyRegsByName(ICore* cpu, CpuRegSnapshot& out);
    __attribute__((noinline)) void historyBytesByPeek(IBus* bus, const DisasmEntry& entry, uint8_t* out);
    // Whether onMemoryRead has anything to do, worked out before each
    // instruction (its reads come after): what it looks at can change from
    // outside at any time, through breakpoints(), heatmap() or the global list
    void updateReadsWanted() {
        m_readsWanted = !m_globalObs->empty() || m_heatmap.isEnabled() || m_breakpoints.hasReadWatches();
    }
    __attribute__((noinline)) void execHit(const Breakpoint& bp, uint32_t addr);
    __attribute__((noinline)) void brkHit(uint32_t addr);
    __attribute__((noinline)) void lookUpCallLogs();
    void executeLuaBreakpointAction(const Breakpoint& bp);  // Issue #24: Execute Lua on breakpoint
    void executeLuaCycleEvents(uint64_t currentCycle);      // Issue #24 Phase 4.2: Cycle events
    void fireInterruptEvent(const std::string& type);       // Issue #24 Phase 4.2.2: Interrupt events

    ICore* m_cpu;
    IBus*  m_bus;

    BreakpointList m_breakpoints;
    TraceBuffer    m_trace;
    ExecutionHistory m_history;
    // history's view of the CPU, worked out when it changes (historyCpuChanged)
    ICore*          m_histCpu = nullptr;
    IBus*           m_histCpuBus = nullptr;      // writes on it are BUS_CPU
    IMapController* m_histMap = nullptr;         // resolvePhysical() for physPc
    const uint64_t* m_histClock = nullptr;       // the device clock the records are stamped with
    const std::atomic<uint32_t>* m_histGen = nullptr;   // its physGeneration(), if any
    uint32_t        m_histPage = ~0u;            // the last page resolved, its base and generation
    uint32_t        m_histPageBase = 0;
    uint32_t        m_histPageGen = 0;
    bool            m_histFastRegs = false;      // snapshotRegs() works
    int             m_histRegIdx[7] = {-1, -1, -1, -1, -1, -1, -1};   // A X Y Z B P SP otherwise
    StackTrace     m_stackTrace;
    SymbolTable    m_symbols;
    VariableSymbolTable m_variables;
    SourceMap      m_sourceMap;
    MemoryHeatMap  m_heatmap;
    std::unique_ptr<LuaEventRegistry> m_luaEventRegistry;
    std::vector<KernalCall> m_kernalStack;
    std::vector<KernalCall> m_basicStack;
    ICore*           m_traceRegCpu = nullptr;   // CPU m_traceRegIdx was built for
    std::vector<int> m_traceRegIdx;             // its non-internal register indices
    int              m_traceStateSize = 0;      // its saveState() size if it fits a trace entry
    std::shared_ptr<spdlog::logger> m_kernalLog;   // cached: looked up on every step
    std::shared_ptr<spdlog::logger> m_basicLog;
    // ObserverRegistry's list, looked up once: it is asked on every step and access
    const std::vector<ExecutionObserver*>* m_globalObs = nullptr;
    // trackStack's register indices (A, X, Y, P, Z; -1 if the CPU has none) for m_stackRegCpu
    ICore* m_stackRegCpu = nullptr;
    int    m_stackRegIdx[5] = {-1, -1, -1, -1, -1};
    std::vector<SystemSnapshot> m_snapshots;
    bool        m_traceEnabled    = true;
    bool        m_paused          = false;
    bool        m_pauseOnBrk      = true;  // Pause on BRK instruction (default enabled)
    uint32_t    m_lastPausedAddr  = ~0u;
    uint32_t    m_resumeSkipAddr  = ~0u;
    std::string m_lastHitMessage;
    WatchHit    m_lastWatchHit    = WatchHit::None;
    uint32_t    m_lastWatchAddr   = 0;
    uint64_t    m_cycleCounter    = 0;
};
