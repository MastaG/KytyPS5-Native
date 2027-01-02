#pragma once
#include "graphics/picture/framegen/xefg/settings.h"

#include <string>

namespace Picture::Control::Xefg {

[[nodiscard]] bool FilesThere();
[[nodiscard]] bool OwnFolder();
[[nodiscard]] Picture::FrameGen::Xefg::Settings ReadSettings();

using Environment = const char* (*)(const char* name);
[[nodiscard]] Picture::FrameGen::Xefg::Settings SettingsFrom(Environment env, bool (*readable)(const std::string& path));

} // namespace Picture::Control::Xefg
