#include <unistd.h>

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "common.h"
#include "proc.h"
#include "update.h"

std::shared_ptr<Job> check_latest() {
    return in_background([](Job &j) {
        // HEAD without following redirects extracts /releases/tag/<tag> without GitHub API rate limits.
        const std::string url = std::string("https://github.com/") + kRepo + "/releases/latest";
        std::string out;
        const int r =
            run_cmd({"curl", "-fsSI", "--max-time", "20", "-o", "/dev/null", "-w", "%{redirect_url}", url}, out);
        j.out = tag_from_url(out);
        j.ok = r == 0 && !j.out.empty();
        if (r == 127 || r < 0) j.out = "Could not run the update check on this system.";
        else if (r == 6 || r == 7 || r == 28) j.out = "No connection to GitHub. Check your Wi-Fi.";
        else if (r != 0) j.out = fmt("GitHub did not answer as expected (error %d).", r);
        else if (!j.ok) j.out = "GitHub lists no release.";
    });
}

// Runs in frame-eyecal-update unit: saves install.sh before running (avoids piping empty output on failure),
// keeps download timeouts inside panel's 180s limit, waits for APP_PID to exit (old overlay blocks new one),
// and relaunches unless install failed while the old app is still alive to show the error.
static const char *const kInstallScript = R"(d="$DATA"
mkdir -p "$d"
t=$(mktemp -d) || { echo 1 >"$d/update.status"; exit 1; }
{
    curl -fsSL --connect-timeout 15 --max-time 30 -o "$t/install.sh" "https://raw.githubusercontent.com/$REPO/main/install.sh" &&
    FRAME_EYECAL_REPO="$REPO" sh "$t/install.sh"
} >"$d/update.log" 2>&1
r=$?
rm -rf "$t"
echo "$r" >"$d/update.status.new" && mv "$d/update.status.new" "$d/update.status"
if [ "$r" != 0 ] && kill -0 "$APP_PID" 2>/dev/null; then exit "$r"; fi
i=0
while kill -0 "$APP_PID" 2>/dev/null && [ "$i" -lt 50 ]; do sleep 0.2; i=$((i + 1)); done
[ -x "$HOME/.local/lib/frame-eyecal/frame-eyecal" ] || exit "$r"
exec /usr/bin/systemd-run --user --collect --quiet --unit=frame-eyecal "$HOME/.local/lib/frame-eyecal/frame-eyecal"
)";

std::shared_ptr<Job> start_install() {
    const std::string dir = data_dir(), pid = std::to_string(getpid());
    unlink((dir + "/update.status").c_str());
    return in_background([dir, pid](Job &j) {
        std::string out;
        const int r = run_cmd({"/usr/bin/systemd-run", "--user", "--collect", "--quiet", "--unit=frame-eyecal-update",
                               std::string("--setenv=REPO=") + kRepo, "--setenv=APP_PID=" + pid, "--setenv=DATA=" + dir,
                               "/bin/sh", "-c", kInstallScript},
                              out);
        j.ok = r == 0;
        if (!j.ok)
            j.out = r == 1 ? "Could not start the update (is an update already running?)."
                           : fmt("Could not start the update (error %d).", r);
    });
}

int update_status() {
    int v = -1;
    if (sscanf(read_text(data_dir() + "/update.status").c_str(), "%d", &v) != 1) return -1;
    return v >= 0 ? v : -1;
}

std::string update_log_tail() { return last_line(read_text(data_dir() + "/update.log")); }
