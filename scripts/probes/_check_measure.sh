#!/bin/bash
# 一次性检查：LF 换行 + 语法编译
set -u
sed -i 's/\r$//' /root/measure_stream.py
ls -l /root/measure_stream.py
file /root/measure_stream.py
echo "--- 前 3 行:"
head -3 /root/measure_stream.py
echo "--- 编译:"
/root/rknn_env/bin/python -c "import py_compile; py_compile.compile('/root/measure_stream.py', doraise=True); print('compile OK')"
echo "--- CR 计数（应为 0）:"
grep -c $'\r' /root/measure_stream.py || true
