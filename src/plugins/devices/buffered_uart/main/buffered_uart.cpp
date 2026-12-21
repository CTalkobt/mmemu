#include "buffered_uart.h"
#include "plugins/devices/serial_endpoint/main/serial_endpoint.h"
#include <cstdlib>

BufferedUart::BufferedUart() { reset(); }
BufferedUart::~BufferedUart() = default;

void BufferedUart::reset() {
    for (auto& u : m_uart) {
        auto ep = u.endpoint;   // the wiring survives a reset
        u = Uart();
        u.endpoint = ep;
    }
    m_selected = 0;
    m_clockAcc = 0;
    m_control = 0;
    markActive();
}

void BufferedUart::setEndpoint(int n, std::shared_ptr<SerialEndpoint> ep) {
    if (n >= 0 && n < NUM_UARTS) m_uart[n].endpoint = std::move(ep);
    markActive();
}

bool BufferedUart::attachSerial(const std::string& spec) {
    // Only `uartN:<spec>`: a bare spec is for the machine's other serial port
    // (the SwiftLink's 6551), which the CLI offers it to after this one
    if (spec.size() < 7 || spec.compare(0, 4, "uart") != 0 || spec[5] != ':' ||
        spec[4] < '0' || spec[4] > '7')
        return false;
    auto ep = makeSerialEndpoint(spec.substr(6));
    if (!ep) return false;
    m_uart[spec[4] - '0'].endpoint = std::shared_ptr<SerialEndpoint>(std::move(ep));
    markActive();
    return true;
}

// A byte arrives at UART i: into its RX ring (dropped if full); with the
// ring empty it is presented at once
void BufferedUart::receive(int i, uint8_t b) {
    Uart& u = m_uart[i];
    if (u.rxFull()) return;
    if (u.rxEmpty()) u.presented = b;
    u.rx[u.rxW++] = b;
}

// Selecting another UART presents its next byte (rx_byte_stale)
void BufferedUart::select(uint8_t n) {
    if (n != m_selected && n < NUM_UARTS && !m_uart[n].rxEmpty())
        m_uart[n].presented = m_uart[n].rx[m_uart[n].rxR];
    m_selected = n;
}

bool BufferedUart::ioRead(IBus*, uint32_t addr, uint8_t* val) {
    if ((addr & 0xFFF0) != 0xD0E0) return false;
    uint8_t reg = addr & 0x0F;
    if (reg == 0x0) {
        *val = (uint8_t)(m_control | (m_selected & 0x0F));
        return true;
    }
    if (m_selected >= NUM_UARTS) { *val = 0xFF; return true; }
    const Uart& u = m_uart[m_selected];
    switch (reg) {
        case 0x1:
            *val = (uint8_t)((u.rxEmpty() ? 0x40 : 0) | (u.txEmpty() ? 0x20 : 0) |
                             (u.rxFull() ? 0x10 : 0) | (u.txFull() ? 0x08 : 0) | (u.irqEnables & 0x07));
            return true;
        case 0x2: *val = u.presented; return true;
        case 0x3: *val = u.lastTx; return true;
        case 0x4: *val = (uint8_t)(u.divisor); return true;
        case 0x5: *val = (uint8_t)(u.divisor >> 8); return true;
        case 0x6: *val = (uint8_t)(u.divisor >> 16); return true;
        case 0xC: *val = u.rxW; return true;
        case 0xD: *val = u.rxR; return true;
        case 0xE: *val = u.txW; return true;
        case 0xF: *val = u.txR; return true;
        default:  return false;   // $D0E7-$D0EB: not driven
    }
}

bool BufferedUart::ioWrite(IBus*, uint32_t addr, uint8_t val) {
    if ((addr & 0xFFF0) != 0xD0E0) return false;
    markActive();
    uint8_t reg = addr & 0x0F;
    if (reg == 0x0) {
        m_control = val & 0xF0;
        select(val & 0x0F);
        return true;
    }
    if (m_selected >= NUM_UARTS) return true;
    Uart& u = m_uart[m_selected];
    switch (reg) {
        case 0x1: u.irqEnables = val & 0x07; break;
        case 0x2:
            if (!u.rxEmpty()) {
                u.rxR++;
                if (!u.rxEmpty()) u.presented = u.rx[u.rxR];
            }
            break;
        case 0x3:
            u.lastTx = val;
            if (!u.txFull()) u.tx[u.txW++] = val;
            break;
        case 0x4: u.divisor = (u.divisor & 0xFFFF00u) | val; break;
        case 0x5: u.divisor = (u.divisor & 0xFF00FFu) | ((uint32_t)val << 8); break;
        case 0x6: u.divisor = (u.divisor & 0x00FFFFu) | ((uint32_t)val << 16); break;
        default: break;
    }
    return true;
}

void BufferedUart::tick(uint64_t phiCycles) {
    // Device-clocked: phi cycles (~1 MHz) to the 40.5 MHz clock the bit-rate
    // divisors count, keeping the remainder
    uint64_t cycles = phiCycles * m_clocksPerPhi;
    m_clockAcc += phiCycles * m_clocksPerPhiRem;
    if (m_clockAcc >= m_phiHz) {
        const uint64_t q = m_clockAcc / m_phiHz;
        cycles += q;
        m_clockAcc -= q * m_phiHz;
    }
    if (!m_active) return;
    bool loopback = (m_control & 0x10) != 0;
    bool active = false;
    for (int i = 0; i < NUM_UARTS; i++) {
        Uart& u = m_uart[i];
        if (u.endpoint) u.endpoint->poll();

        // Transmit: one byte at a time off the TX ring, at the bit rate
        uint64_t left = cycles;
        while (left) {
            if (!u.txBusy) {
                if (u.txEmpty()) break;
                u.txShift = u.tx[u.txR++];
                u.txBusy = true;
                u.txTimer = u.byteClocks();
            }
            uint64_t step = left < u.txTimer ? left : u.txTimer;
            u.txTimer -= step;
            left -= step;
            if (u.txTimer == 0) {
                u.txBusy = false;
                if (loopback)        receive(NUM_UARTS - 1 - i, u.txShift);
                else if (u.endpoint) u.endpoint->send(u.txShift);
            }
        }

        // Receive from the far end, no faster than the bit rate
        if (loopback || !u.endpoint) continue;
        u.rxTimer = u.rxTimer > cycles ? u.rxTimer - cycles : 0;
        while (u.rxTimer == 0 && !u.rxFull()) {
            uint8_t b;
            if (!u.endpoint->receive(b)) break;
            receive(i, b);
            u.rxTimer = u.byteClocks();
        }
    }
    for (const Uart& u : m_uart)
        active = active || u.endpoint || u.txBusy || !u.txEmpty();
    m_active = active;
    if (!active) setTickNeeded(false);   // until a write or an endpoint (#490)
}
