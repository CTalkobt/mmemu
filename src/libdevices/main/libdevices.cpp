#include "io_registry.h"
#include "libdevices.h"

IOHandler::~IOHandler() {}

uint64_t IOHandler::ticksOwed() const {
    if (!m_tickParked || !m_tickRegistry) return 0;
    return m_tickRegistry->clockOf(this) - m_tickParkedAt;
}

void IOHandler::catchUpTicks() {
    if (m_tickParked && m_tickRegistry) m_tickRegistry->catchUp(this);
}
