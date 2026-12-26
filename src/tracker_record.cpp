#include "tracker_record.h"

#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include "common.h"
#include "geometry.h"
#include "../shim/tracker_builds.h"

bool custom_tracker_build(const std::string &build_id) {
    return std::any_of(std::begin(kCustomTrackerBuilds), std::end(kCustomTrackerBuilds),
                       [&](const char *b) { return build_id == b; });
}

// SteamVR 2.18.2 also has the same fixation point and rays, but a different Custom layout.
bool known_tracker_build(const std::string &build_id) {
    return custom_tracker_build(build_id) || build_id == "d2a22aee3fe83919b4e92799e5c22bac445e76b8";
}

static V3 vec3(const unsigned char *p) {
    float f[3];
    memcpy(f, p, sizeof f);
    return {f[0], f[1], f[2]};
}

bool parse_record(const unsigned char *rec, EyeRecord &out) {
    EyeRecord e;
    e.fix = vec3(rec + kRecFix);
    e.l = vec3(rec + kRecLeft);
    e.r = vec3(rec + kRecRight);
    for (const V3 &v : {e.l, e.r})
        if (!std::isfinite(dot(v, v)) || fabs(dot(v, v) - 1) > 0.05) return false;
    const double d = e.dist();
    if (!std::isfinite(d) || d < 0.05 || d > 100) return false;
    out = e;
    return true;
}

static std::string note_build_id(const std::vector<unsigned char> &n) {
    for (size_t o = 0; o + sizeof(Elf64_Nhdr) <= n.size();) {
        Elf64_Nhdr nh{};
        memcpy(&nh, n.data() + o, sizeof nh);
        const size_t name = o + sizeof nh, desc = name + ((nh.n_namesz + 3) & ~3U);
        if (desc + nh.n_descsz > n.size()) break;
        if (nh.n_type == NT_GNU_BUILD_ID && nh.n_namesz == 4 && !memcmp(n.data() + name, "GNU", 4)) {
            static const char hex[] = "0123456789abcdef";
            std::string id;
            for (size_t k = 0; k < nh.n_descsz; k++) {
                id += hex[n[desc + k] >> 4];
                id += hex[n[desc + k] & 15];
            }
            return id;
        }
        o = desc + ((nh.n_descsz + 3) & ~3U);
    }
    return "";
}

std::string elf_build_id(const std::string &path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return "";
    std::string id;
    Elf64_Ehdr eh{};
    const bool elf = pread(fd, &eh, sizeof eh, 0) == static_cast<ssize_t>(sizeof eh) &&
                     !memcmp(eh.e_ident, ELFMAG, SELFMAG) && eh.e_ident[EI_CLASS] == ELFCLASS64 &&
                     eh.e_phentsize == sizeof(Elf64_Phdr);
    for (int i = 0; elf && i < eh.e_phnum && id.empty(); i++) {
        Elf64_Phdr ph{};
        if (pread(fd, &ph, sizeof ph, static_cast<off_t>(eh.e_phoff + i * sizeof ph)) !=
            static_cast<ssize_t>(sizeof ph))
            break;
        if (ph.p_type != PT_NOTE || ph.p_filesz > 65536) continue;
        std::vector<unsigned char> n(ph.p_filesz);
        if (pread(fd, n.data(), n.size(), static_cast<off_t>(ph.p_offset)) != static_cast<ssize_t>(n.size())) break;
        id = note_build_id(n);
    }
    close(fd);
    return id;
}

const std::string &tracker_build_id() {
    static const std::string id = elf_build_id(kTrackerBin);
    return id;
}

static const char *build_problem() {
    const std::string &id = tracker_build_id();
    if (known_tracker_build(id)) return "";
    return id.empty() ? "eye tracker not found" : "tracker version not known to this app";
}

// Guard against SIGBUS when mapping past EOF.
static bool holds_record(const struct stat &st) { return st.st_size >= static_cast<off_t>(kRecMapLen); }

std::string tracker_record_problem() {
    std::string why = build_problem();
    struct stat st{};
    if (why.empty() && (::stat(kTrackerMmap, &st) != 0 || !holds_record(st))) why = "no tracker data";
    return why;
}

TrackerRecord::~TrackerRecord() { unmap(); }

void TrackerRecord::unmap() {
    if (map) munmap(map, kRecMapLen);
    map = nullptr;
    have_last = false;
}

bool TrackerRecord::open() {
    struct stat st{};
    if (map) {
        if (::stat(kTrackerMmap, &st) == 0 && st.st_ino == ino && st.st_dev == dev && holds_record(st)) return true;
        unmap();
    }
    const char *build_why = build_problem();
    reason = build_why[0] ? build_why : "no tracker data";
    if (build_why[0]) return false;
    void *m = map_ro(kTrackerMmap, kRecMapLen, &st);
    if (!m) return false;
    ino = st.st_ino;
    dev = st.st_dev;
    map = m;
    reason.clear();
    return true;
}

bool TrackerRecord::read(EyeRecord &out) {
    if (!map) return false;
    const auto *base = static_cast<const unsigned char *>(map);
    const auto *count = reinterpret_cast<const unsigned *>(base + kRecCount);
    const unsigned c = __atomic_load_n(count, __ATOMIC_ACQUIRE);
    // Count increments only after write; double-copy with acquire fences to reject torn reads.
    unsigned char rec[kRecSize], again[kRecSize];
    memcpy(rec, base + kRecStart, sizeof rec);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    memcpy(again, base + kRecStart, sizeof again);
    if (__atomic_load_n(count, __ATOMIC_ACQUIRE) != c || memcmp(rec, again, sizeof rec) != 0) return false;
    // Shim rewrites record in place after count increments (still under tracker lock), so compare bytes too.
    if (have_last && c == last && memcmp(rec, last_rec, sizeof rec) == 0) return false;
    last = c;
    memcpy(last_rec, rec, sizeof rec);
    have_last = true;
    return parse_record(rec, out);
}

bool TrackerRecord::count(unsigned &n) const {
    if (!map) return false;
    n = __atomic_load_n(reinterpret_cast<const unsigned *>(static_cast<const unsigned char *>(map) + kRecCount),
                        __ATOMIC_ACQUIRE);
    return true;
}

void RecordRate::feed(double t, unsigned n) {
    if (!samples.empty() && (n < samples.back().second || t < samples.back().first)) samples.clear();
    samples.emplace_back(t, n);
    while (samples.size() > 2 && t - samples[1].first >= window) samples.pop_front();
}

double RecordRate::fps() const {
    if (samples.size() < 2) return -1;
    const double span = samples.back().first - samples.front().first;
    if (span < 0.9 * window) return -1;
    const double r = (samples.back().second - samples.front().second) / span;
    for (const double k : {15.0, 30.0, 45.0, 60.0, 72.0, 90.0, 120.0})
        if (std::fabs(r - k) <= 0.05 * k) return k;
    return r;
}
