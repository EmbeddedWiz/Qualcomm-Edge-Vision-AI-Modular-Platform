#pragma once

// KalmanFilterXYAH of ByteTrack (yolox/tracker/kalman_filter.py), ported
// to fixed-size matrices. State = [x, y, a, h, vx, vy, va, vh]: box centre,
// aspect ratio, height and their velocities; dt is one frame.
// Row-major 8x8 / 8x4 storage in std::array — no external linear algebra.

#include <array>

namespace evision::tracking::detail {

using Vec4 = std::array<double, 4>;
using Vec8 = std::array<double, 8>;
using Mat4 = std::array<double, 16>;   // row-major
using Mat8 = std::array<double, 64>;   // row-major

struct KalmanFilterXYAH {
    void initiate(const Vec4& z, Vec8& mean, Mat8& cov) const;
    void predict(const Vec8& mean, const Mat8& cov, Vec8& outMean,
                 Mat8& outCov) const;
    void update(const Vec8& mean, const Mat8& cov, const Vec4& z,
                Vec8& outMean, Mat8& outCov) const;
};

// tlwh (top-left, width, height) <-> xyah (centre x, centre y, aspect, h).
Vec4 tlwhToXyah(double x, double y, double w, double h);
Vec4 xyahToTlwh(const Vec8& mean);

} // namespace evision::tracking::detail
