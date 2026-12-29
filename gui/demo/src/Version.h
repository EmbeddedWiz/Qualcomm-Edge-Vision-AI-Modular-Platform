#pragma once

#include <QString>

namespace evision {

// Application version string, e.g. "v0.8". It comes from a TU generated at
// configure time — see gui/demo/CMakeLists.txt, gui/VERSION and
// src/evision_build_version.cpp.in.
QString appVersion();

} // namespace evision
