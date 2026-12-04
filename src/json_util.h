// Reading and writing the app's JSON files: one lookup style that never throws, for nlohmann::json and ordered_json.
#pragma once

#include <nlohmann/json.hpp>

#include <climits>
#include <cmath>
#include <string>

#include "common.h"

namespace json_util {

template <class J> const J *member(const J &o, const char *key) {
    if (!o.is_object()) return nullptr;
    const auto it = o.find(key);
    return it == o.end() ? nullptr : &*it;
}

// Each get() leaves v unchanged and returns false when the key is missing or holds another type.
template <class J> bool get(const J &o, const char *key, double &v) {
    const J *m = member(o, key);
    if (!m || !m->is_number() || !std::isfinite(m->template get<double>())) return false;
    v = m->template get<double>();
    return true;
}
template <class J> bool get(const J &o, const char *key, long long &v) {
    const J *m = member(o, key);
    if (!m || !m->is_number_integer()) return false;
    const double d = m->template get<double>(); // through double: an unsigned value above INT64_MAX must not wrap
    if (d < static_cast<double>(LLONG_MIN) || d >= static_cast<double>(LLONG_MAX)) return false;
    v = m->template get<long long>();
    return true;
}
template <class J> bool get(const J &o, const char *key, int &v) {
    long long l = 0;
    if (!get(o, key, l) || l < INT_MIN || l > INT_MAX) return false;
    v = static_cast<int>(l);
    return true;
}
template <class J> bool get(const J &o, const char *key, bool &v) {
    const J *m = member(o, key);
    if (!m || !m->is_boolean()) return false;
    v = m->template get<bool>();
    return true;
}
template <class J> bool get(const J &o, const char *key, std::string &v) {
    const J *m = member(o, key);
    if (!m || !m->is_string()) return false;
    v = m->template get<std::string>();
    return true;
}

// Discarded (is_discarded()) if the file is missing or not JSON.
template <class J> J read_json(const std::string &path) {
    return J::parse(read_text(path), nullptr, /*allow_exceptions=*/false);
}

// The {"format": ..., "version": ...} envelope every app file starts with.
template <class J> bool envelope_ok(const J &j, const char *format, int version) {
    std::string f;
    int v = 0;
    return get(j, "format", f) && f == format && get(j, "version", v) && v == version;
}

// Atomic write; invalid UTF-8 in strings is replaced instead of throwing. indent -1 = one line.
template <class J> bool write_json(const std::string &path, const J &j, int indent) {
    return write_atomic(path, j.dump(indent, ' ', false, J::error_handler_t::replace) + "\n");
}

} // namespace json_util
