#pragma once

#include <QVector>
#include <QWidget>

namespace evision {

// ------------------------------------------------------------------ #
// DetectionsView — the "Detected Objects (N)" sub-window: the live table
// the classifier models feed.
//
//   ID    Class     Conf   Tracking   Object   Sim    Status
//   042   Person    0.96   ID:17      012 ✓    0.87   [Target ◆]
//   017   Person    0.92   ID:03      014 new  0.51   —
//
// The framework PAINTS; the host pushes rows (setDetections) from its
// inference consumer. Contract:
//   - `id` is the detection's order in the current frame (or the
//     tracker id once tracking is on), Tracking shows the ByteTrack id;
//   - `id` stays the ALWAYS-PRESENT detection number; the ReID Object
//     ID is a SEPARATE, persistent identifier with its verdict
//     glyph: "✓" matched, "?" uncertain (refusal), "new" first sight;
//   - clicking a row marks THE target (one at a time; a second click on
//     the same row clears it) and emits targetChanged(trackId, objectId)
//     — the video overlay highlights that detection; the target follows
//     the persistent Object ID, so it survives a track-id change;
//   - the count rides the window title: the host listens to
//     countChanged() and renames the frame.
//
// Chrome (unified header): the host frame's 26 px band carries
// [title] … [–][×]; this view paints no title band of its own and has
// no header extras. The content is OPAQUE (rows take clicks),
// unclaimed presses forward to the frame (drag / ring / close chip).
// The column caption band below is part of the table itself.
// ------------------------------------------------------------------ #
class DetectionsView : public QWidget {
    Q_OBJECT
public:
    struct Row {
        int id = 0;
        QString className;
        double confidence = 0.0;
        QString tracking;      // empty -> "—" (no tracker yet)
        bool target = false;
        // ReID: persistent Object ID + its similarity verdict.
        int objectId = 0;      // 0 = not observed by ReID yet
        double similarity = 0.0;
        QString reIdState;     // "matched" | "new" | "uncertain" | empty
    };

    explicit DetectionsView(QWidget* parent = nullptr);

    void setDetections(const QVector<Row>& rows);
    const QVector<Row>& rows() const { return m_rows; }
    int count() const { return m_rows.size(); }

    // The single target row (-1 = none). Identity-first: the persistent
    // ReID Object ID names the row; while it is unassigned (ReID off or
    // no match yet) the ByteTrack id decides, so a target picked before
    // the identity was minted does not vanish, and a target WITH an
    // Object ID survives the stale interval where its track is missing
    // from the frame (rows drop to zero, the target is re-applied when
    // the person comes back under a new track id).
    int targetId() const;                    // current row's track id
    int targetObjectId() const { return m_targetReIdId; }
    int targetTrackId() const { return m_targetTrackId; }
    void setTarget(int reIdId, int trackId); // programmatic (no signal)
    void setTargetId(int id) { setTarget(0, id); } // track-only shorthand
    void clearTarget();

    // Geometry (tests / hit-test).
    QRect headerRect() const;
    QRect rowRect(int index) const;
    int rowAt(const QPoint& pos) const;

signals:
    // A USER click selected / deselected the target: trackId = -1 and
    // reIdId = 0 when cleared.
    void targetChanged(int trackId, int reIdId);
    void countChanged(int n);

protected:
    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void leaveEvent(QEvent* e) override;

private:
    bool isTargetRow(const Row& r) const;

    static constexpr int kHeaderH = 24;
    static constexpr int kRowH = 26;

    QVector<Row> m_rows;
    int m_hoverRow = -1;
    int m_targetReIdId = 0;   // persistent identity (0 = not known)
    int m_targetTrackId = -1; // ByteTrack id the target was picked on
};

} // namespace evision
