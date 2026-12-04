// Steam Frame eye-tracking calibration and accuracy test.
// Valve's tracker keeps 7 in-memory usercal clicks and rejects clicks when idle eye cameras drop to 15 fps.
// Two processes: OpenVR overlay panel (UI + usercal clicks) and a detached OpenXR scene (reads gaze each frame
// to keep eye cameras at display rate, runs accuracy test).

#include <openvr.h>

#include <fcntl.h>
#include <signal.h> // NOLINT(modernize-deprecated-headers): SIGPIPE is POSIX, declared only there
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "common.h"
#include "link.h"
#include "recentre.h"
#include "scene.h"
#include "settings_file.h"
#include "tracker_switch.h"
#include "ui.h"
#include "vr_settings.h"

// Uninstaller hook. While SteamVR runs it must go through VRSettings, because SteamVR overwrites the file on exit;
// otherwise the file is edited directly.
static int forget_settings() {
    const double before = load_rate_before(rate_path(), choice_path());
    vr::EVRInitError e = vr::VRInitError_None;
    vr::VR_Init(&e, vr::VRApplication_Background);
    if (e != vr::VRInitError_None) {
        if (process_running("vrserver")) return 1; // running but unreachable: an edit would be overwritten
        return forget_in_vrsettings(vrsettings_path(), before) ? 0 : 1;
    }
    vr::EVRSettingsError se = vr::VRSettingsError_None;
    const std::string section = scene_settings_section();
    vr::VRSettings()->RemoveSection(section.c_str(), &se);
    const bool removed = removed_ok(se);
    const bool rate_ok = restore_rate_min(before);
    vr::VR_Shutdown();
    return removed && rate_ok ? 0 : 1;
}

// Called by frame-eyecal-tracker.sh on swaps and restarts; connects to SteamVR whenever 90 fps is wanted, to re-apply
// it if SteamVR reset the setting.
static int sync_rate() {
    const TrackerChoice c = load_choice(choice_path());
    if (rate_action(c, load_rate_before(rate_path(), choice_path())) == RateAction::NONE) return 0;
    vr::EVRInitError e = vr::VRInitError_None;
    vr::VR_Init(&e, vr::VRApplication_Background);
    if (e != vr::VRInitError_None) return 1;
    const bool ok = sync_rate_file(c);
    vr::VR_Shutdown();
    return ok ? 0 : 1;
}

// Called by frame-eyecal-tracker.sh.
static int tracker_check() {
    const std::string why = custom_unsupported_here();
    if (why.empty()) return 0;
    fprintf(stderr, "%s\n", why.c_str());
    return 1;
}

// Hard-link a distinct executable name for the scene: sharing one binary gives both processes the same SteamVR
// app identity, preventing the tracker from raising the eye camera rate.
static bool link_scene_exe(const char *self, const std::string &scene_exe) {
    struct stat a{}, b{};
    if (!stat(scene_exe.c_str(), &b) && !stat(self, &a) && a.st_ino == b.st_ino) return true;
    unlink(scene_exe.c_str());
    if (!link(self, scene_exe.c_str())) return true;
    perror(("cannot create " + scene_exe).c_str());
    return false;
}

// Double-fork + setsid so the scene is not a child of the panel (otherwise SteamVR keeps eye cameras at 15 fps).
static int start_scene(const std::string &scene_exe) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv)) {
        perror("socketpair");
        return -1;
    }
    const pid_t pid = fork();
    if (pid == 0) {
        close(sv[0]);
        setsid();
        if (fork() != 0) _exit(0);
        const std::string fd = std::to_string(sv[1]);
        execl(scene_exe.c_str(), kSceneApp, "--scene-fd", fd.c_str(), static_cast<char *>(nullptr));
        perror("exec scene");
        _exit(1);
    }
    close(sv[1]);
    waitpid(pid, nullptr, 0);
    return sv[0];
}

static std::string read_version(const std::string &dir) {
    const std::string t = read_text(dir + "/VERSION");
    return t.substr(0, t.find('\n'));
}

int main(int argc, char **argv) { // NOLINT(misc-const-correctness): the signature of main is fixed
    if (argc == 2 && !strcmp(argv[1], "--forget-settings")) return forget_settings();
    if (argc == 2 && !strcmp(argv[1], "--tracker-check")) return tracker_check();
    if (argc == 2 && !strcmp(argv[1], "--sync-rate")) return sync_rate();
    if (argc == 2 && !strcmp(argv[1], "--recentre")) return recentre_main();
    const bool is_scene = argc == 3 && !strcmp(argv[1], "--scene-fd");
    if (argc != 1 && !is_scene) {
        fprintf(stderr, "usage: %s\n", argv[0]);
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    if (is_scene) {
        g_link.fd = atoi(argv[2]);
        fcntl(g_link.fd, F_SETFL, O_NONBLOCK);
        return scene();
    }
    char self[4096];
    const ssize_t sl = readlink("/proc/self/exe", self, sizeof self - 1);
    if (sl <= 0) {
        perror("readlink");
        return 1;
    }
    self[sl] = 0;
    const std::string dir(self, strrchr(self, '/') - self), scene_exe = dir + "/." + kSceneApp;
    if (!link_scene_exe(self, scene_exe)) return 1;
    g_link.fd = start_scene(scene_exe);
    if (g_link.fd < 0) return 1;
    fcntl(g_link.fd, F_SETFL, O_NONBLOCK);
    const int r = Ui(read_version(dir)).run();
    g_link.send("quit");
    std::vector<std::string> rest; // wait up to 3s for scene to close socket after ending its session
    for (int i = 0; i < 300 && g_link.poll(rest); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return r;
}
