#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <QTimer>
#include <QWidget>

#include <memory>

#include "core/FrameSource.h"

namespace evision {

// ------------------------------------------------------------------ #
// VideoView: the video window body (spec: headerless panel body, 10-26 px
// frame chrome is drawn by WorkspaceWindow). Renders the latest
// Frame: source image + classification/detection overlay
// (per-class boxes, label + confidence).
//
// Two feed modes (same widget, either one or both):
//   pull  — setSource(): internal ~30 fps timer grabs FrameSource.
//   push  — present(frame): an external inference loop (e.g. the
//           YOLOv8 agent's worker thread hops to the GUI thread) hands
//           in finished frames; the widget just paints whatever arrives.
//
// The YOLOv8 integration point is `FrameSource`: a backend
// (V4L2 capture + on-device model) implements the open/grabFrame
// contract (core/FrameSource.h) and swaps in without touching this
// widget. No source = the body renders NO SIGNAL, never synthetic data.
// Cross-platform pure Qt (Windows = GUI debug, target = Linux/V4L2).
//
// ------------------------------------------------------------------ #
// VIDEO INTEGRATION GUIDE (the video integration is done by ANOTHER
// code agent — everything it must know, here)
// ------------------------------------------------------------------ #
// 1. SHOWING A FULL IMAGE / VIDEO:
//    - Implement `FrameSource` (V4L2 + on-device model): open(spec) ->
//      grabFrame() { image (QImage), timestampMs, objects[], valid }.
//      The Frame struct (FrameSource.h) is the exact shape; boxes use
//      SOURCE-pixel
//      coordinates — the widget maps them.
//    - PULL: the host calls setSource(src); a 33 ms GUI-thread timer
//      grabs ~30 fps. Keep grabFrame() bounded (< ~30 ms) or the timer
//      builds a backlog. PUSH: leave the source null and hand finished
//      frames via present(frame) — but ALWAYS from the GUI thread (hop
//      with QMetaObject::invokeMethod or a queued frameReady emit).
//      NEVER call present()/update() from a worker thread.
//    - FULL-FRAME DRAWING IS ALREADY DONE: paintEvent() aspect-FITS
//      the image into the widget's own rect (letterbox, never crop)
//      and maps the detection overlay through the same transform.
//      CHROME-INNER: the widget is the FRAME'S full-bleed
//      content child (the old 2 px perimeter inset band is gone) and
//      the frame's ring OVERLAY paints its 1-2 px keyline/state ring
//      ON TOP of pixels 0..1 — do NOT add your own margins and do NOT
//      paint outside your rect().
// 2. STREAMING GATE (desk-state rule): the host closes setStreaming()
//    while the desk is CONFIG (layout editing, video not running) and
//    reopens it in the WORKING (frozen) desk — the online stream runs
//    ONLY there. Respect the gate as-is; the calm "STREAM PAUSED"
//    placeholder is drawn by the widget.
// 3. OVERLAP INVARIANTS (do not fight the chrome — the earlier
//    "left/top only highlight" bug came from content/ring collision):
//    - CHROME-INNER: the widget is full-bleed — it runs to
//      the frame edge, no perimeter inset band. The frame's ring
//      OVERLAY (raised above the content) paints its 1-2 px keyline /
//      state ring over the outermost pixels 0..(bw-1); a bodyless ring
//      is capped at 2 px so it never covers more than 2 px of the
//      video. Paint inside your rect() only.
//    - CONFIG-desk close chip: a 20x20 semi-transparent × overlay at
//      (w-26, 6), raised ABOVE the content — keep critical affordances
//      out of the top-right corner.
//    - The 8-zone resize ring owns the outermost 6 px of the LIVE
//      desk; on the FROZEN desk the content is opaque and interactive.
//    - Minimum window 240x135 (VideoView) / 240x120 (frame); the
//      workspace clamp keeps 24 px of a window on the canvas.
// ------------------------------------------------------------------ #
class VideoView : public QWidget {
    Q_OBJECT
public:
    explicit VideoView(QWidget* parent = nullptr);
    ~VideoView() override;

    // Pull mode: starts the grab timer for `src` (nullptr stops it).
    // The previous source is closed when this view was its only owner;
    // a source shared by several views is left open for the others.
    void setSource(std::shared_ptr<FrameSource> src);

    // Push mode: display a finished frame (image + detections).
    void present(const Frame& frame);

    // Overlay (detection boxes) on/off; the frame itself always shows.
    void setOverlayOn(bool on);
    bool overlayOn() const { return m_overlayOn; }

    // Selective boxes: all detections stay in memory and remain clickable
    // (objectAt), but only the chosen Target is painted. With no Target
    // selected the picture stays clean.
    void setSelectiveBoxes(bool on);
    bool selectiveBoxes() const { return m_selectiveBoxes; }

    // Detection overlay from an INDEPENDENT consumer (the YOLO
    // FrameBus subscription). `objects` are in source pixels, `busSequence`
    // is the core::FrameBus sequence they were computed on and `stampMs`
    // the mono clock when the result landed. Boxes stay on screen across
    // frames until the next prediction; they are dropped after 2 s without
    // an update, on a source switch and when the streaming gate closes.
    void setDetectionOverlay(const QVector<TrackedObject>& objects,
                             quint64 busSequence, qint64 stampMs);
    void clearDetectionOverlay();
    quint64 detectionOverlaySequence() const { return m_overlaySeq; }

    // ROI target: identity-first. A detection is the target when its
    // persistent ReID Object ID equals `reIdId`; while its Object ID is
    // still unknown (ReID off or no match yet) the ByteTrack id
    // `trackId` decides instead. reIdId 0 = track-only matching. This
    // way the target survives a track-id change (the loop boundary in a
    // repeated video): the new track adopts the same Object ID and
    // stays green. The target is drawn GREEN with the "Target ✓" chip
    // and the Tracking Target HUD; -1 / 0 = no target.
    void setTargetIdentity(int reIdId, int trackId);
    void setTargetTrackId(int id) { setTargetIdentity(0, id); }
    int targetTrackId() const { return m_targetId; }
    int targetObjectId() const { return m_targetReIdId; }

    // Click-to-target hit test: a click inside a YOLO box selects that
    // target. Returns the
    // TrackedObject::objectId of the detection box DRAWN under `viewPos`
    // (widget-local), or -1 for an empty spot. The mapping is the same
    // zoom/aspect-fit/centering transform paintContent uses, so the box
    // is tested exactly where it is visible; letterbox/padding counts as
    // empty. Overlapping boxes: the SMALLEST containing box wins (the
    // innermost object). Untracked boxes (objectId <= 0) are skipped —
    // the target model is id-based, and an id shared by every box could
    // not name one row in Detected Objects.
    int objectAt(const QPoint& viewPos) const;
    // Same hit test, but hands back the WHOLE detection so the caller
    // can arm the identity-first target (it needs the ReID Object ID,
    // not only the ByteTrack id). Returns false for an empty spot.
    bool objectInfoAt(const QPoint& viewPos, TrackedObject& out) const;

    // Short trajectory tails under the boxes — the tracker's recent
    // box-centre history (TrackedObject::trail). On by default; the
    // Settings dialog's "Trails" checkbox drives it.
    void setTrailsOn(bool on) { m_trailsOn = on; update(); }
    bool trailsOn() const { return m_trailsOn; }
    // The HUD (FPS / latency, LIVE, ROI Mode, Tracking Target panel).
    // On by default; the host may hide it on auxiliary windows.
    void setHudOn(bool on);
    bool hudOn() const { return m_hudOn; }

    // Pull-timer gate, a plain host API. Default OPEN. The host
    // closes it while the desk is CONFIG (unfrozen — the video is NOT
    // running; the body shows "STREAM PAUSED") and reopens it on the
    // WORKING desk (frozen — the online stream runs). present() (push
    // mode) is unaffected.
    void setStreaming(bool on);
    bool  streaming() const { return m_streaming; }

    // LOCAL pause for THIS window's stream (VideoToolbar ⏸/▶ —
    // independent of the desk gate; pausing one window does not unfreeze
    // the desk). While paused the pull timer keeps running
    // but the grab is skipped, the last frame stays on screen with a
    // "PAUSED" badge, and no new frames are presented.
    void setPaused(bool on);
    bool paused() const { return m_paused; }

    // LIVE badge gate: ONLINE sources (V4L2 / CSI / IP) keep the LIVE /
    // PAUSED pill; OFFLINE ones (video file, still picture) hide it —
    // there is no live stream to report.
    void setSourceOnline(bool on);
    bool sourceOnline() const { return m_online; }

    // Switching overlay: immediately after Apply the old picture is
    // cleared and a label is shown, so the switch is visibly in progress.
    // Drops the OLD picture on the spot (the previous source's frame is
    // discarded, not merely hidden) and paints `text` centred until the
    // next valid frame arrives (pull or push). Empty text clears it.
    // A 5 s guard falls back to the normal NO SIGNAL/PAUSED body so a
    // dead source never leaves a permanent "switching" notice.
    void showSwitching(const QString& text);
    QString switchingText() const { return m_switching; }

    // Zoom of the displayed image relative to the aspect-fit
    // (VideoToolbar −/FIT/+): 1.0 = full fit, >1 crops (painter
    // clips to the widget rect), <1 letterboxes more. Clamped to
    // [0.25, 16]; overlay boxes stay glued through the same transform.
    void setZoom(double z);
    double zoom() const { return m_zoom; }

    // Image tune (VideoToolbar's bare vertical sliders):
    // display-side brightness / contrast / saturation, each -100..+100
    // with 0 = neutral (no change). Applied to the presented image like
    // zoom is a presentation transform — the source pipeline never sees
    // it. All-zero = the image is drawn straight.
    void setAdjust(int brightness, int contrast, int saturation);
    int adjustBrightness()   const { return m_adjB; }
    int adjustContrast()     const { return m_adjC; }
    int adjustSaturation()   const { return m_adjS; }

    // The last presented frame (image + objects) — the snapshot button
    // (⊞, VideoToolbar) hands currentFrame().image() to the host,
    // which saves it to disk. Valid only after the first frame.
    const Frame& currentFrame() const { return m_frame; }

    // AIM CROSSHAIR: the reticle is not a bitmap QCursor anymore: the
    // host sets a BLANK cursor on the body and feeds the pointer
    // position here, and paintEvent draws a 1 px CROSS in
    // CompositionMode_Difference against white — an inversion of the
    // picture pixels under the aim. No colour of its own, no halo, so
    // it reads equally on a bright sky and a dark object. Off by
    // default; the host enables it together with the blank-cursor
    // policy (the demo: selective mode + a running model).
    void setAimCursor(bool on);
    bool aimCursor() const { return m_aimOn; }
    // Pointer position in VIEW coordinates, fed by the host frame on
    // every hover move; (-1, ...) hides the cross (leave / CONFIG).
    void setAimPosition(const QPoint& pos);

    // What the window SHOWS, rendered for the ⊞ snapshot: the same
    // composition as paintEvent (display tune, zoom/aspect crop,
    // detection overlay, HUD) but at the SOURCE image's native pixel
    // density — the visible part of the picture at 1 source pixel per
    // saved pixel. Never a screen grab (that downsamples to the window)
    // and never an artificial upscale (a window larger than the source
    // saves the native pixels as-is). Null while no frame is shown.
    QImage snapshotImage() const;

signals:
    // Emitted after a frame is shown (pull or push) — for counters,
    // stats panels and future persistence hooks.
    void frameShown(const Frame& frame);

    // Emitted ONCE per newly painted source frame (sequence changed) with
    // shownMs stamped — the display end of the video-path metrics.
    // Repaints of the same frame (resize, zoom,
    // tune) do not re-emit; non-capture frames (sequence 0) are not
    // measured.
    void frameDisplayed(const Frame& frame);

    // Same "new frame only" rule as frameDisplayed, but with the
    // exact cost of THIS paint — the picture layer alone, excluding the
    // rest of paintEvent. `startMs`/`paintMs` are the mono-clock interval
    // paintContent() occupied; the frame carries the source stamps.
    void framePainted(const Frame& frame, qint64 startMs, double paintMs);

protected:
    void paintEvent(QPaintEvent*) override;

private:
    void paintHud(QPainter& p, const QRect& frameRect,
                  const QVector<TrackedObject>& objects) const;
    // The picture layer of paintEvent (image + pause badge + detection
    // overlay + HUD) in the given view rect. Split out so snapshotImage()
    // can repaint the SAME composition into an offscreen image under a
    // painter transform — one code path, no drift between screen and file.
    void paintContent(QPainter& p, const QRect& view) const;
    // The zoom-aware aspect-fit rect of the picture inside `view` —
    // the ONE transform paintContent, snapshotImage and objectAt share.
    QRect fittedRect(const QRect& view) const;
    // paintEvent's display-metrics bookkeeping (frameDisplayed emit, HUD
    // FPS window). Pure counters — snapshotImage() must not run this.
    // Returns true when this paint shows a NEW source frame (the
    // framePainted gate).
    bool updateDisplayMetrics();
    std::shared_ptr<FrameSource> m_source;
    QTimer* m_timer = nullptr;
    QElapsedTimer* m_timerDebug = nullptr;
    Frame m_frame;          // last presented frame
    quint64 m_lastDisplayedSeq = 0;   // frameDisplayed de-dupe
    bool m_overlayOn = true;
    bool m_selectiveBoxes = false;
    bool m_trailsOn = true;
    // Pull-timer gate. Default OPEN (the widget works out of the box);
    // the host closes it while the desk is live (config mode) and
    // reopens it on freeze (working mode).
    bool m_streaming = true;
    // Local per-window pause (toolbar ⏸) + display zoom (toolbar
    // −/FIT/+). Both are GUI-side presentation state only: the source
    // pipeline does not see them.
    bool m_paused = false;
    // Source kind for the HUD: a file / still source is offline, so the
    // LIVE pill is not drawn (default online — V4L2 / CSI / IP).
    bool m_online = true;
    double m_zoom = 1.0;
    // Display-side tune (setAdjust): the adjusted image shown in place
    // of m_frame.image; rebuilt on present() and on setAdjust().
    int m_adjB = 0, m_adjC = 0, m_adjS = 0;
    QImage m_display;
    // showSwitching(): the notice text; non-empty = the body shows it
    // instead of any picture (see the doc block above).
    QString m_switching;
    QTimer* m_switchTimer = nullptr;   // the 5 s fallback to NO SIGNAL
    // Latest independent (YOLO) prediction, drawn on top of m_frame.
    QVector<TrackedObject> m_overlayObjects;
    quint64 m_overlaySeq = 0;
    qint64 m_overlayStampMs = 0;
    // ROI target + HUD. The persistent ReID Object ID is the primary
    // identity; the ByteTrack id is the fallback for detections whose
    // Object ID is not assigned yet (and for ReID-off runs).
    int m_targetReIdId = 0;
    int m_targetId = -1;
    bool m_hudOn = true;
    int m_fpsFrames = 0;
    qint64 m_fpsWindowStart = 0;
    double m_dispFps = 0.0;
    // Aim crosshair (setAimCursor / setAimPosition): the inverted 1 px
    // cross follows the pointer; (-1, ...) = hidden.
    bool m_aimOn = false;
    QPoint m_aimPos{-1, -1};
};

} // namespace evision
