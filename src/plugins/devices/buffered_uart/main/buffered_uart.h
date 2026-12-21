#pragma once
#include "libdevices/main/io_handler.h"
#include <cstdint>
#include <memory>
#include <string>

class SerialEndpoint;

/**
 * MEGA65 buffered UARTs at $D0E0-$D0EF (mega65-core buffereduart.vhdl):
 * eight UARTs, each with a 256-byte RX ring and a 256-byte TX ring (255
 * usable: a ring is full when its write pointer is one behind the read
 * pointer).
 *
 *   $D0E0  bits 0-3 select the UART the other registers show; bit 7 master
 *          IRQ enable, 6 TX low-water IRQ, 5 RX high-water IRQ, 4 loopback
 *          (UART i receives what UART 7-i sends)
 *   $D0E1  status: 7 IRQ, 6 RX empty, 5 TX empty, 4 RX full, 3 TX full;
 *          bits 2-0 IRQ on RX byte / RX high-water / TX low-water (r/w)
 *   $D0E2  the RX byte presented (write: acknowledge it, move on)
 *   $D0E3  write: queue a byte to send (read: the last byte written)
 *   $D0E4-$D0E6  bit-rate divisor (24 bits): a bit lasts divisor+1 clocks
 *   $D0EC-$D0EF  RX write / RX read / TX write / TX read pointers
 * A UART number of 8-15 reads $FF. The VHDL never asserts its IRQ line, so
 * neither does this.
 *
 * Each UART can be wired to a serial endpoint with the CLI's
 * `serial uartN:<spec>` (e.g. `serial uart0:tcp:6400`); nothing is connected
 * by default. Bytes move at the bit rate, ten bits a byte. The UART is ticked
 * with the ~1 MHz phi clock and converts it to the 40.5 MHz clock the bit-rate
 * divisors count.
 */
class BufferedUart : public IOHandler {
public:
    BufferedUart();
    ~BufferedUart() override;

    const char* name() const override { return m_name.c_str(); }
    void setName(const std::string& n) override { m_name = n; }
    uint32_t baseAddr() const override { return 0xD0E0; }
    uint32_t addrMask() const override { return 0x000F; }

    bool ioRead (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) override;
    void reset() override;
    /** Device-clocked: `phiCycles` of the ~1 MHz phi clock. */
    void tick(uint64_t phiCycles) override;
    /** The phi clock tick() counts: 984375 Hz in PAL, 1022727 in NTSC. */
    void setClockHz(uint32_t hz) override {
        if (!hz) return;
        m_phiHz = hz; m_clockAcc = 0;
        m_clocksPerPhi = CPU_CLOCK_HZ / hz; m_clocksPerPhiRem = CPU_CLOCK_HZ % hz;
    }

    static constexpr uint64_t CPU_CLOCK_HZ = 40500000;
    bool attachSerial(const std::string& spec) override;

    /** Wire UART `n` (0-7) to `ep` (nullptr: nothing connected). */
    void setEndpoint(int n, std::shared_ptr<SerialEndpoint> ep);

    static constexpr int NUM_UARTS = 8;

private:
    uint64_t m_phiHz = 984375;
    uint64_t m_clockAcc = 0;   // phi cycles * CPU_CLOCK_HZ, remainder below m_phiHz
    uint64_t m_clocksPerPhi = CPU_CLOCK_HZ / 984375;      // CPU_CLOCK_HZ / m_phiHz
    uint64_t m_clocksPerPhiRem = CPU_CLOCK_HZ % 984375;   // and its remainder
    struct Uart {
        uint8_t  rx[256] = {};
        uint8_t  tx[256] = {};
        uint8_t  rxW = 0, rxR = 0, txW = 0, txR = 0;
        uint8_t  presented = 0xFF;   // rx_data_for_reading
        uint8_t  lastTx = 0xFF;      // last_tx_byte_written
        uint8_t  irqEnables = 0;     // $D0E1 bits 2-0
        uint32_t divisor = 0;
        uint64_t txTimer = 0;        // clocks left on the byte being sent
        bool     txBusy = false;
        uint8_t  txShift = 0;
        uint64_t rxTimer = 0;        // clocks until the line may deliver again
        std::shared_ptr<SerialEndpoint> endpoint;

        bool rxEmpty() const { return rxW == rxR; }
        bool rxFull()  const { return (uint8_t)(rxW + 1) == rxR; }
        bool txEmpty() const { return txW == txR; }
        bool txFull()  const { return (uint8_t)(txW + 1) == txR; }
        uint64_t byteClocks() const { return 10ull * ((uint64_t)divisor + 1); }
    };

    void receive(int i, uint8_t b);
    void select(uint8_t n);

    std::string m_name = "BufferedUART";
    Uart    m_uart[NUM_UARTS];
    uint8_t m_selected = 0;      // 0-15
    uint8_t m_control = 0;       // $D0E0 bits 7-4
    /** Something may need the tick: a byte waiting or being sent, or a far
     *  end. Set by any write or wiring, cleared by a tick that finds none. */
    bool    m_active = true;
    /** Something to do again: take the parked time first (it only moves the
     *  clock remainder), then tick (#490) */
    void markActive() { catchUpTicks(); m_active = true; setTickNeeded(true); }
};
