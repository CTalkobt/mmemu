#include "network_target.h"
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#if defined(__linux__)
#include <netpacket/packet.h>
#elif defined(__APPLE__)
#include <net/if_dl.h>
#endif

namespace {
const char* const IDENTIFICATION = "ULTIMATE-II NETWORK INTERFACE V1.0";
const char* const ST_OK = "00,OK";
const char* const ST_INVALID = "81,INVALID PARAMS";
const char* const ST_RANGE = "82,PARAMETER(S) OUT OF RANGE";
const char* const ST_NO_INTERFACE = "83,INTERFACE NOT AVAILABLE";
const char* const ST_UNRESOLVED = "84,UNRESOLVED HOST";
const char* const ST_NO_SOCKET = "85,ERROR OPENING SOCKET";
const char* const ST_CLOSED = "01,CONNECTION CLOSED BY HOST";
const char* const ST_NO_MORE = "03,MORE DATA NOT SUPPORTED";
const char* const ST_INTERNAL = "86,INTERNAL ERROR";
const char* const ST_PORT_IN_USE = "89,PORT IN USE";
const char* const ST_UNKNOWN = "21,UNKNOWN COMMAND";

constexpr int SLICE_MS = 100;                       // SOCKET_SLICE_MS
constexpr int SEND_NOMEM_MS = 1000;                 // NET_SEND_NOMEM_MS
constexpr uint8_t NO_REPLY = 0x80;                  // CMD_IF_NO_REPLY

// Local UDP ports the firmware's own services bind (reserved_udp_ports)
const uint16_t RESERVED_UDP[] = {64, 68, 53248};

#if defined(MSG_NOSIGNAL)
constexpr int SEND_FLAGS = MSG_NOSIGNAL;
#else
constexpr int SEND_FLAGS = 0;
#endif

UciReply reply(const std::string& status, std::vector<uint8_t> data = {}) {
    UciReply r;
    r.data = std::move(data);
    r.status = status;
    return r;
}

std::vector<uint8_t> count2(int n) { return {(uint8_t)(n & 0xFF), (uint8_t)((n >> 8) & 0xFF)}; }

std::string withErrno(const char* what, int hostErrno) {
    return std::string(what) + std::to_string(NetworkTarget::deviceErrno(hostErrno));
}

void noSigPipe(int fd) {
#if defined(SO_NOSIGPIPE)
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#else
    (void)fd;
#endif
}
}  // namespace

// newlib's sys/errno.h, the numbers the firmware's sprintf("%d", errno) shows
int NetworkTarget::deviceErrno(int e) {
    switch (e) {
        case EPERM: return 1;
        case ENOENT: return 2;
        case EINTR: return 4;
        case EIO: return 5;
        case EBADF: return 9;
        case EAGAIN: return 11;
#if EWOULDBLOCK != EAGAIN
        case EWOULDBLOCK: return 11;
#endif
        case ENOMEM: return 12;
        case EACCES: return 13;
        case EFAULT: return 14;
        case EBUSY: return 16;
        case EEXIST: return 17;
        case EINVAL: return 22;
        case ENFILE: return 23;
        case EMFILE: return 24;
        case EPIPE: return 32;
        case ECONNRESET: return 104;
        case ENOBUFS: return 105;
        case EAFNOSUPPORT: return 106;
        case EPROTOTYPE: return 107;
        case ENOTSOCK: return 108;
        case ENOPROTOOPT: return 109;
        case ESHUTDOWN: return 110;
        case ECONNREFUSED: return 111;
        case EADDRINUSE: return 112;
        case ECONNABORTED: return 113;
        case ENETUNREACH: return 114;
        case ENETDOWN: return 115;
        case ETIMEDOUT: return 116;
        case EHOSTDOWN: return 117;
        case EHOSTUNREACH: return 118;
        case EINPROGRESS: return 119;
        case EALREADY: return 120;
        case EDESTADDRREQ: return 121;
        case EMSGSIZE: return 122;
        case EPROTONOSUPPORT: return 123;
        case EADDRNOTAVAIL: return 125;
        case ENETRESET: return 126;
        case EISCONN: return 127;
        case ENOTCONN: return 128;
        default: return e;
    }
}

NetworkTarget::NetworkTarget() = default;

NetworkTarget::~NetworkTarget() {
    {
        std::lock_guard<std::mutex> l(m_mx);
        m_quit = true;
        for (auto& j : m_queue)
            if (j) j->cancel = true;
        if (m_current) m_current->cancel = true;
    }
    m_cv.notify_all();
    if (m_thread.joinable()) m_thread.join();
    closeAll();
}

std::string NetworkTarget::summary() const {
    if (!m_enabled) return "off (uci network on)";
    uint8_t ip[12], mac[6];
    if (!interfaceInfo(ip, mac)) return "on, no host interface";
    char buf[96];
    snprintf(buf, sizeof buf, "on, %u.%u.%u.%u, %d socket%s", ip[0], ip[1], ip[2], ip[3], socketCount(),
             socketCount() == 1 ? "" : "s");
    return buf;
}

// The host's first IPv4 interface that is up, not the loopback: its address,
// netmask and (Linux) default gateway, and its MAC
bool NetworkTarget::interfaceInfo(uint8_t ip[12], uint8_t mac[6]) const {
    memset(ip, 0, 12);
    memset(mac, 0, 6);
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return false;
    std::string name;
    for (ifaddrs* a = list; a; a = a->ifa_next) {
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET) continue;
        if (!(a->ifa_flags & IFF_UP) || (a->ifa_flags & IFF_LOOPBACK)) continue;
        memcpy(ip, &((sockaddr_in*)a->ifa_addr)->sin_addr, 4);
        if (a->ifa_netmask) memcpy(ip + 4, &((sockaddr_in*)a->ifa_netmask)->sin_addr, 4);
        name = a->ifa_name;
        break;
    }
    for (ifaddrs* a = list; a && !name.empty(); a = a->ifa_next) {
        if (!a->ifa_addr || name != a->ifa_name) continue;
#if defined(__linux__)
        if (a->ifa_addr->sa_family == AF_PACKET) {
            auto* ll = (sockaddr_ll*)a->ifa_addr;
            if (ll->sll_halen == 6) memcpy(mac, ll->sll_addr, 6);
        }
#elif defined(__APPLE__)
        if (a->ifa_addr->sa_family == AF_LINK) {
            auto* dl = (sockaddr_dl*)a->ifa_addr;
            if (dl->sdl_alen == 6) memcpy(mac, LLADDR(dl), 6);
        }
#endif
    }
    freeifaddrs(list);
    if (name.empty()) return false;
#if defined(__linux__)
    std::ifstream route("/proc/net/route");
    std::string line;
    std::getline(route, line);                      // the header
    while (std::getline(route, line)) {
        char ifn[64];
        unsigned dest = 0, gw = 0;
        if (sscanf(line.c_str(), "%63s %x %x", ifn, &dest, &gw) == 3 && dest == 0 && name == ifn) {
            memcpy(ip + 8, &gw, 4);                 // already in network order
            break;
        }
    }
#endif
    std::lock_guard<std::mutex> l(m_ipMx);
    if (m_ipSet) memcpy(ip, m_ip, 12);
    return true;
}

// The socket-free commands, answered on the UCI Server task (answer_quick)
bool NetworkTarget::quick(const std::vector<uint8_t>& cmd, UciReply& r) {
    const uint8_t op = cmd[1];
    const int interfaces = m_enabled ? 1 : 0;
    uint8_t ip[12], mac[6];
    switch (op) {
        case 0x01:
            r = reply(ST_OK, std::vector<uint8_t>(IDENTIFICATION, IDENTIFICATION + strlen(IDENTIFICATION)));
            return true;
        case 0x02:
            r = reply(ST_OK, {(uint8_t)interfaces});
            return true;
        case 0x04:
        case 0x05:
            if (cmd.size() != 3) r = reply(ST_INVALID);
            else if (cmd[2] >= interfaces) r = reply(ST_RANGE);
            else if (!interfaceInfo(ip, mac)) r = reply(ST_NO_INTERFACE);
            else if (op == 0x05) r = reply(ST_OK, std::vector<uint8_t>(ip, ip + 12));
            else r = reply(ST_OK, std::vector<uint8_t>(mac, mac + 6));
            return true;
        default:
            return false;
    }
}

void NetworkTarget::command(const std::vector<uint8_t>& cmd, UciReply& r) {
    r = UciReply{};
    m_blocks.clear();
    m_nextBlock = 0;
    if (cmd.size() < 2) {
        r = reply(ST_UNKNOWN);
        return;
    }
    if (quick(cmd, r)) return;
    auto job = std::make_shared<Job>();
    job->cmd = cmd;
    {
        std::lock_guard<std::mutex> l(m_mx);
        if (!m_thread.joinable()) m_thread = std::thread(&NetworkTarget::worker, this);
        m_queue.push_back(job);
        m_current = job;
    }
    m_cv.notify_all();
    r.deferred = true;
}

bool NetworkTarget::poll(UciReply& r) {
    std::shared_ptr<Job> job;
    {
        std::lock_guard<std::mutex> l(m_mx);
        if (!m_current || !m_current->done) return false;
        job = std::move(m_current);
    }
    m_blocks = std::move(job->blocks);
    m_nextBlock = 0;
    if (m_blocks.empty()) m_blocks.push_back(reply(ST_INTERNAL));
    r = m_blocks[m_nextBlock++];
    return true;
}

// get_more_data: the next block of a read that did not fit one
void NetworkTarget::more(UciReply& r) {
    if (m_nextBlock >= m_blocks.size()) {
        r = reply(ST_NO_MORE);
        return;
    }
    r = m_blocks[m_nextBlock++];
}

// cancel_job: a command that still runs or waits is cancelled; one that is
// done but was never delivered and opened a socket leaves an orphan to close
void NetworkTarget::abort(int) {
    m_blocks.clear();
    m_nextBlock = 0;
    bool wake = false;
    {
        std::lock_guard<std::mutex> l(m_mx);
        if (!m_current) return;
        m_current->cancel = true;
        if (m_current->done && m_current->opened >= 0) {
            m_orphans.push_back(m_current->opened);
            wake = true;
        }
        m_current.reset();
    }
    if (wake) m_cv.notify_all();
}

void NetworkTarget::c64Reset() {
    abort();
    {
        std::lock_guard<std::mutex> l(m_mx);
        ++m_resets;
        if (!m_thread.joinable()) {                 // no worker: nothing was ever opened
            m_resetsClosed = m_resets;
            return;
        }
    }
    m_cv.notify_all();
}

bool NetworkTarget::cancelled(const Job& job) {
    std::lock_guard<std::mutex> l(m_mx);
    return job.cancel || m_quit;
}

void NetworkTarget::worker() {
    for (;;) {
        std::shared_ptr<Job> job;
        std::vector<int> orphans;
        bool closeAllNow = false;
        {
            std::unique_lock<std::mutex> l(m_mx);
            m_cv.wait(l, [this] { return m_quit || !m_queue.empty() || !m_orphans.empty() || m_resets != m_resetsClosed; });
            if (m_resets != m_resetsClosed) {
                closeAllNow = true;
                m_resetsClosed = m_resets;
            }
            orphans.swap(m_orphans);
            if (!m_queue.empty()) {
                job = m_queue.front();
                m_queue.pop_front();
            } else if (m_quit) {
                return;
            }
        }
        if (closeAllNow) closeAll();
        for (int h : orphans) closeOrphan(h);
        if (!job) continue;
        if (!cancelled(*job)) execute(*job);
        bool cancel;
        {
            std::lock_guard<std::mutex> l(m_mx);
            job->done = true;
            cancel = job->cancel;
            // a reset that came while it ran closes its sockets before the reply goes out
            if (m_resets != m_resetsClosed) {
                closeAllNow = true;
                m_resetsClosed = m_resets;
            } else {
                closeAllNow = false;
            }
        }
        if (closeAllNow) closeAll();
        else if (cancel && job->opened >= 0) closeOrphan(job->opened);   // the C64 never learnt of it
    }
}

void NetworkTarget::execute(Job& job) {
    const auto& c = job.cmd;
    auto fail = [&](const char* st) { job.blocks.push_back(reply(st)); };
    switch (c[1]) {
        case 0x06:                                  // SET_IPADDR
            if (c.size() != 15) fail(ST_INVALID);
            else if (c[2] >= (m_enabled ? 1 : 0)) fail(ST_RANGE);
            else {
                std::lock_guard<std::mutex> l(m_ipMx);
                memcpy(m_ip, &c[3], 12);
                m_ipSet = true;
                fail(ST_OK);
            }
            break;
        case 0x07:                                  // OPEN_TCP
        case 0x08:                                  // OPEN_UDP
            if (c.size() < 5) fail(ST_INVALID);
            else openSocket(job, c[1] == 0x08, 4, -1);
            break;
        case 0x0A: {                                // OPEN_UDP_LOCAL
            size_t end = c.size();
            if (end > 6 && c[end - 1] == 0) --end;
            const int hostLength = (int)end - 6;
            if ((c[0] & NO_REPLY) || hostLength < 1 || hostLength > 253 ||
                memchr(&c[6], 0, (size_t)hostLength) != nullptr) {
                fail(ST_INVALID);
                break;
            }
            if (c[2] == 0 && c[3] == 0) {
                fail(ST_RANGE);
                break;
            }
            const int local = c[4] | (c[5] << 8);
            bool reserved = false;
            for (uint16_t p : RESERVED_UDP) reserved |= local == p;
            if (reserved) fail(ST_PORT_IN_USE);
            else openSocket(job, true, 6, local);
            break;
        }
        case 0x09:                                  // CLOSE_SOCKET
            if (c.size() != 3) fail(ST_INVALID);
            else closeSocket(job);
            break;
        case 0x10:                                  // READ_SOCKET
            if (c.size() != 5) fail(ST_INVALID);
            else readSocket(job);
            break;
        case 0x11:                                  // WRITE_SOCKET
            if (c.size() < 3) fail(ST_INVALID);
            else writeSocket(job);
            break;
        case 0x17: sendTo(job); break;
        case 0x18: recvFrom(job); break;
        case 0x19: setPeer(job); break;
        default: fail(ST_UNKNOWN); break;
    }
}

NetworkTarget::Socket* NetworkTarget::find(int handle) {
    if (handle < 1 || handle > MAX_SOCKETS) return nullptr;
    Socket& s = m_sockets[handle - 1];
    return s.fd >= 0 ? &s : nullptr;
}

bool NetworkTarget::isUdpHandle(const std::vector<uint8_t>& cmd) {
    if (cmd.size() < 3) return false;
    Socket* s = find(cmd[2]);
    return s && s->udp;
}

int NetworkTarget::track(const Socket& s) {
    std::lock_guard<std::mutex> l(m_tableMx);
    for (int i = 0; i < MAX_SOCKETS; ++i)
        if (m_sockets[i].fd < 0) {
            m_sockets[i] = s;
            ++m_socketCount;
            return i + 1;
        }
    return -1;
}

void NetworkTarget::untrack(int handle) {
    std::lock_guard<std::mutex> l(m_tableMx);
    if (handle < 1 || handle > MAX_SOCKETS || m_sockets[handle - 1].fd < 0) return;
    m_sockets[handle - 1] = Socket{};
    --m_socketCount;
}

void NetworkTarget::closeAll() {
    std::lock_guard<std::mutex> l(m_tableMx);
    for (auto& s : m_sockets)
        if (s.fd >= 0) {
            ::close(s.fd);
            s = Socket{};
        }
    m_socketCount = 0;
}

void NetworkTarget::closeOrphan(int handle) {
    Socket* s = find(handle);
    if (!s) return;
    const int fd = s->fd;
    untrack(handle);
    ::close(fd);
}

// open_socket: resolve, connect (a UDP connect only sets the peer), and for
// OPEN_UDP_LOCAL bind the local port first and report the one bound
void NetworkTarget::openSocket(Job& job, bool udp, size_t hostOffset, int localPort) {
    const auto& c = job.cmd;
    const uint16_t port = (uint16_t)(c[2] | (c[3] << 8));
    std::string host(c.begin() + (long)hostOffset, c.end());
    if (const size_t z = host.find('\0'); z != std::string::npos) host.resize(z);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_INET;
        if (!m_enabled || host.empty() || getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) {
            if (res) freeaddrinfo(res);
            job.blocks.push_back(reply(ST_UNRESOLVED));
            return;
        }
        addr.sin_addr = ((sockaddr_in*)res->ai_addr)->sin_addr;
        freeaddrinfo(res);
    }
    const bool any = addr.sin_addr.s_addr == 0;

    const int fd = socket(AF_INET, udp ? SOCK_DGRAM : SOCK_STREAM, 0);
    if (fd < 0) {
        job.blocks.push_back(reply(ST_NO_SOCKET));
        return;
    }
    noSigPipe(fd);
    auto failClose = [&](const std::string& st) {
        ::close(fd);
        job.blocks.push_back(reply(st));
    };
    if (localPort > 0) {
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        local.sin_port = htons((uint16_t)localPort);
        if (bind(fd, (sockaddr*)&local, sizeof local) < 0) {
            failClose(errno == EADDRINUSE ? ST_PORT_IN_USE : ST_NO_SOCKET);
            return;
        }
    }

    if (!m_enabled) {                               // no interface: lwIP finds no route (ERR_RTE)
        failClose(withErrno("11,ERROR ON CONNECT: ", EHOSTUNREACH));
        return;
    }
    if (udp && any) {
        // 0.0.0.0: a socket that only receives, from any address with the
        // given source port. A host connect() to 0.0.0.0 would mean the
        // loopback, so the filter is the target's own.
        if (localPort <= 0) {
            sockaddr_in local{};
            local.sin_family = AF_INET;
            local.sin_addr.s_addr = htonl(INADDR_ANY);
            bind(fd, (sockaddr*)&local, sizeof local);
        }
    } else {
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        int rc = connect(fd, (sockaddr*)&addr, sizeof addr);
        if (rc < 0 && errno == EINPROGRESS) {
            // connect_sliced: as long as the host tries, unless the command is aborted
            for (;;) {
                pollfd p{fd, POLLOUT, 0};
                rc = ::poll(&p, 1, SLICE_MS);
                if (rc != 0) break;
                if (cancelled(job)) {
                    failClose(withErrno("11,ERROR ON CONNECT: ", ECONNABORTED));
                    return;
                }
            }
            if (rc > 0) {
                int error = 0;
                socklen_t len = sizeof error;
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len);
                if (error) {
                    errno = error;
                    rc = -1;
                } else {
                    rc = 0;
                }
            }
        }
        if (rc < 0) {
            int e = errno;
            // lwIP's answers: a RST to the SYN is ERR_RST, a connect that
            // runs out of retries ERR_ABRT, no route ERR_RTE
            if (e == ECONNREFUSED) e = ECONNRESET;
            else if (e == ETIMEDOUT) e = ECONNABORTED;
            else if (e == ENETUNREACH) e = EHOSTUNREACH;
            failClose(withErrno("11,ERROR ON CONNECT: ", e));
            return;
        }
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
    }

    uint16_t bound = 0;
    if (localPort >= 0) {
        sockaddr_in name{};
        socklen_t len = sizeof name;
        if (getsockname(fd, (sockaddr*)&name, &len) == 0) bound = ntohs(name.sin_port);
        if (bound == 0) {
            failClose(ST_INTERNAL);
            return;
        }
    }
    Socket s;
    s.fd = fd;
    s.udp = udp;
    if (udp && any) {
        s.receiveOnly = true;
        s.filterPort = port;
    }
    const int handle = track(s);
    if (handle < 0) {
        failClose(ST_NO_SOCKET);
        return;
    }
    job.opened = handle;
    std::vector<uint8_t> data{(uint8_t)handle};
    if (localPort >= 0) {
        data.push_back((uint8_t)(bound & 0xFF));
        data.push_back((uint8_t)(bound >> 8));
    }
    job.blocks.push_back(reply(ST_OK, data));
}

// start_read_reply / get_more_data: the header and the first part, then
// blocks of payload; the status only on the last
void NetworkTarget::readReply(Job& job, std::vector<uint8_t> header, const uint8_t* payload, int n, const std::string& status) {
    int offset = std::min(n, REPLY_BLOCK - (int)header.size());
    UciReply first;
    first.data = std::move(header);
    first.data.insert(first.data.end(), payload, payload + offset);
    first.last = offset >= n;
    first.status = first.last ? status : "";
    job.blocks.push_back(std::move(first));
    while (offset < n) {
        const int chunk = std::min(n - offset, REPLY_BLOCK);
        UciReply b;
        b.data.assign(payload + offset, payload + offset + chunk);
        offset += chunk;
        b.last = offset >= n;
        b.status = b.last ? status : "";
        job.blocks.push_back(std::move(b));
    }
}

// One receive, never waiting; a datagram from a source the socket does not
// take (0.0.0.0 with a source port) is dropped and the next one tried
namespace {
int receive(int fd, bool datagram, uint8_t* buf, int length, int filterPort, sockaddr_in* from, bool* truncated) {
    for (;;) {
        sockaddr_in src{};
        iovec iov{buf, (size_t)length};
        msghdr msg{};
        msg.msg_name = &src;
        msg.msg_namelen = sizeof src;
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        int flags = MSG_DONTWAIT;
#if defined(__linux__)
        if (datagram) flags |= MSG_TRUNC;           // the datagram's own length, as lwIP returns it (a stream would drop the data)
#endif
        const ssize_t ret = recvmsg(fd, &msg, flags);
        if (ret >= 0 && filterPort >= 0 && ntohs(src.sin_port) != filterPort) continue;
        if (from) *from = src;
        *truncated = ret >= 0 && (msg.msg_flags & MSG_TRUNC);
        return (int)ret;
    }
}
}  // namespace

void NetworkTarget::readSocket(Job& job) {
    const auto& c = job.cmd;
    const int length = c[3] | (c[4] << 8);
    if (length > MAX_READ) {
        job.blocks.push_back(reply(ST_RANGE));
        return;
    }
    std::vector<uint8_t> buf((size_t)std::max(length, 1));
    Socket* s = find(c[2]);
    int ret;
    bool truncated = false;
    int err = EBADF;
    if (!s) {
        ret = -1;
    } else if (!s->udp && length == 0) {
        ret = 0;                                    // nothing asked for: not a close
        truncated = false;
        job.blocks.push_back(reply(ST_OK, count2(0)));
        return;
    } else {
        ret = receive(s->fd, s->udp, buf.data(), length, s->udp ? s->filterPort : -1, nullptr, &truncated);
        err = errno;
    }
    if (ret == 0 && s && !s->udp) {                 // the peer closed (a stream only)
        const int fd = s->fd;
        untrack(c[2]);
        ::close(fd);
        job.blocks.push_back(reply(ST_CLOSED, count2(0)));
        return;
    }
    if (ret < 0) {
        job.blocks.push_back(reply(withErrno("02,NO DATA: ", err), count2(-1)));
        return;
    }
    const int copied = std::min(ret, length);
    const std::string status = truncated ? "04,DATAGRAM TRUNCATED: " + std::to_string(ret) : ST_OK;
    readReply(job, count2(copied), buf.data(), copied, status);
}

void NetworkTarget::writeSocket(Job& job) {
    const auto& c = job.cmd;
    Socket* s = find(c[2]);
    const uint8_t* src = c.data() + 3;
    const int length = (int)c.size() - 3;
    int ret = -1, err = EBADF;
    if (s && s->receiveOnly) {
        err = EDESTADDRREQ;                         // 0.0.0.0 only filters what it receives
    } else if (s && s->udp) {
        int waited = 0;
        for (;;) {
            ret = (int)send(s->fd, src, (size_t)length, SEND_FLAGS);
            err = errno;
            if (ret >= 0 || (err != ENOMEM && err != ENOBUFS) || cancelled(job) || waited >= SEND_NOMEM_MS) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ++waited;
        }
    } else if (s) {
        // send_sliced: all of it, waiting in slices so an abort reaches a stalled write
        int sent = 0;
        ret = 0;
        while (sent < length) {
            const ssize_t n = send(s->fd, src + sent, (size_t)(length - sent), SEND_FLAGS | MSG_DONTWAIT);
            if (n > 0) {
                sent += (int)n;
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                if (cancelled(job)) {
                    err = EWOULDBLOCK;
                    ret = -1;
                    break;
                }
                pollfd p{s->fd, POLLOUT, 0};
                ::poll(&p, 1, SLICE_MS);
                continue;
            }
            err = errno;
            ret = -1;
            break;
        }
        if (ret == 0) ret = sent;
    }
    job.blocks.push_back(reply(ret < 0 ? withErrno("12,SEND ERROR: ", err) : ST_OK, count2(ret)));
}

void NetworkTarget::closeSocket(Job& job) {
    Socket* s = find(job.cmd[2]);
    if (!s) {
        job.blocks.push_back(reply(withErrno("12,ERROR ON CLOSE: ", EBADF)));
        return;
    }
    const int fd = s->fd;
    untrack(job.cmd[2]);
    ::close(fd);
    job.blocks.push_back(reply(ST_OK));
}

namespace {
// Linux drops a port it chose itself when a UDP socket disconnects; lwIP
// keeps the local port, so it is bound again
void keepPort(int fd, const sockaddr_in& before) {
    sockaddr_in now{};
    socklen_t len = sizeof now;
    if (before.sin_port == 0 || getsockname(fd, (sockaddr*)&now, &len) != 0 || now.sin_port != 0) return;
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = before.sin_port;
    bind(fd, (sockaddr*)&local, sizeof local);
}

sockaddr_in peerAddress(const uint8_t* p) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    memcpy(&a.sin_addr.s_addr, p, 4);
    a.sin_port = htons((uint16_t)(p[4] | (p[5] << 8)));
    return a;
}
}  // namespace

void NetworkTarget::sendTo(Job& job) {
    const auto& c = job.cmd;
    if (!isUdpHandle(c) || c.size() < 9 || c.size() > 9 + (size_t)SEND_TO_MAX) {
        job.blocks.push_back(reply(ST_INVALID));
        return;
    }
    const uint8_t* dest = &c[3];
    if ((dest[0] | dest[1] | dest[2] | dest[3]) == 0 || (dest[4] | dest[5]) == 0) {
        job.blocks.push_back(reply(ST_RANGE));
        return;
    }
    sockaddr_in addr = peerAddress(dest);
    Socket* s = find(c[2]);
    int ret, err = 0, waited = 0;
    for (;;) {
        ret = (int)sendto(s->fd, c.data() + 9, c.size() - 9, SEND_FLAGS, (sockaddr*)&addr, sizeof addr);
        err = errno;
        if (ret >= 0 || (err != ENOMEM && err != ENOBUFS) || cancelled(job) || waited >= SEND_NOMEM_MS) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ++waited;
    }
    if (ret < 0 && err == EISCONN) {
        // lwIP's sendto goes to the given address on a connected socket too
        // (it leaves the peer as it was); a host kernel refuses it
        const int fd = socket(AF_INET, SOCK_DGRAM, 0);
        ret = fd < 0 ? -1 : (int)sendto(fd, c.data() + 9, c.size() - 9, SEND_FLAGS, (sockaddr*)&addr, sizeof addr);
        err = errno;
        if (fd >= 0) ::close(fd);
    }
    job.blocks.push_back(reply(ret < 0 ? withErrno("12,SEND ERROR: ", err) : ST_OK, count2(ret)));
}

void NetworkTarget::recvFrom(Job& job) {
    const auto& c = job.cmd;
    if (!isUdpHandle(c) || c.size() != 5 || (c[0] & NO_REPLY)) {
        job.blocks.push_back(reply(ST_INVALID));
        return;
    }
    const int length = c[3] | (c[4] << 8);
    if (length < 1 || length > MAX_READ) {
        job.blocks.push_back(reply(ST_RANGE));
        return;
    }
    Socket* s = find(c[2]);
    std::vector<uint8_t> buf((size_t)length);
    sockaddr_in from{};
    bool truncated = false;
    const int ret = receive(s->fd, true, buf.data(), length, s->filterPort, &from, &truncated);
    if (ret < 0) {
        job.blocks.push_back(reply(withErrno("02,NO DATA: ", errno), count2(-1)));
        return;
    }
    const int copied = std::min(ret, length);
    std::vector<uint8_t> header = count2(copied);
    const uint8_t* a = (const uint8_t*)&from.sin_addr.s_addr;
    header.insert(header.end(), a, a + 4);
    const uint16_t port = ntohs(from.sin_port);
    header.push_back((uint8_t)(port & 0xFF));
    header.push_back((uint8_t)(port >> 8));
    readReply(job, header, buf.data(), copied, truncated ? "04,DATAGRAM TRUNCATED: " + std::to_string(ret) : ST_OK);
}

void NetworkTarget::setPeer(Job& job) {
    const auto& c = job.cmd;
    if (!isUdpHandle(c) || c.size() != 9) {
        job.blocks.push_back(reply(ST_INVALID));
        return;
    }
    const uint8_t* peer = &c[3];
    const bool noAddress = (peer[0] | peer[1] | peer[2] | peer[3]) == 0;
    const bool noPort = (peer[4] | peer[5]) == 0;
    if (noAddress != noPort) {
        job.blocks.push_back(reply(ST_RANGE));
        return;
    }
    Socket* s = find(c[2]);
    sockaddr_in addr = peerAddress(peer);
    if (noAddress) addr.sin_family = AF_UNSPEC;     // disconnect: any source, SEND_TO only
    sockaddr_in before{};
    socklen_t beforeLen = sizeof before;
    getsockname(s->fd, (sockaddr*)&before, &beforeLen);
    int rc = connect(s->fd, (sockaddr*)&addr, sizeof addr);
    if (rc < 0 && noAddress && errno == EAFNOSUPPORT) rc = 0;   // a host that was not connected
    if (rc == 0 && noAddress) keepPort(s->fd, before);
    if (rc < 0) {
        const int e = errno;
        sockaddr_in none{};
        none.sin_family = AF_UNSPEC;
        connect(s->fd, (sockaddr*)&none, sizeof none);
        keepPort(s->fd, before);
        s->receiveOnly = true;
        s->filterPort = -1;
        job.blocks.push_back(reply(withErrno("11,ERROR ON CONNECT: ", e)));
        return;
    }
    s->receiveOnly = noAddress;
    s->filterPort = -1;
    sockaddr_in name{};
    socklen_t len = sizeof name;
    uint16_t local = 0;
    if (getsockname(s->fd, (sockaddr*)&name, &len) == 0) local = ntohs(name.sin_port);
    job.blocks.push_back(reply(ST_OK, {c[2], (uint8_t)(local & 0xFF), (uint8_t)(local >> 8)}));
}
