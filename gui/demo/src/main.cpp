#include <QApplication>
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QCursor>
#include <QDate>
#include <QElapsedTimer>
#include <QDateTime>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHostInfo>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QDialog>
#include <QLineEdit>
#include <QList>
#include <QLockFile>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QPointer>
#include <QPolygonF>
#include <QPushButton>
#include <QRadioButton>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTableWidget>
#include <QThread>
#include <QTime>
#include <QTimer>
#include <QUrl>

#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <thread>

#include "Version.h"
#include "theme/Theme.h"
#include "shell/AppIcon.h"
#include "shell/FramelessWindow.h"
#include "shell/TitleBar.h"
#include "workspace/Workspace.h"
#include "workspace/WorkspaceWindow.h"
#include "workspace/WindowRegistry.h"
#include "workspace/DeskLayoutStore.h"
#include "video/VideoView.h"
#include "video/VideoToolbar.h"
#include "video/FrameBusBridge.h"
#include "video/V4l2FrameSource.h"
#include "video/ImageFileFrameSource.h"
#include "video/VideoFileFrameSource.h"
#include "video/NetworkStreamFrameSource.h"
#include "video/DecodePref.h"
// Online -> Social: the live web source exists only when the build
// compiled it (EVISION_BUILD_SOCIAL=OFF removes it entirely).
#ifdef EVISION_HAS_SOCIAL
#include "video/social/LiveWebFrameSource.h"
#include "video/social/LiveWebResolver.h"
#include "video/social/UrlTools.h"
#endif
// GUI broadcast channel: desk -> H.265 ->
// RTP/UDP, started by --broadcast. Compiled only with EVISION_BUILD_BROADCAST.
#ifdef EVISION_HAS_BROADCAST
#include "broadcast/BroadcastConfig.h"
#include "broadcast/GuiBroadcaster.h"
#endif
#include "video/VideoMetrics.h"
#include "log/LogView.h"
#include "monitor/SystemStatusView.h"
#include "monitor/SystemMetrics.h"
#include "metrics/LatencyMonitor.h"
#include "metrics/FrameTraceMonitor.h"
#include "metrics/PercentileChartView.h"
#include "metrics/PipelineTraceView.h"
#include "models/ModelsView.h"
#include "models/DetectionsView.h"
#include "models/ReIdObjectsView.h"
#include "input/SourceControlView.h"
#include "input/HostProbe.h"
#include "input/OnvifDiscovery.h"
#include "input/OnvifStreamUri.h"
#include "core/FrameSource.h"

// M3: the YOLO FrameBus consumer exists only when the inference layer was
// configured (a staged ONNX Runtime under third_party/onnxruntime).
#ifdef EVISION_HAS_INFERENCE
#include "inference/YoloFrameConsumer.h"
// Launch/environment breadcrumbs shared with the inference layer.
#include "evision/inference/RuntimeDiagnostics.h"
#endif
// M4: the tracker config type the Settings dialog edits (the library itself
// is always built — the framework links it unconditionally).
#include "evision/tracking/ByteTracker.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>
#ifdef __linux__
#include <unistd.h>
#endif
#include <random>

// ------------------------------------------------------------------ //
// evision_demo -- the Edge Vision AI Desktop console (workspace desk).
//
//   evision_demo                  the workspace desk: a headered main window
//                                  (title + ☰ menu + Freeze + min/
//                                  max/close) with workspace frames;
//                                  the VIDEO frame is the only
//                                  bodyless one; the frozen body
//                                  cursor is a RETICLE on the video
//                                  and a plain arrow on all other
//                                  frames. Starts in the FROZEN
//                                  (WORKING) state by default. The
//                                  legacy dock console is retired:
//                                  the desk above is the ONLY UI
//                                  mode, no key needed.
//   evision_demo --screenshot X   show the desk, wait, save the
//                                  window grab to X, quit. Synthetic
//                                  run: the desk file is NOT written.
//   evision_demo --ws-frozen      explicitly start in the FROZEN
//                                  (WORKING) state (now the default):
//                                  accent "Unfreeze" button, plain
//                                  1 px frame borders, the video
//                                  streams run, the video body shows
//                                  the reticle.
//   evision_demo --ws-live        start in the LIVE (config) state:
//                                  plain border on all frames, the
//                                  ACTIVE one gets the bright lime
//                                  2 px perimeter ring (positioning
//                                  affordance, live-only), hand cursor
//                                  on the video body.
//   evision_demo --desk-file P  desk persistence file for the workspace desk:
//                                  saved on exit, restored on start.
//                                  Default: next to the executable.
//   evision_demo --camera [DEV]  live camera in the video window through
//                                  V4l2FrameSource (Linux only; default
//                                  /dev/video9 CSI-2, media /dev/media0;
//                                  a UVC node like /dev/video0 works on
//                                  the VM). When no source opens, the
//                                  window shows NO SIGNAL; a CSI-2
//                                  failure is diagnosed (hardware OK vs
//                                  camera unplugged). A dark, noisy
//                                  picture is an expected result, not a
//                                  capture failure.
//   evision_demo --csi-diag      print the CSI-2 state (camss present?
//                                  sensor connected?) and quit; no GUI.
//   evision_demo --cam-size WxH  capture size for --camera (default 640x480)
//                                  — same modes the reference proved.
//   evision_demo --yolo-model P  M3: subscribe a YOLO consumer to the SAME
//                                  FrameBus the video windows draw from and
//                                  overlay its boxes; P is a YOLOv8/YOLO11
//                                  ONNX file. --yolo-conf F (default 0.25),
//                                  --yolo-threads N (default 4, CPU only).
//                                  --yolo-backend npu|cpu (default npu; the
//                                  QNN/Hexagon HTP path) and --yolo-qnn-root
//                                  DIR (default: the staged
//                                  third_party/onnxruntime-qnn/lib, found by
//                                  walking up from the binary). The NPU path
//                                  FAILS if the HTP graph placement cannot be
//                                  proven — it never falls back to CPU. Every
//                                  5 s a "[YOLO]" line reports fps, p50
//                                  inference and capture->result latency,
//                                  boxes, delivered/dropped and process CPU.
//                                  Requires the inference layer (a staged
//                                  ONNX Runtime under third_party/).
//   evision_demo --settings-shot X  open the Settings dialog, grab it to X,
//                                  quit (verification run; no desk write).
//   evision_demo --source-shot X   open the Input Source window, grab it,
//                                  quit (verification run; no desk write).
//   evision_demo --source-page P  page selected before the --source-shot
//                                  grab: csi / usb / ip / video / picture.
//   evision_demo --cam-shot X     open a video window over the live source
//                                  with the camera panel expanded, grab the
//                                  desk, quit (verification run).
//   evision_demo --trace-shot X   live source window + the Frame
//                                  trace tree-table (YOLO branch too when
//                                  --yolo-model is given), desk grab after
//                                  the trace has accumulated frames, quit.
//   evision_demo --reid-mode M    session-only gallery mode for A/B runs:
//                                  ema (production) / multi / v3.
//                                  Does not touch the persisted reid/mode.
//   evision_demo --snap-shot      press the ⊞ snapshot on a freshly opened
//                                  video window (the same signal a click
//                                  emits), save the PNG, quit. The saved
//                                  path goes to stderr, the launch log and
//                                  the Log window (verification run).
//   evision_demo --npu-shot X     M3 acceptance grab: live source picture
//                                  with YOLO boxes plus the
//                                  Profiling→YOLOv8-NPU window, grab, quit.
//   evision_demo --video-file P   start with the Video File input open on P
//                                  (the same VideoFileFrameSource the Input
//                                  Source list uses): the desk streams the
//                                  decoded file; the video toolbar seek line
//                                  tracks the source clock. Needs Qt
//                                  Multimedia; on the board through
//                                  GStreamer (H.265 -> gst plugins).
//   evision_demo --ip-camera URL  seed a registered IP camera on the IP
//                                  page (Apply-equivalent; persists).
//   evision_demo --ip-creds U:P   store the camera's login/password in the
//                                  access mini-window's per-camera slot.
//   evision_demo --ip-insecure    trust the camera's self-signed TLS cert
//                                  (the access window's checkbox).
//   evision_demo --ip-start       press the list's Start at boot: the
//                                  camera streams into the video windows
//                                  (rtsps via Qt Multimedia, https MJPEG
//                                  via Qt Network).
//   evision_demo --image-file P   start with the Picture input open on P
//                                  (ImageFileFrameSource): the picture runs
//                                  as a synthetic video stream (30 fps, own
//                                  clock, sequence/metrics like a camera).
//   With a live camera the demo prints one metrics line per window:
//   FPS + capture->show P50/P95/P99 (VideoMetrics).
//   (flags combine)
// ------------------------------------------------------------------ //
namespace {

// Crosshair reticle for the video body. It is NOT the default: the
// reticle is the SELECTIVE picker and appears only while boxes are
// hidden and the model runs. The TYPE is a 32 px cross, drawn by
// VideoView with CompositionMode_Difference (XOR = true inversion of the
// picture under the hairs) instead of a painted QCursor — the host sets a
// BLANK cursor here and drives VideoView::setAimCursor/setAimPosition
// (see refreshVideoPointers / videoReticleWanted and WorkspaceWindow::
// updateAimOverlay). Every other state — boxes visible, no classifier,
// CONFIG desk — uses the plain arrow.

// ------------------------------------------------------------------ #
// Log consoles are fed ONLY by real events: the synthetic DemoLogFeed
// is removed. The single worker→UI channel stays
// LogView::postLog()/postNow() — thread-safe, non-blocking (a real
// detector/thermal producer uses the same agent contract; a worker never
// touches a widget).

// The demo's SYSTEM STATUS producer lives after DemoVideoCtx (it needs
// the whole context: metrics/latency/probe/yolo stage). Every row reads
// a real source (SystemMetrics + the live pipeline counters).
class StatusFeed;

// MULTI-CONSUMER second consumer: a plain C++ handler that measures
// frame count, rate and processing time. It receives the SAME
// core::Frame instances the video
// windows show, on its OWN bounded queue and worker thread, and is
// deliberately slower than the capture tick (40 ms per frame) — so the
// demo exercises DropNewest for real and proves the GUI/publication are
// not blocked. Not a subsystem: counters + a sleep.
class FrameProbe final : public evision::core::IFrameSink {
public:
    explicit FrameProbe(int workMs) : m_workMs(workMs) {}

    void onFrame(std::shared_ptr<const evision::core::Frame> frame) override
    {
        const auto started = std::chrono::steady_clock::now();
        std::this_thread::sleep_for(std::chrono::milliseconds(m_workMs));
        lastUs.store(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - started)
                .count());
        lastSequence.store(frame->sequenceNumber);
        lastW.store(frame->width);
        lastH.store(frame->height);
        frames.fetch_add(1, std::memory_order_relaxed);
    }

    int workMs() const { return m_workMs; }

    std::atomic<std::uint64_t> frames{0};
    std::atomic<std::uint64_t> lastSequence{0};
    std::atomic<std::uint32_t> lastW{0};
    std::atomic<std::uint32_t> lastH{0};
    std::atomic<long long> lastUs{0};

private:
    int m_workMs;
};

// Demo video context: the demo-side state of the video windows (the
// live source + the heap list of live views). LIVES IN THE APP, not in
// the library: the program is a framework, all user-facing functions
// live in this one external file while the rest stays library code. An
// integration replaces cam's contents (another FrameSource) without
// touching the framework.
struct DemoVideoCtx {
    // The boot camera/capture source (nullptr = no source, the views
    // render NO SIGNAL). Every real mode — CSI-2/UVC, file, picture,
    // network — arrives here as a FrameSource, so VideoView and the
    // toolbar stay untouched.
    std::shared_ptr<evision::FrameSource> cam;
    // MULTI-CONSUMER: ONE capture point publishes every
    // frame into this bus; the video windows receive through the GUI
    // subscription and the probe below through its own queue.
    std::shared_ptr<evision::FrameBusBridge> bridge;
    FrameProbe* probe = nullptr;                          // 2nd consumer
    evision::core::SubscriptionId probeSub = 0;
    quint64 probeReportedFrames = 0;
    QElapsedTimer probeClock;
    // Minimal video-path metrics: FPS + capture->show
    // P50/P95/P99 from the frameDisplayed stamps. Null when metrics are off.
    evision::VideoMetrics* metrics = nullptr;
    // The latency measurement hub behind the Profiling window.
    // The video path records its segments here; every future compute
    // module agrees with the meter through record()/LatencyProbe with its
    // own stage name.
    evision::LatencyMonitor* latency = nullptr;
    // frameDisplayed de-dupe: one shared source paints in EVERY video
    // window and each paint emits — only the first paint of a sequence
    // is measured (the VideoMetrics rule).
    quint64 lastLatencySeq = 0;
    // Per-frame trace hub. Attached to the ONE
    // publish funnel at boot; the graph is static and every producer
    // caches its node ids below. Spans are recorded from the GUI thread
    // callbacks that already carry the exact stamps.
    evision::FrameTraceMonitor* trace = nullptr;
    // Connector seam: the host workspace — the ONE install point
    // of the monitor for window contents (Workspace::setTraceMonitor).
    // Kept here so teardown can DETACH every content before the monitor
    // is destroyed (future DSP/ISP/GPU panels hold the pointer).
    evision::Workspace* ws = nullptr;
    struct TraceNodes {
        evision::TraceNodeId root = evision::kInvalidTraceNode;
        evision::TraceNodeId source = evision::kInvalidTraceNode;
        evision::TraceNodeId hwDequeue = evision::kInvalidTraceNode;
        evision::TraceNodeId dequeueConvert = evision::kInvalidTraceNode;
        evision::TraceNodeId convertGrab = evision::kInvalidTraceNode;
        evision::TraceNodeId bus = evision::kInvalidTraceNode;
        evision::TraceNodeId display = evision::kInvalidTraceNode;
        evision::TraceNodeId paintWait = evision::kInvalidTraceNode;
        evision::TraceNodeId paint = evision::kInvalidTraceNode;
        evision::TraceNodeId displayFlow = evision::kInvalidTraceNode;
        evision::TraceNodeId yolo = evision::kInvalidTraceNode;
        evision::TraceNodeId yoloQueue = evision::kInvalidTraceNode;
        evision::TraceNodeId detect = evision::kInvalidTraceNode;
        evision::TraceNodeId tracking = evision::kInvalidTraceNode;
        evision::TraceNodeId reid = evision::kInvalidTraceNode;
        evision::TraceNodeId yoloFlow = evision::kInvalidTraceNode;
    } traceNodes;
    // framePainted de-dupe: same one-record-per-frame rule (keyed by the
    // bus sequence, which every window carries).
    quint64 lastTracePaintBusSeq = 0;
    // 1 Hz bus-accounting sampler state per traced branch. The counters
    // are cumulative per subscription and restart on pause/resume, so a
    // regression drops the stale history instead of reading as a
    // violation.
    struct TraceSubWatch {
        quint64 delivered = 0;
        quint64 dropped = 0;
        quint64 filtered = 0;
        bool have = false;
    };
    TraceSubWatch traceDisplaySub;
    // YOLO profile chain: the last result waiting for
    // a paint, so "result -> paint" is closed by the next frameDisplayed
    // that carries it.
    qint64 yoloReadyMs = 0;
    quint64 yoloReadyBusSeq = 0;
    // True once a QNN/HTP consumer exists: the
    // Profiling → YOLOv8-NPU row stays disabled until then.
    bool yoloNpuPresent = false;
    // Stage-name prefix of the backend that actually loaded ("YOLOv8-NPU" /
    // "YOLOv8-CPU"); empty when no consumer runs.
    QString yoloStage;
    QList<evision::VideoView*>* views = nullptr;
    // The video windows' bands: the source panel syncs their resolution
    // combo with the real capture size after Apply.
    QList<evision::VideoToolbar*>* toolbars = nullptr;
    // The open Input Source control (null while its window is closed):
    // a video window's play button re-opens the tree selection through
    // it when the feed has no open source.
    evision::SourceControlView* sourceView = nullptr;
    // THE console hub: one Log window — Info normal,
    // Warning amber, Error red + ×, micro-filter in the header). Every
    // open console receives the whole stream.
    QList<evision::LogView*> logViews;
    // The open Models windows: their column band is
    // CONFIG chrome and follows the desk lock, same as the Log header.
    QList<evision::ModelsView*> modelsViews;
    // ROI overlay: the open Detected Objects tables and
    // the marked target id shared by every video overlay (one target on
    // the desk at a time).
    QList<evision::DetectionsView*> detectionViews;
    // M5.3: the open Observed Objects windows (the ReID gallery, not the
    // per-frame detections). Same prune-on-destroy rule as the rest.
    QList<evision::ReIdObjectsView*> reidViews;
    // One target on the desk. IDENTITY-FIRST: the persistent ReID
    // Object ID names the target and survives the ByteTrack id changing
    // (the loop boundary of a repeated video); the track id is the
    // pick-time fallback while the Object ID is unassigned.
    int targetId = -1;
    int targetReIdId = 0;
    void setTarget(int trackId, int reIdId)
    {
        targetId = trackId >= 0 ? trackId : -1;
        targetReIdId = reIdId > 0 ? reIdId : 0;
        if (views)
            for (evision::VideoView* v : *views)
                if (v)
                    v->setTargetIdentity(targetReIdId, targetId);
        for (evision::DetectionsView* dv : detectionViews)
            if (dv)
                dv->setTarget(targetReIdId, targetId);
    }
    // Selective boxes: GLOBAL mode — only the chosen
    // Target is painted in every video window; the detections stay in
    // memory and clickable. Toggled by any band's chip.
    bool selectiveBoxesOnly = false;
    QList<evision::SystemStatusView*> statusViews;   // the System Status console
    QList<StatusFeed*> statusFeeds;   // the real-data producers
    // Input Source <-> settings panel seam (set by the panel builder).
    // The list's Start must open the SELECTED camera with the panel's
    // current editors, so the panel exposes its actions here instead of
    // the transport handler reaching into widgets.
    std::function<void(const QString&)> sourceShowDevice;  // fill details
    std::function<bool(QString*)> sourceOpenSelected;      // open+rewire
    std::function<void()> sourceRefreshDevices;            // rescan list
    // File inputs: the Input Source list AND its panel
    // open Video/Picture files through the SAME two seams, so a file is
    // never imported by a parallel picker.
    //   sourceOpenFile(type, path, error) — open + swap + rebind views
    //   sourceBrowseFile(type)            — file dialog, then the above
    std::function<bool(int type, const QString& path, QString* error)> sourceOpenFile;
    std::function<void(int type)> sourceBrowseFile;
    // The CURRENT bottom page's Apply action (every change goes through
    // the Apply button in the header). Installed
    // by whichever page buildSourceSettingsPanel() built; null on a
    // read-only page, which also leaves the header chip disabled.
    std::function<void()> sourceApplyCurrent;
    // A live USB open clears the file leaves' running states (one active
    // source, D-028): set by the Input Source wiring.
    std::function<void()> sourceFilesReset;
    // The file leaves' remembered paths: many files in
    // many places, switchable from the tree). Persisted so the list
    // survives a restart; the ACTIVE file is the one ctx->cam plays.
    QStringList videoFiles;
    QStringList imageFiles;
    // IP cameras registered from the IP page (typed RTSP URLs or ONVIF
    // endpoints picked from WS-Discovery), persisted the same way.
    QStringList ipCameras;
    // Online -> Social history: canonical watch URLs (stable tree keys),
    // persisted under source/socialUrls, newest first, capped at 12.
    QStringList socialUrls;
    // Custom names typed on saving a link; a blank
    // name falls back to the channel title derived from the URL.
    QHash<QString, QString> socialNames;
    // One selectable USB stream: the row's three combos (format /
    // resolution / rate) map their pick back onto this.
    struct UsbMode {
        QString format;
        QSize size;
        int fps = 0;
    };
    // node -> its advertised modes, parallel to the painted USB leaves.
    QHash<QString, QVector<UsbMode>> usbModes;
    // USB leaves hidden for THIS session by the remove chip; a new Scan
    // brings a hidden device back.
    QSet<QString> usbHidden;
    // CSI-2: the media-graph walk yields a capture
    // node per sensor; the same row machinery as USB paints them. The
    // media device and the sensor name belong to the node, so a mode
    // change re-opens the same route instead of re-scanning.
    QHash<QString, QVector<UsbMode>> csiModes;   // node -> Bayer modes
    QHash<QString, QString> csiMedia;            // node -> /dev/mediaN
    QHash<QString, QString> csiSensor;           // node -> sensor entity
    QSet<QString> csiHidden;
    // Short scan note painted in the USB/IP row gap ("not found",
    // "found 2 cams"); owned by the host, the view only elides it.
    QString usbScanNote;
    QString ipScanNote;
    QString csiScanNote;
    // Friendly IP names (ping name, host IP, or ONVIF name when present):
    // url -> display name. Loaded from QSettings on demand, filled by
    // the ONVIF scan and by a one-shot reverse-DNS lookup.
    QHash<QString, QString> ipNames;
    QSet<QString> ipLookups;   // lookups already in flight/done
    // Entry key -> the URL actually opened when an unplayable leaf (an
    // ONVIF rtsps URL) resolved to this camera's playable sibling
    // (a camera may error while its MJPEG sibling works).
    QHash<QString, QString> ipAlias;
    // Sources whose playback worked at least once IN THIS RUN: a
    // remembered source starts as "Undef" — not verified yet — and only
    // becomes "Ready" after a real open.
    QSet<QString> verified;
    // Loop playback checkbox state (seek row). Carried here so a file
    // opened later starts with the band's current choice; every video
    // band mirrors it through VideoToolbar::setLoopEnabled.
    bool loop = false;
    // The desk gate paused the file decoder (the seek row kept running
    // behind "STREAM PAUSED"). Only THIS pause is
    // undone on re-freeze — a user Stop/Pause stays as the user left it.
    bool fileGatePaused = false;
    // The desk lock state, mirrored here so
    // every play path (Apply, toolbar, source switch) can stay quiet
    // while the desk is UNFROZEN (CONFIG). Seeded from the start state
    // and kept in sync by Workspace::lockChanged.
    bool deskLocked = true;
#ifdef EVISION_HAS_INFERENCE
    // M3: the YOLO consumer and its reporting window (GUI thread only).
    evision::YoloFrameConsumer* yolo = nullptr;
    // The QNN runtime cannot create a second device in one
    // process (QNN_DEVICE_ERROR_INVALID_CONFIG), so OFF/ON and a backend
    // switch PAUSE the consumer instead of destroying it. One parked
    // consumer per backend, resumed on demand; both are freed at exit.
    evision::YoloFrameConsumer* yoloCacheNpu = nullptr;
    evision::YoloFrameConsumer* yoloCacheCpu = nullptr;
    // User intent ("the Object Detection row is ON"). Parking is async, so
    // an OFF->ON must wait for the teardown; a deferred start also aborts
    // if the row was switched OFF again while it waited.
    bool yoloWanted = false;
    quint64 yoloReported = 0;
    quint64 yoloReusedReported = 0;   // content-dedupe counter, this window
    quint64 reidEmbedsReported = 0;   // ReID meter, this window
    QElapsedTimer yoloClock;
    std::vector<double> yoloLatencyMs;     // capture -> result, this window
    std::vector<double> yoloInferenceMs;   // model forward, this window
    std::vector<double> yoloTrackingMs;    // ByteTrack update, this window
    int yoloBoxes = 0;                     // last prediction
    qint64 yoloCpuTicks = -1;
    qint64 yoloCpuMs = 0;
    // The model the Models toggle loads: resolved
    // once at boot — CLI path, else the tracked default on disk.
    QString yoloModelPath;
    // M5.1: the OSNet artifact the ReID stage loads, resolved once at boot
    // the same way (CLI --reid-model, else the tracked default).
    QString reidModelPath;
    // The YOLO branch's accounting sampler (see TraceSubWatch).
    TraceSubWatch traceYoloSub;
#endif
};

// The demo's real System Status producer. The hardware Sample
// (SystemMetrics: /proc, /sys) merged
// with the live pipeline counters — VideoMetrics (FPS + capture->show
// P50), the FrameBus probe (delivered frames per wall second) and the
// LatencyMonitor's inference stage (the rate the YOLO consumer
// actually computes at, NPU or CPU). 12 rows — the numbers that decide
// whether this board is healthy while the video path runs; nothing is
// simulated. GUI-thread object with a 1 s QTimer (a QTimer in a bare
// std::thread never fires); reading /proc and /sys is
// a few hundred bytes per second.
class StatusFeed final : public QObject {
public:
    StatusFeed(DemoVideoCtx* ctx, evision::SystemStatusView* view)
        : m_ctx(ctx), m_view(view)
    {
        declareRows();
        QObject::connect(&m_sys, &evision::SystemMetrics::updated,
                         this, &StatusFeed::onHardware);
        QObject::connect(view, &QObject::destroyed, this, &StatusFeed::stop);
        m_probeClock.start();
    }
    void start() { m_sys.start(1000); }
    void stop() { m_sys.stop(); }

private:
    using Glyph = evision::SystemStatusView::Glyph;

    static QString pctText(double v)
    {
        return v < 0.0 ? QStringLiteral("-")
                       : QString::number(v, 'f', 0) + QLatin1Char('%');
    }

    void declareRows()
    {
        if (!m_view)
            return;
        // One sample a second -> 15 minutes of sparkline per row.
        m_view->setHistoryCapacity(900);
        m_view->ensureRow(QStringLiteral("Video FPS"), Glyph::GEye, QColor("#FF9A3C"));
        m_view->ensureRow(QStringLiteral("Latency"), Glyph::GClock, QColor("#3DDC6E"));
        m_view->ensureRow(QStringLiteral("Bus FPS"), Glyph::GBars, QColor("#7CE38B"));
        m_view->ensureRow(QStringLiteral("CPU"), Glyph::GBars, QColor("#4DA3FF"));
        m_view->ensureRow(QStringLiteral("CPU big"), Glyph::GBars, QColor("#6FB2FF"));
        m_view->ensureRow(QStringLiteral("CPU clock"), Glyph::GDot, QColor("#9DC1FF"));
        m_view->ensureRow(QStringLiteral("RAM"), Glyph::GChip, QColor("#FF9A3C"));
        m_view->ensureRow(QStringLiteral("Temp"), Glyph::GThermo, QColor("#FF4D4D"));
        m_view->ensureRow(QStringLiteral("NPU"), Glyph::GChip, QColor("#25E1C4"));
        m_view->ensureRow(QStringLiteral("GPU"), Glyph::GBars, QColor("#25E1C4"));
        m_view->ensureRow(QStringLiteral("Disk"), Glyph::GChip, QColor("#3DDC6E"));
        m_view->ensureRow(QStringLiteral("Net"), Glyph::GEye, QColor("#3DDC6E"));
    }

    void onHardware(const evision::SystemMetrics::Sample& s)
    {
        if (!m_view)
            return;

        // Video path (VideoMetrics::stats() is GUI-thread only — we are).
        evision::VideoMetrics::Stats vm;
        if (m_ctx && m_ctx->metrics)
            vm = m_ctx->metrics->stats();
        const bool live = vm.frames > 0;
        m_view->setRowValue(QStringLiteral("Video FPS"),
                            live ? QString::number(vm.fps, 'f', 1)
                                 : QStringLiteral("-"),
                            live ? vm.fps : 0.0);
        m_view->setRowValue(QStringLiteral("Latency"),
                            live ? QStringLiteral("%1 ms").arg(vm.p50)
                                 : QStringLiteral("-"),
                            live ? double(vm.p50) : 0.0);

        // FrameBus: the probe's own deliveries over the wall clock.
        double busFps = 0.0;
        if (m_ctx && m_ctx->probe) {
            const quint64 total = m_ctx->probe->frames.load();
            const qint64 elapsed = m_probeClock.restart();
            if (m_probeReady && elapsed > 0)
                busFps = double(total - m_probeFrames) * 1000.0 / double(elapsed);
            m_probeFrames = total;
            m_probeReady = true;
        }
        m_view->setRowValue(QStringLiteral("Bus FPS"),
                            QString::number(busFps, 'f', 1), busFps);

        // CPU: all cores, the A78 cluster, its current clock.
        m_view->setRowValue(QStringLiteral("CPU"), pctText(s.cpuAllPct),
                            s.cpuAllPct);
        m_view->setRowValue(QStringLiteral("CPU big"), pctText(s.cpuBigPct),
                            s.cpuBigPct);
        m_view->setRowValue(
            QStringLiteral("CPU clock"),
            s.cpuBigMHz < 0.0
                ? QStringLiteral("-")
                : QString::number(s.cpuBigMHz, 'f', 0) + QStringLiteral(" MHz"),
            s.cpuBigMHz);

        m_view->setRowValue(
            QStringLiteral("RAM"),
            s.memTotalGb < 0.0
                ? QStringLiteral("-")
                : QStringLiteral("%1 / %2 GB")
                      .arg(s.memUsedGb, 0, 'f', 1)
                      .arg(s.memTotalGb, 0, 'f', 1),
            s.memUsedGb);

        // ONE temperature: the hottest zone only, and the label NAMES
        // the block it belongs to (e.g. "Temp (NPU) 95C").
        if (s.tempMaxC >= 0.0) {
            m_view->setRowLabel(
                QStringLiteral("Temp"),
                QStringLiteral("Temp (%1)")
                    .arg(s.tempMaxBlock.isEmpty() ? QStringLiteral("SOC")
                                                  : s.tempMaxBlock));
            m_view->setRowValue(QStringLiteral("Temp"),
                                QString::number(s.tempMaxC, 'f', 1)
                                    + QString::fromUtf16(u"°C"),
                                s.tempMaxC);
        } else {
            m_view->setRowLabel(QStringLiteral("Temp"), QStringLiteral("Temp"));
            m_view->setRowValue(QStringLiteral("Temp"), QStringLiteral("-"), 0.0);
        }

        // Inference rate from the stage the YOLO consumer actually runs
        // (the LatencyMonitor records one sample per prediction).
        QString inferText = QStringLiteral("idle");
        double inferFps = 0.0;
        if (m_ctx && m_ctx->latency && !m_ctx->yoloStage.isEmpty()) {
            const QString stage =
                m_ctx->yoloStage + QStringLiteral(" -> inference");
            // Five 1 s slots: the newest one is partial, so the rate is
            // summed (never read from a single bucket).
            const auto candles = m_ctx->latency->candles(
                stage, 1000, 5, m_ctx->latency->nowMs());
            int samples = 0;
            for (const auto& c : candles)
                samples += c.count;
            inferFps = double(samples) / 5.0;
            inferText = m_ctx->yoloStage.endsWith(QLatin1String("NPU"))
                            ? QStringLiteral("%1 fps").arg(inferFps, 0, 'f', 1)
                            : QStringLiteral("cpu %1 fps").arg(inferFps, 0, 'f', 1);
        }
        m_view->setRowValue(QStringLiteral("NPU"), inferText, inferFps);

        // GPU: the devfreq clock — the QCS6490 exposes no busy metric.
        m_view->setRowValue(
            QStringLiteral("GPU"),
            s.gpuMHz < 0.0
                ? QStringLiteral("-")
                : QString::number(s.gpuMHz, 'f', 0) + QStringLiteral(" MHz"),
            s.gpuMHz);

        m_view->setRowValue(
            QStringLiteral("Disk"),
            s.diskUsedPct < 0.0
                ? QStringLiteral("-")
                : QStringLiteral("%1% used, %2 GB free")
                      .arg(s.diskUsedPct, 0, 'f', 0)
                      .arg(s.diskFreeGb, 0, 'f', 1),
            s.diskUsedPct);

        m_view->setRowValue(
            QStringLiteral("Net"),
            s.netKbps >= 1024.0
                ? QStringLiteral("%1 MB/s").arg(s.netKbps / 1024.0, 0, 'f', 1)
                : QStringLiteral("%1 kB/s").arg(s.netKbps, 0, 'f', 0),
            s.netKbps);
    }

    QPointer<evision::SystemStatusView> m_view;
    DemoVideoCtx* m_ctx = nullptr;
    evision::SystemMetrics m_sys;   // owns its 1 s QTimer
    QElapsedTimer m_probeClock;
    quint64 m_probeFrames = 0;
    bool m_probeReady = false;
};

// Source failures NEVER go as text into the control: the log consoles get
// an Error row and the user gets an immediate popup. The popup is
// NON-MODAL and single-instance (a missing video file used to hang the
// program — the blocking modal froze the whole event loop until someone
// clicked OK).
void reportSourceError(DemoVideoCtx* ctx, QWidget* parent, const QString& text);
static void showSourceErrorBox(QWidget* parent, const QString& text);

// HUD source kind: a video FILE or a still PICTURE
// has no live stream, so the video windows drop the LIVE badge (and the
// "PAUSED" one too — the whole pill is meaningless offline). Every other
// source (V4L2 / CSI-2 / IP) stays ONLINE.
static bool sourceIsOnline(const DemoVideoCtx* ctx)
{
    if (!ctx->cam)
        return true;
    return !std::dynamic_pointer_cast<evision::VideoFileFrameSource>(ctx->cam)
        && !std::dynamic_pointer_cast<evision::ImageFileFrameSource>(ctx->cam);
}

static void syncViewsOnline(DemoVideoCtx* ctx)
{
    if (!ctx->views)
        return;
    const bool on = sourceIsOnline(ctx);
    for (evision::VideoView* v : *ctx->views)
        if (v)
            v->setSourceOnline(on);
}

// A missing file must be rejected BEFORE the windows are blanked (a
// missing video file used to hang the program). The old flow wiped every
// video window with the
// "Switching source…" notice, then hit the blocking error popup: the desk
// showed a frozen blank picture with an unresponsive dialog. Returns a
// non-empty reason when the current selection cannot be opened.
static QString selectionPrecheck(evision::SourceControlView* sc)
{
    using V = evision::SourceControlView;
    if (sc == nullptr)
        return QStringLiteral("No source control.");
    if (sc->selectedType() != V::Video && sc->selectedType() != V::Picture)
        return QString();
    const QString path = sc->selectedTypeEntry();
    if (path.isEmpty())
        return QStringLiteral("Pick a file leaf in the tree first.");
    const QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile())
        return QStringLiteral("File not found: %1").arg(path);
    return QString();
}

// A failed switch leaves the "Switching source…" notice up for its 5 s
// fallback, which reads as a hang. Clear it as soon as the open failed.
static void restoreViewsAfterFailedSwitch(DemoVideoCtx* ctx)
{
    if (!ctx->views)
        return;
    for (auto* vv : *ctx->views)
        if (vv)
            vv->showSwitching(QString());
}

// Selection-only Input Source: the switch seam and
// the "is anything feeding" probe are used by the video window's play
// button too, so they are declared before the toolbar wiring.
static void switchSourceToSelection(DemoVideoCtx* ctx,
                                    evision::SourceControlView* view);
static bool sourceAnyOpen(DemoVideoCtx* ctx);

// Log hub entries — defined further down, needed by the snapshot report.
static void postInfo(DemoVideoCtx* ctx, const QString& text);
static void postError(DemoVideoCtx* ctx, const QString& text);

// Re-open the LIVE USB camera with another stream from its mode combo
// (a mode change re-opens the stream). Shared by
// the row combo, the saved-token replay and the verification hook — the
// caller owns the view-side bookkeeping (row label, log lines).
static bool reopenUsbStream(DemoVideoCtx* ctx, const QString& key,
                            const QString& format, const QSize& size, int fps,
                            QString* error);

// Re-open the LIVE CSI-2 camera with another Bayer mode. The node's
// media device comes from the scan cache, the
// packing from the mode token; views/toolbars are rebound the same way
// reopenUsbStream does.
static bool reopenCsiStream(DemoVideoCtx* ctx, const QString& key,
                            const QString& format, const QSize& size,
                            QString* error);

// Selective boxes + the cursor policy. The mode is
// GLOBAL: one chip switches every video window and band. The RETICLE is
// a SELECTOR, so it is shown only when it can actually pick something:
// selective mode ON, overlay ON and a running model (CPU/NPU) — an
// unfrozen desk or a stopped classifier has no boxes and gets the plain
// arrow.
static bool videoReticleWanted(const DemoVideoCtx* ctx,
                               const evision::VideoView* vv)
{
    return ctx->selectiveBoxesOnly && !ctx->yoloStage.isEmpty()
           && vv->overlayOn();
}

static void refreshVideoPointers(DemoVideoCtx* ctx)
{
    if (!ctx->views)
        return;
    for (evision::VideoView* v : *ctx->views) {
        if (!v)
            continue;
        auto* fr = qobject_cast<evision::WorkspaceWindow*>(v->parentWidget());
        if (!fr)
            continue;
        // The reticle is painted by VideoView (XOR cross), so the real
        // cursor must be invisible where it aims. The pointer cursor is
        // used ONLY on the frozen body (WorkspaceWindow hover policy);
        // the CONFIG desk keeps its hand, so a blank there is harmless.
        const bool aim = videoReticleWanted(ctx, v);
        v->setAimCursor(aim);
        fr->setPointerCursor(aim ? QCursor(Qt::BlankCursor)
                                 : QCursor(Qt::ArrowCursor));
    }
}

// CONFIG parks every OFFLINE source: a video file's decoder is PAUSED, a
// still picture's synthetic clock is STOPPED. An ONLINE capture keeps
// running behind the "STREAM PAUSED" placeholder so it resumes instantly
// on re-freeze.
//
// The decoder state LAGS open(): GstVideoFileSource spins its worker and
// only THEN posts Playing through a queued signal, so a one-shot
// `state() == Playing` check right after open() sees the initial Stopped
// and skips the pause — the file then plays behind the placeholder.
// watchFileGate() is therefore armed at every creation
// site and re-parks the decoder on ANY later transition to Playing while
// the desk is unlocked: the open race, a loop restart and a seek resume
// all funnel through it. fileGatePaused still marks only a GATE pause,
// so re-freeze resumes exactly that and never overrides a user Stop/Pause.
static void watchFileGate(DemoVideoCtx* ctx,
                          const std::shared_ptr<evision::VideoFileFrameSource>& vf)
{
    // A WEAK capture: the connection is owned by the source itself, so a
    // strong one would form a reference cycle and keep the old decoder
    // (and its GStreamer pipeline) alive after a source switch.
    std::weak_ptr<evision::VideoFileFrameSource> weak = vf;
    QObject::connect(vf.get(), &evision::VideoFileFrameSource::stateChanged,
                     vf.get(), [ctx, weak](int state) {
        auto sp = weak.lock();
        if (!sp || ctx->cam.get() != sp.get()
            || state != evision::VideoFileFrameSource::Playing
            || ctx->deskLocked)
            return;
        sp->pause();
        ctx->fileGatePaused = true;
    });
}

// Re-apply the gate to the ACTIVE source on a desk-state change.
static void applyOfflineGate(DemoVideoCtx* ctx)
{
    if (!ctx->cam)
        return;
    if (auto vf = std::dynamic_pointer_cast<
            evision::VideoFileFrameSource>(ctx->cam)) {
        if (!ctx->deskLocked) {
            // State-based on purpose: a user Stop/Pause (Stopped/Paused)
            // stays as the user left it; the open race is the watcher's
            // job. A file that slipped into Playing between the signal
            // and this call is caught here too.
            if (vf->state() == evision::VideoFileFrameSource::Playing) {
                vf->pause();
                ctx->fileGatePaused = true;
            }
        } else if (ctx->fileGatePaused) {
            ctx->fileGatePaused = false;
            vf->play();
        }
    } else if (auto im = std::dynamic_pointer_cast<
                   evision::ImageFileFrameSource>(ctx->cam)) {
        im->setActive(ctx->deskLocked);
    }
}

// The demo-side wiring of a video window's bottom control band
// (a horizontal toolbar at the bottom of the video window for dynamic
// image control). The FRAMEWORK only
// exposes the band (WorkspaceWindow::videoToolbar) and its signals;
// every concrete behavior below — saving the snapshot file, the FPS
// counter, re-opening the V4L2 camera with the chosen CMOS preset —
// belongs to THIS demo file and is replaceable without touching the
// library. Snapshot destination: the exe directory (applicationDirPath
// = the project build tree), no hardcoded machine path.
static void wireVideoToolbar(evision::WorkspaceWindow* fr, evision::VideoView* vv,
                             DemoVideoCtx* ctx, bool locked)
{
    auto* tb = fr->videoToolbar();
    if (!tb)
        return;
    if (ctx->toolbars && !ctx->toolbars->contains(tb))
        ctx->toolbars->append(tb);
    // Prune on destruction — the SAME rule the views/log/status lists
    // already follow. Restoring a saved desk closes the default windows
    // (and the ☰ menu / ×-chip destroy any other), which takes their
    // bands with them; the mode-switch re-open walks this list, so a
    // dangling band is a use-after-free (switching the USB mode once
    // segfaulted inside QObject::blockSignals from
    // VideoToolbar::setResolution).
    QObject::connect(tb, &QObject::destroyed, [ctx, tb] {
        if (ctx->toolbars)
            ctx->toolbars->removeAll(tb);
    });
    // Show the REAL capture size: V4L2 negotiates its own mode, so the
    // static "1280x720" default would misreport a 640x480 stream.
    if (auto v4 = std::dynamic_pointer_cast<evision::V4l2FrameSource>(ctx->cam)) {
        const evision::V4l2FrameSource::Config c = v4->config();
        if (c.width > 0 && c.height > 0)
            tb->setResolution(QStringLiteral("%1x%2").arg(c.width).arg(c.height));
    }
    // Local stream pause (does NOT unfreeze the desk — the host gate
    // setStreaming stays the only desk-level switch). For a video FILE
    // the decoder pauses too, otherwise the buffered position would run
    // ahead of the frozen picture.
    QObject::connect(tb, &evision::VideoToolbar::streamToggled, vv,
                     [vv, ctx](bool paused) {
        // The feed has no open source (removed, or never connected):
        // the window's play button is the start control (the Input
        // Source transport band is retired).
        if (!paused && !sourceAnyOpen(ctx) && ctx->sourceView
            && ctx->sourceOpenSelected) {
            switchSourceToSelection(ctx, ctx->sourceView);
            return;
        }
        vv->setPaused(paused);
        if (auto vf = std::dynamic_pointer_cast<
                evision::VideoFileFrameSource>(ctx->cam)) {
            if (paused)
                vf->pause();
            // The CONFIG desk plays nothing — the band is disabled
            // there, this guard is the backstop.
            else if (ctx->deskLocked)
                vf->play();
        }
    });
    // Zoom relative to the aspect-fit (x1.25 / x0.8 steps, FIT = 1.0).
    QObject::connect(tb, &evision::VideoToolbar::zoomIn, vv,
                     [vv] { vv->setZoom(vv->zoom() * 1.25); });
    QObject::connect(tb, &evision::VideoToolbar::zoomOut, vv,
                     [vv] { vv->setZoom(vv->zoom() * 0.8); });
    QObject::connect(tb, &evision::VideoToolbar::zoomFit, vv,
                     [vv] { vv->setZoom(1.0); });
    QObject::connect(tb, &evision::VideoToolbar::overlayToggled, vv,
                     [ctx, vv](bool on) {
                         vv->setOverlayOn(on);
                         // No overlay = nothing to pick: the reticle
                         // falls back to the plain arrow.
                         refreshVideoPointers(ctx);
                     });
    // Selective boxes: the chip is one GLOBAL switch. Fan the state out
    // to every video window and every band, then re-evaluate the cursor
    // (the reticle exists only for the selective picker).
    QObject::connect(tb, &evision::VideoToolbar::selectiveToggled, vv,
                     [ctx](bool on) {
                         ctx->selectiveBoxesOnly = on;
                         if (ctx->views)
                             for (evision::VideoView* v : *ctx->views)
                                 if (v)
                                     v->setSelectiveBoxes(on);
                         if (ctx->toolbars)
                             for (evision::VideoToolbar* t : *ctx->toolbars)
                                 if (t)
                                     t->setSelectiveChecked(on);
                         refreshVideoPointers(ctx);
                     });
    // A window created mid-session inherits the global mode.
    tb->setSelectiveChecked(ctx->selectiveBoxesOnly);
    vv->setSelectiveBoxes(ctx->selectiveBoxesOnly);
    // Camera-controls popup: every UVC slider lives in the video band's
    // floating panel, not in the Input Source window. The
    // band stays data-agnostic: a 500 ms poll feeds the integer controls,
    // edits go straight to the device and persist by V4L2 control id —
    // the same `camera/<id>` keys the boot restore reads.
    //
    // File sources have no device controls, which used to leave the panel
    // empty and its button dead. The SAME panel now carries three
    // synthetic display-tune entries (negative ids never collide with
    // V4L2 ids) applied through VideoView::setAdjust — the ⛭ band is the
    // single regulator for the camera AND the viewed image. Values
    // persist in QSettings display/*.
    constexpr int kDispBrightness = -1;
    constexpr int kDispContrast = -2;
    constexpr int kDispSaturation = -3;
    auto applyDisplay = [ctx](int b, int c, int s) {
        if (ctx->views == nullptr)
            return;
        for (auto* v : *ctx->views)
            v->setAdjust(b, c, s);
    };
    {
        const QSettings store(QStringLiteral("EdgeVision"),
                              QStringLiteral("evision_demo"));
        vv->setAdjust(store.value(QStringLiteral("display/brightness"), 0).toInt(),
                      store.value(QStringLiteral("display/contrast"), 0).toInt(),
                      store.value(QStringLiteral("display/saturation"), 0).toInt());
    }
    QObject::connect(tb, &evision::VideoToolbar::cameraControlChanged, tb,
                     [ctx, applyDisplay](int id, int value) {
        QSettings store(QStringLiteral("EdgeVision"),
                        QStringLiteral("evision_demo"));
        if (id < 0) {
            int b = store.value(QStringLiteral("display/brightness"), 0).toInt();
            int c = store.value(QStringLiteral("display/contrast"), 0).toInt();
            int s = store.value(QStringLiteral("display/saturation"), 0).toInt();
            if (id == kDispBrightness)
                b = value;
            else if (id == kDispContrast)
                c = value;
            else if (id == kDispSaturation)
                s = value;
            store.setValue(QStringLiteral("display/brightness"), b);
            store.setValue(QStringLiteral("display/contrast"), c);
            store.setValue(QStringLiteral("display/saturation"), s);
            applyDisplay(b, c, s);
            return;
        }
        if (auto cam = std::dynamic_pointer_cast<evision::V4l2FrameSource>(
                ctx->cam))
            cam->setControl(id, value);
        store.beginGroup(QStringLiteral("camera"));
        store.setValue(QString::number(id), value);
        store.endGroup();
    });
    QObject::connect(tb, &evision::VideoToolbar::cameraResetRequested, tb,
                     [ctx, applyDisplay] {
        QSettings store(QStringLiteral("EdgeVision"),
                        QStringLiteral("evision_demo"));
        if (auto cam = std::dynamic_pointer_cast<evision::V4l2FrameSource>(
                ctx->cam);
            cam && cam->isOpen()) {
            store.beginGroup(QStringLiteral("camera"));
            for (const evision::V4l2FrameSource::ControlInfo& c : cam->controls()) {
                if (c.type != 1)
                    continue;
                cam->setControl(c.id, c.defaultValue);
                store.setValue(QString::number(c.id), c.defaultValue);
            }
            store.endGroup();
        }
        // Neutral display tune: Reset covers both halves of the panel.
        store.setValue(QStringLiteral("display/brightness"), 0);
        store.setValue(QStringLiteral("display/contrast"), 0);
        store.setValue(QStringLiteral("display/saturation"), 0);
        applyDisplay(0, 0, 0);
    });
    auto* camTimer = new QTimer(tb);
    camTimer->setInterval(500);
    QObject::connect(camTimer, &QTimer::timeout, tb, [ctx, tb] {
        QVector<evision::VideoToolbar::CameraControl> list;
        if (auto cam = std::dynamic_pointer_cast<evision::V4l2FrameSource>(
                ctx->cam);
            cam && cam->isOpen()) {
            for (const evision::V4l2FrameSource::ControlInfo& c : cam->controls())
                if (c.type == 1)
                    list.append({c.id, c.name, c.minimum, c.maximum, c.step,
                                 c.defaultValue, c.value, !c.inactive});
        }
        if (list.isEmpty()) {
            // No device: the viewed image's own tune (file/picture input).
            const QSettings store(QStringLiteral("EdgeVision"),
                                  QStringLiteral("evision_demo"));
            const int b =
                store.value(QStringLiteral("display/brightness"), 0).toInt();
            const int c =
                store.value(QStringLiteral("display/contrast"), 0).toInt();
            const int s =
                store.value(QStringLiteral("display/saturation"), 0).toInt();
            const QString names[3] = {QStringLiteral("Brightness"),
                                      QStringLiteral("Contrast"),
                                      QStringLiteral("Saturation")};
            const int ids[3] = {kDispBrightness, kDispContrast, kDispSaturation};
            const int values[3] = {b, c, s};
            for (int i = 0; i < 3; ++i)
                list.append({ids[i], names[i], -100, 100, 1, 0, values[i], true});
        }
        tb->setCameraControls(list);
    });
    camTimer->start();
    // Snapshot: save what the window SHOWS — display
    // tune, zoom/aspect crop, detection overlay — but at the source
    // image's native pixel density. Not a screen grab (that downsamples
    // to the window) and no artificial upscale/enhancement: the visible
    // picture lands on its own 1:1 pixel grid. PNG (lossless) into the
    // exe directory (PORTABILITY: no hardcoded machine path). Every
    // click reports its outcome — full path on stderr, the launch log
    // and the program's Log window — so a missing file is never silent.
    QObject::connect(tb, &evision::VideoToolbar::snapshotRequested, vv,
                     [vv, ctx] {
        auto report = [ctx](bool ok, const QString& text) {
            std::fprintf(stderr, "[SNAP] %s\n", qPrintable(text));
#ifdef EVISION_HAS_INFERENCE
            evision::inference::diag::appendLaunchLog(
                "[SNAP] " + text.toStdString());
#endif
            if (ok)
                postInfo(ctx, text);
            else
                postError(ctx, text);
        };
        const QImage img = vv->snapshotImage();
        if (img.isNull()) {
            report(false,
                   QStringLiteral("snapshot failed: no frame on screen"));
            return;
        }
        const QString path =
            QCoreApplication::applicationDirPath()
            + QStringLiteral("/evision_snap_%1.png")
                  .arg(QDateTime::currentDateTime().toString(
                      QStringLiteral("yyyyMMdd_hhmmss_zzz")));
        if (!img.save(path, "PNG")) {
            report(false, QStringLiteral("snapshot failed: cannot write %1")
                              .arg(path));
            return;
        }
        report(true, QStringLiteral("snapshot saved: %1 (%2x%3)")
                         .arg(path)
                         .arg(img.width())
                         .arg(img.height()));
    });
    // A collapse hides the picture area, so its floating popups go with
    // it; un-collapsing re-opens them only if the user re-clicks.
    QObject::connect(fr, &evision::WorkspaceWindow::collapseToggled, tb,
                     [tb](bool collapsed) { if (collapsed) tb->closePopupPanels(); });
    // CMOS resolution preset: re-open the V4L2 camera at "<W>x<H>".
    // File sources take a PATH, not a size — the combo is ignored for
    // them (the seek timer mirrors the file's real size back into it).
    QObject::connect(tb, &evision::VideoToolbar::resolutionChanged, vv,
                     [ctx](const QString& spec) {
                         if (ctx->cam
                             && std::dynamic_pointer_cast<
                                 evision::V4l2FrameSource>(ctx->cam))
                             ctx->cam->open(spec);
                     });
    // FPS counter: count frameShown over a 1 s window.
    auto* fpsTimer = new QTimer(vv);
    fpsTimer->setInterval(1000);
    QObject::connect(vv, &evision::VideoView::frameShown, vv, [vv](const evision::Frame&) {
        vv->setProperty("fpsCount", vv->property("fpsCount").toInt() + 1);
    });
    QObject::connect(fpsTimer, &QTimer::timeout, vv, [vv, tb] {
        const int n = vv->property("fpsCount").toInt();
        vv->setProperty("fpsCount", 0);
        tb->setFps(n);
    });
    fpsTimer->start();
    // Desk-state rule (same as the strip buttons):
    // the band is always visible; its stream controls are enabled only
    // on the WORKING (frozen) desk.
    tb->setStreamControlsEnabled(locked);
    // SEEK ROW for FILE playback (scrubbing the timeline, current time and
    // duration): the band grows by
    // 16 px only while a video FILE is the active source; the source
    // carries the source-video clock (position), the timer mirrors it
    // here and slider releases seek the player.
    QObject::connect(tb, &evision::VideoToolbar::seekRequested, tb,
                     [ctx](qint64 positionMs) {
        if (auto vf = std::dynamic_pointer_cast<
                evision::VideoFileFrameSource>(ctx->cam))
            vf->seek(positionMs);
#ifdef EVISION_HAS_SOCIAL
        else if (auto social = std::dynamic_pointer_cast<
                     evision::social::LiveWebFrameSource>(ctx->cam))
            social->setLagMs(positionMs);   // DVR lag slider
#endif
    });
    // Loop checkbox: one source, many bands — the
    // choice is carried in the context, applied to the file source at
    // once and mirrored into every other video band silently.
    QObject::connect(tb, &evision::VideoToolbar::loopChanged, tb,
                     [ctx](bool on) {
        ctx->loop = on;
        // The box is a user gesture (setLoopEnabled mirrors silently via
        // QSignalBlocker), so this is the one place to remember it; boot
        // reads "video/loop" back.
        QSettings().setValue(QStringLiteral("video/loop"), on);
        if (auto vf = std::dynamic_pointer_cast<
                evision::VideoFileFrameSource>(ctx->cam))
            vf->setLoop(on);
        if (ctx->toolbars) {
            for (auto* other : *ctx->toolbars) {
                if (other != nullptr)
                    other->setLoopEnabled(on);
            }
        }
    });
    auto* seekTimer = new QTimer(tb);
    seekTimer->setInterval(250);
    QObject::connect(seekTimer, &QTimer::timeout, tb, [ctx, tb, vv] {
        auto vf = std::dynamic_pointer_cast<evision::VideoFileFrameSource>(
            ctx->cam);
        const bool on = vf && vf->isOpen();
        tb->setSeekAvailable(on, on ? vf->duration() : 0);
        // the [pause] glyph mirrors the REAL stream, not a guess —
        // a file must be Playing (EOS/Stop parks it at 0 and shows the
        // PLAY triangle = ready), any live source must be open, a window
        // in local pause is not running, and the CONFIG gate parks every
        // source. No source at all = stopped.
        bool livePlaying = false;
        if (ctx->cam && ctx->deskLocked && !vv->paused()) {
            if (vf) {
                livePlaying = vf->state()
                              == evision::VideoFileFrameSource::Playing;
            } else if (auto img = std::dynamic_pointer_cast<
                           evision::ImageFileFrameSource>(ctx->cam)) {
                livePlaying = img->isOpen();
            } else if (auto v4 = std::dynamic_pointer_cast<
                           evision::V4l2FrameSource>(ctx->cam)) {
                livePlaying = v4->isOpen();
            } else if (auto net = std::dynamic_pointer_cast<
                           evision::NetworkStreamFrameSource>(ctx->cam)) {
                livePlaying = net->isOpen();
            }
#ifdef EVISION_HAS_SOCIAL
            else if (auto web = std::dynamic_pointer_cast<
                         evision::social::LiveWebFrameSource>(ctx->cam)) {
                livePlaying = web->isOpen();
            }
#endif
        }
        // Silent (QSignalBlocker inside): the state comes FROM the source.
        tb->setStreamRunning(livePlaying);
        if (on) {
            tb->setSeekPosition(vf->position());
            // A file has its own size; the camera preset combo would lie.
            if (!vf->videoSize().isEmpty())
                tb->setResolution(QStringLiteral("%1x%2")
                                      .arg(vf->videoSize().width())
                                      .arg(vf->videoSize().height()));
        } else if (auto img = std::dynamic_pointer_cast<
                       evision::ImageFileFrameSource>(ctx->cam);
                   img && img->isOpen() && !img->imageSize().isEmpty()) {
            // The still's own size, same rule (no seek: a picture has no
            // timeline, setSeekAvailable above already collapsed the row).
            tb->setResolution(QStringLiteral("%1x%2")
                                  .arg(img->imageSize().width())
                                  .arg(img->imageSize().height()));
        }
#ifdef EVISION_HAS_SOCIAL
        else if (auto social = std::dynamic_pointer_cast<
                     evision::social::LiveWebFrameSource>(ctx->cam);
                 social && social->isOpen()) {
            // DVR lag slider: the seek row acts as a LAG
            // positioner — 0 = live edge, maximum = the DVR window the
            // delayed-live proxy serves. The row appears once the first
            // playlist fetch reports the window.
            const qint64 windowMs = social->playlistWindowMs();
            tb->setSeekAvailable(windowMs > 0, windowMs);
            if (windowMs > 0)
                tb->setSeekPosition(social->lagMs());
            if (!social->videoSize().isEmpty())
                tb->setResolution(QStringLiteral("%1x%2")
                                      .arg(social->videoSize().width())
                                      .arg(social->videoSize().height()));
        }
#endif
        else if (auto net = std::dynamic_pointer_cast<
                       evision::NetworkStreamFrameSource>(ctx->cam);
                   net && net->isOpen() && !net->videoSize().isEmpty()) {
            // A live camera reports the size it actually delivers (the
            // phone gives 800x600 whatever the URL says). No timeline:
            // the seek row stays collapsed.
            tb->setResolution(QStringLiteral("%1x%2")
                                  .arg(net->videoSize().width())
                                  .arg(net->videoSize().height()));
        }
    });
    seekTimer->start();
    // A band created after the user already ticked Loop starts in sync.
    tb->setLoopEnabled(ctx->loop);
    // A file opened BEFORE its window existed (--video-file at boot)
    // plays behind the closed gate — park it with the window's initial
    // desk state; the gate handler resumes it on re-freeze.
    if (auto vf = std::dynamic_pointer_cast<evision::VideoFileFrameSource>(
            ctx->cam)) {
        if (vf->isOpen() && !locked
            && vf->state() == evision::VideoFileFrameSource::Playing) {
            vf->pause();
            ctx->fileGatePaused = true;
        }
    }
}

// The program's own Log window keeps the working narrative (only the
// TERMINAL is meant to go quiet). Info rows land in every Log
// console through the single hub.
static void postInfo(DemoVideoCtx* ctx, const QString& text)
{
    for (auto* lv : ctx->logViews)
        lv->postNow(evision::LogView::Info, text);
}

// Source open/close/start/stop events go to the Log window, never to
// the terminal (terminal = warnings and errors only).
static void traceSource(DemoVideoCtx* ctx, const QString& text)
{
    postInfo(ctx, text);
}

static QString compressedError(const QString& text)
{
    const QString one = text.simplified();
    return one.size() > 128 ? one.left(125) + QStringLiteral("...") : one;
}

static void postWarn(DemoVideoCtx* ctx, const QString& text)
{
    for (auto* lv : ctx->logViews)
        lv->postNow(evision::LogView::Warning, compressedError(text));
}

static void postError(DemoVideoCtx* ctx, const QString& text)
{
    for (auto* lv : ctx->logViews)
        lv->postNow(evision::LogView::Error, compressedError(text));
}

#ifdef EVISION_HAS_INFERENCE
// Median of a GUI-thread-only sample vector; sorting at the 5 s report
// cadence costs nothing.
static double medianOf(std::vector<double>& samples)
{
    if (samples.empty())
        return 0.0;
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

// Process CPU share since the previous call. /proc/self/stat fields 14/15
// (utime/stime ticks) be split after the LAST ')' — the comm field may
// contain spaces. 0 off Linux or on the first call.
static double processCpuPercent(qint64& prevTicks, qint64& prevMs)
{
#ifdef __linux__
    QFile stat(QStringLiteral("/proc/self/stat"));
    if (!stat.open(QIODevice::ReadOnly))
        return 0.0;
    const QString s = QString::fromLatin1(stat.readAll());
    const int rp = s.lastIndexOf(QLatin1Char(')'));
    if (rp < 0)
        return 0.0;
    const QStringList f = s.mid(rp + 1).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (f.size() < 13)
        return 0.0;
    const qint64 ticks = f[11].toLongLong() + f[12].toLongLong();
    const qint64 now = evision::monoMsNow();
    const long hz = ::sysconf(_SC_CLK_TCK);
    double pct = 0.0;
    if (prevTicks >= 0 && now > prevMs && hz > 0)
        pct = double(ticks - prevTicks) * 1000.0 / double(now - prevMs)
              * 100.0 / double(hz);
    prevTicks = ticks;
    prevMs = now;
    return pct;
#else
    Q_UNUSED(prevTicks);
    Q_UNUSED(prevMs);
    return 0.0;
#endif
}
#endif

// The demo context is created inside the console factory and lives with
// the app; the Qt message handler needs a stable pointer to it.
static DemoVideoCtx* g_videoCtx = nullptr;

// Catch-all for Qt's own diagnostics from ANY module or thread:
// Warning/Critical/Fatal go to BOTH the terminal
// (the only terminal output allowed) and the Log window (amber/red).
// Info/Debug are working state — the program logs them itself via the
// hub, so the terminal stays silent for them. NOTE the enum:
// QtInfoMsg (2) > QtWarningMsg (1), so the test must be per-level.
// postLog() queues across threads, so the handler is safe off the GUI
// thread; nothing inside it can emit a message of its own (no
// recursion).
static void evisionMessageHandler(QtMsgType type,
                                  const QMessageLogContext&,
                                  const QString& msg)
{
    const bool warn = type == QtWarningMsg;
    const bool fault = type == QtCriticalMsg || type == QtFatalMsg;
    if (warn || fault) {
        std::fprintf(stderr, "%s\n", qPrintable(msg));
        if (g_videoCtx != nullptr && !g_videoCtx->logViews.isEmpty()) {
            if (warn)
                postWarn(g_videoCtx, msg);
            else
                postError(g_videoCtx, msg);
        }
    }
    if (type == QtFatalMsg)
        std::abort();
}

// ------------------------------------------------------------------ #
// Remembered file leaves: many video files can live in many places; after
// selection a file appears as a subordinate sub-branch and the user can
// switch between them. The demo context owns the list (persisted); the
// control only paints what it is handed.
// ------------------------------------------------------------------ #
static QStringList& fileListFor(DemoVideoCtx* ctx, int type)
{
    return type == evision::SourceControlView::Video ? ctx->videoFiles
                                                     : ctx->imageFiles;
}

// The ACTIVE file's leaf follows the live player; every other remembered
// path stays Ready (a click switches to it).
static void refreshTypeEntries(DemoVideoCtx* ctx,
                               evision::SourceControlView* sc, int type)
{
    using V = evision::SourceControlView;
    QVector<V::DeviceEntry> entries;
    QString activePath;
    V::State activeState = V::Running;
    if (type == V::Video) {
        if (auto vf = std::dynamic_pointer_cast<evision::VideoFileFrameSource>(
                ctx->cam);
            vf && vf->isOpen()) {
            using S = evision::VideoFileFrameSource;
            activePath = vf->filePath();
            activeState = vf->state() == S::Playing ? V::Running
                        : vf->state() == S::Paused  ? V::Paused
                                                    : V::Ended;
        }
    } else {
        if (auto im = std::dynamic_pointer_cast<evision::ImageFileFrameSource>(
                ctx->cam);
            im && im->isOpen())
            activePath = im->filePath();
    }
    for (const QString& path : fileListFor(ctx, type)) {
        const QFileInfo fi(path);
        // A remembered file that is gone paints "Not found" straight away:
        // the user sees WHY Apply will refuse before pressing it.
        const bool missing = !fi.exists() || !fi.isFile();
        entries.append({path, fi.fileName(),
                        path == activePath ? activeState
                        : missing                   ? V::NotFound
                        : ctx->verified.contains(path) ? V::Ready
                                                       : V::Undef});
    }
    sc->setTypeEntries(V::Type(type), entries);
    if (!activePath.isEmpty())
        sc->selectTypeEntry(activePath);
}

// Put a path at the head of its list (no duplicates) and persist it: the
// switcher is a short list of places the user actually used, not a
// history log.
static void rememberFile(DemoVideoCtx* ctx, int type, const QString& path)
{
    QStringList& list = fileListFor(ctx, type);
    const QString absPath = QFileInfo(path).absoluteFilePath();
    list.removeAll(absPath);
    list.prepend(absPath);
    while (list.size() > 12)
        list.removeLast();
    QSettings store(QStringLiteral("EdgeVision"), QStringLiteral("evision_demo"));
    store.setValue(type == evision::SourceControlView::Video
                       ? QStringLiteral("source/videoFiles")
                       : QStringLiteral("source/imageFiles"),
                   list);
}

// The last ACTIVE input, so a fresh session reopens the same source
// instead of starting blank. kind: video | picture | camera | ip |
// social; key: absolute file path / V4L2 node / camera URL / canonical
// stream URL. An explicit CLI source flag always wins over this.
static void rememberActiveSource(const QString& kind, const QString& key)
{
    QSettings store(QStringLiteral("EdgeVision"),
                    QStringLiteral("evision_demo"));
    store.setValue(QStringLiteral("source/activeType"), kind);
    store.setValue(QStringLiteral("source/activeKey"), key);
}

// Open a Video / Picture FILE through the existing source mechanism
// (one selection system, no parallel picker): one FrameSource swap + the
// same view rebinding every V4L2 open uses, then the Input Source
// list/pane show the new state. The video source starts playing on open;
// the picture source streams the same pixels on its own 30 fps clock.
static bool openFileSource(DemoVideoCtx* ctx, evision::SourceControlView* sc,
                           int type, const QString& path, QString* error)
{
    using V = evision::SourceControlView;
    const QString name = QFileInfo(path).fileName();
    const QString absPath = QFileInfo(path).absoluteFilePath();
    // A click on the ALREADY ACTIVE leaf is a no-op: re-opening would
    // restart the decoder for nothing (the tree lists every remembered
    // file, the active one included).
    if (type == V::Video) {
        if (auto cur = std::dynamic_pointer_cast<
                evision::VideoFileFrameSource>(ctx->cam);
            cur && cur->isOpen() && cur->filePath() == absPath) {
            sc->setSelection(V::Video);
            sc->selectTypeEntry(absPath);
            return true;
        }
    } else if (type == V::Picture) {
        if (auto cur = std::dynamic_pointer_cast<
                evision::ImageFileFrameSource>(ctx->cam);
            cur && cur->isOpen() && cur->filePath() == absPath) {
            sc->setSelection(V::Picture);
            sc->selectTypeEntry(absPath);
            return true;
        }
    }
    std::shared_ptr<evision::FrameSource> next;
    if (type == V::Video) {
        auto vf = std::make_shared<evision::VideoFileFrameSource>(path);
        if (!vf->open(path)) {
            if (error != nullptr)
                *error = vf->lastError();
            return false;
        }
        // Playback speed persists across files/sessions (video/rate).
        vf->setRate(QSettings(QStringLiteral("EdgeVision"),
                              QStringLiteral("evision_demo"))
                        .value(QStringLiteral("video/rate"), 1.0)
                        .toDouble());
        // The seek row's loop choice applies to the file being opened.
        vf->setLoop(ctx->loop);
        // Transport state -> the list leaf (the panel buttons drive the
        // same player; both paths converge on these states).
        QObject::connect(vf.get(), &evision::VideoFileFrameSource::stateChanged,
                         sc, [sc, vf, name, ctx](int state) {
            using S = evision::VideoFileFrameSource;
            if (state == S::Playing)
                sc->setTypeState(V::Video, V::Running, name);
            else if (state == S::Paused)
                sc->setTypeState(V::Video, V::Paused, name);
            else if (vf->duration() > 0 && vf->position() >= vf->duration())
                sc->setTypeState(V::Video, V::Ended,
                                 QStringLiteral("End of file"));
            else
                sc->setTypeState(V::Video, V::Ready, name);
            // The leaf of the SAME file carries the transport state too.
            refreshTypeEntries(ctx, sc, V::Video);
        });
        QObject::connect(vf.get(), &evision::VideoFileFrameSource::playbackError,
                         sc, [ctx, sc, name](const QString& text) {
            sc->setTypeState(V::Video, V::Error,
                             QStringLiteral("Playback failed"));
            reportSourceError(ctx, sc->window(),
                              QStringLiteral("%1: %2").arg(name, text));
        });
        // The decoder reports Playing asynchronously, so the CONFIG gate
        // cannot rely on a one-shot state check (see watchFileGate).
        watchFileGate(ctx, vf);
        next = vf;
    } else if (type == V::Picture) {
        auto im = std::make_shared<evision::ImageFileFrameSource>();
        if (!im->open(path)) {
            if (error != nullptr)
                *error = im->lastError();
            return false;
        }
        next = im;
    } else {
        if (error != nullptr)
            *error = QStringLiteral("Not a file source type.");
        return false;
    }

    if (ctx->cam)
        ctx->cam->close();
    ctx->cam = next;
    // A file/picture source is OFFLINE: drop the LIVE badge from every
    // video window.
    syncViewsOnline(ctx);
    // Verified in THIS run: the leaf stops saying Undef.
    ctx->verified.insert(absPath);
    // Views no longer pull the source: the bridge publishes ctx->cam into
    // the bus and presents to every window. The source is NOT re-opened
    // here — a second open would lose the capture device.
    if (ctx->bridge)
        ctx->bridge->setSource(ctx->cam);
    // Opened while the desk gate is CLOSED (CONFIG): start parked. The
    // seek row follows the DECODER clock, so an unpaused file would walk
    // its slider behind "STREAM PAUSED"; re-freeze resumes this pause.
    // The desk lock — not a view's streaming flag — is the authority; it
    // holds even with no video window open.
    if (auto vf = std::dynamic_pointer_cast<
            evision::VideoFileFrameSource>(ctx->cam)) {
        if (!ctx->deskLocked) {
            // Unconditional: open() only REQUESTED playback (the worker
            // reports Playing later), so not seeing Playing here proves
            // nothing — the watcher re-parks a late transition too.
            vf->pause();
            ctx->fileGatePaused = true;
        }
    } else if (auto im = std::dynamic_pointer_cast<
                   evision::ImageFileFrameSource>(ctx->cam)) {
        // The still is OFFLINE too: CONFIG stops its synthetic clock.
        im->setActive(ctx->deskLocked);
    }
    sc->setSelection(V::Type(type));
    // Both leaves stream: the file decodes, the picture ticks on its own
    // synthetic clock (a still is a video stream now). The
    // OTHER file type is no longer the active source (D-028) — its row
    // says so, its remembered leaves stay switchable.
    sc->setTypeState(V::Type(type), V::Running, name);
    {
        const int other = type == V::Video ? V::Picture : V::Video;
        const bool otherHasFiles = !fileListFor(ctx, other).isEmpty();
        sc->setTypeState(V::Type(other),
                         otherHasFiles ? V::Ready : V::NoFile,
                         otherHasFiles ? QStringLiteral("Inactive")
                                       : QStringLiteral("No file"));
    }
    traceSource(ctx, type == V::Video
                         ? QStringLiteral("Source: video file opened: %1").arg(name)
                         : QStringLiteral("Source: picture opened: %1").arg(name));
    // The file joins the type's switches as a child leaf and becomes the
    // active one; a later click on any sibling
    // re-opens it through this same function.
    rememberFile(ctx, type, absPath);
    rememberActiveSource(type == V::Video ? QStringLiteral("video")
                                          : QStringLiteral("picture"),
                         absPath);
    refreshTypeEntries(ctx, sc, V::Video);
    refreshTypeEntries(ctx, sc, V::Picture);
    return true;
}

// Browse dialog for the Video/Picture leaves — the list's Browse… band
// and the panel's file buttons call this one function.
static void browseFileSource(DemoVideoCtx* ctx, evision::SourceControlView* sc,
                             int type)
{
    using V = evision::SourceControlView;
    const bool pic = type == V::Picture;
    QSettings store(QStringLiteral("EdgeVision"), QStringLiteral("evision_demo"));
    const QString key = pic ? QStringLiteral("source/lastImage")
                            : QStringLiteral("source/lastVideo");
    const QString last = store.value(key).toString();
    const QString startDir = last.isEmpty() ? QDir::homePath()
                                            : QFileInfo(last).absolutePath();
    const QString filter =
        pic ? QStringLiteral("Images (*.png *.jpg *.jpeg *.bmp *.webp "
                             "*.tif *.tiff);;All files (*)")
            : QStringLiteral("Videos (*.mp4 *.m4v *.mov *.mkv *.avi "
                             "*.h264 *.h265 *.hevc);;All files (*)");
    const QString path = QFileDialog::getOpenFileName(
        sc->window(),
        pic ? QStringLiteral("Open picture") : QStringLiteral("Open video"),
        startDir, filter);
    if (path.isEmpty())
        return;
    QString error;
    if (ctx->sourceOpenFile && ctx->sourceOpenFile(type, path, &error)) {
        store.setValue(key, path);
        return;
    }
    sc->setTypeState(V::Type(type), V::Error, QStringLiteral("Open failed"));
    traceSource(ctx, QStringLiteral("Source: open %1 failed: %2")
                         .arg(path, error));
    reportSourceError(ctx, sc->window(), error);
}

// ---------------- IP camera access (mini-window) ---------------------
// The login belongs in its OWN mini-window, not in the source pane, so
// the source-selection sub-window stays uncluttered; all info is saved.
// Credentials are stored PER CAMERA (host:port) so the next run needs no
// typing. Plain text in QSettings is sufficient for this workbench; a
// keystore/pinning is end-product work.
struct CameraCreds {
    QString user;
    QString password;
    bool selfSigned = true;   // private LAN cameras ship self-signed certs
};

static QString cameraCredsKey(const QString& url)
{
    return QStringLiteral("source/ipCred/")
           + evision::NetworkStreamFrameSource::hostKey(url);
}

static CameraCreds loadCameraCreds(const QString& url)
{
    CameraCreds c;
    const QUrl u(url.trimmed());
    // URL userinfo is the fallback; the stored fields override it.
    c.user = u.userName();
    c.password = u.password();
    const QSettings store(QStringLiteral("EdgeVision"),
                          QStringLiteral("evision_demo"));
    const QString key = cameraCredsKey(url);
    if (store.contains(key + QLatin1String("/user")))
        c.user = store.value(key + QLatin1String("/user")).toString();
    if (store.contains(key + QLatin1String("/password")))
        c.password = store.value(key + QLatin1String("/password")).toString();
    c.selfSigned = store.value(key + QLatin1String("/selfSigned"), true).toBool();
    return c;
}

static void saveCameraCreds(const QString& url, const CameraCreds& c)
{
    QSettings store(QStringLiteral("EdgeVision"),
                    QStringLiteral("evision_demo"));
    const QString key = cameraCredsKey(url);
    store.setValue(key + QLatin1String("/user"), c.user);
    store.setValue(key + QLatin1String("/password"), c.password);
    store.setValue(key + QLatin1String("/selfSigned"), c.selfSigned);
}

// The ONVIF device service usually listens on a DIFFERENT port than the
// stream (the phone camera: :8000 ONVIF vs :8554 RTSP). The login is
// saved once per stream URL; the scan asks for the ONVIF endpoint, whose
// host:port key has no entry — and an anonymous GetProfiles gets a 401
// ("Sender not authorized"), which used to read as "not found". Fall
// back to any saved entry of the SAME HOST: same camera, same account
// (a camera answered discovery but not GetProfiles).
static CameraCreds loadCameraCredsForHost(const QString& url)
{
    CameraCreds c = loadCameraCreds(url);
    if (!c.user.isEmpty())
        return c;
    const QString host = QUrl(url).host();
    if (host.isEmpty())
        return c;
    QSettings store(QStringLiteral("EdgeVision"),
                    QStringLiteral("evision_demo"));
    store.beginGroup(QStringLiteral("source/ipCred"));
    for (const QString& group : store.childGroups()) {
        if (!group.startsWith(host + QLatin1Char('_')))
            continue;
        const QString user =
            store.value(group + QLatin1String("/user")).toString();
        if (user.isEmpty())
            continue;
        c.user = user;
        c.password = store.value(group + QLatin1String("/password")).toString();
        c.selfSigned = store.value(group + QLatin1String("/selfSigned"), true)
                           .toBool();
        break;
    }
    store.endGroup();
    return c;
}

// A 401 on the ONVIF service is a login problem, not an absent camera —
// the row must not say "not found" (Qt words it "server replied:
// Unauthorized", some firmwares "Sender not authorized"). Some Android
// IP cameras answer 400 (not 401) to a missing/wrong WS-Security login
// on GetProfiles, so a SOAP 400 counts as a login failure too.
static bool looksLikeAuthFailure(const QString& text)
{
    const QString lower = text.toLower();
    return lower.contains(QLatin1String("401"))
           || lower.contains(QLatin1String("400"))
           || lower.contains(QLatin1String("unauthorized"))
           || lower.contains(QLatin1String("not authorized"));
}

// Which camera URLs already got their one automatic access prompt — a
// wrong password must not reopen the window on every retry.
static QStringList g_authPrompted;

// Frameless mini-window by the showSettingsDialog recipe: on X11/VNC
// without a window manager a native QDialog loses its caption entirely.
static void showCameraCredentialsDialog(QWidget* parent, const QString& url)
{
    for (auto* w : QApplication::topLevelWidgets()) {
        if (w->objectName() == QLatin1String("evisionCameraAuth")) {
            w->show();
            w->raise();
            w->activateWindow();
            return;
        }
    }

    auto* win = new evision::FramelessWindow(
        nullptr, Qt::FramelessWindowHint | Qt::Dialog);
    win->setObjectName(QStringLiteral("evisionCameraAuth"));
    win->setWindowTitle(QStringLiteral("Camera access"));
    win->setAttribute(Qt::WA_DeleteOnClose);
    win->setResizable(false);

    auto* bar = new evision::TitleBar(
        QStringLiteral("Camera access"),
        static_cast<unsigned>(evision::TitleBar::Btn::Close), win);
    win->setTitleBar(bar);
    QObject::connect(bar, &evision::TitleBar::closeRequested,
                     win, &QWidget::close);

    auto* content = new QWidget(win);
    auto* root = new QVBoxLayout(content);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(8);

    const CameraCreds saved = loadCameraCreds(url);
    auto* host = new QLabel(
        QUrl(url).toString(QUrl::RemovePassword), content);
    host->setWordWrap(true);
    host->setStyleSheet(QStringLiteral("color: #8A929E;"));
    auto* user = new QLineEdit(saved.user, content);
    auto* password = new QLineEdit(saved.password, content);
    password->setEchoMode(QLineEdit::Password);
    auto* selfSigned = new QCheckBox(
        QStringLiteral("Accept self-signed certificate"), content);
    selfSigned->setChecked(saved.selfSigned);
    selfSigned->setToolTip(QStringLiteral(
        "Trust the camera's self-signed certificate on the local network"));

    auto* form = new QFormLayout;
    form->setContentsMargins(0, 0, 0, 0);
    form->setSpacing(6);
    form->addRow(QStringLiteral("Camera"), host);
    form->addRow(QStringLiteral("User"), user);
    form->addRow(QStringLiteral("Password"), password);
    root->addLayout(form);
    root->addWidget(selfSigned);

    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    auto* cancelBtn = new QPushButton(QStringLiteral("Cancel"), content);
    auto* saveBtn = new QPushButton(QStringLiteral("Save"), content);
    saveBtn->setDefault(true);
    buttons->addWidget(cancelBtn);
    buttons->addWidget(saveBtn);
    root->addLayout(buttons);
    QObject::connect(cancelBtn, &QPushButton::clicked, win, &QWidget::close);
    QObject::connect(saveBtn, &QPushButton::clicked, win,
                     [win, url, user, password, selfSigned] {
        saveCameraCreds(url, {user->text(), password->text(),
                              selfSigned->isChecked()});
        win->close();
    });

    win->setContentWidget(content);
    win->adjustSize();
    const QSize hint = win->sizeHint();
    win->resize(qMax(360, hint.width()), qMax(200, hint.height()));
    if (parent != nullptr) {
        const QPoint center = parent->mapToGlobal(
            QPoint(parent->width() / 2, parent->height() / 2));
        win->move(center - QPoint(win->width() / 2, win->height() / 2));
    }
    win->show();
    win->raise();
    win->activateWindow();
}

// The tree itself carries the IP leaves now (the IP page is retired):
// these paint the Online > IP row + leaves from the live source.
static QString sourceRowLabel(evision::SourceControlView* view);
static void refreshIpTree(DemoVideoCtx* ctx, evision::SourceControlView* view);
// IP row chips (Scan = ONVIF discovery OFF the GUI thread, Manual =
// parametrised add window) and the Apply enablement
// (a concrete leaf is selected). Declared here because the wire-up lambdas
// above their definitions call them.
static void startIpScan(DemoVideoCtx* ctx, evision::SourceControlView* view);
static void showManualIpDialog(QWidget* parent, DemoVideoCtx* ctx,
                               evision::SourceControlView* view);
// Online -> Social (live web): the host fills the row's leaves from the
// remembered links; Manual opens the paste-URL window.
#ifdef EVISION_HAS_SOCIAL
static void refreshSocialTree(DemoVideoCtx* ctx,
                              evision::SourceControlView* view);
static void showManualSocialDialog(QWidget* parent, DemoVideoCtx* ctx,
                                   evision::SourceControlView* view);
#endif
static void updateSourceApply(evision::SourceControlView* view);
// The Input Source control is SELECTION-ONLY (its transport band is
// gone; Start/Pause live in the video windows). A
// SWITCH — Apply, or picking another leaf while a feed is live — stops
// the previous source/file and starts the new one (one active source,
// D-028). Defined after openSelectedSource() so both share one seam.
static void switchSourceToSelection(DemoVideoCtx* ctx,
                                    evision::SourceControlView* view);
static bool sourceAnyOpen(DemoVideoCtx* ctx);

// Defined with the IP-name section below; used by the switch log line.
static QString cameraDisplayName(DemoVideoCtx* ctx, const QString& url);

// --ip-direct: open the advertised URL untouched (verification runs).
static bool g_ipDirectPlayback = false;

// --shot-delay MS: settle before the --screenshot grab (the board's CSI
// pipeline needs longer than the 800 ms default to deliver its first frame).
static int g_shotDelayMs = 0;

// A camera may be registered under SEVERAL URLs: the ONVIF scan stores
// what the device advertises (e.g. rtsps://…:8554/live), while its
// working leaf is the https…/video/mjpeg sibling. Our player can trust a
// self-signed certificate only on the QtNetwork MJPEG path (QMediaPlayer
// has no TLS hook), and a build without Qt Multimedia has no RTSP at all
// — so an unplayable leaf resolves to the same camera's playable sibling
// instead of dead-ending the Apply (opening by address works; opening the
// advertised name errored). Empty return = open the URL as is.
static QString playableSiblingUrl(const DemoVideoCtx* ctx, const QString& url,
                                  QString* why)
{
    // --ip-direct: verification runs the advertised URL as is (the
    // sibling rewrite otherwise hides whether the player handles RTSPS).
    if (g_ipDirectPlayback)
        return QString();
#ifdef EVISION_HAS_SOCIAL
    // A live web link is not a camera: never resolve it to an HTTP
    // sibling (the Social branch owns it).
    if (evision::social::handles(url))
        return QString();
#endif
    const QUrl u(url);
    const QString scheme = u.scheme().toLower();
    if (scheme != QLatin1String("rtsp") && scheme != QLatin1String("rtsps"))
        return QString();
    QString reason;
    if (scheme == QLatin1String("rtsps") && loadCameraCreds(url).selfSigned)
        reason = QStringLiteral("the player cannot trust a self-signed "
                                "RTSPS certificate");
#ifndef EVISION_HAS_MULTIMEDIA
    reason = QStringLiteral("RTSP playback is disabled in this build");
#endif
    if (reason.isEmpty())
        return QString();
    for (const QString& cam : ctx->ipCameras) {
        if (cam == url)
            continue;
        const QUrl c(cam);
        if (c.host() != u.host())
            continue;
        const QString s = c.scheme().toLower();
        if (s == QLatin1String("http") || s == QLatin1String("https")) {
            if (why != nullptr)
                *why = reason;
            return cam;
        }
    }
    return QString();
}

// Open an IP camera through the SAME source-swap + view-rebind every
// other input uses (one active source, D-028). The panel's Start calls
// this via ctx->sourceOpenSelected; the stream itself is asynchronous,
// so open() == "started", and the leaf follows stateChanged/streamError.
// Two-level host diagnosis on an IP failure: part 1
// "the host answers" (ICMP; the router may answer for a dead camera),
// part 2 "protocol X on this host does / does not answer". Runs off the
// GUI thread; the report goes to the Log and its own non-modal window.
static void runHostDiagnostics(DemoVideoCtx* ctx,
                               QPointer<evision::SourceControlView> sc,
                               const QString& url)
{
    const QUrl probeUrl(url);
    std::thread([ctx, sc, probeUrl] {
        const evision::HostProbeReport rep = evision::HostProbe::run(probeUrl);
        const QString report = evision::HostProbe::formatReport(rep);
        QMetaObject::invokeMethod(qApp, [ctx, sc, report] {
            if (!sc)
                return;
            postInfo(ctx, report);
            auto* box = new QMessageBox(QMessageBox::Information,
                                        QStringLiteral("IP camera — host diagnosis"),
                                        report, QMessageBox::Ok, sc->window());
            box->setAttribute(Qt::WA_DeleteOnClose);
            // QDialog::open() forces WindowModal (it would freeze the
            // source window); diagnostics never block the desk.
            box->setWindowModality(Qt::NonModal);
            box->show();
        }, Qt::QueuedConnection);
    }).detach();
}

static bool openIpCamera(DemoVideoCtx* ctx, evision::SourceControlView* sc,
                         const QString& rawUrl, QString* error)
{
    using V = evision::SourceControlView;
    const QString url = rawUrl.trimmed();
    if (url.isEmpty()) {
        if (error != nullptr)
            *error = QStringLiteral("Enter a camera URL first.");
        return false;
    }
#ifdef EVISION_HAS_SOCIAL
    // A watch link typed into the IP window belongs to Online/Social —
    // the QtNetwork MJPEG/RTSP path cannot play it.
    if (evision::social::handles(url)) {
        if (error != nullptr)
            *error = QStringLiteral("That is a live web link — add it on "
                                    "Online/Social.");
        return false;
    }
#endif
    // An unplayable leaf (ONVIF rtsps against this camera) opens its
    // playable MJPEG sibling (see playableSiblingUrl).
    QString fallbackWhy;
    const QString openUrl = playableSiblingUrl(ctx, url, &fallbackWhy);
    const QString target = openUrl.isEmpty() ? url : openUrl;
    CameraCreds creds = loadCameraCreds(target);
    if (creds.user.isEmpty() && target != url)
        creds = loadCameraCredsForHost(url);
    auto net = std::make_shared<evision::NetworkStreamFrameSource>();
    net->setCredentials(creds.user, creds.password);
    net->setAllowSelfSigned(creds.selfSigned);
    if (!net->open(target)) {
        if (error != nullptr)
            *error = net->lastError();
        return false;
    }

    const QString hostKey = evision::NetworkStreamFrameSource::hostKey(target);
    // Only a decoded frame means Running — "connecting" stays honest.
    QObject::connect(net.get(), &evision::NetworkStreamFrameSource::stateChanged,
                     sc, [sc, hostKey, ctx](int state) {
        using S = evision::NetworkStreamFrameSource;
        if (state == S::Streaming)
            g_authPrompted.removeAll(hostKey);
        // One place paints the IP row AND its leaves from the live source.
        refreshIpTree(ctx, sc);
    });
    // "Found but silent" (the program sees the camera but cannot connect
    // — an undefined state today):
    // TCP/TLS/HTTP reached but not one frame arrived. Report the transport
    // ladder + the remedy ONCE, non-modally (the transport keeps retrying
    // behind it). The leaf paints "found, no video" instead of NO SIGNAL.
    // Host diagnosis runs once per open attempt (ICMP + protocol probes +
    // WS-Discovery); see runHostDiagnostics above.
    auto diagRan = std::make_shared<bool>(false);
    QObject::connect(net.get(), &evision::NetworkStreamFrameSource::streamSilent,
                     sc, [ctx, sc, target, diagRan](const QString& text) {
        postError(ctx, text);
        auto* box = new QMessageBox(QMessageBox::Warning,
                                    QStringLiteral("IP camera — no video"),
                                    text, QMessageBox::Ok, sc->window());
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setWindowModality(Qt::NonModal);   // open() else = window-modal
        box->show();   // non-modal: retries continue, runs never hang
        if (!*diagRan) {
            *diagRan = true;
            runHostDiagnostics(ctx, QPointer<evision::SourceControlView>(sc), target);
        }
    });
    // Errors: an Error row in the log consoles + a popup.
    // An auth/TLS refusal opens the access window instead of a dead-end
    // popup, and re-runs Start ONCE when it closes (fresh credentials);
    // a repeated refusal goes to the popup, never to a dialog loop.
    auto retried = std::make_shared<bool>(false);
    QObject::connect(net.get(), &evision::NetworkStreamFrameSource::streamError,
                     sc, [ctx, sc, target, hostKey, retried, diagRan](const QString& text) {
        sc->setSubState(V::Ip, V::Error, QStringLiteral("Stream error"));
        postError(ctx, text);   // Errors hub (compressed), not the Log
        const bool auth = text.contains(QLatin1String("401"))
                       || text.contains(QLatin1String("403"))
                       || text.contains(QLatin1String("credentials"))
                       || text.contains(QLatin1String("TLS"));
        if (auth && !*retried && !g_authPrompted.contains(hostKey)) {
            *retried = true;
            g_authPrompted.append(hostKey);
            showCameraCredentialsDialog(sc->window(), target);
            const QPointer<evision::SourceControlView> guard(sc);
            for (auto* w : QApplication::topLevelWidgets()) {
                if (w->objectName() != QLatin1String("evisionCameraAuth"))
                    continue;
                QObject::connect(w, &QObject::destroyed, qApp,
                                 [ctx, guard] {
                    if (!guard || !ctx->sourceOpenSelected)
                        return;
                    QString ignored;
                    ctx->sourceOpenSelected(&ignored);
                });
                break;
            }
            return;
        }
        // Non-auth failure (camera off, wrong host, port closed): the
        // two-level host diagnosis answers "is the address even alive".
        if (!auth && !*diagRan) {
            *diagRan = true;
            runHostDiagnostics(ctx, QPointer<evision::SourceControlView>(sc), target);
        }
        showSourceErrorBox(sc->window(), text);
    });

    if (ctx->cam)
        ctx->cam->close();
    ctx->cam = net;
    // An IP camera is an ONLINE stream: LIVE badge back on.
    syncViewsOnline(ctx);
    // Views no longer pull the source: the bridge publishes ctx->cam into
    // the bus and presents to every window. The source is NOT re-opened
    // here — a second open would lose the capture device.
    if (ctx->bridge)
        ctx->bridge->setSource(ctx->cam);
    if (ctx->sourceFilesReset)
        ctx->sourceFilesReset();
    sc->setSelection(V::Online, V::Ip);
    sc->selectDevice(url);
    sc->setSubState(V::Ip, V::Ready, QStringLiteral("Connecting…"));
    if (target != url) {
        // The clicked leaf plays through its sibling: the row must show
        // Running on the entry the user picked (refreshIpTree reads the
        // alias), and the log says why the URL differs.
        ctx->ipAlias.insert(url, target);
        postInfo(ctx, QStringLiteral("Source: %1: %2; opened the camera's "
                                     "%3 instead")
                          .arg(cameraDisplayName(ctx, url).isEmpty()
                                   ? url
                                   : cameraDisplayName(ctx, url),
                               fallbackWhy,
                               QUrl(target).toString(QUrl::RemovePassword)));
    } else {
        ctx->ipAlias.remove(url);
    }
    // Verified in THIS run: the rows stop saying Undef.
    ctx->verified.insert(url);
    ctx->verified.insert(target);
    // Remember the leaf the USER picked (boot re-runs the sibling
    // resolution, so the alias target is derivable again).
    rememberActiveSource(QStringLiteral("ip"), url);
    postInfo(ctx, QStringLiteral("Source: IP camera started: %1")
                      .arg(QUrl(target).toString(QUrl::RemovePassword)));
    return true;
}

// Defined below (after showSettingsDialog): the in-place source settings
// panel attached to the Input Source sub-window.
QWidget* buildSourceSettingsPanel(QWidget* parent, DemoVideoCtx* ctx,
                                  evision::SourceControlView* view);

// Per-type limited-function wiring for a freshly created frame (video's
// "limited" state = stream stopped). A free
// function on purpose: the ☰ add-menu triggers it at RUNTIME, so it
// must not capture stack locals of runWsPreview (dangling when
// app.exec() runs in main). `ctx` is heap-allocated with the app.
void wireFrame(evision::Workspace* ws, const QString& typeId, const QString& id,
               bool locked,
               DemoVideoCtx* ctx)
{
    auto* fr = qobject_cast<evision::WorkspaceWindow*>(ws->window(id));
    if (!fr)
        return;
    // UNIFIED HEADER: every window type except video
    // uses the frame's 26 px band — [title] … [extras] [–][×] — kept at
    // the SAME height in the expanded and the collapsed state. Only the
    // video window stays bodyless (no strip, no collapse).
    if (typeId == QLatin1String("video")) {
        // The ONLY bodyless chrome: no 26 px strip,
        // the body is the press-and-hold drag zone (live desk, hand
        // cursor) with the close chip on hover, the RETICLE on the
        // frozen (working) desk (the video window has a reticle), and the
        // thin 3D bevel rings it.
        fr->setBodyless(true);
        fr->setBodyCursor(Qt::OpenHandCursor);  // hand, live desk
        // Frozen-body cursor is decided per window below: the reticle is
        // a SELECTOR and exists only for the selective picker.
        if (auto* vv = qobject_cast<evision::VideoView*>(fr->contentWidget())) {
            const bool aim = videoReticleWanted(ctx, vv);
            vv->setAimCursor(aim);
            fr->setPointerCursor(aim ? QCursor(Qt::BlankCursor)
                                     : QCursor(Qt::ArrowCursor));
            ctx->views->append(vv);
            // Prune the heap list the moment a view dies — the ☰ menu's
            // close (closeWindowForced, any desk state), the ×-chip
            // (CONFIG) and the desk-restore path all destroy frames;
            // the lockChanged handler below iterates this list, so a
            // dangling VideoView* would be a use-after-free.
            QObject::connect(vv, &QObject::destroyed, [ctx, vv] {
                ctx->views->removeAll(vv);
            });
            // VIDEO STREAMING GATE: the online stream runs ONLY in the
            // WORKING (FROZEN) desk. In the CONFIG (unfrozen) desk the
            // video is NOT running (the layout is being arranged; the
            // close chip sits over a quiet body).
            // The gate follows the desk lock; the initial value is the
            // desk state at wire time.
            vv->setStreaming(locked);
            // ROI overlay: a window created mid-session inherits the
            // marked target, so every video shares it.
            vv->setTargetIdentity(ctx->targetReIdId, ctx->targetId);
            // HUD source kind: a file/picture source is offline — no LIVE
            // badge on this window.
            vv->setSourceOnline(sourceIsOnline(ctx));
            // Bottom control band — demo wiring only.
            wireVideoToolbar(fr, vv, ctx, locked);
            // Click-to-target: a plain click on a
            // detection box in the video body picks that object — the
            // SAME single-target state the Detected Objects row click
            // drives, fanned out to every video overlay and table. A
            // second click on the target clears it; empty space changes
            // nothing. Works on both desk states (the frame reports a
            // click only when the press never travelled past the drag
            // distance).
            QObject::connect(
                fr, &evision::WorkspaceWindow::bodyClicked, vv,
                [ctx, vv, fr](const QPoint& framePos) {
                    evision::TrackedObject hit;
                    if (!vv->objectInfoAt(vv->mapFrom(fr, framePos), hit))
                        return;   // empty spot: the target stays as it was
                    // The SAME object again — identity match, so a second
                    // click still clears after the track id changed.
                    const bool same =
                        ctx->targetReIdId > 0
                            ? (hit.reIdObjectId == ctx->targetReIdId
                               || (hit.reIdObjectId == 0
                                   && hit.objectId == ctx->targetId))
                            : (hit.objectId == ctx->targetId);
                    if (same)
                        ctx->setTarget(-1, 0);
                    else
                        ctx->setTarget(hit.objectId, hit.reIdObjectId);
                });
        }
    }
    if (typeId == QLatin1String("log") || typeId == QLatin1String("infolog")
        || typeId == QLatin1String("errlog")) {
        // LOG CONSOLES: the unified 26 px frame header carries [title]
        // and [–][×]; the filter chips + Clear ride in the band via
        // HeaderExtrasProvider and disappear on collapse. No video control
        // band, default cursors: a console is read data, not a stream.
        // INTERACTIVE console (the Clear button did not respond): the
        // video-style TRANSPARENT
        // content kills Qt's hit-test for the whole subtree — the
        // Clear button and the table were dead. Flip the content
        // OPAQUE: the console's children (Clear, row selection, copy)
        // get their clicks; the frame's strip/drag/8-zone ring stay
        // alive because the console FORWARDS its unclaimed mouse
        // events to the frame (WorkspaceWindow::forwardChrome*).
        fr->setContentMouseTransparent(false);
        // REAL-EVENTS ONLY: the console shows what the
        // running system actually reports — source open/close/start/stop
        // and errors go through postNow()/postLog(). No simulated feed.
        if (auto* lv = qobject_cast<evision::LogView*>(fr->contentWidget())) {
            // Desk-state gate: the header-row collapse button is a
            // WINDOW action and follows the lock (like the strip
            // buttons); Clear is a data action and stays live.
            // ONE hub: every console receives the
            // whole stream, the header filter separates the levels.
            ctx->logViews.append(lv);
            QObject::connect(lv, &QObject::destroyed, [ctx, lv] {
                ctx->logViews.removeAll(lv);
            });
            lv->setDeskEditable(!locked);
            // CLEAR = HOST POLICY: Yes → offer to save the log (path/name
            // *.log with time and message body), then clear; No → clear
            // directly; Cancel / dialog-cancel → keep the log. The
            // framework only emits clearRequested.
            QObject::connect(lv, &evision::LogView::clearRequested, fr,
                             [fr, lv, typeId] {
                // Headless shot runs: skip the native dialogs
                // (EVISION_SHOT_NO_DIALOG) — behave like "No".
                const bool noDialog =
                    qEnvironmentVariableIsSet("EVISION_SHOT_NO_DIALOG");
                QMessageBox::StandardButton a =
                    noDialog ? QMessageBox::No
                             : QMessageBox::question(
                                   fr, QStringLiteral("Clear log"),
                                   QStringLiteral(
                                       "Save the log before clearing?"),
                                   QMessageBox::Yes | QMessageBox::No |
                                       QMessageBox::Cancel);
                if (a == QMessageBox::Cancel)
                    return;
                if (a == QMessageBox::Yes) {
                    const QString sug = QStringLiteral("%1_log_%2.log")
                                            .arg(
                                                typeId,
                                                QDateTime::currentDateTime()
                                                    .toString(
                                                        QStringLiteral(
                                                            "yyyyMMdd_HHmmss")));
                    const QString path =
                        noDialog
                            ? QCoreApplication::applicationDirPath() +
                                  '/' + sug
                            : QFileDialog::getSaveFileName(
                                  fr, QStringLiteral("Save log"),
                                  QDir::homePath() + '/' + sug,
                                  QStringLiteral("Log files (*.log)"));
                    if (path.isEmpty())
                        return;   // dialog cancel: keep the log
                    QFile f(path);
                    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
                        return;   // write failed: keep the log
                    f.write(lv->dump().toUtf8());
                }
                lv->clear();
            });
        }
    } else if (typeId == QLatin1String("sysstatus")) {
        // SYSTEM STATUS: the unified 26 px frame header (no
        // extras — a metrics read has nothing to clear), OPAQUE
        // content (the hit-test whole-subtree trap), no video control
        // band, default cursors (read data, not a stream).
        fr->setContentMouseTransparent(false);
        if (auto* sv = qobject_cast<evision::SystemStatusView*>(fr->contentWidget())) {
            // The real producer: hardware sampler + live pipeline
            // counters, one feed per window; closing the console stops
            // it (the view's destroyed hook), the feed itself is joined
            // at quit like every other demo producer.
            auto* feed = new StatusFeed(ctx, sv);
            ctx->statusFeeds.append(feed);
            feed->start();
            ctx->statusViews.append(sv);
            QObject::connect(sv, &QObject::destroyed, [ctx, sv] {
                ctx->statusViews.removeAll(sv);
            });
            sv->setDeskEditable(!locked);
        }
    } else if (typeId == QLatin1String("profiling")) {
        // PROFILING: ONE window type, many instances;
        // each picks its measured source from the header dropdown and the
        // frame title follows that source name. The unified 26 px band
        // carries [title] … [Sources] [1m 5m 15m 1h] [Clear] [–][×];
        // content is OPAQUE (the hit-test whole-subtree trap), no video
        // control band. Wheel zoom / drag pan / double-click reset are
        // the view's own interactions. Clear exports the source's raw
        // samples next to the executable and resets its ring — the view
        // itself performs no file I/O.
        fr->setContentMouseTransparent(false);
        if (auto* cv = qobject_cast<evision::PercentileChartView*>(
                fr->contentWidget())) {
            // The title IS the measurement source and
            // follows the dropdown pick.
            auto sourceTitle = [](const QString& s) {
                return s.isEmpty() ? QStringLiteral("Profiling") : s;
            };
            fr->setTitleText(sourceTitle(cv->stage()));
            QObject::connect(cv, &evision::PercentileChartView::stageChanged,
                             fr, [fr, sourceTitle](const QString& s) {
                                 fr->setTitleText(sourceTitle(s));
                             });
            // CLEAR = HOST POLICY: offer to save the raw samples FIRST
            // (all the values that arrived), with
            // a suggested "<stage>_<first>-<last>.tsv" name carrying the
            // data's DATE RANGE, and a choosable destination (the last
            // directory is remembered). Tab-separated by default; the
            // filter still allows CSV. Yes → save then clear; No →
            // clear; Cancel → keep the data.
            QObject::connect(cv, &evision::PercentileChartView::clearRequested,
                             fr, [ctx, cv, fr] {
                evision::LatencyMonitor* mon = ctx->latency;
                if (!mon)
                    return;
                const QString stage = cv->stage();
                const bool noDialog =
                    qEnvironmentVariableIsSet("EVISION_SHOT_NO_DIALOG");
                QMessageBox::StandardButton a =
                    noDialog ? QMessageBox::No
                             : QMessageBox::question(
                                   fr, QStringLiteral("Clear the chart"),
                                   QStringLiteral(
                                       "Save the collected samples before "
                                       "clearing the chart?"),
                                   QMessageBox::Yes | QMessageBox::No |
                                       QMessageBox::Cancel);
                if (a == QMessageBox::Cancel)
                    return;
                if (a == QMessageBox::Yes) {
                    // "<what>_<from>-<to>.<ext>": the owning stage name
                    // plus the wall-clock span of the ACTUAL samples.
                    QString tag = stage;
                    tag.replace(QStringLiteral(" -> "),
                                QStringLiteral("_to_"))
                        .replace(QLatin1Char(' '), QLatin1Char('_'))
                        .replace(QLatin1Char('/'), QLatin1Char('-'));
                    const qint64 firstMono = mon->oldestMs(stage);
                    const qint64 lastMono = mon->newestMs(stage);
                    const QString fmt = QStringLiteral("yyyyMMdd_HHmmss");
                    QString from = QStringLiteral("none");
                    QString to = QStringLiteral("none");
                    if (firstMono >= 0)
                        from = QDateTime::fromMSecsSinceEpoch(
                                   mon->wallTimeOf(firstMono)).toString(fmt);
                    if (lastMono >= 0)
                        to = QDateTime::fromMSecsSinceEpoch(
                                 mon->wallTimeOf(lastMono)).toString(fmt);
                    QString sug = QStringLiteral("%1_%2-%3.tsv")
                                      .arg(tag, from, to);
                    QSettings settings;
                    const QString dir =
                        settings.value(QStringLiteral("profiling/exportDir"),
                                       QDir::homePath()).toString();
                    const QString path =
                        noDialog
                            ? dir + '/' + sug
                            : QFileDialog::getSaveFileName(
                                  fr, QStringLiteral("Save samples"),
                                  dir + '/' + sug,
                                  QStringLiteral("Tab-separated (*.tsv);;"
                                                 "CSV (*.csv)"));
                    if (path.isEmpty())
                        return;   // dialog cancel: keep the data
                    settings.setValue(QStringLiteral("profiling/exportDir"),
                                      QFileInfo(path).absolutePath());
                    QFile f(path);
                    const bool tsv = !path.endsWith(QStringLiteral(".csv"),
                                                    Qt::CaseInsensitive);
                    if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                        f.write((tsv ? mon->exportTsv(stage)
                                     : mon->exportCsv(stage)).toUtf8());
                        postInfo(ctx, QStringLiteral("Profiling: saved %1")
                                          .arg(QFileInfo(path).fileName()));
                    } else {
                        postWarn(ctx, QStringLiteral(
                                           "Profiling: cannot write %1")
                                           .arg(path));
                        return;   // keep the data on a failed write
                    }
                }
                mon->clear(stage);
            });
            cv->setDeskEditable(!locked);
        }
    } else if (typeId == QLatin1String("trace")) {
        // The per-frame trace TREE-TABLE. The unified 26 px
        // band carries [title] … [SYNC OK][1s 10s 60s][Freeze][Clear]
        // [Export] [–][×]; the body is OPAQUE (the hit-test whole-subtree
        // trap). Sort / collapse / window / freeze are the view's own
        // live state and persist per window id.
        fr->setContentMouseTransparent(false);
        if (auto* tv = qobject_cast<evision::PipelineTraceView*>(
                fr->contentWidget())) {
            tv->setPersistKey(id);
            // Clear = HOST POLICY. The monitor is shared by every trace
            // window, so a reset asks first (each view re-reads at 2 Hz).
            QObject::connect(
                tv, &evision::PipelineTraceView::clearRequested, fr,
                [ctx, tv, fr] {
                    if (!ctx->trace)
                        return;
                    const bool noDialog =
                        qEnvironmentVariableIsSet("EVISION_SHOT_NO_DIALOG");
                    if (!noDialog
                        && QMessageBox::question(
                               fr, QStringLiteral("Clear the frame trace"),
                               QStringLiteral(
                                   "Reset every per-frame sample and the "
                                   "reliability counters?"),
                               QMessageBox::Yes | QMessageBox::No)
                               != QMessageBox::Yes)
                        return;
                    ctx->trace->reset();
                    tv->setFrozen(false);
                    postInfo(ctx, QStringLiteral("Frame trace: cleared"));
                });
            // Export = the table as painted (expanded rows); the HOST
            // writes the file (the framework stays I/O-free).
            QObject::connect(
                tv, &evision::PipelineTraceView::exportRequested, fr,
                [ctx, tv, fr] {
                    const bool noDialog =
                        qEnvironmentVariableIsSet("EVISION_SHOT_NO_DIALOG");
                    QSettings settings;
                    const QString dir =
                        settings.value(QStringLiteral("trace/exportDir"),
                                       QDir::homePath()).toString();
                    const QString sug =
                        QStringLiteral("frame_trace_%1.tsv")
                            .arg(QDateTime::currentDateTime().toString(
                                QStringLiteral("yyyyMMdd_HHmmss")));
                    const QString path =
                        noDialog
                            ? dir + '/' + sug
                            : QFileDialog::getSaveFileName(
                                  fr, QStringLiteral("Export frame trace"),
                                  dir + '/' + sug,
                                  QStringLiteral("Tab-separated (*.tsv);;"
                                                 "CSV (*.csv)"));
                    if (path.isEmpty())
                        return;
                    settings.setValue(QStringLiteral("trace/exportDir"),
                                      QFileInfo(path).absolutePath());
                    QFile f(path);
                    if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                        f.write(tv->exportTsv().toUtf8());
                        postInfo(ctx, QStringLiteral("Frame trace: saved %1")
                                          .arg(QFileInfo(path).fileName()));
                    } else {
                        postWarn(ctx, QStringLiteral(
                                           "Frame trace: cannot write %1")
                                           .arg(path));
                    }
                });
            tv->setDeskEditable(!locked);
        }
    } else if (typeId == QLatin1String("source")) {
        // INPUT SOURCE CONTROL: three types Online / Video / Picture,
        // a separate desk sub-window. The unified
        // 26 px frame header carries [title] … [Apply] [–][×]; the body
        // is OPAQUE (the whole-subtree hit-test trap), no video
        // transport band, default cursors. CSI-2, USB and IP are LIVE
        // connectors (scan, mode combos, open through Apply); Video and
        // Picture leaves reuse the same seams. State changes and
        // failures are reported in the open log consoles. Commands still
        // run on the GUI thread (D-042 off-thread controller is the
        // integration step).
        fr->setContentMouseTransparent(false);
        if (auto* sc = qobject_cast<evision::SourceControlView*>(
                fr->contentWidget())) {
            // The video windows' play button re-opens a stopped feed
            // through this pointer (transport lives in the video windows).
            ctx->sourceView = sc;
            // Column band (Name | State): CONFIG-only desk chrome, like
            // Models. Before the sizeHint resize, so the initial height
            // already accounts for the band.
            sc->setDeskEditable(!locked);
            QObject::connect(fr, &QObject::destroyed, [ctx] {
                ctx->sourceView = nullptr;
            });
            // Working states go to the program's Log window (the LOGGER
            // keeps its messages; only the TERMINAL is warnings/errors).
            auto trace = [ctx](const QString& text) { postInfo(ctx, text); };
            // Step-by-step input diagnostics: same destination (Log), so
            // the terminal carries no working state.
            auto diag = [ctx](const QString& text) {
                postInfo(ctx, QStringLiteral("Input: %1").arg(text));
            };
            // The bottom pane is PER-SELECTION: pick in the tree above,
            // fill in below. Each page is built on demand; switching the
            // tree swaps it and the sub-window resizes to the page, so the
            // lower area shrinks with the selected page.
            sc->setExtraPanel(buildSourceSettingsPanel(fr, ctx, sc));
            // The initial page sizes the sub-window too (it was created
            // with the layout's default height).
            fr->resize(fr->width(),
                       qBound(evision::WorkspaceWindow::kMinH,
                              sc->sizeHint().height(), 760));
            auto pageState = std::make_shared<QPoint>(int(sc->selectedType()),
                                                      int(sc->selectedSub()));
            // The frame height follows the LIST (the bottom pane is empty
            // now): re-fit on every selection change AND once after the
            // initial leaf fills — leaves are added AFTER the creation
            // resize, which would otherwise crop the tree into the hint
            // band.
            auto fitHeight = [fr, sc] {
                fr->resize(fr->width(),
                           qBound(evision::WorkspaceWindow::kMinH,
                                  sc->sizeHint().height(), 760));
            };
            auto rebuildPage = [fr, ctx, sc, pageState, fitHeight] {
                const QPoint now(int(sc->selectedType()),
                                 int(sc->selectedSub()));
                if (now == *pageState)
                    return;
                *pageState = now;
                sc->setExtraPanel(buildSourceSettingsPanel(fr, ctx, sc));
                fitHeight();
                updateSourceApply(sc);
            };
            QObject::connect(sc, &evision::SourceControlView::selectionChanged,
                             fr, [rebuildPage](int, int) { rebuildPage(); });
            // The header Apply asks the CURRENT page to commit its
            // editors (the page installed the action; a read-only page
            // left it null and the chip disabled).
            // Apply = connect the video windows to the chosen source and
            // start it. A leaf click only selects; nothing streams until
            // Apply or the transport's Start.
            auto applySelected = [ctx, sc, diag] {
                // Reject an unopenable selection BEFORE blanking anything:
                // a deleted file must not wipe the picture and then freeze
                // the desk behind a popup.
                const QString pre = selectionPrecheck(sc);
                if (!pre.isEmpty()) {
                    sc->setTypeState(sc->selectedType(),
                                     evision::SourceControlView::NotFound,
                                     QStringLiteral("missing"));
                    diag(QStringLiteral("apply rejected: %1").arg(pre));
                    reportSourceError(ctx, sc->window(), pre);
                    updateSourceApply(sc);
                    return;
                }
                // The switch must be visible AT ONCE — every video window
                // drops the old picture and says the source is being
                // switched (VideoView::showSwitching).
                if (ctx->views)
                    for (auto* vv : *ctx->views)
                        if (vv)
                            vv->showSwitching(
                                QStringLiteral("Switching source…"));
                QString error;
                if (!ctx->sourceOpenSelected
                    || !ctx->sourceOpenSelected(&error)) {
                    diag(QStringLiteral("apply failed: %1").arg(error));
                    restoreViewsAfterFailedSwitch(ctx);
                    if (!error.isEmpty())
                        reportSourceError(ctx, sc->window(), error);
                    updateSourceApply(sc);
                    return;
                }
                if (ctx->views)
                    for (auto* vv : *ctx->views)
                        if (vv)
                            vv->setPaused(false);
                // Apply on the CONFIG desk must not start the decoder —
                // the file stays parked until the desk is frozen again
                // (file open() itself starts it).
                if (auto vf = std::dynamic_pointer_cast<
                        evision::VideoFileFrameSource>(ctx->cam)) {
                    if (ctx->deskLocked) {
                        vf->play();
                    } else if (vf->state()
                               == evision::VideoFileFrameSource::Playing) {
                        vf->pause();
                        ctx->fileGatePaused = true;
                    }
                }
                diag(QStringLiteral("applied %1").arg(sourceRowLabel(sc)));
                updateSourceApply(sc);
            };
            QObject::connect(sc, &evision::SourceControlView::applyRequested,
                             fr, [applySelected] { applySelected(); });

            // USB discovery: camera detection for the USB branch, their
            // types and everything known about them. One scan fills the
            // tree Online > USB > camera; the details panel probes a
            // node on demand. Log lines go to the open consoles only when
            // the scan is user-visible (Search / window open).
            auto refreshUsb = [sc, ctx, trace](bool log, bool paused = false) {
                using V = evision::SourceControlView;
                QString scanError;
                const QVector<evision::V4l2FrameSource::DeviceInfo> found =
                    evision::V4l2FrameSource::enumerateDevices(&scanError);
                QString live;
                int liveW = 0, liveH = 0;
                if (auto v4 = std::dynamic_pointer_cast<
                        evision::V4l2FrameSource>(ctx->cam);
                    v4 && v4->isOpen()
                    && v4->config().kind
                           != evision::V4l2FrameSource::Config::Kind::Csi2) {
                    // USB branch only: a live CSI route must not be
                    // listed here as a "USB 1 found" leaf.
                    const evision::V4l2FrameSource::Config cfg = v4->config();
                    live = cfg.device;
                    liveW = cfg.width;
                    liveH = cfg.height;
                }
                QVector<V::DeviceEntry> entries;
                ctx->usbModes.clear();
                // UVC cards often report "X: X" (card: interface); the
                // repeated half is noise in a narrow list row.
                auto shortCard = [](const QString& card) {
                    const int colon = card.indexOf(QStringLiteral(": "));
                    if (colon > 0 && card.mid(colon + 2) == card.left(colon))
                        return card.left(colon);
                    return card;
                };
                // "usb-0000:03:00.0-1/input0" -> "usb-0000:03:00.0-1":
                // exactly what v4l2-ctl --list-devices prints in the
                // brackets.
                auto busShort = [](const QString& bus) {
                    const int slash = bus.indexOf(QLatin1Char('/'));
                    return slash > 0 ? bus.left(slash) : bus;
                };
                QSettings usbStore(QStringLiteral("EdgeVision"),
                                   QStringLiteral("evision_demo"));
                for (const evision::V4l2FrameSource::DeviceInfo& dev : found) {
                    // UVC only: the board's CSI nodes (bus
                    // "platform:acb3000.isp", qcom-camss) also answer a
                    // plain capture probe — they belong to the CSI branch.
                    if (!dev.bus.startsWith(QLatin1String("usb")))
                        continue;
                    // A USB leaf removed this session stays hidden until
                    // the next Scan.
                    if (ctx->usbHidden.contains(dev.node))
                        continue;
                    // Every selectable stream, driver order: the three
                    // row combos filter this one list (the
                    // 'MJPG : 1280x720/30' roster).
                    QVector<DemoVideoCtx::UsbMode> modes;
                    for (const evision::V4l2FrameSource::FormatInfo& fmt :
                         dev.formats) {
                        if (fmt.fourcc != QLatin1String("MJPG")
                            && fmt.fourcc != QLatin1String("YUYV")
                            && fmt.fourcc != QLatin1String("UYVY"))
                            continue;
                        if (!fmt.rates.isEmpty()) {
                            for (const evision::V4l2FrameSource::Rate& r :
                                 fmt.rates)
                                modes.append({fmt.fourcc, r.size, r.fps});
                        } else {
                            for (const QSize& s : fmt.sizes)
                                modes.append({fmt.fourcc, s, fmt.maxFps});
                        }
                    }
                    // Dedupe: some drivers repeat a size/rate pair.
                    QVector<DemoVideoCtx::UsbMode> uniq;
                    for (const DemoVideoCtx::UsbMode& m : modes) {
                        bool dup = false;
                        for (const DemoVideoCtx::UsbMode& u : uniq)
                            dup = dup
                                  || (u.format == m.format && u.size == m.size
                                      && u.fps == m.fps);
                        if (!dup)
                            uniq.append(m);
                    }
                    V::DeviceEntry entry;
                    entry.key = dev.node;
                    const QString card = shortCard(dev.name);
                    const QString bus = busShort(dev.bus);
                    entry.name = card.isEmpty()
                                     ? dev.node
                                     : (bus.isEmpty()
                                            ? card
                                            : QStringLiteral("%1 (%2)")
                                                  .arg(card, bus));
                    entry.state = dev.node == live
                                      ? (paused ? V::Paused : V::Running)
                                      : V::Ready;
                    for (const DemoVideoCtx::UsbMode& m : uniq)
                        entry.modes.append({m.format, m.size, m.fps});
                    // The remembered pick survives restarts (QSettings,
                    // one token per node).
                    const QString saved =
                        usbStore.value(QStringLiteral("source/usbMode/%1")
                                           .arg(dev.node))
                            .toString();
                    entry.modeIndex = 0;
                    for (int i = 0; i < uniq.size(); ++i) {
                        if (evision::V4l2FrameSource::modeKey(
                                uniq[i].format, uniq[i].size, uniq[i].fps)
                            == saved) {
                            entry.modeIndex = i;
                            break;
                        }
                    }
                    ctx->usbModes.insert(dev.node, uniq);
                    entries.append(entry);
                }
                // A camera that vanished mid-stream still belongs in the
                // list: it is the active source, the user must see it.
                bool liveListed = false;
                for (const V::DeviceEntry& entry : entries)
                    liveListed = liveListed || entry.key == live;
                if (!live.isEmpty() && !liveListed) {
                    V::DeviceEntry gone;
                    gone.key = live;
                    gone.name = live;
                    gone.state = paused ? V::Paused : V::Running;
                    if (ctx->usbModes.contains(live)) {
                        for (const DemoVideoCtx::UsbMode& m :
                             ctx->usbModes.value(live))
                            gone.modes.append({m.format, m.size, m.fps});
                    }
                    entries.prepend(gone);
                }
                sc->setSubDevices(V::Usb, entries);

                // The status is a SHORT word in the row gap; the full
                // reason goes to the Errors console
                // (Linux-only discovery on the Windows host is expected,
                // not a fault).
                if (entries.isEmpty()) {
                    const bool linuxOnly =
                        scanError.contains(QStringLiteral("Linux-only"));
                    const bool failed = !scanError.isEmpty() && !linuxOnly;
                    ctx->usbScanNote =
                        failed ? QStringLiteral("error") : QStringLiteral("not found");
                    sc->setSubState(V::Usb,
                                    failed ? V::Error : V::NotFound,
                                    ctx->usbScanNote);
                    if (log) {
                        trace(QStringLiteral("Source: USB scan: %1")
                                  .arg(scanError.isEmpty()
                                           ? QStringLiteral("no capture nodes")
                                           : scanError));
                    }
                    return;
                }
                ctx->usbScanNote = QStringLiteral("%1 found").arg(entries.size());
                sc->setSubState(V::Usb,
                                live.isEmpty() ? V::Ready
                                               : (paused ? V::Paused : V::Running),
                                ctx->usbScanNote);
                if (log) {
                    trace(QStringLiteral("Source: %1 USB capture node(s) found%2")
                              .arg(entries.size())
                              .arg(live.isEmpty()
                                       ? QString()
                                       : QStringLiteral(" (%1 live %2x%3)")
                                             .arg(live)
                                             .arg(liveW)
                                             .arg(liveH)));
                    for (const V::DeviceEntry& entry : entries)
                        trace(QStringLiteral("  %1 - %2").arg(entry.key,
                                                              entry.name));
                }
            };
            // CSI-2 discovery: the board's media graphs are walked up from
            // every capture node to a real sensor. Same row, same three
            // combos, same Scan chip — only the modes are Baud Bayer
            // packings ("SRGGB8" / "SRGGB10P") and the rate has no value.
            auto refreshCsi = [sc, ctx, trace](bool log, bool paused = false) {
                using V = evision::SourceControlView;
                QString scanError;
                const QVector<evision::V4l2FrameSource::CsiDevice> found =
                    evision::V4l2FrameSource::enumerateCsiDevices(&scanError);
                QString live;
                int liveW = 0, liveH = 0;
                if (auto v4 = std::dynamic_pointer_cast<
                        evision::V4l2FrameSource>(ctx->cam);
                    v4 && v4->isOpen()
                    && v4->config().kind
                           == evision::V4l2FrameSource::Config::Kind::Csi2) {
                    const evision::V4l2FrameSource::Config cfg = v4->config();
                    live = cfg.device;
                    liveW = cfg.width;
                    liveH = cfg.height;
                }
                QVector<V::DeviceEntry> entries;
                ctx->csiModes.clear();
                ctx->csiMedia.clear();
                ctx->csiSensor.clear();
                QSettings csiStore(QStringLiteral("EdgeVision"),
                                   QStringLiteral("evision_demo"));
                for (const evision::V4l2FrameSource::CsiDevice& dev : found) {
                    if (ctx->csiHidden.contains(dev.node))
                        continue;
                    // BOTH Bayer pipelines stay in the code and stay
                    // selectable — the 8-bit (SRGGB8) and the 10-bit
                    // (SRGGB10P) routes are both live on the
                    // Q6A and are benchmarked against each other. List
                    // every depth discovery actually reached, deepest
                    // first, so the default pick stays 10-bit (EF-06)
                    // while 8-bit is one combo click away. Discovery
                    // already dropped depths the sensor never delivers.
                    QMap<int, QVector<DemoVideoCtx::UsbMode>> byBits;
                    for (const evision::V4l2FrameSource::FormatInfo& fmt :
                         dev.formats) {
                        const QString label =
                            evision::V4l2FrameSource::formatLabel(fmt.fourcc);
                        const int bits = evision::V4l2FrameSource::labelBits(
                            label);
                        // Offer only depths the sensor physically has
                        // (8 and 10 today); synthetic 12/14/16 VFE
                        // formats are ignored. Discovery
                        // already drops phantoms for a known sensor —
                        // this is the second belt for an unknown one.
                        if (bits != 8 && bits != 10)
                            continue;
                        QVector<DemoVideoCtx::UsbMode>& into = byBits[bits];
                        if (!fmt.rates.isEmpty()) {
                            for (const evision::V4l2FrameSource::Rate& r :
                                 fmt.rates)
                                into.append({label, r.size, r.fps});
                        } else {
                            for (const QSize& s : fmt.sizes)
                                into.append({label, s, 0});
                        }
                    }
                    // QMap iterates ascending, so walk it backwards to put
                    // the deepest packing first; the picker then mirrors
                    // the USB roster (one flat list, no extra level).
                    QVector<DemoVideoCtx::UsbMode> modes;
                    for (auto it = byBits.cend(); it != byBits.cbegin();) {
                        --it;
                        if (!it.value().isEmpty())
                            modes += it.value();
                    }
                    QVector<DemoVideoCtx::UsbMode> uniq;
                    for (const DemoVideoCtx::UsbMode& m : modes) {
                        bool dup = false;
                        for (const DemoVideoCtx::UsbMode& u : uniq)
                            dup = dup
                                  || (u.format == m.format
                                      && u.size == m.size && u.fps == m.fps);
                        if (!dup)
                            uniq.append(m);
                    }
                    V::DeviceEntry entry;
                    entry.key = dev.node;
                    entry.name = dev.sensor.isEmpty()
                                     ? dev.node
                                     : QStringLiteral("%1 (%2)")
                                           .arg(dev.sensor,
                                                QFileInfo(dev.node).fileName());
                    entry.state = dev.node == live
                                      ? (paused ? V::Paused : V::Running)
                                      : V::Ready;
                    for (const DemoVideoCtx::UsbMode& m : uniq)
                        entry.modes.append({m.format, m.size, m.fps});
                    const QString saved =
                        csiStore.value(QStringLiteral("source/csiMode/%1")
                                           .arg(dev.node))
                            .toString();
                    entry.modeIndex = 0;
                    for (int i = 0; i < uniq.size(); ++i) {
                        if (evision::V4l2FrameSource::modeKey(
                                uniq[i].format, uniq[i].size, uniq[i].fps)
                            == saved) {
                            entry.modeIndex = i;
                            break;
                        }
                    }
                    ctx->csiModes.insert(dev.node, uniq);
                    ctx->csiMedia.insert(dev.node, dev.media);
                    ctx->csiSensor.insert(dev.node, dev.sensor);
                    entries.append(entry);
                }
                // Same rule as USB: the active node stays listed even when
                // it vanished (a sensor unplugged mid-stream).
                bool liveListed = false;
                for (const V::DeviceEntry& entry : entries)
                    liveListed = liveListed || entry.key == live;
                if (!live.isEmpty() && !liveListed) {
                    V::DeviceEntry gone;
                    gone.key = live;
                    gone.name = QStringLiteral("%1 (%2)")
                                    .arg(ctx->csiSensor.value(live, live),
                                         QFileInfo(live).fileName());
                    gone.state = paused ? V::Paused : V::Running;
                    if (ctx->csiModes.contains(live)) {
                        for (const DemoVideoCtx::UsbMode& m :
                             ctx->csiModes.value(live))
                            gone.modes.append({m.format, m.size, m.fps});
                    }
                    entries.prepend(gone);
                }
                sc->setSubDevices(V::Csi2, entries);

                if (entries.isEmpty()) {
                    const bool linuxOnly =
                        scanError.contains(QStringLiteral("Linux-only"));
                    const bool failed = !scanError.isEmpty() && !linuxOnly;
                    // Separate "the board has no CSI-2 hardware" from
                    // "camss is fine, the camera is unplugged" — the
                    // latter is the common desk-board case and must not
                    // read as a driver error.
                    const evision::V4l2FrameSource::CsiHardwareState hw =
                        evision::V4l2FrameSource::csiHardwareState();
                    const bool noSensor =
                        hw.status
                        == evision::V4l2FrameSource::CsiHardwareState::Status::NoSensor;
                    ctx->csiScanNote =
                        noSensor
                            ? QStringLiteral("hardware OK - camera not connected")
                            : (failed ? QStringLiteral("error")
                                      : QStringLiteral("not found"));
                    sc->setSubState(V::Csi2,
                                    noSensor ? V::NotFound
                                    : failed ? V::Error
                                             : V::NotFound,
                                    ctx->csiScanNote);
                    if (log) {
                        trace(QStringLiteral("Source: CSI-2 scan: %1")
                                  .arg(noSensor
                                           ? hw.details
                                           : (scanError.isEmpty()
                                                  ? QStringLiteral("no sensor found")
                                                  : scanError)));
                    }
                    return;
                }
                ctx->csiScanNote = QStringLiteral("%1 found").arg(entries.size());
                sc->setSubState(V::Csi2,
                                live.isEmpty() ? V::Ready
                                               : (paused ? V::Paused : V::Running),
                                ctx->csiScanNote);
                if (log) {
                    trace(QStringLiteral("Source: %1 CSI-2 camera(s) found%2")
                              .arg(entries.size())
                              .arg(live.isEmpty()
                                       ? QString()
                                       : QStringLiteral(" (%1 live %2x%3)")
                                             .arg(live)
                                             .arg(liveW)
                                             .arg(liveH)));
                    for (const V::DeviceEntry& entry : entries)
                        trace(QStringLiteral("  %1 - %2").arg(entry.key,
                                                              entry.name));
                }
            };
            ctx->sourceRefreshDevices = [refreshUsb, refreshCsi] {
                refreshUsb(false);
                refreshCsi(false);
            };
            // File inputs (Video/Picture): the SAME two seams serve the
            // list's Browse… band and the panel's file row — one import
            // path, no parallel picker.
            ctx->sourceOpenFile = [ctx, sc](int type, const QString& path,
                                            QString* error) {
                return openFileSource(ctx, sc, type, path, error);
            };
            ctx->sourceBrowseFile = [ctx, sc](int type) {
                browseFileSource(ctx, sc, type);
            };
            // A USB open makes a file source inactive (D-028: one active
            // source) — the panel calls this to clear the file leaves.
            // Remembered leaves stay listed (they are still switchable);
            // only their running marks go away.
            ctx->sourceFilesReset = [ctx, sc] {
                using V = evision::SourceControlView;
                const bool hasVideo = !ctx->videoFiles.isEmpty();
                const bool hasPicture = !ctx->imageFiles.isEmpty();
                sc->setTypeState(V::Video, hasVideo ? V::Ready : V::NoFile,
                                 hasVideo ? QStringLiteral("Inactive")
                                          : QStringLiteral("No file"));
                sc->setTypeState(V::Picture,
                                 hasPicture ? V::Ready : V::NoFile,
                                 hasPicture ? QStringLiteral("Inactive")
                                            : QStringLiteral("No file"));
                refreshTypeEntries(ctx, sc, V::Video);
                refreshTypeEntries(ctx, sc, V::Picture);
            };

            // The first scan is part of opening the window: the user
            // sees the camera tree without pressing Search.
#ifdef EVISION_HAS_SOCIAL
            // The Social row exists only in a build that compiled the
            // live web module (EVISION_BUILD_SOCIAL=OFF hides it).
            sc->setSocialAvailable(true);
#endif
            refreshUsb(true);
            refreshCsi(true);
            refreshIpTree(ctx, sc);
#ifdef EVISION_HAS_SOCIAL
            refreshSocialTree(ctx, sc);
#endif
            // Open on the connector that actually found a camera: the
            // board's own CSI-2 sensor first, then a USB camera, then the
            // IP page (devices are already listed;
            // the selection only picks which subtree to show).
            // the remembered last source owns the first selection —
            // the file/IP branches were already re-opened at boot; a
            // remembered web link shows its own page (no auto-play).
            {
                using V = evision::SourceControlView;
                QSettings lastStore(QStringLiteral("EdgeVision"),
                                    QStringLiteral("evision_demo"));
                const QString lastKind =
                    lastStore.value(QStringLiteral("source/activeType"))
                        .toString();
                const QString lastKey =
                    lastStore.value(QStringLiteral("source/activeKey"))
                        .toString();
                if (lastKind == QLatin1String("video")) {
                    sc->setSelection(V::Video);
                } else if (lastKind == QLatin1String("picture")) {
                    sc->setSelection(V::Picture);
                } else if (lastKind == QLatin1String("ip")) {
                    sc->setSelection(V::Online, V::Ip);
#ifdef EVISION_HAS_SOCIAL
                } else if (lastKind == QLatin1String("social")) {
                    sc->setSelection(V::Online, V::Social);
                    if (!lastKey.isEmpty())
                        sc->selectDevice(lastKey);
#endif
                } else {
                    sc->setSelection(V::Online, V::Csi2);
                    if (sc->selectedDeviceKey().isEmpty()) {
                        sc->setSelection(V::Online, V::Usb);
                        if (sc->selectedDeviceKey().isEmpty())
                            sc->setSelection(V::Online, V::Ip);
                    }
                }
            }
            // A file opened BEFORE this window existed (--video-file /
            // --image-file, or a session where the file was already the
            // active source) seeds the list exactly like the panel's own
            // open path does — one state, whichever way it was opened.
            using Vini = evision::SourceControlView;
            if (auto vf = std::dynamic_pointer_cast<
                    evision::VideoFileFrameSource>(ctx->cam);
                vf && vf->isOpen()) {
                sc->setTypeState(Vini::Video, Vini::Running,
                                 QFileInfo(vf->filePath()).fileName());
                sc->setSelection(Vini::Video);
            } else if (auto img = std::dynamic_pointer_cast<
                           evision::ImageFileFrameSource>(ctx->cam);
                       img && img->isOpen()) {
                sc->setTypeState(Vini::Picture, Vini::Ready,
                                 QFileInfo(img->filePath()).fileName());
                sc->setSelection(Vini::Picture);
            } else if (auto net = std::dynamic_pointer_cast<
                           evision::NetworkStreamFrameSource>(ctx->cam);
                       net && net->isOpen()) {
                // --ip-start / a camera opened before this window: the IP
                // branch is the active one (the tree shows Streaming).
                sc->setSubState(Vini::Ip, Vini::Running,
                                QStringLiteral("Streaming"));
                sc->setSelection(Vini::Online, Vini::Ip);
#ifdef EVISION_HAS_SOCIAL
            } else if (auto web = std::dynamic_pointer_cast<
                           evision::social::LiveWebFrameSource>(ctx->cam);
                       web && web->isOpen()) {
                // A live web source opened before this window: its
                // branch is the active one.
                sc->setSubState(Vini::Social, Vini::Ready,
                                QStringLiteral("Connecting…"));
                sc->setSelection(Vini::Online, Vini::Social);
#endif
            }
            // The remembered file leaves exist on BOTH types regardless of
            // what is playing (many files in many places, switch from the
            // tree).
            refreshTypeEntries(ctx, sc, Vini::Video);
            refreshTypeEntries(ctx, sc, Vini::Picture);
            // Everything is listed now — one last fit so nothing is cut.
            fitHeight();
            updateSourceApply(sc);

            // Row action chips: Scan on USB and IP, Manual on IP. A scan
            // runs OFF the GUI thread: WS-Discovery
            // blocks up to 2 s, then one GetStreamUri per camera answers.
            QObject::connect(sc, &evision::SourceControlView::subActionRequested,
                             fr, [ctx, sc, refreshUsb, refreshCsi, diag](int sub,
                                                                         int action) {
                using V = evision::SourceControlView;
                if (sub == V::Csi2 && action == V::Scan) {
                    diag(QStringLiteral("CSI-2 scan clicked"));
                    // Same rule as USB: a leaf removed this session stays
                    // hidden only until the next Scan.
                    ctx->csiHidden.clear();
                    sc->setSubBusy(V::Csi2, true);
                    refreshCsi(true);
                    sc->setSubBusy(V::Csi2, false);
                    refreshCsi(false);
                    updateSourceApply(sc);
                    return;
                }
                if (sub == V::Usb && action == V::Scan) {
                    diag(QStringLiteral("USB scan clicked"));
                    // A leaf removed this session stays hidden only until
                    // the next Scan (removal hides the leaf, it is not
                    // permanent until an app restart).
                    ctx->usbHidden.clear();
                    sc->setSubBusy(V::Usb, true);
                    refreshUsb(true);
                    sc->setSubBusy(V::Usb, false);
                    refreshUsb(false);
                    updateSourceApply(sc);
                    return;
                }
                if (sub == V::Ip && action == V::Scan) {
                    diag(QStringLiteral("IP scan clicked"));
                    startIpScan(ctx, sc);
                    return;
                }
                if (sub == V::Ip && action == V::Manual) {
                    diag(QStringLiteral("IP manual clicked"));
                    showManualIpDialog(sc->window(), ctx, sc);
                    return;
                }
#ifdef EVISION_HAS_SOCIAL
                if (sub == V::Social && action == V::Manual) {
                    diag(QStringLiteral("Social manual clicked"));
                    showManualSocialDialog(sc->window(), ctx, sc);
                    return;
                }
#endif
            });
            QObject::connect(sc, &evision::SourceControlView::deviceSelected,
                             fr, [ctx, sc, diag](int sub, const QString& key) {
                using V = evision::SourceControlView;
                diag(QStringLiteral("device picked sub=%1 key=%2")
                         .arg(sub).arg(key));
                // A pick only SELECTS while no feed exists (Apply connects
                // it). Picking another leaf while the feed is LIVE is the
                // switch — stop the previous source and start this one.
                if (!sourceAnyOpen(ctx)) {
                    updateSourceApply(sc);
                    return;
                }
                bool same = false;
                if (sub == V::Usb || sub == V::Csi2) {
                    auto v4 = std::dynamic_pointer_cast<
                        evision::V4l2FrameSource>(ctx->cam);
                    same = v4 && v4->isOpen() && v4->config().device == key
                           && (sub == V::Usb
                                   ? v4->config().kind
                                         != evision::V4l2FrameSource::Config::Kind::Csi2
                                   : v4->config().kind
                                         == evision::V4l2FrameSource::Config::Kind::Csi2);
                } else if (sub == V::Ip) {
                    auto net = std::dynamic_pointer_cast<
                        evision::NetworkStreamFrameSource>(ctx->cam);
                    same = net && net->isOpen() && net->sourceUrl() == key;
                }
#ifdef EVISION_HAS_SOCIAL
                else if (sub == V::Social) {
                    auto web = std::dynamic_pointer_cast<
                        evision::social::LiveWebFrameSource>(ctx->cam);
                    same = web && web->isOpen()
                           && evision::social::canonicalUrl(web->sourceUrl())
                                  == key;
                }
#endif
                if (same) {
                    updateSourceApply(sc);
                    return;
                }
                switchSourceToSelection(ctx, sc);
            });
            // A mode combo picked a stream for that device row.
            QObject::connect(sc, &evision::SourceControlView::deviceModeSelected,
                             fr, [ctx, sc, diag, refreshUsb, refreshCsi](
                                     int sub, const QString& key,
                                     const QString& format, const QSize& size,
                                     int fps) {
                using V = evision::SourceControlView;
                const QString token =
                    evision::V4l2FrameSource::modeKey(format, size, fps);
                diag(QStringLiteral("mode %1 for %2").arg(token, key));
                QSettings store(QStringLiteral("EdgeVision"),
                                QStringLiteral("evision_demo"));
                if (sub == V::Csi2) {
                    store.setValue(QStringLiteral("source/csiMode/%1").arg(key),
                                   token);
                    auto v4 = std::dynamic_pointer_cast<
                        evision::V4l2FrameSource>(ctx->cam);
                    // Only the LIVE CSI node re-opens; a pick on a stopped
                    // row is remembered and applied on the next open.
                    if (!v4 || !v4->isOpen()
                        || v4->config().kind
                               != evision::V4l2FrameSource::Config::Kind::Csi2
                        || v4->config().device != key) {
                        updateSourceApply(sc);
                        return;
                    }
                    const bool wasRunning =
                        !ctx->views || ctx->views->isEmpty()
                        || !ctx->views->first()->paused();
                    QString reopenError;
                    if (!reopenCsiStream(ctx, key, format, size,
                                         &reopenError)) {
                        sc->setSubState(V::Csi2, V::Error,
                                        QStringLiteral("error"));
                        reportSourceError(ctx, sc->window(), reopenError);
                        return;
                    }
                    if (!wasRunning)
                        for (auto* vv : *ctx->views)
                            if (vv)
                                vv->setPaused(true);
                    refreshCsi(false, !wasRunning);
                    traceSource(ctx, QStringLiteral("Source: %1 -> %2")
                                         .arg(key, token));
                    return;
                }
                store.setValue(QStringLiteral("source/usbMode/%1").arg(key),
                               token);
                if (sub != V::Usb)
                    return;
                auto v4 = std::dynamic_pointer_cast<
                    evision::V4l2FrameSource>(ctx->cam);
                // Only the LIVE camera re-opens; a mere selection just
                // remembers the pick.
                if (!v4 || !v4->isOpen() || v4->config().device != key) {
                    updateSourceApply(sc);
                    return;
                }
                const bool wasRunning =
                    !ctx->views || ctx->views->isEmpty()
                    || !ctx->views->first()->paused();
                QString reopenError;
                if (!reopenUsbStream(ctx, key, format, size, fps,
                                     &reopenError)) {
                    sc->setSubState(V::Usb, V::Error,
                                    QStringLiteral("error"));
                    reportSourceError(ctx, sc->window(), reopenError);
                    return;
                }
                if (!wasRunning)
                    for (auto* vv : *ctx->views)
                        if (vv)
                            vv->setPaused(true);
                refreshUsb(false, !wasRunning);
                traceSource(ctx, QStringLiteral("Source: %1 -> %2")
                                     .arg(key, token));
            });
            // The remove chip of the selected leaf (USB = hide until the
            // next Scan, IP/file = drop from the history; an ACTIVE leaf
            // stops first).
            QObject::connect(sc, &evision::SourceControlView::removeEntryRequested,
                             fr, [ctx, sc, diag, refreshUsb, refreshCsi](
                                     int type, int sub, const QString& key) {
                using V = evision::SourceControlView;
                diag(QStringLiteral("remove type=%1 sub=%2 key=%3")
                         .arg(type).arg(sub).arg(key));
                if (type != V::Online) {
                    QStringList& list = type == V::Video ? ctx->videoFiles
                                                         : ctx->imageFiles;
                    list.removeAll(key);
                    QSettings store(QStringLiteral("EdgeVision"),
                                    QStringLiteral("evision_demo"));
                    store.setValue(type == V::Video
                                       ? QStringLiteral("source/videoFiles")
                                       : QStringLiteral("source/imageFiles"),
                                   list);
                    refreshTypeEntries(ctx, sc, V::Video);
                    refreshTypeEntries(ctx, sc, V::Picture);
                    updateSourceApply(sc);
                    return;
                }
                if (sub == V::Usb) {
                    // Hide until the next Scan. An active camera is
                    // stopped first (one active source, D-028).
                    auto v4 = std::dynamic_pointer_cast<
                        evision::V4l2FrameSource>(ctx->cam);
                    if (v4 && v4->isOpen() && v4->config().device == key) {
                        v4->close();
                        if (ctx->views)
                            for (auto* vv : *ctx->views)
                                if (vv)
                                    vv->setPaused(true);
                    }
                    ctx->usbHidden.insert(key);
                    refreshUsb(false);
                    updateSourceApply(sc);
                    return;
                }
                if (sub == V::Csi2) {
                    // Hide until the next Scan, same as USB; an active
                    // camera stops first (one active source, D-028).
                    auto v4 = std::dynamic_pointer_cast<
                        evision::V4l2FrameSource>(ctx->cam);
                    if (v4 && v4->isOpen() && v4->config().device == key
                        && v4->config().kind
                               == evision::V4l2FrameSource::Config::Kind::Csi2) {
                        v4->close();
                        if (ctx->views)
                            for (auto* vv : *ctx->views)
                                if (vv)
                                    vv->setPaused(true);
                    }
                    ctx->csiHidden.insert(key);
                    refreshCsi(false);
                    updateSourceApply(sc);
                    return;
                }
                if (sub == V::Ip) {
                    auto net = std::dynamic_pointer_cast<
                        evision::NetworkStreamFrameSource>(ctx->cam);
                    if (net && net->isOpen() && net->sourceUrl() == key) {
                        net->close();
                        if (ctx->views)
                            for (auto* vv : *ctx->views)
                                if (vv)
                                    vv->setPaused(true);
                    }
                    ctx->ipCameras.removeAll(key);
                    QSettings store(QStringLiteral("EdgeVision"),
                                    QStringLiteral("evision_demo"));
                    store.setValue(QStringLiteral("source/ipCameras"),
                                   ctx->ipCameras);
                    refreshIpTree(ctx, sc);
                    updateSourceApply(sc);
                    return;
                }
#ifdef EVISION_HAS_SOCIAL
                if (sub == V::Social) {
                    // Drop from the remembered links; an ACTIVE leaf
                    // stops first (one active source, D-028).
                    auto web = std::dynamic_pointer_cast<
                        evision::social::LiveWebFrameSource>(ctx->cam);
                    if (web && web->isOpen()
                        && evision::social::canonicalUrl(web->sourceUrl())
                               == key) {
                        web->close();
                        if (ctx->views)
                            for (auto* vv : *ctx->views)
                                if (vv)
                                    vv->setPaused(true);
                    }
                    ctx->socialUrls.removeAll(key);
                    ctx->socialNames.remove(key);
                    QSettings store(QStringLiteral("EdgeVision"),
                                    QStringLiteral("evision_demo"));
                    store.setValue(QStringLiteral("source/socialUrls"),
                                   ctx->socialUrls);
                    QVariantMap nameMap;
                    for (auto it = ctx->socialNames.cbegin();
                         it != ctx->socialNames.cend(); ++it)
                        nameMap.insert(it.key(), it.value());
                    store.setValue(QStringLiteral("source/socialNames"),
                                   nameMap);
                    refreshSocialTree(ctx, sc);
                    updateSourceApply(sc);
                }
#endif
            });
            QObject::connect(sc, &evision::SourceControlView::typeEntrySelected,
                             fr, [ctx, sc, diag](int type, const QString& key) {
                diag(QStringLiteral("file leaf picked type=%1 key=%2")
                         .arg(type).arg(key));
                // Selection only while nothing plays; picking another file
                // while a feed is LIVE switches it right away (the
                // previous file is stopped, the new one starts).
                if (!sourceAnyOpen(ctx)) {
                    updateSourceApply(sc);
                    return;
                }
                bool same = false;
                if (auto vf = std::dynamic_pointer_cast<
                        evision::VideoFileFrameSource>(ctx->cam))
                    same = vf->isOpen() && vf->filePath() == key;
                else if (auto im = std::dynamic_pointer_cast<
                             evision::ImageFileFrameSource>(ctx->cam))
                    same = im->isOpen() && im->filePath() == key;
                if (same) {
                    updateSourceApply(sc);
                    return;
                }
                switchSourceToSelection(ctx, sc);
            });
            QObject::connect(sc, &evision::SourceControlView::browseRequested,
                             fr, [ctx](int t) {
                // Video / Picture files open through the ONE file seam
                // (dialog -> openFileSource -> rebind views).
                if (ctx->sourceBrowseFile)
                    ctx->sourceBrowseFile(t);
            });
            // Diagnostic taps: one line per user action, before/around the
            // real handlers below.
            QObject::connect(sc, &evision::SourceControlView::selectionChanged,
                             fr, [diag, sc](int, int) {
                diag(QStringLiteral("selection -> %1").arg(sourceRowLabel(sc)));
            });
            QObject::connect(sc, &evision::SourceControlView::browseRequested,
                             fr, [diag](int t) {
                diag(QStringLiteral("browse clicked, type=%1").arg(t));
            });
            // Apply = the explicit SWITCH (the Input Source control only
            // selects; Apply stops the previous source/file and starts the
            // selected one). Start/Pause during playback live in the video
            // windows.
            QObject::connect(sc, &evision::SourceControlView::applyRequested,
                             fr, [ctx, sc, diag] {
                diag(QStringLiteral("Apply clicked -> switch"));
                switchSourceToSelection(ctx, sc);
            });
            // No transport band here: the Input Source control only
            // SELECTS; Apply and a live-feed leaf pick perform the
            // switch, and Start/Pause live in the video windows
            // (VideoToolbar::streamToggled).
        }
    } else if (typeId == QLatin1String("models")) {
        // MODELS panel: the unified 26 px frame header, OPAQUE content
        // (rows take clicks), no transport band.
        fr->setContentMouseTransparent(false);
        // Toggles stay live in both desk states: a model switch is a
        // setting, not a window action.
    } else if (typeId == QLatin1String("objects")) {
        // DETECTED OBJECTS: the
        // unified 26 px frame header; the live counter rides the title
        // (countChanged -> setTitleText). Row clicks mark the ROI
        // target: the factory already handles the view<->video routing,
        // this block only seeds the current target into a freshly
        // opened table.
        fr->setContentMouseTransparent(false);
        if (auto* dv = qobject_cast<evision::DetectionsView*>(
                fr->contentWidget())) {
            dv->setTarget(ctx->targetReIdId, ctx->targetId);
            fr->setTitleText(QStringLiteral("Detected Objects (%1)")
                                 .arg(dv->count()));
            QObject::connect(dv, &evision::DetectionsView::countChanged,
                             fr, [fr](int n) {
                                 fr->setTitleText(
                                     QStringLiteral("Detected Objects (%1)")
                                         .arg(n));
                             });
        }
    } else if (typeId == QLatin1String("reidobjects")) {
        // OBSERVED OBJECTS (M5.3): the unified 26 px frame header; the
        // live counter rides the title.
        fr->setContentMouseTransparent(false);
        if (auto* rv = qobject_cast<evision::ReIdObjectsView*>(
                fr->contentWidget())) {
            fr->setTitleText(QStringLiteral("Observed Objects (%1)")
                                 .arg(rv->count()));
            QObject::connect(rv, &evision::ReIdObjectsView::countChanged,
                             fr, [fr](int n) {
                                 fr->setTitleText(
                                     QStringLiteral("Observed Objects (%1)")
                                         .arg(n));
                             });
        }
    }
    // Other types get their own limited-function gates as they are
    // introduced (the 12 registry types).
}

// Menu item icons: menu items lead with icons rather than squares. Each
// menu item now LEADS WITH A PAINTED ICON so the QMenu's icon column is
// uniform across every row — that is what fixes the uneven marker->text
// gap observed as a "4x gap" (checkable rows reserved an empty icon
// column between their checkmark and label, while the lone square sat in
// that column). Rendered at the menu window's native display resolution
// (the same DPR recipe the retired square marker used) so they stay crisp
// under OS scaling. `on` carries the state: OPTION items (Grid) off =
// dim outline, on = accent fill; WINDOW types (demo/live/video) draw a
// painted ACCENT CHECK BADGE when the window is open — a checkmark means
// the window is active. The native Qt checkmark cannot be used: QMenu
// suppresses it for items that carry an icon (Qt's own drawItem only
// paints PE_IndicatorMenuItemChecked when icon().isNull(), as proved by
// the icon-stripped probe capture), so the check is painted into the row
// icon instead.
QIcon itemIcon(const QString& kind, bool on, qreal dpr)
{
    const qreal ratio = dpr > 0.0 ? dpr : 1.0;
    const int p = qMax(16, qRound(16 * dpr));
    const qreal s = p / 16.0;                 // paint in a 16x16 logical face
    QPixmap pm(p, p);
    pm.fill(Qt::transparent);
    pm.setDevicePixelRatio(ratio);
    QPainter q(&pm);
    q.setRenderHint(QPainter::Antialiasing, true);
    q.scale(s, s);
    // The state ink: only the Grid option item colors with Accent when
    // ON (its cells fill accent, the established visual); everything else
    // — including open window types — keeps the neutral Text glyph, and
    // the open state reads from the accent CHECK BADGE below.
    const QColor ink = (on && kind == QLatin1String("grid")) ? evision::Theme::Accent
                                                              : evision::Theme::Text;
    q.setPen(QPen(ink, 1.2));
    q.setBrush(Qt::NoBrush);
    if (kind == QLatin1String("video")) {      // rounded clip + play triangle
        q.drawRoundedRect(QRectF(2, 4, 12, 8), 2.0, 2.0);
        QPolygonF tri;
        tri << QPointF(6.5, 6.2) << QPointF(11.0, 8.0) << QPointF(6.5, 9.8);
        q.setPen(Qt::NoPen);
        q.setBrush(ink);
        q.drawPolygon(tri);
    } else if (kind == QLatin1String("log")
               || kind == QLatin1String("infolog")) {  // log sheet
        q.drawRoundedRect(QRectF(3, 2.5, 10, 11), 1.5, 1.5);
        for (int i = 0; i < 3; ++i)
            q.drawLine(QPointF(4.8, 5.2 + i * 2.4), QPointF(11.2, 5.2 + i * 2.4));
    } else if (kind == QLatin1String("errlog")) {   // same sheet + Alert tick
        q.drawRoundedRect(QRectF(3, 2.5, 10, 11), 1.5, 1.5);
        for (int i = 0; i < 3; ++i)
            q.drawLine(QPointF(4.8, 5.2 + i * 2.4), QPointF(9.4, 5.2 + i * 2.4));
        QPolygonF tri;
        tri << QPointF(9.4, 7.6) << QPointF(13.6, 14.2) << QPointF(5.2, 14.2);
        q.setPen(Qt::NoPen);
        q.setBrush(evision::Theme::Alert);
        q.drawPolygon(tri);
    } else if (kind == QLatin1String("source")) {     // camera body + lens
        q.drawRoundedRect(QRectF(2.5, 5.0, 11.0, 7.5), 1.5, 1.5);
        q.drawEllipse(QPointF(8.0, 8.8), 2.2, 2.2);
        q.drawLine(QPointF(13.5, 6.8), QPointF(15.0, 5.6));
    } else if (kind == QLatin1String("cascade")) {
        // Two offset frames = stacked windows.
        q.drawRoundedRect(QRectF(2.0, 4.5, 8.5, 8.5), 1.5, 1.5);
        q.drawRoundedRect(QRectF(5.5, 2.0, 8.5, 8.5), 1.5, 1.5);
        q.drawLine(QPointF(7.5, 4.6), QPointF(11.6, 4.6));
    } else if (kind == QLatin1String("sysstatus")) {  // mini area chart
        // A sparkline: the area fill plus the rising line.
        QPolygonF area;
        area << QPointF(2.5, 12.5) << QPointF(2.5, 10.5) << QPointF(5.5, 7.5)
             << QPointF(8.0, 9.0) << QPointF(10.5, 5.5) << QPointF(13.5, 6.5)
             << QPointF(13.5, 12.5);
        QColor fill = ink;
        fill.setAlphaF(0.4f);   // 0.4f: setAlphaF takes a float
        q.setPen(Qt::NoPen);
        q.setBrush(fill);
        q.drawPolygon(area);
        q.setPen(QPen(ink, 1.2));
        q.setBrush(Qt::NoBrush);
        q.drawPolyline(QPolygonF{QPointF(2.5, 10.5), QPointF(5.5, 7.5),
                                 QPointF(8.0, 9.0), QPointF(10.5, 5.5),
                                 QPointF(13.5, 6.5)});
    } else if (kind == QLatin1String("grid")) { // 3x3 cells: hollow=off, filled=on
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) {
                const QRectF r(3 + i * 4.0, 3 + j * 4.0, 2.0, 2.0);
                if (on) { q.setPen(Qt::NoPen); q.setBrush(ink); q.drawRect(r); }
                else    { q.setPen(QPen(ink, 1.0)); q.setBrush(Qt::NoBrush); q.drawRect(r); }
            }
    } else {                                    // "settings" (default): sliders
        const qreal ys[3] = {5.0, 8.0, 11.0};
        const qreal kn[3] = {5.0, 11.0, 8.0};
        for (int i = 0; i < 3; ++i) {
            q.setPen(QPen(ink, 1.2));
            q.drawLine(QPointF(3.0, ys[i]), QPointF(13.0, ys[i]));
            q.setPen(Qt::NoPen);
            q.setBrush(ink);
            q.drawEllipse(QPointF(kn[i], ys[i]), 1.6, 1.6);
        }
    }
    // OPEN-state check badge for window types: a painted accent tick at
    // the face's bottom-right corner (the native QMenu checkmark is
    // suppressed for icon-bearing items — see the doc above). A Bg-color
    // knockout stroke under the tick keeps it readable wherever it lands
    // on a glyph edge.
    if (on && (kind == QLatin1String("video") || kind == QLatin1String("log") ||
               kind == QLatin1String("infolog") ||
               kind == QLatin1String("errlog") ||
               kind == QLatin1String("sysstatus") ||
               kind == QLatin1String("source"))) {
        QPolygonF chk;
        chk << QPointF(9.6, 13.0) << QPointF(11.8, 15.0) << QPointF(15.2, 9.4);
        q.setBrush(Qt::NoBrush);
        q.setPen(QPen(evision::Theme::Bg, 3.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        q.drawPolyline(chk);
        q.setPen(QPen(evision::Theme::Accent, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        q.drawPolyline(chk);
    }
    return QIcon(pm);
}

// M4 audit CLI overrides: the sweep script must change tracker
// parameters WITHOUT touching the persisted QSettings —
// a verification run may not alter the user's own configuration. NaN /
// INT_MIN = "not given", the stored value wins.
static float g_trackHighOverride = std::numeric_limits<float>::quiet_NaN();
static float g_trackLowOverride = std::numeric_limits<float>::quiet_NaN();
static float g_trackMatchOverride = std::numeric_limits<float>::quiet_NaN();
static int g_trackBufferOverride = std::numeric_limits<int>::min();

// M4: ByteTrack knobs live in QSettings (tracking/*) so a value survives a
// restart. Defaults are ByteTrack's own (0.5 / 0.1 / 0.8 / 30 at 30 fps).
static evision::tracking::Config trackingConfigFromSettings()
{
    QSettings s(QStringLiteral("EdgeVision"), QStringLiteral("evision_demo"));
    evision::tracking::Config c;
    c.highThreshold = float(s.value(QStringLiteral("tracking/highConf"),
                                    c.highThreshold).toDouble());
    c.lowThreshold = float(s.value(QStringLiteral("tracking/lowConf"),
                                   c.lowThreshold).toDouble());
    c.matchThreshold = float(s.value(QStringLiteral("tracking/match"),
                                     c.matchThreshold).toDouble());
    c.trackBuffer = s.value(QStringLiteral("tracking/buffer"),
                            c.trackBuffer).toInt();
    if (std::isfinite(g_trackHighOverride))
        c.highThreshold = g_trackHighOverride;
    if (std::isfinite(g_trackLowOverride))
        c.lowThreshold = g_trackLowOverride;
    if (std::isfinite(g_trackMatchOverride))
        c.matchThreshold = g_trackMatchOverride;
    if (g_trackBufferOverride != std::numeric_limits<int>::min())
        c.trackBuffer = g_trackBufferOverride;
    return c;
}

static bool trackingTrailsFromSettings()
{
    QSettings s(QStringLiteral("EdgeVision"), QStringLiteral("evision_demo"));
    return s.value(QStringLiteral("tracking/trails"), true).toBool();
}

// Push the stored tracking settings onto the running consumer and every
// open video view. Called at start/resume and from the Settings dialog.
static void applyTrackingSettings(DemoVideoCtx* ctx)
{
    if (ctx == nullptr)
        return;
#ifdef EVISION_HAS_INFERENCE
    if (ctx->yolo)
        ctx->yolo->setTrackingConfig(trackingConfigFromSettings());
#endif
    const bool trails = trackingTrailsFromSettings();
    if (ctx->views)
        for (evision::VideoView* v : *ctx->views)
            if (v)
                v->setTrailsOn(trails);
}

#ifdef EVISION_HAS_INFERENCE
// --reid-mode ema|multi|v3: session-only gallery-mode override for
// A/B runs. Empty = follow the persisted reid/mode; QSettings untouched.
static QString g_reidModeOverride;

// MultiImage gallery defaults (experimental). The EMA constants remain the
// production defaults.
static evision::inference::ReIdConfig reIdExperimentalDefaults()
{
    evision::inference::ReIdConfig c;
    c.galleryMode = evision::inference::GalleryMode::MultiImage;
    c.matchThreshold = 0.76f;
    c.uncertainThreshold = 0.66f;
    c.ttlMs = 7200000;
    c.maxObjects = 500;
    c.prototypesPerId = 8;
    c.scoreTopK = 2;
    c.noveltyCos = 0.02f;
    c.qualityGate = 0.5f;
    c.scorePrefilter = 16;
    c.activeWindowMs = 120000;
    return c;
}

// Stored MIG values over those defaults (dialog fields + effective config).
static evision::inference::ReIdConfig reIdStoredConfig()
{
    QSettings s(QStringLiteral("EdgeVision"), QStringLiteral("evision_demo"));
    auto c = reIdExperimentalDefaults();
    c.prototypesPerId = s.value(QStringLiteral("reid/k"),
                                c.prototypesPerId).toInt();
    c.scoreTopK = s.value(QStringLiteral("reid/topk"), c.scoreTopK).toInt();
    c.matchThreshold = float(s.value(QStringLiteral("reid/match"),
                                     c.matchThreshold).toDouble());
    c.uncertainThreshold = float(s.value(QStringLiteral("reid/uncertain"),
                                         c.uncertainThreshold).toDouble());
    c.qualityGate = float(s.value(QStringLiteral("reid/quality"),
                                  c.qualityGate).toDouble());
    c.noveltyCos = float(s.value(QStringLiteral("reid/novelty"),
                                 c.noveltyCos).toDouble());
    c.maxObjects = s.value(QStringLiteral("reid/cap"),
                           c.maxObjects).toInt();
    c.ttlMs = std::int64_t(s.value(QStringLiteral("reid/ttlSec"),
                                   qlonglong(c.ttlMs / 1000)).toLongLong())
              * 1000;
    c.scorePrefilter = s.value(QStringLiteral("reid/prefilter"),
                               c.scorePrefilter).toInt();
    return c;
}

// v3 identity gallery defaults with the calibration knobs the
// offline bench swept (adoption ladder, evidence window). Everything else
// (32 views, 512 identities, TTL 2 h, 96 MB) stays at v3Defaults().
static evision::inference::ReIdConfig reIdV3StoredConfig()
{
    QSettings s(QStringLiteral("EdgeVision"), QStringLiteral("evision_demo"));
    auto c = evision::inference::ReIdRegistry::v3Defaults();
    c.v3AdoptSingleObsCos = float(s.value(
        QStringLiteral("reid/v3/singleCos"), c.v3AdoptSingleObsCos).toDouble());
    c.v3AdoptTwoObsCos = float(s.value(
        QStringLiteral("reid/v3/twoCos"), c.v3AdoptTwoObsCos).toDouble());
    c.v3ProvisionalObs = s.value(QStringLiteral("reid/v3/provisional"),
                                 c.v3ProvisionalObs).toInt();
    c.maxObjects = s.value(QStringLiteral("reid/v3/cap"),
                           c.maxObjects).toInt();
    c.ttlMs = std::int64_t(s.value(QStringLiteral("reid/v3/ttlSec"),
                                   qlonglong(c.ttlMs / 1000)).toLongLong())
              * 1000;
    return c;
}

// Effective registry config. The identity gallery v3 is the
// production default (adopted after the 12-loop acceptance bench).
// EMA stays selectable; it returns the untouched M5 constants, so trying
// another mode cannot leak its thresholds.
static evision::inference::ReIdConfig reIdConfigFromSettings()
{
    QSettings s(QStringLiteral("EdgeVision"), QStringLiteral("evision_demo"));
    const QString mode = g_reidModeOverride.isEmpty()
                             ? s.value(QStringLiteral("reid/mode"),
                                       QStringLiteral("v3")).toString()
                             : g_reidModeOverride;
    if (mode == QLatin1String("v3"))
        return reIdV3StoredConfig();
    if (mode != QLatin1String("multi"))
        return evision::inference::ReIdConfig{};
    return reIdStoredConfig();
}

// Live push from the Settings dialog. A gallery-mode change resets the
// current gallery inside the registry (counted, never silent) and needs
// no model reload or restart.
static void applyReIdSettings(DemoVideoCtx* ctx)
{
    if (ctx != nullptr && ctx->yolo)
        ctx->yolo->setReIdConfig(reIdConfigFromSettings());
}
#endif

// Settings — the whole-program settings window (the ☰ > Settings row).
// The source controls live in the Input Source sub-window and the desk-file
// path is read-only, so this window only carries M4's Tracking group for
// now (the desktop-shell settings land here later).
void showSettingsDialog(QWidget* parent, DemoVideoCtx* ctx)
{
    for (auto* w : QApplication::topLevelWidgets()) {
        if (w->objectName() == QLatin1String("evisionSettings")) {
            w->show();
            w->raise();
            w->activateWindow();
            return;
        }
    }

    // Frameless like every other window in the console: on the target
    // (X11/VNC without a window manager) a native QDialog gets NO caption
    // at all — no title, no cross, no way to move it (the Cancel/OK
    // buttons, the caption and the close button all vanish). So the
    // chrome is ours: TitleBar drag + Close, plus an explicit Cancel/OK
    // row.
    auto* win = new evision::FramelessWindow(
        nullptr, Qt::FramelessWindowHint | Qt::Dialog);
    win->setObjectName(QStringLiteral("evisionSettings"));
    win->setWindowTitle(QStringLiteral("Settings"));
    win->setAttribute(Qt::WA_DeleteOnClose);
    win->setResizable(false);

    auto* bar = new evision::TitleBar(
        QStringLiteral("Settings"),
        static_cast<unsigned>(evision::TitleBar::Btn::Close), win);
    win->setTitleBar(bar);
    QObject::connect(bar, &evision::TitleBar::closeRequested,
                     win, &QWidget::close);

    auto* content = new QWidget(win);
    auto* root = new QVBoxLayout(content);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(8);

    // Tracking (ByteTrack): four numbers + the trail toggle. Deliberately
    // small — the tracker works on ByteTrack defaults out of the box.
    const evision::tracking::Config current = trackingConfigFromSettings();
    auto* group = new QGroupBox(
        QStringLiteral("Tracking (ByteTrack)"), content);
    auto* form = new QFormLayout(group);
    form->setContentsMargins(10, 10, 10, 8);
    auto* highSpin = new QDoubleSpinBox(group);
    highSpin->setRange(0.05, 0.99);
    highSpin->setSingleStep(0.05);
    highSpin->setDecimals(2);
    highSpin->setValue(current.highThreshold);
    form->addRow(QStringLiteral("High confidence"), highSpin);
    auto* lowSpin = new QDoubleSpinBox(group);
    lowSpin->setRange(0.01, 0.95);
    lowSpin->setSingleStep(0.05);
    lowSpin->setDecimals(2);
    lowSpin->setValue(current.lowThreshold);
    form->addRow(QStringLiteral("Low confidence"), lowSpin);
    auto* matchSpin = new QDoubleSpinBox(group);
    matchSpin->setRange(0.10, 0.95);
    matchSpin->setSingleStep(0.05);
    matchSpin->setDecimals(2);
    matchSpin->setValue(current.matchThreshold);
    form->addRow(QStringLiteral("Match threshold"), matchSpin);
    auto* bufferSpin = new QSpinBox(group);
    bufferSpin->setRange(1, 300);
    bufferSpin->setValue(current.trackBuffer);
    form->addRow(QStringLiteral("Track buffer (frames)"), bufferSpin);
    auto* trailsBox = new QCheckBox(QStringLiteral("Show trails"), group);
    trailsBox->setChecked(trackingTrailsFromSettings());
    form->addRow(QString(), trailsBox);
    root->addWidget(group, 1);

    // Video decode: which decoder wins negotiation. Hardware =
    // the Venus V4L2 decoder (default, H.264 and H.265), Software = the
    // FFmpeg/libde265 pair. The sources re-read the choice when they build
    // the next pipeline, so a running stream keeps its decoder.
    auto* decodeGroup = new QGroupBox(QStringLiteral("Video decode"),
                                      content);
    auto* decodeLayout = new QVBoxLayout(decodeGroup);
    decodeLayout->setContentsMargins(10, 10, 10, 8);
    auto* hwRadio = new QRadioButton(
        QStringLiteral("Hardware (Venus V4L2, default)"), decodeGroup);
    auto* swRadio = new QRadioButton(QStringLiteral("Software (FFmpeg)"),
                                     decodeGroup);
    {
        const QSettings s(QStringLiteral("EdgeVision"),
                          QStringLiteral("evision_demo"));
        const QByteArray key = s.value(QStringLiteral("video/decode"),
                                       QStringLiteral("hardware"))
                                   .toString()
                                   .toUtf8();
        (evision::video::decodeModeFromKey(key.constData())
                 == evision::video::DecodeMode::Software
             ? swRadio
             : hwRadio)
            ->setChecked(true);
    }
    decodeLayout->addWidget(hwRadio);
    decodeLayout->addWidget(swRadio);
    auto* decodeHint = new QLabel(
        QStringLiteral("Applies to the next opened source."), decodeGroup);
    decodeHint->setWordWrap(true);
    decodeLayout->addWidget(decodeHint);
    root->addWidget(decodeGroup);

#ifdef EVISION_HAS_INFERENCE
    // Identity gallery v3 is the production default. EMA (legacy)
    // and MultiImage (experimental) stay selectable; the gallery numbers
    // below only apply in MultiImage — v3 uses its own reid/v3/* keys and
    // EMA always runs its production constants.
    auto* reidGroup = new QGroupBox(
        QStringLiteral("Person Re-ID (Identity gallery)"), content);
    auto* reidForm = new QFormLayout(reidGroup);
    reidForm->setContentsMargins(10, 10, 10, 8);
    const evision::inference::ReIdConfig reidStored = reIdStoredConfig();
    QSettings reidStore(QStringLiteral("EdgeVision"),
                        QStringLiteral("evision_demo"));
    const QString reidMode =
        reidStore.value(QStringLiteral("reid/mode"),
                        QStringLiteral("v3")).toString();
    const bool wasMulti = reidMode == QLatin1String("multi");

    auto* modeCombo = new QComboBox(reidGroup);
    modeCombo->addItem(QStringLiteral("EMA centroid (legacy)"));
    modeCombo->addItem(QStringLiteral("Multi-image gallery (experimental)"));
    modeCombo->addItem(QStringLiteral("Identity gallery v3 (default)"));
    modeCombo->setCurrentIndex(reidMode == QLatin1String("v3") ? 2
                                                               : (wasMulti ? 1 : 0));
    reidForm->addRow(QStringLiteral("Gallery mode"), modeCombo);

    auto* kSpin = new QSpinBox(reidGroup);
    kSpin->setRange(1, 16);
    kSpin->setValue(reidStored.prototypesPerId);
    reidForm->addRow(QStringLiteral("Prototypes per ID (K)"), kSpin);

    auto* topkSpin = new QSpinBox(reidGroup);
    topkSpin->setRange(1, 4);
    topkSpin->setValue(reidStored.scoreTopK);
    reidForm->addRow(QStringLiteral("Score top-K"), topkSpin);

    auto* matchSpin2 = new QDoubleSpinBox(reidGroup);
    matchSpin2->setRange(0.50, 0.99);
    matchSpin2->setSingleStep(0.01);
    matchSpin2->setDecimals(2);
    matchSpin2->setValue(reidStored.matchThreshold);
    reidForm->addRow(QStringLiteral("Match"), matchSpin2);

    auto* uncSpin2 = new QDoubleSpinBox(reidGroup);
    uncSpin2->setRange(0.30, 0.99);
    uncSpin2->setSingleStep(0.01);
    uncSpin2->setDecimals(2);
    uncSpin2->setValue(reidStored.uncertainThreshold);
    reidForm->addRow(QStringLiteral("Uncertain"), uncSpin2);

    auto* qSpin = new QDoubleSpinBox(reidGroup);
    qSpin->setRange(0.0, 1.0);
    qSpin->setSingleStep(0.05);
    qSpin->setDecimals(2);
    qSpin->setValue(reidStored.qualityGate);
    reidForm->addRow(QStringLiteral("Quality gate"), qSpin);

    auto* novSpin = new QDoubleSpinBox(reidGroup);
    novSpin->setRange(0.0, 0.20);
    novSpin->setSingleStep(0.01);
    novSpin->setDecimals(2);
    novSpin->setValue(reidStored.noveltyCos);
    reidForm->addRow(QStringLiteral("Novelty (cos)"), novSpin);

    auto* capSpin = new QSpinBox(reidGroup);
    capSpin->setRange(8, 2000);
    capSpin->setValue(reidStored.maxObjects);
    reidForm->addRow(QStringLiteral("Identity capacity"), capSpin);

    auto* ttlSpin = new QSpinBox(reidGroup);
    ttlSpin->setRange(5, 86400);
    ttlSpin->setValue(int(reidStored.ttlMs / 1000));
    reidForm->addRow(QStringLiteral("TTL (s)"), ttlSpin);

    auto* pfSpin = new QSpinBox(reidGroup);
    pfSpin->setRange(0, 64);
    pfSpin->setValue(reidStored.scorePrefilter);
    reidForm->addRow(QStringLiteral("Score prefilter"), pfSpin);

    auto* reidHint = new QLabel(
        QStringLiteral("MultiImage keeps up to K immutable prototypes per "
                       "Object ID and scores the best ones; the numbers "
                       "apply only in that mode. Changing the mode clears "
                       "the current gallery (no restart needed)."),
        reidGroup);
    reidHint->setWordWrap(true);
    reidForm->addRow(reidHint);

    const QList<QWidget*> migFields{kSpin,     topkSpin, matchSpin2, uncSpin2,
                                    qSpin,     novSpin,  capSpin,    ttlSpin,
                                    pfSpin};
    auto setMigFields = [migFields](bool on) {
        for (QWidget* w : migFields)
            w->setEnabled(on);
    };
    setMigFields(modeCombo->currentIndex() == 1);
    QObject::connect(modeCombo, &QComboBox::currentIndexChanged,
                     reidGroup, [setMigFields](int idx) {
                         setMigFields(idx == 1);
                     });
    root->addWidget(reidGroup);
#endif

    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    auto* cancelBtn = new QPushButton(QStringLiteral("Cancel"), content);
    auto* okBtn = new QPushButton(QStringLiteral("OK"), content);
    okBtn->setDefault(true);
    buttons->addWidget(cancelBtn);
    buttons->addWidget(okBtn);
    root->addLayout(buttons);
    QObject::connect(cancelBtn, &QPushButton::clicked, win, &QWidget::close);
    QObject::connect(okBtn, &QPushButton::clicked, win, [=] {
        // OK = persist + apply live: the consumer copies the config on its
        // next frame, the views repaint with the new trail setting.
        QSettings s(QStringLiteral("EdgeVision"),
                    QStringLiteral("evision_demo"));
        s.setValue(QStringLiteral("tracking/highConf"), highSpin->value());
        s.setValue(QStringLiteral("tracking/lowConf"), lowSpin->value());
        s.setValue(QStringLiteral("tracking/match"), matchSpin->value());
        s.setValue(QStringLiteral("tracking/buffer"), bufferSpin->value());
        s.setValue(QStringLiteral("tracking/trails"), trailsBox->isChecked());
        applyTrackingSettings(ctx);
        const evision::video::DecodeMode mode =
            swRadio->isChecked() ? evision::video::DecodeMode::Software
                                 : evision::video::DecodeMode::Hardware;
        s.setValue(QStringLiteral("video/decode"),
                   QString::fromLatin1(evision::video::decodeModeKey(mode)));
        evision::video::setDecodeMode(mode);
#ifdef EVISION_HAS_INFERENCE
        const int modeIdx = modeCombo->currentIndex();
        const QString reidModeNow =
            modeIdx == 2 ? QStringLiteral("v3")
            : modeIdx == 1 ? QStringLiteral("multi")
                           : QStringLiteral("ema");
        s.setValue(QStringLiteral("reid/mode"), reidModeNow);
        s.setValue(QStringLiteral("reid/k"), kSpin->value());
        s.setValue(QStringLiteral("reid/topk"), topkSpin->value());
        s.setValue(QStringLiteral("reid/match"), matchSpin2->value());
        s.setValue(QStringLiteral("reid/uncertain"), uncSpin2->value());
        s.setValue(QStringLiteral("reid/quality"), qSpin->value());
        s.setValue(QStringLiteral("reid/novelty"), novSpin->value());
        s.setValue(QStringLiteral("reid/cap"), capSpin->value());
        s.setValue(QStringLiteral("reid/ttlSec"), ttlSpin->value());
        s.setValue(QStringLiteral("reid/prefilter"), pfSpin->value());
        applyReIdSettings(ctx);
        if (reidModeNow != reidMode && ctx != nullptr && ctx->yolo)
            postInfo(ctx,
                     QStringLiteral("Re-ID: gallery mode -> %1 "
                                    "(gallery reset)")
                         .arg(reidModeNow == QStringLiteral("v3")
                                  ? QStringLiteral("v3")
                                  : reidModeNow == QStringLiteral("multi")
                                        ? QStringLiteral("MultiImage")
                                        : QStringLiteral("EMA")));
#endif
        win->close();
    });

    win->setContentWidget(content);
    win->adjustSize();
    const QSize hint = win->sizeHint();
    win->resize(qMax(420, hint.width()), qMax(240, hint.height()));
    if (parent != nullptr) {
        const QPoint center = parent->mapToGlobal(
            QPoint(parent->width() / 2, parent->height() / 2));
        win->move(center - QPoint(win->width() / 2, win->height() / 2));
    }
    win->show();
    win->raise();
    win->activateWindow();
}

static void showSourceErrorBox(QWidget* parent, const QString& text)
{
    static QPointer<QMessageBox> g_sourceErrorBox;
    // One box: a repeated failure rewrites the open one instead of piling
    // dialogs on the desk.
    if (g_sourceErrorBox) {
        g_sourceErrorBox->setText(text);
        g_sourceErrorBox->raise();
        return;
    }
    auto* box = new QMessageBox(QMessageBox::Critical,
                                QStringLiteral("Input Source"), text,
                                QMessageBox::Ok, parent);
    box->setAttribute(Qt::WA_DeleteOnClose);
    // QDialog::open() FORCES WindowModal, which would freeze the Input
    // Source window (that IS the hang). A plain desk notification uses
    // show(): no modality, no blocked window.
    box->setWindowModality(Qt::NonModal);
    box->show();
    g_sourceErrorBox = box;
}

void reportSourceError(DemoVideoCtx* ctx, QWidget* parent, const QString& text)
{
    // The Errors console gets the compressed detail; the row already
    // carries the short word, so the Log console stays narrative-only.
    postError(ctx, text);
    showSourceErrorBox(parent, text);
}

// Model failures must be as visible as source failures. Launched without
// a console, the app would start and show no error window. The desktop
// entry has no terminal, so a log-only line is invisible and the app
// silently runs
// without detection. Same NON-MODAL single-instance desk notification as
// the source box: the picture keeps running behind it.
static void showModelErrorBox(QWidget* parent, const QString& text)
{
    static QPointer<QMessageBox> g_modelErrorBox;
    if (g_modelErrorBox) {
        g_modelErrorBox->setText(text);
        g_modelErrorBox->raise();
        return;
    }
    auto* box = new QMessageBox(QMessageBox::Critical,
                                QStringLiteral("Object Detection"), text,
                                QMessageBox::Ok, parent);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setWindowModality(Qt::NonModal);
    box->show();
    std::fprintf(stderr, "[MODEL-ERROR] popup: %s\n", qPrintable(text));
    g_modelErrorBox = box;
}

static void reportModelError(DemoVideoCtx* ctx, const QString& text)
{
    postError(ctx, text);
    showModelErrorBox(ctx->ws, text);
}

// ------------- Bottom pane under the source list ----------------------
// The lower part of the Input Source window is cleared for every source;
// the fields to add there are dictated source by source.
// The pane under the tree is an EMPTY reserved surface now: the field
// sets will be dictated source by source and built here. The old
// per-type pages are gone, so nothing answers Apply / Show-device — both
// are cleared. The list's own Start/Pause/Stop band stays live; Start
// opens the SELECTED source with the data the tree already carries (an
// IP leaf's key is its URL, a USB leaf's key is /dev/videoN, a file leaf
// opens on click) and stops+resets a DIFFERENT active source first (start
// works from the selection; a source switch is stop + reset).

// Human label of the current tree selection (diagnostics + hints).
static QString sourceRowLabel(evision::SourceControlView* view)
{
    using V = evision::SourceControlView;
    if (view->selectedType() != V::Online)
        return view->selectedType() == V::Video ? QStringLiteral("Video")
                                                : QStringLiteral("Picture");
    switch (view->selectedSub()) {
    case V::Csi2: return QStringLiteral("Online/CSI-2");
    case V::Usb:  return QStringLiteral("Online/USB");
    case V::Ip:   return QStringLiteral("Online/IP");
    case V::Social: return QStringLiteral("Online/Social");
    default: break;
    }
    return QStringLiteral("Online");
}

// ---- IP leaf naming --------------------------------------------------
// Best identity, in order: the ONVIF-reported camera name, the host's own
// name (the "ping name": localhost / hostname — reverse DNS), else the IP
// / host:port. Names are cached in ctx and persisted; a protected channel
// (https/rtsps) paints a padlock in front of the name.
static QString ipNameKey(const QString& url)
{
    return QString::fromLatin1(QUrl::toPercentEncoding(url));
}

static QString loadIpName(const QString& url)
{
    QSettings store(QStringLiteral("EdgeVision"),
                    QStringLiteral("evision_demo"));
    return store.value(QStringLiteral("source/ipNames/%1").arg(ipNameKey(url)))
        .toString();
}

static void saveIpName(const QString& url, const QString& name)
{
    if (name.isEmpty())
        return;
    QSettings store(QStringLiteral("EdgeVision"),
                    QStringLiteral("evision_demo"));
    store.setValue(QStringLiteral("source/ipNames/%1").arg(ipNameKey(url)),
                   name);
}

// Text shown as the leaf name; empty = the URL itself carries it.
static QString cameraDisplayName(DemoVideoCtx* ctx, const QString& url)
{
    if (ctx->ipNames.contains(url))
        return ctx->ipNames.value(url);
    const QString stored = loadIpName(url);
    if (!stored.isEmpty()) {
        ctx->ipNames.insert(url, stored);
        return stored;
    }
    return QString();
}

// One reverse-DNS lookup per host (never blocks the GUI thread). Fills the
// name and repaints the tree when the answer arrives.
static void requestCameraHostName(DemoVideoCtx* ctx,
                                  evision::SourceControlView* sc,
                                  const QString& url)
{
    const QString host = QUrl(url).host();
    if (host.isEmpty() || ctx->ipNames.contains(url)
        || ctx->ipLookups.contains(host))
        return;
    ctx->ipLookups.insert(host);
    QHostInfo::lookupHost(host, sc, [ctx, sc, url](const QHostInfo& info) {
        const QString name = info.hostName();
        // An unresolved lookup answers with the literal we asked for —
        // keeping it would add nothing over the URL's own host.
        if (name.isEmpty() || name == QUrl(url).host())
            return;
        ctx->ipNames.insert(url, name);
        saveIpName(url, name);
        refreshIpTree(ctx, sc);
    });
}

// The tree keeps the registered cameras; the IP page is gone, so the host
// fills its leaves here (window open, every IP open/pause/stop).
static void refreshIpTree(DemoVideoCtx* ctx, evision::SourceControlView* sc)
{
    using V = evision::SourceControlView;
    auto net = std::dynamic_pointer_cast<evision::NetworkStreamFrameSource>(
        ctx->cam);
    const bool live = net && net->isOpen();
    const bool streaming =
        live && net->state() == evision::NetworkStreamFrameSource::Streaming;
    const bool silent =
        live && net->state() == evision::NetworkStreamFrameSource::Silent;
    const QString liveUrl = net ? net->sourceUrl() : QString();
    QVector<V::DeviceEntry> entries;
    QStringList seen;   // --ip-camera runs appended the same URL more than
                        // once; the tree shows each camera once.
    for (const QString& cam : ctx->ipCameras) {
        if (seen.contains(cam))
            continue;
        seen.append(cam);
        const QUrl u(cam);
        // Only real stream URLs: the retired IP page once stored a V4L2
        // node here (VM's /dev/video0), which painted as a bogus camera.
        const QString scheme = u.scheme().toLower();
        if (scheme != QLatin1String("http") && scheme != QLatin1String("https")
            && scheme != QLatin1String("rtsp")
            && scheme != QLatin1String("rtsps"))
            continue;
        // Friendly name first; host:port only when nothing better is
        // known yet (the lookup below fills it in).
        const QString host =
            evision::NetworkStreamFrameSource::hostKey(cam);
        const QString friendly = cameraDisplayName(ctx, cam);
        const QString proto = scheme.startsWith(QLatin1String("rtsp"))
                                  ? QStringLiteral("RTSP")
                                  : QStringLiteral("MJPEG");
        V::DeviceEntry entry;
        entry.key = cam;
        entry.name = friendly.isEmpty()
                         ? QStringLiteral("%1 %2").arg(host, proto)
                         : friendly;
        // Running for the open leaf AND for the entry that RESOLVED to it
        // (an rtsps leaf playing through its MJPEG sibling); a remembered
        // source is Undef until this run actually opened it (its
        // operability is not yet verified in this run).
        const bool liveEntry = streaming
                               && (liveUrl == cam
                                   || ctx->ipAlias.value(cam) == liveUrl);
        // "Found but silent": the leaf that resolved
        // to the open source is reachable but NOT streaming — Error with
        // the short "no video" word, never a bare NO SIGNAL.
        const bool silentEntry = silent
                                 && (liveUrl == cam
                                     || ctx->ipAlias.value(cam) == liveUrl);
        entry.state = liveEntry ? V::Running
                    : silentEntry ? V::Error
                    : ctx->verified.contains(cam) ? V::Ready : V::Undef;
        // TLS/HTTPS (or RTSPS) = a protected channel.
        entry.secure = scheme == QLatin1String("https")
                       || scheme == QLatin1String("rtsps");
        entries.append(entry);
        if (friendly.isEmpty())
            requestCameraHostName(ctx, sc, cam);
    }
    sc->setSubDevices(V::Ip, entries);
    // The row gap keeps the SHORT scan note; the live state wins while a
    // stream is actually flowing.
    if (streaming)
        sc->setSubState(V::Ip, V::Running, QStringLiteral("Streaming"));
    else if (silent)
        sc->setSubState(V::Ip, V::Error, QStringLiteral("found, no video"));
    else if (live)
        sc->setSubState(V::Ip, V::Ready, QStringLiteral("Connecting…"));
    else if (!ctx->ipScanNote.isEmpty())
        sc->setSubState(V::Ip,
                        ctx->ipScanNote.startsWith(QLatin1String("found"))
                            ? V::Ready
                            : V::NotFound,
                        ctx->ipScanNote);
    else if (entries.isEmpty())
        sc->setSubState(V::Ip, V::NotConfigured, QStringLiteral("not found"));
    else
        sc->setSubState(V::Ip, V::Ready,
                        QStringLiteral("%1 saved").arg(entries.size()));
}

#ifdef EVISION_HAS_SOCIAL
// The tree keeps the remembered Social links; a leaf is LIVE only while
// the worker actually delivers frames (state ordinals match the IP path).
static void refreshSocialTree(DemoVideoCtx* ctx, evision::SourceControlView* sc)
{
    using V = evision::SourceControlView;
    using W = evision::social::LiveWebFrameSource;
    auto web = std::dynamic_pointer_cast<W>(ctx->cam);
    const bool live = web && web->isOpen();
    const bool streaming = live && web->state() == W::Streaming;
    const bool silent = live && web->state() == W::Silent;
    const QString liveKey =
        web ? evision::social::canonicalUrl(web->sourceUrl()) : QString();
    QVector<V::DeviceEntry> entries;
    for (const QString& url : ctx->socialUrls) {
        V::DeviceEntry entry;
        entry.key = url;   // stored canonical: the history entry IS the key
        // A name typed when saving wins; a blank one keeps the derived
        // channel title.
        const QString custom = ctx->socialNames.value(url).trimmed();
        entry.name = custom.isEmpty()
                         ? evision::social::displayName(url)
                         : custom;
        const bool liveEntry = streaming && liveKey == url;
        const bool silentEntry = silent && liveKey == url;
        entry.state = liveEntry   ? V::Running
                    : silentEntry ? V::Error
                    : ctx->verified.contains(url) ? V::Ready : V::Undef;
        entry.secure = true;   // public platform URL over HTTPS
        entries.append(entry);
    }
    sc->setSubDevices(V::Social, entries);
    if (streaming)
        sc->setSubState(V::Social, V::Running, QStringLiteral("Streaming"));
    else if (silent)
        sc->setSubState(V::Social, V::Error,
                        QStringLiteral("found, no video"));
    else if (live)
        sc->setSubState(V::Social, V::Ready, QStringLiteral("Connecting…"));
    else if (entries.isEmpty())
        sc->setSubState(V::Social, V::NotConfigured,
                        QStringLiteral("paste a URL"));
    else
        sc->setSubState(V::Social, V::Ready,
                        QStringLiteral("%1 saved").arg(entries.size()));
}
#endif

// Apply is enabled when the selection is a CONCRETE leaf (a device under
// CSI-2/USB/IP or a file under Video/Picture) — a type/subtype row has
// nothing to attach.
static void updateSourceApply(evision::SourceControlView* sc)
{
    using V = evision::SourceControlView;
    if (sc == nullptr)
        return;
    bool hasLeaf = false;
    if (sc->selectedType() != V::Online)
        hasLeaf = !sc->selectedTypeEntry().isEmpty();
    else
        hasLeaf = !sc->selectedDeviceKey().isEmpty();
    sc->setApplyEnabled(hasLeaf);
}

// Does the demo hold ANY open source? (The feed object stays allocated
// after close(); only isOpen() tells whether frames can flow.)
static bool sourceAnyOpen(DemoVideoCtx* ctx)
{
    if (!ctx->cam)
        return false;
    if (auto v4 = std::dynamic_pointer_cast<evision::V4l2FrameSource>(ctx->cam))
        return v4->isOpen();
    if (auto net = std::dynamic_pointer_cast<
            evision::NetworkStreamFrameSource>(ctx->cam))
        return net->isOpen();
    if (auto vf = std::dynamic_pointer_cast<
            evision::VideoFileFrameSource>(ctx->cam))
        return vf->isOpen();
    if (auto im = std::dynamic_pointer_cast<
            evision::ImageFileFrameSource>(ctx->cam))
        return im->isOpen();
#ifdef EVISION_HAS_SOCIAL
    if (auto web = std::dynamic_pointer_cast<
            evision::social::LiveWebFrameSource>(ctx->cam))
        return web->isOpen();
#endif
    return false;
}

// The Input Source control only SELECTS; the switch itself (Apply, or
// another leaf picked while a feed is live) stops the
// previous source/file and starts the selected one. openSelectedSource()
// owns the stop; this wrapper owns the visible switch, the windows and
// the row states.
static void switchSourceToSelection(DemoVideoCtx* ctx,
                                    evision::SourceControlView* sc)
{
    using V = evision::SourceControlView;
    if (ctx == nullptr || sc == nullptr)
        return;
    // A missing file fails fast, with the windows untouched (see
    // selectionPrecheck).
    const QString pre = selectionPrecheck(sc);
    if (!pre.isEmpty()) {
        sc->setTypeState(sc->selectedType(), V::NotFound,
                         QStringLiteral("missing"));
        reportSourceError(ctx, sc->window(), pre);
        updateSourceApply(sc);
        return;
    }
    // A fresh open is a visible switch: blank every video window first.
    if (ctx->views)
        for (auto* vv : *ctx->views)
            if (vv)
                vv->showSwitching(QStringLiteral("Switching source…"));
    QString error;
    if (!ctx->sourceOpenSelected || !ctx->sourceOpenSelected(&error)) {
        // Short state word in the leaf; the opener already put the full
        // text into the Errors console and raised the popup. The notice
        // does not linger — a failed switch is not a pending one.
        restoreViewsAfterFailedSwitch(ctx);
        if (!error.isEmpty())
            reportSourceError(ctx, sc->window(), error);
        updateSourceApply(sc);
        return;
    }
    if (ctx->sourceFilesReset)
        ctx->sourceFilesReset();
    if (ctx->sourceRefreshDevices)
        ctx->sourceRefreshDevices();
    refreshIpTree(ctx, sc);
#ifdef EVISION_HAS_SOCIAL
    refreshSocialTree(ctx, sc);
#endif
    if (ctx->views)
        for (auto* vv : *ctx->views)
            if (vv)
                vv->setPaused(false);
    updateSourceApply(sc);
    traceSource(ctx, QStringLiteral("Source: %1").arg(sourceRowLabel(sc)));
}

// IP Scan: WS-Discovery + GetStreamUri OFF the GUI thread (both block,
// D-042); the found cameras join the history with
// their ONVIF names, the row gap gets a short word.
static void startIpScan(DemoVideoCtx* ctx, evision::SourceControlView* sc)
{
    using V = evision::SourceControlView;
    if (sc == nullptr)
        return;
    sc->setSubBusy(V::Ip, true);
    sc->setSubState(V::Ip, V::Ready, QStringLiteral("scanning…"));
    QPointer<evision::SourceControlView> guard(sc);
    std::thread([ctx, guard] {
        QString discError;
        const QVector<evision::OnvifDevice> devices =
            evision::OnvifDiscovery::discover(2000, &discError);
        struct Found {
            QString url;
            QString name;
            CameraCreds creds;
        };
        QVector<Found> found;
        QString lastError;
        // No saved login for a camera that answered discovery is a
        // LOGIN problem, not "error": the row must say "login needed" and
        // offer the access window (the board's profile had no credentials
        // yet).
        bool noCreds = false;
        for (const evision::OnvifDevice& d : devices) {
            // Credentials are stored per HOST:PORT (the access window's
            // key). The ONVIF endpoint often lives on its own port, so
            // fall back to the same host's stream login — that is the
            // account the camera checks on the SOAP service too.
            const CameraCreds creds = loadCameraCredsForHost(d.endpoint);
            if (creds.user.isEmpty())
                noCreds = true;
            QString uri;
            QString err;
            bool ok = evision::OnvifStreamUri::streamUri(
                d, creds.user, creds.password, creds.selfSigned, 5000, &uri,
                &err);
            if (!ok) {
                // Some phones advertise a plain-http XAddr but serve the
                // device service over TLS only (the camera on :8000 answers
                // 200 on https, 40x on http). Try the same host:port
                // once more over https before reporting a failure.
                QUrl ep(d.endpoint);
                if (ep.scheme().compare(QLatin1String("http"),
                                        Qt::CaseInsensitive) == 0) {
                    ep.setScheme(QStringLiteral("https"));
                    evision::OnvifDevice alt = d;
                    alt.endpoint = ep.toString();
                    QString tlsUri;
                    QString tlsErr;
                    if (evision::OnvifStreamUri::streamUri(
                            alt, creds.user, creds.password, creds.selfSigned,
                            5000, &tlsUri, &tlsErr)) {
                        ok = true;
                        uri = tlsUri;
                    } else {
                        err = tlsErr;
                    }
                }
            }
            if (ok) {
                found.append({uri, d.name.isEmpty() ? d.address : d.name,
                              creds});
            } else if (lastError.isEmpty()) {
                lastError = QStringLiteral("%1: %2")
                                .arg(d.address.isEmpty() ? d.endpoint
                                                         : d.address,
                                     err);
            }
        }
        // Honest status: a camera that answered the discovery but refused
        // the SOAP login is "login needed", not "not found" — the wrong
        // word sends one looking for a network fault that is not there.
        QString note;
        if (!found.isEmpty()) {
            note = QStringLiteral("found %1 cam%2")
                       .arg(found.size())
                       .arg(found.size() == 1 ? QString()
                                              : QStringLiteral("s"));
        } else if (!discError.isEmpty()) {
            note = QStringLiteral("error");
        } else if (!devices.isEmpty()
                   && (looksLikeAuthFailure(lastError) || noCreds)) {
            note = QStringLiteral("login needed");
        } else if (!devices.isEmpty()) {
            note = QStringLiteral("error");
        } else {
            note = QStringLiteral("not found");
        }
        QMetaObject::invokeMethod(
            qApp,
            [ctx, guard, found, devices, note, discError, lastError, noCreds] {
                if (!guard)
                    return;
                for (const auto& f : found) {
                    if (!ctx->ipCameras.contains(f.url)) {
                        ctx->ipCameras.prepend(f.url);
                        while (ctx->ipCameras.size() > 12)
                            ctx->ipCameras.removeLast();
                    }
                    ctx->ipNames.insert(f.url, f.name);
                    saveIpName(f.url, f.name);
                    // The media URL lives on ANOTHER port than the ONVIF
                    // service; carry the login it authenticated with so the
                    // stream opens on the first try (RTSP almost always
                    // requires Basic).
                    if (!f.creds.user.isEmpty())
                        saveCameraCreds(f.url, f.creds);
                }
                QSettings store(QStringLiteral("EdgeVision"),
                                QStringLiteral("evision_demo"));
                store.setValue(QStringLiteral("source/ipCameras"),
                               ctx->ipCameras);
                ctx->ipScanNote = note;
                guard->setSubBusy(V::Ip, false);
                refreshIpTree(ctx, guard.data());
                updateSourceApply(guard.data());
                if (!found.isEmpty()) {
                    postInfo(ctx, QStringLiteral("Source: ONVIF scan found %1 camera(s)")
                                       .arg(found.size()));
                    for (const auto& f : found)
                        postInfo(ctx, QStringLiteral("  %1 -> %2")
                                           .arg(f.name, f.url));
                } else {
                    postError(ctx, QStringLiteral("ONVIF scan: %1")
                                       .arg(!discError.isEmpty() ? discError
                                            : !lastError.isEmpty() ? lastError
                                                                   : QStringLiteral(
                                                                         "no camera answered the probe")));
                    // A 401 on the ONVIF service: offer the access window
                    // for the endpoint (host:PORT of :8000, not the stream
                    // port). Save makes the next Scan click succeed —
                    // OnvifStreamUri then retries with HTTP Basic. The
                    // same offer applies when the camera was found but no
                    // login was ever saved for it.
                    if (!devices.isEmpty()
                        && (looksLikeAuthFailure(lastError) || noCreds)) {
                        postInfo(ctx, QStringLiteral(
                                           "Source: ONVIF needs a login for %1 — enter it once, then scan again")
                                           .arg(QUrl(devices.first().endpoint)
                                                    .host()));
                        showCameraCredentialsDialog(guard.data(),
                                                    devices.first().endpoint);
                    }
                }
            },
            Qt::QueuedConnection);
    }).detach();
}

// Manual IP entry: Manual opens a NEW overlay window — fill in the
// parameters, test, add the camera if it is not in the history yet.
// Test = an asynchronous NetworkStreamFrameSource with a 6 s
// deadline; Add appends to the history and closes.
static void showManualIpDialog(QWidget* parent, DemoVideoCtx* ctx,
                               evision::SourceControlView* sc)
{
    using V = evision::SourceControlView;
    for (auto* w : QApplication::topLevelWidgets()) {
        if (w->objectName() == QLatin1String("evisionManualIp")) {
            w->show();
            w->raise();
            w->activateWindow();
            return;
        }
    }
    auto* win = new evision::FramelessWindow(
        nullptr, Qt::FramelessWindowHint | Qt::Dialog);
    win->setObjectName(QStringLiteral("evisionManualIp"));
    win->setWindowTitle(QStringLiteral("Add IP camera"));
    win->setAttribute(Qt::WA_DeleteOnClose);
    win->setResizable(false);

    auto* bar = new evision::TitleBar(
        QStringLiteral("Add IP camera"),
        static_cast<unsigned>(evision::TitleBar::Btn::Close), win);
    win->setTitleBar(bar);
    QObject::connect(bar, &evision::TitleBar::closeRequested, win,
                     &QWidget::close);

    auto* content = new QWidget(win);
    auto* root = new QVBoxLayout(content);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(8);

    auto* url = new QLineEdit(content);
    url->setPlaceholderText(
        QStringLiteral("rtsp://host:554/stream  or  http://host:8080/video"));
    url->setMinimumWidth(340);
    auto* user = new QLineEdit(content);
    auto* password = new QLineEdit(content);
    password->setEchoMode(QLineEdit::Password);
    auto* selfSigned = new QCheckBox(
        QStringLiteral("Accept self-signed certificate"), content);
    auto* status = new QLabel(content);
    status->setStyleSheet(QStringLiteral("color: #8A929E;"));
    status->setWordWrap(true);

    auto* form = new QFormLayout;
    form->setContentsMargins(0, 0, 0, 0);
    form->setSpacing(6);
    form->addRow(QStringLiteral("URL"), url);
    form->addRow(QStringLiteral("User"), user);
    form->addRow(QStringLiteral("Password"), password);
    root->addLayout(form);
    root->addWidget(selfSigned);
    root->addWidget(status);

    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    auto* testBtn = new QPushButton(QStringLiteral("Test"), content);
    auto* addBtn = new QPushButton(QStringLiteral("Add"), content);
    addBtn->setDefault(true);
    buttons->addWidget(testBtn);
    buttons->addWidget(addBtn);
    root->addLayout(buttons);

    auto addCamera = [ctx, sc, win, url, user, password, selfSigned,
                      status] {
        const QString text = url->text().trimmed();
        if (text.isEmpty()) {
            status->setText(QStringLiteral("Enter a camera URL."));
            return;
        }
        const QString scheme = QUrl(text).scheme().toLower();
        if (scheme != QLatin1String("http") && scheme != QLatin1String("https")
            && scheme != QLatin1String("rtsp")
            && scheme != QLatin1String("rtsps")) {
            status->setText(QStringLiteral("Unsupported URL scheme."));
            postError(ctx, QStringLiteral("Manual IP: unsupported URL %1")
                               .arg(text));
            return;
        }
        saveCameraCreds(text, {user->text(), password->text(),
                               selfSigned->isChecked()});
        if (!ctx->ipCameras.contains(text)) {
            ctx->ipCameras.prepend(text);
            while (ctx->ipCameras.size() > 12)
                ctx->ipCameras.removeLast();
        }
        QSettings store(QStringLiteral("EdgeVision"),
                        QStringLiteral("evision_demo"));
        store.setValue(QStringLiteral("source/ipCameras"), ctx->ipCameras);
        postInfo(ctx, QStringLiteral("Source: IP camera added: %1")
                          .arg(QUrl(text).toString(QUrl::RemovePassword)));
        ctx->ipScanNote.clear();
        if (sc) {
            refreshIpTree(ctx, sc);
            updateSourceApply(sc);
        }
        win->close();
    };
    QObject::connect(addBtn, &QPushButton::clicked, win,
                     [addCamera] { addCamera(); });
    QObject::connect(testBtn, &QPushButton::clicked, win,
                     [ctx, url, user, password, selfSigned, status] {
        const QString text = url->text().trimmed();
        if (text.isEmpty()) {
            status->setText(QStringLiteral("Enter a camera URL."));
            return;
        }
        status->setText(QStringLiteral("Testing…"));
        auto* net = new evision::NetworkStreamFrameSource;
        net->setCredentials(user->text(), password->text());
        net->setAllowSelfSigned(selfSigned->isChecked());
        if (!net->open(text)) {
            status->setText(net->lastError());
            postError(ctx, QStringLiteral("Manual IP test: %1")
                               .arg(net->lastError()));
            net->deleteLater();
            return;
        }
        // 6 s deadline: a camera that never sends a frame is a failure.
        auto* deadline = new QTimer(net);
        deadline->setSingleShot(true);
        deadline->setInterval(6000);
        QObject::connect(deadline, &QTimer::timeout, net, [net, status, ctx] {
            status->setText(QStringLiteral("No frame within 6 s."));
            postError(ctx, QStringLiteral("Manual IP test: no frame within 6 s"));
            net->close();
            net->deleteLater();
        });
        QObject::connect(net, &evision::NetworkStreamFrameSource::stateChanged,
                         status, [net, status, deadline](int state) {
            using S = evision::NetworkStreamFrameSource;
            if (state != S::Streaming)
                return;
            deadline->stop();
            status->setText(QStringLiteral("OK"));
            net->close();
            net->deleteLater();
        });
        QObject::connect(net, &evision::NetworkStreamFrameSource::streamError,
                         status, [net, status, deadline, ctx](const QString& t) {
            deadline->stop();
            status->setText(t);
            postError(ctx, QStringLiteral("Manual IP test: %1").arg(t));
            net->close();
            net->deleteLater();
        });
        deadline->start();
    });

    win->setContentWidget(content);
    win->adjustSize();
    win->resize(qMax(420, win->sizeHint().width()),
                qMax(240, win->sizeHint().height()));
    if (parent != nullptr) {
        const QPoint center = parent->mapToGlobal(
            QPoint(parent->width() / 2, parent->height() / 2));
        win->move(center - QPoint(win->width() / 2, win->height() / 2));
    }
    win->show();
    win->raise();
    win->activateWindow();
    url->setFocus();
}

#ifdef EVISION_HAS_SOCIAL
// Online -> Social: the Manual window pastes a public live URL — YouTube
// LIVE through the in-process resolver + HLS player.
// Test runs the resolver OFF the GUI thread (two HTTP calls, D-042); Add
// stores the canonical key in the history and selects the leaf.
static void showManualSocialDialog(QWidget* parent, DemoVideoCtx* ctx,
                                   evision::SourceControlView* sc)
{
    using V = evision::SourceControlView;
    for (auto* w : QApplication::topLevelWidgets()) {
        if (w->objectName() == QLatin1String("evisionManualSocial")) {
            w->show();
            w->raise();
            w->activateWindow();
            return;
        }
    }
    auto* win = new evision::FramelessWindow(
        nullptr, Qt::FramelessWindowHint | Qt::Dialog);
    win->setObjectName(QStringLiteral("evisionManualSocial"));
    win->setWindowTitle(QStringLiteral("Add live web source"));
    win->setAttribute(Qt::WA_DeleteOnClose);
    win->setResizable(false);

    auto* bar = new evision::TitleBar(
        QStringLiteral("Add live web source"),
        static_cast<unsigned>(evision::TitleBar::Btn::Close), win);
    win->setTitleBar(bar);
    QObject::connect(bar, &evision::TitleBar::closeRequested, win,
                     &QWidget::close);

    auto* content = new QWidget(win);
    auto* root = new QVBoxLayout(content);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(8);

    auto* url = new QLineEdit(content);
    url->setPlaceholderText(QStringLiteral(
        "https://www.youtube.com/watch?v=…  or  https://youtu.be/…"));
    url->setMinimumWidth(380);
    // Offer a name when saving; a blank one keeps the
    // channel title derived from the URL, exactly as before.
    auto* name = new QLineEdit(content);
    name->setPlaceholderText(QStringLiteral(
        "blank = the channel title taken from the link"));
    auto* status = new QLabel(content);
    status->setObjectName(QStringLiteral("socialStatus"));
    status->setStyleSheet(QStringLiteral("color: #8A929E;"));
    status->setWordWrap(true);

    auto* form = new QFormLayout;
    form->setContentsMargins(0, 0, 0, 0);
    form->setSpacing(6);
    form->addRow(QStringLiteral("URL"), url);
    form->addRow(QStringLiteral("Name"), name);
    root->addLayout(form);
    root->addWidget(status);

    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    auto* testBtn = new QPushButton(QStringLiteral("Test"), content);
    auto* addBtn = new QPushButton(QStringLiteral("Add"), content);
    addBtn->setDefault(true);
    buttons->addWidget(testBtn);
    buttons->addWidget(addBtn);
    root->addLayout(buttons);

    auto addSource = [ctx, sc, win, url, name, status] {
        const QString text = url->text().trimmed();
        if (text.isEmpty()) {
            status->setText(QStringLiteral("Enter a watch URL."));
            return;
        }
        if (!evision::social::handles(text)) {
            status->setText(QStringLiteral("Not a YouTube watch link."));
            postError(ctx, QStringLiteral("Social: unsupported link %1")
                               .arg(evision::social::maskedUrl(text)));
            return;
        }
        const QString key = evision::social::canonicalUrl(text);
        if (key.isEmpty()) {
            status->setText(QStringLiteral("Cannot extract the video id."));
            return;
        }
        ctx->socialUrls.removeAll(key);
        ctx->socialUrls.prepend(key);
        while (ctx->socialUrls.size() > 12) {
            // A link dropped from the history drops its name with it.
            ctx->socialNames.remove(ctx->socialUrls.last());
            ctx->socialUrls.removeLast();
        }
        const QString custom = name->text().trimmed();
        if (custom.isEmpty())
            ctx->socialNames.remove(key);
        else
            ctx->socialNames.insert(key, custom);
        QSettings store(QStringLiteral("EdgeVision"),
                        QStringLiteral("evision_demo"));
        store.setValue(QStringLiteral("source/socialUrls"), ctx->socialUrls);
        QVariantMap nameMap;
        for (auto it = ctx->socialNames.cbegin();
             it != ctx->socialNames.cend(); ++it)
            nameMap.insert(it.key(), it.value());
        store.setValue(QStringLiteral("source/socialNames"), nameMap);
        refreshSocialTree(ctx, sc);
        sc->setSelection(V::Online, V::Social);
        sc->selectDevice(key);
        updateSourceApply(sc);
        win->close();
    };
    QObject::connect(addBtn, &QPushButton::clicked, win,
                     [addSource] { addSource(); });
    QObject::connect(testBtn, &QPushButton::clicked, win, [ctx, url, status] {
        const QString text = url->text().trimmed();
        if (text.isEmpty()) {
            status->setText(QStringLiteral("Enter a watch URL."));
            return;
        }
        if (!evision::social::handles(text)) {
            status->setText(QStringLiteral("Not a YouTube watch link."));
            return;
        }
        status->setText(QStringLiteral("Resolving…"));
        QPointer<QLabel> guard(status);
        std::thread([ctx, guard, text] {
            evision::social::LiveWebResolver resolver;
            const auto result = resolver.resolve(text);
            QMetaObject::invokeMethod(qApp, [ctx, guard, result] {
                if (!result.ok) {
                    if (guard)
                        guard->setText(result.error);
                    postError(ctx, QStringLiteral("Social test: %1")
                                       .arg(result.error));
                    return;
                }
                const QString line =
                    QStringLiteral("LIVE %1x%2 — %3")
                        .arg(result.stream.width)
                        .arg(result.stream.height)
                        .arg(result.stream.title);
                if (guard)
                    guard->setText(line);
                postInfo(ctx, QStringLiteral("Social test OK: %1").arg(line));
            }, Qt::QueuedConnection);
        }).detach();
    });

    win->setContentWidget(content);
    win->adjustSize();
    win->resize(qMax(440, win->sizeHint().width()),
                qMax(220, win->sizeHint().height()));
    if (parent != nullptr) {
        const QPoint center = parent->mapToGlobal(
            QPoint(parent->width() / 2, parent->height() / 2));
        win->move(center - QPoint(win->width() / 2, win->height() / 2));
    }
    win->show();
    win->raise();
    win->activateWindow();
    url->setFocus();
}

// Open a live web source through the SAME swap every input uses (one
// active source, D-028). open() is asynchronous: the worker resolves and
// starts the HLS pipeline; the leaf follows stateChanged (Running only
// after real frames). The signed manifest URL never reaches the log.
static bool openSocial(DemoVideoCtx* ctx, evision::SourceControlView* sc,
                       const QString& spec, QString* error)
{
    using V = evision::SourceControlView;
    using W = evision::social::LiveWebFrameSource;
    const QString key = evision::social::canonicalUrl(spec);
    if (key.isEmpty()) {
        if (error)
            *error = QStringLiteral("Not a YouTube watch link.");
        return false;
    }
    auto src = std::make_shared<W>();
    // The leaf follows the worker; the window may be closed while the
    // source lives, so every hook holds a QPointer to the view.
    const QPointer<evision::SourceControlView> guard(sc);
    QObject::connect(src.get(), &W::stateChanged, src.get(),
                     [ctx, guard](int) {
        if (guard)
            refreshSocialTree(ctx, guard.data());
    });
    QObject::connect(src.get(), &W::videoSizeChanged, src.get(),
                     [ctx](QSize size) {
        if (!ctx->toolbars || !size.isValid())
            return;
        const QString spec =
            QStringLiteral("%1x%2").arg(size.width()).arg(size.height());
        for (auto* tb : *ctx->toolbars)
            tb->setResolution(spec);
    });
    QObject::connect(src.get(), &W::streamSilent, src.get(),
                     [ctx](const QString& text) {
        postError(ctx, QStringLiteral("Social: %1").arg(text));
    });
    QObject::connect(src.get(), &W::streamError, src.get(),
                     [ctx](const QString& text) {
        postError(ctx, QStringLiteral("Social: %1").arg(text));
    });
    if (!src->open(key)) {
        if (error)
            *error = src->lastError();
        return false;
    }
    if (ctx->cam)
        ctx->cam->close();
    ctx->cam = src;
    ctx->verified.insert(key);
    syncViewsOnline(ctx);   // a live web stream is an ONLINE source
    if (ctx->bridge)
        ctx->bridge->setSource(ctx->cam);   // re-attach, never re-open
    if (ctx->sourceFilesReset)
        ctx->sourceFilesReset();
    sc->setSelection(V::Online, V::Social);
    sc->selectDevice(key);
    sc->setSubState(V::Social, V::Ready, QStringLiteral("Connecting…"));
    rememberActiveSource(QStringLiteral("social"), key);
    postInfo(ctx, QStringLiteral("Social: opening %1")
                      .arg(evision::social::maskedUrl(key)));
    return true;
}
#endif

// Re-open the LIVE USB camera with another stream from its mode combo.
// The current config is the base (mirror, buffers,
// kind survive a resolution change); the new geometry/mode replace the
// video ones. Every bound video window is rebound and the toolbars get
// the ACTUAL negotiated size, exactly like the apply path does.
static bool reopenUsbStream(DemoVideoCtx* ctx, const QString& key,
                            const QString& format, const QSize& size, int fps,
                            QString* error)
{
    auto v4 = std::dynamic_pointer_cast<evision::V4l2FrameSource>(ctx->cam);
    evision::V4l2FrameSource::Config cfg;
    if (v4) {
        cfg = v4->config();
        // config() carries the OPEN-time mirror; a live flip through
        // setMirror() lives in the atomic only, so read it back here or
        // the next re-open quietly drops the user's mirror (the USB
        // picture would be mirrored again).
        cfg.mirror = v4->mirror();
    } else {
        // Coming from a network/file source the last APPLIED USB setup is
        // the only base — including mirror and the UVC controls' kind.
        QSettings store(QStringLiteral("EdgeVision"),
                        QStringLiteral("evision_demo"));
        cfg.mirror = store.value(QStringLiteral("video/mirror"), false).toBool();
    }
    cfg.device = key;
    cfg.kind = evision::V4l2FrameSource::Config::Kind::Usb;
    cfg.width = size.width();
    cfg.height = size.height();
    cfg.fps = fps;
    cfg.format = format == QLatin1String("MJPG")
                     ? evision::V4l2FrameSource::Config::Format::Mjpeg
                     : evision::V4l2FrameSource::Config::Format::Yuyv;
    auto next = std::make_shared<evision::V4l2FrameSource>(cfg);
    if (v4)
        v4->close();
    if (!next->open(QString())) {
        if (error)
            *error = next->lastError();
        return false;
    }
    ctx->cam = next;
    syncViewsOnline(ctx);   // USB/CSI re-open: ONLINE stream
    if (ctx->bridge)
        ctx->bridge->setSource(ctx->cam);   // re-attach, never re-open
    const evision::V4l2FrameSource::Config actual = next->config();
    if (ctx->toolbars) {
        const QString spec =
            QStringLiteral("%1x%2").arg(actual.width).arg(actual.height);
        for (auto* tb : *ctx->toolbars)
            tb->setResolution(spec);
    }
    QSettings store(QStringLiteral("EdgeVision"),
                    QStringLiteral("evision_demo"));
    store.setValue(QStringLiteral("video/device"), actual.device);
    store.setValue(QStringLiteral("video/width"), actual.width);
    store.setValue(QStringLiteral("video/height"), actual.height);
    store.setValue(QStringLiteral("video/format"), int(actual.format));
    store.setValue(QStringLiteral("video/mirror"), actual.mirror);
    store.setValue(QStringLiteral("video/fps"), actual.fps);
    store.setValue(QStringLiteral("video/kind"), 2);
    rememberActiveSource(QStringLiteral("camera"), actual.device);
    return true;
}

// Re-open the LIVE CSI-2 camera with another mode from its combo. The
// media device is the one the scan found for this node;
// the packing comes from the token. Everything else mirrors
// reopenUsbStream: rebind views, real size to the bands, persist the
// APPLIED setup so a restart restores it.
static bool reopenCsiStream(DemoVideoCtx* ctx, const QString& key,
                            const QString& format, const QSize& size,
                            QString* error)
{
    evision::V4l2FrameSource::Config cfg;
    if (auto v4 = std::dynamic_pointer_cast<evision::V4l2FrameSource>(ctx->cam))
        cfg = v4->config();
    cfg.kind = evision::V4l2FrameSource::Config::Kind::Csi2;
    cfg.device = key;
    cfg.media = ctx->csiMedia.value(key, cfg.media);
    cfg.width = size.width();
    cfg.height = size.height();
    evision::V4l2FrameSource::Config modeCfg;
    const QString token = evision::V4l2FrameSource::modeKey(format, size, 0);
    if (evision::V4l2FrameSource::modeToConfig(token, &modeCfg))
        cfg.bits = modeCfg.bits;
    auto next = std::make_shared<evision::V4l2FrameSource>(cfg);
    if (auto v4 = std::dynamic_pointer_cast<evision::V4l2FrameSource>(ctx->cam))
        v4->close();
    if (!next->open(QString())) {
        if (error)
            *error = next->lastError();
        return false;
    }
    ctx->cam = next;
    syncViewsOnline(ctx);   // USB/CSI re-open: ONLINE stream
    if (ctx->bridge)
        ctx->bridge->setSource(ctx->cam);   // re-attach, never re-open
    const evision::V4l2FrameSource::Config actual = next->config();
    if (ctx->toolbars) {
        const QString spec =
            QStringLiteral("%1x%2").arg(actual.width).arg(actual.height);
        for (auto* tb : *ctx->toolbars)
            tb->setResolution(spec);
    }
    QSettings store(QStringLiteral("EdgeVision"),
                    QStringLiteral("evision_demo"));
    store.setValue(QStringLiteral("video/kind"), 1);
    store.setValue(QStringLiteral("video/device"), actual.device);
    store.setValue(QStringLiteral("video/media"), actual.media);
    store.setValue(QStringLiteral("video/width"), actual.width);
    store.setValue(QStringLiteral("video/height"), actual.height);
    store.setValue(QStringLiteral("video/bits"), actual.bits);
    rememberActiveSource(QStringLiteral("camera"), actual.device);
    return true;
}

// Start by the tree selection without any editors. ANY change of the
// active source begins with stop + reset.
static bool openSelectedSource(DemoVideoCtx* ctx,
                               evision::SourceControlView* sc,
                               QString* error)
{
    using V = evision::SourceControlView;
    auto stopActive = [ctx, sc] {
        if (ctx->cam)
            ctx->cam->close();
        if (ctx->views)
            for (auto* vv : *ctx->views)
                if (vv)
                    vv->setPaused(true);
        refreshIpTree(ctx, sc);
#ifdef EVISION_HAS_SOCIAL
        refreshSocialTree(ctx, sc);
#endif
        if (ctx->sourceFilesReset)
            ctx->sourceFilesReset();
        if (ctx->sourceRefreshDevices)
            ctx->sourceRefreshDevices();
    };
    if (sc->selectedType() != V::Online) {
        // Apply / Start on a Video/Picture leaf opens that file through
        // the ONE file seam (the click only selects).
        const QString path = sc->selectedTypeEntry();
        if (path.isEmpty()) {
            if (error)
                *error = QStringLiteral("Pick a file leaf in the tree first.");
            return false;
        }
        // Defense in depth behind selectionPrecheck(): the seam itself
        // never hands a deleted path to a decoder.
        const QFileInfo fi(path);
        if (!fi.exists() || !fi.isFile()) {
            if (error)
                *error = QStringLiteral("File not found: %1").arg(path);
            return false;
        }
        return ctx->sourceOpenFile
               && ctx->sourceOpenFile(int(sc->selectedType()), path, error);
    }
    if (sc->selectedSub() == V::Ip) {
        QString url = sc->selectedDeviceKey();
        if (url.isEmpty() && !ctx->ipCameras.isEmpty())
            url = ctx->ipCameras.first();
        if (url.isEmpty()) {
            if (error)
                *error = QStringLiteral("No IP camera registered.");
            return false;
        }
        auto net = std::dynamic_pointer_cast<
            evision::NetworkStreamFrameSource>(ctx->cam);
        if (net && net->isOpen() && net->sourceUrl() == url)
            return true;              // same stream: transport resumes it
        stopActive();                 // switching the active source
        if (!openIpCamera(ctx, sc, url, error))
            return false;
        refreshIpTree(ctx, sc);
        return true;
    }
    if (sc->selectedSub() == V::Usb) {
        const QString node = sc->selectedDeviceKey();
        if (node.isEmpty()) {
            if (error)
                *error = QStringLiteral("No USB camera selected.");
            return false;
        }
        auto v4 = std::dynamic_pointer_cast<evision::V4l2FrameSource>(ctx->cam);
        if (v4 && v4->isOpen() && v4->config().device == node)
            return true;
        stopActive();
        evision::V4l2FrameSource::Config cfg;
        if (v4) {
            cfg = v4->config();
        } else {
            // Without the old page's editors the last APPLIED capture setup
            // is the default (QSettings, written by every successful open).
            QSettings store(QStringLiteral("EdgeVision"),
                            QStringLiteral("evision_demo"));
            cfg.width = store.value(QStringLiteral("video/width"), 640).toInt();
            cfg.height = store.value(QStringLiteral("video/height"), 480).toInt();
            cfg.format = evision::V4l2FrameSource::Config::Format(
                store.value(QStringLiteral("video/format"), 0).toInt());
            cfg.mirror = store.value(QStringLiteral("video/mirror"), false).toBool();
        }
        cfg.device = node;
        // A USB row never reuses the CSI route it may have inherited from
        // the previous source (switching CSI -> USB).
        cfg.kind = evision::V4l2FrameSource::Config::Kind::Usb;
        // The row's mode combos own the stream geometry: a saved pick is
        // replayed through modeToConfig.
        QSettings modeStore(QStringLiteral("EdgeVision"),
                            QStringLiteral("evision_demo"));
        const QString modeToken =
            modeStore.value(QStringLiteral("source/usbMode/%1").arg(node))
                .toString();
        bool modeApplied = false;
        if (!modeToken.isEmpty()) {
            evision::V4l2FrameSource::Config modeCfg;
            if (evision::V4l2FrameSource::modeToConfig(modeToken, &modeCfg)) {
                cfg.width = modeCfg.width;
                cfg.height = modeCfg.height;
                cfg.fps = modeCfg.fps;
                cfg.format = modeCfg.format;
                modeApplied = true;
            }
        }
        if (!modeApplied) {
            cfg.fps = 0;   // no combo pick yet: driver default
        }
        auto next = std::make_shared<evision::V4l2FrameSource>(cfg);
        if (!next->open(QString())) {
            if (error)
                *error = next->lastError();
            return false;
        }
        if (ctx->cam)
            ctx->cam->close();
        ctx->cam = next;
        // Verified in THIS run.
        ctx->verified.insert(node);
        // Re-attach, never re-open: the bridge is the single capture
        // point, the windows only receive its frames.
        if (ctx->bridge)
            ctx->bridge->setSource(ctx->cam);
        const evision::V4l2FrameSource::Config actual = next->config();
        if (ctx->toolbars) {
            const QString spec = QStringLiteral("%1x%2")
                                     .arg(actual.width).arg(actual.height);
            for (auto* tb : *ctx->toolbars)
                tb->setResolution(spec);
        }
        QSettings store(QStringLiteral("EdgeVision"),
                        QStringLiteral("evision_demo"));
        store.setValue(QStringLiteral("video/device"), actual.device);
        store.setValue(QStringLiteral("video/width"), actual.width);
        store.setValue(QStringLiteral("video/height"), actual.height);
        store.setValue(QStringLiteral("video/format"), int(actual.format));
        store.setValue(QStringLiteral("video/mirror"), actual.mirror);
        store.setValue(QStringLiteral("video/fps"), actual.fps);
        // A USB open also persists its KIND (the CSI branch already
        // stores kind=1): without it boot restored the previous route.
        store.setValue(QStringLiteral("video/kind"), 2);
        rememberActiveSource(QStringLiteral("camera"), actual.device);
        if (ctx->sourceFilesReset)
            ctx->sourceFilesReset();
        if (ctx->sourceRefreshDevices)
            ctx->sourceRefreshDevices();
        return true;
    }
    if (sc->selectedSub() == V::Csi2) {
        // CSI-2: the scan cache owns the route (media device + the node's
        // first Bayer size); the row's mode combo, if
        // any, overrides size and packing through the saved token.
        const QString node = sc->selectedDeviceKey();
        if (node.isEmpty()) {
            if (error)
                *error = QStringLiteral("No CSI-2 camera selected.");
            return false;
        }
        auto v4 = std::dynamic_pointer_cast<evision::V4l2FrameSource>(ctx->cam);
        const bool csiLive =
            v4 && v4->isOpen()
            && v4->config().kind == evision::V4l2FrameSource::Config::Kind::Csi2;
        if (csiLive && v4->config().device == node)
            return true;
        stopActive();
        evision::V4l2FrameSource::Config cfg;
        cfg.kind = evision::V4l2FrameSource::Config::Kind::Csi2;
        cfg.device = node;
        cfg.media = ctx->csiMedia.value(node);
        const QVector<DemoVideoCtx::UsbMode> modes = ctx->csiModes.value(node);
        QSettings modeStore(QStringLiteral("EdgeVision"),
                            QStringLiteral("evision_demo"));
        QString modeToken =
            modeStore.value(QStringLiteral("source/csiMode/%1").arg(node))
                .toString();
        // No saved pick: the combo's first entry is a real default — the
        // mode list runs deepest-first, so that is the sensor's max depth.
        // A SAVED pick is honoured as-is: both Bayer routes are
        // first-class (keep 8 and 10 selectable), so an 8-bit pick must
        // not be silently promoted back to 10.
        evision::V4l2FrameSource::Config modeCfg;
        bool haveMode = !modeToken.isEmpty()
                        && evision::V4l2FrameSource::modeToConfig(modeToken,
                                                                  &modeCfg);
        if (!haveMode && !modes.isEmpty()) {
            const DemoVideoCtx::UsbMode& m = modes.first();
            modeToken = evision::V4l2FrameSource::modeKey(m.format, m.size,
                                                          m.fps);
            haveMode =
                evision::V4l2FrameSource::modeToConfig(modeToken, &modeCfg);
            if (haveMode)
                modeStore.setValue(
                    QStringLiteral("source/csiMode/%1").arg(node), modeToken);
        }
        if (haveMode) {
            cfg.width = modeCfg.width;
            cfg.height = modeCfg.height;
            cfg.bits = modeCfg.bits;
        } else if (!modes.isEmpty()) {
            cfg.width = modes.first().size.width();
            cfg.height = modes.first().size.height();
            cfg.bits = evision::V4l2FrameSource::labelBits(
                modes.first().format);
        }
        auto next = std::make_shared<evision::V4l2FrameSource>(cfg);
        if (!next->open(QString())) {
            if (error)
                *error = next->lastError();
            return false;
        }
        if (ctx->cam)
            ctx->cam->close();
        ctx->cam = next;
        syncViewsOnline(ctx);   // USB/CSI open: ONLINE stream
        ctx->verified.insert(node);
        // Re-attach, never re-open: the bridge is the single capture
        // point, the windows only receive its frames.
        if (ctx->bridge)
            ctx->bridge->setSource(ctx->cam);
        const evision::V4l2FrameSource::Config actual = next->config();
        if (ctx->toolbars) {
            const QString spec = QStringLiteral("%1x%2")
                                     .arg(actual.width).arg(actual.height);
            for (auto* tb : *ctx->toolbars)
                tb->setResolution(spec);
        }
        QSettings store(QStringLiteral("EdgeVision"),
                        QStringLiteral("evision_demo"));
        store.setValue(QStringLiteral("video/kind"), 1);   // Csi2
        store.setValue(QStringLiteral("video/device"), actual.device);
        store.setValue(QStringLiteral("video/media"), actual.media);
        store.setValue(QStringLiteral("video/width"), actual.width);
        store.setValue(QStringLiteral("video/height"), actual.height);
        store.setValue(QStringLiteral("video/bits"), actual.bits);
        rememberActiveSource(QStringLiteral("camera"), actual.device);
        if (ctx->sourceFilesReset)
            ctx->sourceFilesReset();
        if (ctx->sourceRefreshDevices)
            ctx->sourceRefreshDevices();
        return true;
    }
    if (sc->selectedSub() == V::Social) {
#ifdef EVISION_HAS_SOCIAL
        const QString key = sc->selectedDeviceKey();
        if (key.isEmpty()) {
            if (error)
                *error = QStringLiteral("No live web source selected.");
            return false;
        }
        auto web = std::dynamic_pointer_cast<
            evision::social::LiveWebFrameSource>(ctx->cam);
        if (web && web->isOpen()
            && evision::social::canonicalUrl(web->sourceUrl()) == key)
            return true;              // same stream: transport resumes it
        stopActive();                 // switching the active source
        if (!openSocial(ctx, sc, key, error))
            return false;
        refreshSocialTree(ctx, sc);
        return true;
#else
        if (error)
            *error = QStringLiteral("This build has no Social source "
                                    "(EVISION_BUILD_SOCIAL=OFF).");
        return false;
#endif
    }
    if (error)
        *error = QStringLiteral("Pick a source leaf first.");
    return false;
}

QWidget* buildSourceSettingsPanel(QWidget* parent, DemoVideoCtx* ctx,
                                  evision::SourceControlView* view)
{
    // Nothing answers Apply / Show-device until the field sets are
    // dictated; Start needs no editors anymore (selection-driven).
    ctx->sourceApplyCurrent = nullptr;
    ctx->sourceShowDevice = nullptr;
    const QPointer<evision::SourceControlView> guard(view);
    ctx->sourceOpenSelected = [ctx, guard](QString* error) -> bool {
        if (!guard) {
            if (error)
                *error = QStringLiteral("Input Source window is closed.");
            return false;
        }
        return openSelectedSource(ctx, guard.data(), error);
    };
    view->setApplyEnabled(false);
    // EMPTY reserved pane: no fields, no height.
    auto* panel = new QWidget(parent);
    panel->setFixedHeight(0);
    return panel;
}

#ifdef EVISION_HAS_INFERENCE
// The staged QNN plugin EP + HTP runtime live in the checkout, so the
// default is discovered by walking up from the binary and from the CWD.
// EVISION_QNN_ROOT overrides for a moved bundle.
static QString defaultQnnRoot()
{
    const QString env = qEnvironmentVariable("EVISION_QNN_ROOT");
    if (!env.isEmpty())
        return env;
    const QString rel = QStringLiteral("third_party/onnxruntime-qnn/lib");
    const QStringList starts{QCoreApplication::applicationDirPath(),
                             QDir::currentPath()};
    for (const QString& start : starts) {
        QDir d(start);
        for (int i = 0; i < 8 && d.exists(); ++i) {
            const QString cand = d.filePath(rel);
            if (QFileInfo::exists(cand + QStringLiteral("/libQnnHtp.so")))
                return cand;
            if (!d.cdUp())
                break;
        }
    }
    return {};
}

// ------------------------------------------------------------------ #
// Runtime YOLO control: the NPU must be switchable from inside the
// program (YOLO). The Models window's
// Object Detection toggle calls startYolo()/stopYolo() directly; the
// boot path (CLI flag or the persisted toggle) uses the same functions,
// so ONE code path owns the consumer's lifetime and its wiring.
// ------------------------------------------------------------------ #
static QString defaultYoloModelPath()
{
    const QString name = QStringLiteral("yolov8n_int8_qdq.onnx");
    QSettings s(QStringLiteral("EdgeVision"), QStringLiteral("evision_demo"));
    const QString stored = s.value(QStringLiteral("yolo/modelPath")).toString();
    if (!stored.isEmpty() && QFileInfo::exists(stored))
        return QDir::cleanPath(stored);
    // <root>/gui/build/<preset>/demo -> <root> (five levels up); the VM
    // layout (gui/build/demo) and the CWD are last resorts.
    const QStringList cands{
        QDir(QCoreApplication::applicationDirPath())
            .absoluteFilePath(QStringLiteral("../../../../../models/") + name),
        QDir(QCoreApplication::applicationDirPath())
            .absoluteFilePath(QStringLiteral("../../../../models/") + name),
        QDir::current().absoluteFilePath(QStringLiteral("models/") + name),
        QDir::current().absoluteFilePath(name)};
    for (const QString& c : cands)
        if (QFileInfo::exists(c))
            return QDir::cleanPath(c);
    return QString();
}

// M5.1: the OSNet artifact (Qualcomm AI Hub, MIT). Same resolution rule
// as the YOLO model — CLI --reid-model wins, else the tracked default.
static QString defaultOsnetModelPath()
{
    const QString rel =
        QStringLiteral("models/osnet/osnet-onnx-w8a8/osnet_onnx/osnet.onnx");
    QSettings s(QStringLiteral("EdgeVision"), QStringLiteral("evision_demo"));
    const QString stored = s.value(QStringLiteral("reid/modelPath")).toString();
    if (!stored.isEmpty() && QFileInfo::exists(stored))
        return QDir::cleanPath(stored);
    const QStringList cands{
        QDir(QCoreApplication::applicationDirPath())
            .absoluteFilePath(QStringLiteral("../../../../../") + rel),
        QDir(QCoreApplication::applicationDirPath())
            .absoluteFilePath(QStringLiteral("../../../../") + rel),
        QDir::current().absoluteFilePath(rel),
        QDir::current().absoluteFilePath(QFileInfo(rel).fileName())};
    for (const QString& c : cands)
        if (QFileInfo::exists(c))
            return QDir::cleanPath(c);
    return QString();
}

static void clearYoloArtifacts(DemoVideoCtx* ctx)
{
    if (ctx->views) {
        for (evision::VideoView* v : *ctx->views)
            if (v)
                v->clearDetectionOverlay();
    }
    for (evision::DetectionsView* dv : ctx->detectionViews)
        if (dv)
            dv->setDetections({});
    for (evision::ReIdObjectsView* rv : ctx->reidViews)
        if (rv)
            rv->setObjects({});
    ctx->yoloBoxes = 0;
}

// --yolo-off (M4 audit): the persisted Models
// toggle defaults to ON, so an audit run cannot isolate the capture path
// without an explicit CLI veto. Session-only: QSettings is not touched.
static bool g_yoloOff = false;

// --reid-claims (Phase 9): S2 lifecycle ownership is experimental and
// stays OFF unless this flag is passed. Session-only, like --yolo-off.
static bool g_reidClaims = false;

#ifdef EVISION_HAS_INFERENCE
// A stored Re-ID knob can contradict the mode actually running.
// reid/match is applied ONLY by the MultiImage dialog path; v3 and EMA
// run their own calibrated constants, so an old value (0.8 was a common
// leftover) is inert but misleading — and would silently change the
// MultiImage default if that mode is selected later. Say it once, at the
// first consumer start, on the Log window and the terminal (Warning).
static void logReIdConfigSanity(DemoVideoCtx* ctx)
{
    static bool logged = false;
    if (logged)
        return;
    logged = true;
    QSettings s(QStringLiteral("EdgeVision"), QStringLiteral("evision_demo"));
    if (!s.contains(QStringLiteral("reid/match")))
        return;
    const double stored = s.value(QStringLiteral("reid/match")).toDouble();
    if (std::abs(stored - 0.76) <= 0.005)
        return;
    const QString mode =
        s.value(QStringLiteral("reid/mode"), QStringLiteral("v3")).toString();
    QString text;
    if (mode == QLatin1String("multi")) {
        text = QStringLiteral(
            "Re-ID: stored reid/match=%1 overrides the MultiImage default 0.76")
            .arg(stored, 0, 'g', 2);
    } else {
        const bool v3 = mode == QLatin1String("v3");
        text = QStringLiteral(
            "Re-ID: stored reid/match=%1 is not applied in %2 mode (fixed %3)")
            .arg(stored, 0, 'g', 2)
            .arg(v3 ? QStringLiteral("v3") : QStringLiteral("EMA"))
            .arg(v3 ? QStringLiteral("0.76/0.70/0.66")
                    : QStringLiteral("0.65/0.55"));
    }
    // qWarning reaches both the terminal and the Log window through the
    // installed message handler, so a headless run shows it too.
    qWarning("%s", qPrintable(text));
    Q_UNUSED(ctx);
}
#endif

// M5.2: push the persisted Models rows onto the running consumer. Called
// after every start/resume so the tracking and ReID stages match what the
// Models window shows, and by the Models toggles for a live consumer.
// YOLO stays the master: with no consumer the state lives in QSettings
// and is applied on the next start. A disabled stage does no work — the
// tracker update and the embedding call are both gated on these flags.
static void applyModelToggles(DemoVideoCtx* ctx)
{
#ifdef EVISION_HAS_INFERENCE
    if (!ctx->yolo)
        return;
    QSettings s;
    ctx->yolo->setTrackingEnabled(
        s.value(QStringLiteral("models/tracking"), true).toBool());
    logReIdConfigSanity(ctx);
    const bool reid = s.value(QStringLiteral("models/personReId"), true).toBool();
    if (!reid) {
        // the toggle is persisted. An OFF left from the CPU period
        // (when OSNet could not load) would otherwise disable Re-ID on
        // every start with no visible reason — name the setting (the
        // handler puts the warning on the terminal and in the Log).
        qWarning("Re-ID: OFF by the Models setting (Person Re-ID row); "
                 "enable it in Models to run ReID");
        ctx->yolo->setReIdEnabled(false);
        return;
    }
    // OSNet is a QNN w8a8 artifact (HTP-only): on the CPU reserve backend
    // there is no qnnRoot, and the loader's raw error ("qnnRoot is empty")
    // reads like the detector itself failed. State the limitation and keep
    // detection/tracking running.
    if (!ctx->yolo->npuActive()) {
        postInfo(ctx, QStringLiteral(
            "Re-ID: requires the NPU (OSNet is a QNN artifact); off on the "
            "CPU backend"));
        ctx->yolo->setReIdEnabled(false);
        return;
    }
    if (!ctx->yolo->reIdLoaded()) {
        const QString model = ctx->reidModelPath.isEmpty()
                                  ? defaultOsnetModelPath()
                                  : ctx->reidModelPath;
        if (model.isEmpty()) {
            postError(ctx, QStringLiteral(
                "Re-ID: OSNet model not found (models/osnet/…)"));
            ctx->yolo->setReIdEnabled(false);
            return;
        }
        QString err;
        if (!ctx->yolo->startReId(model, {}, &err)) {
            postError(ctx, QStringLiteral("Re-ID: ") + err);
            ctx->yolo->setReIdEnabled(false);
            return;
        }
        postInfo(ctx, QStringLiteral("Re-ID: OSNet loaded (%1)")
                         .arg(ctx->yolo->reIdBackendDescription()));
    }
    // gallery config (EMA default, MultiImage opt-in) is applied on
    // every start/resume, so the Settings choice is live. EMA keeps the
    // production constants; a MultiImage mode change resets the gallery
    // (counted by the registry, never silent).
    auto rcfg = reIdConfigFromSettings();
    // Phase 9: opt-in S2 lifecycle claims (default OFF in production).
    if (g_reidClaims)
        rcfg.lifecycleClaims = true;
    const bool claimsChanged =
        g_reidClaims && !ctx->yolo->reIdConfig().lifecycleClaims;
    ctx->yolo->setReIdConfig(rcfg);
    if (claimsChanged)
        postInfo(ctx, QStringLiteral(
            "Re-ID: lifecycle claims ON (experimental)"));
    ctx->yolo->setReIdEnabled(true);
#endif
}

// predictionReady already runs on the GUI thread (the consumer hops with
// a queued invokeMethod): the handler touches widgets directly.
static void installYoloPredictionHandler(DemoVideoCtx* videoCtx,
                                         const QString& stage)
{
    auto* yolo = videoCtx->yolo;
    if (!yolo)
        return;
    QObject::connect(
        yolo, &evision::YoloFrameConsumer::predictionReady, qApp,
        [videoCtx, stage, yolo](const evision::YoloPrediction& p) {
            const qint64 now = evision::monoMsNow();
            // M4: ids are the ByteTrack track ids computed on the worker
            // (stable across frames, occlusions and skipped inferences).
            // Nothing is assigned here — a 0 would mean a real bug.
            const QVector<evision::TrackedObject>& objs = p.objects;
            if (videoCtx->views) {
                for (evision::VideoView* v : *videoCtx->views) {
                    if (v) {
                        v->setTargetIdentity(videoCtx->targetReIdId,
                                             videoCtx->targetId);
                        v->setDetectionOverlay(objs, p.busSequence, now);
                    }
                }
            }
            // The Detected Objects tables: ID | Class | Confidence |
            // Tracking (the ByteTrack phase) | Status.
            QVector<evision::DetectionsView::Row> rows;
            rows.reserve(objs.size());
            for (const evision::TrackedObject& o : objs) {
                evision::DetectionsView::Row r;
                r.id = o.objectId;
                r.className = o.label.section(QLatin1Char(' '), 0, 0);
                if (r.className.isEmpty())
                    r.className = evision::objectTypeName(o.type);
                r.confidence = o.confidence;
                if (o.objectId > 0)
                    r.tracking = QStringLiteral("#%1").arg(o.objectId)
                                 + (o.phase == evision::TrackPhase::Tentative
                                        ? QStringLiteral(" new")
                                        : QString());
                // M5.3: the persistent ReID Object ID and its verdict — a
                // DIFFERENT identity from the ByteTrack id above (the track
                // dies, the Object ID re-attaches).
                r.objectId = o.reIdObjectId;
                r.similarity = o.reIdSimilarity;
                r.reIdState = evision::reIdStateName(o.reIdState);
                rows.append(r);
            }
            for (evision::DetectionsView* dv : videoCtx->detectionViews) {
                if (dv) {
                    dv->setDetections(rows);
                    dv->setTarget(videoCtx->targetReIdId, videoCtx->targetId);
                }
            }
            // The Observed Objects gallery: one row per persistent Object ID
            // the ReID stage maintains, independent of the current frame.
            // The footer states the selected mode and the registry counters,
            // so the experimental gallery is visible, not implied.
            if (!videoCtx->reidViews.isEmpty()) {
                const auto rcfg = yolo->reIdConfig();
                const bool mig =
                    rcfg.galleryMode
                    == evision::inference::GalleryMode::MultiImage;
                // v3 is the production gallery: its own footer, so
                // the window never claims "EMA" while v3 runs.
                const bool v3 =
                    rcfg.galleryMode == evision::inference::GalleryMode::V3;
                QVector<evision::ReIdObjectsView::Row> gal;
                const auto observed = yolo->observedObjects();
                gal.reserve(observed.size());
                int protos = 0;
                for (const auto& ob : observed) {
                    evision::ReIdObjectsView::Row g;
                    g.objectId = ob.objectId;
                    g.observations = ob.observations;
                    g.similarity = ob.lastSimilarity;
                    g.trackId = ob.lastTrackId;
                    g.uncertain = ob.uncertainOrigin;
                    g.prototypes = ob.prototypes;
                    g.meanQuality = ob.meanQuality;
                    protos += ob.prototypes;
                    gal.append(g);
                }
                const auto st = yolo->reIdGalleryStats();
                const QString line1 =
                    mig ? QStringLiteral("MultiImage · K=%1 top-%2 · ids "
                                         "%3/%4 · prototypes %5")
                              .arg(rcfg.prototypesPerId)
                              .arg(rcfg.scoreTopK)
                              .arg(observed.size())
                              .arg(rcfg.maxObjects)
                              .arg(protos)
                        : v3 ? QStringLiteral("Identity v3 · ids %1/%2 · "
                                              "views %3")
                                   .arg(observed.size())
                                   .arg(rcfg.maxObjects)
                                   .arg(protos)
                             : QStringLiteral("EMA centroid · ids %1")
                                   .arg(observed.size());
                const QString line2 =
                    mig ? QStringLiteral("adm %1 · refr %2 · repl %3 · "
                                         "qrej %4 · ttl %5 · cap %6")
                              .arg(st.admitted)
                              .arg(st.refreshed)
                              .arg(st.replaced)
                              .arg(st.qualityRejects)
                              .arg(st.evictedTtl)
                              .arg(st.evictedCap)
                        : v3 ? QStringLiteral("adm %1 · prov %2 · prom %3 · "
                                              "merge %4 · %5/%6 MB%7")
                                   .arg(st.v3Admitted)
                                   .arg(st.v3ProvisionalCreated)
                                   .arg(st.v3Promoted)
                                   .arg(st.v3Merged)
                                   .arg(double(st.bytes)
                                            / (1024.0 * 1024.0),
                                        0, 'f', 1)
                                   .arg(rcfg.v3MemoryBudgetBytes
                                            / (1024ull * 1024ull))
                                   .arg(st.budgetWarn
                                            ? QStringLiteral(" WARN")
                                            : QString())
                             : QStringLiteral("admits %1 · ttl-evict %2 · "
                                              "cap-evict %3")
                                   .arg(st.admitted)
                                   .arg(st.evictedTtl)
                                   .arg(st.evictedCap);
                for (evision::ReIdObjectsView* rv : videoCtx->reidViews)
                    if (rv) {
                        rv->setGalleryInfo(mig, line1, line2);
                        rv->setObjects(gal);
                    }
            }
            videoCtx->yoloBoxes = p.objects.size();
            // The YOLO branch of the per-frame trace. All stamps
            // come from the worker; a reused prediction keeps only the
            // end-to-end flow (no compute happened for that frame — the
            // stage stamps were zeroed by the consumer).
            if (videoCtx->trace) {
                auto& tn = videoCtx->traceNodes;
                auto span = [videoCtx, &p](evision::TraceNodeId node,
                                           evision::SpanKind kind, qint64 from,
                                           qint64 to) {
                    if (from <= 0 || to <= from)
                        return;
                    evision::TraceSpan s;
                    s.busSequence = p.busSequence;
                    s.sourceSequence = p.frameSequence;
                    s.node = node;
                    s.kind = kind;
                    s.startMs = from;
                    s.endMs = to;
                    s.reused = p.reusedContent;
                    videoCtx->trace->record(s);
                };
                using evision::SpanKind;
                span(tn.yoloQueue, SpanKind::Queue, p.publishedMs,
                     p.inferenceStartMs);
                span(tn.detect, SpanKind::Process, p.inferenceStartMs,
                     p.inferenceEndMs);
                span(tn.tracking, SpanKind::Process, p.trackingStartMs,
                     p.trackingEndMs);
                span(tn.reid, SpanKind::Process, p.reidStartMs, p.reidEndMs);
                // `latencyMs` is measured from the capture stamp, so the
                // flow start is exact even for a reused prediction (whose
                // copied timestampMs belongs to the old frame).
                span(tn.yoloFlow, SpanKind::Flow,
                     p.readyMs
                         - static_cast<qint64>(std::llround(p.latencyMs)),
                     p.readyMs);
            }
            // Content dedupe: a reused prediction is the
            // same pixels answered without model time — the overlay stamp
            // above is its whole point, so it adds no latency sample (it
            // would only duplicate one value 30x/s and skew the charts).
            if (!p.reusedContent) {
                videoCtx->yoloLatencyMs.push_back(p.latencyMs);
                videoCtx->yoloInferenceMs.push_back(p.inferenceMs);
                videoCtx->yoloTrackingMs.push_back(p.trackingMs);
                // Profile stages: the same numbers the
                // 5 s line prints, now kept as percentiles too. The prefix
                // is the backend that actually loaded.
                if (videoCtx->latency) {
                    if (p.queueMs > 0.0)
                        videoCtx->latency->record(
                            stage + QStringLiteral(" -> bus queue"), p.queueMs);
                    videoCtx->latency->record(
                        stage + QStringLiteral(" -> inference"), p.inferenceMs);
                    // M4: ByteTrack cost, the same worker clock as inference.
                    if (p.trackingMs > 0.0)
                        videoCtx->latency->record(
                            stage + QStringLiteral(" -> tracking"), p.trackingMs);
                    // M5: the ReID stage, split into the CPU resize and
                    // the HTP forward pass — a frame may run up to
                    // two embeddings, so these are per-embedding means.
                    if (p.reidEmbeds > 0) {
                        videoCtx->latency->record(
                            stage + QStringLiteral(" -> reid"), p.reidMs);
                        videoCtx->latency->record(
                            stage + QStringLiteral(" -> reid prep"),
                            p.reidPrepMs / p.reidEmbeds);
                        videoCtx->latency->record(
                            stage + QStringLiteral(" -> reid embed"),
                            p.reidEmbedInferMs / p.reidEmbeds);
                    }
                    videoCtx->latency->record(
                        stage + QStringLiteral(" -> capture -> result"),
                        p.latencyMs);
                }
            }
            videoCtx->yoloReadyMs = now;
            videoCtx->yoloReadyBusSeq = p.busSequence;
        });
}

// stopYolo() retires the QNN consumer on a throwaway thread, so this
// counts teardowns still in flight. A toggle-on while one is running must
// not open a second HTP session (QNN_DEVICE_ERROR_INVALID_CONFIG).
static std::atomic<int> g_yoloTeardowns{0};
// --yolo-toggle-test: drive the Models toggle OFF/ON and the backend switch
// from the command line (a verification run cannot click the Models row).
static bool g_yoloToggleTest = false;

static bool startYolo(DemoVideoCtx* videoCtx, const QString& model,
                      const QString& backend, float conf, int threads,
                      const QString& qnnRoot)
{
    if (videoCtx->yolo)
        return true;
    if (g_yoloTeardowns.load() > 0) {
        postError(videoCtx, QStringLiteral(
            "YOLO: previous model is still being released, retry in a second"));
        return false;
    }
    if (!videoCtx->bridge) {
        postError(videoCtx, QStringLiteral("YOLO: frame bus is not ready"));
        return false;
    }
    if (model.isEmpty() || !QFileInfo::exists(model)) {
        reportModelError(videoCtx, QStringLiteral("YOLO model not found: ")
                                       + model);
        std::fprintf(stderr, "[YOLO] model not found: %s\n",
                     qPrintable(model));
        return false;
    }
    const bool wantNpu =
        backend.compare(QStringLiteral("cpu"), Qt::CaseInsensitive) != 0;

    // Warm session first: QNN cannot create a second
    // device in one process, so a parked consumer of the same backend and
    // model is resumed; a cold start happens only on the very first load.
    // Compare canonical paths: "./models/x.onnx" and the absolute path are
    // the same file, and a false mismatch forces the illegal cold start.
    evision::YoloFrameConsumer*& parked =
        wantNpu ? videoCtx->yoloCacheNpu : videoCtx->yoloCacheCpu;
    const QString modelAbs = QFileInfo(model).absoluteFilePath();
    std::fprintf(stderr,
                 "[YOLO] start: backend=%s model=%s parked=%s\n",
                 wantNpu ? "npu" : "cpu", qPrintable(modelAbs),
                 parked ? qPrintable(QFileInfo(parked->modelPath())
                                         .absoluteFilePath())
                        : "none");
    if (parked != nullptr
        && QFileInfo(parked->modelPath()).absoluteFilePath() == modelAbs) {
        auto* cached = parked;
        QString err;
        if (cached->resume(&err)) {
            parked = nullptr;
            videoCtx->yolo = cached;
            videoCtx->yoloWanted = true;
            videoCtx->yoloNpuPresent = cached->npuActive();
            const QString stage = videoCtx->yoloNpuPresent
                                      ? QStringLiteral("YOLOv8-NPU")
                                      : QStringLiteral("YOLOv8-CPU");
            videoCtx->yoloStage = stage;
            // The model is running again: the selective picker may show
            // its reticle.
            refreshVideoPointers(videoCtx);
            videoCtx->yoloReported = 0;
            videoCtx->yoloReusedReported = 0;
            videoCtx->yoloLatencyMs.clear();
            videoCtx->yoloInferenceMs.clear();
            videoCtx->yoloTrackingMs.clear();
            videoCtx->yoloClock.start();
            applyTrackingSettings(videoCtx);   // M4: live knobs on resume
            applyModelToggles(videoCtx);       // M5.2: stages on resume
            postInfo(videoCtx, QStringLiteral("%1 consumer resumed "
                                              "(warm session)").arg(stage));
            std::fprintf(stderr, "[YOLO] resumed %s\n", qPrintable(stage));
            return true;
        }
        // Freeing it would also free the process-wide QNN device, and a
        // re-created device fails (QNN_DEVICE_ERROR_INVALID_CONFIG): keep
        // the parked session for a later retry instead of a cold start.
        reportModelError(videoCtx, QStringLiteral("YOLO: resume failed: ")
                                      + err);
        return false;
    }

    auto* yolo = new evision::YoloFrameConsumer(qApp);
    evision::inference::YoloConfig ycfg;
    if (conf > 0.f)
        ycfg.confidence = conf;
    if (threads > 0)
        ycfg.threads = threads;
    // M3 prefers the NPU: the QNN/HTP backend is the one that runs the
    // model at production latency. When it cannot load, startYolo falls
    // back to the CPU EP (below) and reports the NPU fault — detection
    // stays alive; the Models Backend combo / --yolo-backend cpu select
    // the reserve explicitly without even probing the NPU.
    if (wantNpu) {
        ycfg.backend = evision::inference::YoloConfig::Backend::Npu;
        ycfg.qnnRoot =
            (qnnRoot.isEmpty() ? defaultQnnRoot() : qnnRoot).toStdString();
    }
    QString err;
    bool started = yolo->start(videoCtx->bridge->bus(), model, ycfg, &err);
    if (!started && wantNpu) {
        // The NPU refused to load (DSP wedged, HTP missing). Detection is
        // the primary function: fall back to the CPU reserve instead of
        // leaving the pipeline dead — no manual backend switch, no reboot.
        // The NPU fault is reported in the Log, the effective backend is
        // persisted so the next launch goes straight to CPU.
        std::fprintf(stderr, "[YOLO] load failed: %s\n", qPrintable(err));
        delete yolo;
        const QString npuErr = err;
        yolo = new evision::YoloFrameConsumer(qApp);
        evision::inference::YoloConfig ccfg;   // CPU EP, same knobs
        if (conf > 0.f)
            ccfg.confidence = conf;
        if (threads > 0)
            ccfg.threads = threads;
        started = yolo->start(videoCtx->bridge->bus(), model, ccfg, &err);
        if (started) {
            postError(videoCtx, QStringLiteral(
                "YOLO: NPU unavailable (%1); running on the CPU reserve")
                .arg(npuErr));
            QSettings fallbackQs(QStringLiteral("EdgeVision"),
                                 QStringLiteral("evision_demo"));
            fallbackQs.setValue(QStringLiteral("models/backend"),
                                QStringLiteral("CPU (reserve)"));
            // The reserve was picked automatically, not by the user: boot
            // must retry the NPU (Re-ID is NPU-only), so keep the choice
            // marked as non-explicit.
            fallbackQs.setValue(QStringLiteral("models/backendExplicit"),
                                false);
            for (evision::ModelsView* mv : videoCtx->modelsViews)
                if (mv)
                    mv->setBackend(QStringLiteral("CPU (reserve)"));
        }
    }
    if (!started) {
        reportModelError(videoCtx, QStringLiteral("YOLO model failed: ")
                                      + err);
        std::fprintf(stderr, "[YOLO] load failed: %s\n", qPrintable(err));
        delete yolo;
        return false;
    }
    videoCtx->yolo = yolo;
    videoCtx->yoloWanted = true;
    videoCtx->yoloNpuPresent = yolo->npuActive();
    if (videoCtx->yoloNpuPresent) {
        // The saved Backend follows what actually runs: a stale
        // "CPU (reserve)" (mirrored by an old Models window or written by
        // an earlier fallback) must not turn the next toggle-on into a
        // CPU start while the HTP is healthy.
        QSettings(QStringLiteral("EdgeVision"),
                  QStringLiteral("evision_demo"))
            .setValue(QStringLiteral("models/backend"),
                      QStringLiteral("Qualcomm HTP (QNN)"));
    }
    // Stage names follow the backend that actually loaded, so the
    // Profiling dropdown lists exactly what ran.
    const QString stage = videoCtx->yoloNpuPresent
                              ? QStringLiteral("YOLOv8-NPU")
                              : QStringLiteral("YOLOv8-CPU");
    videoCtx->yoloStage = stage;
    // A running model makes the selective picker possible again.
    refreshVideoPointers(videoCtx);
    installYoloPredictionHandler(videoCtx, stage);
    videoCtx->yoloReported = 0;
    videoCtx->yoloReusedReported = 0;
    videoCtx->yoloLatencyMs.clear();
    videoCtx->yoloInferenceMs.clear();
    videoCtx->yoloTrackingMs.clear();
    videoCtx->yoloClock.start();
    applyTrackingSettings(videoCtx);   // M4: settings win over the defaults
    applyModelToggles(videoCtx);       // M5.2: tracking/ReID stages on start
    const auto& c = yolo->config();
    const QString backendLine = yolo->backendDescription();
    postInfo(videoCtx,
             QStringLiteral("YOLO consumer: %1, %2x%2, conf %3, %4")
                 .arg(QFileInfo(model).fileName())
                 .arg(c.inputSize)
                 .arg(c.confidence, 0, 'f', 2)
                 .arg(backendLine));
    std::fprintf(stderr, "[YOLO] loaded %s input=%d conf=%.2f backend=%s\n",
                 qPrintable(model), c.inputSize, c.confidence,
                 qPrintable(backendLine));
    return true;
}

// Toggle-on / backend switch right after an OFF: the old subscription is
// still being parked on a worker thread, so a direct start would trip the
// teardown guard. Poll at 100 ms (5 s cap) and give up if the row was
// switched OFF again while we waited.
static void startYoloWhenIdle(DemoVideoCtx* videoCtx, const QString& model,
                              const QString& backend, float conf, int threads,
                              const QString& qnnRoot, int attempt = 0)
{
    if (videoCtx->yolo || !videoCtx->yoloWanted)
        return;
    if (g_yoloTeardowns.load() == 0) {
        startYolo(videoCtx, model, backend, conf, threads, qnnRoot);
        return;
    }
    if (attempt >= 50) {
        reportModelError(videoCtx, QStringLiteral(
            "YOLO: previous session did not release, start cancelled"));
        return;
    }
    QTimer::singleShot(100, qApp,
                       [videoCtx, model, backend, conf, threads, qnnRoot,
                        attempt] {
                           startYoloWhenIdle(videoCtx, model, backend, conf,
                                             threads, qnnRoot, attempt + 1);
                       });
}

static void stopYolo(DemoVideoCtx* videoCtx)
{
    if (!videoCtx->yolo)
        return;
    auto* consumer = videoCtx->yolo;
    const QString stage = videoCtx->yoloStage;
    const bool npu = consumer->npuActive();
    videoCtx->yolo = nullptr;
    videoCtx->yoloWanted = false;
    videoCtx->yoloStage.clear();
    // No classifier = no boxes = nothing to aim at: the plain arrow
    // comes back even if the selective chip stays on.
    refreshVideoPointers(videoCtx);
    videoCtx->yoloNpuPresent = false;
    videoCtx->yoloReported = 0;
    clearYoloArtifacts(videoCtx);
    postInfo(videoCtx, QStringLiteral("%1 consumer pausing…").arg(stage));
    // pause() waits for the bus worker to go idle; off the GUI thread
    // so a wedged driver cannot freeze the window again. The detector (and
    // its HTP session) stays alive for the next toggle-on — QNN refuses a
    // second device in the same process.
    g_yoloTeardowns.fetch_add(1);
    std::thread([consumer, videoCtx, npu] {
        consumer->pause();
        if (QCoreApplication::instance() != nullptr)
            QMetaObject::invokeMethod(qApp, [consumer, videoCtx, npu] {
                evision::YoloFrameConsumer*& slot =
                    npu ? videoCtx->yoloCacheNpu : videoCtx->yoloCacheCpu;
                if (slot != nullptr) {
                    slot->stop();
                    delete slot;
                }
                slot = consumer;
                g_yoloTeardowns.fetch_sub(1);
                std::fprintf(stderr, "[YOLO] parked (%s) model=%s npu=%d\n",
                             npu ? "NPU" : "CPU",
                             qPrintable(consumer->modelPath()),
                             consumer->npuActive() ? 1 : 0);
                evision::inference::diag::appendLaunchLog(
                    "[YOLO] parked slot=" + std::string(npu ? "NPU" : "CPU")
                    + " model=" + consumer->modelPath().toStdString());
            }, Qt::QueuedConnection);
        else
            g_yoloTeardowns.fetch_sub(1);
    }).detach();
}
#endif

// The Profiling window's dropdown order: the frame
// path in travel order, then the YOLO compute stages of whichever
// backend loaded. Stages the monitor has not recorded yet do not show;
// unknown future producers are appended after these automatically.
static QStringList profilingStageOrder()
{
    return {
        QStringLiteral("hw -> dequeue"),
        QStringLiteral("dequeue -> convert"),
        QStringLiteral("convert -> grab"),
        QStringLiteral("grab -> publish"),
        QStringLiteral("publish -> deliver"),
        QStringLiteral("deliver -> paint"),
        QStringLiteral("hw -> paint"),
        QStringLiteral("capture -> show"),
        QStringLiteral("YOLOv8-NPU -> bus queue"),
        QStringLiteral("YOLOv8-NPU -> inference"),
        QStringLiteral("YOLOv8-NPU -> tracking"),
        QStringLiteral("YOLOv8-NPU -> capture -> result"),
        QStringLiteral("YOLOv8-NPU -> result -> paint"),
        QStringLiteral("YOLOv8-CPU -> bus queue"),
        QStringLiteral("YOLOv8-CPU -> inference"),
        QStringLiteral("YOLOv8-CPU -> tracking"),
        QStringLiteral("YOLOv8-CPU -> capture -> result"),
        QStringLiteral("YOLOv8-CPU -> result -> paint"),
    };
}

// The workspace desk — the ONLY UI mode of the demo (the legacy dock
// console was retired; no old interface implementations remain). A
// headered main window with the
// registry types over the grid; the ☰ menu adds windows; all
// concrete wiring (registry factories, stream gates, toolbar
// behaviors, snapshot save) lives in THIS file, the library stays
// neutral (framework/demo split).
void runWsPreview(const QString& shotPath, bool startFrozen,
                 const QString& deskFile, bool deskExplicit,
                 const QString& menuShotPath,
                 const QString& settingsShotPath, const QString& sourceShotPath,
                 const QString& sourcePageArg,
                 const QString& sourceActionArg,
                 const QString& sourceModeArg,
                 const QString& errorShotPath,
                 const QString& camShotPath,
                 const QString& npuShotPath,
                 const QString& modelsShotPath,
                 const QString& objectsShotPath,
                 const QString& reidShotPath,
                 const QString& profShotPath,
                 const QString& traceShotPath,
                 const QString& cameraDevice, int cameraW, int cameraH,
                 const QString& videoFile, const QString& imageFile,
                 const QString& ipCameraUrl, const QString& ipCreds,
                 bool ipInsecure, bool ipStart, bool csiStart, bool videoLoop,
                 int csiBits, const QString& csiSizeArg, int benchSecs,
                 bool metricsEcho, int exitAfterMs, bool snapShot,
                 const QString& switchTestArg,
                 const QString& yoloModel, float yoloConf, int yoloThreads,
                 const QString& yoloBackend, const QString& yoloQnnRoot,
                 const QString& reidModel,
                 const QString& statusShotPath,
                 const QString& broadcastArg, int broadcastFps)
{
    // A SYNTHETIC run is any self-driving acceptance mode (a --*-shot
    // grab, the ⊞ snapshot check, the switch/exit/bench repros, the YOLO
    // toggle test): the user is not sitting at the desk, so it must NOT
    // touch the real desk file (dead duplicate windows
    // accumulated — each shot run restored the saved desk, appended its
    // own window and wrote the file back). --desk-file is an explicit
    // override for runs that really want a prepared desk.
    const bool syntheticRun =
        !shotPath.isEmpty() || !menuShotPath.isEmpty()
        || !settingsShotPath.isEmpty() || !sourceShotPath.isEmpty()
        || !errorShotPath.isEmpty() || !camShotPath.isEmpty()
        || !npuShotPath.isEmpty() || !modelsShotPath.isEmpty()
        || !objectsShotPath.isEmpty() || !reidShotPath.isEmpty()
        || !profShotPath.isEmpty() || !traceShotPath.isEmpty()
        || !statusShotPath.isEmpty() || snapShot
        || !switchTestArg.isEmpty() || benchSecs > 0 || exitAfterMs > 0
        || g_yoloToggleTest;

    auto* reg = new evision::WindowRegistry;

    // Video window: the classification-capture primitive (YOLOv8 seam).
    // A source is any FrameSource (V4L2 camera, file, picture, network);
    // without one the view renders NO SIGNAL. VideoView and the console
    // stay as-is. No cursor set on the content: in bodyless mode the
    // frame owns the whole body for the mouse (content goes
    // WA_TransparentForMouseEvents), so a cursor set on the content
    // would fight the frame's ring cursors. The demo video context is
    // heap-allocated with the app: the ☰ add-menu and the lockChanged
    // handler outlive runWsPreview, and the registered factory must keep
    // the capture source alive.
    auto* videoCtx = new DemoVideoCtx;
    g_videoCtx = videoCtx;        // Errors console target for qWarning+
    videoCtx->loop = videoLoop;   // --video-loop: tick the seek-row box
    videoCtx->views = new QList<evision::VideoView*>;
    videoCtx->toolbars = new QList<evision::VideoToolbar*>;
    // Live camera (--camera): get the first live image from the CSI-2
    // camera into the existing GUI. The V4L2 path is
    // the reference project's proven one; if it cannot open, the reason
    // is printed (a CSI-2 failure is diagnosed as hardware-OK vs
    // camera-unplugged) and NO source is installed — the windows render
    // NO SIGNAL rather than any synthetic picture. Without --camera the
    // device saved by the Settings window is used, so the choice
    // survives restarts.
    QSettings bootSettings(QStringLiteral("EdgeVision"),
                           QStringLiteral("evision_demo"));
    // Loop playback is remembered: a real click on the box persisted
    // "video/loop". --video-loop can only ADD to it (CLI priority).
    videoCtx->loop =
        videoCtx->loop
        || bootSettings.value(QStringLiteral("video/loop"), false).toBool();
    // Remembered file leaves: the switcher list
    // survives a restart; the active file is still ctx->cam.
    videoCtx->videoFiles =
        bootSettings.value(QStringLiteral("source/videoFiles")).toStringList();
    videoCtx->imageFiles =
        bootSettings.value(QStringLiteral("source/imageFiles")).toStringList();
    // the last ACTIVE input reopens on start. Values: video |
    // picture | camera | ip | social. An explicit CLI source flag always
    // wins over the remembered one.
    const QString activeKind =
        bootSettings.value(QStringLiteral("source/activeType")).toString();
    const QString activeKey =
        bootSettings.value(QStringLiteral("source/activeKey")).toString();
    // Registered IP cameras (IP page): typed RTSP URLs / ONVIF endpoints.
    videoCtx->ipCameras =
        bootSettings.value(QStringLiteral("source/ipCameras")).toStringList();
    // Online -> Social history: canonical live web links and their
    // optional custom names.
#ifdef EVISION_HAS_SOCIAL
    videoCtx->socialUrls = bootSettings.value(
        QStringLiteral("source/socialUrls")).toStringList();
    {
        const QVariantMap names = bootSettings.value(
            QStringLiteral("source/socialNames")).toMap();
        for (auto it = names.cbegin(); it != names.cend(); ++it)
            videoCtx->socialNames.insert(it.key(), it.value().toString());
    }
#endif
    // --ip-camera URL: seed one camera exactly like an Apply on the IP
    // page (verification runs cannot type into the page and click).
    if (!ipCameraUrl.isEmpty() && !videoCtx->ipCameras.contains(ipCameraUrl)) {
        videoCtx->ipCameras.prepend(ipCameraUrl);
        while (videoCtx->ipCameras.size() > 12)
            videoCtx->ipCameras.removeLast();
        bootSettings.setValue(QStringLiteral("source/ipCameras"),
                              videoCtx->ipCameras);
    }
    // --ip-creds user:pass / --ip-insecure: persist the access info for
    // the seeded camera through the SAME per-camera store the access
    // window writes, so a verification run also proves "no re-typing".
    if (!ipCameraUrl.isEmpty() && !ipCreds.isEmpty()) {
        CameraCreds c = loadCameraCreds(ipCameraUrl);
        const int at = ipCreds.indexOf(QLatin1Char(':'));
        c.user = at >= 0 ? ipCreds.left(at) : ipCreds;
        c.password = at >= 0 ? ipCreds.mid(at + 1) : QString();
        if (ipInsecure)
            c.selfSigned = true;
        saveCameraCreds(ipCameraUrl, c);
    } else if (!ipCameraUrl.isEmpty() && ipInsecure) {
        CameraCreds c = loadCameraCreds(ipCameraUrl);
        c.selfSigned = true;
        saveCameraCreds(ipCameraUrl, c);
    }
    // Desk state FIRST: the CONFIG
    // gate must be known BEFORE any source opens. Reading the desk after
    // the boot sources had opened left a window where the decoder played
    // (the acceptance grab parked at 0:03, not 0:00 — a slow NPU probe
    // widens it to seconds). The SAME load used to live below; it is
    // hoisted so every open below parks at once.
    const evision::SavedDesk saved = evision::DeskLayoutStore::load(deskFile);
    // The saved desk belongs to the user: a synthetic run neither restores
    // it (its windows would collide with the seeded shot windows) nor saves
    // it back. An explicit --desk-file is the deliberate exception.
    const bool useSavedDesk = saved.valid && (!syntheticRun || deskExplicit);
    const bool startLocked = useSavedDesk ? saved.locked : startFrozen;
    videoCtx->deskLocked = startLocked;
    // Park an OFFLINE source opened at boot when the desk is CONFIG.
    // Unconditional on purpose: open() only REQUESTED playback — the
    // worker reports Playing later — so a state check misses. The
    // per-source watcher covers a late transition too.
    auto parkBootFile =
        [videoCtx, startLocked](
            const std::shared_ptr<evision::VideoFileFrameSource>& vf) {
            if (!startLocked) {
                vf->pause();
                videoCtx->fileGatePaused = true;
            }
        };
    evision::V4l2FrameSource::Config camCfg;
    camCfg.device = cameraDevice.isEmpty()
                        ? bootSettings.value(QStringLiteral("video/device")).toString()
                        : cameraDevice;
    if (cameraDevice.isEmpty() && !camCfg.device.isEmpty()) {
        camCfg.media = bootSettings.value(QStringLiteral("video/media"),
                                          camCfg.media).toString();
        camCfg.width = bootSettings.value(QStringLiteral("video/width"),
                                          camCfg.width).toInt();
        camCfg.height = bootSettings.value(QStringLiteral("video/height"),
                                           camCfg.height).toInt();
        // 0 keeps AUTO: open() reads the depth from the sensor's pad, so
        // the Q6A lands on RAW10 without a hardcoded override.
        camCfg.bits = bootSettings.value(QStringLiteral("video/bits"), 0).toInt();
        // Migration from the pre-bits key (bool). "true" meant the packed
        // 10-bit route; "false" meant "not RAW10", which today is AUTO —
        // the sensor decides (imx219: 10), not a hardcoded 8.
        if (!bootSettings.contains(QStringLiteral("video/bits"))
            && bootSettings.contains(QStringLiteral("video/raw10"))
            && bootSettings.value(QStringLiteral("video/raw10")).toBool()) {
            camCfg.bits = 10;
        }
        camCfg.buffers = bootSettings.value(QStringLiteral("video/buffers"),
                                            camCfg.buffers).toInt();
        const int kind = bootSettings.value(QStringLiteral("video/kind"), 0).toInt();
        camCfg.kind = kind == 1 ? evision::V4l2FrameSource::Config::Kind::Csi2
                    : kind == 2 ? evision::V4l2FrameSource::Config::Kind::Usb
                                : evision::V4l2FrameSource::Config::Kind::Auto;
        const int format = bootSettings.value(QStringLiteral("video/format"), 0).toInt();
        camCfg.format = format == 1 ? evision::V4l2FrameSource::Config::Format::Yuyv
                      : format == 2 ? evision::V4l2FrameSource::Config::Format::Mjpeg
                                    : evision::V4l2FrameSource::Config::Format::Auto;
        // Frame rate chosen in the Input Source combo (0 = driver default).
        camCfg.fps = bootSettings.value(QStringLiteral("video/fps"), 0).toInt();
        // Both Bayer routes are first-class: boot must
        // honour the row's saved pick, or the combo would show SRGGB8
        // while the stream silently ran the 10-bit default.
        if (camCfg.kind == evision::V4l2FrameSource::Config::Kind::Csi2) {
            const QString token =
                bootSettings.value(QStringLiteral("source/csiMode/%1")
                                       .arg(camCfg.device)).toString();
            evision::V4l2FrameSource::Config modeCfg;
            if (!token.isEmpty()
                && evision::V4l2FrameSource::modeToConfig(token, &modeCfg)
                && modeCfg.bits > 0) {
                camCfg.width = modeCfg.width;
                camCfg.height = modeCfg.height;
                camCfg.bits = modeCfg.bits;
            }
        }
    }
    // The panel's Mirror toggle persists across restarts (the VM's HP
    // module needs it every session).
    camCfg.mirror = bootSettings.value(QStringLiteral("video/mirror"), false).toBool();
    if (cameraW >= 160 && cameraH >= 120) {
        camCfg.width = cameraW;
        camCfg.height = cameraH;
    }
    // --csi-start PINS the source: the saved Settings device must not be
    // opened first — its fd would hold the sensor while the CSI block
    // re-opens it (bench runs saw stale 1640x1232@10 frames after a
    // failed open). A remembered FILE / IP / web source parks the
    // saved camera too — grabbing the sensor fd for a source that is
    // about to be replaced is exactly the stale-mode trap.
    const bool lastIsCamera = activeKind.isEmpty()
                              || activeKind == QLatin1String("camera");
    if (!csiStart && !camCfg.device.isEmpty()
        && (!cameraDevice.isEmpty() || lastIsCamera)) {
        auto v4l2 = std::make_shared<evision::V4l2FrameSource>(camCfg);
        if (v4l2->open(QString())) {
            // Restore the UVC controls the user set last time (QSettings
            // "camera/<V4L2 cid>"): the device may power-cycle between runs.
            if (camCfg.kind != evision::V4l2FrameSource::Config::Kind::Csi2) {
                QSettings camStore(QStringLiteral("EdgeVision"),
                                   QStringLiteral("evision_demo"));
                camStore.beginGroup(QStringLiteral("camera"));
                const QStringList ids = camStore.childKeys();
                for (const QString& key : ids) {
                    bool ok = false;
                    const int id = key.toInt(&ok);
                    if (ok)
                        v4l2->setControl(id, camStore.value(key).toInt());
                }
                camStore.endGroup();
            }
            videoCtx->cam = v4l2;
        } else {
            qWarning("camera %s unavailable: %s",
                     qPrintable(camCfg.device), qPrintable(v4l2->lastError()));
            // No synthetic picture and no silent fallback to an old video:
            // say exactly what failed and leave the views without a source
            // (they render NO SIGNAL). A CSI-2 miss is split into
            // hardware-present vs camera-unplugged — the distinction the
            // bare "media links refused" error could not express.
            if (camCfg.kind != evision::V4l2FrameSource::Config::Kind::Usb) {
                const evision::V4l2FrameSource::CsiHardwareState hw =
                    evision::V4l2FrameSource::csiHardwareState();
                qWarning("CSI-2: %s", qPrintable(hw.details));
            }
            videoCtx->cam.reset();
        }
    } else {
        // No camera configured: there is nothing real to show, so the
        // windows start at NO SIGNAL. A source is chosen in Input Source
        // or with --camera/--video-file/--image-file.
        videoCtx->cam.reset();
    }
    // File inputs (--video-file / --image-file): the SAME sources the
    // Input Source list drives — the flag only skips the two clicks, it
    // does not build a second selection path. The file wins over a
    // camera picked above: an explicit argument is the strongest intent.
    // With no CLI file the remembered one comes back the same way.
    QString bootVideo = videoFile;
    QString bootImage = imageFile;
    if (bootVideo.isEmpty() && bootImage.isEmpty()) {
        if (activeKind == QLatin1String("video"))
            bootVideo = activeKey;
        else if (activeKind == QLatin1String("picture"))
            bootImage = activeKey;
    }
    if (!bootVideo.isEmpty()) {
        auto vf = std::make_shared<evision::VideoFileFrameSource>();
        vf->setLoop(videoCtx->loop);
        if (vf->open(bootVideo)) {
            videoCtx->cam = vf;
            watchFileGate(videoCtx, vf);
            parkBootFile(vf);
            // A real session (not a shot/bench run) makes this the
            // remembered "last source" for the next plain start.
            if (!syntheticRun)
                rememberActiveSource(QStringLiteral("video"), bootVideo);
        } else
            qWarning("video file %s unavailable: %s", qPrintable(bootVideo),
                     qPrintable(vf->lastError()));
    } else if (!bootImage.isEmpty()) {
        auto img = std::make_shared<evision::ImageFileFrameSource>();
        if (img->open(bootImage)) {
            videoCtx->cam = img;
            // The still is OFFLINE too: CONFIG parks its synthetic clock.
            img->setActive(startLocked);
            if (!syntheticRun)
                rememberActiveSource(QStringLiteral("picture"), bootImage);
        } else
            qWarning("image file %s unavailable: %s", qPrintable(bootImage),
                     qPrintable(img->lastError()));
    }
    // --ip-start: the list's Start pressed at boot, on the seeded camera.
    // The open is the SAME NetworkStreamFrameSource the Start seam builds;
    // the Input Source window's boot scan marks the IP leaf Streaming.
    // The remembered IP source starts the same way without the flag.
    QString bootIpUrl = ipCameraUrl;
    const bool restoreIp = bootIpUrl.isEmpty()
                           && activeKind == QLatin1String("ip");
    if (restoreIp)
        bootIpUrl = activeKey;   // the leaf the user picked; alias re-resolved
    if ((ipStart || restoreIp) && !bootIpUrl.isEmpty()) {
        // The same resolution the list's Apply takes (openIpCamera): an
        // RTSPS URL whose self-signed certificate the player cannot
        // trust opens the camera's same-host MJPEG sibling instead
        // (the camera by address played, the m54 ONVIF leaf errored).
        QString fallbackWhy;
        const QString sibling = playableSiblingUrl(videoCtx, bootIpUrl,
                                                   &fallbackWhy);
        const QString target = sibling.isEmpty() ? bootIpUrl : sibling;
        CameraCreds creds = loadCameraCreds(target);
        if (creds.user.isEmpty() && target != bootIpUrl)
            creds = loadCameraCredsForHost(bootIpUrl);
        auto net = std::make_shared<evision::NetworkStreamFrameSource>();
        net->setCredentials(creds.user, creds.password);
        net->setAllowSelfSigned(creds.selfSigned);
        if (net->open(target)) {
            videoCtx->cam = net;
            // Tree state parity with openIpCamera: the clicked leaf's
            // alias is what paints it Running while the sibling streams.
            if (target != bootIpUrl)
                videoCtx->ipAlias.insert(bootIpUrl, target);
            videoCtx->verified.insert(bootIpUrl);
            videoCtx->verified.insert(target);
            if (!syntheticRun)
                rememberActiveSource(QStringLiteral("ip"), bootIpUrl);
            if (target != bootIpUrl)
                qInfo("IP camera %s: %s; opened %s",
                      qPrintable(bootIpUrl), qPrintable(fallbackWhy),
                      qPrintable(QUrl(target).toString(QUrl::RemovePassword)));
        } else {
            qWarning("IP camera %s unavailable: %s", qPrintable(target),
                     qPrintable(net->lastError()));
        }
    }
    // --csi-start: the CSI-2 row's Apply pressed at boot on the board's
    // own sensor — the verification aid for the connector,
    // same V4l2FrameSource route the Apply seam opens.
    if (csiStart) {
        QString why;
        const QVector<evision::V4l2FrameSource::CsiDevice> cams =
            evision::V4l2FrameSource::enumerateCsiDevices(&why);
        if (cams.isEmpty()) {
            const evision::V4l2FrameSource::CsiHardwareState hw =
                evision::V4l2FrameSource::csiHardwareState();
            qWarning("CSI-2 camera unavailable: %s (%s)", qPrintable(why),
                     qPrintable(hw.details));
        } else {
            evision::V4l2FrameSource::Config cfg;
            cfg.kind = evision::V4l2FrameSource::Config::Kind::Csi2;
            cfg.device = cams.first().node;
            cfg.media = cams.first().media;
            // Deepest Bayer depth the sensor offers, then its largest
            // size. On the Q6A
            // that is SRGGB10P 3280x2464 — the proven route; 8/12/14 end
            // in EPIPE (EF-06).
            int bestBits = 0;
            QSize best;
            auto consider = [&bestBits, &best](int bits, const QSize& size) {
                if (!size.isValid() || bits <= 0)
                    return;
                const qint64 area = qint64(size.width()) * size.height();
                if (bits > bestBits
                    || (bits == bestBits
                        && area > qint64(best.width()) * best.height())) {
                    bestBits = bits;
                    best = size;
                }
            };
            for (const evision::V4l2FrameSource::FormatInfo& fmt :
                 cams.first().formats) {
                const int bits = evision::V4l2FrameSource::labelBits(
                    evision::V4l2FrameSource::formatLabel(fmt.fourcc));
                for (const QSize& s : fmt.sizes)
                    consider(bits, s);
                for (const evision::V4l2FrameSource::Rate& r : fmt.rates)
                    consider(bits, r.size);
            }
            // --csi-bits/--csi-size pin depth and size for the 8-vs-10-bit
            // latency matrix. Default stays "deepest,
            // largest" — the proven route.
            QSize wantSize = best;
            int wantBits = bestBits;
            if (csiBits > 0) {
                wantBits = csiBits;
                wantSize = QSize();
                for (const evision::V4l2FrameSource::FormatInfo& fmt :
                     cams.first().formats) {
                    if (evision::V4l2FrameSource::labelBits(
                            evision::V4l2FrameSource::formatLabel(fmt.fourcc))
                        != wantBits)
                        continue;
                    auto bigger = [&wantSize](const QSize& s) {
                        if (s.isValid()
                            && qint64(s.width()) * s.height()
                                > qint64(wantSize.width()) * wantSize.height())
                            wantSize = s;
                    };
                    for (const QSize& s : fmt.sizes)
                        bigger(s);
                    for (const evision::V4l2FrameSource::Rate& r : fmt.rates)
                        bigger(r.size);
                }
                if (!wantSize.isValid())
                    wantSize = best;
            }
            if (!csiSizeArg.isEmpty()) {
                const QStringList wh = csiSizeArg.split(QLatin1Char('x'));
                const QSize forced(wh.value(0).toInt(), wh.value(1).toInt());
                if (forced.isValid())
                    wantSize = forced;
            }
            if (wantBits > 0) {
                cfg.width = wantSize.width();
                cfg.height = wantSize.height();
                cfg.bits = wantBits;
            }
            fprintf(stderr, "[BENCH] csi request %dx%d bits=%d\n",
                    cfg.width, cfg.height, cfg.bits);
            // The boot settings may have restored the same node already;
            // its fd would block VIDIOC_S_FMT ("device busy").
            if (videoCtx->cam)
                videoCtx->cam->close();
            auto v4 = std::make_shared<evision::V4l2FrameSource>(cfg);
            if (v4->open(QString())) {
                videoCtx->cam = v4;
                videoCtx->verified.insert(cams.first().node);
            } else {
                // Never leave the CLOSED previous source behind: a view
                // factory would re-open it with its stale config. With no
                // source the views render NO SIGNAL — no synthetic film.
                videoCtx->cam.reset();
                qWarning("CSI-2 camera %s unavailable: %s",
                         qPrintable(cams.first().node),
                         qPrintable(v4->lastError()));
            }
        }
    }
    // MULTI-CONSUMER: the ONE capture point. The source
    // was opened above by whichever boot path won; the bridge NEVER opens
    // it again — that is the "no re-capture" requirement. Every captured
    // frame is copied once into the shared bus; the video windows receive
    // through the GUI subscription (Qt executor, LatestOnly) and the probe
    // through its own bounded queue on its own worker thread.
    videoCtx->bridge = std::make_shared<evision::FrameBusBridge>();
    videoCtx->bridge->setSource(videoCtx->cam);
    // The per-frame trace hub, attached to the ONE publish funnel
    // BEFORE any consumer sees a frame, so every source (V4L2/USB/CSI/file/
    // network/Social) is traced through the same seams. The graph is static
    // — declared once here, rows come from live per-frame data on demand:
    //
    //   pipeline (union)
    //   ├─ source (union): hw->dequeue (Q), dequeue->convert, convert->grab
    //   ├─ bus queue (grab -> bus hand-off -> GUI delivery)
    //   ├─ display (union): paint wait (Q), paint, capture->shown (flow)
    //   └─ yolo (union): bus wait (Q), detect/tracking/reid, flow
    // EVISION_TRACE_OFF=1 is the A/B baseline: every producer hook is
    // null-safe, so with the hub absent the instrument costs literally
    // nothing (the overhead acceptance compares FPS/latency with it off).
    videoCtx->trace = qEnvironmentVariableIsSet("EVISION_TRACE_OFF")
                          ? nullptr
                          : new evision::FrameTraceMonitor;
    if (videoCtx->trace) {
        auto* t = videoCtx->trace;
        auto& n = videoCtx->traceNodes;
        using evision::AggMode;
        using evision::SpanKind;
        const auto root = evision::kInvalidTraceNode;
        n.root = t->addNode(QStringLiteral("pipeline"), root,
                            SpanKind::Process, AggMode::Union);
        n.source = t->addNode(QStringLiteral("source"), n.root,
                              SpanKind::Process, AggMode::Union);
        n.hwDequeue = t->addNode(QStringLiteral("hw -> dequeue"), n.source,
                                 SpanKind::Queue, AggMode::Sample);
        n.dequeueConvert = t->addNode(
            QStringLiteral("dequeue -> convert"), n.source, SpanKind::Process,
            AggMode::Sample);
        n.convertGrab = t->addNode(QStringLiteral("convert -> grab"),
                                   n.source, SpanKind::Process,
                                   AggMode::Sample);
        n.bus = t->addNode(QStringLiteral("bus queue"), n.root,
                           SpanKind::Queue, AggMode::Sample);
        n.display = t->addNode(QStringLiteral("display"), n.root,
                               SpanKind::Process, AggMode::Union);
        n.paintWait = t->addNode(QStringLiteral("paint wait"), n.display,
                                 SpanKind::Queue, AggMode::Sample);
        // The picture layer alone (HUD/text/flush excluded); the whole
        // window render is ~5.9 ms at 1600x1000 on the board.
        n.paint = t->addNode(QStringLiteral("paint"), n.display,
                             SpanKind::Process, AggMode::Sample, 8.0);
        n.displayFlow = t->addNode(QStringLiteral("capture -> shown"),
                                   n.display, SpanKind::Flow, AggMode::Flow,
                                   50.0);
        n.yolo = t->addNode(QStringLiteral("yolo"), n.root,
                            SpanKind::Process, AggMode::Union);
        n.yoloQueue = t->addNode(QStringLiteral("bus queue wait"), n.yolo,
                                 SpanKind::Queue, AggMode::Sample);
        n.detect = t->addNode(QStringLiteral("detect"), n.yolo,
                              SpanKind::Process, AggMode::Sample, 20.0);
        n.tracking = t->addNode(QStringLiteral("tracking"), n.yolo,
                                SpanKind::Process, AggMode::Sample, 5.0);
        n.reid = t->addNode(QStringLiteral("reid"), n.yolo,
                            SpanKind::Process, AggMode::Sample);
        n.yoloFlow = t->addNode(QStringLiteral("capture -> result"), n.yolo,
                                SpanKind::Flow, AggMode::Flow, 100.0);
        videoCtx->bridge->setTraceSink(t);
    }
    videoCtx->probe = new FrameProbe(40);
    {
        evision::core::SubscriptionOptions probeOptions;
        probeOptions.queueDepth = 4;
        probeOptions.policy = evision::core::DropPolicy::DropNewest;
        probeOptions.priority = -10;   // the picture is served first
        videoCtx->probeSub =
            videoCtx->bridge->bus().subscribe(videoCtx->probe, probeOptions);
    }
    videoCtx->probeClock.start();
    // Once every 5 s: the factual multi-consumer line (Log + terminal).
    {
        auto* probeTimer = new QTimer(qApp);
        probeTimer->setInterval(5000);
        QObject::connect(probeTimer, &QTimer::timeout, qApp,
                         [videoCtx, metricsEcho] {
            if (!videoCtx->bridge || !videoCtx->probe)
                return;
            const qint64 elapsed = videoCtx->probeClock.elapsed();
            if (elapsed <= 0)
                return;
            const auto total = videoCtx->probe->frames.load();
            const auto delta = total - videoCtx->probeReportedFrames;
            videoCtx->probeReportedFrames = total;
            const auto probeStats =
                videoCtx->bridge->bus().stats(videoCtx->probeSub);
            const auto guiStats = videoCtx->bridge->guiStats();
            const QString line =
                QStringLiteral("FrameBus: source->bus %1 fps | GUI shown %2, "
                               "dropped %3, queued %4 | probe %5 fps, %6 "
                               "delivered, %7 dropped, %8 ms/frame at %9x%10")
                    .arg(videoCtx->bridge->publishFps(), 0, 'f', 1)
                    .arg(guiStats.delivered)
                    .arg(guiStats.droppedPolicy)
                    .arg(guiStats.queued)
                    .arg(double(delta) * 1000.0 / double(elapsed), 0, 'f', 1)
                    .arg(probeStats.delivered)
                    .arg(probeStats.droppedPolicy)
                    .arg(videoCtx->probe->workMs())
                    .arg(videoCtx->probe->lastW.load())
                    .arg(videoCtx->probe->lastH.load());
            // Normal-operation counters do not belong in the terminal or
            // the Log — a 5 s heartbeat of "everything is fine" only buries
            // real events. Benchmarks ask for it with --metrics-echo; the
            // live numbers move to System Status.
            if (metricsEcho)
                std::fprintf(stderr, "[MULTI] %s\n", qPrintable(line));
            videoCtx->probeClock.restart();
        });
        probeTimer->start();
    }
    // 1 Hz sample of the bus accounting per traced branch — the
    // frame trace derives Dropped from these cumulative-counter deltas.
    // `published` is the bus-wide count (an upper bound for every
    // subscriber); a paused/resumed YOLO subscription restarts its own
    // counters, so a regression clears that branch's history instead of
    // reading as an accounting violation.
    {
        auto* traceTimer = new QTimer(qApp);
        traceTimer->setInterval(1000);
        QObject::connect(traceTimer, &QTimer::timeout, qApp, [videoCtx] {
            if (!videoCtx->trace || !videoCtx->bridge)
                return;
            const qint64 now = evision::FrameTraceMonitor::nowMs();
            const quint64 published = videoCtx->bridge->published();
            auto sample = [videoCtx, now, published](
                              evision::TraceNodeId branch,
                              DemoVideoCtx::TraceSubWatch& watch,
                              const evision::core::SubscriptionStats& st) {
                const quint64 dropped =
                    st.droppedPolicy + st.droppedBusy + st.droppedRate;
                const quint64 filtered = st.filtered;
                if (watch.have
                    && (st.delivered < watch.delivered
                        || dropped < watch.dropped
                        || filtered < watch.filtered)) {
                    videoCtx->trace->clearSubscriber(branch);
                }
                watch.have = true;
                watch.delivered = st.delivered;
                watch.dropped = dropped;
                watch.filtered = filtered;
                evision::SubscriberCounters c;
                c.published = published;
                c.delivered = st.delivered;
                c.filtered = filtered;
                c.dropped = dropped;
                videoCtx->trace->subscriberSample(branch, c, now);
            };
            sample(videoCtx->traceNodes.displayFlow,
                   videoCtx->traceDisplaySub, videoCtx->bridge->guiStats());
#ifdef EVISION_HAS_INFERENCE
            if (videoCtx->yolo && videoCtx->yolo->running())
                sample(videoCtx->traceNodes.yoloFlow, videoCtx->traceYoloSub,
                       videoCtx->yolo->stats());
#endif
        });
        traceTimer->start();
    }

#ifdef EVISION_HAS_INFERENCE
    // M3: YOLO is the FIRST production consumer of the
    // same bus — its own subscription, queue and worker thread, no capture
    // of its own. Enabled EITHER by --yolo-model (CLI) or by the persisted
    // Models toggle (the NPU must be switchable
    // inside the program), so a bare launch finds the default model on
    // disk and the Models row starts/stops the consumer at runtime.
    videoCtx->yoloModelPath =
        yoloModel.isEmpty() ? defaultYoloModelPath()
                            : QFileInfo(yoloModel).absoluteFilePath();
    // M5.1: the OSNet artifact for the ReID stage (loaded when the Re-ID
    // row turns ON; resolved the same way as the detector model).
    videoCtx->reidModelPath =
        reidModel.isEmpty() ? defaultOsnetModelPath()
                            : QFileInfo(reidModel).absoluteFilePath();
    const bool yoloToggleOn =
        bootSettings.value(QStringLiteral("models/objectDetection"), true)
            .toBool();
    if (!g_yoloOff && !videoCtx->yoloModelPath.isEmpty()
        && (!yoloModel.isEmpty() || yoloToggleOn)) {
        videoCtx->yoloWanted = true;
        startYolo(videoCtx, videoCtx->yoloModelPath, yoloBackend, yoloConf,
                  yoloThreads, yoloQnnRoot);
    }
    if (g_yoloToggleTest && !videoCtx->yoloModelPath.isEmpty()) {
        // Reproduce the manual toggle without a mouse —
        // OFF (park), ON (must resume the warm QNN session), switch to CPU,
        // switch back to NPU (must resume, not re-create the device).
        auto testCtx = videoCtx;
        const QString testModel = videoCtx->yoloModelPath;
        auto check = [testCtx](const char* step, bool ok) {
            std::fprintf(stderr, "[TOGGLE] %s: %s\n", step,
                         ok ? "PASS" : "FAIL");
            postInfo(testCtx, QStringLiteral("toggle test: %1 %2")
                                   .arg(QString::fromLatin1(step),
                                        ok ? QStringLiteral("PASS")
                                           : QStringLiteral("FAIL")));
        };
        QTimer::singleShot(4000, qApp, [=] {
            check("initial NPU", testCtx->yolo != nullptr
                                     && testCtx->yoloNpuPresent);
            stopYolo(testCtx);
            QTimer::singleShot(1500, qApp, [=] {
                check("parked", testCtx->yolo == nullptr);
                // pause() must really stop the
                // model, not just hide its output. The parked consumer's
                // processed counter must freeze while it sits idle.
                auto* parkedNpu = testCtx->yoloCacheNpu;
                const quint64 frozen =
                    parkedNpu ? parkedNpu->processed() : ~quint64(0);
                QTimer::singleShot(2500, qApp, [=] {
                    check("pause stops inference",
                          testCtx->yoloCacheNpu != nullptr
                              && testCtx->yoloCacheNpu == parkedNpu
                              && parkedNpu->processed() == frozen);
                    testCtx->yoloWanted = true;
                    startYoloWhenIdle(testCtx, testModel,
                                      QStringLiteral("npu"), 0.f, 0,
                                      QString());
                    QTimer::singleShot(2000, qApp, [=] {
                        check("resume NPU", testCtx->yolo != nullptr
                                                && testCtx->yoloNpuPresent);
                        stopYolo(testCtx);
                        testCtx->yoloWanted = true;
                        startYoloWhenIdle(testCtx, testModel,
                                          QStringLiteral("cpu"), 0.f, 0,
                                          QString());
                        QTimer::singleShot(3000, qApp, [=] {
                            check("switch CPU",
                                  testCtx->yolo != nullptr
                                      && !testCtx->yoloNpuPresent);
                            stopYolo(testCtx);
                            testCtx->yoloWanted = true;
                            startYoloWhenIdle(testCtx, testModel,
                                              QStringLiteral("npu"), 0.f, 0,
                                              QString());
                            QTimer::singleShot(3000, qApp, [=] {
                                check("switch back NPU",
                                      testCtx->yolo != nullptr
                                          && testCtx->yoloNpuPresent);
                                std::fprintf(stderr, "[TOGGLE] done\n");
                                QCoreApplication::quit();
                            });
                        });
                    });
                });
            });
        });
    }
    // Once every 5 s: the factual line (Log + [YOLO] in the terminal, so
    // a --bench-secs run measures from the shell too). The timer lives for
    // the whole session and no-ops while the consumer is off.
    auto* yoloTimer = new QTimer(qApp);
    yoloTimer->setInterval(5000);
    QObject::connect(yoloTimer, &QTimer::timeout, qApp,
                     [videoCtx, metricsEcho] {
        auto* y = videoCtx->yolo;
        if (!y || !y->running())
            return;
        const qint64 elapsed = videoCtx->yoloClock.elapsed();
        if (elapsed <= 0)
            return;
        const quint64 done = y->processed();
        const quint64 delta = done - videoCtx->yoloReported;
        videoCtx->yoloReported = done;
        const auto st = y->stats();
        const double fps = double(delta) * 1000.0 / double(elapsed);
        const quint64 reuse = y->reused() - videoCtx->yoloReusedReported;
        videoCtx->yoloReusedReported = y->reused();
        const double inferP50 = medianOf(videoCtx->yoloInferenceMs);
        const double latP50 = medianOf(videoCtx->yoloLatencyMs);
        const double trackP50 = medianOf(videoCtx->yoloTrackingMs);
        const auto tk = y->trackingStats();
        const double cpu =
            processCpuPercent(videoCtx->yoloCpuTicks, videoCtx->yoloCpuMs);
        const QString line =
            QStringLiteral("YOLO: %1 infer fps | inference p50 %2 ms | "
                           "tracking p50 %3 ms | capture->result p50 %4 ms | "
                           "boxes %5 | tracks %6 (new %7, lost %8, ids %9) | "
                           "%10 delivered, %11 dropped | reused %12 | "
                           "process CPU %13%")
                .arg(fps, 0, 'f', 1)
                .arg(inferP50, 0, 'f', 0)
                .arg(trackP50, 0, 'f', 1)
                .arg(latP50, 0, 'f', 0)
                .arg(videoCtx->yoloBoxes)
                .arg(tk.tracked)
                .arg(tk.tentative)
                .arg(tk.lost)
                .arg(tk.nextId)
                .arg(st.delivered)
                .arg(st.droppedPolicy)
                .arg(reuse)
                .arg(cpu, 0, 'f', 0);
        // Same rule as the FrameBus line — the Log and terminal carry
        // events, not a periodic "all good" heartbeat. The numbers surface
        // in System Status; --metrics-echo keeps them for shell
        // benchmarks.
        if (metricsEcho)
            std::fprintf(stderr, "[YOLO] %s\n", qPrintable(line));
        // The ReID meter, same 5 s cadence: how much of the ReID
        // cost is the CPU resize vs the HTP forward pass, what the
        // gallery holds, and how the fresh decisions split.
        if (metricsEcho && y->reIdEnabled()) {
            const auto rp = y->reIdPerfStats();
            const auto gs = y->reIdGalleryStats();
            const auto rc = y->reIdConfig();
            const quint64 dEmb = rp.embeddings - videoCtx->reidEmbedsReported;
            videoCtx->reidEmbedsReported = rp.embeddings;
            const double embRate = double(dEmb) * 1000.0 / double(elapsed);
            const quint64 n = rp.matched + rp.uncertain + rp.newIds;
            const auto pct = [n](quint64 v) {
                return n > 0 ? 100.0 * double(v) / double(n) : 0.0;
            };
            const auto observed = y->observedObjects();
            int views = 0;
            for (const auto& ob : observed)
                views += ob.prototypes;
            const QString mode =
                rc.galleryMode == evision::inference::GalleryMode::V3
                    ? QStringLiteral("v3")
                    : rc.galleryMode
                              == evision::inference::GalleryMode::MultiImage
                          ? QStringLiteral("mig")
                          : QStringLiteral("ema");
            const QString rline =
                QStringLiteral("REID: %1 | %2 emb/s | prep p50 %3 p95 %4 ms "
                               "| HTP p50 %5 p95 %6 ms | ids %7/%8 views %9 "
                               "| %10 MB%11 | matched %12% unc %13% new %14% "
                               "(n %15) | frames %16")
                    .arg(mode)
                    .arg(embRate, 0, 'f', 1)
                    .arg(rp.prepP50Ms, 0, 'f', 2)
                    .arg(rp.prepP95Ms, 0, 'f', 2)
                    .arg(rp.inferP50Ms, 0, 'f', 2)
                    .arg(rp.inferP95Ms, 0, 'f', 2)
                    .arg(observed.size())
                    .arg(rc.maxObjects)
                    .arg(views)
                    .arg(double(gs.bytes) / (1024.0 * 1024.0), 0, 'f', 1)
                    .arg(gs.budgetWarn ? QStringLiteral(" WARN") : QString())
                    .arg(pct(rp.matched), 0, 'f', 0)
                    .arg(pct(rp.uncertain), 0, 'f', 0)
                    .arg(pct(rp.newIds), 0, 'f', 0)
                    .arg(n)
                    .arg(rp.frames);
            std::fprintf(stderr, "[REID] %s\n", qPrintable(rline));
        }
        videoCtx->yoloLatencyMs.clear();
        videoCtx->yoloInferenceMs.clear();
        videoCtx->yoloTrackingMs.clear();
        videoCtx->yoloClock.restart();
    });
    yoloTimer->start();
#endif

    // The meter exists for the whole session: non-capture frames carry no capture
    // stamp (sequence 0) so they are simply not measured. One object for
    // all video views: sequence de-dupe handles a shared source.
    videoCtx->metrics = new evision::VideoMetrics;
    videoCtx->metrics->setWindowMs(
        bootSettings.value(QStringLiteral("metrics/windowMs"), 1000).toInt());
    QObject::connect(videoCtx->metrics, &evision::VideoMetrics::updated,
                     videoCtx->metrics,
                     [m = videoCtx->metrics, metricsEcho, ctx = videoCtx] {
                         // No terminal/log heartbeat in normal operation;
                         // --metrics-echo is for shell benchmarks, the live
                         // numbers go to System Status.
                         if (!metricsEcho)
                             return;
                         const QString line = m->summary();
                         std::fprintf(stderr, "[METRICS] %s\n",
                                      qPrintable(line));
                         // Same for the per-block breakdown: one line
                         // per measured stage over the last minute, so
                         // the Profiling windows can be checked headless.
                         if (ctx->latency == nullptr)
                             return;
                         const qint64 end = ctx->latency->nowMs();
                         for (const QString& st : ctx->latency->stages()) {
                             const auto c =
                                 ctx->latency->candles(st, 60000, 1, end);
                             if (c.isEmpty() || c.first().count == 0)
                                 continue;
                             std::fprintf(stderr,
                                          "[LAT] %-38s n=%-4d p50=%8.1f "
                                          "p95=%8.1f\n",
                                          qPrintable(st.left(38)),
                                          c.first().count, c.first().p50,
                                          c.first().p95);
                         }
                     });
    // The Profiling window's data: the same frameDisplayed
    // stamps, split into the three measurable segments of the video
    // path. A later NPU/DSP stage records its own name with
    // LatencyProbe — nothing else changes.
    videoCtx->latency = new evision::LatencyMonitor;
    // Join every async demo producer on exit — UNCONDITIONAL (screenshot
    // sessions too): QThread destroyed while running aborts with
    // "QThread: Destroyed while thread is still running".
    QObject::connect(qApp, &QCoreApplication::aboutToQuit, [videoCtx] {
        for (StatusFeed* f : videoCtx->statusFeeds)
            f->stop();
        for (StatusFeed* f : videoCtx->statusFeeds)
            delete f;
        videoCtx->statusFeeds.clear();
#ifdef EVISION_HAS_INFERENCE
        // The YOLO subscriptions are retired while the bus is still alive:
        // stop() waits for the worker to go idle, so the models can be
        // freed. Parked consumers (toggle/backend switches) too.
        auto retire = [](evision::YoloFrameConsumer*& c) {
            if (c != nullptr) {
                c->stop();
                delete c;
                c = nullptr;
                // The parked HTP session must be released at final exit,
                // not left to the process teardown.
                std::fprintf(stderr, "[YOLO] session released\n");
            }
        };
        retire(videoCtx->yolo);
        retire(videoCtx->yoloCacheNpu);
        retire(videoCtx->yoloCacheCpu);
#endif
        // Tear the bus down first: this retires the probe's worker thread
        // and the GUI subscription while the event loop can still drain.
        if (videoCtx->bridge) {
            // Detach the trace sink before it is freed.
            videoCtx->bridge->setTraceSink(nullptr);
            videoCtx->bridge->setSource(nullptr);
            videoCtx->bridge.reset();
        }
        // EVISION_TRACE_ECHO=1 — headless acceptance: one TSV snapshot of
        // the 60 s window to stderr at exit (parity vs the [LAT] lines).
        if (videoCtx->trace && qEnvironmentVariableIsSet("EVISION_TRACE_ECHO")) {
            const auto snap = videoCtx->trace->snapshot(
                60000, evision::FrameTraceMonitor::nowMs());
            std::fprintf(stderr, "[TRACE] rows=%lld frames=%llu issues=%llu\n",
                         static_cast<long long>(snap.rows.size()),
                         static_cast<unsigned long long>(snap.framesInWindow),
                         static_cast<unsigned long long>(snap.validation.total()));
            for (const auto& r : snap.rows) {
                std::fprintf(stderr,
                             "[TRACE] %*s%s p50=%7.1f p95=%7.1f p99=%7.1f "
                             "max=%7.1f n=%-4d fps=%5.1f drop=%llu h=%d\n",
                             r.depth * 2, "", qPrintable(r.label), r.stats.p50,
                             r.stats.p95, r.stats.p99, r.stats.maxV, r.stats.n,
                             r.stats.fps,
                             static_cast<unsigned long long>(r.stats.dropped),
                             r.health);
            }
        }
        // Detach every window content BEFORE the monitor dies: a future
        // compute-module panel must never hold a dangling pointer.
        if (videoCtx->ws)
            videoCtx->ws->setTraceMonitor(nullptr);
        delete videoCtx->trace;
        videoCtx->trace = nullptr;
        // Stop the capture thread while the event loop can still drain
        // (the context is intentionally never deleted).
        if (videoCtx->cam)
            videoCtx->cam->close();
    });
    reg->registerType("video", "Video", [videoCtx](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        auto* v = new evision::VideoView(w);
        // M4: trajectory tails follow the Settings checkbox from the start.
        v->setTrailsOn(trackingTrailsFromSettings());
        // Push mode: the bridge captures and delivers through the bus;
        // the view itself never pulls the source.
        if (videoCtx->bridge)
            videoCtx->bridge->addView(v);
        if (videoCtx->metrics) {
            QObject::connect(v, &evision::VideoView::frameDisplayed,
                             videoCtx->metrics, &evision::VideoMetrics::addFrame);
        }
        if (videoCtx->latency) {
            QObject::connect(v, &evision::VideoView::frameDisplayed, v,
                             [ctx = videoCtx](const evision::Frame& f) {
                if (f.sequence == 0 || f.captureMs <= 0 || f.shownMs <= 0)
                    return;
                if (f.sequence <= ctx->lastLatencySeq)
                    return;   // another window's paint of the same frame
                ctx->lastLatencySeq = f.sequence;
                // The same stamps open the per-frame trace. One
                // record per frame per node — a second window's paint of
                // the same source frame is filtered by the guard above.
                if (ctx->trace) {
                    auto& tn = ctx->traceNodes;
                    auto span = [ctx, &f](evision::TraceNodeId node,
                                          evision::SpanKind kind, qint64 from,
                                          qint64 to) {
                        if (from <= 0 || to <= from)
                            return;
                        evision::TraceSpan s;
                        s.busSequence = f.busSequence;
                        s.sourceSequence = f.sequence;
                        s.node = node;
                        s.kind = kind;
                        s.startMs = from;
                        s.endMs = to;
                        ctx->trace->record(s);
                    };
                    using evision::SpanKind;
                    span(tn.hwDequeue, SpanKind::Queue, f.captureMs,
                         f.dequeuedMs);
                    span(tn.dequeueConvert, SpanKind::Process, f.dequeuedMs,
                         f.convertedMs);
                    span(tn.convertGrab, SpanKind::Process, f.convertedMs,
                         f.grabMs);
                    // One queue span for the whole bus hand-off: grab is
                    // stamped by the source, deliver by the GUI sink.
                    span(tn.bus, SpanKind::Queue, f.grabMs, f.deliveredMs);
                    span(tn.paintWait, SpanKind::Queue, f.deliveredMs,
                         f.shownMs);
                    span(tn.displayFlow, SpanKind::Flow, f.captureMs,
                         f.shownMs);
                }
                // BLOCK BREAKDOWN: every measurable segment of one frame's
                // trip; the Profiling window's
                // stage dropdown lists these in pipeline order.
                auto block = [ctx](const QString& name, qint64 from,
                                   qint64 to) {
                    if (from > 0 && to > from)
                        ctx->latency->record(name, double(to - from));
                };
                block(QStringLiteral("hw -> dequeue"), f.captureMs,
                      f.dequeuedMs);
                block(QStringLiteral("dequeue -> convert"), f.dequeuedMs,
                      f.convertedMs);
                block(QStringLiteral("convert -> grab"), f.convertedMs,
                      f.grabMs);
                block(QStringLiteral("grab -> publish"), f.grabMs,
                      f.publishedMs);
                block(QStringLiteral("publish -> deliver"), f.publishedMs,
                      f.deliveredMs);
                block(QStringLiteral("deliver -> paint"), f.deliveredMs,
                      f.shownMs);
                block(QStringLiteral("hw -> paint"), f.captureMs, f.shownMs);
                // YOLO result -> the first paint that shows its boxes. The
                // stage prefix is the backend that actually loaded.
                if (ctx->yoloReadyMs > 0 && !ctx->yoloStage.isEmpty()
                    && f.busSequence >= ctx->yoloReadyBusSeq) {
                    block(ctx->yoloStage + QStringLiteral(" -> result -> paint"),
                          ctx->yoloReadyMs, f.shownMs);
                    ctx->yoloReadyMs = 0;
                    ctx->yoloReadyBusSeq = 0;
                }
                // The whole-trip metric (the Profiling window's default
                // source). The legacy "capture -> deliver" /
                // "deliver -> show" pair is retired: the block stages
                // above already split the same span.
                ctx->latency->record(QStringLiteral("capture -> show"),
                                     double(f.shownMs - f.captureMs));
            });
        }
        // The picture-layer paint cost of the FIRST window that
        // shows a frame (same one-record-per-frame rule as above, keyed by
        // the bus sequence every window carries).
        if (videoCtx->trace) {
            QObject::connect(
                v, &evision::VideoView::framePainted, v,
                [ctx = videoCtx](const evision::Frame& f, qint64 startMs,
                                 double paintMs) {
                    if (ctx->trace == nullptr || f.busSequence == 0)
                        return;
                    if (f.busSequence <= ctx->lastTracePaintBusSeq)
                        return;   // another window painted it first
                    ctx->lastTracePaintBusSeq = f.busSequence;
                    evision::TraceSpan s;
                    s.busSequence = f.busSequence;
                    s.sourceSequence = f.sequence;
                    s.node = ctx->traceNodes.paint;
                    s.kind = evision::SpanKind::Process;
                    s.startMs = startMs;
                    s.endMs = startMs
                              + static_cast<qint64>(std::llround(paintMs));
                    ctx->trace->record(s);
                });
        }
        return v;
    });

    // LOGS: two read-only consoles — "Errors" (visible, gathers errors
    // from every module, messages compressed to <=128 chars) and "Log"
    // (visible console for Info/Success). Content arrives through the
    // thread-safe ingress postLog()/postNow() (non-blocking, coalesced;
    // safe from any worker thread — no widget internals exposed).
    // Each append lands at row 0 → newest-first.
    // ALIAS (hidden from the menu): the legacy "infolog" id still
    // creates the same Log console so saved desks keep opening.
    // REAL EVENTS ONLY: both consoles open EMPTY and fill from the
    // running system.
    reg->registerType("infolog", "Log", [](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        return new evision::LogView(QStringLiteral("Log"), w);
    }, false);
    // HIDDEN alias (the separate Errors window is
    // retired — the single console filters by level). A saved desk that
    // still names "errlog" opens the same view instead of an empty gap.
    reg->registerType("errlog", "Log", [](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        return new evision::LogView(QStringLiteral("Events Log"), w);
    }, false);

    // THE CONSOLE (Info and Error consoles were near
    // identical — ONE visible type with an extended row surface).
    // REAL EVENTS ONLY: the console opens EMPTY; rows arrive from the
    // running system
    // through the thread-safe ingress postLog()/postNow().
    // Marquee check without GUI automation: EVISION_LOG_MARQUEE=1
    // seeds ONE long italic row and selects it — the endless loop then
    // runs on the 15 ms timer as if the row was clicked.
    reg->registerType("log", "Log", [](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        auto* lv = new evision::LogView(QStringLiteral("Events Log"), w);
        if (qEnvironmentVariableIsSet("EVISION_LOG_MARQUEE")) {
            evision::LogView::RowSpec r;
            r.time = QStringLiteral("00:00:00");
            r.text = QStringLiteral(
                "Marquee check: frame timestamps are producer-owned and "
                "the endless loop must not reset its phase on new rows");
            r.level = evision::LogView::Info;
            r.icon = evision::LogView::IconNone;
            r.italic = true;
            lv->append(r);
            if (auto* table = lv->findChild<QTableWidget*>())
                table->selectRow(0);
        }
        return lv;
    });

    // SYSTEM STATUS: an EMPTY data-agnostic view here — the rows and
    // their sparklines come from StatusFeed (declared once per window in
    // wireFrame) as real samples arrive. No synthetic seeding.
    reg->registerType("sysstatus", "System Status", [](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        return new evision::SystemStatusView(QStringLiteral("System Status"), w);
    });

    // PROFILING: every measurement (frame path + CPU/NPU) opens in one
    // window type, several instances at once. ONE registered type; every
    // instance carries the whole measurement set and picks its source
    // from the header dropdown (the same source picker as the old
    // profiling-NPU window). The framework view is DATA-AGNOSTIC:
    // stage names in, box-and-whisker candles out. The title shows the
    // chosen source name (wireFrame follows stageChanged). The list is
    // live — a block appears as its producer starts recording; the four
    // old window types (Percentiles / Pipeline / YOLOv8-CPU / -NPU) are
    // retired. Hidden from the flat window list — the ☰ menu shows the
    // single "Profiling" row under the Profiling submenu.
    reg->registerType("profiling", "Profiling", [videoCtx](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        return new evision::PercentileChartView(
            QStringLiteral("Profiling"), videoCtx->latency,
            profilingStageOrder(), QStringLiteral("capture -> show"), w);
    }, false);

    // The per-frame trace TREE-TABLE (do not mix latencies of different
    // frames or branches). ONE type,
    // many instances (each with its own sort/collapse/window state);
    // hidden from the flat window list — the ☰ menu offers the row
    // under Profiling. The monitor is shared: every instance paints the
    // same frame ring from its own view state.
    reg->registerType("trace", "Frame trace", [videoCtx](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        return new evision::PipelineTraceView(videoCtx->trace, w);
    }, false);

    // INPUT SOURCE CONTROL: the types must be kept apart — online,
    // offline (video) and synth (from a still) — and named Online, Video,
    // Picture. A SEPARATE desk sub-window.
    // Three types are always visible; the Online subtypes carry the
    // slot captions (NotFound / NotConfigured / NotImplemented); a
    // discovered device becomes an instance only after the user adds
    // it (D-025, D-046). The framework view is data-agnostic — this
    // factory only seeds the demo's representative state mix.
    reg->registerType("source", "Input Source", [](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        auto* sc = new evision::SourceControlView(QStringLiteral("Input Source"), w);
        sc->setSubState(evision::SourceControlView::Csi2,
                        evision::SourceControlView::NotFound,
                        QStringLiteral("not found"));
        sc->setSubState(evision::SourceControlView::Usb,
                        evision::SourceControlView::NotFound,
                        QStringLiteral("No device"));
        sc->setSubState(evision::SourceControlView::Ip,
                        evision::SourceControlView::NotConfigured,
                        QStringLiteral("ONVIF / RTSP"));
        // Video/Picture need NO detail: the state caption on the right
        // already says "No file selected" (the earlier demo passed it as
        // detail too and the row read the same words twice).
        sc->setTypeState(evision::SourceControlView::Video,
                         evision::SourceControlView::NoFile);
        sc->setTypeState(evision::SourceControlView::Picture,
                         evision::SourceControlView::NoFile);
        sc->setSelection(evision::SourceControlView::Online,
                         evision::SourceControlView::Ip);
        return sc;
    });

    // MODELS panel: the model stack as rows with toggles + the backend
    // combo. The Object Detection row IS the runtime NPU switch (the NPU
    // must be switchable from inside the program): toggled(true) starts
    // the
    // YOLO consumer on the resolved default model, toggled(false) stops
    // it, and the backend combo restarts it on the other EP.
    reg->registerType("models", "Models",
                      [videoCtx](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        auto* mv = new evision::ModelsView(w);
        // The column band is CONFIG chrome: seed it
        // from the CURRENT desk state; Workspace::lockChanged keeps it
        // in sync from then on.
        mv->setDeskEditable(videoCtx->ws && !videoCtx->ws->isLocked());
        videoCtx->modelsViews.append(mv);
        QObject::connect(mv, &QObject::destroyed, [videoCtx, mv] {
            videoCtx->modelsViews.removeAll(mv);
        });
#ifdef EVISION_HAS_INFERENCE
        if (videoCtx->yolo) {
            mv->setModelEnabled(evision::ModelsView::ObjectDetection, true);
            mv->setBackend(videoCtx->yoloNpuPresent
                               ? QStringLiteral("Qualcomm HTP (QNN)")
                               : QStringLiteral("CPU (reserve)"));
        }
#endif
        QObject::connect(
            mv, &evision::ModelsView::toggled, mv,
            [videoCtx, mv](int modelId, bool on) {
#ifdef EVISION_HAS_INFERENCE
                using M = evision::ModelsView;
                // M5.2: ByteTrack and Re-ID are STAGES inside the YOLO
                // consumer — their rows flip them live without touching the
                // detector, so Object Detection keeps running. With no
                // consumer the row only persists; the next start applies it
                // (applyModelToggles). A stage OFF stops its work at once.
                if (modelId == M::Tracking) {
                    if (videoCtx->yolo)
                        videoCtx->yolo->setTrackingEnabled(on);
                    postInfo(videoCtx, QStringLiteral("ByteTrack: %1")
                                           .arg(on ? "ON" : "OFF"));
                    return;
                }
                if (modelId == M::PersonReId) {
                    if (!videoCtx->yolo) {
                        if (on)
                            postInfo(videoCtx, QStringLiteral(
                                "Re-ID: loads when Object Detection starts"));
                        return;
                    }
                    if (!on) {
                        // Keep the encoder resident (re-load is ~2 s) but
                        // stop the per-frame embedding work.
                        videoCtx->yolo->setReIdEnabled(false);
                        postInfo(videoCtx, QStringLiteral("Re-ID: OFF"));
                        return;
                    }
                    applyModelToggles(videoCtx);   // load OSNet, then enable
                    return;
                }
                if (modelId != M::ObjectDetection)
                    return;
                if (!on) {
                    stopYolo(videoCtx);
                    return;
                }
                const QString model = videoCtx->yoloModelPath.isEmpty()
                                          ? defaultYoloModelPath()
                                          : videoCtx->yoloModelPath;
                if (model.isEmpty()) {
                    // Nothing to load: keep the toggle honest.
                    mv->setModelEnabled(evision::ModelsView::ObjectDetection,
                                        false);
                    reportModelError(videoCtx, QStringLiteral(
                        "YOLO model not found (models/yolov8n_int8_qdq.onnx)"));
                    return;
                }
                const bool cpu = QSettings(QStringLiteral("EdgeVision"),
                                           QStringLiteral("evision_demo"))
                                     .value(QStringLiteral("models/backend"))
                                     .toString()
                                 == QStringLiteral("CPU (reserve)");
                videoCtx->yoloWanted = true;
                startYoloWhenIdle(videoCtx, model,
                                  cpu ? QStringLiteral("cpu")
                                      : QStringLiteral("npu"),
                                  0.f, 0, QString());
#endif
            });
        QObject::connect(mv, &evision::ModelsView::backendChanged, mv,
                         [videoCtx](const QString& name) {
#ifdef EVISION_HAS_INFERENCE
                // The ORT session is built per consumer: swapping the EP
                // parks the current one and resumes (or cold-starts) the
                // other backend. Deferred — parking is asynchronous.
                // A switch must also RECOVER a failed start: after the NPU
                // refused to load, the Models row stays ON but there is no
                // consumer, and the old early-return turned the Backend
                // choice into a no-op ("CPU does not work either").
                if (!videoCtx->yolo && !videoCtx->yoloWanted)
                    return;
                const QString model = videoCtx->yoloModelPath;
                if (videoCtx->yolo)
                    stopYolo(videoCtx);
                videoCtx->yoloWanted = true;
                startYoloWhenIdle(
                    videoCtx, model,
                    name == QStringLiteral("CPU (reserve)")
                        ? QStringLiteral("cpu") : QStringLiteral("npu"),
                    0.f, 0, QString());
#endif
            });
        return mv;
    });

    // DETECTED OBJECTS: the live table
    // fed by the YOLO consumer; the row click marks the ROI target the
    // video overlays highlight.
    reg->registerType("objects", "Detected Objects",
                      [videoCtx](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        auto* dv = new evision::DetectionsView(w);
        videoCtx->detectionViews.append(dv);
        QObject::connect(dv, &QObject::destroyed, [videoCtx, dv] {
            videoCtx->detectionViews.removeAll(dv);
        });
        QObject::connect(dv, &evision::DetectionsView::targetChanged,
                         dv, [videoCtx](int trackId, int reIdId) {
            // Identity-first fan-out: every video overlay and every table
            // follows the persistent Object ID.
            videoCtx->setTarget(trackId, reIdId);
        });
        return dv;
    });

    // OBSERVED OBJECTS (M5.3): the ReID gallery — one row per persistent
    // Object ID the OSNet stage maintains, distinct from the per-frame
    // Detected Objects table. Fed from the prediction handler snapshots.
    reg->registerType("reidobjects", "Observed Objects",
                      [videoCtx](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        auto* rv = new evision::ReIdObjectsView(w);
        videoCtx->reidViews.append(rv);
        QObject::connect(rv, &QObject::destroyed, [videoCtx, rv] {
            videoCtx->reidViews.removeAll(rv);
        });
        return rv;
    });

    // Per-type model: the video STREAM runs
    // ONLY in the WORKING (FROZEN) desk — online video runs in the frozen
    // desk; in the CONFIG (unfrozen) desk the video is OFF and
    // the close chip sits over a quiet body. wireFrame() and the
    // lockChanged handler toggle VideoView::setStreaming() with the
    // desk lock. What also changes with the desk: live = hand cursor
    // (layout arranging) + close chip on hover; frozen = RETICLE on
    // the video body, the plain arrow on every other frame. The
    // context is heap-allocated at the factory registration above
    // (before the Workspace exists): it must outlive runWsPreview
    // (app.exec() runs in main).

    auto* ws = new evision::Workspace(reg);
    // Connector seam for future compute modules (DSP, ISP, GPU, etc):
    // the monitor is installed ONCE here; every window content that
    // implements TraceAttachable receives it, and windows created later
    // inherit it from the workspace automatically. Null when tracing is
    // off (EVISION_TRACE_OFF) — the seam stays null-safe.
    videoCtx->ws = ws;
    ws->setTraceMonitor(videoCtx->trace);
    // Desk resize policy: changing the main-window size does not need to
    // re-layout sub-windows — that is the user's task. The Workspace
    // simply stretches; the
    // frames keep their geometry. No auto-reflow, no layout.

    // The Demo/Live windows were showcase stubs. They no longer populate
    // the main window on start (they can be left out of the main window):
    // their registry types stay available as
    // the base for real subwindow kinds, but the desk opens clean — the
    // video window is the only start-up content.
    const QString videoId = ws->createWindow("video", QRect(424, 420, 600, 338));
    wireFrame(ws, QStringLiteral("video"), videoId, startFrozen, videoCtx);
    // Shell: the main window is ALWAYS
    // headered — TitleBar with the ONE global Freeze button, then
    // min/max/close (no HeaderlessCluster; the header is the control
    // surface the user checks the stage on). Maximize and the 5 px
    // 8-way edge-resize ring of the main window are wired.
    auto* win = new evision::FramelessWindow;
    win->resize(1560, 842);
    // The desk is authored for 1560x842, but the target is a small Radxa
    // display: never open larger than the available screen area.
    const QScreen* screen = win->screen();
    const QRect avail = screen ? screen->availableGeometry()
                               : QRect(0, 0, 1560, 842);
    // Headless target (no monitor by law; the GUI is remote-only): at
    // boot no remote-desktop client is attached, the
    // virtual monitor does not exist (Xwayland screen 0x0). Re-fit ONCE
    // when the remote client attaches and a real screen geometry appears.
    const bool degenerateScreen =
        !avail.isValid() || avail.width() < 200 || avail.height() < 200;
    // NEVER resize to a degenerate 0x0 (the main window would open with
    // zero height and width, only the header visible):
    // a 0-size screen geometry multiplied the default straight to zero.
    // Without a real screen keep the authored size and let the shell
    // clamp; the refit below corrects it once the desktop appears.
    const QSize deskSize = degenerateScreen
        ? QSize(1560, 842)
        : QSize(qMin(1560, avail.width()), qMin(842, avail.height()));
    win->resize(deskSize);
    if (!degenerateScreen)
        win->move(avail.center() - QPoint(win->width() / 2, win->height() / 2));
    // MenuCluster = the menu button LEADING (first, far LEFT of the bar:
    // three light stripes, which must come first on the left) +
    // State (Freeze) + min/max/close.
    // Title carries the application version in the title font.
    const QString appTitle = QStringLiteral("Edge Vision AI Desktop %1")
                                 .arg(evision::appVersion());
    auto* bar = new evision::TitleBar(
        appTitle,
        static_cast<unsigned>(evision::TitleBar::Btn::MenuCluster), win);
    // Header: the eye mark as the application icon, and the
    // right-side [SoC | max temp | time]
    // cluster before the controls. The bar polls the hardware itself.
    qApp->setWindowIcon(evision::appIcon());
    bar->setSystemStatusVisible(true);
    win->setTitleBar(bar);
    // Frameless window: the visible name is the TitleBar label above,
    // but keep the OS window text in sync too (task bar / alt-tab).
    win->setWindowTitle(appTitle);
    win->setContentWidget(ws);

    // ONE global freeze control in the header. The desk lock mirrors to
    // the button via setDeskLocked ONLY — the main window's move/resize/
    // maximize stay fully active in both states (while Freeze is on, the
    // main window's position and size must NOT be blocked — that is
    // wrong; setUnpinned/legacy must NOT be used here — wantsDrag() must
    // stay true always).
    QObject::connect(bar, &evision::TitleBar::stateToggled, win,
                     [ws](bool unpinned) { ws->setLocked(!unpinned); });
    // ---- Desk persistence: remember the window position and size on
    // close and restore them on open ----
    // `saved` / `useSavedDesk` / `startLocked` were computed at the TOP of
    // this function: the boot sources must be parked before they
    // open. This block restores the desk windows from that SAME load.
    bar->setDeskLocked(startLocked);   // seed the button's initial state
    // The video window must be frozen there and nothing must be playing:
    // a launch on an UNFROZEN desk starts with NOTHING playing. Kept as a
    // BACKSTOP after the early per-open park — harmless when already
    // parked (pause is idempotent), and it still covers any source
    // swapped in between.
    if (!startLocked) {
        // The pause is UNCONDITIONAL — a --video-file launch has
        // just requested playback and the worker has not reported Playing
        // yet, so a state check here always misses.
        if (auto vf = std::dynamic_pointer_cast<
                evision::VideoFileFrameSource>(videoCtx->cam)) {
            vf->pause();
            videoCtx->fileGatePaused = true;
        } else if (auto im = std::dynamic_pointer_cast<
                       evision::ImageFileFrameSource>(videoCtx->cam)) {
            im->setActive(false);
        }
    }
    // NOTE: the saved desk windows are created AFTER win->show() and the
    // main-geometry restore (below) — createWindow clamps into the
    // canvas, and a pre-show canvas still has its default size, which
    // squeezed far-right windows against it (bug:
    // a log saved at x=1210 came back at x≈625).

    // Boot identity row in the Log: the same string the
    // header shows, so a pasted log identifies the exact binary.
    postInfo(videoCtx, QStringLiteral("Edge Vision AI Desktop %1")
                           .arg(evision::appVersion()));

    // Desk-state mirror on the header button (the lock must NOT touch
    // the main window's move/resize/maximize — that's setUnpinned legacy,
    // deliberately NOT used here).
    // VIDEO GATE: the online stream runs ONLY while
    // the desk is FROZEN (WORKING). Unfreezing (CONFIG) stops every
    // video; re-freezing (WORKING) starts them — see wireFrame.
    QObject::connect(ws, &evision::Workspace::lockChanged, bar,
                     [bar, videoCtx](bool locked) {
                         bar->setDeskLocked(locked);
                         // Every play path reads this mirror — the CONFIG
                         // desk plays nothing.
                         videoCtx->deskLocked = locked;
                         // The console header-row collapse button gates
                         // with the desk state (like the video stream
                         // gate): frozen = window actions disabled.
                         for (evision::LogView* lv : videoCtx->logViews)
                             lv->setDeskEditable(!locked);
                         for (evision::SystemStatusView* sv : videoCtx->statusViews)
                             sv->setDeskEditable(!locked);
                         for (evision::ModelsView* mv : videoCtx->modelsViews)
                             mv->setDeskEditable(!locked);
                         // Input Source: the column band is CONFIG-only
                         // (the pointer is the LAST-created window, the
                         // same single-seam the Apply wiring uses).
                         if (videoCtx->sourceView)
                             videoCtx->sourceView->setDeskEditable(!locked);
                         for (evision::VideoView* vv : *videoCtx->views) {
                             vv->setStreaming(locked);
                             // The bottom control band stays visible;
                             // its stream controls enable/disable with
                             // the desk state.
                             if (auto* fr =
                                     qobject_cast<evision::WorkspaceWindow*>(vv->parentWidget()))
                                 if (fr->videoToolbar())
                                     fr->videoToolbar()->setStreamControlsEnabled(locked);
                         }
                         // The seek row follows the DECODER clock, not the
                         // views: closing the gate (CONFIG) must pause the
                         // file too, otherwise the slider keeps running
                         // behind the "STREAM PAUSED" placeholder.
                         // Re-freeze resumes only the pause THIS gate made
                         // — a user Stop/Pause is untouched (its state is
                         // not Playing). The still picture
                         // is parked the same way; the async
                         // Playing race is the per-source watcher's job.
                         applyOfflineGate(videoCtx);
                         // The reticle follows the desk state too: the
                         // blank-cursor policy + XOR cross are armed for
                         // the frozen body only.
                         refreshVideoPointers(videoCtx);
                     });

    // Windows dropdown (the menu redesign): the
    // menu's FIRST job is managing the desk's sub-windows — ADD them to
    // the main window and CLOSE them again, in BOTH desk states (the
    // frame's ×-chip closes directly in CONFIG only — a sub-window may
    // also be closed directly while the main window is not fixed).
    // STRUCTURE: a FLAT list — no section separators (the Window and
    // Interfaces section separators are removed from the main menu),
    // and no header labels either (space economy).
    // The item KIND is carried by a LEADING MARKER: window items keep
    // the CHECKMARK (open state), option items use the SQUARE marker
    // (empty = off, filled = on). Growth path: QMenu subsections
    // (mnu->addMenu) — the menu stays hierarchical by construction
    // (items act like directories or subsections, so a hierarchical menu
    // can be built). Types come
    // from the registry (menu order = sorted typeIds); video gets the
    // full bodyless wiring via wireFrame, new windows cascade
    // top-left. The QMenu opens under the leading menu button
    // (TitleBar::menuButtonAnchor()).
    QObject::connect(bar, &evision::TitleBar::menuRequested, bar,
                     [reg, ws, videoCtx, win, bar, menuShotPath, deskFile] {
        // reg (heap) and videoCtx (heap) BY VALUE: the outer lambda
        // outlives runWsPreview, its stack pointer slots dangle.
        if (!menuShotPath.isEmpty())
            ws->setGridEnabled(true);   // shot run: verify the ON marker
        auto* mnu = new QMenu(win);
        mnu->setAttribute(Qt::WA_DeleteOnClose);
        // (QMenu has no setIconSize — every row leads with a uniform 16
        // logical-px icon, so the menu's icon column is the same width on
        // every row: that uniformity is what fixes the uneven "4x" gap.)
        const qreal dpr = win->devicePixelRatioF();
        // ===== MENU STATE MODEL (contract, for coding agents) =====
        // ☰ = system control surface; far more windows than the few listed
        // here — the current types are EXAMPLES, the menu grows to ~20-30
        // node/block items.
        // Per row, two slots with SEPARATE jobs:
        //   ICON  = type identity: uniform 16 px type icon leads every row. Keep.
        //   CHECK = live state: checked = item active & present on the desk,
        //           re-click closes; unchecked = inactive, click activates.
        // Hierarchy: flat list (section separators gone); growth path =
        // QMenu::addMenu cascades ("tree-like"),
        // no redesign. (Submenus float into separate popups and a single
        // grab() can't capture them — verification shots need the flat
        // list.)
        // =====
        // Per the state model: CHECK = type open/active, ICON = type (keep).
        // Click: unchecked -> open ONE; checked -> closeWindowForced ALL
        // (works in the frozen desk).
        // ONE console kind: the legacy "infolog" and
        // "errlog" ids belong to the SAME group, so a saved desk and the
        // menu row stay one toggle.
        auto sameGroup = [](const QString& menuType, const QString& t) {
            if (menuType == QLatin1String("log")
                || menuType == QLatin1String("infolog"))
                return t == QLatin1String("log")
                    || t == QLatin1String("infolog")
                    || t == QLatin1String("errlog");
            return t == menuType;
        };
        // One window-toggle row; shared by the flat list and the Profiling
        // cascade. CHECK = open (click closes), empty =
        // closed (click opens one and wires the frame).
        auto addTypeAction = [&](QMenu* target, const QString& typeId) {
            const QString title = reg->typeTitle(typeId);
            auto* act = target->addAction(title);
            bool open = false;
            for (const QString& id : ws->windowIds()) {
                if (sameGroup(typeId, ws->typeOfWindow(id))) {
                    open = true;
                    break;
                }
            }
            act->setCheckable(true);
            act->setChecked(open);
            // The TYPE icons are hidden on the checkmark
            // (window) rows — the native ✓ (painted by Qt when the icon
            // is null, see itemIcon doc) carries the open state alone.
            // The call is KEPT behind the flag: flip to true to bring
            // the type icons (with the painted check badge) back.
            if (false)   // icons off for now
                act->setIcon(itemIcon(typeId, open, dpr));
            QObject::connect(act, &QAction::triggered, mnu,
                             [ws, videoCtx, typeId = typeId, open, sameGroup] {
                if (open) {
                    QStringList toClose;
                    for (const QString& id : ws->windowIds())
                        if (sameGroup(typeId, ws->typeOfWindow(id)))
                            toClose << id;
                    for (const QString& id : toClose)
                        ws->closeWindowForced(id);
                } else {
                    // Cascade the new window over the existing ones.
                    const int n = ws->windowIds().size();
                    const bool isVideo = typeId == QLatin1String("video");
                    const bool isLog = sameGroup(typeId, QStringLiteral("log"))
                                  || typeId == QLatin1String("errlog")
                                  || typeId == QLatin1String("sysstatus")
                                  || typeId == QLatin1String("source");
                    // Logs read vertically (the entry list + Clear
                    // row), so they cascade TALLER than the generic 240.
                    // The source tree needs the width for [mode combos]
                    // + "HP HD Camera (usb-0000:03:00.0-1)" + state.
                    const QRect rect(80 + 28 * (n % 6), 80 + 28 * (n % 6),
                                      isVideo ? 600
                                              : (typeId == QLatin1String("source")
                                                     ? 560 : (isLog ? 420 : 400)),
                                      isVideo ? 338 : (isLog ? 340 : 240));
                    const QString id = ws->createWindow(typeId, rect);
                    if (id.isEmpty())
                        return;
                    wireFrame(ws, typeId, id, ws->isLocked(), videoCtx);
                }
            });
            return act;
        };
        for (const QString& typeId : reg->menuTypeIds())
            addTypeAction(mnu, typeId);
        // PROFILING: ONE row, NOT checkable — the window type is
        // multi-instance (no checkmark, because it is not unique), so a
        // click simply opens ANOTHER Profiling
        // window; its measurement source is chosen in the header
        // dropdown (the frame title follows it). No open/close toggle:
        // closing a Profiling window is the window's own [×].
        auto* prof = mnu->addMenu(QStringLiteral("Profiling"));
        auto* profAct = prof->addAction(QStringLiteral("Profiling"));
        QObject::connect(profAct, &QAction::triggered, mnu,
                         [ws, videoCtx] {
            const int n = ws->windowIds().size();
            const QRect rect(80 + 28 * (n % 6), 80 + 28 * (n % 6),
                             480, 300);
            const QString id = ws->createWindow(QStringLiteral("profiling"),
                                                rect);
            if (id.isEmpty())
                return;
            wireFrame(ws, QStringLiteral("profiling"), id, ws->isLocked(),
                      videoCtx);
        });
        // The per-frame trace tree-table, same multi-instance
        // rule as Profiling (a click opens another window, no check-mark).
        auto* traceAct = prof->addAction(QStringLiteral("Frame trace"));
        QObject::connect(traceAct, &QAction::triggered, mnu,
                         [ws, videoCtx] {
            const int n = ws->windowIds().size();
            // Compact by request: the tree-table fits
            // every column in ~380 px and all 16 rows in ~340 px.
            const QRect rect(80 + 28 * (n % 6), 80 + 28 * (n % 6),
                             380, 340);
            const QString id = ws->createWindow(QStringLiteral("trace"),
                                                rect);
            if (id.isEmpty())
                return;
            wireFrame(ws, QStringLiteral("trace"), id, ws->isLocked(),
                      videoCtx);
        });
        // CASCADE (add a cascading-windows item with an icon, above the
        // Grid row): re-stack every frame in 28 px steps from
        // the canvas top-left. Rescue hatch for windows whose header sits
        // off the desk (unreachable on the FROZEN desk) — hence forced.
        auto* cascade = mnu->addAction(QStringLiteral("Cascade windows"));
        cascade->setIcon(itemIcon(QStringLiteral("cascade"), false, dpr));
        QObject::connect(cascade, &QAction::triggered, mnu, [ws] {
            ws->arrangeCascade();
        });
        // GRID: state rides the icon FILL (hollow=off, filled=on) — a known
        // deviation from the state model (Grid not checkable); icons kept.
        // Aligning Grid/Settings to check-state is still pending.
        auto* grid = mnu->addAction(QStringLiteral("Grid"));
        grid->setIcon(itemIcon(QStringLiteral("grid"), ws->gridEnabled(), dpr));
        QObject::connect(grid, &QAction::triggered, mnu, [ws] {
            ws->setGridEnabled(!ws->gridEnabled());
        });
        // SETTINGS: sliders icon, opens the DEMO-layer whole-program
        // settings dialog (M4: the Tracking group lives here).
        auto* settings = mnu->addAction(QStringLiteral("Settings"));
        settings->setIcon(itemIcon(QStringLiteral("settings"), false, dpr));
        QObject::connect(settings, &QAction::triggered, mnu,
                         [win, videoCtx] { showSettingsDialog(win, videoCtx); });
        if (menuShotPath.isEmpty())
            mnu->exec(bar->menuButtonAnchor());   // under the leading menu button (far left)
        else {
            // Verification capture: open the REAL menu non-modally and
            // grab it — the bitmap lands at the menu's native display
            // resolution, so a crop shows the icons exactly as the user
            // sees them on their (possibly OS-scaled) screen.
            mnu->move(bar->menuButtonAnchor());
            mnu->show();
            // The Profiling cascade is part of what must be shown:
            // pop it open beside its parent row and
            // paint BOTH windows into one bitmap — QMenu::grab() alone
            // captures the top level only.
            const QRect profRow = mnu->actionGeometry(prof->menuAction());
            prof->popup(mnu->mapToGlobal(profRow.topRight()));
            QTimer::singleShot(400, [mnu, prof, menuShotPath] {
                const QPixmap top = mnu->grab();
                const QPixmap casc =
                    prof->isVisible() ? prof->grab() : QPixmap();
                QRect uni(mnu->geometry());
                if (!casc.isNull())
                    uni = uni.united(QRect(prof->pos(), casc.size()));
                QPixmap out(uni.size());
                out.fill(Qt::transparent);
                QPainter pt(&out);
                pt.drawPixmap(mnu->pos() - uni.topLeft(), top);
                if (!casc.isNull())
                    pt.drawPixmap(prof->pos() - uni.topLeft(), casc);
                pt.end();
                out.save(menuShotPath);
                qApp->quit();
            });
        }
    });

    // Main-window chrome: minimize / maximize / close (maximizing and
    // resizing must work — wired here).
    QObject::connect(bar, &evision::TitleBar::minimizeRequested, win, [win] {
        // Minimize THIS window. qApp->activeWindow() could be a menu or
        // null when the request arrives from a non-focused bar.
        win->showMinimized();
    });
    QObject::connect(bar, &evision::TitleBar::maximizeRequested, win,
                     &evision::FramelessWindow::toggleMaximized);
    QObject::connect(bar, &evision::TitleBar::closeRequested, win, [] {
        qApp->quit();
    });

    win->show();
    // One-shot re-fit for the headless boot described above. Kept apart
    // from the saved-geometry restore: the desktop appears AFTER the
    // restore, so nothing would move the clamped window otherwise.
    if (degenerateScreen) {
        auto tryRefit = [win](const QRect& r) {
            if (win->property("deskRefit").toBool())
                return;
            if (!r.isValid() || r.width() < 200 || r.height() < 200)
                return;
            win->resize(qMin(1560, r.width()), qMin(842, r.height()));
            win->move(r.center() - QPoint(win->width() / 2, win->height() / 2));
            win->setProperty("deskRefit", true);
        };
        auto attach = [win, tryRefit](QScreen* s) {
            if (s == nullptr)
                return;
            // A client may attach before we subscribe: fit right away.
            tryRefit(s->availableGeometry());
            QObject::connect(s, &QScreen::availableGeometryChanged, win,
                             tryRefit);
        };
        attach(win->screen());
        QObject::connect(qApp, &QGuiApplication::screenAdded, win, attach);
    }
    if (useSavedDesk && !saved.mainRect.isEmpty()) {
        // Restore the remembered main-window position/size, clamped to
        // the screen: a desk saved on the 1560x842 Windows prototype must
        // still be usable on the Radxa's smaller panel.
        // SANITIZE (the main window would otherwise open with zero height
        // and zero width, only the header visible): a degenerate
        // rect saved by an earlier bug must NEVER be restored — anything
        // under the desk minimum falls back to the default deskSize.
        QRect r = saved.mainRect;
        const QRect lim = win->screen() ? win->screen()->availableGeometry()
                                        : avail;
        constexpr int kMainMinW = 480;
        constexpr int kMainMinH = 320;
        if (r.width() < kMainMinW || r.height() < kMainMinH) {
            r = QRect(QPoint(0, 0), deskSize);   // sane default, re-clamped below
        }
        r.setWidth(qMin(qMax(r.width(), kMainMinW), lim.width()));
        r.setHeight(qMin(qMax(r.height(), kMainMinH), lim.height()));
        r.moveLeft(qBound(lim.left(), r.left(), lim.right() - r.width() + 1));
        r.moveTop(qBound(lim.top(), r.top(), lim.bottom() - r.height() + 1));
        win->setGeometry(r);
    }
    // Restore the remembered window STATE (on entry, the same state as
    // before — max/min/normal). The
    // normal rect above is always applied first, so leaving the state
    // (maximize/minimize) lands on the remembered normal geometry.
    if (useSavedDesk && saved.mainMaximized)
        win->showMaximized();
    else if (useSavedDesk && saved.mainMinimized)
        win->showMinimized();

    // Saved desk windows — AFTER the shell is shown with its FINAL
    // geometry, so createWindow clamps into the real canvas (see the
    // 24 px rule note at the shot-seeding block below).
    if (useSavedDesk) {
        // A VALID empty desk is a real state (the user closed every
        // window); it must not fall back to the default layout.
        videoCtx->views->clear();   // the default windows below are dropped
        for (const QString& id : ws->windowIds())
            ws->closeWindow(id);
        // ONE window per type (for now one window, one source, one of
        // each). Older builds let acceptance
        // runs append duplicates into the desk file; restoring only the
        // FIRST occurrence heals a polluted file instead of resurrecting
        // the dead copies. The legacy log ids are one group.
        QStringList restoredGroups;
        for (const evision::SavedWindow& w : saved.windows) {
            const QString group =
                (w.type == QLatin1String("infolog")
                 || w.type == QLatin1String("errlog"))
                    ? QStringLiteral("log") : w.type;
            // Profiling is MULTI-INSTANCE BY DESIGN:
            // one window per measurement source — keep every saved copy.
            // The frame trace follows the same rule: every
            // saved window keeps its own sort/collapse/window state.
            if (group != QLatin1String("profiling")
                && group != QLatin1String("trace")
                && restoredGroups.contains(group))
                continue;   // duplicate of a type already restored
            restoredGroups << group;
            const QString id = ws->createWindow(w.type, w.rect);
            if (id.isEmpty())
                continue;   // type vanished from the registry: skip it
            // The lock handler is connected now, but the stream gate is
            // wired to the FINAL start state directly (same contract).
            wireFrame(ws, w.type, id, startLocked, videoCtx);
            if (w.collapsed) {
                if (auto* fr =
                        qobject_cast<evision::WorkspaceWindow*>(ws->window(id)))
                    fr->setCollapsed(true);
            }
        }
        if (startLocked)
            ws->setLocked(true);       // no-op if already locked
    }

    // The log consoles are NOT part of the default desk; the synthetic
    // --screenshot run seeds both (real runs keep the user's saved desk
    // as-is). They open EMPTY — real events only;
    // wireFrame turns the frames bodyless (hidden close chip, no video
    // band). Seeded AFTER
    // win->show(): createWindow clamps into the canvas
    // (Workspace::clampedRect, 24 px rule) and the canvas only has its
    // FINAL size once the shell is shown — seeding before that squeezes
    // x=1064 against the default-size desk and collides with demo2
    // (an observed artifact: a "D/De" sliver on the panel's left).
    if ((!shotPath.isEmpty() || !errorShotPath.isEmpty()) && !deskExplicit) {
        // An explicit --desk-file describes the desk EXACTLY (the prepared
        // state is the verification target); the synthetic overview
        // windows would duplicate it.
        // ONE console: the Info/Errors pair is gone, the header filter
        // covers both reads.
        const QString il = ws->createWindow("log", QRect(1064, 40, 456, 696));
        wireFrame(ws, QStringLiteral("log"), il, startFrozen, videoCtx);
        // A video window for the desk overview shot.
        const QString vid = ws->createWindow("video", QRect(424, 420, 600, 338));
        wireFrame(ws, QStringLiteral("video"), vid, startFrozen, videoCtx);
    }
    if (!profShotPath.isEmpty()) {
        // Verification: the Profiling desk with TWO
        // instances of the ONE type, each on a different measurement
        // source — their titles carry the source names. Synthetic samples
        // stand in for frames through the SAME LatencyMonitor the video
        // path records into (a shot run has no camera). Whole-desk grab
        // after a couple of 500 ms repaint ticks.
        for (const QString& id : ws->windowIds())
            ws->closeWindow(id);
        const QString aid =
            ws->createWindow("profiling", QRect(40, 60, 600, 320));
        wireFrame(ws, QStringLiteral("profiling"), aid, startFrozen, videoCtx);
        const QString bid =
            ws->createWindow("profiling", QRect(660, 60, 600, 320));
        wireFrame(ws, QStringLiteral("profiling"), bid, startFrozen, videoCtx);
        // The second window: a block of the frame path, not the whole
        // trip — proves the per-instance source choice + title follow.
        if (auto* fr = qobject_cast<evision::WorkspaceWindow*>(
                ws->window(bid))) {
            if (auto* cv = qobject_cast<evision::PercentileChartView*>(
                    fr->contentWidget()))
                cv->setStage(QStringLiteral("hw -> paint"));
        }
        if (videoCtx->latency) {
            const qint64 now = videoCtx->latency->nowMs();
            const qint64 span = 25 * 60000;   // 25 min of history
            const int n = 12000;
            for (int i = 0; i < n; ++i) {
                const qint64 t = now - span + qint64(i) * span / n;
                const double wave = 18.0 + 8.0 * ((i / 300) % 2 ? 1 : -1);
                const double jitter = (i * 37 % 23) * 0.4;
                const double spikes = (i % 199 == 0) ? 45.0 : 0.0;
                // The pipeline blocks (~1-8 ms each) and the whole trip.
                videoCtx->latency->recordAt(
                    QStringLiteral("hw -> dequeue"), t,
                    qMax(1.0, 3.0 + jitter * 0.25));
                videoCtx->latency->recordAt(
                    QStringLiteral("dequeue -> convert"), t,
                    qMax(1.0, 5.0 + wave * 0.15 + jitter * 0.5));
                videoCtx->latency->recordAt(
                    QStringLiteral("deliver -> paint"), t,
                    qMax(1.0, 2.5 + jitter * 0.3));
                videoCtx->latency->recordAt(
                    QStringLiteral("hw -> paint"), t,
                    qMax(1.0, wave * 0.9 + jitter + spikes));
                videoCtx->latency->recordAt(
                    QStringLiteral("capture -> show"), t,
                    qMax(1.0, wave + jitter + spikes));
            }
        }
        QTimer::singleShot(1100, [win, profShotPath] {
            win->grab().save(profShotPath);
            qApp->quit();
        });
    }
    if (!traceShotPath.isEmpty()) {
        // Acceptance: the REAL instrumented path — a video window
        // over the live source (plus the YOLO branch when --yolo-model is
        // given) next to the Frame trace tree-table. The grab waits long
        // enough for the 2 Hz view to settle over a populated 10 s window.
        QTimer::singleShot(600, [win, ws, videoCtx, traceShotPath, startFrozen] {
            // The offscreen screen is small; widen the desk so the video
            // and the COMPACT 380 px trace window both fit unclipped.
            win->setGeometry(0, 0, 1060, 460);
            qApp->processEvents();
            for (const QString& id : ws->windowIds())
                ws->closeWindow(id);
            const QString vid =
                ws->createWindow(QStringLiteral("video"),
                                 QRect(20, 40, 620, 380));
            wireFrame(ws, QStringLiteral("video"), vid, startFrozen, videoCtx);
            const QString tid =
                ws->createWindow(QStringLiteral("trace"),
                                 QRect(660, 40, 380, 340));
            wireFrame(ws, QStringLiteral("trace"), tid, startFrozen, videoCtx);
            QTimer::singleShot(9000, [win, traceShotPath] {
                win->grab().save(traceShotPath);
                qApp->quit();
            });
        });
    }
    if (!statusShotPath.isEmpty()) {
        // Verification: the System Status panel fed by the REAL
        // /proc and /sys readers. Two 1 s ticks land before the grab, so
        // the CPU%, RAM and the hottest thermal block are live readings;
        // only the video source is absent (FPS/Latency stay idle).
        const QString sid =
            ws->createWindow("sysstatus", QRect(680, 60, 420, 520));
        wireFrame(ws, QStringLiteral("sysstatus"), sid, startFrozen, videoCtx);
        QTimer::singleShot(2600, [ws, statusShotPath] {
            for (const QString& id : ws->windowIds()) {
                if (ws->typeOfWindow(id) != QLatin1String("sysstatus"))
                    continue;
                if (QWidget* w = ws->window(id)) {
                    w->grab().save(statusShotPath);
                    qApp->quit();
                }
            }
        });
    }
    if (!errorShotPath.isEmpty()) {
        // Verification (ONE console with the level ladder): a REAL
        // failing V4L2 open reports through setError ->
        // qWarning -> the message hub as a Warning row, a deliberate
        // Error row lands next to it, then the console is grabbed.
        QTimer::singleShot(1400, [ws, errorShotPath, videoCtx] {
            evision::V4l2FrameSource::Config bad;
            bad.device = QStringLiteral("/dev/video42");
            evision::V4l2FrameSource src(bad);
            src.open(QString());
            postError(videoCtx, QStringLiteral(
                "V4L2: /dev/video42 could not be opened for capture"));
            for (const QString& id : ws->windowIds()) {
                if (ws->typeOfWindow(id) != QLatin1String("log"))
                    continue;
                if (QWidget* w = ws->window(id)) {
                    QTimer::singleShot(400, [w, errorShotPath] {
                        w->grab().save(errorShotPath);
                        qApp->quit();
                    });
                }
            }
        });
    }

    // Persist the desk: main-window rect/state + every sub-window's
    // type/rect/collapsed/lock, bottom->top z-order. Positions must
    // survive "close -> start". The exit hook alone was not enough (the
    // host can be killed, or closed before quit runs),
    // so a debounced watcher (600 ms) also saves on EVERY layout change
    // and the exit hook keeps the final state. Synthetic runs NEVER save:
    // --desk-file is a read-only input for them (a prepared acceptance
    // desk must not be rewritten by the run that verifies it).
    if (!syntheticRun) {
        auto buildDesk = [win, ws] {
            evision::SavedDesk desk;
            desk.locked = ws->isLocked();
            desk.mainMaximized = win->isMaximized();
            desk.mainMinimized = win->isMinimized();
            // A minimized window's geometry() is the -32000 sentinel on
            // Windows; the NORMAL rect is the only usable one then (and it
            // is what "restore down" returns to when maximized).
            desk.mainRect = (desk.mainMaximized || desk.mainMinimized)
                                ? win->normalGeometry()
                                : win->geometry();
            if (desk.mainRect.width() <= 0 || desk.mainRect.height() <= 0)
                desk.mainRect = win->normalGeometry();
            for (const QString& id : ws->windowIds()) {   // bottom -> top
                evision::SavedWindow w;
                w.type = ws->typeOfWindow(id);
                w.rect = ws->windowRect(id);
                if (auto* fr =
                        qobject_cast<evision::WorkspaceWindow*>(
                            ws->window(id)))
                    w.collapsed = fr->isCollapsed();
                desk.windows.append(w);
            }
            return desk;
        };
        // A change fingerprint: everything the store persists, flattened
        // into one string. The watcher saves ONLY when it differs, so an
        // idle desk never rewrites the file.
        auto deskFingerprint = [](const evision::SavedDesk& d) {
            QString s = QStringLiteral("%1:%2:%3:%4,%5,%6,%7|")
                            .arg(d.locked).arg(d.mainMaximized)
                            .arg(d.mainMinimized)
                            .arg(d.mainRect.x()).arg(d.mainRect.y())
                            .arg(d.mainRect.width()).arg(d.mainRect.height());
            for (const evision::SavedWindow& w : d.windows)
                s += QStringLiteral("%1:%2,%3,%4,%5:%6;")
                         .arg(w.type)
                         .arg(w.rect.x()).arg(w.rect.y())
                         .arg(w.rect.width()).arg(w.rect.height())
                         .arg(w.collapsed);
            return s;
        };
        QObject::connect(qApp, &QCoreApplication::aboutToQuit,
                         [buildDesk, deskFile] {
            evision::DeskLayoutStore::save(deskFile, buildDesk());
        });
        // Seed with the STARTUP state: launching the app must not count
        // as a change (the file keeps its timestamp until the user
        // actually moves something).
        auto lastFp = std::make_shared<QString>(deskFingerprint(buildDesk()));
        auto* watcher = new QTimer(win);
        watcher->setInterval(600);
        QObject::connect(watcher, &QTimer::timeout,
                         [buildDesk, deskFingerprint, lastFp, deskFile] {
            const evision::SavedDesk desk = buildDesk();
            const QString fp = deskFingerprint(desk);
            if (fp == *lastFp)
                return;
            *lastFp = fp;
            evision::DeskLayoutStore::save(deskFile, desk);
        });
        watcher->start();
    }

    if (!shotPath.isEmpty()) {
        // A file source gets a longer settle: the decoder needs its start-up
        // beat before the first frame, and the seek line/toolbar only show a
        // real playback position after a couple of seconds of source time.
        const int settleMs = g_shotDelayMs > 0
                                 ? g_shotDelayMs
                                 : ((videoFile.isEmpty() && imageFile.isEmpty())
                                        ? 800
                                        : 3000);
        QTimer::singleShot(settleMs, [win, shotPath] {
            // Headless capture. The `_chip` shot needs no synthesized
            // hover: the frame's [–][×] buttons live in the 26 px
            // header band (unified chrome), so the
            // grab shows them as-is.
            win->grab().save(shotPath);
            qApp->quit();
        });
    }
    if (!menuShotPath.isEmpty()) {
        // Menu verification (the square-marker saga):
        // open the REAL menu after the desk settles, then the menu's
        // own handler grabs it (non-modal show + grab, see the
        // menuRequested lambda above) and quits. The click goes to the
        // leading menu button by its object name, exactly the path a
        // user's mouse takes.
        QTimer::singleShot(1000, [win] {
            if (auto* btn = win->findChild<QPushButton*>(
                    QStringLiteral("evisionMenuBtn")))
                btn->click();
        });
    }
    if (!settingsShotPath.isEmpty()) {
        // Settings-dialog verification: the same path the ☰ row takes,
        // then a grab of the dialog itself.
        QTimer::singleShot(1000, [win, settingsShotPath, videoCtx] {
            showSettingsDialog(win, videoCtx);
            QTimer::singleShot(400, [settingsShotPath] {
                // The Settings window is a top-level frameless window
                // (its own TitleBar), not a QDialog child of the frame.
                for (auto* w : QApplication::topLevelWidgets()) {
                    if (w->objectName()
                        == QLatin1String("evisionSettings")) {
                        w->grab().save(settingsShotPath);
                        break;
                    }
                }
                qApp->quit();
            });
        });
    }
    if (!sourceShotPath.isEmpty()) {
        // Input Source verification: the sub-window with the live settings
        // panel under the source list (device / format / size).
        QTimer::singleShot(400, [ws, videoCtx, sourceShotPath, sourcePageArg,
                                 sourceActionArg, startFrozen] {
            const QString sid =
                ws->createWindow("source", QRect(60, 60, 560, 560));
            wireFrame(ws, QStringLiteral("source"), sid, startFrozen, videoCtx);
            // Verification: jump to the requested page (the real
            // selectionChanged path swaps the pane and resizes the frame).
            evision::SourceControlView* picked = nullptr;
            if (!sourcePageArg.isEmpty() || !sourceActionArg.isEmpty()) {
                if (auto* wsfr = qobject_cast<evision::WorkspaceWindow*>(
                        ws->window(sid))) {
                    if (auto* sc = qobject_cast<evision::SourceControlView*>(
                            wsfr->contentWidget())) {
                        using V = evision::SourceControlView;
                        const QString page = sourcePageArg.toLower();
                        if (page == QLatin1String("usb"))
                            sc->setSelection(V::Online, V::Usb);
                        else if (page == QLatin1String("ip"))
                            sc->setSelection(V::Online, V::Ip);
#ifdef EVISION_HAS_SOCIAL
                        else if (page == QLatin1String("social"))
                            sc->setSelection(V::Online, V::Social);
#endif
                        else if (page == QLatin1String("csi"))
                            sc->setSelection(V::Online, V::Csi2);
                        else if (page == QLatin1String("video"))
                            sc->setSelection(V::Video);
                        else if (page == QLatin1String("picture"))
                            sc->setSelection(V::Picture);
                        picked = sc;
                    }
                }
            }
            // --source-action start|pause|stop|scan|manual|apply: a boot
            // flag that fires the SAME signal a click does (a verification
            // run cannot press buttons).
            if (picked && !sourceActionArg.isEmpty()) {
                using V = evision::SourceControlView;
                const QString act = sourceActionArg.toLower();
                const QPointer<evision::SourceControlView> guard(picked);
                if (act == QLatin1String("scan")
                    || act == QLatin1String("manual")) {
                    const int sub = picked->selectedSub();
                    const int a = act == QLatin1String("scan")
                                      ? int(V::Scan) : int(V::Manual);
                    QTimer::singleShot(300, [guard, sub, a] {
                        if (guard)
                            QMetaObject::invokeMethod(guard.data(),
                                                      "subActionRequested",
                                                      Q_ARG(int, sub),
                                                      Q_ARG(int, a));
                    });
                } else if (act == QLatin1String("apply")) {
                    QTimer::singleShot(300, [guard] {
                        if (guard)
                            QMetaObject::invokeMethod(guard.data(),
                                                      "applyRequested");
                    });
                } else if (act == QLatin1String("remove")
                           || act == QLatin1String("remove-scan")) {
                    // The ✕ of the selected USB leaf, then optionally the
                    // row Scan: the camera must come back on Scan and
                    // stay hidden without it.
                    const int typ = V::Online;
                    const int sub = picked->selectedSub();
                    const QString key = picked->selectedDeviceKey();
                    QTimer::singleShot(300, [guard, typ, sub, key] {
                        if (guard)
                            QMetaObject::invokeMethod(guard.data(),
                                                      "removeEntryRequested",
                                                      Q_ARG(int, typ),
                                                      Q_ARG(int, sub),
                                                      Q_ARG(QString, key));
                    });
                    if (act == QLatin1String("remove-scan"))
                        QTimer::singleShot(1200, [guard, sub] {
                            if (guard)
                                QMetaObject::invokeMethod(
                                    guard.data(), "subActionRequested",
                                    Q_ARG(int, sub), Q_ARG(int, int(V::Scan)));
                        });
                } else {
                    // start|stop|pause: the transport band is retired, so
                    // every one of them is the SWITCH/Apply action now —
                    // the same seam Apply uses.
                    QTimer::singleShot(300, [guard] {
                        if (guard)
                            QMetaObject::invokeMethod(guard.data(),
                                                      "applyRequested");
                    });
                }
            }
            // Scan needs the network round-trip (WS-Discovery 2 s + one
            // GetStreamUri per camera); Manual must grab the overlay
            // window, not the source frame.
            const QString actLower = sourceActionArg.toLower();
            const int shotDelay =
                actLower == QLatin1String("scan")       ? 9000
                : actLower == QLatin1String("remove-scan") ? 3000
                : actLower == QLatin1String("remove")   ? 1600
                                                        : 1300;
            QTimer::singleShot(shotDelay, [ws, sid, sourceShotPath, actLower] {
                QWidget* target = ws->window(sid);
                if (actLower == QLatin1String("manual")) {
                    // The overlay the Manual chip opens depends on the page:
                    // the IP credentials box or the Social URL box.
                    for (QWidget* w : QApplication::topLevelWidgets())
                        if (w->objectName() == QLatin1String("evisionManualIp")
                            || w->objectName()
                                   == QLatin1String("evisionManualSocial"))
                            target = w;
                }
                if (target)
                    target->grab().save(sourceShotPath);
                // A failed source action must never leave a BLOCKING dialog
                // up (a missing video file hangs the program). One
                // diagnostic line per shot run: what the desk is modal on
                // plus how many error boxes are open.
                int boxes = 0;
                for (QWidget* w : QApplication::topLevelWidgets()) {
                    if (qobject_cast<QMessageBox*>(w) && w->isVisible()) {
                        ++boxes;
                        // Evidence the message is legible while the desk
                        // keeps running (apply runs only).
                        if (actLower == QLatin1String("apply"))
                            w->grab().save(
                                sourceShotPath + QStringLiteral(".box.png"));
                    }
                }
                std::fprintf(stderr,
                             "[SHOT] source action=%s modal=%s errorBoxes=%d\n",
                             qPrintable(actLower),
                             QApplication::activeModalWidget() ? "YES" : "none",
                             boxes);
                if (actLower == QLatin1String("apply")) {
                    // A live stream needs seconds for its first frame
                    // (HLS 3-15 s): keep the desk up so an external
                    // screen grab can catch the streaming state.
                    QTimer::singleShot(23700, qApp, &QCoreApplication::quit);
                } else {
                    qApp->quit();
                }
            });
        });
    }
    if (!switchTestArg.isEmpty()) {
        // The crash path (switching from a USB camera to the IP m54 camera
        // crashes) driven headlessly through the SAME seams a mouse uses:
        // a live USB stream first, then the IP leaf + Apply.
        QTimer::singleShot(600, [ws, videoCtx, switchTestArg] {
            using V = evision::SourceControlView;
            const QString videoId =
                ws->createWindow("video", QRect(620, 40, 640, 380));
            wireFrame(ws, QStringLiteral("video"), videoId, true, videoCtx);
            const QString srcId =
                ws->createWindow("source", QRect(40, 40, 560, 560));
            wireFrame(ws, QStringLiteral("source"), srcId, true, videoCtx);
            auto* fr =
                qobject_cast<evision::WorkspaceWindow*>(ws->window(srcId));
            auto* sc = fr ? qobject_cast<evision::SourceControlView*>(
                                fr->contentWidget())
                          : nullptr;
            if (sc == nullptr)
                return;
            QString node = QStringLiteral("/dev/video0");
            const int sep = switchTestArg.indexOf(QLatin1Char(':'));
            if (sep >= 0)
                node = switchTestArg.mid(sep + 1);
            sc->setSelection(V::Online, V::Usb);
            sc->selectDevice(node);
            if (videoCtx->sourceOpenSelected) {
                QString ignored;
                videoCtx->sourceOpenSelected(&ignored);
            }
            QTimer::singleShot(3500, [ws, srcId, videoCtx] {
                auto* wsfr = qobject_cast<evision::WorkspaceWindow*>(
                    ws->window(srcId));
                auto* scv = wsfr ? qobject_cast<evision::SourceControlView*>(
                                       wsfr->contentWidget())
                                 : nullptr;
                if (scv == nullptr || !videoCtx->sourceOpenSelected)
                    return;
                scv->setSelection(V::Online, V::Ip);
                if (!videoCtx->ipCameras.isEmpty())
                    scv->selectDevice(videoCtx->ipCameras.first());
                QString ignored;
                videoCtx->sourceOpenSelected(&ignored);
                // An RTSP error popup appears and OK is clicked right before
                // the crash — press OK the same way, then give the bridge
                // time to walk into whatever it walks into.
                auto* closer = new QTimer;
                closer->setInterval(300);
                QObject::connect(closer, &QTimer::timeout, qApp, [closer] {
                    for (QWidget* w : QApplication::topLevelWidgets())
                        if (auto* mb = qobject_cast<QMessageBox*>(w))
                            mb->accept();
                });
                closer->start();
                QTimer::singleShot(4000, [] { qApp->quit(); });
            });
        });
    }
    if (!camShotPath.isEmpty()) {
        // Camera panel verification: a video window over the live source,
        // the floating panel opened with the first row's slider expanded,
        // then the whole desk is grabbed.
        QTimer::singleShot(400, [win, ws, videoCtx, camShotPath, startFrozen,
                                 sourceModeArg] {
            const QString vid =
                ws->createWindow("video", QRect(200, 120, 720, 460));
            wireFrame(ws, QStringLiteral("video"), vid, startFrozen, videoCtx);
            auto* fr = qobject_cast<evision::WorkspaceWindow*>(ws->window(vid));
            evision::VideoToolbar* tb = fr ? fr->videoToolbar() : nullptr;
            // --source-mode "MJPG:640x480:30": the live camera takes the
            // chosen stream through the combo's re-open path BEFORE the
            // panel/shot, so the toolbar reports the negotiated size.
            if (!sourceModeArg.isEmpty()) {
                const QStringList parts = sourceModeArg.split(QLatin1Char(':'));
                if (parts.size() == 3) {
                    const QStringList wh =
                        parts.at(1).split(QLatin1Char('x'));
                    bool ok = false;
                    const QSize sz(wh.value(0).toInt(), wh.value(1).toInt());
                    const int fps = parts.at(2).toInt(&ok);
                    if (sz.isValid() && ok) {
                        auto v4 = std::dynamic_pointer_cast<
                            evision::V4l2FrameSource>(videoCtx->cam);
                        if (v4) {
                            const QString node = v4->config().device;
                            QString err;
                            if (reopenUsbStream(videoCtx, node, parts.at(0),
                                                sz, fps, &err)) {
                                // Same bookkeeping as the row combo: the
                                // pick is remembered per node.
                                QSettings store(QStringLiteral("EdgeVision"),
                                                QStringLiteral("evision_demo"));
                                store.setValue(
                                    QStringLiteral("source/usbMode/%1").arg(node),
                                    evision::V4l2FrameSource::modeKey(
                                        parts.at(0), sz, fps));
                            } else {
                                reportSourceError(videoCtx, win, err);
                            }
                        }
                    }
                }
            }
            QTimer::singleShot(1200, [win, tb, camShotPath] {
                if (tb)
                    tb->openCameraPanel(true, 0);
                QTimer::singleShot(400, [win, camShotPath] {
                    win->grab().save(camShotPath);
                    qApp->quit();
                });
            });
        });
    }
    if (snapShot) {
        // ⊞ snapshot check: the real button path — open
        // a video window over the selected source, let it paint, then emit
        // the SAME signal a click emits. The demo's handler saves the PNG
        // and reports the path on stderr, the launch log and the Log
        // window; the size in the report proves the native-density rule.
        QTimer::singleShot(600, [ws, videoCtx, startFrozen] {
            const QString vid = ws->createWindow(
                QStringLiteral("video"), QRect(160, 100, 720, 460));
            wireFrame(ws, QStringLiteral("video"), vid, startFrozen, videoCtx);
        });
        QTimer::singleShot(2600, [videoCtx] {
            auto* tb = videoCtx->toolbars ? videoCtx->toolbars->value(0)
                                          : nullptr;
            if (tb)
                emit tb->snapshotRequested();
            else
                std::fprintf(stderr,
                             "[SNAP] no video window was created\n");
        });
        QTimer::singleShot(3600, qApp, &QCoreApplication::quit);
    }
    if (!npuShotPath.isEmpty()) {
        // M3 acceptance shot: the live Input Source
        // picture with real YOLO boxes plus the Profiling→YOLOv8-NPU
        // window, one desk grab after the model has warmed up.
        QTimer::singleShot(600, [win, ws, videoCtx, npuShotPath, startFrozen] {
            // The board's desk is ~1226 px wide: both windows must fit.
            const QString vid =
                ws->createWindow(QStringLiteral("video"),
                                 QRect(50, 50, 620, 380));
            wireFrame(ws, QStringLiteral("video"), vid, startFrozen, videoCtx);
            // The Profiling window on the loaded YOLO backend's result
            // stage (one type — the source is a pick).
            const QString cid =
                ws->createWindow(QStringLiteral("profiling"),
                                 QRect(700, 50, 500, 320));
            wireFrame(ws, QStringLiteral("profiling"), cid, startFrozen,
                      videoCtx);
            if (!videoCtx->yoloStage.isEmpty()) {
                if (auto* fr = qobject_cast<evision::WorkspaceWindow*>(
                        ws->window(cid))) {
                    if (auto* cv = qobject_cast<
                            evision::PercentileChartView*>(
                            fr->contentWidget()))
                        cv->setStage(videoCtx->yoloStage
                                     + QStringLiteral(" -> capture -> result"));
                }
            }
            QTimer::singleShot(5000, [win, npuShotPath] {
                win->grab().save(npuShotPath);
                qApp->quit();
            });
        });
    }
    if (!modelsShotPath.isEmpty()) {
        // Acceptance: a live video FILE window (the LIVE
        // pill must be gone — offline source) next to the Models window
        // (slimmer rows, taller title strip).
        QTimer::singleShot(600, [win, ws, videoCtx, modelsShotPath, startFrozen] {
            const QString vid =
                ws->createWindow(QStringLiteral("video"),
                                 QRect(50, 50, 620, 380));
            wireFrame(ws, QStringLiteral("video"), vid, startFrozen, videoCtx);
            const QString mid =
                ws->createWindow(QStringLiteral("models"),
                                 QRect(700, 50, 480, 300));
            wireFrame(ws, QStringLiteral("models"), mid, startFrozen, videoCtx);
            QTimer::singleShot(5000, [win, modelsShotPath] {
                win->grab().save(modelsShotPath);
                qApp->quit();
            });
        });
    }
    if (!objectsShotPath.isEmpty()) {
        // Acceptance: video FILE window plus the Detected Objects table
        // fed by the live YOLO consumer (one target row marked).
        QTimer::singleShot(600, [win, ws, videoCtx, objectsShotPath, startFrozen,
                                 videoLoop] {
            const QString vid =
                ws->createWindow(QStringLiteral("video"),
                                 QRect(50, 50, 620, 380));
            wireFrame(ws, QStringLiteral("video"), vid, startFrozen, videoCtx);
            const QString oid =
                ws->createWindow(QStringLiteral("objects"),
                                 QRect(700, 50, 480, 320));
            wireFrame(ws, QStringLiteral("objects"), oid, startFrozen, videoCtx);
            // Acceptance: mark the first live detection as the target,
            // the same path a table row click takes (targetChanged handler
            // minus the signal).
            QTimer::singleShot(3500, [videoCtx] {
                int id = -1;
                int oid = 0;
                for (evision::DetectionsView* dv : videoCtx->detectionViews)
                    if (dv && !dv->rows().isEmpty()) {
                        id = dv->rows().front().id;
                        oid = dv->rows().front().objectId;
                        break;
                    }
                if (id < 0)
                    return;
                videoCtx->setTarget(id, oid);
            });
            // Loop proof: the target is picked in loop 1; with
            // --video-loop, keep running past the 23 s boundary and grab
            // a second frame — the SAME O: must stay on the same person
            // while the ByteTrack # has moved on.
            const QFileInfo fio(objectsShotPath);
            const QString loop1 =
                fio.dir().filePath(fio.completeBaseName()
                                   + QStringLiteral("-loop1.")
                                   + fio.suffix());
            if (videoLoop)
                QTimer::singleShot(6000, [win, loop1] {
                    win->grab().save(loop1);
                });
            QTimer::singleShot(videoLoop ? 29000 : 6000,
                               [win, objectsShotPath] {
                win->grab().save(objectsShotPath);
                qApp->quit();
            });
        });
    }
    if (!reidShotPath.isEmpty()) {
        // M5.3 acceptance: video window (ReID chips on the boxes) plus the
        // Observed Objects gallery fed by the OSNet stage.
        QTimer::singleShot(600, [win, ws, videoCtx, reidShotPath, startFrozen] {
            const QString vid =
                ws->createWindow(QStringLiteral("video"),
                                 QRect(50, 50, 620, 380));
            wireFrame(ws, QStringLiteral("video"), vid, startFrozen, videoCtx);
            const QString rid =
                ws->createWindow(QStringLiteral("reidobjects"),
                                 QRect(700, 50, 480, 340));
            wireFrame(ws, QStringLiteral("reidobjects"), rid, startFrozen,
                      videoCtx);
            QTimer::singleShot(6000, [win, reidShotPath] {
                win->grab().save(reidShotPath);
                qApp->quit();
            });
        });
    }
    if (exitAfterMs > 0) {
        // Crash repro (closing the main window while source capture runs
        // triggers a core dump): the
        // EXACT path of the title-bar close button is qApp->quit() (see the
        // closeRequested connect above), NOT QWidget::close() — the earlier
        // hook used close() and stayed clean because it tears down via
        // last-window-closed instead.
        QTimer::singleShot(exitAfterMs, qApp, &QCoreApplication::quit);
    }
    if (benchSecs > 0) {
        // 8-vs-10-bit latency matrix: the desk already
        // carries the boot video window over the live source. The streaming
        // gate is the FROZEN ("working") desk; the desk file may have
        // restored CONFIG, so force the WORKING state here. Stream for N s
        // and quit — the metric line reaches the shell via --metrics-echo.
        QTimer::singleShot(300, [win, ws, benchSecs] {
            win->show();
            ws->setLocked(true);   // locked = FROZEN = streaming gate open
            if (auto* bar = win->titleBar())
                bar->setDeskLocked(true);
            QTimer::singleShot(benchSecs * 1000, qApp,
                               &QCoreApplication::quit);
        });
    }
#ifdef EVISION_HAS_BROADCAST
    // Stage 1 broadcast: the desk itself is the source. Started on a timer
    // so the restored desk (windows, locks) is complete; the broadcaster is
    // OWNED by the main window (runWsPreview returns before the event loop
    // starts, so a stack object would die before the first tick) and stops
    // on aboutToQuit, which is the same path as the title-bar close.
    if (!broadcastArg.isEmpty()) {
        auto* broadcaster = new evision::broadcast::GuiBroadcaster(win);
        QObject::connect(qApp, &QCoreApplication::aboutToQuit, broadcaster,
                         [broadcaster] { broadcaster->stop(); });
        QTimer::singleShot(800, broadcaster,
                           [broadcaster, win, broadcastArg, broadcastFps,
                            metricsEcho] {
            evision::broadcast::Config cfg;
            QString error;
            if (!evision::broadcast::Config::fromHostPort(broadcastArg, &cfg,
                                                           &error)) {
                std::fprintf(stderr, "[BCAST] bad destination \"%s\": %s\n",
                             qPrintable(broadcastArg), qPrintable(error));
                return;
            }
            cfg.fps = broadcastFps;
            if (!broadcaster->start(win, cfg, &error)) {
                std::fprintf(stderr, "[BCAST] start failed: %s\n",
                             qPrintable(error));
                return;
            }
            std::fprintf(stderr,
                         "[BCAST] %dx%d@%d VBR %d kbps -> %s:%u "
                         "desk=%dx%d\n",
                         cfg.width, cfg.height, cfg.fps, cfg.bitrateKbps,
                         qPrintable(cfg.host), unsigned(cfg.port),
                         win->width(), win->height());
            if (!metricsEcho)
                return;
            // Live numbers only behind --metrics-echo (no heartbeat lines
            // otherwise). Averages since start are enough
            // to read fps/bitrate/drops from a verification shell.
            auto* echo = new QTimer(broadcaster);
            echo->setInterval(5000);
            QObject::connect(echo, &QTimer::timeout, broadcaster,
                             [broadcaster] {
                const evision::broadcast::BroadcastStats s =
                    broadcaster->stats();
                const double sec = s.elapsedSec > 0.01 ? s.elapsedSec : 0.01;
                // render = time inside QWidget::render; period = actual
                // tick gap. period >> 1000/target means the GUI thread is
                // busy with other work (video repaint, metrics), not that
                // the render itself is slow.
                std::fprintf(
                    stderr,
                    "[BCAST] fps=%.1f kbps=%.0f captured=%llu dropped=%llu "
                    "render=%.1fms period=%.1fms\n",
                    double(s.encoded) / sec,
                    double(s.encodedBytes) * 8.0 / sec / 1000.0,
                    static_cast<unsigned long long>(s.captured),
                    static_cast<unsigned long long>(s.dropped),
                    broadcaster->captureRenderMs(),
                    broadcaster->capturePeriodMs());
            });
            echo->start();
        });
    }
#endif
}
} // namespace

// Launch evidence for the intermittent NPU failure (sometimes it starts,
// sometimes it errors). Every run records the
// environment it started from and any peer instance it is running next to,
// so a failed launch explains itself instead of needing a guess.
void logLaunchContext(int argc, char** argv)
{
    std::string commandLine;
    for (int i = 0; i < argc; ++i) {
        if (i)
            commandLine += ' ';
        commandLine += argv[i];
    }
    const std::string head =
        "evision_demo " + evision::appVersion().toStdString()
        + " exe=" + QCoreApplication::applicationFilePath().toStdString()
        + " cwd=" + QDir::currentPath().toStdString();
    std::string environment;
    std::string peers;
#ifdef EVISION_HAS_INFERENCE
    environment = evision::inference::diag::environmentSnapshot();
    peers = evision::inference::diag::otherInstances("evision_demo");
#endif

    std::fprintf(stderr,
                 "[LAUNCH] %s\n[LAUNCH] argv: %s\n[LAUNCH] %s\n"
                 "[LAUNCH] other evision_demo: %s\n",
                 head.c_str(), commandLine.c_str(), environment.c_str(),
                 peers.c_str());
#ifdef EVISION_HAS_INFERENCE
    evision::inference::diag::appendLaunchLog("[LAUNCH] " + head);
    evision::inference::diag::appendLaunchLog("[LAUNCH] argv: " + commandLine);
    evision::inference::diag::appendLaunchLog("[LAUNCH] " + environment);
    evision::inference::diag::appendLaunchLog("[LAUNCH] other evision_demo: "
                                              + peers);
#endif
}

// Deterministic reliability self-test for the per-frame
// trace. Drives the SAME 16-node graph the demo declares with synthetic
// 30 fps display frames (YOLO on every second frame = 15 fps), asserts the
// exact percentiles/unions and the "never mix frames or branches" rule,
// then injects one instance of each failure mode the validation counters
// must catch. Prints the snapshot and the validation report to stderr;
// the exit code is the number of failed assertions (0 = PASS). Runs with
// no window, no source and no event loop — `--trace-selftest`.
static int runTraceSelfTest()
{
    using namespace evision;
    int failures = 0;
    auto check = [&failures](bool ok, const char* what) {
        std::fprintf(stderr, "[TRACE-SELFTEST] %s  %s\n",
                     ok ? "PASS" : "FAIL", what);
        if (!ok)
            ++failures;
    };
    auto eq = [](double a, double b) { return std::fabs(a - b) < 1e-9; };

    FrameTraceMonitor::Config cfg;
    cfg.ttlMs = 60000;   // injected frames stay live, never "abandoned"
    FrameTraceMonitor mon(cfg);
    const auto root = kInvalidTraceNode;
    const TraceNodeId nRoot = mon.addNode(
        QStringLiteral("pipeline"), root, SpanKind::Process, AggMode::Union);
    const TraceNodeId nSource = mon.addNode(
        QStringLiteral("source"), nRoot, SpanKind::Process, AggMode::Union);
    const TraceNodeId nHwDequeue = mon.addNode(
        QStringLiteral("hw -> dequeue"), nSource, SpanKind::Queue,
        AggMode::Sample);
    const TraceNodeId nDequeueConvert = mon.addNode(
        QStringLiteral("dequeue -> convert"), nSource, SpanKind::Process,
        AggMode::Sample);
    const TraceNodeId nConvertGrab = mon.addNode(
        QStringLiteral("convert -> grab"), nSource, SpanKind::Process,
        AggMode::Sample);
    const TraceNodeId nBus = mon.addNode(
        QStringLiteral("bus queue"), nRoot, SpanKind::Queue, AggMode::Sample);
    const TraceNodeId nDisplay = mon.addNode(
        QStringLiteral("display"), nRoot, SpanKind::Process, AggMode::Union);
    const TraceNodeId nPaintWait = mon.addNode(
        QStringLiteral("paint wait"), nDisplay, SpanKind::Queue,
        AggMode::Sample);
    const TraceNodeId nPaint = mon.addNode(
        QStringLiteral("paint"), nDisplay, SpanKind::Process, AggMode::Sample,
        8.0);
    const TraceNodeId nDisplayFlow = mon.addNode(
        QStringLiteral("capture -> shown"), nDisplay, SpanKind::Flow,
        AggMode::Flow, 50.0);
    const TraceNodeId nYolo = mon.addNode(
        QStringLiteral("yolo"), nRoot, SpanKind::Process, AggMode::Union);
    const TraceNodeId nYoloQueue = mon.addNode(
        QStringLiteral("bus queue wait"), nYolo, SpanKind::Queue,
        AggMode::Sample);
    const TraceNodeId nDetect = mon.addNode(
        QStringLiteral("detect"), nYolo, SpanKind::Process, AggMode::Sample,
        20.0);
    const TraceNodeId nTracking = mon.addNode(
        QStringLiteral("tracking"), nYolo, SpanKind::Process, AggMode::Sample,
        5.0);
    const TraceNodeId nReid = mon.addNode(
        QStringLiteral("reid"), nYolo, SpanKind::Process, AggMode::Sample);
    const TraceNodeId nYoloFlow = mon.addNode(
        QStringLiteral("capture -> result"), nYolo, SpanKind::Flow,
        AggMode::Flow, 100.0);
    check(mon.nodeCount() == 16, "graph declares the 16 demo nodes");

    auto makeMeta = [](quint64 seq, qint64 capture) {
        FrameMetaTrace m;
        m.busSequence = seq;
        m.sourceSequence = seq;
        m.sourceEpoch = 7;
        m.captureMs = capture;
        m.dequeuedMs = capture + 2;
        m.convertedMs = capture + 6;
        m.grabMs = capture + 7;
        m.publishedMs = capture + 9;
        return m;
    };
    auto addSpan = [&mon](quint64 seq, TraceNodeId node, SpanKind kind,
                          qint64 s, qint64 e) {
        TraceSpan sp;
        sp.busSequence = seq;
        sp.sourceSequence = seq;
        sp.sourceEpoch = 7;
        sp.node = node;
        sp.kind = kind;
        sp.startMs = s;
        sp.endMs = e;
        mon.record(sp);
    };
    // One display frame through the whole chain, YOLO every second frame.
    // Fixed segment lengths (ms) make every expected percentile exact:
    //   hw->dequeue 2, dequeue->convert 4, convert->grab 1, bus 3,
    //   paint wait 3, paint 3, capture->shown 16;
    //   yolo: bus wait 4, detect 12, tracking 2, reid 2, capture->result 29.
    auto runFrame = [&](quint64 seq, qint64 c, bool withYolo) {
        mon.framePublished(makeMeta(seq, c));
        addSpan(seq, nHwDequeue, SpanKind::Queue, c, c + 2);
        addSpan(seq, nDequeueConvert, SpanKind::Process, c + 2, c + 6);
        addSpan(seq, nConvertGrab, SpanKind::Process, c + 6, c + 7);
        mon.frameDelivered(seq, c + 10);
        addSpan(seq, nBus, SpanKind::Queue, c + 7, c + 10);
        addSpan(seq, nPaintWait, SpanKind::Queue, c + 10, c + 13);
        addSpan(seq, nPaint, SpanKind::Process, c + 13, c + 16);
        addSpan(seq, nDisplayFlow, SpanKind::Flow, c, c + 16);
        if (withYolo) {
            addSpan(seq, nYoloQueue, SpanKind::Queue, c + 9, c + 13);
            addSpan(seq, nDetect, SpanKind::Process, c + 13, c + 25);
            addSpan(seq, nTracking, SpanKind::Process, c + 25, c + 27);
            addSpan(seq, nReid, SpanKind::Process, c + 27, c + 29);
            addSpan(seq, nYoloFlow, SpanKind::Flow, c, c + 29);
        }
    };

    const qint64 t0 = 100000;       // arbitrary steady-clock base (no zeros)
    const qint64 step = 33;         // ~30 fps
    const int kFrames = 60;
    for (int i = 0; i < kFrames; ++i)
        runFrame(static_cast<quint64>(i) + 1, t0 + i * step, (i % 2) == 0);
    const qint64 tNow = t0 + (kFrames - 1) * step + 9 + 250;

    auto rowOf = [](const FrameTraceMonitor::Snapshot& s, TraceNodeId id)
        -> const FrameTraceMonitor::NodeRow* {
        for (const auto& r : s.rows)
            if (r.id == id)
                return &r;
        return nullptr;
    };
    auto statOf = [&rowOf](const FrameTraceMonitor::Snapshot& s,
                           TraceNodeId id) {
        const auto* r = rowOf(s, id);
        return r ? r->stats : FrameTraceMonitor::Stats{};
    };

    // ---- clean pass ---------------------------------------------------
    const auto clean =
        mon.snapshot(10000, tNow, TraceSortKey::Pipeline, true);
    check(clean.framesInWindow == quint64(kFrames),
          "clean: 60 frames in the 10 s window");
    check(clean.validation.ok(), "clean: validation report is empty");
    check(clean.validation.abandonedFrames == 0, "clean: no abandoned frames");

    check(eq(statOf(clean, nDisplayFlow).p50, 16.0)
              && eq(statOf(clean, nDisplayFlow).p95, 16.0)
              && statOf(clean, nDisplayFlow).n == 60,
          "clean: capture->shown flow is 16 ms x60");
    check(eq(statOf(clean, nYoloFlow).p50, 29.0)
              && statOf(clean, nYoloFlow).n == 30,
          "clean: capture->result flow is 29 ms x30 (15 fps)");
    check(eq(statOf(clean, nDetect).p50, 12.0)
              && eq(statOf(clean, nTracking).p50, 2.0)
              && eq(statOf(clean, nReid).p50, 2.0)
              && eq(statOf(clean, nYoloQueue).p50, 4.0),
          "clean: yolo leaves keep their own values (12/2/2/4)");
    check(eq(statOf(clean, nHwDequeue).p50, 2.0)
              && eq(statOf(clean, nDequeueConvert).p50, 4.0)
              && eq(statOf(clean, nConvertGrab).p50, 1.0)
              && eq(statOf(clean, nBus).p50, 3.0)
              && eq(statOf(clean, nPaintWait).p50, 3.0)
              && eq(statOf(clean, nPaint).p50, 3.0),
          "clean: queue vs process segments are separate (2/4/1/3/3/3)");
    // Union rules: sequential -> sum, parallel -> max, Flow never added.
    check(eq(statOf(clean, nSource).p50, 7.0),
          "clean: source union = 2+4+1 sequential");
    check(eq(statOf(clean, nDisplay).p50, 6.0),
          "clean: display union = 3+3, the flow row not double-counted");
    check(eq(statOf(clean, nYolo).p50, 20.0),
          "clean: yolo union = 4+12+2+2 sequential");
    check(eq(statOf(clean, nRoot).p50, 29.0),
          "clean: pipeline union = max(display 16, yolo 29) = 29");
    check(eq(statOf(clean, nDisplayFlow).fps, 6.0)
              && eq(statOf(clean, nDetect).fps, 3.0),
          "clean: fps follows the contributing frames (6.0 / 3.0)");

    const auto* rowDet = rowOf(clean, nDetect);
    const auto* rowPaint = rowOf(clean, nPaint);
    check(rowDet && rowDet->health == 0 && rowPaint && rowPaint->health == 0,
          "clean: health is ok inside the budgets");
    check(clean.rows.size() == 16 && clean.rows[0].id == nRoot
              && clean.rows[1].id == nSource && clean.rows[2].id == nHwDequeue
              && clean.rows[2].depth == 2 && clean.rows[2].parent == nSource,
          "clean: depth-first declaration order and depths");

    // Sibling sorting lives INSIDE one parent; parents keep order.
    const auto sorted =
        mon.snapshot(10000, tNow, TraceSortKey::P95, false);
    check(sorted.rows.size() == 16 && sorted.rows[0].id == nRoot
              && sorted.rows[1].id == nYolo
              && sorted.rows[2].id == nYoloFlow
              && sorted.rows[3].id == nDetect,
          "sort: P95 desc orders root children (yolo first) and theirs");

    // ---- per-branch dropped ------------------------------------------
    SubscriberCounters base;
    mon.subscriberSample(nDisplayFlow, base, tNow - 11000);
    SubscriberCounters nowCounters;
    nowCounters.published = 100;
    nowCounters.delivered = 90;
    nowCounters.dropped = 10;
    mon.subscriberSample(nDisplayFlow, nowCounters, tNow - 500);
    const auto withDrops =
        mon.snapshot(10000, tNow, TraceSortKey::Pipeline, true);
    check(statOf(withDrops, nDisplayFlow).dropped == 10,
          "dropped: 10 subscriber drops land on the flow row");
    check(mon.validation().accountingMismatch == 0,
          "dropped: delivered+filtered+dropped == published accepted");

    // ---- injections: every failure mode must be caught ---------------
    // 1) duplicate span (same frame, node, kind).
    addSpan(1, nDetect, SpanKind::Process, t0 + 13, t0 + 25);
    // 2) span for a frame that is not in the ring.
    addSpan(9999, nDetect, SpanKind::Process, t0, t0 + 1);
    // 3) capture stamp from another clock domain (6000 ms before publish).
    {
        FrameMetaTrace m = makeMeta(61, t0 + 55 * step);
        m.captureMs = m.publishedMs - 6000;
        mon.framePublished(m);
    }
    // 4) stamp chain out of order (dequeue before capture).
    {
        FrameMetaTrace m = makeMeta(62, t0 + 56 * step);
        m.dequeuedMs = m.captureMs - 1;
        mon.framePublished(m);
    }
    // 5) a flow that claims more wall-clock than its segments cover.
    {
        const quint64 seq = 63;
        const qint64 c = t0 + 57 * step;
        mon.framePublished(makeMeta(seq, c));
        addSpan(seq, nHwDequeue, SpanKind::Queue, c, c + 2);
        addSpan(seq, nDequeueConvert, SpanKind::Process, c + 2, c + 6);
        addSpan(seq, nConvertGrab, SpanKind::Process, c + 6, c + 7);
        addSpan(seq, nBus, SpanKind::Queue, c + 7, c + 10);
        addSpan(seq, nPaintWait, SpanKind::Queue, c + 10, c + 13);
        addSpan(seq, nPaint, SpanKind::Process, c + 13, c + 16);
        addSpan(seq, nDisplayFlow, SpanKind::Flow, c, c + 30);
    }
    // 6) subscriber counters went back (re-created subscription).
    SubscriberCounters regressed;
    regressed.published = 5;
    regressed.delivered = 5;
    mon.subscriberSample(nDisplayFlow, regressed, tNow);

    const auto dirty =
        mon.snapshot(10000, tNow, TraceSortKey::Pipeline, true);
    const ValidationSummary vs = dirty.validation;
    check(vs.duplicateSpans == 1, "inject: duplicate span counted");
    check(vs.orphanSpans == 1, "inject: orphan span counted");
    check(vs.clockSkew == 1, "inject: clock skew counted");
    check(vs.nonMonotonic == 1, "inject: stamp order violation counted");
    check(vs.e2eMismatch == 1, "inject: flow/segments gap counted");
    check(vs.accountingMismatch == 1, "inject: counter regression counted");
    check(vs.overflowSpans == 0, "inject: no spill, nothing capped silently");
    check(vs.abandonedFrames == 0, "inject: injected frames still accounted");
    check(!vs.ok() && vs.total() == 6, "inject: total = the 6 violations");

    // A re-created subscription gets a fresh baseline (YOLO pause/resume).
    mon.clearSubscriber(nDisplayFlow);
    SubscriberCounters fresh;
    fresh.published = 1;
    fresh.delivered = 1;
    mon.subscriberSample(nDisplayFlow, fresh, tNow);
    const auto recovered =
        mon.snapshot(10000, tNow, TraceSortKey::Pipeline, true);
    check(recovered.validation.accountingMismatch == 1,
          "recover: cleared branch history, no new regression");

    // ---- report -------------------------------------------------------
    std::fprintf(stderr,
                 "[TRACE-SELFTEST] snapshot now=%lld window=%lld frames=%llu\n",
                 static_cast<long long>(dirty.nowMs),
                 static_cast<long long>(dirty.windowMs),
                 static_cast<unsigned long long>(dirty.framesInWindow));
    auto kindName = [](const FrameTraceMonitor::NodeRow& n) {
        if (n.mode == AggMode::Union)
            return QStringLiteral("union");
        if (n.mode == AggMode::Flow)
            return QStringLiteral("flow");
        return n.kind == SpanKind::Queue ? QStringLiteral("wait")
                                         : QStringLiteral("proc");
    };
    for (const auto& r : dirty.rows) {
        std::fprintf(stderr,
                     "[TRACE-SELFTEST] %*s%-18s %-5s p50=%7.2f p95=%7.2f "
                     "p99=%7.2f max=%7.2f fps=%5.1f drop=%llu health=%d\n",
                     r.depth * 2, "", qPrintable(r.label),
                     qPrintable(kindName(r)), r.stats.p50, r.stats.p95,
                     r.stats.p99, r.stats.maxV, r.stats.fps,
                     static_cast<unsigned long long>(r.stats.dropped),
                     r.health);
    }
    std::fprintf(stderr,
                 "[TRACE-SELFTEST] validation: nonMonotonic=%llu clockSkew=%llu "
                 "e2e=%llu accounting=%llu duplicate=%llu orphan=%llu "
                 "overflow=%llu abandoned=%llu issues=%d\n",
                 static_cast<unsigned long long>(vs.nonMonotonic),
                 static_cast<unsigned long long>(vs.clockSkew),
                 static_cast<unsigned long long>(vs.e2eMismatch),
                 static_cast<unsigned long long>(vs.accountingMismatch),
                 static_cast<unsigned long long>(vs.duplicateSpans),
                 static_cast<unsigned long long>(vs.orphanSpans),
                 static_cast<unsigned long long>(vs.overflowSpans),
                 static_cast<unsigned long long>(vs.abandonedFrames),
                 int(vs.issues.size()));
    std::fprintf(stderr, "[TRACE-SELFTEST] RESULT: %s (%d failed)\n",
                 failures == 0 ? "PASS" : "FAIL", failures);
    return failures == 0 ? 0 : 1;
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    // Stable identity for QSettings (the Settings window persists the
    // chosen video source and the metrics window across restarts).
    app.setOrganizationName(QStringLiteral("EdgeVision"));
    app.setApplicationName(QStringLiteral("evision_demo"));
    // Single instance: a second launch must not start a parallel
    // GUI/NPU session. QLockFile answers staleness itself (a crashed copy
    // leaves a lock whose PID is gone, Qt clears it on the next tryLock).
    // The refusal is a DIALOG — a .desktop launch has no console.
    // --allow-multi-instance is the hidden escape hatch for verification
    // runs while another copy is on the desk.
    bool allowMultiInstance = false;
    for (int i = 1; i < argc; ++i)
        if (qstrcmp(argv[i], "--allow-multi-instance") == 0)
            allowMultiInstance = true;
    if (!allowMultiInstance) {
        QString lockDir =
            QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        if (lockDir.isEmpty())
            lockDir = QDir::tempPath();
        static QLockFile instanceLock(
            QDir(lockDir).filePath(QStringLiteral("evision-demo.lock")));
        if (!instanceLock.tryLock(100)) {
            qWarning("Edge Vision is already running (lock %s)",
                     qPrintable(instanceLock.fileName()));
            QMessageBox::warning(
                nullptr, QStringLiteral("Edge Vision"),
                QStringLiteral("Edge Vision is already running.\n"
                               "Only one copy can run at a time."));
            return 0;
        }
    }
    // Settings -> Video decode: hardware (Venus V4L2) unless software was
    // chosen. Read once here; the sources re-read it whenever they
    // build a pipeline, so a change applies to the next opened source.
    {
        const QSettings settings(QStringLiteral("EdgeVision"),
                                 QStringLiteral("evision_demo"));
        const QByteArray decodeKey =
            settings.value(QStringLiteral("video/decode"),
                           QStringLiteral("hardware"))
                .toString()
                .toUtf8();
        evision::video::setDecodeMode(
            evision::video::decodeModeFromKey(decodeKey.constData()));
    }
    // Pin-to-dock (the application could not be pinned to the launch
    // panel): GNOME matches a window to a .desktop entry by this
    // id, and only a matched window offers Pin/Unpin on right-click.
    QGuiApplication::setDesktopFileName(QStringLiteral("evision-demo"));
    evision::Theme::apply(app);
    // Warnings/criticals from any module (Qt included) -> Errors console.
    qInstallMessageHandler(evisionMessageHandler);
    // Tag first: every following log line carries the version.
    // appVersion() already carries the leading 'v' ("v0.8").
#ifdef EVISION_HAS_INFERENCE
    evision::inference::diag::setLogTag(
        evision::appVersion().toStdString());
#endif
    // Where this launch came from: env, peers, binary path (see
    // /tmp/evision-launch.log after a failed NPU start).
    logLaunchContext(argc, argv);

    QString shotPath;
    QString menuShotPath;
    QString settingsShotPath;
    QString sourceShotPath;
    // --source-page csi|usb|ip|video|picture: the page the --source-shot
    // capture selects before grabbing (verification runs cannot click).
    QString sourcePageArg;
    // --source-action start|pause|stop|apply: fires Apply on that page
    // (the transport band is retired, Apply is the switch).
    QString sourceActionArg;
    // --source-mode "MJPG:640x480:30": picks a stream on the live USB
    // camera through the same re-open path the row combo drives (a
    // verification run cannot open the painted menu).
    QString sourceModeArg;
    // --error-shot FILE: raise a REAL module fault (a failing V4L2 open)
    // and grab the Errors console — proves the qWarning catch-all hub.
    QString errorShotPath;
    QString camShotPath;
    // --npu-shot FILE: M3 acceptance grab — live source + YOLO overlay +
    // the Profiling→YOLOv8-NPU window, then quit.
    QString npuShotPath;
    // --models-shot FILE: acceptance grab — a live video
    // file window (no LIVE pill) + the Models window (slim rows, taller
    // strip), then quit.
    QString modelsShotPath;
    // --objects-shot FILE: acceptance grab — video window + the live
    // Detected Objects table, then quit.
    QString objectsShotPath;
    // --reid-shot FILE: M5.3 acceptance grab — video window + the live
    // Observed Objects gallery (ReID), then quit.
    QString reidShotPath;
    // --prof-shot FILE: the Profiling desk (two instances, different
    // measurement sources) with synthetic history.
    QString profShotPath;
    // --trace-shot FILE: acceptance — live source + the Frame
    // trace tree-table, desk grab once the 10 s window is populated.
    QString traceShotPath;
    // --status-shot FILE: System Status fed by the REAL /proc and
    // /sys readers — the one acceptance grab with nothing synthetic but
    // the absent video source.
    QString statusShotPath;
    // The desk starts in the FROZEN (WORKING) state by default (starting
    // in the unfrozen mode would be wrong); --ws-live forces the
    // LIVE (config) start.
    bool wsFrozen = true;
    // Desk persistence file: default sits NEXT TO THE
    // EXECUTABLE (inside the project build tree, not in the user home).
    QString deskFile = QCoreApplication::applicationDirPath()
                       + QStringLiteral("/edgevision-desk.json");
    // An explicit --desk-file opts a synthetic run into that desk on
    // purpose (it restores and saves it); without the flag a shot run
    // leaves the user's desk file untouched.
    bool deskExplicit = false;
    // Live camera (empty = none): --camera [device] + --cam-size WxH.
    QString cameraDevice;
    int cameraW = 0;
    int cameraH = 0;
    // File inputs (empty = off): --video-file / --image-file open the
    // corresponding FrameSource before the video windows bind to it.
    QString videoFile;
    QString imageFile;
    // --ip-camera URL: seed a registered IP camera (IP page Apply path).
    QString ipCameraUrl;
    // --ip-creds user:pass / --ip-insecure / --ip-start: the access
    // window's Save, its certificate checkbox and the list's Start button
    // as boot flags (a verification run cannot type or click).
    QString ipCreds;
    bool ipInsecure = false;
    bool ipStart = false;
    bool csiStart = false;   // --csi-start: open the board's CSI-2 sensor
    bool csiDiag = false;    // --csi-diag: print the CSI-2 state and quit
    // 8-vs-10-bit latency matrix: pin the CSI depth
    // and size, echo the metric line to stderr (the Log window does not
    // reach a verification shell) and self-quit after N seconds.
    int csiBitsArg = 0;
    QString csiSizeArg;
    int benchSecs = 0;
    bool metricsEcho = false;
    // --broadcast host[:port] / --broadcast-fps N: Stage 1 GUI broadcast
    // (desk -> Venus H.265 -> RTP/UDP). Compiled only when the module is.
    QString broadcastArg;
    int broadcastFps = 30;
    // --exit-after MS: close the main window after MS (the crash repro hook;
    // a headless run cannot click the close button).
    int exitAfterMs = 0;
    // --snap-shot: press the video window's ⊞ at boot (the same
    // VideoToolbar signal a click emits) and quit once it reports.
    bool snapShot = false;
    // --onvif-scan FILE: run one WS-Discovery pass, write the found
    // cameras to FILE, quit (verification run; the phone/hotspot camera
    // answers only on the host that shares its network).
    QString onvifScanPath;
    // --video-loop: tick the seek-row loop box at boot (verification runs
    // cannot click the desktop; a user click drives the same path).
    bool videoLoop = false;
    // --switch-test "usb2ip[:/dev/videoN]": the crash path without
    // a mouse — open the USB camera through the selection, then Apply the
    // first IP camera (USB -> IP m54 crashed).
    QString switchTestArg;
    // --version: print the application version and quit (verification run;
    // the banner in the Log shows the same string in the GUI).
    bool versionOnly = false;
    // --trace-selftest: synthetic reliability run of the per-frame trace;
    // prints PASS/FAIL to stderr and exits without a window.
    bool traceSelfTest = false;
    // --icon-out FILE: dump the painted app icon as PNG and quit — the
    // launcher entry needs a real image file (pinning to the launch panel
    // requires one; GNOME takes the icon from the .desktop).
    QString iconOutPath;
    // M3: YOLO consumer on the SAME bus as the video windows. Empty model
    // path keeps the consumer off (the demo runs exactly as before).
    QString yoloModel;
    // M5.1: OSNet artifact for ReID (empty = tracked default on disk).
    QString reidModel;
    float yoloConf = 0.25f;
    int yoloThreads = 4;
    // M3 backend: NPU by default (the CPU EP is a
    // reserve, selected explicitly, and NPU never falls back on its own).
    // A persisted Models Backend choice is applied below unless this flag
    // pins one for the run.
    QString yoloBackend = QStringLiteral("npu");
    bool yoloBackendExplicit = false;
    QString yoloQnnRoot;   // empty = discover the staged runtime
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a == QStringLiteral("--screenshot") && i + 1 < argc)
            shotPath = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--menu-shot") && i + 1 < argc)
            menuShotPath = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--settings-shot") && i + 1 < argc)
            settingsShotPath = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--source-shot") && i + 1 < argc)
            sourceShotPath = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--source-page") && i + 1 < argc)
            sourcePageArg = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--source-action") && i + 1 < argc)
            sourceActionArg = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--source-mode") && i + 1 < argc)
            sourceModeArg = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--error-shot") && i + 1 < argc)
            errorShotPath = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--cam-shot") && i + 1 < argc)
            camShotPath = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--npu-shot") && i + 1 < argc)
            npuShotPath = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--models-shot") && i + 1 < argc)
            modelsShotPath = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--objects-shot") && i + 1 < argc)
            objectsShotPath = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--reid-shot") && i + 1 < argc)
            reidShotPath = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--prof-shot") && i + 1 < argc)
            profShotPath = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--trace-shot") && i + 1 < argc)
            traceShotPath = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--status-shot") && i + 1 < argc)
            statusShotPath = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--video-file") && i + 1 < argc)
            videoFile = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--image-file") && i + 1 < argc)
            imageFile = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--ip-camera") && i + 1 < argc)
            ipCameraUrl = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--ip-creds") && i + 1 < argc)
            ipCreds = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--ip-insecure"))
            ipInsecure = true;
        else if (a == QStringLiteral("--ip-direct"))
            g_ipDirectPlayback = true;
        else if (a == QStringLiteral("--ip-start"))
            ipStart = true;
        else if (a == QStringLiteral("--csi-start"))
            csiStart = true;
        else if (a == QStringLiteral("--csi-diag"))
            csiDiag = true;
        else if (a == QStringLiteral("--csi-bits") && i + 1 < argc)
            csiBitsArg = QString::fromLocal8Bit(argv[++i]).toInt();
        else if (a == QStringLiteral("--csi-size") && i + 1 < argc)
            csiSizeArg = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--bench-secs") && i + 1 < argc)
            benchSecs = QString::fromLocal8Bit(argv[++i]).toInt();
        else if (a == QStringLiteral("--exit-after") && i + 1 < argc)
            exitAfterMs = QString::fromLocal8Bit(argv[++i]).toInt();
        else if (a == QStringLiteral("--metrics-echo"))
            metricsEcho = true;
        else if (a == QStringLiteral("--broadcast") && i + 1 < argc)
            broadcastArg = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--broadcast-fps") && i + 1 < argc)
            broadcastFps = QString::fromLocal8Bit(argv[++i]).toInt();
        else if (a == QStringLiteral("--snap-shot"))
            snapShot = true;
        else if (a == QStringLiteral("--shot-delay") && i + 1 < argc)
            g_shotDelayMs = QString::fromLocal8Bit(argv[++i]).toInt();
        else if (a == QStringLiteral("--onvif-scan") && i + 1 < argc)
            onvifScanPath = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--yolo-model") && i + 1 < argc)
            yoloModel = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--yolo-conf") && i + 1 < argc)
            yoloConf = QString::fromLocal8Bit(argv[++i]).toFloat();
        else if (a == QStringLiteral("--yolo-threads") && i + 1 < argc)
            yoloThreads = QString::fromLocal8Bit(argv[++i]).toInt();
        else if (a == QStringLiteral("--yolo-backend") && i + 1 < argc) {
            yoloBackend = QString::fromLocal8Bit(argv[++i]);
            yoloBackendExplicit = true;
        }
        else if (a == QStringLiteral("--yolo-qnn-root") && i + 1 < argc)
            yoloQnnRoot = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--reid-model") && i + 1 < argc)
            reidModel = QString::fromLocal8Bit(argv[++i]);
#ifdef EVISION_HAS_INFERENCE
        else if (a == QStringLiteral("--reid-mode") && i + 1 < argc) {
            const QString m = QString::fromLocal8Bit(argv[++i]);
            if (m == QLatin1String("ema") || m == QLatin1String("multi")
                || m == QLatin1String("v3"))
                g_reidModeOverride = m;
        }
        else if (a == QStringLiteral("--yolo-toggle-test"))
            g_yoloToggleTest = true;
        else if (a == QStringLiteral("--yolo-off"))
            g_yoloOff = true;
        else if (a == QStringLiteral("--reid-claims"))
            g_reidClaims = true;
#endif
        else if (a == QStringLiteral("--track-high") && i + 1 < argc)
            g_trackHighOverride = QString::fromLocal8Bit(argv[++i]).toFloat();
        else if (a == QStringLiteral("--track-low") && i + 1 < argc)
            g_trackLowOverride = QString::fromLocal8Bit(argv[++i]).toFloat();
        else if (a == QStringLiteral("--track-match") && i + 1 < argc)
            g_trackMatchOverride = QString::fromLocal8Bit(argv[++i]).toFloat();
        else if (a == QStringLiteral("--track-buffer") && i + 1 < argc)
            g_trackBufferOverride = QString::fromLocal8Bit(argv[++i]).toInt();
        else if (a == QStringLiteral("--switch-test") && i + 1 < argc)
            switchTestArg = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--video-loop"))
            videoLoop = true;
        else if (a == QStringLiteral("--icon-out") && i + 1 < argc)
            iconOutPath = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--version"))
            versionOnly = true;
        else if (a == QStringLiteral("--trace-selftest"))
            traceSelfTest = true;
        else if (a == QStringLiteral("--desk-file") && i + 1 < argc) {
            deskFile = QString::fromLocal8Bit(argv[++i]);
            deskExplicit = true;
        }
        else if (a == QStringLiteral("--ws-frozen"))
            wsFrozen = true;
        else if (a == QStringLiteral("--ws-live"))
            wsFrozen = false;
        else if (a == QStringLiteral("--camera")) {
            cameraDevice = QStringLiteral("/dev/video9");
            if (i + 1 < argc) {
                const QString next = QString::fromLocal8Bit(argv[i + 1]);
                if (next.startsWith(QLatin1Char('/'))) {
                    cameraDevice = next;
                    ++i;
                }
            }
        } else if (a == QStringLiteral("--cam-size") && i + 1 < argc) {
            const QString spec = QString::fromLocal8Bit(argv[++i]);
            const int x = spec.indexOf(QLatin1Char('x'), Qt::CaseInsensitive);
            bool okW = false;
            bool okH = false;
            if (x > 0) {
                cameraW = spec.left(x).toInt(&okW);
                cameraH = spec.mid(x + 1).toInt(&okH);
            }
            if (!okW || !okH) {
                cameraW = 0;
                cameraH = 0;
            }
        }
        // The legacy keys --ws-preview (workspace desk behind a key),
        // --detach-video and --unpinned (the retired dock console)
        // were removed with the dock layer: the desk is
        // the only mode now and starts without any key.
    }

    // The Models Backend choice is a user decision, not a per-run CLI
    // switch: honor the persisted value unless --yolo-backend pinned one.
    // Boot used to always take NPU, so a user who moved the Backend combo
    // to "CPU (reserve)" got the wedged-DSP failure again on the next
    // launch and saw "the CPU backend does not work either" even though
    // the CPU EP never ran.
    //
    // The persisted CPU may also be the AUTOMATIC fallback (the NPU was
    // wedged and startYolo switched to the reserve). That is not a user
    // choice: Re-ID is NPU-only, so retrying the NPU on boot is the only
    // way it comes back after the DSP recovers (e.g. after a reboot).
    // models/backendExplicit separates the two cases; it is set in the
    // Models menu gesture and cleared by the fallback. Without the marker
    // (older installs) the value is treated as automatic.
    if (!yoloBackendExplicit) {
        QSettings bootQs(QStringLiteral("EdgeVision"),
                         QStringLiteral("evision_demo"));
        const QString saved =
            bootQs.value(QStringLiteral("models/backend"),
                         QStringLiteral("Qualcomm HTP (QNN)"))
                .toString();
        const bool backendExplicit =
            bootQs.value(QStringLiteral("models/backendExplicit"), false)
                .toBool();
        if (saved.compare(QStringLiteral("CPU (reserve)"),
                          Qt::CaseInsensitive)
                == 0
            && backendExplicit) {
            yoloBackend = QStringLiteral("cpu");
        } else if (saved.compare(QStringLiteral("CPU (reserve)"),
                                 Qt::CaseInsensitive)
                   == 0) {
            // Automatic fallback from an earlier run: probe the NPU again.
            // If the DSP is still wedged, startYolo falls back and the
            // auto-CPU state is persisted again (the marker stays clear).
            yoloBackend = QStringLiteral("npu");
            std::fprintf(stderr,
                         "[YOLO] saved CPU backend was an automatic "
                         "fallback; retrying the NPU\n");
        }
    }

    // Version probe: shell redirection captures it even though the
    // Windows build has no console subsystem.
    if (versionOnly) {
        std::fprintf(stderr, "Edge Vision AI Desktop %s\n",
                     qPrintable(evision::appVersion()));
        return 0;
    }
    // CSI-2 connector probe: hardware present vs camera physically
    // connected, printed without any GUI boot (the Input Source CSI-2
    // page shows the same state). Exits 0 either way — the state is the
    // answer, not an application error.
    if (csiDiag) {
        const evision::V4l2FrameSource::CsiHardwareState hw =
            evision::V4l2FrameSource::csiHardwareState();
        std::fprintf(stderr, "CSI-2 hardware: %s\n", qPrintable(hw.details));
        if (hw.status
            != evision::V4l2FrameSource::CsiHardwareState::Status::HardwareAbsent
            && hw.status
            != evision::V4l2FrameSource::CsiHardwareState::Status::Unknown) {
            std::fprintf(stderr, "  media %s: CSIPHY %d, CSID %d, VFE %d\n",
                         qPrintable(hw.media), hw.csiphy, hw.csid, hw.vfe);
            if (!hw.sensors.isEmpty())
                std::fprintf(stderr, "  sensors: %s\n",
                             qPrintable(hw.sensors.join(
                                 QStringLiteral(", "))));
        }
        return 0;
    }
    // The synthetic trace harness comes before any GUI boot, so
    // a broken trace build fails in seconds without touching the desk.
    if (traceSelfTest)
        return runTraceSelfTest();
    if (!iconOutPath.isEmpty()) {
        const bool saved = evision::appIconPixmap(256).save(iconOutPath);
        std::fprintf(stderr, "[ICON] %s -> %s\n",
                     saved ? "saved" : "FAILED", qPrintable(iconOutPath));
        return saved ? 0 : 1;
    }

    // WS-Discovery verification run: the SAME probe/parser the IP page's
    // Discover button uses, reported to a file (a GUI app has no console
    // on Windows) — proves the app's code against a real camera.
    if (!onvifScanPath.isEmpty()) {
        QString scanError;
        const QVector<evision::OnvifDevice> found =
            evision::OnvifDiscovery::discover(2000, &scanError);
        QFile out(onvifScanPath);
        if (out.open(QIODevice::WriteOnly | QIODevice::Truncate
                     | QIODevice::Text)) {
            out.write(QStringLiteral("count=%1 error=%2\n")
                          .arg(found.size()).arg(scanError).toUtf8());
            for (const evision::OnvifDevice& dev : found)
                out.write(QStringLiteral("%1|%2|%3\n")
                              .arg(dev.name, dev.endpoint, dev.address)
                              .toUtf8());
        }
        return 0;
    }

    runWsPreview(shotPath, wsFrozen, deskFile, deskExplicit, menuShotPath,
                 settingsShotPath, sourceShotPath, sourcePageArg,
                 sourceActionArg, sourceModeArg, errorShotPath, camShotPath,
                 npuShotPath, modelsShotPath, objectsShotPath, reidShotPath,
                 profShotPath, traceShotPath,
                 cameraDevice, cameraW, cameraH, videoFile, imageFile,
                 ipCameraUrl, ipCreds, ipInsecure, ipStart, csiStart,
                 videoLoop, csiBitsArg, csiSizeArg, benchSecs, metricsEcho,
                 exitAfterMs, snapShot, switchTestArg, yoloModel, yoloConf,
                 yoloThreads,
                 yoloBackend, yoloQnnRoot, reidModel, statusShotPath,
                 broadcastArg, broadcastFps);
    return app.exec();
}
