#include "tracking/motion.hpp"
#include "tracking/types.hpp"
#include <algorithm>

namespace edgevision::tracking {
namespace {
std::array<double, 4> measure(const Box& b) {
    return {{(b.x1+b.x2)*0.5, (b.y1+b.y2)*0.5, b.x2-b.x1, b.y2-b.y1}};
}
double square(double x) { return x*x; }
}

void Motion::init(const Box& b) {
    const auto z = measure(b);
    scale_ = std::max(4., z[3]);
    for (int i = 0; i < 4; ++i)
        axes_[i] = {z[i], 0, square(scale_*0.1), 0, square(scale_*3.)};
}

Box Motion::predict(double dt) {
    // P = F P Fᵀ + Q。每步独立的随机加速度，G = [dt²/2, dt]。
    const double q = square(12.*scale_), g = dt*dt*0.5;
    for (auto& a : axes_) {
        a.x += dt*a.v;
        a.xx += 2*dt*a.xv + dt*dt*a.vv + q*g*g;
        a.xv += dt*a.vv + q*g*dt;
        a.vv += q*dt*dt;
    }
    const auto cx = axes_[0].x, cy = axes_[1].x;
    const auto w = std::max(1., axes_[2].x)/2, h = std::max(1., axes_[3].x)/2;
    return {float(cx-w), float(cy-h), float(cx+w), float(cy+h)};
}

void Motion::correct(const Box& b) {
    const auto z = measure(b);
    const double noise = square(scale_*0.05);
    for (int i = 0; i < 4; ++i) {
        auto& a = axes_[i];
        const double residual = z[i] - a.x;
        const double s = a.xx + noise;
        const double kx = a.xx/s, kv = a.xv/s;
        a.x += kx*residual;
        a.v += kv*residual;
        a.vv -= kv*a.xv;
        a.xv *= noise/s;
        a.xx *= noise/s;
    }
    scale_ = std::max(4., z[3]);
}

}  // namespace edgevision::tracking
