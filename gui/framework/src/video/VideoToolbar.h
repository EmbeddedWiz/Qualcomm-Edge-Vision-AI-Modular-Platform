#pragma once

#include <QWidget>

#include <QComboBox>
#include <QIcon>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QString>
#include <QVector>

class QCheckBox;
class QHBoxLayout;

namespace evision {

// ------------------------------------------------------------------ #
// The horizontal control band at the BOTTOM of a video (bodyless)
// window: it sits below the picture and drives the image shown in that
// window; the video area shrinks by the band height, so the band never
// overlaps the picture.
//
// Layout: a 24 px band added to the frame's VERTICAL layout BELOW the
// video content — the image area shrinks by exactly kTBH pixels, the
// band NEVER overlaps the picture (unlike the top-right close chip,
// which is a hover overlay by design). Inset math: the band sits
// inside the bodyless 2 px perimeter inset, so the 1-2 px keyline/
// state ring in pixels 0..1 stays visible on all four sides
// (WorkspaceWindow.h "PERIMETER / OVERLAP INVARIANTS").
//
// Controls, left to right (the recommended set):
//   [⏸/▶]  local pause for THIS window's stream (does NOT unfreeze the
//          whole desk — the desk-state gate stays the host's setStreaming)
//   [−][FIT][+]  zoom the displayed image relative to the aspect-fit
//   [◉]    toggle the detection overlay on/off
//   [◎]    selective boxes: paint ONLY the chosen Target (the mode is
//          global — the host fans it out to every window)
//   [⊞]    snapshot: the host saves the current frame (QImage) to disk
//   [combo] CMOS camera resolution presets (4 examples: 1080p/720p/540p/480p);
//          the selection is forwarded to the host, which re-opens the
//          FrameSource with spec "<W>x<H>" (FrameSource::open)
//   .... [FPS] right-aligned live frame-rate counter
//
// Desk-state rule (same as the sub-window strip buttons): the band is
// ALWAYS VISIBLE; in the CONFIG (unfrozen) desk
// the stream-dependent controls are DISABLED — setStreamControlsEnabled.
//
// Portability: plain Qt widgets only, no platform code (the shared source
// must build on Win x64 -> Linux x86_64 -> Linux ARM64 unchanged).
// ------------------------------------------------------------------ #
class VideoToolbar : public QWidget {
    Q_OBJECT
public:
    static constexpr int kTBH = 24;   // band height (the image shrinks by this)

    explicit VideoToolbar(QWidget* parent = nullptr);

    // CONFIG desk: disable every control (the image is not running).
    // WORKING desk: re-enable. The band itself stays visible either way.
    void setStreamControlsEnabled(bool on);

    // The right-aligned FPS counter (0 while the stream is not running).
    void setFps(int fps);

    // Mirror the SOURCE transport into the [pause] button WITHOUT emitting
    // streamToggled: a file parked at its end, or stopped, shows the PLAY
    // triangle = ready to start again. running=true keeps the PAUSE bars.
    void setStreamRunning(bool running);

    // Mirror the GLOBAL selective-boxes mode into this band's chip WITHOUT
    // emitting selectiveToggled (the host fans the state out to all bands).
    void setSelectiveChecked(bool on);

    // The currently selected resolution preset ("1920x1080", ...).
    QString resolution() const;
    // Show the ACTUAL capture size (the host syncs it after the source
    // opens: UVC negotiates its own mode). No resolutionChanged is
    // emitted — this is a display update, not a user command.
    void setResolution(const QString& spec);

    // Every floating popup this band owns (the camera strip + sliders).
    void closePopupPanels();

    // ---- Camera controls popup -------------------------------------
    // The host feeds ALL integer camera controls (brightness, contrast,
    // gain, gamma, ...), the band paints them in a floating panel opened
    // by the [sliders] button above the band. The framework stays
    // data-agnostic: it never touches V4L2 — it reports the id/value
    // and the host writes them to the device. Call it every poll tick;
    // values update in place, widgets rebuild only when the set of
    // controls itself changes (ids/names/bounds), so dragging a slider
    // is never interrupted.
    struct CameraControl {
        int id = 0;
        QString name;
        int minimum = 0;
        int maximum = 0;
        int step = 1;
        int defaultValue = 0;
        int value = 0;
        bool enabled = true;   // false = auto-driven (inactive) control
    };
    void setCameraControls(const QVector<CameraControl>& list);

    // Open/close the panel programmatically — the same path as the
    // [sliders] button. expandRow >= 0 also opens that row's slider
    // (hosts that want a specific control in front, verification shots).
    void openCameraPanel(bool open, int expandRow = -1);

    // ---- Seek row (video-file positioning) --------------------------
    // For a file source: the row sits ABOVE the button row and stays
    // hidden until the host says the current source can seek. When
    // shown, the band grows by kSeekH and the picture shrinks by the
    // same amount.
    static constexpr int kSeekH = 16;
    void setSeekAvailable(bool on, qint64 durationMs = 0);
    void setSeekPosition(qint64 positionMs);
    // Loop playback: a label-less checkbox at the HEAD of the seek row
    // (minimal width, for looped playback). The framework only carries
    // the flag; the host applies it to the
    // file source. setLoopEnabled() updates every band silently.
    bool loopEnabled() const;
    void setLoopEnabled(bool on);

signals:
    // streamToggled: true = the user asked to PAUSE this window's
    // stream (local gate, see VideoView::setPaused); false = resume.
    void streamToggled(bool paused);
    void zoomIn();
    void zoomOut();
    void zoomFit();
    void overlayToggled(bool on);
    // The selective-boxes chip: true = paint only the Target.
    void selectiveToggled(bool on);
    void snapshotRequested();
    // The FrameSource spec string for the selected preset, e.g.
    // "1280x720" — the host re-opens the source with this spec.
    void resolutionChanged(const QString& spec);
    // The camera panel: one integer control moved / the panel's reset
    // clicked (the host writes the defaults — the framework only asks).
    void cameraControlChanged(int id, int value);
    void cameraResetRequested();
    // Seek row interaction (the host seeks the file source).
    void seekRequested(qint64 positionMs);
    // The loop checkbox in the seek row (the host repeats the file).
    void loopChanged(bool on);

protected:
    void resizeEvent(QResizeEvent* e) override;
    // While the camera panel is open the filter sits on qApp: a click
    // anywhere outside the panel (or Escape) closes it. The SAME filter
    // is installed on the band and every child for the chrome claim
    // below.
    bool eventFilter(QObject* obj, QEvent* e) override;

private:
    // CHROME CLAIM over the band. The band is full-bleed to the frame
    // edge, so the frame's bottom 6 px resize ring lies
    // INSIDE it; the band's fixed ArrowCursor and its children's presses
    // hid the ring. Same pattern as LogView's chromeFilter: inside the
    // ring the event is the FRAME's (cursor mirrored onto the band,
    // press/move/release forwarded), outside it the band's controls win.
    // Returns true when the event was consumed for the frame.
    bool chromeFilter(QWidget* w, QEvent* e);
    bool m_chromePress = false;      // a press was forwarded to the frame

    // Non-const on purpose: it creates child widgets PARENTED to `this`,
    // so a const method (const VideoToolbar* -> QWidget*) could not
    // pass the parent. The button carries a PAINTED ICON, no text —
    // the old ASCII glyphs ("II", ">", "-", "FIT", "+", "O", "[]")
    // read as dashes/bars with no clear meaning, so each control now
    // leads with a crisp 14 px
    // QPainter-painted pictogram of standard media semantics.
    QPushButton* makeBtn(const QIcon& icon, const QString& tip, int w = 24);

    // The painted icons by kind (paintIcon in the .cpp, DPR-aware):
    //   "play" / "pause"   stream gate — the button swaps between them
    //   "zoomIn"/"zoomOut" magnifier with + / -
    //   "fit"              corner brackets + fitted block (aspect-fit)
    //   "eye" / "eyeOff"   detection overlay on / off (struck)
    //   "selective"        one box + reticle = target-only mode
    //   "snapshot"         photo frame (sun + ridge) = save the frame
    QIcon iconFor(const QString& kind);

    QPushButton* m_pause = nullptr;
    QPushButton* m_zoomOut = nullptr;
    QPushButton* m_zoomFit = nullptr;
    QPushButton* m_zoomIn = nullptr;
    QPushButton* m_overlay = nullptr;
    QPushButton* m_selective = nullptr;
    QPushButton* m_snapshot = nullptr;
    QComboBox* m_resCombo = nullptr;
    QLabel* m_fps = nullptr;

    // Camera-controls popup: [sliders] button in the band, the panel
    // floats over the picture (child of window(), like the tune rods).
    QPushButton*  m_camBtn = nullptr;
    QWidget*      m_camPanel = nullptr;    // lazily built
    QHBoxLayout*  m_camRowLay = nullptr;   // the ONE-ROW button strip
    QString       m_camKey;                // identity of the current control set
    bool          m_streamOn = true;       // setStreamControlsEnabled state
    // One control = one SMALL icon button in the floating strip
    // (a short one-row strip of small icon buttons); clicking it floats
    // its bare vertical slider above the strip (the same language as
    // the tune rods). Only one slider is open.
    struct CamRow {
        int id = 0;
        int defaultValue = 0;
        QPushButton* rowBtn = nullptr;
        QWidget* floatBox = nullptr;    // live value + vertical slider
        QSlider* slider = nullptr;
        QLabel* sliderValue = nullptr;
    };
    QVector<CamRow> m_camRows;
    void ensureCamPanel();     // builds the hidden strip once
    void toggleCamPanel(bool open);
    void rebuildCamRows(const QVector<CameraControl>& list);
    void collapseCamRows(QPushButton* except = nullptr);
    void placeCamPanel();
    void placeCamFloaters();

    // Seek row (see setSeekAvailable): hidden until a file source runs.
    QWidget* m_seekRow = nullptr;
    QCheckBox* m_loop = nullptr;   // label-less: minimal width
    QSlider* m_seek = nullptr;
    QLabel*  m_seekTime = nullptr;
    bool     m_seekOn = false;
};

} // namespace evision
