#include "execution_history.h"

static size_t roundUpPow2(size_t n) {
    size_t p = 16;
    while (p < n) p <<= 1;
    return p;
}

void ExecutionHistory::enable(size_t instrCapacity, size_t writeCapacity, size_t mapCapacity) {
    m_instrs.assign(roundUpPow2(instrCapacity), HistoryInstr{});
    m_writes.assign(roundUpPow2(writeCapacity), HistoryWrite{});
    m_maps.assign(roundUpPow2(mapCapacity), HistoryMapChange{});
    m_instrMask = m_instrs.size() - 1;
    m_writeMask = m_writes.size() - 1;
    m_mapMask = m_maps.size() - 1;
    // Sequence numbers keep rising, so a reader's position stays meaningful;
    // what came before is gone (dropped) once the rings start afresh
    m_instrBase = m_instrSeq;
    m_writeBase = m_writeSeq;
    m_mapBase = m_mapSeq;
    m_pendingInterrupt = 0;
    m_lastValid = false;
    m_enabled = true;
}

void ExecutionHistory::disable() {
    m_enabled = false;
    m_lastValid = false;
    m_pendingInterrupt = 0;
    std::vector<HistoryInstr>().swap(m_instrs);
    std::vector<HistoryWrite>().swap(m_writes);
    std::vector<HistoryMapChange>().swap(m_maps);
    m_instrMask = m_writeMask = m_mapMask = 0;
    m_instrBase = m_instrSeq;
    m_writeBase = m_writeSeq;
    m_mapBase = m_mapSeq;
}

template <typename T>
int ExecutionHistory::spans(const std::vector<T>& ring, uint64_t mask, uint64_t base, uint64_t next,
                            uint64_t fromSeq, HistorySpan<T> out[2], uint64_t* dropped) {
    uint64_t oldest = next > ring.size() ? next - ring.size() : 0;
    if (oldest < base) oldest = base;   // nothing kept from before the last enable()
    uint64_t from = fromSeq;
    uint64_t lost = 0;
    if (from < oldest) { lost = oldest - from; from = oldest; }
    if (dropped) *dropped = lost;
    if (ring.empty() || from >= next) return 0;
    const uint64_t count = next - from;
    const uint64_t start = from & mask;
    const uint64_t first = count < ring.size() - start ? count : ring.size() - start;
    out[0].data = &ring[start];
    out[0].count = (size_t)first;
    out[0].firstSeq = from;
    if (first == count) return 1;
    out[1].data = &ring[0];
    out[1].count = (size_t)(count - first);
    out[1].firstSeq = from + first;
    return 2;
}

int ExecutionHistory::readInstrs(uint64_t fromSeq, uint32_t currentPc, HistorySpan<HistoryInstr> out[2],
                                 uint64_t* dropped) {
    // The newest instruction has run (the CPU is past it): settle its TAKEN
    // from where it went, as the next record would
    if (m_lastValid && m_pendingInterrupt == 0) settleTaken(currentPc);
    return spans(m_instrs, m_instrMask, m_instrBase, m_instrSeq, fromSeq, out, dropped);
}

int ExecutionHistory::readWrites(uint64_t fromSeq, HistorySpan<HistoryWrite> out[2], uint64_t* dropped) {
    return spans(m_writes, m_writeMask, m_writeBase, m_writeSeq, fromSeq, out, dropped);
}

int ExecutionHistory::readMapChanges(uint64_t fromSeq, HistorySpan<HistoryMapChange> out[2], uint64_t* dropped) {
    return spans(m_maps, m_mapMask, m_mapBase, m_mapSeq, fromSeq, out, dropped);
}
