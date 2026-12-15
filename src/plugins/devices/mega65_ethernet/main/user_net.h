#pragma once
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

/**
 * User-mode networking for an emulated Ethernet port: a small NAT router on
 * the far end of the cable, in the manner of QEMU's "user" network (no TAP,
 * no root). The guest's network is 10.0.2.0/24:
 *
 *  - 10.0.2.2 is the gateway (and the host: its connections go to the host's
 *    127.0.0.1); 10.0.2.3 is the DNS server (the host's first resolver from
 *    /etc/resolv.conf); DHCP hands out 10.0.2.15.
 *  - ARP: the router answers for every address but the asker's own, so a
 *    guest set up by hand with any gateway works as well.
 *  - UDP and TCP leave through host sockets (the host's own address and
 *    ports); ICMP echo to 10.0.2.2/.3 is answered, others go through an
 *    unprivileged ping socket where the host allows one.
 *  - TCP port forwarding: a host port's connections reach a guest port, from
 *    10.0.2.2.
 *
 * Not modelled: IP fragments (dropped), TCP options past MSS (no window
 * scaling, SACK or timestamps), UDP forwarding into the guest, IPv6.
 *
 * Frames are without FCS. Time is in microseconds of the emulated clock:
 * retransmission and idle timeouts follow it.
 */
class UserNet {
public:
    UserNet();
    ~UserNet();
    UserNet(const UserNet&) = delete;
    UserNet& operator=(const UserNet&) = delete;

    /** A frame the guest sent. */
    void guestFrame(const uint8_t* frame, size_t len, uint64_t nowUs);
    /** Host sockets and timers: frames for the guest go to the queue. */
    void poll(uint64_t nowUs);
    /** Frames for the guest since the last call. */
    std::vector<std::vector<uint8_t>> takeFrames();

    /**
     * Forward TCP connections to host `hostAddr`:`hostPort` (127.0.0.1 by
     * default) to the guest's `guestPort`.
     */
    bool addForward(uint16_t hostPort, uint16_t guestPort, std::string& err,
                    const std::string& hostAddr = "127.0.0.1");
    /** One line per item: addresses, the guest, connections, forwards. */
    std::vector<std::string> status() const;

    static constexpr uint32_t NETWORK = 0x0A000200, GATEWAY = 0x0A000202, DNS = 0x0A000203,
                              GUEST = 0x0A00020F, NETMASK = 0xFFFFFF00;
    static const uint8_t GATEWAY_MAC[6];

private:
    struct Tcp;
    struct Udp;
    struct Forward { int fd; uint16_t hostPort, guestPort; std::string addr; };
    struct Ping { uint16_t guestId, guestSeq; uint32_t guestDst; uint64_t lastUs; };

    // frames to the guest
    void sendIp(uint8_t proto, uint32_t src, uint32_t dst, const std::vector<uint8_t>& payload,
                bool broadcast = false);
    void sendTcp(Tcp& c, uint8_t flags, uint32_t seq, const uint8_t* data, size_t n, bool mssOption = false);
    // guest frames
    void arp(const uint8_t* p, size_t n);
    void ipv4(const uint8_t* p, size_t n, uint64_t now);
    void dhcp(const uint8_t* udp, size_t n);
    void udpOut(uint32_t src, uint32_t dst, const uint8_t* udp, size_t n, uint64_t now);
    void icmp(uint32_t src, uint32_t dst, const uint8_t* p, size_t n, uint64_t now);
    void tcpIn(uint32_t src, uint32_t dst, const uint8_t* p, size_t n, uint64_t now);
    // TCP
    void tcpPump(Tcp& c, uint64_t now);
    void tcpTransmit(Tcp& c, uint64_t now, bool retransmit);
    void tcpRst(uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport, uint32_t seq, uint32_t ack, bool withAck);
    void tcpClose(Tcp& c);
    uint32_t hostAddrFor(uint32_t guestDst) const;      // where a guest destination goes
    uint32_t guestAddrFor(uint32_t hostSrc, uint32_t guestDst) const;

    uint8_t  m_guestMac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    bool     m_haveGuestMac = false;
    uint32_t m_guestIp = 0;             // learnt from its frames (0: not yet)
    uint32_t m_resolver = 0x7F000001;   // the host's DNS server
    uint16_t m_ipId = 1;
    uint32_t m_issNext = 0x10000000;
    uint16_t m_nextForwardPort = 40000;
    int      m_pingFd = -1;
    uint16_t m_pingSeq = 1;
    std::map<uint16_t, Ping> m_pings;   // by the sequence number sent
    std::vector<std::unique_ptr<Tcp>> m_tcp;
    std::map<uint16_t, std::unique_ptr<Udp>> m_udp;   // by guest port
    std::vector<Forward> m_forwards;
    std::vector<std::vector<uint8_t>> m_out;
    uint64_t m_now = 0;
};
