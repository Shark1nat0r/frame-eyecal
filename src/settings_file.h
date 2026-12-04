// Edits SteamVR's settings file directly, for the uninstaller when SteamVR is not running (a running vrserver
// overwrites the file on exit, so then the change must go through VRSettings).
#pragma once

#include <string>

std::string vrsettings_path();
// Drops every top-level section whose name contains "frame-eyecal" and puts steamvr.eyeTrackingRateMin back to
// before (kRateUnset removes it, kRateUntouched leaves it). Writes only if something changed; a missing file is fine.
bool forget_in_vrsettings(const std::string &path, double before);
