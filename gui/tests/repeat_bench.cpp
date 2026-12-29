// Repeated-video audit harness: play a short video in a LOOP through the REAL
// production pipeline — VideoFileFrameSource -> FrameBusBridge -> FrameBus
// -> YoloFrameConsumer (YoloDetector + ByteTracker + OSNet/ReIdRegistry) —
// and dump per-frame ids, per-loop counters and the gallery. The point is
// to observe the pipeline exactly as the GUI runs it (no reset between
// loops), from the outside: nothing in production code is modified.
//
// NOT a ctest; analysis only. Needs the offscreen QPA (the bridge polls the
// source only while an attached view is streaming, so a hidden VideoView is
// part of the harness):
//
//   QT_QPA_PLATFORM=offscreen evision_repeat_bench \
//       --video gui/vids/MOT20-07-raw.mp4 \
//       --model models/yolov8n_int8_qdq.onnx \
//       --osnet models/osnet/osnet-onnx-w8a8/osnet_onnx/osnet.onnx \
//       --loops 8 --out audit/repeat.csv
//
// (--dump PREFIX) adds bench-only instrumentation: every ReID
// embedding decision with the pre-decision gallery state, the 512-float
// embedding sidecar, and explicit Track lifecycle events. Uses trace hooks
// that are null in production (no behaviour change).
//   PREFIX.reid.csv    idx,loop,seq,tsMs,monoMs,trackId,phase,conf,cropXYWH,
//                      objectId,verdict,sim,candidateId,bestId,bestSim,
//                      secondId,secondSim,gallerySize,otherHolderTrackId,
//                      memoObjectId
//   PREFIX.cand.csv    C,idx,rank,objectId,similarity (pre-decision gallery)
//   PREFIX.emb.bin     512 float32 LE per reid.csv row, same order
//   PREFIX.life.csv    E,loop,seq,tsMs,event,trackId,state,startFrame,
//                      lastFrameId  (NEW/ACTIVATED/LOST/REACTIVATED/
//                      REMOVED + START/LOOP_RESTART/STOP markers)
//   PREFIX.meta.txt    run configuration
//
// CSV rows (plain decimals):
//   P,loop,frameSeq,tsMs,nObj,reused,inferMs,reidEmbeds,reidMs,lost,tent
//   O,loop,frameSeq,trackId,phase,conf,reIdObjectId,reIdState,sim,x,y,w,h,
//     type (ObjectType: 0 Person, 1 Vehicle, 2 Bicycle, 3 Other; the ReID
//     memo paints person boxes only, so an offline annotation replay must
//     know the box class)
//   G,loop,count,entries   entries = id:obs:lastTrack:sim:unc:fseen:lseen;...
//   L,loop,frameSeq,nextId,removed,tracked,lost,tent,frames,ids,objids,
//     matched,uncertain,created,dupFrames,maxDup
//   B,loop,posMs                    (loop boundary)
//   V,loop,posMs,durMs              (position probe, every 500 ms)
// A loop boundary is detected by the source POSITION resetting to ~0 — the
// PTS does NOT reset: the Linux Gst backend rebuilds the pipeline and the
// media time continues monotonically. frameSeq keeps
// growing too (decode revision, never reset).

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "core/FrameSource.h"
#include "inference/YoloFrameConsumer.h"
#include "video/FrameBusBridge.h"
#include "video/VideoFileFrameSource.h"
#include "video/VideoView.h"

namespace {

struct Args {
    QString video;
    QString model;
    QString osnet;
    QString qnnRoot;
    QString out;
    QString dump;        // Phase 8A: optional instrumentation prefix
    int loops = 8;       // complete passes to record (boundary-crossings)
    double rate = 1.0;
    bool claims = false; // Phase 9: run with S2 lifecycle claims ON
    // gallery policy. Empty keeps the production default (EMA); "v3"
    // exercises the identity gallery through the same consumer path the GUI
    // runs, including clean/aspect/luma computed from the real crop.
    QString reidMode;
};

bool parse(int argc, char** argv, Args* a)
{
    for (int i = 1; i < argc; ++i) {
        const std::string k = argv[i];
        auto next = [&](QString* out) {
            if (i + 1 >= argc)
                return false;
            *out = QString::fromLocal8Bit(argv[++i]);
            return true;
        };
        auto nextInt = [&](int* out) {
            if (i + 1 >= argc)
                return false;
            bool ok = false;
            *out = QString::fromLatin1(argv[++i]).toInt(&ok);
            return ok;
        };
        auto nextDouble = [&](double* out) {
            if (i + 1 >= argc)
                return false;
            bool ok = false;
            *out = QString::fromLatin1(argv[++i]).toDouble(&ok);
            return ok;
        };
        if (k == "--video") {
            if (!next(&a->video)) return false;
        } else if (k == "--model") {
            if (!next(&a->model)) return false;
        } else if (k == "--osnet") {
            if (!next(&a->osnet)) return false;
        } else if (k == "--qnn-root") {
            if (!next(&a->qnnRoot)) return false;
        } else if (k == "--out") {
            if (!next(&a->out)) return false;
        } else if (k == "--dump") {
            if (!next(&a->dump)) return false;
        } else if (k == "--loops") {
            if (!nextInt(&a->loops)) return false;
        } else if (k == "--rate") {
            if (!nextDouble(&a->rate)) return false;
        } else if (k == "--claims") {
            a->claims = true;
        } else if (k == "--reid-mode") {
            if (!next(&a->reidMode)) return false;
            if (a->reidMode != "ema" && a->reidMode != "v3") {
                std::fprintf(stderr, "bad --reid-mode: %s\n",
                             a->reidMode.toStdString().c_str());
                return false;
            }
        } else {
            std::fprintf(stderr, "unknown option: %s\n", k.c_str());
            return false;
        }
    }
    return !a->video.isEmpty() && !a->out.isEmpty();
}

// Same discovery rule as the demo / track_bench: EVISION_QNN_ROOT, then
// walk up from the binary and the CWD.
QString defaultQnnRoot()
{
    const QString env = qEnvironmentVariable("EVISION_QNN_ROOT");
    if (!env.isEmpty())
        return env;
    const QStringList starts{QCoreApplication::applicationDirPath(),
                             QDir::currentPath()};
    for (const QString& start : starts) {
        QDir d(start);
        for (int i = 0; i < 8 && d.exists(); ++i) {
            const QString cand = QDir::cleanPath(
                d.absolutePath()
                + QStringLiteral("/third_party/onnxruntime-qnn/lib"));
            if (QFileInfo::exists(cand))
                return cand;
            if (!d.cdUp())
                break;
        }
    }
    return {};
}

QString findUpwards(const QString& rel)
{
    const QStringList starts{QCoreApplication::applicationDirPath(),
                             QDir::currentPath()};
    for (const QString& start : starts) {
        QDir d(start);
        for (int i = 0; i < 8 && d.exists(); ++i) {
            const QString cand = QDir::cleanPath(d.absolutePath() + QLatin1Char('/') + rel);
            if (QFileInfo::exists(cand))
                return cand;
            if (!d.cdUp())
                break;
        }
    }
    return {};
}

const char* phaseName(evision::TrackPhase p)
{
    switch (p) {
    case evision::TrackPhase::Tracked:  return "tracked";
    case evision::TrackPhase::Lost:     return "lost";
    default:                            return "tentative";
    }
}

// --------------------------------------------------------------- collector

struct Collector {
    std::ofstream out;
    int loopsToRecord = 8;
    int loop = 0;
    qint64 lastTs = -1;
    quint64 lastSeq = 0;
    bool done = false;

    // Per-loop state.
    QSet<int> idsThisLoop;
    QSet<int> objIdsThisLoop;
    QMap<int, QPair<int, int>> lastVerdict;   // trackId -> (objectId, state)
    int matched = 0, uncertain = 0, created = 0;   // verdict transitions
    int dupFrames = 0;                              // frames with 2+ tracks on one Object ID
    int maxDupPerFrame = 0;
    int frames = 0;
    long long objsTotal = 0;
    int maxActive = 0;
    int reused = 0;
    int lostMax = 0, tentMax = 0;
    bool statsOk = false;
    evision::tracking::Stats stats;

    // Cross-loop sets.
    QSet<int> idsEver;
    QSet<int> idsPrevLoop;
    QSet<int> objIdsEver;

    // Totals.
    long long totalDupFrames = 0;
    long long dupTrackPairs = 0;
    std::set<std::pair<int, int>> dupPairs;   // (objectId, trackId) involved in a duplicate

    // ---- Phase 8A dump (bench-only, --dump) --------------------------
    // reid/cand/emb are written from the consumer's worker thread; the
    // mutex also guards file close. lifecycle rows are written on the GUI
    // thread (prediction handler), so they need no lock.
    std::ofstream reidCsv, candCsv, embBin, lifeCsv;
    std::mutex dumpMutex;
    long long reidIdx = 0;
    std::atomic<int> dumpLoop{0};
    // Last lifecycle snapshot per track (GUI thread). The diff of this map
    // against each prediction's exact tracker snapshot produces the events
    // below — never inferred from embedding timestamps.
    struct LifePrev {
        int state = 0;
        int startFrame = 0;
        int lastFrameId = 0;
    };
    std::map<int, LifePrev> lifeState;

    void openDump(const QString& prefix);
    void writeDumpReId(const evision::ReIdTraceEvent& ev);
    void writeLife(int loop, quint64 seq, qint64 ts, const char* event,
                   int trackId, int state, int startFrame, int lastFrameId);
    void diffLifecycle(const evision::YoloPrediction& p);
    void closeDump();

    void writeLine(const char* fmt, ...);
    void closeLoop(evision::YoloFrameConsumer* consumer);
};

void Collector::openDump(const QString& prefix)
{
    const std::string p = prefix.toStdString();
    reidCsv.open(p + ".reid.csv", std::ios::binary);
    candCsv.open(p + ".cand.csv", std::ios::binary);
    embBin.open(p + ".emb.bin", std::ios::binary);
    lifeCsv.open(p + ".life.csv", std::ios::binary);
    if (reidCsv.is_open()) {
        reidCsv << "# idx,loop,seq,tsMs,monoMs,trackId,phase,conf,"
                   "cropX,cropY,cropW,cropH,objectId,verdict,sim,candidateId,"
                   "bestId,bestSim,secondId,secondSim,gallerySize,"
                   "otherHolderTrackId,memoObjectId\n";
    }
    if (candCsv.is_open())
        candCsv << "# idx,rank,objectId,similarity\n";
    if (lifeCsv.is_open())
        lifeCsv << "# loop,seq,tsMs,event,trackId,state,startFrame,lastFrameId\n";
}

void Collector::writeDumpReId(const evision::ReIdTraceEvent& ev)
{
    std::lock_guard<std::mutex> lock(dumpMutex);
    if (!reidCsv.is_open())
        return;
    const long long idx = reidIdx++;
    char buf[512];
    std::snprintf(
        buf, sizeof buf,
        "%lld,%d,%llu,%lld,%lld,%d,%s,%.4f,%d,%d,%d,%d,%d,%d,%.4f,%d,%d,"
        "%.4f,%d,%.4f,%d,%d,%d\n",
        idx, dumpLoop.load(), (unsigned long long)ev.frameSequence,
        (long long)ev.timestampMs, (long long)ev.monoMs, ev.trackId,
        phaseName(ev.phase), double(ev.confidence), ev.cropX, ev.cropY,
        ev.cropW, ev.cropH, ev.objectId, ev.verdict, double(ev.similarity),
        ev.candidateId, ev.bestCandidateId, double(ev.bestSimilarity),
        ev.secondCandidateId, double(ev.secondSimilarity), ev.gallerySize,
        ev.otherHolderTrackId, ev.memoObjectId);
    reidCsv << buf;
    for (std::size_t r = 0; r < ev.candidates.size(); ++r) {
        char cb[128];
        std::snprintf(cb, sizeof cb, "%lld,%zu,%d,%.4f\n", idx, r,
                      ev.candidates[r].objectId,
                      double(ev.candidates[r].similarity));
        candCsv << cb;
    }
    embBin.write(reinterpret_cast<const char*>(ev.embedding.data()),
                 std::streamsize(sizeof(float)
                                 * evision::inference::kOsnetEmbeddingSize));
}

void Collector::writeLife(int loop, quint64 seq, qint64 ts,
                          const char* event, int trackId, int state,
                          int startFrame, int lastFrameId)
{
    if (!lifeCsv.is_open())
        return;
    char buf[192];
    std::snprintf(buf, sizeof buf, "%d,%llu,%lld,%s,%d,%d,%d,%d\n", loop,
                  (unsigned long long)seq, (long long)ts, event, trackId,
                  state, startFrame, lastFrameId);
    lifeCsv << buf;
}

// Transitions only. The tracker keeps Lost tracks in its buffer without
// emitting them, so the snapshot is the one exact source; an id that is
// simply absent later is either buffer expiry or duplicate suppression —
// both retire the id (ids are never re-issued), so REMOVED covers it.
void Collector::diffLifecycle(const evision::YoloPrediction& p)
{
    if (!lifeCsv.is_open() || p.lifecycle.empty())
        return;
    std::set<int> present;
    for (const evision::tracking::TrackInfo& t : p.lifecycle) {
        present.insert(t.trackId);
        const int st = int(t.state);
        const auto it = lifeState.find(t.trackId);
        const char* event = nullptr;
        if (it == lifeState.end()) {
            event = "NEW";
        } else if (it->second.state == int(evision::tracking::TrackState::Tentative)
                   && st == int(evision::tracking::TrackState::Tracked)) {
            event = "ACTIVATED";
        } else if (it->second.state == int(evision::tracking::TrackState::Lost)
                   && st == int(evision::tracking::TrackState::Tracked)) {
            event = "REACTIVATED";
        } else if (it->second.state != st
                   && st == int(evision::tracking::TrackState::Lost)) {
            event = "LOST";
        }
        if (event != nullptr)
            writeLife(dumpLoop.load(), p.frameSequence, p.timestampMs, event,
                      t.trackId, st, t.startFrame, t.lastFrameId);
        LifePrev& prev = lifeState[t.trackId];
        prev.state = st;
        prev.startFrame = t.startFrame;
        prev.lastFrameId = t.lastFrameId;
    }
    for (auto it = lifeState.begin(); it != lifeState.end();) {
        if (present.count(it->first)) {
            ++it;
            continue;
        }
        writeLife(dumpLoop.load(), p.frameSequence, p.timestampMs, "REMOVED",
                  it->first, int(evision::tracking::TrackState::Removed),
                  it->second.startFrame, it->second.lastFrameId);
        it = lifeState.erase(it);
    }
}

void Collector::closeDump()
{
    std::lock_guard<std::mutex> lock(dumpMutex);
    reidCsv.flush();
    candCsv.flush();
    embBin.flush();
    lifeCsv.flush();
}

void Collector::writeLine(const char* fmt, ...)
{
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    out << buf;
}

void Collector::closeLoop(evision::YoloFrameConsumer* consumer)
{
    if (consumer != nullptr) {
        stats = consumer->trackingStats();
        statsOk = true;
    }
    writeLine("L,%d,%llu,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n", loop,
              (unsigned long long)lastSeq, stats.nextId, stats.removed,
              stats.tracked, stats.lost, stats.tentative, frames,
              int(idsThisLoop.size()), int(objIdsThisLoop.size()), matched,
              uncertain, created, dupFrames, maxDupPerFrame);

    // Reset per-loop counters; remember what was seen.
    idsPrevLoop = idsThisLoop;
    lastVerdict.clear();
    idsThisLoop.clear();
    objIdsThisLoop.clear();
    matched = uncertain = created = 0;
    frames = 0;
    objsTotal = 0;
    maxActive = 0;
    dupFrames = 0;
    maxDupPerFrame = 0;
    lostMax = tentMax = 0;
    std::fflush(stderr);
}

} // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    Args a;
    if (!parse(argc, argv, &a)) {
        std::fprintf(stderr,
                     "usage: evision_repeat_bench --video FILE --out CSV "
                     "[--model ONNX] [--osnet ONNX] [--qnn-root DIR] "
                     "[--loops N] [--rate R] [--dump PREFIX] [--claims] "
                     "[--reid-mode ema|v3]\n");
        return 2;
    }

    const QString model =
        a.model.isEmpty() ? findUpwards(QStringLiteral("models/yolov8n_int8_qdq.onnx"))
                          : a.model;
    const QString osnet =
        a.osnet.isEmpty()
            ? findUpwards(QStringLiteral(
                  "models/osnet/osnet-onnx-w8a8/osnet_onnx/osnet.onnx"))
            : a.osnet;
    if (model.isEmpty() || !QFileInfo::exists(model)) {
        std::fprintf(stderr, "YOLO model not found: %s\n", qPrintable(model));
        return 2;
    }
    if (osnet.isEmpty() || !QFileInfo::exists(osnet)) {
        std::fprintf(stderr, "OSNet model not found: %s\n", qPrintable(osnet));
        return 2;
    }

    Collector col;
    col.out.open(a.out.toStdString(), std::ios::binary);
    if (!col.out.is_open()) {
        std::fprintf(stderr, "cannot write %s\n", qPrintable(a.out));
        return 2;
    }
    col.loopsToRecord = a.loops;
    col.out << "# repeat_bench " << QFileInfo(a.video).fileName().toStdString()
            << " loops=" << a.loops << " rate=" << a.rate << "\n";
    if (!a.dump.isEmpty())
        col.openDump(a.dump);

    // The bridge polls the source only while an attached view streams; a
    // hidden offscreen view is enough to keep the production tick alive.
    evision::FrameBusBridge bridge;
    evision::VideoView view;
    bridge.addView(&view);

    auto src = std::make_shared<evision::VideoFileFrameSource>();
    evision::FrameBusBridge *bridgePtr = &bridge;
    evision::YoloFrameConsumer consumer;
    evision::VideoFileFrameSource *srcPtr = src.get();
    auto finish = [&](const char* why) {
        if (col.done)
            return;
        col.done = true;
        std::fprintf(stderr, "[repeat] finishing: %s\n", why);
        col.closeLoop(&consumer);
        const auto st = consumer.trackingStats();
        std::printf("SUMMARY,loops=%d,nextId=%d,removed=%d,reused=%d,"
                    "ids_ever=%d,objids_ever=%d,dup_frames=%lld,"
                    "gallery=%zu\n",
                    col.loop, st.nextId, st.removed, col.reused,
                    int(col.idsEver.size()), int(col.objIdsEver.size()),
                    col.totalDupFrames, consumer.observedObjects().size());
        // Ownership counters (read BEFORE stopReId clears them).
        const auto own = consumer.reIdOwnershipStats();
        std::printf("CLAIMS,claims=%d,refusals=%d,refuse_high=%d,"
                    "takeovers=%d,violations=%d,over_cap=%d\n",
                    own.claims, own.refusals, own.highCosineRefusals,
                    own.takeovers, own.violations, own.overCapKeeps);
        consumer.stopReId();
        consumer.stop();   // waits for the worker to go idle
        consumer.setReIdTraceCallback(nullptr);   // safe: worker idle
        bridgePtr->setSource(nullptr);
        srcPtr->close();
        col.writeLife(col.loop, col.lastSeq, col.lastTs, "STOP", 0, 0, 0, 0);
        col.closeDump();
        col.out.flush();
        QTimer::singleShot(0, &app, &QCoreApplication::quit);
    };

    if (!src->open(a.video)) {
        std::fprintf(stderr, "open failed: %s\n", qPrintable(src->lastError()));
        return 2;
    }
    src->setRate(a.rate);
    src->setLoop(true);
    src->play();
    std::fprintf(stderr, "[repeat] video: %s (%dx%d, %.1f fps, %lld ms)\n",
                 qPrintable(a.video), src->videoSize().width(),
                 src->videoSize().height(), src->frameDurationMs() > 0
                     ? 1000.0 / src->frameDurationMs()
                     : 0.0,
                 (long long)src->duration());
    bridge.setSource(src);

    // YOLO on the NPU (the board configuration), then tracking + ReID —
    // exactly the default Model toggles the GUI runs with.
    evision::inference::YoloConfig ycfg;
    ycfg.backend = evision::inference::YoloConfig::Backend::Npu;
    ycfg.qnnRoot =
        (a.qnnRoot.isEmpty() ? defaultQnnRoot() : a.qnnRoot).toStdString();
    QString err;
    if (!consumer.start(bridge.bus(), model, ycfg, &err)) {
        std::fprintf(stderr, "YOLO start failed: %s\n", qPrintable(err));
        return 2;
    }
    std::fprintf(stderr, "[repeat] yolo: %s\n",
                 consumer.backendDescription().toStdString().c_str());
    if (!consumer.startReId(osnet, {}, &err)) {
        std::fprintf(stderr, "ReID start failed: %s\n", qPrintable(err));
        return 2;
    }
    std::fprintf(stderr, "[repeat] reid: %s\n",
                 consumer.reIdBackendDescription().toStdString().c_str());
    consumer.setTrackingEnabled(true);
    consumer.setReIdEnabled(true);

    // run the identity gallery through the same consumer path the GUI
    // uses, so clean/aspect/luma come from the real crop. Default stays the
    // production EMA policy for historical A/B comparability.
    if (a.reidMode == "v3") {
        const auto rcfg = evision::inference::ReIdRegistry::v3Defaults();
        consumer.setReIdConfig(rcfg);
        std::fprintf(stderr,
                     "[repeat] reid v3: single_obs=%.3f two_obs=%.3f "
                     "provisional=%d views=%d cap=%d ttl_ms=%lld "
                     "budget_mb=%llu\n",
                     double(rcfg.v3AdoptSingleObsCos),
                     double(rcfg.v3AdoptTwoObsCos), rcfg.v3ProvisionalObs,
                     rcfg.viewsPerId, rcfg.maxObjects,
                     (long long)rcfg.ttlMs,
                     (unsigned long long)(rcfg.v3MemoryBudgetBytes
                                          / (1024ull * 1024ull)));
    }

    // Phase 9: opt-in S2 lifecycle claims (default OFF in production).
    if (a.claims) {
        auto rcfg = consumer.reIdConfig();
        rcfg.lifecycleClaims = true;
        consumer.setReIdConfig(rcfg);
        std::fprintf(stderr, "[repeat] reid claims: ON\n");
    }

    // Phase 8A: bench-only trace. Both hooks are null/off in production;
    // the worker writes embedding decisions through a mutex-guarded stream.
    if (!a.dump.isEmpty()) {
        consumer.setReIdTraceCallback(
            [&col](const evision::ReIdTraceEvent& ev) {
                col.writeDumpReId(ev);
            });
        consumer.setLifecycleTraceEnabled(true);

        std::ofstream meta(a.dump.toStdString() + ".meta.txt",
                           std::ios::binary);
        const auto tcfg = consumer.trackingConfig();
        const auto rcfg = consumer.reIdConfig();
        meta << "video=" << a.video.toStdString() << "\n"
             << "durationMs=" << (long long)src->duration() << "\n"
             << "loops=" << a.loops << "\n"
             << "rate=" << a.rate << "\n"
             << "model=" << model.toStdString() << "\n"
             << "osnet=" << osnet.toStdString() << "\n"
             << "yolo=" << consumer.backendDescription().toStdString() << "\n"
             << "reid=" << consumer.reIdBackendDescription().toStdString()
             << "\n"
             << "bt.highThreshold=" << tcfg.highThreshold << "\n"
             << "bt.lowThreshold=" << tcfg.lowThreshold << "\n"
             << "bt.matchThreshold=" << tcfg.matchThreshold << "\n"
             << "bt.trackBuffer=" << tcfg.trackBuffer << "\n"
             << "bt.fps=" << tcfg.fps << "\n"
             << "bt.fuseScore=" << int(tcfg.fuseScore) << "\n"
             << "bt.reportTentative=" << int(tcfg.reportTentative) << "\n"
             << "reid.mode="
             << (rcfg.galleryMode == evision::inference::GalleryMode::V3
                     ? "v3"
                     : "ema")
             << "\n"
             << "reid.matchThreshold=" << rcfg.matchThreshold << "\n"
             << "reid.uncertainThreshold=" << rcfg.uncertainThreshold << "\n"
             << "reid.ttlMs=" << rcfg.ttlMs << "\n"
             << "reid.maxObjects=" << rcfg.maxObjects << "\n"
             << "reid.centroidAlpha=" << rcfg.centroidAlpha << "\n"
             << "reid.lifecycleClaims=" << int(rcfg.lifecycleClaims) << "\n"
             << "reid.revalDeadlineMs=" << rcfg.revalDeadlineMs << "\n"
             << "loopBoundary=source position reset (PTS does not reset)\n";
        col.writeLife(0, 0, 0, "START", 0, 0, 0, 0);
    }

    QObject::connect(
        &consumer, &evision::YoloFrameConsumer::predictionReady, &app,
        [&col](const evision::YoloPrediction& p) {
            if (col.done)
                return;
            col.diffLifecycle(p);
            col.lastTs = p.timestampMs;
            col.lastSeq = p.frameSequence;
            ++col.frames;
            col.objsTotal += p.objects.size();
            if (p.reusedContent)
                ++col.reused;
            if (int(p.objects.size()) > col.maxActive)
                col.maxActive = int(p.objects.size());
            if (p.lostTracks > col.lostMax)
                col.lostMax = p.lostTracks;
            if (p.tentativeTracks > col.tentMax)
                col.tentMax = p.tentativeTracks;

            col.writeLine("P,%d,%llu,%lld,%d,%d,%.3f,%d,%.3f,%d,%d\n",
                          col.loop, (unsigned long long)p.frameSequence,
                          (long long)p.timestampMs, int(p.objects.size()),
                          p.reusedContent ? 1 : 0, p.inferenceMs,
                          p.reidEmbeds, p.reidMs, p.lostTracks,
                          p.tentativeTracks);

            // One Object ID on 2+ simultaneously visible tracks?
            QMap<int, int> activePerObject;   // reIdObjectId -> track count
            for (const evision::TrackedObject& o : p.objects) {
                col.writeLine(
                    "O,%d,%llu,%d,%s,%.4f,%d,%s,%.4f,%.1f,%.1f,%.1f,%.1f,%d\n",
                    col.loop, (unsigned long long)p.frameSequence,
                    o.objectId, phaseName(o.phase), o.confidence,
                    o.reIdObjectId,
                    evision::reIdStateName(o.reIdState).toUtf8().constData(),
                    double(o.reIdSimilarity), o.box.x(), o.box.y(),
                    o.box.width(), o.box.height(), int(o.type));
                if (o.objectId > 0)
                    col.idsThisLoop.insert(o.objectId);
                col.idsEver.insert(o.objectId);
                if (o.reIdObjectId > 0) {
                    col.objIdsThisLoop.insert(o.reIdObjectId);
                    col.objIdsEver.insert(o.reIdObjectId);
                    if (o.phase == evision::TrackPhase::Tracked)
                        activePerObject[o.reIdObjectId] += 1;
                }
                // Verdict transitions approximate embedding events: the
                // reid annotation persists between embeddings, so count a
                // change of (objectId, state) for a track once.
                if (o.reIdObjectId > 0) {
                    const QPair<int, int> cur(
                        o.reIdObjectId, int(o.reIdState));
                    const auto it = col.lastVerdict.find(o.objectId);
                    if (it == col.lastVerdict.end() || it.value() != cur) {
                        col.lastVerdict[o.objectId] = cur;
                        switch (o.reIdState) {
                        case evision::ReIdState::Matched:   ++col.matched; break;
                        case evision::ReIdState::Uncertain: ++col.uncertain; break;
                        case evision::ReIdState::New:       ++col.created; break;
                        default: break;
                        }
                    }
                }
            }
            int dup = 0;
            for (auto it = activePerObject.begin();
                 it != activePerObject.end(); ++it) {
                if (it.value() > 1) {
                    ++dup;
                    for (const evision::TrackedObject& o : p.objects)
                        if (o.reIdObjectId == it.key()
                            && o.phase == evision::TrackPhase::Tracked)
                            col.dupPairs.insert({it.key(), o.objectId});
                }
            }
            if (dup > 0) {
                ++col.dupFrames;
                ++col.totalDupFrames;
                if (dup > col.maxDupPerFrame)
                    col.maxDupPerFrame = dup;
            }
        });

    // Gallery snapshot once a second: growth per loop and whether entries
    // are removed by TTL/cap or just accumulate.
    QTimer galleryTimer;
    QObject::connect(
        &galleryTimer, &QTimer::timeout, &app, [&col, &consumer] {
            if (col.done)
                return;
            const auto snap = consumer.observedObjects();
            std::string line = "G," + std::to_string(col.loop) + ","
                               + std::to_string(int(snap.size())) + ",";
            for (const auto& e : snap) {
                char b[160];
                std::snprintf(b, sizeof b, "%d:%d:%d:%.3f:%d:%lld:%lld;",
                              e.objectId, e.observations, e.lastTrackId,
                              double(e.lastSimilarity),
                              int(e.uncertainOrigin), (long long)e.firstSeenMs,
                              (long long)e.lastSeenMs);
                line += b;
            }
            line += '\n';
            col.out << line;
        });
    galleryTimer.start(1000);

    // Loop boundary: the source POSITION restarts (the seek slider shows
    // it). The PTS does NOT reset on the Gst backend's pipeline rebuild
    // (measured: it grows monotonically across loops), so position is the
    // reliable signal. V rows every 500 ms let the analysis verify it.
    QTimer posTimer;
    qint64 probeLastPos = -1;
    QElapsedTimer probeClock;
    probeClock.start();
    qint64 lastProbeEmit = 0;
    QObject::connect(
        &posTimer, &QTimer::timeout, &app,
        [&col, &consumer, &finish, &probeLastPos, &probeClock, &lastProbeEmit,
         &src] {
            if (col.done)
                return;
            const qint64 pos = src->position();
            if (probeLastPos > 1000 && pos + 1000 < probeLastPos) {
                col.closeLoop(&consumer);
                ++col.loop;
                col.dumpLoop.store(col.loop);
                col.out << "B," << col.loop << "," << pos << "\n";
                col.writeLife(col.loop, col.lastSeq, col.lastTs, "LOOP_RESTART",
                              0, 0, 0, 0);
            }
            probeLastPos = pos;
            if (probeClock.elapsed() - lastProbeEmit >= 500) {
                lastProbeEmit = probeClock.elapsed();
                col.writeLine("V,%d,%lld,%lld\n", col.loop, (long long)pos,
                              (long long)src->duration());
            }
            if (col.loop >= col.loopsToRecord)
                finish("requested loops recorded");
        });
    posTimer.start(50);

    // Watchdog: a wedged source must not hang the audit forever.
    QTimer watchdog;
    QObject::connect(&watchdog, &QTimer::timeout, &app, [&finish] {
        finish("watchdog (no loop boundary in time)");
    });
    watchdog.start((a.loops + 3) * 120 * 1000);   // generous: 2 min per loop

    return app.exec();
}
