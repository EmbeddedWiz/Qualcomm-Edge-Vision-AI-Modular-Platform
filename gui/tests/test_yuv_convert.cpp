// ------------------------------------------------------------------ #
// YUV 4:2:0 -> RGB32 engine. The NEON path
// in video/YuvConvert.h must reproduce the scalar definition exactly, so
// the image after the videoconvert replacement is bit-identical to the
// reference. Known limited-range vectors pin the coefficients down.
// Header-only, no camera and no GStreamer: synthetic planes only.
// ------------------------------------------------------------------ #
#include <QTest>

#include <cstdint>
#include <vector>

#include "video/DecodePref.h"
#include "video/YuvConvert.h"

namespace {

using namespace evision::yuv;

std::uint32_t nextRandom(std::uint32_t& state)
{
    state = state * 1664525U + 1013904223U;
    return state >> 8;
}

// One synthetic 4:2:0 image: Y plane plus either an interleaved UV plane
// (NV12) or separate U/V planes (I420), with strides deliberately wider
// than the visible width so over-reads into padding would show.
struct TestImage {
    int width = 0;
    int height = 0;
    int yStride = 0;
    int uvStride = 0;   // interleaved NV12 stride, bytes per row
    int uStride = 0;    // I420 U and V strides
    std::vector<std::uint8_t> y;
    std::vector<std::uint8_t> uv;
    std::vector<std::uint8_t> u;
    std::vector<std::uint8_t> v;

    void fillRandom(std::uint32_t& state)
    {
        for (auto& b : y)
            b = std::uint8_t(nextRandom(state) & 0xFFU);
        for (auto& b : uv)
            b = std::uint8_t(nextRandom(state) & 0xFFU);
        for (auto& b : u)
            b = std::uint8_t(nextRandom(state) & 0xFFU);
        for (auto& b : v)
            b = std::uint8_t(nextRandom(state) & 0xFFU);
    }
};

TestImage makeNv12(int width, int height, int padY = 0, int padUv = 0)
{
    TestImage img;
    img.width = width;
    img.height = height;
    const int chromaRows = (height + 1) / 2;
    img.yStride = width + padY;
    img.uvStride = width + padUv;   // interleaved: 2 bytes per 2 pixels
    img.y.assign(std::size_t(img.yStride) * std::size_t(height), 0U);
    img.uv.assign(std::size_t(img.uvStride) * std::size_t(chromaRows), 0U);
    return img;
}

TestImage makeI420(int width, int height, int padY = 0, int padUv = 0)
{
    TestImage img;
    img.width = width;
    img.height = height;
    const int chromaRows = (height + 1) / 2;
    const int chromaCols = (width + 1) / 2;
    img.yStride = width + padY;
    img.uStride = chromaCols + padUv;
    img.y.assign(std::size_t(img.yStride) * std::size_t(height), 0U);
    img.u.assign(std::size_t(img.uStride) * std::size_t(chromaRows), 0U);
    img.v.assign(std::size_t(img.uStride) * std::size_t(chromaRows), 0U);
    return img;
}

View viewOf(const TestImage& img, std::uint32_t* out, int outStridePx)
{
    View view;
    view.width = img.width;
    view.height = img.height;
    view.y = img.y.data();
    view.yStride = img.yStride;
    if (!img.uv.empty()) {
        view.uv = img.uv.data();
        view.uvStride = img.uvStride;
    } else {
        view.u = img.u.data();
        view.uStride = img.uStride;
        view.v = img.v.data();
        view.vStride = img.uStride;
    }
    view.out = out;
    view.outStridePx = outStridePx;
    return view;
}

// The scalar definition applied pixel by pixel — the reference the
// NEON path must match bit-for-bit.
std::vector<std::uint32_t> convertReference(const TestImage& img,
                                            ColorSpace space)
{
    std::vector<std::uint32_t> out(std::size_t(img.width)
                                   * std::size_t(img.height));
    View view = viewOf(img, out.data(), img.width);
    const Coeffs k = coeffsFor(space);
    for (int row = 0; row < img.height; ++row)
        for (int x = 0; x < img.width; ++x)
            out[std::size_t(row) * std::size_t(img.width) + std::size_t(x)] =
                convertPixel(view, k, row, x);
    return out;
}

std::uint8_t rOf(std::uint32_t word) { return std::uint8_t(word >> 16); }
std::uint8_t gOf(std::uint32_t word) { return std::uint8_t(word >> 8); }
std::uint8_t bOf(std::uint32_t word) { return std::uint8_t(word); }

} // namespace

class YuvConvertTest : public QObject
{
    Q_OBJECT

private slots:
    void knownBt709Vectors();
    void knownBt601Vectors();
    void neonMatchesScalar_data();
    void neonMatchesScalar();
    void i420MatchesNv12_data();
    void i420MatchesNv12();
    void swapUvSwapsChroma();
    void paddedStridesDoNotBleed();
    void oddAndTinySizes_data();
    void oddAndTinySizes();
    void parallelMatchesSingle_data();
    void parallelMatchesSingle();
    void decodePreferenceKeys();
};

void YuvConvertTest::knownBt709Vectors()
{
    // Limited-range BT.709 bars: black, white, red, gray. The values are
    // the classic 8-bit YCbCr triples; expected RGB follows R=(298C+
    // 459E+128)>>8 and the G/B counterparts.
    struct Vector {
        std::uint8_t y;
        std::uint8_t u;
        std::uint8_t v;
        int r;
        int g;
        int b;
    };
    const Vector vectors[] = {
        {16, 128, 128, 0, 0, 0},      // black
        {235, 128, 128, 255, 255, 255},   // white
        {63, 102, 240, 255, 0, 0},    // red
        {126, 128, 128, 128, 128, 128},   // mid gray
    };
    for (const Vector& vec : vectors) {
        TestImage img = makeNv12(2, 2);
        for (auto& b : img.y)
            b = vec.y;
        for (std::size_t i = 0; i < img.uv.size(); ++i)
            img.uv[i] = (i & 1U) ? vec.v : vec.u;
        std::vector<std::uint32_t> out(4U);
        View view = viewOf(img, out.data(), 2);
        convertImage(view, ColorSpace::Bt709);
        for (std::uint32_t word : out) {
            QCOMPARE(int(rOf(word)), vec.r);
            QCOMPARE(int(gOf(word)), vec.g);
            QCOMPARE(int(bOf(word)), vec.b);
            QCOMPARE(int(word >> 24), 0xFF);
        }
    }
}

void YuvConvertTest::knownBt601Vectors()
{
    // BT.601 green and blue bars with the 601 coefficients. The integer
    // math can land one unit off the nominal, so allow +/-2.
    struct Vector {
        std::uint8_t y;
        std::uint8_t u;
        std::uint8_t v;
        int r;
        int g;
        int b;
    };
    const Vector vectors[] = {
        {145, 54, 34, 0, 255, 0},     // green
        {41, 240, 110, 0, 0, 255},    // blue
    };
    for (const Vector& vec : vectors) {
        TestImage img = makeNv12(2, 2);
        for (auto& b : img.y)
            b = vec.y;
        for (std::size_t i = 0; i < img.uv.size(); ++i)
            img.uv[i] = (i & 1U) ? vec.v : vec.u;
        std::vector<std::uint32_t> out(4U);
        View view = viewOf(img, out.data(), 2);
        convertImage(view, ColorSpace::Bt601);
        for (std::uint32_t word : out) {
            QVERIFY2(std::abs(int(rOf(word)) - vec.r) <= 2,
                     qPrintable(QStringLiteral("R=%1 want %2")
                                    .arg(int(rOf(word)))
                                    .arg(vec.r)));
            QVERIFY2(std::abs(int(gOf(word)) - vec.g) <= 2,
                     qPrintable(QStringLiteral("G=%1 want %2")
                                    .arg(int(gOf(word)))
                                    .arg(vec.g)));
            QVERIFY2(std::abs(int(bOf(word)) - vec.b) <= 2,
                     qPrintable(QStringLiteral("B=%1 want %2")
                                    .arg(int(bOf(word)))
                                    .arg(vec.b)));
        }
    }
}

void YuvConvertTest::neonMatchesScalar_data()
{
    QTest::addColumn<int>("width");
    QTest::addColumn<int>("height");
    QTest::addColumn<int>("padY");
    QTest::addColumn<int>("padUv");
    QTest::addColumn<bool>("nv12");

    QTest::newRow("nv12-320x180") << 320 << 180 << 0 << 0 << true;
    QTest::newRow("nv12-321x181") << 321 << 181 << 6 << 8 << true;
    QTest::newRow("nv12-padded") << 200 << 100 << 24 << 16 << true;
    QTest::newRow("i420-320x180") << 320 << 180 << 0 << 0 << false;
    QTest::newRow("i420-321x181") << 321 << 181 << 6 << 8 << false;
    QTest::newRow("i420-padded") << 200 << 100 << 24 << 16 << false;
}

void YuvConvertTest::neonMatchesScalar()
{
    QFETCH(int, width);
    QFETCH(int, height);
    QFETCH(int, padY);
    QFETCH(int, padUv);
    QFETCH(bool, nv12);

    std::uint32_t state = 0x9E3779B9U;
    TestImage img = nv12 ? makeNv12(width, height, padY, padUv)
                         : makeI420(width, height, padY, padUv);
    img.fillRandom(state);

    const auto expected = convertReference(img, ColorSpace::Bt709);
    std::vector<std::uint32_t> actual(expected.size());
    View view = viewOf(img, actual.data(), width);
    convertImage(view, ColorSpace::Bt709);
    QCOMPARE(actual, expected);
}

void YuvConvertTest::i420MatchesNv12_data()
{
    QTest::addColumn<int>("width");
    QTest::addColumn<int>("height");

    QTest::newRow("even") << 128 << 64;
    QTest::newRow("odd") << 61 << 33;
}

void YuvConvertTest::i420MatchesNv12()
{
    QFETCH(int, width);
    QFETCH(int, height);

    std::uint32_t state = 0xC0FFEE11U;
    TestImage nv = makeNv12(width, height);
    TestImage i4 = makeI420(width, height);
    nv.fillRandom(state);
    // Same sample data in both layouts.
    const int chromaRows = (height + 1) / 2;
    const int chromaCols = (width + 1) / 2;
    for (int row = 0; row < chromaRows; ++row) {
        for (int col = 0; col < chromaCols; ++col) {
            i4.u[std::size_t(row) * std::size_t(i4.uStride) + std::size_t(col)]
                = nv.uv[std::size_t(row) * std::size_t(nv.uvStride)
                        + std::size_t(col) * 2U];
            i4.v[std::size_t(row) * std::size_t(i4.uStride) + std::size_t(col)]
                = nv.uv[std::size_t(row) * std::size_t(nv.uvStride)
                        + std::size_t(col) * 2U + 1U];
        }
    }
    for (int row = 0; row < height; ++row)
        for (int x = 0; x < width; ++x)
            i4.y[std::size_t(row) * std::size_t(i4.yStride) + std::size_t(x)]
                = nv.y[std::size_t(row) * std::size_t(nv.yStride)
                       + std::size_t(x)];

    std::vector<std::uint32_t> fromNv(std::size_t(width) * std::size_t(height));
    std::vector<std::uint32_t> fromI4(fromNv.size());
    View nvView = viewOf(nv, fromNv.data(), width);
    View i4View = viewOf(i4, fromI4.data(), width);
    convertImage(nvView, ColorSpace::Bt709);
    convertImage(i4View, ColorSpace::Bt709);
    QCOMPARE(fromI4, fromNv);
}

void YuvConvertTest::swapUvSwapsChroma()
{
    std::uint32_t state = 0x1234ABCDU;
    TestImage plain = makeNv12(96, 48);
    plain.fillRandom(state);
    TestImage swapped = plain;   // same bytes, V/U order flagged

    std::vector<std::uint32_t> a(std::size_t(plain.width)
                                 * std::size_t(plain.height));
    std::vector<std::uint32_t> b(a.size());
    View plainView = viewOf(plain, a.data(), plain.width);
    convertImage(plainView, ColorSpace::Bt709);
    View swapView = viewOf(swapped, b.data(), swapped.width);
    swapView.swapUv = true;
    convertImage(swapView, ColorSpace::Bt709);

    // Feed the plain converter the byte-swapped chroma: it must land on
    // the same picture when swapUv flips U and V.
    TestImage pb = makeNv12(96, 48);
    for (std::size_t i = 0; i + 1 < pb.uv.size(); i += 2) {
        pb.uv[i] = plain.uv[i + 1];
        pb.uv[i + 1] = plain.uv[i];
    }
    pb.y = plain.y;
    std::vector<std::uint32_t> c(a.size());
    View pbView = viewOf(pb, c.data(), pb.width);
    convertImage(pbView, ColorSpace::Bt709);
    QCOMPARE(b, c);
}

void YuvConvertTest::paddedStridesDoNotBleed()
{
    // The same visible pixels with different padding must convert the
    // same; a converter that uses stride as width would fail here.
    std::uint32_t state = 0xDEADBEEFU;
    TestImage tight = makeNv12(160, 90);
    tight.fillRandom(state);
    TestImage padded = makeNv12(160, 90, 64, 32);
    const int chromaRows = (90 + 1) / 2;
    for (int row = 0; row < 90; ++row)
        for (int x = 0; x < 160; ++x)
            padded.y[std::size_t(row) * std::size_t(padded.yStride)
                     + std::size_t(x)]
                = tight.y[std::size_t(row) * std::size_t(tight.yStride)
                          + std::size_t(x)];
    for (int row = 0; row < chromaRows; ++row)
        for (int x = 0; x < 160; ++x)
            padded.uv[std::size_t(row) * std::size_t(padded.uvStride)
                      + std::size_t(x)]
                = tight.uv[std::size_t(row) * std::size_t(tight.uvStride)
                           + std::size_t(x)];

    std::vector<std::uint32_t> a(std::size_t(160 * 90));
    std::vector<std::uint32_t> b(a.size());
    View tightView = viewOf(tight, a.data(), 160);
    View paddedView = viewOf(padded, b.data(), 160);
    convertImage(tightView, ColorSpace::Bt709);
    convertImage(paddedView, ColorSpace::Bt709);
    QCOMPARE(b, a);
}

void YuvConvertTest::oddAndTinySizes_data()
{
    QTest::addColumn<int>("width");
    QTest::addColumn<int>("height");
    QTest::addColumn<bool>("nv12");

    QTest::newRow("1x1") << 1 << 1 << true;
    QTest::newRow("2x2") << 2 << 2 << true;
    QTest::newRow("17x7") << 17 << 7 << true;
    QTest::newRow("61x33") << 61 << 33 << true;
    QTest::newRow("i420-17x7") << 17 << 7 << false;
    QTest::newRow("i420-61x33") << 61 << 33 << false;
}

void YuvConvertTest::oddAndTinySizes()
{
    QFETCH(int, width);
    QFETCH(int, height);
    QFETCH(bool, nv12);

    std::uint32_t state = 0x77777777U;
    TestImage img = nv12 ? makeNv12(width, height) : makeI420(width, height);
    img.fillRandom(state);
    const auto expected = convertReference(img, ColorSpace::Bt601);
    std::vector<std::uint32_t> actual(expected.size());
    View view = viewOf(img, actual.data(), width);
    convertImage(view, ColorSpace::Bt601);
    QCOMPARE(actual, expected);
}

void YuvConvertTest::parallelMatchesSingle_data()
{
    QTest::addColumn<int>("width");
    QTest::addColumn<int>("height");
    QTest::addColumn<int>("threads");

    QTest::newRow("720p-4") << 1280 << 720 << 4;
    QTest::newRow("odd-3") << 61 << 33 << 3;
    QTest::newRow("few-rows-8") << 96 << 5 << 8;
}

void YuvConvertTest::parallelMatchesSingle()
{
    QFETCH(int, width);
    QFETCH(int, height);
    QFETCH(int, threads);

    std::uint32_t state = 0xAB0DE123U;
    TestImage img = makeNv12(width, height, 8, 8);
    img.fillRandom(state);

    std::vector<std::uint32_t> single(std::size_t(width) * std::size_t(height));
    std::vector<std::uint32_t> parallel(single.size());
    View singleView = viewOf(img, single.data(), width);
    View parallelView = viewOf(img, parallel.data(), width);
    convertImage(singleView, ColorSpace::Bt709);
    convertImageParallel(parallelView, ColorSpace::Bt709, threads);
    QCOMPARE(parallel, single);
}

void YuvConvertTest::decodePreferenceKeys()
{
    using evision::video::DecodeMode;
    using evision::video::decodeMode;
    using evision::video::decodeModeFromKey;
    using evision::video::decodeModeKey;
    using evision::video::setDecodeMode;

    QCOMPARE(decodeModeFromKey(nullptr), DecodeMode::Hardware);
    QCOMPARE(decodeModeFromKey("hardware"), DecodeMode::Hardware);
    QCOMPARE(decodeModeFromKey("software"), DecodeMode::Software);
    QCOMPARE(decodeModeFromKey("garbage"), DecodeMode::Hardware);
    QCOMPARE(QString::fromLatin1(decodeModeKey(DecodeMode::Hardware)),
             QStringLiteral("hardware"));
    QCOMPARE(QString::fromLatin1(decodeModeKey(DecodeMode::Software)),
             QStringLiteral("software"));

    // Process-wide default is hardware; leave it that way.
    setDecodeMode(DecodeMode::Software);
    QCOMPARE(decodeMode(), DecodeMode::Software);
    setDecodeMode(DecodeMode::Hardware);
    QCOMPARE(decodeMode(), DecodeMode::Hardware);
}

QTEST_MAIN(YuvConvertTest)
#include "test_yuv_convert.moc"
