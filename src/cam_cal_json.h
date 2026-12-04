// parse_cam_cal() on an already parsed document, kept out of custom_fit.h so only JSON users include nlohmann/json.
#pragma once

#include <nlohmann/json.hpp>

#include <string>

#include "custom_fit.h"

bool parse_cam_cal(const nlohmann::json &j, CamCal &out, std::string &why);
