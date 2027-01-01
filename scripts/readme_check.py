#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""README 一致性核对：把 README 里所有硬编码的数字/说法
和代码/板上实际值对一遍，列出不一致的。

README 是外人第一眼看的东西，这里的数字错了最伤。
"""
import io
import re
import os
import subprocess

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(ROOT)

readme = io.open("README.md", encoding="utf-8").read()

def count_lines(path, pat):
    s = io.open(path, encoding="utf-8").read()
    return len(re.findall(pat, s, re.M))

checks = []

# 1. 工具数
n_tools = count_lines("edgeagent/agent/rkllm_embodied_agent.cpp", r'"name": "')
checks.append(("Agent 工具数", n_tools,
               [m.group(1) for m in re.finditer(r"(\d+) 个硬件工具", readme)]))

# 2. unit 数
n_units = len([f for f in os.listdir("services") if f.endswith(".service")])
checks.append(("systemd unit 数", n_units,
               [m.group(1) for m in re.finditer(r"(\d+) 个 systemd unit", readme)]))

# 3. 回归用例数
n_reg = count_lines("edgeagent/tests/regress.py", r'^\s*\(')
m = re.search(r"regress\.py\s*#\s*(\d+) 条", readme)
checks.append(("regress 用例数", n_reg,
               [m.group(1)] if m else []))

# 4. TROUBLESHOOTING 条数
n_ts = count_lines("docs/TROUBLESHOOTING.md", r"^### \d+\.")
checks.append(("TROUBLESHOOTING 条目", n_ts,
               [m.group(1) for m in re.finditer(r"\*\*(\d+) 条\*\*踩坑", readme)]))

# 5. 别名数
n_alias = count_lines("edgeagent/agent/rkllm_embodied_agent.cpp", r'^\s*\{"[a-z_]+",\s*"[a-z0-9-]+",')
checks.append(("control_service 别名数", n_alias,
               [m.group(1) for m in re.finditer(r"(\d+) 个服务别名", readme)]))

print("=" * 74)
print(" README 一致性核对")
print("=" * 74)
print()
print("  %-24s %12s %20s %s" % ("项", "实际", "README 写的", "结果"))
print("  " + "-" * 70)

bad = 0
for name, actual, found in checks:
    shown = ",".join(found) if found else "(未提及)"
    ok = all(str(f) == str(actual) for f in found) if found else True
    if not ok:
        bad += 1
    print("  %-24s %12s %20s %s" % (name, actual, shown, "OK" if ok else "✗ 不一致"))

print()
if bad:
    print("  %d 处不一致" % bad)
else:
    print("  全部一致")

# 6. 检查 README 里是否还有明显过时的说法
print()
print("=" * 74)
print(" 过时说法扫描")
print("=" * 74)
print()
stale = [
    ("舵机还没接入", "云台已接入并可用"),
    ("硬件未到货", "已接入"),
    ("舵机云台硬件未到", "已接入"),
]
for pat, note in stale:
    if pat in readme:
        print("  ✗ 还有「%s」（%s）" % (pat, note))
    else:
        print("  ✓ 无「%s」" % pat)
