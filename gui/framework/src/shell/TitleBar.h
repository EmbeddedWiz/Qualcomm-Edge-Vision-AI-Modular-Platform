#pragma once

#include <QWidget>
#include <QPoint>
#include <QPushButton>
#include <QLabel>

namespace evision {

// ------------------------------------------------------------------ #
// Minimal-height custom title bar. Left: title text. Right: the window
// state control cluster. Handles window drag.
//
// STATE MODEL (snap/float):
//   One toggle button ("State") instead of separate float/lock buttons.
//     pinned   = layout frozen, panels docked.
//     unpinned = everything floats, free move/resize/overlap.
//   The button's appearance reflects the current state (accent = unpinned).
// ------------------------------------------------------------------ #
class TitleBar : public QWidget {
    Q_OBJECT
public:
    // OR-able flags for the right-side control cluster.
    enum class Btn {
        None = 0,
        State = 1,      // single toggle: pinned <-> unpinned (float)
        Minimize = 2,   // minimize the top-level window
        Maximize = 4,   // maximize / restore the top-level window
        Close = 8,      // close the panel (main window: quit)
        Headerless = 16,  // hide the bar -> headerless demo mode
        Menu = 32,        // LEADING: window/interface menu, first control
                          // at the bar's far LEFT
        StateCluster = State | Minimize | Maximize | Close,
        MenuCluster = StateCluster | Menu
    };

    explicit TitleBar(const QString& title = {}, QWidget* parent = nullptr);
    explicit TitleBar(const QString& title, unsigned buttons, QWidget* parent = nullptr);

    QString title() const { return m_title; }
    // Build stamp tail ("/ 2811:0339") painted right after the title in a
    // SMALLER dim font so it does not merge with the version number.
    // Empty = hidden.
    void setTitleSuffix(const QString& suffix);
    QString titleSuffix() const { return m_suffixText; }
    // Legacy dock semantics: reflects float/pin on the button AND gates
    // the title-bar window drag (wantsDrag). Do NOT use this for the
    // desk lock — it would disable the main window's move while
    // the desk is frozen (when Freeze is on, the main window's position
    // and size are locked too).
    void setUnpinned(bool unpinned);
    bool  isUnpinned() const { return m_unpinned; }
    // Desk-lock mirror: drives the Freeze/LOCKED button appearance
    // ONLY. The main window's move/resize/maximize are deliberately
    // independent of the desk lock.
    void setDeskLocked(bool locked);
    bool  isDeskLocked() const { return m_deskLocked; }
    // Headerless demo mode: programmatic entry point for
    // the floating "restore" chip; emits headerlessToggled.
    void setHeaderless(bool on);
    bool  isHeaderless() const { return m_headerless; }
    unsigned buttons() const { return m_buttons; }
    // Thin strip (sub-windows): rebuilds buttons/label for the new height.
    void setBarHeight(int px);

    // Status cluster at the far right (mockup #1):
    // [green dot] SoC name | max thermal-zone temperature | HH:mm:ss.
    // The bar polls /proc/device-tree/model and /sys/class/thermal once
    // a second; the existing controls stay untouched to its right.
    void setSystemStatusVisible(bool on);
    bool systemStatusVisible() const;
    void setSystemName(const QString& name);   // overrides the detected SoC

    // True when this bar's drag should move its top-level window.
    bool wantsDrag() const { return !m_unpinned; }
    // Global point at the menu button's bottom-left (or the bar's top-
    // left when there is no Menu button) — the dropdown anchor for the
    // host's QMenu. The button is LEADING: the first control at the
    // bar's far left (it is the leftmost control).
    // A plain accessor, NOT a signal: keep it here in public, or the
    // MOC emits it as a signal and the symbol lands in mocs_compilation
    // too -> a duplicate-definition link error.
    QPoint menuButtonAnchor() const;

signals:
    void stateToggled(bool unpinned);
    void minimizeRequested();
    void maximizeRequested();
    void closeRequested();
    void headerlessToggled(bool headerless);
    // The top-right Menu button (three light stripes) was pressed: the
    // host shows its windows/interface menu below the button's corner.
    void menuRequested();

protected:
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void leaveEvent(QEvent* e) override;

private:
    // Hit-test for the drag that mirrors EVENT DELIVERY, not childAt():
    // a mouse-transparent child (the title label, the build stamp) never
    // receives the press, so it must not block the window move either
    // (otherwise the main window can barely be moved — pressing the
    // title TEXT refused to drag, only the empty stretch worked).
    QWidget* interactiveChildAt(const QPoint& p) const;
    // Move-pointer affordance (the mouse must show a move cursor):
    // SizeAll over a draggable spot, the child's own cursor over a
    // control.
    void updateDragCursor(const QPoint& p);
    void rebuildButtons();
    void applyStateUi();
    void applyHeaderlessUi();
    QPushButton* makeSquareButton(const QString& glyph, const QString& tip);

    QString m_title;
    unsigned m_buttons = 0;
    bool m_unpinned = false;
    int  m_height = 22;

    QPushButton* m_state = nullptr;
    QPushButton* m_min   = nullptr;
    QPushButton* m_max   = nullptr;
    QPushButton* m_close = nullptr;
    QPushButton* m_hdr   = nullptr;
    QPushButton* m_menu  = nullptr;
    bool m_headerless = false;
    // Desk-lock mirror (independent of m_unpinned: the main window's
    // chrome must stay active while the desk is frozen).
    bool m_deskLocked = false;
    bool m_deskMode   = false;   // desk-mode bar: setDeskLocked() was used
    QLabel* m_label = nullptr;
    QLabel* m_suffix = nullptr;
    QString m_suffixText;
    QLabel* m_logo = nullptr;     // painted eye mark, left of the title
    QWidget* m_status = nullptr;  // SoC | temp | time cluster

    // drag state
    bool m_dragging = false;
    bool m_dragCursor = false;   // SizeAll currently applied by this bar
    QPoint m_pressGlobal;
    QPoint m_startWinPos;
};

} // namespace evision
