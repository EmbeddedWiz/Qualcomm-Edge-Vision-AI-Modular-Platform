#pragma once

#include <QColor>
#include <QEvent>
#include <QMouseEvent>
#include <QVector>
#include <QWidget>

#include "workspace/CollapsibleContent.h"

class QAbstractTableModel;
class QTableView;

namespace evision {
class WorkspaceWindow;   // the host bodyless frame (chrome forwarding)

// ------------------------------------------------------------------ #
// SystemStatusView — the "System Status" console (framework,
// DATA-AGNOSTIC). The monitoring task's parameters as rows
// [ring pictogram][parameter][value, right-aligned]
// [mini area sparkline of the last 15..60 min]:
// FPS / Latency / CPU / GPU / DSP / Memory / Temperature.
//
// The rows are a QTableView with RESIZABLE columns
// [icon | parameter | value | graph] (Interactive sections, a
// thin 16 px labeled header), DENSE: the row paint is one
// continuous Panel ground (no Bg gap between rows), NoFrame
// (no dark outline around the values), minimum-height title row.
//
// The framework PAINTS, it does not measure: the client (the demo
// feed now, a real metrics agent later) declares rows with
// ensureRow() + feeds them with setRowValue() — or, across a
// THREAD, through the queued metricReceived() signal (the same
// payload/GUI boundary as LogView::logReceived). `name` is a string
// identity; the value is a DISPLAY string (the view never formats
// numbers); each row keeps the last N NUMERIC samples (N =
// setHistoryCapacity, default 120 ≈ 15 min at a 7.5 s cadence) as
// its sparkline.
//
// Chrome (unified header): the host frame's 26 px band carries
// [title] … [–][×]; this view paints no title row of its own and has
// no header extras. The content is OPAQUE
// (setContentMouseTransparent(false)); unclaimed mouse events FORWARD
// to the frame's chrome (forwardChrome*, chromeFilter) — the LogView
// mechanism, the same WA_TransparentForMouseEvents whole-subtree trap.
// CollapsibleContent: a frame collapse hides the table whole,
// the 26 px header band stays with the title and both buttons.
// ------------------------------------------------------------------ #
class SystemStatusView : public QWidget, public CollapsibleContent {
    Q_OBJECT
public:
    // The pictogram inside the accent ring (PAINTED thin-line, no
    // fonts — the log level-glyphs discipline).
    enum Glyph { GDot = 0, GEye, GClock, GBars, GChip, GThermo };

    explicit SystemStatusView(const QString& title, QWidget* parent = nullptr);

    // Rows appear in FIRST-SEEN order (the client declares its
    // metrics); a re-ensure of the same name keeps the row in place
    // and refreshes the pictogram/accent.
    void ensureRow(const QString& name, Glyph glyph, const QColor& accent);
    // Refresh the row's current value (display text) and append the
    // numeric sample to the row's ring buffer (the sparkline shifts).
    // No-op when the row was never ensured.
    void setRowValue(const QString& name, const QString& valueText, double sample);
    // Re-label a row WITHOUT touching its identity (`name` stays the
    // key the client feeds). The Temperature row must NAME the hottest
    // block — "Temp (NPU)" — and the block moves with the load, so the
    // parameter column follows it.
    void setRowLabel(const QString& name, const QString& label);

    int rowCount() const;
    QString rowValue(const QString& name) const;   // "" when unknown
    int rowHistory(const QString& name) const;      // samples kept
    // Is the table (the work area) visible — the fold state.
    bool workAreaVisible() const;

    // The sparkline ring capacity in samples (applies to every row).
    // The 4-column row payload (public: the model reads it via
    // rowAt() — the model class lives in the .cpp).
    struct RowData {
        QString name;    // the client's identity key
        QString label;   // the painted text (defaults to name)
        Glyph glyph = GDot;
        QColor accent;
        QString valueText;
        QVector<double> hist;   // oldest -> newest, capped at m_cap
    };
    const RowData& rowAt(int i) const { return m_rowsData[i]; }

    void setHistoryCapacity(int n);

    // Desk-state gate (the log ruling): column REORDER + RESIZE follow
    // the desk lock, and the column-name band hides on the frozen desk
    // to free its 16 px for the rows.
    void setDeskEditable(bool on);

    // CollapsibleContent: fold the table; the frame keeps its header.
    void fold(bool hidden) override;
    int foldedHeight() const override;

protected:
    // The host frame's chrome forwarding (the LogView handlers):
    // the opaque content owns every body pixel, so the frame's
    // chip / body-drag / 8-zone ring run on the events these
    // handlers forward from the regions the children did NOT claim.
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void leaveEvent(QEvent* e) override;

signals:
    // THREAD-SAFE PAYLOAD INGRESS (payload/GUI boundary, the
    // LogView::logReceived pattern): a producer on ANY thread emits
    // metricReceived(name, glyph-as-int, accent as a color-name
    // string, valueText, sample) — Qt delivers it QUEUED into the
    // GUI loop, so no worker ever touches a widget.
    void metricReceived(const QString& name, int glyph, const QString& accent,
                        const QString& valueText, double sample);

private:
    bool eventFilter(QObject* o, QEvent* e) override;
    // The chrome claim over the children (title, – button, the
    // table's viewport + thin column header): forward the
    // frame-owned press/move/release and mirror the frame's hover
    // cursor onto the child under the mouse.
    void chromeFilter(QObject* o, QEvent* e);

    QTableView* m_table = nullptr;      // the work area (the folded part)
    QAbstractTableModel* m_model = nullptr;
    QVector<RowData> m_rowsData;        // by row index
    int m_cap = 120;                    // sparkline ring capacity
    int m_headH = 0;                   // own header row gone (the frame band)
    bool m_chromePress = false;
};
} // namespace evision
