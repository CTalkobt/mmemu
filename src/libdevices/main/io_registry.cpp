#include "io_registry.h"
#include <algorithm>

void IORegistry::registerHandler(IOHandler* handler) {
    m_handlers.push_back(handler);
    // Sort by base address to establish a predictable priority; handlers
    // at the same base keep the order they were registered in
    std::stable_sort(m_handlers.begin(), m_handlers.end(), [](IOHandler* a, IOHandler* b) {
        return a->baseAddr() < b->baseAddr();
    });
    rebuildDeviceClockFlags();
}

void IORegistry::setDeviceClocked(IOHandler* handler, bool deviceClocked) {
    auto it = std::find(m_deviceClocked.begin(), m_deviceClocked.end(), handler);
    if (deviceClocked && it == m_deviceClocked.end()) m_deviceClocked.push_back(handler);
    if (!deviceClocked && it != m_deviceClocked.end()) m_deviceClocked.erase(it);
    rebuildDeviceClockFlags();
}

void IORegistry::setClaimRanges(IOHandler* handler, std::vector<std::pair<uint16_t, uint16_t>> ranges) {
    m_claims[handler] = std::move(ranges);
    rebuildPages();
}

void IORegistry::addWriteWatch(uint16_t addr, std::function<void()> fn) {
    addWriteWatch(addr, std::function<void(uint8_t)>([f = std::move(fn)](uint8_t) { f(); }));
}

void IORegistry::addWriteWatch(uint16_t addr, std::function<void(uint8_t)> fn) {
    m_writeWatches.push_back({addr, std::move(fn)});
    m_watchPage[addr >> 8] = 1;
}

void IORegistry::rebuildPages() {
    m_pages.clear();
    if (m_onChange) m_onChange();
    if (m_claims.empty()) return;
    m_pages.assign(256, {});
    for (int page = 0; page < 256; page++) {
        const uint32_t lo = (uint32_t)page << 8, hi = lo | 0xFF;
        for (auto* h : m_handlers) {
            auto it = m_claims.find(h);
            bool offer = it == m_claims.end();
            if (!offer)
                for (const auto& r : it->second)
                    if (r.first <= hi && r.second >= lo) { offer = true; break; }
            if (offer) m_pages[page].push_back(h);
        }
    }
}

void IORegistry::setUnticked(IOHandler* handler) {
    if (std::find(m_unticked.begin(), m_unticked.end(), handler) == m_unticked.end())
        m_unticked.push_back(handler);
    rebuildDeviceClockFlags();
}

void IORegistry::rebuildDeviceClockFlags() {
    rebuildPages();
    m_isDeviceClocked.assign(m_handlers.size(), 0);
    for (size_t i = 0; i < m_handlers.size(); ++i)
        if (std::find(m_deviceClocked.begin(), m_deviceClocked.end(), m_handlers[i]) != m_deviceClocked.end())
            m_isDeviceClocked[i] = 1;
    m_ticked.clear();
    m_tickedIsDevice.clear();
    m_tickedCpu.clear();
    for (size_t i = 0; i < m_handlers.size(); ++i) {
        if (std::find(m_unticked.begin(), m_unticked.end(), m_handlers[i]) != m_unticked.end()) continue;
        m_ticked.push_back(m_handlers[i]);
        m_tickedIsDevice.push_back(m_isDeviceClocked[i]);
        if (!m_isDeviceClocked[i]) m_tickedCpu.push_back(m_handlers[i]);
    }
}

bool IORegistry::unregisterHandler(IOHandler* handler) {
    auto it = std::find(m_handlers.begin(), m_handlers.end(), handler);
    if (it == m_handlers.end()) return false;
    m_handlers.erase(it);
    auto d = std::find(m_deviceClocked.begin(), m_deviceClocked.end(), handler);
    if (d != m_deviceClocked.end()) m_deviceClocked.erase(d);
    auto o = std::find(m_ownedHandlers.begin(), m_ownedHandlers.end(), handler);
    if (o != m_ownedHandlers.end()) m_ownedHandlers.erase(o);
    m_claims.erase(handler);
    auto u = std::find(m_unticked.begin(), m_unticked.end(), handler);
    if (u != m_unticked.end()) m_unticked.erase(u);
    rebuildDeviceClockFlags();
    return true;
}

void IORegistry::registerOwnedHandler(IOHandler* handler) {
    m_ownedHandlers.push_back(handler);
    registerHandler(handler);
}

IORegistry::~IORegistry() {
    for (auto* h : m_ownedHandlers) {
        delete h;
    }
}

bool IORegistry::dispatchRead(IBus* bus, uint32_t addr, uint8_t* val) {
    for (auto* handler : handlersFor(addr)) {
        if (handler->ioRead(bus, addr, val)) {
            return true;
        }
    }
    return false;
}

bool IORegistry::dispatchPeek(IBus* bus, uint32_t addr, uint8_t* val) {
    for (auto* handler : handlersFor(addr)) {
        if (handler->ioPeek(bus, addr, val)) {
            return true;
        }
    }
    return false;
}

bool IORegistry::dispatchWrite(IBus* bus, uint32_t addr, uint8_t val) {
    for (auto* handler : handlersFor(addr)) {
        if (handler->ioWrite(bus, addr, val)) {
            if (addr < 0x10000 && m_watchPage[addr >> 8])
                for (auto& w : m_writeWatches)
                    if (w.first == addr) w.second(val);
            return true;
        }
    }
    return false;
}

void IORegistry::tickAll(uint64_t cycles) {
    for (auto* handler : m_ticked) {
        handler->tick(cycles);
    }
}

void IORegistry::tickAll(uint64_t cpuCycles, uint64_t deviceCycles) {
    // No device cycle (most instructions at 40 MHz): the CPU-clocked only
    if (!deviceCycles) {
        for (auto* handler : m_tickedCpu) handler->tick(cpuCycles);
        return;
    }
    for (size_t i = 0; i < m_ticked.size(); ++i) {
        if (m_tickedIsDevice[i]) {
            if (deviceCycles) m_ticked[i]->tick(deviceCycles);
        } else {
            m_ticked[i]->tick(cpuCycles);
        }
    }
}

void IORegistry::resetAll() {
    for (auto* handler : m_handlers) {
        handler->reset();
    }
}

void IORegistry::enumerate(std::vector<IOHandler*>& list) {
    for (auto* handler : m_handlers) {
        list.push_back(handler);
    }
}

IOHandler* IORegistry::findHandler(const std::string& name) {
    for (auto* handler : m_handlers) {
        if (name == handler->name()) {
            return handler;
        }
    }
    return nullptr;
}

void IORegistry::clear() {
    m_handlers.clear();
    m_isDeviceClocked.clear();
    m_claims.clear();
    m_pages.clear();
    m_unticked.clear();
    m_writeWatches.clear();
    std::fill(std::begin(m_watchPage), std::end(m_watchPage), 0);
    m_ticked.clear();
    m_tickedIsDevice.clear();
    m_tickedCpu.clear();
}

uint32_t IORegistry::lowestHandlerBase() const {
    for (const auto* handler : m_handlers) {
        uint32_t base = handler->baseAddr();
        if (base > 0) return base;
    }
    return UINT32_MAX;
}

IOHandler* IORegistry::mountDisk(int unit, const std::string& path) {
    std::vector<IOHandler*> handlers;
    enumerate(handlers);
    for (IOHandler* h : handlers)
        if (h->mountDisk(unit, path)) return h;
    return nullptr;
}

int IORegistry::defaultDiskUnit() {
    std::vector<IOHandler*> handlers;
    enumerate(handlers);
    int best = -1;
    for (IOHandler* h : handlers) {
        const int u = h->defaultDiskUnit();
        if (u >= 0 && (best < 0 || u < best)) best = u;
    }
    return best;
}

IOHandler* IORegistry::mountDiskDefault(const std::string& path, int* unit) {
    const int def = defaultDiskUnit();
    const int u = def >= 0 ? def : 1;
    if (unit) *unit = u;
    return mountDisk(u, path);
}
