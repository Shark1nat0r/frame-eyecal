// SteamVR settings: steamvr.eyeTrackingRateMin (Always 90 fps, either tracker) and legacy v1.0.x scene refresh rate.
#pragma once

#include <openvr.h>

#include <string>

#include "tracker_switch.h"

std::string scene_settings_section();
// Removes legacy v1.0.x preferredRefreshRate=90; requires active OpenVR connection.
void clear_legacy_refresh_rate();
// Success for a removal: removing a key that is already gone reports UnsetSettingHasNoDefault.
bool removed_ok(vr::EVRSettingsError e);
// SteamVR's "Track Dominant Eye Only" (Accessibility): the eye it tracks (0 right, 1 left), or kBothEyes when it is
// off. now: returned when SteamVR does not answer (it may be closing), so that this changes nothing.
int tracked_eye(int now);
// Rate helpers require active OpenVR connection; sentinels: kRateUnset, kRateUntouched.
// Puts back the value saved before forcing (kRateUnset removes the key, kRateUntouched does nothing). False on a
// SteamVR error.
bool restore_rate_min(double before);
// Brings steamvr.eyeTrackingRateMin in line with c: forces 90 (again, if SteamVR or the user changed it) or puts the
// saved value back. before changes only when SteamVR accepted the change. False on a SteamVR error.
bool sync_rate_min(const TrackerChoice &c, double &before);
// sync_rate_min() on the value in rate.json, saved back if it changed. The only writer of rate.json.
bool sync_rate_file(const TrackerChoice &c);
