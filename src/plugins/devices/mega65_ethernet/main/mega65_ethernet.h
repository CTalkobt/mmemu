#pragma once
#include "libdevices/main/io_handler.h"
#include "libdevices/main/device_info.h"
#include "user_net.h"
#include <array>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class ISignalLine;

/**
 * The MEGA65's Ethernet controller (mega65-core ethernet.vhdl): a 100 Mbit
 * RMII MAC with four 2 KB receive buffers and one 2 KB transmit buffer. It
 * has no IP layer: ARP, IP, UDP and TCP are the MEGA65 program's own work.
 *
 * Registers $D6E0-$D6EF (MEGA65 and Ethernet I/O personalities):
 *   $D6E0  r: 7 TX idle, 6 RX blocked, 4 remote control (DIP 2), 3 RX data
 *            valid, 2-1 RX bits on the wire, 0 reset
 *          w: bit 0 = 0 holds the controller (and PHY) in reset, bit 1 = 0
 *            the controller only; either resets the RX ring (CPU buffer 0,
 *            Ethernet side buffer 1)
 *   $D6E1  r: 7 RX IRQ enable, 6 TX IRQ enable, 5 RX IRQ, 4 TX IRQ,
 *            3 video stream, 2-1 free RX buffers (3 = 3 or more)
 *          w: 7/6 IRQ enables, 3 stream, 2 bus monitor, 1 rising = take the
 *            next received frame
 *   $D6E2/3  TX size (12 bits); $D6E3 bits 7-4 read 0
 *   $D6E4  r: RX buffer count (4); w: command ($00 stop TX, $01 send,
 *            $10/$11 10/100 Mbit, $DC/$D4 debug stream, $DE/$D0 debug RX,
 *            $F1/$F2 1K/2K stream frames)
 *   $D6E5  0 MAC filter, 1 no CRC check, 3-2 TX phase, 4 accept broadcast,
 *          5 accept multicast, 7-6 RX phase
 *   $D6E6  MIIM register (4-0) and PHY (7-5); a write reads the register
 *   $D6E7/8  MIIM value; writing $D6E8 writes the register
 *   $D6E9-$D6EE  MAC address (debug values with no CRC check)
 *   $D6EF  debug (select by writing; bits 7-6 = 11: preamble length)
 *
 * Buffers: $FFDE800-$FFDEFFF (and $D800-$DFFF in the Ethernet personality)
 * read the CPU's RX buffer and write the TX buffer. A received frame is at
 * +2 with its FCS; +0/+1 is its length (FCS included) with bit 7 of +1 set
 * for a bad CRC, 6 for "to my MAC", 5 broadcast, 4 multicast, 2-0 length
 * bits 10-8; $EA follows the frame.
 *
 * Time runs on the 40.5 MHz clock, converted to the 50 MHz RMII clock: a
 * frame takes its bytes on the wire (4 dibits a byte at 100 Mbit, 40 at 10),
 * the TX side then its inter-packet gap. A frame from the host link waits
 * until the receive side is idle (the VHDL's FSM misses a frame that starts
 * while it still files the last one).
 */
class Mega65Ethernet : public IOHandler {
public:
    static constexpr int      NUM_BUFFERS = 4;
    static constexpr uint32_t BUFFER_SIZE = 2048;
    static constexpr uint32_t PHYS_BUFFER = 0xFFDE800;   ///< 28-bit buffer window
    static constexpr uint8_t  TRAP_ETHERNET = 0x48;      ///< HYPPO's Ethernet remote trap

    Mega65Ethernet();
    ~Mega65Ethernet() override;

    const char* name() const override { return m_name.c_str(); }
    /** $D600: the registry orders handlers by base, and the controller must
     *  answer ahead of the I/O stub ($D600), the SD card ($D680), the colour
     *  RAM and the CIAs (its registers are $D6E0-$D6EF, its buffer window
     *  $D800-$DFFF; the machine registers it before the I/O stub). */
    uint32_t    baseAddr() const override { return 0xD600; }
    uint32_t    addrMask() const override { return 0x0F; }
    void setName(const std::string& n) override { m_name = n; }

    void reset() override;
    bool ioRead (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioPeek (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) override;
    // With nothing pending nothing happens until a register access or a
    // frame from the host, which sync first: the time can wait for them
    // Ticks only while something is under way (#490): a register write, a
    // frame from the host, a TAP/NAT link or etherload ask again (wake())
    void tick(uint64_t) override { if (idle()) setTickNeeded(false); else sync(); }
    void getDeviceInfo(DeviceInfo& out) const override;
    void setIrqLine(ISignalLine* l) override { m_irq = l; updateIrq(); }
    bool deviceCommand(const std::string& verb, const std::vector<std::string>& args,
                       std::string& out) override;

    // ---- wiring ------------------------------------------------------------
    /** The machine's 40.5 MHz clock count. */
    void setClockSource(const uint64_t* clocks) { m_clockSrc = clocks; }
    /** $D6E0-$D6EF answer (MEGA65 or Ethernet personality). */
    void setRegsActive(std::function<bool()> fn) { m_regsActive = std::move(fn); }
    /** $D800-$DFFF are the buffers (Ethernet personality). */
    void setBufferActive(std::function<bool()> fn) { m_bufferActive = std::move(fn); }
    /** A keycode frame's $8000 with etherload enabled: the hypervisor trap. */
    void setHyperruptHandler(std::function<void()> fn) { m_onHyperrupt = std::move(fn); }
    /** A keycode frame's other codes: a PS/2 scan code (bits 7-0, 12 = release). */
    void setScanCodeHandler(std::function<void(uint16_t)> fn) { m_onScanCode = std::move(fn); }

    /** The buffer window: reads the CPU's RX buffer, writes the TX buffer. */
    uint8_t bufferRead(uint16_t offset);
    uint8_t bufferPeek(uint16_t offset) const;
    void    bufferWrite(uint16_t offset, uint8_t v);

    /** DIP switch 2: remote control (keycode frames, beacon, etherload). */
    void setRemoteControl(bool on) { m_remoteControl = on; wake(); }
    bool remoteControl() const { return m_remoteControl; }
    /** The keyboard scanner delivered an ASCII code (iomapper.vhdl: $E0,
     *  SHIFT+£, toggles etherload's enable; it blinks the power LED). */
    void keyTyped(uint8_t ascii);
    bool loadEnabled() const { return m_loadEnable; }

    // ---- the far end -------------------------------------------------------
    /** A frame from the network, without its FCS (the controller sees it
     *  with a good one) unless hasFcs. Queued until the receive side is free. */
    void receiveFrame(const uint8_t* data, size_t len, bool hasFcs = false);
    /** Each frame sent, without its FCS (as a TAP device takes it). */
    void setTransmitHandler(std::function<void(const std::vector<uint8_t>&)> fn) { m_onTransmit = std::move(fn); }
    /** Attach a Linux TAP interface (already created, e.g. by
     *  `ip tuntap add tap0 mode tap user $USER`). */
    bool attachTap(const std::string& ifname, std::string& err);
    /**
     * User-mode networking (UserNet): a NAT router on the cable, no TAP or
     * root needed. DHCP gives 10.0.2.15; 10.0.2.2 is the host.
     */
    bool attachNat(std::string& err);
    /** With NAT: host TCP port -> guest port (host address 127.0.0.1 unless given). */
    bool forwardPort(uint16_t hostPort, uint16_t guestPort, std::string& err, const std::string& hostAddr = "127.0.0.1");
    UserNet* nat() { return m_nat.get(); }
    /** Log every frame both ways to a pcap file. */
    bool openCapture(const std::string& path, std::string& err);
    void detach();
    void closeCapture();
    std::string linkName() const { return m_nat ? "NAT" : m_tapName; }
    /** The PHY's link (BMSR bit 2): up while a link is attached, or as set. */
    void setLinkUp(bool up);
    bool linkUp() const { return m_linkUp; }

    // ---- state (tests, CLI) ------------------------------------------------
    void sync();
    void wake() { setTickNeeded(true); }
    bool idle() const {
        return !m_rxActive && m_rxQueue.empty() && m_tx.state == TxState::Idle && !m_miimBusy
               && !m_txTrigger && !(m_remoteControl && m_loadEnable) && m_tapFd < 0 && !m_nat;
    }
    int  cpuBuffer() const { return m_cpuSide; }
    int  ethBuffer() const { return m_ethSide; }
    int  freeBuffers() const;
    bool txIdle() const { return m_tx.state == TxState::Idle; }

    /**
     * The bus monitor ($D6E1 bit 2, activity_dump): it logs every clock with
     * $D6E1 bit 3, else every instruction, into a 512-entry ring whose
     * frames the VHDL never sends ("elsif false and" in the TX FSM). When
     * the ring nears the end of a frame's half ($xF0 of 256, $x70 of 128
     * with $F1) while the TX FSM is busy, the CPU is arrested until it is
     * idle (cpu_arrest).
     */
    bool monitoring() const { return m_activityDump; }
    /** An instruction that took `clocks` of the 40.5 MHz clock. */
    void logActivity(uint64_t clocks);
    /** Whether the CPU is held now (catches up first). */
    bool cpuArrested();
    uint64_t framesSent() const { return m_framesSent; }
    uint64_t framesReceived() const { return m_framesReceived; }
    uint64_t framesDropped() const { return m_framesDropped; }
    uint16_t phyRegister(int reg) const { return m_phy[reg & 31]; }
    const std::array<uint8_t, 68>& beaconFrame() const { return m_beacon; }

    static uint32_t crc32(const uint8_t* data, size_t len);

    // 50 MHz RMII clocks
    static constexpr uint32_t MIIM_CLOCKS = 69 * 202 + 101;   // a 69-bit MDIO frame at ~250 kHz
    static constexpr uint32_t BEACON_CLOCKS = 50000000;       // a beacon a second

private:
    enum class TxState { Idle, Sending, Gap };
    struct Tx {
        TxState  state = TxState::Idle;
        uint64_t doneAt = 0;    // FCS out: the frame is sent, TX IRQ
        uint64_t idleAt = 0;    // inter-packet gap over
        bool     beacon = false;
        std::vector<uint8_t> frame;   // with FCS
    };
    struct RxFrame {
        std::vector<uint8_t> bytes;   // as on the wire, FCS included
        uint64_t arrival = 0;
    };

    uint64_t now50() const;
    uint32_t dibitClocks() const { return m_mode100 ? 1u : 10u; }
    bool regsActive() const { return !m_regsActive || m_regsActive(); }
    bool bufferActive() const { return m_bufferActive && m_bufferActive(); }
    bool inReset() const { return !m_resetInt || !m_softReset; }
    uint8_t readReg(int reg) const;
    void writeReg(int reg, uint8_t v);
    void updateIrq();
    void ackFrame();
    void startTx(bool beacon, uint64_t at);
    void abortTx();
    uint8_t txStatePos() const;
    void phyDefaults();
    void finishRx(const RxFrame& f, bool blocked);
    void rxKeyInput(const std::vector<uint8_t>& bytes);
    void beaconMacWrite(int index, uint8_t v);
    void pollLink();
    void capture(const std::vector<uint8_t>& frame);
    bool advanceTo(uint64_t t);

    std::string m_name{"Ethernet"};
    const uint64_t* m_clockSrc = nullptr;
    std::function<bool()> m_regsActive, m_bufferActive;
    std::function<void()> m_onHyperrupt;
    std::function<void(uint16_t)> m_onScanCode;
    std::function<void(const std::vector<uint8_t>&)> m_onTransmit;
    ISignalLine* m_irq = nullptr;
    bool m_irqLevel = false;

    // Buffers
    uint8_t m_rxBuf[NUM_BUFFERS][BUFFER_SIZE] = {};
    uint8_t m_txBuf[BUFFER_SIZE] = {};
    int m_cpuSide = 0, m_ethSide = 1;
    uint8_t m_rxRotate = 0;          // rx_rotate_count: frames taken
    bool m_eopToggle = false;        // rxbuffer_end_of_packet_toggle (both debug bits)

    // Registers
    bool m_resetInt = true, m_softReset = true;
    bool m_irqEnRx = false, m_irqEnTx = false, m_irqTx = true;
    bool m_videoStream = false, m_activityDump = false, m_lastRotateBit = false;
    uint16_t m_txSize = 98;
    bool m_macFilter = true, m_noCrc = false, m_acceptBcast = true, m_acceptMcast = true;
    uint8_t m_txPhase = 1, m_rxPhase = 0;
    uint8_t m_miimReg = 0, m_miimPhy = 0;
    uint16_t m_miimWriteValue = 0, m_miimReadValue = 0;
    bool m_miimBusy = false, m_miimWrite = false;
    uint64_t m_miimDoneAt = 0;
    uint8_t m_mac[6] = {0x02, 0x47, 0x53, 0x65, 0x65, 0x65};
    uint8_t m_debugSelect = 0, m_preamble = 29;
    bool m_mode100 = true, m_debugRx = false, m_cpuStream = false, m_frames2k = false;
    // $DE (RXONLYONE): the RX FSM waits for the next frame, records the RX
    // lines for 2048 clocks into the Ethernet side's buffer, then holds
    // until $D0 (DebugRxFrameWait, DebugRxFrame, DebugRxFrameDone)
    enum class DebugRx { Off, Wait, Capture, Done };
    DebugRx m_debugState = DebugRx::Off;
    void captureRx(const RxFrame& f);
    uint64_t wireFree() const;
    uint16_t m_dumpAddr = 0;          // dumpram_waddr (9 bits)
    bool m_arrest = false;            // cpu_arrest_internal
    uint8_t m_txFrameCount = 0;
    // Debug values shown with no CRC check ($D6E9-$D6EC)
    uint8_t m_offsetFail = 0, m_byte100 = 0, m_keyDebug = 0;
    bool m_keycodeToggle = false;

    // The PHY (KSZ8081RNDCA on the MEGA65 board) behind MIIM
    uint16_t m_phy[32] = {};

    // Remote control, etherload
    bool m_remoteControl = false, m_loadEnable = false, m_linkUp = false;
    bool m_txTrigger = false;
    uint64_t m_txStart = 0;
    uint64_t m_beaconLeft = 0;        // eth_beacon_timer_count (50 MHz clocks)
    std::array<uint8_t, 68> m_beacon{};

    // Time (50 MHz clocks)
    uint64_t m_time = 0;
    Tx m_tx;
    std::deque<RxFrame> m_rxQueue;
    bool m_rxActive = false;          // a frame on the wire
    bool m_rxBlocked = false;         // its buffer decision at the start
    bool m_rxMissed = false;          // it began too soon after the last (BadFrame)
    uint64_t m_rxEndAt = 0;           // carrier off
    uint64_t m_rxDoneAt = 0;          // filed, FSM idle again
    RxFrame m_rxCurrent;

    // Statistics
    uint64_t m_framesSent = 0, m_framesReceived = 0, m_framesDropped = 0;

    // Host link
    int m_tapFd = -1;
    std::string m_tapName;
    uint64_t m_nextPoll = 0;
    std::unique_ptr<UserNet> m_nat;
    uint64_t m_nextNatPoll = 0;
    void natDrain();
    FILE* m_pcap = nullptr;
    std::string m_pcapPath;
};
