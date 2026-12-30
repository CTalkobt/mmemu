#pragma once

#include "u64_cmdif.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

/**
 * A JSON value as the firmware's JSON classes hold it (1541ultimate
 * software/api/json.h): a string, a 32-bit integer, a boolean, an object
 * (its members in the order added, names compared without case) or a list.
 */
struct UciJson {
    enum Type { BASE, STRING, INTEGER, BOOL, OBJECT, LIST };
    Type type = BASE;
    std::string str;
    int32_t num = 0;
    bool flag = false;
    std::vector<std::string> keys;                  // OBJECT: one per member
    std::vector<std::unique_ptr<UciJson>> items;    // OBJECT members, LIST elements
    UciJson* parent = nullptr;

    explicit UciJson(Type t = BASE) : type(t) {}
    static std::unique_ptr<UciJson> string(const std::string& s);
    static std::unique_ptr<UciJson> integer(int32_t v);
    static std::unique_ptr<UciJson> boolean(bool b);

    /** The member called `key` (case ignored), or null. */
    UciJson* get(const std::string& key) const;
    /** Appends a member or element and returns it. */
    UciJson* add(const std::string& key, std::unique_ptr<UciJson> v);
    /** Replaces the member called `key` in place, or appends it (JSON_Object::set). */
    UciJson* set(const std::string& key, std::unique_ptr<UciJson> v);
    /** Removes and deletes a member or element. */
    void remove(UciJson* child);

    /** JSON_x::render: objects one member a line, lists on one. */
    void render(std::string& out) const;
    /** render_compact: strings and names without quotes. */
    void renderCompact(std::string& out) const;
    /** url: an object as name=value&..., each value compact and URL encoded. */
    void url(std::string& out) const;

    /**
     * convert_text_to_json_objects without flags: at most `maxValues`
     * values and names; null and numbers become integers (strtol). Null on
     * a text that isn't JSON.
     */
    static std::unique_ptr<UciJson> parse(const std::string& text, size_t maxValues = 1000);
};

/**
 * The Ultimate's HTTP target, command target 6 (1541ultimate
 * software/io/command_interface/http_target.cc; doc/uci_http_target).
 * The C64 builds requests from handles, 16 header and 16 body slots, and
 * the target makes the exchange on the network.
 *
 * | Cmd | Name | Command | Reply |
 * |-----|------|---------|-------|
 * | $01 | IDENTIFY | | "ULTIMATE HTTP TARGET V1.0" |
 * | $10 | FREE_ALL | | |
 * | $11 | HEADER_CREATE | verb (1-9), URL | handle |
 * | $12 | HEADER_FREE | handle | |
 * | $13 | HEADER_ADD | handle, "Key: value" | |
 * | $14 | HEADER_QUERY | handle, key | value |
 * | $15 | HEADER_LIST | handle, index (0 = all) | "Key: value" CR ... |
 * | $21 | BODY_CREATE | format (1 binary, 2 object, 3 array, 4 URL encoded) | handle |
 * | $22 | BODY_FREE | handle | |
 * | $23-$27 | BODY_ADD_INT/BOOL/STRING/OBJECT/ARRAY | handle, key length, key, value | |
 * | $28 | BODY_UP | handle | |
 * | $29 | BODY_REMOVE | handle, path | |
 * | $2A | BODY_QUERY | handle, path | type, value |
 * | $2B | BODY_MOVE | handle, path | |
 * | $2C | BODY_ADD_BINARY | handle, data | |
 * | $2D | BODY_ADD | handle, encoded values | |
 * | $2E | BODY_CLEAR | handle | |
 * | $31 | DO_EXCHANGE_OBJ | header, body | response header and body handles |
 * | $32 | DO_EXCHANGE_RAW | header, body | the response body (status: its header) |
 *
 * The statuses are the firmware's texts ("000 OK", "400 BAD COMMAND",
 * "507 NO HEADER SLOT" ...); an object exchange's status is the response's
 * status line ("200 OK"), a raw one's the response header as it came (up
 * to 255 bytes). An exchange that fails (no connection, a bad response, 30
 * seconds without progress) answers "503 SERVICE UNAVAILABLE".
 *
 * Exchanges run on a worker thread while the interface reads Command Busy;
 * up to four may wait behind the one running (aborted ones still wait
 * or run till they end), and one more answers 503 at once. They go over the host's
 * network, which the network target's switch ("uci network on") opens:
 * with it off, an exchange fails as with no connection. A response body
 * is kept up to 16383 bytes.
 *
 * "https://" chooses port 443. In the firmware that is all it does: the
 * request goes out as plain HTTP. Built with OpenSSL, mmsim goes further
 * and speaks TLS (1.2 or later, the server's certificate checked against
 * the host's trusted ones and the URL's host name); a handshake or
 * certificate that fails answers 503. Without OpenSSL it does what the
 * firmware does.
 *
 * Not modelled: multipart response bodies (the firmware keeps only the
 * last part's data) and the firmware's limit of 20 header fields kept.
 */
class HttpTarget : public UciTarget {
public:
    /** `networkOn` tells whether exchanges may reach the network. */
    explicit HttpTarget(std::function<bool()> networkOn);
    ~HttpTarget() override;

    void command(const std::vector<uint8_t>& cmd, UciReply& r) override;
    void more(UciReply& r) override;
    bool poll(UciReply& r) override;
    void abort(int taken = 0) override;
    void c64Reset() override;

    /** How long an exchange may go without progress (HTTP_REQUEST_TIMEOUT_MS). */
    void setTimeoutMs(int ms) { m_timeoutMs = ms; }
    /** The certificates an https:// server's must chain to ("" = the host's). */
    void setCaFile(const std::string& path) { m_caFile = path; }
    /** Whether https:// requests go over TLS (built with OpenSSL). */
    static bool tlsAvailable();
    std::string summary() const;

    static constexpr int MAX_HANDLES = 16;          // MAX_HTTP_HANDLES
    static constexpr int QUEUE_DEPTH = 4;           // HTTP_JOB_QUEUE_DEPTH
    static constexpr int REPLY_BLOCK = 895;         // CMD_MAX_REPLY_BLOCK
    static constexpr int MAX_STATUS = 255;          // HTTP_MAX_STATUS_BYTES
    static constexpr int MAX_BODY = 16383;          // t_BufferedBody
    static constexpr int MAX_HEADER = 2048;         // HTTP_MAX_HEADER_SIZE

    enum Format : uint8_t { BINARY = 1, JSON_OBJ = 2, JSON_ARRAY = 3, URL_ENCODED = 4 };

private:
    struct Header {
        uint8_t verb = 1;
        bool secure = false;
        std::string host, url;
        uint16_t port = 80;
        std::vector<std::pair<std::string, std::string>> lines;
        void set(const std::string& key, const std::string& value);
        const std::string* get(const std::string& key) const;
        void render(std::string& out, const char* contentType, int bodyLength) const;
    };
    struct Body {
        uint8_t format = JSON_OBJ;
        std::unique_ptr<UciJson> root;
        UciJson* current = nullptr;
        std::vector<uint8_t> blob;
        explicit Body(uint8_t fmt);
        void clear();
        void render(std::string& out) const;
        void addValue(const std::string& key, std::unique_ptr<UciJson> v, bool replace = true);
        UciJson* walk(const std::string& path, std::string& error) const;
    };
    struct Job {
        bool raw = false, head = false;
        std::string host, request;
        uint16_t port = 80;
        bool networkOn = false;
        bool secure = false;                        // https://: TLS when built with OpenSSL
        std::string caFile;
        int timeoutMs = 30000;
        // the worker's results
        bool ok = false;
        std::string rawHeader;                      // the response header as it came
        std::string statusLine;                     // after "HTTP/1.x "
        std::vector<std::pair<std::string, std::string>> fields;
        std::vector<uint8_t> body;
        std::atomic<bool> cancel{false}, done{false};
        std::unique_ptr<Header> header;             // the request's header, without lines
    };

    void headerCreate(const std::vector<uint8_t>& cmd, UciReply& r);
    void headerAdd(const std::vector<uint8_t>& cmd, UciReply& r);
    void headerQuery(const std::vector<uint8_t>& cmd, UciReply& r);
    void headerList(const std::vector<uint8_t>& cmd, UciReply& r);
    void bodyCreate(const std::vector<uint8_t>& cmd, UciReply& r);
    void bodyAddPrimitive(const std::vector<uint8_t>& cmd, UciReply& r);
    void bodyAddEncoded(const std::vector<uint8_t>& cmd, UciReply& r);
    void bodyPath(const std::vector<uint8_t>& cmd, UciReply& r);
    void exchange(const std::vector<uint8_t>& cmd, UciReply& r, bool raw);
    void express(const UciJson& j, std::vector<uint8_t>& out) const;
    void nextPart(UciReply& r);
    void resetResponses();
    void releaseAll();
    int freeSlot(bool header) const;

    void worker();
    static void runJob(Job& job);

    std::function<bool()> m_networkOn;
    std::unique_ptr<Header> m_headers[MAX_HANDLES];
    std::unique_ptr<Body> m_bodies[MAX_HANDLES];
    // what the C64 reads in parts: a body query, or a raw exchange's body
    std::vector<uint8_t> m_responseData;
    size_t m_responseAt = 0;
    bool m_hasResponse = false;
    std::vector<uint8_t> m_exchData;
    size_t m_exchAt = 0;
    bool m_hasExch = false;
    int m_timeoutMs = 30000;
    std::string m_caFile;

    std::shared_ptr<Job> m_job;                     // the exchange the C64 waits for
    std::mutex m_mx;
    std::condition_variable m_cv;
    std::deque<std::shared_ptr<Job>> m_queue;
    int m_held = 0;                                 // queued or running
    bool m_quit = false;
    std::thread m_thread;
};
