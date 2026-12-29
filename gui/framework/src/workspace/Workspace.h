#pragma once

#include <QHash>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QSize>
#include <QVector>
#include <QWidget>

namespace evision {

class WindowRegistry;
class WorkspaceWindow;
class FrameTraceMonitor;

// ------------------------------------------------------------------ #
// The permanent work surface of the main window.
//
// Functional windows are INDEPENDENT CHILD WIDGETS of this widget —
// never OS top-levels. The coordinate grid is painted here, so it
// stays visible in every state, including an empty desk.
//
// Every geometry mutation goes through this API (single enforcement
// point): global lock + guest semantics, min size, and the
// clamp that keeps a window at least 24 px on the canvas. Snap plugs in
// here without touching the frames.
// ------------------------------------------------------------------ #
class Workspace : public QWidget {
    Q_OBJECT
public:
    explicit Workspace(WindowRegistry* registry, QWidget* parent = nullptr);
    ~Workspace();                        // uninstalls the qApp press filter

    // Z-order activation on ANY body press (windows do not rise above
    // occlusion on a click into the working area, only via the title):
    // the qApp-level filter — opaque content (the log
    // table, the headered QLabel, ...) consumes the press, so no
    // frame-level handler ever sees it; the filter walks the press's
    // widget chain up to the hosting frame and re-emits its
    // activateRequested (the existing connection raises it;
    // raiseWindow is idempotent, the video's own press path
    // double-firing is harmless).
    bool eventFilter(QObject* obj, QEvent* e) override;

    // Creates one instance of the registered type. Returns the instance
    // id ("type#n"), or "" for unknown types. A window born while the
    // workspace is locked is a guest: editable until the next lock.
    QString createWindow(const QString& typeId, const QRect& rect);

    // No-ops when the window is not editable (global lock, no guest).
    void moveWindow(const QString& id, const QPoint& topLeft);
    void resizeWindow(const QString& id, const QSize& size);
    // Atomic move+resize for edge drags that must keep the opposite
    // edge fixed (bottom/right drag: top-left fixed; top/left drag:
    // bottom-right fixed — the frame passes the full proposed rect).
    void setWindowRect(const QString& id, const QRect& rect);
    void raiseWindow(const QString& id);
    void closeWindow(const QString& id);          // real removal from the workspace
    // The UNCONDITIONAL close channel of the main chrome (the ☰ menu:
    // the main window's chrome stays active in both desk states):
    // bypasses the editable() gate, so a
    // sub-window can be closed even while the desk is FROZEN (WORKING).
    // The frame's own ×-chip / strip close button keep the gated
    // closeWindow above.
    void closeWindowForced(const QString& id);
    // CASCADE (a cascade command in the main menu for such cases):
    // re-stack every open window in 28 px steps from the canvas top-left,
    // each keeping its size
    // (shrunk to fit the canvas). FORCED like closeWindowForced — its
    // job is rescuing windows whose header sits off the desk, which
    // happens mostly on the FROZEN desk, where edits are gated.
    void arrangeCascade();

    QStringList windowIds() const;                // bottom-to-top z-order
    QWidget* window(const QString& id) const;    // the window frame widget
    // Geometries of every OTHER window (workspace coordinates) — snap
    // targets for the frame being dragged.
    QVector<QRect> otherWindows(const QString& exclude) const;
    // The window's content widget (persistence hook for per-window
    // params; nullptr for unknown ids).
    QWidget* contentOf(const QString& id) const;
    QRect innerRect() const;                     // area available to windows
    // The registry type id of a live window ("demo", "video", ...;
    // "" for unknown ids) — needed for geometry persistence and for
    // the windows menu's "already open" checks.
    QString typeOfWindow(const QString& id) const;
    // The window's current geometry in workspace coordinates
    // (empty rect for unknown ids) — the persistence accessor.
    QRect windowRect(const QString& id) const;

    // Per-frame trace connector: ONE install point for the process-wide
    // monitor. Every live frame
    // is notified at once and every frame born later inherits it; a
    // content implementing TraceAttachable (a future DSP/ISP/GPU panel)
    // receives the pointer through WorkspaceWindow::traceAttach, no
    // registry/factory change required. nullptr = detach (monitor
    // destroyed) — call it before tearing the monitor down.
    void setTraceMonitor(FrameTraceMonitor* monitor);
    FrameTraceMonitor* traceMonitor() const { return m_traceMonitor; }

    void setGridEnabled(bool on);
    bool gridEnabled() const { return m_gridEnabled; }
    void setGridCell(int px);
    int gridCell() const { return m_gridCell; }

    // ONE global freeze control:
    //   unlocked -> every window free (move/resize/close/collapse)
    //   locked   -> everything frozen; guests keep running content
    // When the freeze activates, the current z-order is captured.
    void setLocked(bool on);
    bool isLocked() const { return m_locked; }
    // Z-order captured the last time the freeze activated (an acceptable
    // layout is remembered together with its order + occlusion) — the
    // persistence anchor for Plan 2; empty until first freeze.
    QStringList lastFrozenOrder() const { return m_frozenOrder; }
    // Editable view of a window: global lock + guest (spec §5). No pin.
    bool isWindowEditable(const QString& id) const;
    // The currently highlighted sub-window ("" = none).
    QString activeWindowId() const { return m_active; }
    // Deselect: NO sub-window is active. Fired by a click on the BARE
    // DESK (the grid background). Only a truly empty-desk click reaches
    // the desk's mouse handler: frames CONSUME their own presses
    // (WorkspaceWindow::mousePressEvent accepts), so a sub-window click
    // never falls through here (the bright live-active ring had
    // "disappeared" because every frame click bubbled up and cleared the
    // highlight). A click into the bare desk area (the checkered
    // background) removes the active status from the current sub-window,
    // leaving no sub-window active.
    void clearActive();

signals:
    void windowsChanged();
    void lockChanged(bool locked);
    void activeChanged(const QString& id);
    void countChanged(int n);

protected:
    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;

private:
    struct WindowInfo {
        QWidget* widget = nullptr;   // the frame widget (WorkspaceWindow)
        bool guest = false;          // created while locked; editable until next lock
        QString type;                // registry type id (persistence + menu checks)
    };
    bool editable(const QString& id) const;
    QRect clampedRect(const QRect& r) const;
    void doClose(const QString& id);               // shared close body (gate-free)
    void activate(const QString& id);
    void syncActive(const QString& id);          // push active flags to frames
    void syncEditable(const QString& id);        // push lock/pin state to a frame

    WindowRegistry* m_registry = nullptr;
    FrameTraceMonitor* m_traceMonitor = nullptr;
    QHash<QString, WindowInfo> m_windows;
    QStringList m_zOrder;           // bottom -> top
    QString m_active;
    QStringList m_frozenOrder;      // captured on every setLocked(true)
    bool m_gridEnabled = true;
    int m_gridCell = 32;
    bool m_locked = false;
};

} // namespace evision
