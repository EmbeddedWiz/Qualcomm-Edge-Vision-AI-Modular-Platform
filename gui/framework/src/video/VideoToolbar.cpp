#include "video/VideoToolbar.h"
#include "theme/Theme.h"
#include "workspace/WorkspaceWindow.h"

#include <cmath>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCursor>
#include <QEnterEvent>
#include <QGraphicsDropShadowEffect>
#include <QHoverEvent>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmap>
#include <QPushButton>
#include <QPolygonF>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace evision {
namespace {

// The WorkspaceWindow that hosts this band (the band is a direct layout
// child of the frame; the walk is kept for safety) — the chrome claim
// below needs the frame's zone/cursor/forwarding API.
WorkspaceWindow* hostFrame(QWidget* w)
{
    for (QWidget* p = w->parentWidget(); p; p = p->parentWidget())
        if (auto* fr = qobject_cast<WorkspaceWindow*>(p))
            return fr;
    return nullptr;
}

// Crisp, semantically CLEAR button icons: the old ASCII labels
// ("II", ">", "-", "FIT", "+", "O", "[]") are gone — each control now
// carries a standard media pictogram painted with QPainter (antialiased
// fills/strokes, no glyph-font dependence, so the Linux font-chain
// problem that motivated the ASCII labels no longer applies).
//
// Recipe = the menu-row icons: paint in a 14 px LOGICAL face on a
// physical face of qMax(14, round(14*dpr)) pixels with the devicePixel
// ratio set, so the icon lands on integer physical pixels at any OS
// scaling and QPushButton's setIconSize(14x14) uses it 1:1.
QIcon paintIcon(const QString& kind, const QColor& ink, qreal dpr)
{
    const qreal ratio = dpr > 0.0 ? dpr : 1.0;
    const int p = qMax(14, qRound(14 * dpr));
    QPixmap pm(p, p);
    pm.fill(Qt::transparent);
    pm.setDevicePixelRatio(ratio);
    QPainter q(&pm);
    q.setRenderHint(QPainter::Antialiasing, true);
    q.scale(p / 14.0, p / 14.0);
    q.setPen(Qt::NoPen);
    q.setBrush(ink);
    if (kind == QLatin1String("play")) {
        QPolygonF tri;
        tri << QPointF(4.6, 3.4) << QPointF(11.2, 7.0) << QPointF(4.6, 10.6);
        q.drawPolygon(tri);
    } else if (kind == QLatin1String("pause")) {
        q.drawRoundedRect(QRectF(4.2, 3.6, 2.2, 6.8), 0.7, 0.7);
        q.drawRoundedRect(QRectF(7.6, 3.6, 2.2, 6.8), 0.7, 0.7);
    } else if (kind == QLatin1String("zoomIn") ||
               kind == QLatin1String("zoomOut")) {
        const bool plus = kind == QLatin1String("zoomIn");
        q.setBrush(Qt::NoBrush);
        q.setPen(QPen(ink, 1.4));
        q.drawEllipse(QPointF(5.9, 5.9), 3.7, 3.7);
        q.setPen(QPen(ink, 1.8, Qt::SolidLine, Qt::RoundCap));
        q.drawLine(QPointF(8.6, 8.6), QPointF(11.8, 11.8));
        q.setPen(QPen(ink, 1.2, Qt::SolidLine, Qt::RoundCap));
        q.drawLine(QPointF(4.3, 5.9), QPointF(7.5, 5.9));
        if (plus)
            q.drawLine(QPointF(5.9, 4.3), QPointF(5.9, 7.5));
    } else if (kind == QLatin1String("fit")) {
        // Corner brackets + a small filled block: "fit the image to
        // the frame" (aspect-fit), the standard video-player pictogram.
        q.setBrush(Qt::NoBrush);
        q.setPen(QPen(ink, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        const qreal a = 2.0, b = 5.6;
        QPolygonF tl; tl << QPointF(a, b)      << QPointF(a, a)      << QPointF(b, a);
        QPolygonF tr; tr << QPointF(14 - b, a) << QPointF(14 - a, a) << QPointF(14 - a, b);
        QPolygonF br; br << QPointF(14 - a, 14 - b) << QPointF(14 - a, 14 - a) << QPointF(14 - b, 14 - a);
        QPolygonF bl; bl << QPointF(b, 14 - a) << QPointF(a, 14 - a) << QPointF(a, 14 - b);
        q.drawPolyline(tl);
        q.drawPolyline(tr);
        q.drawPolyline(br);
        q.drawPolyline(bl);
        q.setPen(Qt::NoPen);
        q.setBrush(ink);
        q.drawRect(QRectF(5.4, 5.4, 3.2, 3.2));
    } else if (kind == QLatin1String("eye") || kind == QLatin1String("eyeOff")) {
        // The detection-overlay gate: an open eye (on) / a struck eye
        // (off) — "show / hide" is the universal meaning.
        const bool off = kind == QLatin1String("eyeOff");
        q.setBrush(Qt::NoBrush);
        q.setPen(QPen(ink, 1.3));
        QPainterPath path;
        path.moveTo(2.0, 7.0);
        path.cubicTo(4.4, 4.3, 9.6, 4.3, 12.0, 7.0);
        path.cubicTo(9.6, 9.7, 4.4, 9.7, 2.0, 7.0);
        path.closeSubpath();
        q.drawPath(path);
        q.setPen(Qt::NoPen);
        q.setBrush(ink);
        q.drawEllipse(QPointF(7.0, 7.0), 1.9, 1.9);
        if (off) {
            q.setPen(QPen(ink, 1.2, Qt::SolidLine, Qt::RoundCap));
            q.drawLine(QPointF(3.2, 11.4), QPointF(10.8, 2.6));
        }
    } else if (kind == QLatin1String("selective")) {
        // Selective boxes: one outlined box with a reticle in it — the
        // only detection that stays painted and can be aimed at.
        q.setBrush(Qt::NoBrush);
        q.setPen(QPen(ink, 1.2));
        q.drawRect(QRectF(2.2, 3.0, 9.6, 8.0));
        q.setPen(QPen(ink, 1.0, Qt::SolidLine, Qt::RoundCap));
        q.drawLine(QPointF(7.0, 4.9), QPointF(7.0, 6.1));
        q.drawLine(QPointF(7.0, 7.9), QPointF(7.0, 9.1));
        q.drawLine(QPointF(5.4, 7.0), QPointF(6.6, 7.0));
        q.drawLine(QPointF(7.4, 7.0), QPointF(8.6, 7.0));
        q.setPen(Qt::NoPen);
        q.setBrush(ink);
        q.drawEllipse(QPointF(7.0, 7.0), 1.1, 1.1);
    } else if (kind == QLatin1String("bright")) {
        // Sun = brightness: a small disc + 8 short rays.
        q.setBrush(Qt::NoBrush);
        q.setPen(QPen(ink, 1.3));
        q.drawEllipse(QPointF(7, 7), 2.7, 2.7);
        q.setPen(QPen(ink, 1.2, Qt::SolidLine, Qt::RoundCap));
        const double rr = 4.1, ro = 6.0;
        for (int i = 0; i < 8; ++i) {
            const double a = i * M_PI / 4.0;
            q.drawLine(QPointF(7 + rr * std::cos(a), 7 + rr * std::sin(a)),
                       QPointF(7 + ro * std::cos(a), 7 + ro * std::sin(a)));
        }
    } else if (kind == QLatin1String("contrast")) {
        // A circle half-filled = contrast (light vs dark halves).
        q.setBrush(Qt::NoBrush);
        q.setPen(QPen(ink, 1.3));
        q.drawEllipse(QRectF(2, 2, 10, 10));
        q.setPen(Qt::NoPen);
        q.setBrush(ink);
        q.drawChord(QRectF(2, 2, 10, 10), 90 * 16, 180 * 16);   // left half
    } else if (kind == QLatin1String("sat")) {
        // A droplet = saturation / tint.
        q.setBrush(ink);
        q.setPen(Qt::NoPen);
        QPainterPath drop;
        drop.moveTo(7.0, 2.2);
        drop.cubicTo(9.6, 5.4, 9.6, 9.2, 7.0, 11.8);
        drop.cubicTo(4.4, 9.2, 4.4, 5.4, 7.0, 2.2);
        q.drawPath(drop);
    } else if (kind == QLatin1String("gamma")) {
        // Plot axes + the gamma curve y = x^g — a textbook gamma icon.
        q.setBrush(Qt::NoBrush);
        q.setPen(QPen(ink, 1.1, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        q.drawPolyline(QPolygonF() << QPointF(2.4, 2.2) << QPointF(2.4, 11.6)
                                   << QPointF(11.8, 11.6));
        QPainterPath curve;
        curve.moveTo(2.4, 11.6);
        curve.cubicTo(6.8, 11.6, 9.4, 8.2, 11.8, 2.4);
        q.drawPath(curve);
    } else if (kind == QLatin1String("gain")) {
        // Lightning bolt = amplification (gain).
        QPolygonF bolt;
        bolt << QPointF(7.8, 1.8) << QPointF(3.6, 7.9) << QPointF(6.6, 7.9)
             << QPointF(5.9, 12.2) << QPointF(10.4, 5.9) << QPointF(7.4, 5.9);
        q.drawPolygon(bolt);
    } else if (kind == QLatin1String("exp")) {
        // Aperture: a ring with six short blades.
        q.setBrush(Qt::NoBrush);
        q.setPen(QPen(ink, 1.2));
        q.drawEllipse(QPointF(7, 7), 3.0, 3.0);
        q.setPen(QPen(ink, 1.1, Qt::SolidLine, Qt::RoundCap));
        for (int i = 0; i < 6; ++i) {
            const double a = i * M_PI / 3.0 + M_PI / 12.0;
            q.drawLine(QPointF(7 + 3.9 * std::cos(a), 7 + 3.9 * std::sin(a)),
                       QPointF(7 + 5.7 * std::cos(a), 7 + 5.7 * std::sin(a)));
        }
    } else if (kind == QLatin1String("wb")) {
        // Thermometer = white-balance temperature.
        q.setBrush(Qt::NoBrush);
        q.setPen(QPen(ink, 1.3, Qt::SolidLine, Qt::RoundCap));
        q.drawLine(QPointF(7.0, 2.4), QPointF(7.0, 7.8));
        q.setPen(QPen(ink, 1.6));
        q.drawArc(QRectF(4.9, 7.0, 4.2, 4.2), 0, 180 * 16);
        q.setPen(QPen(ink, 1.6, Qt::SolidLine, Qt::RoundCap));
        q.drawLine(QPointF(4.9, 9.1), QPointF(4.9, 10.7));
        q.drawLine(QPointF(9.1, 9.1), QPointF(9.1, 10.7));
    } else if (kind == QLatin1String("sliders")) {
        // Three horizontal mxer tracks with knobs = "camera controls".
        q.setBrush(Qt::NoBrush);
        q.setPen(QPen(ink, 1.1, Qt::SolidLine, Qt::RoundCap));
        const qreal ys[3] = { 3.6, 7.0, 10.4 };
        const qreal knob[3] = { 8.6, 5.0, 9.8 };
        for (int i = 0; i < 3; ++i) {
            q.drawLine(QPointF(1.8, ys[i]), QPointF(12.2, ys[i]));
            q.setPen(Qt::NoPen);
            q.setBrush(ink);
            q.drawEllipse(QPointF(knob[i], ys[i]), 1.5, 1.5);
            q.setBrush(Qt::NoBrush);
            q.setPen(QPen(ink, 1.1, Qt::SolidLine, Qt::RoundCap));
        }
    } else if (kind == QLatin1String("reset")) {
        // Circular arrow = "return to neutral" (the three tune sliders).
        q.setBrush(Qt::NoBrush);
        q.setPen(QPen(ink, 1.4, Qt::SolidLine, Qt::RoundCap));
        q.drawArc(QRectF(2.6, 2.6, 8.8, 8.8), 60 * 16, 300 * 16);
        // Arrow head at the arc's open end (upper right).
        q.setPen(Qt::NoPen);
        q.setBrush(ink);
        QPolygonF head;
        head << QPointF(11.4, 1.9) << QPointF(11.9, 6.3) << QPointF(7.7, 4.5);
        q.drawPolygon(head);
    } else {  // "snapshot": a photo frame (sun + ridge) = "save this frame"
        q.setBrush(Qt::NoBrush);
        q.setPen(QPen(ink, 1.4));
        q.drawRoundedRect(QRectF(2.4, 2.9, 9.2, 8.2), 1.2, 1.2);
        q.setPen(Qt::NoPen);
        q.setBrush(ink);
        q.drawEllipse(QPointF(5.6, 5.5), 1.1, 1.1);
        QPolygonF ridge;
        ridge << QPointF(3.4, 10.1) << QPointF(6.3, 7.2) << QPointF(8.0, 8.9)
              << QPointF(9.2, 7.7)  << QPointF(10.6, 10.1);
        q.drawPolygon(ridge);
    }
    return QIcon(pm);
}

// mm:ss (or h:mm:ss past an hour) for the seek readout.
QString timeText(int ms)
{
    const int total = qMax(0, ms) / 1000;
    const int h = total / 3600;
    const int m = (total % 3600) / 60;
    const int s = total % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3")
            .arg(h)
            .arg(m, 2, 10, QLatin1Char('0'))
            .arg(s, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2")
        .arg(m)
        .arg(s, 2, 10, QLatin1Char('0'));
}

// The pictogram for a camera control, picked from its V4L2 name
// ("Brightness", "Exposure (Absolute)", ...). Unknown names fall back
// to the generic mixer pictogram, so any camera still looks right.
QString camIconKind(const QString& name)
{
    const QString n = name.toLower();
    if (n.contains(QStringLiteral("bright")))
        return QStringLiteral("bright");
    if (n.contains(QStringLiteral("contrast")))
        return QStringLiteral("contrast");
    if (n.contains(QStringLiteral("satur")))
        return QStringLiteral("sat");
    if (n.contains(QStringLiteral("gamma")))
        return QStringLiteral("gamma");
    if (n.contains(QStringLiteral("gain")))
        return QStringLiteral("gain");
    if (n.contains(QStringLiteral("exposure")))
        return QStringLiteral("exp");
    if (n.contains(QStringLiteral("white")) || n.contains(QStringLiteral("temp")))
        return QStringLiteral("wb");
    return QStringLiteral("sliders");
}
} // namespace

VideoToolbar::VideoToolbar(QWidget* parent) : QWidget(parent)
{
    // Root column: the seek row (hidden until a file source runs) over
    // the usual one-line button band.
    auto* rootLay = new QVBoxLayout(this);
    rootLay->setContentsMargins(0, 0, 0, 0);
    rootLay->setSpacing(0);
    m_seekRow = new QWidget(this);
    auto* seekLay = new QHBoxLayout(m_seekRow);
    seekLay->setContentsMargins(6, 0, 6, 0);
    seekLay->setSpacing(4);
    // Loop playback: label-less checkbox at the row head; its natural
    // width is the indicator alone.
    m_loop = new QCheckBox(m_seekRow);
    m_loop->setText(QString());
    m_loop->setToolTip(QStringLiteral("Loop playback"));
    m_loop->setFixedWidth(14);
    connect(m_loop, &QCheckBox::toggled, this, &VideoToolbar::loopChanged);
    seekLay->addWidget(m_loop, 0);
    m_seek = new QSlider(Qt::Horizontal, m_seekRow);
    m_seek->setRange(0, 0);
    m_seekTime = new QLabel(QStringLiteral("00:00 / 00:00"), m_seekRow);
    m_seekTime->setFont(Theme::dataFont(7));
    m_seekTime->setStyleSheet(QString("color: %1; background: transparent;")
                                  .arg(Theme::TextDim.name()));
    seekLay->addWidget(m_seek, 1);
    seekLay->addWidget(m_seekTime, 0);
    m_seekRow->hide();
    rootLay->addWidget(m_seekRow);
    auto* tools = new QWidget(this);
    rootLay->addWidget(tools, 1);
    auto* lay = new QHBoxLayout(tools);
    lay->setContentsMargins(4, 2, 4, 2);
    lay->setSpacing(3);

    // [pause] local stream gate — checkable; the icon swaps between
    // the PAUSE bars (stream running) and the PLAY triangle (paused).
    // A window opens STOPPED — nothing plays until a source is
    // opened — so the band starts on the PLAY triangle (checked = "not
    // playing"). The host flips it through setStreamRunning() as the
    // real source state changes.
    m_pause = makeBtn(iconFor(QStringLiteral("play")),
                      QStringLiteral("Play or pause the stream in this window (local, does not freeze the desk)"));
    m_pause->setCheckable(true);
    // Set the flag BEFORE connecting: a freshly built band must not emit
    // streamToggled and start a source on its own.
    m_pause->setChecked(true);
    connect(m_pause, &QPushButton::toggled, this, [this](bool checked) {
        m_pause->setIcon(iconFor(checked ? QStringLiteral("play")
                                         : QStringLiteral("pause")));
        emit streamToggled(checked);
    });
    lay->addWidget(m_pause);

    // [zoom-out][fit][zoom-in] zoom relative to the aspect-fit.
    m_zoomOut = makeBtn(iconFor(QStringLiteral("zoomOut")),
                        QStringLiteral("Zoom out"));
    connect(m_zoomOut, &QPushButton::clicked, this, [this] { emit zoomOut(); });
    lay->addWidget(m_zoomOut);

    m_zoomFit = makeBtn(iconFor(QStringLiteral("fit")),
                        QStringLiteral("Fit the frame to the window"));
    connect(m_zoomFit, &QPushButton::clicked, this, [this] { emit zoomFit(); });
    lay->addWidget(m_zoomFit);

    m_zoomIn = makeBtn(iconFor(QStringLiteral("zoomIn")),
                       QStringLiteral("Zoom in"));
    connect(m_zoomIn, &QPushButton::clicked, this, [this] { emit zoomIn(); });
    lay->addWidget(m_zoomIn);

    // [eye] detection overlay on/off (checked state = visible); the icon
    // is the open eye when ON and the struck eye when OFF.
    m_overlay = makeBtn(iconFor(QStringLiteral("eye")),
                        QStringLiteral("Show/hide the detection overlay"));
    m_overlay->setCheckable(true);
    m_overlay->setChecked(true);
    connect(m_overlay, &QPushButton::toggled, this, [this](bool on) {
        m_overlay->setIcon(iconFor(on ? QStringLiteral("eye")
                                      : QStringLiteral("eyeOff")));
        emit overlayToggled(on);
    });
    lay->addWidget(m_overlay);

    // [selective] hide every box except the chosen target: the
    // detections stay in memory and remain clickable,
    // the picture stops being littered with dozens of rectangles.
    // Checked = the mode is ON. The mode is GLOBAL: the host fans the
    // state out to every video window and their bands.
    m_selective = makeBtn(iconFor(QStringLiteral("selective")),
                          QStringLiteral("Show only the selected target box"));
    m_selective->setCheckable(true);
    connect(m_selective, &QPushButton::toggled, this, [this](bool on) {
        emit selectiveToggled(on);
    });
    lay->addWidget(m_selective);

    // [photo] snapshot — the host saves the current frame image to disk.
    m_snapshot = makeBtn(iconFor(QStringLiteral("snapshot")),
                         QStringLiteral("Capture a snapshot of the current frame"));
    connect(m_snapshot, &QPushButton::clicked, this, [this] { emit snapshotRequested(); });
    lay->addWidget(m_snapshot);

    // The old [bright][contrast][sat] + reset buttons are gone: every
    // integer control, brightness included, now lives in the camera
    // strip behind [sliders].

    // [sliders] camera controls: opens a floating panel with every
    // integer UVC control the host feeds in. Disabled until the host
    // reports a live camera with adjustable controls.
    m_camBtn = makeBtn(iconFor(QStringLiteral("sliders")),
                       QStringLiteral("Camera settings (brightness, contrast, "
                                      "gamma, …)"));
    m_camBtn->setCheckable(true);
    m_camBtn->setEnabled(false);
    connect(m_camBtn, &QPushButton::toggled, this, [this](bool open) {
        toggleCamPanel(open);
    });
    lay->addWidget(m_camBtn);

    lay->addStretch(1);

    // CMOS camera resolution presets. The item TEXT is the human form;
    // the item DATA is the FrameSource::open() spec "<W>x<H>".
    // 1280x720 is the default (matches the CSI sensor mode).
    m_resCombo = new QComboBox(this);
    m_resCombo->setToolTip(QStringLiteral("CMOS camera resolution"));
    const struct { const char* text; const char* spec; } kPresets[] = {
        { "1920×1080", "1920x1080" },
        { "1280×720",  "1280x720"  },
        { "960×540",   "960x540"   },
        { "640×480",   "640x480"   },
    };
    for (const auto& p : kPresets)
        m_resCombo->addItem(QString::fromUtf8(p.text), QString::fromUtf8(p.spec));
    m_resCombo->setCurrentIndex(1);   // 1280x720 default
    connect(m_resCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        emit resolutionChanged(resolution());
    });
    lay->addWidget(m_resCombo);

    lay->addStretch(1);

    // Right-aligned live FPS counter.
    m_fps = new QLabel(QStringLiteral("FPS 0"), this);
    m_fps->setFont(Theme::dataFont(8));
    m_fps->setStyleSheet(QString("color: %1; background: transparent;")
                             .arg(Theme::TextDim.name()));
    lay->addWidget(m_fps);

    // Seek: dragging reports the position; the label follows live and the
    // host seeks on release (the placeholder for the future file source).
    connect(m_seek, &QSlider::sliderMoved, this, [this](int v) {
        const qint64 dur = m_seek->maximum();
        m_seekTime->setText(QStringLiteral("%1 / %2")
                                .arg(timeText(v))
                                .arg(timeText(int(dur))));
    });
    connect(m_seek, &QSlider::sliderReleased, this, [this] {
        emit seekRequested(m_seek->value());
    });

    setFixedHeight(kTBH);
    // The band paints itself in the theme panel color (the frame's
    // paintEvent leaves the 2 px inset content area alone, so the band
    // owns its own background — see the WorkspaceWindow comment).
    setStyleSheet(QString("background: %1; border-top: 1px solid %2;")
                      .arg(Theme::Panel2.name())
                      .arg(Theme::Border.name()));

    // The band is a CONTROL SURFACE: the plain ARROW cursor over it (and
    // over its children — they set no cursor of their own, so Qt walks
    // up to the nearest set one). The body cursor — reticle on the
    // WORKING desk, hand on the CONFIG one — is pinned on the FRAME and
    // belongs to the video AREA only. Same pattern as the strip buttons
    // (WorkspaceWindow: setCursor(ArrowCursor) over the clickable zones).
    setCursor(Qt::ArrowCursor);

    // CHROME CLAIM: the band is full-bleed, so the
    // frame's bottom/left/right resize ring runs THROUGH it. Without
    // this filter the band's arrow and its children's presses swallowed
    // that ring (the size cursor never appeared, even though the plain
    // QWidget press still reached the frame by propagation). Filter the
    // band and every child — LogView's chromeFilter precedent.
    setMouseTracking(true);
    installEventFilter(this);
    for (QWidget* w : findChildren<QWidget*>())
        w->installEventFilter(this);
}

void VideoToolbar::setStreamRunning(bool running)
{
    if (!m_pause)
        return;
    // Silent: the host already knows the transport state; this only
    // repaints the button (checked == "not playing" == play triangle).
    const QSignalBlocker block(m_pause);
    m_pause->setChecked(!running);
    m_pause->setIcon(iconFor(running ? QStringLiteral("pause")
                                     : QStringLiteral("play")));
}

void VideoToolbar::setSelectiveChecked(bool on)
{
    if (!m_selective)
        return;
    // Silent: this mirrors a GLOBAL mode (the host fans it out), so a
    // band must not re-broadcast the state it was just told about.
    const QSignalBlocker block(m_selective);
    m_selective->setChecked(on);
}

void VideoToolbar::setStreamControlsEnabled(bool on)
{
    m_pause->setEnabled(on);
    m_zoomOut->setEnabled(on);
    m_zoomFit->setEnabled(on);
    m_zoomIn->setEnabled(on);
    m_overlay->setEnabled(on);
    m_selective->setEnabled(on);
    m_snapshot->setEnabled(on);
    m_resCombo->setEnabled(on);
    m_streamOn = on;
    m_camBtn->setEnabled(on && !m_camRows.isEmpty());
    if (!on)
        closePopupPanels();   // the image is not running: no live popups
}

void VideoToolbar::closePopupPanels()
{
    if (m_camBtn)
        m_camBtn->setChecked(false);   // toggled(false) hides the strip
    if (m_camPanel)
        m_camPanel->hide();
    for (const CamRow& row : m_camRows)
        if (row.floatBox)
            row.floatBox->hide();
}

void VideoToolbar::ensureCamPanel()
{
    if (!m_camPanel) {
        // Built lazily as a CHILD OF THE FRAME (like the tune rods): a
        // band child would be clipped to the 24 px strip. The panel is a
        // SHORT ONE-ROW strip of small icon buttons — clicking a button
        // floats that control's slider.
        m_camPanel = new QWidget(window());
        m_camPanel->setObjectName(QStringLiteral("evisionCamPanel"));
        m_camPanel->setCursor(Qt::ArrowCursor);   // a palette, not video
        m_camPanel->setStyleSheet(
            QString("QWidget#evisionCamPanel { background: %1; "
                    "border: 1px solid %2; border-radius: 5px; }"
                    "QLabel { background: transparent; }")
                .arg(Theme::Panel.name(), Theme::Border.name()));
        // A soft shadow lifts the strip off the picture (a floating tool
        // palette, not a window-sized dialog).
        auto* shadow = new QGraphicsDropShadowEffect(m_camPanel);
        shadow->setBlurRadius(16);
        shadow->setOffset(0, 3);
        shadow->setColor(QColor(0, 0, 0, 150));
        m_camPanel->setGraphicsEffect(shadow);

        m_camRowLay = new QHBoxLayout(m_camPanel);
        m_camRowLay->setContentsMargins(4, 3, 4, 3);
        m_camRowLay->setSpacing(2);

        // Reset chip: the LAST button of the strip (it always exists, so
        // control buttons insert before it).
        auto* reset = new QPushButton(m_camPanel);
        reset->setIcon(iconFor(QStringLiteral("reset")));
        reset->setIconSize(QSize(14, 14));
        reset->setFixedSize(24, 20);
        reset->setCursor(Qt::PointingHandCursor);
        reset->setToolTip(QStringLiteral("Reset camera controls to defaults"));
        reset->setStyleSheet(QString(
            "QPushButton { background: %1; border: 1px solid %2; border-radius: 3px; }"
            "QPushButton:hover { background: %3; border-color: %4; }")
            .arg(Theme::Panel.name(), Theme::Border.name(),
                 Theme::Panel2.name(), Theme::Border.lighter(170).name()));
        connect(reset, &QPushButton::clicked, this, [this] {
            for (const CamRow& row : m_camRows) {
                if (!row.slider)
                    continue;
                QSignalBlocker block(row.slider);
                row.slider->setValue(row.defaultValue);
                row.sliderValue->setText(QString::number(row.defaultValue));
            }
            emit cameraResetRequested();
        });
        m_camRowLay->addWidget(reset);
    }
}

void VideoToolbar::toggleCamPanel(bool open)
{
    if (!open) {
        collapseCamRows();
        for (const CamRow& row : m_camRows)
            if (row.floatBox)
                row.floatBox->hide();
        if (m_camPanel)
            m_camPanel->hide();
        if (qApp)
            qApp->removeEventFilter(this);
        return;
    }
    ensureCamPanel();
    placeCamPanel();
    m_camPanel->show();
    m_camPanel->raise();
    if (qApp)
        qApp->installEventFilter(this);
}

void VideoToolbar::openCameraPanel(bool open, int expandRow)
{
    if (!m_camBtn)
        return;
    m_camBtn->setChecked(open);   // toggled() runs toggleCamPanel
    if (open && expandRow >= 0 && expandRow < m_camRows.size())
        m_camRows[expandRow].rowBtn->setChecked(true);
}

void VideoToolbar::collapseCamRows(QPushButton* except)
{
    for (const CamRow& row : m_camRows) {
        if (row.rowBtn && row.rowBtn != except && row.rowBtn->isChecked())
            row.rowBtn->setChecked(false);   // its toggle hides the slider
    }
}

void VideoToolbar::rebuildCamRows(const QVector<CameraControl>& list)
{
    // Drop the old buttons (the tail reset chip stays) and floaters.
    while (m_camRowLay->count() > 1) {
        QLayoutItem* it = m_camRowLay->takeAt(0);
        if (QWidget* w = it->widget())
            w->deleteLater();
        delete it;
    }
    for (const CamRow& row : m_camRows)
        if (row.floatBox)
            row.floatBox->deleteLater();
    m_camRows.clear();

    QWidget* frame = window();
    for (const CameraControl& c : list) {
        // [icon] — one small button per control, icon only (the name
        // lives in the tooltip; the strip must stay short).
        auto* btn = new QPushButton(m_camPanel);
        btn->setCheckable(true);
        btn->setIcon(iconFor(camIconKind(c.name)));
        btn->setIconSize(QSize(14, 14));
        btn->setFixedSize(24, 20);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setEnabled(c.enabled);
        btn->setToolTip(QStringLiteral("%1: %2…%3, step %4")
                            .arg(c.name).arg(c.minimum).arg(c.maximum)
                            .arg(qMax(1, c.step)));
        btn->setStyleSheet(QString(
            "QPushButton { background: %1; border: 1px solid %2; border-radius: 3px; }"
            "QPushButton:checked { background: %3; border-color: %4; }"
            "QPushButton:disabled { border-color: %2; }"
            "QPushButton:hover:enabled { border-color: %5; }")
            .arg(Theme::Panel.name(), Theme::Border.name(),
                 Theme::Panel2.name(), Theme::Accent.name(),
                 Theme::Border.lighter(170).name()));

        // The floating slider: live value over a bare vertical track,
        // a CHILD OF THE FRAME so it stands over the picture.
        auto* box = new QWidget(frame);
        box->setObjectName(QStringLiteral("evisionCamFloat"));
        box->setCursor(Qt::ArrowCursor);
        box->setStyleSheet(QString(
            "QWidget#evisionCamFloat { background: %1; "
            "border: 1px solid %2; border-radius: 4px; }"
            "QLabel { background: transparent; border: none; }")
            .arg(Theme::Panel.name(), Theme::Border.name()));
        auto* fshadow = new QGraphicsDropShadowEffect(box);
        fshadow->setBlurRadius(14);
        fshadow->setOffset(0, 2);
        fshadow->setColor(QColor(0, 0, 0, 140));
        box->setGraphicsEffect(fshadow);
        auto* fv = new QVBoxLayout(box);
        fv->setContentsMargins(2, 5, 2, 5);
        fv->setSpacing(3);
        auto* readout = new QLabel(QString::number(c.value), box);
        readout->setAlignment(Qt::AlignCenter);
        readout->setFont(Theme::dataFont(8));
        readout->setStyleSheet(QString("color: %1; background: transparent;")
                                   .arg(Theme::Accent.name()));
        auto* slider = new QSlider(Qt::Vertical, box);
        slider->setRange(c.minimum, c.maximum);
        slider->setSingleStep(qMax(1, c.step));
        slider->setPageStep(qMax(1, (c.maximum - c.minimum) / 10));
        slider->setValue(c.value);
        slider->setEnabled(c.enabled);
        slider->setCursor(Qt::PointingHandCursor);
        slider->setFixedSize(16, 96);
        slider->setStyleSheet(QString(
            "QSlider::groove:vertical { width: 3px; background: %1; "
            "border-radius: 1px; }"
            "QSlider::sub-page:vertical { background: %1; border-radius: 1px; }"
            "QSlider::add-page:vertical { background: %2; border-radius: 1px; }"
            "QSlider::handle:vertical { width: 9px; height: 9px; "
            "margin: 0 -4px; border-radius: 5px; background: %3; "
            "border: 1px solid %2; }"
            "QSlider::handle:vertical:hover { background: %2; }"
            "QSlider::handle:vertical:disabled { background: %4; "
            "border-color: %4; }")
            .arg(Theme::Panel2.name(), Theme::Accent.name(),
                 Theme::Text.name(), Theme::TextDim.name()));
        fv->addWidget(readout);
        fv->addWidget(slider, 0, Qt::AlignHCenter);
        box->adjustSize();
        box->hide();

        const int id = c.id;
        connect(btn, &QPushButton::toggled, this, [this, box, btn](bool open) {
            if (open)
                collapseCamRows(btn);   // one open slider at a time
            box->setVisible(open);
            if (open && m_camPanel && m_camPanel->isVisible())
                placeCamFloaters();
        });
        connect(slider, &QSlider::valueChanged, this,
                [this, id, readout](int v) {
            readout->setText(QString::number(v));
            emit cameraControlChanged(id, v);
        });

        m_camRowLay->insertWidget(m_camRowLay->count() - 1, btn);
        m_camRows.append(CamRow{c.id, c.defaultValue, btn, box,
                                 slider, readout});
    }
}

void VideoToolbar::setCameraControls(const QVector<CameraControl>& list)
{
    // Rebuild only when the CONTROL SET changes: a value-only poll must
    // never destroy the widget the user is dragging.
    QString key;
    for (const CameraControl& c : list) {
        key += QStringLiteral("%1|%2|%3|%4|%5|%6;")
                   .arg(c.id).arg(c.name).arg(c.minimum).arg(c.maximum)
                   .arg(c.step).arg(c.defaultValue);
    }
    if (key != m_camKey) {
        m_camKey = key;
        ensureCamPanel();
        rebuildCamRows(list);
        // Rebuilding must not pop the panel open by itself.
        if (!m_camBtn->isChecked())
            m_camPanel->hide();
    }
    // Value/enabled sync (skips the slider being dragged).
    int i = 0;
    for (const CameraControl& c : list) {
        if (i < m_camRows.size()) {
            CamRow& row = m_camRows[i];
            if (row.id == c.id) {
                if (!row.slider->isSliderDown() &&
                    row.slider->value() != c.value) {
                    QSignalBlocker block(row.slider);
                    row.slider->setValue(c.value);
                }
                const QString text = QString::number(row.slider->value());
                row.sliderValue->setText(text);
                row.slider->setEnabled(c.enabled);
                row.rowBtn->setEnabled(c.enabled);
                row.defaultValue = c.defaultValue;
            }
        }
        ++i;
    }
    if (m_camBtn)
        m_camBtn->setEnabled(m_streamOn && !list.isEmpty());
    if (list.isEmpty())
        closePopupPanels();
    else if (m_camPanel && m_camPanel->isVisible())
        placeCamPanel();
}

void VideoToolbar::placeCamPanel()
{
    QWidget* frame = window();
    if (!m_camPanel || !frame || !m_camBtn)
        return;
    // The strip sizes to its buttons (short), capped to the frame width.
    m_camPanel->layout()->invalidate();
    m_camPanel->layout()->activate();
    const QSize want = m_camPanel->layout()->sizeHint();
    const int w = qMin(want.width(), qMax(80, frame->width() - 12));
    m_camPanel->resize(w, want.height());
    // Centered over the [sliders] button and standing DIRECTLY above its
    // band (the toolbar is nested in the desk, so "bottom of window()" is
    // the main frame's bottom, not the video window's).
    const QPoint o = m_camBtn->mapTo(frame, QPoint(0, 0));
    const int x = qBound(6, o.x() + (m_camBtn->width() - w) / 2,
                         qMax(6, frame->width() - w - 6));
    const int y = qMax(6, o.y() - m_camPanel->height() - 6);
    m_camPanel->move(x, y);
    placeCamFloaters();
}

void VideoToolbar::placeCamFloaters()
{
    QWidget* frame = window();
    if (!frame || !m_camPanel)
        return;
    // Every open control slider floats directly above the strip, centered
    // on its button (clamped inside the frame).
    for (const CamRow& row : m_camRows) {
        if (!row.floatBox || !row.rowBtn || row.floatBox->isHidden())
            continue;
        const QPoint o = row.rowBtn->mapTo(frame, QPoint(0, 0));
        const int x = qBound(6, o.x() + (row.rowBtn->width() - row.floatBox->width()) / 2,
                             qMax(6, frame->width() - row.floatBox->width() - 6));
        const int y = qMax(6, m_camPanel->y() - row.floatBox->height() - 6);
        row.floatBox->move(x, y);
        row.floatBox->raise();
    }
}

bool VideoToolbar::eventFilter(QObject* obj, QEvent* e)
{
    // The band + its children: the frame's chrome ring comes FIRST
    // (it lies inside the full-bleed band), the controls claim only
    // what is outside it.
    if (auto* w = qobject_cast<QWidget*>(obj))
        if (w == this || isAncestorOf(w))
            if (chromeFilter(w, e))
                return true;
    if (m_camPanel && m_camPanel->isVisible()) {
        if (e->type() == QEvent::KeyPress) {
            auto* ke = static_cast<QKeyEvent*>(e);
            if (ke->key() == Qt::Key_Escape) {
                m_camBtn->setChecked(false);   // toggled(false) closes it
                return true;
            }
        } else if (e->type() == QEvent::MouseButtonPress) {
            QWidget* w = QApplication::widgetAt(QCursor::pos());
            bool inside = w && (w == m_camPanel || m_camPanel->isAncestorOf(w) ||
                                w == m_camBtn || m_camBtn->isAncestorOf(w));
            for (const CamRow& row : m_camRows) {
                if (inside)
                    break;
                if (row.floatBox && !row.floatBox->isHidden())
                    inside = w && (w == row.floatBox ||
                                   row.floatBox->isAncestorOf(w));
            }
            if (!inside)
                m_camBtn->setChecked(false);
        } else if (e->type() == QEvent::ApplicationDeactivate) {
            m_camBtn->setChecked(false);
        }
    }
    return QWidget::eventFilter(obj, e);
}

bool VideoToolbar::chromeFilter(QWidget* w, QEvent* e)
{
    // Hover arrives as MouseMove only when the widget has tracking
    // (the band itself); buttons/sliders deliver HoverMove (WA_Hover)
    // or a bare Enter. All of them re-evaluate the cursor.
    const QEvent::Type t = e->type();
    if (t != QEvent::MouseButtonPress && t != QEvent::MouseMove
        && t != QEvent::MouseButtonRelease && t != QEvent::Enter
        && t != QEvent::HoverEnter && t != QEvent::HoverMove)
        return false;
    WorkspaceWindow* fr = hostFrame(this);
    if (!fr)
        return false;                 // standalone band: no chrome to claim

    QPoint p;
    Qt::MouseButton button = Qt::NoButton;
    Qt::MouseButtons buttons = Qt::NoButton;
    if (t == QEvent::Enter) {
        p = w->mapTo(fr, static_cast<QEnterEvent*>(e)->position().toPoint());
    } else if (t == QEvent::HoverEnter || t == QEvent::HoverMove) {
        p = w->mapTo(fr, static_cast<QHoverEvent*>(e)->position().toPoint());
    } else {
        auto* me = static_cast<QMouseEvent*>(e);
        p = w->mapTo(fr, me->position().toPoint());
        button = me->button();
        buttons = me->buttons();
    }

    switch (t) {
    case QEvent::MouseButtonPress:
        // Only the ring / close-chip corner is the frame's: a press on
        // the band controls stays theirs (pause, sliders, combo, …).
        if (button != Qt::LeftButton || !fr->isChromePoint(p))
            return false;
        m_chromePress = true;
        fr->forwardChromePress(p);
        return true;
    case QEvent::MouseMove:
        if (m_chromePress) {          // continue the forwarded drag/resize
            fr->forwardChromeMove(p, buttons);
            return true;
        }
        break;
    case QEvent::MouseButtonRelease:
        if (!m_chromePress)
            return false;
        m_chromePress = false;
        fr->forwardChromeRelease(p);
        return true;
    default:
        break;
    }
    // Hover: mirror the frame's ring cursor onto the band (the band is
    // a visual child but the pointer is over the FRAME's ring pixels);
    // arrow everywhere else — the band is a control surface, not video.
    setCursor(fr->isChromePoint(p) ? fr->chromeCursorAt(p)
                                   : QCursor(Qt::ArrowCursor));
    return false;
}

void VideoToolbar::setSeekAvailable(bool on, qint64 durationMs)
{
    m_seekOn = on;
    m_seekRow->setVisible(on);
    setFixedHeight(on ? kTBH + kSeekH : kTBH);
    const int dur = int(qBound<qint64>(qint64(0), durationMs, qint64(0x7fffffff)));
    m_seek->setRange(0, on ? dur : 0);
    m_seekTime->setText(QStringLiteral("00:00 / %1").arg(timeText(dur)));
}

void VideoToolbar::setSeekPosition(qint64 positionMs)
{
    if (!m_seekOn)
        return;
    const int pos = int(qBound<qint64>(qint64(0), positionMs, qint64(m_seek->maximum())));
    if (!m_seek->isSliderDown())
        m_seek->setValue(pos);
    m_seekTime->setText(QStringLiteral("%1 / %2")
                            .arg(timeText(pos))
                            .arg(timeText(m_seek->maximum())));
}

bool VideoToolbar::loopEnabled() const
{
    return m_loop != nullptr && m_loop->isChecked();
}

void VideoToolbar::setLoopEnabled(bool on)
{
    if (m_loop == nullptr || m_loop->isChecked() == on)
        return;
    // Silent: the host is syncing the bands, not answering a click.
    const QSignalBlocker block(m_loop);
    m_loop->setChecked(on);
}

void VideoToolbar::setFps(int fps)
{
    m_fps->setText(QStringLiteral("FPS %1").arg(fps));
}

QString VideoToolbar::resolution() const
{
    return m_resCombo->currentData().toString();
}

void VideoToolbar::setResolution(const QString& spec)
{
    if (spec.isEmpty())
        return;
    QSignalBlocker block(m_resCombo);
    for (int i = 0; i < m_resCombo->count(); ++i) {
        if (m_resCombo->itemData(i).toString() == spec) {
            m_resCombo->setCurrentIndex(i);
            return;
        }
    }
    // A size outside the presets (the user typed it in the source panel):
    // show it as its own item so the band never lies about the stream.
    const int x = spec.indexOf(QLatin1Char('x'));
    const QString text = x > 0 ? spec.left(x) + QChar(0x00D7) + spec.mid(x + 1)
                               : spec;
    m_resCombo->addItem(text, spec);
    m_resCombo->setCurrentIndex(m_resCombo->count() - 1);
}

QIcon VideoToolbar::iconFor(const QString& kind)
{
    // Ink = the theme TEXT color: legible on both the button face
    // (Panel) and the checked face (Panel2). Painted at the band's own
    // device pixel ratio (the toolbar belongs to the shown main window,
    // so the ratio is available at wire time).
    return paintIcon(kind, Theme::Text, this->devicePixelRatioF());
}

void VideoToolbar::resizeEvent(QResizeEvent* e)
{
    QWidget::resizeEvent(e);
    // Narrow-width fallback: drop the least-essential items first so the
    // core [pause − fit + eye photo] row always fits.
    const int w = width();
    m_resCombo->setVisible(w >= 420);
    m_fps->setVisible(w >= 330);
    // A floating camera panel follows its button on resize.
    if (m_camPanel && m_camPanel->isVisible())
        placeCamPanel();
}

QPushButton* VideoToolbar::makeBtn(const QIcon& icon, const QString& tip, int w)
{
    auto* b = new QPushButton(this);
    b->setIcon(icon);
    b->setIconSize(QSize(14, 14));   // the painted face, no scaling
    b->setToolTip(tip);
    b->setFixedSize(w, 18);
    b->setStyleSheet(QString(
        "QPushButton { background: %1; border: 1px solid %2; border-radius: 3px; }"
        "QPushButton:checked { background: %3; border-color: %4; }"
        "QPushButton:disabled { border-color: %2; }"
        "QPushButton:hover:enabled { border-color: %5; }")
        .arg(Theme::Panel.name(), Theme::Border.name(),
             Theme::Panel2.name(), Theme::Accent.name(),
             Theme::Border.lighter(170).name()));
    return b;
}

} // namespace evision
