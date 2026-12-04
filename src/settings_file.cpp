#include "settings_file.h"

#include <unistd.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

#include "common.h"
#include "json_util.h"
#include "tracker_switch.h"

std::string vrsettings_path() { return home() + "/.config/openvr/config/steamvr.vrsettings"; }

bool forget_in_vrsettings(const std::string &path, double before) {
    if (access(path.c_str(), F_OK) != 0) return true;
    using Json = nlohmann::ordered_json; // keep SteamVR's key order
    Json j = json_util::read_json<Json>(path);
    if (!j.is_object()) return false;
    std::vector<std::string> drop;
    for (const auto &[key, value] : j.items())
        if (key.find("frame-eyecal") != std::string::npos) drop.push_back(key);
    bool changed = !drop.empty();
    for (const auto &key : drop) j.erase(key);
    if (before == kRateUnset) {
        Json *st = j.contains("steamvr") ? &j["steamvr"] : nullptr;
        if (st && st->is_object() && st->erase("eyeTrackingRateMin") > 0) changed = true;
    } else if (before >= 0) {
        Json &st = j["steamvr"];
        if (!st.is_object()) st = Json::object();
        double now = 0;
        if (!json_util::get(st, "eyeTrackingRateMin", now) || now != before) {
            st["eyeTrackingRateMin"] = before;
            changed = true;
        }
    }
    return !changed || json_util::write_json(path, j, 3);
}
