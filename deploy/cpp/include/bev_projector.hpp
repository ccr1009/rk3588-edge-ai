#pragma once

#include <vector>
#include <string>
#include <cmath>
#include <iostream>
#include <algorithm>

namespace edgevision {

struct Point3D {
    float x; // fwd
    float y; // left
    float z; // up
};

struct Point2D {
    float u;
    float v;
};

struct Box3D {
    Point3D center;
    Point3D dims; // L, W, H
    std::vector<Point2D> corners_2d; // 8 projected corners
    float distance_m;
    float longitudinal_m;
    float lateral_m;
};

class BEVProjector {
public:
    BEVProjector(int img_w = 1280, int img_h = 720, float hfov_deg = 65.0f,
                 float mount_height_m = 1.6f, float pitch_deg = 8.0f,
                 float min_fwd_m = 0.5f, float max_fwd_m = 100.0f)
        : img_w_(img_w), img_h_(img_h), h_(mount_height_m),
          min_fwd_m_(min_fwd_m), max_fwd_m_(max_fwd_m) {
        
        float hfov_rad = hfov_deg * 3.14159265f / 180.0f;
        fx_ = (img_w / 2.0f) / std::tan(hfov_rad / 2.0f);
        fy_ = fx_;
        cx_ = img_w / 2.0f;
        cy_ = img_h / 2.0f;

        pitch_rad_ = pitch_deg * 3.14159265f / 180.0f;
        cp_ = std::cos(pitch_rad_);
        sp_ = std::sin(pitch_rad_);
    }

    bool pixel_to_ground(float u, float v, Point3D& out_pt) const {
        // Ray in camera frame
        float x_c = (u - cx_) / fx_;
        float y_c = (v - cy_) / fy_;
        float z_c = 1.0f;

        // Transform ray to vehicle frame:
        // R_v_c = R_base^T * R_pitch^T
        // Vehicle forward x_v, left y_v, up z_v
        float r_vx = sp_ * y_c + cp_ * z_c;
        float r_vy = -x_c;
        float r_vz = sp_ * z_c - cp_ * y_c;

        if (r_vz >= -1e-5f) {
            return false; // Above horizon
        }

        float lambda = -h_ / r_vz;
        if (lambda <= 0.0f) return false;

        out_pt.x = lambda * r_vx;
        out_pt.y = lambda * r_vy;
        out_pt.z = 0.0f;
        return true;
    }

    bool point_to_pixel(const Point3D& pt_v, Point2D& out_pixel, float& out_depth) const {
        // Camera position at (0, 0, h)
        float dx = pt_v.x;
        float dy = pt_v.y;
        float dz = pt_v.z - h_;

        // R_c_v @ vec_v
        float x_c = -dy;
        float y_c = -cp_ * dz + sp_ * dx;
        float z_c =  sp_ * dz + cp_ * dx;

        if (z_c <= 0.1f) return false;

        out_pixel.u = (fx_ * x_c / z_c) + cx_;
        out_pixel.v = (fy_ * y_c / z_c) + cy_;
        out_depth = z_c;
        return true;
    }

    bool estimate_3d_box(float x1, float y1, float x2, float y2,
                         const std::string& cls, Box3D& out_box) const {
        float u_contact = (x1 + x2) * 0.5f;
        float v_contact = y2;

        Point3D ground_pt;
        if (!pixel_to_ground(u_contact, v_contact, ground_pt)) {
            return false;
        }

        // ★ 有效距离下限从写死的 0.5m 改成可配（2026-12-09）。
        //
        // 为什么：0.5m 是**车载**场景的下限（3D 看板装在车顶，看 30 米外的路，
        // 半米内的东西根本没有意义，还会因为贴底边而算出离谱的值）。
        // 但桌面云架上，目标本来就在 0.3~1m —— 写死 0.5m 会把**全部目标**拒掉，
        // 表现为"雷达永远是空的"。实测：参数调对之后 objs3d 从 2 掉到 0，
        // 就是这个下限干的。
        //
        // 默认值保持不变（0.5/100），车载路径行为不受影响；
        // 桌面场景由调用方传 min_fwd_m=0.15。
        if (ground_pt.x < min_fwd_m_ || ground_pt.x > max_fwd_m_) return false;

        // Dimension priors
        //
        // ★ 2026-12-09：补全小目标的尺寸，别让它们掉进"车辆默认值"。
        //   原来只有 person / bicycle / motorcycle 三个特例，其余全用
        //   L=4.5m W=1.8m H=1.5m（**一辆轿车**）。所以一个保温杯被算成
        //   "4.5 米长的车"，框的近端直接跑到相机背后 → point_to_pixel 失败
        //   → 整个 estimate 返回 false → 雷达上什么都没有。
        //   实测：h=0.45 pitch=-40 时 chair/person 全 false，就是这个原因。
        float L = 4.5f, W = 1.8f, H = 1.5f;
        if (cls == "person") {
            L = 0.6f; W = 0.6f; H = 1.7f;
        } else if (cls == "bicycle" || cls == "motorcycle") {
            L = 1.8f; W = 0.6f; H = 1.2f;
        } else if (cls == "chair") {
            L = 0.6f; W = 0.6f; H = 0.9f;
        } else if (cls == "dining table" || cls == "couch" || cls == "bed") {
            L = 2.0f; W = 1.0f; H = 0.8f;
        } else if (cls == "cup" || cls == "bottle" || cls == "wine glass" ||
                   cls == "cell phone" || cls == "book" || cls == "remote" ||
                   cls == "mouse" || cls == "keyboard") {
            // 桌上小物：十几厘米。用真实尺度，否则框的近端会跑到相机背后
            L = 0.15f; W = 0.10f; H = 0.20f;
        } else if (cls == "laptop" || cls == "tv" || cls == "microwave") {
            L = 0.35f; W = 0.35f; H = 0.25f;
        }

        out_box.center = {ground_pt.x, ground_pt.y, H * 0.5f};
        out_box.dims = {L, W, H};
        out_box.longitudinal_m = ground_pt.x;
        out_box.lateral_m = ground_pt.y;
        out_box.distance_m = std::sqrt(ground_pt.x * ground_pt.x + ground_pt.y * ground_pt.y);

        // 8 corners
        float dx = L * 0.5f, dy = W * 0.5f, dz = H * 0.5f;
        Point3D corners[8] = {
            {ground_pt.x + dx, ground_pt.y + dy, 0.0f},
            {ground_pt.x + dx, ground_pt.y - dy, 0.0f},
            {ground_pt.x - dx, ground_pt.y - dy, 0.0f},
            {ground_pt.x - dx, ground_pt.y + dy, 0.0f},
            {ground_pt.x + dx, ground_pt.y + dy, H},
            {ground_pt.x + dx, ground_pt.y - dy, H},
            {ground_pt.x - dx, ground_pt.y - dy, H},
            {ground_pt.x - dx, ground_pt.y + dy, H},
        };

        out_box.corners_2d.clear();
        // ★ 角点反投影失败**不该让整个目标消失**（2026-12-09）。
        //
        // 踩过的坑：目标离相机很近时（实测 0.26m），它的"顶部后侧"两个角点
        // 会落到相机平面**后面**（x = -0.04m），point_to_pixel 按 z_c<=0.1 判失败，
        // 于是一个明明被检出的目标：
        //     · 画不出 3D 框（这个合理，几何上确实看不见那几个角）
        //     · **连雷达上的点也不给**（这个不合理 —— 目标就在那儿）
        // 表现为"雷达永远空"，而 /status 的 objects 明明是 1。
        //
        // 修法：单个角点失败就记为"无效角"（放 NaN），继续投影其余角点；
        // 只要**地面接触点**本身有效，这个目标就值得出现在雷达上。
        // 画 3D 框的代码要自己过滤 NaN（draw_3d_box 里已按 isfinite 跳过）。
        bool any_valid = false;
        for (int i = 0; i < 8; ++i) {
            Point2D px;
            float depth;
            if (!point_to_pixel(corners[i], px, depth)) {
                out_box.corners_2d.push_back(Point2D{NAN, NAN});   // 无效角
                continue;
            }
            any_valid = true;
            out_box.corners_2d.push_back(px);
        }
        if (!any_valid) return false;   // 8 个角全在相机背后 = 真的算不出
        return true;
    }

private:
    int img_w_, img_h_;
    float min_fwd_m_ = 0.5f, max_fwd_m_ = 100.0f;
    float h_, fx_, fy_, cx_, cy_;
    float pitch_rad_, cp_, sp_;
};

} // namespace edgevision
