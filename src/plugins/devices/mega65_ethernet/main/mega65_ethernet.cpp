#include "mega65_ethernet.h"
#include "libdevices/main/isignal_line.h"
#include "include/util/logging.h"
#include <algorithm>
#include <cerrno>
#include <cstring>

#ifdef __linux__
#include <fcntl.h>
#include <linux/if.h>
#include <linux/if_tun.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

/** "ethernet" logger: frames, traps and link events at debug. */
static spdlog::logger* ethLog() {
    static auto logger = LogRegistry::instance().getLogger("ethernet");
    return logger.get();
}

namespace {
// ethernet.vhdl keyinput_magic: "65GSKEYCODE" at buffer offsets 100-109
const uint8_t KEY_MAGIC[10] = {0x65, 0x47, 0x53, 0x4B, 0x45, 0x59, 0x43, 0x4F, 0x44, 0x45};

// eth_beacon_ram.vhdl: an IPv6 UDP multicast to ff02::1 port 4510 saying
// "mega65"; the source MAC, link-local address and checksum follow the MAC
// registers once they're written
const uint8_t BEACON_INIT[68] = {
    0x33, 0x33, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x86, 0xDD,
    0x60, 0x00, 0x00, 0x00,
    0x00, 0x0E,
    0x11, 0xFF,
    0xFE, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0xFF, 0xFE, 0x00, 0x00, 0x00,
    0xFF, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
    0x11, 0x9E, 0x11, 0x9E,
    0x00, 0x0E,
    0xD5, 0x15,
    0x6D, 0x65, 0x67, 0x61, 0x36, 0x35,
};

// Receive: carrier for the preamble (8 bytes) and the frame, three idle
// readings, then ReceivedFrameWait (21) .. PostRxDelay (16): dibit strobes
constexpr uint32_t RX_PREAMBLE_DIBITS = 32;
constexpr uint32_t RX_CARRIER_OFF     = 3;
constexpr uint32_t RX_FILE_DIBITS     = 21 + 1 + 21 + 1 + 16;
// A frame follows the last one on the wire after the inter-frame gap (96
// bit times), maybe while the FSM still files that one. Back in Idle, it
// needs a dibit there and one in WaitingForPreamble (a 01) to be in
// ReceivingPreamble for the SFD (dibit 31): later than dibit 29 it takes
// frame data for the preamble and rejects the frame (BadFrame)
constexpr uint32_t RX_GAP_DIBITS      = 48;
constexpr uint32_t RX_LAST_IDLE_DIBIT = 29;
constexpr uint32_t MAX_RX_BYTES       = 2038;   // 2048 - 2 length bytes - 8 (the VHDL stops at offset 2040)
constexpr size_t   MAX_RX_QUEUE       = 256;
constexpr uint32_t LINK_POLL_CLOCKS   = 5000;   // 100 us of 50 MHz
constexpr uint32_t NAT_POLL_CLOCKS    = 25000;  // 500 us
}

uint32_t Mega65Ethernet::crc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

Mega65Ethernet::Mega65Ethernet() {
    std::memcpy(m_beacon.data(), BEACON_INIT, sizeof BEACON_INIT);
    phyDefaults();
}

Mega65Ethernet::~Mega65Ethernet() {
    detach();
    closeCapture();
}

void Mega65Ethernet::phyDefaults() {
    // KSZ8081RNA/RND: 100 Mbit full duplex, auto-negotiation done
    std::memset(m_phy, 0, sizeof m_phy);
    m_phy[0x00] = 0x3100;                                  // basic control
    m_phy[0x02] = 0x0022;                                  // PHY identifier
    m_phy[0x03] = 0x1560;
    m_phy[0x04] = 0x01E1;                                  // advertisement
    m_phy[0x1F] = 0x8100;                                  // PHY control 2
    setLinkUp(m_linkUp);
}

void Mega65Ethernet::setLinkUp(bool up) {
    m_linkUp = up;
    // basic status: 100/10 full/half, no preamble needed, extended registers,
    // plus link and auto-negotiation complete while up
    m_phy[0x01] = (uint16_t)(0x7849 | (up ? 0x0024 : 0));
    m_phy[0x05] = up ? 0x45E1 : 0x0000;                    // link partner
    m_phy[0x06] = up ? 0x0001 : 0x0000;
    m_phy[0x1E] = up ? 0x0106 : 0x0000;                    // 100BASE-TX full duplex, link
}

void Mega65Ethernet::reset() {
    wake();
    // The machine's reset holds the TX FSM (reset_50mhz) and clears the
    // etherload enable (iomapper.vhdl); the registers and buffers stay
    sync();
    abortTx();
    m_txTrigger = false;
    m_loadEnable = false;
    updateIrq();
}

uint64_t Mega65Ethernet::now50() const {
    // 50 MHz = 40.5 MHz * 100 / 81
    return m_clockSrc ? (*m_clockSrc * 100u) / 81u : m_time;
}

void Mega65Ethernet::sync() {
    advanceTo(now50());
}

int Mega65Ethernet::freeBuffers() const {
    if (m_ethSide == m_cpuSide) return 0;
    if (m_cpuSide > m_ethSide) return m_cpuSide - m_ethSide;
    return NUM_BUFFERS + m_cpuSide - m_ethSide;
}

void Mega65Ethernet::updateIrq() {
    const bool irqRx = ((m_cpuSide + 1) % NUM_BUFFERS) != m_ethSide;
    const bool level = (m_irqEnRx && irqRx) || (m_irqEnTx && m_irqTx);
    if (level == m_irqLevel) return;
    m_irqLevel = level;
    if (m_irq) m_irq->set(level);
}

// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------

uint64_t Mega65Ethernet::wireFree() const {
    // when the next frame may start: a gap after the last one (if any)
    return m_rxEndAt ? m_rxEndAt + dibitClocks() * RX_GAP_DIBITS : 0;
}

bool Mega65Ethernet::advanceTo(uint64_t t) {
    for (;;) {
        // The next event at or before t
        enum { NONE, RX_START, RX_DONE, TX_DONE, TX_IDLE, MIIM, BEACON, TRIGGER } kind = NONE;
        uint64_t at = UINT64_MAX;
        auto consider = [&](decltype(kind) k, uint64_t when) {
            if (when < m_time) when = m_time;
            if (when <= t && when < at) { at = when; kind = k; }
        };
        if (m_rxActive) consider(RX_DONE, m_rxDoneAt);
        else if (!m_rxQueue.empty())
            consider(RX_START, std::max(m_rxDoneAt, std::max(m_rxQueue.front().arrival, wireFree())));
        if (m_tx.state == TxState::Sending) consider(TX_DONE, m_tx.doneAt);
        if (m_tx.state == TxState::Gap) consider(TX_IDLE, m_tx.idleAt);
        if (m_miimBusy) consider(MIIM, m_miimDoneAt);
        if (m_tx.state == TxState::Idle && !inReset()) {
            if (m_txTrigger) consider(TRIGGER, m_time);
            else if (m_remoteControl && m_loadEnable) consider(BEACON, m_time + m_beaconLeft);
        }
        if (kind == NONE) break;

        // The beacon timer counts while enabled and no beacon is going out
        if (m_remoteControl && m_loadEnable && !(m_tx.beacon && m_tx.state != TxState::Idle)) {
            const uint64_t dt = at - m_time;
            m_beaconLeft = dt >= m_beaconLeft ? 0 : m_beaconLeft - dt;
        }
        m_time = at;

        switch (kind) {
        case RX_START: {
            m_rxCurrent = std::move(m_rxQueue.front());
            m_rxQueue.pop_front();
            const uint64_t d = dibitClocks();
            const uint64_t len = m_rxCurrent.bytes.size();
            // On the wire since `start`, which may be before the FSM came back
            const uint64_t start = std::max(m_rxCurrent.arrival, wireFree());
            m_rxEndAt = start + d * (RX_PREAMBLE_DIBITS + 4 * len);
            if (!m_resetInt || (m_debugRx && m_debugState != DebugRx::Wait)) {
                ++m_framesDropped;                    // PHY held in reset / a capture done
                break;
            }
            if (m_debugState == DebugRx::Wait) {      // raw capture: 2048 clocks from carrier
                m_debugState = DebugRx::Capture;
                m_rxDoneAt = m_time + BUFFER_SIZE;
                m_rxActive = true;
                m_rxMissed = false;
                break;
            }
            // Only decided at the start (eth_rx_blocked_50mhz)
            m_rxBlocked = (m_ethSide == m_cpuSide);
            m_rxMissed = m_time > start + d * RX_LAST_IDLE_DIBIT;
            // a missed frame: BadFrame till the carrier goes
            m_rxDoneAt = m_rxMissed ? m_rxEndAt : m_rxEndAt + d * (RX_CARRIER_OFF + RX_FILE_DIBITS);
            m_rxActive = true;
            break;
        }
        case RX_DONE:
            m_rxActive = false;
            if (m_debugState == DebugRx::Capture) {
                captureRx(m_rxCurrent);
                m_debugState = m_debugRx ? DebugRx::Done : DebugRx::Off;
                m_rxCurrent.bytes.clear();
                break;
            }
            if (m_rxMissed) {
                ++m_framesDropped;
                ethLog()->debug("RX {} bytes missed: the FSM was still filing the last frame",
                                m_rxCurrent.bytes.size());
            } else {
                finishRx(m_rxCurrent, m_rxBlocked);
            }
            if (m_debugRx) m_debugState = DebugRx::Wait;     // back to Idle, then waiting
            m_rxCurrent.bytes.clear();
            break;
        case TX_DONE:
            m_tx.state = TxState::Gap;
            m_irqTx = true;                           // eth_tx_toggle: frame out
            ++m_framesSent;
            {
                std::vector<uint8_t> f(m_tx.frame.begin(), m_tx.frame.end() - 4);
                ethLog()->debug("TX {} bytes{}", f.size(), m_tx.beacon ? " (beacon)" : "");
                capture(f);
                if (m_onTransmit) m_onTransmit(f);
                if (m_nat) m_nat->guestFrame(f.data(), f.size(), m_time / 50);   // (replies wait for natDrain)
#ifdef __linux__
                if (m_tapFd >= 0 && ::write(m_tapFd, f.data(), f.size()) < 0)
                    ethLog()->debug("TAP write: {}", std::strerror(errno));
#endif
            }
            updateIrq();
            break;
        case TX_IDLE:
            m_tx.state = TxState::Idle;
            if (m_tx.beacon) m_beaconLeft = BEACON_CLOCKS;
            m_tx.beacon = false;
            break;
        case MIIM: {
            m_miimBusy = false;
            const bool responds = m_miimPhy <= 1;     // its strapped address and broadcast 0
            if (m_miimWrite) {
                // The value is driven on MDIO, and shifted back in as read
                m_miimReadValue = m_miimWriteValue;
                if (responds) {
                    if (m_miimReg == 0x00) {
                        if (m_miimWriteValue & 0x8000) phyDefaults();
                        else m_phy[0] = m_miimWriteValue & 0x7FFF;
                    } else if (m_miimReg != 0x01 && m_miimReg != 0x02 && m_miimReg != 0x03
                               && m_miimReg != 0x05 && m_miimReg != 0x06) {
                        m_phy[m_miimReg] = m_miimWriteValue;
                    }
                }
            } else {
                m_miimReadValue = responds ? m_phy[m_miimReg] : 0xFFFF;   // MDIO pulled up
            }
            break;
        }
        case TRIGGER:
            m_txTrigger = false;
            startTx(false, m_time);
            break;
        case BEACON:
            startTx(true, m_time);
            break;
        default:
            break;
        }
    }
    if (t > m_time) {
        if (m_remoteControl && m_loadEnable && !(m_tx.beacon && m_tx.state != TxState::Idle)) {
            const uint64_t dt = t - m_time;
            m_beaconLeft = dt >= m_beaconLeft ? 0 : m_beaconLeft - dt;
        }
        m_time = t;
    }
    if (m_tapFd >= 0 && m_time >= m_nextPoll) {
        m_nextPoll = m_time + LINK_POLL_CLOCKS;
        pollLink();
    }
    if (m_nat) {
        if (m_time >= m_nextNatPoll) {
            m_nextNatPoll = m_time + NAT_POLL_CLOCKS;
            m_nat->poll(m_time / 50);
        }
        natDrain();
    }
    return true;
}

// ---------------------------------------------------------------------------
// Transmit
// ---------------------------------------------------------------------------

void Mega65Ethernet::startTx(bool beacon, uint64_t at) {
    std::vector<uint8_t>& f = m_tx.frame;
    f.clear();
    if (beacon) {
        // 69 bytes: the beacon RAM, then its out-of-range read ($42)
        f.assign(m_beacon.begin(), m_beacon.end());
        f.push_back(0x42);
    } else {
        // eth_tx_size bytes, padded to 60. The byte at the size is still
        // fetched from the buffer before the padding starts (eth_tx_padding
        // is set as that byte is loaded); the rest are zeros. A size of 0
        // never meets the padding check: 60 bytes of buffer.
        const uint32_t size = m_txSize;
        const uint32_t padded = size < 60 ? 60 : size;
        f.resize(padded);
        for (uint32_t i = 0; i < padded; ++i)
            f[i] = (size == 0 || i <= size) ? m_txBuf[i & (BUFFER_SIZE - 1)] : 0;
    }
    const uint32_t crc = crc32(f.data(), f.size());
    for (int i = 0; i < 4; ++i) f.push_back((uint8_t)(crc >> (8 * i)));

    const uint64_t d = dibitClocks();
    const uint64_t n = f.size() - 4;
    m_tx.beacon = beacon;
    m_tx.state  = TxState::Sending;
    m_txStart   = at;
    ++m_txFrameCount;
    // Idle, WaitBeforeTX, the preamble (length + 1), the bytes, the FCS (16)
    // and its last step; then SentFrame until the trigger drops, IdleWait and
    // the inter-packet gap (51)
    m_tx.doneAt = at + d * (2 + (uint64_t)m_preamble + 1 + 4 * n + 17);
    m_tx.idleAt = m_tx.doneAt + d * (2 + 1 + 51);
}

void Mega65Ethernet::abortTx() {
    if (m_tx.state == TxState::Idle) return;
    m_tx.state = TxState::Idle;
    m_tx.beacon = false;
}

uint8_t Mega65Ethernet::txStatePos() const {
    // ethernet_state'pos: Idle 0, IdleWait 13, InterPacketGap 14,
    // WaitBeforeTX 15, SendingPreamble 16, SendingFrame 17, SendFCS 18,
    // SentFrame 19
    if (m_tx.state == TxState::Idle) return 0;
    const uint64_t d = dibitClocks();
    if (m_tx.state == TxState::Gap) {
        const uint64_t since = (m_time - m_tx.doneAt) / d;
        return since < 2 ? 19 : since < 3 ? 13 : 14;
    }
    const uint64_t step = (m_time - m_txStart) / d;
    const uint64_t pre = 2 + (uint64_t)m_preamble + 1;
    const uint64_t frameEnd = pre + 4 * (m_tx.frame.size() - 4);
    if (step < 1) return 0;
    if (step < 2) return 15;
    if (step < pre) return 16;
    if (step < frameEnd) return 17;
    return 18;
}

// ---------------------------------------------------------------------------
// Receive
// ---------------------------------------------------------------------------

void Mega65Ethernet::receiveFrame(const uint8_t* data, size_t len, bool hasFcs) {
    wake();
    sync();
    if (m_rxQueue.size() >= MAX_RX_QUEUE) { ++m_framesDropped; return; }
    RxFrame f;
    f.bytes.assign(data, data + len);
    if (!hasFcs) {
        capture(f.bytes);
        const uint32_t crc = crc32(data, len);
        for (int i = 0; i < 4; ++i) f.bytes.push_back((uint8_t)(crc >> (8 * i)));
    } else if (len >= 4) {
        capture(std::vector<uint8_t>(data, data + len - 4));
    }
    f.arrival = m_time;
    m_rxQueue.push_back(std::move(f));
}

void Mega65Ethernet::finishRx(const RxFrame& f, bool blocked) {
    const std::vector<uint8_t>& b = f.bytes;
    const uint32_t len = (uint32_t)std::min<size_t>(b.size(), MAX_RX_BYTES);

    // Address checks on the first six bytes (shorter frames fail them)
    bool forMe = b.size() >= 6, bcast = b.size() >= 6;
    const bool mcast = !b.empty() && (b[0] & 1);
    for (size_t i = 0; i < 6 && i < b.size(); ++i) {
        if (b[i] != m_mac[i]) forMe = false;
        if (b[i] != 0xFF) bcast = false;
    }
    bool crcOk = false;
    if (b.size() >= 4 && b.size() <= MAX_RX_BYTES) {
        const size_t n = b.size() - 4;
        const uint32_t got = b[n] | (b[n + 1] << 8) | (b[n + 2] << 16) | ((uint32_t)b[n + 3] << 24);
        crcOk = crc32(b.data(), n) == got;
    }

    rxKeyInput(b);

    // Filed into the Ethernet side's buffer whatever the filter decides,
    // unless the ring was full when the frame began
    if (!blocked && m_ethSide != m_cpuSide) {
        uint8_t* buf = m_rxBuf[m_ethSide];
        for (uint32_t i = 0; i < len; ++i) buf[2 + i] = b[i];
        buf[2 + len] = 0xEA;
        buf[0] = (uint8_t)len;
        buf[1] = (uint8_t)((crcOk ? 0 : 0x80) | (forMe ? 0x40 : 0) | (bcast ? 0x20 : 0)
                           | (mcast ? 0x10 : 0) | ((len >> 8) & 0x07));
    }
    const bool accepted = (crcOk || m_noCrc)
        && ((mcast && m_acceptMcast) || (bcast && m_acceptBcast) || forMe || !m_macFilter);
    if (accepted && !blocked) {
        m_ethSide = (m_ethSide + 1) % NUM_BUFFERS;
        m_eopToggle = !m_eopToggle;
        ++m_framesReceived;
        ethLog()->debug("RX {} bytes into buffer, {} free", len, freeBuffers());
    } else {
        ++m_framesDropped;
        ethLog()->debug("RX {} bytes dropped ({})", len,
                        blocked ? "no free buffer" : !(crcOk || m_noCrc) ? "bad CRC" : "filtered");
    }
    updateIrq();
}

void Mega65Ethernet::logActivity(uint64_t clocks) {
    if (!m_activityDump) return;
    const uint64_t n = m_videoStream ? clocks : 1;
    if (n == 0) return;
    const uint32_t ring = m_frames2k ? 256 : 128, point = ring - 16;
    const uint32_t old = m_dumpAddr % ring;
    if ((point + ring - old) % ring < n && !m_arrest) {
        sync();
        if (!txIdle()) m_arrest = true;
    }
    m_dumpAddr = (uint16_t)((m_dumpAddr + n) & 0x1FF);
}

bool Mega65Ethernet::cpuArrested() {
    if (!m_arrest) return false;
    sync();
    if (txIdle() || !m_activityDump) m_arrest = false;
    return m_arrest;
}

void Mega65Ethernet::captureRx(const RxFrame& f) {
    // ethernet.vhdl DebugRxFrame: a byte a 50 MHz clock from the clock the
    // carrier shows, buffer offsets 0-2047 (the length bytes too): the RX
    // pair sampled four times at 200 MHz, newest in bits 7..6. The PHY's
    // dibits are steady across a clock, so each byte is one dibit four
    // times ($00, $55, $AA, $FF): the preamble's 01s, the SFD's 11, then the
    // frame (FCS included) low dibit first, then 00 once the carrier is gone
    std::vector<uint8_t> dibits;
    dibits.reserve(RX_PREAMBLE_DIBITS + 4 * f.bytes.size());
    for (uint32_t i = 0; i + 1 < RX_PREAMBLE_DIBITS; ++i) dibits.push_back(1);
    dibits.push_back(3);
    for (uint8_t b : f.bytes)
        for (int k = 0; k < 8; k += 2) dibits.push_back((uint8_t)((b >> k) & 3));
    const uint32_t d = dibitClocks();
    uint8_t* buf = m_rxBuf[m_ethSide];
    for (uint32_t i = 0; i < BUFFER_SIZE; ++i) {
        const size_t n = i / d;
        buf[i] = (uint8_t)((n < dibits.size() ? dibits[n] : 0) * 0x55);
    }
    // rxbuffer_end_of_packet_toggle: the buffer counts as received
    if (m_ethSide != m_cpuSide) {
        m_ethSide = (m_ethSide + 1) % NUM_BUFFERS;
        m_eopToggle = !m_eopToggle;
        ++m_framesReceived;
    }
    ethLog()->debug("RX raw capture of {} bytes", f.bytes.size());
    updateIrq();
}

void Mega65Ethernet::rxKeyInput(const std::vector<uint8_t>& b) {
    // ethernet.vhdl: "65GSKEYCODE" at buffer offsets 100-109 (frame bytes
    // 98-107), the keycode at 110/111, taken with remote control (DIP 2) or
    // the video stream on and the bus monitor off. Checked during reception,
    // whatever the buffers, filter or CRC.
    bool keyInput = true;
    for (uint32_t off = 100; off <= 111 && off - 2 < b.size(); ++off) {
        const uint8_t v = b[off - 2];
        if (off == 101) m_keyDebug = (uint8_t)((m_keyDebug & ~0x08) | (keyInput ? 0x08 : 0));
        if (off == 102) m_keyDebug = (uint8_t)((m_keyDebug & ~0x10) | (keyInput ? 0x10 : 0));
        if (off == 103) m_keyDebug = (uint8_t)((m_keyDebug & ~0x20) | (keyInput ? 0x20 : 0));
        if (off == 110) m_keyDebug = (uint8_t)((m_keyDebug & ~0x80) | (keyInput ? 0x80 : 0));
        if (off == 111) {
            m_byte100 = v;
            m_keyDebug = (uint8_t)((m_keyDebug & 0xB8) | (m_remoteControl ? 0x04 : 0)
                                   | (keyInput ? 0x02 : 0) | (m_videoStream ? 0x01 : 0)
                                   | (m_keycodeToggle ? 0x40 : 0));
        }
        if (off < 110 && v != KEY_MAGIC[off - 100]) {
            keyInput = false;
            m_offsetFail = (uint8_t)off;
        }
    }
    if (b.size() < 110 || !keyInput) return;
    if (!((m_videoStream && !m_activityDump) || m_remoteControl)) return;
    const uint16_t code = (uint16_t)(b[108] | (b[109] << 8));
    m_keycodeToggle = !m_keycodeToggle;
    // ps2_to_matrix.vhdl: $8000 is the Ethernet hyperrupt, which gs4510.vhdl
    // masks with the etherload enable; anything else is a PS/2 scan code
    if (code == 0x8000) {
        ethLog()->debug("keycode frame: hyperrupt{}", m_loadEnable ? "" : " (etherload not enabled)");
        if (m_loadEnable && m_onHyperrupt) m_onHyperrupt();
    } else if (m_onScanCode) {
        m_onScanCode(code);
    }
}

void Mega65Ethernet::ackFrame() {
    // $D6E1 bit 1 rising: the CPU moves to the next filled buffer, if any
    ++m_rxRotate;
    const int next = (m_cpuSide + 1) % NUM_BUFFERS;
    if (next != m_ethSide) m_cpuSide = next;
    updateIrq();
}

// ---------------------------------------------------------------------------
// Etherload enable, beacon
// ---------------------------------------------------------------------------

void Mega65Ethernet::keyTyped(uint8_t ascii) {
    wake();
    if (ascii != 0xE0) return;
    sync();
    m_loadEnable = !m_loadEnable;
    ethLog()->debug("etherload {}", m_loadEnable ? "enabled" : "disabled");
}

void Mega65Ethernet::beaconMacWrite(int index, uint8_t v) {
    // eth_beacon_ram.vhdl: the source MAC at 6-11, the EUI-64 link-local
    // address at 30-37 (first byte's bit 1 flipped, ff:fe in the middle) and
    // the UDP checksum at 60/61, adjusted from $D515 for the MAC's words
    m_beacon[6 + index] = v;
    const uint8_t* m = m_mac;
    m_beacon[30] = m[0] ^ 0x02;
    m_beacon[31] = m[1];
    m_beacon[32] = m[2];
    m_beacon[35] = m[3];
    m_beacon[36] = m[4];
    m_beacon[37] = m[5];
    uint32_t sum = (uint32_t)(((m[0] << 8) | m[1]) ^ 0x0200) + (uint32_t)((m[2] << 8) | m[3])
                 + (uint32_t)((m[4] << 8) | m[5]);
    sum = (sum & 0xFFFF) + (sum >> 16);
    uint32_t c = (54549u - sum) & 0x3FFFF;
    uint16_t chk;
    if ((c & 0xFFFF) == 0) chk = 0xFFFF;
    else chk = (uint16_t)((c & 0xFFFF) - ((c >> 16) & 1));
    m_beacon[60] = (uint8_t)(chk >> 8);
    m_beacon[61] = (uint8_t)chk;
}

// ---------------------------------------------------------------------------
// Registers
// ---------------------------------------------------------------------------

uint8_t Mega65Ethernet::readReg(int reg) const {
    switch (reg) {
    case 0x0: {
        const bool rxdv = m_rxActive && m_time < m_rxEndAt;
        return (uint8_t)((m_tx.state == TxState::Idle ? 0x80 : 0) | (m_ethSide == m_cpuSide ? 0x40 : 0)
                         | (m_remoteControl ? 0x10 : 0) | (rxdv ? 0x08 : 0) | (m_resetInt ? 0x01 : 0));
    }
    case 0x1: {
        const bool irqRx = ((m_cpuSide + 1) % NUM_BUFFERS) != m_ethSide;
        const int nfree = std::min(freeBuffers(), 3);
        return (uint8_t)((m_irqEnRx ? 0x80 : 0) | (m_irqEnTx ? 0x40 : 0) | (irqRx ? 0x20 : 0)
                         | (m_irqTx ? 0x10 : 0) | (m_videoStream ? 0x08 : 0) | (nfree << 1));
    }
    case 0x2: return (uint8_t)m_txSize;
    case 0x3: return (uint8_t)((m_txSize >> 8) & 0x0F);       // buffer in-use bits never set
    case 0x4: return NUM_BUFFERS;
    case 0x5:
        return (uint8_t)((m_macFilter ? 0x01 : 0) | (m_noCrc ? 0x02 : 0) | ((m_txPhase & 3) << 2)
                         | (m_acceptBcast ? 0x10 : 0) | (m_acceptMcast ? 0x20 : 0) | ((m_rxPhase & 3) << 6));
    case 0x6: return (uint8_t)((m_miimReg & 0x1F) | ((m_miimPhy & 7) << 5));
    case 0x7: return (uint8_t)m_miimReadValue;
    case 0x8: return (uint8_t)(m_miimReadValue >> 8);
    case 0x9: return m_noCrc ? m_offsetFail : m_mac[0];
    case 0xA: return m_noCrc ? m_byte100 : m_mac[1];
    case 0xB: return m_noCrc ? m_keyDebug : m_mac[2];
    case 0xC: return m_noCrc ? (uint8_t)(m_cpuSide | (m_remoteControl ? 0x80 : 0)) : m_mac[3];
    case 0xD: return m_mac[4];
    case 0xE: return m_noCrc ? (uint8_t)m_ethSide : m_mac[5];
    case 0xF:
        switch (m_debugSelect) {
        case 0x00:
            return (uint8_t)((m_cpuSide & 3) | ((m_ethSide & 3) << 2) | ((m_rxRotate & 3) << 4)
                             | (m_eopToggle ? 0xC0 : 0));
        case 0x01: return txStatePos();
        case 0x02: return m_txFrameCount;
        default:   return 0xFF;
        }
    }
    return 0xFF;
}

void Mega65Ethernet::writeReg(int reg, uint8_t v) {
    switch (reg) {
    case 0x0: {
        const bool wasPhyReset = !m_resetInt;
        m_resetInt  = v & 0x01;
        m_softReset = v & 0x02;
        if (!m_resetInt || !m_softReset) {
            // RX ring back to the start: CPU on buffer 0, Ethernet side on 1
            m_ethSide = 1;
            m_cpuSide = 0;
            abortTx();
        }
        if (!m_resetInt && !wasPhyReset) {
            m_miimBusy = false;
            phyDefaults();
        }
        updateIrq();
        break;
    }
    case 0x1: {
        m_irqEnRx = v & 0x80;
        m_irqEnTx = v & 0x40;
        m_videoStream = v & 0x08;
        m_activityDump = v & 0x04;
        const bool rot = v & 0x02;
        if (rot && !m_lastRotateBit) ackFrame();
        m_lastRotateBit = rot;
        updateIrq();
        break;
    }
    case 0x2: m_txSize = (uint16_t)((m_txSize & 0xF00) | v); break;
    case 0x3: m_txSize = (uint16_t)((m_txSize & 0x0FF) | ((v & 0x0F) << 8)); break;
    case 0x4:
        switch (v) {
        case 0x00: if (m_tx.state == TxState::Idle) m_txTrigger = false; break;
        case 0x01:
            // A trigger while a frame is going out is cleared when it's done
            if (m_tx.state == TxState::Idle) m_txTrigger = true;
            m_irqTx = false;
            updateIrq();
            break;
        case 0x10: m_mode100 = false; break;
        case 0x11: m_mode100 = true; break;
        case 0xDC: m_cpuStream = true; break;
        case 0xD4: m_cpuStream = false; break;
        case 0xDE:
            m_debugRx = true;
            if (!m_rxActive && m_debugState == DebugRx::Off) m_debugState = DebugRx::Wait;
            wake();
            break;
        case 0xD0:
            m_debugRx = false;
            if (m_debugState == DebugRx::Wait || m_debugState == DebugRx::Done) m_debugState = DebugRx::Off;
            break;
        case 0xF1: m_frames2k = false; break;
        case 0xF2: m_frames2k = true; break;
        default: break;
        }
        break;
    case 0x5:
        m_macFilter   = v & 0x01;
        m_noCrc       = v & 0x02;
        m_txPhase     = (v >> 2) & 3;
        m_acceptBcast = v & 0x10;
        m_acceptMcast = v & 0x20;
        m_rxPhase     = (v >> 6) & 3;
        break;
    case 0x6:
        m_miimReg = v & 0x1F;
        m_miimPhy = (v >> 5) & 7;
        m_miimWrite = false;
        m_miimBusy = true;
        m_miimDoneAt = m_time + MIIM_CLOCKS;
        break;
    case 0x7: m_miimWriteValue = (uint16_t)((m_miimWriteValue & 0xFF00) | v); break;
    case 0x8:
        m_miimWriteValue = (uint16_t)((m_miimWriteValue & 0x00FF) | (v << 8));
        m_miimWrite = true;
        m_miimBusy = true;
        m_miimDoneAt = m_time + MIIM_CLOCKS;
        break;
    case 0x9: case 0xA: case 0xB: case 0xC: case 0xD: case 0xE:
        m_mac[reg - 9] = v;
        beaconMacWrite(reg - 9, v);
        break;
    case 0xF:
        if ((v & 0xC0) == 0xC0) m_preamble = v & 0x3F;
        else m_debugSelect = v;
        break;
    }
}

bool Mega65Ethernet::ioRead(IBus*, uint32_t addr, uint8_t* val) {
    addr &= 0xFFFF;
    if (addr >= 0xD6E0 && addr <= 0xD6EF) {
        if (!regsActive()) return false;
        sync();
        *val = readReg((int)(addr & 0x0F));
        return true;
    }
    if (addr >= 0xD800 && addr <= 0xDFFF && bufferActive()) {
        *val = bufferRead((uint16_t)(addr & 0x7FF));
        return true;
    }
    return false;
}

bool Mega65Ethernet::ioPeek(IBus*, uint32_t addr, uint8_t* val) {
    addr &= 0xFFFF;
    if (addr >= 0xD6E0 && addr <= 0xD6EF) {
        if (!regsActive()) return false;
        *val = readReg((int)(addr & 0x0F));
        return true;
    }
    if (addr >= 0xD800 && addr <= 0xDFFF && bufferActive()) {
        *val = bufferPeek((uint16_t)(addr & 0x7FF));
        return true;
    }
    return false;
}

bool Mega65Ethernet::ioWrite(IBus*, uint32_t addr, uint8_t val) {
    addr &= 0xFFFF;
    if (addr >= 0xD6E0 && addr <= 0xD6EF) {
        if (!regsActive()) return false;
        wake();
        sync();
        writeReg((int)(addr & 0x0F), val);
        sync();                                   // a send starts now
        return true;
    }
    if (addr >= 0xD800 && addr <= 0xDFFF && bufferActive()) {
        bufferWrite((uint16_t)(addr & 0x7FF), val);
        return true;
    }
    return false;
}

uint8_t Mega65Ethernet::bufferRead(uint16_t offset) {
    sync();
    return bufferPeek(offset);
}

uint8_t Mega65Ethernet::bufferPeek(uint16_t offset) const {
    return m_rxBuf[m_cpuSide][offset & (BUFFER_SIZE - 1)];
}

void Mega65Ethernet::bufferWrite(uint16_t offset, uint8_t v) {
    m_txBuf[offset & (BUFFER_SIZE - 1)] = v;
}

// ---------------------------------------------------------------------------
// Host link: TAP, pcap
// ---------------------------------------------------------------------------

bool Mega65Ethernet::attachTap(const std::string& ifname, std::string& err) {
    wake();
#ifdef __linux__
    detach();
    int fd = ::open("/dev/net/tun", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) { err = std::string("/dev/net/tun: ") + std::strerror(errno); return false; }
    struct ifreq ifr;
    std::memset(&ifr, 0, sizeof ifr);
    ifr.ifr_flags = IFF_TAP | IFF_NO_PI;
    std::strncpy(ifr.ifr_name, ifname.c_str(), IFNAMSIZ - 1);
    if (::ioctl(fd, TUNSETIFF, &ifr) < 0) {
        err = "TAP " + ifname + ": " + std::strerror(errno)
            + " (create it first: sudo ip tuntap add " + ifname + " mode tap user $USER; sudo ip link set "
            + ifname + " up)";
        ::close(fd);
        return false;
    }
    m_tapFd = fd;
    m_tapName = ifr.ifr_name;
    setLinkUp(true);
    ethLog()->info("Ethernet attached to TAP {}", m_tapName);
    return true;
#else
    (void)ifname;
    err = "TAP interfaces need Linux";
    return false;
#endif
}

void Mega65Ethernet::detach() {
#ifdef __linux__
    if (m_tapFd >= 0) ::close(m_tapFd);
#endif
    m_tapFd = -1;
    if (!m_tapName.empty() || m_nat) setLinkUp(false);
    m_tapName.clear();
    m_nat.reset();
}

bool Mega65Ethernet::attachNat(std::string& err) {
    wake();
    (void)err;
    detach();
    m_nat = std::make_unique<UserNet>();
    setLinkUp(true);
    ethLog()->info("Ethernet attached to user-mode NAT (10.0.2.0/24)");
    return true;
}

bool Mega65Ethernet::forwardPort(uint16_t hostPort, uint16_t guestPort, std::string& err, const std::string& hostAddr) {
    if (!m_nat) { err = "port forwarding needs NAT (ethernet nat)"; return false; }
    return m_nat->addForward(hostPort, guestPort, err, hostAddr);
}

// The router's frames for the guest, queued while the event loop ran
void Mega65Ethernet::natDrain() {
    if (!m_nat) return;
    for (const auto& f : m_nat->takeFrames()) receiveFrame(f.data(), f.size());
}

void Mega65Ethernet::pollLink() {
#ifdef __linux__
    uint8_t buf[2048];
    for (int i = 0; i < 16 && m_tapFd >= 0; ++i) {
        const ssize_t n = ::read(m_tapFd, buf, sizeof buf);
        if (n <= 0) break;
        receiveFrame(buf, (size_t)n);
    }
#endif
}

bool Mega65Ethernet::openCapture(const std::string& path, std::string& err) {
    closeCapture();
    m_pcap = std::fopen(path.c_str(), "wb");
    if (!m_pcap) { err = path + ": " + std::strerror(errno); return false; }
    // pcap: magic, 2.4, GMT offset, accuracy, snap length, Ethernet
    const uint32_t hdr[6] = {0xA1B2C3D4u, 0x00040002u, 0, 0, 65535, 1};
    std::fwrite(hdr, sizeof hdr, 1, m_pcap);
    m_pcapPath = path;
    return true;
}

void Mega65Ethernet::closeCapture() {
    if (m_pcap) std::fclose(m_pcap);
    m_pcap = nullptr;
    m_pcapPath.clear();
}

void Mega65Ethernet::capture(const std::vector<uint8_t>& frame) {
    if (!m_pcap) return;
    // Time stamps in emulated time
    const uint64_t us = m_time / 50;
    const uint32_t rec[4] = {(uint32_t)(us / 1000000), (uint32_t)(us % 1000000),
                             (uint32_t)frame.size(), (uint32_t)frame.size()};
    std::fwrite(rec, sizeof rec, 1, m_pcap);
    std::fwrite(frame.data(), 1, frame.size(), m_pcap);
    std::fflush(m_pcap);
}

// ---------------------------------------------------------------------------
// CLI, device info
// ---------------------------------------------------------------------------

bool Mega65Ethernet::deviceCommand(const std::string& verb, const std::vector<std::string>& args,
                                   std::string& out) {
    if (verb != "ethernet") return false;
    std::string err;
    const std::string sub = args.empty() ? "" : args[0];
    if (sub == "tap") {
        const std::string ifn = args.size() > 1 ? args[1] : "tap0";
        out = attachTap(ifn, err) ? "Ethernet: TAP " + m_tapName + "\n" : "Error: " + err + "\n";
    } else if (sub == "nat") {
        out = attachNat(err) ? "Ethernet: user-mode NAT; DHCP gives 10.0.2.15, the host is 10.0.2.2\n"
                             : "Error: " + err + "\n";
    } else if (sub == "forward") {
        // ethernet forward [addr:]hostport guestport
        if (args.size() < 3) { out = "Syntax: ethernet forward [addr:]<host port> <guest port>\n"; return true; }
        std::string h = args[1], addr = "127.0.0.1";
        const size_t colon = h.rfind(':');
        if (colon != std::string::npos) { addr = h.substr(0, colon); h = h.substr(colon + 1); }
        const long hp = std::strtol(h.c_str(), nullptr, 10), gp = std::strtol(args[2].c_str(), nullptr, 10);
        if (hp <= 0 || hp > 65535 || gp <= 0 || gp > 65535) { out = "Error: ports are 1-65535\n"; return true; }
        out = forwardPort((uint16_t)hp, (uint16_t)gp, err, addr)
                  ? "Ethernet: " + addr + ":" + std::to_string(hp) + " -> guest port " + std::to_string(gp) + "\n"
                  : "Error: " + err + "\n";
    } else if (sub == "detach") {
        detach();
        out = "Ethernet: no link\n";
    } else if (sub == "capture") {
        if (args.size() < 2 || args[1] == "off") { closeCapture(); out = "Ethernet: capture off\n"; }
        else out = openCapture(args[1], err) ? "Ethernet: capturing to " + args[1] + "\n" : "Error: " + err + "\n";
    } else if (sub == "remote") {
        if (args.size() > 1) setRemoteControl(args[1] == "on" || args[1] == "1");
        out = std::string("Ethernet: remote control (DIP 2) ") + (m_remoteControl ? "on" : "off") + "\n";
    } else if (sub == "link") {
        if (args.size() > 1) setLinkUp(args[1] == "up" || args[1] == "on" || args[1] == "1");
        out = std::string("Ethernet: link ") + (m_linkUp ? "up" : "down") + "\n";
    } else if (sub == "inject") {
        // ethernet inject <hex bytes>: a frame from the network (FCS added)
        std::vector<uint8_t> f;
        std::string hex;
        for (size_t i = 1; i < args.size(); ++i) hex += args[i];
        for (size_t i = 0; i + 1 < hex.size(); i += 2) {
            char b[3] = {hex[i], hex[i + 1], 0};
            char* end = nullptr;
            const long v = std::strtol(b, &end, 16);
            if (*end) { out = "Error: not hex: " + std::string(b) + "\n"; return true; }
            f.push_back((uint8_t)v);
        }
        if (f.empty()) { out = "Syntax: ethernet inject <hex bytes>\n"; return true; }
        receiveFrame(f.data(), f.size());
        out = "Ethernet: queued a " + std::to_string(f.size()) + "-byte frame\n";
    } else if (sub.empty() || sub == "status") {
        DeviceInfo di;
        getDeviceInfo(di);
        for (auto& kv : di.state) out += "  " + kv.first + ": " + kv.second + "\n";
    } else {
        out = "Syntax: ethernet [status | nat | forward [addr:]<host port> <guest port> | tap [ifname] | detach"
              " | capture <file.pcap>|off | remote on|off | link up|down | inject <hex>]\n";
    }
    return true;
}

void Mega65Ethernet::getDeviceInfo(DeviceInfo& out) const {
    out.name = m_name;
    out.baseAddr = 0xD6E0;
    out.addrMask = 0x0F;
    char buf[96];
    std::snprintf(buf, sizeof buf, "%02X:%02X:%02X:%02X:%02X:%02X",
                  m_mac[0], m_mac[1], m_mac[2], m_mac[3], m_mac[4], m_mac[5]);
    out.state.push_back({"MAC", buf});
    out.state.push_back({"Link", m_nat ? std::string("user-mode NAT") : m_tapFd >= 0 ? "TAP " + m_tapName
                                 : (m_linkUp ? "up (no host link)" : "down")});
    if (m_nat)
        for (const auto& line : m_nat->status()) out.state.push_back({"NAT", line});
    out.state.push_back({"Capture", m_pcap ? m_pcapPath : "off"});
    std::snprintf(buf, sizeof buf, "CPU %d, Ethernet side %d, %d free", m_cpuSide, m_ethSide, freeBuffers());
    out.state.push_back({"RX buffers", buf});
    std::snprintf(buf, sizeof buf, "%s, size %u", m_tx.state == TxState::Idle ? "idle" : "sending", m_txSize);
    out.state.push_back({"TX", buf});
    std::snprintf(buf, sizeof buf, "%llu sent, %llu received, %llu dropped",
                  (unsigned long long)m_framesSent, (unsigned long long)m_framesReceived,
                  (unsigned long long)m_framesDropped);
    out.state.push_back({"Frames", buf});
    out.state.push_back({"Remote control (DIP 2)", m_remoteControl ? "on" : "off"});
    out.state.push_back({"Etherload (SHIFT+\xC2\xA3)", m_loadEnable ? "enabled" : "disabled"});
    out.state.push_back({"Mode", std::string(m_mode100 ? "100" : "10") + " Mbit" + (inReset() ? ", in reset" : "")});
}
