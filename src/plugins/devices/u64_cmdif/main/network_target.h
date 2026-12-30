#pragma once

#include "u64_cmdif.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

/**
 * The Ultimate's network target, command target 3 (1541ultimate
 * software/io/network/network_target.cc), on the host's own sockets.
 *
 * | Cmd | Name | Command | Reply |
 * |-----|------|---------|-------|
 * | $01 | IDENTIFY | | "ULTIMATE-II NETWORK INTERFACE V1.0" |
 * | $02 | GET_INTERFACE_COUNT | | count (1, or 0 with the network off) |
 * | $04 | GET_NETADDR | interface | MAC (6) |
 * | $05 | GET_IPADDR | interface | address, netmask, gateway (12) |
 * | $06 | SET_IPADDR | interface, 12 bytes | |
 * | $07 | OPEN_TCP | port LE, host | handle |
 * | $08 | OPEN_UDP | port LE, host | handle |
 * | $09 | CLOSE_SOCKET | handle | |
 * | $0A | OPEN_UDP_LOCAL | remote port LE, local port LE, host | handle, bound port LE |
 * | $10 | READ_SOCKET | handle, length LE | count LE (FFFF = none), data |
 * | $11 | WRITE_SOCKET | handle, data | count LE |
 * | $17 | SEND_TO | handle, a.b.c.d, port LE, data | count LE |
 * | $18 | RECV_FROM | handle, length LE | count LE, a.b.c.d, port LE, data |
 * | $19 | SET_PEER | handle, a.b.c.d, port LE (0.0.0.0:0 = none) | handle, local port LE |
 *
 * The statuses and error numbers are the firmware's: a host errno is
 * reported as newlib's number for it (EWOULDBLOCK 11, EBADF 9, a refused
 * connect 104 as lwIP gives it ...). A read never waits; one longer than
 * a reply block goes out in several (Data More), with the status on the
 * last. The four identity commands are answered at once; the rest run in
 * order on a worker thread, as on the Ultimate, while the interface reads
 * Command Busy. A C64 reset closes every socket the program opened.
 *
 * The host's first IPv4 interface that is up stands for the Ultimate's
 * Ethernet port: its address, netmask, default gateway and MAC.
 * SET_IPADDR changes only what GET_IPADDR reports. Off by default (the
 * program reaches the host's network): with it off there is no interface,
 * a name does not resolve and a connect to an address fails as with no
 * route.
 *
 * Not modelled: the firmware's limit of 8 queued UDP datagrams over all
 * sockets (the host's kernel keeps its own), and its 4 job slots.
 */
class NetworkTarget : public UciTarget {
public:
    NetworkTarget();
    ~NetworkTarget() override;

    void command(const std::vector<uint8_t>& cmd, UciReply& r) override;
    void more(UciReply& r) override;
    bool poll(UciReply& r) override;
    void abort(int taken = 0) override;
    void c64Reset() override;

    void setEnabled(bool on) { m_enabled = on; }
    bool enabled() const { return m_enabled; }
    /** Open sockets, for the summary. */
    int socketCount() const { return m_socketCount.load(); }
    std::string summary() const;

    static constexpr int MAX_SOCKETS = 32;          // NET_MAX_SOCKETS
    static constexpr int MAX_READ = 1472;           // NET_MAX_SOCKET_READ
    static constexpr int REPLY_BLOCK = 895;         // CMD_MAX_REPLY_BLOCK
    static constexpr int SEND_TO_MAX = 886;         // NET_SEND_TO_MAX

    /** The host errno as newlib numbers it, which is what the firmware prints. */
    static int deviceErrno(int hostErrno);

private:
    struct Job {
        std::vector<uint8_t> cmd;
        std::vector<UciReply> blocks;               // the reply, block by block
        bool done = false, cancel = false;          // under m_mx
        int opened = -1;                            // a handle an OPEN made
    };
    struct Socket {
        int fd = -1;
        bool udp = false;
        bool receiveOnly = false;                   // opened to 0.0.0.0, or SET_PEER none
        int filterPort = -1;                        // 0.0.0.0: only datagrams from this source port
    };

    bool quick(const std::vector<uint8_t>& cmd, UciReply& r);
    void worker();
    void execute(Job& job);
    void openSocket(Job& job, bool udp, size_t hostOffset, int localPort);
    void readSocket(Job& job);
    void writeSocket(Job& job);
    void closeSocket(Job& job);
    void sendTo(Job& job);
    void recvFrom(Job& job);
    void setPeer(Job& job);
    void readReply(Job& job, std::vector<uint8_t> header, const uint8_t* payload, int n, const std::string& status);
    Socket* find(int handle);
    bool isUdpHandle(const std::vector<uint8_t>& cmd);
    int track(const Socket& s);                     // the handle, or -1
    void untrack(int handle);
    void closeAll();
    void closeOrphan(int handle);
    bool interfaceInfo(uint8_t ip[12], uint8_t mac[6]) const;

    std::atomic<bool> m_enabled{false};
    mutable std::mutex m_ipMx;                      // SET_IPADDR runs on the worker, GET_IPADDR here
    bool m_ipSet = false;
    uint8_t m_ip[12] = {};

    // The worker and its queue
    std::mutex m_mx;
    std::condition_variable m_cv;
    std::deque<std::shared_ptr<Job>> m_queue;
    std::thread m_thread;
    bool m_quit = false;
    uint32_t m_resets = 0, m_resetsClosed = 0;      // under m_mx
    std::vector<int> m_orphans;                     // under m_mx: handles an aborted OPEN made
    std::shared_ptr<Job> m_current;                 // the command the C64 waits for

    // The reply being handed out (emulation thread)
    std::vector<UciReply> m_blocks;
    size_t m_nextBlock = 0;

    // The sockets this target opened (worker; the count is read anywhere)
    std::mutex m_tableMx;
    Socket m_sockets[MAX_SOCKETS];
    std::atomic<int> m_socketCount{0};

    bool cancelled(const Job& job);
};
