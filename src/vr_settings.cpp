#include "vr_settings.h"

#include <openvr.h>

#include <cstdint>
#include <cstdio>
#include <string>

#include "common.h"
#include "custom_fit.h"
#include "tracker_switch.h"

namespace {
constexpr char kRateSection[] = "steamvr";
constexpr char kRateMinKey[] = "eyeTrackingRateMin";
constexpr float kForcedRate = 90;
} // namespace

std::string scene_settings_section() { return std::string("system.generated.openxr.") + kSceneApp + ".." + kSceneApp; }

void clear_legacy_refresh_rate() {
    const std::string section = scene_settings_section();
    vr::EVRSettingsError e = vr::VRSettingsError_None;
    const float hz = vr::VRSettings()->GetFloat(section.c_str(), "preferredRefreshRate", &e);
    if (e != vr::VRSettingsError_None || hz != 90.0F) return;
    vr::VRSettings()->RemoveKeyInSection(section.c_str(), "preferredRefreshRate", &e);
    printf("removed old %s preferredRefreshRate 90 (error %d)\n", section.c_str(), e);
}

static double current_rate_min() {
    vr::EVRSettingsError e = vr::VRSettingsError_None;
    const float v = vr::VRSettings()->GetFloat(kRateSection, kRateMinKey, &e);
    return e == vr::VRSettingsError_None ? static_cast<double>(v) : kRateUnset;
}

bool removed_ok(vr::EVRSettingsError e) {
    return e == vr::VRSettingsError_None || e == vr::VRSettingsError_UnsetSettingHasNoDefault;
}

int tracked_eye(int now) {
    vr::IVRSettings *s = vr::VRSettings();
    if (!s) return now; // SteamVR older than the SDK
    const auto unset = [](vr::EVRSettingsError e) { return e == vr::VRSettingsError_UnsetSettingHasNoDefault; };
    vr::EVRSettingsError e = vr::VRSettingsError_None;
    const bool one = s->GetBool(kRateSection, "eyeTrackingDominantEyeOnly", &e);
    if (e != vr::VRSettingsError_None) return unset(e) ? kBothEyes : now;
    if (!one) return kBothEyes;
    const int32_t eye = s->GetInt32(kRateSection, "dominantEye", &e); // 0 left, 1 right
    if (e != vr::VRSettingsError_None) return unset(e) ? kBothEyes : now;
    if (eye != 0 && eye != 1) return kBothEyes;
    return eye == 1 ? 0 : 1;
}

bool restore_rate_min(double before) {
    vr::EVRSettingsError e = vr::VRSettingsError_None;
    if (before == kRateUntouched) return true;
    if (before == kRateUnset) {
        vr::VRSettings()->RemoveKeyInSection(kRateSection, kRateMinKey, &e);
        return removed_ok(e);
    }
    vr::VRSettings()->SetFloat(kRateSection, kRateMinKey, static_cast<float>(before), &e);
    return e == vr::VRSettingsError_None;
}

bool sync_rate_min(const TrackerChoice &c, double &before) {
    const RateAction a = rate_action(c, before);
    if (a == RateAction::NONE) return true;
    if (a == RateAction::RESTORE) {
        const bool ok = restore_rate_min(before);
        printf("eye camera minimum rate %s\n", ok ? "put back" : "could not be put back");
        if (ok) before = kRateUntouched;
        return ok;
    }
    const double now = current_rate_min();
    if (before != kRateUntouched && now == kForcedRate) return true;
    vr::EVRSettingsError e = vr::VRSettingsError_None;
    vr::VRSettings()->SetFloat(kRateSection, kRateMinKey, kForcedRate, &e);
    printf("eye camera minimum rate set to 90 (was %g, error %d)\n", now, e);
    if (e != vr::VRSettingsError_None) return false;
    if (before == kRateUntouched) before = now; // keep the user's value from the first force
    return true;
}

bool sync_rate_file(const TrackerChoice &c) {
    const std::string path = rate_path();
    double before = load_rate_before(path, choice_path());
    const double was = before;
    const bool ok = sync_rate_min(c, before);
    return (before == was || save_rate_before(path, before)) && ok;
}
