#!/bin/bash
# README 全面核对：README.md（根）+ lab/ + edgeagent/gimbal/ + docs/
set -u
PYTHON="${PYTHON:-python3}"
"$PYTHON" -V >/dev/null 2>&1 || PYTHON=python
cd "$(dirname "$0")/.." || exit 1

echo "================================================================"
echo " README 全面核对"
echo "================================================================"
echo

echo "【1】README 文件清单与修改时间"
for f in README.md edgeagent/README.md edgevision/README.md docs/README.md edgeagent/gimbal/README.md \
         examples/learn/README.md stereo3d/README.md tools/README.md examples/python/demo/README.md; do
    [ -f "$f" ] && printf "  %-28s %8s  %s\n" "$f" \
        "$(wc -c < "$f")" "$(date -r "$f" '+%m-%d %H:%M')"
done
echo

echo "【2】过时说法扫描（所有 README）"
"$PYTHON" - <<'PY'
import io, glob, re
pats = [
    (r"(?<!~~)舵机还没接入(?!~~)|(?<!~~)硬件未到货|(?<!~~)tilt 轴舵机没接", "云台/tilt 未接入"),
    (r"7 个硬件工具|9 个硬件工具",        "工具数（应为 10）"),
    (r"regress\.py\s*#\s*20 条",         "回归条数（应为 34）"),
    (r"8080.*1080p|1080p.*8080",         "8080 分辨率（应为 1280x720）"),
    (r"Agent 接入.*8088 控制面目前只能读", "Agent 未接入云台"),
]
files = ["README.md"] + glob.glob("*/README.md")
bad = 0
for f in files:
    try:
        s = io.open(f, encoding="utf-8").read()
    except Exception:
        continue
    for pat, note in pats:
        for m in re.finditer(pat, s):
            ln = s[:m.start()].count("\n") + 1
            print("  ✗ %-24s :%-5d %s" % (f, ln, note))
            bad += 1
if bad == 0:
    print("  ✓ 无过时说法")
PY
echo

echo "【3】数字一致性交叉核对"
"$PYTHON" scripts/readme_check.py 2>/dev/null | tail -12
echo

echo "【4】check_repo"
bash scripts/check_repo.sh 2>&1 | grep -E "全部通过|✗"
