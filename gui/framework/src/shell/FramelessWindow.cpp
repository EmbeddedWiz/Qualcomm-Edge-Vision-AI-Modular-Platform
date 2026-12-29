#include "shell/FramelessWindow.h"
#include "shell/TitleBar.h"
#include "theme/Theme.h"

#include <QVBoxLayout>
#include <QPainter>
#include <QPainterPath>
#include <QMouseEvent>

#ifdef Q_OS_WIN
#  include <dwmapi.h>
#  include <windows.h>
#endif

namespace evision {

FramelessWindow::FramelessWindow(QWidget* parent, Qt::WindowFlags flags)
    : QWidget(parent, flags)
{
    setAttribute(Qt::WA_StyledBackground, true);
    setMouseTracking(true);
    auto* lay = new QVBoxLayout(this);
    // The kEdgeHit ring belongs to the WINDOW, not the children: without
    // these margins every press in the 5 px edge zone lands on a child
    // (title bar / content) and the edge-resize below never fires
    // (window resizing does not work).
    lay->setContentsMargins(kEdgeHit, kEdgeHit, kEdgeHit, kEdgeHit);
    lay->setSpacing(0);

#ifdef Q_OS_WIN
    // Keep the native DWM drop shadow on a borderless window. This is
    // the single platform-specific hook; the Linux build skips it and
    // just paints a 1px border instead.
    MARGINS m = {-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea((HWND)winId(), &m);
#endif
}

FramelessWindow::~FramelessWindow() = default;

void FramelessWindow::setTitleBar(TitleBar* bar)
{
    m_titleBar = bar;
    if (bar)
        bar->setParent(this);
    auto* lay = qobject_cast<QVBoxLayout*>(layout());
    if (lay && bar)
        lay->insertWidget(0, bar);
}

void FramelessWindow::setContentWidget(QWidget* w)
{
    m_content = w;
    if (w)
        w->setParent(this);
    auto* lay = qobject_cast<QVBoxLayout*>(layout());
    if (lay && w)
        lay->addWidget(w, 1);
}

void FramelessWindow::nudgeWindow(int dx, int dy)
{
    move(mapToGlobal(QPoint(0, 0)) + QPoint(dx, dy));
}

void FramelessWindow::moveToGlobal(const QPoint& p)
{
    move(p);
}

void FramelessWindow::setDeskDrag(bool on)
{
    if (m_deskDrag == on)
        return;
    m_deskDrag = on;
    if (m_content) {
        if (on)
            m_content->installEventFilter(this);
        else
            m_content->removeEventFilter(this);
    }
}

// Headerless demo mode: a LEFT press on the EMPTY desk background
// (no frame under the cursor) starts a press-and-hold drag of the
// whole window; any press on a frame is left to the frame.
bool FramelessWindow::eventFilter(QObject* o, QEvent* ev)
{
    if (m_deskDrag && o == m_content) {
        switch (ev->type()) {
        case QEvent::MouseButtonPress:
        case QEvent::MouseMove:
        case QEvent::MouseButtonRelease:
            break;
        default:
            return QWidget::eventFilter(o, ev);
        }
        auto* me = static_cast<QMouseEvent*>(ev);
        if (me) {
            switch (ev->type()) {
            case QEvent::MouseButtonPress:
                if (me->button() == Qt::LeftButton &&
                    !qobject_cast<QWidget*>(o)->childAt(me->position().toPoint()))
                {
                    m_deskPress = me->globalPosition().toPoint();
                    m_deskStart = pos();
                    m_content->grabMouse();   // moves keep routing here
                    setDragGlow(true);
                    return true;
                }
                break;
            case QEvent::MouseMove:
                if (m_deskPress != QPoint())
                    move(m_deskStart + (me->globalPosition().toPoint() - m_deskPress));
                break;
            case QEvent::MouseButtonRelease:
                if (m_deskPress != QPoint()) {
                    m_deskPress = QPoint();
                    setDragGlow(false);
                }
                break;
            default:
                break;
            }
        }
    }
    return QWidget::eventFilter(o, ev);
}

void FramelessWindow::toggleMaximized()
{
    if (isMaximized())
        showNormal();
    else
        showMaximized();
}

FramelessWindow::Edge FramelessWindow::edgeAt(const QPoint& local) const
{
    if (!m_resizable || isMaximized() || isMinimized())
        return Edge::None;   // no edge-resize affordance in those states
    const QRect r = rect();
    const bool L = local.x() <= kEdgeHit;
    const bool R = local.x() >= r.width() - kEdgeHit;
    const bool T = local.y() <= kEdgeHit;
    const bool B = local.y() >= r.height() - kEdgeHit;
    if (T && L) return Edge::TopLeft;
    if (T && R) return Edge::TopRight;
    if (B && L) return Edge::BottomLeft;
    if (B && R) return Edge::BottomRight;
    if (L) return Edge::Left;
    if (R) return Edge::Right;
    if (T) return Edge::Top;
    if (B) return Edge::Bottom;
    return Edge::None;
}

Qt::CursorShape FramelessWindow::cursorForEdge(Edge e)
{
    switch (e) {
    case Edge::Left:
    case Edge::Right:
    case Edge::LeftRight:   return Qt::SizeHorCursor;
    case Edge::Top:
    case Edge::Bottom:      return Qt::SizeVerCursor;
    case Edge::TopLeft:
    case Edge::BottomRight: return Qt::SizeFDiagCursor;
    case Edge::TopRight:
    case Edge::BottomLeft:  return Qt::SizeBDiagCursor;
    default:                return Qt::ArrowCursor;
    }
}

void FramelessWindow::mousePressEvent(QMouseEvent* e)
{
    // Overlap policy: press brings the window to the front.
    if (isWindow())
        raise();
    m_resizeEdge = edgeAt(e->position().toPoint());
    if (m_resizeEdge != Edge::None) {
        m_grabGlobal = e->globalPosition().toPoint();
        m_resizeStartGeom = geometry();
        setCursor(cursorForEdge(m_resizeEdge));   // keep it during the drag
        e->accept();
        return;
    }
    QWidget::mousePressEvent(e);
}

void FramelessWindow::mouseMoveEvent(QMouseEvent* e)
{
    // Hover affordance (the main window must show resize cursors on its
    // edges): the kEdgeHit ring
    // is the window's own 5 px margin, so tracking moves arrive here —
    // show the matching resize cursor, and the plain arrow off the ring.
    if (m_resizeEdge == Edge::None) {
        const Edge hover = edgeAt(e->position().toPoint());
        if (hover != Edge::None)
            setCursor(cursorForEdge(hover));
        else
            unsetCursor();   // back to the child/parent default
    }
    if (m_resizeEdge != Edge::None) {
        const QPoint d = e->globalPosition().toPoint() - m_grabGlobal;
        QRect g = m_resizeStartGeom;
        switch (m_resizeEdge) {
        case Edge::Left:   g.setLeft(g.left() + d.x()); break;
        case Edge::Right:  g.setRight(g.right() + d.x()); break;
        case Edge::Top:    g.setTop(g.top() + d.y()); break;
        case Edge::Bottom: g.setBottom(g.bottom() + d.y()); break;
        case Edge::TopLeft: g.setTop(g.top() + d.y()); g.setLeft(g.left() + d.x()); break;
        case Edge::TopRight: g.setTop(g.top() + d.y()); g.setRight(g.right() + d.x()); break;
        case Edge::BottomLeft: g.setBottom(g.bottom() + d.y()); g.setLeft(g.left() + d.x()); break;
        case Edge::BottomRight: g.setBottom(g.bottom() + d.y()); g.setRight(g.right() + d.x()); break;
        default: break;
        }
        const int minW = 320, minH = 160;
        if (g.width() < minW) g.setWidth(minW);
        if (g.height() < minH) g.setHeight(minH);
        setGeometry(g);
        e->accept();
        return;
    }
    QWidget::mouseMoveEvent(e);
}

void FramelessWindow::mouseReleaseEvent(QMouseEvent* e)
{
    if (m_resizeEdge != Edge::None) {
        m_resizeEdge = Edge::None;
        // Re-read the edge under the cursor: still on the ring -> keep
        // the resize cursor, moved off it -> drop back to the default.
        const Edge hover = edgeAt(e->position().toPoint());
        if (hover != Edge::None)
            setCursor(cursorForEdge(hover));
        else
            unsetCursor();
        e->accept();
        return;
    }
    QWidget::mouseReleaseEvent(e);
}

void FramelessWindow::leaveEvent(QEvent* e)
{
    // Off the window: no ring, no resize pointer.
    if (m_resizeEdge == Edge::None)
        unsetCursor();
    QWidget::leaveEvent(e);
}

void FramelessWindow::changeEvent(QEvent* e)
{
    QWidget::changeEvent(e);
}

void FramelessWindow::paintEvent(QPaintEvent* e)
{
    // On Linux this is the visible frame; on Windows the DWM shadow
    // already frames it, so keep the border subtle everywhere.
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, false);

    const QRect full = rect();
    p.fillRect(full, Theme::Bg);

    // Bare substrate: a faint placement grid. Shows through
    // empty dock zones / panel gaps. In float (unpinned) mode the desk
    // "lights up": brighter accent-tinted lines.
    if (m_grid && m_gridCell > 0) {
        QColor grid(m_gridGlow ? Theme::Accent : Theme::Border);
        grid.setAlpha(m_gridGlow ? 64 : 46);
        p.setPen(QPen(grid, m_gridGlow ? 1 : 1));
        for (int x = m_gridCell; x < full.width(); x += m_gridCell)
            p.drawLine(x, 0, x, full.height());
        for (int y = m_gridCell; y < full.height(); y += m_gridCell)
            p.drawLine(0, y, full.width(), y);
    }

    p.setRenderHint(QPainter::Antialiasing);
    QRect r = full.adjusted(0, 0, -1, -1);
    if (m_3dEdge) {
        // Thicker 3D edge: light bevel top/left, dark bevel bottom/right,
        // keyline around the content. Painted in the kEdgeHit ring that
        // belongs to this window, so children never cover it.
        const int t = 3;
        p.fillRect(QRect(0, 0, full.width(), t), Theme::Border.lighter(170));
        p.fillRect(QRect(0, 0, t, full.height()), Theme::Border.lighter(170));
        p.fillRect(QRect(0, full.height() - t, full.width(), t), Theme::Border.darker(180));
        p.fillRect(QRect(full.width() - t, 0, t, full.height()), Theme::Border.darker(180));
        p.setPen(QPen(Theme::Border, 1));
        p.setBrush(Qt::NoBrush);
        p.drawRect(t, t, full.width() - 2 * t - 1, full.height() - 2 * t - 1);
    } else if (m_dragGlow) {
        // Soft accent halo around the window while it is being moved.
        QColor halo = Theme::Accent;
        halo.setAlpha(56);
        p.setPen(Qt::NoPen);
        p.setBrush(halo);
        p.drawRoundedRect(full.adjusted(-3, -3, 3, 3), 5, 5);
        p.setPen(QPen(Theme::Accent, 2));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(full.adjusted(-1, -1, 1, 1), 3, 3);
    } else {
        p.setPen(QPen(m_gridGlow ? Theme::Accent : Theme::Border, 1));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(r, 2, 2);
    }
    QWidget::paintEvent(e);
}

} // namespace evision
