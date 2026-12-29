#include "shell/TitleBar.h"
#include "shell/AppIcon.h"
#include "shell/FramelessWindow.h"
#include "theme/Theme.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QMouseEvent>
#include <QScreen>
#include <QTime>
#include <QTimer>
#include <QWindow>   // startSystemMove: the only way a Wayland toplevel moves

namespace evision {

// --------------------------------------------------------------------- #
// Right-side system cluster (mockup #1):
//   [green dot] QCS6490 | 18.7 °C | 14:32:17
// Polls the SoC model once and the hottest thermal zone + wall clock
// once a second. Mouse-transparent so the bar drag still works.
// --------------------------------------------------------------------- #
class StatusCluster : public QWidget {
public:
    explicit StatusCluster(QWidget* parent) : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        m_name = detectSoc();
        auto* t = new QTimer(this);
        t->setInterval(1000);
        QObject::connect(t, &QTimer::timeout, this, [this] { refresh(); });
        t->start();
        refresh();
    }

    void setName(const QString& n)
    {
        if (n.isEmpty() || m_name == n)
            return;
        m_name = n;
        refresh();
    }

    static QString detectSoc()
    {
        // Radxa Dragon Q6A carries the Qualcomm QCS6490; the device-tree
        // model is the honest source, the chip name is what the header
        // shows.
        QFile f(QStringLiteral("/proc/device-tree/model"));
        if (f.open(QIODevice::ReadOnly)) {
            const QString model =
                QString::fromUtf8(f.readAll()).trimmed();
            if (!model.isEmpty()) {
                if (model.contains(QLatin1String("QCS6490"),
                                   Qt::CaseInsensitive)
                    || model.contains(QLatin1String("Dragon"),
                                      Qt::CaseInsensitive))
                    return QStringLiteral("QCS6490");
                return model.section(QLatin1Char(','), 0, 0);
            }
        }
        return QStringLiteral("QCS6490");
    }

    static double maxTempC()
    {
        double mx = -1000.0;
        const QDir dir(QStringLiteral("/sys/class/thermal"));
        for (const QString& z : dir.entryList({QStringLiteral("thermal_zone*")},
                                              QDir::Dirs)) {
            QFile f(dir.filePath(z) + QStringLiteral("/temp"));
            if (!f.open(QIODevice::ReadOnly))
                continue;
            bool ok = false;
            const double v =
                f.readAll().trimmed().toDouble(&ok) / 1000.0;
            if (ok && v > -100.0 && v < 150.0)
                mx = qMax(mx, v);
        }
        return mx > -1000.0 ? mx : -1.0;
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QFont f = Theme::uiFont(8);
        p.setFont(f);
        const QFontMetrics fm(f);
        const QString sep = QStringLiteral("  |  ");
        const QString temp = m_temp >= 0.0
                                 ? QString::number(m_temp, 'f', 1)
                                       + QStringLiteral(" °C")
                                 : QStringLiteral("—");
        const int dotW = 12;
        const int y = (height() - fm.height()) / 2;
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(Theme::Person));
        p.drawEllipse(QPointF(5, height() / 2.0), 3.2, 3.2);
        int x = dotW;
        p.setPen(QColor(Theme::Text));
        p.drawText(x, y + fm.ascent(), m_name);
        x += fm.horizontalAdvance(m_name);
        p.setPen(QColor(Theme::Border.lighter(130)));
        p.drawText(x, y + fm.ascent(), sep);
        x += fm.horizontalAdvance(sep);
        p.setPen(QColor(Theme::Text));
        p.drawText(x, y + fm.ascent(), temp);
        x += fm.horizontalAdvance(temp);
        p.setPen(QColor(Theme::Border.lighter(130)));
        p.drawText(x, y + fm.ascent(), sep);
        x += fm.horizontalAdvance(sep);
        p.setPen(QColor(Theme::TextDim));
        p.drawText(x, y + fm.ascent(), m_time);
    }

private:
    void refresh()
    {
        m_temp = maxTempC();
        m_time = QTime::currentTime().toString(QStringLiteral("HH:mm:ss"));
        const QFontMetrics fm(Theme::uiFont(8));
        const QString sep = QStringLiteral("  |  ");
        const QString temp = m_temp >= 0.0
                                 ? QString::number(m_temp, 'f', 1)
                                       + QStringLiteral(" °C")
                                 : QStringLiteral("—");
        const int w = 12 + fm.horizontalAdvance(m_name)
                      + 2 * fm.horizontalAdvance(sep)
                      + fm.horizontalAdvance(temp)
                      + fm.horizontalAdvance(m_time) + 6;
        setFixedWidth(w);
        update();
    }

    QString m_name;
    QString m_time;
    double m_temp = -1.0;
};

// --------------------------------------------------------------------- #
// The window/interface MENU button: NOT the ☰ glyph (rendered as an
// unreliable dark smudge, barely visible) but a flat square button
// carrying THREE light horizontal stripes evenly spaced across its
// body. Painted by hand so the stripes are crisp on the dark HUD in
// both the base and the hover face; the press still emits clicked().
// --------------------------------------------------------------------- #
class MenuBarButton : public QPushButton {
public:
    explicit MenuBarButton(QWidget* parent) : QPushButton(parent)
    {
        setText(QString());   // no glyph — the painted stripes are the face
    }
protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(1, 1, -1, -1);
        const bool hov = underMouse();
        // Button body: the Border keyline + fill, Accent on hover —
        // the same visible-on-dark recipe as the sibling controls.
        p.setPen(QPen(QColor(Theme::Border.lighter(150).name()), 1));
        p.setBrush(QColor(hov ? Theme::Accent.name() : Theme::Border.name()));
        p.drawRoundedRect(r, 2.0, 2.0);
        // Three light stripes evenly across the body: equal gaps top,
        // between, and bottom.
        const int sw = qMax(6, int(width() * 0.6));
        const int x = (int(width()) - sw) / 2;
        const int bh = qMax(2, int(height() * 0.14));
        const int gap = (int(height()) - 3 * bh) / 4;
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(Theme::Text.name()));   // light stripes, both faces
        for (int i = 0; i < 3; ++i) {
            const int y = gap + i * (gap + bh) + 1;
            p.drawRoundedRect(QRectF(x, y, sw, bh), 1.0, 1.0);
        }
    }
};

// --------------------------------------------------------------------- #
// The min / max / close square: the buttons looked empty and black
// inside, with only tooltips showing what they mean (the FONT glyphs
// –, ⊞, × did not render on the dark face). Recipe: a
// LIGHTER-than-the-bar fill so the
// button reads as a control, plus a HAND-PAINTED symbol (font-independent,
// always visible): minus bar / framed square / diagonal cross. Hover:
// Accent face (Close: Alert, the danger affordance) with a dark glyph.
// --------------------------------------------------------------------- #
class SquareIconButton : public QPushButton {
public:
    SquareIconButton(const QString& glyph, const QString& tip, QWidget* parent)
        : QPushButton(parent)
    {
        setText(QString());   // no font glyph — the painted symbol is the face
        setToolTip(tip);
        // Call sites pass ONE explicit QChar code point (see
        // TitleBar::rebuildButtons). Do not parse UTF-8 byte escapes: the
        // previous "\xe2\x96\x96" became three separate code units, so every
        // button fell through to the headerless icon and Close lost its red
        // hover (visible as dots/lines in the title bar).
        const QChar g = glyph.isEmpty() ? QChar() : glyph.at(0);
        if (g == QChar(0x00D7)) {          // × close
            m_icon = 2;
            m_hover = Theme::Alert;
        } else if (g == QChar(0x2013))     // – minimize
            m_icon = 0;
        else if (g == QChar(0x25A0))       // ■ maximize
            m_icon = 1;
        else                               // ▤ headerless
            m_icon = 3;
        if (m_icon != 2)
            m_hover = Theme::Accent;
    }
protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(1, 1, -1, -1);
        const bool hov = underMouse();
        // Base face = Border.lighter(170): visibly LIGHTER than the bar's
        // own Border fill — the buttons must not read as empty dark wells.
        p.setPen(QPen(QColor(Theme::Border.lighter(210).name()), 1));
        p.setBrush(QColor(hov ? m_hover.name() : Theme::Border.lighter(170).name()));
        p.drawRoundedRect(r, 2.0, 2.0);
        const int s = qMax(4, qMin(int(r.width()), int(r.height())) * 6 / 10);
        const QPointF c = r.center();
        QPen gp(QColor(hov ? Theme::Bg.name() : Theme::Text.name()),
                qMax(1.4, s / 5.0));
        gp.setCapStyle(Qt::RoundCap);
        p.setPen(gp);
        switch (m_icon) {
        case 0:   // minimize
            p.drawLine(QPointF(c.x() - s / 2, c.y()), QPointF(c.x() + s / 2, c.y()));
            break;
        case 1:   // maximize
            p.setBrush(Qt::NoBrush);
            p.drawRect(QRectF(c.x() - s / 2, c.y() - s / 2, s, s));
            break;
        case 2:   // close
            p.drawLine(QPointF(c.x() - s / 2, c.y() - s / 2),
                       QPointF(c.x() + s / 2, c.y() + s / 2));
            p.drawLine(QPointF(c.x() + s / 2, c.y() - s / 2),
                       QPointF(c.x() - s / 2, c.y() + s / 2));
            break;
        case 3:   // headerless (top bar)
            p.drawLine(QPointF(c.x() - s / 2, c.y() - s / 2),
                       QPointF(c.x() + s / 2, c.y() - s / 2));
            break;
        }
    }
private:
    int m_icon = 0;
    QColor m_hover;
};

TitleBar::TitleBar(const QString& title, QWidget* parent)
    : TitleBar(title, static_cast<unsigned>(Btn::None), parent) {}

TitleBar::TitleBar(const QString& title, unsigned buttons, QWidget* parent)
    : QWidget(parent)
    , m_title(title)
    , m_buttons(buttons)
{
    // Distinct strip color so the title reads against the window body.
    setAutoFillBackground(true);
    // Hover moves must reach mouseMoveEvent without a button held: the
    // move cursor is the bar's only affordance that it drags the
    // window.
    setMouseTracking(true);

    auto* lay = new QHBoxLayout(this);
    lay->setContentsMargins(8, 0, 4, 0);
    lay->setSpacing(4);

    // Painted application mark (mockup #1), ahead of
    // the title; the leading menu button is inserted at index 0 later.
    m_logo = new QLabel(this);
    m_logo->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_logo->setPixmap(appIconPixmap(16));
    lay->addWidget(m_logo);

    m_label = new QLabel(m_title, this);
    m_label->setStyleSheet(QString("color: %1; background: transparent;").arg(Theme::Text.name()));
    // The label must not swallow the drag: without this a press on the
    // title TEXT did nothing (childAt() found the label and refused to
    // start a window move); only the empty part of the bar worked.
    m_label->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    lay->addWidget(m_label);

    // Build stamp tail, right after the title. Smaller
    // than the title font so it never competes with the version number;
    // mouse-transparent like the title so the bar drag still works. The
    // margin-left is the visual gap to the version text.
    m_suffix = new QLabel(this);
    m_suffix->setStyleSheet(
        QStringLiteral("color: %1; background: transparent; margin-left: 6px;")
            .arg(Theme::TextDim.name()));
    m_suffix->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_suffix->setVisible(false);
    lay->addWidget(m_suffix);

    lay->addStretch(1);

    // System cluster: created hidden — the demo's
    // main bar switches it on; sub-window strips leave it off.
    m_status = new StatusCluster(this);
    m_status->setVisible(false);
    lay->addWidget(m_status);

    setBarHeight(22);           // default; sub-windows call it with ~10
}

// Thin-strip variant (sub-windows): the bar is ~1/3 of the default height,
// buttons shrink to fit, and the strip keeps its distinct fill.
void TitleBar::setBarHeight(int px)
{
    m_height = qBound(8, px, 40);
    setFixedHeight(m_height);
    if (m_label)
        m_label->setFont(Theme::uiFont(qMax(5, m_height / 3)));
    if (m_suffix)
        // One step SMALLER than the title font.
        m_suffix->setFont(Theme::uiFont(qMax(4, m_height / 3 - 1)));
    if (m_logo)
        m_logo->setPixmap(appIconPixmap(qMax(10, m_height - 6)));
    setStyleSheet(QString("background: %1; border-bottom: 1px solid %2;")
                      .arg(Theme::Border.name())
                      .arg(Theme::Accent.name()));
    rebuildButtons();
}

// A small, clearly visible square button (painted face + hand-painted
// symbol so the control reads against the dark HUD): the
// base fill is Border.lighter(170) — visibly lighter than the bar's
// own Border fill, the symbol is drawn (never font-dependent), hover =
// Accent face (Close = Alert).
QPushButton* TitleBar::makeSquareButton(const QString& glyph, const QString& tip)
{
    auto* b = new SquareIconButton(glyph, tip, this);
    // Fit the bar height: 18px buttons at 22px bars, ~6px at the thin 10px strip.
    b->setFixedSize(16, qMax(6, m_height - 4));
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

void TitleBar::rebuildButtons()
{
    for (QPushButton* b : {m_state, m_min, m_max, m_close, m_hdr, m_menu})
        if (b) b->deleteLater();
    m_state = m_min = m_max = m_close = m_hdr = m_menu = nullptr;

    auto* lay = qobject_cast<QHBoxLayout*>(layout());
    if (!lay)
        return;

    if (m_buttons & unsigned(Btn::State)) {
        // Labeled button, not a 16px glyph square (the small square
        // read as a dark blob, not a Freeze button). Text shows the
        // NEXT action: "Lock" while the desk is live, "Unlock" while
        // locked (renamed from Freeze/Unfreeze, with a SMALLER, calmer
        // face — the solid accent fill was too loud).
        m_state = new QPushButton(this);
        m_state->setToolTip(QStringLiteral("Desk lock: pins ALL windows' layout"));
        const int h = qMax(6, m_height - 4);
        m_state->setFixedSize(58, h);
        m_state->setCursor(Qt::PointingHandCursor);
        QObject::connect(m_state, &QPushButton::clicked, this, [this] {
            if (m_deskMode) {
                // Desk lock: mirror on the button only — the main
                // window's move/resize/maximize are NOT affected.
                m_deskLocked = !m_deskLocked;
                applyStateUi();
                emit stateToggled(!m_deskLocked);   // "unpinned" = desk live
            } else {
                m_unpinned = !m_unpinned;
                applyStateUi();
                emit stateToggled(m_unpinned);
            }
        });
        lay->addWidget(m_state);
    }
    if (m_buttons & unsigned(Btn::Minimize)) {
        m_min = makeSquareButton(QString(QChar(0x2013)), QStringLiteral("Minimize"));
        QObject::connect(m_min, &QPushButton::clicked, this, &TitleBar::minimizeRequested);
        lay->addWidget(m_min);
    }
    if (m_buttons & unsigned(Btn::Maximize)) {
        m_max = makeSquareButton(QString(QChar(0x25A0)), QStringLiteral("Maximize / restore"));
        QObject::connect(m_max, &QPushButton::clicked, this, &TitleBar::maximizeRequested);
        lay->addWidget(m_max);
    }
    if (m_buttons & unsigned(Btn::Close)) {
        m_close = makeSquareButton(QString(QChar(0x00D7)), QStringLiteral("Close"));
        // Face and hover already painted by SquareIconButton (Alert on
        // hover = the danger affordance, unchanged).
        QObject::connect(m_close, &QPushButton::clicked, this, &TitleBar::closeRequested);
        lay->addWidget(m_close);
    }
    if (m_buttons & unsigned(Btn::Headerless)) {
        m_hdr = makeSquareButton(QString(QChar(0x25A4)),
                                 QStringLiteral("Hide header (demo mode)"));
        QObject::connect(m_hdr, &QPushButton::clicked, this, [this] {
            setHeaderless(!m_headerless);
        });
        lay->addWidget(m_hdr);
    }
    if (m_buttons & unsigned(Btn::Menu)) {
        // LEADING LEFT of the header (the earlier top-right position
        // was dropped): the FIRST control, inserted before the title
        // label, so it reads as the menu entry point. Three evenly
        // spaced light stripes, NOT the ☰ glyph that rendered as a dark
        // smudge (barely visible, with no label or icon).
        m_menu = new MenuBarButton(this);
        m_menu->setObjectName(QStringLiteral("evisionMenuBtn"));
        m_menu->setToolTip(QStringLiteral("Windows: create/activate panels + interface settings"));
        m_menu->setCursor(Qt::PointingHandCursor);
        const int h = qMax(6, m_height - 4);
        m_menu->setFixedSize(16, h);
        QObject::connect(m_menu, &QPushButton::clicked, this, &TitleBar::menuRequested);
        lay->insertWidget(0, m_menu);   // leftmost, ahead of the title
    }

    applyStateUi();
    applyHeaderlessUi();
}

void TitleBar::setTitleSuffix(const QString& suffix)
{
    m_suffixText = suffix;
    if (!m_suffix)
        return;
    m_suffix->setText(suffix);
    m_suffix->setVisible(!suffix.isEmpty());
}

void TitleBar::setSystemStatusVisible(bool on)
{
    if (m_status)
        m_status->setVisible(on);
}

bool TitleBar::systemStatusVisible() const
{
    return m_status && m_status->isVisible();
}

void TitleBar::setSystemName(const QString& name)
{
    if (auto* sc = dynamic_cast<StatusCluster*>(m_status))
        sc->setName(name);
}

void TitleBar::setUnpinned(bool unpinned)
{
    m_unpinned = unpinned;
    applyStateUi();
}

void TitleBar::setHeaderless(bool on)
{
    if (m_headerless == on)
        return;
    m_headerless = on;
    applyHeaderlessUi();
    emit headerlessToggled(m_headerless);
}

void TitleBar::setDeskLocked(bool locked)
{
    // NOTE: the value may be equal but the MODE just switched (first
    // call in a desk-mode shell): the button must restyle from the
    // legacy branch to the desk branch even for a no-op value, else a
    // live start shows the stale legacy "Unfreeze" face (a screenshot
    // defect).
    if (m_deskLocked == locked && m_deskMode)
        return;
    m_deskMode = true;
    m_deskLocked = locked;
    applyStateUi();
}

void TitleBar::applyStateUi()
{
    if (!m_state)
        return;
    const QString fs = QString("font-size: %1px;").arg(qMax(8, m_height - 11));

    if (m_deskMode) {
        // Desk lock mirror (named Lock/Unlock rather than
        // Freeze/Unfreeze, smaller and CALM — the old face was too
        // conspicuous).
        // Muted Panel2 face on both states, only the LABEL color marks
        // the state: locked (WORKING) shows the calm accent "Unlock",
        // live (layout editing) shows the plain text "Lock". The lock
        // only covers the SUB-WINDOWS: the main window stays active.
        const bool locked = m_deskLocked;
        m_state->setStyleSheet(
            QString("QPushButton { border: 1px solid %1; background: %2; color: %3; %4 border-radius: 2px; padding: 0px; }"
                    "QPushButton:hover { border-color: %5; color: %5; }")
                .arg(Theme::Border.name())
                .arg(Theme::Panel2.name())
                .arg(locked ? Theme::Accent.name() : Theme::Text.name())
                .arg(fs)
                .arg(Theme::Accent.name()));
        m_state->setText(locked ? QStringLiteral("Unlock")
                                : QStringLiteral("Lock"));
        m_state->setToolTip(locked
            ? QStringLiteral("Sub-windows are LOCKED in place (working). Press to unlock the layout. The MAIN window stays active")
            : QStringLiteral("Layout editing. Press to lock the sub-windows in place. The main window is unaffected"));
        return;
    }

    {
        // Legacy dock semantics (unpinned = float). Unpinned = the
        // yellow-green FrameActive highlight.
        const bool unpinned = m_unpinned;
        m_state->setStyleSheet(
            unpinned
            ? QString("QPushButton { border: 1px solid %1; background: %2; color: %3; %4 border-radius: 2px; padding: 0px; }"
                      "QPushButton:hover { background: %5; }")
                  .arg(Theme::FrameActive.name()).arg(Theme::FrameActive.name()).arg(Theme::Bg.name()).arg(fs).arg(Theme::FrameActive.lighter(120).name())
            : QString("QPushButton { border: 1px solid %1; background: %2; color: %3; %4 border-radius: 2px; padding: 0px; }"
                      "QPushButton:hover { background: %5; color: %1; }")
                  .arg(Theme::Border.name()).arg(Theme::Panel2.name()).arg(Theme::Text.name()).arg(fs).arg(Theme::Border.name()));
        m_state->setText(unpinned ? QStringLiteral("Freeze")
                                  : QStringLiteral("Unfreeze"));
        m_state->setToolTip(unpinned ? QStringLiteral("Desk live - press to freeze the layout")
                                     : QStringLiteral("Desk frozen - press to unfreeze"));
    }
}

void TitleBar::applyHeaderlessUi()
{
    if (!m_hdr)
        return;
    // Active (header hidden) = the same lime highlight as the freeze state.
    m_hdr->setStyleSheet(
        m_headerless
        ? QString("QPushButton { border: 1px solid %1; background: %2; color: %3; border-radius: 2px; }"
                  "QPushButton:hover { background: %4; }")
              .arg(Theme::FrameActive.name()).arg(Theme::FrameActive.name()).arg(Theme::Bg.name()).arg(Theme::FrameActive.lighter(120).name())
        : QString("QPushButton { border: 1px solid %1; background: %2; color: %3; border-radius: 2px; }"
                  "QPushButton:hover { background: %4; }")
              .arg(Theme::Border.name()).arg(Theme::Panel2.name()).arg(Theme::Text.name()).arg(Theme::Border.name()));
    m_hdr->setToolTip(m_headerless
                          ? QStringLiteral("Header hidden - press to restore")
                          : QStringLiteral("Hide header (demo mode)"));
}

QPoint TitleBar::menuButtonAnchor() const
{
    if (m_menu)
        return m_menu->mapToGlobal(QPoint(0, m_menu->height()));
    return mapToGlobal(QPoint(0, height()));
}

// childAt() reports EVERY visible child, including children Qt never
// delivers mouse events to (WA_TransparentForMouseEvents: the title
// label, the build stamp). The drag guard must apply the DISPATCHER's
// rule, not childAt()'s — otherwise a press on the title TEXT is
// refused and only the empty stretch of the bar moves the window
// (the main window can barely be moved).
QWidget* TitleBar::interactiveChildAt(const QPoint& p) const
{
    QWidget* child = childAt(p);
    while (child != nullptr
           && child->testAttribute(Qt::WA_TransparentForMouseEvents)) {
        // Transparent: events fall through to us, so nothing inside it
        // can own the press either. Walk one level down for future
        // nested transparent containers; none can be interactive.
        const QPoint rel = child->mapFrom(this, p);
        child = child->childAt(rel);
    }
    return child;
}

void TitleBar::updateDragCursor(const QPoint& p)
{
    // The bar must SHOW that it moves the window.
    // SizeAll over a draggable spot only — over one of the control
    // buttons their own PointingHand cursor must survive.
    const bool movable = wantsDrag() && interactiveChildAt(p) == nullptr;
    if (movable == m_dragCursor)
        return;
    m_dragCursor = movable;
    if (movable)
        setCursor(Qt::SizeAllCursor);
    else
        unsetCursor();
}

void TitleBar::mousePressEvent(QMouseEvent* e)
{
    if (e->button() == Qt::LeftButton && wantsDrag()) {
        if (interactiveChildAt(e->position().toPoint()) != nullptr) {
            m_dragging = false;
            return;
        }
        QWidget* top = window();
        // Dragging a MAXIMIZED window first restores it — its move
        // requests are ignored in that state (both X11 and Wayland).
        const bool wasMaximized = top->isMaximized();
        if (wasMaximized)
            top->showNormal();
        // Wayland-only: the compositor MUST move the toplevel — a Wayland
        // client cannot position itself, QWidget::move() is a no-op there
        // (the board's GUI runs as a Wayland client, libqwayland-generic;
        // the main window can barely be moved). Not used on xcb/windows:
        // there the manual drag
        // works and is needed on WM-less X servers (Xtigervnc on the VM),
        // where nobody handles _NET_WM_MOVERESIZE.
        if (QGuiApplication::platformName().startsWith(QLatin1String("wayland"))) {
            if (QWindow* wh = top->windowHandle()) {
                if (wh->startSystemMove()) {
                    m_dragging = false;
                    m_dragCursor = true;
                    setCursor(Qt::SizeAllCursor);
                    e->accept();
                    return;
                }
            }
        }
        // Fallback (offscreen/plugins that decline): manual drag, correct
        // on X11 and Windows.
        m_dragging = true;
        m_dragCursor = true;
        setCursor(Qt::SizeAllCursor);   // hold the move pointer through the drag
        m_pressGlobal = e->globalPosition().toPoint();
        m_startWinPos = top->pos();
        e->accept();
        return;
    }
    QWidget::mousePressEvent(e);
}

void TitleBar::mouseMoveEvent(QMouseEvent* e)
{
    if (m_dragging && wantsDrag()) {
        window()->move(m_startWinPos + (e->globalPosition().toPoint() - m_pressGlobal));
        if (auto* fw = qobject_cast<FramelessWindow*>(window()))
            fw->setDragGlow(true);
        e->accept();
        return;
    }
    updateDragCursor(e->position().toPoint());
    QWidget::mouseMoveEvent(e);
}

void TitleBar::mouseReleaseEvent(QMouseEvent* e)
{
    if (m_dragging) {
        m_dragging = false;
        if (auto* fw = qobject_cast<FramelessWindow*>(window()))
            fw->setDragGlow(false);
        updateDragCursor(e->position().toPoint());
    }
    QWidget::mouseReleaseEvent(e);
}

void TitleBar::leaveEvent(QEvent* e)
{
    // Pointer off the bar: drop the move pointer unless a drag holds it.
    if (!m_dragging && m_dragCursor) {
        m_dragCursor = false;
        unsetCursor();
    }
    QWidget::leaveEvent(e);
}

void TitleBar::mouseDoubleClickEvent(QMouseEvent* e)
{
    // Double-click ON A CONTROL is the button's business; only the
    // draggable body toggles maximize (same rule as the drag guard).
    if (e->button() == Qt::LeftButton
        && interactiveChildAt(e->position().toPoint()) == nullptr)
        emit maximizeRequested();
    QWidget::mouseDoubleClickEvent(e);
}

} // namespace evision
