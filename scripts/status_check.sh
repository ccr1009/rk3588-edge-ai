#!/bin/bash
# 完整度自查：项目现在的真实状态
# 不做假设，每一行都是查出来的
set -u
cd /d/a研究生/项目/rk3588项目/rk3588-edge-ai 2>/dev/null || cd "$(dirname "$0")/.." || exit 1

echo "================================================================"
echo " 项目完整度自查"
echo "================================================================"
echo

echo "【1】git 状态"
echo "  未提交: $(git status --porcelain | wc -l) 个文件"
echo "  未推送: $(git log --oneline origin/main..HEAD 2>/dev/null | wc -l) 个提交"
echo "  最后提交: $(git log -1 --format='%h %s' | cut -c1-70)"
echo

echo "【2】代码 vs 文档 时间戳（文档比代码旧 = 可能没同步）"
echo "  最新代码:"
for f in lab/agent/rkllm_embodied_agent.cpp lab/voice/voice_gateway.cpp \
         esp32_gimbal/host/w4_edgevision_gimbal_preview.cpp \
         deploy/cpp/src/postprocess_dfl_free.cpp lab/services/voice-gateway.service; do
    [ -f "$f" ] && printf "    %-52s %s\n" "$f" "$(date -r "$f" '+%m-%d %H:%M')"
done
echo "  最新文档:"
for f in docs/CURRENT_STATUS.md docs/BENCHMARKS.md docs/TROUBLESHOOTING.md \
         docs/tech_notes/YOLO_DETECTION_LIMITS.md docs/tech_notes/AGENT_TOOLS.md \
         docs/ARCHITECTURE.md; do
    [ -f "$f" ] && printf "    %-52s %s\n" "$f" "$(date -r "$f" '+%m-%d %H:%M')"
done
echo

echo "【3】数字一致性（文档说的 vs 代码实际的）"
TOOLS=$(grep -c '"name": "' lab/agent/rkllm_embodied_agent.cpp)
UNITS=$(ls lab/services/*.service 2>/dev/null | wc -l)
echo "  Agent 工具数:    代码 $TOOLS"
grep -ho "个硬件工具" docs/*.md docs/tech_notes/*.md 2>/dev/null | head -3 | sed 's/^/    文档: /'
echo "  systemd unit 数:  实际 $UNITS"
grep -ho "[0-9]* 个 unit" docs/*.md AGENTS.md 2>/dev/null | sort -u | sed 's/^/    文档: /'
echo

echo "【4】核心功能是否有对应文档"
check() {
    local name="$1"; local pat="$2"; local doc="$3"
    if grep -q "$pat" "$doc" 2>/dev/null; then
        echo "    ✓ $name  -> $doc"
    else
        echo "    ✗ $name  -> $doc 里没找到"
    fi
}
check "流式播报" "流式播报" "docs/BENCHMARKS.md"
check "get_vision_objects" "get_vision_objects" "docs/tech_notes/AGENT_TOOLS.md"
check "云台 by-id 修复" "by-id" "docs/TROUBLESHOOTING.md"
check "MiniCPM5 评估" "MiniCPM5" "docs/BENCHMARKS.md"
check "960 输入实测" "960" "docs/tech_notes/YOLO_DETECTION_LIMITS.md"
check "SAHI 定论" "SAHI" "docs/tech_notes/YOLO_DETECTION_LIMITS.md"
check "VLM 评估" "视觉编码器" "docs/CURRENT_STATUS.md"
echo

echo "【5】板端服务状态"
systemctl is-active gimbal-tracker gimbal-bridge voice-gateway tts-daemon 2>/dev/null | paste -sd' ' | sed 's/^/    /'
echo

echo "【6】测试"
echo "  回归: $(cd /root 2>/dev/null && python3 regress.py 2>&1 | grep -o '回归结果.*' || echo '未跑')"
