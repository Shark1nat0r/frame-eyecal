#include <cmath>
#include <cstddef>
#include <sys/socket.h>
#include <fcntl.h>
#include <signal.h> // NOLINT(modernize-deprecated-headers): SIGPIPE is POSIX, declared only there
#include <unistd.h>

#include <string>
#include <vector>

#include "../src/common.h"
#include "../src/geometry.h"
#include "../src/link.h"
#include "../src/proc.h"
#include "../src/targets.h"
#include "check.h"

TEST(target_point_has_the_target_direction) {
    for (const Target &t : kTargets) {
        V3 p = target_point(t, 2);
        CHECK_NEAR(std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z), 2, 1e-9);
        CHECK_NEAR(yaw_of(p), t.yaw, 1e-9);
        CHECK_NEAR(pitch_of(p), t.pitch, 1e-9);
    }
}

static Quat yaw_quat(double deg) {
    double a = -deg * kDeg / 2;
    return {0, std::sin(a), 0, std::cos(a)};
}

TEST(gaze_error_signs) {
    double h = 0, v = 0;
    const auto gaze_error = [](Quat q, V3 origin, const Target &t, double d, double &h_, double &v_) {
        ::gaze_error(qrot(q, {0, 0, -1}), origin, t, d, h_, v_);
    };
    gaze_error({0, 0, 0, 1}, {0, 0, 0}, kTargets[0], 2, h, v);
    CHECK_NEAR(h, 0, 1e-9);
    CHECK_NEAR(v, 0, 1e-9);
    gaze_error(yaw_quat(2), {0, 0, 0}, kTargets[0], 2, h, v);
    CHECK_NEAR(h, 2, 1e-9);
    CHECK_NEAR(v, 0, 1e-9);
    gaze_error(yaw_quat(15), {0, 0, 0}, {15, 0}, 2, h, v);
    CHECK_NEAR(h, 0, 1e-9);
    gaze_error({0, 0, 0, 1}, {0.032, 0, 0}, kTargets[0], 2, h, v);
    CHECK_NEAR(h, std::atan2(0.032, 2) / kDeg, 1e-9);
}

TEST(qrot_conj_undoes_it) {
    Quat q = yaw_quat(33);
    V3 v{0.3, -1, 2}, w = qrot(conj(q), qrot(q, v));
    CHECK_NEAR(w.x, v.x, 1e-12);
    CHECK_NEAR(w.y, v.y, 1e-12);
    CHECK_NEAR(w.z, v.z, 1e-12);
}

TEST(cross_and_scale) {
    const V3 z = cross({1, 0, 0}, {0, 1, 0}), s = V3{1, -2, 3} * 0.5;
    CHECK(z.x == 0 && z.y == 0 && z.z == 1);
    CHECK(s.x == 0.5 && s.y == -1 && s.z == 1.5);
    const V3 a = cross({0.3, -0.4, 0.5}, {0.2, 0.7, -0.1});
    CHECK_NEAR(dot(a, {0.3, -0.4, 0.5}), 0, 1e-12);
    CHECK_NEAR(dot(a, {0.2, 0.7, -0.1}), 0, 1e-12);
}

TEST(mkdir_p_makes_every_level) {
    const TempHome home;
    CHECK(mkdir_p(home.dir + "/a/b/c"));
    CHECK(mkdir_p(home.dir + "/a/b/c")); // already there
    write_file(home.dir + "/f", "x");
    CHECK(!mkdir_p(home.dir + "/f"));
}

TEST(shared_map_waits_for_size_and_follows_a_new_inode) {
    const std::string p = temp_path();
    SharedMap m(p.c_str(), 8);
    write_file(p, "abc");
    CHECK(m.get() == nullptr); // shorter than 8 bytes: not mapped
    write_file(p, "AAAAAAAA");
    const void *a = m.get();
    CHECK(a != nullptr && static_cast<const char *>(a)[0] == 'A');
    CHECK(m.get() == a); // same file: same mapping
    CHECK(write_atomic(p, "BBBBBBBB")); // rename: new inode
    const void *b = m.get();
    CHECK(b != nullptr && static_cast<const char *>(b)[0] == 'B');
    unlink(p.c_str());
    CHECK(m.get() == nullptr);
}

TEST(link_sends_lines_and_sees_the_end) {
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    Link a, b;
    a.fd = sv[0];
    b.fd = sv[1];
    fcntl(sv[1], F_SETFL, O_NONBLOCK);
    std::vector<std::string> got;
    CHECK(b.poll(got) && got.empty());
    a.send("hz 90");
    a.send("result none");
    CHECK(b.poll(got));
    CHECK(got.size() == 2 && got[0] == "hz 90" && got[1] == "result none");
    close(sv[0]);
    got.clear();
    CHECK(!b.poll(got));
    close(sv[1]);
}

TEST(take_lines_keeps_the_unfinished_rest) {
    std::string buf = "a\n\nbc\nde";
    std::vector<std::string> out;
    take_lines(buf, out);
    CHECK(out.size() == 3 && out[0] == "a" && out[1].empty() && out[2] == "bc");
    CHECK(buf == "de");
}

TEST(next_cp_decodes_utf8) {
    std::string s = "a°×•";
    size_t i = 0;
    CHECK(next_cp(s, i) == 'a');
    CHECK(next_cp(s, i) == 0xB0);
    CHECK(next_cp(s, i) == 0xD7);
    CHECK(next_cp(s, i) == 0x2022);
    CHECK(i == s.size());
}

TEST(run_cmd_child_gets_default_sigpipe) {
    void (*old)(int) = signal(SIGPIPE, SIG_IGN); // as the panel's main() does
    std::string out;
    CHECK(run_cmd({"grep", "^SigIgn:", "/proc/self/status"}, out) == 0);
    signal(SIGPIPE, old);
    const unsigned long long ign = std::stoull(out.substr(out.find(':') + 1), nullptr, 16);
    CHECK((ign & (1ULL << (SIGPIPE - 1))) == 0);
}
