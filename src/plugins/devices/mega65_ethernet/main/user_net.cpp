#include "user_net.h"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <sstream>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

const uint8_t UserNet::GATEWAY_MAC[6] = {0x52, 0x55, 0x0A, 0x00, 0x02, 0x02};

namespace {
constexpr uint8_t TCP_FIN = 0x01, TCP_SYN = 0x02, TCP_RST = 0x04, TCP_PSH = 0x08, TCP_ACK = 0x10;
constexpr size_t   RCV_BUF = 32768;           // what the router takes from the guest before the host does
constexpr size_t   MAX_UNACKED = 32768;       // what it reads from the host before the guest acks
constexpr uint64_t RTO_MIN = 500000, RTO_MAX = 8000000;
constexpr int      MAX_RETRIES = 12;
constexpr uint64_t UDP_IDLE = 120000000, PING_IDLE = 10000000, CONNECT_LIMIT = 30000000;

uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
void wr16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
void wr32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

uint32_t sumBytes(const uint8_t* p, size_t n, uint32_t s = 0) {
    for (size_t i = 0; i + 1 < n; i += 2) s += (uint32_t)(p[i] << 8 | p[i + 1]);
    if (n & 1) s += (uint32_t)(p[n - 1] << 8);
    return s;
}
uint16_t fold(uint32_t s) {
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    return (uint16_t)~s;
}
// TCP / UDP checksum with the IPv4 pseudo header
uint16_t l4sum(uint32_t src, uint32_t dst, uint8_t proto, const uint8_t* p, size_t n) {
    uint8_t ph[12];
    wr32(ph, src); wr32(ph + 4, dst); ph[8] = 0; ph[9] = proto; wr16(ph + 10, (uint16_t)n);
    return fold(sumBytes(p, n, sumBytes(ph, 12)));
}
std::string ipStr(uint32_t a) {
    return std::to_string(a >> 24) + "." + std::to_string((a >> 16) & 255) + "." +
           std::to_string((a >> 8) & 255) + "." + std::to_string(a & 255);
}
sockaddr_in sockAddr(uint32_t ip, uint16_t port) {
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(ip);
    sa.sin_port = htons(port);
    return sa;
}
bool seqGt(uint32_t a, uint32_t b) { return (int32_t)(a - b) > 0; }
} // namespace

struct UserNet::Tcp {
    enum State { Connecting, SynRcvd, SynSent, Established } state = Connecting;
    int      fd = -1;
    uint32_t gIp = 0, rIp = 0;          // guest, and the far end as the guest sees it
    uint16_t gPort = 0, rPort = 0;
    uint32_t iss = 0, sndUna = 0, sndNxt = 0, rcvNxt = 0, sndWnd = 0;
    uint16_t mss = 536, advWnd = 0;
    std::deque<uint8_t>  unacked;       // host data from sndUna on
    std::vector<uint8_t> toHost;        // guest data the host has not taken
    bool hostEof = false, finSent = false, finAcked = false, guestFin = false, shutWr = false;
    bool dead = false;
    uint64_t rto = RTO_MIN, rtoAt = 0, created = 0;
    int      retries = 0;
    uint16_t window() const { return (uint16_t)std::min<size_t>(0xFFFF, RCV_BUF - std::min(RCV_BUF, toHost.size())); }
};

struct UserNet::Udp {
    int      fd = -1;
    uint32_t gIp = 0;
    uint16_t gPort = 0;
    uint64_t lastUs = 0;
    std::map<uint64_t, uint32_t> dests;  // host address:port -> the guest's destination
};

UserNet::UserNet() {
    // the host's first IPv4 name server
    std::ifstream rc("/etc/resolv.conf");
    std::string line;
    while (std::getline(rc, line)) {
        std::istringstream ls(line);
        std::string key, val;
        ls >> key >> val;
        in_addr a{};
        if (key == "nameserver" && inet_pton(AF_INET, val.c_str(), &a) == 1) { m_resolver = ntohl(a.s_addr); break; }
    }
}

UserNet::~UserNet() {
    for (auto& c : m_tcp) if (c->fd >= 0) ::close(c->fd);
    for (auto& u : m_udp) if (u.second->fd >= 0) ::close(u.second->fd);
    for (auto& f : m_forwards) ::close(f.fd);
    if (m_pingFd >= 0) ::close(m_pingFd);
}

std::vector<std::vector<uint8_t>> UserNet::takeFrames() {
    std::vector<std::vector<uint8_t>> out;
    out.swap(m_out);
    return out;
}

uint32_t UserNet::hostAddrFor(uint32_t guestDst) const {
    if (guestDst == GATEWAY) return 0x7F000001;
    if (guestDst == DNS) return m_resolver;
    return guestDst;
}

uint32_t UserNet::guestAddrFor(uint32_t hostSrc, uint32_t guestDst) const {
    if (guestDst) return guestDst;
    return hostSrc == 0x7F000001 ? GATEWAY : hostSrc;
}

// ---------------------------------------------------------------------------
// Frames to the guest
// ---------------------------------------------------------------------------

void UserNet::sendIp(uint8_t proto, uint32_t src, uint32_t dst, const std::vector<uint8_t>& payload, bool broadcast) {
    std::vector<uint8_t> f(14 + 20 + payload.size());
    const bool bc = broadcast || !m_haveGuestMac;
    for (int i = 0; i < 6; i++) { f[i] = bc ? 0xFF : m_guestMac[i]; f[6 + i] = GATEWAY_MAC[i]; }
    wr16(&f[12], 0x0800);
    uint8_t* ip = &f[14];
    ip[0] = 0x45;
    wr16(ip + 2, (uint16_t)(20 + payload.size()));
    wr16(ip + 4, m_ipId++);
    ip[8] = 64;
    ip[9] = proto;
    wr32(ip + 12, src);
    wr32(ip + 16, dst);
    wr16(ip + 10, fold(sumBytes(ip, 20)));
    std::copy(payload.begin(), payload.end(), f.begin() + 34);
    m_out.push_back(std::move(f));
}

void UserNet::sendTcp(Tcp& c, uint8_t flags, uint32_t seq, const uint8_t* data, size_t n, bool mssOption) {
    const size_t hl = mssOption ? 24 : 20;
    std::vector<uint8_t> t(hl + n, 0);
    wr16(&t[0], c.rPort);
    wr16(&t[2], c.gPort);
    wr32(&t[4], seq);
    if (flags & TCP_ACK) wr32(&t[8], c.rcvNxt);
    t[12] = (uint8_t)((hl / 4) << 4);
    t[13] = flags;
    c.advWnd = c.window();
    wr16(&t[14], c.advWnd);
    if (mssOption) { t[20] = 2; t[21] = 4; wr16(&t[22], 1460); }
    if (n) std::memcpy(&t[hl], data, n);
    wr16(&t[16], l4sum(c.rIp, c.gIp, 6, t.data(), t.size()));
    sendIp(6, c.rIp, c.gIp, t);
}

void UserNet::tcpRst(uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport, uint32_t seq, uint32_t ack, bool withAck) {
    std::vector<uint8_t> t(20, 0);
    wr16(&t[0], sport);
    wr16(&t[2], dport);
    wr32(&t[4], seq);
    if (withAck) wr32(&t[8], ack);
    t[12] = 0x50;
    t[13] = (uint8_t)(TCP_RST | (withAck ? TCP_ACK : 0));
    wr16(&t[16], l4sum(src, dst, 6, t.data(), t.size()));
    sendIp(6, src, dst, t);
}

// ---------------------------------------------------------------------------
// Frames from the guest
// ---------------------------------------------------------------------------

void UserNet::guestFrame(const uint8_t* f, size_t n, uint64_t now) {
    m_now = now;
    if (n < 14) return;
    if (!(f[6] & 1)) { std::memcpy(m_guestMac, f + 6, 6); m_haveGuestMac = true; }
    const uint16_t type = rd16(f + 12);
    if (type == 0x0806) arp(f + 14, n - 14);
    else if (type == 0x0800) ipv4(f + 14, n - 14, now);
}

// Every address but the asker's own is the router's (a probe from 0.0.0.0
// or for the asker's address gets no answer)
void UserNet::arp(const uint8_t* p, size_t n) {
    if (n < 28 || rd16(p) != 1 || rd16(p + 2) != 0x0800 || p[4] != 6 || p[5] != 4) return;
    const uint32_t spa = rd32(p + 14), tpa = rd32(p + 24);
    if (spa) m_guestIp = spa;
    if (rd16(p + 6) != 1 || spa == 0 || tpa == spa) return;
    std::vector<uint8_t> f(42, 0);
    for (int i = 0; i < 6; i++) { f[i] = p[8 + i]; f[6 + i] = GATEWAY_MAC[i]; }
    wr16(&f[12], 0x0806);
    uint8_t* a = &f[14];
    wr16(a, 1); wr16(a + 2, 0x0800); a[4] = 6; a[5] = 4; wr16(a + 6, 2);
    std::memcpy(a + 8, GATEWAY_MAC, 6);
    wr32(a + 14, tpa);
    std::memcpy(a + 18, p + 8, 6);
    wr32(a + 24, spa);
    m_out.push_back(std::move(f));
}

void UserNet::ipv4(const uint8_t* p, size_t n, uint64_t now) {
    if (n < 20 || (p[0] >> 4) != 4) return;
    const size_t ihl = (size_t)(p[0] & 15) * 4;
    size_t total = rd16(p + 2);
    if (ihl < 20 || total < ihl || total > n) return;
    if (rd16(p + 6) & 0x3FFF) return;                   // a fragment
    const uint32_t src = rd32(p + 12), dst = rd32(p + 16);
    if (src && src != 0xFFFFFFFF) m_guestIp = src;
    const uint8_t* l4 = p + ihl;
    const size_t len = total - ihl;
    switch (p[9]) {
        case 17:
            if (len >= 8 && rd16(l4 + 2) == 67) dhcp(l4, len);
            else udpOut(src, dst, l4, len, now);
            break;
        case 6:  tcpIn(src, dst, l4, len, now); break;
        case 1:  icmp(src, dst, l4, len, now); break;
        default: break;
    }
}

void UserNet::dhcp(const uint8_t* udp, size_t n) {
    const uint8_t* b = udp + 8;
    const size_t bl = n - 8;
    if (bl < 240 || b[0] != 1 || rd32(b + 236) != 0x63825363) return;
    int type = 0;
    for (size_t i = 240; i < bl && b[i] != 255;) {
        if (b[i] == 0) { i++; continue; }
        if (i + 1 >= bl) break;
        const uint8_t opt = b[i], ol = b[i + 1];
        if (opt == 53 && ol >= 1 && i + 2 < bl) type = b[i + 2];
        i += 2 + ol;
    }
    int reply = type == 1 ? 2 : type == 3 ? 5 : type == 8 ? 5 : 0;   // OFFER, ACK
    if (!reply) return;
    std::vector<uint8_t> r(240, 0);
    r[0] = 2; r[1] = 1; r[2] = 6;
    std::memcpy(&r[4], b + 4, 4);                       // xid
    std::memcpy(&r[10], b + 10, 2);                     // flags
    if (type == 8) std::memcpy(&r[12], b + 12, 4);      // INFORM: its own address
    else wr32(&r[16], GUEST);
    wr32(&r[20], GATEWAY);
    std::memcpy(&r[28], b + 28, 16);                    // chaddr
    wr32(&r[236], 0x63825363);
    auto opt = [&](uint8_t code, std::initializer_list<uint8_t> v) {
        r.push_back(code); r.push_back((uint8_t)v.size()); r.insert(r.end(), v);
    };
    auto opt32 = [&](uint8_t code, uint32_t v) {
        opt(code, {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v});
    };
    opt(53, {(uint8_t)reply});
    opt32(54, GATEWAY);
    if (type != 8) opt32(51, 86400);
    opt32(1, NETMASK);
    opt32(3, GATEWAY);
    opt32(6, DNS);
    r.push_back(255);
    while (r.size() < 300) r.push_back(0);
    std::vector<uint8_t> u(8 + r.size());
    wr16(&u[0], 67); wr16(&u[2], 68); wr16(&u[4], (uint16_t)u.size());
    std::copy(r.begin(), r.end(), u.begin() + 8);
    wr16(&u[6], l4sum(GATEWAY, 0xFFFFFFFF, 17, u.data(), u.size()));
    sendIp(17, GATEWAY, 0xFFFFFFFF, u, true);
    if (reply == 5 && type == 3) m_guestIp = GUEST;
}

void UserNet::udpOut(uint32_t src, uint32_t dst, const uint8_t* p, size_t n, uint64_t now) {
    if (n < 8) return;
    const uint16_t sport = rd16(p), dport = rd16(p + 2);
    const size_t ulen = std::min<size_t>(rd16(p + 4), n);
    if (ulen < 8) return;
    if (dst == 0xFFFFFFFF || (dst >> 28) == 14 || dst == (NETWORK | ~NETMASK) || src == 0) return;  // broadcast, multicast
    auto& slot = m_udp[sport];
    if (!slot) {
        const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) { m_udp.erase(sport); return; }
        sockaddr_in any = sockAddr(0, 0);
        if (::bind(fd, (sockaddr*)&any, sizeof any) < 0) { ::close(fd); m_udp.erase(sport); return; }
        slot.reset(new Udp);
        slot->fd = fd;
        slot->gPort = sport;
    }
    Udp& u = *slot;
    u.gIp = src;
    u.lastUs = now;
    const uint32_t hip = hostAddrFor(dst);
    u.dests[(uint64_t)hip << 16 | dport] = dst;
    sockaddr_in to = sockAddr(hip, dport);
    (void)::sendto(u.fd, p + 8, ulen - 8, 0, (sockaddr*)&to, sizeof to);
}

void UserNet::icmp(uint32_t src, uint32_t dst, const uint8_t* p, size_t n, uint64_t now) {
    if (n < 8 || p[0] != 8 || p[1] != 0) return;        // echo requests only
    if (dst == GATEWAY || dst == DNS) {
        std::vector<uint8_t> r(p, p + n);
        r[0] = 0;
        r[2] = r[3] = 0;
        wr16(&r[2], fold(sumBytes(r.data(), r.size())));
        sendIp(1, dst, src, r);
        return;
    }
    if (m_pingFd == -1) {
        m_pingFd = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_ICMP);
        if (m_pingFd < 0) m_pingFd = -2;                // not allowed (net.ipv4.ping_group_range)
    }
    if (m_pingFd < 0) return;
    std::vector<uint8_t> q(p, p + n);
    const uint16_t seq = m_pingSeq++;
    wr16(&q[6], seq);
    q[2] = q[3] = 0;                                    // (the kernel sets the id and checksum)
    m_pings[seq] = {rd16(p + 4), rd16(p + 6), dst, now};
    sockaddr_in to = sockAddr(hostAddrFor(dst), 0);
    (void)::sendto(m_pingFd, q.data(), q.size(), 0, (sockaddr*)&to, sizeof to);
}

// ---------------------------------------------------------------------------
// TCP
// ---------------------------------------------------------------------------

void UserNet::tcpIn(uint32_t src, uint32_t dst, const uint8_t* p, size_t n, uint64_t now) {
    if (n < 20) return;
    const uint16_t sport = rd16(p), dport = rd16(p + 2);
    const uint32_t seq = rd32(p + 4), ack = rd32(p + 8);
    const size_t hl = (size_t)(p[12] >> 4) * 4;
    if (hl < 20 || hl > n) return;
    const uint8_t flags = p[13];
    const uint16_t win = rd16(p + 14);
    const uint8_t* data = p + hl;
    const size_t dlen = n - hl;
    uint16_t mss = 536;
    for (size_t i = 20; i + 1 < hl;) {
        if (p[i] == 0) break;
        if (p[i] == 1) { i++; continue; }
        if (p[i] == 2 && p[i + 1] == 4 && i + 3 < hl) mss = rd16(p + i + 2);
        i += std::max<size_t>(2, p[i + 1]);
    }
    Tcp* c = nullptr;
    for (auto& x : m_tcp)
        if (!x->dead && x->gIp == src && x->gPort == sport && x->rIp == dst && x->rPort == dport) { c = x.get(); break; }

    if (!c) {
        if (flags & TCP_RST) return;
        if ((flags & (TCP_SYN | TCP_ACK)) != TCP_SYN) {
            // nothing here: reset
            if (flags & TCP_ACK) tcpRst(dst, dport, src, sport, ack, 0, false);
            else tcpRst(dst, dport, src, sport, 0, seq + (uint32_t)dlen + ((flags & TCP_FIN) ? 1 : 0), true);
            return;
        }
        // a new connection: connect to the host's end
        const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        sockaddr_in to = sockAddr(hostAddrFor(dst), dport);
        if (fd < 0 || (::connect(fd, (sockaddr*)&to, sizeof to) < 0 && errno != EINPROGRESS)) {
            if (fd >= 0) ::close(fd);
            tcpRst(dst, dport, src, sport, 0, seq + 1, true);
            return;
        }
        auto nc = std::make_unique<Tcp>();
        nc->fd = fd;
        nc->gIp = src; nc->gPort = sport; nc->rIp = dst; nc->rPort = dport;
        nc->rcvNxt = seq + 1;
        nc->sndWnd = win;
        nc->mss = std::max<uint16_t>(64, std::min<uint16_t>(mss, 1460));
        nc->iss = m_issNext; m_issNext += 0x01000000;
        nc->sndUna = nc->sndNxt = nc->iss;
        nc->created = now;
        nc->state = Tcp::Connecting;
        m_tcp.push_back(std::move(nc));
        return;
    }

    if (flags & TCP_RST) { tcpClose(*c); return; }

    switch (c->state) {
        case Tcp::Connecting:
            return;                                     // (a repeated SYN: the host is still connecting)
        case Tcp::SynRcvd:
            if ((flags & TCP_SYN) && !(flags & TCP_ACK)) {   // our SYN-ACK was lost
                sendTcp(*c, TCP_SYN | TCP_ACK, c->iss, nullptr, 0, true);
                return;
            }
            if (!(flags & TCP_ACK) || ack != c->iss + 1) return;
            c->state = Tcp::Established;
            c->sndUna = c->sndNxt = c->iss + 1;
            c->rtoAt = 0; c->retries = 0; c->rto = RTO_MIN;
            break;
        case Tcp::SynSent:                              // a forwarded connection: the guest answers
            if ((flags & (TCP_SYN | TCP_ACK)) != (TCP_SYN | TCP_ACK) || ack != c->iss + 1) return;
            c->rcvNxt = seq + 1;
            c->mss = std::max<uint16_t>(64, std::min<uint16_t>(mss, 1460));
            c->sndUna = c->sndNxt = c->iss + 1;
            c->sndWnd = win;
            c->state = Tcp::Established;
            c->rtoAt = 0; c->retries = 0; c->rto = RTO_MIN;
            sendTcp(*c, TCP_ACK, c->sndNxt, nullptr, 0);
            return;
        case Tcp::Established:
            if (flags & TCP_SYN) { sendTcp(*c, TCP_ACK, c->sndNxt, nullptr, 0); return; }
            break;
    }

    // what the guest acknowledges
    if (flags & TCP_ACK) {
        const uint32_t acked = ack - c->sndUna, outstanding = c->sndNxt - c->sndUna;
        if (acked > 0 && acked <= outstanding) {
            const size_t d = std::min<size_t>(acked, c->unacked.size());
            c->unacked.erase(c->unacked.begin(), c->unacked.begin() + (long)d);
            if (c->finSent && ack == c->sndNxt) c->finAcked = true;
            c->sndUna = ack;
            c->retries = 0;
            c->rto = RTO_MIN;
            c->rtoAt = c->sndUna != c->sndNxt ? now + c->rto : 0;
        }
        c->sndWnd = win;
    }
    // what it sends, in order
    if (dlen || (flags & TCP_FIN)) {
        if (seq == c->rcvNxt && !c->guestFin) {
            const size_t take = std::min(dlen, RCV_BUF - std::min(RCV_BUF, c->toHost.size()));
            c->toHost.insert(c->toHost.end(), data, data + take);
            c->rcvNxt += (uint32_t)take;
            if ((flags & TCP_FIN) && take == dlen) { c->rcvNxt += 1; c->guestFin = true; }
        }
        sendTcp(*c, TCP_ACK, c->sndNxt, nullptr, 0);   // (a duplicate ACK when out of order)
    }
    tcpPump(*c, now);
}

void UserNet::tcpClose(Tcp& c) {
    if (c.fd >= 0) ::close(c.fd);
    c.fd = -1;
    c.dead = true;
}

// host-side writes, then data and FIN to the guest
void UserNet::tcpPump(Tcp& c, uint64_t now) {
    if (c.dead || c.state != Tcp::Established) return;
    const uint16_t before = c.advWnd;
    while (!c.toHost.empty()) {
        const ssize_t w = ::send(c.fd, c.toHost.data(), c.toHost.size(), MSG_NOSIGNAL);
        if (w <= 0) break;
        c.toHost.erase(c.toHost.begin(), c.toHost.begin() + w);
    }
    if (c.toHost.empty() && c.guestFin && !c.shutWr) { ::shutdown(c.fd, SHUT_WR); c.shutWr = true; }
    // a window the guest saw closing has opened again
    if (before < c.mss && c.window() >= c.mss) sendTcp(c, TCP_ACK, c.sndNxt, nullptr, 0);
    tcpTransmit(c, now, false);
    if (c.finSent && c.finAcked && c.guestFin && c.toHost.empty()) tcpClose(c);
}

void UserNet::tcpTransmit(Tcp& c, uint64_t now, bool retransmit) {
    if (c.state != Tcp::Established) return;
    if (retransmit) { c.sndNxt = c.sndUna; c.finSent = false; }
    size_t off = c.sndNxt - c.sndUna;
    uint8_t buf[1460];
    if (retransmit && c.sndWnd == 0 && !c.unacked.empty()) {
        buf[0] = c.unacked[0];                          // a window probe
        sendTcp(c, TCP_ACK | TCP_PSH, c.sndNxt, buf, 1);
        c.sndNxt += 1;
        off = 1;
    }
    while (off < c.unacked.size()) {
        const int64_t room = (int64_t)(uint32_t)(c.sndUna + c.sndWnd - c.sndNxt);
        if (!seqGt(c.sndUna + c.sndWnd, c.sndNxt) || room <= 0) break;
        const size_t k = std::min<size_t>({(size_t)c.mss, c.unacked.size() - off, (size_t)room});
        for (size_t i = 0; i < k; i++) buf[i] = c.unacked[off + i];
        sendTcp(c, TCP_ACK | TCP_PSH, c.sndNxt, buf, k);
        c.sndNxt += (uint32_t)k;
        off += k;
    }
    if (c.hostEof && !c.finSent && off == c.unacked.size()) {
        sendTcp(c, TCP_FIN | TCP_ACK, c.sndNxt, nullptr, 0);
        c.sndNxt += 1;
        c.finSent = true;
    }
    if ((c.sndNxt != c.sndUna || (!c.unacked.empty() && c.sndWnd == 0)) && !c.rtoAt) c.rtoAt = now + c.rto;
}

// ---------------------------------------------------------------------------
// Host sockets, timers
// ---------------------------------------------------------------------------

void UserNet::poll(uint64_t now) {
    m_now = now;
    std::vector<pollfd> fds;
    enum Kind { FWD, UDP, PING, TCP };
    std::vector<std::pair<Kind, void*>> who;
    for (auto& f : m_forwards) { fds.push_back({f.fd, POLLIN, 0}); who.push_back({FWD, &f}); }
    for (auto& u : m_udp) { fds.push_back({u.second->fd, POLLIN, 0}); who.push_back({UDP, u.second.get()}); }
    if (m_pingFd >= 0) { fds.push_back({m_pingFd, POLLIN, 0}); who.push_back({PING, nullptr}); }
    for (auto& c : m_tcp) {
        if (c->dead) continue;
        short ev = 0;
        if (c->state == Tcp::Connecting) ev = POLLOUT;
        else if (c->state == Tcp::Established) {
            if (!c->hostEof && c->unacked.size() < MAX_UNACKED) ev |= POLLIN;
            if (!c->toHost.empty()) ev |= POLLOUT;
        }
        if (!ev) continue;
        fds.push_back({c->fd, ev, 0});
        who.push_back({TCP, c.get()});
    }
    if (!fds.empty() && ::poll(fds.data(), fds.size(), 0) > 0) {
        for (size_t i = 0; i < fds.size(); i++) {
            const short re = fds[i].revents;
            if (!re) continue;
            uint8_t buf[2048];
            switch (who[i].first) {
                case FWD: {
                    auto& f = *(Forward*)who[i].second;
                    const int cfd = ::accept4(f.fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
                    if (cfd < 0) break;
                    if (!m_guestIp || !m_haveGuestMac) { ::close(cfd); break; }   // no guest yet
                    auto nc = std::make_unique<Tcp>();
                    nc->fd = cfd;
                    nc->gIp = m_guestIp; nc->gPort = f.guestPort;
                    nc->rIp = GATEWAY; nc->rPort = m_nextForwardPort;
                    m_nextForwardPort = m_nextForwardPort >= 60000 ? 40000 : m_nextForwardPort + 1;
                    nc->iss = m_issNext; m_issNext += 0x01000000;
                    nc->sndUna = nc->iss; nc->sndNxt = nc->iss + 1;
                    nc->state = Tcp::SynSent;
                    nc->created = now;
                    nc->rtoAt = now + nc->rto;
                    sendTcp(*nc, TCP_SYN, nc->iss, nullptr, 0, true);
                    m_tcp.push_back(std::move(nc));
                    break;
                }
                case UDP: {
                    auto& u = *(Udp*)who[i].second;
                    for (int k = 0; k < 16; k++) {
                        sockaddr_in from{};
                        socklen_t fl = sizeof from;
                        const ssize_t r = ::recvfrom(u.fd, buf, sizeof buf, 0, (sockaddr*)&from, &fl);
                        if (r < 0) break;
                        if ((size_t)r > 1472) continue;             // (would need fragments)
                        const uint32_t hip = ntohl(from.sin_addr.s_addr);
                        const uint16_t hport = ntohs(from.sin_port);
                        auto d = u.dests.find((uint64_t)hip << 16 | hport);
                        const uint32_t srcIp = guestAddrFor(hip, d != u.dests.end() ? d->second : 0);
                        std::vector<uint8_t> pkt(8 + (size_t)r);
                        wr16(&pkt[0], hport); wr16(&pkt[2], u.gPort); wr16(&pkt[4], (uint16_t)pkt.size());
                        std::memcpy(&pkt[8], buf, (size_t)r);
                        uint16_t cs = l4sum(srcIp, u.gIp, 17, pkt.data(), pkt.size());
                        wr16(&pkt[6], cs ? cs : 0xFFFF);
                        sendIp(17, srcIp, u.gIp, pkt);
                        u.lastUs = now;
                    }
                    break;
                }
                case PING: {
                    for (int k = 0; k < 16; k++) {
                        sockaddr_in from{};
                        socklen_t fl = sizeof from;
                        const ssize_t r = ::recvfrom(m_pingFd, buf, sizeof buf, 0, (sockaddr*)&from, &fl);
                        if (r < 8) break;
                        if (buf[0] != 0) continue;
                        auto it = m_pings.find(rd16(buf + 6));
                        if (it == m_pings.end() || !m_guestIp) continue;
                        std::vector<uint8_t> e(buf, buf + r);
                        wr16(&e[4], it->second.guestId);
                        wr16(&e[6], it->second.guestSeq);
                        e[2] = e[3] = 0;
                        wr16(&e[2], fold(sumBytes(e.data(), e.size())));
                        sendIp(1, it->second.guestDst, m_guestIp, e);
                        m_pings.erase(it);
                    }
                    break;
                }
                case TCP: {
                    auto& c = *(Tcp*)who[i].second;
                    if (c.state == Tcp::Connecting) {
                        int err = 0;
                        socklen_t el = sizeof err;
                        ::getsockopt(c.fd, SOL_SOCKET, SO_ERROR, &err, &el);
                        if (err) {
                            tcpRst(c.rIp, c.rPort, c.gIp, c.gPort, 0, c.rcvNxt, true);
                            tcpClose(c);
                            break;
                        }
                        c.state = Tcp::SynRcvd;
                        c.sndNxt = c.iss + 1;
                        c.rtoAt = now + c.rto;
                        sendTcp(c, TCP_SYN | TCP_ACK, c.iss, nullptr, 0, true);
                        break;
                    }
                    if (re & (POLLIN | POLLHUP | POLLERR)) {
                        const size_t space = MAX_UNACKED - std::min(MAX_UNACKED, c.unacked.size());
                        const ssize_t r = space ? ::recv(c.fd, buf, std::min(space, sizeof buf), 0) : -1;
                        if (r > 0) c.unacked.insert(c.unacked.end(), buf, buf + r);
                        else if (r == 0) c.hostEof = true;
                        else if (space && errno != EAGAIN && errno != EWOULDBLOCK) {
                            tcpRst(c.rIp, c.rPort, c.gIp, c.gPort, c.sndNxt, c.rcvNxt, true);
                            tcpClose(c);
                            break;
                        }
                    }
                    tcpPump(c, now);
                    break;
                }
            }
        }
    }
    // timers
    for (auto& cp : m_tcp) {
        Tcp& c = *cp;
        if (c.dead) continue;
        if (c.state == Tcp::Connecting && now - c.created > CONNECT_LIMIT) {
            tcpRst(c.rIp, c.rPort, c.gIp, c.gPort, 0, c.rcvNxt, true);
            tcpClose(c);
            continue;
        }
        if (!c.rtoAt || now < c.rtoAt) continue;
        if (++c.retries > MAX_RETRIES) {
            tcpRst(c.rIp, c.rPort, c.gIp, c.gPort, c.sndNxt, c.rcvNxt, true);
            tcpClose(c);
            continue;
        }
        c.rto = std::min(c.rto * 2, RTO_MAX);
        c.rtoAt = now + c.rto;
        if (c.state == Tcp::SynRcvd) sendTcp(c, TCP_SYN | TCP_ACK, c.iss, nullptr, 0, true);
        else if (c.state == Tcp::SynSent) sendTcp(c, TCP_SYN, c.iss, nullptr, 0, true);
        else { c.rtoAt = 0; tcpTransmit(c, now, true); if (!c.rtoAt && c.sndNxt != c.sndUna) c.rtoAt = now + c.rto; }
    }
    m_tcp.erase(std::remove_if(m_tcp.begin(), m_tcp.end(), [](const std::unique_ptr<Tcp>& c) { return c->dead; }),
                m_tcp.end());
    for (auto it = m_udp.begin(); it != m_udp.end();) {
        if (now - it->second->lastUs > UDP_IDLE) { ::close(it->second->fd); it = m_udp.erase(it); }
        else ++it;
    }
    for (auto it = m_pings.begin(); it != m_pings.end();)
        it = now - it->second.lastUs > PING_IDLE ? m_pings.erase(it) : std::next(it);
}

bool UserNet::addForward(uint16_t hostPort, uint16_t guestPort, std::string& err, const std::string& hostAddr) {
    in_addr a{};
    if (inet_pton(AF_INET, hostAddr.c_str(), &a) != 1) { err = "not an IPv4 address: " + hostAddr; return false; }
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) { err = std::strerror(errno); return false; }
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in sa = sockAddr(ntohl(a.s_addr), hostPort);
    if (::bind(fd, (sockaddr*)&sa, sizeof sa) < 0 || ::listen(fd, 8) < 0) {
        err = hostAddr + ":" + std::to_string(hostPort) + ": " + std::strerror(errno);
        ::close(fd);
        return false;
    }
    m_forwards.push_back({fd, hostPort, guestPort, hostAddr});
    return true;
}

std::vector<std::string> UserNet::status() const {
    std::vector<std::string> s;
    s.push_back("Router " + ipStr(GATEWAY) + " (the host), DNS " + ipStr(DNS) + " (host resolver " +
                ipStr(m_resolver) + "), DHCP gives " + ipStr(GUEST));
    char mac[32];
    std::snprintf(mac, sizeof mac, "%02X:%02X:%02X:%02X:%02X:%02X", m_guestMac[0], m_guestMac[1],
                  m_guestMac[2], m_guestMac[3], m_guestMac[4], m_guestMac[5]);
    s.push_back(std::string("Guest: ") + (m_haveGuestMac ? mac : "not seen yet") +
                (m_guestIp ? ", " + ipStr(m_guestIp) : ""));
    for (const auto& c : m_tcp) {
        if (c->dead) continue;
        static const char* names[] = {"connecting", "SYN-ACK sent", "SYN sent", "established"};
        s.push_back("TCP " + ipStr(c->gIp) + ":" + std::to_string(c->gPort) + " <-> " + ipStr(c->rIp) + ":" +
                    std::to_string(c->rPort) + " " + names[c->state]);
    }
    if (!m_udp.empty()) s.push_back("UDP flows: " + std::to_string(m_udp.size()));
    for (const auto& f : m_forwards)
        s.push_back("Forward tcp " + f.addr + ":" + std::to_string(f.hostPort) + " -> guest port " +
                    std::to_string(f.guestPort));
    return s;
}
