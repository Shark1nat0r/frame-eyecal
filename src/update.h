#pragma once

#include <memory>
#include <string>

#include "proc.h"

inline constexpr char kRepo[] = "Shark1nat0r/frame-eyecal";

// Extracts <tag> from .../releases/tag/<tag> redirect URL; "" if invalid chars.
std::string tag_from_url(const std::string &url);
// "v" + dot-separated numbers (dev builds are "dev" or commit hash).
bool is_release_version(const std::string &v);
int compare_release_versions(const std::string &a, const std::string &b);
// Always true for non-release (dev) installed versions.
bool update_available(const std::string &installed, const std::string &latest);
std::string last_line(const std::string &text);

// out = tag or error
std::shared_ptr<Job> check_latest();
// Runs install.sh in separate systemd unit (frame-eyecal-update) because install.sh stops the app's unit.
std::shared_ptr<Job> start_install();
// Exit code once finished, -1 while running or not started.
int update_status();
std::string update_log_tail();
