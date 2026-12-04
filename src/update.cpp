#include "update.h"

#include <cctype>
#include <cstddef>
#include <string>

std::string tag_from_url(const std::string &url) {
    // Not static std::string: detached check thread may still run during exit() static destruction.
    static constexpr char kMark[] = "/releases/tag/";
    const size_t p = url.find(kMark);
    if (p == std::string::npos) return "";
    std::string tag = url.substr(p + sizeof kMark - 1);
    if (tag.empty()) return "";
    for (const char ch : tag)
        if (!isalnum(static_cast<unsigned char>(ch)) && ch != '.' && ch != '-' && ch != '_') return "";
    return tag;
}

bool is_release_version(const std::string &v) {
    if (v.size() < 2 || v[0] != 'v') return false;
    bool digit = false;
    for (size_t i = 1; i < v.size(); i++) {
        if (isdigit(static_cast<unsigned char>(v[i]))) digit = true;
        else if (v[i] == '.' && digit) digit = false;
        else return false;
    }
    return digit;
}

int compare_release_versions(const std::string &a, const std::string &b) {
    size_t i = 1, j = 1;
    while (i < a.size() || j < b.size()) {
        unsigned long x = 0, y = 0;
        for (; i < a.size() && a[i] != '.'; i++) x = x * 10 + static_cast<unsigned long>(a[i] - '0');
        for (; j < b.size() && b[j] != '.'; j++) y = y * 10 + static_cast<unsigned long>(b[j] - '0');
        if (x != y) return x < y ? -1 : 1;
        i++;
        j++;
    }
    return 0;
}

bool update_available(const std::string &installed, const std::string &latest) {
    if (!is_release_version(latest)) return false;
    if (!is_release_version(installed)) return true;
    return compare_release_versions(installed, latest) < 0;
}

std::string last_line(const std::string &text) {
    size_t end = text.size();
    while (end > 0 && isspace(static_cast<unsigned char>(text[end - 1]))) end--;
    if (end == 0) return "";
    const size_t nl = text.rfind('\n', end - 1);
    size_t start = nl == std::string::npos ? 0 : nl + 1;
    while (start < end && isspace(static_cast<unsigned char>(text[start]))) start++;
    return text.substr(start, end - start);
}
