#include "tracking/tracker.hpp"
#include "tracking/associate.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <unordered_set>

namespace edgevision::tracking {
namespace {

bool probability(float v) { return v >= 0 && v <= 1; }

void remember(Track& t, std::uint64_t seq) {
    t.trail.push_back({seq, (t.box.x1 + t.box.x2) / 2, t.box.y2});
    if (t.trail.size() > 24) t.trail.pop_front();
}

float width(const Box& b) { return b.x2 - b.x1; }
float height(const Box& b) { return b.y2 - b.y1; }
float center_x(const Box& b) { return (b.x1 + b.x2) * .5f; }

// IoU 会被显著更大的前车稀释，这里看小框有多少被覆盖，且须靠近前车的侧边。
bool covered_at_edge(const Box& b, const Box& front) {
    if (width(front) < 1.5f * width(b) || height(front) < 1.3f * height(b) ||
        front.y2 <= b.y2) return false;
    const float dx = std::min(front.x2, b.x2) - std::max(front.x1, b.x1);
    const float dy = std::min(front.y2, b.y2) - std::max(front.y1, b.y1);
    const float edge = std::min(std::abs(b.x1 - front.x1), std::abs(b.x2 - front.x2));
    return dx > 0 && dy > 0 && dx * dy >= .7f * width(b) * height(b) &&
           edge <= .5f * width(b);
}

bool emerging(const Track& old, const Box& b, const Box& front) {
    const auto& a = old.box;
    // 只接受从同一前车另一侧露出的相近车框。部分可见时框底变化很大，比较车顶。
    return old.entered_left != (center_x(b) < center_x(front)) &&
           covered_at_edge(b, front) &&
           width(b) >= .5f * width(a) && width(b) <= 2.f * width(a) &&
           height(b) >= .4f * height(a) && height(b) <= 2.f * height(a) &&
           std::abs(b.y1 - a.y1) <= .4f * height(a) &&
           std::abs(center_x(b) - center_x(a)) <= 2.f * std::max(width(a), width(b));
}

// 常规关联全部完成后，只允许接管即将确认的 tentative，不能抢活跃车或用低分复活。
void recover_occlusions(std::vector<Track>& tracks, std::vector<bool>& used,
                        const std::vector<const Candidate*>& high,
                        std::vector<std::optional<std::size_t>>& owner,
                        std::uint64_t now, std::uint64_t normal_ms) {
    std::vector<std::size_t> fronts, confirming;
    for (std::size_t j = 0; j < high.size(); ++j) {
        if (!owner[j]) continue;
        const auto& t = tracks[*owner[j]];
        if (t.state == State::Active) fronts.push_back(j);
        if (t.state == State::Tentative) confirming.push_back(j);
    }

    std::vector<std::pair<std::size_t, std::size_t>> pairs;
    std::vector<unsigned> per_track(tracks.size()), per_box(high.size());
    for (std::size_t i = 0; i < tracks.size(); ++i) {
        auto& t = tracks[i];
        if (used[i] || t.hits < 5) continue;
        if (t.state == State::Active) {
            for (auto j : fronts) {
                const auto& front = high[j]->xyxy;
                if (!covered_at_edge(t.box, front)) continue;
                if (t.occluder) { t.occluder = 0; break; }  // 前车不唯一
                t.occluder = tracks[*owner[j]].id;
                t.entered_left = center_x(t.box) < center_x(front);
            }
            continue;
        }
        if (!t.occluder) continue;
        auto f = std::find_if(fronts.begin(), fronts.end(), [&](std::size_t j) {
            return tracks[*owner[j]].id == t.occluder;
        });
        if (f == fronts.end()) { t.occluder = 0; continue; }
        if (now - t.last_seen_ms <= normal_ms) continue;
        const auto& front = high[*f]->xyxy;
        for (auto j : confirming) {
            if (!emerging(t, high[j]->xyxy, front) ||
                !emerging(t, tracks[*owner[j]].box, tracks[*owner[*f]].box)) continue;
            pairs.emplace_back(i, j);
            ++per_track[i];
            ++per_box[j];
        }
    }
    for (auto [i, j] : pairs) {
        if (per_track[i] != 1 || per_box[j] != 1) continue;
        // 保留旧 ID、色位和有断点的实测轨迹。用刚露出的真实观测重建运动状态。
        const auto tentative = *owner[j];
        tracks[i].motion = tracks[tentative].motion;
        used[tentative] = false;
        used[i] = true;
        owner[j] = i;
    }
}

}  // namespace

Tracker::Tracker(Config config) : config_(config) {
    if (!probability(config.high) || !probability(config.min_iou) || config.min_iou == 0 ||
        (config.byte && (!probability(config.low) || config.low >= config.high ||
                         !probability(config.low_iou) || config.low_iou == 0)))
        throw std::invalid_argument("invalid tracking threshold");
}

void Tracker::reset(std::uint64_t epoch) {
    epoch_ = epoch;
    tracks_.clear();
    next_id_ = 1;
    last_seq_.reset();
    last_ms_ = 0;
}

std::vector<Match> Tracker::update(std::uint64_t seq, std::uint64_t t_ms,
                                   const std::vector<Candidate>& candidates) {
    std::vector<const Candidate*> high, low;
    std::unordered_set<std::size_t> indices;
    for (const auto& c : candidates) {
        const auto& b = c.xyxy;
        if (!indices.insert(c.det_index).second || !probability(c.score) ||
            !std::isfinite(b.x1) || !std::isfinite(b.y1) || !std::isfinite(b.x2) ||
            !std::isfinite(b.y2) || b.x2 <= b.x1 || b.y2 <= b.y1)
            throw std::invalid_argument("invalid tracking candidate");
        if (c.score >= config_.high) high.push_back(&c);
        else if (config_.byte && c.score >= config_.low) low.push_back(&c);
    }
    auto by_index = [](auto a, auto b) { return a->det_index < b->det_index; };
    std::sort(high.begin(), high.end(), by_index);
    std::sort(low.begin(), low.end(), by_index);

    if (last_seq_ && (seq <= *last_seq_ || t_ms < last_ms_)) reset(epoch_ + 1);
    const bool gap = last_seq_ && seq - *last_seq_ > 1;
    const double dt = last_seq_ ? (t_ms - last_ms_) / 1000. : 0.;
    last_seq_ = seq;
    last_ms_ = t_ms;
    const bool recovery = config_.byte && config_.occlusion_ms > config_.max_lost_ms;
    if (gap) for (auto& t : tracks_) t.occluder = 0;
    tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(), [&](const Track& t) {
        const auto limit = recovery && t.occluder ? config_.occlusion_ms : config_.max_lost_ms;
        return t_ms - t.last_seen_ms > limit || (gap && t.state == State::Tentative);
    }), tracks_.end());

    std::vector<bool> used(tracks_.size());
    std::vector<const Candidate*> observations = high;
    std::vector<std::optional<std::size_t>> owner(high.size());
    if (config_.byte) {
        std::vector<Box> predicted;
        for (auto& t : tracks_) predicted.push_back(t.motion.predict(dt));
        // 先让已确认和丢失轨迹竞争高分框；低分只允许延续上一帧仍活跃的 ID。
        // 最后用剩余高分框确认 tentative，避免新轨迹抢占老 ID。
        enum class Pass { High, Low, Confirm };
        auto match = [&](Pass pass, float gate) {
            std::vector<std::size_t> rows, cols;
            std::vector<Box> boxes;
            std::vector<const Candidate*> candidates;
            for (std::size_t i = 0; i < tracks_.size(); ++i) {
                // 延期保留的轨迹只能通过遮挡复核，不能用长期外推的框竞争普通匹配。
                if (t_ms - tracks_[i].last_seen_ms > config_.max_lost_ms) continue;
                const auto state = tracks_[i].state;
                if (used[i] || (pass == Pass::Confirm) != (state == State::Tentative)) continue;
                if (pass == Pass::Low && (gap || state != State::Active)) continue;
                rows.push_back(i);
                boxes.push_back(predicted[i]);
            }
            for (std::size_t j = 0; j < observations.size(); ++j) {
                if (owner[j] || (pass == Pass::Low) != (j >= high.size())) continue;
                cols.push_back(j);
                candidates.push_back(observations[j]);
            }
            for (auto [r, c] : associate(boxes, candidates, gate)) {
                used[rows[r]] = true;
                owner[cols[c]] = rows[r];
            }
        };
        observations.insert(observations.end(), low.begin(), low.end());
        owner.resize(observations.size());
        match(Pass::High, config_.min_iou);
        if (!low.empty()) match(Pass::Low, config_.low_iou);
        match(Pass::Confirm, config_.min_iou);
        if (recovery && !gap)
            recover_occlusions(tracks_, used, high, owner, t_ms, config_.max_lost_ms);
    } else {
        struct Edge { float overlap; std::size_t track, det; };
        std::vector<Edge> edges;
        for (std::size_t i = 0; i < tracks_.size(); ++i) {
            for (std::size_t j = 0; j < high.size(); ++j) {
                const float overlap = iou(tracks_[i].box, high[j]->xyxy);
                if (overlap >= config_.min_iou) edges.push_back({overlap, i, j});
            }
        }
        // tracks_ 按创建顺序，high 按 det_index。相同 IoU 按这两个键稳定决胜。
        std::stable_sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) {
            return a.overlap > b.overlap;
        });
        for (const auto& e : edges) {
            if (used[e.track] || owner[e.det]) continue;
            used[e.track] = true;
            owner[e.det] = e.track;
        }
    }

    // 分配最小空闲色位。按 id 取余会让仍在画面中的车和新车撞色。
    std::vector<bool> occupied;
    for (const auto& t : tracks_) {
        if (occupied.size() <= t.display_slot) occupied.resize(t.display_slot + 1);
        occupied[t.display_slot] = true;
    }
    std::size_t slot = 0;
    std::vector<Match> result;
    for (std::size_t j = 0; j < observations.size(); ++j) {
        const Candidate& c = *observations[j];
        if (j >= high.size() && !owner[j]) continue;
        if (!owner[j]) {
            while (slot < occupied.size() && occupied[slot]) ++slot;
            tracks_.push_back({next_id_++, c.xyxy, t_ms, 1, State::Tentative, {}, slot++});
            if (config_.byte) tracks_.back().motion.init(c.xyxy);
            remember(tracks_.back(), seq);
            result.push_back({c.det_index, std::nullopt, Stage::Created});
        } else {
            auto& t = tracks_[*owner[j]];
            if (config_.byte) t.motion.correct(c.xyxy);
            t.box = c.xyxy;
            t.last_seen_ms = t_ms;
            ++t.hits;
            t.state = State::Active;
            t.occluder = 0;
            remember(t, seq);
            result.push_back({c.det_index, t.id, j < high.size() ? Stage::High : Stage::Low});
        }
    }
    // 新增轨迹不参与本帧失配判定。未确认轨迹一旦失配就丢弃。
    for (std::size_t i = 0; i < used.size(); ++i)
        if (!used[i]) tracks_[i].state = State::Lost;
    tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(), [](const Track& t) {
        return t.state == State::Lost && t.hits == 1;
    }), tracks_.end());
    return result;
}

}  // namespace edgevision::tracking
