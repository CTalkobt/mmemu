#pragma once

#include <string>

#include <vector>
#include <functional>
#include <map>
#include <utility>
#include <cstdint>
#include <atomic>
#include "io_handler.h"

class IBus;

/**
 * Registry and dispatcher for multiple IOHandler devices.
 */
class IORegistry {
public:
    IORegistry() = default;
    ~IORegistry();

    /**
     * Register an I/O handler. The registry does NOT own the pointer.
     */
    void registerHandler(IOHandler* handler);

    /**
     * Register an I/O handler and take ownership. The handler will be
     * deleted when the registry is destroyed.
     */
    void registerOwnedHandler(IOHandler* handler);

    /**
     * Take a handler out (a device removed at run time); the caller still
     * owns it. False if it wasn't registered.
     */
    bool unregisterHandler(IOHandler* handler);

    /**
     * Offer a disk image to `unit` of each device in turn (registration
     * order) until one mounts it, as CLI `disk mount` does; the device that
     * took it, or nullptr.
     */
    IOHandler* mountDisk(int unit, const std::string& path);

    /**
     * Mount a disk image on the machine's default drive: the lowest
     * defaultDiskUnit() of its devices (8 on the CBM machines), as
     * `disk mount 8` does. Without such a device, unit 1. `unit` (optional)
     * receives the unit used. The device that took it, or nullptr (#455).
     */
    IOHandler* mountDiskDefault(const std::string& path, int* unit = nullptr);
    /** The lowest defaultDiskUnit() of the devices, or -1. */
    int defaultDiskUnit();

    /**
     * Dispatch a read to the first handler that matches the address.
     */
    bool dispatchRead(IBus* bus, uint32_t addr, uint8_t* val);

    /**
     * Like dispatchRead, but through ioPeek: no side effects in any device.
     */
    bool dispatchPeek(IBus* bus, uint32_t addr, uint8_t* val);

    /**
     * Dispatch a write to the first handler that matches the address.
     */
    bool dispatchWrite(IBus* bus, uint32_t addr, uint8_t val);

    /**
     * Call tick() on all registered handlers.
     */
    void tickAll(uint64_t cycles);

    /**
     * Mark a handler as running on the machine's device clock (e.g. the 1 MHz
     * phi clock of the VIC/CIA/SID) rather than the CPU clock. Only matters
     * for the two-argument tickAll().
     */
    void setDeviceClocked(IOHandler* handler, bool deviceClocked = true);

    /**
     * Tick CPU-clocked handlers by cpuCycles and device-clocked handlers by
     * deviceCycles (skipped when 0). Used when the CPU runs faster than the
     * device clock, e.g. the MEGA65 at 3.5 or 40.5 MHz.
     */
    void tickAll(uint64_t cpuCycles, uint64_t deviceCycles) {
        // No device cycle (most instructions at 40 MHz): the CPU-clocked only
        if (!deviceCycles && !m_tickDirty.load(std::memory_order_relaxed) &&
            m_cpuClock + cpuCycles < m_nextWakeCpu) {
            m_cpuClock += cpuCycles;
            for (auto* handler : m_tickedCpu) handler->tick(cpuCycles);
            return;
        }
        tickAllDevices(cpuCycles, deviceCycles);
    }

    /**
     * Call reset() on all registered handlers.
     */
    void resetAll();

    /**
     * Enumerate all registered handlers.
     */
    void enumerate(std::vector<IOHandler*>& list);

    /**
     * Find a handler by name.
     */
    IOHandler* findHandler(const std::string& name);

    /**
     * Remove all handlers from the registry.
     */
    void clear();

    /**
     * Declare the 16-bit addresses `handler` can ever claim (inclusive
     * ranges; empty: none). Once any handler has declared, an access below
     * $10000 is offered only to the handlers that may claim its 256-byte
     * page, in the usual priority order; handlers that declare nothing are
     * offered every page. Addresses at or above $10000 go to all handlers.
     */
    void setClaimRanges(IOHandler* handler, std::vector<std::pair<uint16_t, uint16_t>> ranges);

    /** The handlers offered page `page` ($00-$FF), or nullptr when no claims are declared. */
    const std::vector<IOHandler*>* pageHandlers(int page) const {
        return m_pages.empty() ? nullptr : &m_pages[page & 0xFF];
    }
    /** Called whenever the page lists change (a handler or its claims). */
    void setOnChange(std::function<void()> fn) { m_onChange = std::move(fn); }
    /** Call `fn` after any write to `addr` (< $10000) that a handler claims. */
    void addWriteWatch(uint16_t addr, std::function<void()> fn);
    /** As addWriteWatch, given the value written. */
    void addWriteWatch(uint16_t addr, std::function<void(uint8_t)> fn);

    /**
     * Writes to `lo`-`hi` go to every handler offered them, as on a bus
     * every device sees (the C64's IO1/IO2 with a cartridge: the cartridge
     * keeps them from the RAM, an REU or the command interface still sees
     * its own). Reads still go to the first that answers. lo > hi: none.
     */
    void setWriteBroadcast(uint16_t lo, uint16_t hi) { m_broadcastLo = lo; m_broadcastHi = hi; }

    /** A handler whose tick() does nothing: tickAll() skips it. */
    void setUnticked(IOHandler* handler);

    /** The clock a handler is ticked with (CPU or device cycles passed on). */
    uint64_t clockOf(const IOHandler* h) const { return h->m_tickByDevice ? m_deviceClock : m_cpuClock; }
    /** Tick every parked handler (IOHandler::setTickNeeded) up to now. */
    void catchUpAll();
    /** A parked handler's missed cycles (before it is read or written). */
    void catchUp(IOHandler* h) {
        const uint64_t now = h->m_tickByDevice ? m_deviceClock : m_cpuClock;
        if (now != h->m_tickParkedAt) {
            const uint64_t owed = now - h->m_tickParkedAt;
            h->m_tickParkedAt = now;
            h->tick(owed);
        }
    }

    /**
     * Return the lowest address that any registered handler claims.
     * Returns UINT32_MAX if no handlers are registered or all have base address 0.
     */
    uint32_t lowestHandlerBase() const;

private:
    void rebuildDeviceClockFlags();
    /** Park or unpark the handlers that asked (IOHandler::setTickNeeded). */
    void applyTickChanges();
    void tickAllDevices(uint64_t cpuCycles, uint64_t deviceCycles);
    /** Unpark the handlers parkTicksFor() wakes by these clocks. */
    void wakeDue(uint64_t cpuClock, uint64_t deviceClock);
    std::atomic<bool> m_tickDirty{false};
    uint64_t m_cpuClock = 0, m_deviceClock = 0;   // the cycles tickAll() has passed on
    uint64_t m_nextWakeCpu = ~0ull, m_nextWakeDevice = ~0ull;   // earliest m_tickWakeAt of each kind

    std::vector<IOHandler*> m_handlers;
    std::map<IOHandler*, std::vector<std::pair<uint16_t, uint16_t>>> m_claims;
    std::vector<std::vector<IOHandler*>> m_pages;   // 256 pages, empty if no claims declared
    std::function<void()> m_onChange;
    std::vector<std::pair<uint16_t, std::function<void(uint8_t)>>> m_writeWatches;
    uint8_t m_watchPage[256] = {};
    uint32_t m_broadcastLo = 1, m_broadcastHi = 0;
    void rebuildPages();
    const std::vector<IOHandler*>& handlersFor(uint32_t addr) const {
        return (!m_pages.empty() && addr < 0x10000) ? m_pages[addr >> 8] : m_handlers;
    }
    std::vector<IOHandler*> m_deviceClocked;   // handlers on the device clock
    std::vector<uint8_t>    m_isDeviceClocked; // parallel to m_handlers
    std::vector<IOHandler*> m_unticked;
    std::vector<IOHandler*> m_ticked;          // m_handlers less m_unticked
    std::vector<uint8_t>    m_tickedIsDevice;  // parallel to m_ticked
    std::vector<IOHandler*> m_tickedCpu;       // m_ticked's CPU-clocked handlers, in order
    std::vector<IOHandler*> m_ownedHandlers;
};
