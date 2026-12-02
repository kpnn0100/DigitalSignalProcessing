/*
 *  Arstro DSP Library — MonotoneCurve: a smooth curve through points that never overshoots them (REQ-pulsar-10).
 *
 *  Piecewise cubic Hermite with Fritsch–Carlson tangents: between two points the curve stays between their
 *  values, so a drawn step stays a step and a drawn peak is the peak. Header-only and allocation-free, so the
 *  thread that renders and a panel that draws the curve evaluate the SAME function.
 *
 *      d_i = (y_{i+1} − y_i) / (x_{i+1} − x_i)                       the secants
 *      m_i = 0                              if d_{i−1}·d_i ≤ 0       a turning point is flat
 *          = 2·d_{i−1}·d_i / (d_{i−1} + d_i) otherwise               their harmonic mean
 *      m_0 = d_0,  m_{n−1} = d_{n−2}
 *      y(t) = h00·y_i + h10·h·m_i + h01·y_{i+1} + h11·h·m_{i+1},   s = (t − x_i)/h,  h = x_{i+1} − x_i
 *      h00 = 2s³ − 3s² + 1 · h10 = s³ − 2s² + s · h01 = −2s³ + 3s² · h11 = s³ − s²
 *
 *  `x` must not decrease. Before the first point the curve is its value, after the last the last's; two points
 *  at one x are a step.
 */
#pragma once

namespace arstro
{
    inline double monotoneCurve(const double *x, const double *y, int n, double t)
    {
        if (n <= 0) return 0.0;
        if (n == 1 || t <= x[0]) return y[0];
        if (t >= x[n - 1]) return y[n - 1];
        int i = 0;
        while (i < n - 2 && t >= x[i + 1]) ++i;
        const double h = x[i + 1] - x[i];
        if (h <= 1e-9) return y[i + 1];
        auto secant = [&](int k) { const double w = x[k + 1] - x[k]; return w <= 1e-9 ? 0.0 : (y[k + 1] - y[k]) / w; };
        auto tangent = [&](int k) {
            if (k == 0) return secant(0);
            if (k == n - 1) return secant(n - 2);
            const double a = secant(k - 1), b = secant(k);
            return a * b <= 0.0 ? 0.0 : 2.0 * a * b / (a + b);
        };
        const double s = (t - x[i]) / h, s2 = s * s, s3 = s2 * s;
        return (2 * s3 - 3 * s2 + 1) * y[i] + (s3 - 2 * s2 + s) * h * tangent(i) + (-2 * s3 + 3 * s2) * y[i + 1] + (s3 - s2) * h * tangent(i + 1);
    }
}
