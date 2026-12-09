#ifndef EDGEVISION_GIMBAL_INTENT_HPP
#define EDGEVISION_GIMBAL_INTENT_HPP

// ============================================================================
//  gimbal_intent.hpp —— 云台意图路由的纯函数实现
//
//  为什么要把这段从主程序里抽出来：
//    这段关键词表在 2026-12-09 一天之内错了**五次**，每次都是
//    "按我写代码时想到的说法写，不是按用户真实说法写"：
//      ① 漏了"停止"          → 「停止舵机」答了一句运行状态
//      ② 漏了裸"追"          → 「追杯子」去调了 get_led_status
//      ③ "车"排在"卡车"前面   → 「追卡车」实际去追 car
//      ④ 没有"启动/开始"这组  → 「启动舵机」答了一句现状
//      ⑤ 没有 trap 表         → 「追认」被当成追踪指令，反问"要转向谁"
//    每错一次都要起模型跑 10 秒才验出来。抽成纯函数后，
//    test_class_route.cpp 可以在 0.1 秒内把整张表扫一遍。
//
//  核心教训（写在这里给下一个人看）：
//    · has_any 是**子串匹配**，不是整词匹配 —— 所有 bug 都长在这上面
//    · 关键词表是"开集对抗闭集"：用户说法无限，词表有限。所以：
//        ₁ 能用**结构**判的（疑问/否定/右侧宾语合法性）就别枚举
//        ₂ 每漏一次要**加一条用例**，不是加一个词
//    · 分支顺序本身就是逻辑，靠"看起来写了"不算数，必须跑一遍
// ============================================================================

#include <string>
#include <initializer_list>

namespace gimbal_intent {

// 子串匹配。整个 bug 家族都长在这个函数上 —— 用它的人必须记住它是子串。
inline bool has_any(const std::string& s, std::initializer_list<const char*> ks) {
    for (const char* k : ks)
        if (s.find(k) != std::string::npos) return true;
    return false;
}

// ---------------------------------------------------------------------------
//  trap 表：含"追"但**不是跟踪**的常见词
//
//  为什么需要它：裸"追"必须算云台话题（否则「追杯子」漏掉），
//  但「追认」「追问」「追剧」也含"追"。枚举 trap 词比枚举"所有合法说法"
//  便宜得多 —— 前者是封闭的（中文里"追+X"的非跟踪组合有限），
//  后者是开放的。
//
//  只放**二字组合**，而且必须是"追 + 非宾语字"。不枚举三字以上
//  （"追悼会"这种交给 LLM，硬编会变成新的漏词表）。
// ---------------------------------------------------------------------------
inline bool is_track_trap(const std::string& q) {
    return has_any(q, {
        "追认",   // ratify
        "追问",   // ask repeatedly
        "追剧",   // binge-watch
        "追星",   // chase celebrities
        "追债",   // debt collection
        "追尾",   // rear-end collision
        "追查",   // investigate
        "追悼",   // mourn
        "追加",   // append
        "追平",   // equalize (score)
        "追分",   // catch up in score
        "追更",   // follow serialized fiction
        "追番",   // follow anime
        "追忆",   // recollect
        "追求",   // pursue (abstract)
        "追风",   // name/idiom
        "追梦",   // chase dreams
        "追思",   // commemorate
    });
}

// 本轮是否属于"云台"话题。
//
// ★ 裸"追"也算：本项目里"追"只有云台会追（排除 trap 后无歧义）。
//   未来若有"车辆跟随"这类视觉功能，需要重新划界。
//
// ★★ "跟踪/追踪/跟随" 必须单列（2026-12-09 晚修）：
//   「开始跟踪」里既没有"追"字（是"跟踪"不是"追"），也没有"云台/舵机"，
//   于是 gimbal_topic=false → 掉进 LLM → 模型啰嗦一大段还带 Markdown。
//   用户说的明明是云台的核心动作，却因为用了个"跟"字被漏掉。
inline bool is_gimbal_topic(const std::string& q) {
    if (has_any(q, {"舵机", "云台", "伺服", "gimbal"})) return true;
    // 含"追"但命中 trap → 不算云台话题（「追认」不该反问"要转向谁"）
    if (q.find("追") != std::string::npos) return !is_track_trap(q);
    // "跟踪/追踪/跟随/跟住/跟着" —— 云台的核心动作词
    if (has_any(q, {"跟踪", "追踪", "跟随", "跟住", "跟着", "锁定", "盯住"})) return true;
    return false;
}

// 是不是在问（而不是在下指令）。
// 疑问句里的"追"不是祈使句的"追"。
inline bool is_question(const std::string& q) {
    return has_any(q, {"什么", "哪个", "哪一个", "哪类", "哪儿", "哪里", "吗",
                       "呢", "几", "是不是", "有没有", "在追", "追的",
                       "怎么样", "如何", "多少"});
}

inline bool wants_hold(const std::string& q) {
    if (is_question(q)) return false;
    return has_any(q, {"停住", "停下", "停止", "暂停", "冻结", "别动", "别追",
                       "不要追", "关掉", "关闭", "关了", "停止追踪", "停下追踪",
                       "别跟", "不追", "歇着", "停下追踪"});
}

inline bool wants_home(const std::string& q) {
    if (is_question(q)) return false;
    return has_any(q, {"回中", "归位", "回正", "复位", "回原位", "回启动"});
}

inline bool wants_action(const std::string& q) {
    if (is_question(q)) return false;
    if (is_track_trap(q)) return false;
    return has_any(q, {"追", "跟着", "跟住", "跟踪", "追踪", "跟随", "锁定", "盯住"});
}

// ---------------------------------------------------------------------------
//  ★ 2026-12-09 晚新增：状态切换动词（"启动/开始/继续/恢复/启用"）
//
//  踩的坑：用户说「启动舵机」，表里只有 wants_action/hold/home 三组，
//  全不匹配 → 掉进"状态汇报"分支 → 答了句"云台正在锁定人"。
//  用户说"启动"得到了"现状"，答非所问。
//
//  为什么单列一组而不是塞进 wants_action：
//    「追人」= 指认目标 + 进入追踪（**类别是必需信息**）
//    「启动」= 只切状态（**类别可以沿用设备当前值**）
//  这两件事的槽位要求不同，必须分开判，否则「启动舵机追踪」
//  会走"追某类"分支 → 找不到类名 → 反问"要转向谁"。
// ---------------------------------------------------------------------------
inline bool wants_start(const std::string& q) {
    if (is_question(q)) return false;
    return has_any(q, {"启动", "开启", "开始", "继续", "恢复", "启用",
                       "打开追踪", "开追踪", "跑起来", "工作起来"});
}

// 从原句里提取目标类别（COCO 类名）。空串 = 认不出来，调用方应反问。
//
// ★★ 顺序规则：**具体词必须排在宽泛词之前**。
//   has_any 是子串匹配，所以"车"会吃掉"卡车/公交车/自行车/摩托车"。
//   这条规则对任何 if-else 关键词链都成立。
inline std::string extract_class(const std::string& q) {
    if (has_any(q, {"人", "行人", "人员"}))                   return "person";
    // —— 具体车型优先（都含"车"字，必须排在 car 之前）——
    if (has_any(q, {"卡车", "货车"}))                         return "truck";
    if (has_any(q, {"公交", "大巴", "巴士"}))                 return "bus";
    if (has_any(q, {"自行车", "单车"}))                       return "bicycle";
    if (has_any(q, {"摩托"}))                                 return "motorcycle";
    // —— 然后才是宽泛的"车" ——
    if (has_any(q, {"车"}))                                   return "car";
    // —— 其他 ——
    if (has_any(q, {"手机"}))                                 return "cell phone";
    if (has_any(q, {"杯子", "水杯", "茶缸"}))                 return "cup";
    if (has_any(q, {"瓶子", "水瓶", "保温杯", "水壶"}))       return "bottle";
    if (has_any(q, {"椅子", "凳子"}))                         return "chair";
    if (has_any(q, {"狗"}))                                   return "dog";
    if (has_any(q, {"猫"}))                                   return "cat";
    // 英文类名：同样具体词在前
    if (has_any(q, {"person"}))                               return "person";
    if (has_any(q, {"truck"}))                                return "truck";
    if (has_any(q, {"bicycle"}))                              return "bicycle";
    if (has_any(q, {"motorcycle"}))                           return "motorcycle";
    if (has_any(q, {"bus"}))                                  return "bus";
    if (has_any(q, {"bottle"}))                               return "bottle";
    if (has_any(q, {"chair"}))                                return "chair";
    if (has_any(q, {"cup"}))                                  return "cup";
    if (has_any(q, {"car"}))                                  return "car";
    return "";
}

// 能力边界：用户用了 COCO 80 类之外的描述（职业/服饰/身份）。
//
// ★ 必须在 extract_class 的**空判断之前**调用，否则
//   「追外卖员」会先命中"人"字 → 悄悄降级成 person → 撒谎说做到了。
inline bool is_out_of_scope_desc(const std::string& q) {
    return has_any(q, {"外卖员", "快递", "保安", "工人", "司机", "医生", "警察",
                       "穿红", "穿蓝", "穿白", "穿黑", "戴帽", "背书包", "背包人",
                       "那个男", "那个女", "老人", "小孩", "小孩儿", "婴儿"});
}

// 中文类别名（给 TTS 念用，避免"正在追 cell phone"这种中英混说）
inline std::string class_zh(const std::string& c) {
    if (c == "person")     return "人";
    if (c == "car")        return "车";
    if (c == "truck")      return "卡车";
    if (c == "bus")        return "公交";
    if (c == "motorcycle") return "摩托车";
    if (c == "bicycle")    return "自行车";
    if (c == "cell phone") return "手机";
    if (c == "cup")        return "杯子";
    if (c == "bottle")     return "瓶子";
    if (c == "chair")      return "椅子";
    if (c == "dog")        return "狗";
    if (c == "cat")        return "猫";
    return c;
}

}  // namespace gimbal_intent

#endif  // EDGEVISION_GIMBAL_INTENT_HPP
