#include "KalmanFilterXYAH.h"

#include <cmath>

namespace evision::tracking::detail {
namespace {

constexpr int kStateDim = 8;
constexpr int kMeasDim = 4;

Mat8 identity8()
{
    Mat8 m{};
    for (int i = 0; i < kStateDim; ++i)
        m[i * kStateDim + i] = 1.0;
    return m;
}

// F = [I I; 0 I] — constant velocity, dt = 1 frame.
const Mat8& motionMatrix()
{
    static const Mat8 F = [] {
        Mat8 m = identity8();
        for (int i = 0; i < 4; ++i)
            m[i * kStateDim + (i + 4)] = 1.0;
        return m;
    }();
    return F;
}

Mat8 mul8(const Mat8& a, const Mat8& b)
{
    Mat8 r{};
    for (int i = 0; i < kStateDim; ++i)
        for (int k = 0; k < kStateDim; ++k) {
            const double av = a[i * kStateDim + k];
            if (av == 0.0)
                continue;
            for (int j = 0; j < kStateDim; ++j)
                r[i * kStateDim + j] += av * b[k * kStateDim + j];
        }
    return r;
}

// a * b^T
Mat8 mul8Transposed(const Mat8& a, const Mat8& b)
{
    Mat8 r{};
    for (int i = 0; i < kStateDim; ++i)
        for (int j = 0; j < kStateDim; ++j) {
            double s = 0.0;
            for (int k = 0; k < kStateDim; ++k)
                s += a[i * kStateDim + k] * b[j * kStateDim + k];
            r[i * kStateDim + j] = s;
        }
    return r;
}

Mat4 mul4(const Mat4& a, const Mat4& b)
{
    Mat4 r{};
    for (int i = 0; i < kMeasDim; ++i)
        for (int j = 0; j < kMeasDim; ++j) {
            double s = 0.0;
            for (int k = 0; k < kMeasDim; ++k)
                s += a[i * kMeasDim + k] * b[k * kMeasDim + j];
            r[i * kMeasDim + j] = s;
        }
    return r;
}

// Gauss-Jordan inverse with partial pivoting (4x4 is small; S is SPD in
// practice, the pivot guard only keeps a degenerate frame from exploding).
Mat4 inverse4(const Mat4& in)
{
    double a[4][8] = {};
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j)
            a[i][j] = in[i * kMeasDim + j];
        a[i][4 + i] = 1.0;
    }
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        for (int r = col + 1; r < 4; ++r)
            if (std::fabs(a[r][col]) > std::fabs(a[pivot][col]))
                pivot = r;
        if (std::fabs(a[pivot][col]) < 1e-12)
            continue;
        if (pivot != col)
            for (int j = 0; j < 8; ++j)
                std::swap(a[pivot][j], a[col][j]);
        const double d = a[col][col];
        for (int j = 0; j < 8; ++j)
            a[col][j] /= d;
        for (int r = 0; r < 4; ++r) {
            if (r == col)
                continue;
            const double f = a[r][col];
            if (f == 0.0)
                continue;
            for (int j = 0; j < 8; ++j)
                a[r][j] -= f * a[col][j];
        }
    }
    Mat4 out{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            out[i * kMeasDim + j] = a[i][4 + j];
    return out;
}

void addDiagonal(Mat8& m, const double d[8])
{
    for (int i = 0; i < kStateDim; ++i)
        m[i * kStateDim + i] += d[i];
}

} // namespace

Vec4 tlwhToXyah(double x, double y, double w, double h)
{
    const double hh = h > 1e-6 ? h : 1e-6;
    return {x + w / 2.0, y + h / 2.0, w / hh, h};
}

Vec4 xyahToTlwh(const Vec8& mean)
{
    const double w = mean[2] * mean[3];
    return {mean[0] - w / 2.0, mean[1] - mean[3] / 2.0, w, mean[3]};
}

void KalmanFilterXYAH::initiate(const Vec4& z, Vec8& mean, Mat8& cov) const
{
    const double h = std::max(z[3], 1e-6);
    // std = 2 * 1/20 * h for position, 10 * 1/160 * h for velocity.
    const double sp = 2.0 * (h / 20.0);
    const double sv = 10.0 * (h / 160.0);
    mean = {z[0], z[1], z[2], z[3], 0.0, 0.0, 0.0, 0.0};
    cov = {};
    const double d[8] = {sp * sp, sp * sp, 1e-4, sp * sp,
                         sv * sv, sv * sv, 1e-10, sv * sv};
    addDiagonal(cov, d);
}

void KalmanFilterXYAH::predict(const Vec8& mean, const Mat8& cov,
                               Vec8& outMean, Mat8& outCov) const
{
    const double h = std::max(mean[3], 1e-6);
    const double sp = h / 20.0;
    const double sv = h / 160.0;

    Vec8 m = mean;
    for (int i = 0; i < 4; ++i)
        m[i] += m[i + 4];

    const Mat8& F = motionMatrix();
    Mat8 P = mul8Transposed(mul8(F, cov), F);   // F P F^T
    const double q[8] = {sp * sp, sp * sp, 1e-4, sp * sp,
                         sv * sv, sv * sv, 1e-10, sv * sv};
    addDiagonal(P, q);
    outMean = m;
    outCov = P;
}

void KalmanFilterXYAH::update(const Vec8& mean, const Mat8& cov,
                              const Vec4& z, Vec8& outMean,
                              Mat8& outCov) const
{
    const double h = std::max(mean[3], 1e-6);

    // Block split of the 8x8 covariance, H = [I 0].
    Mat4 p11{}, p12{}, p21{}, p22{};
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) {
            p11[r * 4 + c] = cov[r * kStateDim + c];
            p12[r * 4 + c] = cov[r * kStateDim + c + 4];
            p21[r * 4 + c] = cov[(r + 4) * kStateDim + c];
            p22[r * 4 + c] = cov[(r + 4) * kStateDim + c + 4];
        }

    Mat4 s = p11;
    const double r[4] = {h * h / 400.0, h * h / 400.0, 0.01,
                         h * h / 400.0};
    for (int i = 0; i < 4; ++i)
        s[i * 4 + i] += r[i];

    const Mat4 sInv = inverse4(s);
    const Mat4 k1 = mul4(p11, sInv);   // P11 S^-1
    const Mat4 k2 = mul4(p21, sInv);   // P21 S^-1

    Vec4 inn{};
    for (int i = 0; i < 4; ++i)
        inn[i] = z[i] - mean[i];

    Vec8 m = mean;
    for (int i = 0; i < 4; ++i) {
        double a = 0.0, b = 0.0;
        for (int j = 0; j < 4; ++j) {
            a += k1[i * 4 + j] * inn[j];
            b += k2[i * 4 + j] * inn[j];
        }
        m[i] += a;
        m[i + 4] += b;
    }

    // P' = P - K S K^T, with K S = P H^T and the blocks above.
    Mat8 P = cov;
    for (int r0 = 0; r0 < 4; ++r0)
        for (int c0 = 0; c0 < 4; ++c0) {
            double v = 0.0, u = 0.0, w = 0.0, x = 0.0;
            for (int k = 0; k < 4; ++k) {
                v += p11[r0 * 4 + k] * k1[c0 * 4 + k];
                u += p11[r0 * 4 + k] * k2[c0 * 4 + k];
                w += p21[r0 * 4 + k] * k1[c0 * 4 + k];
                x += p21[r0 * 4 + k] * k2[c0 * 4 + k];
            }
            P[r0 * kStateDim + c0] -= v;
            P[r0 * kStateDim + c0 + 4] -= u;
            P[(r0 + 4) * kStateDim + c0] -= w;
            P[(r0 + 4) * kStateDim + c0 + 4] -= x;
        }
    // Keep it symmetric against accumulated rounding.
    for (int i = 0; i < kStateDim; ++i)
        for (int j = 0; j < i; ++j) {
            const double sym = 0.5 * (P[i * kStateDim + j]
                                      + P[j * kStateDim + i]);
            P[i * kStateDim + j] = sym;
            P[j * kStateDim + i] = sym;
        }

    outMean = m;
    outCov = P;
}

} // namespace evision::tracking::detail
