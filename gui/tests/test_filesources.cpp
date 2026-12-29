#include <QtTest>

#include <QFileInfo>
#include <QImage>
#include <QPainter>
#include <QTemporaryDir>

#include "video/ImageFileFrameSource.h"
#include "video/VideoFileFrameSource.h"

// ------------------------------------------------------------------ #
// File inputs: ImageFileFrameSource always builds; VideoFileFrameSource
// builds with or without Qt Multimedia, so the video slot covers BOTH
// paths — real playback when the module is present (a sample path comes
// from EVISION_TEST_VIDEO, QSKIP otherwise) and the clear "not available"
// error when it is not.
// ------------------------------------------------------------------ #
using namespace evision;

class TestFileSources : public QObject {
    Q_OBJECT
private slots:
    void imageLoadsAndRepeats();
    void imageReplaceKeepsPreviousOnError();
    void imageDeskGateStopsClock();
    void imageMissingFile();
    void videoOpenAndTransport();
    void videoGatePauseRightAfterOpen();
};

namespace {
QString writeStill(const QString& dir, const QString& name, int w, int h,
                   const QColor& fill)
{
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(fill);
    const QString path = dir + QLatin1Char('/') + name;
    img.save(path);
    return path;
}
} // namespace

void TestFileSources::imageLoadsAndRepeats()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString a = writeStill(tmp.path(), QStringLiteral("a.png"), 320, 180,
                                 Qt::red);
    const QString b = writeStill(tmp.path(), QStringLiteral("b.png"), 640, 360,
                                 Qt::blue);

    ImageFileFrameSource src;
    QVERIFY(src.open(a));
    QVERIFY(src.isOpen());
    QCOMPARE(src.imageSize(), QSize(320, 180));

    const Frame first = src.grabFrame();
    QVERIFY(first.valid);
    QCOMPARE(first.image.size(), QSize(320, 180));
    // The picture is a SYNTHETIC VIDEO SIGNAL (static image promoted to a
    // video stream): the source's own clock bumps sequence and stamps the
    // capture moment, so the metrics measure it like a camera feed.
    QVERIFY(first.sequence != 0);
    QVERIFY(first.timestampMs >= 0);   // stream clock: ms since open
    QVERIFY(first.captureMs > 0);

    // Every pull returns the SAME pixels: several views and the model
    // tract share one source (a one-shot hand-out starved all but the
    // first consumer). The stream, however, keeps advancing — a pull
    // after at least one tick carries a higher sequence.
    const Frame again = src.grabFrame();
    QVERIFY(again.valid);
    QCOMPARE(again.image.cacheKey(), first.image.cacheKey());
    QTRY_VERIFY(src.grabFrame().sequence > first.sequence);

    // Signal rate is clamped to the documented 1..120 fps window.
    src.setFrameRate(0.0);
    QCOMPARE(src.frameRate(), 1.0);
    src.setFrameRate(1000.0);
    QCOMPARE(src.frameRate(), 120.0);
    src.setFrameRate(30.0);

    // The view binding's open("") is a no-op while a picture is loaded.
    QVERIFY(src.open(QString()));
    QVERIFY(src.isOpen());
    QCOMPARE(src.imageSize(), QSize(320, 180));

    // An explicit open() replaces the picture in place, no restart.
    QVERIFY(src.open(b));
    QCOMPARE(src.imageSize(), QSize(640, 360));
    const Frame replaced = src.grabFrame();
    QVERIFY(replaced.valid);
    QCOMPARE(replaced.image.size(), QSize(640, 360));
    QVERIFY(replaced.image.cacheKey() != first.image.cacheKey());

    src.close();
    QVERIFY(!src.isOpen());
    QVERIFY(!src.grabFrame().valid);
}

void TestFileSources::imageReplaceKeepsPreviousOnError()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString a = writeStill(tmp.path(), QStringLiteral("a.png"), 200, 100,
                                 Qt::green);

    ImageFileFrameSource src;
    QVERIFY(src.open(a));
    const Frame before = src.grabFrame();
    QVERIFY(before.valid);

    const QString missing = tmp.path() + QStringLiteral("/no-such.png");
    QVERIFY(!src.open(missing));
    QVERIFY(!src.lastError().isEmpty());
    // The failed load must not blank the screen: the previous picture stays.
    QVERIFY(src.isOpen());
    const Frame after = src.grabFrame();
    QVERIFY(after.valid);
    QCOMPARE(after.image.cacheKey(), before.image.cacheKey());
}

void TestFileSources::imageDeskGateStopsClock()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString a = writeStill(tmp.path(), QStringLiteral("gate.png"), 160,
                                 90, Qt::yellow);

    ImageFileFrameSource src;
    QVERIFY(src.open(a));
    QVERIFY(src.isActive());
    const quint64 running = src.sequence();
    QTRY_VERIFY(src.grabFrame().sequence > running);   // clock is running

    // CONFIG (unfrozen desk): an OFFLINE source stops. The synthetic
    // clock parks, sequence and picture stay — no work is done.
    src.setActive(false);
    QVERIFY(!src.isActive());
    const quint64 parked = src.sequence();
    QTest::qWait(150);
    QCOMPARE(src.sequence(), parked);
    QVERIFY(src.isOpen());
    const Frame still = src.grabFrame();
    QVERIFY(still.valid);
    QCOMPARE(still.image.size(), QSize(160, 90));

    // Re-freeze resumes with a fresh frame at once, not one interval later.
    src.setActive(true);
    QVERIFY(src.isActive());
    QVERIFY(src.sequence() > parked);
    QTRY_VERIFY(src.grabFrame().sequence > parked);

    // A picture (re)loaded while parked does not start the clock; the
    // pixels are ready and the resume path starts it.
    src.setActive(false);
    QVERIFY(src.open(a));
    const quint64 reloaded = src.sequence();
    QTest::qWait(120);
    QCOMPARE(src.sequence(), reloaded);
    src.setActive(true);
    QVERIFY(src.sequence() > reloaded);
}

void TestFileSources::imageMissingFile()
{
    ImageFileFrameSource src;
    QVERIFY(!src.open(QString()));      // nothing selected
    QVERIFY(!src.lastError().isEmpty());
    QVERIFY(!src.open(QStringLiteral("C:/no/such/file.jpg")));
    QVERIFY(!src.lastError().isEmpty());
    QVERIFY(!src.grabFrame().valid);
}

void TestFileSources::videoOpenAndTransport()
{
    VideoFileFrameSource src;
#ifdef EVISION_HAS_MULTIMEDIA
    const QString path = qEnvironmentVariable("EVISION_TEST_VIDEO");
    if (path.isEmpty() || !QFileInfo::exists(path))
        QSKIP("EVISION_TEST_VIDEO not set: skipping real-file playback");

    QVERIFY(src.open(path));
    QVERIFY(src.isOpen());
    QTRY_VERIFY_WITH_TIMEOUT(src.duration() > 0, 15000);
    QTRY_VERIFY_WITH_TIMEOUT(!src.videoSize().isEmpty(), 15000);
    QTRY_VERIFY_WITH_TIMEOUT(src.position() > 0, 15000);

    Frame f;
    QTRY_VERIFY_WITH_TIMEOUT((f = src.grabFrame()).valid, 15000);
    // Video frames are measured (sequence != 0) and carry the SOURCE
    // position in timestampMs, separate from the monotonic stamps.
    QVERIFY(f.sequence != 0);
    QVERIFY(f.timestampMs >= 0);
    QVERIFY(f.captureMs > 0);
    QVERIFY(f.deliveredMs >= f.captureMs);

    src.pause();
    QTRY_COMPARE_WITH_TIMEOUT(src.state(), VideoFileFrameSource::Paused, 5000);
    const qint64 mid = src.duration() / 2;
    src.seek(mid);
    QTRY_VERIFY_WITH_TIMEOUT(qAbs(src.position() - mid) < 1500, 5000);
    // The seek must restart decoding at the target, not just move the
    // slider: a frame whose SOURCE timestamp is near `mid` has to arrive
    // (catch the qcom flush-seek wedge silently parking the worker).
    Frame atSeek;
    QTRY_VERIFY_WITH_TIMEOUT((atSeek = src.grabFrame()).valid
                                 && qAbs(atSeek.timestampMs - mid) < 1500,
                             8000);

    const qint64 beforeStep = src.position();
    src.stepForward();
    QTRY_VERIFY_WITH_TIMEOUT(src.position() > beforeStep, 5000);
    QCOMPARE(src.state(), VideoFileFrameSource::Paused);

    src.setRate(10.0);                     // clamped to the documented 4x
    QCOMPARE(src.rate(), 4.0);
    src.setRate(1.0);

    src.stopPlayback();
    QCOMPARE(src.state(), VideoFileFrameSource::Stopped);
    QTRY_COMPARE_WITH_TIMEOUT(src.position(), qint64(0), 5000);
    src.close();
    QVERIFY(!src.isOpen());
#else
    QVERIFY(!src.open(QStringLiteral("whatever.mp4")));
    QVERIFY(src.lastError().contains(QStringLiteral("Qt Multimedia")));
    QVERIFY(!src.isOpen());
#endif
}

void TestFileSources::videoGatePauseRightAfterOpen()
{
    VideoFileFrameSource src;
#ifdef EVISION_HAS_MULTIMEDIA
    const QString path = qEnvironmentVariable("EVISION_TEST_VIDEO");
    if (path.isEmpty() || !QFileInfo::exists(path))
        QSKIP("EVISION_TEST_VIDEO not set: skipping real-file playback");

    // The desk gate pauses IMMEDIATELY after open(), before the
    // GStreamer worker has reported Playing (its state lags through a
    // queued signal). The decoder must settle Paused and stay there —
    // this is the exact path that let a file play behind "STREAM PAUSED".
    QVERIFY(src.open(path));
    src.pause();
    QTRY_COMPARE_WITH_TIMEOUT(src.state(), VideoFileFrameSource::Paused, 15000);
    QTRY_VERIFY_WITH_TIMEOUT(src.duration() > 0, 15000);
    const qint64 parked = src.position();
    QTest::qWait(400);
    QVERIFY2(qAbs(src.position() - parked) <= 150,
             qPrintable(QStringLiteral("decoder moved while gated: %1 -> %2 ms")
                            .arg(parked)
                            .arg(src.position())));

    // The gate resumes through play(); the source then reports Playing.
    src.play();
    QTRY_COMPARE_WITH_TIMEOUT(src.state(), VideoFileFrameSource::Playing, 15000);
    src.close();
#else
    QVERIFY(!src.open(QStringLiteral("whatever.mp4")));
#endif
}

QTEST_MAIN(TestFileSources)
#include "test_filesources.moc"
