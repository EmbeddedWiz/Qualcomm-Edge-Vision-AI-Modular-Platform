#include "theme/Theme.h"

#include <QLinearGradient>
#include <array>

namespace evision {

// --- Backgrounds ---------------------------------------------------
// Make the design more professional rather than merely pretty or
// futuristic; keep it restrained and focus on the functional part:
// the near-black + neon-cyan HUD look is gone. Professional desktop software
// (trading / video / medical workstations) reads as NEUTRAL dark grays
// with muted, low-saturation state colors — high readability, no glow.
// The stack keeps its order: Bg darkest (desk) < Panel (sub-window body)
// < Panel2 (widget faces: buttons/toolbar) so controls stay legible.
const QColor Theme::Bg      (QStringLiteral("#15171B"));
const QColor Theme::Panel   (QStringLiteral("#1C1F25"));
const QColor Theme::Panel2  (QStringLiteral("#242830"));
const QColor Theme::Border  (QStringLiteral("#343943"));

// --- Text ----------------------------------------------------------
// Neutral light gray (the old bluish tint was part of the "HUD" feel);
// dim lifted a bit: on the lighter Bg the old #5A6675 read as vanishing.
const QColor Theme::Text    (QStringLiteral("#D0D5DB"));
const QColor Theme::TextDim (QStringLiteral("#8A929E"));

// --- Accents -------------------------------------------------------
// Muted, desaturated state colors: steel blue = selection / the stable
// WORKING (frozen) state; amber = attention, the live CONFIG state
// (layout being arranged) and the active-window ring. Deliberately NOT
// neon — a professional console signals state with hue, not with glow.
const QColor Theme::Accent  (QStringLiteral("#4E82B0"));
const QColor Theme::FrameActive (QStringLiteral("#B07E3C"));

// --- Object class colors ----------------------------------------
const QColor Theme::Person  (QStringLiteral("#3DDC6E"));
const QColor Theme::Vehicle (QStringLiteral("#FF9A3C"));
const QColor Theme::Bike    (QStringLiteral("#4DA3FF"));
const QColor Theme::Alert   (QStringLiteral("#FF4D4D"));

QColor Theme::objectColor(ObjectType t)
{
    switch (t) {
    case ObjectType::Person:  return Person;
    case ObjectType::Vehicle: return Vehicle;
    case ObjectType::Bicycle: return Bike;
    default:                  return Accent;
    }
}

QColor Theme::heatColor(double t)
{
    t = qBound(0.0, t, 1.0);
    // blue -> teal -> green -> yellow -> red
    static const std::array<QColor, 5> ramp = {
        QColor(QStringLiteral("#1B2A8A")),
        QColor(QStringLiteral("#1F7A6B")),
        QColor(QStringLiteral("#3DDC6E")),
        QColor(QStringLiteral("#FFD23C")),
        QColor(QStringLiteral("#FF4D4D")),
    };
    // t == 1.0 used to compute seg == 4 and then read ramp[seg + 1] ->
    // out-of-bounds std::array access. Return the last stop explicitly and
    // never let seg reach the final index.
    if (t >= 1.0)
        return ramp.back();
    const int seg = qBound(0, static_cast<int>(t * 4.0), 3);
    const double f = t * 4.0 - seg;
    return QColor::fromRgb(
        qRound(ramp[seg].red()   * (1 - f) + ramp[seg + 1].red()   * f),
        qRound(ramp[seg].green() * (1 - f) + ramp[seg + 1].green() * f),
        qRound(ramp[seg].blue()  * (1 - f) + ramp[seg + 1].blue()  * f));
}

QFont Theme::uiFont(int pt)
{
    QFont f;
    // Segoe UI exists on Windows only; the target is Linux/ARM64, so give
    // the font engine a real fallback chain instead of a silent substitute.
    f.setFamilies({QStringLiteral("Segoe UI"), QStringLiteral("Noto Sans"),
                   QStringLiteral("DejaVu Sans")});
    f.setPointSize(pt);
    return f;
}

QFont Theme::dataFont(int pt)
{
    QFont f;
    f.setFamilies({QStringLiteral("Consolas"), QStringLiteral("DejaVu Sans Mono"),
                   QStringLiteral("Noto Sans Mono")});
    f.setPointSize(pt);
    f.setBold(true);
    return f;
}

QFont Theme::consoleFont(int pt)
{
    QFont f;
    // Cascadia Mono ships Light faces on Windows 11; DejaVu/Noto get a
    // synthesized thin weight on Linux (the target).
    f.setFamilies({QStringLiteral("Cascadia Mono Light"),
                   QStringLiteral("Cascadia Mono"), QStringLiteral("Consolas"),
                   QStringLiteral("DejaVu Sans Mono"),
                   QStringLiteral("Noto Sans Mono")});
    f.setPointSize(pt);
    f.setWeight(QFont::Light);
    return f;
}

QString Theme::qssSheet()
{
    const QString bg      = Bg.name();
    const QString panel   = Panel.name();
    const QString panel2  = Panel2.name();
    const QString border  = Border.name();
    const QString text    = Text.name();
    const QString accent  = Accent.name();

    return QString(
        "QWidget { background: %1; color: %2; font-size: 12px; }"
        // OPT-OUT for the pure-visual overlay children (the sub-window
        // context used to disappear): a global QWidget background rule
        // makes QStyleSheetStyle paint the OPAQUE %1 fill in every such
        // child's paintWidget step — the full-frame RingOverlay (raised
        // above the content, chrome-inner) covered the ENTIRE
        // sub-window in the desk color and hid the strip/labels/video/
        // toolbar behind it ("empty dark box with a ring"). These object
        // names are the framework's mouse-transparent visual overlays;
        // they must stay see-through (they paint their own keyline /
        // chip only).
        "QWidget#evisionWsRing, QWidget#evisionCloseChip { background: transparent; }"
        "QToolTip { color: %2; background: %3; border: 1px solid %4; padding: 3px; }"
        // scrollbars (slim but VISIBLE): the handle used to be the
        // Border color on a near-black panel (invisible) and the groove
        // transparent, so the log tables' scrolling went unnoticed
        // (a recurring problem). Panel2 groove lane + accent
        // handle read clearly in the dark HUD.
        "QScrollBar:vertical { background: %3; width: 8px; margin: 0; }"
        "QScrollBar::handle:vertical { background: %5; min-height: 24px; border-radius: 3px; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"
        "QScrollBar:horizontal { background: %3; height: 8px; margin: 0; }"
        "QScrollBar::handle:horizontal { background: %5; min-width: 24px; border-radius: 3px; }"
        "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0; }"
        // buttons
        "QPushButton { background: %3; color: %2; border: 1px solid %4; padding: 3px 8px; }"
        "QPushButton:hover { background: %4; }"
        "QPushButton:checked { background: %5; color: %1; }"
        // labels
        "QLabel { background: transparent; }"
        // lists / tables / sliders
        "QListWidget, QTreeWidget { background: %3; border: 1px solid %4; outline: 0; }"
        "QSlider::groove:horizontal { height: 4px; background: %4; }"
        "QSlider::handle:horizontal { width: 12px; height: 12px; margin: -5px 0; background: %5; border-radius: 6px; }"
        ).arg(bg).arg(text).arg(panel2).arg(border).arg(accent);
}

void Theme::apply(QApplication& app)
{
    app.setFont(uiFont());
    app.setStyleSheet(qssSheet());
}

} // namespace evision
