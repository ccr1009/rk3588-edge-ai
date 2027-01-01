#pragma once

#include <array>

namespace edgevision::tracking {
struct Box;

// (cx, cy, w, h) 各自独立的恒速卡尔曼滤波，速度单位为像素/秒。
// 等价于 8 维状态的块对角协方差，无 OpenCV video 或动态矩阵依赖。
class Motion {
public:
    void init(const Box& box);
    Box predict(double seconds);
    void correct(const Box& box);

private:
    struct Axis {
        double x, v;           // 位置和速度
        double xx, xv, vv;     // 对称 2x2 协方差的上三角
    };
    std::array<Axis, 4> axes_{};
    double scale_ = 1;
};

}  // namespace edgevision::tracking
