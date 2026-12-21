#pragma once

#include <cstdint>
#include <vector>
#include "libcore/main/icore.h"
#include "libmem/main/ibus.h"
#include "libtoolchain/main/idisasm.h"

struct MachineDescriptor;
struct MapState;

/**
 * Interface for observing CPU execution and memory events.
 */
class ExecutionObserver {
public:
    virtual ~ExecutionObserver() {}

    /**
     * Query whether disassembly is needed for onStep().
     * Used to optimize the hot path when no debugging is active.
     */
    virtual bool needsDisasm() const { return true; }

    /**
     * Called before each instruction executes.
     * Returns false to abort execution of the current instruction (e.g. breakpoint hit).
     */
    virtual bool onStep(ICore* cpu, IBus* bus, const DisasmEntry& entry) {
        (void)cpu; (void)bus; (void)entry;
        return true;
    }

    /**
     * Called before each instruction executes, without disassembly.
     * Used when needsDisasm() returns false to reduce observer overhead.
     */
    virtual void onStepLite(ICore* cpu, uint32_t pc) {
        (void)cpu; (void)pc;
    }

    /** What a CPU took instead of its next instruction (onInterrupt). */
    enum class InterruptKind : uint8_t { None = 0, Irq = 1, Nmi = 2, Trap = 3 };

    /**
     * Called when the CPU takes an interrupt or enters a trap handler (the
     * MEGA65 hypervisor); the next onStep() is the handler's first
     * instruction. Not every CPU reports it.
     */
    virtual void onInterrupt(ICore* cpu, InterruptKind kind) {
        (void)cpu; (void)kind;
    }

    /**
     * Called by a MAP unit (the MEGA65's MapMmu, as a bus it observes for
     * writes) just before its memory map changes: MAP, hypervisor entry and
     * exit, a reset, a loaded state. `before` is the map until now.
     */
    virtual void onMapChange(IBus* bus, const MapState& before) {
        (void)bus; (void)before;
    }

    /**
     * Called whenever a new machine is loaded.
     */
    virtual void onMachineLoad(MachineDescriptor* desc) {
        (void)desc;
    }

    /**
     * Called whenever a byte is written to memory.
     */
    virtual void onMemoryWrite(IBus* bus, uint32_t addr, uint8_t before, uint8_t after) {
        (void)bus; (void)addr; (void)before; (void)after;
    }

    /**
     * Called whenever a byte is read from memory.
     */
    virtual void onMemoryRead(IBus* bus, uint32_t addr, uint8_t val) {
        (void)bus; (void)addr; (void)val;
    }

    /**
     * False while onMemoryRead() would do nothing, so a bus or CPU may skip
     * the call and take its fast path. The observer keeps it current (the
     * debugger before each instruction); true unless it says otherwise.
     */
    bool readsWanted() const { return m_readsWanted; }

protected:
    bool m_readsWanted = true;
};

/** `obs` if it wants reads, else null (ExecutionObserver::readsWanted). */
inline ExecutionObserver* readingObserver(ExecutionObserver* obs) {
    return obs && obs->readsWanted() ? obs : nullptr;
}

/**
 * A chain of execution observers.
 */
class ExecutionObserverChain : public ExecutionObserver {
public:
    void addObserver(ExecutionObserver* obs) {
        m_observers.push_back(obs);
    }

    void removeObserver(ExecutionObserver* obs) {
        for (auto it = m_observers.begin(); it != m_observers.end(); ++it) {
            if (*it == obs) {
                m_observers.erase(it);
                break;
            }
        }
    }

    bool onStep(ICore* cpu, IBus* bus, const DisasmEntry& entry) override {
        bool cont = true;
        for (auto* obs : m_observers) {
            if (!obs->onStep(cpu, bus, entry)) cont = false;
        }
        return cont;
    }

    void onInterrupt(ICore* cpu, InterruptKind kind) override {
        for (auto* obs : m_observers) obs->onInterrupt(cpu, kind);
    }

    void onMapChange(IBus* bus, const MapState& before) override {
        for (auto* obs : m_observers) obs->onMapChange(bus, before);
    }

    void onMachineLoad(MachineDescriptor* desc) override {
        for (auto* obs : m_observers) {
            obs->onMachineLoad(desc);
        }
    }

    void onMemoryWrite(IBus* bus, uint32_t addr, uint8_t before, uint8_t after) override {
        for (auto* obs : m_observers) {
            obs->onMemoryWrite(bus, addr, before, after);
        }
    }

    void onMemoryRead(IBus* bus, uint32_t addr, uint8_t val) override {
        for (auto* obs : m_observers) {
            obs->onMemoryRead(bus, addr, val);
        }
    }

private:
    std::vector<ExecutionObserver*> m_observers;
};
