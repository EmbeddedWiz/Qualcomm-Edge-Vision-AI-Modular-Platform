#pragma once

#include <QWidget>
#include <QColor>
#include <QSet>
#include <QVector>

#include "workspace/CollapsibleContent.h"
#include "workspace/HeaderExtrasProvider.h"

class QPushButton;
class QTableWidget;
class QMouseEvent;
class QTimer;
class QTableWidgetItem;

namespace evision {
class WorkspaceWindow;   // the host frame (chrome forwarding, below)
class Marquee;           // the overflow-row conveyor state (the .cpp)
class MarqueeDelegate;   // paints Marquee on the active row's cell

// ------------------------------------------------------------------ #
// LogView — the log console (library, DATA-AGNOSTIC).
// ONE widget serves every console type; the demo registers it as
// infolog / errlog (registry types, ☰-menu rows). The layout uses a
// table control with column headers.
//
// Chrome (unified header): the host frame's 26 px band carries
// [title] … [extras] [–][×]; the extras are this console's DATA actions
// — the All/Info/Warn/Errors filter chips + Clear (HeaderExtrasProvider,
// the frame reparents the row into its band). The title, the collapse
// "–" and the close "×" stay at fixed places in both desk modes and in
// the collapsed state; the whole extras row disappears on collapse.
// The view itself runs setMouseTracking so forwarded hover/cursor
// handling keeps working over the opaque console.
//
// Then the entry table, columns:
//   [icon] (fixed) | Time (fixed, narrow) | Message (stretch)
// NEWEST FIRST (row 0), monospace, no row numbers, no grid lines.
// The painted icon sits BETWEEN the time and the message: a dim dot
// (info), a green check (success), a red × (error) — no fonts, the
// same thin-line discipline as the strip glyphs.
// append() refreshes the scrollbar range (row INSERTs leave it STALE —
// a Qt quirk, see LogTable in the .cpp) and auto-scrolls to the ACTIVE
// row (the fresh one, newest first) so the streaming log never hides
// its newest line — and the slim band stays alive after Clear.
// The column-name band is HIDDEN by default (the time column is
// self-evidently the left one): the 12 px band is gone, the rows run
// to the top of the table.
// NO scroll lines in the log window: both bars are set to AlwaysOff —
// they still drive the wheel (vertical) and the range math, but no
// band is ever PAINTED.
// The ACTIVE row WIDER than the message field ANIMATES: the text
// "drives through" the field (a Marquee painted on the row's cell) in
// ONE DIRECTION, ENDLESS loop: the tail ends, a " ... " separator, the
// head begins, again. The finished front ROTATES to the tail — nothing
// drains; the loop ends only on clear(), a selection move away, or a
// resize that makes the value fit. Rows that fit show their text
// static; a viewport resize re-evaluates this (a narrowed window
// starts the loop, a widened one stops it).
// ONLY the active row animates. The active row is held by ITEM, not by
// index: the user's pin when there is one, else the row that is being
// read — and as fresh entries land at row 0 the active row SLIDES DOWN
// with them. A row becomes active only when nothing else is being read
// (the very first entry) or the user clicks it. A single loop exists at
// a time; every other row stays a static value.
// DENSE rows (air <= 1/4 of the row): sections pinned in Fixed mode to
// the data font's metric height + 2 px — a stylesheet-polished view
// otherwise inflates new sections to its style sizeHint (~24 px pitch
// measured).
// The whole row tinted by the entry's Level:
//   Info    → neutral text
//   Success → accent green (sketch: "Person re-identified" green row)
//   Error   → alert red
// The framework produces NO log content: the client (demo layer, or a
// producer agent later) feeds rows via append(). `time` is a display
// string — the framework never parses timestamps.
// MOUSE POLICY: the host sets the frame's content policy EXPLICITLY opaque
// (WorkspaceWindow::setContentMouseTransparent(false)) — a
// mouse-TRANSPARENT root makes Qt's hit-test skip the whole subtree
// (the Clear button and table selection were dead; every press fell
// to the frame as a body drag). Unclaimed events are forwarded to the
// host frame via the protected mouse handlers above, keeping the
// frame's chip / drag / ring zones alive over the opaque console.
// ------------------------------------------------------------------ #
class LogView : public QWidget, public CollapsibleContent,
                public HeaderExtrasProvider {
    Q_OBJECT
public:
    // Row tints. Warning is APPENDED (the int values of Info/Success/
    // Error stay 0..2 for queued producers): amber + triangle glyph;
    // Error keeps the red ×.
    enum Level { Info, Success, Error, Warning };
    // Painted row glyphs (one console type with an extended output
    // surface — color and font, icon type):
    // IconAuto = the level preset (dot / check / ×).
    enum IconKind { IconAuto, IconNone, IconDot, IconCheck, IconCross,
                    IconWarning };
    // One row's presentation overrides. Level alone (the simple
    // append(Level, time, text)) fills the same struct with defaults,
    // so a single console type covers both feeds and per-row styling.
    struct RowSpec {
        QString time;
        QString text;
        Level level = Info;        // default tint + icon (when IconAuto)
        IconKind icon = IconAuto;
        QColor color;              // invalid = the level's tint
        QString fontFamily;        // empty = the table's data font
        int weight = -1;           // -1 = default; else QFont::Weight
        bool italic = false;
    };

    LogView(const QString& title, QWidget* parent = nullptr);

    // ------------------------------------------------------------ #
    // AGENT INGRESS (the Radxa integration contract).
    //
    // MEASUREMENT-LOOP RULE: a console is DISPLAY ONLY. Latency is
    // measured INSIDE the compute producer (its own clocks/timestamps)
    // and reaches the UI as a finished number. The UI is never asked
    // for a timestamp, never called on the measurement path, and never
    // makes a producer wait.
    //
    // postLog() is how a producer (thread / worker process via a queued
    // call / in-process callback) feeds the console:
    //   - callable from ANY thread; no widget is touched off-thread;
    //   - NON-BLOCKING: it only posts an event and returns — the
    //     producer's timing is never extended by the GUI;
    //   - COALESCED: bursts are buffered and inserted once per GUI
    //     frame (16 ms), so 1k diagnostics cannot stall the event loop
    //     and steal cycles from an NPU/DSP meter.
    // `time` is an already-formatted display string owned by the
    // producer. append() stays the direct (synchronous) API for the
    // owner thread — tests and the demo's own layout wiring.
    Q_INVOKABLE void postLog(int level, const QString& time,
                             const QString& text);
    // postLog() stamped with the GUI host's wall clock: for simple
    // producers without their own formatted time. NOT for latency
    // figures — those carry the producer's own measurement.
    Q_INVOKABLE void postNow(int level, const QString& text);

    void append(Level level, const QString& time, const QString& text);
    // The extended row (per-row color, icon kind, font family/weight/
    // italic — see RowSpec): the ONE console type serves every feed.
    void append(const RowSpec& row);
    // Ring cap: old rows drop once the count exceeds it (default 5000).
    // Bounded memory and bounded repaint cost on the board; the newest
    // lines are what a live diagnostics read wants.
    int maxRows() const;
    void setMaxRows(int rows);

    // ------------------------------------------------------------ #
    // MICRO-FILTER: one console instead of the Info/Errors pair — errors
    // are tinted red with a matching icon, info stays plain. FOUR header
    // chips in the ~18 px row: All | Info | Warn | Errors.
    //
    // STATE MODEL: Info/Warn/Errors are INDEPENDENT TOGGLES; All is the
    // master reset — pressing it releases all three and lights itself;
    // pressing any level chip lights that chip and dims All. Pressing the
    // LAST lit level chip off returns to All (nothing filtered). The
    // visible set is the OR of the lit buckets:
    //   Info  -> Info + Success rows (Success rides the Info bucket);
    //   Warn  -> Warning rows;
    //   Errors-> Error rows (chip carries a live count badge, so a
    //            fault stays countable under any filter).
    // Rows are HIDDEN, never dropped — the ring cap owns memory, and
    // filtering never touches the producer ingress.
    enum Filter {
        FilterNone  = 0,
        FilterInfo  = 1,   // bucket bit: Info + Success rows
        FilterWarn  = 2,   // bucket bit: Warning rows
        FilterError = 4,   // bucket bit: Error rows
        FilterAny   = FilterInfo | FilterWarn | FilterError,
        // Presets (programmatic "show exactly this class"):
        ShowAll      = FilterAny,
        ShowInfo     = FilterInfo,
        ShowWarnings = FilterWarn,
        ShowErrors   = FilterError,
    };
    void setFilter(Filter f);            // preset: replaces the mask
    void toggleLevel(Filter bit);        // one chip click: XOR + All reset
    // The VISIBLE-SET mask: FilterAny in All mode, else the lit buckets.
    Filter filter() const
    {
        return Filter(m_allMode ? int(FilterAny) : m_levelMask);
    }
    int errorCount() const { return m_errCount; }
    int warningCount() const { return m_warnCount; }
    // Test hooks: the painted chip + one row's filter visibility.
    QPushButton* filterChip(Filter f) const;
    bool rowVisible(int row) const;

    void clear();
    int count() const;
    // Overflow marquee (the doc block above): true when the ACTIVE row
    // is animating in its field. The GUI timer drives the animation;
    // advanceMarquee() is the single tick (tests call it directly —
    // deterministic, no timer waiting). The loop is ENDLESS: it drains
    // only on clear() / a fits-now resize / a selection move.
    bool hasMarquee() const;
    int marqueeOffset() const;         // px into the current front (-1: none)
    int marqueePeriod() const;         // one full lap, px (0: none)
    int marqueeRow() const;            // its CURRENT row (-1: none); shifts on appends
    void advanceMarquee();

    // Desk-state gate: the column-name band + the width/reorder controls
    // follow the desk lock (frozen = band hidden, the rows free its 16 px
    // for content; unfrozen = band visible, the user adjusts widths). The
    // collapse button is LIVE on both desks (reserving just the header
    // row's space); Clear stays live — a data action on the working
    // surface.
    void setDeskEditable(bool on);
    // Chronological "time<TAB>message" lines (oldest first; the table
    // is newest-first) — the host's export surface (the demo writes
    // them to a *.log when the user saves before Clearing).
    QString dump() const;

    // Clipboard: a double-click on a row puts its text on the clipboard,
    // "HH:MM:SS message"; a MULTI-ROW selection is copied whole, one line
    // per row (time order). Returns the copied text ("" for a bad row) —
    // also the test seam.
    QString copyRow(int row) const;

    // CollapsibleContent: the frame hides the whole view on collapse
    // and keeps its 26 px header band; fold() only keeps the chip/Clear
    // state consistent (the marquee timer keeps running).
    void fold(bool hidden) override;
    int foldedHeight() const override;

    // HeaderExtrasProvider: the filter chips + Clear row moved into the
    // host frame's 26 px band (title left, extras right of it).
    QWidget* headerExtras() override { return m_extras; }

protected:
    // The host frame's chrome forwarding: an opaque console content
    // (WorkspaceWindow::setContentMouseTransparent(false)) owns every
    // body pixel, so the frame's chrome — the close chip zone, the
    // press-and-hold body drag, the 8-zone ring — runs on the events
    // these handlers FORWARD when their own interactive children
    // (Clear, the table) did NOT claim them: the title row, the
    // 26 px corner spacing, the empty table area. No-op when the view
    // stands alone (bare tests) or in a frame without the API.
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void leaveEvent(QEvent* e) override;

signals:
    // Clear-button click. The framework only ASKS — the save-log
    // prompt, the *.log write and the actual clear() are HOST policy
    // (the demo wires them).
    void clearRequested();
    // THREAD-SAFE PAYLOAD INGRESS (payload/GUI boundary: the AI/CPU-load
    // agents integrate diagnostics WITHOUT digging into the UI;
    // everything is multiprocess / multitask / async): a producer on ANY
    // thread emits
    // logReceived(level-as-int, time, text) — Qt delivers it queued
    // into the GUI loop, so no worker ever touches a widget.
    // level: 0=Info, 1=Success, 2=Error (int, not the enum: no
    // metatype registration needed for queued delivery).
    void logReceived(int level, const QString& time, const QString& text);

private:
    QWidget* m_extras = nullptr;   // header action row (frame band)
    QTableWidget* m_table = nullptr;
    QPushButton* m_clear = nullptr;
    // Micro-filter chips (see the Filter doc above) + their counters.
    QPushButton* m_chipAll = nullptr;
    QPushButton* m_chipInfo = nullptr;
    QPushButton* m_chipWarn = nullptr;
    QPushButton* m_chipErr = nullptr;
    // All mode = nothing filtered (All chip lit, the three level chips
    // dim); leaving it unlights All for good until All is pressed again
    // or the last level chip is switched off.
    bool m_allMode = true;
    int m_levelMask = FilterAny;   // OR of the lit bucket bits (see Filter)
    int m_errCount = 0;      // Error rows held (independent of the filter)
    int m_warnCount = 0;     // Warning rows held
    bool matchesFilter(Level level) const;
    void applyFilter();       // hide/unhide rows, re-anchor the active one
    void updateFilterChips(); // checked look + the Errors count badge
    int firstVisibleRow() const;
    int rowLevel(int row) const;
    int m_rowH = 0;                     // pinned dense row height
    int m_headH = 0;                    // header-row height (the folded height)
    Marquee* m_mq = nullptr;            // the ACTIVE row's loop state
    QTableWidgetItem* m_mqItem = nullptr;  // the item m_mq streams on (identity!)
    QTimer* m_mqTimer = nullptr;        // the 15 ms PreciseTimer tick (sub-pixel)
    MarqueeDelegate* m_mqDel = nullptr;  // paints m_mq on its cell
    // postLog() coalescer (see the ingress doc block above): producers
    // only append here; ONE flush per GUI frame does the row inserts.
    struct PendingRow { int level; QString time; QString text; };
    QVector<PendingRow> m_pending;
    QTimer* m_flushTimer = nullptr;     // single-shot 16 ms coalescer
    int m_maxRows = 5000;               // ring cap (memory on the board)
    bool m_batching = false;            // inside flushPending(): skip per-row fixups
    void dispatchLog(int level, const QString& time, const QString& text);
    void flushPending();                // one batched insert per frame
    void repaintMqCell();               // one-cell repaint (min CPU)
    void repaintCell(int row);          // one message-cell repaint
    // Re-key the loop to `item` and repaint the vacated + the new cell
    // (no stale "ghost" marquee on the old row). Item-keyed on purpose:
    // the row index shifts with every fresh insert, the item does not.
    void setConveyorItem(QTableWidgetItem* item);
    // The active row's value wider than its field with the CURRENT
    // geometry (shared by append/selection seeding and the resize hook).
    bool activeRowOverflows() const;
    // Viewport resize: start the loop when the value now overflows,
    // demote when it fits.
    void reevaluateMarquee();
    // The ACTIVE row the marquee drives, held by ITEM, not by index:
    // a fresh row lands at row 0 and pushes the active one DOWN — the
    // animation must slide down with its row. The row number
    // is item->row() whenever it is needed.
    QTableWidgetItem* m_activeItem = nullptr;
    int activeRow() const;              // the .cpp (forward-declared item type)
    // The MESSAGE cell (column 2) of the first selected row — the
    // canonical active item (a selection holds the whole row; a bare
    // selectedItems().first() may be the icon column).
    QTableWidgetItem* selMessageItem() const;
    QSet<QTableWidgetItem*> m_pinned;   // the selection set the conveyor keys to
    // Event filter on m_table (re-pin the dense rows after a style/QSS
    // polish swaps its font — the global QWidget font-size) AND on the
    // interactive children (viewport, vertical scrollbar, title label):
    // chromeFilter claims the frame's chrome zones over them.
    bool eventFilter(QObject* o, QEvent* e) override;
    // The chrome claim over the children (viewport / scrollbar / title):
    // forward the frame-owned press/move/release (8-zone ring + chip
    // corner) and mirror the frame's hover cursor onto the child under
    // the mouse (the frame's setCursor never reaches content pixels).
    void chromeFilter(QObject* o, QEvent* e);
    void repinRows();
    // Freeze the current marquee in place (static, left-clipped text):
    // the widget stays owned by the table's viewport, we drop the handle.
    void demoteMarquee();
    // (Re)anchor the marquee on the ACTIVE row (m_activeRow): demote any
    // animator on another row, then install one here if that value
    // overflows the field; otherwise no marquee (static item).
    void repositionMarquee();
    bool m_chromePress = false;         // a chrome press is in flight
};
} // namespace evision
