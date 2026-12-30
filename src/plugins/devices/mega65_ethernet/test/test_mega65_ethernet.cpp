#include "test_harness.h"
#include "plugins/devices/mega65_ethernet/main/mega65_ethernet.h"
#include "libdevices/main/isignal_line.h"
#include <vector>

namespace {
struct Line : ISignalLine {
    bool level = false;
    bool get() const override { return level; }
    void set(bool l) override { level = l; }
    void pulse() override {}
};

struct Eth {
    Mega65Ethernet e;
    uint64_t clocks = 0;               // 40.5 MHz
    bool ethernetIo = false;
    std::vector<std::vector<uint8_t>> sent;
    Eth() {
        e.setClockSource(&clocks);
        e.setBufferActive([this]() { return ethernetIo; });
        e.setTransmitHandler([this](const std::vector<uint8_t>& f) { sent.push_back(f); });
    }
    uint8_t rd(uint16_t a) { uint8_t v = 0; e.ioRead(nullptr, a, &v); return v; }
    void wr(uint16_t a, uint8_t v) { e.ioWrite(nullptr, a, v); }
    /** Let n clocks of 50 MHz pass. */
    void run50(uint64_t n) { clocks += (n * 81 + 99) / 100; e.sync(); }
    /** A frame of `len` bytes to `dst`, payload counting from 0. */
    static std::vector<uint8_t> frame(const uint8_t dst[6], size_t len) {
        std::vector<uint8_t> f(len);
        for (size_t i = 0; i < len; ++i) f[i] = (uint8_t)i;
        for (int i = 0; i < 6; ++i) f[i] = dst[i];
        return f;
    }
    void rx(const std::vector<uint8_t>& f) {
        e.receiveFrame(f.data(), f.size());
        run50(4 * (f.size() + 8) * 1 + 200);       // on the wire and filed
    }
};
const uint8_t MY_MAC[6] = {0x02, 0x47, 0x53, 0x65, 0x65, 0x65};
const uint8_t OTHER[6]  = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
const uint8_t BCAST[6]  = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
}

TEST_CASE(mega65_ethernet_crc32) {
    const uint8_t s[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    ASSERT_EQ(Mega65Ethernet::crc32(s, 9), 0xCBF43926u);
}

// Power-on values (ethernet.vhdl signal defaults)
TEST_CASE(mega65_ethernet_power_on) {
    Eth t;
    ASSERT_EQ((int)t.rd(0xD6E0), 0x81);      // TX idle, out of reset
    ASSERT_EQ((int)t.rd(0xD6E1), 0x16);      // TX IRQ set, 3 free buffers
    ASSERT_EQ((int)t.rd(0xD6E2), 98);
    ASSERT_EQ((int)t.rd(0xD6E3), 0);
    ASSERT_EQ((int)t.rd(0xD6E4), 4);
    ASSERT_EQ((int)t.rd(0xD6E5), 0x35);      // MAC filter, TX phase 1, broadcast, multicast
    for (int i = 0; i < 6; ++i) ASSERT_EQ((int)t.rd(0xD6E9 + i), (int)MY_MAC[i]);
    ASSERT_EQ(t.e.cpuBuffer(), 0);
    ASSERT_EQ(t.e.ethBuffer(), 1);
}

// A frame to our MAC: length (FCS included) and flags at +0/+1, the frame
// at +2, $EA after it; the RX IRQ until the CPU takes it
TEST_CASE(mega65_ethernet_receive) {
    Eth t;
    Line irq;
    t.e.setIrqLine(&irq);
    t.wr(0xD6E1, 0x80);                      // RX IRQ on
    ASSERT(!(irq.level));
    auto f = Eth::frame(MY_MAC, 64);
    t.rx(f);
    ASSERT(irq.level);
    ASSERT_EQ((int)(t.rd(0xD6E1) & 0x20), 0x20);
    ASSERT_EQ((int)((t.rd(0xD6E1) >> 1) & 3), 2);
    t.wr(0xD6E1, 0x82);                      // take it
    ASSERT(!(irq.level));
    ASSERT_EQ((int)t.e.bufferRead(0), 68);
    ASSERT_EQ((int)t.e.bufferRead(1), 0x40); // good CRC, to my MAC
    for (int i = 0; i < 64; ++i) ASSERT_EQ((int)t.e.bufferRead(2 + i), (int)f[i]);
    const uint32_t crc = Mega65Ethernet::crc32(f.data(), f.size());
    ASSERT_EQ((int)t.e.bufferRead(66), (int)(crc & 0xFF));
    ASSERT_EQ((int)t.e.bufferRead(70), 0xEA);
    t.wr(0xD6E1, 0x80);
    t.wr(0xD6E1, 0x82);                      // nothing more: stays
    ASSERT_EQ(t.e.cpuBuffer(), 1);
}

// The filter: unicast to another MAC only with the filter off; broadcast
// and multicast as $D6E5 bits 4/5 say
TEST_CASE(mega65_ethernet_filter) {
    Eth t;
    t.rx(Eth::frame(OTHER, 60));
    ASSERT_EQ((int)t.e.framesReceived(), 0);
    t.wr(0xD6E5, 0x34);                      // promiscuous
    t.rx(Eth::frame(OTHER, 60));
    ASSERT_EQ((int)t.e.framesReceived(), 1);
    t.wr(0xD6E5, 0x05);                      // filter on, no broadcast/multicast
    t.rx(Eth::frame(BCAST, 60));
    ASSERT_EQ((int)t.e.framesReceived(), 1);
    t.wr(0xD6E5, 0x15);
    t.rx(Eth::frame(BCAST, 60));
    ASSERT_EQ((int)t.e.framesReceived(), 2);
    t.wr(0xD6E1, 0x02);                      // the first one
    t.wr(0xD6E1, 0x00);
    t.wr(0xD6E1, 0x02);                      // the broadcast
    ASSERT_EQ((int)t.e.bufferRead(1), 0x30); // broadcast, multicast
}

// Four buffers: three frames wait besides the CPU's; then RX is blocked
// and a frame is lost until one is taken
TEST_CASE(mega65_ethernet_ring_full) {
    Eth t;
    for (int i = 0; i < 3; ++i) t.rx(Eth::frame(MY_MAC, 60 + i));
    ASSERT_EQ(t.e.freeBuffers(), 0);
    ASSERT_EQ((int)(t.rd(0xD6E0) & 0x40), 0x40);
    t.rx(Eth::frame(MY_MAC, 100));
    ASSERT_EQ((int)t.e.framesReceived(), 3);
    t.wr(0xD6E1, 0x02);
    ASSERT_EQ((int)t.e.bufferRead(0), 64);   // the first: 60 + FCS
    t.rx(Eth::frame(MY_MAC, 100));
    ASSERT_EQ((int)t.e.framesReceived(), 4);
    // Reset: the ring starts again
    t.wr(0xD6E0, 0x00);
    t.wr(0xD6E0, 0x03);
    ASSERT_EQ(t.e.cpuBuffer(), 0);
    ASSERT_EQ(t.e.ethBuffer(), 1);
}

// A bad CRC is dropped unless $D6E5 bit 1; then it's filed with bit 7
TEST_CASE(mega65_ethernet_bad_crc) {
    Eth t;
    auto f = Eth::frame(MY_MAC, 64);
    f.push_back(1); f.push_back(2); f.push_back(3); f.push_back(4);
    t.e.receiveFrame(f.data(), f.size(), true);
    t.run50(600);
    ASSERT_EQ((int)t.e.framesReceived(), 0);
    t.wr(0xD6E5, 0x37);
    t.e.receiveFrame(f.data(), f.size(), true);
    t.run50(600);
    ASSERT_EQ((int)t.e.framesReceived(), 1);
    t.wr(0xD6E1, 0x02);
    ASSERT_EQ((int)t.e.bufferRead(1), 0xC0);
    // With no CRC check, $D6E9-$D6EE show debug values ($D6ED the MAC still)
    ASSERT_EQ((int)t.rd(0xD6ED), 0x65);
    ASSERT_EQ((int)(t.rd(0xD6EC) & 0x7F), 1);    // CPU buffer
    ASSERT_EQ((int)t.rd(0xD6EE), 2);             // Ethernet side
}

// Transmit: the size's bytes padded to 60, the byte at the size still from
// the buffer; idle again after the gap; the TX IRQ when it's out
TEST_CASE(mega65_ethernet_transmit) {
    Eth t;
    Line irq;
    t.e.setIrqLine(&irq);
    for (int i = 0; i < 2048; ++i) t.e.bufferWrite((uint16_t)i, (uint8_t)(0x80 | i));
    t.wr(0xD6E2, 14);
    t.wr(0xD6E3, 0);
    t.wr(0xD6E1, 0x40);
    ASSERT(irq.level);                  // TX IRQ left set from power-on
    t.wr(0xD6E4, 0x01);
    ASSERT(!(irq.level));
    ASSERT_EQ((int)(t.rd(0xD6E0) & 0x80), 0);
    t.run50(2 + 29 + 1 + 4 * 60 + 17 - 2);
    ASSERT_EQ((int)t.sent.size(), 0);
    t.run50(4);
    ASSERT_EQ((int)t.sent.size(), 1);
    ASSERT(irq.level);
    const auto& f = t.sent[0];
    ASSERT_EQ((int)f.size(), 60);
    for (int i = 0; i <= 14; ++i) ASSERT_EQ((int)f[i], 0x80 | i);
    for (int i = 15; i < 60; ++i) ASSERT_EQ((int)f[i], 0);
    ASSERT_EQ((int)(t.rd(0xD6E0) & 0x80), 0);    // the gap
    t.run50(60);
    ASSERT_EQ((int)(t.rd(0xD6E0) & 0x80), 0x80);
    ASSERT_EQ((int)t.rd(0xD6EF), 0x04);          // debug 0: CPU buffer 0, Ethernet side 1
    t.wr(0xD6EF, 0x02);
    ASSERT_EQ((int)t.rd(0xD6EF), 1);             // frames sent
    // A full-size frame: no padding
    t.wr(0xD6E2, 0xEA);
    t.wr(0xD6E3, 0x05);
    t.wr(0xD6E4, 0x01);
    t.run50(4 * 1600);
    ASSERT_EQ((int)t.sent.size(), 2);
    ASSERT_EQ((int)t.sent[1].size(), 1514);
}

// MIIM: a request takes an MDIO frame; the old value reads until then
TEST_CASE(mega65_ethernet_miim) {
    Eth t;
    t.e.setLinkUp(true);
    t.wr(0xD6E6, 0x02);                      // PHY 0 register 2
    t.run50(Mega65Ethernet::MIIM_CLOCKS + 10);
    ASSERT_EQ((int)t.rd(0xD6E7), 0x22);
    ASSERT_EQ((int)t.rd(0xD6E8), 0x00);
    t.wr(0xD6E6, 0x03);
    ASSERT_EQ((int)t.rd(0xD6E7), 0x22);      // still the last value
    t.run50(Mega65Ethernet::MIIM_CLOCKS + 10);
    ASSERT_EQ((int)t.rd(0xD6E7), 0x60);
    ASSERT_EQ((int)t.rd(0xD6E8), 0x15);
    t.wr(0xD6E6, 0x01);                      // basic status: link up
    t.run50(Mega65Ethernet::MIIM_CLOCKS + 10);
    ASSERT_EQ((int)(t.rd(0xD6E7) & 0x04), 0x04);
    // Write the advertisement register
    t.wr(0xD6E6, 0x04);
    t.wr(0xD6E7, 0x61);
    t.wr(0xD6E8, 0x00);
    t.run50(Mega65Ethernet::MIIM_CLOCKS + 10);
    ASSERT_EQ((int)t.e.phyRegister(4), 0x0061);
    // No PHY at address 5: MDIO floats high
    t.wr(0xD6E6, 0xA1);
    t.run50(Mega65Ethernet::MIIM_CLOCKS + 10);
    ASSERT_EQ((int)t.rd(0xD6E7), 0xFF);
    ASSERT_EQ((int)t.rd(0xD6E8), 0xFF);
}

// A "65GSKEYCODE" frame with $8000: the hyperrupt, with remote control (DIP
// 2) and etherload enabled (SHIFT+£, ASCII $E0, toggles it)
TEST_CASE(mega65_ethernet_keycode_hyperrupt) {
    Eth t;
    int traps = 0;
    std::vector<uint16_t> codes;
    t.e.setHyperruptHandler([&]() { ++traps; });
    t.e.setScanCodeHandler([&](uint16_t c) { codes.push_back(c); });
    auto f = Eth::frame(BCAST, 120);
    const char* magic = "eGSKEYCODE";
    for (int i = 0; i < 10; ++i) f[98 + i] = (uint8_t)magic[i];
    f[98] = 0x65;
    f[108] = 0x00; f[109] = 0x80;
    t.rx(f);
    ASSERT_EQ(traps, 0);                     // no remote control
    t.e.setRemoteControl(true);
    t.rx(f);
    ASSERT_EQ(traps, 0);                     // not enabled
    t.e.keyTyped(0xE0);
    ASSERT(t.e.loadEnabled());
    t.rx(f);
    ASSERT_EQ(traps, 1);
    f[108] = 0x1C; f[109] = 0x00;            // a scan code
    t.rx(f);
    ASSERT_EQ((int)codes.size(), 1);
    ASSERT_EQ((int)codes[0], 0x1C);
    f[100] = 'X';                            // magic broken
    t.rx(f);
    ASSERT_EQ((int)codes.size(), 1);
    t.e.keyTyped(0xE0);
    ASSERT(!(t.e.loadEnabled()));
    t.e.reset();
    ASSERT(!(t.e.loadEnabled()));
}

// The beacon: with remote control and etherload on, an IPv6 multicast
// "mega65" every second; the MAC registers fill in its source MAC, its
// EUI-64 address and a correct UDP checksum
TEST_CASE(mega65_ethernet_beacon) {
    Eth t;
    const uint8_t mac[6] = {0x40, 0x11, 0x22, 0x33, 0x44, 0x55};
    for (int i = 0; i < 6; ++i) t.wr((uint16_t)(0xD6E9 + i), mac[i]);
    t.e.setRemoteControl(true);
    t.run50(1000);
    ASSERT_EQ((int)t.sent.size(), 0);
    t.e.keyTyped(0xE0);
    t.run50(1000);
    ASSERT_EQ((int)t.sent.size(), 1);
    const auto& b = t.sent[0];
    ASSERT_EQ((int)b.size(), 69);
    ASSERT_EQ((int)b[68], 0x42);
    for (int i = 0; i < 6; ++i) ASSERT_EQ((int)b[6 + i], (int)mac[i]);
    ASSERT_EQ((int)b[30], 0x42);             // 0x40 with the U/L bit flipped
    ASSERT_EQ((int)b[33], 0xFF);
    ASSERT_EQ((int)b[34], 0xFE);
    ASSERT_EQ((int)b[37], 0x55);
    // UDP over IPv6: pseudo header (addresses, length, next header) + UDP
    uint32_t sum = 0;
    for (int i = 22; i < 54; i += 2) sum += (b[i] << 8) | b[i + 1];
    sum += 14 + 17;
    for (int i = 54; i < 68; i += 2) sum += (b[i] << 8) | b[i + 1];
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    ASSERT_EQ((int)sum, 0xFFFF);
    // The next one a second later
    t.run50(Mega65Ethernet::BEACON_CLOCKS - 2000);
    ASSERT_EQ((int)t.sent.size(), 1);
    t.run50(3000);
    ASSERT_EQ((int)t.sent.size(), 2);
}

// The buffers at $D800-$DFFF only in the Ethernet personality: reads the
// CPU's RX buffer, writes go to the TX buffer
TEST_CASE(mega65_ethernet_buffer_window) {
    Eth t;
    uint8_t v = 0;
    ASSERT(!(t.e.ioRead(nullptr, 0xD800, &v)));
    t.ethernetIo = true;
    t.rx(Eth::frame(MY_MAC, 60));
    t.wr(0xD6E1, 0x02);
    ASSERT_EQ((int)t.rd(0xD800), 64);
    ASSERT_EQ((int)t.rd(0xD802), 0x02);
    t.wr(0xDFFF, 0x5A);
    ASSERT_EQ((int)t.rd(0xDFFF), 0x00);      // RX side reads
    t.wr(0xD6E2, 0);
    t.wr(0xD6E3, 8);                         // 2048 bytes: the last is $DFFF's
    t.wr(0xD6E4, 1);
    t.run50(4 * 2100);
    ASSERT_EQ((int)t.sent.size(), 1);
    ASSERT_EQ((int)t.sent[0][2047], 0x5A);
}

// User-mode NAT on the cable: an ARP request the MEGA65 sends is answered
// by the router (10.0.2.2) into the next RX buffer
TEST_CASE(mega65_ethernet_nat_answers) {
    Eth t;
    std::string err;
    ASSERT(t.e.attachNat(err));
    ASSERT(t.e.linkUp());
    const uint8_t req[42] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x02, 0x47, 0x53, 0x65, 0x65, 0x65, 0x08, 0x06,
        0x00, 0x01, 0x08, 0x00, 6, 4, 0x00, 0x01, 0x02, 0x47, 0x53, 0x65, 0x65, 0x65,
        10, 0, 2, 15, 0, 0, 0, 0, 0, 0, 10, 0, 2, 2};
    for (int i = 0; i < 42; ++i) t.e.bufferWrite((uint16_t)i, req[i]);
    t.wr(0xD6E2, 42);
    t.wr(0xD6E3, 0);
    t.wr(0xD6E4, 0x01);
    t.run50(400);                                // out on the wire
    t.run50(1000);                               // the answer comes in
    ASSERT_EQ((int)(t.rd(0xD6E1) & 0x20), 0x20);
    t.wr(0xD6E1, 0x80);
    t.wr(0xD6E1, 0x82);
    ASSERT_EQ((int)t.e.bufferRead(2 + 12), 0x08);
    ASSERT_EQ((int)t.e.bufferRead(2 + 13), 0x06);
    ASSERT_EQ((int)t.e.bufferRead(2 + 21), 0x02);              // ARP reply
    for (int i = 0; i < 6; ++i) ASSERT_EQ((int)t.e.bufferRead(2 + 22 + i), (int)UserNet::GATEWAY_MAC[i]);
    ASSERT_EQ((int)t.e.bufferRead(2 + 31), 2);                 // 10.0.2.2 is at that MAC
    DeviceInfo di;
    t.e.getDeviceInfo(di);
    bool nat = false;
    for (auto& kv : di.state) if (kv.first == "Link" && kv.second == "user-mode NAT") nat = true;
    ASSERT(nat);
    t.e.detach();
    ASSERT(!t.e.linkUp());
}

// $DE (RXONLYONE): the next frame's RX lines, a byte a 50 MHz clock from
// offset 0, four samples of one dibit each ($55 the preamble, $FF the SFD,
// the frame low dibit first, $00 after); later frames are lost until $D0
TEST_CASE(mega65_ethernet_raw_rx_capture) {
    Eth t;
    t.wr(0xD6E4, 0xDE);
    auto f = Eth::frame(MY_MAC, 60);
    t.e.receiveFrame(f.data(), f.size());
    t.run50(2100);
    ASSERT_EQ((int)t.e.framesReceived(), 1);
    t.wr(0xD6E1, 0x02);                      // the CPU takes it
    for (int i = 0; i < 31; ++i) ASSERT_EQ((int)t.e.bufferRead(i), 0x55);
    ASSERT_EQ((int)t.e.bufferRead(31), 0xFF);
    ASSERT_EQ((int)t.e.bufferRead(32), 0xAA);  // $02: dibits 2, 0, 0, 0
    ASSERT_EQ((int)t.e.bufferRead(33), 0x00);
    ASSERT_EQ((int)t.e.bufferRead(36), 0xFF);  // $47: 3, 1, 0, 1
    ASSERT_EQ((int)t.e.bufferRead(37), 0x55);
    ASSERT_EQ((int)t.e.bufferRead(38), 0x00);
    ASSERT_EQ((int)t.e.bufferRead(39), 0x55);
    ASSERT_EQ((int)t.e.bufferRead(32 + 4 * 64), 0x00);   // carrier gone
    ASSERT_EQ((int)t.e.bufferRead(2047), 0x00);
    t.rx(Eth::frame(MY_MAC, 60));            // held: lost
    ASSERT_EQ((int)t.e.framesReceived(), 1);
    t.wr(0xD6E4, 0xD0);
    t.rx(Eth::frame(MY_MAC, 60));
    ASSERT_EQ((int)t.e.framesReceived(), 2);
}

// Frames back to back: the second starts on the wire one inter-frame gap
// (48 dibits) after the first, while the FSM still files the first (63
// dibits); it is back within the preamble, so both arrive
TEST_CASE(mega65_ethernet_back_to_back) {
    Eth t;
    auto f = Eth::frame(MY_MAC, 60);         // 64 with the FCS: 32 + 256 dibits
    t.e.receiveFrame(f.data(), f.size());
    t.e.receiveFrame(f.data(), f.size());
    auto at = [&](uint64_t n50) { t.clocks = (n50 * 81 + 99) / 100; t.e.sync(); };
    at(355);
    ASSERT_EQ((int)t.e.framesReceived(), 1);  // filed at 288 + 63
    at(680);
    ASSERT_EQ((int)t.e.framesReceived(), 1);
    at(692);                                  // 288 + 48 + 288 + 63 = 687
    ASSERT_EQ((int)t.e.framesReceived(), 2);
}

// The bus monitor ($D6E1 bit 2): its frames never go out, but an entry
// at $x70 of its 128-entry halves (1K frames, the default) while a frame
// is being sent arrests the CPU until the TX FSM is idle
TEST_CASE(mega65_ethernet_monitor_arrest) {
    Eth t;
    t.wr(0xD6E1, 0x04);                      // monitor on, one entry an instruction
    ASSERT(t.e.monitoring());
    for (int i = 0; i < 200; ++i) t.e.logActivity(3);   // TX idle: no arrest
    ASSERT(!t.e.cpuArrested());
    t.wr(0xD6E2, 60);
    t.wr(0xD6E3, 0);
    t.wr(0xD6E4, 0x01);                      // a frame going out
    t.run50(10);
    for (int i = 0; i < 39; ++i) t.e.logActivity(3);    // entries 200..238
    ASSERT(!t.e.cpuArrested());
    t.e.logActivity(3);                      // entry 239 = $EF: not yet
    ASSERT(!t.e.cpuArrested());
    t.e.logActivity(3);                      // $F0 = $70 of a half
    ASSERT(t.e.cpuArrested());
    ASSERT(t.sent.empty());
    t.run50(4 * 70 + 200);                   // sent and idle
    ASSERT_EQ((int)t.sent.size(), 1);
    ASSERT(!t.e.cpuArrested());
    // With $D6E1 bit 3 an entry a clock; $F2 (2K frames) arrests at $xF0
    t.wr(0xD6E4, 0xF2);
    t.wr(0xD6E1, 0x0C);
    t.wr(0xD6E4, 0x01);
    t.run50(10);
    t.e.logActivity(255);                    // from $F1: up to $1EF
    ASSERT(!t.e.cpuArrested());
    t.e.logActivity(1);                      // $1F0
    ASSERT(t.e.cpuArrested());
    t.wr(0xD6E1, 0x08);                      // monitor off: released
    ASSERT(!t.e.cpuArrested());
}
