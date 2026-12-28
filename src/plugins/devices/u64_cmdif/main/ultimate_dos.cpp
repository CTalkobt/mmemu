#include "ultimate_dos.h"
#include "plugins/devices/iec_drive/main/iec_drive.h"
#include "plugins/cbm-loader/main/cbm_sector_disk.h"
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
// dos.h
enum : uint8_t {
    DOS_CMD_IDENTIFY = 0x01, DOS_CMD_OPEN_FILE = 0x02, DOS_CMD_CLOSE_FILE = 0x03, DOS_CMD_READ_DATA = 0x04,
    DOS_CMD_WRITE_DATA = 0x05, DOS_CMD_FILE_SEEK = 0x06, DOS_CMD_FILE_INFO = 0x07, DOS_CMD_FILE_STAT = 0x08,
    DOS_CMD_DELETE_FILE = 0x09, DOS_CMD_RENAME_FILE = 0x0A, DOS_CMD_COPY_FILE = 0x0B, DOS_CMD_CHANGE_DIR = 0x11,
    DOS_CMD_GET_PATH = 0x12, DOS_CMD_OPEN_DIR = 0x13, DOS_CMD_READ_DIR = 0x14, DOS_CMD_COPY_UI_PATH = 0x15,
    DOS_CMD_CREATE_DIR = 0x16, DOS_CMD_COPY_HOME_PATH = 0x17, DOS_CMD_LOAD_REU = 0x21, DOS_CMD_SAVE_REU = 0x22,
    DOS_CMD_MOUNT_DISK = 0x23, DOS_CMD_UMOUNT_DISK = 0x24, DOS_CMD_SWAP_DISK = 0x25, DOS_CMD_GET_TIME = 0x26,
    DOS_CMD_SET_TIME = 0x27, DOS_CMD_ECHO = 0xF0,
};
// fs_errors_flags.h
enum : uint8_t { FA_READ = 0x01, FA_WRITE = 0x02, FA_CREATE_NEW = 0x04, FA_CREATE_ALWAYS = 0x08, FA_OPEN_ALWAYS = 0x10 };
// FAT attributes
enum : uint8_t { AM_RDO = 0x01, AM_HID = 0x02, AM_VOL = 0x08, AM_DIR = 0x10, AM_ARC = 0x20 };

const char* const WDNAMES[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};

std::string lower(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// The command's bytes from `from` up to a NUL or its end (the firmware
// puts a NUL after the command)
std::string str(const std::vector<uint8_t>& cmd, size_t from) {
    std::string s;
    for (size_t i = from; i < cmd.size() && cmd[i]; ++i) s += (char)cmd[i];
    return s;
}

uint8_t at(const std::vector<uint8_t>& cmd, size_t i) { return i < cmd.size() ? cmd[i] : 0; }

uint32_t le32(const std::vector<uint8_t>& cmd, size_t i) {
    return (uint32_t)at(cmd, i) | (uint32_t)at(cmd, i + 1) << 8 | (uint32_t)at(cmd, i + 2) << 16 |
           (uint32_t)at(cmd, i + 3) << 24;
}

void setText(UciReply& r, const std::string& s) { r.data.assign(s.begin(), s.end()); }

// A name in a host directory, case-blind as on FAT: the exact one first
bool findIn(const fs::path& dir, const std::string& name, fs::path& out) {
    std::error_code ec;
    if (fs::exists(dir / name, ec)) {
        out = dir / name;
        return true;
    }
    const std::string want = lower(name);
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (lower(it->path().filename().string()) == want) {
            out = it->path();
            return true;
        }
    }
    return false;
}
}  // namespace

const char* UltimateDos::errorString(FResult r) {
    switch (r) {
        case FR_OK:              return "OK!";
        case FR_DISK_ERR:        return "DISK ERROR";
        case FR_INT_ERR:         return "INTERNAL ERROR";
        case FR_NOT_READY:       return "DEVICE NOT READY";
        case FR_NO_FILE:         return "FILE DOESN'T EXIST";
        case FR_NO_PATH:         return "PATH DOESN'T EXIST";
        case FR_INVALID_NAME:    return "INVALID NAME";
        case FR_DENIED:          return "ACCESS DENIED";
        case FR_EXIST:           return "FILE EXISTS";
        case FR_INVALID_OBJECT:  return "INVALID OBJECT";
        case FR_WRITE_PROTECTED: return "WRITE PROTECTED";
        case FR_DISK_FULL:       return "DISK IS FULL";
        case FR_DIR_NOT_EMPTY:   return "DIRECTORY NOT EMPTY";
    }
    return "UNKNOWN ERROR";
}

UltimateDos::FResult UltimateDos::fromErrno(int e) {
    switch (e) {
        case ENOENT:    return FR_NO_FILE;
        case ENOTDIR:   return FR_NO_PATH;
        case EACCES:
        case EPERM:
        case EISDIR:    return FR_DENIED;
        case EEXIST:    return FR_EXIST;
        case ENOSPC:    return FR_DISK_FULL;
        case ENOTEMPTY: return FR_DIR_NOT_EMPTY;
        case EROFS:     return FR_WRITE_PROTECTED;
        default:        return FR_DISK_ERR;
    }
}

// Path::cd: a leading '/' starts from the root; ".." goes up, "." stays
std::vector<std::string> UltimateDos::apply(std::vector<std::string> elems, const std::string& path) {
    size_t i = 0;
    if (!path.empty() && (path[0] == '/' || path[0] == '\\')) {
        elems.clear();
        i = 1;
    }
    while (i <= path.size()) {
        size_t j = path.find_first_of("/\\", i);
        if (j == std::string::npos) j = path.size();
        const std::string part = path.substr(i, j - i);
        if (part == "..") {
            if (!elems.empty()) elems.pop_back();
        } else if (!part.empty() && part != ".") {
            elems.push_back(part);
        }
        i = j + 1;
    }
    return elems;
}

std::string UltimateDos::path() const {
    std::string p = "/";
    for (const auto& e : m_elems) p += e + "/";
    return p;
}

// A path in the volume as a directory: a host directory, or a disk image
// (D64/D71/D81, the last element: the file manager enters it as one);
// NO_DIR for the root (which isn't one) and for anything missing
UltimateDos::DirKind UltimateDos::resolveDir(const std::vector<std::string>& elems, fs::path& out) const {
    if (elems.empty() || m_host.root.empty() || lower(elems[0]) != lower(m_host.volume)) return NO_DIR;
    std::error_code ec;
    fs::path p = m_host.root;
    if (!fs::is_directory(p, ec)) return NO_DIR;
    for (size_t i = 1; i < elems.size(); ++i) {
        fs::path next;
        if (!findIn(p, elems[i], next)) return NO_DIR;
        if (!fs::is_directory(next, ec)) {
            if (i + 1 == elems.size() && cbmdir::isImage(next.string()) && cbmdir::open(next.string())) {
                out = next;
                return IMAGE_DIR;
            }
            return NO_DIR;
        }
        p = next;
    }
    out = p;
    return HOST_DIR;
}

bool UltimateDos::hostDir(const std::vector<std::string>& elems, fs::path& out) const {
    return resolveDir(elems, out) == HOST_DIR;
}

UltimateDos::Lookup UltimateDos::lookup(const std::string& name) const {
    Lookup l;
    l.elems = apply(m_elems, name);
    if (l.elems.empty()) { l.res = FR_DENIED; return l; }     // the root: no file system
    if (l.elems.size() == 1) {                                  // a volume
        fs::path p;
        l.res = hostDir(l.elems, p) ? FR_OK : FR_NO_FILE;
        l.host = p;
        return l;
    }
    std::vector<std::string> parent(l.elems.begin(), l.elems.end() - 1);
    fs::path dir;
    const DirKind kind = resolveDir(parent, dir);
    if (kind == NO_DIR) { l.res = FR_NO_PATH; return l; }
    if (kind == IMAGE_DIR) {
        // FileSystemCBM::find_file: the name as a pattern on the FAT forms
        l.inImage = true;
        l.image = dir;
        l.res = FR_NO_FILE;
        auto disk = cbmdir::open(dir.string());
        if (!disk) { l.res = FR_NO_PATH; return l; }
        for (const auto& e : cbmdir::list(*disk)) {
            if (e.attrib & AM_VOL) continue;
            if (cbmdir::patternMatch(l.elems.back(), cbmdir::fatName(e))) {
                l.entry = e;
                l.res = FR_OK;
                break;
            }
        }
        return l;
    }
    fs::path found;
    if (findIn(dir, l.elems.back(), found)) {
        l.host = found;
        l.res = FR_OK;
    } else {
        l.host = dir / l.elems.back();
        l.res = FR_NO_FILE;
    }
    return l;
}

// FileManager::get_directory: the root holds the volume
bool UltimateDos::listDir(const std::vector<std::string>& elems, std::vector<Entry>& out) const {
    out.clear();
    if (elems.empty()) {
        if (!m_host.root.empty()) out.push_back({AM_DIR, m_host.volume});
        return true;
    }
    fs::path dir;
    const DirKind kind = resolveDir(elems, dir);
    if (kind == NO_DIR) return false;
    if (kind == IMAGE_DIR) {
        // DirInCBM's order, the volume first; get_directory hides names
        // starting with '.'
        auto disk = cbmdir::open(dir.string());
        if (!disk) return false;
        for (const auto& e : cbmdir::list(*disk))
            if (e.name.empty() || e.name[0] != '.') out.push_back({e.attrib, e.name});
        return true;
    }
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string n = it->path().filename().string();
        uint8_t a = it->is_directory(ec) ? AM_DIR : AM_ARC;
        if (!n.empty() && n[0] == '.') a |= AM_HID;
        if (access(it->path().c_str(), W_OK) != 0) a |= AM_RDO;
        out.push_back({a, n});
    }
    if (ec) return false;
    std::sort(out.begin(), out.end(), [](const Entry& x, const Entry& y) { return lower(x.name) < lower(y.name); });
    return true;
}

// t_dos_info: size, FAT date and time, the extension (3, space padded),
// the attributes, the name (up to 63)
bool UltimateDos::fileInfo(const fs::path& p, const std::string& name, std::vector<uint8_t>& out) const {
    struct stat st{};
    if (stat(p.c_str(), &st) != 0) return false;
    const bool dir = S_ISDIR(st.st_mode);
    const uint32_t size = dir ? 0 : (uint32_t)st.st_size;
    struct tm tm{};
    const time_t mt = st.st_mtime;
    localtime_r(&mt, &tm);
    const int year = std::max(0, tm.tm_year + 1900 - 1980);
    const uint16_t date = (uint16_t)(year << 9 | (tm.tm_mon + 1) << 5 | tm.tm_mday);
    const uint16_t time = (uint16_t)(tm.tm_hour << 11 | tm.tm_min << 5 | tm.tm_sec / 2);
    out.clear();
    for (int i = 0; i < 4; ++i) out.push_back((uint8_t)(size >> (8 * i)));
    out.push_back((uint8_t)date); out.push_back((uint8_t)(date >> 8));
    out.push_back((uint8_t)time); out.push_back((uint8_t)(time >> 8));
    std::string ext;
    const size_t dot = name.rfind('.');
    if (dot != std::string::npos && dot > 0) ext = name.substr(dot + 1, 3);
    for (int i = 0; i < 3; ++i) out.push_back(i < (int)ext.size() ? (uint8_t)toupper((unsigned char)ext[i]) : ' ');
    uint8_t a = dir ? AM_DIR : AM_ARC;
    if (access(p.c_str(), W_OK) != 0) a |= AM_RDO;
    out.push_back(a);
    for (size_t i = 0; i < name.size() && i < 63; ++i) out.push_back((uint8_t)name[i]);
    return true;
}

// t_dos_info for a file in an image (its directory entry)
void UltimateDos::imageInfo(const cbmdir::Entry& e, std::vector<uint8_t>& out) const {
    out.clear();
    for (int i = 0; i < 4; ++i) out.push_back((uint8_t)(e.size >> (8 * i)));
    out.push_back((uint8_t)e.date); out.push_back((uint8_t)(e.date >> 8));
    out.push_back((uint8_t)e.time); out.push_back((uint8_t)(e.time >> 8));
    for (int i = 0; i < 3; ++i) out.push_back(i < (int)e.ext.size() ? (uint8_t)e.ext[(size_t)i] : ' ');
    out.push_back(e.attrib);
    for (size_t i = 0; i < e.name.size() && i < 63; ++i) out.push_back((uint8_t)e.name[i]);
}

namespace {
UltimateDos::FResult fromCbmDos(int code) {
    switch (code) {
        case 0:  return UltimateDos::FR_OK;
        case 26: return UltimateDos::FR_WRITE_PROTECTED;
        case 33: return UltimateDos::FR_INVALID_NAME;
        case 62: return UltimateDos::FR_NO_FILE;
        case 63: return UltimateDos::FR_EXIST;
        case 72: return UltimateDos::FR_DISK_FULL;
        default: return UltimateDos::FR_DISK_ERR;
    }
}

bool readAll(FILE* f, std::vector<uint8_t>& out) {
    out.clear();
    if (fseek(f, 0, SEEK_SET) != 0) return false;
    uint8_t buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
    return !ferror(f);
}
}  // namespace

// FileSystemCBM::file_open: the file's bytes go into a temporary file
UltimateDos::FResult UltimateDos::openInImage(const Lookup& l, uint8_t flags) {
    const bool writes = flags & (FA_WRITE | FA_CREATE_NEW | FA_CREATE_ALWAYS | FA_OPEN_ALWAYS);
    auto disk = cbmdir::open(l.image.string());
    if (!disk) return FR_DISK_ERR;
    if (writes && !disk->writable()) return FR_WRITE_PROTECTED;
    bool create = false, clear = false;
    if (l.res == FR_NO_FILE) {
        create = (flags & (FA_CREATE_NEW | FA_CREATE_ALWAYS | FA_OPEN_ALWAYS)) != 0;
        if (!create) return FR_NO_FILE;
    } else if (l.res == FR_OK) {
        if (flags & FA_CREATE_NEW) return FR_EXIST;
        clear = (flags & FA_CREATE_ALWAYS) != 0;
    } else {
        return l.res;
    }
    cbmdir::Entry e = l.entry;
    std::string pet;
    uint8_t type;
    std::vector<uint8_t> bytes;
    if (create) {
        // CbmFileName::init: the extension gives the type
        bool cut;
        type = cbmdir::typeFromName(l.elems.back(), cut);
        pet = cbmdir::fatToPetscii(l.elems.back(), cut);
        if (type == 4 || type == 7) return FR_DENIED;     // REL, CVT: not here
        if (pet.empty()) return FR_INVALID_NAME;
        e = cbmdir::Entry{};
        e.name = pet;
        e.type = (uint8_t)(0x80 | type);
        e.ext = type == 1 ? "SEQ" : type == 3 ? "USR" : "PRG";
    } else {
        if (e.attrib & AM_DIR) return FR_DENIED;
        pet = e.name;
        type = e.type & 0x07;
        // What goes back is a plain block chain: SEQ, PRG, USR
        if (writes && (type < 1 || type > 3 || e.ext == "CVT")) return FR_DENIED;
        if (clear) e.size = 0;
        else bytes = cbmdir::read(*disk, e);
    }
    FILE* f = tmpfile();
    if (!f) return FR_INT_ERR;
    if (!bytes.empty() && fwrite(bytes.data(), 1, bytes.size(), f) != bytes.size()) {
        fclose(f);
        return FR_INT_ERR;
    }
    rewind(f);
    m_file = f;
    m_fileHost = l.image;
    m_fileName = cbmdir::fatName(e);
    m_inImage = true;
    m_imageDirty = create || clear;
    m_imageEntry = e;
    m_imagePet = pet;
    m_imageType = type;
    m_canRead = (flags & FA_READ) != 0;
    m_canWrite = (flags & FA_WRITE) != 0;
    return FR_OK;
}

// A written or new file in an image goes back to it (replacing the old one)
UltimateDos::FResult UltimateDos::closeFile() {
    FResult res = FR_OK;
    if (m_file && m_inImage && m_imageDirty) {
        std::vector<uint8_t> data;
        auto disk = cbmdir::open(m_fileHost.string());
        if (!readAll(m_file, data)) res = FR_DISK_ERR;
        else if (!disk) res = FR_DISK_ERR;
        else res = fromCbmDos(disk->writeFile(m_imagePet, m_imageType, data, true));
    }
    if (m_file) fclose(m_file);
    m_file = nullptr;
    m_inImage = m_imageDirty = false;
    return res;
}

// FileManager::fcopy: into the destination directory under the source's
// name, from or to a disk image
UltimateDos::FResult UltimateDos::copyFile(const Lookup& a, const Lookup& d) {
    std::vector<uint8_t> bytes;
    std::string name;
    std::error_code ec;
    if (a.inImage) {
        auto src = cbmdir::open(a.image.string());
        if (!src) return FR_DISK_ERR;
        if (a.entry.attrib & AM_DIR) return FR_DENIED;
        bytes = cbmdir::read(*src, a.entry);
        name = cbmdir::fatName(a.entry);
    } else {
        if (fs::is_directory(a.host, ec)) return FR_DENIED;
        FILE* f = fopen(a.host.c_str(), "rb");
        if (!f) return fromErrno(errno);
        const bool ok = readAll(f, bytes);
        fclose(f);
        if (!ok) return FR_DISK_ERR;
        name = a.host.filename().string();
    }
    fs::path dir;
    const DirKind kind = resolveDir(d.elems, dir);
    if (kind == NO_DIR) return FR_NO_PATH;
    if (kind == HOST_DIR) {
        fs::path dest;
        if (findIn(dir, name, dest)) return FR_EXIST;
        FILE* f = fopen((dir / name).c_str(), "wb");
        if (!f) return fromErrno(errno);
        const bool ok = bytes.empty() || fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
        fclose(f);
        return ok ? FR_OK : FR_DISK_ERR;
    }
    auto disk = cbmdir::open(dir.string());
    if (!disk) return FR_DISK_ERR;
    if (!disk->writable()) return FR_WRITE_PROTECTED;
    for (const auto& e : cbmdir::list(*disk))
        if (!(e.attrib & AM_VOL) && cbmdir::patternMatch(name, cbmdir::fatName(e))) return FR_EXIST;
    bool cut;
    const uint8_t type = cbmdir::typeFromName(name, cut);
    if (type == 4 || type == 7) return FR_DENIED;
    const std::string pet = cbmdir::fatToPetscii(name, cut);
    if (pet.empty()) return FR_INVALID_NAME;
    return fromCbmDos(disk->writeFile(pet, type, bytes, false));
}

void UltimateDos::c64Reset() {
    closeFile();
    m_state = IDLE;
    m_dir.clear();
}

// Dos::cd: the new path must list, or the old one stays
void UltimateDos::cd(const std::string& to, UciReply& r) {
    const auto elems = apply(m_elems, to);
    std::vector<Entry> list;
    if (listDir(elems, list)) {
        m_elems = elems;
        m_dir = std::move(list);
        r.status = "00,OK";
    } else {
        m_dir.clear();
        r.status = "83,NO SUCH DIRECTORY";
    }
}

void UltimateDos::command(const std::vector<uint8_t>& cmd, UciReply& r) {
    r.data.clear();
    r.last = true;
    auto fsStatus = [&](FResult res) { r.status = res == FR_OK ? "00,OK" : errorString(res); };
    switch (at(cmd, 1)) {
        case DOS_CMD_IDENTIFY:
            setText(r, "ULTIMATE-II DOS V1.2");
            r.status = "00,OK";
            break;

        case DOS_CMD_OPEN_FILE: {
            closeFile();            // a second OPEN replaces the first
            const uint8_t flags = at(cmd, 2);
            const std::string name = str(cmd, 3);
            Lookup l = lookup(name);
            if (l.inImage) { fsStatus(openInImage(l, flags)); break; }
            FResult res = l.res;
            std::error_code ec;
            // FileManager::fopen_impl
            if (l.elems.size() == 1) res = FR_DENIED;          // a volume
            if (res == FR_OK && fs::is_directory(l.host, ec)) res = FR_NO_FILE;
            if (res == FR_DENIED || res == FR_NO_PATH) { fsStatus(res); break; }
            if (res == FR_OK && (flags & FA_CREATE_NEW)) { fsStatus(FR_EXIST); break; }
            bool create = (flags & FA_CREATE_NEW) && res == FR_NO_FILE;
            create |= (flags & FA_CREATE_ALWAYS) != 0;
            create |= (flags & FA_OPEN_ALWAYS) && res == FR_NO_FILE;
            if (res != FR_OK && !create) { fsStatus(res); break; }
            const bool truncate = create && (res == FR_NO_FILE || (flags & FA_CREATE_ALWAYS));
            const char* mode = truncate ? "w+b" : (flags & FA_WRITE) ? "r+b" : "rb";
            m_file = fopen(l.host.c_str(), mode);
            if (!m_file) { fsStatus(fromErrno(errno)); break; }
            m_fileHost = l.host;
            m_fileName = l.host.filename().string();
            m_canRead = (flags & FA_READ) != 0;
            m_canWrite = (flags & FA_WRITE) != 0;
            r.status = "00,OK";
            break;
        }

        case DOS_CMD_CLOSE_FILE:
            if (m_file) {
                fsStatus(closeFile());
            } else {
                r.status = "84,NO FILE TO CLOSE";
            }
            break;

        case DOS_CMD_FILE_SEEK: {
            if (!m_file) { r.status = "85,NO FILE OPEN"; break; }
            uint32_t pos = le32(cmd, 2);
            // FatFs f_lseek: without write access the pointer stops at the end
            struct stat st{};
            if (!m_canWrite && fstat(fileno(m_file), &st) == 0 && pos > (uint32_t)st.st_size) pos = (uint32_t)st.st_size;
            fsStatus(fseek(m_file, (long)pos, SEEK_SET) == 0 ? FR_OK : fromErrno(errno));
            break;
        }

        case DOS_CMD_FILE_INFO:
            if (!m_file) { r.status = "85,NO FILE OPEN"; break; }
            fflush(m_file);
            if (m_inImage) {
                imageInfo(m_imageEntry, r.data);
            } else if (!fileInfo(m_fileHost, m_fileName, r.data)) {
                r.status = "82,FILE NOT FOUND";
                break;
            }
            r.status = "00,OK";
            break;

        case DOS_CMD_FILE_STAT: {
            Lookup l = lookup(str(cmd, 2));
            if (l.inImage && l.res == FR_OK) {
                imageInfo(l.entry, r.data);
                r.status = "00,OK";
                break;
            }
            if (l.res != FR_OK || l.inImage || !fileInfo(l.host, l.elems.back(), r.data)) {
                r.data.clear();
                r.status = "82,FILE NOT FOUND";
                break;
            }
            // the name as the file system has it
            if (l.elems.size() > 1) fileInfo(l.host, l.host.filename().string(), r.data);
            r.status = "00,OK";
            break;
        }

        case DOS_CMD_DELETE_FILE: {
            Lookup l = lookup(str(cmd, 2));
            if (l.res != FR_OK) { fsStatus(l.res); break; }
            if (l.inImage) {
                auto disk = cbmdir::open(l.image.string());
                int count = 0;
                if (!disk) fsStatus(FR_DISK_ERR);
                else if (!disk->writable()) fsStatus(FR_WRITE_PROTECTED);
                else {
                    // 01,FILES SCRATCHED; a locked file stays (CBM DOS)
                    const int code = disk->scratch(l.entry.name, count);
                    fsStatus(code == 1 ? (count ? FR_OK : FR_DENIED) : fromCbmDos(code));
                }
                break;
            }
            if (l.elems.size() == 1) { fsStatus(FR_DENIED); break; }
            std::error_code ec;
            if (fs::is_directory(l.host, ec) && !fs::is_empty(l.host, ec)) { fsStatus(FR_DIR_NOT_EMPTY); break; }
            fsStatus(::remove(l.host.c_str()) == 0 ? FR_OK : fromErrno(errno));
            break;
        }

        case DOS_CMD_RENAME_FILE: {
            const std::string from = str(cmd, 2);
            const std::string to = str(cmd, 2 + from.size() + 1);
            Lookup a = lookup(from), b = lookup(to);
            if (a.res != FR_OK) { fsStatus(a.res); break; }
            if (a.elems.size() == 1) { fsStatus(FR_DENIED); break; }
            if (b.res == FR_OK) { fsStatus(FR_EXIST); break; }
            if (b.res != FR_NO_FILE) { fsStatus(b.res); break; }
            if (a.inImage || b.inImage) {
                // Within one image only: the new name without its extension
                if (!a.inImage || !b.inImage || a.image != b.image) { fsStatus(FR_DENIED); break; }
                auto disk = cbmdir::open(a.image.string());
                bool cut;
                cbmdir::typeFromName(b.elems.back(), cut);
                const std::string pet = cbmdir::fatToPetscii(b.elems.back(), cut);
                if (!disk) fsStatus(FR_DISK_ERR);
                else if (!disk->writable()) fsStatus(FR_WRITE_PROTECTED);
                else if (pet.empty()) fsStatus(FR_INVALID_NAME);
                else fsStatus(fromCbmDos(disk->rename(pet, a.entry.name)));
                break;
            }
            fsStatus(::rename(a.host.c_str(), b.host.c_str()) == 0 ? FR_OK : fromErrno(errno));
            break;
        }

        case DOS_CMD_COPY_FILE: {
            // into the destination directory, under the source's name
            const std::string from = str(cmd, 2);
            const std::string to = str(cmd, 2 + from.size() + 1);
            Lookup a = lookup(from), d = lookup(to);
            std::error_code ec;
            if (a.res != FR_OK) { fsStatus(a.res); break; }
            fs::path dd;
            if (a.inImage || (d.res == FR_OK && resolveDir(d.elems, dd) == IMAGE_DIR)) {
                fsStatus(d.res != FR_OK || d.inImage ? FR_NO_PATH : copyFile(a, d));
                break;
            }
            if (d.res != FR_OK || !fs::is_directory(d.host, ec)) { fsStatus(FR_NO_PATH); break; }
            fs::path dest;
            const std::string n = a.host.filename().string();
            if (findIn(d.host, n, dest)) { fsStatus(FR_EXIST); break; }
            fs::copy(a.host, d.host / n, fs::copy_options::recursive, ec);
            fsStatus(ec ? fromErrno(ec.value()) : FR_OK);
            break;
        }

        case DOS_CMD_CHANGE_DIR:
            cd(str(cmd, 2), r);
            break;

        case DOS_CMD_COPY_UI_PATH:
            r.status = "99,FUNCTION NOT IMPLEMENTED";
            break;

        case DOS_CMD_COPY_HOME_PATH:
            cd(m_host.home, r);
            // falls through to GET_PATH, whose status replaces cd's
            setText(r, path());
            r.status = "00,OK";
            break;

        case DOS_CMD_GET_PATH:
            setText(r, path());
            r.status = "00,OK";
            break;

        case DOS_CMD_CREATE_DIR: {
            Lookup l = lookup(str(cmd, 2));
            if (l.res == FR_OK) { fsStatus(FR_EXIST); break; }
            if (l.inImage) { fsStatus(FR_DENIED); break; }     // no directories in an image here
            if (l.res != FR_NO_FILE || l.elems.size() == 1) { fsStatus(l.res == FR_NO_FILE ? FR_DENIED : l.res); break; }
            fsStatus(mkdir(l.host.c_str(), 0777) == 0 ? FR_OK : fromErrno(errno));
            break;
        }

        case DOS_CMD_OPEN_DIR:
            if (!listDir(m_elems, m_dir)) {
                m_dir.clear();
                r.status = "86,CAN'T READ DIRECTORY";
                break;
            }
            m_dirEntries = m_dir.size();
            r.status = m_dirEntries ? "00,OK" : "01,DIRECTORY EMPTY";
            break;

        case DOS_CMD_READ_DIR:
            m_index = 0;
            m_state = IN_DIR;
            more(r);
            break;

        case DOS_CMD_READ_DATA:
            if (!m_file) { r.status = "85,NO FILE OPEN"; break; }
            m_remaining = at(cmd, 2) | at(cmd, 3) << 8;
            m_state = IN_FILE;
            more(r);
            break;

        case DOS_CMD_WRITE_DATA:
            if (!m_file) { r.status = "85,NO FILE OPEN"; break; }
            if (cmd.size() < 4) { r.status = "02,REQUEST TRUNCATED"; break; }
            if (!m_canWrite) { fsStatus(FR_DENIED); break; }
            if (fwrite(cmd.data() + 4, 1, cmd.size() - 4, m_file) != cmd.size() - 4 || fflush(m_file) != 0) {
                fsStatus(fromErrno(errno));
                break;
            }
            if (m_inImage) m_imageDirty = true;
            r.status = "00,OK";
            break;

        case DOS_CMD_LOAD_REU:
        case DOS_CMD_SAVE_REU: {
            // The REU's memory as a 16 MB area: what lies past the fitted
            // REU's size (or with none) is memory the REU never sees
            if (!m_file) { r.status = "85,NO FILE OPEN"; break; }
            const bool load = at(cmd, 1) == DOS_CMD_LOAD_REU;
            const uint32_t addr = le32(cmd, 2) & 0x00FFFFFF;
            uint32_t len = le32(cmd, 6) & 0x01FFFFFF;
            r.status = "00,OK";
            if (addr + len > 0x01000000) {
                len = 0x01000000 - addr;
                r.status = "02,REQUEST TRUNCATED";
            }
            std::vector<uint8_t>* reu = m_host.reuRam ? m_host.reuRam() : nullptr;
            const uint32_t reuSize = reu ? (uint32_t)reu->size() : 0;
            uint32_t done = 0;
            FResult res = FR_OK;
            uint8_t buf[512];
            while (done < len) {
                const uint32_t n = std::min<uint32_t>(512, len - done);
                if (load) {
                    if (!m_canRead) { res = FR_DENIED; break; }
                    const size_t got = fread(buf, 1, n, m_file);
                    for (size_t i = 0; i < got; ++i)
                        if (addr + done + i < reuSize) (*reu)[addr + done + i] = buf[i];
                    done += (uint32_t)got;
                    if (got < n) break;
                } else {
                    if (!m_canWrite) { res = FR_DENIED; break; }
                    for (uint32_t i = 0; i < n; ++i) buf[i] = addr + done + i < reuSize ? (*reu)[addr + done + i] : 0;
                    const size_t put = fwrite(buf, 1, n, m_file);
                    done += (uint32_t)put;
                    if (put < n) { res = fromErrno(errno); break; }
                }
            }
            if (!load) fflush(m_file);
            if (!load && done && m_inImage) m_imageDirty = true;
            char text[64];
            snprintf(text, sizeof text, load ? "$%06X BYTES LOADED TO REU $%06X" : "$%06X BYTES SAVED FROM REU $%06X",
                     done, addr);
            setText(r, text);
            if (res != FR_OK) fsStatus(res);
            break;
        }

        case DOS_CMD_MOUNT_DISK: {
            IecDrive* drive = driveById(at(cmd, 2));
            if (!drive) { r.status = "90,DRIVE NOT PRESENT"; break; }
            Lookup l = lookup(str(cmd, 3));
            std::error_code ec;
            if (l.res != FR_OK || l.elems.size() < 2 || fs::is_directory(l.host, ec)) { r.status = "82,FILE NOT FOUND"; break; }
            const std::string ext = lower(l.host.extension().string());
            if (ext != ".d64" && ext != ".d71" && ext != ".d81" && ext != ".g64" && ext != ".g71") {
                r.status = "89,NOT A DISK IMAGE";
                break;
            }
            // A true drive (mode true) is a 1541: D64 and G64. mmsim's own
            // drives read sectors: D64, D71 and D81, no GCR
            const bool fits = drive->trueDrive() ? (ext == ".d64" || ext == ".g64")
                                                 : (ext != ".g64" && ext != ".g71");
            if (!fits) { r.status = "91,INCOMPATIBLE IMAGE"; break; }
            // The firmware's status stays OK whether or not the mount worked
            if (drive->mountDisk(drive->unit(), l.host.string())) m_host.lastMounted = drive == m_host.drives[0] ? 0 : 1;
            r.status = "00,OK";
            break;
        }

        case DOS_CMD_UMOUNT_DISK: {
            IecDrive* drive = driveById(at(cmd, 2));
            if (!drive) { r.status = "90,DRIVE NOT PRESENT"; break; }
            drive->ejectDisk(drive->unit());
            r.status = "00,OK";
            break;
        }

        case DOS_CMD_SWAP_DISK: {
            IecDrive* drive = driveById(at(cmd, 2));
            if (!drive) { r.status = "90,DRIVE NOT PRESENT"; break; }
            swapDisk(drive);
            r.status = "00,OK";
            break;
        }

        case DOS_CMD_GET_TIME: {
            const time_t t = m_host.now();
            struct tm tm{};
            localtime_r(&t, &tm);
            const int fmt = at(cmd, 2);
            char text[40];
            if (fmt == 0) {
                snprintf(text, sizeof text, "%4d/%02d/%02d %02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1,
                         tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
            } else if (fmt == 1) {
                snprintf(text, sizeof text, "%s %4d/%02d/%02d %02d:%02d:%02d", WDNAMES[tm.tm_wday],
                         tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
            } else {
                r.status = "21,UNKNOWN COMMAND";
                break;
            }
            setText(r, text);
            r.status = "00,OK";
            break;
        }

        case DOS_CMD_SET_TIME: {
            // year - 1900, month, day, hour, minute, second; the Ultimate's
            // clock moves, the host's stays: an offset
            char text[40];
            if (cmd.size() != 8) {
                snprintf(text, sizeof text, "%02d", (int)cmd.size());
                setText(r, text);
                r.status = "21,UNKNOWN COMMAND";
                break;
            }
            struct tm tm{};
            tm.tm_year = cmd[2];
            tm.tm_mon = cmd[3] - 1;
            tm.tm_mday = cmd[4];
            tm.tm_hour = cmd[5];
            tm.tm_min = cmd[6];
            tm.tm_sec = cmd[7];
            tm.tm_isdst = -1;
            const time_t want = mktime(&tm);
            m_host.rtcOffset = (int64_t)(want - time(nullptr));
            const time_t t = m_host.now();
            localtime_r(&t, &tm);
            snprintf(text, sizeof text, "%s %4d/%02d/%02d %02d:%02d:%02d", WDNAMES[tm.tm_wday], tm.tm_year + 1900,
                     tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
            setText(r, text);
            r.status = "00,OK";
            break;
        }

        case DOS_CMD_ECHO:
            r.data = cmd;
            r.status = "00,OK";
            break;

        default:
            r.status = "21,UNKNOWN COMMAND";
            break;
    }
}

// Dos::getDriveByID: a powered drive with that ID; ID 0, the last one
// mounted on (or drive A)
IecDrive* UltimateDos::driveById(uint8_t id) const {
    if (id) {
        for (IecDrive* d : m_host.drives)
            if (d && d->powered() && d->unit() == id) return d;
        return nullptr;
    }
    if (m_host.lastMounted >= 0 && m_host.drives[m_host.lastMounted]) return m_host.drives[m_host.lastMounted];
    return m_host.drives[0];
}

// C1541::swap_disk: the next image of a numbered or lettered set ("GAME1.D64"
// -> "GAME2.D64"; after the last, round again from "1" or "B") in the same folder
void UltimateDos::swapDisk(IecDrive* drive) {
    if (!drive->imageMounted()) return;
    const fs::path cur = drive->getMountedDiskPath(drive->unit());
    std::string work = cur.filename().string();
    if (work.size() < 5) return;
    int index;
    bool found = false;
    for (index = (int)work.size() - 5; index >= 0; --index) {
        const auto ch = [&](int i) { return (unsigned char)work[(size_t)i]; };
        found = isdigit(ch(index)) && !isdigit(ch(index + 1));
        if (index > 0) found |= isalpha(ch(index)) && !isalpha(ch(index - 1)) && !isalpha(ch(index + 1));
        else found |= isalpha(ch(index)) && !isalpha(ch(index + 1));
        if (found) break;
    }
    if (!found) return;
    for (auto& ch : work) ch = (char)toupper((unsigned char)ch);
    const char current = work[(size_t)index];
    const char top = isalpha((unsigned char)current) ? 'A' : '0';
    const char bottom = isalpha((unsigned char)current) ? 'Z' : '9';
    for (char ch = (char)(current + 1); ch != current; ++ch) {
        // As the firmware: past the last it goes to the first and steps on
        // before trying, so "A" (or "0") itself is never tried
        if (ch > bottom) { ch = top; continue; }
        work[(size_t)index] = ch;
        fs::path next;
        if (findIn(cur.parent_path(), work, next)) {
            drive->mountDisk(drive->unit(), next.string());
            return;
        }
    }
}

// Dos::get_more_data
void UltimateDos::more(UciReply& r) {
    r.data.clear();
    r.last = true;
    switch (m_state) {
        case IDLE:
            r.status = "81,NOT IN DATA MODE";
            break;
        case IN_FILE: {
            const int length = std::min(m_remaining, 512);
            FResult res = FR_OK;
            size_t got = 0;
            if (!m_file) {
                res = FR_INVALID_OBJECT;
            } else if (!m_canRead) {
                res = FR_DENIED;
            } else {
                r.data.resize((size_t)length);
                got = fread(r.data.data(), 1, (size_t)length, m_file);
                if (got < (size_t)length && ferror(m_file)) res = FR_DISK_ERR;
            }
            r.data.resize(got);
            m_remaining -= (int)got;
            r.last = (int)got != length || m_remaining == 0;
            if (r.last) m_state = IDLE;
            r.status = res == FR_OK ? "" : errorString(res);
            break;
        }
        case IN_DIR:
            if (m_index >= m_dir.size()) {
                r.status = "87,INTERNAL ERROR";
                break;
            }
            r.data.push_back(m_dir[m_index].attrib);
            r.data.insert(r.data.end(), m_dir[m_index].name.begin(), m_dir[m_index].name.end());
            ++m_index;
            if (m_index == m_dirEntries) {
                r.status = "00,OK";
                m_state = IDLE;
            } else {
                r.status = "";
                r.last = false;
            }
            break;
    }
}
