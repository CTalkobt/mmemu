#include "http_target.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>

#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <arpa/inet.h>

#ifdef MMEMU_HAVE_OPENSSL
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#endif

// ---------------------------------------------------------------------------
// UciJson (software/api/json.h, json.cc)
// ---------------------------------------------------------------------------

std::unique_ptr<UciJson> UciJson::string(const std::string& s) {
    auto j = std::make_unique<UciJson>(STRING);
    j->str = s;
    return j;
}

std::unique_ptr<UciJson> UciJson::integer(int32_t v) {
    auto j = std::make_unique<UciJson>(INTEGER);
    j->num = v;
    return j;
}

std::unique_ptr<UciJson> UciJson::boolean(bool b) {
    auto j = std::make_unique<UciJson>(BOOL);
    j->flag = b;
    return j;
}

UciJson* UciJson::get(const std::string& key) const {
    for (size_t i = 0; i < keys.size(); ++i)
        if (strcasecmp(keys[i].c_str(), key.c_str()) == 0) return items[i].get();
    return nullptr;
}

UciJson* UciJson::add(const std::string& key, std::unique_ptr<UciJson> v) {
    v->parent = this;
    if (type == OBJECT) keys.push_back(key);
    items.push_back(std::move(v));
    return items.back().get();
}

UciJson* UciJson::set(const std::string& key, std::unique_ptr<UciJson> v) {
    for (size_t i = 0; i < keys.size(); ++i) {
        if (strcasecmp(keys[i].c_str(), key.c_str()) == 0) {
            v->parent = this;
            items[i] = std::move(v);
            return items[i].get();
        }
    }
    return add(key, std::move(v));
}

void UciJson::remove(UciJson* child) {
    for (size_t i = 0; i < items.size(); ++i) {
        if (items[i].get() != child) continue;
        items.erase(items.begin() + (long)i);
        if (type == OBJECT) keys.erase(keys.begin() + (long)i);
        return;
    }
}

namespace {

// json_quote: control characters as \u00XX, quotes and backslashes escaped.
void quote(std::string& out, const std::string& s) {
    out += '"';
    for (char ch : s) {
        const auto c = (uint8_t)ch;
        if (c < 0x20) {
            static const char* hex = "0123456789ABCDEF";
            out += "\\u00";
            out += hex[c >> 4];
            out += hex[c & 15];
            continue;
        }
        if (c == '"' || c == '\\') out += '\\';
        out += ch;
    }
    out += '"';
}

// pattern.cc's url_encode: letters, digits and _-.* stay, the rest %xx.
void urlEncode(std::string& out, const std::string& s) {
    for (char ch : s) {
        const auto c = (uint8_t)ch;
        if (c == '_' || c == '-' || c == '.' || c == '*' || (c >= 'a' && c <= 'z') ||
            (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            out += ch;
        } else {
            char pct[4];
            snprintf(pct, sizeof pct, "%%%02x", c);
            out += pct;
        }
    }
}

} // namespace

void UciJson::render(std::string& out) const {
    switch (type) {
    case STRING: quote(out, str); break;
    case INTEGER: out += std::to_string(num); break;
    case BOOL: out += flag ? "true" : "false"; break;
    case OBJECT:
        out += "{ \n";
        for (size_t i = 0; i < items.size(); ++i) {
            out += "  ";
            quote(out, keys[i]);
            out += " : ";
            items[i]->render(out);
            if (i + 1 != items.size()) out += ',';
            out += '\n';
        }
        out += '}';
        break;
    case LIST:
        out += "[ ";
        for (size_t i = 0; i < items.size(); ++i) {
            items[i]->render(out);
            if (i + 1 != items.size()) out += ", ";
        }
        out += " ]";
        break;
    default: out += "base?"; break;
    }
}

void UciJson::renderCompact(std::string& out) const {
    switch (type) {
    case STRING: out += str; break;
    case OBJECT:
        out += '{';
        for (size_t i = 0; i < items.size(); ++i) {
            out += keys[i];
            out += ':';
            items[i]->renderCompact(out);
            if (i + 1 != items.size()) out += ',';
        }
        out += '}';
        break;
    case LIST:
        out += '[';
        for (size_t i = 0; i < items.size(); ++i) {
            items[i]->renderCompact(out);
            if (i + 1 != items.size()) out += ',';
        }
        out += ']';
        break;
    default: render(out); break;
    }
}

void UciJson::url(std::string& out) const {
    if (type != OBJECT) { render(out); return; }
    for (size_t i = 0; i < items.size(); ++i) {
        out += keys[i];
        out += '=';
        std::string v;
        items[i]->renderCompact(v);
        urlEncode(out, v);
        if (i + 1 != items.size()) out += '&';
    }
}

namespace {

// The firmware's parser without flags (json.cc parse): lenient about commas,
// strings decoded, true/false by their first letter, null and numbers
// through strtol. A scalar must be followed by something (a bare number at
// the end of the text is incomplete).
struct JsonParser {
    const char* p;
    const char* end;
    size_t count = 0, max;

    bool atEnd() const { return p >= end || *p == 0; }
    void skip(bool commas) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || (commas && *p == ','))) ++p;
    }

    static int hex4(const char*& q, const char* e) {
        int code = 0;
        for (int i = 0; i < 4; ++i) {
            if (q >= e || !*q) return -1;
            const char c = *q++, l = (char)(c | 0x20);
            int d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (l >= 'a' && l <= 'f') d = l - 'a' + 10;
            else return -1;
            code = (code << 4) | d;
        }
        return code;
    }

    bool readString(std::string& out) {             // after the opening quote
        while (p < end && *p) {
            const char c = *p++;
            if (c == '"') return true;
            if (c != '\\') { out += c; continue; }
            if (p >= end) return false;
            const char e = *p++;
            int code;
            if (e == 'u') {
                code = hex4(p, end);
                if (code < 0) return false;
            } else {
                static const char esc[] = "\"\"\\\\//b\bf\fn\nr\rt\t";
                const char* x = esc;
                while (*x != e) { x += 2; if (!*x) return false; }
                code = (uint8_t)x[1];
            }
            if ((code >> 10) == 0x36 && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                const char* next = p + 2;
                const int low = hex4(next, end);
                if (low >= 0 && (low >> 10) == 0x37) {
                    code = 0x10000 + ((code & 0x3FF) << 10) + (low & 0x3FF);
                    p = next;
                }
            }
            if (code == 0 || (code >> 11) == 0x1B) code = '?';
            if (code < 0x80) { out += (char)code; continue; }
            int shift = code < 0x800 ? 6 : code < 0x10000 ? 12 : 18;
            out += (char)((0xF80 >> (shift / 6)) | (code >> shift));
            while (shift) { shift -= 6; out += (char)(0x80 | ((code >> shift) & 0x3F)); }
        }
        return false;
    }

    std::unique_ptr<UciJson> value(int depth) {
        skip(false);
        if (atEnd() || depth > 200 || ++count > max) return nullptr;
        const char c = *p;
        if (c == '{' || c == '[') {
            ++p;
            auto j = std::make_unique<UciJson>(c == '{' ? UciJson::OBJECT : UciJson::LIST);
            const char close = c == '{' ? '}' : ']';
            for (;;) {
                skip(true);
                if (atEnd()) return nullptr;
                if (*p == close) { ++p; return j; }
                std::string key;
                if (c == '{') {
                    if (*p != '"' || ++count > max) return nullptr;
                    ++p;
                    if (!readString(key)) return nullptr;
                    skip(false);
                    if (atEnd() || *p != ':') return nullptr;
                    ++p;
                }
                auto v = value(depth + 1);
                if (!v) return nullptr;
                j->add(key, std::move(v));
            }
        }
        if (c == '"') {
            ++p;
            std::string s;
            if (!readString(s)) return nullptr;
            return UciJson::string(s);
        }
        if (!(c >= '0' && c <= '9') && !strchr("-tfn", c)) return nullptr;
        const char* start = p;
        for (; p < end && *p && !strchr(" \t\r\n,]}", *p); ++p)
            if (*p < ' ' || *p > '~') return nullptr;
        if (atEnd()) return nullptr;                // the text ends in the scalar
        if (c == 't' || c == 'f') return UciJson::boolean(c == 't');
        const std::string tok(start, p);
        return UciJson::integer((int32_t)strtol(tok.c_str(), nullptr, 0));
    }
};

} // namespace

std::unique_ptr<UciJson> UciJson::parse(const std::string& text, size_t maxValues) {
    if (text.empty() || !maxValues) return nullptr;
    JsonParser ps{text.data(), text.data() + text.size(), 0, maxValues};
    auto root = ps.value(0);
    if (!root) return nullptr;
    ps.skip(false);
    if (!ps.atEnd()) return nullptr;                // a second value
    return root;
}

// ---------------------------------------------------------------------------
// The target
// ---------------------------------------------------------------------------

namespace {

const char* const ST_OK = "000 OK";
const char* const ST_BAD_CMD = "400 BAD COMMAND";
const char* const ST_BAD_REQ = "400 BAD REQUEST";
const char* const ST_NO_HDR = "507 NO HEADER SLOT";
const char* const ST_NO_DATA = "507 NO DATA SLOT";
const char* const ST_BAD_FORMAT = "500 BAD FORMAT";
const char* const ST_BOUNDS = "400 INDEX OUT OF BOUNDS";
const char* const ST_KEY_MISSING = "404 KEY NOT PRESENT";
const char* const ST_NO_MORE = "500 NO MORE DATA";
const char* const ST_UNAVAILABLE = "503 SERVICE UNAVAILABLE";
const char* const ST_NO_JSON = "400 NO VALID JSON";

const char* const VERBS[] = {"GET", "PUT", "POST", "PATCH", "DELETE", "HEAD", "OPTIONS", "CONNECT", "TRACE"};

// A command byte; one past the command reads 0 (the firmware reads what
// its buffer held).
uint8_t at(const std::vector<uint8_t>& c, size_t i) { return i < c.size() ? c[i] : 0; }

// Bytes [from, to) of the command as a string, ending at a zero (mstring's
// strncpy).
std::string text(const std::vector<uint8_t>& c, size_t from, size_t to) {
    std::string s;
    for (size_t i = from; i < to && i < c.size() && c[i]; ++i) s += (char)c[i];
    return s;
}

std::string capStatus(std::string s) {
    if (s.size() > (size_t)HttpTarget::MAX_STATUS) s.resize((size_t)HttpTarget::MAX_STATUS);
    return s;
}

const char* contentType(uint8_t fmt) {
    switch (fmt) {
    case HttpTarget::BINARY: return "application/octet-stream";
    case HttpTarget::JSON_OBJ:
    case HttpTarget::JSON_ARRAY: return "application/json";
    case HttpTarget::URL_ENCODED: return "application/x-www-form-urlencoded";
    default: return nullptr;
    }
}

} // namespace

void HttpTarget::Header::set(const std::string& key, const std::string& value) {
    for (auto& l : lines)
        if (strcasecmp(l.first.c_str(), key.c_str()) == 0) { l.second = value; return; }
    lines.emplace_back(key, value);
}

const std::string* HttpTarget::Header::get(const std::string& key) const {
    for (const auto& l : lines)
        if (strcasecmp(l.first.c_str(), key.c_str()) == 0) return &l.second;
    return nullptr;
}

// HttpHeaderSlot::render / render_with_body: the request line and the
// lines, Content-Type and Content-Length added for a body unless set.
void HttpTarget::Header::render(std::string& out, const char* type, int bodyLength) const {
    out += VERBS[verb - 1];
    out += " /" + url + " HTTP/1.1\r\n";
    bool hasType = false, hasLength = false;
    for (const auto& l : lines) {
        hasType |= l.first == "Content-Type";
        hasLength |= l.first == "Content-Length";
        out += l.first + ": " + l.second + "\r\n";
    }
    if (bodyLength >= 0) {
        if (!hasType && type) out += std::string("Content-Type: ") + type + "\r\n";
        if (!hasLength) out += "Content-Length: " + std::to_string(bodyLength) + "\r\n";
    }
    out += "\r\n";
}

HttpTarget::Body::Body(uint8_t fmt) : format(fmt) {
    if (fmt == JSON_ARRAY) root = std::make_unique<UciJson>(UciJson::LIST);
    else if (fmt != BINARY) {
        root = std::make_unique<UciJson>(UciJson::OBJECT);
        if (fmt != URL_ENCODED) format = JSON_OBJ;
    }
    current = root.get();
}

void HttpTarget::Body::clear() {
    if (format == BINARY) { blob.clear(); return; }
    root = std::make_unique<UciJson>(format == JSON_ARRAY ? UciJson::LIST : UciJson::OBJECT);
    current = root.get();
}

void HttpTarget::Body::render(std::string& out) const {
    if (format == BINARY) { out.append(blob.begin(), blob.end()); return; }
    if (root) {
        if (format == URL_ENCODED) root->url(out);
        else root->render(out);
    }
    out += '\n';
}

// add_int, add_bool, add_str: in an object, `replace` sets the member in
// place (JSON_Object::set); in a list, appends.
void HttpTarget::Body::addValue(const std::string& key, std::unique_ptr<UciJson> v, bool replace) {
    if (!root) {
        root = std::make_unique<UciJson>(UciJson::OBJECT);
        current = root.get();
    }
    if (!current) current = root.get();
    if (current->type == UciJson::OBJECT) {
        if (replace) current->set(key, std::move(v));
        else current->add(key, std::move(v));
    } else if (current->type == UciJson::LIST) {
        current->add("", std::move(v));
    }
}

// HttpBodySlot::walk_path: names separated by '/', list indexes as %n or
// [n]; the firmware's error texts.
UciJson* HttpTarget::Body::walk(const std::string& path, std::string& error) const {
    UciJson* cur = root.get();
    if (path.empty()) {
        if (!cur) error = "500 INTERNAL ERROR: CURRENT OBJECT IS NULL";
        return cur;
    }
    size_t start = 0, p = 0;
    auto ch = [&](size_t i) { return i < path.size() ? path[i] : '\0'; };
    for (;;) {
        if (!cur) { error = "500 INTERNAL ERROR: CURRENT OBJECT IS NULL"; return nullptr; }
        const char c = ch(p);
        const bool bracket = c == '[';
        if (c == '%' || bracket) {
            const std::string pre = path.substr(start, p - start);
            if (!pre.empty()) {
                if (cur->type != UciJson::OBJECT) { error = "400 BAD FORMAT: ELEMENT IS NOT AN OBJECT (" + pre + ")"; return nullptr; }
                cur = cur->get(pre);
                if (!cur) { error = "400 BAD FORMAT: ENTRY " + pre + " NOT FOUND"; return nullptr; }
            }
            ++p;
            int idx = 0;
            while (ch(p) >= '0' && ch(p) <= '9') idx = idx * 10 + (ch(p++) - '0');
            if (cur->type != UciJson::LIST) { error = "400 BAD FORMAT: ELEMENT IS NOT INDEXABLE (" + std::to_string(idx) + ")"; return nullptr; }
            cur = idx >= 0 && (size_t)idx < cur->items.size() ? cur->items[(size_t)idx].get() : nullptr;
            if (!cur) { error = "400 BAD FORMAT: INDEX " + std::to_string(idx) + " OUT OF BOUNDS"; return nullptr; }
            if (bracket) {
                if (ch(p) != ']') { error = "400 BAD FORMAT: EXPECTED ']' AFTER INDEX AT " + std::to_string(p); return nullptr; }
                ++p;
            } else if (ch(p) && ch(p) != '/') {
                error = "400 BAD FORMAT: EXPECTED '/' AFTER INDEX AT " + std::to_string(p);
                return nullptr;
            }
            if (!ch(p)) break;
            start = ++p;                            // skips the character after the index
        } else if (!c || c == '/') {
            const std::string pre = path.substr(start, p - start);
            if (pre.empty()) { error = "400 BAD FORMAT: EMPTY SEARCH STRING"; return nullptr; }
            if (cur->type != UciJson::OBJECT) { error = "400 BAD FORMAT: ELEMENT IS NOT AN OBJECT (" + pre + ")"; return nullptr; }
            cur = cur->get(pre);
            if (!cur) { error = "400 BAD FORMAT: ELEMENT " + pre + " NOT FOUND"; return nullptr; }
            if (!c) break;
            start = ++p;
        } else {
            ++p;
        }
    }
    return cur;
}

HttpTarget::HttpTarget(std::function<bool()> networkOn) : m_networkOn(std::move(networkOn)) {}

HttpTarget::~HttpTarget() {
    {
        std::lock_guard<std::mutex> l(m_mx);
        m_quit = true;
        for (auto& j : m_queue) j->cancel = true;
        if (m_job) m_job->cancel = true;
    }
    m_cv.notify_all();
    if (m_thread.joinable()) m_thread.join();
}

int HttpTarget::freeSlot(bool header) const {
    for (int i = 0; i < MAX_HANDLES; ++i)
        if (header ? !m_headers[i] : !m_bodies[i]) return i;
    return -1;
}

void HttpTarget::resetResponses() {
    if (m_job) {                                    // drop_job: the worker lets it go
        m_job->cancel = true;
        m_job.reset();
    }
    m_hasExch = false;
    m_exchData.clear();
    m_hasResponse = false;
    m_responseData.clear();
}

void HttpTarget::releaseAll() {
    resetResponses();
    for (auto& h : m_headers) h.reset();
    for (auto& b : m_bodies) b.reset();
}

void HttpTarget::command(const std::vector<uint8_t>& cmd, UciReply& r) {
    r.data.clear();
    r.last = true;
    r.status = ST_BAD_CMD;
    const uint8_t h = at(cmd, 2);
    switch (at(cmd, 1)) {
    case 0x01: {
        const std::string id = "ULTIMATE HTTP TARGET V1.0";
        r.data.assign(id.begin(), id.end());
        r.status = ST_OK;
        break;
    }
    case 0x10: releaseAll(); r.status = ST_OK; break;
    case 0x11: headerCreate(cmd, r); break;
    case 0x12:
        if (h < MAX_HANDLES) m_headers[h].reset();
        r.status = ST_OK;                           // never fails
        break;
    case 0x13: headerAdd(cmd, r); break;
    case 0x14: headerQuery(cmd, r); break;
    case 0x15: headerList(cmd, r); break;
    case 0x21: bodyCreate(cmd, r); break;
    case 0x22:
        if (h < MAX_HANDLES) m_bodies[h].reset();
        r.status = ST_OK;
        break;
    case 0x23: case 0x24: case 0x25: case 0x26: case 0x27:
        bodyAddPrimitive(cmd, r);
        break;
    case 0x28:
        if (h >= MAX_HANDLES || !m_bodies[h]) break;
        {
            Body& b = *m_bodies[h];                 // move_up
            if (!b.current) b.current = b.root.get();
            if (b.current != b.root.get() && b.current->parent) b.current = b.current->parent;
        }
        r.status = ST_OK;
        break;
    case 0x29: case 0x2A: case 0x2B: bodyPath(cmd, r); break;
    case 0x2C:
        if (h >= MAX_HANDLES || !m_bodies[h]) break;
        if (m_bodies[h]->format != BINARY) { r.status = ST_BAD_REQ; break; }
        if (cmd.size() > 3) m_bodies[h]->blob.insert(m_bodies[h]->blob.end(), cmd.begin() + 3, cmd.end());
        r.status = ST_OK;
        break;
    case 0x2D: bodyAddEncoded(cmd, r); break;
    case 0x2E:
        if (h >= MAX_HANDLES || !m_bodies[h]) { r.status = ST_BAD_REQ; break; }
        m_bodies[h]->clear();
        r.status = ST_OK;
        break;
    case 0x31: exchange(cmd, r, false); break;
    case 0x32: exchange(cmd, r, true); break;
    default: break;
    }
}

void HttpTarget::headerCreate(const std::vector<uint8_t>& cmd, UciReply& r) {
    if (cmd.size() < 7 || cmd[2] < 1 || cmd[2] > 9) return;
    const int slot = freeSlot(true);
    if (slot < 0) { r.status = ST_NO_HDR; return; }
    auto hdr = std::make_unique<Header>();
    hdr->verb = cmd[2];
    std::string u = text(cmd, 3, cmd.size());
    if (u.compare(0, 8, "https://") == 0) { hdr->port = 443; hdr->secure = true; u = u.substr(8); }
    else if (u.compare(0, 7, "http://") == 0) u = u.substr(7);
    const size_t slash = u.find('/');
    if (slash != std::string::npos) { hdr->url = u.substr(slash + 1); u.resize(slash); }
    const size_t colon = u.find(':');
    if (colon != std::string::npos) { hdr->port = (uint16_t)strtol(u.c_str() + colon + 1, nullptr, 10); u.resize(colon); }
    hdr->host = u;
    hdr->set("Host", u);
    m_headers[slot] = std::move(hdr);
    r.data = {(uint8_t)slot};
    r.status = ST_OK;
}

void HttpTarget::headerAdd(const std::vector<uint8_t>& cmd, UciReply& r) {
    if (cmd.size() < 7) return;
    const uint8_t h = cmd[2];
    if (h >= MAX_HANDLES || !m_headers[h]) return;
    const std::string line = text(cmd, 3, cmd.size());
    const size_t sep = line.find(": ");
    if (sep == std::string::npos) { r.status = ST_BAD_FORMAT; return; }
    m_headers[h]->set(line.substr(0, sep), line.substr(sep + 2));
    r.status = ST_OK;
}

void HttpTarget::headerQuery(const std::vector<uint8_t>& cmd, UciReply& r) {
    if (cmd.size() < 4) return;
    const uint8_t h = cmd[2];
    if (h >= MAX_HANDLES || !m_headers[h]) return;
    const std::string* v = m_headers[h]->get(text(cmd, 3, cmd.size()));
    if (!v) { r.status = ST_KEY_MISSING; return; }
    r.data.assign(v->begin(), v->begin() + (long)std::min(v->size(), (size_t)REPLY_BLOCK));
    r.status = ST_OK;
}

void HttpTarget::headerList(const std::vector<uint8_t>& cmd, UciReply& r) {
    if (cmd.size() != 4) return;
    const uint8_t h = cmd[2];
    if (h >= MAX_HANDLES || !m_headers[h]) return;
    const auto& lines = m_headers[h]->lines;
    std::string s;
    const size_t index = cmd[3];
    if (index) {
        if (index > lines.size()) { r.status = ST_BOUNDS; return; }
        s = lines[index - 1].first + ": " + lines[index - 1].second + "\r";
    } else {
        for (const auto& l : lines) s += l.first + ": " + l.second + "\r";
    }
    r.data.assign(s.begin(), s.begin() + (long)std::min(s.size(), (size_t)REPLY_BLOCK));
    r.status = ST_OK;
}

void HttpTarget::bodyCreate(const std::vector<uint8_t>& cmd, UciReply& r) {
    if (cmd.size() != 3) return;
    if (cmd[2] < 1 || cmd[2] > 4) { r.status = ST_BAD_FORMAT; return; }
    const int slot = freeSlot(false);
    if (slot < 0) { r.status = ST_NO_DATA; return; }
    m_bodies[slot] = std::make_unique<Body>(cmd[2]);
    r.data = {(uint8_t)slot};
    r.status = ST_OK;
}

// $23-$27: handle, key length, key, then the value.
void HttpTarget::bodyAddPrimitive(const std::vector<uint8_t>& cmd, UciReply& r) {
    const uint8_t h = at(cmd, 2);
    if (h >= MAX_HANDLES || !m_bodies[h]) return;
    Body& b = *m_bodies[h];
    if (b.format == BINARY) { r.status = ST_BAD_FORMAT; return; }
    const size_t keyLen = at(cmd, 3);
    const std::string key = text(cmd, 4, 4 + keyLen);
    const size_t pos = 4 + keyLen;
    switch (cmd[1]) {
    case 0x23: {                                    // 1-4 bytes, signed, LSB first
        const int n = std::min<int>(4, (int)cmd.size() - (int)pos);
        int32_t v = 0;
        for (int i = n - 1; i >= 0; --i)
            v = i == n - 1 ? (int8_t)cmd[pos + (size_t)i] : (int32_t)((uint32_t)v << 8 | cmd[pos + (size_t)i]);
        b.addValue(key, UciJson::integer(v), true);
        break;
    }
    case 0x24: b.addValue(key, UciJson::boolean(at(cmd, pos) != 0), true); break;
    case 0x25: b.addValue(key, UciJson::string(text(cmd, pos + 1, pos + 1 + at(cmd, pos))), true); break;
    case 0x26: case 0x27: {
        auto j = std::make_unique<UciJson>(cmd[1] == 0x26 ? UciJson::OBJECT : UciJson::LIST);
        UciJson* added = j.get();
        if (!b.root) {
            b.root = std::move(j);
        } else {
            if (!b.current) b.current = b.root.get();
            if (b.current->type == UciJson::OBJECT) b.current->add(key, std::move(j));
            else if (b.current->type == UciJson::LIST) b.current->add("", std::move(j));
            else added = b.current;
        }
        b.current = added;
        break;
    }
    }
    r.status = ST_OK;
}

namespace {

// HttpBodySlot::read_encoded_key / read_encoded_value (BODY_ADD).
bool readKey(const std::vector<uint8_t>& d, size_t& pos, std::string& key, std::string& error) {
    if (pos >= d.size()) { error = "400 BAD FORMAT: KEY LENGTH EXPECTED"; return false; }
    const size_t len = d[pos++];
    if (pos + len > d.size()) { error = "400 BAD FORMAT: KEY OUT OF BOUNDS"; return false; }
    key = text(d, pos, pos + len);
    pos += len;
    return true;
}

std::unique_ptr<UciJson> readValue(const std::vector<uint8_t>& d, size_t& pos, std::string& error) {
    if (pos >= d.size()) { error = "400 BAD FORMAT: VALUE EXPECTED"; return nullptr; }
    switch (d[pos++]) {
    case 1: {
        if (pos + 4 > d.size()) { error = "400 BAD FORMAT: INTEGER OUT OF BOUNDS"; return nullptr; }
        const uint32_t v = d[pos] | d[pos + 1] << 8 | d[pos + 2] << 16 | (uint32_t)d[pos + 3] << 24;
        pos += 4;
        return UciJson::integer((int32_t)v);
    }
    case 2:
        if (pos + 1 > d.size()) { error = "400 BAD FORMAT: BOOL OUT OF BOUNDS"; return nullptr; }
        return UciJson::boolean(d[pos++] != 0);
    case 3: {
        if (pos >= d.size()) { error = "400 BAD FORMAT: STRING LENGTH EXPECTED"; return nullptr; }
        const size_t len = d[pos++];
        if (pos + len > d.size()) { error = "400 BAD FORMAT: STRING OUT OF BOUNDS"; return nullptr; }
        auto s = UciJson::string(text(d, pos, pos + len));
        pos += len;
        return s;
    }
    case 4: {
        if (pos >= d.size()) { error = "400 BAD FORMAT: OBJECT COUNT EXPECTED"; return nullptr; }
        const int n = d[pos++];
        auto obj = std::make_unique<UciJson>(UciJson::OBJECT);
        for (int i = 0; i < n; ++i) {
            std::string key;
            if (!readKey(d, pos, key, error)) return nullptr;
            auto v = readValue(d, pos, error);
            if (!v) return nullptr;
            if (UciJson* old = obj->get(key)) obj->remove(old);
            obj->add(key, std::move(v));
        }
        return obj;
    }
    case 5: {
        if (pos >= d.size()) { error = "400 BAD FORMAT: ARRAY COUNT EXPECTED"; return nullptr; }
        const int n = d[pos++];
        auto list = std::make_unique<UciJson>(UciJson::LIST);
        for (int i = 0; i < n; ++i) {
            auto v = readValue(d, pos, error);
            if (!v) return nullptr;
            list->add("", std::move(v));
        }
        return list;
    }
    default:
        error = "400 BAD FORMAT: UNKNOWN DATA TYPE";
        return nullptr;
    }
}

} // namespace

void HttpTarget::bodyAddEncoded(const std::vector<uint8_t>& cmd, UciReply& r) {
    if (cmd.size() < 4) return;
    const uint8_t h = cmd[2];
    if (h >= MAX_HANDLES || !m_bodies[h]) return;
    Body& b = *m_bodies[h];
    if (b.format == BINARY) { r.status = ST_BAD_FORMAT; return; }
    if (!b.root) b.root = std::make_unique<UciJson>(b.format == JSON_ARRAY ? UciJson::LIST : UciJson::OBJECT);
    if (!b.current) b.current = b.root.get();
    const std::vector<uint8_t> d(cmd.begin() + 3, cmd.end());
    size_t pos = 0;
    std::string error;
    if (b.current->type == UciJson::OBJECT) {
        UciJson staging(UciJson::OBJECT);
        while (pos < d.size()) {
            std::string key;
            if (!readKey(d, pos, key, error)) { r.status = capStatus(error); return; }
            auto v = readValue(d, pos, error);
            if (!v) { r.status = capStatus(error); return; }
            if (UciJson* old = staging.get(key)) staging.remove(old);
            staging.add(key, std::move(v));
        }
        for (size_t i = 0; i < staging.items.size(); ++i) {   // add_value_to_current
            if (UciJson* old = b.current->get(staging.keys[i])) b.current->remove(old);
            b.current->add(staging.keys[i], std::move(staging.items[i]));
        }
    } else if (b.current->type == UciJson::LIST) {
        std::vector<std::unique_ptr<UciJson>> staging;
        while (pos < d.size()) {
            auto v = readValue(d, pos, error);
            if (!v) { r.status = capStatus(error); return; }
            staging.push_back(std::move(v));
        }
        for (auto& v : staging) b.current->add("", std::move(v));
    } else {
        r.status = "400 BAD FORMAT: CURRENT ELEMENT CANNOT CONTAIN VALUES";
        return;
    }
    r.status = ST_OK;
}

// $29 REMOVE, $2A QUERY, $2B MOVE: handle, path.
void HttpTarget::bodyPath(const std::vector<uint8_t>& cmd, UciReply& r) {
    const uint8_t h = at(cmd, 2);
    if (h >= MAX_HANDLES || !m_bodies[h]) { r.status = ST_BAD_REQ; return; }
    Body& b = *m_bodies[h];
    std::string error;
    UciJson* j = b.walk(text(cmd, 3, cmd.size()), error);
    if (!j) { r.status = capStatus(error); return; }
    switch (cmd[1]) {
    case 0x29:
        if (j->parent) {
            for (UciJson* c = b.current; c; c = c->parent)  // keep the cursor alive
                if (c == j) { b.current = j->parent; break; }
            j->parent->remove(j);
        }
        r.status = ST_OK;
        break;
    case 0x2B:
        b.current = j;
        r.status = ST_OK;
        break;
    default:
        resetResponses();
        express(*j, m_responseData);
        m_responseAt = 0;
        m_hasResponse = true;
        nextPart(r);
        break;
    }
}

// HttpTarget::express: a type byte, then the value (lengths and counts one byte).
void HttpTarget::express(const UciJson& j, std::vector<uint8_t>& out) const {
    switch (j.type) {
    case UciJson::INTEGER:
        out.push_back(1);
        for (int i = 0; i < 4; ++i) out.push_back((uint8_t)((uint32_t)j.num >> (8 * i)));
        break;
    case UciJson::BOOL:
        out.push_back(2);
        out.push_back(j.flag ? 1 : 0);
        break;
    case UciJson::STRING:
        out.push_back(3);
        out.push_back((uint8_t)j.str.size());
        out.insert(out.end(), j.str.begin(), j.str.end());
        break;
    case UciJson::OBJECT:
        out.push_back(4);
        out.push_back((uint8_t)j.items.size());
        for (size_t i = 0; i < j.items.size(); ++i) {
            out.push_back((uint8_t)j.keys[i].size());
            out.insert(out.end(), j.keys[i].begin(), j.keys[i].end());
            express(*j.items[i], out);
        }
        break;
    case UciJson::LIST:
        out.push_back(5);
        out.push_back((uint8_t)j.items.size());
        for (const auto& v : j.items) express(*v, out);
        break;
    default: break;
    }
}

// get_more_data: a body query's data, else the rest of a raw exchange's body.
void HttpTarget::nextPart(UciReply& r) {
    std::vector<uint8_t>* src = m_hasResponse ? &m_responseData : m_hasExch ? &m_exchData : nullptr;
    r.data.clear();
    if (!src) { r.last = true; r.status = ST_NO_MORE; return; }
    size_t& from = m_hasResponse ? m_responseAt : m_exchAt;
    const size_t n = std::min((size_t)REPLY_BLOCK, src->size() - from);
    r.data.assign(src->begin() + (long)from, src->begin() + (long)(from + n));
    from += n;
    r.last = n != (size_t)REPLY_BLOCK;
    r.status = ST_OK;
    if (r.last) {
        if (m_hasResponse) { m_hasResponse = false; m_responseData.clear(); }
        else { m_hasExch = false; m_exchData.clear(); }
    }
}

void HttpTarget::more(UciReply& r) { nextPart(r); }

void HttpTarget::exchange(const std::vector<uint8_t>& cmd, UciReply& r, bool raw) {
    const uint8_t hh = at(cmd, 2), bh = at(cmd, 3);
    if (hh >= MAX_HANDLES || !m_headers[hh]) return;
    const Header& hdr = *m_headers[hh];
    const Body* body = bh < MAX_HANDLES ? m_bodies[bh].get() : nullptr;

    auto job = std::make_shared<Job>();
    job->raw = raw;
    job->head = hdr.verb == 6;
    job->host = hdr.host;
    job->port = hdr.port;
    job->header = std::make_unique<Header>();
    job->header->verb = hdr.verb;
    job->header->secure = hdr.secure;
    job->header->host = hdr.host;
    job->header->url = hdr.url;
    job->header->port = hdr.port;
    if (body) {
        std::string data;
        body->render(data);
        hdr.render(job->request, contentType(body->format), (int)data.size());
        job->request += data;
    } else {
        hdr.render(job->request, nullptr, -1);
    }
    job->networkOn = m_networkOn ? m_networkOn() : false;
    job->secure = hdr.secure;
    job->caFile = m_caFile;
    job->timeoutMs = m_timeoutMs;

    resetResponses();
    {
        std::lock_guard<std::mutex> l(m_mx);
        if ((int)m_queue.size() >= QUEUE_DEPTH) { r.status = ST_UNAVAILABLE; return; }
        if (!m_thread.joinable()) m_thread = std::thread(&HttpTarget::worker, this);
        m_queue.push_back(job);
    }
    m_cv.notify_all();
    m_job = job;
    r.deferred = true;
}

// HttpTarget::deferred_reply.
bool HttpTarget::poll(UciReply& r) {
    if (m_job && !m_job->done) return false;
    std::shared_ptr<Job> j = std::move(m_job);
    r.data.clear();
    r.last = true;
    if (!j || !j->ok) { r.status = ST_UNAVAILABLE; return true; }
    if (j->raw) {
        m_exchData = std::move(j->body);
        m_exchAt = 0;
        m_hasExch = true;
        nextPart(r);
        r.status = capStatus(j->rawHeader);
        return true;
    }
    auto json = UciJson::parse(std::string(j->body.begin(), j->body.end()));
    if (!json) { r.status = ST_NO_JSON; return true; }
    const int b = freeSlot(false);
    if (b < 0) { r.status = ST_NO_DATA; return true; }
    const int h = freeSlot(true);
    if (h < 0) { r.status = ST_NO_HDR; return true; }
    auto body = std::make_unique<Body>(JSON_OBJ);
    if (json->type == UciJson::LIST) body->format = JSON_ARRAY;
    body->root = std::move(json);
    body->current = body->root.get();
    m_bodies[b] = std::move(body);
    m_headers[h] = std::move(j->header);
    for (const auto& f : j->fields) m_headers[h]->set(f.first, f.second);
    r.data = {(uint8_t)h, (uint8_t)b};
    r.status = capStatus(j->statusLine);
    return true;
}

void HttpTarget::abort(int) { resetResponses(); }

void HttpTarget::c64Reset() { releaseAll(); }

std::string HttpTarget::summary() const {
    int h = 0, b = 0;
    for (const auto& x : m_headers) h += x ? 1 : 0;
    for (const auto& x : m_bodies) b += x ? 1 : 0;
    std::string s = std::to_string(h) + " header and " + std::to_string(b) + " body handles";
    if (m_job) s += ", an exchange running";
    return s;
}

void HttpTarget::worker() {
    for (;;) {
        std::shared_ptr<Job> job;
        {
            std::unique_lock<std::mutex> l(m_mx);
            m_cv.wait(l, [this] { return m_quit || !m_queue.empty(); });
            if (m_quit) return;
            job = m_queue.front();
            m_queue.pop_front();
        }
        if (!job->cancel) runJob(*job);             // one aborted while queued isn't started
        job->done = true;
    }
}

// ---------------------------------------------------------------------------
// The exchange (network/http_request.cc, httpd's http_protocol.c)
// ---------------------------------------------------------------------------

namespace {

constexpr int SLICE_MS = 50;

using Clock = std::chrono::steady_clock;

struct Wait {
    const std::atomic<bool>& cancel;
    int timeoutMs;
    Clock::time_point last = Clock::now();
    void progress() { last = Clock::now(); }
    bool again() const {
        return !cancel && std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - last).count() < timeoutMs;
    }
};

bool token(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c && strchr("!#$%&'*+-.^_`|~", c));
}

bool clean(const std::string& s) {
    for (unsigned char c : s)
        if ((c < 32 && c != '\t') || c == 127) return false;
    return true;
}

enum class BodyType { NONE, SIZE, CHUNKED, UNTIL_CLOSE };

// parse_response_header: the status line and the fields, and how the body
// is framed. False on a response it refuses.
bool parseHeader(const std::string& hdr, int& status, std::string& statusLine,
                 std::vector<std::pair<std::string, std::string>>& fields,
                 BodyType& type, size_t& length, bool head) {
    size_t eol = hdr.find("\r\n");
    if (eol == std::string::npos || eol < 12) return false;
    const std::string line = hdr.substr(0, eol);
    if (line.compare(0, 9, "HTTP/1.0 ") && line.compare(0, 9, "HTTP/1.1 ")) return false;
    if (line[9] < '1' || line[9] > '5' || line[10] < '0' || line[10] > '9' || line[11] < '0' || line[11] > '9') return false;
    if (line.size() > 12 && line[12] != ' ') return false;
    if (!clean(line.substr(12))) return false;
    status = (line[9] - '0') * 100 + (line[10] - '0') * 10 + (line[11] - '0');
    if (status == 101) return false;                // a protocol upgrade
    statusLine = line.substr(9);
    fields.clear();
    bool lengthSeen = false, chunked = false;
    length = 0;
    for (size_t at = eol + 2;;) {
        eol = hdr.find("\r\n", at);
        if (eol == std::string::npos) return false;
        if (eol == at) break;
        std::string f = hdr.substr(at, eol - at);
        at = eol + 2;
        const size_t colon = f.find(':');
        if (colon == std::string::npos || colon == 0) return false;
        for (size_t i = 0; i < colon; ++i) if (!token((unsigned char)f[i])) return false;
        std::string key = f.substr(0, colon), value = f.substr(colon + 1);
        const size_t b = value.find_first_not_of(" \t");
        value = b == std::string::npos ? "" : value.substr(b);
        while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.pop_back();
        if (!clean(value)) return false;
        if (strcasecmp(key.c_str(), "Content-Length") == 0) {
            if (value.empty()) return false;
            size_t v = 0;
            for (char c : value) {
                if (c < '0' || c > '9' || v > (size_t)(0x7FFFFFFF - (c - '0')) / 10) return false;
                v = v * 10 + (size_t)(c - '0');
            }
            if (lengthSeen && v != length) return false;
            lengthSeen = true;
            length = v;
        } else if (strcasecmp(key.c_str(), "Transfer-Encoding") == 0) {
            if (chunked || strcasecmp(value.c_str(), "chunked")) return false;
            chunked = true;
        }
        fields.emplace_back(key, value);
    }
    if (lengthSeen && chunked) return false;
    type = chunked ? BodyType::CHUNKED : lengthSeen ? (length ? BodyType::SIZE : BodyType::NONE) : BodyType::UNTIL_CLOSE;
    if (head || status < 200 || status == 204 || status == 304) type = BodyType::NONE;
    return true;
}

void keep(std::vector<uint8_t>& body, const char* p, size_t n) {
    const size_t room = (size_t)HttpTarget::MAX_BODY - std::min(body.size(), (size_t)HttpTarget::MAX_BODY);
    body.insert(body.end(), p, p + std::min(n, room));
}

// The connection: the socket, or TLS over it. send/recv give a count, 0 at
// the end of the stream, or -1 to wait (`wantWrite` says for what) and -2
// on an error.
struct Conn {
    int fd;
#ifdef MMEMU_HAVE_OPENSSL
    SSL_CTX* ctx = nullptr;
    SSL* ssl = nullptr;
    ~Conn() {
        if (ssl) SSL_free(ssl);
        if (ctx) SSL_CTX_free(ctx);
    }
    int sslResult(int rc, bool& wantWrite) {
        if (rc > 0) return rc;
        switch (SSL_get_error(ssl, rc)) {
        case SSL_ERROR_WANT_READ: wantWrite = false; return -1;
        case SSL_ERROR_WANT_WRITE: wantWrite = true; return -1;
        case SSL_ERROR_ZERO_RETURN: return 0;
        default: return -2;
        }
    }
#endif
    bool waitFor(bool write, Wait& wait) {
        pollfd p{fd, (short)(write ? POLLOUT : POLLIN), 0};
        ::poll(&p, 1, SLICE_MS);
        return wait.again();
    }
    long send(const char* d, size_t n, bool& wantWrite) {
#ifdef MMEMU_HAVE_OPENSSL
        if (ssl) return sslResult(SSL_write(ssl, d, (int)n), wantWrite);
#endif
        wantWrite = true;
        const ssize_t k = ::send(fd, d, n, MSG_NOSIGNAL);
        if (k >= 0) return (long)k;
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? -1 : -2;
    }
    long recv(char* d, size_t n, bool& wantWrite) {
#ifdef MMEMU_HAVE_OPENSSL
        if (ssl) return sslResult(SSL_read(ssl, d, (int)n), wantWrite);
#endif
        wantWrite = false;
        const ssize_t k = ::recv(fd, d, n, 0);
        if (k >= 0) return (long)k;
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? -1 : -2;
    }
#ifdef MMEMU_HAVE_OPENSSL
    // TLS 1.2 or later, the certificate checked against the trusted ones
    // and the host (a name, or an address written as one).
    bool startTls(const std::string& host, const std::string& caFile, Wait& wait) {
        ctx = SSL_CTX_new(TLS_client_method());
        if (!ctx) return false;
        SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
        SSL_CTX_set_options(ctx, SSL_OP_IGNORE_UNEXPECTED_EOF);   // a server closing ends the body
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
        if (caFile.empty() ? SSL_CTX_set_default_verify_paths(ctx) != 1
                           : SSL_CTX_load_verify_locations(ctx, caFile.c_str(), nullptr) != 1) return false;
        ssl = SSL_new(ctx);
        if (!ssl || SSL_set_fd(ssl, fd) != 1) return false;
        in_addr a{};
        if (inet_pton(AF_INET, host.c_str(), &a) == 1) {
            if (X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), host.c_str()) != 1) return false;
        } else {
            SSL_set_tlsext_host_name(ssl, host.c_str());
            if (SSL_set1_host(ssl, host.c_str()) != 1) return false;
        }
        for (;;) {
            bool wantWrite = false;
            const int rc = sslResult(SSL_connect(ssl), wantWrite);
            if (rc > 0) return true;
            if (rc != -1 || !waitFor(wantWrite, wait)) return false;
        }
    }
#endif
};

} // namespace

bool HttpTarget::tlsAvailable() {
#ifdef MMEMU_HAVE_OPENSSL
    return true;
#else
    return false;
#endif
}

void HttpTarget::runJob(Job& job) {
    if (!job.networkOn || job.host.empty()) return;
    Wait wait{job.cancel, job.timeoutMs};

    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(job.host.c_str(), nullptr, &hints, &res) != 0 || !res) return;
    sockaddr_in addr = *reinterpret_cast<sockaddr_in*>(res->ai_addr);
    freeaddrinfo(res);
    addr.sin_port = htons(job.port);

    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return;
    struct Closer { int fd; ~Closer() { close(fd); } } closer{fd};
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);

    wait.progress();                                // the name lookup isn't part of the wait
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0) {
        if (errno != EINPROGRESS) return;
        for (;;) {
            pollfd p{fd, POLLOUT, 0};
            const int rc = ::poll(&p, 1, SLICE_MS);
            if (rc > 0) break;
            if (rc < 0 && errno != EINTR) return;
            if (!wait.again()) return;
        }
        int err = 0;
        socklen_t len = sizeof err;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0 || err) return;
    }

    Conn conn{fd};
#ifdef MMEMU_HAVE_OPENSSL
    if (job.secure && !conn.startTls(job.host, job.caFile, wait)) return;
#endif
    for (size_t sent = 0; sent < job.request.size();) {
        bool wantWrite = true;
        const long n = conn.send(job.request.data() + sent, job.request.size() - sent, wantWrite);
        if (n > 0) { sent += (size_t)n; wait.progress(); continue; }
        if (n != -1 || !conn.waitFor(wantWrite, wait)) return;
    }

    // The response: headers (interim 1xx ones skipped, up to 8), then the body.
    wait.progress();
    std::string buf;
    bool inHeader = true;
    int interim = 0;
    BodyType type = BodyType::NONE;
    size_t remaining = 0;
    enum { CHUNK_SIZE, CHUNK_DATA, CHUNK_END, TRAILER } chunk = CHUNK_SIZE;
    bool complete = false, eof = false;
    while (!complete) {
        // take what the buffer holds
        bool progressed = true;
        while (progressed && !complete) {
            progressed = false;
            if (inHeader) {
                const size_t end = buf.find("\r\n\r\n");
                const size_t len = end == std::string::npos ? buf.size() : end + 4;
                if (buf.find('\0') < len) return;
                if (end == std::string::npos) {
                    if (buf.size() >= (size_t)MAX_HEADER) return;
                    break;
                }
                if (len > (size_t)MAX_HEADER) return;
                const std::string hdr = buf.substr(0, len);
                buf.erase(0, len);
                job.rawHeader = hdr.substr(0, std::min(len, (size_t)MAX_STATUS));
                int status = 0;
                if (!parseHeader(hdr, status, job.statusLine, job.fields, type, remaining, job.head)) return;
                if (status < 200) {
                    if (++interim > 8) return;
                    progressed = true;
                    continue;
                }
                inHeader = false;
                progressed = true;
                if (type == BodyType::NONE) complete = true;
                continue;
            }
            if (type == BodyType::SIZE) {
                const size_t n = std::min(remaining, buf.size());
                keep(job.body, buf.data(), n);
                buf.erase(0, n);
                remaining -= n;
                if (!remaining) complete = true;
            } else if (type == BodyType::UNTIL_CLOSE) {
                keep(job.body, buf.data(), buf.size());
                buf.clear();
                if (eof) complete = true;
            } else {                                // chunked
                if (chunk == CHUNK_SIZE || chunk == TRAILER || chunk == CHUNK_END) {
                    const size_t eol = buf.find("\r\n");
                    if (eol == std::string::npos) {
                        if (buf.size() > 1024) return;
                        break;
                    }
                    const std::string line = buf.substr(0, eol);
                    buf.erase(0, eol + 2);
                    progressed = true;
                    if (chunk == CHUNK_END) {
                        if (!line.empty()) return;
                        chunk = CHUNK_SIZE;
                    } else if (chunk == TRAILER) {
                        if (line.empty()) complete = true;
                    } else {
                        size_t size = 0, i = 0;
                        for (; i < line.size() && isxdigit((unsigned char)line[i]); ++i) {
                            if (size > 0x7FFFFFF) return;
                            size = size * 16 + (size_t)(isdigit((unsigned char)line[i]) ? line[i] - '0' : (line[i] | 0x20) - 'a' + 10);
                        }
                        if (!i || (i < line.size() && line[i] != ';' && line[i] != ' ' && line[i] != '\t')) return;
                        if (size) { remaining = size; chunk = CHUNK_DATA; }
                        else chunk = TRAILER;
                    }
                } else {
                    const size_t n = std::min(remaining, buf.size());
                    if (!n) break;
                    keep(job.body, buf.data(), n);
                    buf.erase(0, n);
                    remaining -= n;
                    progressed = true;
                    if (!remaining) chunk = CHUNK_END;
                }
            }
        }
        if (complete) break;
        if (eof) {                                  // an early end, unless the body runs to it
            if (!inHeader && type == BodyType::UNTIL_CLOSE) complete = true;
            break;
        }
        char tmp[1024];
        bool wantWrite = false;
        const long n = conn.recv(tmp, sizeof tmp, wantWrite);
        if (n > 0) {
            buf.append(tmp, (size_t)n);
            wait.progress();
            if (job.cancel) return;
        } else if (n == 0) {
            eof = true;
        } else if (n == -1) {
            if (!conn.waitFor(wantWrite, wait)) return;
        } else {
            return;
        }
    }
    job.ok = complete;
}
