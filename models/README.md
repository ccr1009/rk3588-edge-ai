# 模型转换与评估

[导出 ONNX](convert/export_onnx.py) → [拆出 DFL 后处理](convert/export_dflfree_onnx.py) → [准备校准集](convert/build_calib_dataset.py) → [转换 RKNN](convert/rknn_convert_v2.py) → [评估 mAP](convert/eval_map.py)。

从仓库根目录执行脚本，例如 `python models/convert/eval_map.py --help`。转换脚本位于本目录，实际权重、校准图片与评测数据继续使用本地 `data/`。板端预测导出见 [eval_dump.cpp](../edgevision/benchmark/eval_dump.cpp)，评估边界见 [实测 §2.4](../docs/BENCHMARKS.md)。

[simulate](simulate/) 保留早期模拟器记录，不用于声明板端性能。
