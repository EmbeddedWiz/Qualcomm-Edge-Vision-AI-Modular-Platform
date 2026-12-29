#include "workspace/WorkspaceWindow.h"
#include "workspace/Workspace.h"
#include "workspace/CollapsibleContent.h"
#include "workspace/HeaderExtrasProvider.h"
#include "workspace/TraceAttachable.h"
#include "theme/Theme.h"
#include "video/VideoView.h"

#include <QApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QPushButton>
#include <QPixmap>
#include <QVBoxLayout>

namespace evision {

namespace {
// The bodyless close pictogram: a small SEMI-TRANSPARENT rounded square
// with a cross, drawn EXACTLY like the strip's close button. It is a
// child widget raised ABOVE the video content — the frame-painted
// version was covered by the opaque VideoView, so the button never
// appeared (z-order fix). Mouse-TRANSPARENT on purpose: the frame still
// owns
// the press/move in this zone; the widget is purely visual and the frame
// shows/hides + repositions it via syncCloseChip().
class CloseChipWidget : public QWidget
{
public:
    explicit CloseChipWidget(QWidget* parent) : QWidget(parent)
    {
        setObjectName(QStringLiteral("evisionCloseChip"));
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(0, 0, -1, -1);
        p.setOpacity(0.85);                                   // semi-transparent
        p.setBrush(Theme::Panel2);
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(r, 2.0, 2.0);                        // the square
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(Theme::Border, 1));
        p.drawRoundedRect(r, 2.0, 2.0);
        p.setOpacity(1.0);
        // The cross: TWO PAINTED 1.5 px diagonals, EXACTLY centered
        // (a font "×" sags on its baseline bearing — the cross sits
        // crooked and below the title/collapse level; the strip
        // buttons' thin-line glyph discipline).
        const qreal arm = qMin(rect().width(), rect().height()) * 0.30;
        const QPointF c = rect().center();
        p.setPen(QPen(Theme::Text, 1.5, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(c.x() - arm, c.y() - arm),
                   QPointF(c.x() + arm, c.y() + arm));
        p.drawLine(QPointF(c.x() + arm, c.y() - arm),
                   QPointF(c.x() - arm, c.y() + arm));
    }
};
} // namespace (CloseChipWidget)

// CHROME-INNER perimeter (the snap-flush "gap of
// several pixels" between adjacent windows): a parent paints UNDER its
// children, so the frame's own paintEvent can no longer draw the ring
// around full-bleed content. This mouse-TRANSPARENT overlay sits ABOVE
// the content (raised by the frame) and paints the 1 px keyline
// (bodyless frames, all four sides, uniform — the "only left/top
// highlighted" bevel bug stays dead) and the state ring over the
// outermost pixels: plain 1 px Border when FROZEN, 2 px FrameActive
// when live+active, 3 px while dragged/resized (bodyless frames cap
// at 1 px — minimally thin borders — the state
// reads on the COLOR, not the thickness). State reads come from the
// frame via the friendship
// declaration (RingOverlay is a pure visual child — no input of its
// own; the 8-zone resize ring is mouse geometry on the frame,
// unchanged).
class RingOverlay : public QWidget {
public:
    explicit RingOverlay(WorkspaceWindow* fr) : QWidget(fr)
    {
        setObjectName(QStringLiteral("evisionWsRing"));
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        auto* fr = static_cast<WorkspaceWindow*>(parentWidget());
        if (!fr)
            return;
        QPainter p(this);
        const bool frozen = !fr->isEditable();
        const bool liveActive = !frozen && fr->isActive();
        const bool dragging = fr->m_moving || fr->m_resizing != Qt::Edges{};
        if (fr->isBodyless()) {
            // Uniform 1 px keyline on ALL FOUR sides (pixel 0), painted
            // before the state ring so the ring wins where it overlaps.
            const QColor key = Theme::Border.lighter(170);
            p.fillRect(QRect(0, 0, width() - 1, 1), key);        // top
            p.fillRect(QRect(0, 0, 1, height() - 1), key);       // left
            p.fillRect(QRect(0, height() - 1, width() - 1, 1), key);    // bottom
            p.fillRect(QRect(width() - 1, 0, 1, height() - 1), key);    // right
        }
        const QColor border = liveActive ? Theme::FrameActive : Theme::Border;
        int bw = !frozen ? (dragging ? 3 : (fr->isActive() ? 2 : 1)) : 1;
        if (fr->isBodyless())
            bw = 1;   // minimally thin borders:
                      // the bodyless content owns its pixels, the ring
                      // is the 1 px keyline — the STATE color (FrameActive
                      // bright vs Border) carries the live/active read.
        p.setPen(QPen(border, bw));
        p.drawRect(0, 0, width() - 1, height() - 1);
    }
};

WorkspaceWindow::WorkspaceWindow(Workspace* ws, const QString& id,
                                 const QString& typeTitle, QWidget* content)
    : QWidget(ws)
    , m_ws(ws)
    , m_id(id)
    , m_content(content)
{
    setObjectName(QStringLiteral("evisionWsFrame"));
    setMinimumSize(kMinW, kMinH);
    // Hover cursor feedback (reticle on the video body, size cursors on
    // the 8-zone rings) requires mouseMoveEvents even without a button
    // pressed — the rings are only 6 px wide and a cursor change at the
    // very edge is otherwise invisible.
    setMouseTracking(true);

    auto* lay = new QVBoxLayout(this);
    // CHROME-INNER: ZERO margins — the content (strip /
    // video body / toolbar) is full-bleed to the frame edge, so two
    // snapped-flush windows butt up pixel to pixel with no desk-colored
    // seam. The 2 px / 3 px clear band is gone; the full-perimeter
    // selection outline (a contour around the whole window perimeter,
    // header included) is painted by the m_ring
    // OVERLAY above the content instead of in a band no child covers.
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    // ---- title strip (26 px band, visually distinct from the body) ----
    // No left-edge activity tab anymore (the bright bar left of the
    // title in the header is gone): the
    // "selected" read is the perimeter ring itself, bright when active.
    m_strip = new QWidget(this);
    m_strip->setObjectName(QStringLiteral("wsStrip"));
    m_strip->setFixedHeight(m_stripH);
    // The strip is mouse-TRANSPARENT (its buttons stay opaque): a plain
    // child QWidget eats press/move events, so the frame goes blind over
    // the 26 px band — the cursor sticks at the last ring/strip value and
    // the top corner rings can't be grabbed (in the working area the
    // cursor strayed to a move cursor). The
    // frame now owns the band: strip drag (live) / plain arrow (frozen).
    m_strip->setAttribute(Qt::WA_TransparentForMouseEvents, true);

    auto* sl = new QHBoxLayout(m_strip);
    // Right side reserved for the min/close buttons (2 x 20 + 5 gap +
    // 6 outer) — the buttons themselves are FRAME children, not in this
    // layout: see below.
    sl->setContentsMargins(6, 0, 6 + 2 * kBtnPx + 5, 0);
    sl->setSpacing(5);

    m_title = new QLabel(typeTitle, m_strip);
    m_title->setFont(Theme::uiFont(9));

    // QChar literals, not glyph text: thinLineIcon compares via
    // QChar(0x2013); a QLatin1String dash decodes its UTF-8 bytes as
    // Latin-1 (3 chars U+00E2 U+0080 U+0093) and never matched the
    // QStringLiteral U+2013, so the collapse button drew an ×.
    m_collapse = makeButton(QString(QChar(0x2013)), QStringLiteral("Collapse / restore"));
    m_close = makeButton(QString(QChar(0x00D7)), QStringLiteral("Close window"), true);
    m_collapse->setObjectName(QStringLiteral("wsBtnCollapse"));
    m_close->setObjectName(QStringLiteral("wsBtnClose"));

    QObject::connect(m_collapse, &QPushButton::clicked, this, [this] {
        setCollapsed(!m_collapsed);
    });
    QObject::connect(m_close, &QPushButton::clicked, this, [this] {
        emit closeRequested();
    });

    sl->addWidget(m_title);
    sl->addStretch(1);
    // THE BUTTONS ARE DELIBERATELY NOT IN THE STRIP LAYOUT:
    // the strip is mouse-TRANSPARENT so the frame owns the 26 px band,
    // and Qt's hit test skips a mouse-transparent widget AND ITS ENTIRE
    // SUBTREE — buttons parented into the strip are unreachable for
    // native clicks: the press lands on the frame, which only starts a
    // strip-drag that ends in nothing (the cursor shows an arrow but
    // the buttons cannot be pressed). Frame-parented
    // they sit in the band via layoutStripButtons() and receive real
    // press/release/hover events (QSS :hover + tooltips work too).
    lay->addWidget(m_strip);
    layoutStripButtons();

    // ---- content (independent of the frame: any widget / renderer) ----
    if (m_content) {
        m_content->setParent(this);
        lay->addWidget(m_content);
        // LIVE desk: the content is mouse-TRANSPARENT — the frame owns the
        // whole body (press/move/8-zone resize + a deterministic cursor;
        // the 6 px edge rings are grabbable where the child used to
        // cover them — the bottom-edge height resize works). FROZEN desk:
        // the content is the WORKING surface and stays mouse-opaque
        // (interactive panels; the video body carries the reticle via
        // the bodyless variant). setEditable() toggles the attribute;
        // a host EXPLICIT override (the log consoles:
        // setContentMouseTransparent(false)) always wins.
        m_contentTransparent = m_editable;
        m_content->setAttribute(
            Qt::WA_TransparentForMouseEvents, m_contentTransparent);
        // UNIFIED HEADER: a content that exposes its
        // action row (chips / dropdown / Clear / Apply) gets that row
        // moved into the 26 px band automatically — no per-window header
        // code, new window types inherit the behaviour.
        if (auto* hp = dynamic_cast<HeaderExtrasProvider*>(m_content))
            setHeaderExtras(hp->headerExtras());
    }

    // The bottom control band of a video (bodyless) window: a 24 px
    // VideoToolbar in the frame's vertical
    // layout, BELOW the content. It is a plain layout child — the image
    // area (content) shrinks by exactly kTBH, so the band NEVER covers
    // the picture; it sits inside the 2 px bodyless inset, so the
    // 1-2 px keyline/state ring in pixels 0..1 is untouched. Hidden on
    // headered frames (setBodyless toggles it). The framework exposes
    // it via videoToolbar() and does NOT wire its signals — that is the
    // host's job (the library stays host-agnostic).
    m_toolbar = new VideoToolbar(this);
    m_toolbar->hide();
    lay->addWidget(m_toolbar);

    // The bodyless close pictogram (z-order overlay above the content).
    // Created for every frame; syncCloseChip() keeps it hidden unless the
    // frame is bodyless + CONFIG desk + corner hovered.
    m_closeChip = new CloseChipWidget(this);
    m_closeChip->hide();

    // The perimeter ring/keyline overlay (chrome-inner): created LAST so
    // it stacks above the content, raised again on every resize.
    m_ring = new RingOverlay(this);
    m_ring->setGeometry(rect());
    m_ring->raise();

    applyUi();
}

// The strip's –/× as PAINTED thin lines, not a font glyph: the text
// "–"/"×" renders as a blurred dot at 20 px (a dot instead of lines).
// Face 14, DPR-scaled, antialiased 1.5 px Theme::Text
// lines, RoundCap — thin but distinct on the 20x20 button.
QIcon thinLineIcon(const QString& glyph, qreal dpr)
{
    const int face = 14;
    const int p = qMax(face, int(qRound(face * dpr)));
    QPixmap pm(p, p);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter q(&pm);
    q.scale(p / face, p / face);
    q.setRenderHint(QPainter::Antialiasing);
    q.setPen(QPen(Theme::Text, 1.5, Qt::SolidLine, Qt::RoundCap));
    if (glyph == QString(QChar(0x2013))) {   // encoding-proof, see makeButton
        q.drawLine(QPointF(3.0, 7.0), QPointF(11.0, 7.0));
    } else {
        q.drawLine(QPointF(3.0, 3.0), QPointF(11.0, 11.0));
        q.drawLine(QPointF(11.0, 3.0), QPointF(3.0, 11.0));
    }
    return QIcon(pm);
}

QPushButton* WorkspaceWindow::makeButton(const QString& glyph, const QString& tip,
                                         bool danger)
{
    auto* b = new QPushButton(this);
    b->setIcon(thinLineIcon(glyph, qMax(1.0, devicePixelRatioF())));
    b->setIconSize(QSize(14, 14));
    b->setFixedSize(kBtnPx, kBtnPx);
    b->setToolTip(tip);
    // ARROW over the min/close buttons, not a hand / move cursor (an
    // arrow when the cursor is over these buttons; otherwise the window
    // cannot be closed during configuration). The arrow reads as
    // "clickable" to the user.
    b->setCursor(Qt::ArrowCursor);
    b->setFocusPolicy(Qt::NoFocus);
    const QString hover = danger ? Theme::Alert.name() : Theme::Accent.name();
    b->setStyleSheet(
        "QPushButton { border: 1px solid " + Theme::Border.name() +
        "; background: " + Theme::Panel2.name() + "; color: " + Theme::Text.name() +
        "; font-size: 11px; border-radius: 2px; }"
        "QPushButton:hover { background: " + hover +
        "; color: " + (danger ? QStringLiteral("white") : Theme::Bg.name()) + "; }");
    return b;
}

void WorkspaceWindow::applyUi()
{
    // Frozen frame (global lock on) = the window's WORKING/functional
    // state, not an error. The bright perimeter ring is a LIVE-desk-only
    // affordance (a bright frame only in the unfrozen, non-working mode,
    // for better window positioning) — paintEvent draws a plain 1 px
    // Border ring on the frozen desk.
    //
    // The strip is TRANSparent: the frame's paintEvent fills the 26 px
    // band itself (below the clear 3 px ring), so the selection contour
    // runs the ENTIRE perimeter INCLUDING the header — an opaque strip
    // widget painted on top of the frame is what used to swallow the
    // top/side ring lines (the frame appeared on only 3 sides, with no
    // line above the header at all).
    m_strip->setStyleSheet(
        QStringLiteral("QWidget#wsStrip { background: transparent; }"));
    m_title->setStyleSheet(
        QString("color: %1; background: transparent;")
            .arg(!m_editable || m_active ? Theme::Text.name()
                                         : Theme::TextDim.name()));

    // Collapse is a SPACE-SAVING window action: it works on BOTH desks
    // (Collapse also works in the frozen mode, reserving space only for
    // the header) — a frozen desk reserves only the header row, and the
    // window unfolds back to full width/height. The CLOSE button + the
    // bodyless close chip stay LIVE-only (a frozen frame's close would
    // edit the layout).
    m_collapse->setEnabled(true);
    m_close->setEnabled(m_editable);
    if (!m_editable)
        m_closeHover = false;
    syncCloseChip();   // a freeze hides the bodyless close chip

    update();   // repaint the frame body NOW: the fill colors (paintEvent)
                // do not follow the child style sheets on its own
    if (m_ring)
        m_ring->update();   // the ring color/width (frozen vs live-active)
                            // lives on the overlay, not the frame body
}

void WorkspaceWindow::setTitleText(const QString& text)
{
    if (m_title)
        m_title->setText(text);
}

void WorkspaceWindow::setHeaderHeight(int px)
{
    const int h = qBound(kStripH, px, 40);
    if (h == m_stripH)
        return;
    m_stripH = h;
    if (m_collapsed) {
        // The strip IS the whole collapsed window: resize it in place.
        setFixedHeight(m_stripH);
    } else if (m_strip) {
        m_strip->setFixedHeight(m_stripH);
    }
    layoutStripButtons();
    update();
}

// Per-frame trace connector. The forward is a no-op
// for contents that do not implement the seam, so every existing window
// type keeps working unchanged.
void WorkspaceWindow::setTraceMonitor(FrameTraceMonitor* monitor)
{
    m_trace = monitor;
    traceAttach(monitor);
}

void WorkspaceWindow::traceAttach(FrameTraceMonitor* monitor)
{
    if (auto* attachable = dynamic_cast<TraceAttachable*>(m_content))
        attachable->traceAttach(monitor);
}

void WorkspaceWindow::setActive(bool on)
{
    if (m_active == on)
        return;
    m_active = on;
    applyUi();
}

void WorkspaceWindow::setEditable(bool on)
{
    if (m_editable == on)
        return;
    m_editable = on;
    if (m_content) {
        // Headered frames: the content follows the desk state (LIVE
        // transparent, FROZEN opaque). Bodyless frames keep their own
        // policy: transparent by DEFAULT (the video drag body), or the
        // host's explicit opaque override (the interactive log
        // consoles) — it must NOT flip on a desk switch.
        if (!m_contentTransparentExplicit && !m_bodyless)
            m_contentTransparent = on;
        m_content->setAttribute(
            Qt::WA_TransparentForMouseEvents, m_contentTransparent);
    }
    applyUi();
    // The desk-state switch changes which moves reach the frame (the
    // frozen content goes opaque again), so re-pin the cursor at the
    // body center: a ring/strip cursor set before the switch must not
    // linger in the body (the working area always shows the plain
    // arrow).
    setCursor(hoverCursor(QPoint(width() / 2, height() / 2)));
}

void WorkspaceWindow::setBodyless(bool on)
{
    if (m_bodyless == on)
        return;
    m_bodyless = on;
    // Hidden widgets collapse in the layout: the body gains the strip's
    // 26 px. The content (e.g. VideoView) fills the whole body and would
    // EAT the mouse events, so in bodyless mode it goes transparent for
    // the mouse — the frame itself then owns the press-and-hold drag
    // zone and the 8-zone resize ring. Margins stay 0 on both variants
    // (chrome-inner): the ring overlay paints over the
    // content's outermost pixels, no clear band is reserved.
    // The strip and the min/close buttons (frame children) are hidden
    // for the bodyless variant — EXCEPT while collapsed, where the
    // folded band is the whole window and needs its chrome.
    syncStripVisibility();
    // The 24 px control band belongs to a video (bodyless) frame and
    // only when the frame has not switched it off (log consoles: a
    // bodyless NON-video frame shows no band). On a band-having frame
    // it always stays visible — in CONFIG too (always visible); the
    // desk-state gating is
    // on its CONTROLS, set by the host: videoToolbar()->
    // setStreamControlsEnabled(!locked) on Workspace::lockChanged.
    m_toolbar->setVisible(on && m_toolbarOn && !m_collapsed);
    // Default bodyless policy: TRANSPARENT content (the whole body is
    // the frame's drag zone — the video). A host's EXPLICIT override
    // (log consoles: opaque + chrome forwarding) wins.
    if (m_content) {
        if (!m_contentTransparentExplicit)
            m_contentTransparent = on;
        m_content->setAttribute(
            Qt::WA_TransparentForMouseEvents, m_contentTransparent);
    }
    update();
}

void WorkspaceWindow::setContentMouseTransparent(bool on)
{
    // EXPLICIT per-frame policy: it survives the desk-state switches
    // (setEditable must not flip a console back to transparent in
    // CONFIG, where its buttons must still be clickable).
    m_contentTransparent = on;
    m_contentTransparentExplicit = true;
    if (m_content)
        m_content->setAttribute(Qt::WA_TransparentForMouseEvents, on);
}

// ------------------------------------------------------------------ #
// Chrome forwarding: the opaque-console half of the content mouse
// policy. A full-bleed opaque content owns every body pixel, so the
// frame's chrome zones (close chip, press-and-hold body drag, 8-zone
// ring) run on SYNTHESIZED events routed here by the content's
// unclaimed mouse handlers. The synthesized event is fed through the
// frame's OWN handlers — all the chip/drag/zone/cursor logic runs
// exactly as if the press had landed on the frame; the frame never
// learns these were forwarded.
// ------------------------------------------------------------------ #
void WorkspaceWindow::forwardChromePress(const QPoint& p)
{
    // Qt6 constructor: (type, local, global, button, buttons, modifiers)
    // — no oldButtons argument; the frame's handlers only read the
    // button/buttons fields of these synthesized events.
    const QPoint g = mapToGlobal(p);
    QMouseEvent ev(QEvent::MouseButtonPress, QPointF(p), QPointF(g),
                   Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    mousePressEvent(&ev);
}

void WorkspaceWindow::forwardChromeMove(const QPoint& p, Qt::MouseButtons buttons)
{
    const QPoint g = mapToGlobal(p);
    QMouseEvent ev(QEvent::MouseMove, QPointF(p), QPointF(g),
                   Qt::NoButton, buttons, Qt::NoModifier);
    mouseMoveEvent(&ev);
}

void WorkspaceWindow::forwardChromeRelease(const QPoint& p)
{
    const QPoint g = mapToGlobal(p);
    QMouseEvent ev(QEvent::MouseButtonRelease, QPointF(p), QPointF(g),
                   Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    mouseReleaseEvent(&ev);
}

void WorkspaceWindow::forwardChromeLeave()
{
    QEvent ev(QEvent::Leave);
    leaveEvent(&ev);
}

void WorkspaceWindow::setToolbarVisible(bool on)
{
    if (m_toolbarOn == on)
        return;
    m_toolbarOn = on;
    m_toolbar->setVisible(m_bodyless && m_toolbarOn && !m_collapsed);
    update();
}

void WorkspaceWindow::setCollapsed(bool on)
{
    if (m_collapsed == on)
        return;
    m_collapsed = on;
    // UNIFIED COLLAPSE (the header height must not change when the
    // collapse opens or closes — only the working area of the window
    // disappears): on every frame the BODY disappears whole and
    // the frame shrinks to the 26 px strip — the same band as expanded,
    // so the title and the –/× buttons keep their exact places. The
    // CollapsibleContent hook is still called for its own bookkeeping
    // (chips / Clear hidden, marquee state kept); its foldedHeight() no
    // longer decides the geometry.
    CollapsibleContent* cc =
        m_content ? dynamic_cast<CollapsibleContent*>(m_content) : nullptr;
    if (on) {
        // Remember the pre-collapse height so the unfold (below) restores
        // the window to WHERE IT WAS, not the kMinH floor — collapsing is
        // only a vertical squeeze, width + the taller body must survive.
        m_unfoldH = height();
        if (cc)
            cc->fold(true);
        if (m_content)
            m_content->setVisible(false);
        // Just the strip band: the ring overlay is chrome-inner
        // (it paints over the band's outermost pixels) and
        // needs no clear band above/below.
        setFixedHeight(m_stripH);
    } else {
        if (cc)
            cc->fold(false);
        m_content->setVisible(true);
        // Undo the fixed height from the collapse: keeping setFixedHeight()
        // here would pin the restored window to 120 px forever and the
        // user could no longer grow it vertically.
        setMinimumHeight(kMinH);
        setMaximumHeight(QWIDGETSIZE_MAX);
        // Back to the pre-collapse height (after collapse is cancelled
        // the windows would otherwise expand only to the reduced size):
        // setFixedHeight() above clobbered height(), so restore the saved
        // one; the -1 guard covers a first-restore that never captured it.
        resize(width(), qMax(m_unfoldH > 0 ? m_unfoldH : height(), kMinH));
    }
    // A collapsed video frame keeps only its 26 px strip — the bottom
    // control band goes away with it (and comes back on restore).
    // Frames with the band switched off (log consoles) stay band-free
    // regardless of the collapse state.
    m_toolbar->setVisible(m_bodyless && m_toolbarOn && !on);
    // A collapsed BODYLESS frame shows the full strip chrome (title,
    // "–" to unfold, "×" to close): without it the folded window is an
    // empty frame with no way to manage or move it (e.g. Models /
    // Observed Objects / Detected Objects).
    syncStripVisibility();
    syncCloseChip();   // the chip stands down while the strip buttons are up
    applyUi();
    emit collapseToggled(on);
}

// The close chip: a 20x20 semi-transparent dark round square with a
// cross, in the bodyless frame's top-right corner (a small
// semi-transparent close icon with a dark cross, like the one in the
// standard window header).
QRect WorkspaceWindow::closeChipZone() const
{
    // SQUARE m_chipH x m_chipH, 6 px from the right edge (default 15 —
    // the 20 px chip reads too big, 25% down).
    return QRect(width() - 6 - m_chipH, m_chipTopY, m_chipH, m_chipH);
}

// Opaque-content chrome query (see the header): the 8-zone ring owns
// the outermost 6 px, the chip the bodyless top-right corner. The
// content's event filter consults this before letting its children
// (table viewport, scrollbar, labels) claim a press/move.
bool WorkspaceWindow::isChromePoint(const QPoint& p) const
{
    if (zoneAt(p) != Qt::Edges{})
        return true;
    return m_bodyless && m_editable && closeChipZone().contains(p);
}

// Show/hide + reposition the bodyless close-chip overlay. Visible in the
// CONFIG desk (m_editable) on a bodyless frame: by default only while the
// top-right corner is hovered (m_closeHover), or STABLE with
// setCloseChipAlways() — the log frames, whose content claims the body so
// the hover never reaches the frame reliably (shown unstably, depending
// on mouse travel). RAISED
// above the opaque content so it is not covered.
void WorkspaceWindow::syncCloseChip()
{
    if (!m_closeChip)
        return;
    m_closeChip->setGeometry(closeChipZone());
    // Not while collapsed: the folded band shows the real × button.
    const bool show = m_bodyless && m_editable && !m_collapsed
                      && (m_chipAlways || m_closeHover);
    m_closeChip->setVisible(show);
    if (show)
        m_closeChip->raise();    // above the content, so it stays visible
}

// The min/close buttons are children of the FRAME (a strip-parented
// button is unreachable for native clicks — see the constructor), so
// they are glued to the band's top-right corner manually: centered in
// the 26 px band (chrome-inner: the band starts at pixel 0 now, the
// ring overlay lives over its outermost 1-2 px), 6 px outer right
// margin, 5 px gap. Re-run on every resize.
void WorkspaceWindow::layoutStripButtons()
{
    if (!m_collapse || !m_close)
        return;
    const int gap = 5;
    const int y = (m_stripH - kBtnPx) / 2;
    const int xClose = width() - 6 - kBtnPx;
    m_close->move(xClose, y);
    m_collapse->move(xClose - gap - kBtnPx, y);
}

// Strip chrome visibility: headered frames always show the band; a
// BODYLESS frame hides it expanded (the body is the drag zone) but
// MUST show it collapsed — the folded 26 px band is the whole window,
// and without the title / "–" / "×" it is an empty unmanageable frame
// (e.g. Models / Observed Objects / Detected Objects).
void WorkspaceWindow::syncStripVisibility()
{
    const bool show = !m_bodyless || m_collapsed;
    if (m_strip)
        m_strip->setVisible(show);
    if (m_collapse)
        m_collapse->setVisible(show);
    if (m_close)
        m_close->setVisible(show);
    // UNIFIED HEADER: the extras are part of the EXPANDED header only —
    // the collapsed band keeps just the title and the two buttons.
    if (m_extras)
        m_extras->setVisible(show && !m_collapsed);
    if (show) {
        layoutStripButtons();
        layoutHeaderExtras();
    }
}

void WorkspaceWindow::setHeaderExtras(QWidget* extras)
{
    if (m_extras == extras)
        return;
    if (m_extras)
        m_extras->deleteLater();
    m_extras = extras;
    if (m_extras) {
        m_extras->setParent(this);
        // The extras are the content's widgets (chips, Clear, dropdown):
        // in the band they must stay opaque and above the strip paint.
        m_extras->setAttribute(Qt::WA_TransparentForMouseEvents, false);
        m_extras->raise();
        QObject::connect(m_extras, &QObject::destroyed, this,
                         [this] { m_extras = nullptr; });
    }
    layoutStripButtons();
    layoutHeaderExtras();
}

// Right-align the extras row before the collapse button; 20 px tall,
// vertically centered in the band. The width is capped so the title
// keeps room: the strip's QLabel elides nothing, so the extras simply
// cover the label's tail on a very narrow window — the buttons stay.
void WorkspaceWindow::layoutHeaderExtras()
{
    if (!m_extras)
        return;
    const int h = qMin(20, m_stripH - 4);
    const int y = (m_stripH - h) / 2;
    const int gap = 6;
    const int right = (m_collapse ? m_collapse->x() : width() - 6)
                      - gap;
    int w = m_extras->sizeHint().width();
    // Keep at least ~72 px for the title (a readable elided stem).
    const int minTitle = 72;
    const int left = 6 + minTitle;
    w = qBound(0, w, qMax(0, right - left));
    m_extras->setGeometry(right - w, y, w, h);
    m_extras->raise();
}

void WorkspaceWindow::resizeEvent(QResizeEvent* e)
{
    QWidget::resizeEvent(e);
    // The chip is positioned manually (not in the layout) — re-glue it
    // to the top-right corner after the frame resized.
    syncCloseChip();
    layoutStripButtons();
    layoutHeaderExtras();
    // The ring overlay covers the frame's new outermost pixels and must
    // keep its top stacking order (the content/toolbar were repainted
    // and may have re-raised themselves on layout).
    if (m_ring) {
        m_ring->setGeometry(rect());
        m_ring->raise();
    }
}

void WorkspaceWindow::paintEvent(QPaintEvent* e)
{
    QWidget::paintEvent(e);
    QPainter p(this);
    const bool frozen = !m_editable;
    // CHROME-INNER: the frame paints ONLY its body fills,
    // full-bleed — the old 2 px / 3 px clear band is gone (it left a
    // desk-colored seam between two snapped-flush windows, read as a
    // "gap of several pixels"). The perimeter keyline + state ring now
    // live on the m_ring overlay, painted ABOVE the content at pixels
    // 0..(bw-1) — a parent's paintEvent can no longer reach them.
    if (m_bodyless && !m_collapsed) {
        // One flat panel fill behind the video content and the 24 px
        // bottom control band (the toolbar child paints its own band).
        p.fillRect(rect(), Theme::Panel2);
        return;
    }
    // A COLLAPSED bodyless frame falls through to the headered path
    // below: its strip band (0..m_stripH = the whole fixed height)
    // carries the same lifted/dim fill as every other collapsed window.
    // Headered frames: the strip widget is transparent, so the frame
    // paints the 26 px strip BAND itself (pixel 0 down, full-bleed).
    // Dim when frozen (working state), slightly lifted when live
    // (config mode). The panel body below.
    p.fillRect(QRect(0, 0, width(), m_stripH),
               frozen ? Theme::Panel2 : Theme::Border);
    p.fillRect(QRect(0, m_stripH, width(), qMax(0, height() - m_stripH)),
               Theme::Panel2);

    // The ring itself is NOT painted here: it is the `m_ring` RingOverlay
    // raised above the content (chrome-inner) — the old
    // frame-painted ring lived in the outer clear band and was covered
    // by the full-bleed content, or left the desk-colored "gap" seam
    // between snapped-flush windows. The close pictogram the same way:
    // it is the `m_closeChip` overlay (z-order fix).
}

void WorkspaceWindow::mousePressEvent(QMouseEvent* e)
{
    // Any press inside the frame activates it (z-order / bring-to-front).
    // A FREE frame (global freeze off) additionally starts a strip-drag
    // move or an 8-zone edge resize; a frozen frame is no-op.
    if (e->button() == Qt::LeftButton) {
        const QPoint pp = e->position().toPoint();
        // Bodyless close chip first (LIVE desk only): a click in the
        // top-right corner zone REMOVES the window (needed to remove the
        // window from the screen). No drag starts.
        if (m_bodyless && m_editable && closeChipZone().contains(pp)) {
            emit closeRequested();
            e->accept();
            return;
        }
        // Click-to-target arm (see bodyClicked): a press in the body —
        // not the 6 px ring, not the close chip above, not a collapsed
        // band — is a click candidate until the mouse travels past the
        // drag distance. Armed on BOTH desk states: a frozen frame never
        // enters the drag branch, an editable one discriminates on
        // release.
        m_bodyClickArmed = m_bodyless && !m_collapsed
                           && zoneAt(pp) == Qt::Edges{};
        if (m_bodyClickArmed) {
            m_bodyClickPos = pp;
            m_bodyClickGlobal = e->globalPosition().toPoint();
        }
        // Bodyless + COLLAPSED (the strip's "–" is hidden with the
        // strip, so a press on the folded band is the only affordance):
        // it starts a normal DRAG at once (a collapsed window used to
        // unfold first and could only then be dragged — wrong). A plain
        // CLICK (release
        // without moving past the drag distance) still unfolds on
        // release, see mouseReleaseEvent.
        m_unfoldClick = m_bodyless && m_collapsed && m_editable
                        && zoneAt(pp) == Qt::Edges{};
        emit activateRequested();
        if (isEditable()) {
            m_pressPos = pp;
            m_pressGlobal = e->globalPosition().toPoint();
            m_dragStartRect = geometry();
            m_resizing = zoneAt(m_pressPos);
            // Live frame: a press on the 26 px strip drags the window
            // (chrome-inner: the band is now 0..kStripH).
            // BODYLESS frame (video): the strip is gone, so any press
            // in the body (outside the 6 px resize ring) is a drag —
            // the whole body is the press-and-hold handle.
            m_moving = (m_resizing == Qt::Edges{} &&
                        (m_bodyless || m_pressPos.y() < m_stripH));
            if (m_ring && (m_moving || m_resizing != Qt::Edges{}))
                m_ring->update();   // the ring grows to the 2-3 px drag width
        }
    }
    QWidget::mousePressEvent(e);
    // CONSUME the press (two root causes):
    // (a) an unaccepted press walks up to the Workspace, whose bare-desk
    //     handler clearActive()s on EVERY sub-window click — the bright
    //     live-active ring could never survive a click (the bright yellow
    //     frame around the sub-window disappeared in the unfrozen mode).
    // (b) the frame becomes the implicit mouse-capture widget: drag
    //     moves keep flowing to it even while the cursor is over the
    //     strip/content children, so the 6 px edge rings grab
    //     reliably — including the bottom edge (height could not be
    //     increased, only width).
    e->accept();
}

void WorkspaceWindow::mouseMoveEvent(QMouseEvent* e)
{
    if ((m_moving || m_resizing != Qt::Edges{}) &&
        (e->buttons() & Qt::LeftButton) && m_ws)
    {
        // GLOBAL delta: the frame moves/resizes under the cursor, so a
        // local-position delta would oscillate (shake). Local
        // `m_pressPos` is only for zone/cursor tests.
        const QPoint d = e->globalPosition().toPoint() - m_pressGlobal;
        QRect raw = m_dragStartRect;
        if (m_moving) {
            raw.moveTopLeft(raw.topLeft() + d);
            raw = SnapEngine::snapMove(snapCtx(), raw);
        } else {
            // Resize with the OPPOSITE edge preserved: the raw rect is
            // built anchored at the fixed corner, then the engine aligns
            // only the dragged edge(s) inside the snap radius.
            const int L0 = raw.left(), T0 = raw.top();
            const int R0 = raw.right(), B0 = raw.bottom();
            int L = L0, T = T0, R = R0, B = B0;
            if (m_resizing & Qt::LeftEdge)
                L = qMin(L0 + d.x(), R0 - (kMinW - 1));
            if (m_resizing & Qt::RightEdge)
                R = qMax(R0 + d.x(), L0 + (kMinW - 1));
            if (m_resizing & Qt::TopEdge)
                T = qMin(T0 + d.y(), B0 - (kMinH - 1));
            if (m_resizing & Qt::BottomEdge)
                B = qMax(B0 + d.y(), T0 + (kMinH - 1));
            raw = QRect(QPoint(L, T), QSize(R - L + 1, B - T + 1));
            raw = SnapEngine::snapResize(snapCtx(), raw, m_resizing);
        }
        // Atomic move+resize, clamped by the Workspace. A freeze that
        // lands mid-drag makes this a no-op -> the drag just stops and
        // the frame snaps back; the cursor below flips to Forbidden.
        m_ws->setWindowRect(m_id, raw);
        return;
    }
    // Bodyless close chip (CONFIG desk only): hovering the top-right
    // corner reveals the semi-transparent square+× overlay, leaving it
    // hides it again (the close intent was cancelled). The overlay is
    // raised above the content.
    if (m_bodyless) {
        const QPoint p = e->position().toPoint();
        const bool inChip = m_editable && closeChipZone().contains(p);
        if (inChip != m_closeHover) {
            m_closeHover = inChip;
            syncCloseChip();
        }
        setCursor(hoverCursor(p));
        updateAimOverlay(p);
    } else {
        setCursor(hoverCursor(e->position().toPoint()));
    }
    QWidget::mouseMoveEvent(e);
}

// AIM CROSSHAIR (keep the reticle type; prefer color inversion or XOR).
// The widget cursor over a
// live video body is BLANK; the visible reticle is an XOR cross painted
// by VideoView itself. Here the frame follows the pointer and forwards
// its position in the content's coordinates. Only a WORKING desk (frozen,
// not editable) with an expanded bodyless frame aims — CONFIG/editing and
// collapsed states hide the cross.
void WorkspaceWindow::updateAimOverlay(const QPoint& framePos)
{
    auto* vv = qobject_cast<VideoView*>(m_content);
    if (!vv || !m_bodyless || m_editable || m_collapsed) {
        if (vv)
            vv->setAimPosition(QPoint(-1, -1));
        return;
    }
    vv->setAimPosition(vv->mapFrom(this, framePos));
}

void WorkspaceWindow::mouseReleaseEvent(QMouseEvent* e)
{
    // Resolve the click-to-target arm FIRST (see bodyClicked): only a
    // release within the drag distance is a click; a real drag is not.
    // The arm clears on EVERY release — the opaque consoles forward
    // their unclaimed presses/releases here with a NoButton release.
    if (m_bodyClickArmed) {
        const bool wasBodyClick =
            e->button() == Qt::LeftButton
            && (e->globalPosition().toPoint() - m_bodyClickGlobal)
                       .manhattanLength()
                   <= QApplication::startDragDistance();
        m_bodyClickArmed = false;
        if (wasBodyClick && m_bodyless && !m_collapsed)
            emit bodyClicked(m_bodyClickPos);
    }
    if (e->button() == Qt::LeftButton && (m_moving || m_resizing != Qt::Edges{})) {
        // A collapsed bodyless press that never travelled past the drag
        // distance was a CLICK: unfold (the unstriped stand-in for the
        // "–" button). A real drag keeps it folded — the window moved.
        const bool wasClick =
            m_unfoldClick
            && (e->globalPosition().toPoint() - m_pressGlobal)
                       .manhattanLength()
                   <= QApplication::startDragDistance();
        m_unfoldClick = false;
        m_moving = false;
        m_resizing = {};
        if (wasClick) {
            setCollapsed(false);
            e->accept();
            return;
        }
        setCursor(hoverCursor(e->position().toPoint()));
        if (m_ring)
            m_ring->update();   // the ring drops back to the active/idle width
    }
    m_unfoldClick = false;
    QWidget::mouseReleaseEvent(e);
}

void WorkspaceWindow::leaveEvent(QEvent* e)
{
    // Leaving the frame cancels the close intent as well.
    if (m_closeHover) {
        m_closeHover = false;
        syncCloseChip();
    }
    updateAimOverlay(QPoint(-1, -1));   // hide the XOR cross
    QWidget::leaveEvent(e);
}

QRect WorkspaceWindow::stripButtonZone() const
{
    // Union of the collapse + close button rects in frame coordinates.
    // The buttons are FRAME children glued to the band's top-right
    // corner (layoutStripButtons); mapping is a no-op, kept for safety.
    QRect z;
    if (m_collapse)
        z = QRect(m_collapse->mapTo(this, m_collapse->rect().topLeft()),
                  m_collapse->size());
    if (m_close)
        z = z.united(QRect(m_close->mapTo(this, m_close->rect().topLeft()),
                           m_close->size()));
    return z;
}

Qt::Edges WorkspaceWindow::zoneAt(const QPoint& p) const
{
    Qt::Edges z = {};
    // Chrome-inner: the strip band starts at pixel 0, so the top band
    // is 0..26 on BOTH frame variants. Bodyless: the top 26 px is plain
    // body, but the corners still resize (legacy).
    if (p.y() < m_stripH) {
        // Top band: corners resize, the rest of the strip drags the window.
        if (p.x() < kEdgeZone)
            z |= Qt::TopEdge | Qt::LeftEdge;
        else if (p.x() > width() - kEdgeZone)
            z |= Qt::TopEdge | Qt::RightEdge;
    } else if (p.y() > height() - kEdgeZone) {
        if (p.x() < kEdgeZone)
            z |= Qt::BottomEdge | Qt::LeftEdge;
        else if (p.x() > width() - kEdgeZone)
            z |= Qt::BottomEdge | Qt::RightEdge;
        else
            z = Qt::BottomEdge;   // bottom MIDDLE: the pure height-resize
                                  // zone (was MISSING — an unfrozen window
                                  // could not grow in height; left/right
                                  // middles had their pure zones, the bottom
                                  // did not)
    } else if (p.x() < kEdgeZone) {
        z = Qt::LeftEdge;
    } else if (p.x() > width() - kEdgeZone) {
        z = Qt::RightEdge;
    }
    return z;
}

QCursor WorkspaceWindow::cursorFor(const QPoint& p) const
{
    const Qt::Edges z = zoneAt(p);
    if ((z & Qt::LeftEdge || z & Qt::RightEdge) && z & Qt::TopEdge)
        return z & Qt::LeftEdge ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor;
    if ((z & Qt::LeftEdge || z & Qt::RightEdge) && z & Qt::BottomEdge)
        return z & Qt::LeftEdge ? Qt::SizeBDiagCursor : Qt::SizeFDiagCursor;
    if (z & (Qt::LeftEdge | Qt::RightEdge))
        return Qt::SizeHorCursor;
    if (z & (Qt::TopEdge | Qt::BottomEdge))
        return Qt::SizeVerCursor;
    // The strip's min/close buttons (headered frames): over them the
    // hover cursor is the plain ARROW, not the strip's SizeAll drag
    // affordance (an arrow over these buttons in the top-right corner,
    // otherwise the window cannot be closed during configuration). The
    // buttons stay fully clickable — only
    // the drag-cursor read is removed.
    // A collapsed bodyless frame shows the real strip (title + – / ×).
    const bool stripShown = !m_bodyless || m_collapsed;
    if (stripShown && stripButtonZone().contains(p))
        return Qt::ArrowCursor;
    // The strip band (0..26 px, chrome-inner) is a drag handle in
    // headered frames and on the collapsed bodyless band; in an
    // EXPANDED bodyless frame the same band is plain body.
    if (stripShown && p.y() < m_stripH)
        return Qt::SizeAllCursor;
    return Qt::ArrowCursor;
}

QCursor WorkspaceWindow::hoverCursor(const QPoint& p) const
{
    // Close chip first (CONFIG bodyless frame): the top-right corner
    // zone is a click-to-close target. The cursor is the plain ARROW
    // (the cursor becomes an arrow, signalling that a click closes the
    // window), NOT a hand / move cursor.
    if (m_bodyless && m_editable && closeChipZone().contains(p))
        return Qt::ArrowCursor;
    const bool inRing = zoneAt(p) != Qt::Edges{};
    // Qt 6.10's QCursor has no empty-check (no isNull/isValid), so the
    // "unset" state is the default-constructed cursor itself.
    if (!m_editable) {
        // FROZEN desk = the window's WORKING state: geometry is fixed,
        // so NOTHING suggests interaction — the hover cursor is the
        // plain arrow on every frame (in the frozen mode every window
        // shows the plain arrow;
        // Forbidden/SizeAll read as "something is moving/blocked").
        // The only exception is the VIDEO frame's body, which carries
        // the RETICLE — the aim of the on-screen classification
        // (the video window has a reticle); a host installs it via
        // setPointerCursor() (the demo does).
        if (m_bodyless && !inRing)
            return m_pointerCursor != QCursor() ? m_pointerCursor : Qt::ArrowCursor;
        return Qt::ArrowCursor;
    }
    // LIVE desk = limited-working CONFIG mode: the layout is being
    // arranged. A bodyless video frame's body shows the HAND body
    // cursor (press-and-hold to move the window); unset -> SizeAll,
    // the legacy drag affordance. Rings keep their size cursors.
    if (m_bodyless && !inRing)
        return m_bodyCursor != QCursor() ? m_bodyCursor : Qt::SizeAllCursor;
    return cursorFor(p);
}

SnapEngine::Context WorkspaceWindow::snapCtx() const
{
    SnapEngine::Context ctx;
    if (m_ws) {
        ctx.canvas = m_ws->innerRect();
        ctx.others = m_ws->otherWindows(m_id);
        ctx.gridStep = m_ws->gridCell();
    }
    return ctx;
}

} // namespace evision
