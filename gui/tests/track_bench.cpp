// Tracking audit harness: record REAL YOLO detections
// from a video file, then replay them through ByteTracker under different
// configurations. Not a ctest — scripts drive it; results are CSV.
//
// Record:  file -> GstVideoFileSource -> YOLO (QNN/HTP) -> detections CSV
// Replay:  detections CSV -> ByteTracker (config) -> tracks CSV + SUMMARY
//
// The replay phase exists because the model run is expensive and must be
// identical across configurations: a parameter sweep may only vary the
// tracker, never the detections (the harness must not replace real results
// with synthetic ones).
//
// CSV formats (all numbers plain decimal points):
//   detections:  F,seq,ts_ms,infer_ms,ndet,w,h,convert_ms
//                D,seq,cls,score,x,y,w,h
//   tracks:      F,seq,ts_ms,track_ms,next_id,new_ids
//                T,seq,tid,state,cls,score,x,y,w,h
//   state: 1 = Tracked, 0 = Tentative.
//
// Usage:
//   evision_track_bench --video FILE [--model MODEL] [--qnn-root DIR]
//                       [--conf 0.25] [--iou 0.45] [--frames N]
//                       --det-csv OUT.csv
//   evision_track_bench --replay OUT.csv [--track-csv OUT2.csv]
//                       [--high 0.5] [--low 0.1] [--match 0.8]
//                       [--buffer 30] [--fps 30] [--stride K]
//                       [--skip A:B] [--no-fuse]
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QLocale>
#include <QStringList>
#include <QTextStream>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "evision/core/Frame.h"
#include "evision/tracking/ByteTracker.h"

#ifdef EVISION_HAS_GSTREAMER
#include "video/GstVideoFileSource.h"
#endif
#ifdef EVISION_HAS_INFERENCE
#include "evision/inference/YoloDetector.h"
#endif

namespace {

using evision::tracking::Detection;
using evision::tracking::Track;
using evision::tracking::TrackState;

struct Args {
    QString video;
    QString model;
    QString qnnRoot;
    QString detCsv;
    QString trackCsv;
    float conf = 0.25f;
    float iou = 0.45f;
    int frames = 0;              // 0 = until EOS / 4 s without a frame
    int stride = 1;              // replay: analyse every K-th recorded frame
    int skipA = -1, skipB = -1;  // replay: drop sequences in [A, B]
    float high = 0.5f, low = 0.1f, match = 0.8f;
    int buffer = 30;
    int fps = 30;
    bool fuse = true;
    bool replayMode = false;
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
        auto nextFloat = [&](float* out) {
            if (i + 1 >= argc)
                return false;
            bool ok = false;
            *out = QString::fromLatin1(argv[++i]).toFloat(&ok);
            return ok;
        };
        if (k == "--replay") {
            a->replayMode = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                if (!next(&a->detCsv)) return false;
            }
        } else if (k == "--video") {
            if (!next(&a->video)) return false;
        } else if (k == "--model") {
            if (!next(&a->model)) return false;
        } else if (k == "--qnn-root") {
            if (!next(&a->qnnRoot)) return false;
        } else if (k == "--det-csv") {
            if (!next(&a->detCsv)) return false;
        } else if (k == "--track-csv") {
            if (!next(&a->trackCsv)) return false;
        } else if (k == "--conf") {
            if (!nextFloat(&a->conf)) return false;
        } else if (k == "--iou") {
            if (!nextFloat(&a->iou)) return false;
        } else if (k == "--frames") {
            if (!nextInt(&a->frames)) return false;
        } else if (k == "--stride") {
            if (!nextInt(&a->stride)) return false;
        } else if (k == "--skip") {
            QString v;
            if (!next(&v)) return false;
            const QStringList parts = v.split(QLatin1Char(':'));
            if (parts.size() != 2) return false;
            a->skipA = parts[0].toInt();
            a->skipB = parts[1].toInt();
        } else if (k == "--high") {
            if (!nextFloat(&a->high)) return false;
        } else if (k == "--low") {
            if (!nextFloat(&a->low)) return false;
        } else if (k == "--match") {
            if (!nextFloat(&a->match)) return false;
        } else if (k == "--buffer") {
            if (!nextInt(&a->buffer)) return false;
        } else if (k == "--fps") {
            if (!nextInt(&a->fps)) return false;
        } else if (k == "--no-fuse") {
            a->fuse = false;
        } else {
            std::fprintf(stderr, "unknown option: %s\n", k.c_str());
            return false;
        }
    }
    return true;
}

// Same discovery rule as the demo: EVISION_QNN_ROOT,
// then walk up from the binary and the CWD.
QString defaultQnnRoot()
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
            const QString cand =
                QDir::cleanPath(d.absolutePath() + QLatin1Char('/') + rel);
            if (QFileInfo::exists(cand))
                return cand;
            if (!d.cdUp())
                break;
        }
    }
    return {};
}

QString defaultModelPath()
{
    const QStringList cands{
        QDir(QCoreApplication::applicationDirPath())
            .absoluteFilePath(QStringLiteral("yolov8n_int8_qdq.onnx")),
        QStringLiteral("models/yolov8n_int8_qdq.onnx")};
    for (const QString& c : cands)
        if (QFileInfo::exists(c))
            return QDir::cleanPath(c);
    return {};
}

double msSince(const std::chrono::steady_clock::time_point& t)
{
    return std::chrono::duration<double, std::milli>(
               std::chrono::steady_clock::now() - t)
        .count();
}

// ---------------------------------------------------------------- replay

struct Row {
    int seq = 0;
    qint64 tsMs = 0;
    std::vector<Detection> dets;
};

bool readDetections(const QString& path,
                    std::vector<Row>* rows,
                    double* inferSum,
                    int* inferN)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        std::fprintf(stderr, "cannot open %s\n", qPrintable(path));
        return false;
    }
    QTextStream in(&f);
    in.setLocale(QLocale::c());
    while (!in.atEnd()) {
        const QString line = in.readLine().trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        const QStringList p = line.split(QLatin1Char(','));
        if (p.size() < 2)
            continue;
        if (p[0] == QLatin1String("F")) {
            Row r;
            r.seq = p[1].toInt();
            r.tsMs = p.size() > 2 ? p[2].toLongLong() : qint64(r.seq) * 33;
            if (p.size() > 3) {
                bool ok = false;
                const double ms = p[3].toDouble(&ok);
                if (ok && ms > 0.0) {
                    *inferSum += ms;
                    ++*inferN;
                }
            }
            rows->push_back(std::move(r));
        } else if (p[0] == QLatin1String("D") && p.size() >= 8) {
            if (rows->empty())
                continue;
            Detection d;
            d.classId = p[2].toInt();
            d.score = p[3].toFloat();
            d.box.x = p[4].toDouble();
            d.box.y = p[5].toDouble();
            d.box.w = p[6].toDouble();
            d.box.h = p[7].toDouble();
            rows->back().dets.push_back(d);
        }
    }
    return true;
}

int runReplay(const Args& a)
{
    std::vector<Row> rows;
    double inferSum = 0.0;
    int inferN = 0;
    if (!readDetections(a.detCsv, &rows, &inferSum, &inferN))
        return 2;
    if (rows.empty()) {
        std::fprintf(stderr, "no frames in %s\n", qPrintable(a.detCsv));
        return 2;
    }

    evision::tracking::Config cfg;
    cfg.highThreshold = a.high;
    cfg.lowThreshold = a.low;
    cfg.matchThreshold = a.match;
    cfg.trackBuffer = a.buffer;
    cfg.fps = a.fps;
    cfg.fuseScore = a.fuse;
    evision::tracking::ByteTracker tracker(cfg);

    std::ofstream out;
    if (!a.trackCsv.isEmpty())
        out.open(a.trackCsv.toStdString(), std::ios::binary);
    auto writeOut = [&](const char* s) {   // "emit" is a Qt macro
        if (out.is_open())
            out << s;
    };

    char buf[512];
    int analysed = 0, newIdsSeen = 0, lastNextId = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        const Row& r = rows[i];
        if (a.stride > 1 && (int(i) % a.stride) != 0)
            continue;
        if (a.skipA >= 0 && r.seq >= a.skipA && r.seq <= a.skipB)
            continue;

        const auto t0 = std::chrono::steady_clock::now();
        const auto tracks = tracker.update(r.dets, std::uint64_t(r.seq),
                                           std::int64_t(r.tsMs));
        const double trackMs = msSince(t0);
        const auto st = tracker.stats();
        const int newIds = st.nextId - lastNextId;
        lastNextId = st.nextId;
        newIdsSeen += newIds;
        ++analysed;

        std::snprintf(buf, sizeof buf, "F,%d,%lld,%.3f,%d,%d\n", r.seq,
                      static_cast<long long>(r.tsMs), trackMs, st.nextId,
                      newIds);
        writeOut(buf);
        for (const auto& t : tracks) {
            std::snprintf(
                buf, sizeof buf, "T,%d,%d,%d,%d,%.4f,%.2f,%.2f,%.2f,%.2f\n",
                r.seq, t.trackId,
                t.state == TrackState::Tracked ? 1 : 0, t.classId,
                double(t.score), t.box.x, t.box.y, t.box.w, t.box.h);
            writeOut(buf);
        }
    }
    if (out.is_open())
        out.close();

    const auto st = tracker.stats();
    std::printf("SUMMARY,frames_total=%zu,frames_analysed=%d,ids=%d,"
                "new_ids=%d,tracked_now=%d,lost_now=%d,removed=%d,"
                "infer_mean_ms=%.2f\n",
                rows.size(), analysed, st.nextId, newIdsSeen, st.tracked,
                st.lost, st.removed, inferN ? inferSum / inferN : 0.0);
    return 0;
}

// ---------------------------------------------------------------- record

int runRecord(const Args& a)
{
#if !defined(EVISION_HAS_GSTREAMER) || !defined(EVISION_HAS_INFERENCE)
    std::fprintf(stderr,
                 "record mode needs EVISION_HAS_GSTREAMER and "
                 "EVISION_HAS_INFERENCE\n");
    return 77;
#else
    if (a.video.isEmpty() || a.detCsv.isEmpty()) {
        std::fprintf(stderr, "record needs --video and --det-csv\n");
        return 2;
    }
    QString modelPath = a.model;
    if (modelPath.isEmpty())
        modelPath = defaultModelPath();
    if (modelPath.isEmpty() || !QFileInfo::exists(modelPath)) {
        std::fprintf(stderr, "model not found: %s\n", qPrintable(modelPath));
        return 2;
    }

    evision::inference::YoloConfig ycfg;
    ycfg.confidence = a.conf;
    ycfg.iou = a.iou;
    ycfg.backend = evision::inference::YoloConfig::Backend::Npu;
    const QString root = a.qnnRoot.isEmpty() ? defaultQnnRoot() : a.qnnRoot;
    ycfg.qnnRoot = root.toStdString();

    evision::inference::YoloDetector detector;
    std::string err;
    if (!detector.load(modelPath.toStdString(), ycfg, &err)) {
        std::fprintf(stderr, "model load failed: %s\n", err.c_str());
        return 2;
    }
    std::fprintf(stderr, "model ok: %s\n",
                 detector.backendDescription().c_str());

    auto src = std::make_unique<evision::GstVideoFileSource>();
    if (!src->open(a.video)) {
        std::fprintf(stderr, "open failed: %s\n",
                     qPrintable(src->lastError()));
        return 2;
    }
    src->play();

    std::ofstream out(a.detCsv.toStdString(), std::ios::binary);
    if (!out.is_open()) {
        std::fprintf(stderr, "cannot write %s\n", qPrintable(a.detCsv));
        return 2;
    }
    out << "# evision_track_bench record, model="
        << QFileInfo(modelPath).fileName().toStdString() << " conf=" << a.conf
        << " iou=" << a.iou << "\n";

    QElapsedTimer wall;
    wall.start();
    int frames = 0, detTotal = 0;
    quint64 lastSeq = 0;
    bool haveSeq = false;
    double inferSum = 0.0, convSum = 0.0;
    QElapsedTimer sinceFrame;
    sinceFrame.start();

    while (true) {
        QCoreApplication::processEvents();
        evision::Frame f = src->grabFrame();
        if (f.valid && (!haveSeq || f.sequence != lastSeq)) {
            lastSeq = f.sequence;
            haveSeq = true;
            sinceFrame.restart();

            // The bus layout is BGRA32; the decoded file frame is RGBx.
            // This conversion is the bridge's per-frame cost and it is
            // measured here so the audit can attribute it.
            const auto tc0 = std::chrono::steady_clock::now();
            const QImage bgra =
                f.image.format() == QImage::Format_RGB32
                    ? f.image
                    : f.image.convertToFormat(QImage::Format_RGB32);
            const double convMs = msSince(tc0);

            auto owner = std::make_shared<QImage>(bgra);
            evision::core::Frame cf;
            cf.width = std::uint32_t(bgra.width());
            cf.height = std::uint32_t(bgra.height());
            cf.format = evision::core::PixelFormat::BGRA32;
            cf.sequenceNumber = f.sequence;
            cf.timestampNs = f.timestampMs * 1'000'000;
            cf.buffer.cpu.data =
                reinterpret_cast<const std::byte*>(owner->constBits());
            cf.buffer.cpu.size = std::size_t(owner->sizeInBytes());
            cf.buffer.cpu.owner = owner;
            cf.buffer.planes[0].stride = std::uint32_t(bgra.bytesPerLine());

            const auto td0 = std::chrono::steady_clock::now();
            const auto dets = detector.detect(cf);
            const double inferMs = msSince(td0);
            inferSum += inferMs;
            convSum += convMs;
            detTotal += int(dets.size());
            ++frames;

            char buf[512];
            std::snprintf(buf, sizeof buf, "F,%llu,%lld,%.3f,%d,%d,%d,%.3f\n",
                          (unsigned long long)f.sequence,
                          (long long)f.timestampMs, inferMs, int(dets.size()),
                          bgra.width(), bgra.height(), convMs);
            out << buf;
            for (const auto& d : dets) {
                std::snprintf(buf, sizeof buf,
                              "D,%llu,%d,%.4f,%.2f,%.2f,%.2f,%.2f\n",
                              (unsigned long long)f.sequence, d.classId,
                              double(d.confidence), d.x, d.y, d.w, d.h);
                out << buf;
            }
            if ((frames % 60) == 0) {
                std::fprintf(stderr,
                             "[bench] %d frames, %.1f fps, infer mean "
                             "%.1f ms, conv mean %.1f ms, dets %d\n",
                             frames,
                             frames * 1000.0 / double(wall.elapsed()),
                             inferSum / frames, convSum / frames, detTotal);
            }

            if (a.frames > 0 && frames >= a.frames)
                break;
        } else if (sinceFrame.elapsed() > 4000) {
            std::fprintf(stderr, "[bench] no frame for 4 s, stopping\n");
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    src->close();
    out.close();
    std::printf("SUMMARYR,frames=%d,dets=%d,infer_mean_ms=%.2f,"
                "convert_mean_ms=%.2f\n",
                frames, detTotal, frames ? inferSum / frames : 0.0,
                frames ? convSum / frames : 0.0);
    return 0;
#endif
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    Args a;
    if (!parse(argc, argv, &a)) {
        std::fprintf(stderr, "bad arguments\n");
        return 2;
    }
    return a.replayMode ? runReplay(a) : runRecord(a);
}
