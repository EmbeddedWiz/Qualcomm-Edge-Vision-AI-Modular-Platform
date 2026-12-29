#pragma once

#include <QApplication>
#include <QColor>
#include <QFont>
#include <QString>

#include "core/FrameSource.h"   // ObjectType

// ------------------------------------------------------------------ #
// Professional dark theme (more professional, not futuristic): neutral
// dark grays, muted steel-blue / amber state
// colors, class-coded object colors (functional, unchanged), heatmap
// ramp. All colors are tokens so the look is consistent everywhere.
// ------------------------------------------------------------------ #
namespace evision {
class Theme {
public:
    // Backgrounds (stack: Bg < Panel < Panel2)
    static const QColor Bg;        // #15171B desk
    static const QColor Panel;     // #1C1F25 sub-window body
    static const QColor Panel2;    // #242830 widget faces
    static const QColor Border;    // #343943 keyline
    // Text
    static const QColor Text;      // #D0D5DB
    static const QColor TextDim;   // #8A929E
    // Accents (muted, professional)
    static const QColor Accent;    // #4E82B0 steel blue: selection / WORKING
    static const QColor FrameActive; // #B07E3C amber: active / CONFIG state
    // Object class colors (functional — detection legend)
    static const QColor Person;    // #3DDC6E
    static const QColor Vehicle;   // #FF9A3C
    static const QColor Bike;      // #4DA3FF
    static const QColor Alert;     // #FF4D4D

    static QColor objectColor(ObjectType t);

    // Heatmap ramp, low->high intensity.
    static QColor heatColor(double t);   // t in [0,1]

    static QString qssSheet();
    static void apply(QApplication& app);

    static QFont uiFont(int pt = 9);
    static QFont dataFont(int pt = 11);  // monospace-ish for numbers
    // Wire>console face: monospace columns, THIN weight. The consoles
    // read as "too bold" with the normal-weight bold dataFont; the fonts
    // are kept as thin as possible, so the chain prefers a real Light
    // face and falls back to a synthesized thin weight.
    static QFont consoleFont(int pt = 9);
};
} // namespace evision
