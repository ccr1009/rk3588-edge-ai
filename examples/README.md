# 学习与原型

- [Linux 学习代码](learn/README.md) 对应 [四周学习计划](../docs/LEARNING_PLAN_4WEEKS.md)。
- [IPC 实验](ipc/README.md) 记录通信开销。
- [Python 原型](python/) 包含独立的 `bev`、`gateway`、`pipeline`、`track` 包及 [PC 演示](python/demo/README.md)。这些模拟结果不能用作 RK3588 实测。

已安装 NumPy、OpenCV 等依赖时，在仓库根目录运行以下命令。子目录内的包彼此使用绝对导入。

```bash
cd examples/python
python -m unittest track.test_tracker
python -m unittest discover -s tests
```
