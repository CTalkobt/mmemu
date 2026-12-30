#include "debug_context.h"
#include "o45_object_loader.h"
#include "o45_symbol_parser.h"
#include "lua_event_registry.h"
#include "include/mmemu_plugin_api.h"
#include "libcore/main/image_loader.h"
#include "include/util/logging.h"
#include "imap_controller.h"
#include "libcore/main/machine_desc.h"
#include <iostream>
#include <cstring>
#include <sstream>
#include <iomanip>
#include <string>

// Issue #24: Lua breakpoint action support
#ifdef __has_include
#if __has_include("lua_engine.h")
#include "lua_engine.h"
#define HAVE_LUA_ENGINE 1
#endif
#endif

static std::string toHex(uint32_t v) {
    std::ostringstream ss;
    ss << std::uppercase << std::hex << v;
    return ss.str();
}

#include "observer_registry.h"

DebugContext::DebugContext(ICore* cpu, IBus* bus)
    : m_cpu(cpu), m_bus(bus), m_luaEventRegistry(std::make_unique<LuaEventRegistry>()) {
    m_trace.setCpu(cpu);
    m_globalObs = &ObserverRegistry::instance().observers();
}

bool DebugContext::needsDisasm() const {
    return true;
}

void DebugContext::resume() {
    // Skip only a stop at the current PC made by a breakpoint or BRK: after a
    // reset, a load or a pause anywhere else the PC has moved on (#438).
    m_resumeSkipAddr = (m_lastPausedAddr != ~0u && m_cpu && m_cpu->pc() == m_lastPausedAddr)
                       ? m_lastPausedAddr : ~0u;
    m_lastPausedAddr = ~0u;
    m_lastWatchHit = WatchHit::None;
    m_paused = false;
}

void DebugContext::onStepLite(ICore* cpu, uint32_t pc) {
    updateReadsWanted();
    m_resumeSkipAddr = ~0u;   // the skip covers the next instruction only
    if (!m_traceEnabled) return;
    TraceEntry& te = m_trace.pushNew();
    te.addr = pc;
    te.cycles = cpu->cycles();
}

bool DebugContext::onStep(ICore* cpu, IBus* bus, const DisasmEntry& entry) {
    updateReadsWanted();
    bool cont = true;
    for (auto* obs : *m_globalObs) {
        if (!obs->onStep(cpu, bus, entry)) cont = false;
    }

    const uint64_t cycles = cpu->cycles();
    // Capture raw instruction bytes and register values; the trace formats
    // them only when an entry is read (TraceBuffer::at), so stepping does no
    // string formatting or allocation.
    if (m_traceEnabled) {
        TraceEntry& te = m_trace.pushNew();
        te.addr = entry.addr;
        te.cycles = cycles;
        int n = entry.bytes < TraceEntry::MAX_INSTR_BYTES ? entry.bytes : TraceEntry::MAX_INSTR_BYTES;
        if (n < 0) n = 0;
        static_assert(DisasmEntry::MAX_RAW == TraceEntry::MAX_INSTR_BYTES, "copied whole");
        if (entry.rawLen >= n) std::memcpy(te.instr, entry.raw, TraceEntry::MAX_INSTR_BYTES);   // already read by the decoder (a fixed size: no branches)
        else for (int i = 0; i < n; ++i) te.instr[i] = bus->peek8(entry.addr + i);
        te.instrLen = (uint8_t)n;
        // Registers: one saveState() snapshot when it fits (decoded on read),
        // otherwise the non-internal register values. Both depend only on the CPU,
        // so work out which to use once.
        if (m_traceRegCpu != cpu) traceRegsFor(cpu);
        if (m_traceStateSize > 0) {
            cpu->saveState(te.cpuState);
            te.cpuStateLen = (uint8_t)m_traceStateSize;
        } else {
            int k = 0;
            for (int idx : m_traceRegIdx) te.rawRegs[k++] = cpu->regRead(idx);
            te.rawRegCount = (uint8_t)k;
        }
    }

    // Track cycle count for Lua event system
    m_cycleCounter += cycles;

    // On resume, skip the breakpoint we just paused on, for the next instruction
    // only: an armed skip never outlives it (#438).
    if (m_resumeSkipAddr != ~0u) {
        const bool skip = entry.addr == m_resumeSkipAddr;
        m_resumeSkipAddr = ~0u;
        if (skip) {
            trackStack(cpu, entry);
            if (m_history.enabled()) recordHistory(cpu, bus, entry, cycles);
            return true;
        }
    }

    if (m_breakpoints.hasExecBreakpoints())
        if (auto* bp = m_breakpoints.checkExec(entry.addr, this)) {
            execHit(*bp, entry.addr);
            cont = false;
        }

    // Check for BRK instruction (opcode 0x00) if pause-on-BRK is enabled
    if (m_pauseOnBrk && entry.stackOp == StackOp::BRK) {
        brkHit(entry.addr);
        cont = false;
    }

    // Issue #24 Phase 4.2: Execute Lua cycle events
    if (m_luaEventRegistry->cycleEventCount() > 0) executeLuaCycleEvents(m_cycleCounter);

    if (!cont) return false;

    trackStack(cpu, entry);
    // Only an instruction that runs: one a breakpoint stopped comes again on resume
    if (m_history.enabled()) recordHistory(cpu, bus, entry, cycles);
    // The KERNAL and BASIC call logs run only at debug level: check it here,
    // not in a call on every step
    if (!m_kernalLog || !m_basicLog) lookUpCallLogs();
    if (m_kernalLog->should_log(spdlog::level::debug)) monitorKernal(cpu, entry);
    if (m_basicLog->should_log(spdlog::level::debug)) monitorBasic(cpu, entry);
    return true;
}

// The history's record of one instruction, inline in onStep: it runs on
// every instruction while history() is on. The rare cases are out of line.
inline void DebugContext::recordHistory(ICore* cpu, IBus* bus, const DisasmEntry& entry, uint64_t cycles) {
    if (cpu != m_histCpu) historyCpuChanged(cpu);
    const uint32_t pc = entry.addr;
    HistoryInstr& r = m_history.pushInstr(pc);
    r.cycles = cycles;
    r.clock = m_histClock ? *m_histClock : 0;
    r.pc = pc;
    // The physical address: a page's answer is kept while the MAP unit's
    // generation stays (it moves on every change to the memory map)
    if (!m_histMap) r.physPc = pc;
    else if ((pc >> 8) == m_histPage && m_histGen && m_histGen->load(std::memory_order_relaxed) == m_histPageGen)
        r.physPc = m_histPageBase + (pc & 0xFF);
    else r.physPc = historyPhysNewPage(pc);
    if (m_histFastRegs) cpu->snapshotRegs(r.regs);   // straight into the record
    else historyRegsByName(cpu, r.regs);
    const int len = entry.bytes;
    r.len = (uint8_t)len;
    if (entry.rawLen >= 4 || entry.rawLen >= len) std::memcpy(r.bytes, entry.raw, 4);   // read by the decoder
    else historyBytesByPeek(bus, entry, r.bytes);
    r.flags = (uint8_t)(r.flags                                  // the interrupt kind, if a handler starts here
                        | (entry.isCall ? HistoryInstr::CALL : 0)
                        | (entry.isReturn ? HistoryInstr::RETURN : 0)
                        | (entry.stackOp == StackOp::BRK ? HistoryInstr::BRK : 0));
    r.reserved = 0;
}

uint32_t DebugContext::historyPhysNewPage(uint32_t pc) {
    if (pc > 0xFFFF || !m_histGen) return m_histMap->resolvePhysical(pc);   // no page cache to keep
    const uint32_t gen = m_histGen->load(std::memory_order_relaxed);   // before the answer it labels
    m_histPageBase = m_histMap->resolvePhysical(pc & 0xFF00);
    m_histPage = pc >> 8;
    m_histPageGen = gen;
    return m_histPageBase + (pc & 0xFF);
}

void DebugContext::historyRegsByName(ICore* cpu, CpuRegSnapshot& out) {
    auto rd = [&](int k) -> uint32_t { return m_histRegIdx[k] >= 0 ? cpu->regRead(m_histRegIdx[k]) : 0; };
    out.a = (uint8_t)rd(0); out.x = (uint8_t)rd(1); out.y = (uint8_t)rd(2);
    out.z = (uint8_t)rd(3); out.b = (uint8_t)rd(4); out.p = (uint8_t)rd(5);
    out.sp = (uint16_t)rd(6);
}

void DebugContext::historyBytesByPeek(IBus* bus, const DisasmEntry& entry, uint8_t* out) {
    for (int i = 0; i < 4; ++i) out[i] = i < entry.bytes ? bus->peek8(entry.addr + i) : 0;
}

void DebugContext::historyCpuChanged(ICore* cpu) {
    m_histCpu = cpu;
    m_histCpuBus = cpu->getDataBus();
    m_histMap = cpu->getMapMmu();
    m_histGen = m_histMap ? m_histMap->physGeneration() : nullptr;
    m_histPage = ~0u;
    CpuRegSnapshot probe;
    m_histFastRegs = cpu->snapshotRegs(probe);
    static const char* const names[7] = {"A", "X", "Y", "Z", "B", "P", "SP"};
    for (int k = 0; k < 7; ++k) m_histRegIdx[k] = cpu->regIndexByName(names[k]);
}

void DebugContext::onMapChange(IBus* bus, const MapState& before) {
    for (auto* obs : *m_globalObs) obs->onMapChange(bus, before);
    if (m_history.enabled()) m_history.pushMapChange(m_histClock ? *m_histClock : 0, before);
}

void DebugContext::onInterrupt(ICore* cpu, InterruptKind kind) {
    for (auto* obs : *m_globalObs) obs->onInterrupt(cpu, kind);
    // Called before the CPU moves to the handler: its PC is where the
    // interrupted code resumes
    if (m_history.enabled()) m_history.noteInterrupt((uint8_t)kind, cpu->pc());
}

// onStep's rare paths, out of line so the per-step path stays small
void DebugContext::traceRegsFor(ICore* cpu) {
    m_traceRegIdx.clear();
    for (int i = 0; i < cpu->regCount() && (int)m_traceRegIdx.size() < TraceEntry::MAX_RAW_REGS; ++i)
        if (!(cpu->regDescriptor(i)->flags & REGFLAG_INTERNAL)) m_traceRegIdx.push_back(i);
    size_t sz = cpu->stateSize();
    m_traceStateSize = (sz > 0 && sz <= (size_t)TraceEntry::MAX_CPU_STATE) ? (int)sz : 0;
    m_traceRegCpu = cpu;
}

void DebugContext::execHit(const Breakpoint& bp, uint32_t addr) {
    m_lastHitMessage = "Execution breakpoint " + std::to_string(bp.id) + " hit at $" + toHex(addr);
    m_cpu->log(SIM_LOG_INFO, m_lastHitMessage.c_str());
    m_lastPausedAddr = addr;
    m_lastWatchHit = WatchHit::None;
    m_paused = true;
    // Issue #24: Execute Lua breakpoint action if present
    executeLuaBreakpointAction(bp);
}

void DebugContext::brkHit(uint32_t addr) {
    m_lastHitMessage = "BRK instruction at $" + toHex(addr);
    m_cpu->log(SIM_LOG_INFO, m_lastHitMessage.c_str());
    m_lastPausedAddr = addr;
    m_lastWatchHit = WatchHit::None;
    m_paused = true;
}

void DebugContext::lookUpCallLogs() {
    if (!m_kernalLog) m_kernalLog = LogRegistry::instance().getLogger("kernal");
    if (!m_basicLog) m_basicLog = LogRegistry::instance().getLogger("basic");
}

uint32_t DebugContext::stackReg(ICore* cpu, int which) {
    if (m_stackRegCpu != cpu) {
        static const char* const names[5] = {"A", "X", "Y", "P", "Z"};
        for (int k = 0; k < 5; ++k) {
            m_stackRegIdx[k] = -1;
            for (int i = 0; i < cpu->regCount(); ++i)
                if (strcmp(cpu->regDescriptor(i)->name, names[k]) == 0) { m_stackRegIdx[k] = i; break; }
        }
        m_stackRegCpu = cpu;
    }
    return m_stackRegIdx[which] >= 0 ? cpu->regRead(m_stackRegIdx[which]) : 0;
}

void DebugContext::monitorKernal(ICore* cpu, const DisasmEntry& entry) {
    if (!cpu) return;
    if (!m_kernalLog) m_kernalLog = LogRegistry::instance().getLogger("kernal");
    auto& logger = m_kernalLog;
    if (logger->level() > spdlog::level::debug) return;

    // 1. Check for Exit (RTS)
    // 6502 RTS is opcode $60. It pulls from stack when SP is at the value it was at entry.
    if (entry.isReturn && !m_kernalStack.empty()) {
        if (cpu->sp() == m_kernalStack.back().entrySp) {
            std::string name = m_kernalStack.back().name;
            m_kernalStack.pop_back();
            logger->debug("EXIT  {}: {}", name, formatState(cpu));
        }
    }

    // 2. Check for Entry
    // We consider it a Kernal entry if the address has a symbol AND is in the Kernal ROM area (>$E000)
    if (entry.addr >= 0xE000) {
        std::string label = m_symbols.getLabel(entry.addr);
        if (!label.empty()) {
            // Log entry
            logger->debug("ENTRY {}: {}", label, formatState(cpu));
            // Push to stack to monitor exit
            m_kernalStack.push_back({label, cpu->sp()});
        }
    }
}

void DebugContext::monitorBasic(ICore* cpu, const DisasmEntry& entry) {
    if (!cpu) return;
    if (!m_basicLog) m_basicLog = LogRegistry::instance().getLogger("basic");
    auto& logger = m_basicLog;
    if (logger->level() > spdlog::level::debug) return;

    // 1. Check for Exit (RTS)
    if (entry.isReturn && !m_basicStack.empty()) {
        if (cpu->sp() == m_basicStack.back().entrySp) {
            std::string name = m_basicStack.back().name;
            m_basicStack.pop_back();
            logger->debug("EXIT  {}: {}", name, formatState(cpu));
        }
    }

    // 2. Check for Entry
    // BASIC area is generally between $A000 and $DFFF across C64, VIC-20, and PET.
    if (entry.addr >= 0xA000 && entry.addr <= 0xDFFF) {
        std::string label = m_symbols.getLabel(entry.addr);
        if (!label.empty()) {
            // Log entry
            logger->debug("ENTRY {}: {}", label, formatState(cpu));
            // Push to stack to monitor exit
            m_basicStack.push_back({label, cpu->sp()});
        }
    }
}

std::string DebugContext::formatState(ICore* cpu) {
    std::stringstream ss;
    for (int i = 0; i < cpu->regCount(); ++i) {
        const auto* desc = cpu->regDescriptor(i);
        if (desc->flags & REGFLAG_INTERNAL) continue;
        uint32_t val = cpu->regRead(i);
        ss << desc->name << "=$" << std::hex << std::uppercase << std::setfill('0')
           << std::setw(desc->width == RegWidth::R16 ? 4 : 2) << val << " ";
    }
    return ss.str();
}

void DebugContext::trackStackOp(ICore* cpu, const DisasmEntry& entry) {
    if (entry.isCall) {
        m_stackTrace.push(StackPushType::CALL, entry.addr, entry.targetAddr);
        return;
    }
    if (entry.isReturn) {
        m_stackTrace.pop();
        return;
    }
    switch (entry.stackOp) {
        case StackOp::PUSH_A: m_stackTrace.push(StackPushType::PHA, entry.addr, stackReg(cpu, 0)); break;
        case StackOp::PUSH_X: m_stackTrace.push(StackPushType::PHX, entry.addr, stackReg(cpu, 1)); break;
        case StackOp::PUSH_Y: m_stackTrace.push(StackPushType::PHY, entry.addr, stackReg(cpu, 2)); break;
        case StackOp::PUSH_P: m_stackTrace.push(StackPushType::PHP, entry.addr, stackReg(cpu, 3)); break;
        case StackOp::PUSH_Z: m_stackTrace.push(StackPushType::PHZ, entry.addr, stackReg(cpu, 4)); break;
        case StackOp::BRK:    m_stackTrace.push(StackPushType::BRK, entry.addr, 0); break;
        case StackOp::PULL:   m_stackTrace.pop(); break;
        case StackOp::NONE:   break;
    }
}

void DebugContext::onMemoryWrite(IBus* bus, uint32_t addr, uint8_t before, uint8_t after) {
    if (!m_globalObs->empty()) forwardWrite(bus, addr, before, after);

    if (m_history.enabled()) {
        if (!m_histCpu && m_cpu) historyCpuChanged(m_cpu);   // a write before the first step
        m_history.pushWrite(m_histClock ? *m_histClock : 0, addr, before, after,
                            bus == m_histCpuBus ? HistoryWrite::BUS_CPU : HistoryWrite::BUS_PHYS);
    }

    // Record memory write for undo support (time-travel debugging)
    if (TraceEntry* cur = m_traceEnabled ? m_trace.current() : nullptr) {
        cur->memWrites.push_back({addr, before});
    }

    if (m_heatmap.isEnabled()) m_heatmap.recordWrite(addr);

    if (m_breakpoints.hasWriteWatches()) checkWriteWatch(addr);
}

// The watchpoint checks and their messages, out of line: the hooks above run
// on every access and stay small without them
void DebugContext::checkWriteWatch(uint32_t addr) {
    if (auto* bp = m_breakpoints.checkWrite(addr, this)) {
        m_lastHitMessage = "Write watchpoint " + std::to_string(bp->id) + " hit at $" + toHex(addr);
        m_cpu->log(SIM_LOG_INFO, m_lastHitMessage.c_str());
        m_lastWatchHit = WatchHit::Write;
        m_lastWatchAddr = addr;
        m_paused = true;
    }
}

void DebugContext::forwardRead(IBus* bus, uint32_t addr, uint8_t val) {
    for (auto* obs : *m_globalObs) obs->onMemoryRead(bus, addr, val);
}

void DebugContext::forwardWrite(IBus* bus, uint32_t addr, uint8_t before, uint8_t after) {
    for (auto* obs : *m_globalObs) obs->onMemoryWrite(bus, addr, before, after);
}

void DebugContext::checkReadWatch(uint32_t addr) {
    if (auto* bp = m_breakpoints.checkRead(addr, this)) {
        m_lastHitMessage = "Read watchpoint " + std::to_string(bp->id) + " hit at $" + toHex(addr);
        m_cpu->log(SIM_LOG_INFO, m_lastHitMessage.c_str());
        m_lastWatchHit = WatchHit::Read;
        m_lastWatchAddr = addr;
        m_paused = true;
    }
}

void DebugContext::onMemoryRead(IBus* bus, uint32_t addr, uint8_t val) {
    if (!m_globalObs->empty()) forwardRead(bus, addr, val);

    if (m_heatmap.isEnabled()) m_heatmap.recordRead(addr);

    if (m_breakpoints.hasReadWatches()) checkReadWatch(addr);
}

void DebugContext::onMachineLoad(MachineDescriptor* desc) {
    m_lastPausedAddr = m_resumeSkipAddr = ~0u;   // a stop on the old machine skips nothing (#438)
    m_histCpu = nullptr;   // the history looks at the CPU's buses and MAP afresh
    if (desc) m_histClock = desc->deviceCycleCounter;
    for (auto* obs : *m_globalObs) {
        obs->onMachineLoad(desc);
    }
}

int DebugContext::saveSnapshot(const std::string& label) {
    SystemSnapshot snap;
    snap.label = label;
    
    snap.cpuState.resize(m_cpu->stateSize());
    m_cpu->saveState(snap.cpuState.data());
    
    snap.busState.resize(m_bus->stateSize());
    m_bus->saveState(snap.busState.data());

    auto* cart = ImageLoaderRegistry::instance().getActiveCartridge(m_bus);
    if (cart) {
        snap.cartridgePath = cart->metadata().imagePath;
    }
    
    m_snapshots.push_back(std::move(snap));
    return (int)m_snapshots.size() - 1;
}

bool DebugContext::restoreSnapshot(int index) {
    if (index < 0 || index >= (int)m_snapshots.size()) return false;
    
    const auto& snap = m_snapshots[index];
    m_cpu->loadState(snap.cpuState.data());
    m_bus->loadState(snap.busState.data());

    // Restore cartridge if path is set and different from current
    auto* currentCart = ImageLoaderRegistry::instance().getActiveCartridge(m_bus);
    std::string currentPath = currentCart ? currentCart->metadata().imagePath : "";
    
    if (snap.cartridgePath != currentPath) {
        if (currentCart) {
            currentCart->eject(m_bus);
            ImageLoaderRegistry::instance().setActiveCartridge(m_bus, nullptr);
        }
        if (!snap.cartridgePath.empty()) {
            ImageLoaderRegistry::instance().attachCartridge(snap.cartridgePath, m_bus, nullptr);
        }
    }
    
    return true;
}

bool DebugContext::deleteSnapshot(int index) {
    if (index < 0 || index >= (int)m_snapshots.size()) return false;
    m_snapshots.erase(m_snapshots.begin() + index);
    return true;
}

std::vector<uint32_t> DebugContext::diffSnapshots(int idxA, int idxB) {
    std::vector<uint32_t> diffs;
    if (idxA < 0 || idxA >= (int)m_snapshots.size()) return diffs;
    if (idxB < 0 || idxB >= (int)m_snapshots.size()) return diffs;

    const auto& snapA = m_snapshots[idxA];
    const auto& snapB = m_snapshots[idxB];

    if (snapA.busState.size() != snapB.busState.size()) return diffs;

    for (uint32_t i = 0; i < snapA.busState.size(); ++i) {
        if (snapA.busState[i] != snapB.busState[i]) {
            diffs.push_back(i);
        }
    }

    return diffs;
}

bool DebugContext::loadDebugSymbolsFromO45(const std::string& path) {
    // Load debug symbols from .o45 object file
    std::vector<uint8_t> debugData;
    if (!O45ObjectLoader::loadDebugSymbols(path, debugData)) {
        return false;
    }

    // Parse debug symbols and populate VariableSymbolTable
    if (!O45SymbolParser::populateTable(debugData, m_variables)) {
        return false;
    }

    return true;
}

// Issue #24: Execute Lua breakpoint action scripts
void DebugContext::executeLuaBreakpointAction(const Breakpoint& bp) {
#ifdef HAVE_LUA_ENGINE
    if (bp.luaAction.empty()) {
        return;  // No action to execute
    }

    if (!m_cpu || !m_bus) {
        return;  // Cannot execute without CPU and bus context
    }

    try {
        // Create a Lua engine with current machine context
        LuaEngine engine(m_cpu, m_bus, this);

        // Execute the Lua action
        if (!engine.executeString(bp.luaAction)) {
            // Log error but don't crash debugger
            auto logger = LogRegistry::instance().getLogger("lua");
            if (logger) {
                logger->warn("[Breakpoint {}] Lua action failed: {}", bp.id, engine.getLastError());
            }
        } else {
            // Log successful execution
            auto logger = LogRegistry::instance().getLogger("lua");
            if (logger) {
                logger->debug("[Breakpoint {}] Lua action executed", bp.id);
            }
        }
    } catch (const std::exception& e) {
        // Catch any C++ exceptions and log them
        auto logger = LogRegistry::instance().getLogger("lua");
        if (logger) {
            logger->error("[Breakpoint {}] Lua execution exception: {}", bp.id, e.what());
        }
    }
#else
    // Lua engine not available - silently skip (Issue #24 Phase 4 deferred)
    // Users without lua5.4-dev will see the breakpoint action stored but not executed
#endif
}

// Issue #24 Phase 4.2: Execute Lua cycle event handlers
void DebugContext::executeLuaCycleEvents(uint64_t currentCycle) {
#ifdef HAVE_LUA_ENGINE
    if (!m_cpu || !m_bus || !m_luaEventRegistry) {
        return;  // Cannot execute without context
    }

    // Get all handlers that should fire
    auto handlers = m_luaEventRegistry->getReadyCycleHandlers(currentCycle);
    if (handlers.empty()) {
        return;  // No handlers to execute
    }

    try {
        // Create a Lua engine with current machine context
        LuaEngine engine(m_cpu, m_bus, this);

        for (const auto& functionName : handlers) {
            // Call the registered Lua function
            if (!engine.callFunction(functionName)) {
                auto logger = LogRegistry::instance().getLogger("lua");
                if (logger) {
                    logger->warn("[Cycle Event] Handler '{}' failed: {}", functionName, engine.getLastError());
                }
            } else {
                auto logger = LogRegistry::instance().getLogger("lua");
                if (logger) {
                    logger->debug("[Cycle Event] Handler '{}' executed at cycle {}", functionName, currentCycle);
                }
            }
        }
    } catch (const std::exception& e) {
        auto logger = LogRegistry::instance().getLogger("lua");
        if (logger) {
            logger->error("[Cycle Event] Lua execution exception: {}", e.what());
        }
    }
#endif
}

// Issue #24 Phase 4.2.2: Execute Lua interrupt event handler
void DebugContext::fireInterruptEvent(const std::string& type) {
#ifdef HAVE_LUA_ENGINE
    if (!m_cpu || !m_bus || !m_luaEventRegistry) {
        return;  // Cannot execute without context
    }

    // Get handler for this interrupt type
    const auto* handlerName = m_luaEventRegistry->getInterruptHandler(type);
    if (!handlerName) {
        return;  // No handler registered for this type
    }

    try {
        // Create a Lua engine with current machine context
        LuaEngine engine(m_cpu, m_bus, this);

        // Call the registered Lua function
        if (!engine.callFunction(*handlerName)) {
            auto logger = LogRegistry::instance().getLogger("lua");
            if (logger) {
                logger->warn("[Interrupt Event] Handler '{}' for {} failed: {}", *handlerName, type, engine.getLastError());
            }
        } else {
            auto logger = LogRegistry::instance().getLogger("lua");
            if (logger) {
                logger->debug("[Interrupt Event] Handler '{}' executed for {}", *handlerName, type);
            }
        }
    } catch (const std::exception& e) {
        auto logger = LogRegistry::instance().getLogger("lua");
        if (logger) {
            logger->error("[Interrupt Event] Lua execution exception: {}", e.what());
        }
    }
#endif
}
