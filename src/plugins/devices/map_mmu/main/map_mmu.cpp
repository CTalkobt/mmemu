#include "map_mmu.h"
#include "libmem/main/sparse_memory_bus.h"
#include "libdebug/main/execution_observer.h"
#include <cstring>
#include "include/util/logging.h"

/** "mapmmu" logger: MAP changes at debug; per-access tracing (map log on/mem) at info. */
static spdlog::logger* mapLog() {
    static auto logger = LogRegistry::instance().getLogger("mapmmu");
    return logger.get();
}

MapMmu::MapMmu(const std::string& name, SparseMemoryBus* physBus)
    : m_name(name), m_physBus(physBus)
{
    m_config.addrBits = 16;
    m_config.dataBits = 8;
    m_config.role = BusRole::DATA;
    m_config.littleEndian = true;
    m_config.addrMask = 0xFFFF;

    std::memset(&m_mapState, 0, sizeof(MapState));
}

MapMmu::~MapMmu() {
}

uint32_t MapMmu::translate(uint32_t vaddr) const {
    vaddr &= 0xFFFF;
    int block = (vaddr >> 13) & 7;  // which 8KB block (0-7)

    if (m_mapState.enables & (1 << block)) {
        uint32_t offset = m_mapState.offsets[block] & 0xFFFFF;  // 20-bit offset
        uint32_t megabyte = (block < 4) ? m_mapState.megabyteLow
                                        : m_mapState.megabyteHigh;

        // HARDWARE-ACCURATE ADDRESSING:
        // VHDL hardware does 12-bit addition on bits 19:8 with NO carry propagation into megabyte field.
        // Bits 19:8 = (offset[19:8] + vaddr[15:8]) with 12-bit wrap (overflow discarded)
        // Bits 7:0 = vaddr[7:0]
        uint32_t sum12bit = (((offset >> 8) & 0xFFF) + ((vaddr >> 8) & 0xFF)) & 0xFFF;
        uint32_t result = megabyte + ((sum12bit << 8) | (vaddr & 0xFF));

        if (m_logTranslations)
            mapLog()->info("MAPPED vaddr=${:04X} (block {}) -> phys=${:07X} (offset=${:05X} mb=${:07X})",
                           vaddr, block, result, offset, megabyte);
        return result;
    }

    if (m_logTranslations)
        mapLog()->info("PASSTHRU vaddr=${:04X} (block {}) (MAP disabled)", vaddr, block);
    return vaddr;  // Passthrough: physical address = virtual address (C64 mode)
}

void MapMmu::resolveFastPage(int page) {
    m_fastResolved[page] = true;
    m_fastPage[page] = nullptr;
    if (!m_fastResolver || m_logMemAccess || m_logTranslations) return;
    const uint32_t base = (uint32_t)page << 8;
    if (m_hyperRam && base + 0xFF >= m_hyperBase && base < m_hyperBase + m_hyperSize &&
        m_hyperActive && m_hyperActive())
        return;
    bool ram = false;
    m_fastPage[page] = m_fastResolver(page, &ram);
    const uint32_t phys = translate(base);
    m_fastChip[page] = m_fastPage[page] && phys < CHIP_RAM_END;
    m_fastPhys[page] = m_fastPage[page] && ram ? phys : NOT_PHYS;
}

uint8_t MapMmu::read8(uint32_t addr) {
    addr &= 0xFFFF;
    if (!m_fastResolved[addr >> 8]) resolveFastPage((int)(addr >> 8));

    // Hypervisor overlay: $8000-$BFFF reads from hypervisor RAM when active
    if (m_hyperRam && addr >= m_hyperBase && addr < m_hyperBase + m_hyperSize &&
        m_hyperActive && m_hyperActive()) {
        uint8_t val = m_hyperRam[addr - m_hyperBase];
        if (m_logMemAccess) mapLog()->info("READ  ${:04X} -> HYPERVISOR ${:02X}", addr, val);
        if (m_readObserver && m_readObserver->readsWanted()) m_readObserver->onMemoryRead(this, addr, val);
        return val;
    }

    // Check I/O hooks first (virtual address space)
    uint8_t ioVal = 0;
    if (m_ioRead && m_ioRead(this, addr, &ioVal)) {
        if (m_logMemAccess) mapLog()->info("READ  ${:04X} -> I/O ${:02X}", addr, ioVal);
        if (m_readObserver && m_readObserver->readsWanted()) m_readObserver->onMemoryRead(this, addr, ioVal);
        return ioVal;
    }

    uint32_t physAddr = translate(addr);
    uint8_t val = m_physBus->read8(physAddr);
    if (m_logMemAccess) mapLog()->info("READ  ${:04X} -> PHYS ${:07X} ${:02X}", addr, physAddr, val);
    if (m_readObserver && m_readObserver->readsWanted()) m_readObserver->onMemoryRead(this, addr, val);
    return val;
}

uint8_t MapMmu::peek8(uint32_t addr) {
    addr &= 0xFFFF;

    // Hypervisor overlay
    if (m_hyperRam && addr >= m_hyperBase && addr < m_hyperBase + m_hyperSize &&
        m_hyperActive && m_hyperActive()) {
        return m_hyperRam[addr - m_hyperBase];
    }

    // Check I/O hooks first (virtual address space), without side effects
    uint8_t ioVal = 0;
    const auto& peekHook = m_ioPeek ? m_ioPeek : m_ioRead;
    if (peekHook && peekHook(this, addr, &ioVal)) {
        return ioVal;
    }

    uint32_t physAddr = translate(addr);
    return m_physBus->peek8(physAddr);
}

void MapMmu::write8(uint32_t addr, uint8_t val) {
    addr &= 0xFFFF;
    // The "before" value is only needed by the observer (undo log) and access
    // logging. It is taken from memory, never through the I/O hooks: an I/O
    // read can have side effects (the F011 data register advances its buffer
    // pointer), so recording it would change what the write does.
    const bool wantBefore = m_observer || m_logMemAccess;
    uint8_t before = 0;

    // Hypervisor overlay: writes to $8000-$BFFF go to hypervisor RAM
    if (m_hyperRam && addr >= m_hyperBase && addr < m_hyperBase + m_hyperSize &&
        m_hyperActive && m_hyperActive()) {
        if (wantBefore) before = m_hyperRam[addr - m_hyperBase];
        m_hyperRam[addr - m_hyperBase] = val;
        if (m_logMemAccess) mapLog()->info("WRITE ${:04X} = ${:02X} (was ${:02X}) -> HYPERVISOR", addr, val, before);
        if (m_observer) m_observer->onMemoryWrite(this, addr, before, val);
        return;
    }

    // Check I/O hooks first (virtual address space)
    if (m_ioWrite && m_ioWrite(this, addr, val)) {
        if (m_logMemAccess) mapLog()->info("WRITE ${:04X} = ${:02X} (was ${:02X}) -> I/O", addr, val, before);
        if (m_observer) m_observer->onMemoryWrite(this, addr, before, val);
        return;
    }

    uint32_t physAddr = translate(addr);
    if (wantBefore) before = m_physBus->peek8(physAddr);
    if (m_logMemAccess)
        mapLog()->info("WRITE ${:04X} = ${:02X} (was ${:02X}) -> PHYS ${:07X}", addr, val, before, physAddr);
    m_physBus->write8(physAddr, val);

    if (m_observer) m_observer->onMemoryWrite(this, addr, before, val);
}

IBus* MapMmu::getPhysBus() const { return m_physBus; }

uint32_t MapMmu::resolvePhysical(uint32_t vaddr) const {
    vaddr &= 0xFFFF;
    // the same order read8() asks: hypervisor overlay, I/O hooks (the bank
    // controller's ROM among them, which steps aside for a MAP'd block), MAP
    if (m_hyperRam && vaddr >= m_hyperBase && vaddr < m_hyperBase + m_hyperSize &&
        m_hyperActive && m_hyperActive())
        return m_hyperPhys + (vaddr - m_hyperBase);
    // ROM banks and MAP blocks are whole pages: one answer a page, kept until
    // invalidateFastPages() (#500)
    const uint32_t gen = m_physGen.load(std::memory_order_relaxed);
    std::atomic<uint64_t>& slot = m_physPage[vaddr >> 8];
    const uint64_t e = slot.load(std::memory_order_relaxed);
    if ((uint32_t)(e >> 32) == gen) return (uint32_t)e + (vaddr & 0xFF);
    const uint32_t base = resolvePhysicalUncached(vaddr & 0xFF00);
    slot.store(((uint64_t)gen << 32) | base, std::memory_order_relaxed);
    return base + (vaddr & 0xFF);
}

uint32_t MapMmu::resolvePhysicalUncached(uint32_t vaddr) const {
    uint32_t phys = 0;
    if (m_romResolver && m_romResolver(vaddr, &phys)) return phys;
    return IMapController::resolvePhysical(vaddr);
}

void MapMmu::setIoHooks(std::function<bool(IBus*, uint32_t, uint8_t*)> readFn,
                        std::function<bool(IBus*, uint32_t, uint8_t)>  writeFn,
                        std::function<bool(IBus*, uint32_t, uint8_t*)> peekFn)
{
    m_ioRead = std::move(readFn);
    m_ioWrite = std::move(writeFn);
    m_ioPeek = std::move(peekFn);
    invalidateFastPages();
}

void MapMmu::setHypervisorOverlay(std::function<bool()> isActive,
                                   uint8_t* ram, uint16_t base, uint32_t size,
                                   uint32_t physBase) {
    m_hyperActive = std::move(isActive);
    m_hyperPhys = physBase;
    m_hyperRam  = ram;
    m_hyperBase = base;
    m_hyperSize = size;
    invalidateFastPages();
}

// The write observer (the debugger) hears of a change before it happens,
// with the map until now (ExecutionObserver::onMapChange)
void MapMmu::noteMapChange(const MapState& next) {
    if (!m_observer) return;
    const MapState& cur = m_mapState;
    bool same = cur.enables == next.enables && cur.megabyteLow == next.megabyteLow &&
                cur.megabyteHigh == next.megabyteHigh;
    for (int i = 0; i < 8 && same; i++) same = cur.offsets[i] == next.offsets[i];
    if (!same) m_observer->onMapChange(this, cur);
}

void MapMmu::setMapState(const MapState& state) {
    noteMapChange(state);
    auto* log = mapLog();
    if (log->should_log(spdlog::level::debug)) {
        log->debug("setMapState: enables=${:02X} mbLow=${:07X} mbHigh=${:07X}",
                   state.enables, state.megabyteLow, state.megabyteHigh);
        for (int i = 0; i < 8; i++)
            if (state.enables & (1 << i)) log->debug("  block {}: offset=${:05X}", i, state.offsets[i]);
    }
    m_mapState = state;
    invalidateFastPages();
}

void MapMmu::reset() {
    clearMapState();
}

void MapMmu::clearMapState() {
    MapState none;
    std::memset(&none, 0, sizeof(MapState));
    noteMapChange(none);
    std::memset(&m_mapState, 0, sizeof(MapState));
    invalidateFastPages();
}

size_t MapMmu::stateSize() const {
    return sizeof(MapState);
}

void MapMmu::saveState(uint8_t *buf) const {
    std::memcpy(buf, &m_mapState, sizeof(MapState));
}

void MapMmu::loadState(const uint8_t *buf) {
    MapState next;
    std::memcpy(&next, buf, sizeof(MapState));
    noteMapChange(next);
    std::memcpy(&m_mapState, buf, sizeof(MapState));
    invalidateFastPages();
}
