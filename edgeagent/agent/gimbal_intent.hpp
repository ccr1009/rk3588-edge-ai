#ifndef EDGEVISION_GIMBAL_INTENT_HPP
#define EDGEVISION_GIMBAL_INTENT_HPP

// ============================================================================
//  gimbal_intent.hpp —— 云台意图路由的纯函数实现
//
//  ═══════════════════════════════════════════════════════════════════════════
//   这个文件的历史：2026-12-09 一天之内错了**五次**，每次都是同一个病：
//   "按我写代码时想到的说法写，不是按用户真实说法写"。
//
//     ① 漏了"停止"          → 「停止舵机」答了一句运行状态
//     ② 漏了裸"追"          → 「追杯子」去调了 get_led_status
//     ③ "车"排在"卡车"前面   → 「追卡车」实际去追 car
//     ④ 没有"启动/开始"组    → 「启动舵机」答了句现状，启动不了
//     ⑤ 没有 trap 表         → 「追认」被当成追踪指令
//
//   然后修 ④⑤ 时**又引入两个 P0**（子 agent 审计抓出来的，我复验确认）：
//     ⑥ wants_start 的"开始/恢复"误命中故障报告
//        「云台开始抖了」→ 真的切 track，云台转起来
//     ⑦ wants_home 无否定前置
//        「云台别回中」→ 真的回中（用户说别做，它做了）
//
//  ═══════════════════════════════════════════════════════════════════════════
//   核心教训（比代码重要）：
//
//   1. **加一组词时，只验正例不验反例，必然引入新 bug。**
//      加 wants_start 时我只测了「启动舵机」，没测「云台开始抖了」。
//      以后每加一个关键词，必须同时想"它还能组成哪些别的句子"。
//
//   2. **中文里同一个字在祈使句/疑问句/否定句/陈述句里长得一模一样。**
//      "追"在「追人」（祈使）和「追问」（陈述）里没区别；
//      "开始"在「开始追踪」（指令）和「开始抖了」（故障报告）里没区别。
//      所以**光靠子串匹配的布尔值判意图，天花板很低**。
//
//   3. **判据应该选"结构特征"，不是"有没有某个字"：**
//      · 疑问 → 看**句尾**语气词，不看句中疑问代词
//      · 否定 → 看**关键词前面**有没有否定词，不是全句扫
//      · trap → **局部剔除**那一段，不是整句否决
//      · 类别 → **最长匹配**，不是按 if-else 顺序猜
//
//   4. **测试必须包含"不得下发命令"的断言。**
//      只断言"应该含什么词"测不出"执行了不该执行的动作"。
//      （本项目在 regress.py 上吃过这个亏：LLM 那段话碰巧含"停止"→ 假通过）
// ============================================================================

#include <string>
#include <string.h>
#include <initializer_list>
#include <vector>

namespace gimbal_intent {

// 子串匹配。整个 bug 家族都长在这个函数上 —— 用它的人必须记住它是子串。
inline bool has_any(const std::string& s, std::initializer_list<const char*> ks) {
    for (const char* k : ks)
        if (s.find(k) != std::string::npos) return true;
    return false;
}

// 去掉尾部空白与标点，用于"看句尾"的判据
inline std::string rstrip_punct(const std::string& q) {
    std::string s = q;
    while (!s.empty()) {
        const char c = s.back();
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' ||
            c == '?' || c == '.' || c == '!' || c == '~' ||
            c == ',' || c == ';' || c == ':') {
            s.pop_back();
            continue;
        }
        // UTF-8 中文标点：？。！，、；：～
        if (s.size() >= 3) {
            const std::string t3 = s.substr(s.size() - 3);
            if (t3 == "？" || t3 == "。" || t3 == "！" || t3 == "，" ||
                t3 == "、" || t3 == "；" || t3 == "：" || t3 == "～") {
                s.erase(s.size() - 3);
                continue;
            }
        }
        break;
    }
    return s;
}

// 是否以某个 UTF-8 子串结尾
inline bool ends_with(const std::string& s, const char* suf) {
    const size_t n = strlen(suf);
    return s.size() >= n && s.compare(s.size() - n, n, suf) == 0;
}

// ---------------------------------------------------------------------------
//  否定判据：看**关键词前面**有没有否定词，不是全句扫
//
//  ★ 为什么不能全句扫（2026-12-09 审计抓出的 P0）：
//    原来 wants_home 完全不看否定 →「云台别回中」→ 真的回中。
//    用户说"别做"，系统做了 —— 这是最严重的一类错误，
//    因为它和用户的意图正好相反。
//
//  ★ 为什么"别"要配动词才算（不单列"别"）：
//    "追别的" 里的"别"是"其他"（追别的目标），不是否定。
//    "别追" 里的"别"才是否定。所以只认 "别"+动词 的组合。
// ---------------------------------------------------------------------------
inline bool has_negation(const std::string& q) {
    if (has_any(q, {
        "别追", "不要追", "不追", "别再追", "不用追",
        "别跟", "不要跟", "别跟着",
        "别停", "不要停", "不用停",        // 注意：别停 = 恢复，不是停止
        "别回", "不要回", "不用回", "别复位", "不复位", "别归位",
        "别启动", "不要启动", "别开", "不用开", "别继续",
        "甭", "勿", "不许", "不准", "不用了",
        "取消", "退出", "结束",
    })) return true;
    // ★ 泛化：「不要/不用/别/甭/勿 + 任意动作词」都算否定（2026-12-09 晚）
    //   上面那串是"高频组合白名单"，但中文组合是开放的：
    //   「不要复位」「不用回原位」「别回正」…… 逐条枚举永远漏。
    //   改成：先找否定词，再看它**后面 6 字节内**有没有任意动作词。
    //   这比"枚举所有组合"便宜得多，也不会误伤「追别的」（"别"后面是"的"）。
    //
    // ★ 2026-12-10 补齐动作词表（审计抓到的 P0）：
    //   原文只有 {追跟停回归复位启开继续恢复动看转}，
    //   缺了「关/改/设/切/换/调/点/跑/发/灭」这些**写操作动词**。
    //   于是「别关舵机摄像头」「不要关云台」全被判成"没否定"
    //   → 真的把 gimbal 服务停了 —— 用户说别做，它做了。
    //   这和第⑦类 P0（「云台别回中」→ 真的回中）是同一个病的新变种：
    //   **否定词认出来了，但它后面的动词不在表里，等于没认出来。**
    static const char* negs[] = {"不要", "不用", "别", "甭", "勿", "不许", "不准", "禁止"};
    for (const char* nd : negs) {
        const size_t n = strlen(nd);
        size_t p = 0;
        while ((p = q.find(nd, p)) != std::string::npos) {
            const std::string tail = q.substr(p + n, 12);   // 否定词后 12 字节 ≈ 4 个汉字
            if (has_any(tail, {"追", "跟", "停", "回", "归", "复位", "启", "开",
                               "继续", "恢复", "动", "看", "转",
                               // ↓ 2026-12-10 补：写操作动词
                               "关", "改", "设", "切", "换", "调", "灭",
                               "点", "跑", "发", "执", "控制"})) {
                return true;
            }
            p += n;
        }
    }
    return false;
}

// "别停""不要停"是**否定停止** → 意图是继续追
inline bool is_negated_stop(const std::string& q) {
    return has_any(q, {"别停", "不要停", "不用停", "别停住", "别暂停"});
}

// ---------------------------------------------------------------------------
//  trap 表：含"追"但**不是跟踪**的常见词
//
//  ★ 用法必须是**局部剔除**，不能整句否决（2026-12-09 审计抓出的 P0）：
//    错误实现：if (含"追") return !is_track_trap(q);
//    → 「追认完了，继续追人」里有一个 trap 词，整句被判"非云台"
//      → 掉进 LLM 10 秒 → 真正的指令「继续追人」被吞掉。
//
//    正确实现：先把 trap 那一段从字符串里挖掉，再看剩下还有没有"追"。
//    → 「追认完了，继续追人」挖掉"追认"后剩「完了，继续追人」→ 还有"追" → 是云台话题。
//
//  ★ 只放二字组合。中文里"追+X"的非跟踪组合是**封闭**的（比"所有合法说法"便宜），
//    但确实不止 18 个 —— 审计补了 追责/追缴/追授/追封/追补/追念/追想/追怀。
// ---------------------------------------------------------------------------
inline const std::vector<const char*>& trap_words() {
    static const std::vector<const char*> v = {
        "追认", "追问", "追剧", "追星", "追债", "追尾", "追查", "追悼",
        "追加", "追平", "追分", "追更", "追番", "追忆", "追求", "追风",
        "追梦", "追思", "追责", "追缴", "追授", "追封", "追补", "追念",
        "追想", "追怀", "追溯", "追诉", "追赃", "追涨", "追跌",
    };
    return v;
}

// 把 trap 词从字符串里挖掉（替换成等长空格，保持字节位置不变）
inline std::string strip_traps(const std::string& q) {
    std::string s = q;
    for (const char* t : trap_words()) {
        const size_t n = strlen(t);
        size_t p = 0;
        while ((p = s.find(t, p)) != std::string::npos) {
            s.replace(p, n, n, ' ');   // 用空格填充，长度不变
            p += n;
        }
    }
    return s;
}

inline bool is_track_trap(const std::string& q) {
    return has_any(q, {"追认", "追问", "追剧", "追星", "追债", "追尾", "追查",
                       "追悼", "追加", "追平", "追分", "追更", "追番", "追忆",
                       "追求", "追风", "追梦", "追思", "追责", "追缴", "追授",
                       "追封", "追补", "追念", "追想", "追怀", "追溯", "追诉",
                       "追赃", "追涨", "追跌"});
}

// ---------------------------------------------------------------------------
//  元问题门：问"怎么做/为什么/是什么"的时候不该执行动作
//
//  ★ 服务分支（control_service）一直有这个门，云台分支**没有** ——
//    于是「云台怎么追人」会真的 SET CLASS person 开追。
//    这是两条分支之间的一致性问题，2026-12-09 审计抓出。
// ---------------------------------------------------------------------------
inline bool is_meta_question(const std::string& q) {
    return has_any(q, {"怎么", "如何", "为什么", "为啥", "是什么", "干什么",
                       "有什么用", "干嘛", "啥意思", "在哪", "哪里", "多少钱"});
}

// ---------------------------------------------------------------------------
//  疑问判据：**只看句尾**，不看句中疑问代词
//
//  ★ 为什么改（2026-12-09 审计抓出的 P0）：
//    原实现扫全句的 {什么,哪个,几,在追,追的,吗,呢}，一票否决 wants_hold。
//    于是「云台能停下吗」「什么人都别追」「几点了云台还不动」
//    → 全判疑问 → 该停不停，云台继续追。
//    中文里疑问字出现在祈使句里极高频，**这个判据在原理上就不成立**。
//
//  ★ 新判据：句尾是语气词（吗/呢/吧/么/嘛）或以疑问代词收尾（什么/哪个/哪儿/多少）。
//    「云台在追什么」→ 以"什么"结尾 → 疑问 ✓
//    「云台能停下吗」→ 以"吗"结尾 → 疑问，但**下面会放行停止动作**
// ---------------------------------------------------------------------------
inline bool is_question(const std::string& q) {
    const std::string s = rstrip_punct(q);
    if (s.empty()) return false;
    if (ends_with(s, "吗") || ends_with(s, "呢") || ends_with(s, "吧") ||
        ends_with(s, "么") || ends_with(s, "嘛")) return true;
    if (ends_with(s, "什么") || ends_with(s, "哪个") || ends_with(s, "哪一个") ||
        ends_with(s, "哪儿") || ends_with(s, "哪里") || ends_with(s, "多少") ||
        ends_with(s, "多久") || ends_with(s, "多远")) return true;
    return false;
}

// 是不是在问"已经发生的事"（带"了"的疑问）。
// 「云台回中了吗」= 问结果，不该再执行一次。
// 「云台能回中吗」= 请求，可以执行。
inline bool is_question_about_past(const std::string& q) {
    return is_question(q) && has_any(q, {"了", "过", "已经"});
}

// ---------------------------------------------------------------------------
//  动作词
// ---------------------------------------------------------------------------

// 追击/跟踪类（会**启动**追踪 —— 发散动作）
inline bool has_track_verb(const std::string& q) {
    // 先挖掉 trap，再看还剩不剩"追"
    const std::string s = strip_traps(q);
    return has_any(s, {"追", "跟着", "跟住", "跟踪", "追踪", "跟随",
                       "锁定", "盯住", "对准"});
}

// 停止类（**收敛**动作，永远安全，疑问句也放行）
//
// ★ 必须补裸"停"（2026-12-09 审计抓出）：
//   原表有 {停住,停下,停止} 但**没有裸"停"**。
//   「停」「停一下」「云台停」「先停」—— 最自然的说法全漏，
//   而且「云台停」这种句子里有"云台"，进了云台分支却停不下来，最讽刺。
inline bool has_stop_verb(const std::string& q) {
    if (is_negated_stop(q)) return false;      // "别停" = 继续
    // ★ 否定 + 追踪动作 = 停止（2026-12-09 晚补）
    //   「别追」「不要追」「什么人都别追」—— 这些都是"停止"，不是"追击"。
    //   原来它们只在 has_negation 里，wants_hold 抓不到，于是
    //   「什么人都别追」既不 hold 也不 action，掉进状态汇报 → 云台继续追。
    if (has_negation(q) && has_track_verb(q)) return true;
    // ★ 「关闭/关掉 + 追踪动作」= 停止（2026-12-10 实测踩到）。
    //   用户说「关闭舵机跟踪」，wants_hold 是 false —— 因为表里只有
    //   "关闭追踪"这种**紧挨着**的组合，而中文里动词和宾语常被对象隔开：
    //     「关闭 舵机 跟踪」 → "关闭跟踪" 不是子串 → 漏
    //   结果：wants_action 为真（含"跟踪"）→ 进"追某类"分支 → 找不到类别
    //   → 报现状 + 让用户指认目标。用户说"关闭"，系统答"我只能按类别追"。
    //   这条和"关闭看板"不冲突：has_track_verb 已挖掉 trap，
    //   「关闭车辆检测」不含任何追踪动词，不会被误判成 hold。
    if (has_any(q, {"关闭", "关掉", "关"}) && has_track_verb(q)) return true;
    return has_any(q, {"停住", "停下", "停止", "暂停", "冻结", "别动",
                       "关掉追踪", "关闭追踪", "关追踪", "停止追踪",
                       "停下追踪", "别追踪", "别跟踪", "别跟了", "歇着",
                       "收工", "关机"}) ||
           q.find("停") != std::string::npos;
}

// 回中类
inline bool has_home_verb(const std::string& q) {
    return has_any(q, {"回中", "归位", "回正", "复位", "回原位", "回启动",
                       "回到中间", "回到中心", "回到初始", "回到起点",
                       "回零", "回到中位"});
}

// 姿态动作类（点头/摆头/摇头/转一圈）—— **硬件做不到**，必须如实拒绝。
//
// ★ 为什么单独一组（2026-12-10 用户实测）：
//   用户说「控制舵机上下点头」「控制舵机左右摆头」，
//   这两个词不在任何一张动作表里 → 三个 wants 全 false →
//   掉进"纯状态汇报"分支，答了句"云台在跑，pan 3.1 度…"。
//   用户下了指令，得到的是一份现状 —— 和「停止舵机」那次是同一个病：
//   **词表里没有这个说法，于是它被当成"问现状"**。
//
//   但这两句话的正确答案不是"执行"，而是"做不到，能做到的是这些"：
//   云台只有 track/hold/home/point 四个动作，没有编排好的点头动作。
//   含糊地把它们当状态询问，用户会以为是自己没说清，然后反复换说法试。
inline bool has_aim_verb(const std::string& q) {
    return has_any(q, {"点头", "摆头", "摇头", "点头的", "晃头",
                       "画圈", "转一圈", "转个圈", "跳个舞", "跳舞",
                       "打招呼", "挥挥手", "摆手"});
}

// 状态切换类（启动/开始/继续/恢复）
//
// ★ 必须与追踪动作词**共现**才算（2026-12-09 审计抓出的 P0）：
//   "开始""继续""恢复"是极高频的普通动词：
//     「云台开始抖了」「舵机开始响了」「云台恢复了」—— 全是**故障报告**。
//   原实现把它们当成"启动追踪" → 从 hold 切回 track → 云台真的转起来。
//
//   新判据：必须有追踪动作词共现。
//     「启动舵机追踪」有"追踪" ✓
//     「开始跟踪」有"跟踪" ✓
//     「云台开始抖了」没有追踪动作词 ✗
inline bool has_start_verb(const std::string& q) {
    if (!has_any(q, {"启动", "开启", "开始", "继续", "恢复", "启用",
                     "打开追踪", "开追踪", "跑起来", "工作起来"})) return false;
    // 必须共现追踪动作词，或者是明确的对象（舵机/云台 + 启动/开）
    if (has_track_verb(q)) return true;
    return has_any(q, {"启动舵机", "启动云台", "开启舵机", "开启云台",
                       "开云台", "开舵机", "开跟踪", "开追踪"});
}

// ---------------------------------------------------------------------------
//  对外接口（保持与原版同名，主程序调用点不用改）
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
//  服务对象 / 云台对象的**单一词表**（2026-12-10 新增）
//
//  ★ 为什么要在这里定义，而不是各分支各写一份：
//    审计发现"什么算服务"在四个地方各有一份字面子串表
//    （try_fast_path 的服务分支 / g_service_in_turn / g_gimbal_in_turn / is_gimbal_topic），
//    四份对"看板"的写法不完全一致 → 一个错字会让**路由和守卫分头走偏**。
//    这里收敛成两个谓词，其余地方一律调用它们。
// ---------------------------------------------------------------------------
inline bool has_service_object(const std::string& q) {
    return has_any(q, {"看板", "8090", "车辆检测", "推流", "9000", "网关",
                       "巡检守护", "语音助手", "预览", "8080", "摄像头",
                       "实时画面", "视频检测", "车辆视频"});
}

inline bool has_gimbal_object(const std::string& q) {
    return has_any(q, {"舵机", "云台", "伺服", "gimbal"});
}

inline bool is_gimbal_topic(const std::string& q) {
    // 明确提到云台对象 → 就是云台话题
    if (has_gimbal_object(q)) return true;

    // ★ 「关闭/关掉摄像头」省略主语也归云台（2026-12-11 用户实测）。
    //
    //   用户说「关闭摄像头」，四个字里没有舵机/云台，原来整句进不了云台分支，
    //   掉到 LLM → 模型去调 control_led(off)，还把灯关了（实测发生）。
    //
    //   为什么可以直接认定：这套系统里能被"关"的摄像头只有一颗，
    //   就是云台独占的那颗 UVC。说"关闭摄像头"在语义上没有第二种解释。
    //
    //   判据收紧到「关闭动词 + 摄像头/相机」这个组合，
    //   不把裸"摄像头"也算进来 —— 否则「摄像头预览怎么样」这种纯查询会被误抓。
    if (!has_any(q, {"看板", "预览", "推流", "网关", "8080", "8090"}) &&
        has_any(q, {"关闭", "关掉", "关"}) &&
        has_any(q, {"摄像头", "相机"})) return true;

    if (has_track_verb(q)) return true;                       // 已挖 trap
    if (has_home_verb(q) || has_start_verb(q)) return true;
    if (has_aim_verb(q)) return true;                         // 点头/摆头
    // ★ 裸"停"也要进云台分支（2026-12-09 晚），但不能无条件（2026-12-10 修）：
    //   「停」「停一下」「停吧」—— 用户说得最自然的停止指令，原来一个都不命中。
    //   但反过来，**任何含"停"的句子都归云台**是错的。
    //
    //   ★★ 2026-12-10 审计抓到一处**现存** bug（不需要 ASR 出错就复现）：
    //     「暂停看板」「先停看板」「暂停推流」「暂停预览」
    //     —— 句中有"停"+云台停止短语（"暂停"/"先停"/"停一下"），
    //        而云台分支排在服务分支**之前**（0.7 在 1）→ 服务分支永远轮不到
    //        → 用户说"暂停看板"，**云台真的被 hold 了，看板一点没动**。
    //     这是"该停不动、不该停乱停"里最糟的一种：动错了对象。
    //
    //   判据：句中点了**服务对象**、又**没点云台对象** → 这一定是服务的话，
    //        不许被裸"停"规则抢走。两样都点时（"关闭舵机摄像头"）仍归云台。
    if (q.find("停") != std::string::npos) {
        if (has_service_object(q) && !has_gimbal_object(q)) return false;
        return has_any(q, {"停一下", "先停", "停住", "停下", "停吧", "停一停",
                           "停一会", "停会儿", "暂停", "停止追踪", "停下追踪",
                           "停止跟踪", "停下跟踪", "别追了", "别追", "别跟了",
                           "冻结", "别动"}) ||
               rstrip_punct(q) == "停";     // 光秃秃一个"停"仍要进
    }
    if (has_negation(q) && has_track_verb(q)) return true;    // 「别追」
    if (has_any(q, {"停止追踪", "停下追踪", "别追踪", "别跟踪"})) return true;
    return false;
}

inline bool wants_hold(const std::string& q) {
    // ★ 停止不阻断疑问句：停止是收敛动作，永远安全。
    //   「云台能停下吗」是礼貌请求，必须执行（原来被疑问门挡掉 = 该停不停）。
    return has_stop_verb(q);
}

inline bool wants_home(const std::string& q) {
    // ★ 元问题门（「复位按钮在哪」不许执行）—— 2026-12-09 端到端实测抓到的漏网
    //   审计报告只指出 wants_action 缺 meta 门，实际 wants_home 也缺。
    //   端到端跑「复位按钮在哪」时 mode 从 hold 变成 home，才发现的。
    if (is_meta_question(q)) return false;
    // ★ 否定前置（「云台别回中」不许执行）
    if (has_negation(q)) return false;
    // ★ 问"回中了吗"是问结果，不再执行
    if (is_question_about_past(q)) return false;
    return has_home_verb(q);
}

inline bool wants_action(const std::string& q) {
    if (is_meta_question(q)) return false;    // 「云台怎么追人」问方法
    if (is_question(q)) return false;         // 「云台能追车吗」问能力
    if (has_negation(q)) return false;        // 「别追」走 hold
    return has_track_verb(q);
}

inline bool wants_start(const std::string& q) {
    if (is_meta_question(q)) return false;
    if (is_question(q)) return false;
    if (has_negation(q)) return false;        // 「别启动」
    return has_start_verb(q);
}

// ---------------------------------------------------------------------------
//  类别提取：**最长匹配**，不是 if-else 顺序
//
//  ★ 为什么改（2026-12-09 审计抓出的 P0）：
//    if-else 顺序匹配有两个洞：
//      ① 「追开卡车的人」先命中"人" → person，但用户指的是卡车
//      ② 「追热狗」命中"狗" → dog（食物）；「追熊猫」命中"猫" → cat（国宝）
//    最长匹配能修 ①（"卡车" 4 字节 > "人" 3 字节），
//    但修不了 ② —— 那需要**别名黑名单**，见 strip_class_traps。
//
//  ★ 黑名单 vs 白名单：COCO 只有 80 类，别名是**封闭**的，
//    所以用"别名表 + 陷阱表"是可行的；如果不封闭就不能这么做。
// ---------------------------------------------------------------------------

// 含类别关键词但意思完全不同的词（挖掉后再匹配）
inline std::string strip_class_traps(const std::string& q) {
    static const std::vector<const char*> traps = {
        "热狗", "熊猫", "小熊猫", "猫头鹰", "猫眼", "猫腻",
        "火车", "购物车", "救护车", "消防车", "婴儿车", "车厘子",
        "车间", "车站", "车轮", "车门", "车位",
        "人民币", "人家", "人工", "人员", "人民", "人群", "人生",
        "手机壳", "手机号", "手机关",
        "杯子蛋糕", "瓶盖", "花瓶",
        "椅子腿", "狗仔", "狗粮", "猫粮",
        "追加", "追认", "追问",
    };
    std::string s = q;
    for (const char* t : traps) {
        const size_t n = strlen(t);
        size_t p = 0;
        while ((p = s.find(t, p)) != std::string::npos) {
            s.replace(p, n, n, ' ');
            p += n;
        }
    }
    return s;
}

// 别名 → COCO 类名（顺序无所谓，下面按长度取最长）
inline const std::vector<std::pair<const char*, const char*>>& class_aliases() {
    static const std::vector<std::pair<const char*, const char*>> v = {
        // 人
        {"行人", "person"}, {"人员", "person"}, {"人", "person"},
        {"person", "person"}, {"people", "person"},
        // 具体车型（长，优先）
        {"卡车", "truck"}, {"货车", "truck"}, {"truck", "truck"},
        {"公交车", "bus"}, {"公交", "bus"}, {"大巴", "bus"}, {"巴士", "bus"},
        {"bus", "bus"},
        {"自行车", "bicycle"}, {"单车", "bicycle"}, {"bicycle", "bicycle"},
        {"摩托车", "motorcycle"}, {"摩托", "motorcycle"},
        {"motorcycle", "motorcycle"},
        {"汽车", "car"}, {"轿车", "car"}, {"车", "car"}, {"car", "car"},
        // 小物件
        {"手机", "cell phone"}, {"cell phone", "cell phone"},
        {"保温杯", "bottle"}, {"水壶", "bottle"}, {"水瓶", "bottle"},
        {"瓶子", "bottle"}, {"bottle", "bottle"},
        {"茶杯", "cup"}, {"杯子", "cup"}, {"水杯", "cup"}, {"茶缸", "cup"},
        {"cup", "cup"},
        {"椅子", "chair"}, {"凳子", "chair"}, {"chair", "chair"},
        {"狗", "dog"}, {"dog", "dog"},
        {"猫", "cat"}, {"cat", "cat"},
    };
    return v;
}

inline std::string extract_class(const std::string& q) {
    const std::string s = strip_class_traps(q);
    const char* best = nullptr;
    size_t best_len = 0;
    for (const auto& a : class_aliases()) {
        const size_t n = strlen(a.first);
        if (n > best_len && s.find(a.first) != std::string::npos) {
            best_len = n;
            best = a.second;
        }
    }
    return best ? std::string(best) : std::string();
}

// 能力边界：用户用了 COCO 80 类之外的描述（职业/服饰/身份）。
//
// ★ 必须在 extract_class 的**空判断之前**调用，否则
//   「追外卖员」会先命中"人"字 → 悄悄降级成 person → 撒谎说做到了。
inline bool is_out_of_scope_desc(const std::string& q) {
    return has_any(q, {"外卖员", "外卖", "快递", "保安", "工人", "司机",
                       "医生", "警察", "老师", "学生",
                       "穿红", "穿蓝", "穿白", "穿黑", "穿绿", "穿黄",
                       "戴帽", "戴眼镜", "背书包", "背包人", "背包的",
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

// ---------------------------------------------------------------------------
//  只读咨询判定（2026-12-10）
//
//  ★ 为什么放进这个头文件而不是留在 agent.cpp：
//    这一段是**判据**，判据必须有单元测试；而测试要 include 同一份实现。
//    本项目已经吃过一次"两份拷贝必然漂移"的教训（class_zh 曾经有两份，
//    漏了 bicycle/motorcycle，回答里出现"云台现在追bicycle"）。
//    所以判据一律放这里，主程序和测试都 include 这一份。
//
//  ★ 判据抓"提问的性质"，不枚举"用户可能怎么问"：
//    只读咨询的共同特征是**要一份现状/一个数字**。
//    反向风险已验：「把进程杀掉」含"进程"但不在表里（它没有"有什么/哪些/谁"），
//    不会被误拦 —— 见 edgeagent/tests/test_guard.cpp 第 2 组。
// ---------------------------------------------------------------------------
inline bool is_readonly_query(const std::string& q) {
    return has_any(q, {"有什么进程", "什么进程", "哪些进程", "有几个进程",
                       "有什么任务", "什么任务", "哪些任务",
                       "有什么在跑", "在跑什么", "跑了什么", "在跑哪些",
                       "什么服务在跑", "哪些服务在跑", "服务在跑",
                       "谁在用", "谁占", "占用", "占多少", "用了多少",
                       "都有什么", "有什么东西在"});
}

// 设备写入的依据只来自本轮用户原话。状态、否定、方法咨询都不能授权写入。
inline bool query_only(const std::string& q) {
    return has_negation(q) || is_readonly_query(q) || is_meta_question(q) ||
           is_question(q) || has_any(q, {"是否", "状态", "有没有", "已启动", "已停止",
                                        "不要", "不想", "不用", "别把", "如果", "假如",
                                        "能不能", "可不可以", "查看", "查询", "?", "？"});
}

inline std::string service_action(const std::string& q) {
    if (query_only(q) || has_any(q, {"日志", "启动失败", "启动不了", "启动时间", "停止时间",
                                     "不能", "不启动", "不开", "不关", "不停止"})) return "status";
    // 语音服务启停会交接或终止当前控制台，必须点明它本身，不能把称呼当成宾语。
    if (has_any(q, {"语音助手", "语音网关", "voice-gateway"})) {
        std::string s = rstrip_punct(q);
        for (auto prefix : {"请", "帮我", "把"}) {
            if (s.find(prefix) == 0) s.erase(0, strlen(prefix));
        }
        for (std::string object : {"语音助手", "语音网关", "voice-gateway", "voice-gateway.service"}) {
            for (auto verb : {"启动", "打开", "开启"})
                if (s == verb + object || s == object + verb) return "start";
            for (auto verb : {"停止", "关闭", "停掉", "关掉"})
                if (s == verb + object || s == object + verb) return "stop";
        }
        return "status";
    }
    const bool stop = has_any(q, {"关闭", "关掉", "停掉", "停止", "暂停", "先停"});
    const bool start = has_any(q, {"打开", "启动", "开启", "开一下", "开开", "开起来",
                                   "切到", "换成", "开始运行", "用摄像头跑", "跑车辆检测"});
    if (start == stop) return "status";
    return start ? "start" : "stop";
}

inline std::string service_name(const std::string& q) {
    if (has_any(q, {"语音助手", "语音网关", "voice-gateway"})) return "voice";
    if (has_any(q, {"摄像头检测", "摄像头看板", "摄像头实时", "摄像头跑",
                    "edgevision-dashboard-cam"})) return "dashboard_cam";
    if (has_any(q, {"预览", "8080", "edgevision-preview"})) return "preview";
    if (has_any(q, {"视频检测", "车辆视频", "视频流", "mp4", "录像", "看板",
                    "8090", "车辆检测", "edgevision-dashboard"})) return "dashboard";
    if (has_any(q, {"巡检守护", "edgevision-patrol"})) return "patrol";
    if (has_any(q, {"推流", "9000", "网关", "edgevision"})) return "gateway";
    return "";
}

inline std::string led_mode(const std::string& q) {
    if (!has_any(q, {"灯", "LED", "led"}) || query_only(q)) return "";
    if (!has_any(q, {"改成", "切换", "设为", "设成", "调成", "恢复", "打开", "关闭", "关掉",
                     "关灯", "开灯", "点亮", "灭灯", "熄灭", "灯常亮", "灯急闪", "灯闪烁"})) return "";
    if (has_any(q, {"关掉", "关闭", "关灯", "熄灭", "灭灯"})) return "off";
    if (has_any(q, {"报警", "急闪", "爆闪"})) return "alarm";
    if (has_any(q, {"心跳", "呼吸"})) return "heartbeat";
    if (has_any(q, {"常亮", "打开", "开灯", "点亮"})) return "on";
    return "";
}

inline bool allows_tool_write(const std::string& q, const std::string& tool,
                              const std::string& name, const std::string& action,
                              const std::string& target = "") {
    if (q.empty() || action.empty() || query_only(q)) return false;
    if (tool == "control_service")
        return !name.empty() && name == service_name(q) && action == service_action(q)
               && (action == "start" || action == "stop");
    if (tool == "control_led") return action == led_mode(q);
    if (tool != "control_gimbal" || !is_gimbal_topic(q)) return false;
    if (action == "hold") return wants_hold(q);
    if (action == "home") return wants_home(q);
    return action == "track" && wants_action(q) && !target.empty() &&
           !is_out_of_scope_desc(q) && target == extract_class(q);
}

// ---------------------------------------------------------------------------
//  ASR 同音/近音纠错表（2026-12-10）
//
//  ★ 为什么必须有这一层（实测证据）：
//    Agent 的全部确定性路由是 `q.find("看板")` 这种**字面子串**匹配。
//    ASR 把这几个字改掉，整张关键词表就全失配：
//      用户说「停止看板」 → ASR「停止抗板」 → 服务分支不命中 → 掉 LLM 10~40s
//      用户说「启动舵机」 → ASR「启动座机」 → 云台分支不命中 → 掉 LLM
//      更重要的是 g_gimbal_in_turn 也失配 → 模型可以自由 control_service(voice,start)
//      → Agent 把自己关掉（2026-11-12 那次事故的死法，守卫只防住了"字打对"的一半）
//
//  ★ 为什么是"精确表"而不是编辑距离/模糊匹配：
//    模糊匹配会把真实词改坏（「停止」→「停车」、「关闭」→「关心」）。
//    这些错法都是**封闭集**（paraformer 对这几个词的误识别反复就那几种），
//    所以穷举是安全且充分的 —— 和 trap_words() 用白名单是同一个理由。
//
//  ★ 词表来源：不是我想的，是板上 journalctl 里攒的真实语料
//    （2026-12-01 起 voice-gateway 的识别结果），见每条的注释。
//
//  ★ 只做"整词替换"，不做单字替换：
//    「多机」只在"多机一分钟/多机看板"这种语境里是错的，全局替换会把
//    正常的"多机协同"改坏。所以多字词独立成条，单字一律不进表。
// ---------------------------------------------------------------------------
struct AsrFix { const char* wrong; const char* right; };

inline const std::vector<AsrFix>& asr_fix_table() {
    static const std::vector<AsrFix> v = {
        // ── 看板（板上实测："看板"→"抗板"/"看版"/"砍板"）──────────────
        {"抗板",     "看板"},   // 实测 3 次：「停止抗板」「停止抗板服务」
        {"看版",     "看板"},
        {"砍板",     "看板"},
        {"看半",     "看板"},
        // ── 舵机（板上实测："舵机"→"座机"/"斗击"/"杜机"）──────────────
        {"座机",     "舵机"},   // 实测 2 次：「启动座机」
        {"斗击",     "舵机"},   // 实测 1 次：「停止斗击观种」
        {"斗机",     "舵机"},
        {"杜机",     "舵机"},
        {"剁机",     "舵机"},
        // ── 跟踪 ──────────────────────────────────────────────
        {"观种",     "跟踪"},   // 实测：「停止斗击观种」= 停止舵机跟踪
        {"管踪",     "跟踪"},
        {"灯钟",     "跟踪"},   // 实测：「小瑞启动舵机灯钟」
        // ── 开发板（板上实测："开发板"→"开发榜"/"开发版"）─────────────
        {"开发榜",   "开发板"}, // 实测 2 次：「开发榜运行状态怎么样」
        {"开发版",   "开发板"},
        // ── 唤醒词同音（网关侧也有一份，见 voice_gateway.cpp kWakeWords）──
        {"小睡",     "小瑞"},
        {"小翠",     "小瑞"},
        // ── 感知/服务类高频错字 ─────────────────────────────────
        {"摄相头",   "摄像头"},
        {"摄像投",   "摄像头"},
        {"保温被",   "保温杯"},
        {"水北",     "水杯"},
    };
    return v;
}

// 「多机」的改动**依赖上下文**，必须单独处理，不能进主表：
//   板上实测「开启多机一分钟」= 用户说"开启看板一分钟"。
//   但"多机协同/多机并行"是正常词，全局替换会把对的改错。
//   所以只在它后面紧跟"一分钟/看板/服务"这类看板语境词时才改。
inline std::string fix_duoji(const std::string& s, int* n) {
    std::string out = s;
    static const char* kCtx[] = {"多机一分钟", "多机看板", "多机服务", "多机运行"};
    for (const char* c : kCtx) {
        size_t p = out.find(c);
        if (p == std::string::npos) continue;
        // 只把前 6 字节（"多机"）换成"看板"，后面原样保留
        out.replace(p, 6, "看板");
        if (n) ++*n;
    }
    return out;
}

// 纠正一句 ASR 文本。返回纠正后的串；*hit 报告改了几处（给日志留痕）。
//
// ★ 只在**长词优先**的顺序下替换：先替 "抗板服务" 这种更长的，再替 "抗板"。
//   表里按 wrong 的长度降序处理，避免短词先把长词的一部分吃掉。
inline std::string asr_fix(const std::string& q, int* hit = nullptr) {
    std::string s = q;
    int n = 0;
    // 按 wrong 长度降序（长词优先），长度相同保持原序
    std::vector<const AsrFix*> order;
    for (const auto& f : asr_fix_table()) order.push_back(&f);
    for (size_t i = 0; i + 1 < order.size(); ++i) {
        for (size_t j = i + 1; j < order.size(); ++j) {
            if (strlen(order[j]->wrong) > strlen(order[i]->wrong)) std::swap(order[i], order[j]);
        }
    }
    for (const AsrFix* f : order) {
        // 占位条目（wrong == right）跳过，避免无意义扫描
        if (strcmp(f->wrong, f->right) == 0) continue;
        const size_t wl = strlen(f->wrong);
        size_t p = 0;
        while ((p = s.find(f->wrong, p)) != std::string::npos) {
            s.replace(p, wl, f->right);
            p += strlen(f->right);
            ++n;
        }
    }
    // 「多机」走上下文规则（见 fix_duoji 注释），不进主表循环
    s = fix_duoji(s, &n);
    if (hit) *hit = n;
    return s;
}

}  // namespace gimbal_intent

#endif  // EDGEVISION_GIMBAL_INTENT_HPP
