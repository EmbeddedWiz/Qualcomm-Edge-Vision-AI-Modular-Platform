#pragma once

#include <QObject>
#include <QString>
#include <QVector>

#include <array>
#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "core/FrameSource.h"
#include "evision/core/FrameBus.h"
#include "evision/core/IFrameSink.h"
#include "evision/inference/OsnetEncoder.h"
#include "evision/inference/ReIdRegistry.h"
#include "evision/inference/YoloDetector.h"
#include "evision/tracking/ByteTracker.h"

namespace evision {

/// One finished inference, marshalled to the GUI thread.
struct YoloPrediction {
    QVector<TrackedObject> objects;  // TRACKED objects (stable ids, M4)
    quint64 busSequence = 0;         // core::FrameBus seq the model ran on
    quint64 frameSequence = 0;       // SOURCE seq (bus re-stamps its own)
    qint64 timestampMs = 0;          // capture stamp of the source frame
    double queueMs = 0.0;            // bus publish -> worker picked the frame
    double inferenceMs = 0.0;        // model forward time (worker clock)
    double trackingMs = 0.0;         // ByteTrack update (same worker)
    double reidMs = 0.0;             // OSNet embeddings done for this frame
    double reidPrepMs = 0.0;         // OSNet preprocessing (bilinear resize)
    double reidEmbedInferMs = 0.0;   // OSNet HTP session->Run time
    int reidEmbeds = 0;              // embeddings run for this frame (<= cap)
    double latencyMs = 0.0;          // capture stamp -> result ready
    qint64 readyMs = 0;              // mono stamp when the result was ready
    // Exact mono-clock stamps per compute stage so the frame trace
    // can draw detect/tracking/reid as separate spans. 0 = stage did not
    // run for this frame (tracking off, no embedding, reused content).
    qint64 publishedMs = 0;          // bus publish stamp of the analysed frame
    qint64 inferenceStartMs = 0, inferenceEndMs = 0;
    qint64 trackingStartMs = 0, trackingEndMs = 0;
    qint64 reidStartMs = 0, reidEndMs = 0;
    int lostTracks = 0;              // ByteTrack buffer size at this frame
    int tentativeTracks = 0;         // 1-frame tracks not yet confirmed
    // Bench-only: exact tracker state incl. Lost tracks, filled
    // only when setLifecycleTraceEnabled(true). Empty in production.
    std::vector<tracking::TrackInfo> lifecycle;
    // True when these objects were NOT recomputed for this frame: the bus
    // carries the same pixel content as the previous inference (content
    // dedupe). The overlay still gets a fresh stamp; the model cost is 0.
    bool reusedContent = false;
};

/// Bench-only: one ReID embedding decision, exactly as it was
/// made by the production registry. Captured on the worker thread; the
/// harness owns the storage. `candidates` is the pruned gallery state the
/// decision used (sorted by cosine), so the offline replay can compare its
/// S0 reproduction with production and then swap policies on the same
/// embedding stream.
struct ReIdTraceEvent {
    quint64 frameSequence = 0;             // SOURCE frame seq
    qint64 timestampMs = 0;                // capture stamp of the frame
    std::int64_t monoMs = 0;               // decision time (steady clock)
    int trackId = 0;
    TrackPhase phase = TrackPhase::Tracked;
    float confidence = 0.0f;
    int cropX = 0, cropY = 0, cropW = 0, cropH = 0;
    int objectId = 0;                      // assigned Object ID
    ReIdState reIdState = ReIdState::None; // mapped verdict for display
    int verdict = 0;                       // 0 New, 1 Matched, 2 Uncertain
    float similarity = 0.0f;
    int candidateId = 0;
    int bestCandidateId = 0;
    float bestSimilarity = 0.0f;
    int secondCandidateId = 0;
    float secondSimilarity = 0.0f;
    int gallerySize = 0;                   // candidates.size() pre-decision
    // Another live track's memo currently carries the best candidate's
    // Object ID (proxy for "claimed by another track"; 0 = none).
    int otherHolderTrackId = 0;
    int memoObjectId = 0;                  // this track's memo before decision
    // Full pre-decision gallery similarity list (sorted, desc).
    std::vector<inference::ReIdCandidate> candidates;
    std::array<float, inference::kOsnetEmbeddingSize> embedding{};
};

/// Live ReID performance snapshot: the meter that separates the
/// CPU preprocessing from the HTP forward pass and tallies the verdicts.
/// Percentiles come from a fixed ring of the most recent embeddings
/// (kReidPerfRing samples); counters are cumulative since startReId().
struct ReIdPerfStats {
    quint64 embeddings = 0;        // embeddings run since ReID start
    quint64 frames = 0;            // frames that ran >= 1 embedding
    int ringN = 0;                 // samples behind the percentiles
    double prepP50Ms = 0.0, prepP95Ms = 0.0;   // bilinear resize, per embed
    double inferP50Ms = 0.0, inferP95Ms = 0.0; // HTP Run, per embed
    // Verdict mix of the fresh embedding decisions.
    quint64 matched = 0, uncertain = 0, newIds = 0;
};

/// M3: YOLO as the FIRST production FrameBus consumer.
///
/// A separate subscription, a separate bounded queue, a bus-owned worker
/// thread (no shared serial executor). It never
/// opens a camera: frames arrive from whatever source the host published —
/// the same one the GUI draws. LatestOnly + depth 1 keeps the model busy on
/// the newest picture instead of replaying a backlog; dropped frames are
/// visible in stats().droppedPolicy.
///
/// Results cross the worker/GUI boundary with one queued invokeMethod (the
/// demo's payload pattern), so the GUI thread only copies a small vector.
class YoloFrameConsumer : public QObject, public evision::core::IFrameSink {
    Q_OBJECT
public:
    explicit YoloFrameConsumer(QObject* parent = nullptr);
    ~YoloFrameConsumer() override;

    /// Loads the model and subscribes. Call on the GUI thread. On failure
    /// nothing is subscribed and *error explains why.
    bool start(core::IFrameBus& bus, const QString& modelPath,
               const inference::YoloConfig& config = {},
               QString* error = nullptr);
    /// Unsubscribes (waits for the worker to go idle) and frees the model.
    void stop();
    /// Toggle-off without destroying the QNN session (a second QNN device
    /// in one process fails with
    /// QNN_DEVICE_ERROR_INVALID_CONFIG, so OFF/ON must reuse the session).
    /// Unsubscribes; the detector stays loaded and warm.
    void pause();
    /// Re-subscribes a paused consumer to the bus it was started on.
    bool resume(QString* error = nullptr);
    [[nodiscard]] bool paused() const
    {
        return m_sub == 0 && m_detector != nullptr;
    }
    [[nodiscard]] bool running() const { return m_sub != 0; }
    [[nodiscard]] QString modelPath() const { return m_modelPath; }
    /// True when the model executes on the Hexagon HTP (QNN EP).
    [[nodiscard]] bool npuActive() const;
    /// "QNN/HTP (... nodes on HTP, ... on CPU), burst" / "CPU (4 threads)".
    [[nodiscard]] QString backendDescription() const;
    [[nodiscard]] const inference::YoloConfig& config() const { return m_config; }

    /// M4: ByteTrack knobs. Thread-safe (the tracker copies the config on
    /// the next frame), so the Settings dialog may push live changes.
    void setTrackingConfig(const tracking::Config& config);
    [[nodiscard]] tracking::Config trackingConfig() const;
    [[nodiscard]] tracking::Stats trackingStats() const;

    // ---------------------------------------------------------------- //
    // M5.2 independent module toggles. Detection is the detection stage
    // itself (start/stop), tracking and ReID are OPTIONAL stages on top:
    //   - tracking OFF does not stop YOLO: raw detections flow through
    //     with objectId 0 (no tracking id — nothing is being tracked);
    //   - ReID OFF stops embedding/polling the gallery: no crops are
    //     taken, no HTP time is spent, the gallery is untouched;
    //   - either may be flipped at any moment, worker-safe.
    // ---------------------------------------------------------------- //
    void setTrackingEnabled(bool enabled);
    [[nodiscard]] bool trackingEnabled() const
    {
        return m_trackingEnabled.load(std::memory_order_relaxed);
    }

    /// Load the OSNet encoder next to the running detector (both use the
    /// one QNN/HTP session per process). Does NOT enable the stage.
    bool startReId(const QString& modelPath,
                   const inference::OsnetConfig& config = {},
                   QString* error = nullptr);
    /// Free the encoder and the gallery (teardown / new stream).
    void stopReId();
    void setReIdEnabled(bool enabled);
    [[nodiscard]] bool reIdEnabled() const
    {
        return m_reIdEnabled.load(std::memory_order_relaxed)
               && reIdLoaded();
    }
    [[nodiscard]] bool reIdLoaded() const;
    [[nodiscard]] QString reIdBackendDescription() const;
    void setReIdConfig(const inference::ReIdConfig& config);
    [[nodiscard]] inference::ReIdConfig reIdConfig() const;
    /// Gallery snapshot (Object ID, TTL-filtered), newest state for the
    /// Observed Objects window. Safe from the GUI thread.
    [[nodiscard]] std::vector<inference::ReIdObjectInfo> observedObjects() const;
    /// S2 counters: refusals / high-cosine refusals / claim
    /// takeovers / violations / current claims. Zero with the flag off.
    [[nodiscard]] inference::ReIdOwnershipStats reIdOwnershipStats() const;
    /// MultiImage counters: TTL/cap evictions, admissions, refreshes,
    /// replacements, prefilter runs, mode resets. Shown by the GUI.
    [[nodiscard]] inference::ReIdGalleryStats reIdGalleryStats() const;
    /// Worker-side ReID meter: embedding rate counters, prep vs
    /// HTP percentiles, verdict mix. Safe from the GUI thread.
    [[nodiscard]] ReIdPerfStats reIdPerfStats() const;

    /// Bench-only: receive every ReID embedding decision on the
    /// worker thread. Empty by default — production never installs one.
    void setReIdTraceCallback(
        std::function<void(const ReIdTraceEvent&)> fn);
    /// Bench-only: add the exact tracker state (incl. Lost) to
    /// each prediction. Off by default.
    void setLifecycleTraceEnabled(bool enabled)
    {
        m_lifecycleTrace.store(enabled, std::memory_order_relaxed);
    }
    [[nodiscard]] core::SubscriptionStats stats() const;
    [[nodiscard]] quint64 processed() const
    {
        return m_processed.load(std::memory_order_relaxed);
    }
    /// Frames answered from the last prediction (same contentSerial) — the
    /// model did not run. A still picture on a synthetic clock lands here.
    [[nodiscard]] quint64 reused() const
    {
        return m_reused.load(std::memory_order_relaxed);
    }

    // IFrameSink — runs on the subscription's own worker thread.
    void onFrame(std::shared_ptr<const core::Frame> frame) override;

signals:
    void predictionReady(const evision::YoloPrediction& prediction);

private:
    core::SubscriptionId subscribeFresh();
    /// M5 stage: embed the candidate persons of this frame into the
    /// gallery and annotate prediction.objects. Worker thread.
    void runReIdStage(const core::Frame& frame,
                      QVector<TrackedObject>* objects,
                      YoloPrediction* prediction,
                      std::int64_t nowMs);
    /// S2: derive NEW/ACTIVATED/REACTIVATED/LOST/REMOVED from
    /// the exact tracker snapshot (same diff as repeat_bench) and feed the
    /// registry. Must run after the tracker update, before this frame's
    /// observe() calls. Worker thread.
    void feedLifecycle(const std::vector<tracking::TrackInfo>& infos,
                       std::int64_t nowMs);
    /// v3: attach a 64x128 JPEG of the crop as the gallery view image.
    /// Worker thread; no-op outside v3 mode.
    void storeViewThumbnail(const std::uint8_t* bits, int stride, int x,
                            int y, int w, int h, int imgW, int imgH,
                            int objectId, int viewIndex);

    core::IFrameBus* m_bus = nullptr;
    core::SubscriptionId m_sub = 0;
    std::unique_ptr<inference::YoloDetector> m_detector;
    std::unique_ptr<tracking::ByteTracker> m_tracker;
    inference::YoloConfig m_config;
    QString m_modelPath;
    std::atomic<quint64> m_processed{0};
    std::atomic<quint64> m_reused{0};
    std::atomic<bool> m_trackingEnabled{true};
    std::atomic<bool> m_reIdEnabled{false};
    // Mirror of ReIdConfig::lifecycleClaims so the per-frame path
    // avoids locking the registry just to read the flag.
    std::atomic<bool> m_reIdClaims{false};
    // Track state from the previous frame's snapshot (worker only), the
    // exact source of the lifecycle events — same diff as repeat_bench.
    std::map<int, int> m_lifePrev;

    // M5 ReID: the encoder is created/loaded on the GUI thread and the
    // worker keeps a shared_ptr copy per frame, so stopReId() during a
    // frame cannot free it under the inference call.
    // mutable: the const getters (reIdLoaded, backend description,
    // observedObjects) take this lock from the GUI thread.
    mutable std::mutex m_reidMutex;
    std::shared_ptr<inference::OsnetEncoder> m_reidEncoder;
    QString m_reidModelPath;
    inference::ReIdRegistry m_reidRegistry;
    // Per-track embedding throttle (worker thread only).
    std::unordered_map<int, std::int64_t> m_lastEmbedMs;
    std::int64_t m_lastDetEmbedMs = 0;   // tracking-off fallback cadence
    int m_lastReidTrackId = 0;           // last track an embedding ran for
    // Last ReID annotation per TRACKING id, so the chip persists between
    // embeddings (an embedding only runs about once a second per track).
    struct TrackReIdMemo {
        int objectId = 0;
        float similarity = 0.0f;
        ReIdState state = ReIdState::None;
        std::int64_t lastMs = 0;
    };
    std::unordered_map<int, TrackReIdMemo> m_trackReId;
    bool m_reidErrorLogged = false;   // one log line per failure streak

    // Bench-only trace. All null/false in production.
    std::function<void(const ReIdTraceEvent&)> m_reIdTrace;
    std::atomic<bool> m_lifecycleTrace{false};
    std::vector<inference::ReIdCandidate> m_lastTraceCandidates;  // worker only

    // ReID meter. The worker appends once per frame that ran
    // embeddings; the GUI reads a snapshot. A fixed ring keeps the
    // percentiles bounded (no growth over a long run).
    static constexpr std::size_t kReidPerfRing = 512;
    mutable std::mutex m_reidPerfMutex;
    std::deque<double> m_reidPrepRing;
    std::deque<double> m_reidInferRing;
    quint64 m_reidPerfEmbeds = 0;
    quint64 m_reidPerfFrames = 0;
    quint64 m_reidPerfMatched = 0;
    quint64 m_reidPerfUncertain = 0;
    quint64 m_reidPerfNew = 0;

    // Content dedupe: the last inference keyed by core::Frame::contentSerial
    // (worker thread only — no lock needed).
    std::uint64_t m_lastContentSerial = 0;
    bool m_hasLast = false;
    YoloPrediction m_lastPrediction;
};

} // namespace evision

// Qt registers metatypes at global scope (a specialization inside the
// namespace is rejected by GCC: "outside its namespace must use a
// nested-name-specifier").
Q_DECLARE_METATYPE(evision::YoloPrediction)
