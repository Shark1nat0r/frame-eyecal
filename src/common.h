#pragma once

#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Scene OpenXR app name; must differ from panel's app key or SteamVR binds gaze to the panel.
inline constexpr char kSceneApp[] = "frame-eyecal-scene";
inline constexpr char kPanelOverlay[] = "frame-eyecal"; // the panel's SteamVR overlay key
// IPC message matched by panel when runtime eye tracking is off.
inline constexpr char kNoEyes[] = "eye tracking is off (SteamVR settings)";

double now_s(); // monotonic seconds
std::string home(const char *fallback = "");
std::string data_dir();
std::string steam_log_dir();
std::string read_text(const std::string &path);
// mkdir -p with mode 0755; true if path is a directory afterwards.
bool mkdir_p(const std::string &path);
// Read-only MAP_SHARED of size bytes (caller munmaps); nullptr if file is shorter (avoids SIGBUS). st: the mapped
// file's stat, if given.
void *map_ro(const char *path, size_t size, struct stat *st = nullptr);
// A read-only map_ro of a file another process may recreate: kept across calls, remapped when the inode changes.
class SharedMap {
  public:
    SharedMap(const char *path, size_t size) : path_(path), size_(size) {}
    ~SharedMap() { reset(); }
    SharedMap(const SharedMap &) = delete;
    SharedMap &operator=(const SharedMap &) = delete;
    SharedMap(SharedMap &&) = delete;
    SharedMap &operator=(SharedMap &&) = delete;
    // The mapping, or nullptr while the file is missing or short. One stat() per call.
    const void *get();

  private:
    void reset();
    const char *path_;
    size_t size_;
    void *map_ = nullptr;
    ino_t ino_ = 0;
    dev_t dev_ = 0;
};
bool write_atomic(const std::string &path, const std::string &text);
double median(std::vector<double> v);
std::string date_str(long long t);
std::string fmt(const char *f, ...) __attribute__((format(printf, 1, 2)));
void take_lines(std::string &buf, std::vector<std::string> &out);
uint32_t next_cp(const std::string &t, size_t &i);
// Eye sample timestamp st is new (st == 0: unknown, every frame counts); remembers it in last.
inline bool fresh_sample(int64_t st, int64_t &last) {
    const bool fresh = st == 0 || st != last;
    last = st;
    return fresh;
}
