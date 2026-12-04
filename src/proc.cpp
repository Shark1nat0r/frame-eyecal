#include "proc.h"

#include <fcntl.h>
#include <signal.h> // NOLINT(modernize-deprecated-headers): SIGPIPE is POSIX, declared only there
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <string>
#include <vector>

int run_cmd(std::vector<std::string> argv, std::string &out) {
    int fds[2];
    if (pipe2(fds, O_CLOEXEC)) return -1;
    std::vector<char *> args;
    args.reserve(argv.size() + 1);
    for (auto &a : argv) args.push_back(a.data());
    args.push_back(nullptr);
    const auto pid = fork();
    if (pid == 0) {
        dup2(fds[1], 1);
        const int null = open("/dev/null", O_RDWR);
        if (null >= 0) {
            dup2(null, 0);
            dup2(null, 2);
        }
        // Close inherited fds so child does not hold the scene socket open after panel exit.
        close_range(3, ~0U, 0);
        signal(SIGPIPE, SIG_DFL); // the panel ignores it, and exec keeps an ignored signal ignored
        execvp(args[0], args.data());
        _exit(127);
    }
    close(fds[1]);
    if (pid < 0) {
        close(fds[0]);
        return -1;
    }
    char b[512];
    for (ssize_t n = 0; (n = read(fds[0], b, sizeof b)) != 0;) {
        if (n > 0) out.append(b, static_cast<size_t>(n));
        else if (errno != EINTR) break;
    }
    close(fds[0]);
    int st = 0;
    int w = 0;
    while ((w = waitpid(pid, &st, 0)) < 0 && errno == EINTR) {}
    return w == pid && WIFEXITED(st) ? WEXITSTATUS(st) : -1; // NOLINT(misc-include-cleaner): sys/wait.h
}
