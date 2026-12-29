#include "workspace/Workspace.h"
#include "workspace/WorkspaceWindow.h"
#include "workspace/WindowRegistry.h"
#include "theme/Theme.h"

#include <QCoreApplication>
#include <QEvent>
#include <QMouseEvent>
#include <QPainter>

namespace evision {

namespace {
// A window may extend off the canvas, but never less than this stays
// visible (dragging near the edge must not lose the window).
constexpr int kMinVisible = 24;
constexpr int kMinWidth = 240;
constexpr int kMinHeight = 120;
}

Workspace::Workspace(WindowRegistry* registry, QWidget* parent)
    : QWidget(parent)
    , m_registry(registry)
{
    setContentsMargins(0, 0, 0, 0);
    setAutoFillBackground(true);
    // Global body-press filter (see eventFilter): only active while a
    // qApp exists (bare test apps without a QCoreApplication skip it).
    if (QCoreApplication* app = qApp)
        app->installEventFilter(this);
}

Workspace::~Workspace()
{
    if (QCoreApplication* app = qApp)
        app->removeEventFilter(this);
}

// Catch a mouse press ANYWHERE and, if it landed inside one of our
// frames, re-emit that frame's activateRequested so the Workspace's
// existing connection raises it. The walk stops at the first
// WorkspaceWindow ancestor; a press outside every frame (main chrome,
// menus, dialogs) finds none and does nothing.
bool Workspace::eventFilter(QObject* obj, QEvent* e)
{
    if (e->type() == QEvent::MouseButtonPress) {
        QWidget* w = qobject_cast<QWidget*>(obj);
        while (w) {
            if (auto* fr = qobject_cast<WorkspaceWindow*>(w)) {
                fr->activateRequested();
                break;
            }
            w = w->parentWidget();
        }
    }
    return false;
}

QRect Workspace::innerRect() const { return contentsRect(); }

void Workspace::setTraceMonitor(FrameTraceMonitor* monitor)
{
    m_traceMonitor = monitor;
    for (auto it = m_windows.begin(); it != m_windows.end(); ++it)
        if (auto* frame = qobject_cast<WorkspaceWindow*>(it->widget))
            frame->setTraceMonitor(monitor);
}

QString Workspace::createWindow(const QString& typeId, const QRect& rect)
{
    if (!m_registry || !m_registry->hasType(typeId))
        return QString();

    const QString id =
        typeId + QStringLiteral("#%1").arg(m_registry->nextInstanceId(typeId));

    QWidget* content = m_registry->createContent(typeId, this);
    auto* frame = new WorkspaceWindow(this, id, m_registry->typeTitle(typeId), content);
    // Trace connector seam: a frame born AFTER the monitor was installed
    // inherits it too (future compute-module windows need no host call).
    frame->setTraceMonitor(m_traceMonitor);
    frame->setGeometry(clampedRect(rect));
    frame->show();

    connect(frame, &WorkspaceWindow::activateRequested, this, [this, id] {
        raiseWindow(id);
    });
    connect(frame, &WorkspaceWindow::closeRequested, this, [this, id] {
        closeWindow(id);
    });

    WindowInfo info;
    info.widget = frame;
    info.guest = m_locked;         // born mid-lock -> guest
    info.type = typeId;           // persistence + "already open" menu checks
    m_windows.insert(id, info);
    m_zOrder.removeAll(id);
    m_zOrder.append(id);
    activate(id);
    syncActive(id);
    syncEditable(id);
    emit windowsChanged();
    emit countChanged(m_zOrder.size());
    return id;
}

bool Workspace::editable(const QString& id) const
{
    auto it = m_windows.constFind(id);
    if (it == m_windows.constEnd())
        return false;
    // ONE global freeze control:
    // unlocked -> all windows free; locked -> frozen. A window born
    // under the lock is a guest: editable until the next freeze
    // activation (setLocked(true) resets the guest flags).
    if (m_locked && !it->guest)
        return false;
    return true;
}

bool Workspace::isWindowEditable(const QString& id) const { return editable(id); }

QWidget* Workspace::contentOf(const QString& id) const
{
    if (auto* fr = qobject_cast<WorkspaceWindow*>(window(id)))
        return fr->contentWidget();
    return nullptr;
}

void Workspace::syncActive(const QString& id)
{
    for (auto it = m_windows.begin(); it != m_windows.end(); ++it)
        if (auto* fr = qobject_cast<WorkspaceWindow*>(it->widget))
            fr->setActive(it.key() == id);
}

void Workspace::syncEditable(const QString& id)
{
    auto it = m_windows.find(id);
    if (it == m_windows.end())
        return;
    if (auto* fr = qobject_cast<WorkspaceWindow*>(it->widget))
        fr->setEditable(isWindowEditable(id));
}

QRect Workspace::clampedRect(const QRect& r) const
{
    const QRect inner = innerRect();
    QRect g(r);
    g.setWidth(qMax(g.width(), kMinWidth));
    g.setHeight(qMax(g.height(), kMinHeight));

    int xMin = inner.left() - (g.width() - kMinVisible);
    int xMax = inner.right() - kMinVisible;
    // TOP EDGE IS SACRED (a sub-window header above the top edge cannot
    // be closed or moved): the frame
    // header is the only handle a bodyless frame has, so its top must
    // never leave the canvas. The bottom may overhang (body clipped,
    // header still grabbable).
    int yMin = inner.top();
    int yMax = inner.bottom() - kMinVisible;
    if (xMax < xMin) { xMin = xMax = inner.left(); }   // canvas < min size
    if (yMax < yMin) { yMin = yMax = inner.top(); }
    g.moveTopLeft(QPoint(qBound(xMin, g.x(), xMax), qBound(yMin, g.y(), yMax)));
    return g;
}

void Workspace::moveWindow(const QString& id, const QPoint& topLeft)
{
    auto it = m_windows.find(id);
    if (it == m_windows.end() || !editable(id))
        return;
    QRect r = it->widget->geometry();
    r.moveTopLeft(topLeft);
    it->widget->setGeometry(clampedRect(r));
}

void Workspace::resizeWindow(const QString& id, const QSize& size)
{
    auto it = m_windows.find(id);
    if (it == m_windows.end() || !editable(id))
        return;
    QRect r = it->widget->geometry();
    r.setSize(size);
    it->widget->setGeometry(clampedRect(r));
}

void Workspace::setWindowRect(const QString& id, const QRect& rect)
{
    auto it = m_windows.find(id);
    if (it == m_windows.end() || !editable(id))
        return;
    it->widget->setGeometry(clampedRect(rect));
}

void Workspace::arrangeCascade()
{
    const QRect inner = innerRect();
    if (inner.width() < kMinWidth || inner.height() < kMinHeight)
        return;
    constexpr int kStep = 28;
    int i = 0;
    for (const QString& id : m_zOrder) {
        auto it = m_windows.find(id);
        if (it == m_windows.end())
            continue;
        QWidget* w = it->widget;
        // Keep each frame's own size, but never larger than the canvas:
        // a rescued window must land FULLY reachable.
        QSize s(qMin(w->width(), inner.width()),
                qMin(w->height(), inner.height()));
        s.setWidth(qMax(s.width(), kMinWidth));
        s.setHeight(qMax(s.height(), kMinHeight));
        const int off = kStep * (i % 12);
        QRect g(QPoint(inner.left() + off, inner.top() + off), s);
        w->setGeometry(clampedRect(g));
        ++i;
    }
}

void Workspace::raiseWindow(const QString& id)
{
    auto it = m_windows.find(id);
    if (it == m_windows.end())
        return;
    m_zOrder.removeAll(id);
    m_zOrder.append(id);
    it->widget->raise();
    activate(id);
    syncActive(id);
}

void Workspace::activate(const QString& id)
{
    if (id == m_active)
        return;
    m_active = id;
    emit activeChanged(id);
}

void Workspace::closeWindow(const QString& id)
{
    auto it = m_windows.find(id);
    if (it == m_windows.end() || !editable(id))
        return;
    doClose(id);
}

void Workspace::closeWindowForced(const QString& id)
{
    doClose(id);
}

// The shared close body (gate-free). closeWindow() runs it behind the
// editable() gate (the frame's ×-chip / strip button channel);
// closeWindowForced() runs it directly — the main-chrome (☰ menu)
// channel, active in both desk states.
void Workspace::doClose(const QString& id)
{
    auto it = m_windows.find(id);
    if (it == m_windows.end())
        return;
    it->widget->deleteLater();
    m_windows.erase(it);
    m_zOrder.removeAll(id);
    if (m_active == id)
        m_active = m_zOrder.isEmpty() ? QString() : m_zOrder.last();
    syncActive(m_active);   // remaining frames mirror the new active state
    emit windowsChanged();
    emit countChanged(m_zOrder.size());
    emit activeChanged(m_active);
}

QStringList Workspace::windowIds() const { return m_zOrder; }

QWidget* Workspace::window(const QString& id) const
{
    auto it = m_windows.constFind(id);
    return it != m_windows.constEnd() ? it->widget : nullptr;
}

QVector<QRect> Workspace::otherWindows(const QString& exclude) const
{
    QVector<QRect> out;
    for (auto it = m_windows.cbegin(); it != m_windows.cend(); ++it)
        if (it.key() != exclude)
            out << it->widget->geometry();
    return out;
}

QString Workspace::typeOfWindow(const QString& id) const
{
    auto it = m_windows.constFind(id);
    return it != m_windows.constEnd() ? it->type : QString();
}

QRect Workspace::windowRect(const QString& id) const
{
    if (auto* w = window(id))
        return w->geometry();
    return QRect();
}

void Workspace::setGridEnabled(bool on)
{
    if (m_gridEnabled == on)
        return;
    m_gridEnabled = on;
    update();
}

void Workspace::setGridCell(int px)
{
    m_gridCell = qMax(8, px);
    update();
}

void Workspace::setLocked(bool on)
{
    const bool was = m_locked;
    m_locked = on;
    if (on) {
        // Freezing point: every window (guests included) is now frozen,
        // and the CURRENT z-order (occlusion) is captured — an acceptable
        // layout has its order remembered; Plan 2 persists it.
        for (auto it = m_windows.begin(); it != m_windows.end(); ++it)
            it->guest = false;
        m_frozenOrder = m_zOrder;
    }
    if (on != was)
        emit lockChanged(on);
    for (const QString& wid : m_zOrder)
        syncEditable(wid);   // frames mirror the frozen/alive button state
    update();                // desk repaints: unfrozen = brighter bg + grid
}

// ------------------------------------------------------------------ #
// Desk input: a click on the BARE DESK — the grid backdrop — clears
// the active highlight: after it, NO sub-window is active. Only a
// truly empty-desk click reaches this handler: the frames CONSUME
// their own presses (WorkspaceWindow::mousePressEvent calls
// e->accept()), so a sub-window click can no longer fall through here
// and wipe the active highlight mid-live-mode (the bright yellow frame
// around the sub-window disappeared in the unfrozen mode — the ring's
// drawing was always full-perimeter; the bug was that m_active was
// cleared on every frame click, so it never survived).
// ------------------------------------------------------------------ #
void Workspace::mousePressEvent(QMouseEvent* e)
{
    if (e->button() == Qt::LeftButton) {
        clearActive();
        e->accept();
        return;
    }
    QWidget::mousePressEvent(e);
}

void Workspace::clearActive()
{
    if (m_active.isEmpty())
        return;
    m_active.clear();
    syncActive(QString());      // every frame -> inactive
    emit activeChanged(QString());
}

void Workspace::paintEvent(QPaintEvent* e)
{
    QPainter p(this);
    // Semantics: both desk states are LIVE and
    // working — locked-in-place is the window's WORKING/functional state;
    // unlocked = the same desk with LAYOUT EDITING (config mode) on top,
    // i.e. limited functionality. So: unlocked = a slight lift + visible
    // grid ("arrange me"); frozen = plain neutral surface, no darkening
    // (an alarm-red/dark desk would read as "broken"). The frozen-state
    // signal lives on the frames (accent borders) and the header button
    // (accent "Unfreeze"), not on the background.
    const bool live = !m_locked;
    p.fillRect(rect(), live ? Theme::Bg.lighter(112) : Theme::Bg);
    if (!m_gridEnabled)
        return;

    QColor grid = Theme::Border;
    // Grid alpha (the grid was almost invisible, made a little
    // brighter): the old 110/24 — on the #15171B desk the frozen 24
    // blended to ~2 contrast points, i.e. invisible. A LITTLE brighter,
    // not loud: 150/60.
    grid.setAlpha(live ? 150 : 60);
    p.setPen(grid);
    for (int x = 0; x < width(); x += m_gridCell)
        p.drawLine(x, 0, x, height() - 1);
    for (int y = 0; y < height(); y += m_gridCell)
        p.drawLine(0, y, width() - 1, y);

    // Desk LIMIT (in the unlocked state the window boundary should be a
    // little more visible — it is hard to see how far sub-windows can be
    // moved): a 1 px boundary line at the edge
    // of the desk. In the live (config) mode it reads BRIGHTER — it
    // is the "you can move your windows up to here" line; in the
    // frozen (working) mode the geometry is fixed anyway, so the
    // boundary goes dimmer.
    p.setPen(live ? Theme::Border.lighter(170) : Theme::Border.darker(140));
    p.drawRect(rect().adjusted(0, 0, -1, -1));
}

} // namespace evision
