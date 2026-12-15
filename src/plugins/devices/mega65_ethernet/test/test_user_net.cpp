#include "test_harness.h"
#include "plugins/devices/mega65_ethernet/main/user_net.h"
#include <arpa/inet.h>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace {

const uint8_t GMAC[6] = {0x02, 0x47, 0x53, 0x65, 0x65, 0x65};
constexpr uint32_t GIP = UserNet::GUEST, GW = UserNet::GATEWAY;

void w16(std::vector<uint8_t>& v, size_t o, uint16_t x) { v[o] = (uint8_t)(x >> 8); v[o + 1] = (uint8_t)x; }
void w32(std::vector<uint8_t>& v, size_t o, uint32_t x) { w16(v, o, (uint16_t)(x >> 16)); w16(v, o + 2, (uint16_t)x); }
uint16_t r16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
uint32_t r32(const uint8_t* p) { return (uint32_t)r16(p) << 16 | r16(p + 2); }
uint32_t sum(const uint8_t* p, size_t n, uint32_t s = 0) {
    for (size_t i = 0; i + 1 < n; i += 2) s += (uint32_t)(p[i] << 8 | p[i + 1]);
    if (n & 1) s += (uint32_t)(p[n - 1] << 8);
    return s;
}
uint16_t fold(uint32_t s) { while (s >> 16) s = (s & 0xFFFF) + (s >> 16); return (uint16_t)~s; }
uint16_t l4sum(uint32_t src, uint32_t dst, uint8_t proto, const std::vector<uint8_t>& d) {
    std::vector<uint8_t> ph(12, 0);
    w32(ph, 0, src); w32(ph, 4, dst); ph[9] = proto; w16(ph, 10, (uint16_t)d.size());
    return fold(sum(d.data(), d.size(), sum(ph.data(), 12)));
}

std::vector<uint8_t> ethFrame(uint16_t type, const std::vector<uint8_t>& payload, bool broadcast = false) {
    std::vector<uint8_t> f(14);
    for (int i = 0; i < 6; i++) { f[i] = broadcast ? 0xFF : UserNet::GATEWAY_MAC[i]; f[6 + i] = GMAC[i]; }
    w16(f, 12, type);
    f.insert(f.end(), payload.begin(), payload.end());
    return f;
}
std::vector<uint8_t> ipFrame(uint8_t proto, uint32_t src, uint32_t dst, const std::vector<uint8_t>& l4) {
    std::vector<uint8_t> ip(20, 0);
    ip[0] = 0x45; w16(ip, 2, (uint16_t)(20 + l4.size())); ip[8] = 64; ip[9] = proto;
    w32(ip, 12, src); w32(ip, 16, dst);
    w16(ip, 10, fold(sum(ip.data(), 20)));
    ip.insert(ip.end(), l4.begin(), l4.end());
    return ethFrame(0x0800, ip, dst == 0xFFFFFFFF);
}
std::vector<uint8_t> udpFrame(uint32_t src, uint32_t dst, uint16_t sp, uint16_t dp, const std::string& data) {
    std::vector<uint8_t> u(8);
    w16(u, 0, sp); w16(u, 2, dp); w16(u, 4, (uint16_t)(8 + data.size()));
    u.insert(u.end(), data.begin(), data.end());
    w16(u, 6, l4sum(src, dst, 17, u));
    return ipFrame(17, src, dst, u);
}
std::vector<uint8_t> tcpFrame(uint16_t sp, uint16_t dp, uint32_t seq, uint32_t ack, uint8_t flags,
                              const std::string& data = "", uint32_t dst = GW, uint16_t win = 8192) {
    const bool syn = flags & 0x02;
    std::vector<uint8_t> t(syn ? 24 : 20, 0);
    w16(t, 0, sp); w16(t, 2, dp); w32(t, 4, seq); w32(t, 8, ack);
    t[12] = (uint8_t)((t.size() / 4) << 4); t[13] = flags; w16(t, 14, win);
    if (syn) { t[20] = 2; t[21] = 4; w16(t, 22, 1000); }
    t.insert(t.end(), data.begin(), data.end());
    w16(t, 16, l4sum(GIP, dst, 6, t));
    return ipFrame(6, GIP, dst, t);
}

struct Pkt {
    uint16_t type = 0;
    uint8_t proto = 0, flags = 0;
    uint32_t src = 0, dst = 0, seq = 0, ack = 0;
    uint16_t sport = 0, dport = 0, win = 0, mss = 0;
    std::vector<uint8_t> data, raw;
    bool sumsOk = false;
};
Pkt parse(const std::vector<uint8_t>& f) {
    Pkt p;
    p.raw = f;
    p.type = r16(&f[12]);
    if (p.type != 0x0800) return p;
    const uint8_t* ip = &f[14];
    const size_t ihl = (ip[0] & 15) * 4, total = r16(ip + 2);
    p.proto = ip[9]; p.src = r32(ip + 12); p.dst = r32(ip + 16);
    std::vector<uint8_t> l4(ip + ihl, ip + total);
    bool ok = fold(sum(ip, ihl)) == 0;
    if (p.proto == 6) {
        p.sport = r16(&l4[0]); p.dport = r16(&l4[2]); p.seq = r32(&l4[4]); p.ack = r32(&l4[8]);
        p.flags = l4[13]; p.win = r16(&l4[14]);
        const size_t hl = (l4[12] >> 4) * 4;
        if (hl >= 24 && l4[20] == 2) p.mss = r16(&l4[22]);
        p.data.assign(l4.begin() + hl, l4.end());
        ok = ok && l4sum(p.src, p.dst, 6, l4) == 0;
    } else if (p.proto == 17) {
        p.sport = r16(&l4[0]); p.dport = r16(&l4[2]);
        p.data.assign(l4.begin() + 8, l4.end());
        ok = ok && l4sum(p.src, p.dst, 17, l4) == 0;
    } else {
        p.data = l4;
        ok = ok && fold(sum(l4.data(), l4.size())) == 0;
    }
    p.sumsOk = ok;
    return p;
}

struct Rig {
    UserNet net;
    uint64_t now = 1000000;
    void send(const std::vector<uint8_t>& f) { net.guestFrame(f.data(), f.size(), now); }
    std::vector<Pkt> take() {
        std::vector<Pkt> v;
        for (auto& f : net.takeFrames()) v.push_back(parse(f));
        return v;
    }
    /** Poll (1 ms of emulated time a round) until a frame matches. */
    bool waitFor(Pkt& out, const std::function<bool(const Pkt&)>& pred, int rounds = 2000) {
        for (int i = 0; i < rounds; i++) {
            now += 1000;
            net.poll(now);
            for (auto& p : take()) if (pred(p)) { out = p; return true; }
            usleep(500);
        }
        return false;
    }
    /** Poll a while, collecting everything. */
    void settle(std::vector<Pkt>& got, int rounds = 20) {
        for (int i = 0; i < rounds; i++) {
            now += 1000;
            net.poll(now);
            for (auto& p : take()) got.push_back(p);
            usleep(500);
        }
    }
};

int listener(uint16_t& port, int type = SOCK_STREAM) {
    const int fd = ::socket(AF_INET, type, 0);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(0x7F000001);
    ::bind(fd, (sockaddr*)&sa, sizeof sa);
    if (type == SOCK_STREAM) ::listen(fd, 4);
    socklen_t l = sizeof sa;
    ::getsockname(fd, (sockaddr*)&sa, &l);
    port = ntohs(sa.sin_port);
    return fd;
}
uint16_t freePort() { uint16_t p; ::close(listener(p)); return p; }

} // namespace

// ARP: every address but the asker's own; DHCP: OFFER / ACK of 10.0.2.15
// with the router and DNS; ICMP echo to the router is answered
TEST_CASE(user_net_arp_dhcp_icmp) {
    Rig r;
    auto arpReq = [&](uint32_t spa, uint32_t tpa) {
        std::vector<uint8_t> a(28, 0);
        w16(a, 0, 1); w16(a, 2, 0x0800); a[4] = 6; a[5] = 4; w16(a, 6, 1);
        std::memcpy(&a[8], GMAC, 6); w32(a, 14, spa); w32(a, 24, tpa);
        r.send(ethFrame(0x0806, a, true));
        return r.take();
    };
    auto rep = arpReq(GIP, GW);
    ASSERT_EQ((int)rep.size(), 1);
    ASSERT_EQ((int)rep[0].type, 0x0806);
    ASSERT(std::memcmp(&rep[0].raw[22], UserNet::GATEWAY_MAC, 6) == 0);   // sender MAC
    ASSERT_EQ(r32(&rep[0].raw[28]), GW);
    ASSERT(std::memcmp(&rep[0].raw[0], GMAC, 6) == 0);
    ASSERT_EQ((int)arpReq(GIP, 0xC0A80001).size(), 1);       // any gateway set by hand
    ASSERT_EQ((int)arpReq(0, GIP).size(), 0);                 // a probe
    ASSERT_EQ((int)arpReq(GIP, GIP).size(), 0);               // gratuitous

    auto dhcpMsg = [&](uint8_t type) {
        std::vector<uint8_t> b(240, 0);
        b[0] = 1; b[1] = 1; b[2] = 6; w32(b, 4, 0x12345678);
        std::memcpy(&b[28], GMAC, 6);
        w32(b, 236, 0x63825363);
        b.push_back(53); b.push_back(1); b.push_back(type); b.push_back(255);
        std::string s(b.begin(), b.end());
        r.send(udpFrame(0, 0xFFFFFFFF, 68, 67, s));
        auto v = r.take();
        ASSERT_EQ((int)v.size(), 1);
        return v[0];
    };
    for (uint8_t t : {(uint8_t)1, (uint8_t)3}) {
        Pkt o = dhcpMsg(t);
        ASSERT(o.sumsOk);
        ASSERT_EQ((int)o.sport, 67);
        ASSERT_EQ((int)o.dport, 68);
        ASSERT_EQ(r32(&o.data[4]), 0x12345678u);
        ASSERT_EQ(r32(&o.data[16]), GIP);                     // yiaddr
        // options: message type OFFER (2) / ACK (5), router, DNS
        int type = 0; uint32_t router = 0, dns = 0;
        for (size_t i = 240; i < o.data.size() && o.data[i] != 255; i += 2 + o.data[i + 1]) {
            if (o.data[i] == 53) type = o.data[i + 2];
            if (o.data[i] == 3) router = r32(&o.data[i + 2]);
            if (o.data[i] == 6) dns = r32(&o.data[i + 2]);
        }
        ASSERT_EQ(type, t == 1 ? 2 : 5);
        ASSERT_EQ(router, GW);
        ASSERT_EQ(dns, UserNet::DNS);
    }

    std::vector<uint8_t> echo = {8, 0, 0, 0, 0x12, 0x34, 0, 7, 'p', 'i', 'n', 'g'};
    w16(echo, 2, fold(sum(echo.data(), echo.size())));
    r.send(ipFrame(1, GIP, GW, echo));
    auto e = r.take();
    ASSERT_EQ((int)e.size(), 1);
    ASSERT(e[0].sumsOk);
    ASSERT_EQ((int)e[0].data[0], 0);                          // echo reply
    ASSERT_EQ(e[0].src, GW);
    ASSERT_EQ((int)r16(&e[0].data[4]), 0x1234);
    ASSERT_EQ((int)e[0].data[11], 'g');
}

// UDP to 10.0.2.2 reaches the host's 127.0.0.1; the answer comes back from
// 10.0.2.2
TEST_CASE(user_net_udp) {
    Rig r;
    uint16_t port;
    const int srv = listener(port, SOCK_DGRAM);
    r.send(udpFrame(GIP, GW, 5000, port, "query"));
    char buf[64];
    sockaddr_in from{};
    socklen_t fl = sizeof from;
    timeval tv{2, 0};
    ::setsockopt(srv, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    const ssize_t n = ::recvfrom(srv, buf, sizeof buf, 0, (sockaddr*)&from, &fl);
    ASSERT_EQ((int)n, 5);
    ASSERT(std::memcmp(buf, "query", 5) == 0);
    ::sendto(srv, "answer", 6, 0, (sockaddr*)&from, fl);
    Pkt p;
    ASSERT(r.waitFor(p, [](const Pkt& x) { return x.proto == 17; }));
    ASSERT(p.sumsOk);
    ASSERT_EQ(p.src, GW);
    ASSERT_EQ((int)p.sport, (int)port);
    ASSERT_EQ(p.dst, GIP);
    ASSERT_EQ((int)p.dport, 5000);
    ASSERT_EQ(std::string(p.data.begin(), p.data.end()), std::string("answer"));
    ::close(srv);
}

// A guest connection: SYN-ACK once the host connects, data both ways (and a
// retransmission when the guest does not acknowledge), FINs both ways
TEST_CASE(user_net_tcp_outbound) {
    Rig r;
    uint16_t port;
    const int lfd = listener(port);
    const uint32_t gseq = 1000;
    r.send(tcpFrame(3000, port, gseq, 0, 0x02));
    Pkt sa;
    ASSERT(r.waitFor(sa, [](const Pkt& x) { return x.proto == 6; }));
    ASSERT(sa.sumsOk);
    ASSERT_EQ((int)sa.flags, 0x12);                           // SYN ACK
    ASSERT_EQ(sa.ack, gseq + 1);
    ASSERT_EQ((int)sa.mss, 1460);
    ASSERT_EQ(sa.src, GW);
    const uint32_t rseq = sa.seq + 1;
    r.send(tcpFrame(3000, port, gseq + 1, rseq, 0x10));       // ACK
    r.send(tcpFrame(3000, port, gseq + 1, rseq, 0x18, "hello"));
    auto acks = r.take();
    ASSERT_EQ((int)acks.size(), 1);
    ASSERT_EQ(acks[0].ack, gseq + 6);
    const int cfd = ::accept(lfd, nullptr, nullptr);
    ASSERT(cfd >= 0);
    std::vector<Pkt> junk;
    r.settle(junk, 5);
    char buf[64];
    ASSERT_EQ((int)::recv(cfd, buf, sizeof buf, MSG_DONTWAIT), 5);
    ASSERT(std::memcmp(buf, "hello", 5) == 0);

    ::send(cfd, "world!", 6, 0);
    Pkt d;
    ASSERT(r.waitFor(d, [](const Pkt& x) { return x.proto == 6 && !x.data.empty(); }));
    ASSERT_EQ(d.seq, rseq);
    ASSERT_EQ(std::string(d.data.begin(), d.data.end()), std::string("world!"));
    // not acknowledged: sent again after the retransmission timeout
    Pkt again;
    ASSERT(r.waitFor(again, [](const Pkt& x) { return x.proto == 6 && !x.data.empty(); }, 1000));
    ASSERT_EQ(again.seq, rseq);
    r.send(tcpFrame(3000, port, gseq + 6, rseq + 6, 0x10));

    ::close(cfd);                                             // the host closes: FIN
    Pkt fin;
    ASSERT(r.waitFor(fin, [](const Pkt& x) { return x.proto == 6 && (x.flags & 0x01); }));
    ASSERT_EQ(fin.seq, rseq + 6);
    r.send(tcpFrame(3000, port, gseq + 6, rseq + 7, 0x11));   // the guest's FIN, acking ours
    auto last = r.take();
    ASSERT_EQ((int)last.size(), 1);
    ASSERT_EQ(last[0].ack, gseq + 7);
    bool open = false;
    for (const auto& s : r.net.status()) if (s.rfind("TCP ", 0) == 0) open = true;
    ASSERT(!open);
    ::close(lfd);
}

// Nobody listening: the guest's SYN gets a RST; a segment of no connection too
TEST_CASE(user_net_tcp_refused) {
    Rig r;
    const uint16_t port = freePort();
    r.send(tcpFrame(3001, port, 50, 0, 0x02));
    Pkt rst;
    ASSERT(r.waitFor(rst, [](const Pkt& x) { return x.proto == 6; }));
    ASSERT_EQ((int)(rst.flags & 0x14), 0x14);
    ASSERT_EQ(rst.ack, 51u);
    r.send(tcpFrame(3002, port, 70, 1234, 0x10, "x"));
    auto v = r.take();
    ASSERT_EQ((int)v.size(), 1);
    ASSERT_EQ((int)v[0].flags, 0x04);
    ASSERT_EQ(v[0].seq, 1234u);
}

// A forwarded port: a host connection becomes a SYN from 10.0.2.2 to the
// guest's port; data flows both ways
TEST_CASE(user_net_tcp_forward) {
    Rig r;
    const uint16_t hostPort = freePort();
    std::string err;
    ASSERT(r.net.addForward(hostPort, 23, err));
    r.send(udpFrame(GIP, GW, 7, 9, "hi"));                    // the router learns the guest
    r.take();
    const int cl = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(0x7F000001);
    sa.sin_port = htons(hostPort);
    ::connect(cl, (sockaddr*)&sa, sizeof sa);
    Pkt syn;
    ASSERT(r.waitFor(syn, [](const Pkt& x) { return x.proto == 6 && (x.flags & 0x02); }));
    ASSERT_EQ((int)syn.dport, 23);
    ASSERT_EQ(syn.src, GW);
    ASSERT_EQ(syn.dst, GIP);
    const uint16_t rport = syn.sport;
    auto gtcp = [&](uint32_t seq, uint32_t ack, uint8_t fl, const std::string& d = "") {
        std::vector<uint8_t> f = tcpFrame(23, rport, seq, ack, fl, d);
        r.send(f);
    };
    gtcp(9000, syn.seq + 1, 0x12);                            // SYN ACK
    auto ack = r.take();
    ASSERT_EQ((int)ack.size(), 1);
    ASSERT_EQ((int)ack[0].flags, 0x10);
    ASSERT_EQ(ack[0].ack, 9001u);
    ::send(cl, "login:", 6, 0);
    Pkt d;
    ASSERT(r.waitFor(d, [](const Pkt& x) { return x.proto == 6 && !x.data.empty(); }));
    ASSERT_EQ(std::string(d.data.begin(), d.data.end()), std::string("login:"));
    gtcp(9001, d.seq + 6, 0x18, "READY.");
    std::vector<Pkt> junk;
    r.settle(junk, 5);
    char buf[16];
    ASSERT_EQ((int)::recv(cl, buf, sizeof buf, MSG_DONTWAIT), 6);
    ASSERT(std::memcmp(buf, "READY.", 6) == 0);
    ::close(cl);
}
