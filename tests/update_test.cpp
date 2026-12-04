#include <string>

#include "../src/update.h"
#include "check.h"

TEST(tag_from_url_reads_the_release_tag) {
    CHECK(tag_from_url("https://github.com/Shark1nat0r/frame-eyecal/releases/tag/v1.0.1") == "v1.0.1");
    CHECK(tag_from_url("https://github.com/a/b/releases/tag/v2.0\n").empty());
    CHECK(tag_from_url("https://github.com/a/b/releases").empty());
    CHECK(tag_from_url("https://github.com/a/b/releases/tag/").empty());
    CHECK(tag_from_url("").empty());
    CHECK(tag_from_url("https://github.com/a/b/releases/tag/v1;rm -rf x").empty());
    CHECK(tag_from_url("https://github.com/a/b/releases/tag/v1/../x").empty());
}

TEST(is_release_version_tells_releases_from_development_builds) {
    CHECK(is_release_version("v1"));
    CHECK(is_release_version("v1.0.1"));
    CHECK(is_release_version("v10.20"));
    CHECK(!is_release_version(""));
    CHECK(!is_release_version("v"));
    CHECK(!is_release_version("dev"));
    CHECK(!is_release_version("e5adb61"));
    CHECK(!is_release_version("1.0"));
    CHECK(!is_release_version("v1."));
    CHECK(!is_release_version("v1..2"));
    CHECK(!is_release_version("v.1"));
    CHECK(!is_release_version("v1.1-rc1"));
}

TEST(compare_release_versions_compares_numbers) {
    CHECK(compare_release_versions("v1.0.1", "v1.0.1") == 0);
    CHECK(compare_release_versions("v1.1", "v1.1.0") == 0);
    CHECK(compare_release_versions("v1.9", "v1.10") < 0);
    CHECK(compare_release_versions("v1.10", "v1.9") > 0);
    CHECK(compare_release_versions("v2", "v1.99.99") > 0);
    CHECK(compare_release_versions("v1.0.1", "v1.0.2") < 0);
}

TEST(update_available_offers_only_newer_releases) {
    CHECK(update_available("v1.0.1", "v1.1.0"));
    CHECK(!update_available("v1.1.0", "v1.1.0"));
    CHECK(!update_available("v1.2.0", "v1.1.0"));
    CHECK(update_available("dev", "v1.1.0"));
    CHECK(update_available("", "v1.1.0"));
    CHECK(update_available("e5adb61", "v1.1.0"));
    CHECK(!update_available("v1.0", "nightly"));
}

TEST(last_line_skips_trailing_blank_lines) {
    CHECK(last_line("a\nb\n") == "b");
    CHECK(last_line("a\n  checksum mismatch  \n\n") == "checksum mismatch");
    CHECK(last_line("only") == "only");
    CHECK(last_line("").empty());
    CHECK(last_line("\n\n").empty());
}
