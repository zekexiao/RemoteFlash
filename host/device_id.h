#pragma once

#include <string>

std::string deviceIdPath();
std::string generateDeviceId();
bool persistDeviceId(const std::string& id);
std::string loadOrCreateDeviceId();
