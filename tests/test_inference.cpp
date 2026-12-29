// Model-free checks for the YOLO post-processing path: letterbox math, anchor
// decode, class-aware NMS. The ONNX session itself is exercised by the M3
// demo run, not here, so the suite does not depend on staged model files.

#include "evision/inference/YoloDetector.h"

#include <cmath>
#include <cstddef>
#include <iostream>
#include <vector>

namespace {

int failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << "  "         \
                      << #condition << '\n';                                    \
            ++failures;                                                         \
        }                                                                       \
    } while (false)

bool near(float a, float b, float eps = 0.01f)
{
    return std::fabs(a - b) <= eps;
}

using evision::inference::Detection;
using evision::inference::Letterbox;
using evision::inference::YoloDetector;

/// YOLOv8 head layout: [4 + classes][anchors]; boxes are cx,cy,w,h and each
/// class row carries its anchor scores.
struct HeadBuffer {
    HeadBuffer(int classes, int anchors)
        : classes(classes), anchors(anchors),
          data(std::size_t(4 + classes) * anchors, 0.f)
    {
    }

    void set(int ci, int anchor, float score)
    {
        data[std::size_t(4 + ci) * anchors + anchor] = score;
    }

    void box(int anchor, float cx, float cy, float w, float h)
    {
        data[anchor] = cx;
        data[std::size_t(anchors) + anchor] = cy;
        data[std::size_t(2) * anchors + anchor] = w;
        data[std::size_t(3) * anchors + anchor] = h;
    }

    int classes;
    int anchors;
    std::vector<float> data;
};

void testLetterboxMath()
{
    // 1920x1080 into 640x640: scale by 1/3, vertical padding 140 px.
    auto lb = YoloDetector::letterboxFor(1920, 1080, 640);
    CHECK(near(lb.scale, 640.f / 1920.f));
    CHECK(near(lb.padX, 0.f));
    CHECK(near(lb.padY, 140.f));

    // Square source: no padding.
    lb = YoloDetector::letterboxFor(500, 500, 640);
    CHECK(near(lb.scale, 640.f / 500.f));
    CHECK(near(lb.padX, 0.f));
    CHECK(near(lb.padY, 0.f));

    // Degenerate inputs must not divide by zero.
    lb = YoloDetector::letterboxFor(0, 100, 640);
    CHECK(lb.scale == 1.f);
}

void testDecodeMapsBackToSource()
{
    HeadBuffer head(2, 1);
    head.box(0, 320.f, 320.f, 100.f, 200.f);
    head.set(0, 0, 0.9f);

    // 1280x1280 source halves into 640: scale 0.5, no padding.
    const Letterbox lb = YoloDetector::letterboxFor(1280, 1280, 640);
    const auto dets = YoloDetector::decode(head.data.data(), 4 + head.classes,
                                           head.anchors, lb, 1280, 1280, 0.25f,
                                           0.45f, 100);
    CHECK(dets.size() == 1);
    if (dets.size() == 1) {
        CHECK(dets[0].classId == 0);
        CHECK(near(dets[0].confidence, 0.9f));
        CHECK(near(dets[0].x, 540.f));
        CHECK(near(dets[0].y, 440.f));
        CHECK(near(dets[0].w, 200.f));
        CHECK(near(dets[0].h, 400.f));
    }
}

void testDecodeRespectsPadding()
{
    HeadBuffer head(1, 1);
    // Box centred in the padded square maps to the centre of a 640x360 source.
    head.box(0, 320.f, 320.f, 64.f, 64.f);
    head.set(0, 0, 0.8f);

    const Letterbox lb = YoloDetector::letterboxFor(640, 360, 640);
    const auto dets = YoloDetector::decode(head.data.data(), 5, 1, lb, 640, 360,
                                           0.25f, 0.45f, 100);
    CHECK(dets.size() == 1);
    if (dets.size() == 1) {
        CHECK(near(dets[0].x, 288.f));
        CHECK(near(dets[0].y, 148.f));
        CHECK(near(dets[0].w, 64.f));
        CHECK(near(dets[0].h, 64.f));
    }
}

void testDecodeDropsLowScores()
{
    HeadBuffer head(3, 2);
    head.box(0, 100.f, 100.f, 40.f, 40.f);
    head.set(1, 0, 0.24f); // just below the threshold
    head.box(1, 300.f, 300.f, 40.f, 40.f);
    head.set(2, 1, 0.26f);

    const auto dets = YoloDetector::decode(head.data.data(), 7, 2,
                                           YoloDetector::letterboxFor(640, 640, 640),
                                           640, 640, 0.25f, 0.45f, 100);
    CHECK(dets.size() == 1);
    if (dets.size() == 1) {
        CHECK(dets[0].classId == 2);
        CHECK(near(dets[0].confidence, 0.26f));
    }
}

void testNmsCollapsesSameClassOnly()
{
    HeadBuffer head(2, 3);
    // Two person anchors almost identical: the weaker one is suppressed.
    head.box(0, 300.f, 300.f, 100.f, 100.f);
    head.set(0, 0, 0.90f);
    head.box(1, 302.f, 301.f, 100.f, 100.f);
    head.set(0, 1, 0.80f);
    // Bicycle on the same spot survives: class-aware NMS.
    head.box(2, 300.f, 300.f, 100.f, 100.f);
    head.set(1, 2, 0.70f);

    const auto dets = YoloDetector::decode(head.data.data(), 6, 3,
                                           YoloDetector::letterboxFor(640, 640, 640),
                                           640, 640, 0.25f, 0.45f, 100);
    CHECK(dets.size() == 2);
    if (dets.size() == 2) {
        CHECK(dets[0].classId == 0 && near(dets[0].confidence, 0.90f));
        CHECK(dets[1].classId == 1 && near(dets[1].confidence, 0.70f));
    }
}

void testDecodeClipsAndCaps()
{
    HeadBuffer head(1, 4);
    // Half outside the left edge.
    head.box(0, 10.f, 100.f, 100.f, 40.f);
    head.set(0, 0, 0.9f);
    // Fully outside: dropped.
    head.box(1, -200.f, 100.f, 40.f, 40.f);
    head.set(0, 1, 0.9f);
    // Two more distinct boxes for the cap check.
    head.box(2, 400.f, 400.f, 40.f, 40.f);
    head.set(0, 2, 0.8f);
    head.box(3, 600.f, 600.f, 40.f, 40.f);
    head.set(0, 3, 0.7f);

    const auto dets = YoloDetector::decode(head.data.data(), 5, 4,
                                           YoloDetector::letterboxFor(640, 640, 640),
                                           640, 640, 0.25f, 0.45f, 2);
    CHECK(dets.size() == 2);
    if (!dets.empty()) {
        CHECK(near(dets[0].x, 0.f));
        CHECK(near(dets[0].w, 60.f));
    }
}

void testCocoLabels()
{
    YoloDetector detector; // no model: label() must work regardless
    CHECK(detector.label(0) == "person");
    CHECK(detector.label(2) == "car");
    CHECK(detector.label(79) == "toothbrush");
    CHECK(detector.label(-1) == "class -1");
    CHECK(detector.label(80) == "class 80");
    CHECK(!detector.loaded());
}

} // namespace

int main()
{
    testLetterboxMath();
    testDecodeMapsBackToSource();
    testDecodeRespectsPadding();
    testDecodeDropsLowScores();
    testNmsCollapsesSameClassOnly();
    testDecodeClipsAndCaps();
    testCocoLabels();

    if (failures == 0) {
        std::cout << "all checks passed\n";
        return 0;
    }
    std::cerr << failures << " check(s) failed\n";
    return 1;
}
