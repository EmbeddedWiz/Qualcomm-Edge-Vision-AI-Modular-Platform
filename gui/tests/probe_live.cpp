// Live-path decode benchmark. Drives the
// PRODUCTION LiveWebFrameSource headlessly — InnerTube resolver, rolling
// HLS sessions, adaptive rendition, NEON convert — and reports the
// numbers the GUI's Profiling window builds on: time to first frame,
// sustained fps, convert cost, frame gaps, CPU, RSS.
//
// NOT a ctest: needs internet and a currently-live YouTube URL.
//
//   evision_probe_live --url https://www.youtube.com/watch?v=... \
//       [--seconds 60] [--mode hw|sw] [--lag 0]
//
// Prints one RESULT line; the [SOCIAL] breadcrumbs go to stderr.
#include <QCoreApplication>
#include <QSize>

#include <sys/resource.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

#include "core/FrameSource.h"
#include "video/DecodePref.h"
#include "video/social/LiveWebFrameSource.h"

namespace {

struct Args {
    QString url;
    int seconds = 60;
    QString mode = QStringLiteral("hw");
    qint64 lagMs = -1;   // -1 = leave the source default
};

bool parseArgs(int argc, char** argv, Args& a)
{
    for (int i = 1; i < argc; ++i) {
        const char* k = argv[i];
        const auto next = [&]() -> const char* {
            return i + 1 < argc ? argv[++i] : nullptr;
        };
        if (std::strcmp(k, "--url") == 0) {
            const char* v = next();
            if (!v) return false;
            a.url = QString::fromUtf8(v);
        } else if (std::strcmp(k, "--seconds") == 0) {
            const char* v = next();
            if (!v) return false;
            a.seconds = std::atoi(v);
        } else if (std::strcmp(k, "--mode") == 0) {
            const char* v = next();
            if (!v) return false;
            a.mode = QString::fromUtf8(v);
        } else if (std::strcmp(k, "--lag") == 0) {
            const char* v = next();
            if (!v) return false;
            a.lagMs = qint64(std::atoll(v));
        } else {
            return false;
        }
    }
    return !a.url.isEmpty() && a.seconds > 0;
}

double cpuSeconds()
{
    rusage ru{};
    if (getrusage(RUSAGE_SELF, &ru) != 0)
        return 0.0;
    return double(ru.ru_utime.tv_sec + ru.ru_stime.tv_sec)
           + double(ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1e6;
}

long peakRssKb()
{
    FILE* f = std::fopen("/proc/self/status", "r");
    if (!f)
        return -1;
    char line[256];
    long kb = -1;
    while (std::fgets(line, sizeof line, f)) {
        if (std::sscanf(line, "VmHWM: %ld kB", &kb) == 1)
            break;
    }
    std::fclose(f);
    return kb;
}

} // namespace

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QCoreApplication app(argc, argv);

    Args args;
    if (!parseArgs(argc, argv, args)) {
        std::fprintf(stderr,
                     "usage: evision_probe_live --url URL [--seconds N] "
                     "[--mode hw|sw] [--lag MS]\n");
        return 2;
    }
    evision::video::setDecodeMode(
        args.mode == QStringLiteral("sw")
            ? evision::video::DecodeMode::Software
            : evision::video::DecodeMode::Hardware);

    evision::social::LiveWebFrameSource source;
    if (args.lagMs >= 0)
        source.setLagMs(args.lagMs);

    int stateChanges = 0;
    int errors = 0;
    QString lastError;
    QObject::connect(&source,
                     &evision::social::LiveWebFrameSource::stateChanged,
                     &app, [&](int) { ++stateChanges; });
    QObject::connect(&source,
                     &evision::social::LiveWebFrameSource::streamError,
                     &app, [&](const QString& text) {
                         ++errors;
                         lastError = text;
                     });

    const qint64 tOpen = evision::monoMsNow();
    const bool opened = source.open(args.url);
    if (!opened) {
        std::fprintf(stderr, "RESULT,url=%s,mode=%s,error=open-rejected\n",
                     qPrintable(args.url), qPrintable(args.mode));
        return 3;
    }

    constexpr qint64 kFirstFrameLimitMs = 45000;
    quint64 lastSeq = 0;
    qint64 firstFrameMs = -1;
    qint64 windowStart = 0;
    qint64 lastFrameAt = -1;
    long frames = 0;
    long long convSum = 0;
    qint64 convMax = 0;
    qint64 maxGap = 0;
    int sizeChanges = 0;
    QSize lastSize;

    const double cpu0 = cpuSeconds();
    while (true) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        const evision::Frame frame = source.grabFrame();
        if (frame.valid && frame.sequence != lastSeq) {
            lastSeq = frame.sequence;
            const qint64 now = evision::monoMsNow();
            if (firstFrameMs < 0) {
                firstFrameMs = now - tOpen;
                windowStart = now;
            }
            ++frames;
            if (lastFrameAt >= 0 && now - lastFrameAt > maxGap)
                maxGap = now - lastFrameAt;
            lastFrameAt = now;
            const qint64 conv = frame.convertedMs - frame.captureMs;
            if (conv >= 0) {
                convSum += conv;
                if (conv > convMax)
                    convMax = conv;
            }
            if (frame.image.size() != lastSize) {
                lastSize = frame.image.size();
                ++sizeChanges;
            }
        }
        const qint64 now = evision::monoMsNow();
        if (windowStart > 0 && now - windowStart >= qint64(args.seconds) * 1000)
            break;
        if (windowStart == 0 && now - tOpen >= kFirstFrameLimitMs)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    const qint64 wallMs = (firstFrameMs >= 0) ? (lastFrameAt - windowStart) : 0;
    const double wall = double(wallMs) / 1000.0;
    const double cpu = cpuSeconds() - cpu0;
    const double fps = wall > 0.0 && frames > 1 ? double(frames - 1) / wall : 0.0;
    const double cpuPct = wall > 0.0 ? 100.0 * cpu / wall : 0.0;
    const double convAvgMs = frames > 0 ? double(convSum) / frames : 0.0;

    std::printf(
        "RESULT,url=%s,mode=%s,firstMs=%lld,frames=%ld,wallS=%.2f,fps=%.2f,"
        "cpuPct=%.1f,peakRssKb=%ld,w=%d,h=%d,convAvgMs=%.2f,convMaxMs=%lld,"
        "maxGapMs=%lld,sizeChanges=%d,stateChanges=%d,errors=%d%s%s\n",
        qPrintable(args.url), qPrintable(args.mode),
        static_cast<long long>(firstFrameMs), frames, wall, fps, cpuPct,
        peakRssKb(), lastSize.width(), lastSize.height(), convAvgMs,
        static_cast<long long>(convMax), static_cast<long long>(maxGap),
        sizeChanges, stateChanges, errors,
        lastError.isEmpty() ? "" : ",lastError=",
        lastError.isEmpty() ? "" : qPrintable(lastError));

    source.close();
    return frames > 0 ? 0 : 3;
}
