#pragma once

#include <QSet>
#include <QString>
#include <QVector>
#include <QWidget>

#include "metrics/FrameTraceMonitor.h"
#include "workspace/CollapsibleContent.h"
#include "workspace/HeaderExtrasProvider.h"

class QPushButton;
class QButtonGroup;
class QTimer;
class QPainter;

namespace evision {

// ------------------------------------------------------------------ #
// PipelineTraceView — the per-frame latency TREE-TABLE sub-window.
// It presents sequential stages and parallel processing branches as
// nested branches, with tabular P50/P95/P99/Max/FPS/Dropped columns,
// expand/collapse of nodes, sorting, and colour indication of
// problem components.
//
// Painted QWidget (one QPainter, no widget per row), fed ONLY by
// FrameTraceMonitor::snapshot() at 2 Hz while visible — the monitor owns
// the per-frame ring and the aggregation; the view owns presentation
// state (collapsed set, sort, freeze, window chips). Rows are the
// monitor's depth-first declaration order, so the tree shape never
// depends on which data happened to arrive first.
//
// Columns: [Name ▾indent] [type glyph] [P50] [P95] [P99] [Max] [FPS]
// [Drop] [health dot]. Compact layout: no Kind word column — one glyph
// per row ("||" union, "~" queue wait, ">" flow, blank process);
// Health is the tinted dot cell, no word. Health colour
// follows the node budget: green <= budget, amber <= 2x, red > 2x.
//
// Chrome (unified header): no title row of its own — the host
// frame's 26 px band carries the title and –/×; this view exposes ONE
// action row through HeaderExtrasProvider: the SYNC badge, the 1s/10s/
// 60s window chips, Freeze, Clear and Export.
// CollapsibleContent: a frame collapse hides the table; the header band
// stays whole.
// ------------------------------------------------------------------ #
class PipelineTraceView : public QWidget, public CollapsibleContent,
                          public HeaderExtrasProvider {
    Q_OBJECT
public:
    explicit PipelineTraceView(FrameTraceMonitor* monitor,
                               QWidget* parent = nullptr);

    // The window id suffix for QSettings persistence paths
    // ("trace/<key>/sort", ...). Called by the host after creation.
    void setPersistKey(const QString& key);

    // ---- state (tests / screenshots) --------------------------------
    qint64 windowMs() const { return m_windowMs; }
    void setWindowMs(qint64 ms);
    TraceSortKey sortKey() const { return m_sort; }
    bool sortAscending() const { return m_asc; }
    void setSort(TraceSortKey key, bool ascending);
    bool frozen() const { return m_frozen; }
    void setFrozen(bool on);
    QSet<TraceNodeId> collapsedNodes() const { return m_collapsed; }
    void setNodeCollapsed(TraceNodeId node, bool collapsed);
    // The snapshot the table currently paints (copy; test access).
    FrameTraceMonitor::Snapshot snapshot() const { return m_last; }
    // Rows that survive the collapsed set (not clipped by the viewport).
    int expandedRowCount() const;
    int expandedRowIndex(TraceNodeId node) const;

    // Geometry (tests): header row and the row grid.
    QRect headerRect() const;
    QRect tableRect() const;
    int columnCount() const;
    QRect columnRect(int col) const;
    int rowAt(const QPoint& p) const;   // visible-row index or -1

    // Frozen/current snapshot as Tab-separated text. The HOST writes it
    // (the framework never performs file I/O, same rule as Profiling).
    QString exportTsv() const;

    bool traceVisible() const;

    // Data-view actions stay live on both desks (the Profiling ruling).
    void setDeskEditable(bool on);

    // CollapsibleContent.
    void fold(bool hidden) override;
    int foldedHeight() const override;

    // HeaderExtrasProvider.
    QWidget* headerExtras() override { return m_extras; }

signals:
    // Clear pressed: the host resets the monitor (data policy is host's).
    void clearRequested();
    // Export pressed: the host saves exportTsv() to a file.
    void exportRequested();

protected:
    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void leaveEvent(QEvent* e) override;

private:
    enum Column {
        ColName = 0,
        ColType,
        ColP50,
        ColP95,
        ColP99,
        ColMax,
        ColFps,
        ColDropped,
        ColHealth,
        ColCount
    };

    bool eventFilter(QObject* o, QEvent* e) override;
    void chromeFilter(QObject* o, QEvent* e);
    void refresh();          // pull one snapshot (unless frozen)
    QVector<int> visibleIndices() const;   // rows minus collapsed subtrees
    int rowHeight() const;
    int viewportRows() const;
    void clampScroll();
    void drawTriangle(QPainter& p, const QRectF& r, int dir, const QColor& c);
    void updateChips();
    void updateSyncBadge();
    void updateFreezeStyle();
    void showIssuesMenu();
    void saveState();
    void loadState();

    FrameTraceMonitor* m_monitor = nullptr;
    FrameTraceMonitor::Snapshot m_last;
    QSet<TraceNodeId> m_collapsed;

    QWidget* m_extras = nullptr;
    QPushButton* m_sync = nullptr;
    QButtonGroup* m_chipGroup = nullptr;
    QVector<QPushButton*> m_chips;
    QPushButton* m_freeze = nullptr;
    QPushButton* m_clear = nullptr;
    QPushButton* m_export = nullptr;
    QTimer* m_tick = nullptr;

    QString m_persistKey;
    qint64 m_windowMs = 10000;
    TraceSortKey m_sort = TraceSortKey::Pipeline;
    bool m_asc = true;
    bool m_frozen = false;
    int m_scroll = 0;              // first painted visible row
    bool m_chromePress = false;
};

} // namespace evision
