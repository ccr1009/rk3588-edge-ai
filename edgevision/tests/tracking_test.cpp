#include "tracking/tracker.hpp"
#include "tracking/associate.hpp"
#include <iostream>
#include <stdexcept>

using namespace edgevision::tracking;

// Release 也执行，不能用会被 NDEBUG 移除的 assert。
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

static Candidate car(std::size_t index, float x, float score = 0.8f) {
    return {index, {x, 0, x + 20, 10}, score};
}

static void test_byte() {
    Config config;
    config.byte = true;
    Tracker t(config);
    CHECK(t.update(0, 0, {car(0, 1, .12f)}).empty());
    CHECK(t.tracks().empty());
    CHECK(!t.update(1, 33, {car(0, 0)})[0].id);
    CHECK(t.update(2, 66, {car(0, 0, .2f)}).empty() && t.tracks().empty());
    t.reset(1);
    t.update(0, 0, {car(0, 0)});
    CHECK(t.update(1, 33, {car(0, 0, .25f)})[0].id == 1);
    auto m = t.update(2, 66, {car(3, 0, .1f), car(4, 100, .22f)});
    CHECK(m.size() == 1 && m[0].id == 1 && m[0].stage == Stage::Low && m[0].det_index == 3);
    m = t.update(3, 100, {car(3, 0, .2f), car(4, 1)});
    CHECK(m.size() == 1 && m[0].id == 1 && m[0].stage == Stage::High && m[0].det_index == 4);
    CHECK(t.update(4, 133, {car(0, 1, .099f)}).empty());
    CHECK(t.tracks()[0].state == State::Lost && t.tracks()[0].trail.size() == 4);
    CHECK(t.update(5, 166, {car(0, 1, .2f)}).empty()); // lost 禁止低分复活
    CHECK(t.update(6, 200, {car(0, 1)})[0].id == 1);
    CHECK(t.update(8, 266, {car(0, 1, .2f)}).empty()); // 帧号跳变
    CHECK(!t.update(9, 701, {car(0, 1)})[0].id);
    CHECK(t.tracks().size() == 1);
    CHECK(!t.update(0, 0, {car(0, 1)})[0].id && t.epoch() == 2);

    // 连续运动后漏两帧。旧位置与新观测没有交集，预测应找回同号，缺帧不写轨迹点。
    t.reset(3);
    for (int i = 0; i < 8; ++i) t.update(i, i*33, {car(0, i*7)});
    t.update(8, 264, {});
    t.update(9, 297, {});
    CHECK(t.tracks()[0].box.x1 == 49 && t.tracks()[0].trail.size() == 8);
    CHECK(t.update(10, 330, {car(0, 70)})[0].id == 1);
    CHECK(t.tracks()[0].trail.back().seq == 10);

    // 贪心先选 0→0 将损失另一辆车。全局分配应选 0→1、1→0。
    const auto a = car(0, 2), b = car(1, -6);
    std::vector<Box> boxes{car(0, 0).xyxy, car(1, 10).xyxy};
    const auto pairs = associate(boxes, {&a, &b}, .30f);
    CHECK(pairs.size() == 2);
    for (auto [r,c] : pairs) CHECK(r != c);
    CHECK(associate(boxes, {&a}, .9f).empty());
    CHECK(associate(boxes, {&a}, .3f).at(0).first == 0);
    CHECK(associate({boxes[0]}, {&a,&a}, .3f).at(0).second == 0);
    t.reset(4);
    t.update(0, 0, {car(0, 0), car(1, 10)});
    m = t.update(1, 33, {b, a});
    CHECK(m.size() == 2 && m[0].id == 2 && m[1].id == 1);
    bool invalid = false;
    config.low = config.high;
    try { Tracker bad(config); } catch (const std::invalid_argument&) { invalid = true; }
    CHECK(invalid);
}

// 边界夹具：前车向左驶过后车，目标先在左侧被遮住，后在右侧重新可见。
static void test_occlusion() {
    Config cfg;
    cfg.byte = true;
    auto front = [](float x) -> Candidate { return {0, {x, -5, x+50, 20}, .9f}; };
    auto hide = [&](Config conf) {
        Tracker t(conf);
        for (int i = 0; i < 6; ++i) t.update(i, i*100, {front(0), car(1, 0)});
        for (int i = 6; i <= 13; ++i) {
            const auto m = t.update(i, i*100, {front(5-i)});
            CHECK(m.size() == 1 && m[0].id == 1);
        }
        return t;
    };
    auto t = hide(cfg);
    CHECK(t.tracks().size() == 2 && t.tracks()[1].occluder == 1);
    const auto slot = t.tracks()[1].display_slot;
    CHECK(t.update(14, 1400, {front(-9), car(1, 21, .15f)}).size() == 1);
    CHECK(!t.update(15, 1500, {front(-10), car(1, 20)})[1].id);
    auto m = t.update(16, 1600, {front(-11), car(1, 19)});
    CHECK(m[1].id == 2 && m[1].stage == Stage::High && t.tracks().size() == 2);
    const auto& recovered = t.tracks()[1];
    CHECK(recovered.display_slot == slot && recovered.occluder == 0);
    CHECK(recovered.trail.size() == 7 && recovered.trail[5].seq == 5 && recovered.trail[6].seq == 16);
    CHECK(t.update(17, 1700, {front(-12), car(1, 18)})[1].id == 2);

    // 同侧、时间超限、前车丢失、帧序中断、两个候选竞争或主动禁用，均不得续回旧 ID。
    for (int scenario = 0; scenario < 6; ++scenario) {
        cfg.occlusion_ms = scenario == 5 ? 0 : 1500;
        auto other = hide(cfg);
        int seq = scenario == 3 ? 15 : 14;
        int ms = scenario == 1 ? 2000 : 1400;
        for (int j = 0; j < 2; ++j) {
            std::vector<Candidate> boxes{car(1, scenario == 0 ? -9 : 21)};
            if (scenario != 2) boxes.push_back(front(-9));
            if (scenario == 4) boxes.push_back(car(2, 20));
            auto matches = other.update(seq+j, ms+j*100, boxes);
            CHECK(matches.size() == boxes.size());
            for (const auto& match : matches) {
                if (match.det_index != 0) CHECK(j ? match.id && *match.id > 2 : !match.id);
            }
        }
    }
}

int main() {
    test_occlusion();
    test_byte();
    Tracker t;
    CHECK(t.update(0, 0, {}).empty());
    CHECK(t.update(1, 33, {car(4, 0, 0.249f)}).empty());
    CHECK(t.tracks().empty());

    auto m = t.update(2, 66, {car(7, 0, 0.25f), car(9, 100)});
    CHECK(m.size() == 2 && !m[0].id && m[0].stage == Stage::Created && !m[1].id);
    m = t.update(3, 100, {car(9, 1), car(7, 101)});
    CHECK(m[0].det_index == 7 && m[0].id == 2 && m[1].det_index == 9 && m[1].id == 1);
    CHECK(m[0].stage == Stage::High && t.tracks()[0].state == State::Active);
    const auto slot = t.tracks()[0].display_slot;
    CHECK(slot != t.tracks()[1].display_slot);

    CHECK(t.update(4, 133, {}).empty() && t.tracks()[0].state == State::Lost);
    m = t.update(5, 600, {car(5, 2), car(2, 2)});
    CHECK(m.size() == 2 && m[0].det_index == 2 && m[0].id == 1 && !m[1].id);
    CHECK(t.tracks()[0].display_slot == slot && t.tracks().back().display_slot != slot);
    const auto& trail = t.tracks()[0].trail;
    CHECK(trail.size() == 3 && trail[1].seq == 3 && trail[2].seq == 5);
    CHECK(trail.back().x == 12 && trail.back().y == 10);
    m = t.update(6, 1101, {car(2, 2)});
    CHECK(t.tracks().size() == 1 && !m[0].id);  // 超过 500ms，不能复用旧 ID
    CHECK(t.tracks()[0].display_slot == slot);  // 过期后可回收颜色
    t.update(7, 1134, {});
    CHECK(t.tracks().empty());

    t.reset(8);
    for (int i = 0; i < 30; ++i) t.update(i, i * 33, {car(0, 10)});
    CHECK(t.tracks()[0].trail.size() == 24 && t.tracks()[0].hits == 30);
    CHECK(t.tracks()[0].id == 1 && t.epoch() == 8);
    CHECK(!t.update(0, 0, {car(0, 10)})[0].id && t.epoch() == 9);
    CHECK(!t.update(2, 66, {car(0, 10)})[0].id);  // 非连续两帧
    CHECK(!t.update(3, 10, {car(0, 10)})[0].id && t.epoch() == 10);
    bool rejected = false;
    try { t.update(4, 43, {car(1, 0), car(1, 20)}); }
    catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected && t.tracks().size() == 1);
    CHECK(t.update(4, 43, {car(0, 10)})[0].id == 1);
    t.reset(11);
    CHECK(t.epoch() == 11 && t.tracks().empty());
    std::cout << "tracking_test OK\n";
}
