#include "input/SourceControlView.h"
#include "theme/Theme.h"
#include "workspace/WorkspaceWindow.h"

#include <QAction>
#include <QEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QIcon>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPen>
#include <QPolygonF>
#include <QPushButton>
#include <QPixmap>
#include <QSettings>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <cmath>

namespace evision {

namespace {
// Column band (the Models contract): 16 px of desk chrome, CONFIG only,
// two columns [Name][State] with one draggable separator.
constexpr int kBandH = 16;
constexpr int kEdgeGrab = 3;   // +/- px accepted around the separator

// The host bodyless frame (the LogView helper): the view's parent chain
// ends in the WorkspaceWindow that holds it as content. Null standalone.
WorkspaceWindow* hostFrame(QWidget* w)
{
    for (QWidget* p = w->parentWidget(); p; p = p->parentWidget())
        if (auto* fr = qobject_cast<WorkspaceWindow*>(p))
            return fr;
    return nullptr;
}

// State captions — English UI; the semantics are "not found" /
// "not configured" / "no file selected".
QString stateText(int state)
{
    switch (state) {
    case SourceControlView::NotImplemented: return QStringLiteral("Not implemented");
    case SourceControlView::NotFound:       return QStringLiteral("Not found");
    case SourceControlView::NotConfigured:  return QStringLiteral("Not configured");
    case SourceControlView::NoFile:         return QStringLiteral("No file selected");
    case SourceControlView::Ready:          return QStringLiteral("Ready");
    case SourceControlView::Running:        return QStringLiteral("Running");
    case SourceControlView::Paused:         return QStringLiteral("Paused");
    case SourceControlView::Ended:          return QStringLiteral("Ended");
    case SourceControlView::Error:          return QStringLiteral("Error");
    case SourceControlView::Undef:          return QStringLiteral("Undef");
    }
    return QString();
}

// A slot state is a caption, so it must stay readable: dim for
// "nothing here yet", amber for "needs the user", accent for live,
// alert for a fault.
QColor stateColor(int state)
{
    switch (state) {
    case SourceControlView::NotImplemented:
    case SourceControlView::NotFound:
    case SourceControlView::NoFile:
    case SourceControlView::Ended:
    case SourceControlView::Undef:
        return Theme::TextDim;
    case SourceControlView::NotConfigured:
    case SourceControlView::Paused:
        return Theme::FrameActive;
    case SourceControlView::Ready:
    case SourceControlView::Running:
        return Theme::Accent;
    case SourceControlView::Error:
        return Theme::Alert;
    }
    return Theme::TextDim;
}

// Thin-line type glyphs (the log/strip discipline: no font icons).
void paintTypeGlyph(QPainter& p, int type, const QPointF& c, const QColor& ink)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(ink, 1.2));
    p.setBrush(Qt::NoBrush);
    if (type == SourceControlView::Online) {      // camera body + lens
        p.drawRoundedRect(QRectF(c.x() - 5.0, c.y() - 3.5, 10.0, 7.0), 1.5, 1.5);
        p.drawEllipse(c, 1.9, 1.9);
        p.drawLine(QPointF(c.x() + 5.0, c.y() - 1.5),
                   QPointF(c.x() + 7.0, c.y() - 2.5));
    } else if (type == SourceControlView::Video) { // clip + play
        p.drawRoundedRect(QRectF(c.x() - 6.0, c.y() - 4.0, 12.0, 8.0), 2.0, 2.0);
        QPolygonF tri;
        tri << QPointF(c.x() - 2.0, c.y() - 2.0) << QPointF(c.x() + 2.5, c.y())
            << QPointF(c.x() - 2.0, c.y() + 2.0);
        p.setPen(Qt::NoPen);
        p.setBrush(ink);
        p.drawPolygon(tri);
    } else {                                       // still picture
        p.drawRoundedRect(QRectF(c.x() - 6.0, c.y() - 5.0, 12.0, 10.0), 1.5, 1.5);
        QPolygonF mount;
        mount << QPointF(c.x() - 4.5, c.y() + 3.5)
              << QPointF(c.x() - 1.5, c.y() - 0.5)
              << QPointF(c.x() + 0.5, c.y() + 1.5)
              << QPointF(c.x() + 2.5, c.y() - 1.0)
              << QPointF(c.x() + 5.0, c.y() + 3.5);
        p.setPen(QPen(ink, 1.1));
        p.drawPolyline(mount);
        p.setPen(Qt::NoPen);
        p.setBrush(ink);
        p.drawEllipse(QPointF(c.x() + 2.6, c.y() - 2.2), 1.0, 1.0);
    }
    p.restore();
}

// Painted action chip (rounded Panel2 face + Border keyline).
void paintChip(QPainter& p, const QRect& r, const QString& text, bool enabled)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(Theme::Border, 1.0));
    p.setBrush(Theme::Panel2);
    p.drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 2.0, 2.0);
    p.setPen(enabled ? Theme::Text : Theme::TextDim);
    p.setFont(Theme::uiFont(8));
    p.drawText(r, Qt::AlignCenter, text);
    p.restore();
}

// A painted combo (the three device mode selectors): the same chip face
// plus a small chevron on the right. Clicking it opens a QMenu of the
// allowed values.
void paintCombo(QPainter& p, const QRect& r, const QString& text, bool enabled)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(Theme::Border, 1.0));
    p.setBrush(Theme::Panel2);
    p.drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 2.0, 2.0);
    p.setPen(enabled ? Theme::Text : Theme::TextDim);
    p.setFont(Theme::uiFont(8));
    const QFontMetrics fm(Theme::uiFont(8));
    const QRect textR = r.adjusted(4, 0, -11, 0);
    p.drawText(textR, Qt::AlignVCenter | Qt::AlignLeft,
               fm.elidedText(text, Qt::ElideRight, textR.width()));
    const QPointF c(r.right() - 7.0, r.center().y() + 0.5);
    QPolygonF chevron;
    chevron << QPointF(c.x() - 2.6, c.y() - 1.2)
            << QPointF(c.x(), c.y() + 1.6)
            << QPointF(c.x() + 2.6, c.y() - 1.2);
    p.setPen(QPen(enabled ? Theme::TextDim : Theme::Border, 1.0));
    p.drawPolyline(chevron);
    p.restore();
}

// Thin-line "✕" (no font glyph — the dot-rendering defect).
void paintCross(QPainter& p, const QRect& r, const QColor& ink)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(ink, 1.3, Qt::SolidLine, Qt::RoundCap));
    const int d = 3;
    const QPointF c = QRectF(r).center();
    p.drawLine(QPointF(c.x() - d, c.y() - d), QPointF(c.x() + d, c.y() + d));
    p.drawLine(QPointF(c.x() + d, c.y() - d), QPointF(c.x() - d, c.y() + d));
    p.restore();
}

// Thin-line padlock: a protected channel (TLS/HTTPS/etc.) leads the name
// with a padlock. No font glyph — the project's painted-icon discipline.
void paintLock(QPainter& p, const QRectF& r, const QColor& ink)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(ink, 1.1));
    p.setBrush(Qt::NoBrush);
    const qreal w = r.width(), h = r.height();
    // shackle
    const QRectF shackle(r.left() + w * 0.22, r.top(),
                         w * 0.56, h * 0.55);
    p.drawArc(shackle, 0 * 16, 180 * 16);
    // body
    p.setBrush(ink);
    p.setPen(Qt::NoPen);
    p.drawRoundedRect(QRectF(r.left() + w * 0.12, r.top() + h * 0.45,
                             w * 0.76, h * 0.55),
                      1.0, 1.0);
    p.restore();
}

// Geometry of the three device combos: format / resolution / rate, drawn
// LEFT of the device name. Empty rects when the device has at most one
// mode (nothing to choose).
void layoutModeCombos(const QRect& row, const QFontMetrics& fm,
                      const SourceControlView::DeviceEntry& dev, QRect out[3])
{
    for (int i = 0; i < 3; ++i)
        out[i] = QRect();
    if (dev.modes.size() <= 1)
        return;
    const int h = 14;
    const int y = row.center().y() - h / 2;
    // Keep the combo width minimal: size each closed combo to the CURRENT
    // mode, not to the widest entry of the whole roster (CSI rows now
    // carry 8- and 10-bit packs, so a max-width rule padded every row to
    // "SRGGB10P"/"3280x2464").
    // The QMenu popup sizes itself, so a longer pick never elides.
    const int cur = qBound(0, dev.modeIndex, dev.modes.size() - 1);
    const SourceControlView::DeviceEntry::Mode& now = dev.modes.at(cur);
    int w0 = qMax(fm.horizontalAdvance(now.format),
                  fm.horizontalAdvance(QStringLiteral("MJPG")));
    w0 += 18;
    int w1 = qMax(fm.horizontalAdvance(QStringLiteral("%1x%2")
                                           .arg(now.size.width())
                                           .arg(now.size.height())),
                  fm.horizontalAdvance(QStringLiteral("640x480")));
    w1 += 18;
    const int w2 = fm.horizontalAdvance(QStringLiteral("30 fps")) + 18;
    int x = row.left() + 10;
    out[0] = QRect(x, y, w0, h);
    x += w0 + 4;
    out[1] = QRect(x, y, w1, h);
    x += w1 + 4;
    // CSI-2 nodes advertise no frame intervals: the rate combo would
    // read "0 fps", so it is painted only when a real rate exists
    // (the CSI row lists format + size).
    bool anyFps = false;
    for (const auto& m : dev.modes)
        anyFps = anyFps || m.fps > 0;
    if (anyFps)
        out[2] = QRect(x, y, w2, h);
}

QStringList formatItems(const SourceControlView::DeviceEntry& dev)
{
    QStringList out;
    for (const auto& m : dev.modes)
        if (!out.contains(m.format))
            out << m.format;
    return out;
}

QStringList resolutionItems(const SourceControlView::DeviceEntry& dev,
                            const QString& format)
{
    QStringList out;
    for (const auto& m : dev.modes) {
        const QString text = QStringLiteral("%1x%2")
                                 .arg(m.size.width()).arg(m.size.height());
        if (m.format == format && !out.contains(text))
            out << text;
    }
    return out;
}

QStringList rateItems(const SourceControlView::DeviceEntry& dev,
                      const QString& format, const QSize& size)
{
    QStringList out;
    for (const auto& m : dev.modes) {
        const QString text = QStringLiteral("%1 fps").arg(m.fps);
        if (m.format == format && m.size == size && !out.contains(text))
            out << text;
    }
    return out;
}

} // namespace

SourceControlView::SourceControlView(const QString& title, QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("evisionSourceControl"));
    setAutoFillBackground(false);
    // OPAQUE content (the whole-subtree hit-test trap): the frame never
    // sees a move over this view, so the ring cursor is mirrored HERE —
    // and moves arrive only with tracking ON (the LogView rule). Without
    // it the edge/corner arrows never show while the press still resizes.
    setMouseTracking(true);

    Q_UNUSED(title);   // the UNIFIED frame header paints the title
    const QString btnStyle = QStringLiteral(
        "QPushButton { background: %1; border: 1px solid %2; color: %3;"
        " border-radius: 2px; padding: 0px 6px; }"
        "QPushButton:hover { background: %4; }"
        "QPushButton:pressed { background: %5; }")
        .arg(Theme::Panel2.name(), Theme::Border.name(), Theme::Text.name(),
             Theme::Panel.name(), Theme::Bg.name());

    // UNIFIED HEADER: the host frame's 26 px band carries
    // [title] … [Apply] [–][×]; Apply is the view's only header
    // extra. Disabled until the current page has something to apply.
    m_apply = new QPushButton(QStringLiteral("Apply"), this);
    m_apply->setObjectName(QStringLiteral("evisionSourceApply"));
    m_apply->setFont(Theme::uiFont(8));
    m_apply->setFixedHeight(16);
    m_apply->setCursor(Qt::PointingHandCursor);
    m_apply->setStyleSheet(btnStyle);
    m_apply->setEnabled(false);

    m_extras = new QWidget(this);
    m_extras->setObjectName(QStringLiteral("evisionSourceExtras"));
    m_extras->setStyleSheet(QStringLiteral("background: transparent;"));
    auto* ex = new QHBoxLayout(m_extras);
    ex->setContentsMargins(0, 0, 0, 0);
    ex->setSpacing(4);
    ex->addWidget(m_apply);

    m_headH = 0;   // the header lives in the host frame now

    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->addStretch();

    connect(m_apply, &QPushButton::clicked, this, [this] {
        emit applyRequested();
    });

    // The chrome claim over the interactive children (the LogView
    // pattern): the frame's 8-zone ring / chip corner must survive
    // over the header extras, and the frame's hover cursor must be
    // mirrored onto them. The extras container follows its QObject
    // through the frame reparent.
    m_extras->installEventFilter(this);
    m_extras->setMouseTracking(true);
    m_apply->installEventFilter(this);

    m_subs[Csi2] = {NotImplemented, QStringLiteral("CSI-2 module")};
    m_subs[Usb] = {NotFound, QStringLiteral("No device")};
    m_subs[Ip] = {NotConfigured, QStringLiteral("ONVIF / RTSP")};
    m_subs[Social] = {NotConfigured, QStringLiteral("paste a URL")};
    m_types[Video] = {NoFile, QString()};
    m_types[Picture] = {NoFile, QString()};

    // The State column width is part of the remembered desk (the Models
    // columns persist the same way); 0 = the tightest width.
    m_stateW = qMax(0, QSettings().value(QStringLiteral("source/colState"),
                                        0).toInt());
}

void SourceControlView::setSubState(Sub sub, State state, const QString& detail)
{
    m_subs[sub].state = state;
    if (!detail.isNull())
        m_subs[sub].detail = detail;
    update();
}

void SourceControlView::setSubDevices(Sub sub, const QVector<DeviceEntry>& entries)
{
    if (sub < 0 || sub >= SubCount)
        return;
    m_devices[sub] = entries;
    // Keep the selection across rescans; when the device vanished (or
    // none was selected yet) fall back to the first entry / none.
    bool found = false;
    for (const DeviceEntry& entry : entries) {
        if (entry.key == m_deviceKeys[sub]) {
            found = true;
            break;
        }
    }
    if (!found)
        m_deviceKeys[sub] = entries.isEmpty() ? QString() : entries.first().key;
    // The row list just changed length: the host panel hangs under the
    // LAST row, so it must move with it (discovery can add the camera row
    // after the panel was placed, pushing the shifted Video/Picture rows
    // under the panel).
    layoutExtraPanel();
    updateGeometry();
    update();
}

void SourceControlView::selectDevice(const QString& key)
{
    if (m_deviceKeys[m_sub] == key)
        return;
    m_deviceKeys[m_sub] = key;
    update();
}

void SourceControlView::setTypeState(Type type, State state, const QString& detail)
{
    if (type == Online)
        return;   // Online's leaves are the subtypes (setSubState)
    m_types[type].state = state;
    if (!detail.isNull())
        m_types[type].detail = detail;
    update();
}

void SourceControlView::setTypeEntries(Type type, const QVector<DeviceEntry>& entries)
{
    if (type == Online)
        return;
    m_typeEntries[type] = entries;
    // Keep the active file while it survives; otherwise fall back to the
    // first entry (the last-opened file is normally the active one).
    bool found = false;
    for (const DeviceEntry& entry : entries) {
        if (entry.key == m_typeKeys[type]) {
            found = true;
            break;
        }
    }
    if (!found)
        m_typeKeys[type] = entries.isEmpty() ? QString() : entries.first().key;
    layoutExtraPanel();   // file leaves shift the panel down (see above)
    updateGeometry();
    update();
}

QVector<SourceControlView::DeviceEntry>
SourceControlView::typeEntries(Type type) const
{
    return type < 0 || type >= TypeCount ? QVector<DeviceEntry>()
                                         : m_typeEntries[type];
}

QString SourceControlView::selectedTypeEntry() const
{
    return m_type < 0 || m_type >= TypeCount ? QString()
                                             : m_typeKeys[m_type];
}

void SourceControlView::selectTypeEntry(const QString& key)
{
    bool changed = false;
    for (int t = Video; t < TypeCount; ++t) {
        for (const DeviceEntry& entry : m_typeEntries[t]) {
            if (entry.key != key)
                continue;
            changed = changed || m_typeKeys[t] != key;
            m_typeKeys[t] = key;
            break;
        }
    }
    if (changed)
        update();
}

SourceControlView::State SourceControlView::subState(Sub sub) const
{
    return m_subs[sub].state;
}

SourceControlView::State SourceControlView::typeState(Type type) const
{
    return type == Online ? m_subs[m_sub].state : m_types[type].state;
}

void SourceControlView::setSelection(Type type, Sub sub)
{
    if (type < 0 || type >= TypeCount)
        return;
    if (sub < 0 || sub >= SubCount)
        sub = Csi2;
    const bool moved = m_type != type || m_sub != sub;
    m_type = type;
    m_sub = sub;
    update();
    if (moved)
        emit selectionChanged(int(m_type), int(m_sub));
}

void SourceControlView::setSubBusy(Sub sub, bool busy)
{
    if (sub < 0 || sub >= SubCount)
        return;
    m_subBusy[sub] = busy;
    update();
}

void SourceControlView::setSocialAvailable(bool on)
{
    if (m_socialAvailable == on)
        return;
    m_socialAvailable = on;
    updateGeometry();
    update();
}

void SourceControlView::setApplyEnabled(bool on)
{
    if (m_apply)
        m_apply->setEnabled(on);
}

void SourceControlView::fold(bool hidden)
{
    m_folded = hidden;
    if (m_extra)
        m_extra->setVisible(!m_folded && isVisible());
    // Apply commits the (hidden) page below — a collapsed window has no
    // context to apply against, so the button goes away with the fold.
    // The title, the "–" and the list stay.
    if (m_apply)
        m_apply->setVisible(!m_folded);
    update();
}

int SourceControlView::foldedHeight() const { return m_headH; }

int SourceControlView::contentTop() const
{
    // The column band is desk chrome: it exists only in CONFIG, so the
    // rows sit below it there and start right at the top in WORKING.
    return m_headH + (m_deskEditable ? kBandH : 0);
}

int SourceControlView::stateWMin() const
{
    // One state column wide enough for EVERY caption — a too-narrow
    // right-aligned field clips its LEFT side ("plemented"), never the
    // right, so the floor comes from the longest string.
    const QFontMetrics fm(Theme::uiFont(8));
    int w = 0;
    for (int st = NotImplemented; st <= Error; ++st)
        w = qMax(w, fm.horizontalAdvance(stateText(st)));
    return w + 4;
}

int SourceControlView::effectiveStateW() const
{
    const int minW = stateWMin();
    // qBound needs lo <= hi; a half-narrow window caps below the floor.
    return qBound(minW, m_stateW > 0 ? m_stateW : minW,
                  qMax(minW, width() / 2));
}

int SourceControlView::columnEdgeX() const
{
    // 4 px left of the right-aligned state field (which ends at
    // width - 9): the separator must not touch the text.
    return width() - 21 - effectiveStateW();
}

QRect SourceControlView::columnRect(int col) const
{
    const int left = col <= 0 ? 8 : columnEdgeX();
    const int right = col >= 1 ? width() - 8 : columnEdgeX();
    return QRect(left, 0, qMax(0, right - left), kBandH);
}

int SourceControlView::edgeAt(const QPoint& pos) const
{
    if (!m_deskEditable || pos.y() >= kBandH)
        return -1;
    if (qAbs(pos.x() - columnEdgeX()) <= kEdgeGrab)
        return 1;
    return -1;
}

void SourceControlView::setDeskEditable(bool on)
{
    if (m_deskEditable == on)
        return;
    m_deskEditable = on;
    if (!on) {
        m_dragEdge = 0;
        m_hoverSplit = false;
        unsetCursor();
    }
    // The band shifts the list start: relayout the pinned panel and the
    // window hint, then repaint with/without the band.
    layoutExtraPanel();
    updateGeometry();
    update();
}

QSize SourceControlView::sizeHint() const
{
    const int panel = extraPanelWant() + (extraPanelWant() > 0 ? 8 : 0);
    // Selection-only control: the transport toolbar is gone —
    // start/pause/stop live in the video windows.
    return QSize(340, qMax(210, listBottomUnscrolled() + panel + 12));
}

QSize SourceControlView::minimumSizeHint() const
{
    // contentTop() folds in the 16 px column band while the desk is
    // editable, so the minimum never squeezes the list under the band.
    return QSize(190, contentTop() + 60);
}

int SourceControlView::listBottom() const
{
    const QVector<Row> rows = rowsGeometry();
    return rows.isEmpty() ? m_headH : rows.last().rect.bottom() + 1;
}

int SourceControlView::listBottomUnscrolled() const
{
    const QVector<Row> rows = rowsGeometryAt(0);
    return rows.isEmpty() ? m_headH : rows.last().rect.bottom() + 1;
}

int SourceControlView::listTopPx() const { return contentTop() + 2; }

int SourceControlView::extraPanelWant() const
{
    if (!m_extra)
        return 0;
    // The host panel scrolls internally, so its hint must not inflate
    // the window past the screen — the same 250 px cap sizeHint uses.
    // A plain QWidget may answer an invalid hint; fall back to its
    // minimum, then to its current height, so the panel never collapses
    // just because it has no layout of its own.
    int h = m_extra->sizeHint().height();
    if (h <= 0)
        h = m_extra->minimumSizeHint().height();
    if (h <= 0)
        h = m_extra->minimumHeight();
    if (h <= 0)
        h = m_extra->height();
    if (h <= 0)
        h = 120;
    return qMin(h, 250);
}

int SourceControlView::extraPanelHeight() const
{
    if (!m_extra)
        return 0;
    // PINNED to the window's bottom edge: the panel keeps its
    // wanted height while the window has room and is squeezed only when
    // the window is so short that the tree band (kMinBand) would starve.
    // It must not collapse to 0 while visible — an invisible panel, plus
    // a scrollMax of 0, was the short-window defect. The panel's OWN
    // min/max constraints win over the squeeze (a fixed-height panel
    // would otherwise overflow the window edge).
    int h = extraPanelWant();
    h = qMin(h, m_extra->maximumHeight());
    h = qMax(h, m_extra->minimumHeight());
    constexpr int kMinBand = 36;
    const int avail = height() - 6 - listTopPx() - kMinBand;
    h = qMin(h, qMax(0, avail));
    h = qMax(h, m_extra->minimumHeight());
    return qMax(0, h);
}

int SourceControlView::listBottomPx() const
{
    // With the host panel the tree stops where the PINNED panel begins
    // (the panel sits on the window's bottom edge and never moves);
    // without one it runs to the widget's bottom edge.
    if (m_extra)
        return qMax(listTopPx(), height() - 6 - extraPanelHeight() - 4);
    return qMax(listTopPx(), height() - 6);
}

void SourceControlView::setScrollOffset(int px)
{
    const int n = qBound(0, px, m_scrollMax);
    if (n == m_scroll)
        return;
    m_scroll = n;
    update();
}

void SourceControlView::setExtraPanel(QWidget* panel)
{
    if (m_extra == panel)
        return;
    if (m_extra) {
        m_extra->hide();
        m_extra->deleteLater();
    }
    m_extra = panel;
    if (m_extra) {
        m_extra->setParent(this);
        m_extra->show();
    }
    layoutExtraPanel();
    updateGeometry();
    update();
}

void SourceControlView::layoutExtraPanel()
{
    if (!m_extra)
        return;
    // PINNED to the window's bottom edge: the tree scrolls in the
    // band ABOVE the panel and the panel itself never moves. Anchoring
    // it to the unscrolled list bottom (the old way) made scrollMax
    // always 0 — the list could never scroll while a panel was open —
    // and dropped the panel out of a short window entirely.
    const int h = extraPanelHeight();
    m_extra->setGeometry(8, height() - 6 - h, width() - 16, h);
    m_extra->setVisible(!m_folded && h > 0);
}

void SourceControlView::resizeEvent(QResizeEvent* e)
{
    QWidget::resizeEvent(e);
    layoutExtraPanel();
}

QRect SourceControlView::subActionRect(Sub sub, SubAction action) const
{
    if (sub < 0 || sub >= SubCount || action < 0 || action >= SubActionCount)
        return QRect();
    return m_subChips[sub][action];
}

QRect SourceControlView::deviceComboRect(int sub, const QString& key,
                                         int which) const
{
    if (sub < 0 || sub >= SubCount || which < 0 || which >= 3)
        return QRect();
    for (const Row& row : rowsGeometry()) {
        if (row.sub != sub || row.device < 0)
            continue;
        const DeviceEntry& dev = m_devices[sub][row.device];
        if (dev.key != key)
            continue;
        QRect combos[3];
        layoutModeCombos(row.rect, QFontMetrics(Theme::uiFont(8)), dev, combos);
        return combos[which];
    }
    return QRect();
}

void SourceControlView::openModeMenu(int sub, const QString& key, int which,
                                     const QRect& anchor)
{
    if (sub < 0 || sub >= SubCount || which < 0 || which >= 3)
        return;
    int device = -1;
    for (int i = 0; i < m_devices[sub].size(); ++i) {
        if (m_devices[sub][i].key == key) {
            device = i;
            break;
        }
    }
    if (device < 0 || m_devices[sub][device].modes.isEmpty())
        return;
    const DeviceEntry& dev = m_devices[sub][device];
    const DeviceEntry::Mode cur =
        dev.modes.at(qBound(0, dev.modeIndex, dev.modes.size() - 1));
    const QString resText =
        QStringLiteral("%1x%2").arg(cur.size.width()).arg(cur.size.height());
    const QStringList items = which == 0 ? formatItems(dev)
                            : which == 1 ? resolutionItems(dev, cur.format)
                                         : rateItems(dev, cur.format, cur.size);
    if (items.isEmpty())
        return;

    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->setFont(Theme::uiFont(8));
    for (const QString& item : items) {
        QAction* act = menu->addAction(item);
        act->setCheckable(true);
        act->setChecked((which == 0 && item == cur.format)
                        || (which == 1 && item == resText)
                        || (which == 2
                            && item == QStringLiteral("%1 fps").arg(cur.fps)));
        // The pick only changes the SELECTED mode of that row; the host
        // decides how to apply it (re-open a live stream / persist).
        connect(act, &QAction::triggered, this, [this, sub, key, which, item] {
            int d = -1;
            for (int i = 0; i < m_devices[sub].size(); ++i) {
                if (m_devices[sub][i].key == key) {
                    d = i;
                    break;
                }
            }
            if (d < 0 || m_devices[sub][d].modes.isEmpty())
                return;
            DeviceEntry& entry = m_devices[sub][d];
            const DeviceEntry::Mode curMode =
                entry.modes.at(qBound(0, entry.modeIndex,
                                      entry.modes.size() - 1));
            // The three combos are DEPENDENT: a format pick keeps the
            // nearest matching resolution/rate; resolution/rate picks are
            // constrained to the current format.
            int pick = -1;
            if (which == 0) {
                for (int i = 0; i < entry.modes.size(); ++i) {
                    if (entry.modes[i].format != item)
                        continue;
                    if (pick < 0 || entry.modes[i].size == curMode.size)
                        pick = i;
                    if (entry.modes[i].size == curMode.size
                        && entry.modes[i].fps == curMode.fps)
                        break;
                }
            } else if (which == 1) {
                const QStringList wh = item.split(QLatin1Char('x'));
                const QSize size(wh.value(0).toInt(), wh.value(1).toInt());
                for (int i = 0; i < entry.modes.size(); ++i) {
                    if (entry.modes[i].format == curMode.format
                        && entry.modes[i].size == size) {
                        pick = i;
                        break;
                    }
                }
            } else {
                const int fps = item.split(QLatin1Char(' ')).value(0).toInt();
                for (int i = 0; i < entry.modes.size(); ++i) {
                    if (entry.modes[i].format == curMode.format
                        && entry.modes[i].size == curMode.size
                        && entry.modes[i].fps == fps) {
                        pick = i;
                        break;
                    }
                }
            }
            if (pick < 0 || pick == entry.modeIndex)
                return;
            entry.modeIndex = pick;
            update();
            emit deviceModeSelected(sub, key, entry.modes[pick].format,
                                    entry.modes[pick].size,
                                    entry.modes[pick].fps);
        });
    }
    menu->popup(mapToGlobal(anchor.bottomLeft()));
}

// The list geometry: Online (type) + its three subtype rows, then
// Video and Picture — each followed by its FILE leaves. Shared by
// paintEvent() and the hit-test.
QVector<SourceControlView::Row> SourceControlView::rowsGeometryAt(int scroll) const
{
    QVector<Row> rows;
    const int x0 = 8, w = width() - 16;
    int y = contentTop() + 2 - scroll;
    // Device rows are 20 px: the three mode combos (format / resolution /
    // rate) need a 14 px face inside the row.
    const int kTypeH = 22, kSubH = 18, kDevH = 20, kFileH = 17;
    rows.append({Online, -1, -1, -1, QRect(x0, y, w, kTypeH)});
    y += kTypeH;
    for (int s = 0; s < SubCount; ++s) {
        if (s == Social && !m_socialAvailable)
            continue;
        rows.append({Online, s, -1, -1, QRect(x0 + 14, y, w - 14, kSubH)});
        y += kSubH;
        // Discovered devices hang under their subtype (USB today): a
        // second indent level, so "Online > USB > camera" reads as one
        // tree.
        for (int d = 0; d < m_devices[s].size(); ++d) {
            rows.append({Online, s, d, -1, QRect(x0 + 28, y, w - 28, kDevH)});
            y += kDevH;
        }
    }
    y += 2;
    for (int t = Video; t < TypeCount; ++t) {
        rows.append({t, -1, -1, -1, QRect(x0, y, w, kTypeH)});
        y += kTypeH;
        // Chosen files are children of their root, one indent level (a
        // chosen file appears as a subordinate sub-branch).
        for (int d = 0; d < m_typeEntries[t].size(); ++d) {
            rows.append({t, -1, -1, d, QRect(x0 + 22, y, w - 22, kFileH)});
            y += kFileH;
        }
    }
    return rows;
}

void SourceControlView::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), Theme::Panel);

    if (m_folded)
        return;

    // ---- the COLUMN BAND (CONFIG chrome) ---------------------------
    // Two columns [Name][State] with ONE draggable separator, exactly
    // like Models: the band exists only while the desk is editable and
    // shifts the list start by 16 px (contentTop).
    if (m_deskEditable) {
        p.fillRect(QRect(0, 0, width(), kBandH), QColor(Theme::Panel2));
        p.setFont(Theme::consoleFont(8));
        p.setPen(QColor(Theme::TextDim));
        const QFontMetrics hfm(p.font());
        const QRect nameCol = columnRect(0);
        const QRect stateCol = columnRect(1);
        p.drawText(nameCol.adjusted(4, 0, -2, 0),
                   Qt::AlignVCenter | Qt::AlignLeft,
                   hfm.elidedText(QStringLiteral("Name"), Qt::ElideRight,
                                  qMax(0, nameCol.width() - 6)));
        p.drawText(stateCol.adjusted(0, 0, -1, 0),
                   Qt::AlignVCenter | Qt::AlignRight,
                   QStringLiteral("State"));
        p.setPen(QPen(Theme::Border, 1));
        p.drawLine(0, kBandH - 1, width(), kBandH - 1);
        p.drawLine(columnEdgeX(), 0, columnEdgeX(), kBandH - 1);
    }

    // Tree scroll: recompute the limit BEFORE the rows, so a window
    // shrink clamps the offset before the shifted geometry is built.
    m_scrollMax = qMax(0, listBottomUnscrolled() - listBottomPx());
    m_scroll = qBound(0, m_scroll, m_scrollMax);

    const QFont ui9 = Theme::uiFont(9);
    const QFont ui8 = Theme::uiFont(8);
    const QFontMetrics fmUi9(ui9);
    const QFontMetrics fmUi8(ui8);

    // ---- the list --------------------------------------------------
    // One width for the whole State column: the caption floor, widened
    // by the remembered CONFIG drag. Chips / the remove cross / the name
    // elision all hang off it.
    const int stateW = effectiveStateW();

    for (QRect& chip : m_fileChips)
        chip = QRect();
    for (int s = 0; s < SubCount; ++s)
        for (QRect& chip : m_subChips[s])
            chip = QRect();
    m_closeChip = QRect();
    // Clip to the scroll band: a row scrolled up must not paint over the
    // header, a row below must not bleed under the pinned panel.
    p.save();
    p.setClipRect(QRect(0, listTopPx(), width(),
                        qMax(0, listBottomPx() - listTopPx())));
    const QVector<Row> rows = rowsGeometry();
    for (const Row& row : rows) {
        const bool isFileRow = row.file >= 0;
        const bool isTypeRow = row.sub < 0 && row.device < 0 && row.file < 0;
        const bool isDeviceRow = row.device >= 0;
        // The LEAF owns the selection bar; the parent "Online" row is
        // marked by accent ink only (two highlighted rows read as two
        // selections). Video/Picture are leaves themselves; a FILE leaf
        // is selected by its active path.
        const bool selText = (row.type == m_type) &&
                             (isTypeRow ? row.type == Online : row.sub == m_sub);
        const bool selBar =
            isDeviceRow
                ? (row.type == m_type && row.sub == m_sub &&
                   m_devices[row.sub][row.device].key == m_deviceKeys[row.sub])
            : isFileRow
                ? (row.type == m_type &&
                   m_typeEntries[row.type][row.file].key
                       == m_typeKeys[row.type])
                : selText && (!isTypeRow || row.type != Online);
        QRect r = row.rect;
        if (selBar) {
            QColor bg = Theme::Panel2;
            bg.setAlphaF(0.85f);
            p.setPen(Qt::NoPen);
            p.setBrush(bg);
            p.drawRoundedRect(QRectF(r).adjusted(0, 0.5, 0, -0.5), 2.0, 2.0);
            p.setBrush(Theme::Accent);
            p.drawRect(QRectF(r.left(), r.top() + 2, 2.0, r.height() - 4));
        }
        const int textX = r.left() + (isTypeRow ? 22 : 10);
        const int stateX = r.right() - 8 - stateW;

        if (isFileRow) {
            // A chosen file under Video/Picture: its NAME, the leaf
            // state on the right. The full path belongs to the page
            // below (the bottom only describes this file).
            const DeviceEntry& entry = m_typeEntries[row.type][row.file];
            p.setFont(ui8);
            const bool active = entry.state == Running
                             || entry.state == Paused;
            p.setPen(selBar || active ? Theme::Accent : Theme::Text);
            int nameEnd = stateX - 8;
            if (selBar) {
                // Remove chip: only the SELECTED level-3 row carries it
                // (a close/cross chip appears only when it is selected).
                m_closeChip = QRect(stateX - 18, r.center().y() - 6, 12, 12);
                paintCross(p, m_closeChip, Theme::TextDim);
                nameEnd = m_closeChip.left() - 4;
            }
            const int nameW = qMax(0, nameEnd - textX);
            p.drawText(QRect(textX, r.top(), nameW, r.height()),
                       Qt::AlignVCenter | Qt::AlignLeft,
                       fmUi8.elidedText(entry.name, Qt::ElideMiddle, nameW));
            p.setPen(stateColor(entry.state));
            p.drawText(QRect(stateX, r.top(), stateW, r.height()),
                       Qt::AlignVCenter | Qt::AlignRight,
                       stateText(entry.state));
        } else if (isDeviceRow) {
            // A discovered device: three mode combos LEFT of the name,
            // then the card+bus name, then the leaf state on the right.
            // The ACTIVE leaf keeps an Accent name even when the selection
            // moved elsewhere (the active one is highlighted by colour).
            const DeviceEntry& dev = m_devices[row.sub][row.device];
            p.setFont(ui8);
            QRect combos[3];
            layoutModeCombos(r, fmUi8, dev, combos);
            int nameX = textX;
            if (combos[0].isValid()) {
                const DeviceEntry::Mode& cur = dev.modes.at(
                    qBound(0, dev.modeIndex, dev.modes.size() - 1));
                const QString res = QStringLiteral("%1x%2")
                                        .arg(cur.size.width()).arg(cur.size.height());
                paintCombo(p, combos[0], cur.format, true);
                paintCombo(p, combos[1], res, true);
                if (combos[2].isValid())
                    paintCombo(p, combos[2],
                               QStringLiteral("%1 fps").arg(cur.fps), true);
                nameX = (combos[2].isValid() ? combos[2] : combos[1]).right() + 8;
            }
            const bool active = dev.state == Running || dev.state == Paused;
            p.setPen(selBar || active ? Theme::Accent : Theme::Text);
            int nameEnd = stateX - 8;
            if (selBar) {
                m_closeChip = QRect(stateX - 18, r.center().y() - 6, 12, 12);
                paintCross(p, m_closeChip, Theme::TextDim);
                nameEnd = m_closeChip.left() - 4;
            }
            // A protected channel leads with a padlock.
            if (dev.secure) {
                const QColor ink = selBar || active ? Theme::Accent : Theme::TextDim;
                paintLock(p, QRectF(nameX, r.center().y() - 4.5, 9.0, 9.0), ink);
                nameX += 13;
            }
            const int nameW = qMax(0, nameEnd - nameX);
            p.drawText(QRect(nameX, r.top(), nameW, r.height()),
                       Qt::AlignVCenter | Qt::AlignLeft,
                       fmUi8.elidedText(dev.name, Qt::ElideRight, nameW));
            p.setPen(stateColor(dev.state));
            p.drawText(QRect(stateX, r.top(), stateW, r.height()),
                       Qt::AlignVCenter | Qt::AlignRight,
                       stateText(dev.state));
        } else if (isTypeRow) {
            paintTypeGlyph(p, row.type,
                           QPointF(r.left() + 10.0, r.center().y() + 0.5),
                           selText ? Theme::Accent : Theme::Text);
            p.setFont(ui9);
            p.setPen(selText ? Theme::Accent : Theme::Text);
            const QString name =
                row.type == Online ? QStringLiteral("Online")
                : row.type == Video ? QStringLiteral("Video")
                                    : QStringLiteral("Picture");
            const int nameW = fmUi9.horizontalAdvance(name);
            p.drawText(QRect(textX, r.top(), nameW + 2, r.height()),
                       Qt::AlignVCenter | Qt::AlignLeft, name);
            if (row.type != Online) {
                // SELECTED root: the "Choose …" chip pops up in the row
                // (clicking the root row pops a "Choose file" icon) — the
                // whole file selection lives here, no extra band buttons.
                QRect chip;
                if (row.type == m_type) {
                    const QString choose =
                        row.type == Video ? QStringLiteral("Choose video…")
                                          : QStringLiteral("Choose picture…");
                    const int chipW = fmUi8.horizontalAdvance(choose) + 12;
                    chip = QRect(stateX - chipW - 6,
                                 r.center().y() - 6, chipW, 13);
                    m_fileChips[row.type] = chip;
                }
                const Leaf& leaf = m_types[row.type];
                const int detailX = textX + nameW + 8;
                const int detailW = qMax(0, (chip.isValid() ? chip.left()
                                                           : stateX)
                                                - detailX - 8);
                if (!leaf.detail.isEmpty()) {
                    p.setFont(ui8);
                    p.setPen(Theme::TextDim);
                    p.drawText(QRect(detailX, r.top(), detailW, r.height()),
                               Qt::AlignVCenter | Qt::AlignLeft,
                               fmUi8.elidedText(leaf.detail, Qt::ElideMiddle,
                                                detailW));
                }
                p.setPen(stateColor(leaf.state));
                p.drawText(QRect(stateX, r.top(), stateW, r.height()),
                           Qt::AlignVCenter | Qt::AlignRight,
                           stateText(leaf.state));
                if (chip.isValid()) {
                    const QString choose =
                        row.type == Video ? QStringLiteral("Choose video…")
                                          : QStringLiteral("Choose picture…");
                    paintChip(p, chip, choose, true);
                }
            }
        } else {
            const Leaf& leaf = m_subs[row.sub];
            static const char* kSubNames[SubCount] = {"CSI-2", "USB", "IP",
                                                      "SOCIAL"};
            p.setFont(ui8);
            p.setPen(selText ? Theme::Accent : Theme::Text);
            const QString name = QLatin1String(kSubNames[row.sub]);
            const int nameW = fmUi8.horizontalAdvance(name);
            p.drawText(QRect(textX, r.top(), nameW + 2, r.height()),
                       Qt::AlignVCenter | Qt::AlignLeft, name);

            // Action chips of the subtype row: USB has Scan; IP has
            // Scan + Manual. They sit to the RIGHT of the row, just before
            // the state column; the status word ("not found" / "found 2
            // cams") uses the free gap between the name and the chips.
            QRect scanChip;
            QRect manualChip;
            int chipLeft = stateX;
            auto placeChip = [&](const QString& label, bool enabled) {
                const int cw = fmUi8.horizontalAdvance(label) + 14;
                const QRect rChip(chipLeft - cw, r.center().y() - 6, cw, 13);
                chipLeft = rChip.left() - 6;
                paintChip(p, rChip, label, enabled);
                return rChip;
            };
            const bool busy = m_subBusy[row.sub];
            if (row.sub == Ip) {
                manualChip = placeChip(QStringLiteral("Manual"), !busy);
                scanChip = placeChip(QStringLiteral("Scan"), !busy);
            } else if (row.sub == Usb || row.sub == Csi2) {
                // CSI-2 scans the media graphs the same way USB scans
                // /dev/video* (the same row style).
                scanChip = placeChip(QStringLiteral("Scan"), !busy);
            } else if (row.sub == Social) {
                // No Scan: a live web stream is added by pasting its URL.
                manualChip = placeChip(QStringLiteral("Manual"), !busy);
            }
            if (row.sub == Ip) {
                m_subChips[Ip][Scan] = scanChip;
                m_subChips[Ip][Manual] = manualChip;
            } else if (row.sub == Usb || row.sub == Csi2) {
                m_subChips[row.sub][Scan] = scanChip;
            } else if (row.sub == Social) {
                m_subChips[Social][Manual] = manualChip;
            }

            const int detailX = textX + nameW + 8;
            const int detailW = qMax(0, chipLeft - detailX - 4);
            p.setPen(Theme::TextDim);
            p.drawText(QRect(detailX, r.top(), detailW, r.height()),
                       Qt::AlignVCenter | Qt::AlignLeft,
                       fmUi8.elidedText(leaf.detail, Qt::ElideMiddle, detailW));
            p.setPen(stateColor(leaf.state));
            p.drawText(QRect(stateX, r.top(), stateW, r.height()),
                       Qt::AlignVCenter | Qt::AlignRight,
                       stateText(leaf.state));
        }
    }
    p.restore();

    // The scroll position as a thin rail on the right edge of the band:
    // without it a scrolled tree reads as "the list just starts lower".
    if (m_scrollMax > 0) {
        const int top = listTopPx();
        const int band = qMax(0, listBottomPx() - top);
        const int th = qBound(18, int(qreal(band) * band / (band + m_scrollMax)),
                              band);
        const int ty = top + int(qreal(band - th) * m_scroll / m_scrollMax);
        QColor rail = Theme::TextDim;
        rail.setAlpha(70);
        p.setPen(Qt::NoPen);
        p.setBrush(rail);
        p.drawRoundedRect(QRect(width() - 4, ty, 2, th), 1, 1);
    }
}

void SourceControlView::mousePressEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton) {
        if (auto* fr = hostFrame(this))
            fr->forwardChromePress(mapTo(fr, e->position().toPoint()));
        return;
    }
    const QPoint pos = e->position().toPoint();

    // Column separator (CONFIG only): a press starts the width drag and
    // is NOT forwarded to the frame — the window must not start moving.
    // Must run BEFORE the band gate: the separator lives in the band,
    // above listTopPx().
    if (edgeAt(pos) > 0) {
        m_dragEdge = 1;
        m_dragX = pos.x();
        m_dragW = effectiveStateW();
        setCursor(Qt::SplitHCursor);
        return;
    }

    // Only the VISIBLE band of the tree takes list/chip clicks: a chip
    // scrolled out of the band has no pixels under the cursor.
    if (pos.y() < listTopPx() || pos.y() >= listBottomPx()) {
        if (auto* fr = hostFrame(this))
            fr->forwardChromePress(mapTo(fr, e->position().toPoint()));
        return;
    }

    // Chips sit INSIDE their painted rows, so they must be hit-tested
    // first — otherwise the row branch swallows every chip click (for
    // example "Choose video…" would select the row instead of opening the
    // dialog).
    for (int t = Video; t < TypeCount; ++t) {
        if (m_fileChips[t].isValid()
            && m_fileChips[t].adjusted(-2, -2, 2, 2).contains(pos)) {
            emit browseRequested(t);
            return;
        }
    }
    // Sub-row action chips (USB Scan, IP Scan/Manual): inside the painted
    // subtype row, so they beat the row click. A busy chip is inert.
    for (int s = 0; s < SubCount; ++s) {
        for (int a = 0; a < SubActionCount; ++a) {
            const QRect chip = m_subChips[s][a];
            if (!chip.isValid() || !chip.adjusted(-2, -2, 2, 2).contains(pos))
                continue;
            if (!m_subBusy[s])
                emit subActionRequested(s, a);
            return;
        }
    }

    // Device mode combos (format / resolution / rate) sit LEFT of the
    // device name; a click opens the value menu instead of selecting
    // the row.
    {
        const QFontMetrics fm(Theme::uiFont(8));
        for (const Row& row : rowsGeometry()) {
            if (row.device < 0)
                continue;
            const DeviceEntry& dev = m_devices[row.sub][row.device];
            QRect combos[3];
            layoutModeCombos(row.rect, fm, dev, combos);
            for (int c = 0; c < 3; ++c) {
                if (combos[c].isValid()
                    && combos[c].adjusted(-1, -1, 1, 1).contains(pos)) {
                    openModeMenu(row.sub, dev.key, c, combos[c]);
                    return;
                }
            }
        }
    }

    // Remove chip of the selected level-3 leaf.
    if (m_closeChip.isValid()
        && m_closeChip.adjusted(-2, -2, 2, 2).contains(pos)) {
        if (m_type != Online)
            emit removeEntryRequested(m_type, -1, m_typeKeys[m_type]);
        else if (!m_deviceKeys[m_sub].isEmpty())
            emit removeEntryRequested(Online, m_sub, m_deviceKeys[m_sub]);
        return;
    }

    // The header widgets claim their own events; reaching here means
    // the press landed on the painted surface (list / band / chrome).
    for (const Row& row : rowsGeometry()) {
        if (!row.rect.contains(pos))
            continue;
        if (row.file >= 0) {
            // A chosen file: switch the ACTIVE one (the host re-opens it
            // through the same seam a fresh browse uses).
            m_type = static_cast<Type>(row.type);
            m_typeKeys[row.type] = m_typeEntries[row.type][row.file].key;
            update();
            emit typeEntrySelected(row.type, m_typeKeys[row.type]);
            return;
        }
        if (row.device >= 0) {
            // The host learns which camera was picked: it probes the
            // node and fills the details panel; Start arms for it.
            m_type = static_cast<Type>(row.type);
            m_sub = static_cast<Sub>(row.sub);
            m_deviceKeys[row.sub] = m_devices[row.sub][row.device].key;
            update();
            emit deviceSelected(int(m_sub), m_deviceKeys[row.sub]);
            return;
        }
        setSelection(static_cast<Type>(row.type),
                     row.sub < 0 ? m_sub : static_cast<Sub>(row.sub));
        return;
    }
    // Anything unclaimed is the host frame's (chip / drag / ring).
    if (auto* fr = hostFrame(this))
        fr->forwardChromePress(mapTo(fr, e->position().toPoint()));
}

void SourceControlView::mouseMoveEvent(QMouseEvent* e)
{
    const QPoint pos = e->position().toPoint();
    // Column separator drag (CONFIG only): the divider is the LEFT edge
    // of the State column, so dragging left widens it.
    if (m_dragEdge > 0) {
        if (e->buttons() & Qt::LeftButton) {
            const int minW = stateWMin();
            const int dx = pos.x() - m_dragX;
            m_stateW = qBound(minW, m_dragW - dx,
                              qMax(minW, width() / 2));
            update();
            return;
        }
        m_dragEdge = 0;   // the button was lost without a release event
    }
    // The separator grip is the standard split cursor and must beat the
    // frame's chrome cursor (the band below the strip is plain body, so
    // the mirror below would overwrite it with the arrow).
    if (edgeAt(pos) > 0) {
        m_hoverSplit = true;
        setCursor(Qt::SplitHCursor);
        return;
    }
    if (m_hoverSplit) {
        m_hoverSplit = false;
        unsetCursor();
    }
    if (auto* fr = hostFrame(this)) {
        const QPoint p = mapTo(fr, pos);
        fr->forwardChromeMove(p, e->buttons());
        setCursor(fr->chromeCursorAt(p));
        return;
    }
    QWidget::mouseMoveEvent(e);
}

void SourceControlView::mouseReleaseEvent(QMouseEvent* e)
{
    if (m_dragEdge > 0 && e->button() == Qt::LeftButton) {
        m_dragEdge = 0;
        // The width is part of the remembered desk (the Models columns
        // persist the same way).
        QSettings().setValue(QStringLiteral("source/colState"), m_stateW);
        const QPoint pos = e->position().toPoint();
        m_hoverSplit = edgeAt(pos) > 0;
        if (!m_hoverSplit)
            unsetCursor();
        update();
        return;
    }
    if (auto* fr = hostFrame(this))
        fr->forwardChromeRelease(mapTo(fr, e->position().toPoint()));
}

void SourceControlView::wheelEvent(QWheelEvent* e)
{
    // The tree scrolls; the pinned panel does its own thing (a child
    // widget gets the event first). Nothing to scroll -> let the wheel
    // propagate (the desk/shell may want it).
    if (m_folded || m_scrollMax <= 0) {
        e->ignore();
        return;
    }
    const int delta = e->pixelDelta().y() != 0
                          ? e->pixelDelta().y()
                          : e->angleDelta().y() / 120 * 51;   // ~3 rows
    if (delta == 0) {
        e->ignore();
        return;
    }
    setScrollOffset(m_scroll - delta);
    e->accept();
}

void SourceControlView::leaveEvent(QEvent* e)
{
    // Leaving drops the separator hover grip (a drag in flight keeps its
    // SplitHCursor until the release).
    if (m_dragEdge <= 0) {
        m_hoverSplit = false;
        unsetCursor();
    }
    if (auto* fr = hostFrame(this))
        fr->forwardChromeLeave();
    QWidget::leaveEvent(e);
}

bool SourceControlView::eventFilter(QObject* o, QEvent* e)
{
    chromeFilter(o, e);
    return QWidget::eventFilter(o, e);
}

// The chrome claim over the header widgets — the LogView mechanism:
// a frame-owned point (ring / chip corner) forwards the event and eats
// it there, elsewhere the child keeps it and only the hover cursor is
// mirrored (the frame's setCursor never reaches content pixels).
void SourceControlView::chromeFilter(QObject* o, QEvent* e)
{
    const auto* me = dynamic_cast<const QMouseEvent*>(e);
    QWidget* w = qobject_cast<QWidget*>(o);
    if (!me || !w)
        return;
    WorkspaceWindow* fr = hostFrame(this);
    if (!fr)
        return;
    const QPoint p = w->mapTo(fr, me->position().toPoint());
    switch (e->type()) {
    case QEvent::MouseButtonPress:
        if (!fr->isChromePoint(p))
            return;
        m_chromePress = true;
        fr->forwardChromePress(p);
        e->accept();
        break;
    case QEvent::MouseMove:
        if (m_chromePress) {
            fr->forwardChromeMove(p, me->buttons());
            e->accept();
            break;
        }
        if (fr->isChromePoint(p))
            w->setCursor(fr->chromeCursorAt(p));
        else if (w->cursor().shape() != Qt::ArrowCursor)
            w->setCursor(Qt::ArrowCursor);
        break;
    case QEvent::MouseButtonRelease:
        if (m_chromePress) {
            m_chromePress = false;
            fr->forwardChromeRelease(p);
            e->accept();
        }
        break;
    default:
        break;
    }
}

} // namespace evision
