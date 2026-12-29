#include "HlsSeekProbe.h"
#include "LiveDelayProxy.h"
#include "LiveWebFrameSource.h"
#include "LiveWebResolver.h"
#include "UrlTools.h"

#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QtTest>

#include <atomic>

using namespace evision::social;

namespace {

QString fixture(const QString& name)
{
    const QString path = QString::fromUtf8(SOCIAL_FIXTURE_DIR "/") + name;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QString();
    return QString::fromUtf8(file.readAll());
}

bool liveEnabled()
{
    return qgetenv("LIVEWEB_LIVE") == "1";
}

QString liveUrl()
{
    return qEnvironmentVariable(
        "LIVEWEB_URL", "https://www.youtube.com/watch?v=aVAO2wSUsPo");
}

} // namespace

class SocialTests : public QObject
{
    Q_OBJECT

private slots:
    void urlHandles_data();
    void urlHandles();
    void canonicalUrlTool();
    void displayNameTool();
    void maskedUrlTool();

    void watchPageExtraction();
    void watchPageFallbackKey();

    void playerLive();
    void playerVod();
    void playerNotPlayable();
    void playerGarbage();

    void masterParseAndPick();
    void masterPickBelow720();
    void masterPickHevcOnly();
    void masterEmpty();

    void invalidUrlRejected();
    void delayedPlaylistParse();
    void delayedPlaylistBuild();
    void delayedPlaylistEdges();
    void liveFrames();
    void liveKeepAlive();
    void liveOpenCloseCycles();
    void liveRejectsVod();
    void liveBackSeek();
    void liveLag();
};

void SocialTests::urlHandles_data()
{
    QTest::addColumn<QString>("input");
    QTest::addColumn<bool>("expected");

    QTest::newRow("watch") << QStringLiteral(
        "https://www.youtube.com/watch?v=aVAO2wSUsPo&t=42s&si=xyz&feature=share&pp=abc")
        << true;
    QTest::newRow("live") << QStringLiteral(
        "https://www.youtube.com/live/aVAO2wSUsPo?si=xyz") << true;
    QTest::newRow("youtu.be") << QStringLiteral(
        "https://youtu.be/aVAO2wSUsPo?t=5") << true;
    QTest::newRow("youtu.be-noscheme") << QStringLiteral(
        "youtu.be/aVAO2wSUsPo") << true;
    QTest::newRow("shorts") << QStringLiteral(
        "https://youtube.com/shorts/aVAO2wSUsPo") << true;
    QTest::newRow("embed") << QStringLiteral(
        "https://www.youtube.com/embed/aVAO2wSUsPo?start=10") << true;
    QTest::newRow("nocookie") << QStringLiteral(
        "https://www.youtube-nocookie.com/embed/aVAO2wSUsPo") << true;
    QTest::newRow("bare-id") << QStringLiteral("aVAO2wSUsPo") << true;
    QTest::newRow("vimeo") << QStringLiteral(
        "https://vimeo.com/123456") << false;
    QTest::newRow("youtube-root") << QStringLiteral(
        "https://www.youtube.com/") << false;
    QTest::newRow("short-id") << QStringLiteral(
        "https://www.youtube.com/watch?v=short") << false;
    QTest::newRow("empty") << QString() << false;
}

void SocialTests::urlHandles()
{
    QFETCH(QString, input);
    QFETCH(bool, expected);
    QCOMPARE(handles(input), expected);
    QCOMPARE(!videoId(input).isEmpty(), expected);
}

void SocialTests::canonicalUrlTool()
{
    const QString want = QStringLiteral(
        "https://www.youtube.com/watch?v=aVAO2wSUsPo");
    QCOMPARE(canonicalUrl(QStringLiteral(
        "https://www.youtube.com/watch?v=aVAO2wSUsPo&t=42s&si=x&feature=share")),
        want);
    QCOMPARE(canonicalUrl(QStringLiteral(
        "https://youtu.be/aVAO2wSUsPo?t=5")), want);
    QCOMPARE(canonicalUrl(QStringLiteral(
        "https://www.youtube.com/live/aVAO2wSUsPo?si=x")), want);
    QCOMPARE(canonicalUrl(QStringLiteral(
        "https://www.youtube.com/shorts/aVAO2wSUsPo")), want);
    QCOMPARE(canonicalUrl(QStringLiteral("aVAO2wSUsPo")), want);
    QVERIFY(canonicalUrl(QStringLiteral("https://vimeo.com/123456")).isEmpty());
}

void SocialTests::displayNameTool()
{
    QCOMPARE(displayName(QStringLiteral("https://youtu.be/aVAO2wSUsPo")),
             QStringLiteral("YouTube live aVAO2wSUsPo"));
    QVERIFY(displayName(QStringLiteral("nope")).isEmpty());
}

void SocialTests::maskedUrlTool()
{
    const QString signedUrl = QStringLiteral(
        "https://manifest.googlevideo.com/api/manifest/hls_variant/fixture"
        "?id=secret&expire=1234&ip=203.0.113.9&sig=abcdef");
    const QString masked = maskedUrl(signedUrl);
    QCOMPARE(masked, QStringLiteral("https://manifest.googlevideo.com/..."));
    QVERIFY(!masked.contains(QStringLiteral("sig")));
    QVERIFY(!masked.contains(QStringLiteral("expire")));
    QVERIFY(!masked.contains(QStringLiteral("secret")));
    QCOMPARE(maskedUrl(QStringLiteral("https://www.youtube.com/watch?v=x")),
             QStringLiteral("https://www.youtube.com/..."));
}

void SocialTests::watchPageExtraction()
{
    const QString html = fixture(QStringLiteral("watch_page.html"));
    QVERIFY(!html.isEmpty());

    detail::WatchPageFields fields;
    QVERIFY(detail::extractWatchPageFields(html, fields));
    QCOMPARE(fields.visitorData, QStringLiteral("CgsxMjM0NTY3ODkw="));
    QCOMPARE(fields.apiKey, QStringLiteral("AIzaSyFixtureKey_42"));
}

void SocialTests::watchPageFallbackKey()
{
    detail::WatchPageFields fields;
    QVERIFY(!detail::extractWatchPageFields(
        QStringLiteral("<html><body>no data</body></html>"), fields));
    QVERIFY(fields.visitorData.isEmpty());
    QVERIFY(!fields.apiKey.isEmpty());   // built-in fallback
}

void SocialTests::playerLive()
{
    const QByteArray json = fixture(QStringLiteral("player_live.json")).toUtf8();
    QVERIFY(!json.isEmpty());

    detail::PlayerInfo info;
    QString error;
    QVERIFY2(detail::parsePlayerResponse(json, info, error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(info.status, QStringLiteral("OK"));
    QCOMPARE(info.videoId, QStringLiteral("aVAO2wSUsPo"));
    QCOMPARE(info.title, QStringLiteral("Fixture live camera"));
    QVERIFY(info.isLive);
    QVERIFY(info.hlsManifestUrl.startsWith(
        QStringLiteral("https://manifest.googlevideo.com/")));
}

void SocialTests::playerVod()
{
    const QByteArray json = fixture(QStringLiteral("player_vod.json")).toUtf8();
    QVERIFY(!json.isEmpty());

    detail::PlayerInfo info;
    QString error;
    QVERIFY(detail::parsePlayerResponse(json, info, error));
    QCOMPARE(info.status, QStringLiteral("OK"));
    // isLiveContent is true for finished broadcasts; only isLive counts.
    QVERIFY(!info.isLive);
}

void SocialTests::playerNotPlayable()
{
    const QByteArray json =
        fixture(QStringLiteral("player_not_playable.json")).toUtf8();
    QVERIFY(!json.isEmpty());

    detail::PlayerInfo info;
    QString error;
    QVERIFY(detail::parsePlayerResponse(json, info, error));
    QCOMPARE(info.status, QStringLiteral("LOGIN_REQUIRED"));
    QVERIFY(info.reason.contains(QStringLiteral("not a bot")));
}

void SocialTests::playerGarbage()
{
    detail::PlayerInfo info;
    QString error;
    QVERIFY(!detail::parsePlayerResponse(
        QByteArrayLiteral("<html>not json</html>"), info, error));
    QVERIFY(!error.isEmpty());
}

void SocialTests::masterParseAndPick()
{
    const QString base = QStringLiteral(
        "https://manifest.googlevideo.com/api/manifest/hls_variant/fixture/");
    const QVector<detail::HlsVariant> variants = detail::parseMasterPlaylist(
        fixture(QStringLiteral("master.m3u8")), base);
    QCOMPARE(variants.size(), 5);

    const int chosen = detail::pickVariantIndex(variants);
    QCOMPARE(chosen, 1);
    QCOMPARE(variants.at(chosen).height, 720);
    QCOMPARE(variants.at(chosen).width, 1280);
    QCOMPARE(variants.at(chosen).url,
             base + QStringLiteral("magic-720.m3u8?id=secret&sig=abcdef"));
    QCOMPARE(variants.at(0).url,
             base + QStringLiteral("1080/index.m3u8"));
    QCOMPARE(variants.at(0).height, 1080);
}

void SocialTests::masterPickBelow720()
{
    const QVector<detail::HlsVariant> variants = detail::parseMasterPlaylist(
        fixture(QStringLiteral("master_no720.m3u8")),
        QStringLiteral("https://manifest.googlevideo.com/api/manifest/x/"));
    QCOMPARE(variants.size(), 3);
    const int chosen = detail::pickVariantIndex(variants);
    QCOMPARE(variants.at(chosen).height, 480);
    // The cap is honoured before the preference list.
    const int capped = detail::pickVariantIndex(variants, 360);
    QCOMPARE(variants.at(capped).height, 360);
}

void SocialTests::masterPickHevcOnly()
{
    const QVector<detail::HlsVariant> variants = detail::parseMasterPlaylist(
        fixture(QStringLiteral("master_hevc_only.m3u8")),
        QStringLiteral("https://manifest.googlevideo.com/api/manifest/x/"));
    QCOMPARE(variants.size(), 2);
    const int chosen = detail::pickVariantIndex(variants);
    QCOMPARE(variants.at(chosen).height, 480);
}

void SocialTests::masterEmpty()
{
    const QVector<detail::HlsVariant> variants = detail::parseMasterPlaylist(
        QStringLiteral("#EXTM3U\n#EXT-X-ENDLIST\n"), QString());
    QVERIFY(variants.isEmpty());
    QCOMPARE(detail::pickVariantIndex(variants), -1);
}

void SocialTests::invalidUrlRejected()
{
    LiveWebFrameSource source;
    QVERIFY(!source.open(QStringLiteral("https://vimeo.com/123456")));
    QVERIFY(!source.isOpen());
    QCOMPARE(int(source.state()), int(LiveWebFrameSource::Error));
    QVERIFY(source.lastError().contains(QStringLiteral("Unsupported URL")));
}

void SocialTests::liveFrames()
{
    if (!liveEnabled())
        QSKIP("set LIVEWEB_LIVE=1 to run the live test");

    LiveWebFrameSource source;
    QSignalSpy states(&source, &LiveWebFrameSource::stateChanged);
    QVERIFY(source.open(liveUrl()));

    QElapsedTimer wall;
    wall.start();
    qint64 firstMs = -1;
    quint64 lastSequence = 0;
    int frames = 0;
    QSize size;

    // A slow uplink needs 7-21 s before the first HLS request even starts
    // (watch page 1.4 MB at 6-16 s, player API ~3 s, master ~2 s).
    while (wall.elapsed() < 45000 && firstMs < 0) {
        QTest::qWait(25);
        const evision::Frame frame = source.grabFrame();
        if (!frame.valid)
            continue;
        firstMs = wall.elapsed();
        lastSequence = frame.sequence;
        frames = 1;
        size = frame.image.size();
    }
    QVERIFY2(firstMs >= 0,
             qPrintable(source.lastError().isEmpty()
                 ? QStringLiteral("no frame within 45 s, state=%1")
                       .arg(int(source.state()))
                 : source.lastError()));
    QCOMPARE(int(source.state()), int(LiveWebFrameSource::Streaming));
    QVERIFY(firstMs <= 45000);

    QElapsedTimer window;
    window.start();
    while (window.elapsed() < 20000) {
        QTest::qWait(25);
        const evision::Frame frame = source.grabFrame();
        if (!frame.valid || frame.sequence == lastSequence)
            continue;
        lastSequence = frame.sequence;
        ++frames;
    }
    source.close();
    QCOMPARE(int(source.state()), int(LiveWebFrameSource::Stopped));
    QVERIFY2(frames >= 30,
             qPrintable(QStringLiteral("only %1 frames").arg(frames)));
    QVERIFY(size.width() >= 640 && size.height() >= 360);
    QCOMPARE(source.sourceUrl(), canonicalUrl(source.sourceUrl()));
    QVERIFY(states.size() > 0);
}

void SocialTests::liveKeepAlive()
{
    if (!liveEnabled())
        QSKIP("set LIVEWEB_LIVE=1 to run the live test");

    // Every 10 s window of a two-minute watch must deliver fresh frames;
    // a picture that stalled 15-30 s in used to recover only by re-picking
    // the source. Mirrors the GUI usage (long watch).
    LiveWebFrameSource source;
    QVERIFY(source.open(liveUrl()));

    QElapsedTimer wall;
    wall.start();
    quint64 lastSequence = 0;
    while (wall.elapsed() < 20000 && lastSequence == 0) {
        QTest::qWait(50);
        const evision::Frame frame = source.grabFrame();
        if (frame.valid)
            lastSequence = frame.sequence;
    }
    QVERIFY2(lastSequence != 0,
             qPrintable(source.lastError().isEmpty()
                 ? QStringLiteral("no first frame in 20 s, state=%1")
                       .arg(int(source.state()))
                 : source.lastError()));

    for (int covered = 0; covered < 120; covered += 10) {
        int fresh = 0;
        QElapsedTimer window;
        window.start();
        while (window.elapsed() < 10000) {
            QTest::qWait(50);
            const evision::Frame frame = source.grabFrame();
            if (!frame.valid || frame.sequence == lastSequence)
                continue;
            lastSequence = frame.sequence;
            ++fresh;
        }
        qInfo("[KEEPALIVE] %d s: %d frames, state=%d", covered + 10, fresh,
              int(source.state()));
        QVERIFY2(fresh > 0,
                 qPrintable(QStringLiteral("stalled at %1 s: state=%2 err=%3")
                                .arg(covered + 10)
                                .arg(int(source.state()))
                                .arg(source.lastError())));
    }

    source.close();
    QCOMPARE(int(source.state()), int(LiveWebFrameSource::Stopped));
}

void SocialTests::liveOpenCloseCycles()
{
    if (!liveEnabled())
        QSKIP("set LIVEWEB_LIVE=1 to run the live test");

    for (int cycle = 0; cycle < 5; ++cycle) {
        LiveWebFrameSource source;
        QVERIFY(source.open(liveUrl()));
        QElapsedTimer timer;
        timer.start();
        bool gotFrame = false;
        while (timer.elapsed() < 30000 && !gotFrame) {
            QTest::qWait(50);
            gotFrame = source.grabFrame().valid;
        }
        source.close();
        QVERIFY2(gotFrame,
                 qPrintable(QStringLiteral("cycle %1: no frame (%2)")
                                .arg(cycle).arg(source.lastError())));
        QCOMPARE(int(source.state()), int(LiveWebFrameSource::Stopped));
        QVERIFY(!source.isOpen());
    }
}

void SocialTests::liveRejectsVod()
{
    if (!liveEnabled())
        QSKIP("set LIVEWEB_LIVE=1 to run the live test");

    LiveWebFrameSource source;
    QVERIFY(source.open(QStringLiteral(
        "https://www.youtube.com/watch?v=dQw4w9WgXcQ")));
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 40000
           && source.state() != LiveWebFrameSource::Error
           && source.state() != LiveWebFrameSource::Stopped) {
        QTest::qWait(50);
    }
    QCOMPARE(int(source.state()), int(LiveWebFrameSource::Error));
    QVERIFY2(source.lastError().contains(QStringLiteral("not a live")),
             qPrintable(source.lastError()));
    source.close();
}

namespace {

// A synthetic live media playlist: `count` 5 s segments from `baseSeq`.
QByteArray sampleLivePlaylist(int count, qint64 baseSeq)
{
    QByteArray text = "#EXTM3U\n#EXT-X-VERSION:3\n"
                      "#EXT-X-TARGETDURATION:5\n"
                      "#EXT-X-MEDIA-SEQUENCE:";
    text += QByteArray::number(baseSeq);
    text += '\n';
    for (int i = 0; i < count; ++i) {
        text += "#EXTINF:5.000,\n";
        text += "https://example.com/sq/";
        text += QByteArray::number(baseSeq + i);
        text += "/seg.ts\n";
    }
    return text;
}

} // namespace

void SocialTests::delayedPlaylistParse()
{
    detail::ParsedPlaylist parsed;
    QVERIFY(detail::parseMediaPlaylist(
        sampleLivePlaylist(20, 1000), &parsed));
    QCOMPARE(parsed.targetDuration, 5);
    QCOMPARE(int(parsed.segments.size()), 20);
    QCOMPARE(parsed.segments.first().sequence, qint64(1000));
    QCOMPARE(parsed.segments.last().sequence, qint64(1019));
    QCOMPARE(parsed.segments.last().durationMs, qint64(5000));
    QVERIFY(parsed.segments.last().uri.endsWith("/sq/1019/seg.ts"));
    QCOMPARE(parsed.totalMs(), qint64(100000));

    detail::ParsedPlaylist garbage;
    QVERIFY(!detail::parseMediaPlaylist("<html>nope</html>", &garbage));
    QVERIFY(!detail::parseMediaPlaylist(QByteArray(), &garbage));
}

void SocialTests::delayedPlaylistBuild()
{
    detail::ParsedPlaylist parsed;
    QVERIFY(detail::parseMediaPlaylist(
        sampleLivePlaylist(20, 1000), &parsed));

    // Lag 0: the window ends at the live edge (segments 1012..1019).
    const QByteArray live = detail::buildDelayedPlaylist(parsed, 0);
    QVERIFY(live.startsWith("#EXTM3U\n"));
    QVERIFY(live.contains("#EXT-X-MEDIA-SEQUENCE:1012\n"));
    QCOMPARE(live.count("#EXTINF:5.000,\n"), 8);

    // Lag 60 s = 12 segments back: the window ends at 1007.
    const QByteArray delayed = detail::buildDelayedPlaylist(parsed, 60000);
    QVERIFY(delayed.contains("#EXT-X-MEDIA-SEQUENCE:1000\n"));
    QVERIFY(delayed.contains("/sq/1007/seg.ts"));
    QVERIFY(!delayed.contains("/sq/1008/seg.ts"));
    QVERIFY(delayed.contains("#EXT-X-TARGETDURATION:5\n"));
    QCOMPARE(delayed.count("#EXTINF:5.000,\n"), 8);
}

void SocialTests::delayedPlaylistEdges()
{
    // A lag deeper than the window clamps to the oldest segment; an empty
    // playlist builds nothing (the proxy answers 503).
    detail::ParsedPlaylist parsed;
    QVERIFY(detail::parseMediaPlaylist(
        sampleLivePlaylist(20, 1000), &parsed));
    const QByteArray deep = detail::buildDelayedPlaylist(parsed, 10 * 3600 * 1000);
    QVERIFY(deep.contains("#EXT-X-MEDIA-SEQUENCE:1000\n"));
    QCOMPARE(deep.count("#EXTINF"), 1);

    detail::ParsedPlaylist empty;
    QVERIFY(detail::buildDelayedPlaylist(empty, 60000).isEmpty());
}

// Experiment: can the live HLS session be rewound? Transport must
// work; whether hlsdemux actually goes back is the measurement itself
// (printed as [BACKSEEK]), not a pass/fail of the suite.
void SocialTests::liveBackSeek()
{
    if (!liveEnabled())
        QSKIP("set LIVEWEB_LIVE=1 to run the live test");

    LiveWebResolver resolver;
    const ResolveResult resolved = resolver.resolve(liveUrl());
    QVERIFY2(resolved.ok, qPrintable(resolved.error));
    QVERIFY(resolved.stream.isLive);
    QVERIFY(!resolved.stream.variantUrl.isEmpty());

    std::atomic<bool> stop{false};
    if (qgetenv("BACKSEEK_DUMP") == "1") {
        QFile out(QStringLiteral("/tmp/variant_url.txt"));
        if (out.open(QIODevice::WriteOnly))
            out.write(resolved.stream.variantUrl.toUtf8());
        qInfo("[BACKSEEK_DUMP] variant url length %d",
              int(resolved.stream.variantUrl.size()));
        return;
    }
    // Stage A leaks its pipeline on purpose (a stuck seek cannot be torn
    // down), and the leaked stream keeps the HW decoder busy, which starves
    // the later stages. BACKSEEK_STAGE=C runs mode C alone in a fresh
    // process; empty runs the whole sequence.
    const QByteArray onlyStage = qgetenv("BACKSEEK_STAGE");
    if (onlyStage == "C") {
        SeekProbeConfig warmPauseConfig;
        warmPauseConfig.backMs = 60000;
        warmPauseConfig.seekWatchdogMs = 15000;
        warmPauseConfig.watchAfterMs = 25000;
        warmPauseConfig.pausedAfterWarmup = true;
        const SeekProbeReport warmPaused =
            runSeekProbe(resolved.stream.variantUrl, warmPauseConfig, &stop);
        qInfo("[BACKSEEK3] frames %d | pts [%lld..%lld] target %lld | "
              "returned=%d accepted=%d wentBack=%d err=%s",
              warmPaused.framesAfter,
              static_cast<long long>(warmPaused.afterMinPtsMs),
              static_cast<long long>(warmPaused.afterMaxPtsMs),
              static_cast<long long>(warmPaused.targetMs),
              int(warmPaused.seekCallReturned), int(warmPaused.seekAccepted),
              int(warmPaused.wentBack), qPrintable(warmPaused.error));
        return;
    }

    SeekProbeConfig config;
    config.backMs = 60000;
    // Run 5 (35 s watchdog) confirmed the live seek never returns, so a
    // shorter bound is enough to record the fact; mode C below is the
    // actual candidate.
    config.seekWatchdogMs = 20000;
    config.watchAfterMs = 15000;
    const SeekProbeReport report =
        runSeekProbe(resolved.stream.variantUrl, config, &stop);
    qInfo("[BACKSEEK] frames %d -> %d | live edge %lld -> target %lld | "
          "after [%lld..%lld] | accepted=%d wentBack=%d",
          report.framesBefore, report.framesAfter,
          static_cast<long long>(report.preSeekLastPtsMs),
          static_cast<long long>(report.targetMs),
          static_cast<long long>(report.afterMinPtsMs),
          static_cast<long long>(report.afterMaxPtsMs),
          int(report.seekAccepted), int(report.wentBack));
    QVERIFY2(report.reachedStream, qPrintable(report.error));

    // Stage B: a fresh pipeline seeks while PAUSED (the canonical start
    // position path) to the target learned above, then plays.
    SeekProbeConfig pausedConfig;
    pausedConfig.startTargetMs = report.targetMs;
    const SeekProbeReport paused =
        runSeekProbe(resolved.stream.variantUrl, pausedConfig, &stop);
    qInfo("[BACKSEEK2] frames %d | pts [%lld..%lld] target %lld | "
          "returned=%d accepted=%d wentBack=%d err=%s",
          paused.framesAfter,
          static_cast<long long>(paused.afterMinPtsMs),
          static_cast<long long>(paused.afterMaxPtsMs),
          static_cast<long long>(paused.targetMs),
          int(paused.seekCallReturned), int(paused.seekAccepted),
          int(paused.wentBack), qPrintable(paused.error));

    // Stage C: warm up on a live pipeline (the demux has the playlist by
    // then), PAUSE, seek back, resume. Last cheap variant before the
    // restart-with-offset plan B.
    SeekProbeConfig warmPauseConfig;
    warmPauseConfig.backMs = 60000;
    warmPauseConfig.seekWatchdogMs = 15000;
    warmPauseConfig.watchAfterMs = 25000;
    warmPauseConfig.pausedAfterWarmup = true;
    const SeekProbeReport warmPaused =
        runSeekProbe(resolved.stream.variantUrl, warmPauseConfig, &stop);
    qInfo("[BACKSEEK3] frames %d | pts [%lld..%lld] target %lld | "
          "returned=%d accepted=%d wentBack=%d err=%s",
          warmPaused.framesAfter,
          static_cast<long long>(warmPaused.afterMinPtsMs),
          static_cast<long long>(warmPaused.afterMaxPtsMs),
          static_cast<long long>(warmPaused.targetMs),
          int(warmPaused.seekCallReturned), int(warmPaused.seekAccepted),
          int(warmPaused.wentBack), qPrintable(warmPaused.error));
}

// The DVR lag slider plays through the local delayed-live proxy;
// frames must arrive with lag 60 s and the source must report the window.
void SocialTests::liveLag()
{
    if (!liveEnabled())
        QSKIP("set LIVEWEB_LIVE=1 to run the live test");

    LiveWebFrameSource source;
    source.setFirstFrameTimeoutMs(40000);
    source.setLagMs(60000);
    QVERIFY(source.open(liveUrl()));

    QElapsedTimer timer;
    timer.start();
    bool gotFrame = false;
    while (timer.elapsed() < 45000 && !gotFrame) {
        QTest::qWait(50);
        gotFrame = source.grabFrame().valid;
    }
    QVERIFY2(gotFrame,
             qPrintable(source.lastError().isEmpty()
                 ? QStringLiteral("no frame within 45 s, state=%1")
                       .arg(int(source.state()))
                 : source.lastError()));
    // Ladder, not one burst: the delayed window must keep advancing in
    // real time for a full 10 s stretch.
    int frames = 0;
    quint64 lastSeq = 0;
    QElapsedTimer window;
    window.start();
    while (window.elapsed() < 10000) {
        QTest::qWait(50);
        const evision::Frame f = source.grabFrame();
        if (f.valid && f.sequence != lastSeq) {
            lastSeq = f.sequence;
            ++frames;
        }
    }
    qInfo("[LAG] %d frames in 10 s through the delayed proxy, "
          "window=%lld ms, state=%d", frames,
          static_cast<long long>(source.playlistWindowMs()),
          int(source.state()));
    QVERIFY2(frames >= 50,
             qPrintable(QStringLiteral("only %1 frames in 10 s").arg(frames)));
    QVERIFY(source.playlistWindowMs() > 60000);
    QCOMPARE(source.lagMs(), qint64(60000));
    source.close();
}

QTEST_GUILESS_MAIN(SocialTests)
#include "tst_social.moc"
