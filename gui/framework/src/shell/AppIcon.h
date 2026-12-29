#pragma once

#include <QIcon>
#include <QPixmap>

namespace evision {

// The application mark (mockup #1): a blue almond EYE
// with a dark pupil — the header glyph of the design, redrawn as a
// painted icon (no asset files, crisp at any size).
QPixmap appIconPixmap(int px = 64);
QIcon appIcon(int px = 64);

} // namespace evision
