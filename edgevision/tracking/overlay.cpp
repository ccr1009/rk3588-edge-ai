#include "tracking/overlay.hpp"
#include "bev_render.hpp"

#include <climits>
#include <iterator>

namespace edgevision::tracking {

cv::Scalar color_for(const DrawItem& item) {
    // BGR。短时丢失保留色位，超过调色板容量时需同时看 ID。
    static const cv::Scalar colors[] = {
        {255,196,21}, {40,206,255}, {114,246,114}, {216,94,255},
        {225,240,32}, {73,120,255}, {255,142,158}, {86,244,213},
        {255,121,44}, {170,255,43}, {134,108,255}, {255,169,229}
    };
    if (item.track) return colors[item.track->display_slot % std::size(colors)];
    if (item.cls == "bus") return {255,201,165};
    return item.cls == "car" ? cv::Scalar(198,198,198) : ev_render::class_color(item.cls);
}

namespace {
const cv::Scalar ink(25, 21, 15), white(251, 248, 242);
constexpr int font = cv::FONT_HERSHEY_SIMPLEX;

std::string identity(const DrawItem& item) {
    return item.track ? "#" + std::to_string(item.track->id) : item.cls;
}

void trail(cv::Mat& img, const Track& track, cv::Scalar color) {
    const auto& points = track.trail;
    for (std::size_t j = 1; j < points.size(); ++j) {
        const auto& a = points[j-1];
        const auto& b = points[j];
        if (a.seq + 1 != b.seq) continue;
        const double t = static_cast<double>(j) / (points.size() - 1);
        cv::line(img, {cvRound(a.x),cvRound(a.y)}, {cvRound(b.x),cvRound(b.y)},
                 color * (0.32 + 0.68*t), t > 0.65 ? 3 : 2, cv::LINE_AA);
    }
    if (!points.empty()) {
        cv::Point p(cvRound(points.back().x), cvRound(points.back().y));
        cv::circle(img, p, 5, ink, -1, cv::LINE_AA);
        cv::circle(img, p, 3, color, -1, cv::LINE_AA);
    }
}

struct Label {
    cv::Point anchor;
    cv::Rect rect;
    std::string id, detail;
    cv::Scalar color;
    int chip;
};

// 先排版再绘制。位置不够时只保留框与雷达点，不移动真实投影点。
bool available(cv::Rect r, const std::vector<Label>& labels) {
    r += cv::Size(8, 5);
    r -= cv::Point(4, 2);
    for (const auto& l : labels)
        if (!(r & l.rect).empty()) return false;
    return true;
}

void draw_labels(cv::Mat& img, const std::vector<Label>& labels, double scale) {
    for (const auto& l : labels) {
        const auto& r = l.rect;
        const cv::Point end(std::clamp(l.anchor.x, r.x, r.br().x),
                            std::clamp(l.anchor.y, r.y, r.br().y));
        cv::line(img, l.anchor, end, ink, 2, cv::LINE_AA);
        cv::line(img, l.anchor, end, l.color, 1, cv::LINE_AA);
    }
    for (const auto& l : labels) {
        const auto& r = l.rect;
        cv::rectangle(img, r, ink, -1);
        cv::rectangle(img, r, l.color, 1);
        cv::rectangle(img, cv::Rect(r.x, r.y, l.chip, r.height), l.color, -1);
        const int y = r.y + r.height/2 + cvRound(scale * 10);
        cv::putText(img, l.id, {r.x + 5, y}, font, scale, ink, 1, cv::LINE_AA);
        cv::putText(img, l.detail, {r.x + l.chip + 5, y}, font, scale, white, 1, cv::LINE_AA);
    }
}

Label make_label(const DrawItem& item, cv::Point p, double scale, bool radar) {
    std::string detail;
    if (item.track && !radar) detail = item.low ? "low  " : "car  ";
    if (item.has3d) detail += cv::format("%.1fm", item.dist_m);
    if (!radar) detail += cv::format("  %.0f%%", 100 * item.score);
    const auto id = identity(item);
    auto width = [scale](const std::string& s) {
        return cv::getTextSize(s, font, scale, 1, nullptr).width + 10;
    };
    int chip = width(id);
    const int text_width = std::max(width(detail), width(radar ? "00.0m" : "car  00.0m  00%"));
    return {p, {0, 0, chip + text_width, cvRound(44 * scale) + 3},
            id, detail, color_for(item), chip};
}

// 只对相邻观测滤波。短时抖动少跟，快速变道和重新出现时迅速贴回真实位置。
void smooth(DrawItem& d, DisplayState& state, const BEVProjector& bev,
            std::uint64_t now, int height, float range_fwd) {
    const auto dt = now - state.seen_ms;
    const auto prev = state.box;
    const bool first = prev.x2 <= prev.x1 || dt > 100;
    const float delta = std::max(std::abs(d.x1 + d.x2 - prev.x1 - prev.x2) / 2,
                                 std::abs(d.y2 - prev.y2));
    const float speed = std::clamp(delta * 1080.f / height / 20.f, 0.f, 1.f);
    const float k = first ? 1.f : 1.f - std::exp(-std::max(1.f, float(dt)) / (105.f - 88.f * speed));
    auto blend = [k](float p, float x) { return p + k * (x - p); };
    state.box = {blend(prev.x1,d.x1), blend(prev.y1,d.y1), blend(prev.x2,d.x2), blend(prev.y2,d.y2)};
    state.seen_ms = now;
    d.x1 = state.box.x1;
    d.y1 = state.box.y1;
    d.x2 = state.box.x2;
    d.y2 = state.box.y2;
    if (d.has3d) {
        Box3D filtered{};
        // 不让滤波把本帧量程外目标带入雷达，反向亦然。
        if (bev.estimate_3d_box(d.x1, d.y1, d.x2, d.y2, d.cls, filtered) &&
            (d.box3d.longitudinal_m > range_fwd) == (filtered.longitudinal_m > range_fwd)) {
            d.box3d = std::move(filtered);
            d.dist_m = d.box3d.distance_m;
        }
    }
    // 标签采样保持，画面和雷达同一次更新。突变及投影有效性变化立即刷新。
    if (first || state.low != d.low || now - state.text_ms >= 150 || std::abs(state.distance - d.dist_m) >= 1.f ||
        d.has3d != (state.distance > 0)) {
        state.text_ms = now;
        state.distance = d.dist_m;
        state.score = d.score;
        state.low = d.low;
    }
    d.dist_m = state.distance;
    d.score = state.score;
}

void place_on_image(Label label, cv::Size size, cv::Rect radar, std::vector<Label>& labels,
                    cv::Rect& prev) {
    auto& r = label.rect;
    if (r.width + 10 > size.width) return;
    const int left = label.anchor.x - r.width / 2;
    const int top = label.anchor.y - 12 - r.height;
    // 先尝试沿用位置。只有锚点走出缓冲区或发生碰撞时才重排。
    auto fits = [&]() { return r.y >= 48 && (r & radar).empty() && available(r, labels); };
    const int right = size.width-r.width-5;
    if (!prev.empty()) {
        const int slack = r.width / 5;
        r.x = std::clamp(std::clamp(prev.x, left-slack, left+slack), 5, right);
        r.y = std::clamp(prev.y, top - 3 * (r.height + 6), top + 6);
        if (fits()) {
            labels.push_back(label);
            prev = r;
            return;
        }
    }
    int best = INT_MAX;
    cv::Rect choice;
    for (int row = 0; row < 7; ++row) {
        r.y = top - row * (r.height + 6);
        if (r.y < 48) break;
        for (int shift = -5; shift <= 5; ++shift) {
            r.x = std::clamp(left + shift * r.width / 10, 5, right);
            if (!fits()) continue;
            int cost = std::abs(r.x-left) + (top-r.y);
            if (!prev.empty()) cost += 3 * (std::abs(r.x-prev.x) + std::abs(r.y-prev.y));
            if (cost < best) {
                best = cost;
                choice = r;
            }
        }
    }
    if (!choice.empty()) {
        prev = r = choice;
        labels.push_back(label);
    }
}

void draw_radar(cv::Mat& img, const std::vector<DrawItem>& items, int size,
                float fwd, float lat, std::map<std::uint64_t, DisplayState>& states) {
    auto radar = ev_render::render_bev_radar(size, fwd, lat, {});
    const ev_render::RadarGeometry geom(size, fwd, lat);
    const double scale = std::clamp(size / 825., 0.32, 0.46);
    std::vector<Label> labels;
    struct Dot { cv::Point point; const DrawItem* item; };
    std::vector<Dot> dots;
    for (const auto& it : items) {
        const auto& b = it.box3d;
        if (!it.has3d || b.longitudinal_m < 0.5f || b.longitudinal_m > fwd) continue;
        const auto p = geom.pixel(b.longitudinal_m, b.lateral_m);
        if (!cv::Rect(0,0,size,size).contains(p)) continue;
        dots.push_back({p, &it});
    }
    for (const auto& dot : dots) {
        if (!dot.item->track) continue;
        auto& prev = states.at(dot.item->track->id).radar_label;
        const auto p = dot.point;
        auto l = make_label(*dot.item, p, scale, true);
        auto& r = l.rect;
        const bool prefer_left = prev.empty() ? p.x < size/2 : prev.x == 5;
        const int center = p.y - r.height/2;
        // 新标签在两侧找短引线，已有标签优先保留位置和侧边。
        const int y = prev.empty() ? center : std::clamp(prev.y, center - 14, center + 14);
        int best = INT_MAX;
        cv::Rect choice;
        for (const bool left : {prefer_left, !prefer_left}) {
            r.x = left ? 5 : size - 5 - r.width;
            const int penalty = left == prefer_left ? 0 : (prev.empty() ? 16 : size * 4);
            if (penalty >= best) continue;
            for (int step = 0; step < size && penalty + step < best; step += 3) {
                for (int sign : {-1,1}) {
                    r.y = y + sign * step;
                    if (r.y < 23 || r.br().y >= size-3 || r.x < 0 || !available(r, labels)) continue;
                    cv::Rect pad(r.x-7,r.y-7,r.width+14,r.height+14);
                    if (std::any_of(dots.begin(), dots.end(), [&](const Dot& d) { return pad.contains(d.point); }))
                        continue;
                    const int cost = penalty + 3 * step + std::abs(r.y-center);
                    if (cost < best) {
                        best = cost;
                        choice = r;
                    }
                }
            }
        }
        if (!choice.empty()) {
            prev = r = choice;
            labels.push_back(l);
        }
    }
    draw_labels(radar, labels, scale);
    for (const auto& d : dots) {
        cv::circle(radar, d.point, 6, ink, -1, cv::LINE_AA);
        cv::circle(radar, d.point, 4, color_for(*d.item), -1, cv::LINE_AA);
    }
    ev_render::paste_radar(img, radar, 16, 16, 40);
}
}  // namespace

void Overlay::draw(cv::Mat& canvas, const std::vector<DrawItem>& input,
                   const BEVProjector& bev, std::uint64_t epoch, std::uint64_t t_ms,
                   int radar_size, float range_fwd, float range_lat) {
    if (epoch != epoch_) {
        states_.clear();
        epoch_ = epoch;
    }
    for (auto it = states_.begin(); it != states_.end();) {
        if (t_ms - it->second.seen_ms > 500) it = states_.erase(it);
        else ++it;
    }
    // 仅处理本帧的实际观测。缓存不参与出框，失配时不画历史框。
    auto items = input;
    for (auto& it : items) {
        if (!it.track) continue;
        smooth(it, states_[it.track->id], bev, t_ms, canvas.rows, range_fwd);
    }
    // 轨迹按创建顺序排版，距离交叉时老轨迹仍优先。原始检测排序不变。
    std::stable_sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
        if (!a.track || !b.track) return !a.track && b.track;
        return a.track->id < b.track->id;
    });
    const double scale = std::clamp(canvas.rows / 1850., 0.38, 0.55);
    std::vector<Label> labels;
    cv::Rect radar(canvas.cols-radar_size-22, 50, radar_size+28, radar_size+12);
    for (const auto& it : items) {
        const auto col = color_for(it);
        if (!it.track) {
            // 未确认 car 和非跟踪类别仍按当前帧显示，减轻单帧误检造成的大面积闪烁。
            const cv::Point tl(cvRound(it.x1), cvRound(it.y1));
            const cv::Point br(cvRound(it.x2), cvRound(it.y2));
            cv::rectangle(canvas, tl, br, col, 1, cv::LINE_AA);
            cv::putText(canvas, it.cls, tl - cv::Point(0, 3), font, scale * 0.8, col, 1, cv::LINE_AA);
            continue;
        }
        const auto& c = it.box3d.corners_2d;
        cv::Point anchor(cvRound((it.x1+it.x2)/2), cvRound(it.y1));
        if (it.has3d && c.size() == 8 && std::all_of(c.begin(), c.end(), [](auto p) {
                return std::isfinite(p.u) && std::isfinite(p.v);
            })) {
            ev_render::draw_3d_box(canvas, it.box3d, col, 2, false);
            anchor.y = std::min(anchor.y, cvRound(c[4].v));
        } else {
            cv::rectangle(canvas, {cvRound(it.x1),cvRound(it.y1)},
                          {cvRound(it.x2),cvRound(it.y2)}, col, 2, cv::LINE_AA);
        }
        trail(canvas, *it.track, col);
        place_on_image(make_label(it, anchor, scale, false), canvas.size(), radar, labels,
                       states_.at(it.track->id).image_label);
    }
    draw_labels(canvas, labels, scale);
    draw_radar(canvas, items, radar_size, range_fwd, range_lat, states_);
}

}  // namespace edgevision::tracking
