#!/bin/bash
# 一次性部署：同步 agent.cpp + gimbal_intent.hpp → 板上编译 → 报告
# 在 Windows 侧跑（Git Bash / WSL 均可），避免 PowerShell 吃掉引号。
#
# 用法: bash deploy_now.sh
set -uo pipefail

HOST=rk3588
LOCAL="/mnt/d/a研究生/项目/rk3588项目/rk3588-edge-ai"
REMOTE=/root/rkllm_deploy

say() { echo "==> $*"; }

say "1/6 检查本地文件"
for f in lab/agent/rkllm_embodied_agent.cpp lab/agent/gimbal_intent.hpp; do
    [ -f "$LOCAL/$f" ] || { echo "✗ 缺 $f"; exit 1; }
done
md5sum "$LOCAL/lab/agent/rkllm_embodied_agent.cpp" "$LOCAL/lab/agent/gimbal_intent.hpp"

say "2/6 备份板上现有版本"
ssh -o LogLevel=ERROR $HOST "cd $REMOTE && \
    cp -f rkllm_embodied_agent.cpp rkllm_embodied_agent.cpp.bak_$(date +%m%d_%H%M) && \
    cp -f gimbal_intent.hpp gimbal_intent.hpp.bak_$(date +%m%d_%H%M) && \
    cp -f rkllm_embodied_agent_p0 rkllm_embodied_agent_p0.bak_$(date +%m%d_%H%M) && \
    echo '备份完成' && ls -1 *.bak_* | tail -5"

say "3/6 上传源码与头文件"
scp -q -o LogLevel=ERROR "$LOCAL/lab/agent/gimbal_intent.hpp"          "$HOST:$REMOTE/gimbal_intent.hpp.new" || exit 1
scp -q -o LogLevel=ERROR "$LOCAL/lab/agent/rkllm_embodied_agent.cpp"   "$HOST:$REMOTE/rkllm_embodied_agent.cpp.new" || exit 1
echo "上传完成"

say "4/6 板上编译（用新头文件；失败则回滚）"
ssh -o LogLevel=ERROR $HOST "cd $REMOTE && \
    mv -f gimbal_intent.hpp.new gimbal_intent.hpp && \
    tr -d '\r' < rkllm_embodied_agent.cpp.new > __build.cpp && \
    g++ -O2 __build.cpp -L. -lrkllmrt -Wl,-rpath=. -o __build.bin 2>&1 | head -30"
echo "--- 编译退出状态已记录 ---"

if ssh -o LogLevel=ERROR $HOST "[ -x $REMOTE/__build.bin ]"; then
    say "5/6 编译成功，替换二进制"
    ssh -o LogLevel=ERROR $HOST "cd $REMOTE && \
        mv -f __build.bin rkllm_embodied_agent_p0 && \
        mv -f __build.cpp rkllm_embodied_agent.cpp && \
        rm -f rkllm_embodied_agent.cpp.new && \
        echo '已替换:' && ls -l rkllm_embodied_agent_p0 && md5sum gimbal_intent.hpp rkllm_embodied_agent.cpp"
else
    say "5/6 编译失败 —— 回滚头文件"
    ssh -o LogLevel=ERROR $HOST "cd $REMOTE && \
        b=\$(ls -1 gimbal_intent.hpp.bak_* | tail -1) && cp -f \$b gimbal_intent.hpp && \
        rm -f __build.cpp gimbal_intent.hpp.new rkllm_embodied_agent.cpp.new && echo 已回滚"
    exit 1
fi

say "6/6 完成。板上 md5 应与本地一致（见上）"
