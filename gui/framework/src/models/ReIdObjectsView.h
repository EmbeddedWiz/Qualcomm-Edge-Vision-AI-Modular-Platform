#pragma once

#include <QVector>
#include <QWidget>

namespace evision {

// ------------------------------------------------------------------ #
// ReIdObjectsView — the "Observed Objects" sub-window: the gallery the
// ReID stage maintains, not the per-frame detections.
//
//   Object   Obs    Sim    Track   Status
//   012      5      0.91   17      —
//   013      1      0.61   23      uncertain
//
// Object ID is the PERSISTENT identity (survives a ByteTrack track
// loss); Track is the ByteTrack id of the LAST observation. A similarity
// above the match threshold re-attaches the person to the SAME Object
// ID — it is evidence, never proof of identity, so the Uncertain origin
// is shown as a plain status instead of a claim.
//
// The framework PAINTS; the host pushes a gallery snapshot. Chrome
// (unified header): the host frame's 26 px band carries
// [title] … [–][×]; this view paints no title band of its own and has
// no header extras. The content is OPAQUE; unclaimed presses forward
// to the frame.
// ------------------------------------------------------------------ #
class ReIdObjectsView : public QWidget {
    Q_OBJECT
public:
    struct Row {
        int objectId = 0;
        int observations = 0;
        double similarity = 0.0;
        int trackId = 0;        // 0 = no tracking (tracking disabled)
        bool uncertain = false; // created inside the refusal band
        // MultiImage mode only: prototypes held for this identity and their
        // mean admission quality (0 in EMA mode).
        int prototypes = 0;
        double meanQuality = 0.0;
    };

    explicit ReIdObjectsView(QWidget* parent = nullptr);

    void setObjects(const QVector<Row>& rows);
    const QVector<Row>& rows() const { return m_rows; }
    int count() const { return m_rows.size(); }

    /// Footer: the selected gallery mode (EMA / MultiImage) plus the
    /// registry counters, so the experimental mode and its cost are visible
    /// in the same window as the identities. `mig` also enables the
    /// Prot / Q columns.
    void setGalleryInfo(bool mig, const QString& modeLine,
                        const QString& statsLine);

    QRect headerRect() const;
    QRect rowRect(int index) const;

signals:
    void countChanged(int n);

protected:
    void paintEvent(QPaintEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void leaveEvent(QEvent* e) override;

private:
    static constexpr int kHeaderH = 24;
    static constexpr int kRowH = 26;
    static constexpr int kFooterH = 32;

    QVector<Row> m_rows;
    bool m_mig = false;
    QString m_info1;
    QString m_info2;
};

} // namespace evision
