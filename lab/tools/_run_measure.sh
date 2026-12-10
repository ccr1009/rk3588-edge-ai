#!/bin/bash
# 跑测量：**保持 gimbal-tracker 运行**（真实场景），先确认它没抢到 NPU 导致 errno 14。
set -u
echo "=== 测量前状态 ==="
systemctl is-active gimbal-tracker gimbal-bridge edgevision voice-gateway 2>&1
echo "--- NPU:"
cat /sys/kernel/debug/rknpu/load 2>/dev/null || true
echo "--- 残留 agent:"
ps -eo pid,comm,args | grep -i rkllm_embodied | grep -v grep || echo "(无)"
echo
echo "=== 开始测量（gimbal-tracker 保持 active）==="
/root/rknn_env/bin/python /root/measure_stream.py
RC=$?
echo
echo "=== 测量后状态 ==="
systemctl is-active gimbal-tracker gimbal-bridge 2>&1
echo "measure rc=$RC"
