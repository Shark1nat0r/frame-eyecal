#pragma once

#include <stdlib.h> // NOLINT(modernize-deprecated-headers): mkstemp is POSIX, declared only there
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <initializer_list>
#include <functional>
#include <string>
#include <unistd.h>
#include <vector>

struct TestCase {
    const char *name;
    std::function<void()> fn;
};
inline std::vector<TestCase> &test_cases() {
    static std::vector<TestCase> v;
    return v;
}
inline int &test_failures() {
    static int n = 0;
    return n;
}

struct TestRegistrar {
    TestRegistrar(const char *name, std::function<void()> fn) { test_cases().push_back({name, std::move(fn)}); }
};

#define TEST(name)                                                                                                     \
    static void test_##name();                                                                                         \
    static TestRegistrar registrar_##name(#name, test_##name);                                                         \
    static void test_##name()

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            test_failures()++;                                                                                         \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond);                                   \
        }                                                                                                              \
    } while (0)

#define CHECK_NEAR(a, b, eps)                                                                                          \
    do {                                                                                                               \
        double a_ = (a), b_ = (b);                                                                                     \
        if (!(std::fabs(a_ - b_) <= (eps))) {                                                                          \
            test_failures()++;                                                                                         \
            fprintf(stderr, "%s:%d: CHECK_NEAR(%s, %s): %g vs %g\n", __FILE__, __LINE__, #a, #b, a_, b_);              \
        }                                                                                                              \
    } while (0)

inline std::string temp_path() {
    char p[] = "/tmp/frame-eyecal-test-XXXXXX";
    close(mkstemp(p));
    return p;
}

inline void write_file(const std::string &path, const char *text) {
    FILE *f = fopen(path.c_str(), "w");
    CHECK(f != nullptr);
    if (!f) return;
    fputs(text, f);
    fclose(f);
}

inline std::string env_or_empty(const char *name) {
    const char *v = getenv(name);
    return v ? v : "";
}

// A fresh HOME under /tmp for one test, with the given subdirectories; restores HOME and deletes everything in it
// when it goes out of scope.
struct TempHome {
    std::string dir, saved_home;
    TempHome(std::initializer_list<const char *> subdirs = {}) {
        char d[] = "/tmp/frame-eyecal-home-XXXXXX";
        CHECK(mkdtemp(d) != nullptr);
        dir = d;
        saved_home = env_or_empty("HOME");
        setenv("HOME", dir.c_str(), 1);
        mkdirs(subdirs);
    }
    ~TempHome() {
        setenv("HOME", saved_home.c_str(), 1);
        std::error_code ignored;
        std::filesystem::remove_all(dir, ignored);
    }
    TempHome(const TempHome &) = delete;
    TempHome &operator=(const TempHome &) = delete;
    TempHome(TempHome &&) = delete;
    TempHome &operator=(TempHome &&) = delete;
    void mkdirs(std::initializer_list<const char *> subdirs) const {
        for (const char *p : subdirs) std::filesystem::create_directories(dir + p);
    }
};
