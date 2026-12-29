// Broadcast channel: the RGB32 -> NV12
// converter and the desk capture timer. The encoder/RTP half needs
// /dev/video18 and is covered by the board probes, not by ctest.
//
// Converter coverage: known BT.601 limited-range vectors, the NEON path
// bit-identical to the scalar definition (AArch64 only), padded source
// strides, and odd-dimension rejection. Capture coverage: an offscreen
// widget rendered into the target canvas with aspect-fit letterboxing,
// timer start/stop, and the even-size guard.

#include <QImage>
#include <QPainter>
#include <QTest>
#include <QWidget>

#include <vector>

#include "broadcast/BroadcastConfig.h"
#include "broadcast/DeskCapture.h"
#include "broadcast/RgbToNv12.h"

using namespace evision::broadcast;

namespace {

// Deterministic noise (no QRandomGenerator dependency on a fixed seed).
std::uint32_t lcgState = 0x12345678u;

std::uint32_t nextWord()
{
    lcgState = lcgState * 1664525u + 1013904223u;
    return 0xFF000000u | (lcgState & 0x00FFFFFFu);
}

QImage makeNoise(int width, int height)
{
    QImage image(width, height, QImage::Format_RGB32);
    for (int y = 0; y < height; ++y) {
        auto* row = reinterpret_cast<std::uint32_t*>(image.scanLine(y));
        for (int x = 0; x < width; ++x)
            row[x] = nextWord();
    }
    return image;
}

// A plain white top-level widget: paintEvent needs no moc.
class WhiteDesk : public QWidget {
public:
    using QWidget::QWidget;
protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), Qt::white);
    }
};

const std::uint8_t* yPlane(const std::vector<std::uint8_t>& frame)
{
    return frame.data();
}

const std::uint8_t* uvPlane(const std::vector<std::uint8_t>& frame, int width,
                            int height)
{
    return frame.data() + std::size_t(width) * std::size_t(height);
}

} // namespace

class BroadcastTest : public QObject {
    Q_OBJECT
private slots:
    void knownVectors();
    void oddDimensionsRejected();
    void paddedStride();
    void neonMatchesScalar();
    void configParse();
    void deskCaptureAspectFit();
    void deskCaptureGuard();
};

void BroadcastTest::knownVectors()
{
    const int width = 8;
    const int height = 2;
    std::vector<std::uint8_t> frame(nv12Size(width, height));

    struct Case {
        QRgb color;
        int y;
        int u;
        int v;
    };
    // BT.601 limited: black -> (16, 128, 128), white -> (235, 128, 128),
    // pure red -> (82, 90, 240). Computed by hand from the formulas in
    // RgbToNv12.h; a change in coefficients must break this test.
    const Case cases[] = {
        {qRgb(0, 0, 0), 16, 128, 128},
        {qRgb(255, 255, 255), 235, 128, 128},
        {qRgb(255, 0, 0), 82, 90, 240},
        {qRgb(0, 255, 0), 144, 54, 34},
        {qRgb(0, 0, 255), 41, 240, 110},
    };

    for (const Case& c : cases) {
        QImage image(width, height, QImage::Format_RGB32);
        image.fill(c.color);
        QVERIFY(rgb32ToNv12Scalar(image.constBits(), image.bytesPerLine(),
                                  width, height, frame.data()));
        for (int i = 0; i < width * height; ++i)
            QCOMPARE(int(yPlane(frame)[i]), c.y);
        const std::uint8_t* uv = uvPlane(frame, width, height);
        for (int i = 0; i < width * height / 2; i += 2) {
            QCOMPARE(int(uv[i]), c.u);
            QCOMPARE(int(uv[i + 1]), c.v);
        }
    }
}

void BroadcastTest::oddDimensionsRejected()
{
    std::vector<std::uint8_t> out(64);
    QImage image(9, 4, QImage::Format_RGB32);
    image.fill(Qt::black);
    QVERIFY(!nv12SupportedSize(9, 4));
    QVERIFY(!nv12SupportedSize(8, 3));
    QVERIFY(!nv12SupportedSize(0, 0));
    QVERIFY(nv12SupportedSize(8, 4));
    QVERIFY(!rgb32ToNv12Scalar(image.constBits(), image.bytesPerLine(), 9, 4,
                               out.data()));
    QVERIFY(!rgb32ToNv12(image.constBits(), image.bytesPerLine(), 8, 5,
                         out.data()));
}

void BroadcastTest::paddedStride()
{
    // 32x4 with 28 bytes of padding per row: the converter must honour
    // srcStride and never read the padding.
    const int width = 32;
    const int height = 4;
    const int stride = width * 4 + 28;
    std::vector<std::uint8_t> padded(std::size_t(stride) * height, 0);
    QImage tight(width, height, QImage::Format_RGB32);
    for (int y = 0; y < height; ++y) {
        auto* row = reinterpret_cast<std::uint32_t*>(tight.scanLine(y));
        auto* pad = reinterpret_cast<std::uint32_t*>(padded.data()
                                                     + std::size_t(y) * stride);
        for (int x = 0; x < width; ++x) {
            row[x] = nextWord();
            pad[x] = row[x];
        }
    }

    std::vector<std::uint8_t> expected(nv12Size(width, height));
    std::vector<std::uint8_t> actual(nv12Size(width, height));
    QVERIFY(rgb32ToNv12Scalar(tight.constBits(), tight.bytesPerLine(), width,
                              height, expected.data()));
    QVERIFY(rgb32ToNv12Scalar(padded.data(), stride, width, height,
                              actual.data()));
    QCOMPARE(actual, expected);
}

void BroadcastTest::neonMatchesScalar()
{
#ifdef __aarch64__
    for (const QSize size : {QSize(2, 2), QSize(8, 2), QSize(34, 18),
                             QSize(66, 10), QSize(130, 34)}) {
        const QImage image = makeNoise(size.width(), size.height());
        std::vector<std::uint8_t> scalar(nv12Size(size.width(), size.height()));
        std::vector<std::uint8_t> neon(nv12Size(size.width(), size.height()));
        QVERIFY(rgb32ToNv12Scalar(image.constBits(), image.bytesPerLine(),
                                  size.width(), size.height(), scalar.data()));
        QVERIFY(rgb32ToNv12Neon(image.constBits(), image.bytesPerLine(),
                                size.width(), size.height(), neon.data()));
        QVERIFY2(scalar == neon,
                 qPrintable(QStringLiteral("NEON != scalar at %1x%2")
                                .arg(size.width())
                                .arg(size.height())));
        std::vector<std::uint8_t> dispatch(nv12Size(size.width(), size.height()));
        QVERIFY(rgb32ToNv12(image.constBits(), image.bytesPerLine(),
                            size.width(), size.height(), dispatch.data()));
        QVERIFY(dispatch == scalar);
    }
#else
    QSKIP("NEON parity is only checkable on AArch64");
#endif
}

void BroadcastTest::configParse()
{
    Config config;
    QString error;
    QVERIFY(Config::fromHostPort(QStringLiteral("10.0.0.5:5004"), &config,
                                 &error));
    QCOMPARE(config.host, QStringLiteral("10.0.0.5"));
    QCOMPARE(config.port, quint16(5004));

    QVERIFY(Config::fromHostPort(QStringLiteral("console"), &config, &error));
    QCOMPARE(config.host, QStringLiteral("console"));
    QCOMPARE(config.port, quint16(5004));   // default kept

    QVERIFY(!Config::fromHostPort(QStringLiteral("host:0"), &config, &error));
    QVERIFY(!Config::fromHostPort(QStringLiteral("host:99999"), &config,
                                  &error));
    QVERIFY(!Config::fromHostPort(QStringLiteral(""), &config, &error));
}

void BroadcastTest::deskCaptureAspectFit()
{
    WhiteDesk desk;
    desk.resize(320, 320);
    desk.show();

    DeskCapture capture;
    QImage last;
    int frames = 0;
    connect(&capture, &DeskCapture::frameReady, this,
            [&](const QImage& image) {
                last = image;
                ++frames;
            });

    QString error;
    QVERIFY2(capture.start(&desk, QSize(640, 360), 60, &error),
             qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(frames >= 2, 1000);
    QVERIFY(capture.isRunning());

    QVERIFY(!last.isNull());
    QCOMPARE(last.size(), QSize(640, 360));
    QCOMPARE(last.format(), QImage::Format_RGB32);

    // Square desk in a 16:9 canvas: drawn 360x360 centered, side bars
    // black. Center is desk white, the far left edge is a bar.
    QCOMPARE(last.pixelColor(320, 180), QColor(Qt::white));
    QCOMPARE(last.pixelColor(2, 2), QColor(Qt::black));

    capture.stop();
    QVERIFY(!capture.isRunning());
    const int settled = frames;
    QTest::qWait(120);
    QCOMPARE(frames, settled);   // timer really stopped
    QVERIFY(capture.rendered() >= settled);
}

void BroadcastTest::deskCaptureGuard()
{
    DeskCapture capture;
    WhiteDesk desk;
    desk.resize(320, 240);
    QString error;
    QVERIFY(!capture.start(&desk, QSize(639, 360), 30, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!capture.start(nullptr, QSize(640, 360), 30, &error));
    QVERIFY(!capture.start(&desk, QSize(640, 360), 0, &error));
    QVERIFY(!capture.start(&desk, QSize(640, 360), 500, &error));
}

QTEST_MAIN(BroadcastTest)
#include "test_broadcast.moc"
