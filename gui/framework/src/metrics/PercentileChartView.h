#pragma once

#include <QVector>
#include <QWidget>

#include "metrics/LatencyMonitor.h"
#include "workspace/CollapsibleContent.h"
#include "workspace/HeaderExtrasProvider.h"

class QLabel;
class QPushButton;
class QButtonGroup;
class QTimer;

namespace evision {

// ------------------------------------------------------------------ #
// PercentileChartView — the latency PERCENTILE CHART sub-window.
// One box-and-whisker candle per TIMEFRAME slot of measurements
// recorded in LatencyMonitor:
//
//     P5---P25[ |P50| ]P75---P95   (whiskers -> box -> median)
//
// Timeframes are the header's minimal chips — 1m / 5m / 15m / 1h — and
// mean the AGGREGATION INTERVAL of one candle (the measured interval
// covered by a single candle), exactly like trading candles. The
// measurement log itself is minute-level; wider timeframes are
// recomputed on ask, never resampled destructively.
//
// Interaction mirrors a financial chart:
//   - mouse wheel = zoom (horizontal compression; the candle under the
//     cursor stays put);
//   - press-and-drag left button = pan along time;
//   - double click = back to live at the default window;
//   - Y auto-scales to the VISIBLE P5..P95 span only.
//
// The chart only READS the monitor at ~2 Hz and paints with QPainter —
// no widgets per candle, no timers per sample — so the measurement path
// stays light (the window's interface must stay computationally cheap).
//
// Chrome (unified header): the host frame's 26 px band carries the
// title and the –/×; this view exposes its action row — the stage
// dropdown, the 1m/5m/15m/1h chips and Clear — through
// HeaderExtrasProvider, right of the title. Clear asks the host
// (clearRequested) to export the raw samples and reset the stage; the
// framework itself never writes files.
// CollapsibleContent: a frame collapse hides the chart whole, the shared
// header stays.
// ------------------------------------------------------------------ #
class PercentileChartView : public QWidget, public CollapsibleContent,
                            public HeaderExtrasProvider {
    Q_OBJECT
public:
    PercentileChartView(const QString& title, const QString& stage,
                        LatencyMonitor* monitor, QWidget* parent = nullptr);
    // Multi-stage form (full analytics broken down by block): the
    // header's stage caption becomes a dropdown that switches the chart
    // between the given LatencyMonitor stages. One window then holds the
    // whole pipeline breakdown instead of one window per block.
    PercentileChartView(const QString& title, const QStringList& stages,
                        LatencyMonitor* monitor, QWidget* parent = nullptr);
    // ALL-RECORDED-STAGES form (the Profiling window): ONE window type,
    // many instances; each picks its measurement source from the header
    // dropdown. The list is LIVE: whatever the monitor has recorded,
    // `preferredOrder` first (pipeline order), the rest after, so a source
    // shows up the moment its producer starts. The caption is a generic
    // "Sources" trigger — the source NAME lives in the host frame's title
    // (stageChanged updates it).
    PercentileChartView(const QString& title, LatencyMonitor* monitor,
                        const QStringList& preferredOrder,
                        const QString& initialStage,
                        QWidget* parent = nullptr);

    QString stage() const { return m_stage; }
    QStringList stages() const { return availableStages(); }
    // The dropdown entries right now: static list, or (dynamic mode) the
    // preferred stages the monitor has recorded + the unknown extras.
    QStringList availableStages() const;
    void setStage(const QString& stage);

    // The candle aggregation interval (60000 / 300000 / 900000 / 3600000).
    qint64 timeframeMs() const { return m_tfMs; }
    void setTimeframeMs(qint64 ms);

    // Horizontal zoom: how many timeframe slots are on screen.
    int visibleBars() const { return m_visibleBars; }
    void setVisibleBars(int n);

    // Live = the right edge is "now" (no pan offset).
    bool isLive() const { return m_panBars < 0.5; }
    double panBars() const { return m_panBars; }
    void panByBars(double bars);      // + = go back in time
    void panByPixels(int dx);         // drag right -> older data
    void zoomBy(int steps, int anchorX = -1);
    void resetView();

    // The candles currently painted (tests / screenshots).
    QVector<LatencyMonitor::Candle> visibleCandles() const;
    QRect plotRect() const;

    // Desk-state gate (the log ruling): the "–" is a window action and
    // follows the desk lock; the timeframe chips are data view actions
    // and stay live.
    void setDeskEditable(bool on);

    bool chartVisible() const;

    // CollapsibleContent: fold the chart, keep the header row.
    void fold(bool hidden) override;
    int foldedHeight() const override;

    // HeaderExtrasProvider: the action row moved into the frame band.
    QWidget* headerExtras() override { return m_extras; }

signals:
    // Clear pressed: export the raw samples (LatencyMonitor::exportCsv)
    // and clear the stage — the HOST does it, the view stays I/O-free.
    void clearRequested();
    // Dynamic mode: the user picked another measurement source. The host
    // frame follows it with its title (the source name).
    void stageChanged(const QString& stage);

protected:
    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void leaveEvent(QEvent* e) override;

private:
    bool eventFilter(QObject* o, QEvent* e) override;
    void chromeFilter(QObject* o, QEvent* e);
    void clampPan();
    void updateChips();
    void showStageMenu();
    QRect chartRect() const;
    qint64 viewEndMs() const;

    QStringList m_stages;
    QStringList m_preferred;   // dynamic mode: dropdown order
    bool m_dynamic = false;    // list comes from the monitor, not m_stages
    QString m_stage;
    LatencyMonitor* m_monitor = nullptr;
    QWidget* m_extras = nullptr;   // header action row (frame band)
    QLabel* m_stageLabel = nullptr;
    QPushButton* m_clear = nullptr;
    QVector<QPushButton*> m_chips;
    QButtonGroup* m_chipGroup = nullptr;
    QTimer* m_tick = nullptr;

    qint64 m_tfMs = 60000;
    int m_visibleBars = 60;
    int m_defaultBars = 60;
    double m_panBars = 0.0;   // right edge offset from now, in bars

    int m_headH = 0;
    bool m_panning = false;
    int m_pressX = 0;
    double m_pressPan = 0.0;
    bool m_chromePress = false;
};

} // namespace evision
