#include "inference/YoloFrameConsumer.h"

#include "evision/inference/RuntimeDiagnostics.h"

#include <QBuffer>
#include <QByteArray>
#include <QImage>
#include <QMetaObject>
#include <QMetaType>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

namespace evision {
namespace {

// Lifecycle breadcrumbs for the intermittent NPU failures: ON/OFF
// toggles, resumes of parked sessions, and every load
// outcome land in stderr and /tmp/evision-launch.log with the build tag.
// State transitions only — no periodic lines.
void logEvent(const std::string& text)
{
    const std::string tag = inference::diag::logTag();
    std::fprintf(stderr, "[YOLO] %s%s\n", tag.empty() ? "" : (tag + " ").c_str(),
                 text.c_str());
    inference::diag::appendLaunchLog("[consumer] " + text);
}

double msBetween(std::chrono::steady_clock::time_point a,
                 std::chrono::steady_clock::time_point b)
{
    return std::chrono::duration<double, std::milli>(b - a).count();
}

// Nearest-rank percentile of a small ring (copy + sort; the ring is
// bounded by kReidPerfRing, so this stays allocation-cheap at 2 Hz).
double ringPercentile(const std::deque<double>& ring, double q)
{
    if (ring.empty())
        return 0.0;
    std::deque<double> sorted(ring);
    std::sort(sorted.begin(), sorted.end());
    const std::size_t n = sorted.size();
    std::size_t i = static_cast<std::size_t>(
        std::clamp(std::ceil(q * double(n)) - 1.0, 0.0, double(n - 1)));
    return sorted[i];
}

// V3 crop context. The registry is Qt-free, so the geometric and
// photometric measurements happen here. A dirty crop may still re-attach
// a known person, but it never teaches the gallery.
bool cleanCropForV3(int x, int y, int w, int h, int imgW, int imgH,
                    const QVector<TrackedObject>& objects, int self)
{
    // An edge-clipped silhouette keeps only part of the clothing pattern.
    constexpr int kEdge = 2;
    if (x < kEdge || y < kEdge || x + w > imgW - kEdge
        || y + h > imgH - kEdge)
        return false;
    // Degenerate geometry (lying down, a merged blob).
    const float ar = static_cast<float>(w) / static_cast<float>(h);
    if (ar < 0.12f || ar > 8.0f)
        return false;
    // A crop mixing two people teaches a fused pattern; refuse it.
    const float ax0 = float(x), ay0 = float(y);
    const float ax1 = float(x + w), ay1 = float(y + h);
    const float area = static_cast<float>(w) * static_cast<float>(h);
    for (int j = 0; j < objects.size(); ++j) {
        if (j == self)
            continue;
        const TrackedObject& p = objects[j];
        if (p.type != ObjectType::Person || p.phase == TrackPhase::Lost)
            continue;
        const float ix = std::max(
            0.0f, std::min(ax1, float(p.box.right()))
                      - std::max(ax0, float(p.box.left())));
        const float iy = std::max(
            0.0f, std::min(ay1, float(p.box.bottom()))
                      - std::max(ay0, float(p.box.top())));
        const float inter = ix * iy;
        const float uni = area
                          + float(p.box.width()) * float(p.box.height())
                          - inter;
        if (uni > 0.0f && inter / uni >= 0.25f)
            return false;
    }
    return true;
}

// Mean crop brightness 0..1 (BT.601 luma, sparse 16x16 grid). < 0 means
// "unknown": the illumination admission trigger stays off.
float meanCropLuma(const std::uint8_t* bits, int stride, int x, int y,
                   int w, int h)
{
    if (bits == nullptr || w <= 0 || h <= 0)
        return -1.0f;
    const int sx = std::max(1, w / 16);
    const int sy = std::max(1, h / 16);
    double sum = 0.0;
    int n = 0;
    for (int yy = y; yy < y + h; yy += sy) {
        const std::uint8_t* row =
            bits + static_cast<std::size_t>(yy) * std::size_t(stride);
        for (int xx = x; xx < x + w; xx += sx) {
            const std::uint8_t* p =
                row + static_cast<std::size_t>(xx) * 4u;   // BGRA32
            sum += 0.114 * double(p[0]) + 0.587 * double(p[1])
                   + 0.299 * double(p[2]);
            ++n;
        }
    }
    return n > 0 ? float(sum / double(n) / 255.0) : -1.0f;
}

// COCO class -> the palette the video overlay already understands.
ObjectType mapClass(int classId)
{
    switch (classId) {
    case 0:  return ObjectType::Person;
    case 1:  return ObjectType::Bicycle;
    case 2:  // car
    case 3:  // motorcycle
    case 5:  // bus
    case 7:  // truck
        return ObjectType::Vehicle;
    default: return ObjectType::Other;
    }
}

} // namespace

YoloFrameConsumer::YoloFrameConsumer(QObject* parent)
    : QObject(parent)
    , m_tracker(std::make_unique<tracking::ByteTracker>())
{
    qRegisterMetaType<evision::YoloPrediction>("evision::YoloPrediction");
}

YoloFrameConsumer::~YoloFrameConsumer()
{
    stop();
}

bool YoloFrameConsumer::start(core::IFrameBus& bus, const QString& modelPath,
                              const inference::YoloConfig& config,
                              QString* error)
{
    stop();

    logEvent("start: model=" + modelPath.toStdString() + " backend="
             + (config.backend == inference::YoloConfig::Backend::Npu ? "npu"
                                                                      : "cpu"));
    auto detector = std::make_unique<inference::YoloDetector>();
    std::string err;
    if (!detector->load(modelPath.toStdString(), config, &err)) {
        if (error)
            *error = QString::fromStdString(err);
        logEvent("start failed: " + err);
        return false;
    }

    m_detector = std::move(detector);
    m_config = m_detector->config();
    m_modelPath = modelPath;
    m_bus = &bus;
    m_hasLast = false;   // a new session always infers its first frame
    m_lastContentSerial = 0;
    m_tracker->reset();  // ids from a previous stream/burst must not leak in
    m_lastEmbedMs.clear();
    m_trackReId.clear();
    m_lifePrev.clear();
    m_lastDetEmbedMs = 0;
    m_lastReidTrackId = 0;
    m_reidRegistry.clear();  // a new stream starts a new gallery
    m_sub = subscribeFresh();
    logEvent("start ok: " + m_detector->backendDescription()
             + " sub=" + std::to_string(m_sub));
    return true;
}

core::SubscriptionId YoloFrameConsumer::subscribeFresh()
{
    core::SubscriptionOptions options;
    // Only the newest frame is worth inferring on: the model is slower than
    // capture, so a backlog would just replay old scenes. The bus coalesces
    // and counts what it dropped (stats().droppedPolicy).
    options.policy = core::DropPolicy::LatestOnly;
    options.queueDepth = 1;
    // Below the GUI subscription (10): under load the picture wins and the
    // model takes the drop, never the other way round.
    options.priority = -5;
    return m_bus->subscribe(this, options);
}

void YoloFrameConsumer::pause()
{
    // Same wait as stop(), but the detector keeps its HTP session: QNN
    // cannot create a second device in the same process, so re-enabling
    // the toggle must reuse this one.
    if (m_sub != 0 && m_bus != nullptr)
        m_bus->unsubscribe(m_sub);
    m_sub = 0;
    m_hasLast = false;   // resume must infer the current picture again
    logEvent("pause: detector kept, npu="
             + std::string(npuActive() ? "yes" : "no"));
}

bool YoloFrameConsumer::resume(QString* error)
{
    if (m_detector == nullptr || m_bus == nullptr) {
        if (error)
            *error = QStringLiteral("no loaded model to resume");
        logEvent("resume refused: no loaded model");
        return false;
    }
    if (m_sub != 0)
        return true;
    m_tracker->reset();   // a resumed toggle starts a fresh tracking session
    m_lifePrev.clear();
    m_reidRegistry.resetOwnership();   // ids are re-issued from 1
    m_hasLast = false;
    m_sub = subscribeFresh();
    logEvent("resume ok: " + m_detector->backendDescription()
             + " sub=" + std::to_string(m_sub));
    return true;
}

void YoloFrameConsumer::stop()
{
    // unsubscribe() retires the worker and waits for it to go idle, so the
    // detector is safe to free right after. Only a live detector is news;
    // the destructor path calls this too and must stay silent.
    if (m_detector != nullptr)
        logEvent("stop: detector freed, npu="
                 + std::string(npuActive() ? "yes" : "no"));
    if (m_sub != 0 && m_bus != nullptr)
        m_bus->unsubscribe(m_sub);
    m_sub = 0;
    m_bus = nullptr;
    m_detector.reset();
    m_hasLast = false;
}

core::SubscriptionStats YoloFrameConsumer::stats() const
{
    if (m_sub == 0 || m_bus == nullptr)
        return {};
    return m_bus->stats(m_sub);
}

bool YoloFrameConsumer::npuActive() const
{
    return m_detector != nullptr && m_detector->npuActive();
}

QString YoloFrameConsumer::backendDescription() const
{
    return m_detector
               ? QString::fromStdString(m_detector->backendDescription())
               : QStringLiteral("not loaded");
}

void YoloFrameConsumer::setTrackingConfig(const tracking::Config& config)
{
    // The tracker copies this at the next update(); no lock dance here.
    m_tracker->setConfig(config);
    logEvent("tracking: high=" + std::to_string(config.highThreshold)
             + " low=" + std::to_string(config.lowThreshold)
             + " match=" + std::to_string(config.matchThreshold)
             + " buffer=" + std::to_string(config.trackBuffer));
}

tracking::Config YoloFrameConsumer::trackingConfig() const
{
    return m_tracker->config();
}

tracking::Stats YoloFrameConsumer::trackingStats() const
{
    return m_tracker->stats();
}

void YoloFrameConsumer::setTrackingEnabled(bool enabled)
{
    if (m_trackingEnabled.exchange(enabled, std::memory_order_relaxed)
        == enabled)
        return;
    if (enabled) {
        // A fresh tracking session: ids from before the toggle must not
        // reappear on unrelated people.
        m_tracker->reset();
        m_lifePrev.clear();
        m_reidRegistry.resetOwnership();   // ids are re-issued from 1
        m_hasLast = false;
    } else {
        m_tracker->reset();
        m_trackReId.clear();
        m_lastEmbedMs.clear();
        m_lifePrev.clear();
        m_reidRegistry.resetOwnership();
        m_hasLast = false;
    }
    logEvent(std::string("tracking ") + (enabled ? "on" : "off"));
}

bool YoloFrameConsumer::startReId(const QString& modelPath,
                                  const inference::OsnetConfig& config,
                                  QString* error)
{
    logEvent("reid start: model=" + modelPath.toStdString());
    // The OSNet encoder rides the SAME staged QNN runtime as the detector:
    // an empty root means "wherever the detector found it".
    inference::OsnetConfig cfg = config;
    if (cfg.qnnRoot.empty())
        cfg.qnnRoot = m_config.qnnRoot;
    auto encoder = std::make_shared<inference::OsnetEncoder>();
    std::string err;
    if (!encoder->load(modelPath.toStdString(), cfg, &err)) {
        if (error)
            *error = QString::fromStdString(err);
        logEvent("reid start failed: " + err);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_reidMutex);
        m_reidEncoder = encoder;
        m_reidModelPath = modelPath;
    }
    m_reidRegistry.clear();
    m_trackReId.clear();
    m_lifePrev.clear();
    m_lastEmbedMs.clear();
    m_lastDetEmbedMs = 0;
    m_lastReidTrackId = 0;
    m_hasLast = false;   // the next frame must carry the new annotations
    {
        std::lock_guard<std::mutex> lock(m_reidPerfMutex);
        m_reidPrepRing.clear();
        m_reidInferRing.clear();
        m_reidPerfEmbeds = m_reidPerfFrames = 0;
        m_reidPerfMatched = m_reidPerfUncertain = m_reidPerfNew = 0;
    }
    logEvent("reid start ok: " + encoder->backendDescription());
    return true;
}

void YoloFrameConsumer::stopReId()
{
    {
        std::lock_guard<std::mutex> lock(m_reidMutex);
        if (m_reidEncoder)
            logEvent("reid stop: encoder freed");
        m_reidEncoder.reset();
        m_reidModelPath.clear();
    }
    m_reIdEnabled.store(false, std::memory_order_relaxed);
    m_reidRegistry.clear();
    m_trackReId.clear();
    m_lifePrev.clear();
    m_lastEmbedMs.clear();
    m_lastDetEmbedMs = 0;
    m_lastReidTrackId = 0;
    m_hasLast = false;
    std::lock_guard<std::mutex> lock(m_reidPerfMutex);
    m_reidPrepRing.clear();
    m_reidInferRing.clear();
    m_reidPerfEmbeds = m_reidPerfFrames = 0;
    m_reidPerfMatched = m_reidPerfUncertain = m_reidPerfNew = 0;
}

void YoloFrameConsumer::setReIdEnabled(bool enabled)
{
    // Gallery survives ON/OFF: the people in the scene did not change;
    // only the CPU/HTP work stops. A disabled stage takes no crops and
    // spends no HTP time (a module that is off must not keep
    // draining resources).
    m_reIdEnabled.store(enabled, std::memory_order_relaxed);
    m_hasLast = false;   // re-annotate the very next frame
    logEvent(std::string("reid ") + (enabled ? "on" : "off"));
}

bool YoloFrameConsumer::reIdLoaded() const
{
    std::lock_guard<std::mutex> lock(m_reidMutex);
    return m_reidEncoder != nullptr && m_reidEncoder->loaded();
}

QString YoloFrameConsumer::reIdBackendDescription() const
{
    std::lock_guard<std::mutex> lock(m_reidMutex);
    return m_reidEncoder
               ? QString::fromStdString(m_reidEncoder->backendDescription())
               : QStringLiteral("not loaded");
}

void YoloFrameConsumer::setReIdConfig(const inference::ReIdConfig& config)
{
    m_reidRegistry.setConfig(config);
    // The flag is read per frame from an atomic; a toggle also
    // drops the lifecycle diff so a stale snapshot cannot fire bogus
    // REACTIVATED/LOST events into the new ownership state.
    const bool claims = m_reIdClaims.exchange(
        config.lifecycleClaims, std::memory_order_relaxed);
    if (claims != config.lifecycleClaims)
        m_lifePrev.clear();
    const char* mode =
        config.galleryMode == inference::GalleryMode::V3
            ? "v3"
            : config.galleryMode == inference::GalleryMode::MultiImage
                  ? "multi-image"
                  : "ema";
    logEvent("reid thresholds: mode=" + std::string(mode)
             + " match=" + std::to_string(config.matchThreshold)
             + " uncertain=" + std::to_string(config.uncertainThreshold)
             + " claims=" + (config.lifecycleClaims ? "on" : "off"));
    if (config.galleryMode == inference::GalleryMode::V3) {
        logEvent("reid v3: single_obs="
                 + std::to_string(config.v3AdoptSingleObsCos)
                 + " two_obs=" + std::to_string(config.v3AdoptTwoObsCos)
                 + " provisional_obs="
                 + std::to_string(config.v3ProvisionalObs)
                 + " views=" + std::to_string(config.viewsPerId)
                 + " cap=" + std::to_string(config.maxObjects)
                 + " ttl_ms=" + std::to_string(config.ttlMs)
                 + " budget_mb="
                 + std::to_string(config.v3MemoryBudgetBytes / (1024 * 1024)));
    }
    if (config.galleryMode == inference::GalleryMode::MultiImage) {
        logEvent("reid multi-image: k=" + std::to_string(config.prototypesPerId)
                 + " topk=" + std::to_string(config.scoreTopK)
                 + " qgate=" + std::to_string(config.qualityGate)
                 + " novelty=" + std::to_string(config.noveltyCos)
                 + " cap=" + std::to_string(config.maxObjects)
                 + " ttl_ms=" + std::to_string(config.ttlMs)
                 + " prefilter=" + std::to_string(config.scorePrefilter));
    }
}

inference::ReIdConfig YoloFrameConsumer::reIdConfig() const
{
    return m_reidRegistry.config();
}

inference::ReIdOwnershipStats YoloFrameConsumer::reIdOwnershipStats() const
{
    return m_reidRegistry.ownershipStats();
}

inference::ReIdGalleryStats YoloFrameConsumer::reIdGalleryStats() const
{
    return m_reidRegistry.galleryStats();
}

ReIdPerfStats YoloFrameConsumer::reIdPerfStats() const
{
    std::lock_guard<std::mutex> lock(m_reidPerfMutex);
    ReIdPerfStats s;
    s.embeddings = m_reidPerfEmbeds;
    s.frames = m_reidPerfFrames;
    s.ringN = int(m_reidPrepRing.size());
    s.matched = m_reidPerfMatched;
    s.uncertain = m_reidPerfUncertain;
    s.newIds = m_reidPerfNew;
    s.prepP50Ms = ringPercentile(m_reidPrepRing, 0.50);
    s.prepP95Ms = ringPercentile(m_reidPrepRing, 0.95);
    s.inferP50Ms = ringPercentile(m_reidInferRing, 0.50);
    s.inferP95Ms = ringPercentile(m_reidInferRing, 0.95);
    return s;
}

std::vector<inference::ReIdObjectInfo>
YoloFrameConsumer::observedObjects() const
{
    return m_reidRegistry.snapshot(monoMsNow());
}

void YoloFrameConsumer::setReIdTraceCallback(
    std::function<void(const ReIdTraceEvent&)> fn)
{
    // Bench-only: the registry only pays the candidate scan
    // while a harness is attached; production keeps a null hook.
    m_reIdTrace = std::move(fn);
    if (m_reIdTrace) {
        m_reidRegistry.setTraceHook(
            [this](const inference::ReIdObservationTrace& t) {
                m_lastTraceCandidates = t.candidates;
            });
    } else {
        m_reidRegistry.setTraceHook(nullptr);
        m_lastTraceCandidates.clear();
    }
}

void YoloFrameConsumer::onFrame(std::shared_ptr<const core::Frame> frame)
{
    if (!frame || !m_detector)
        return;

    // Content dedupe (a picture imitating a video stream
    // was re-inferred 30x/s and the GUI craw) — the same pixels as the last
    // inference reuse that result. The cached prediction still crosses the
    // worker -> GUI hop, so the overlay keeps a fresh stamp and never stales
    // while the stream runs; only model time is saved.
    if (frame->contentSerial != 0 && m_hasLast
        && frame->contentSerial == m_lastContentSerial) {
        YoloPrediction reused = m_lastPrediction;
        reused.reusedContent = true;
        reused.busSequence = frame->sequenceNumber;
        reused.readyMs = monoMsNow();
        reused.publishedMs = frame->publishedNs > 0
                                 ? frame->publishedNs / 1'000'000
                                 : 0;
        // The copied stage stamps belong to the OLD frame; a trace must not
        // attribute that compute to this one (dedupe saved the work).
        reused.inferenceStartMs = reused.inferenceEndMs = 0;
        reused.trackingStartMs = reused.trackingEndMs = 0;
        reused.reidStartMs = reused.reidEndMs = 0;
        reused.reidPrepMs = reused.reidEmbedInferMs = 0;
        reused.queueMs = frame->publishedNs > 0
                             ? double(reused.readyMs)
                                   - double(frame->publishedNs) / 1.0e6
                             : 0.0;
        reused.latencyMs = frame->timestampNs > 0
                               ? double(reused.readyMs)
                                     - double(frame->timestampNs) / 1.0e6
                               : reused.inferenceMs;
        m_reused.fetch_add(1, std::memory_order_relaxed);
        QMetaObject::invokeMethod(
            this, [this, reused] { emit predictionReady(reused); },
            Qt::QueuedConnection);
        return;
    }

    const qint64 detectStartMs = monoMsNow();
    const auto t0 = std::chrono::steady_clock::now();
    const auto detections = m_detector->detect(*frame);
    const auto t1 = std::chrono::steady_clock::now();
    const qint64 detectEndMs = monoMsNow();

    YoloPrediction prediction;
    prediction.busSequence = frame->sequenceNumber;
    prediction.publishedMs = frame->publishedNs > 0
                                 ? frame->publishedNs / 1'000'000
                                 : 0;
    prediction.inferenceStartMs = detectStartMs;
    prediction.inferenceEndMs = detectEndMs;
    // Source stamps (not the bus re-stamping) — the tracker timeline keys
    // off the capture frame, exactly like the Detection struct it consumes.
    prediction.frameSequence =
        detections.empty() ? frame->sequenceNumber
                           : detections.front().frameSequence;
    prediction.timestampMs =
        detections.empty()
            ? (frame->timestampNs > 0 ? frame->timestampNs / 1'000'000 : 0)
            : detections.front().timestampMs;
    prediction.inferenceMs = msBetween(t0, t1);

    // M4: ByteTrack runs here, on the same worker, AFTER the model — the
    // detection stage stays QNN/HTP and untouched, tracking is CPU-only and
    // Qt-free. Skipped inference frames are predicted through inside the
    // tracker (it advances its frame id by the source delta), so ids and
    // the buffer keep a real timeline when the model cannot keep up.
    //
    // M5.2: the tracker is an OPTIONAL stage. With it switched off the raw
    // detections flow through unchanged (objectId 0 — nothing is tracked);
    // the detection model itself is never affected by this toggle.
    // Exact tracker snapshot for this frame: the bench trace and/or the
    // lifecycle ownership feed. Empty when neither is asked for.
    std::vector<tracking::TrackInfo> trackInfos;
    if (m_trackingEnabled.load(std::memory_order_relaxed)) {
        std::vector<tracking::Detection> trackerInput;
        trackerInput.reserve(detections.size());
        for (const inference::Detection& d : detections) {
            tracking::Detection td;
            td.box = {d.x, d.y, d.w, d.h};
            td.score = static_cast<float>(d.confidence);
            td.classId = d.classId;
            trackerInput.push_back(td);
        }
        const qint64 trackStartMs = monoMsNow();
        const auto t2 = std::chrono::steady_clock::now();
        const std::vector<tracking::Track> tracks =
            m_tracker->update(trackerInput, prediction.frameSequence,
                              prediction.timestampMs);
        const auto t3 = std::chrono::steady_clock::now();
        const qint64 trackEndMs = monoMsNow();
        prediction.trackingMs = msBetween(t2, t3);
        prediction.trackingStartMs = trackStartMs;
        prediction.trackingEndMs = trackEndMs;

        prediction.objects.reserve(static_cast<int>(tracks.size()));
        for (const tracking::Track& t : tracks) {
            TrackedObject o;
            o.objectId = t.trackId;  // STABLE across frames (was per-frame)
            o.type = mapClass(t.classId);
            o.box = QRectF(t.box.x, t.box.y, t.box.w, t.box.h);
            o.confidence = t.score;
            o.label = QString::fromStdString(m_detector->label(t.classId));
            switch (t.state) {
            case tracking::TrackState::Tentative:
                o.phase = TrackPhase::Tentative;
                break;
            case tracking::TrackState::Lost:
                o.phase = TrackPhase::Lost;
                break;
            default:
                o.phase = TrackPhase::Tracked;
                break;
            }
            o.trail.reserve(static_cast<int>(t.trail.size()));
            for (const tracking::Point& pt : t.trail)
                o.trail.push_back(QPointF(pt.x, pt.y));
            prediction.objects.push_back(o);
        }
        const tracking::Stats trackerStats = m_tracker->stats();
        prediction.lostTracks = trackerStats.lost;
        prediction.tentativeTracks = trackerStats.tentative;
        // Exact state incl. Lost tracks. The bench-only trace forwards it
        // to the harness; the lifecycle diff needs it too. Both read the
        // same snapshot.
        if (m_lifecycleTrace.load(std::memory_order_relaxed)
            || m_reIdClaims.load(std::memory_order_relaxed))
            trackInfos = m_tracker->trackInfos();
        if (m_lifecycleTrace.load(std::memory_order_relaxed))
            prediction.lifecycle = trackInfos;
    } else {
        prediction.trackingMs = 0.0;
        prediction.objects.reserve(static_cast<int>(detections.size()));
        for (const inference::Detection& d : detections) {
            TrackedObject o;
            o.objectId = 0;   // no tracking id: tracking is off
            o.type = mapClass(d.classId);
            o.box = QRectF(d.x, d.y, d.w, d.h);
            o.confidence = d.confidence;
            o.label = QString::fromStdString(m_detector->label(d.classId));
            o.phase = TrackPhase::Tracked;
            prediction.objects.push_back(o);
        }
    }

    // M5.1: ReID after detection/tracking, on this same worker. It only
    // adds annotations + gallery observations; detection and tracking data
    // above are what they would be with ReID off.
    //
    // The ordering matches the replay: the tracker update precedes the
    // lifecycle events of this frame, and those precede its decisions.
    // One clock read serves both so events and observe() share the stamp.
    const std::int64_t reidNowMs = monoMsNow();
    if (m_reIdClaims.load(std::memory_order_relaxed))
        feedLifecycle(trackInfos, reidNowMs);
    runReIdStage(*frame, &prediction.objects, &prediction, reidNowMs);
    // Block boundary: how long the frame sat in the
    // bus/executor queue before this worker got it.
    prediction.queueMs = frame->publishedNs > 0
                             ? double(monoMsNow())
                                   - double(frame->publishedNs) / 1.0e6
                             : 0.0;
    // Stamped AFTER tracking so "capture -> result" includes the tracker.
    prediction.readyMs = monoMsNow();
    // End-to-end from the capture stamp (kernel clock == steady clock on
    // Linux, see monoMsNow) so GUI and model latency compare directly.
    prediction.latencyMs = frame->timestampNs > 0
                               ? double(prediction.readyMs)
                                     - double(frame->timestampNs) / 1.0e6
                               : prediction.inferenceMs + prediction.trackingMs;
    m_processed.fetch_add(1, std::memory_order_relaxed);
    // Remember this result as the answer for identical content.
    m_lastPrediction = prediction;
    m_lastContentSerial = frame->contentSerial;
    m_hasLast = true;


    // Worker -> GUI: one queued hop on this object's thread; the lambda is
    // dropped if the consumer is destroyed first.
    QMetaObject::invokeMethod(
        this, [this, prediction] { emit predictionReady(prediction); },
        Qt::QueuedConnection);
}

// S2: the same transition rules repeat_bench writes to life.csv,
// so the production ownership feed is bit-identical to the offline replay
// the policy was validated on. The snapshot is the single source: Lost
// tracks are never emitted by update(), an absent id is REMOVED (buffer
// expiry and duplicate suppression both retire an id for good).
void YoloFrameConsumer::feedLifecycle(
    const std::vector<tracking::TrackInfo>& infos, std::int64_t nowMs)
{
    std::set<int> present;
    for (const tracking::TrackInfo& t : infos) {
        present.insert(t.trackId);
        const int st = int(t.state);
        const auto it = m_lifePrev.find(t.trackId);
        inference::TrackLifecycle event =
            inference::TrackLifecycle::New;
        bool fire = true;
        if (it == m_lifePrev.end()) {
            fire = true;   // NEW
        } else if (it->second == int(tracking::TrackState::Tentative)
                   && st == int(tracking::TrackState::Tracked)) {
            event = inference::TrackLifecycle::Activated;
        } else if (it->second == int(tracking::TrackState::Lost)
                   && st == int(tracking::TrackState::Tracked)) {
            event = inference::TrackLifecycle::Reactivated;
        } else if (it->second != st
                   && st == int(tracking::TrackState::Lost)) {
            event = inference::TrackLifecycle::Lost;
        } else {
            fire = false;   // steady state
        }
        if (fire)
            m_reidRegistry.onTrackLifecycle(t.trackId, event, nowMs);
        m_lifePrev[t.trackId] = st;
    }
    for (auto it = m_lifePrev.begin(); it != m_lifePrev.end();) {
        if (present.count(it->first)) {
            ++it;
            continue;
        }
        m_reidRegistry.onTrackLifecycle(
            it->first, inference::TrackLifecycle::Removed, nowMs);
        it = m_lifePrev.erase(it);
    }
}

void YoloFrameConsumer::runReIdStage(const core::Frame& frame,
                                     QVector<TrackedObject>* objects,
                                     YoloPrediction* prediction,
                                     std::int64_t nowMs)
{
    prediction->reidMs = 0.0;
    prediction->reidPrepMs = 0.0;
    prediction->reidEmbedInferMs = 0.0;
    prediction->reidEmbeds = 0;
    if (objects == nullptr || objects->isEmpty())
        return;
    if (!m_reIdEnabled.load(std::memory_order_relaxed))
        return;   // OFF: no crops, no HTP time, no gallery traffic

    // Verdicts persist between embeddings: the gallery re-evaluates a
    // track about once a second, but the chip/label is redrawn every frame.
    constexpr std::int64_t kMemoTtlMs = 60000;
    for (auto it = m_trackReId.begin(); it != m_trackReId.end();) {
        if (nowMs - it->second.lastMs > kMemoTtlMs)
            it = m_trackReId.erase(it);
        else
            ++it;
    }
    // One registry tick per frame: TTL/cap in EMA mode; promotion, merge
    // sweep and the byte budget in v3 mode.
    m_reidRegistry.tick(nowMs);
    const bool v3Mode =
        m_reidRegistry.config().galleryMode == inference::GalleryMode::V3;

    std::shared_ptr<inference::OsnetEncoder> encoder;
    {
        std::lock_guard<std::mutex> lock(m_reidMutex);
        encoder = m_reidEncoder;   // keeps it alive for this frame
    }
    const bool encoderReady = encoder != nullptr && encoder->loaded();
    if (!encoderReady) {
        m_trackReId.clear();
        return;
    }

    // Paint the memoized annotation onto every person before deciding
    // whether this frame runs a new embedding. The memo must not
    // contradict the registry — if another live track now owns the memo
    // Object ID, this track's chip is stale and stays blank until its own
    // next embedding re-decides.
    if (!m_trackReId.empty()) {
        const bool claims = m_reIdClaims.load(std::memory_order_relaxed);
        for (TrackedObject& o : *objects) {
            if (o.type != ObjectType::Person || o.objectId <= 0)
                continue;
            const auto it = m_trackReId.find(o.objectId);
            if (it == m_trackReId.end())
                continue;
            if (claims
                && !m_reidRegistry.ownsObject(it->second.objectId,
                                             o.objectId, nowMs))
                continue;
            o.reIdObjectId = it->second.objectId;
            o.reIdSimilarity = it->second.similarity;
            o.reIdState = it->second.state;
        }
    }

    const auto* bits =
        reinterpret_cast<const std::uint8_t*>(frame.cpuData());
    if (frame.format != core::PixelFormat::BGRA32 || bits == nullptr
        || frame.width == 0 || frame.height == 0)
        return;
    const int imgW = static_cast<int>(frame.width);
    const int imgH = static_cast<int>(frame.height);
    const int stride = static_cast<int>(
        frame.buffer.planes[0].stride != 0 ? frame.buffer.planes[0].stride
                                           : frame.width * 4);

    // Budget: an embedding costs ~2 ms on the HTP, but ReID must not run
    // every frame or on every box. One embedding per
    // track per second, at most two per frame; with tracking off a single
    // global cadence takes the first large-enough person.
    constexpr std::int64_t kTrackCadenceMs = 1000;
    constexpr std::int64_t kDetCadenceMs = 500;
    constexpr int kMaxEmbedsPerFrame = 2;
    constexpr int kMinCropSide = 24;

    const qint64 reidStartMs = monoMsNow();
    const auto t0 = std::chrono::steady_clock::now();
    int done = 0;
    // ReID meter: per-embedding prep/HTP samples and the verdict mix of
    // the fresh decisions; committed to the rings once per frame.
    double prepSum = 0.0;
    double inferSum = 0.0;
    std::vector<double> prepSamples;
    std::vector<double> inferSamples;
    int verdictMatched = 0;
    int verdictUncertain = 0;
    int verdictNew = 0;
    for (int i = 0; i < objects->size() && done < kMaxEmbedsPerFrame; ++i) {
        TrackedObject& o = (*objects)[i];
        if (o.type != ObjectType::Person || o.phase == TrackPhase::Lost)
            continue;
        const int x = static_cast<int>(std::lround(o.box.x()));
        const int y = static_cast<int>(std::lround(o.box.y()));
        const int w = static_cast<int>(std::lround(o.box.width()));
        const int h = static_cast<int>(std::lround(o.box.height()));
        if (w < kMinCropSide || h < kMinCropSide)
            continue;
        if (x >= imgW || y >= imgH || x + w <= 0 || y + h <= 0)
            continue;

        const int trackId = o.objectId;
        if (trackId > 0) {
            const auto it = m_lastEmbedMs.find(trackId);
            if (it != m_lastEmbedMs.end()
                && nowMs - it->second < kTrackCadenceMs)
                continue;
        } else if (m_lastDetEmbedMs > 0
                   && nowMs - m_lastDetEmbedMs < kDetCadenceMs) {
            continue;
        }

        // Memo state of this track before the decision (the
        // "binding" the offline replay has to reproduce).
        int memoBefore = 0;
        if (m_reIdTrace && trackId > 0) {
            const auto it = m_trackReId.find(trackId);
            if (it != m_trackReId.end())
                memoBefore = it->second.objectId;
        }

        std::array<float, inference::kOsnetEmbeddingSize> embedding{};
        std::string err;
        double prepMs = 0.0;
        double inferMs = 0.0;
        if (!encoder->embedCrop(bits, imgW, imgH, stride, x, y, w, h,
                                &embedding, &err, &prepMs, &inferMs)) {
            if (!m_reidErrorLogged) {
                m_reidErrorLogged = true;
                logEvent("reid embed failed: " + err);
            }
            break;   // a backend failure will not fix itself per box
        }
        m_reidErrorLogged = false;
        prepSum += prepMs;
        inferSum += inferMs;
        prepSamples.push_back(prepMs);
        inferSamples.push_back(inferMs);

        // MultiImage admission quality, matching the offline bench proxy:
        // detector confidence × crop-size factor. It only gates NEW
        // prototypes; matching uses the embedding alone. Limitations are
        // documented in the MIG report (confidence is a class score, the
        // box is source-pixel sized, occlusion is not modelled).
        const float sizeFactor = std::clamp(
            static_cast<float>(std::min(w, h)) / 48.0f, 0.1f, 1.0f);
        const float quality =
            static_cast<float>(o.confidence) * sizeFactor;

        inference::ReIdResult r;
        if (v3Mode) {
            // v3 needs the crop context: which source session, which frame
            // (per-frame uniqueness), and whether this view is safe to learn
            // from. a dirty crop may still match but never enters the
            // gallery, so its luma is left unknown.
            inference::ReIdObservation robs;
            robs.trackId = trackId;
            robs.sourceId =
                frame.sourceEpoch != 0 ? frame.sourceEpoch : frame.sourceId;
            robs.frameToken = prediction->frameSequence;
            robs.quality = quality;
            robs.aspect = static_cast<float>(w) / static_cast<float>(h);
            robs.clean = cleanCropForV3(x, y, w, h, imgW, imgH, *objects, i);
            if (robs.clean)
                robs.luma = meanCropLuma(bits, stride, x, y, w, h);
            r = m_reidRegistry.observe(embedding, robs, nowMs);
            // The gallery asked for a view image: store the JPEG the UI
            // table renders next to the identity.
            if (r.objectId > 0 && r.viewIndex >= 0)
                storeViewThumbnail(bits, stride, x, y, w, h, imgW, imgH,
                                   r.objectId, r.viewIndex);
        } else {
            r = m_reidRegistry.observe(embedding, nowMs, trackId, quality);
        }
        o.reIdObjectId = r.objectId;
        o.reIdSimilarity = r.similarity;
        switch (r.verdict) {
        case inference::ReIdVerdict::Matched:
            o.reIdState = ReIdState::Matched;
            ++verdictMatched;
            break;
        case inference::ReIdVerdict::Uncertain:
            o.reIdState = ReIdState::Uncertain;
            ++verdictUncertain;
            break;
        default:
            o.reIdState = ReIdState::New;
            ++verdictNew;
            break;
        }

        // Bench-only: emit the decision with the gallery state
        // it was based on. No effect when no callback is installed.
        if (m_reIdTrace) {
            ReIdTraceEvent ev;
            ev.frameSequence = prediction->frameSequence;
            ev.timestampMs = prediction->timestampMs;
            ev.monoMs = nowMs;
            ev.trackId = trackId;
            ev.phase = o.phase;
            ev.confidence = o.confidence;
            ev.cropX = x;
            ev.cropY = y;
            ev.cropW = w;
            ev.cropH = h;
            ev.objectId = r.objectId;
            ev.reIdState = o.reIdState;
            ev.verdict = r.verdict == inference::ReIdVerdict::Matched
                             ? 1
                             : (r.verdict == inference::ReIdVerdict::Uncertain
                                    ? 2
                                    : 0);
            ev.similarity = r.similarity;
            ev.candidateId = r.candidateId;
            ev.gallerySize = int(m_lastTraceCandidates.size());
            if (!m_lastTraceCandidates.empty()) {
                ev.bestCandidateId = m_lastTraceCandidates[0].objectId;
                ev.bestSimilarity = m_lastTraceCandidates[0].similarity;
            }
            if (m_lastTraceCandidates.size() > 1) {
                ev.secondCandidateId = m_lastTraceCandidates[1].objectId;
                ev.secondSimilarity = m_lastTraceCandidates[1].similarity;
            }
            // Proxy for "claimed by another track": another live memo
            // (the 1.5 s freshness of the proposed claim TTL) already
            // carries the best candidate's Object ID.
            if (ev.bestCandidateId > 0) {
                constexpr std::int64_t kClaimProxyMs = 1500;
                for (const auto& kv : m_trackReId) {
                    if (kv.first != trackId
                        && kv.second.objectId == ev.bestCandidateId
                        && nowMs - kv.second.lastMs <= kClaimProxyMs) {
                        ev.otherHolderTrackId = kv.first;
                        break;
                    }
                }
            }
            ev.memoObjectId = memoBefore;
            ev.candidates = m_lastTraceCandidates;
            ev.embedding = embedding;
            m_reIdTrace(ev);
        }

        if (trackId > 0) {
            m_lastEmbedMs[trackId] = nowMs;
            m_lastReidTrackId = trackId;
            m_trackReId[trackId] = {o.reIdObjectId, o.reIdSimilarity,
                                    o.reIdState, nowMs};
            // Bounded bookkeeping: forget throttle entries once the track
            // cannot come back (ByteTrack buffer is far shorter than TTL).
            if (m_lastEmbedMs.size() > 512)
                m_lastEmbedMs.clear();
        } else {
            m_lastDetEmbedMs = nowMs;
        }
        ++done;
    }
    if (done > 0) {
        prediction->reidMs =
            msBetween(t0, std::chrono::steady_clock::now());
        prediction->reidPrepMs = prepSum;
        prediction->reidEmbedInferMs = inferSum;
        prediction->reidStartMs = reidStartMs;
        prediction->reidEndMs = monoMsNow();
        // ReID meter: one bounded-ring commit per frame that ran embeds.
        std::lock_guard<std::mutex> lock(m_reidPerfMutex);
        for (double v : prepSamples) {
            m_reidPrepRing.push_back(v);
            if (m_reidPrepRing.size() > kReidPerfRing)
                m_reidPrepRing.pop_front();
        }
        for (double v : inferSamples) {
            m_reidInferRing.push_back(v);
            if (m_reidInferRing.size() > kReidPerfRing)
                m_reidInferRing.pop_front();
        }
        m_reidPerfEmbeds += quint64(done);
        ++m_reidPerfFrames;
        m_reidPerfMatched += quint64(verdictMatched);
        m_reidPerfUncertain += quint64(verdictUncertain);
        m_reidPerfNew += quint64(verdictNew);
    }
    prediction->reidEmbeds = done;
}

// v3 view image: 64x128 JPEG of the crop that was just admitted. The image
// is only for the GUI table, so a lossy 60-quality thumbnail is enough and
// keeps the gallery well inside its byte budget.
void YoloFrameConsumer::storeViewThumbnail(
    const std::uint8_t* bits, int stride, int x, int y, int w, int h,
    int imgW, int imgH, int objectId, int viewIndex)
{
    if (bits == nullptr || w <= 0 || h <= 0)
        return;
    // The box may hang off the frame edge; copy only the visible part so
    // QImage never reads past the last row of the source buffer.
    const int cx = std::max(0, x);
    const int cy = std::max(0, y);
    const int cw = std::min(x + w, imgW) - cx;
    const int ch = std::min(y + h, imgH) - cy;
    if (cw <= 0 || ch <= 0)
        return;
    // BGRA32 in memory is ARGB32 on little-endian; saved immediately, so
    // the view over external storage stays valid for the whole call.
    const QImage crop(
        bits + static_cast<std::size_t>(cy) * std::size_t(stride)
            + static_cast<std::size_t>(cx) * 4u,
        cw, ch, stride, QImage::Format_ARGB32);
    const QImage thumb = crop.scaled(64, 128, Qt::KeepAspectRatio,
                                     Qt::SmoothTransformation);
    QByteArray jpeg;
    QBuffer buffer(&jpeg);
    buffer.open(QIODevice::WriteOnly);
    if (!thumb.save(&buffer, "JPEG", 60))
        return;
    m_reidRegistry.setViewThumbnail(
        objectId, viewIndex,
        std::vector<std::uint8_t>(jpeg.begin(), jpeg.end()));
}

} // namespace evision
