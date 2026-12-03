#pragma once

#include <string>
#include "include/cef_version_info.h"

// Refuse compilation against any engine other than the approved distribution.
static_assert(CEF_VERSION_MAJOR == 156 && CEF_VERSION_MINOR == 0 &&
              CEF_VERSION_PATCH == 30 && CEF_COMMIT_NUMBER == 3675,
              "Unsupported CEF headers");
static_assert(CHROME_VERSION_MAJOR == 156 && CHROME_VERSION_MINOR == 0 &&
              CHROME_VERSION_BUILD == 8078 && CHROME_VERSION_PATCH == 96,
              "Unsupported Chromium headers");

namespace sonect {
inline std::string EngineVersion(int first, int count) {
  std::string version;
  for (int i = first; i < first + count; ++i) {
    if (i != first) version += ".";
    version += std::to_string(cef_version_info(i));
  }
  return version;
}
inline std::string RuntimeCEFBuild() {
  const char* commit = cef_api_hash(CEF_API_VERSION, 2);
  return EngineVersion(0, 3) + "+g" +
         (commit ? std::string(commit).substr(0, 7) : "unknown") +
         "+chromium-" + EngineVersion(4, 4);
}
inline bool ApprovedEngine() {
  return RuntimeCEFBuild() ==
         "156.0.30+g6028375+chromium-156.0.8078.96";
}
}
