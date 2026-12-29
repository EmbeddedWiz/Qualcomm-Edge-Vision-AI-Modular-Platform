#pragma once

#include <QWidget>

class QMenu;

namespace evision {

// ------------------------------------------------------------------ #
// ModelsView — the "Models" sub-window: the enable/disable panel for the
// model stack.
//
//   [glyph] Object Detection (YOLO)          [toggle ON ]
//   [glyph] Object Tracking (ByteTrack)      [toggle ON ]
//   [glyph] Person Re-ID                     [toggle ON ]
//   [glyph] Pose Estimation                  [toggle OFF, greyed]
//   [glyph] Face Recognition                 [toggle OFF, greyed]
//   [glyph] Action Recognition               [toggle OFF, greyed]
//   ------------------------------------------------
//   Backend          [Qualcomm HTP (QNN)  v]
//
// TEMPORARILY DISABLED: Pose / Face / Action have no runtime yet — the
// rows stay VISIBLE but greyed and inert (a click does nothing, a
// persisted ON is ignored). When a model lands, flip isImplemented().
//
// The framework PAINTS; the host owns the RUNTIME. Toggles persist to
// QSettings (models/<id>) and emit toggled(); wiring an actual backend
// happens when the corresponding model exists (UI + persistence now,
// runtime later; the YOLO row mirrors the loaded backend). The backend
// combo lists the execution providers of the platform (QNN/HTP first,
// CPU is the reserve).
//
// Chrome (unified header): the host frame's 26 px band carries
// [title] … [–][×]; this view paints no title band of its own and has
// no header extras. The COLUMN band is CONFIG desk
// chrome — 16 px, three columns [Model][Enabled][Backend] with
// draggable separators, hidden in the WORKING state exactly like the
// Log/System Status headers (setDeskEditable). The content is OPAQUE
// (the toggles must receive clicks); unclaimed presses forward to the
// frame's chrome (drag / ring / close chip). Painted rows, no child
// widgets, so the hit-test is one pass over rowRect().
// ------------------------------------------------------------------ #
class ModelsView : public QWidget {
    Q_OBJECT
public:
    enum ModelId {
        ObjectDetection = 0,   // YOLO — the only live model today
        Tracking,              // ByteTrack stage toggle
        PersonReId,
        PoseEstimation,
        FaceRecognition,
        ActionRecognition,
        ModelCount
    };
    enum Glyph { GDetector = 0, GTrack, GPerson, GPose, GFace, GAction };

    explicit ModelsView(QWidget* parent = nullptr);

    // Persisted state (QSettings "models/<id>"). setModelEnabled is the
    // programmatic path (does NOT emit toggled — host-initiated).
    bool modelEnabled(ModelId id) const;
    void setModelEnabled(ModelId id, bool on);
    QString modelName(ModelId id) const;

    // Backend selection (QSettings "models/backend").
    QString backend() const;
    void setBackend(const QString& name);
    QStringList backendOptions() const { return m_backends; }
    void setBackendOptions(const QStringList& options);

    // TEMPORARY: Pose / Face / Action have no runtime
    // yet — the row is painted greyed and CLICKS DO NOTHING. Flip this
    // case when the model lands; persistence keeps the saved value.
    static bool isImplemented(ModelId id);

    // Geometry (tests / hit-test): the row band and the toggle square.
    QRect rowRect(ModelId id) const;
    QRect toggleRect(ModelId id) const;
    QRect backendComboRect() const;
    // Column band: CONFIG chrome like the Log header —
    // visible and resizable only while the desk is unfrozen, hidden in
    // the WORKING state. Column 0 = model name, 1 = toggles, 2 = backend.
    QRect columnRect(int col) const;
    void setDeskEditable(bool on);
    bool deskEditable() const { return m_deskEditable; }

    // Glyph of a model row (tests / screenshots).
    Glyph glyphOf(ModelId id) const;

signals:
    // A USER toggle click (not setModelEnabled).
    void toggled(int modelId, bool on);
    void backendChanged(const QString& name);

protected:
    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void leaveEvent(QEvent* e) override;

private:
    static Glyph glyphFor(ModelId id);
    static void paintGlyph(QPainter& p, Glyph g, const QRectF& r,
                           const QColor& c);
    void openBackendMenu();
    int rowAt(const QPoint& pos) const;   // -1 = none
    int contentTop() const;               // band height while editable
    void effectiveColumnWidths(int* w0, int* w1) const;
    int edgeX(int edge) const;            // 1|2 -> separator x
    int edgeAt(const QPoint& pos) const;  // 1|2 drag handle, else -1

    bool m_enabled[ModelCount] = {true, true, true, false, false, false};
    QStringList m_backends{
        QStringLiteral("Qualcomm HTP (QNN)"),
        QStringLiteral("CPU (reserve)")};
    QString m_backend;
    int m_hoverRow = -1;
    bool m_backendHover = false;
    // Column band state. Widths persist in QSettings;
    // the band itself is transient desk chrome (setDeskEditable).
    bool m_deskEditable = false;
    int m_colW[2] = {180, 84};   // Model, Enabled; Backend takes the rest
    int m_dragEdge = -1;         // 1 = Model|Enabled, 2 = Enabled|Backend
    int m_dragX = 0;
    int m_dragW[2] = {180, 84};
    bool m_hoverSplit = false;   // SplitHCursor owned by a separator
};

} // namespace evision
