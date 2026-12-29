#pragma once

#include <QWidget>
#include <QPoint>

namespace evision {

class TitleBar;

// ------------------------------------------------------------------ #
// Base for every top-level window in the console: the main window and
// any floating (detached) dock window. Frameless so the title bar is
// our own (minimal height, custom elements -> maximum screen area).
//
// Cross-platform: shadow is a Windows-only DWM hint, guarded below;
// on Linux we fall back to a thin painted border. No Windows API
// touches the general code path.
// ------------------------------------------------------------------ #
class FramelessWindow : public QWidget {
    Q_OBJECT
public:
    explicit FramelessWindow(QWidget* parent = nullptr, Qt::WindowFlags flags = Qt::FramelessWindowHint);
    ~FramelessWindow() override;

    void setTitleBar(TitleBar* bar);   // owns the bar's layout slot (not parent)
    void setContentWidget(QWidget* w);
    QWidget* contentWidget() const { return m_content; }
    TitleBar* titleBar() const { return m_titleBar; }

    void setResizable(bool on) { m_resizable = on; }
    bool isResizable() const { return m_resizable; }

    // Bare substrate: a faint cell grid painted behind the
    // dock content so empty zones read as a placement grid. Gaps
    // between opaque panels let the grid show through.
    void setGrid(bool on, int cellPx = 32) { m_grid = on; m_gridCell = cellPx; update(); }
    bool gridEnabled() const { return m_grid; }
    // Float mode: the desk grid "lights up" (brighter, accent tint).
    void setGridGlow(bool on) { m_gridGlow = on; update(); }
    // Accent border glow while the window is being moved.
    void setDragGlow(bool on) { m_dragGlow = on; update(); }

    // Slightly thicker 3D window edge: a light top/left bevel and a
    // dark bottom/right bevel painted inside the kEdgeHit ring.
    void set3DEdge(bool on) { m_3dEdge = on; update(); }
    bool edge3D() const { return m_3dEdge; }

    // Headerless demo mode: press-and-hold on the EMPTY
    // desk background drags the whole top-level window. Frames still
    // get their own press handling; only the background is free.
    void setDeskDrag(bool on);
    bool deskDrag() const { return m_deskDrag; }

    // Maximize / restore (frameless-safe: remembers the normal geom).
    void toggleMaximized();

    // Move helpers used by TitleBar during its drag logic.
    void nudgeWindow(int dx, int dy);
    void moveToGlobal(const QPoint& p);

signals:
    // Emitted when a drag from another widget is being moved over this
    // window's title area -> used by the main window to mean "float".
    void titleAreaEntered();

protected:
    void paintEvent(QPaintEvent* e) override;          // border / 3D edge
    void mousePressEvent(QMouseEvent* e) override;      // start edge-resize
    void mouseMoveEvent(QMouseEvent* e) override;       // perform edge-resize
    void mouseReleaseEvent(QMouseEvent* e) override;
    void leaveEvent(QEvent* e) override;                // reset the edge cursor
    void changeEvent(QEvent* e) override;
    bool eventFilter(QObject* o, QEvent* ev) override;  // desk-drag (headerless)

private:
    enum class Edge { None, Left, Right, Top, Bottom, LeftRight, TopLeft, TopRight, BottomLeft, BottomRight };
    Edge edgeAt(const QPoint& local) const;
    // Base-class pointer affordance: the cursor behavior lives in the
    // BASE classes — sub-windows already have it in WorkspaceWindow,
    // every top-level window inherits this one.
    static Qt::CursorShape cursorForEdge(Edge e);

    TitleBar* m_titleBar = nullptr;
    QWidget* m_content = nullptr;
    bool m_resizable = true;
    bool m_grid = false;
    int  m_gridCell = 32;
    bool m_gridGlow = false;
    bool m_dragGlow = false;
    bool m_3dEdge = false;
    bool m_deskDrag = false;
    QPoint m_deskPress;      // global, while the desk drag is active
    QPoint m_deskStart;      // window pos at desk-drag start
    Edge m_resizeEdge = Edge::None;
    QPoint m_grabGlobal;
    QRect m_resizeStartGeom;
    static constexpr int kEdgeHit = 5;
};

} // namespace evision
