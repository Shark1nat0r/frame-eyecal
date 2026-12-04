#include "common.h"

#include <fcntl.h>
#include <stdio.h> // NOLINT(modernize-deprecated-headers): fdopen is POSIX, declared only there
#include <stdlib.h> // NOLINT(modernize-deprecated-headers): mkostemp is POSIX, declared only there
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::string home(const char *fallback) {
    const char *h = getenv("HOME");
    return h ? h : fallback;
}

std::string data_dir() { return home() + "/.local/share/frame-eyecal"; }
std::string steam_log_dir() { return home() + "/.local/share/Steam/logs/"; }

std::string read_text(const std::string &path) {
    std::string s;
    if (FILE *f = fopen(path.c_str(), "re")) {
        char b[4096];
        size_t n = 0;
        do {
            n = fread(b, 1, sizeof b, f);
            s.append(b, n);
        } while (n == sizeof b);
        fclose(f);
    }
    return s;
}

double median(std::vector<double> v) {
    if (v.empty()) return NAN;
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

bool mkdir_p(const std::string &path) {
    for (size_t at = path.find('/', 1); at != std::string::npos; at = path.find('/', at + 1))
        mkdir(path.substr(0, at).c_str(), 0755);
    mkdir(path.c_str(), 0755);
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

void *map_ro(const char *path, size_t size, struct stat *st) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return nullptr;
    struct stat s{};
    void *p = MAP_FAILED;
    if (fstat(fd, &s) == 0 && static_cast<size_t>(s.st_size) >= size)
        p = mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (st) *st = s;
    return p == MAP_FAILED ? nullptr : p;
}

const void *SharedMap::get() {
    struct stat st{};
    if (stat(path_, &st) != 0 || static_cast<size_t>(st.st_size) < size_) {
        reset();
        return nullptr;
    }
    if (map_ && st.st_ino == ino_ && st.st_dev == dev_) return map_;
    reset();
    map_ = map_ro(path_, size_, &st);
    ino_ = st.st_ino;
    dev_ = st.st_dev;
    return map_;
}

void SharedMap::reset() {
    if (map_) munmap(map_, size_);
    map_ = nullptr;
}

bool write_atomic(const std::string &path, const std::string &text) {
    // Unique name: the panel and frame-eyecal --sync-rate can save the same file at once.
    std::string tmp = path + ".tmp.XXXXXX";
    const int fd = mkostemp(tmp.data(), O_CLOEXEC);
    if (fd < 0) return false;
    fchmod(fd, 0644); // mkostemp creates 0600; keep what fopen made before
    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        std::remove(tmp.c_str());
        return false;
    }
    const bool written = fwrite(text.data(), 1, text.size(), f) == text.size();
    if (fclose(f) != 0 || !written || rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

std::string date_str(long long t) {
    const auto tt = static_cast<time_t>(t);
    tm l{};
    localtime_r(&tt, &l);
    char b[32];
    strftime(b, sizeof b, "%Y-%m-%d %H:%M", &l);
    return b;
}

std::string fmt(const char *f, ...) {
    char b[256];
    va_list ap;
    va_start(ap, f);
    vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
}

void take_lines(std::string &buf, std::vector<std::string> &out) {
    size_t start = 0;
    for (size_t nl = 0; (nl = buf.find('\n', start)) != std::string::npos; start = nl + 1)
        out.push_back(buf.substr(start, nl - start));
    buf.erase(0, start);
}

uint32_t next_cp(const std::string &t, size_t &i) {
    auto c = static_cast<unsigned char>(t[i++]);
    if (c < 0x80) return c;
    int n = 1;
    if (c >= 0xF0) n = 3;
    else if (c >= 0xE0) n = 2;
    uint32_t cp = c & (0x3F >> n);
    while (n-- && i < t.size()) cp = cp << 6 | (static_cast<unsigned char>(t[i++]) & 0x3F);
    return cp;
}
