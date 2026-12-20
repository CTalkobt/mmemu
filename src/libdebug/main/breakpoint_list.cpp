#include "breakpoint_list.h"
#include "debug_context.h"
#include "expression_evaluator.h"
#include "libcore/main/icore.h"
#include "imap_controller.h"
#include <algorithm>

int BreakpointList::add(uint32_t addr, BreakpointType type, bool physical) {
    int id = m_nextId++;
    Breakpoint bp;
    bp.addr = addr;
    bp.type = type;
    bp.condition = "";
    bp.hitCount = 0;
    bp.hitCountLimit = 0;
    bp.enabled = true;
    bp.physical = physical;
    bp.id = id;
    bp.watchSize = 0;
    m_breakpoints.push_back(bp);
    count(type, 1);
    return id;
}

int BreakpointList::addWatch(uint32_t addr, uint32_t size) {
    int id = m_nextId++;
    Breakpoint bp;
    bp.addr = addr;
    bp.type = BreakpointType::VALUE_WATCH;
    bp.condition = "";
    bp.hitCount = 0;
    bp.hitCountLimit = 0;
    bp.enabled = true;
    bp.physical = false;
    bp.id = id;
    bp.watchSize = size;
    m_breakpoints.push_back(bp);
    count(BreakpointType::VALUE_WATCH, 1);
    return id;
}

// Resolve a virtual address to physical via MapMmu if available.
static uint32_t toPhysical(uint32_t vaddr, DebugContext* dbg) {
    if (dbg && dbg->cpu()) {
        auto* mmu = dbg->cpu()->getMapMmu();
        if (mmu) return mmu->resolvePhysical(vaddr);
    }
    return vaddr;
}

void BreakpointList::count(BreakpointType type, int d) {
    switch (type) {
    case BreakpointType::EXEC:        m_execCount += d; break;
    case BreakpointType::READ_WATCH:  m_readCount += d; break;
    case BreakpointType::WRITE_WATCH: m_writeCount += d; break;
    case BreakpointType::VALUE_WATCH: m_watchCount += d; break;
    }
}

void BreakpointList::remove(int id) {
    auto it = std::find_if(m_breakpoints.begin(), m_breakpoints.end(),
                           [id](const Breakpoint& b) { return b.id == id; });
    if (it != m_breakpoints.end()) {
        count(it->type, -1);
        m_breakpoints.erase(it);
    }
}

void BreakpointList::removeByAddress(uint32_t addr) {
    auto it = std::find_if(m_breakpoints.begin(), m_breakpoints.end(),
                           [addr](const Breakpoint& b) { return b.addr == addr; });
    if (it != m_breakpoints.end()) {
        count(it->type, -1);
        m_breakpoints.erase(it);
    }
}

void BreakpointList::setEnabled(int id, bool enabled) {
    for (auto& b : m_breakpoints) {
        if (b.id == id) {
            b.enabled = enabled;
            return;
        }
    }
}

void BreakpointList::setCondition(int id, const std::string& condition) {
    for (auto& b : m_breakpoints) {
        if (b.id == id) {
            b.condition = condition;
            return;
        }
    }
}

void BreakpointList::setLuaAction(int id, const std::string& luaCode) {
    for (auto& b : m_breakpoints) {
        if (b.id == id) {
            b.luaAction = luaCode;
            return;
        }
    }
}

void BreakpointList::setHitCountLimit(int id, int limit) {
    for (auto& b : m_breakpoints) {
        if (b.id == id) {
            b.hitCountLimit = limit;
            return;
        }
    }
}

Breakpoint* BreakpointList::findById(int id) {
    for (auto& b : m_breakpoints) {
        if (b.id == id) {
            return &b;
        }
    }
    return nullptr;
}

void BreakpointList::clearHitCounts() {
    for (auto& b : m_breakpoints) {
        b.hitCount = 0;
    }
}

// Called on every instruction and memory access: nothing to do without a
// breakpoint of the type, and the physical address is resolved once, only
// for a physical breakpoint
Breakpoint* BreakpointList::check(uint32_t addr, BreakpointType type, DebugContext* dbg) {
    bool havePhys = false;
    uint32_t phys = addr;
    for (auto& b : m_breakpoints) {
        if (!b.enabled || b.type != type) continue;
        if (b.physical && !havePhys) { phys = toPhysical(addr, dbg); havePhys = true; }
        if (b.addr == (b.physical ? phys : addr)) {
            if (ExpressionEvaluator::evaluateCondition(b.condition, dbg)) {
                b.hitCount++;
                return &b;
            }
        }
    }
    return nullptr;
}

Breakpoint* BreakpointList::checkExec(uint32_t addr, DebugContext* dbg) {
    return m_execCount > 0 ? check(addr, BreakpointType::EXEC, dbg) : nullptr;
}

Breakpoint* BreakpointList::checkWrite(uint32_t addr, DebugContext* dbg) {
    return m_writeCount > 0 ? check(addr, BreakpointType::WRITE_WATCH, dbg) : nullptr;
}

Breakpoint* BreakpointList::checkRead(uint32_t addr, DebugContext* dbg) {
    return m_readCount > 0 ? check(addr, BreakpointType::READ_WATCH, dbg) : nullptr;
}

Breakpoint* BreakpointList::checkValueChange(uint32_t addr, uint32_t size, DebugContext* dbg) {
    for (auto& b : m_breakpoints) {
        if (!b.enabled || b.type != BreakpointType::VALUE_WATCH) continue;

        // Check if this watch covers the changed address range
        if (addr >= b.addr && addr < b.addr + b.watchSize) {
            // Read current value
            std::vector<uint8_t> currentValue(b.watchSize);
            if (dbg && dbg->bus()) {
                for (uint32_t i = 0; i < b.watchSize; i++) {
                    currentValue[i] = dbg->bus()->peek8(b.addr + i);
                }
            }

            // Compare with last known value
            if (b.lastWatchValue.empty()) {
                // First time - store value but don't trigger
                b.lastWatchValue = currentValue;
            } else if (b.lastWatchValue != currentValue) {
                // Value changed!
                b.hitCount++;
                b.lastWatchValue = currentValue;
                if (b.hitCountLimit == 0 || b.hitCount < b.hitCountLimit) {
                    return &b;
                }
            }
        }
    }
    return nullptr;
}
