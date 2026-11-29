// SPDX-License-Identifier: GPL-3.0-or-later
// ModKitNX — подставная платформа для хост-теста моста (bridge_tests.cpp): mk::plat::posixFs()/nxHash()/nxClock()
// и fileMtime на ПК. Тома: sdmc:/ -> <корень>/sd, mkexefs:/ -> <корень>/ex, romfs:/ -> <корень>/romfs. Считает
// чтения по томам: "mkexefs" — код игры, "sdk" — файлы sdk (папки sdk и exefs/sdk игры).
#include <sys/stat.h>

#include <map>
#include <string>

#include "host_fs.hpp"
#include "platform/core_fs.hpp"
#include "platform/file_time.hpp"

namespace shim {
std::string g_root;
std::map<std::string, int> g_reads;
}

namespace mk::plat {

namespace {

mkhost::StdFs& host() {
    static mkhost::StdFs fs;
    return fs;
}

bool starts(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }

std::string mapPath(const std::string& p) {
    if (starts(p, "sdmc:/")) return shim::g_root + "/sd/" + p.substr(6);
    if (starts(p, "mkexefs:/")) return shim::g_root + "/ex/" + p.substr(9);
    if (starts(p, "romfs:/")) return shim::g_root + "/romfs/" + p.substr(7);
    throw mk::Error("SHIM_PATH", "хост-тест моста: путь вне подставных томов: " + p);
}

void countRead(const std::string& p) {
    if (starts(p, "mkexefs:/")) ++shim::g_reads["mkexefs"];
    if (p.find("/sdk/") != std::string::npos || (p.size() >= 10 && p.compare(p.size() - 10, 10, "/exefs/sdk") == 0))
        ++shim::g_reads["sdk"];
}

}  // namespace

bool PosixFs::is_file(const std::string& p) { return host().is_file(mapPath(p)); }
bool PosixFs::is_dir(const std::string& p) { return host().is_dir(mapPath(p)); }
uint64_t PosixFs::file_size(const std::string& p) { return host().file_size(mapPath(p)); }
mk::Bytes PosixFs::read_file(const std::string& p) {
    countRead(p);
    return host().read_file(mapPath(p));
}
mk::Bytes PosixFs::read_range(const std::string& p, uint64_t off, size_t n) {
    countRead(p);
    return host().read_range(mapPath(p), off, n);
}
std::vector<mk::DirEntry> PosixFs::list_dir(const std::string& p) { return host().list_dir(mapPath(p)); }
void PosixFs::make_dirs(const std::string& p) { host().make_dirs(mapPath(p)); }
void PosixFs::write_file(const std::string& p, const uint8_t* d, size_t n) { host().write_file(mapPath(p), d, n); }
void PosixFs::copy_file(const std::string& s, const std::string& d) { host().copy_file(mapPath(s), mapPath(d)); }
void PosixFs::write_file_replace(const std::string& p, const uint8_t* d, size_t n) {
    host().write_file_replace(mapPath(p), d, n);
}
void PosixFs::copy_file_replace(const std::string& s, const std::string& d) {
    host().copy_file_replace(mapPath(s), mapPath(d));
}
void PosixFs::rename(const std::string& a, const std::string& b) { host().rename(mapPath(a), mapPath(b)); }
void PosixFs::remove_file(const std::string& p) { host().remove_file(mapPath(p)); }   // только во временном каталоге
void PosixFs::remove_empty_dir(const std::string& p) { host().remove_empty_dir(mapPath(p)); }

mk::Digest NxHash::sha256(const uint8_t* data, size_t size) { return mk::soft_hash().sha256(data, size); }
std::string NxClock::iso_seconds() { return "2026-11-29T12:00:00"; }
std::string NxClock::stamp() { return "20261129-120000"; }

PosixFs& posixFs() {
    static PosixFs fs;
    return fs;
}
NxHash& nxHash() {
    static NxHash h;
    return h;
}
NxClock& nxClock() {
    static NxClock c;
    return c;
}

std::optional<int64_t> fileMtime(const std::string& path) {
    struct stat st;
    if (::stat(mapPath(path).c_str(), &st) != 0) return std::nullopt;
    return static_cast<int64_t>(st.st_mtime);
}

}  // namespace mk::plat
