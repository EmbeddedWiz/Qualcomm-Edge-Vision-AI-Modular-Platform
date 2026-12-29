// ------------------------------------------------------------------ #
// GstYuvPlanes geometry. Software decode showed a diagonally sheared
// picture: with no GstVideoMeta the
// old tight-packing divisor treated I420 as height+2*chromaRows rows of a
// full-stride plane, giving 960 instead of 1280 for 720p. These cases pin
// the corrected formulas against real GstBuffers, both the no-meta
// (avdec -> I420) path and the Venus NV12 path whose plane offsets the
// decoder pads vertically.
// ------------------------------------------------------------------ #
#include <QTest>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "video/BigCoreAffinity.h"
#include "video/GstYuvPlanes.h"

#ifdef __linux__
#include <sched.h>
#endif

using namespace evision;
using namespace evision::video;

namespace {

GstBuffer* allocate(std::size_t size)
{
    return gst_buffer_new_allocate(nullptr, size, nullptr);
}

GstCaps* rawCaps(const char* format, int width, int height,
                 const char* colorimetry = nullptr)
{
    GstCaps* caps = gst_caps_new_simple(
        "video/x-raw", "format", G_TYPE_STRING, format, "width", G_TYPE_INT,
        width, "height", G_TYPE_INT, height, nullptr);
    if (colorimetry != nullptr)
        gst_caps_set_simple(caps, "colorimetry", G_TYPE_STRING, colorimetry,
                            nullptr);
    return caps;
}

// Tight I420 size as the software decoders actually hand it over:
// Y is stride*height, then TWO half-width planes of chromaRows each.
std::size_t tightI420Size(int width, int height)
{
    return std::size_t(width) * std::size_t(height)
           + 2U * std::size_t(width / 2) * std::size_t((height + 1) / 2);
}

std::size_t tightNv12Size(int width, int height)
{
    return std::size_t(width) * std::size_t(height)
           + std::size_t(width) * std::size_t((height + 1) / 2);
}

} // namespace

class GstYuvPlanesTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void tightI420Geometry();
    void tightI420Geometry_data();
    void tightNv12Geometry();
    void metaOffsetsWin();
    void colorimetrySelects601();
    void cachedCopyPreservesPlanes();
    void needsCopyGatesOnNv12();
    void bigCorePinKeepsValidAffinity();
};

void GstYuvPlanesTest::initTestCase()
{
    gst_init(nullptr, nullptr);
}

void GstYuvPlanesTest::tightI420Geometry_data()
{
    QTest::addColumn<int>("width");
    QTest::addColumn<int>("height");
    QTest::newRow("640x360") << 640 << 360;
    QTest::newRow("1280x720") << 1280 << 720;
    QTest::newRow("1920x1080") << 1920 << 1080;
}

void GstYuvPlanesTest::tightI420Geometry()
{
    QFETCH(int, width);
    QFETCH(int, height);
    const int chromaRows = (height + 1) / 2;
    const std::size_t chromaStride = std::size_t(width / 2);

    GstBuffer* buffer = allocate(tightI420Size(width, height));
    GstCaps* caps = rawCaps("I420", width, height);
    GstMapInfo map;
    QVERIFY(gst_buffer_map(buffer, &map, GST_MAP_READ));

    const GstYuvInfo info = gstYuvInfo(caps, buffer, map, width, height);
    QVERIFY(info.supported);
    // The old divisor gave width*3/4 here (960 for 720p): every Y row then
    // wrapped early and the picture sheared.
    QCOMPARE(info.view.yStride, width);
    QCOMPARE(info.view.uStride, int(chromaStride));
    QCOMPARE(info.view.vStride, int(chromaStride));
    QCOMPARE(info.view.u - map.data, std::ptrdiff_t(width) * height);
    QCOMPARE(info.view.v - map.data,
             std::ptrdiff_t(width) * height
                 + std::ptrdiff_t(chromaStride) * chromaRows);
    // The last U byte and the last V byte must stay inside the mapping.
    QVERIFY(info.view.v + chromaStride * chromaRows
            <= map.data + map.size);

    gst_buffer_unmap(buffer, &map);
    gst_caps_unref(caps);
    gst_buffer_unref(buffer);
}

void GstYuvPlanesTest::tightNv12Geometry()
{
    const int width = 1280;
    const int height = 720;
    const int chromaRows = (height + 1) / 2;

    GstBuffer* buffer = allocate(tightNv12Size(width, height));
    GstCaps* caps = rawCaps("NV12", width, height);
    GstMapInfo map;
    QVERIFY(gst_buffer_map(buffer, &map, GST_MAP_READ));

    const GstYuvInfo info = gstYuvInfo(caps, buffer, map, width, height);
    QVERIFY(info.supported);
    QCOMPARE(info.view.yStride, width);
    QCOMPARE(info.view.uvStride, width);
    QCOMPARE(info.view.uv - map.data, std::ptrdiff_t(width) * height);
    QVERIFY(info.view.uv + std::size_t(width) * chromaRows
            <= map.data + map.size);

    gst_buffer_unmap(buffer, &map);
    gst_caps_unref(caps);
    gst_buffer_unref(buffer);
}

void GstYuvPlanesTest::metaOffsetsWin()
{
    // The Venus V4L2 decoder hand us NV12 with the UV plane below the Y
    // rows AND a vertical pad (probe: 720p -> p0 off 0/stride
    // 1280, p1 off 942080 = 720 rows + 16 pad rows). The meta must be
    // taken verbatim; the tight divisor would slice the pad into the UV.
    const int width = 1280;
    const int height = 720;
    const gsize metaOffset[2] = {0, 942080};
    const gint metaStride[2] = {1280, 1280};

    GstBuffer* buffer = allocate(1413120);
    gst_buffer_add_video_meta_full(buffer, GST_VIDEO_FRAME_FLAG_NONE,
                                   GST_VIDEO_FORMAT_NV12, width, height, 2,
                                   metaOffset, metaStride);
    GstCaps* caps = rawCaps("NV12", width, height);
    GstMapInfo map;
    QVERIFY(gst_buffer_map(buffer, &map, GST_MAP_READ));

    const GstYuvInfo info = gstYuvInfo(caps, buffer, map, width, height);
    QVERIFY(info.supported);
    QCOMPARE(info.view.yStride, 1280);
    QCOMPARE(info.view.uvStride, 1280);
    QCOMPARE(info.view.uv - map.data, std::ptrdiff_t(942080));

    gst_buffer_unmap(buffer, &map);
    gst_caps_unref(caps);
    gst_buffer_unref(buffer);
}

void GstYuvPlanesTest::colorimetrySelects601()
{
    GstBuffer* buffer = allocate(tightNv12Size(64, 36));
    GstMapInfo map;
    QVERIFY(gst_buffer_map(buffer, &map, GST_MAP_READ));

    struct Case {
        const char* colorimetry;
        yuv::ColorSpace expected;
    } cases[] = {
        {nullptr, yuv::ColorSpace::Bt709},
        {"bt709", yuv::ColorSpace::Bt709},
        {"smpte170m", yuv::ColorSpace::Bt601},
        {"bt470bg", yuv::ColorSpace::Bt601},
    };
    for (const Case& c : cases) {
        GstCaps* caps = rawCaps("NV12", 64, 36, c.colorimetry);
        const GstYuvInfo info = gstYuvInfo(caps, buffer, map, 64, 36);
        QCOMPARE(info.colorSpace, c.expected);
        gst_caps_unref(caps);
    }

    gst_buffer_unmap(buffer, &map);
    gst_buffer_unref(buffer);
}

// The production NV12 path converts from a cached copy of the
// DMA-BUF planes (Venus mapping reads are ~4.5x costlier). The copy must
// preserve the exact strides and every byte, including the Venus vertical
// pad between the Y and UV planes.
void GstYuvPlanesTest::cachedCopyPreservesPlanes()
{
    const int width = 1280;
    const int height = 720;
    const int chromaRows = (height + 1) / 2;
    const gsize metaOffset[2] = {0, 942080};
    const gint metaStride[2] = {1280, 1280};

    GstBuffer* buffer = allocate(1413120);
    gst_buffer_add_video_meta_full(buffer, GST_VIDEO_FRAME_FLAG_NONE,
                                   GST_VIDEO_FORMAT_NV12, width, height, 2,
                                   metaOffset, metaStride);
    GstCaps* caps = rawCaps("NV12", width, height);
    GstMapInfo map;
    QVERIFY(gst_buffer_map(buffer, &map, GST_MAP_READWRITE));
    for (gsize i = 0; i < map.size; ++i)
        map.data[i] = std::uint8_t(i * 31U + 7U);

    const GstYuvInfo info = gstYuvInfo(caps, buffer, map, width, height);
    QVERIFY(info.supported);
    std::vector<std::uint8_t> scratch;
    const yuv::View copied = gstYuvCopyToCached(info.view, scratch);

    QCOMPARE(copied.width, width);
    QCOMPARE(copied.height, height);
    QCOMPARE(copied.yStride, info.view.yStride);
    QCOMPARE(copied.uvStride, info.view.uvStride);
    QVERIFY(copied.y == scratch.data());
    QVERIFY(copied.uv > copied.y);
    for (int r = 0; r < height; ++r)
        QCOMPARE(std::memcmp(copied.y + std::size_t(r) * copied.yStride,
                             info.view.y + std::size_t(r) * info.view.yStride,
                             std::size_t(width)),
                 0);
    for (int r = 0; r < chromaRows; ++r)
        QCOMPARE(std::memcmp(copied.uv + std::size_t(r) * copied.uvStride,
                             info.view.uv
                                 + std::size_t(r) * info.view.uvStride,
                             std::size_t(width)),
                 0);
    // The copy owns exactly the two planes (no pad rows in between).
    QCOMPARE(scratch.size(), std::size_t(width) * height
                                    + std::size_t(width) * chromaRows);

    gst_buffer_unmap(buffer, &map);
    gst_caps_unref(caps);
    gst_buffer_unref(buffer);
}

void GstYuvPlanesTest::needsCopyGatesOnNv12()
{
    GstBuffer* buffer = allocate(tightNv12Size(64, 36));
    GstMapInfo map;
    QVERIFY(gst_buffer_map(buffer, &map, GST_MAP_READ));
    struct Case {
        const char* format;
        bool expected;
    } cases[] = {
        {"NV12", true},
        {"NV12_Q08C", true},
        {"I420", false},
        {"YUY2", false},
    };
    for (const Case& c : cases) {
        GstCaps* caps = rawCaps(c.format, 64, 36);
        const GstYuvInfo info = gstYuvInfo(caps, buffer, map, 64, 36);
        const bool needs = gstYuvNeedsCachedCopy(info);
        // Unsupported formats read as "no copy" too (the caller reports).
        QCOMPARE(needs, c.expected);
        gst_caps_unref(caps);
    }
    gst_buffer_unmap(buffer, &map);
    gst_buffer_unref(buffer);
}

// The source workers call this before the pull loop. It must
// never leave the thread with an empty mask — where capacities are absent
// (x86, uniform topology) it is a no-op and the mask stays as it was.
void GstYuvPlanesTest::bigCorePinKeepsValidAffinity()
{
#ifdef __linux__
    video::pinThreadToBigCores();
    cpu_set_t set;
    CPU_ZERO(&set);
    QCOMPARE(sched_getaffinity(0, sizeof set, &set), 0);
    QVERIFY(CPU_COUNT(&set) >= 1);
#else
    QSKIP("Linux-only affinity policy");
#endif
}

QTEST_MAIN(GstYuvPlanesTest)
#include "test_gst_yuv_planes.moc"
