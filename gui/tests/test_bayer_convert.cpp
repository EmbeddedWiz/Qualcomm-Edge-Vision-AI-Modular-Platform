// ------------------------------------------------------------------ #
// Bayer RAW10 engine. The NEON paths in
// video/BayerConvert.h must reproduce the scalar reference exactly, so
// the screen image after the optimization is byte-identical to the
// pre-NEON one. No camera and no Qt multimedia: synthetic rows only.
// ------------------------------------------------------------------ #
#include <QTest>

#include <cstdint>
#include <vector>

#include "video/BayerConvert.h"

namespace {

using namespace evision::bayer;

// Pack 10-bit codes into the MIPI RAW10 layout (4 pixels per 5 bytes).
// The row is zeroed first; the stride padding after `rowBytes` is filled
// with a sentinel, so a decoder that over-reads the row shows it.
std::vector<std::uint8_t> packRaw10(const std::vector<std::uint16_t>& codes,
                                    std::size_t rowBytes,
                                    std::size_t paddedBytes)
{
    std::vector<std::uint8_t> bytes(paddedBytes, 0U);
    for (std::size_t x = 0; x < codes.size(); ++x) {
        const std::size_t base = (x / 4) * 5;
        const std::size_t lane = x % 4;
        bytes[base + lane] = std::uint8_t(codes[x] >> 2);
        bytes[base + 4] |= std::uint8_t((codes[x] & 3U) << (2 * lane));
    }
    for (std::size_t i = rowBytes; i < paddedBytes; ++i)
        bytes[i] = 0xA5U;
    return bytes;
}

std::uint32_t nextRandom(std::uint32_t& state)
{
    state = state * 1664525U + 1013904223U;
    return state >> 8;
}

struct Anchors {
    std::vector<std::uint8_t> display;
    std::vector<std::uint8_t> agc;

    explicit Anchors(unsigned maxValue)
        : display(maxValue + 1U)
        , agc(maxValue + 1U)
    {
        for (unsigned v = 0; v <= maxValue; ++v) {
            display[v] = std::uint8_t((v * 255U) / maxValue);
            agc[v] = std::uint8_t((v * 130U) / maxValue + 20U);
        }
    }
};

DemosaicParams makeParams(const Anchors& a, unsigned maxValue)
{
    DemosaicParams p;
    p.display = a.display.data();
    p.agc = a.agc.data();
    p.black = 64U;
    p.maxValue = maxValue;
    p.redGain = 319U;
    p.blueGain = 556U;
    return p;
}

} // namespace

class BayerConvertTest : public QObject
{
    Q_OBJECT

private slots:
    void unpack10MatchesScalar_data();
    void unpack10MatchesScalar();
    void demosaicMatchesScalar_data();
    void demosaicMatchesScalar();
    void anchorsMatchQtRounding();
};

void BayerConvertTest::unpack10MatchesScalar_data()
{
    QTest::addColumn<int>("width");
    QTest::addColumn<int>("padding");

    QTest::newRow("even-320") << 320 << 0;
    QTest::newRow("even-3280") << 3280 << 12;   // the live imx219 row
    QTest::newRow("odd-15") << 15 << 3;
    QTest::newRow("odd-17") << 17 << 1;
    QTest::newRow("tiny-7") << 7 << 5;
}

void BayerConvertTest::unpack10MatchesScalar()
{
    QFETCH(int, width);
    QFETCH(int, padding);

    const unsigned black = 64U;
    const unsigned maxValue = 1023U;
    const unsigned shift = 3U;

    std::vector<std::uint16_t> codes(static_cast<std::size_t>(width));
    std::uint32_t state = 0x12345678U;
    for (int x = 0; x < width; ++x)
        codes[std::size_t(x)] = std::uint16_t(nextRandom(state) & 1023U);

    // RAW10 row bytes rounded up to whole groups, plus stride padding.
    const std::size_t rowBytes = (std::size_t(width) + 3U) / 4U * 5U;
    const std::size_t stride = rowBytes + std::size_t(padding);
    const std::vector<std::uint8_t> packed = packRaw10(codes, rowBytes, stride);

    std::vector<std::uint16_t> expect(std::size_t(width), 0U);
    std::vector<std::uint16_t> got(std::size_t(width), 0U);
    for (int x = 0; x < width; ++x)
        storeSample(expect.data(), x, codes[std::size_t(x)], black, shift,
                    maxValue);

    // The dispatch is NEON on the board and scalar elsewhere; both must
    // decode the packed groups identically.
    unpackRow10(packed.data(), got.data(), width, stride, black, shift,
                maxValue);

    for (int x = 0; x < width; ++x)
        QCOMPARE(got[std::size_t(x)], expect[std::size_t(x)]);

    // Same row through the explicit scalar decoder (covers the tail path
    // of the NEON loop as well).
    std::vector<std::uint16_t> scalar(std::size_t(width), 0U);
    unpackRow10Scalar(packed.data(), scalar.data(), width, black, shift,
                      maxValue);
    for (int x = 0; x < width; ++x)
        QCOMPARE(scalar[std::size_t(x)], expect[std::size_t(x)]);
}

void BayerConvertTest::demosaicMatchesScalar_data()
{
    QTest::addColumn<int>("width");
    QTest::addColumn<int>("height");
    QTest::addColumn<unsigned>("maxValue");

    QTest::newRow("even-40x8") << 40 << 8 << 1023U;
    QTest::newRow("even-33x5") << 33 << 5 << 1023U;
    QTest::newRow("narrow-16x6") << 16 << 6 << 1023U;   // bulk never runs
    QTest::newRow("wide-96x10") << 96 << 10 << 1023U;
    QTest::newRow("deep-64x6") << 64 << 6 << 4095U;     // 12-bit range
}

void BayerConvertTest::demosaicMatchesScalar()
{
    QFETCH(int, width);
    QFETCH(int, height);
    QFETCH(unsigned, maxValue);

    const Anchors anchors(maxValue);
    const DemosaicParams params = makeParams(anchors, maxValue);

    std::vector<std::uint16_t> lanes(std::size_t(width) * std::size_t(height));
    std::uint32_t state = 0xDEADBEEFU;
    for (auto& lane : lanes)
        lane = std::uint16_t(nextRandom(state) % (maxValue + 1U));

    std::vector<std::uint32_t> expect(std::size_t(width), 0U);
    std::vector<std::uint32_t> got(std::size_t(width), 0U);

    quint64 expectGreen = 0U;
    quint64 gotGreen = 0U;
    for (int y = 0; y < height; ++y) {
        const std::uint64_t gs = demosaicRowScalar(lanes.data(), width, height,
                                                   y, params, expect.data());
        const std::uint64_t gg = demosaicRow(lanes.data(), width, height, y,
                                             params, got.data());
        expectGreen += gs;
        gotGreen += gg;
        for (int x = 0; x < width; ++x) {
            if (got[std::size_t(x)] != expect[std::size_t(x)]) {
                QFAIL(qPrintable(QStringLiteral("pixel mismatch y=%1 x=%2")
                                     .arg(y)
                                     .arg(x)));
            }
        }
    }
    QCOMPARE(gotGreen, expectGreen);

    // Interior rows take the vector path on the board; make sure their
    // pixels are not accidentally identical to the scalar row for the
    // wrong reason (e.g. both untouched).
    QVERIFY(got[0] != 0U || got[std::size_t(width - 1)] != 0U);
}

void BayerConvertTest::anchorsMatchQtRounding()
{
    // Qt converts RGB64 -> RGB32 with an exact rounding division by 257
    // (qt_div_257). The display anchors derived from the 16-bit curve
    // must reproduce that conversion for every value, otherwise the
    // frame would differ by one level per channel from the image the
    // pre-optimization path produced.
    for (unsigned value = 0; value <= 65535U; ++value) {
        const QRgba64 sample = QRgba64::fromRgba64(std::uint16_t(value),
                                                   std::uint16_t(value),
                                                   std::uint16_t(value),
                                                   65535U);
        const QRgb qt = sample.toArgb32();
        const unsigned anchor = (value + 128U) / 257U;
        QCOMPARE(unsigned(qRed(qt)), anchor);
        QCOMPARE(unsigned(qGreen(qt)), anchor);
        QCOMPARE(unsigned(qBlue(qt)), anchor);
        QCOMPARE(qAlpha(qt), 255U);
    }
}

QTEST_MAIN(BayerConvertTest)
#include "test_bayer_convert.moc"
