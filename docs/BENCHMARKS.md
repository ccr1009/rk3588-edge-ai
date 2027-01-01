# rk3588-edge-ai: 性能基准与精度评估报告

> **2027-01-01 目录迁移**　[新旧路径对照](../PROJECT_STRUCTURE.md)。当前源码的构建和实机回归见 [EdgeVision](../edgevision/README.md) 与 [EdgeAgent](../edgeagent/README.md)。历史命令中的板端绝对路径及归档提交沿用当时布局。本轮未重测板端性能。
>
> 本地逻辑检查通过。`python -m unittest discover -s edgevision/tests` 运行 4 项评估测试。在 `examples/python/` 下运行 `python -m unittest track.test_tracker` 和 `python -m unittest discover -s tests`，分别通过 3、6 项。`python edgeagent/gimbal/host/test_loopback.py` 通过 35 项协议与控制逻辑自测。上述测试未连接硬件。

> **重要声明**：
> 本项目严格遵循工程求真原则，所有数字都标注了**测量边界**（测的到底是什么）。
> - **x86 PC 段**（第 1、2.1 节）：ONNXRuntime CPU 端的参考值，**不是** NPU 数据；
> - **RK3588 板端段**（2.2 节）：2026-10-17 在 EVM3588-B 真机上实测，含原始测法与复现命令；
> - **端侧 Agent 段**（2.7 节）：2026-10-25 实测，**测的是自然语言任务端到端时延，不是 NPU 推理延迟**，两者不可比较；
> - **未测的项一律标「待测」**，不用理论值冒充实测值。官方理论值单列在 2.2.4，与本机实测对照。


---

## 1. 模型精度与量化损失对比 (x86 Simulator 实测，**已过时的旧结论，仅供反面参照**)

> ### ❌ 本节结论已被 2.4 节推翻，不要引用这里的「PASS」
>
> 这张表是 2026-09 用 `yolov8n.onnx`（原 84ch 模型）+ toolkit **1.6.0** 仿真器 + **合成色块校准集**
> 跑出来的。后来做过对照实验（见 2.4 节）才发现：
>
> - 表中「特征图余弦相似度 **0.99651**、状态 PASS」是**假安全**。特征图余弦相似度高 ≠ 检测可用。
>   换成真实校准集做对比时，旧合成校准集训出来的模型 **cls 分支整体塌缩成常数 0.5（= sigmoid(0)）**，
>   而它当时的余弦相似度恰好还有 0.9965。**这是本项目最值钱的一个反例**（TROUBLESHOOTING 第 3 条）。
> - 表里「模型 6.2 MB」对应旧 84ch 模型；现在用的是 DFL-Free 模型 **4.34 MB**。
> - 表里没写「9 张真实图 top-1」的真精度，也没跑 mAP。真实数字在 2.4 节：
>   **FP32 mAP@0.5 = 0.6087 → INT8 = 0.6002（−0.85 个百分点 / −1.4%）**。
>
> **结论：本节只保留作为「余弦相似度会骗人」的对照素材，不要当精度基线用。**
> 真精度请看 [2.4 节 INT8 量化真 mAP 实测](#24-int8-量化真精度实测-coco128-2026-10-21)。

历史数据（2026-09，RKNN-Toolkit2 v1.6.0 仿真器，60 张**合成**校准图）：

| 测试项 | 浮点基线 (ONNX FP32) | 量化模型 (RKNN INT8 Sim) | 评估指标 | 状态 |
| :--- | :--- | :--- | :--- | :--- |
| **特征图余弦相似度** | 1.00000 | **0.99651**（⚠️ 见上方警告，此指标已失效） | >= 0.9800 | **PASS（假安全）** |
| **平均绝对误差 (MAE)** | 0.00000 | **0.41800** | < 1.0000 | **PASS** |
| **目标检出框一致性** | 100% 对应 | 100% 对应 (低阈值边界微调) | 框数一致 | **PASS** |
| **模型文件大小（旧 84ch）** | 12.2 MB | **6.2 MB (-49.2%)** | 显著减少内存占用 | **PASS** |

---

## 2. 流水线延迟分解表 (实测 vs 板端占位)

### 2.1 x86 CPU 仿真端实测 (AMD Ryzen 9 8940HX / WSL2)
- **输入源**: 640x640 @ 30fps 视频流
- **推理后端**: ONNXRuntime (CPUExecutionProvider)
- **处理总帧数**: 300 帧

| 流水线阶段 | 平均耗时 (ms) | p50 耗时 (ms) | p95 耗时 (ms) | p99 耗时 (ms) | 占整体延迟比例 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **1. 视频采集 (Capture)** | 0.74 | 0.38 | 1.84 | 4.87 | 1.4% |
| **2. YOLOv8 推理 (Infer)** | 52.59 | 52.23 | 55.61 | 64.97 | **98.0%** |
| **3. ByteTrack 多目标跟踪** | 0.11 | 0.10 | 0.13 | 0.19 | 0.2% |
| **4. 电子围栏越线告警** | 0.05 | 0.04 | 0.07 | 0.10 | 0.1% |
| **5. 画面渲染与视频编码** | 0.21 | 0.05 | 0.16 | 5.29 | 0.3% |
| **端到端单帧延迟** | **53.69 ms** | **52.87 ms** | **60.62 ms** | **67.15 ms** | 100% |
| **单路有效吞吐** | **19.0 FPS** | - | - | - | - |

---

### 2.2 RK3588 真机实测数据（EVM3588-B，2026-10-17）

#### 测试环境（实测采集，非宣称值）

| 项 | 实测值 | 采集方式 |
| :--- | :--- | :--- |
| 硬件 | EVM3588-B / SOM3588-B，8GB LPDDR5 | `free -h` |
| 系统 | Debian 11 (bullseye)，kernel **5.10.110** | `uname -r` |
| NPU 驱动 | **0.9.2** | `cat /sys/kernel/debug/rknpu/version` |
| RKNN 运行时 API | **1.5.2 (c6b7b351a@2023-08-23)** | `rknn_query(RKNN_QUERY_SDK_VERSION)` |
| NPU 主频 | **1.0 GHz**（满载，未降频） | `/sys/class/devfreq/fdab0000.npu/cur_freq` |
| DDR 主频 | 2112 MHz | `/sys/class/devfreq/dmc/cur_freq` |
| 模型 | `yolov8n_rk3588_i8.rknn`，6.22 MB | 文件系统 |
| 模型输入 | **1×640×640×3，INT8，NHWC，zp=−128，scale=1/255** | `rknn_query(INPUT_ATTR)` |
| 待机温度 | SoC 37.9°C / NPU 37.0°C | 7 个 thermal_zone |

> **测量边界（必须一起讲）**：以下 2.2.1 / 2.2.2 的延迟是**「推理引擎边界」**，即
> `rknn_inputs_set + rknn_run + rknn_outputs_get` 的全周期，输入为**合成的 640×640 灰图**。
> **不含**视频解码、RGA 缩放、后处理 NMS 与画面绘制；**不是**端到端视频链路延迟。
> 这段链路才是 2.1 节 x86 端 53.69 ms 的口径，两者**不可直接对比**。

测量工具（本次新增，源码在 `edgevision/benchmark/`）：

```bash
# 板端原生编译（不要交叉编译）
B=/root/edgevision/deploy/cpp/3rdparty/rknn_api
g++ -O2 -std=c++17 bench_npu.cpp -I$B/include -L$B/lib -lrknnrt -o bench_npu
g++ -O2 -std=c++17 bench_multicore.cpp -I$B/include -L$B/lib -lrknnrt -pthread -o bench_multicore
export LD_LIBRARY_PATH=$B/lib
./bench_npu       /root/edgevision/data/models/yolov8n_rk3588_i8.rknn 200
./bench_npu       /root/edgevision/data/models/yolov8n_rk3588_i8.rknn 1 --perf   # 逐层剖析
./bench_multicore /root/edgevision/data/models/yolov8n_rk3588_i8.rknn 100
```

#### 2.2.1 核心绑定对比（单 context，200 次/组）

| 核心绑定 | mean (ms) | p50 (ms) | p95 (ms) | p99 (ms) | 单路 FPS |
| :--- | ---: | ---: | ---: | ---: | ---: |
| 单核 Core0 | 37.19 | 37.07 | 37.30 | 40.28 | 26.9 |
| 单核 Core1 | 37.32 | 37.23 | 37.45 | 39.67 | 26.8 |
| 单核 Core2 | 37.36 | 37.24 | 37.63 | 40.50 | 26.8 |
| 三核 mask `CORE_0_1_2` | **35.97** | 35.86 | 36.04 | 39.85 | **27.8** |
| `RKNN_NPU_CORE_AUTO` | 37.27 | 37.12 | 37.40 | 40.33 | 26.8 |

**结论 1：`rknn_set_core_mask(CORE_0_1_2)` 对单次推理几乎无收益（仅 −3.3%）。**
三颗核轮流/分段跑同一个模型，但单帧内的计算依赖是串行的，核间调度收益被同步开销吃掉。
另外喂数据方式也**不影响**结果：INT8 原生直喂（`pass_through=1`）37.05 ms vs UINT8 转换 37.19 ms，
说明 **CPU 侧的输入格式转换不是瓶颈**（每帧仅 1.17 MB，可忽略）。

#### 2.2.2 三核真并行（3 个独立 context，每线程绑 1 核，各 100 次）

| 配置 | 单帧延迟 | 聚合吞吐 | 加速比 |
| :--- | ---: | ---: | ---: |
| 单线程基线（仅 Core0） | 37.27 ms | 26.8 FPS | 1.00x |
| 3 线程 / 3 context（Core0+1+2） | 40.8 ms/路 | **59.3 FPS** | **2.21x** |

- 墙钟 5058 ms 完成 300 帧；三路各自 4081~4089 ms，**负载几乎完全均衡**（差 8 ms）。
- 并行期间 `rknpu/load` 采样：**三核各 ~49%**（`Core0: 49%, Core1: 49%, Core2: 50%`）。

**结论 2：三核真并行的真实基线是 59.3 FPS（2.21x），不是线性 3x。**
而且三核跑满时每颗核只有 **49% 占用** —— 说明瓶颈不在 NPU 算力，NPU 有一半时间在等。

#### 2.2.3 逐层耗时剖析：49% 的时间根本没在 NPU 上

`./bench_npu <model> 1 --perf`（`RKNN_FLAG_COLLECT_PERF_MASK`）拆出 125 个算子：

| 执行单元 | 算子数 | 合计耗时 | 占比 |
| :--- | ---: | ---: | ---: |
| NPU | 115 | 19.23 ms | 51.0% |
| **CPU（回退）** | **10** | **18.44 ms** | **49.0%** |
| 合计 | 125 | 37.67 ms | 100% |

最慢的 8 个算子：

| 算子 | 执行单元 | 耗时 | 所属 |
| :--- | :--- | ---: | :--- |
| Transpose | **CPU** | 9181 us | `model.22/dfl/Transpose` |
| exSoftmax13 | **CPU** | 4467 us | `model.22/dfl/Softmax` |
| Reshape | **CPU** | 2660 us | `model.22/Concat_3_swap_concat_reshape` |
| ConvExSwish | NPU | 1857 us | `model.0/conv`（首层，3 通道） |
| Concat | NPU | 1687 us | `model.22/Concat_3` |
| Transpose | NPU | 1475 us | `model.22/dfl/Transpose_1` |
| Reshape | **CPU** | 941 us | `model.22/Concat_3_0_unsqueeze1` |
| Reshape | **CPU** | 765 us | `model.22/Concat_0_unsqueeze0` |

**结论 3：慢的根源是 YOLOv8 的 DFL 检测头没被 NPU 融合，回退到 CPU 上做
Transpose + Softmax + Reshape，单独吃掉 18.44 ms（49%），比整个 backbone 的 NPU 时间还接近。**

这解释了为什么单帧 37 ms 而不是官方理论 5~7 ms：**NPU 主体（19.23 ms）本身也偏低效
（首层 3 通道卷积 MAC 利用率仅 2.33%，大量 Conv 在 5%~22%），但主矛盾是那 49% 的 CPU 回退。**

#### 2.2.4 与官方理论值的差距（诚实对照）

| 指标 | 官方/理论 | 本机实测 | 差距原因 |
| :--- | :--- | :--- | :--- |
| 单核单帧 INT8 | 5.5~7.0 ms | 37.19 ms | 49% CPU 回退 + NPU 侧低 MAC 利用率 |
| 三核并行吞吐 | 120+ FPS | 59.3 FPS | 同上；且三核负载仅 49%，NPU 未被喂饱 |
| 4 路 1080P@30 实时 | 可满足 | **待测**（板上无可用视频解码链路） | 需先接 MPP 硬解码 + RGA 缩放 |
| 端到端视频延迟 | — | **待测** | 需真实 rtsp/mp4 链路 |

#### 2.2.5 下一步优化路线（按收益排序，均已定位到具体算子）

1. **改模型导出**（预计 −15 ms 以上）：导出 ONNX 时**砍掉 DFL/Concat 头**，只输出 3 路
   raw 特征图（stride 8/16/32，64 通道），DFL 解码 + NMS 放到 C++ 里做（8400×84 的向量化
   解码在 A76 上约 1~2 ms）。这一步直接把 18.44 ms 的 CPU 回退消掉。
2. **重转模型时开 `optimization_level` / 试 `quantized_algorithm`**，改善 NPU 侧低 MAC 利用率。
3. **修完上面两项再上 RGA/DMA-BUF 零拷贝**：目前输入转换不是瓶颈（见 2.2.1），
   先别在零拷贝上花时间——这是实测给出的优先级，与「听起来更高级」的直觉相反。
4. 补齐 4 路 1080P 压测：需要 MPP 硬解 + RGA 缩放的真实链路，届时再填 2.2.4 的空格。

---

### 2.3 DFL-Free 模型改造（2026-10-21，进行中）

#### 2.3.1 做了什么

| 步骤 | 产物 | 验证方式 | 结果 |
| :--- | :--- | :--- | :--- |
| ONNX 图手术砍 DFL 头 | `data/models/yolov8n_dflfree.onnx` | 节点 262 → 228；numpy 参考解码 vs 原模型输出逐元素对比 | box **max\|Δ\|=0.000122 px**，cls **max\|Δ\|=0**（float32 精度极限） |
| C++ 侧 DFL 解码器 | `edgevision/inference/postprocess_dfl_free.cpp` | 板端 g++ 编译，对比 numpy 参考结果 | 坐标 **max\|Δ\|=6.1e-05 px**，框数/类别完全一致 |
| 解码性能优化 | 同上 | 板端 20 次平均 | 3.19 ms → **1.79 ms/帧**（类别外循环改善 cache 命中，1.78x） |

**切点定义**（关键，换模型版本要对齐）：

| 输出 | 图内来源 | 形状 | 含义 |
| :--- | :--- | :--- | :--- |
| `raw_box` | `/model.22/Concat_output_0`（DFL 的 Reshape 节点输入） | (1, 64, 8400) | 3 尺度 box 分布 concat，**未 softmax** |
| `cls_sig` | `/model.22/Sigmoid_output_0` | (1, 80, 8400) | cls 概率（模型内已 sigmoid） |

**解码单位踩坑（务必记住）**：DFL 的 16 个 bin 加权和得到的是**格子单位**距离（0~15），
必须乘 stride 才是像素。第一版漏了这一步，解码结果整好差 8 倍（stride=8 那一路）。

#### 2.3.2 真机实测收益（200 次，EVM3588-B，合成灰图输入，与 2.2 同口径）

| 阶段 | 原模型 (84ch) | DFL-Free 模型 | 变化 |
| :--- | ---: | ---: | :--- |
| 纯推理 `rknn_run` | 37.19 ms | **15.95 ms** | **−57.1%** |
| IO 周期 (set+run+get) | 37.5 ms（估） | **17.48 ms** | −53% |
| CPU 后处理 | ~0.3 ms（84×8400） | **3.09 ms**（DFL 解码 + NMS） | +2.8 ms |
| **单帧全链路** | **37.19 ms / 26.9 FPS** | **20.58 ms / 48.6 FPS** | **−44.7% / +81%** |
| 模型体积 | 6.22 MB | **4.34 MB** | −30.2% |

延迟分解（新模型）：`15.95 (NPU) + 1.53 (IO 搬运) + 3.09 (DFL+NMS) = 20.58 ms`。

> 关键结论：**花的 3.09 ms 解码钱，换回了 21.24 ms 的 NPU 侧时间**。
> 原模型那 18.44 ms 的 CPU 回退不只是计算慢，它还卡在 NPU 的同步点上，
> 让整个 `rknn_run` 变成串行等待。砍掉后 NPU 主体从 37 ms 掉到 16 ms —— 
> **降幅 57% 大于 DFL 那 18.44 ms 本身**，说明原来的 DFL 回退还额外拖累了 NPU 的调度。

> 与官方理论 5.5~7 ms 仍有 2.3~2.9 倍差距，差距已不在 DFL，而在 2.2.3 指出的
> NPU 侧低 MAC 利用率（首层 3 通道卷积 2.33%、大量 Conv 5%~22%），这是下一阶段的事。

#### 2.3.3 量化精度：校准集是决定性主因（对照实验实证）

**实验设计**（干净对照，只改一个变量）：
同一份 `yolov8n_dflfree.onnx`、同一套 toolkit 2.3.0、同一个算法 `normal`、同一台板子，
**只换校准集**：

| 组 | 校准集 | 内容 |
| :--- | :--- | :--- |
| OLD | `data/calib/` 60 张 | 合成色块动画抽帧（纯色矩形 + 纯灰底） |
| NEW | `data/calib_v2/` 170 张 | 50 张板端双摄实拍 + 100 张光照/对比度/伽马/噪声增强 + 20 张合成 |

测试：`data/calib_v2/real_000/003/…/024` 共 9 张**真实宿舍场景**（cam1 原图，非增强变体），
同一张图先用 FP32 ONNX 出基准，再分别过两个 INT8 模型。

**结果：**

| 模型 | 检出率 | 平均 top-1 分数 | 与 FP32 偏差 |
| :--- | :---: | ---: | ---: |
| FP32 ONNX（基准） | 9/9 | **0.8125** | — |
| **NEW**（真实校准集） | 9/9 | **0.8072** | **−0.0053 (−0.65%)** |
| OLD（合成校准集） | 9/9 | **0.5000** | **−0.3125 (−38.5%)** |

**关键现象：OLD 组 9 张图的分数全部精确等于 0.5000。**
这不是巧合 —— `0.5 = sigmoid(0)`，说明 cls 分支的输出被量化后**整体塌缩到了 0 附近**（常数），
分类头事实上完全失效；框还能检出来，是因为 box 分支（回归）没坏，框坐标与 FP32 差 < 1 px。

这与「校准集是纯色块、里面根本没有人」完全吻合：cls 分支在标定时从没见过"有人"的激活值，
量化 scale 被定在一个极窄的区间，真实画面一进来就整体饱和。

**结论：**
1. **校准集决定了分类分支的死活**，比算法（normal vs mmse）重要得多。
   在本次对照里，换校准集把 top-1 分数从 0.5000 拉回到 0.8072（**+61%**），逼近 FP32 的 0.8125。
2. 之前那个 84ch 的旧模型 `yolov8n_rk3588_i8.rknn` 在 2.3.0 runtime 下**一张都检不出**
   （阈值降到 0.05 仍然 0 个），它同时叠了两个问题：合成校准集 + toolkit 1.6.0 与 runtime 2.3.0
   版本倒挂，输出已不可信 —— 不能拿它做基线。
3. INT8 的代价：平均分数 −0.65%，框坐标偏差 < 1 px。这个量级对边缘检测任务是可接受的。

> 测量边界：9 张静态图、单一场景（宿舍）、top-1 分数统计，**不是 mAP**。
> 要给出严格的 mAP 需要带标注的验证集，目前项目里没有，因此不写 mAP 数字。

#### 2.3.4 转换环境的意外解法：直接在板子上转（不需要 WSL / PC）
原判断「toolkit 只有 Linux x86_64 wheel、Windows 无版本」是对的，但漏了一层：
**rknn-toolkit2 2.x 的 `packages/arm64/` 下有完整的 toolkit2 wheel**（不是 lite2）：

```
rknn_toolkit2-2.3.0-cp39-cp39-manylinux_2_17_aarch64.manylinux2014_aarch64.whl
```

板子 Debian 11 自带 Python **3.9.2**，正好是 cp39。于是整个转换在板子上就完成了，
**与 WSL 是否被禁用无关**。这条路对读者也更友好：不用配交叉环境，一块板子自给自足。

实测踩坑清单（每一条都是真踩过的）：

| # | 坑 | 表现 | 解法 |
| :-- | :--- | :--- | :--- |
| 1 | 板子没有 pip | `No module named pip`，`ensurepip` 也被 Debian 剥离 | 手动下 pip wheel 解压到 site-packages（`bootstrap.pypa.io` 不通） |
| 2 | pip 源被限流 | 清华源返回封禁页（带 identifier） | 换阿里云 `mirrors.aliyun.com/pypi/simple` |
| 3 | `rknn.api` 顶层 import torch | aarch64 torch wheel 1GB+，200KB/s 下不现实 | 用 numpy 支撑的最小 torch stub（tk2 只用它生成索引常量，见 `--stub-torch`） |
| 4 | 依赖版本必须精确 | numpy 2.x / onnx 1.19 / protobuf 6.x 装上后运行即崩 | **numpy 1.26.4 / onnx 1.14.1 / protobuf 3.20.3 / onnxruntime 1.16.0 / scipy 1.13.1 / opencv 4.9.0.80** |
| 5 | opencv 5.x 与 numpy 1.26 冲突 | pip 在 5.0→4.14→4.13 间反复回退下载，浪费十几分钟 | 直接钉死 `opencv-python-headless==4.9.0.80` |
| 6 | `quantized_iteration` 已废弃 | 1.x 参数，2.x 传了直接 `ValueError` | 去掉 |
| 7 | dataset.txt 相对路径 | `calib/xxx.jpg` 被拼成 `.../calib/calib/xxx.jpg` | **必须写绝对路径**（相对路径按清单所在目录解析） |
| 8 | 2.3.0 模型要 2.3.0 runtime | 版本倒挂 | 板端 `librknnrt.so` 升 2.3.0；实测在 **NPU 驱动 0.9.2** 上可用，旧模型复测 36.87 ms 无回退 |

转换耗时：**约 3.5 分钟**（161 层 × 3 轮量化，A76 上单线程）。
产物 `yolov8n_dflfree_rk3588_i8.rknn` = **4.34 MB**，两个输出：
`out[0] (1,64,8400) raw_box`、`out[1] (1,80,8400) cls_sig`（RKNN 保持 NCHW，未 NHWC 化）。

---

### 2.4 量化掉点：COCO128 上的真 mAP@0.5（2026-10-21）

> **这一节是为了替换一个不存在的指标。** 简历 v10 曾写「自建 500 张实景验证集上 mAP@0.5 掉点 <0.8%」，
> 但项目里既没有标注文件、也没有 mAP 计算代码（`models/simulate/simulator_eval.py` 只算余弦/MaxAE/MAE/IoU），
> 本节把这件事**真正做出来**，用公开带标注数据集，随时可复现。

#### 2.4.1 评估口径

| 项 | 设置 |
| :--- | :--- |
| 数据集 | **COCO128**（ultralytics 官方发布，128 张 + YOLO 格式标注），本地 `data/coco128/` |
| 规模 | 128 张图 / **929 个 GT 框** / 71 个类别出现 |
| 预处理 | letterbox 到 640（等比缩放 + 灰边 114），坐标逆变换回原图 |
| 推理阈值 | conf=0.01（mAP 需保留低分预测）、NMS IoU=0.45、class-aware |
| AP 口径 | COCO 101 点插值，IoU 阈值 0.5 |

两侧口径**完全一致**：PC 用 `models/convert/eval_map.py`，板端用 `edgevision/benchmark/eval_dump.cpp`
导出预测 txt，再回到同一个脚本算 mAP（同一个 GT、同一个 AP 实现）。

#### 2.4.2 结果

| 模型 | mAP@0.5 | 相对 FP32 | 说明 |
| :--- | ---: | ---: | :--- |
| FP32 ONNX（基准） | **0.6087** | — | ONNXRuntime CPU，PC 侧 |
| INT8 RKNN（板端） | **0.6002** | **−1.4%** | 绝对掉点 **0.85 个百分点** |

- 结论：**INT8 PTQ 的检测精度代价是 0.85 个 mAP 点（相对 −1.4%）**，属 INT8 后量化的正常水平（一般 1~3%）。
- 模型体积：**INT8 口径 6.22 MB → 4.34 MB（−30.2%）**；FP32 ONNX 原图是 12.2 MB，从 12.2 到 4.34 跨了「量化」和「图手术」两步改造，**不能合成一个减法对外说 −64%**。单帧全链路 37.19 → 20.58 ms，即**用 1.4% 的精度换 45% 的延迟下降**。

#### 2.4.3 局限（必须一起讲，否则数字会被误读）

1. **COCO128 是 YOLOv8n 的训练子集**（= COCO **train2017 的前 128 张**），
   模型训练时见过这些图，所以绝对 mAP（0.61）偏乐观，
   **不能当作「在 COCO val2017 上 0.61」来宣传**。
   > ⚠️ **2026-12-09 更正**：此句原来写着「官方 val2017 mAP@0.5 ≈ 0.644」——
   > 这个数字**没有可靠出处**，已删除。查证结果见下方 2.4.6。
   > 官方主表只给 **mAP@0.5:0.95 = 37.3**，从来没直接给过 mAP@0.5。
2. 但对本节的目的（量化掉点）**影响很小**：FP32 与 INT8 用的是同一模型、同一批图，
   「见过」这一因素在两侧同时存在，相对掉点仍然成立。
3. 仍然是 128 张、单一公开集，**不是自建场景集**。若要评估宿舍/实验室真实场景的绝对精度，
   需要自己标注 200+ 张（工作量约一天），这是后续可做的事，不是现在能编的数。

#### 2.4.4 复现命令

```bash
# PC 侧：FP32 基准
python models/convert/eval_map.py --model data/models/yolov8n_dflfree.onnx --out data/fp32_preds.txt

# 板端：INT8 导出预测（要先把 data/coco128/images/train2017 传上去）
g++ -O2 -std=c++17 eval_dump.cpp postprocess_dfl_free.cpp \
    -I/root/edgevision/deploy/cpp/3rdparty/rknn_api/include -lrknnrt \
    `pkg-config --cflags --libs opencv4` -o eval_dump
./eval_dump /root/edgevision/data/models/yolov8n_dflfree_rk3588_i8.rknn \
            /root/edgevision/data/coco128/images/train2017 > int8_preds.txt

# 回到 PC 用同一份 GT 计算
python models/convert/eval_map.py --preds data/int8_preds.txt
```


---

### 2.5 预览链路分段剖析：瓶颈早就不在 NPU 了（2026-10-22）

> 之前只知道「除 NPU 外还有 34ms 花在图像处理」，但不知道具体是谁。
> 这次在主循环插了 6 个计时点，把每段真实耗时量出来。
> **结论：MJPG 解码一个人吃掉 22.6ms，比 NPU 还贵；NPU 只占 30%。**

#### 2.5.1 测试条件

| 项 | 说明 |
| :--- | :--- |
| 输入 | UVC `/dev/video81`，MJPG 1280×720 @30fps |
| 预处理 | letterbox → 640×640 → BGR2RGB |
| 模型 | `yolov8n_dflfree_rk3588_i8.rknn`（4.34 MB） |
| NPU | 单 context，`RKNN_NPU_CORE_AUTO`（未绑核） |
| 输出 | 画框 + `cv::imencode` JPEG(quality=80) + HTTP MJPEG |
| 采样 | 每 30 帧打印一次，取稳态后连续 12 次 |

#### 2.5.2 分段耗时（稳态）

| 阶段 | 耗时 (ms) | 占比 | 说明 |
| :--- | ---: | ---: | :--- |
| **采集 + MJPG 解码** | **22.6 ~ 23.3** | **46%** | `cap >> bgr`，OpenCV 纯 CPU libjpeg |
| 预处理 | 1.7 ~ 2.3 | 4% | letterbox + cvtColor |
| **NPU 推理** | **15.1 ~ 16.6** | **30%** | 与 2.3 节 15.95 ms 吻合 |
| DFL 解码 + NMS | 1.3 | 3% | 与 2.3 节 1.79 ms 口径一致 |
| 画框 + HUD | 1.5 ~ 1.6 | 3% | rectangle + putText |
| **JPEG 编码** | **7.1 ~ 7.2** | **14%** | `cv::imencode` quality=80 |
| **合计（1/FPS）** | **49.8 ~ 51.7** | 100% | 实测 HUD 约 20 FPS |

#### 2.5.3 三个结论

1. **瓶颈已从 NPU 转移到 CPU 图像编解码**：NPU 占 30%，
   而 MJPG 解码 + JPEG 编码合计 **29.8 ms（60%）**。
2. **「34ms 花在图像处理」方向对、粒度粗**：34ms 是「除 NPU+解码外的全部」，
   其中约 2/3 是 MJPG 解码，1/6 是编码，缩放+画框加起来不到 4ms。
3. **优化顺序要反过来**：不该先做「零拷贝喂 NPU」（NPU 只占 30%），
   而应先解决**取流解码**这一环。

#### 2.5.4 优化路线（**注意：本节收益估算已被 2.5.7 修正，勿直接引用**）

| 优先级 | 手段 | 原估收益 | 实际状态 |
| :-- | :--- | :--- | :--- |
| ~~P0~~ | ~~MPP 硬解 MJPG~~ | ~~22.6 → ~3ms~~ | ❌ **估算错误**，解码本身只有 7ms，见 2.5.7 |
| **P0（新）** | **查清摄像头为何只有 ~20fps**（AE 曝光 / USB 带宽 / V4L2 参数） | 未知，**可能是最大头** | 待做 |
| P1 | MPP 硬解 MJPG | 解码 7 → ~1.5ms，省 5~6ms | ⚠️ 代码已写，`get_frame` 拿不到帧，**未通** |
| P1 | MPP 硬编 JPEG | 编码 7.2 → ~2ms，省 5ms | 未做 |
| P2 | RGA 硬件缩放 | 2.0 → <1ms，收益小 | 未做 |
| — | DMA-BUF 零拷贝喂 NPU | 喂数据拷贝 <1ms，**收益接近 0** | 不建议做 |

> **P2 与「零拷贝」的陷阱**：网上常把「RGA + 零拷贝」当端侧优化头号手段，
> 那是**NPU 占大头**的场景。本项目 NPU 只占 30%、喂数据前的拷贝 <1ms，
> 做零拷贝是**优化了不存在的问题**。真瓶颈在 MJPG 解码，只能靠 MPP 解决。

#### 2.5.5 复现命令

```bash
cd /root/lab && g++ -O2 -DENABLE_RKNN w4_edgevision_preview_real.cpp \
    /root/edgevision/deploy/cpp/src/postprocess_dfl_free.cpp \
    -o w4_edgevision_preview_real \
    -I/usr/include/opencv4 -I/root/edgevision/deploy/cpp/include \
    -I/root/edgevision/deploy/cpp/3rdparty/rknn_api/include \
    -lopencv_core -lopencv_videoio -lopencv_imgproc -lopencv_imgcodecs \
    -lrknnrt -lpthread

timeout 20 ./w4_edgevision_preview_real /dev/video81 0.25 2>&1 | grep profile
```

#### 2.5.6 局限（必须一起引用）

1. 单次运行、单板、室内光照，**未做多次冷热启动对比**。
2. `cap >> bgr` 的 22.6ms **包含等待摄像头出帧的时间**（30fps = 33ms/帧），
   不能全算成解码开销。严格拆分要用 `v4l2` 直接 DQBUF + 单独计时解码。
   但即便只算一半，MJPG 解码仍是最大单项。
3. JPEG 编码固定 quality=80，改质量会改变该项耗时。
4. 单 context 未绑核；绑核后 NPU 项可能再降，但不影响「CPU 编解码是瓶颈」的结论。

#### 2.5.7 重要修正（同日 23:00）：MJPG 解码实测只有 7ms，2.5.2 的归因错了

`cap >> bgr` 那一栏 22.6ms 被我直接当成「MJPG 解码开销」，**这是个错误归因**。
用 `v4l2-ctl` 抓一帧真实 MJPG（40 KB），单独测纯解码：

```bash
v4l2-ctl -d /dev/video81 --set-fmt-video=width=1280,height=720,pixelformat=MJPG \
         --stream-mmap --stream-count=1 --stream-to=/root/lab/sample.mjpg
```

| 解码方式 | 平均耗时（30~100 次） | 输出 |
| :--- | ---: | :--- |
| OpenCV `cv::imdecode`（libjpeg 软解） | **7.04 ms** | 1280×720 BGR |
| MPP 硬解（`MPP_VIDEO_CodingMJPEG`） | **未通**（见下） | NV12 |

**修正后的归因**：

| 项 | 耗时 | 说明 |
| :--- | ---: | :--- |
| MJPG 软解码（真实开销） | **7.0 ms** | 单帧纯解码实测 |
| **等待摄像头出帧** | **~15.6 ms** | `cap >>` 阻塞到下一帧可用，**不是我们能优化的算力问题** |

**由此推出两件事**：

1. **真正的瓶颈是摄像头出帧速率，不是解码**。
   按「处理 34.4ms + 等待 15.6ms ≈ 50ms/帧」反推，**有效帧率约 20 fps，不是标称的 30 fps**。
   低光环境下 UVC 自动曝光（AE）自动延长曝光时间是常见原因，
   也可能与 USB 带宽、V4L2 buffer 数、`CAP_PROP_FPS` 未显式设置有关。
2. **MPP 硬解的理论收益只有 5~6ms**（7.0 → ~1.5ms），**不是原估的 19ms**。
   把「合计降到 30ms」当成目标是不成立的。

**MPP 硬解当前状态（未通，待排查）**：

- `mpp_create` / `mpp_init(MPP_CTX_DEC, MPP_VIDEO_CodingMJPEG)` 均返回 OK
- `decode_put_packet` 返回 OK（未设 EOS 时会失败，说明 EOS 是必需的）
- **`decode_get_frame` 始终拿到 nullptr**
- 已排除：packet 长度未设（已显式 `mpp_packet_set_length`）、缺 buffer group（已 `mpp_buffer_group_get_internal`）、
  split mode（已置 0）、等待时间不足（已放宽到 1 秒）
- 下一步方向：用 MPP 官方 `mpi_dec_test` 二进制先验证板子能否硬解 MJPEG，
  再回头对 API 用法；或改用 `mpp_packet_init_with_buffer` 走 DMA-BUF 路径

**方法论收获（比数据更值钱）**：

> 一个耗时栏里塞了两个动作（等帧 + 解码）时，**不能整体归因给其中任何一个**。
> 必须拆开单独测。我第一版把 22.6ms 全算成解码开销，进而得出「MPP 能省 19ms、
> 性能翻倍」的结论——**这个结论如果写进简历，面试官只要问一句「你怎么测的解码耗时」
> 就会当场崩塌**。第二次用 `v4l2-ctl` 抓帧单独测，才发现解码只有 7ms。

#### 2.5.8 最终结论：瓶颈是摄像头只有 20 fps，不在代码里

> ⚠️ **本节结论已于 2026-10-24 被推翻，见 2.5.9。**
> 「20 fps 是物理上限」是错的：真因是代码从没设 `CAP_PROP_FPS`，
> 摄像头默认协商到 20fps。显式设 30fps 后实测 **33.33 ms/帧，零抖动**。
> 下面的内容和"方法论"保留作**反面教材**——它示范了「默认值当成上限」这个错误。
> 完整排查见 `docs/tech_notes/CAMERA_FPS_ROOT_CAUSE.md`。

`bench_cam_fps.cpp`（只采集 + 解码，不推理不编码）实测：

```
驱动报告的 FPS: 20.0
连续采集 100 帧: 50.02 ms/帧  =>  20.0 fps （含 MJPG 解码）
画面尺寸: 1280x720
```

**摄像头物理出帧率就是 20 fps**，而整条预览链路 50 ms/帧**恰好等于这个周期**。

**推论（推翻了 2.5 节开头的问题设定）**：

1. **不存在「处理太慢拖累帧率」这回事**——处理链路刚好跟得上摄像头，20 FPS 是上限不是下限。
2. **优化任何一环都不会提高 FPS**：MPP 硬解、RGA 缩放、零拷贝、JPEG 硬编，
   在 20fps 输入下全部无感。它们能降低的是**单帧延迟**和 **CPU 占用**，不是吞吐。
3. 真正的优化方向变成**让摄像头多出帧**：
   - 低光下 UVC 自动曝光（AE）延长曝光时间 → 自动降帧（**最可能**）
   - `v4l2-ctl --set-ctrl=exposure_auto=1 --set-ctrl=exposure_absolute=N` 锁定曝光
   - 降低分辨率（720p→480p）换帧率
   - 确认插的是 USB 3.0 口

**验证方法（明天第一件事）**：

```bash
# 1) 加光照，再跑一次
./bench_cam_fps /dev/video81

# 2) 看支持哪些曝光控制
v4l2-ctl -d /dev/video81 --list-ctrls

# 3) 锁定曝光后再测
v4l2-ctl -d /dev/video81 --set-ctrl=auto_exposure=1
v4l2-ctl -d /dev/video81 --set-ctrl=exposure_time_absolute=100
./bench_cam_fps /dev/video81
```

**方法论（今天最值钱的一条，比任何数字都重要）**：

> **先测端到端上限，再拆分段。**
> 我先拆了分段，看到 `cap >> bgr` 占 22.6ms 就认定它是瓶颈，还规划了 MPP 优化路线；
> 结果单独一测纯解码只有 7ms，再一测摄像头本身只有 20fps——**整晚的优化方向都是错的**。
> 正确顺序应该是：先用最简程序测出「这条链路最快能跑多快」，确认上限由谁决定，
> 再决定优化哪里。否则很容易把「等硬件出数据」误算成「软件算得慢」，
> 然后花一周去优化一个不存在的瓶颈。

#### 2.5.9 修正（2026-10-24）：20 fps 不是物理上限，是代码没开口要

**结论：上一节的「摄像头物理出帧率就是 20 fps」是错的。**
显式设置 `cap.set(cv::CAP_PROP_FPS, 30)` 后，两台摄像头都稳定跑 **30.0 fps**。

##### 2.5.9.1 三层排查

**第 1 层 —— 查硬件能力**（这一步上一节漏了）

```bash
v4l2-ctl -d /dev/video81 --list-formats-ext
```

1280x720 MJPG 明确列出 `Interval: Discrete 0.033s (30.000 fps)`。
**硬件支持 30fps，从未有过物理限制。**

**第 2 层 —— 查为什么协商成 20**

```bash
v4l2-ctl -d /dev/video81 --get-parm
# Frames per second: 20.000 (20/1)
```

源码里只设了 `FOURCC` 和分辨率，**没有任何一处设 `CAP_PROP_FPS`**：

| 文件 | 行号 | 设了什么 |
| :--- | :--- | :--- |
| `edgevision/gateway/edgevision_gateway.cpp` | 133-134 | 只设 FOURCC + 分辨率 |
| `edgevision/gateway/edgevision_preview_real.cpp` | 259-260 | 只设 FOURCC + 分辨率 |
| `lab/drafts/bench_cam_fps.cpp` | 11-13 | 只设 FOURCC + 分辨率 |

`bench_cam_fps.cpp:15` 的 `printf("驱动报告的 FPS")` 读的是**协商后的当前值 20**，
不是能力上限——这一行是误读的源头。

**第 3 层 —— 显式请求，看能不能兑现**

##### 2.5.9.2 帧率请求 → 实测 对照表（1280x720 MJPG）

| 请求 FPS | 回读 FPS | 实测 ms/帧 | 实测 FPS | 结论 |
| ---: | ---: | ---: | ---: | :--- |
| 不设置 | 20.00 | 50.03 | 20.0 | 复现旧结论 |
| **30** | 30.00 | **33.32** | **30.0** | ✅ **可用** |
| 20 | 20.00 | 50.00 | 20.0 | 可用 |
| 25 | 25.00 | 50.00 | 20.0 | ⚠️ 请求未被兑现 |
| 15 | 15.00 | 33.33 | 30.0 | ⚠️ 跳到 30 |
| 10 | 10.00 | — | 15.0 | ⚠️ 跳到 15 |
| 5 | 5.00 | — | 10.0 | ⚠️ 跳到 10 |

> **「回读值」会骗人**：请求 25fps 时 `cap.get(CAP_PROP_FPS)` 返回 `25.00`，
> 但实测仍是 20.0fps。**回读的是软件层期望值，不是硬件实际节奏。**
> 只信回读就会得出「25fps 能设」的错误结论。

##### 2.5.9.3 长时稳定性验证（400 帧 ≈ 13s，两台都测）

| 摄像头 | 帧数 | 均值 | min | 中位 | p95 | max | 间隔分布 |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| cam2 `/dev/video83` | 399 | **33.33 ms** | 32.56 | 33.32 | 33.50 | 34.09 | 399 帧全在 30~40ms 档 |
| cam1 `/dev/video81` | 399 | **33.33 ms** | 33.19 | 33.36 | 33.39 | 33.43 | 399 帧全在 30~40ms 档 |

**零抖动**：最大偏差 0.76ms，是真正稳的 30fps，不是均值凑数。

##### 2.5.9.4 修复

```cpp
cap.set(cv::CAP_PROP_FOURCC, cv::VideoWriter::fourcc('M','J','P','G'));
cap.set(cv::CAP_PROP_FRAME_WIDTH, 1280);
cap.set(cv::CAP_PROP_FRAME_HEIGHT, 720);
cap.set(cv::CAP_PROP_FPS, 30);   // ★ 必须显式设置，否则默认协商到 20fps
```

##### 2.5.9.5 对整条链路的影响（**重要：不要过度乐观**）

| 项 | 值 | 说明 |
| :--- | ---: | :--- |
| 摄像头周期（30fps） | **33.3 ms** | 上限提高后 |
| 单帧处理耗时 | **~34 ms** | NPU 15.1 + 软解 7.0 + 编码 7.2 + 其它 ~4.5 |
| 新的端到端 FPS 预估 | **~20~28 fps** | 处理仍略慢于出帧，**实际需重测** |

**所以「改一行就翻倍」不成立**：处理链路本身需 ~34ms，30fps 下变成**刚好卡在临界点**。
真正的收益是：

1. 摄像头不再是硬上限，**处理链路成为新的瓶颈**；
2. **现在优化处理链路（MPP 硬解 7→1.5ms、硬编 7.2→2ms）第一次变得有意义**——
   在 20fps 上限下这些优化对 FPS 完全无感，现在能真正兑现成帧率提升。

> **这条修正反而让 2.5.4 的优化路线重新成立**：
> MPP 硬解 + 硬编合计可省 ~11ms，34ms → ~23ms，即可稳定吃下 30fps。
> 之前判「MPP 收益只有 5~6ms、不值得」是基于 20fps 上限的错误前提。

##### 2.5.9.6 局限（必须一起引用）

1. 只测「采集+解码」这一段，**接进 preview 后的真实 FPS 未复测**（下一步）。
2. 两台摄像头同型号（HDI Webcam USB），**结论不能外推到其他 UVC 摄像头**——
   换摄像头必须重跑 `--list-formats-ext`。
3. 15/25/10/5 档为何失效未深挖（固件 bug？USB 带宽协商？），只确认 20/30 可用。
4. 已用锁曝光（`exposure_auto=1, absolute=157`）复测，**与自动曝光结果一致**，
   排除 AE 干扰；但未在极暗/极亮环境测。

##### 2.5.9.7 方法论（这次最值钱的一条）

> **「默认值」不是「上限」。**
> 2.5.8 节用 `bench_cam_fps` 测出 20fps 就下结论「物理上限就是 20fps」，
> 而 `--list-formats-ext` 白纸黑字写着支持 30fps。
> 少做的一步是：**在宣布上限之前，先确认所有可调参数都已经调到最大**。
>
> 更隐蔽的是**回读值会骗人**：`cap.get(CAP_PROP_FPS)` 返回 25 时，硬件实际跑的还是 20fps。
> 软件层的「我以为」和硬件的「实际」之间，差了一个实测打点。
>
> **教训**：测系统上限时先问自己——「我测的是真顶到天花板了，
> 还是撞在某个没调开的默认值上？」

### 2.6 MPP 硬解 MJPG → NV12：实测 1.03ms，7.6× 于 OpenCV 软解（2026-10-24）

> 2.5 节定位出「MJPG 软解是第一大瓶颈」后，用 RK3588 MPP 硬件解码器替换。
> **结论先行：硬解 p50 1.03ms（软解 7.76ms，7.6×），并已接进全链路真实闭环验证通过。**

#### 2.6.1 测试条件

| 项 | 说明 |
| :--- | :--- |
| 硬件/系统 | EVM3588-B（RK3588），Debian 11，内核 5.10.110 |
| 输入 | 1280×720 MJPG 静态文件（`/tmp/mppo/a.jpg`，59,976 B），N=200 次 |
| MPP 接口 | `MPP_VIDEO_CodingMJPEG`，advanced 模式，split_parse=1，NV12 输出 |
| 对照组 | `cv::imdecode`（OpenCV 4.5.1 纯 CPU libjpeg，同 N 同图） |
| 计时口径 | **只含 decode（put_packet + get_frame）**，不含 CSC/letterbox/NPU |
| 库版本 | ⚠️ 系统预装 librockchip_mpp.so（2021-05-20）**不可用**（见 2.6.4），
        用 MPP 源码 `/tmp/mppsrc/mpp-develop` 编译的静态库 |

#### 2.6.2 延迟对比

| 实现 | p50 | p95 | p99 | 备注 |
| :--- | ---: | ---: | ---: | :--- |
| **MPP 硬解** | **1.027 ms** | 1.181 ms | — | 200/200 有效帧，978.5 FPS 等效 |
| OpenCV imdecode（软解） | **7.761 ms** | — | — | 同图同 N |
| **加速比** | **7.6×** | | | |

（put_packet 本体 p50=1.015ms，get_frame p50≈0.017ms——耗时几乎全在解码器内部排队）

#### 2.6.3 正确性验证

- **9 张真实图**（校准集 + 实拍）：MPP 输出 NV12 转 RGB 后与 `cv2.imdecode` 参考
  逐像素对比，**Y 通道 PSNR 49.9~77.2 dB，9/9 PASS**（PC 端 `cmp_final.py`）。
- **全链路闭环**：`edgevision_pro_rknn`（MPP硬解→NV12→RGB888 CSC→letterbox→
  RKNNEngineDflFree→BEV 地面投影）：
  - 校准图 real_000.jpg：**person 0.813**（历史 9 图口径 0.8072，一致），
    BEV 距离 5.89 m；全链路 90.8ms（decode 1.70 + CSC 64.7 + letterbox 1.25 + NPU 23.2）
  - COCO 000000000009.jpg：6 检出（0.871/0.803/0.447…），与 eval_dump 分数一致；
    全链路 67.1ms
- 中间结果逐层回归验证：CSC 输出 vs cv2 参考灰度相关性 **1.0000**；
  letterbox buffer 相关性 **0.9995**（通道序 RGB 正确）。

#### 2.6.4 关键坑：系统库与内核驱动版本倒挂（必读）

- 系统预装 `/usr/lib/aarch64-linux-gnu/librockchip_mpp.so.0`（2021-05-20）上，
  `decode_put_packet` 恒返回 **-1012（MPP_ERR_BUFFER_FULL）**，任何参数组合无效；
- 用源码编译库（静态链）**同一份代码一行不改直接通过** → 根因是库与 `mpp_service`
  内核驱动的 ioctl 语义不匹配，不是用法问题；
- 详细排查见 `TROUBLESHOOTING.md` 第 17 条。

#### 2.6.5 全链路耗时分解与剩余瓶颈

| 阶段 | 实测 | 说明 |
| :--- | ---: | :--- |
| MPP 硬解 | **1.0~2.1 ms** | 首帧含开销，稳态 p50 1.03 |
| NV12→RGB888 CSC | **51~65 ms** | ⚠️ 新第一大瓶颈：CPU 读 **uncached DRM 内存**
  （实测 memcpy 仅 188 MB/s）；无 O2 编译再慢 1.55× |
| letterbox 640 | 1.0~3.4 ms | |
| NPU 推理 | 22.5~23.3 ms | core_mask=AUTO |
| 合计 | **67~91 ms** | |

**下一步优化**：① CMake 强制 `CMAKE_BUILD_TYPE=Release`（白捡 1.55×）；
② CSC 走 **RGA 硬件转换**（读 DRM 无惩罚；实测本板 RGA 2.1.0 零拷贝 NV12→RGBA+缩放
2.03ms，但**不支持 full CSC**，颜色偏差 ±13% 待量化）；③ MPP 硬编 JPEG（省 7.2ms）。

#### 2.6.6 局限（必须一起引用）

1. 静态文件输入，**未接真实摄像头流复测**（UVC 出的 MJPG 帧理论上同构）。
2. 9 图 PSNR 验证覆盖校准集+实拍，但**未覆盖暗光/运动模糊**场景。
3. RGA full CSC 缺陷是**本板 2.1.0 用户态库特性**，升级 librga 可能解除。
4. 计时为单次运行稳态统计，无多次冷启动对比。

---

### 2.7 端侧具身 Agent 端到端时延（2026-10-25）

> ⚠️ **口径先讲清**：这一节测的**不是 NPU 推理延迟**，而是**一条自然语言任务的全链路耗时**——
> 包含 N 轮 LLM 推理 + 每轮工具执行（读 sysfs / 连 9000 端口取帧 / 读事件日志）+ 中文生成。
> 与 2.2 节的「单帧推理 15.95ms」**不是同一个量**，不可互相换算或比较。

#### 2.7.1 实测数据（EVM3588-B，Qwen3.5-2B W8A8，RKLLM 1.3.1）

| 任务类型 | 端到端耗时 | 涉及工具数 | 说明 |
| :--- | ---: | ---: | :--- |
| 单工具问答（查温度/查灯态） | **18~40 s** | 1 | 一轮推理 + 一次工具调用 |
| 双工具闭环（查状态→控灯） | **23~37 s** | 2 | 回归 T03/T04/T11 实测 |
| 条件决策（先看画面再决定） | **36~59 s** | 2 | 回归 T08，含视觉取帧 |
| **多步综合巡检**（①硬件状态②告警事件③研判） | **106.5 / 112.2 / 123.9 s** | 4~5 | 三次独立测量 |
| 长上下文边界（800 字指令） | **85~113 s** | 1~2 | 回归 T10 |
| 单轮 NPU 推理（含生成） | **≈10 s 量级** | — | 由总时长/轮数反推，**未独立打点** |

#### 2.7.2 时延构成（诚实说明能拆到什么程度）

- **已独立测量**：工具端单次开销——读 sysfs < 1 ms、读 9000 端口一帧 300 ms 超时上限、
  写 LED + 回读 < 10 ms。相比 LLM 推理可以忽略。
- **未独立打点**：单轮推理的 prefill / decode 分解。当前只有「总时长 ÷ 轮数」的粗估
  （≈10 s/轮），**这是估算不是实测**，引用时必须说明。
- **波动原因**：三次多步演示（106.5 / 112.2 / 123.9 s）差异来自模型每次生成的 token 数不同
  + 工具链长度不同（4 个 vs 5 个不同工具 → 轮数不同），**不是性能抖动**。

#### 2.7.3 局限（必须一起引用）

1. **端侧 2B 模型不适合低延迟交互**——单次任务 20 s 起，只适合「发一句等一会」的巡检场景，
   不适合对话式频繁交互。这是模型规模决定的，不是实现问题。
2. **未测并发**：同一时刻只跑一个 Agent 进程；与 YOLO 视觉服务并发时的时延未测
   （理论上 LLM 会与 9000 端口的 NPU 推理抢核，但当前视觉服务是独立进程常驻）。
3. **未测冷启动**：模型加载（2.8 GB）耗时未计入，本次均为模型已加载后的稳态。
4. 三次多步测量样本量小（n=3），仅作量级参考，不宜当性能指标对外宣传。

#### 2.7.4 复现命令

```bash
# 多步演示（含时延测量与完整 trace）
python rk3588-edge-ai/lab/agent_multistep_demo.py --out-dir _workbench/test_results

# 单条用例（如条件决策 T08）
python rk3588-edge-ai/lab/agent_regression_test.py --only T08 --out-dir _workbench/test_results
```

结果在 `_workbench/test_results/<时间戳>/trace.json` 的 `act2_agent.wall_s` 与 `results.json` 的
`elapsed_s` 字段。

---

### 2.8 编译优化（CMAKE_BUILD_TYPE=Release）：此前全部 CPU 数字都是无优化跑出来的（2026-10-25）

> ⚠️ **口径先讲清**：
> 1. 这节测的是 **CPU 侧代码**（DFL 解码 + NMS）。**NPU 推理时间不受主机编译优化影响**——这是对照组。
> 2. 2.8.3 测的是 `bench_dflfree`（纯推理 + IO 周期 + DFL 解码 + NMS），**不含 CSC / letterbox / JPEG 编解码**；
>    **2.8.7 补测了生产二进制全链路**（含 MPP 硬解 + CSC + letterbox + NPU），两层结论都在下面。
> 3. 全部 `taskset -c 6` **固定大核**测量。不绑核会得出错误结论，见 2.8.6。
>
> **一句话结论**：`bench` 层 DFL 解码 **5.5×**、全链路(②+③) **−14.6%**；
> 生产二进制全链路 **−27.4%（76.93 → 55.84 ms，13.0 → 17.9 FPS）**，其中 CSC 单层 **1.549×**。

#### 2.8.1 问题：构建系统从来没有加过 -O

```
$ grep CMAKE_BUILD_TYPE /root/edgevision/deploy/cpp/build_native/CMakeCache.txt
CMAKE_BUILD_TYPE:STRING=                      ← 空
$ grep CXX_FLAGS .../build_native/CMakeFiles/edgevision_pro_rknn.dir/flags.make
CXX_FLAGS = -std=gnu++17                      ← 没有任何 -O 标志，等效 -O0
```

**后果**：项目此前记录的全部 CPU 侧耗时（MJPG 软解 7.76 ms、letterbox、DFL 解码 3.09 ms、
CSC 51~65 ms）都是在**无优化构建**下测出来的，是悲观值。

#### 2.8.2 改动（`rk3588-edge-ai/edgevision/CMakeLists.txt`，222 行）

| 行号 | 改动 |
| :--- | :--- |
| 17-21 | 未指定 `CMAKE_BUILD_TYPE` 时默认 `Release` |
| 24-29 | 兜底 `CMAKE_CXX_FLAGS_RELEASE = "-O3 -DNDEBUG"`（`CACHE STRING FORCE`，命令行仍可覆盖） |
| 33 | 新增 `option(BUILD_BENCH "..." OFF)`，把 bench 工具纳入同一套编译标志 |
| 45-70 | `check_cxx_compiler_flag` 自动探测 `-mcpu=cortex-a76.cortex-a55` → 失败降级 `-mtune=cortex-a76` → 再降级通用；可用 `-DEVISION_ARCH_FLAGS=none` 关闭 |
| 102-108 | **[集成点]** `if(EXISTS src/mpp_jpeg_encoder.cpp)` 则加入 `COMMON_SOURCES` 并 `-DHAVE_MPP_JPEG_ENCODER`；文件不存在时只打一行 message 不报错 |
| 180-192 | `BUILD_BENCH=ON` 时用同一套标志编 `bench_dflfree` |
| 197-222 | 构建摘要，并在 flags 里没有 `-O` 时打 `CMake Warning` |

**实测生效**（`build_release/CMakeFiles/edgevision_pro_rknn.dir/flags.make`）：

```
CMAKE_BUILD_TYPE        = Release
CMAKE_CXX_FLAGS_RELEASE = -O3 -DNDEBUG
CXX_FLAGS               = -O3 -DNDEBUG -mcpu=cortex-a76.cortex-a55 -std=gnu++17
CXX_DEFINES             = -DENABLE_RKNN -DHAVE_MPP_JPEG_ENCODER -DHAVE_OPENCV
```

#### 2.8.3 A/B 实测（PIN=6 固定大核，6 轮交替 O0/O3，EVM3588-B）

| 口径 | O0（无优化） | O3（-O3 -DNDEBUG -mcpu=a76.a55） | 变化 |
| :--- | ---: | ---: | :--- |
| ① 纯推理 `rknn_run` | 14.79 ~ 14.88 ms | 14.90 ~ 14.95 ms | **−0.3% ~ 0%（对照组，符合预期）** |
| ② IO 周期（set+run+get） | 15.47 ~ 15.56 ms | 15.58 ~ 15.64 ms | 无变化 |
| ③ **DFL 解码 + NMS** | **3.44 ~ 3.51 ms** | **0.62 ~ 0.63 ms** | **5.5× 加速** |
| ④ **全链路（②+③）** | **18.91 ~ 19.06 ms** | **16.21 ~ 16.26 ms** | **省 2.78 ms（−14.6%），52.6 → 61.7 FPS（+17.3%）** |

- 每轮 200 次迭代，6 轮全部落在上表区间内，**波动 < 1%**，重复性很好。
- 6 轮检出框数均为 0（bench 输入是灰图，符合预期）。

#### 2.8.4 二进制体积

| 构建 | `edgevision_pro_rknn` | `edgevision_rknn` |
| :--- | ---: | ---: |
| 无优化（`build_native`，2026-10-24） | 206,256 B | 172,592 B |
| Release `-O3`（不含 MPP encoder） | 75,688 B | 65,792 B |
| Release `-O3`（含 MPP encoder 集成点） | 109,376 B | 99,672 B |

→ 纯优化带来的代码体积缩减 **−63%**（206,256 → 75,688 B）。

#### 2.8.5 为什么"对照组"是这次实验最重要的设计

第 ① 项（纯推理）在 O0 / O3 下差 **< 1%**，证明了两件事：

1. **NPU 时间与主机编译优化无关** —— 符合物理预期，说明两边测的确实是同一个模型同一条路径。
2. **测量本身没有漂移** —— 如果这一层也出现了 >5% 的变化，说明有负载/频率/热漂移干扰，那么第 ③④ 项的差异就不可信。

**方法论**：做 A/B 一定要先设一个**"理论上不该变"的对照组**，它稳了，其他项的变化才能归因。

#### 2.8.6 坑：不绑核时，O0 的 mean 会骗你（这里是 2 倍差异）

| 组 | DFL mean | DFL p50 | DFL p95 |
| :--- | ---: | ---: | ---: |
| **pinned** O0 | 3.44 ~ 3.51 ms | 3.44 ~ 3.48 | 3.48 ~ 3.71 |
| **pinned** O3 | 0.62 ~ 0.63 ms | 0.62 ~ 0.63 | 0.63 ~ 0.64 |
| **unpinned** O0 | **6.38 ~ 8.15 ms** | 3.44 ~ 3.47 | **15.78 ~ 17.20** |
| **unpinned** O3 | 2.71 ~ 2.93 ms | 2.71 ~ 2.89 | 2.73 ~ 3.16 |

unpinned 组 O0 的 **p50 只有 3.45 ms（与 pinned 完全一致），但 mean 被拉到 6.4~8.2 ms，p95 冲到 17 ms**。

**根因**：O0 代码体量大、执行时间长，被 CPU 调度器跨核迁移（以及大小核迁移）打断的次数显著更多；
O3 版执行短平快，受影响小。所以**mean 反映的是调度噪声，不是代码差异**。

**结论：性能测量必须 `taskset` 绑核**，否则长尾会污染均值，甚至把 5.5× 的差异压成 2×。

#### 2.8.7 生产二进制全链路 A/B：把"白捡 1.55×"验成了真数（2026-10-25 补充实测）

2.8.3 测的是 `bench_dflfree`（不含 CSC / letterbox / 图像 IO）。为了回答"**真实生产程序到底快多少**"，
又用**同一张真实 JPEG、同一个模型**，直接跑两个**生产二进制**各 5 次（`taskset -c 6` 绑核）：

```bash
# /root/edgevision/data/calib_v2/real_000.jpg (48220 B, 640x640)
# EV_MODEL=/root/edgevision/data/models/yolov8n_dflfree_rk3588_i8.rknn
taskset -c 6 <build>/edgevision_pro_rknn $IMG
```

| 层 | O0 `build_native`（5 次） | O3 `build_release`（5 次） | 变化 | 判读 |
| :--- | ---: | ---: | :--- | :--- |
| MPP 硬解 decode | 1.108 / 1.279 / 1.279 / 1.302 / 1.280 ms<br>均值 **1.250** | 1.291 / 1.293 / 1.313 / 1.276 / 1.438 ms<br>均值 **1.322** | **+5.8%（无变化）** | **对照组①**：硬件解码，与主机编译优化无关 ✔ |
| **NV12→RGB888 CSC** | 53.143 / 51.747 / 51.569 / 51.564 / 52.058 ms<br>均值 **52.016** | 33.584 / 33.347 / 33.547 / 33.936 / 33.502 ms<br>均值 **33.583** | **1.549× 加速** ⭐ | 这是我们**自己写的定点转换循环**（`mpp_jpeg_decoder.cpp:149-173`），优化直接命中 |
| letterbox（`cv::resize`） | 1.096 / 1.124 / 1.303 / 1.184 / 1.212 ms<br>均值 **1.184** | 1.351 / 1.145 / 1.328 / 1.128 / 1.156 ms<br>均值 **1.222** | **+3.2%（无变化）** | **对照组②**：走 OpenCV 预编译库，我们编译优化动不了它 ✔ |
| NPU + DFL 解码（`run_inference`） | 22.77 / 22.29 / 22.27 / 22.42 / 22.65 ms<br>均值 **22.480** | 19.67 / 20.80 / 19.23 / 19.50 / 19.34 ms<br>均值 **19.708** | **−2.77 ms（−12.3%）** | 与 2.8.3 第 ③ 项的 −2.78 ms **完全吻合**，互相印证 |
| **全链路合计** | 78.11 / 76.44 / 76.42 / 76.47 / 77.20 ms<br>均值 **76.928** | 55.90 / 56.59 / 55.41 / 55.84 / 55.44 ms<br>均值 **55.836** | **省 21.09 ms（−27.4%），13.0 → 17.9 FPS（1.378×）** | |

**为什么这条实测比 bench 更有说服力 —— 两个"不该变"的对照组同时成立**：

| 对照组 | 为什么理论上不该变 | 实测 | 结论 |
| :--- | :--- | ---: | :--- |
| MPP 硬解 | 跑在 `rkvdec` 硬件上，CPU 只负责下发/取帧 | +5.8% | 无变化 ✔ |
| letterbox | `cv::resize` 在 OpenCV 的 `.so` 里，早就编译好 | +3.2% | 无变化 ✔ |

两个走"外部/硬件"的层纹丝不动，而**唯一的自有 CPU 热点（CSC）恰好提速 1.55×** —— 这说明加速
**不是**测量漂移、不是负载波动，而是 `-O3 + -mcpu=cortex-a76.cortex-a55` 真的作用在了我们的代码上。
（±5% 内视为无变化，样本 n=5，同图同模型，检出结果 5/5 完全一致：`person 0.813 → dist 5.89m`。）

> ⭐ **结论**：历史上文档里写的"CMake 加 Release 白捡 1.55×"**是对的**——
> 但成立的**不是全链路，而是 CSC 这一层**（1.549×）；全链路实际收益是 **−27.4%（1.378×）**。
> 引用时请说清层次，别说"全链路提速 1.55×"。

#### 2.8.8 局限（引用时必须一起说）

1. 2.8.7 的 A/B 只在 **640x640 的 `real_000.jpg`** 上做（该图 letterbox scale=1.000，无填充），
   1280x720 输入下 CSC 耗时约翻 2.25 倍，**绝对秒数不能直接外推到 720p**，但**倍率方向一致**。
2. 原始 2.8.3 的 bench 未测 preview 主程序；**2.8.7 已补测生产二进制**，两者结论一致。
   历史上对 preview 的"1.55×"估计现已被实测确认为 **CSC 单层 1.549×**。
3. 测量时 `w4_edgevision_gateway` 常驻（占 CPU ~55%），两组同一负载，**相对差成立**，
   但绝对耗时比空载偏高（空载下两组都会更快）。
4. `bench_dflfree` 的 DFL 解码与生产 `postprocess_dfl_free.cpp` 是同一份源码，
   但 bench 输入灰图（检出 0 框），**NMS 部分负载偏低**，所以第 ③ 项对真实场景是乐观值。
5. n=6（bench）/ n=5（生产 A/B）交替测量，未做统计显著性检验（但组内波动 <1%、差异量级远大于噪声）。
6. **CSC 仍然是全链路第一瓶颈**（O3 下 33.58 ms 占 60%）：编译优化只削掉了它 1/3 的时间，
   要真正打下去得换 **RGA 硬件转换**（见 2.6 节末尾和 TROUBLESHOOTING 第 24 条）。

#### 2.8.9 复现命令

```bash
# ① 全新目录验证默认 Release（不传任何 -DCMAKE_BUILD_TYPE）
rm -rf /root/lead_build_check && mkdir -p /root/lead_build_check
cd /root/lead_build_check
cmake /root/edgevision/deploy/cpp -DCROSS_COMPILE_RK3588=ON
make -j8
grep CXX_FLAGS CMakeFiles/edgevision_pro_rknn.dir/flags.make
grep CXX_DEFINES CMakeFiles/edgevision_pro_rknn.dir/flags.make

# ② 生产二进制全链路 O0 vs O3（2.8.7 那张表）
export EV_MODEL=/root/edgevision/data/models/yolov8n_dflfree_rk3588_i8.rknn
export LD_LIBRARY_PATH=/root/edgevision/deploy/cpp/3rdparty/rknn_api/lib:/root/edgevision/third_party/mpp/lib
IMG=/root/edgevision/data/calib_v2/real_000.jpg
for i in 1 2 3 4 5; do
  taskset -c 6 /root/edgevision/deploy/cpp/build_native/edgevision_pro_rknn  $IMG | grep -E 'CSC|Letterbox|DONE'
  taskset -c 6 /root/edgevision/deploy/cpp/build_release/edgevision_pro_rknn $IMG | grep -E 'CSC|Letterbox|DONE'
done
```

---

### 2.9 MPP 硬件 JPEG 编码评估：结论是"本板不值得用"（负结论，2026-10-25）

> ⚠️ **这是一条负结论**。它的价值不在于"优化成功"，而在于**用数据把一个写在路线图上的
> 假设否掉了**，并且给出了可复现的量化依据。

#### 2.9.1 为什么要做

2.5 节实测：`cv::imencode(".jpg", ..., quality=80)` 耗时 **7.1~7.2 ms，占单帧 14%**
（`rk3588-edge-ai/lab/edgevision_preview_real.cpp:346-347`）。既然 MPP **硬解**能做到
p50 1.03 ms（7.6× 于软解，见 2.6 节），**硬编**理论上也该快——路线图里因此写了"MPP 硬编省 7.2ms"。

#### 2.9.2 结论先行

**MPP JPEG 硬编在本板比 OpenCV 软编更慢（1.07~1.16×）**，唯一真实优势是 CPU 占用降到约 1/12。
**建议：从路线图划掉"MPP 硬编省 7.2ms"，CPU 侧优化转去做 RGA CSC。**

#### 2.9.3 速度对照（1280×720，N=200，2 轮）

> 下表用 **Lead 独立复跑**的保守数字（首次报告为 7.72 vs 6.65 = 1.16×，复跑 7.24 vs 6.65 = 1.09×，
> 趋势一致，差异来自板上负载波动；对外引用取保守值）。

| 指标 | MPP 硬编 qf80 | OpenCV 软编 q80 | 硬/软 |
| :--- | ---: | ---: | ---: |
| mean | **7.24 / 7.20 ms** | **6.65 / 6.70 ms** | **1.07 ~ 1.09×（更慢）** |
| p95 | 9.62 / 10.82 ms | 6.72 / 6.71 ms | 1.43 ~ 1.61× |
| p99 | 11.09 / 11.46 ms | 6.74 / 6.72 ms | 1.65 ~ 1.71× |
| **CPU 占用** | **8.2 ~ 8.3%** | **99.7%** | **0.08×** |
| **每帧 CPU 时间** | **0.59 ms** | **6.64 ms** | **0.09×** |

其他口径：

| 场景 | 硬编 | 软编 | 结论 |
| :--- | ---: | ---: | :--- |
| 640×640 三轮 | 3.40 ~ 3.59 ms | 3.00 ms | 1.13 ~ 1.20×，硬编更慢 |
| 分辨率扫描 64×64 ~ 960×540 | — | — | **全部档位硬编更慢，没有赢的** |
| 4 路并行（NT=4） | 1.573 ms/帧（635.8 FPS） | **0.838 ms/帧（1192.9 FPS）** | **软编快 1.88×** |
| 端到端（输入为 BGR） | — | — | 硬编还要多付 BGR→NV12 转换 1.75~4.37 ms，整体慢 **1.42~1.81×** |

#### 2.9.4 为什么慢：延迟模型

对分辨率扫描做线性拟合：

```
硬编 t(ms) ≈ 0.35 + 7.0e-6 × 像素数
软编 t(ms) ≈ 0    + 7.5e-6 × 像素数
```

**每像素算力两者打平（硬编甚至略优），但硬编每帧固定多付 0.35 ms 的
ioctl 提交 + 中断往返开销。** 分辨率越小，这 0.35 ms 占比越高，所以 64×64 那档硬编输得最多；
1280×720 时固定开销被摊薄，差距缩到 1.07×。

4 路并行那档输得更惨（1.88×），因为**软编能吃满 8 个 A76/A55 核，硬编只有 4 个 jpege 硬件核**。

#### 2.9.5 正确性：合格的（如果将来场景需要，这套代码是可用的）

| 口径 | 硬编 qf80 | 软编 q80 | 差 |
| :--- | ---: | ---: | ---: |
| Y-PSNR（640×640，9 张真实图均值） | **42.46 dB** | 44.34 dB | −1.88 dB |
| BGR-PSNR（同上） | **44.19 dB** | — | — |
| Y-PSNR（1280×720） | **49.27 dB** | — | — |
| BGR-PSNR（1280×720） | **50.33 dB** | — | — |

- 9/9 张全部 ≥35 dB；逐图 BGR-PSNR 46.86 / 46.55 / 45.27 / 46.25 / **35.66** / **37.33** / 46.01 / 45.96 / 47.79 dB
  （后两张低是因为图本身高频，软编同期也只有 35.70 / 37.37 dB）。
- `file` 认证：`JPEG image data, JFIF standard 1.02, ..., baseline, precision 8, 640x640, components 3`；
  首字节 `FFD8 FFE0`、尾字节 `FFD9`。

**"真的走了硬件"的实证**（不是软回退）：

```
跑 bench 前  fdba0000.jpege-core 42/44/46/48 中断数 = 21485 / 2735 / 1566 / 820
跑 bench 后                                        = 25038 / 3438 / 1953 / 987
增量                                                = +3553 / +703 / +387 / +167
其余 jpege / rkvenc / rkvdec 中断数全部 0 变化
```

#### 2.9.6 CPU 优势在什么场景才有意义

单路 30 fps：软编每帧 6.64 ms，占一个核的 20%（6.64/33.3），**CPU 根本不是瓶颈**，
硬编省下来的 6 ms CPU 换不回 0.6 ms 的延迟损失。

多路场景才可能翻转：4 路并发时软编要吃满 4 个核，硬编只占 33% 的一核 + 4 个 jpege 硬件核。
**但前提是 CPU 已经被别的工作（CSC、letterbox、后处理）榨干到多核不够用**——
本项目单路/双路场景不成立。

#### 2.9.7 局限

1. 测量时 `w4_edgevision_gateway` 常驻占 CPU ~55%（任务约束不停服务）。硬编受 CPU 竞争影响**更大**
   → **真实空载下软编的优势只会更大**，这里的 1.07× 是偏保守的。
2. 输入是 NV12（与硬解输出对齐，方便零拷贝）；若从 BGR 开始算，硬编还要加转换税（见上表）。
3. 只测了 4 个 jpege 核；未测与 NPU / VPU 同时满载时的互相抢资源。
4. 未测长跑稳定性（>10 万帧）。

#### 2.9.8 复现命令

```bash
# 板上
cd /root/edgevision/deploy/cpp/bench
g++ -O2 -std=c++17 bench_jpeg_encoder.cpp ../src/mpp_jpeg_encoder.cpp \
    -I../include -I/root/edgevision/third_party/mpp/include \
    -L/root/edgevision/third_party/mpp/lib -lrockchip_mpp \
    -Wl,-rpath,/root/edgevision/third_party/mpp/lib \
    -I/usr/include/opencv4 -lopencv_core -lopencv_imgcodecs -lopencv_imgproc \
    -o bench_jpeg_encoder

# 参数: <图目录> <迭代次数>
./bench_jpeg_encoder /root/edgevision/data/calib_v2 200

# 验证"真的走硬件": 跑前后各看一次中断计数
cat /proc/interrupts | grep jpege
```

**代码位置**：`edgevision/{include/mpp_jpeg_encoder.h, src/mpp_jpeg_encoder.cpp, bench/bench_jpeg_encoder.cpp}`，
完整证据 `edgevision/benchmark/mpp_jpeg_encoder_evidence.md`。

---

### 2.10 车载道路实景实时看板（mp4 循环 → 3D 线框 + BEV 雷达 → MJPEG over HTTP，2026-10-26）

> **口径先讲清**：
> 1. 这节测的是**整机实时看板**（`edgevision_dashboard`），输入是**视频文件循环**（`data/videos/highway_traffic.mp4`），
>    **不是**摄像头；所以「capture」段只是 `cv::VideoCapture` 从 mp4 解一帧 H.264，没有 V4L2 采集与 UVC 曝光延迟。
> 2. 全部为 `build_release`（`-O3 -DNDEBUG -mcpu=cortex-a76.cortex-a55`）产物，**未绑核**（看板要喂 4 个线程：
>    主循环 + HTTP accept + 每连接一线程，绑核反而失真）。这与 2.8 节 `taskset -c 6` 的口径**不同，不可混用**。
> 3. 测量期间板上 `edgevision.service`（9000 网关，占 `/dev/video81`，CPU ~55%）与
>    `w4_edgevision_preview_real`（8080）**仍在运行**，即这是一个**带背景负载**的数字，空载只会更好。
> 4. 单帧各段来自 `steady_clock` 打点，与 `/api/stats` 返回的字段**同一份数据**（不是另算一遍）。

#### 2.10.1 结论先行

| 指标 | 实测 | 说明 |
|---|---|---|
| 输出分辨率 / 编码 | **1280×720 / MJPEG(JPEG q80)** | 1080p@30 需 6.5 MB/s，浏览器与校园网扛不住 |
| 端到端帧率 | **24~27 fps**（200 样本 p50 = 25.71 fps；10s 验收窗口 271 帧 = 27.08 fps） | 差源视频 30 fps 约 12~20% |
| 单帧全链路 | **p50 38.90 ms / p95 42.03 ms / p99≈45 ms** | `total_ms`，不含 loop 节流 |
| 每帧真实 3D 目标 | **4~11 个，p50 8 个** | 正好落在用户期望的「7~8 辆车」 |
| JPEG 帧大小 | **p50 144 KB / p95 150 KB** | 换算带宽 ≈ **3.7 MB/s**@25.7fps |
| 视频循环 | 267 帧/圈 ≈ 8.9 s，**实测已连续跑过 100+ 圈**（`loop_index` 122→123） | 真循环，不是拼帧 |

**关键判断：瓶颈在 CPU 侧的「预处理 + JPEG 编码」而不是 NPU。**
NPU 16.39 ms 只占 42%，而 `prep 7.84 + encode 7.55 = 15.39 ms` 占了 40%，
两者相加已经把 33.3 ms 的源帧周期吃满 → **这就是达不到 30 fps 的直接原因**。

#### 2.10.2 分段延迟（200 样本，`/api/stats` 直采）

| 阶段 | min | p50 | p95 | max | 占 p50 全链 |
|---|---:|---:|---:|---:|---:|
| capture（mp4 解一帧 H.264，1080p） | 5.23 | **5.42** | 5.55 | 5.70 | 13.9% |
| prep（resize 720p + letterbox 640 + BGR→RGB + 跨类别去重 + BEV 投影） | 5.00 | **7.84** | 10.78 | 15.05 | 20.2% |
| npu（`rknn_run` + DFL 解码 + NMS） | 16.11 | **16.39** | 16.79 | 19.28 | 42.1% |
| └ decode（DFL 解码 + NMS，含在 npu 内，单列） | 0.66 | **0.69** | 0.71 | 0.74 | 1.8% |
| draw（3D 框 + BEV 雷达 + HUD，720p） | 1.26 | **1.58** | 1.78 | 1.89 | 4.1% |
| encode（`cv::imencode` JPEG q80，720p） | 7.45 | **7.55** | 7.63 | 7.74 | 19.4% |
| **total** | 35.81 | **38.90** | 42.03 | 46.20 | 100% |

> ⚠️ `prep_ms` 的取值范围很宽（5.00~15.05）而 p95=10.78 —— 因为这段是**纯 CPU**且没有绑核，
> 会被 `edgevision.service`（3 核 NPU 网关）抢 CPU。这与 2.8.6 的教训同源：**CPU 段不绑核，长尾会污染均值**。
> NPU 段反而最稳（16.11~19.28），因为它不在 CPU 上跑。

#### 2.10.3 与「单张图」链路的对照（同一个模型、同一份视频）

| 项目 | 单张 jpg 版（`edgevision_pro_rknn`） | 实时看板（`edgevision_dashboard`） |
|---|---|---|
| 输入 | 单张 1080p jpg，**MPP 硬解** | mp4 循环，**OpenCV 软解 H.264** |
| 解码耗时 | 1.25~1.32 ms（MPP） | **5.42 ms**（libavcodec） |
| CSC | 33.58 ms（1080p 全分辨率 CPU CSC） | **不需要**（先 `cv::resize` 到 720p 再在 640 上 `cvtColor`） |
| 输出 | `imwrite` png（不计时） | `imencode` jpg 720p **7.55 ms** |
| 全链路 | 55.84 ms / 17.9 FPS（`taskset` 绑核） | **38.90 ms / 25.7 FPS**（不绑核） |

**这张表解释了一件事：看板比单张版快，不是因为它更优化，而是因为它「少干了一件事」——**
单张版在 1080p 全分辨率上做 CSC（33.58 ms），看板先把图缩到 720p 再算，等于把这块成本整个砍掉。
**这是分辨率选择带来的收益，不能算成算法优化。**

#### 2.10.4 为什么输出降到 720p

| 输出分辨率 | `imencode` q80 | 单帧字节 | 25 fps 所需带宽 |
|---|---:|---:|---:|
| 1920×1080 | 18.90 ms | 218 KB | **5.5 MB/s** |
| **1280×720** | **7.51~7.55 ms** | **144 KB** | **3.7 MB/s** |

1080p 输出的话，光编码就 18.90 ms，加上 NPU 16.39 + capture 5.42 = 40.7 ms，**必然掉到 20 fps 以下**，
且 MJPEG 不吃帧间压缩，带宽随分辨率线性涨。720p 是「画质够看清 3D 框贴不贴车身」与「帧率 + 带宽」的折中点。

#### 2.10.5 端到端验收（`scripts/verify_bev_dashboard.py`，PC 侧对板端跑）

```
[PASS] 1. 页面外壳 GET /          HTTP 200, text/html, 39481 字节, 含 /api/stats
[PASS] 2. 指标接口 GET /api/stats  frame_id 1304 -> 1330 (Δ+26), pipeline_fps 26.20,
                                  npu_ms 16.42, total_ms 38.17, objects_3d/total 8/8
[PASS] 3. 单帧快照 GET /snapshot   144152 字节, SOI/EOI 齐, 与 stats.jpeg_bytes 比 1.00
[PASS] 4. 实时流 GET /stream      271 帧 / 10.01 s = 27.08 fps,
                                  缺 Content-Length 0 个 / CL 不符 0 个 / 非法 JPEG 0 个
[PASS] 5. 并发可用性              拉流中并发 /api/stats 33.7 ms
[PASS] 6. 帧内容变化性            271 帧 → 271 个不同 crc32（0 个重复）
```

**第 6 项是这套验收的核心**：只看「收到 271 帧」不能证明它不是把同一张图重发 271 次，
必须比对**内容哈希**。271/271 全不同 + 长度区间 [137986, 150788] 有波动 → 是真流。

#### 2.10.6 跨类别去重：class-aware NMS 的副作用（实测数据）

DFL-Free 的 NMS 是 **class-aware**（不同类别互不抑制，见 `postprocess_dfl_free.cpp`），
于是一辆被模型同时判成 car / truck / bus 的车会输出**三个几乎重合的框**，画出来就是「一辆车套三种颜色的 3D 框」。

真实样本（`hf_240` 帧）：
```
truck 0.348  bbox=(977,603,1066,694)
bus   0.287  bbox=(975,601,1064,693)   ← IoU ≈ 0.96
car   0.266  bbox=(980,604,1066,693)
```
看板在投影前加了**跨类别 IoU 去重**（阈值 0.65，保留分数最高的类别），
实测丢弃率 **≈ 0.18 个框/帧**（200 样本累计 539 个 / 3019 帧；长跑样本 6047 个 / 33080 帧，比例一致）。

> 为什么不在 `postprocess_dfl_free.cpp` 里直接改 NMS？因为那是**精度评估在用的公共组件**，
> COCO mAP 的口径（0.6087 / 0.6002，见 2.4 节）就是按 class-aware NMS 算的。改它会**让已有指标全部失效**。
> 所以去重放在看板自己的业务层，不动评估链路 —— **口径隔离优先于代码复用**。

#### 2.10.7 局限（引用时一起说）

1. **达不到源视频 30 fps**：实测 24~27 fps，播放速度约为原速的 82~90%。要说「准实时」而不是「30fps 实时」。
2. **输入是视频文件不是摄像头**：capture 5.42 ms 是 libavcodec 解 H.264，换成 UVC 摄像头后这一段会变成 V4L2 采集（历史实测 33.33 ms/帧 = 30fps 上限），整条链路需要重测。
3. **H.264 是软解**：没有走 MPP 硬解（MPP 的 AVC 路径没实现，现有 `mpp_jpeg_decoder.cpp` 只有 MJPEG）。所以 5.42 ms 是 CPU 成本。
4. **24~27 fps 是在带背景负载下测的**（9000 网关 + 8080 预览常驻），空载会更高，但**没有单独测空载**，不要报一个没测过的数。
5. **3D 框依赖单目尺寸先验**（车 L4.5/W1.8/H1.5 m）+ 假设路面水平、相机俯仰 3.5°、安装高 1.50 m。这些是**估的参数不是标定值**，距离误差没有真值对照，绝对精度不可信（相对变化趋势可信）。
6. **没有目标跟踪**：每帧独立检测，所以「同一辆车」在不同帧的 `#idx` 编号不连续，BEV 雷达上的方块靠位置连续性肉眼跟随，不是 ID 跟踪。

#### 2.10.8 复现命令

```bash
# 板上编译（Release）
cd /root/edgevision/deploy/cpp
cmake -S . -B build_release -DCMAKE_BUILD_TYPE=Release -DCROSS_COMPILE_RK3588=ON
cmake --build build_release --target edgevision_dashboard -j4

# 板上运行（默认 8090，读 data/videos/highway_traffic.mp4 循环）
cd /root/edgevision
./deploy/cpp/build_release/edgevision_dashboard --port 8090 \
    --video data/videos/highway_traffic.mp4 \
    --width 1280 --height 720 --quality 80

# PC 侧浏览器
#   http://<board-ip>:8090

# PC 侧端到端验收（纯标准库，6 项检查）
EDGEVISION_BOARD_HOST=<board-ip> python scripts/verify_bev_dashboard.py \
    --host <board-ip> --port 8090 --seconds 10 --min-fps 8

# 采 200 个 /api/stats 样本算 p50/p95（本文件 2.10.2 的数据来源）
#   见 docs 内联脚本逻辑：每 50ms 拉一次 /api/stats，取 total_ms 等字段排序
```

**代码位置**：
`edgevision/pipeline/edgevision_dashboard_main.cpp`（主程序，783 行）、
`edgevision/pipeline/bev_render.hpp`（共享渲染层，header-only）、
`edgevision/web/dashboard.html`（前端，1270 行，零外链）、
`scripts/verify_bev_dashboard.py`（验收脚本，969 行，纯标准库）。

---

### 2.11 语音链路：ASR / TTS 板端实测（EVM3588-B，2026-10-29）

> **口径先讲清**：
> 1. **全部 CPU 推理，不占 NPU**（与 2.2/2.3 的 NPU 口径无交集，不能相加成"总负载"）。
> 2. ASR/TTS 都是 **sherpa-onnx v1.12.12 linux-aarch64 static** 包，`num_threads` 见各表，**未绑核**。
> 3. 测量期间板上 `edgevision.service`（:9000 网关）+ `edgevision_dashboard`（:8090）**同时运行**，
>    即这是**带背景负载**的数字；背景负载为空时只会更好。
> 4. **RTF** = 推理耗时 / 音频时长，越小越快；RTF < 1 即快于实时。
> 5. 全部输出来自真机逐条运行，原始记录见 `docs/tech_notes/VOICE_ASR_PLAN.md` 第 6 节。

#### 2.11.1 ASR（Paraformer-zh-small int8，78 MB，2 线程）

| 音频 | 时长 | 耗时 | RTF | 备注 |
|---|---:|---:|---:|---|
| 0.wav | 5.611 s | 0.132 s | **0.024** | 普通话 |
| 1.wav | 5.153 s | 0.120 s | **0.023** | 普通话 |
| 2-zh-en.wav | 8.100 s | 0.186 s | **0.023** | 中英混说 |
| 3-sichuan.wav | 7.835 s | 0.196 s | **0.025** | 四川话 |
| 4-tianjin.wav | 7.809 s | 0.191 s | **0.024** | 天津话 |
| 5-henan.wav | 7.990 s | 0.181 s | **0.023** | 河南话 |
| 8k.wav | 4.524 s | 0.105 s | **0.023** | 8 kHz 窄带 |

**结论：RTF 稳定 0.023~0.025，即比实时快约 40 倍**，7 条识别文本全部可读（含方言）。

**环境结论（踩坑）**：sherpa-onnx 预编译 **shared** 包要求 `GLIBCXX_3.4.29`，
板上 `libstdc++` 最高只有 **3.4.28**（GLIBC 2.31 / g++ 10.2.1）→ **必须用 static 包**。
文件名没有 `-cpu` 后缀，写成 `-static-cpu` 会 404。

#### 2.11.2 TTS（vits-zh-fanchen-C，116 MB）线程消融

同一句「你好，我是端侧智能体，当前开发板温度三十七度。」（输出 16 kHz 单声道）：

| threads | Elapsed | Audio | RTF |
|---|---:|---:|---:|
| 1 | 12.372 s | 6.217 s | 1.990 |
| 2（默认） | 6.951 s | 7.094 s | 0.980 |
| **4** | **3.903 s** | 6.917 s | **0.564** |
| 6 | 4.228 s | 6.230 s | 0.679 |

**4 线程最优**（A76 只有 4 个大核，6 线程反而退步）—— 与 2.8 节「大核只有 4 个」的硬件事实一致。

**正确性闭环**：把 TTS 生成的 wav 再喂回 ASR，识别回「你好我是端测智能体当前开发版温度三十七度」，
与原文只差两个同音字（端侧→端测、开发板→开发版）→ 合成语音清晰可懂。

#### 2.11.3 常驻 TTS 服务把固定加载开销摊掉

`sherpa-onnx-offline-tts` 是**一次性进程**，每次 `fork/exec` 都要重读 116 MB 模型、
建 ONNX Runtime session、解析 2.4 MB lexicon：

| 方式 | 15 字一句 | 拆解 |
|---|---:|---|
| `fork/exec` 一次性进程 | **≈ 5.5 s** | 3.70 s 加载 + 1.8 s 合成 |
| `edgeagent/voice/tts_daemon.cpp` 常驻（AF_UNIX） | **≈ 1.8 s** | 只剩合成时间 |

**3.70 s 是与文本长度无关的纯 CPU 开销（热页缓存下同样 3.70 s，不是磁盘 IO）** →
常驻化收益 **3.06×**。`voice_gateway.cpp` 优先走 daemon，不可用时才降级回 `fork/exec`。

**分句播报**：长文本按标点分段独立合成再播（`max_num_sentences=0` 内部切句更快，80 字 9.9 s vs 11.5 s），
第一段 3~4 s 就能出声，不必等整段合成完（80 字整段要 13 s）。

#### 2.11.4 板载 ES8388 播放的三个硬约束（都是实测失败后定位的）

| 约束 | 现象 | 解法 |
|---|---|---|
| **不支持 16 kHz** | `set_params: Unable to install hw params`；16000 必失败，44100/48000 正常 | 重采样到 48 kHz |
| **只收双声道** | `Channels count non available` | 单声道复制成两路 |
| **`plughw` 插件失效** | `plughw:2,0` 仍报 `CHANNELS: 1` 装不上 | 手动转换，别指望 ALSA 插件 |

**音量是隐藏陷阱**：`PCM Volume` **150（−21 dB）实测完全听不到**，192（0 dB）正常，175（−8.5 dB）舒适
→ 排查时极易误判成「通路上不通」。
**另一条假线索**：`aplay ... | head -N` 会在 head 读够行数后关闭管道，播放进程收到 **SIGPIPE 提前退出**，
表现成「0.02 秒就播完了」。
**有效诊断法**：播放期间读 `/proc/asound/card2/pcm0p/sub0/status`，`state=RUNNING` 且 `hw_ptr` 在推进
→ 数据真的在送时钟，问题只可能在**模拟侧**（音量/耳机/插孔），不必再查软件。

**正确播放协议**：TTS(16 k 单) → 3 倍线性插值(48 k) → 复制双声道 → `aplay -D hw:2,0`。

#### 2.11.5 端到端时延与三轮优化叠加（2026-10-30）

**播报侧优化链**（每一轮独立生效，可叠加）：

| 阶段 | 首字延迟 | 整段播完 | 关键改动 |
|---|---:|---:|---|
| 最初：整段合成 | 13 s | 31 s | — |
| ① 分段播报 | 5 s | 40 s | 按句切分；**首段刻意切短**（它决定用户等多久），后续段放长 |
| ② + TTS 常驻（见 2.11.3） | **1 s** | **28 s** | 每段不再付 3.7 s 加载 |

> ① 让总时长反而变长（40 s），因为每段都要重启进程、重载 116 MB 模型；
> ② 把这笔钱省掉后，总时长比最初（31 s）还短。

**Agent 侧三轮优化**：

| 指标 | 改前 | 改后 | 机制 |
|---|---:|---:|---|
| 工具调用轮数（"你好"） | 5 | **0** | sys_prompt 从「必须先调全部感知工具拿全量数据」→「只调能直接回答本问题的那一个」 |
| 工具调用轮数（"温度多少"） | 5 | **1** | 同上 |
| 回答长度 | 877 B | **52~141 B** | 语音场景硬约束：2 句 / 40 字内 |
| 首轮响应 | 28 s | **1 s** | 启动预热 + `rkllm_clear_kv_cache(handle, 1, ...)` 保留 system prompt 的 KV |
| 后续每轮 | 68 s | **9~10 s** | KV cache 复用 |

**完整交互时延分解**（当前状态，NPU 独占时）：

```
说完话 → 0.5 s   VAD 判静音
       → 0.1 s   ASR 识别（RTF 0.023）
       → 9~10 s  Agent 推理（预热后，KV cache 命中）
       → 1 s     TTS 首段合成（常驻，无加载开销）
       → 🔊 出声 —— 合计约 11 s
```

**软唤醒**：放弃 KWS（它与 ASR 抢麦克风，切换一次要重载 ASR 模型 4 s，喊完还得干等），
改常驻 ASR 文本匹配：关键词「小瑞」+ 5 个同音字容错（瑞/锐/晓瑞/睿/蕊），唤醒后 10 s 激活态。
唤醒本身**零额外延迟**（ASR 本来就在识别），代价是未唤醒时仍在听。

**意图路由（2026-10-31 上线）**：6 类高频问题绕开 LLM，直接读 sysfs / systemctl：

| 问题类型 | 走 LLM | 走快速通道 | 说明 |
|---|---:|---:|---|
| 温度查询（"温度多少"） | 10~11 s | **< 0.1 s** | 读 thermal_zone |
| LED 状态（"灯什么状态"） | 10~11 s | **< 0.1 s** | 读 trigger + 占空比 |
| LED 控制（"关灯/改心跳"） | 10~11 s | **< 0.1 s** | 写 sysfs |
| 时间查询（"现在几点"） | 10~11 s | **< 0.1 s** | 本地 `date`，不联网 |
| 告警查询（"有告警吗"） | 10~11 s | **< 0.1 s** | 读巡检快照 |
| 服务启停（"打开看板"） | 11 s | **3 s** | 等 `systemctl` 确认状态 |

判据：**只匹配明确无歧义的说法**。"温度多少" √；"设备怎么样" ✗ → 交回 LLM。
误判的代价比慢更大——用户听到一个"很快但答非所问"的回答，比多等 10 秒糟得多。

**参数扫描（2026-10-30 夜，`bench_params.sh` 自动跑）**：

| 编译 flag | max_context_len | prefill | decode |
|---|---|---:|---:|
| -O2 | 8192 | 1886 ms | **7 tok/s** |
| -O2 | 4096 | 1863 ms | **7 tok/s** |
| -O3 | 8192 | 1887 ms | **7 tok/s** |
| -O3 | 4096 | 714 ms（缓存命中，不算数） | **7 tok/s** |

结论：**decode 恒 7 tok/s，编译优化与上下文长度对吞吐无影响**。
2 GB 权重 × 7 tok/s = 14 GB/s，已接近 NPU 可用带宽——CPU 侧的微调都是噪声。

#### 2.11.6 局限（引用时一起说）

1. **端到端数字只在 NPU 独占时成立**：2.11.5 的 11 s 是「停掉 `edgevision.service`、Agent 独占 NPU」的口径；
   与网关同跑时 Agent 单次回复会从 ~5 s 劣化到 **39 s**，整链路随之过 40 s。**引用这个数字必须带上前提**。
2. **软唤醒不是严格的唤醒词门控**：它仍在持续识别（RTF 0.023，CPU 约 3%），只是不含关键词就不响应、不播报。
   若隐私是硬需求，需改用 KWS——但官方模型与 v1.12.12 的 KWS runtime 不兼容（缺 `attention_dims` 元数据），
   实际可用组合是 **v1.11.0 runtime + 2024-01 模型**，见 TROUBLESHOOTING 第 33 条。
3. **重采样仍是最简实现**：`wav_convert_to_spk` 是手写 3 倍线性插值（16 kHz → 48 kHz）+ 声道复制，
   **未做抗混叠滤波**，音质上限受此约束（听感可接受，但严格意义上是粗糙重采样）。
4. **这是 CPU-only 的语音，和 NPU 上的 LLM 抢的是 CPU 大核**：TTS 4 线程跑满 4 个 A76 时，会拖慢同机
   其他 CPU 侧任务（如看板 `prep`/`encode` 段），**未做大核争用对照测量**。
5. **ASR 用官方 test_wavs 而非自录板端麦克风语料**：识别质量数字不能等同于「板载麦克风实景可用度」，
   实景只有「切出 26 段」这一项证据。
6. **未做延迟/吞吐的重复采样统计**：ASR 7 条、TTS 各档位只跑一次，没有 p50/p95。
   RTF 0.023 与 0.564 的**量级结论可信**（与实时差 40× / 差 1.8×），但**精确到小数点后的比较不可信**。

**复现**：见 `docs/tech_notes/VOICE_ASR_PLAN.md` 第 6 节（含全部命令与真机输出）。
代码：`edgeagent/voice/tts_daemon.cpp`（常驻 TTS）、`edgeagent/voice/voice_gateway.cpp`（编排网关）、`edgeagent/voice/voice_start.sh`（启停）。

---

### 2.12 ESP32-S3 SG90 云台执行器:PWM 波形与链路验证(2026-11-03)

**为什么有这一节**:EVM3588-B **没有任何 PWM 引出**(也无 40Pin GPIO),Linux 非实时内核
也做不出稳定 50Hz 方波。所以云台执行器放在一颗 **ESP32-S3 N16R8** 上(ESP-IDF v6.0.1,
`LEDC_LOW_SPEED_MODE` + `LEDC_TIMER_14_BIT`)。本节记录的是**这条链路到底通没通的判据**,
不是性能数字。

#### 测量口径声明(重要)

**测的不是舵机转了多少度,而是"引脚上真实输出了什么波形"。**
没有示波器,所以用**回环自测**:把 GPIO 同时开输入(`gpio_input_enable`,只开输入、
不动输出矩阵),用 `GPIO_INTR_ANYEDGE` + `esp_timer_get_time()` 微秒时间戳记录每个边沿,
在 ISR 里累加脉宽/周期,再打印统计量。

> 这测的是 **pad 上真实的电平**(输入路径读的就是 pad),所以能代表舵机收到的信号。
> 但它**不能**代表舵机机械上是否真的转了——那要靠肉眼/自锁力矩判断。

#### 实测数据

| 项目 | 命令 | 实测输出 | 判定 |
| :--- | :--- | :--- | :--- |
| 中位脉宽 | `P 0 0` → `R 14` | `pw_avg=1499us pw_min=1499 pw_max=1499` | 理论 1500us,**偏差 −1us** |
| 脉宽周期 | 同上 | `per_avg=20000us` | 理论 20000us = **50.00 Hz** |
| 满量程正 | `P 45 0` → `R 14` | `pw_avg=2000us` | 45/90×1000+1500 = **2000us,逐位一致** |
| 满量程负 | `P -35 0` | 命令回 `OK -35.0 0.0` | 角度钳位在 ±90 / ±45 内 |
| 边沿计数 | `R` 每秒报告 | `n` 每次约 +30 | 与 50Hz 自洽 |
| **测量链路自检**(对照实验) | `N 14`(300ms 翻转)+ `R 14` | `per_avg=599993us` | 理论 600000us,**偏差 −7us(−0.001%)** |

**对照实验为什么必须做**:`R` 报 `edges=0 NO_SIGNAL` 时,既可能是"引脚没波形",
也可能是"测量代码本身坏了"。喂一个已知频率的方波进去(300ms 翻转 → 周期 600ms),
实测 `per_avg=599993us`,才能把这两种可能分开。
**没有对照的阴性结果不可用于归因。**

#### 故障态与修复态对照(同一判据)

| 状态 | `R 14` 输出 | 结论 |
| :--- | :--- | :--- |
| 修复前(矩阵路由被 `gpio_set_direction` 抹掉) | `edges=0 NO_SIGNAL` | 引脚恒低电平,**零个边沿** |
| 修复后 | `edges=60 pw_avg=1499us per_avg=20000us` | 标准舵机信号 |
| 舵机供电接通前 | 摇臂可拨动(无保持力矩) | 只有信号、没有电 |
| 舵机供电接通后 | 摇臂**自锁**(捏不动) | 电 + 有效 PWM 同时到位 |

#### 端到端控制验证

`P ±35 0` 交替,间隔 0.85s,持续 18 秒 → **24 条命令全部回 `OK`**,
舵机全程跟随,`S 0.0 0.0 1` 回中成功。串口零错误。

#### 局限(引用时必须一起说)

1. **没有示波器交叉验证**:所有波形数字都来自 ESP32 自己的边沿中断测量。
   虽然做了 300ms 方波对照(偏差 −0.001%),但**未与外部仪器比对过绝对精度**。
2. **只测了一个舵机(PAN 轴)**:TILT 轴(GPIO15)未接舵机实测,双轴同动未验证。
   双 SG90 同时动作峰值约 2.8A,需要独立 5V 电源,**尚未做双轴供电实测**。
3. **未测舵机机械角度精度**:只验证了脉宽正确(2000us 对应 45°),
   **没有用量角器测实际转过的角度**。SG90 标称精度 ±1°,未验证。
4. **未接 RK3588**:本节全部测试是 PC ↔ ESP32 直接串口。视觉闭环
   (9000 端口检测框 → 云台角度)尚未跑通,需改用 ESP32 的 `COM` 口
   (CH343 转 UART0),因为该板内核**没编 `CONFIG_USB_ACM`**,原生 USB CDC 建不出 `ttyACM0`。
5. **`pw_min/pw_max` 在命令切换瞬间会出现过渡值**(如 `P 60` 后 `pw_min=1499 pw_max=2165`),
   因为统计窗口跨越了目标切换时刻。这不是抖动,读数字时要看 `pw_avg` 的稳态值。

#### 复现

```powershell
# PC 侧(Windows)
$py = "C:\Users\<user>\.espressif\python_env\idf6.0_py3.13_env\Scripts\python.exe"
$host = "D:\a研究生\项目\rk3588项目\rk3588-edge-ai\edgeagent/gimbal\host"

# 1) 按 VID/PID 自动找 COM 口(双 Type-C 板不用猜)
& $py "$host\esp32_find.py"

# 2) 回环自测:读 GPIO14 真实脉宽
& $py "$host\esp32_find.py" --send "G 14" "P 0 0" "R 14"

# 3) 对照实验:300ms 方波,验证测量链路本身正常
& $py "$host\esp32_find.py" --send "R 14" "N 14" "R" "A" "R -1"

# 4) 端到端摆动
& $py "$host\sweep.py" --port COM5 --pin 14 --axis pan --seconds 18
```

固件源码:`edgeagent/firmware/main/gimbal_main.c`(`R`/`N`/`A`/`V`/`W`/`D` 均为诊断命令)。
坑的完整排查链路见 `TROUBLESHOOTING.md` **第 50 条**。

---

### 2.13 视觉追踪闭环端到端实测（2026-11-03）

**测量对象**：板子 9000 网关 → 控制律 → ESP32 串口 → 舵机，整条链路的**闭环可用性**。
不是性能数字，是**"这套东西到底通不通"的判据**。

#### 口径声明（重要）

**这不是严格意义上的闭环。** 摄像头当前**固定不动**（没有装在云台上），
所以「云台转动 → 图像变化 → 偏差减小」这个反馈通路**物理上不存在**。

因此本节验证的是：

- ✅ **开环指哪打哪**（视觉定位 → 云台指向）
- ❌ **不是**闭环收敛（不会因为云台转动而减小误差）

引用时必须带上这个前提，否则会误以为"闭环收敛"已被证明。

#### 实测数据（20 秒，绝对映射模式）

```
运行 20.2s  收到 609 帧  下发 323 条控制  串口错误 0  无目标帧 80
控制频率 16.0 Hz
```

| 指标 | 实测值 |
| :--- | :--- |
| 收到的检测帧 | **609 帧 / 20.2 s = 30.1 fps**（网关侧满速） |
| 下发控制 | **323 条 / 20.2 s = 16.0 Hz**（受串口往返 + max_step 限制） |
| 串口错误 | **0** |
| 无目标帧 | 80（占比 13%，目标短暂离开视野或置信度低于阈值） |
| pan 范围 | **[-10.2°, +6.8°]，跨度 17.0°** |
| pan 不同取值 | **91 个**（说明是连续控制，不是几个离散点来回跳） |
| tilt 范围 | [-12.5°, +14.2°]，跨度 26.6° |
| dx 范围 | [-0.289, +0.114] |

#### 四项判据（全部通过）

| 判据 | 结果 |
| :--- | :--- |
| 云台确实在动 | ✅ pan 跨度 17.0°（> 1.0° 阈值） |
| 串口零错误 | ✅ 323 条控制全部成功 |
| 没顶死限位 | ✅ pan 最大 \|6.8°\| < 90°，无一次触限 |
| **方向正确** | ✅ pan 与 dx 同号（目标偏右 → pan 增大） |

**"方向正确"这条最关键**：它一次性验证了 6 个环节的符号约定都一致——
检测框坐标 → 归一化 → 偏差计算 → 控制律符号 → 串口协议 → 舵机转向。
任何一环反了，这条判据就会红。

#### 缺陷发现与修复

**问题 1：用增量式控制律 → 一路累加到限位**

摄像头固定时用增量式，`dx` 恒定 0.103，pan 从 2.8 累加到 **90° 顶死**：

```
frame=4175 dx=+0.103 -> P 2.8   ok
frame=4181 dx=+0.107 -> P 5.7   ok
...
frame=4253 dx=+0.106 -> P 68.8  ok
```

**根因不是代码错，是前提不成立**：增量式要求"摄像头随云台转"。
详见 TROUBLESHOOTING **第 51 条**。

修法：新增 `compute_control_absolute()`，画面位置直接映射成绝对角度。
同一 `dx` 永远对应同一角度，**稳定停在 18.0°，50 帧不漂**。

**问题 2：死区把 `camera_pan` 短路（测试抓到的真 bug）**

```python
if dx == 0.0 and dy == 0.0:
    return pan, tilt, True      # ← 目标居中时，相机朝向 30° 也被忽略
```

结果"目标在画面正中 + 相机朝向 30°"时云台停在 0°。修法：死区只作用于画面偏差，
判定放在算出目标角之后。修复后测试第 6.5 条转绿。

#### 自测覆盖

18 项 → **35 项**，新增 7 项专测绝对映射，其中含**对照组**：

```
✅ 同一偏差持续 50 帧稳定停在 18.0°（不累加到限位）
✅ 对照组：增量式同样输入会累加到限位 90.0°（模式选错就顶死）
✅ 相机朝向 +30° 时居中目标 → 云台迭代到 30.0°
```

#### 局限（引用时必须一起说）

1. **不是真闭环**：摄像头固定，无视觉反馈通路（见上方口径声明）。
2. **目标置信度低**：当前画面 `person` 只有 0.15~0.34，所以把阈值降到 0.15 才追得到。
   正常光照+合适距离下应在 0.7+。**低置信度会让跟踪抖动**，这是场景问题不是链路问题。
3. **控制律跑在 PC 上**：PC 需要一直开着，不是一个自包含的板端方案。
   真上板受限于 CH343 驱动：板子内核**没编 `CONFIG_USB_SERIAL_CH343`**
   （只有 `CH341`），CH343 设备 open 时报 `ch341_open - failed to submit interrupt urb: -22`。
4. **只测单舵机 PAN 轴**：TILT 轴（GPIO15）未接舵机实测。
5. **`dx` 与 pan 的对应关系未标定**：`cam_fov=60°` 是估计值，
   **没有用已知角度目标反推真实视场角**。绝对映射的精度直接取决于这个值。
6. **未测端到端延迟**：从"检测到目标"到"舵机到位"的总延迟没有打点，
   只有控制频率 16 Hz 这个侧面数据。

#### 复现

```powershell
$py = "C:\Users\<user>\.espressif\python_env\idf6.0_py3.13_env\Scripts\python.exe"
$h  = "D:\a研究生\项目\rk3588项目\rk3588-edge-ai\edgeagent/gimbal\host"

# 闭环现场验收（自动给判据，不用肉眼看滚屏）
& $py "$h\verify_closed_loop.py" --port COM6 --host <board-ip> --seconds 20 --mode absolute

# 控制律自测（不需要硬件）
& $py "$h\test_loopback.py"        # 35 项
```

### 2.14 双路 USB 摄像头连续 YOLO 检测（2026-12-03）

**测试条件**。EVM3588-B 上的两台 HDI USB 摄像头共用 USB 2.0 Hub。程序请求每路 MJPG 640×480 @ 30 FPS，使用 OpenCV 4.5.1 解码，再缩放至 640×640 并转为 RGB。YOLOv8n DFL-Free INT8 的两个 RKNN 实例分别绑定 NPU Core0 和 Core1。两条线程分别执行取帧、预处理、推理与后处理。

| 输入 | NPU 绑定 | 程序读取帧数 | 成功推理帧数 | 实际计时 | 检测 FPS |
| :--- | :--- | ---: | ---: | ---: | ---: |
| `/dev/video81` | Core0 | 139 | 139 | 5.01 s | 27.72 |
| `/dev/video83` | Core1 | 139 | 139 | 5.01 s | 27.74 |

**计时口径**。每路用 `steady_clock` 独立计时，从该路模型初始化成功、进入循环前开始，到循环退出后结束。检测 FPS 用成功推理帧数除以该路实际用时，包含读帧等待、MJPG 解码、预处理、NPU 推理和 CPU 后处理。零检出的帧只要推理成功也计入。表内的时长和 FPS 采用程序各自的舍入输出。

**结果范围**。数据来自一次约 5 秒的板端短测。读帧数与推理数相等只证明本程序读到的帧都完成了推理。该运行输出终端日志，尚未测浏览器预览、长时间稳定性或拔插恢复。后续添加了首帧 JPEG 叠框，两路分别用人物入镜做目视检查，框均落在人物上。`/dev/video81` 画面倒置。首帧存图验收沿用检测结果，不计入表中的性能口径。

**网页预览验收**。RK3588 使用 `edgevision_dual_preview.py --rotate-81` 启动检测和页面服务。电脑通过 SSH 转发取得 HTTP 200，`/cam/81.jpg` 与 `/cam/83.jpg` 均返回有效 JPEG。间隔 700 ms 两次读取，两路画面各自发生变化。初版预览以 200 ms 为目标发布间隔。Windows 电脑通过同一 SSH 转发并行读取两路端点，每路观察约 5 秒，按 JPEG 内容去重，实收每路分别为 **4.74 和 4.94 张新图/秒**。

**提高预览帧率后的复测**。发布目标调到每路 20 FPS，HTTP 使用持久连接。客户端带上上一张图的标识，画面尚未更新时服务端返回 304。电脑以约 25 ms 的请求节拍并行读取两路，在约 5 秒内每路各实收 98 张不同 JPEG，分别为 **19.50 和 19.49 张新图/秒**。同期板端滚动日志显示两路检测均约 **30 FPS**。接收速度来自 HTTP 客户端，浏览器实际绘制速率未单独计时。

将 `edgevision/gateway/edgevision_dual_preview.py` 放在已编译的 `edgevision_dual_camera` 旁边。板端执行：

~~~bash
python3 edgevision_dual_preview.py --rotate-81 --fps 20
~~~

电脑另开终端启动 SSH 转发，然后浏览 `http://127.0.0.1:8091/`。将命令中的 `<board-ip>` 换成板子 IP。

~~~bash
ssh -NT -L 8091:127.0.0.1:8091 'root@<board-ip>'
~~~

**板端复现**。将 `edgevision/gateway/edgevision_dual_camera.cpp` 上传到板端 `/root/dual-camera/`，并在该目录中运行：

~~~bash
cpp=/root/edgevision/deploy/cpp
g++ -O2 -std=c++17 -Wall -Wextra -pthread -DENABLE_RKNN \
  edgevision_dual_camera.cpp \
  "$cpp/src/rknn_engine_dfl_free.cpp" \
  "$cpp/src/postprocess_dfl_free.cpp" \
  -I"$cpp/include" -I"$cpp/3rdparty/rknn_api/include" \
  -L"$cpp/3rdparty/rknn_api/lib" -lrknnrt \
  $(pkg-config --cflags --libs opencv4) -o edgevision_dual_camera \
  && ./edgevision_dual_camera --dual-yolo
~~~

### 2.15 云台受 Agent 控制 + 多类别追踪（2026-12-09）

**背景。** 2026-11-17 云台已跑通，但 Agent 侧写死了一句「舵机云台还没接入」（2026-11-12 的止血），
导致 12-08 用户问云台时被答「没接入」。本次把这句话换成**现场探测**，并把追踪目标从写死 `person` 改成可选类别。

**测量条件。** EVM3588-B，`gimbal-tracker.service`（PID 由 systemd 托管）+ `gimbal-bridge.service`，
摄像头 `/dev/video83` @1280×720/30FPS，YOLOv8n DFL-Free INT8，`--no-3d`。
计时用 `steady_clock`，本机 loopback TCP。

#### ① 控制面为什么必须独立端口（实测对照）

这是本次最重要的设计依据：8080 的 HTTP 线程是**单线程阻塞**的（accept→处理→close），
`/stream` 是长连接，所以有人在网页看画面时 `/status` 会被堵住。

| 条件 | `/status`（8080） | `GET STATUS`（9101） |
| :--- | ---: | ---: |
| 无 `/stream` 客户端 | **1.9 ms** | 0.7 ms |
| **有** 1 个 `/stream` 客户端在拉流 | **4004 ms（超时）** | **0.7 ms** |

口径：同一时刻、同一进程内并发测量；客户端超时设 4 s。**结论：控制面挂 8080 = 一开网页云台就失控。**

#### ② 追踪链路（`--target-class car` 跑高速车流视频）

| 指标 | 值 |
| :--- | ---: |
| 检测 FPS | **30.00**（相机上限） |
| 端到端延迟（抓帧→控制算完并下发） | **22.1 ~ 22.7 ms** |
| NPU 单帧 | 16.9 ~ 17.8 ms |
| 控制面应答 | 0.7 ms |
| `has_target` 采样命中 | **10/10** |
| 期间换目标次数 `switches` | 6（车流多目标，确实在换） |

口径：车流视频 12 s 预热后连续 10 次采样，间隔 0.3 s。

#### ③ 目标选择的单元测试（`gimbal_target.hpp`）

纯函数，无 OpenCV/RKNN 依赖，PC 与板端编译同一份实现（避免"测试抄一份公式"）：

```bash
cd edgeagent/gimbal/host
g++ -O2 -std=c++17 -Wall -Wextra -I. -o test_target_select test_target_select.cpp
./test_target_select      # 43 项，0 = 全过
```

关键对照（论文里这种对照比"通过数"更值钱）：

| 项 | 结果 |
| :--- | :--- |
| `pan +1°`（右转）→ 画面位移 | **-21.33 px**（理论 1280/60） |
| `tilt +1°`（抬头）→ 画面位移 | **+20.00 px**（理论 720/36） |
| 云台转 7° 后同一目标 | 补偿后 IoU **1.000**，不补偿 **0.145** |

`0.145 < iou_gate(0.30)` ⇒ 不补偿会被判成"新目标"，迟滞直接失效。这条是运动补偿存在的唯一理由。

#### ④ Agent 侧验收（真机真模型）

| 用例 | 判据 | 结果 |
| :--- | :--- | :--- |
| 「舵机云台接入了吗」 | 含"接入了"、**不含**"还没接入" | ✅ 0.05 s（快速通道） |
| 「云台现在什么状态」 | pan/tilt 与设备回读差 ≤1° | ✅ 一致 |
| 「用云台追人」 | 设备回读 `target_class=person` | ✅ 快速通道，不走 LLM |
| 「云台回中」 | 回启动姿态 | ✅ |
| 「云台停住」 | `mode=hold` | ✅ |
| 回归 `regress.py` | 25 条 | ✅ **25/25** |

口径：`regress.py --keep`，板端 `/root/regress.py`。云台五条用例带**禁止词**（「还没接入」/「要把云台转向谁」），
锁死这次的事故形态。

#### ⑤ 未解决（别当成已完成）

- 近场人像（框占画面 >70%）仍会被 `top_cut` 拒——**这是几何约束不是 bug**，见 8.7.5。
  本次只是把它**说清楚**（`reject_reason` 字段），没有也不该"调参解决"。
- `SATURATED`（顶限位）在车流视频里出现过：目标跑出视野，属预期行为。
- 程序 `SIGTERM` 停不掉（HTTP 线程卡 `accept()`），仍靠 unit 的 `KillSignal=SIGKILL` 兜。
#### ⑥ 追手机（cell phone, class_id=67）—— 2026-12-09 实测

**为什么单独记这一节**：手机是小目标 + 高反光 + 屏幕发光，是 COCO 里特别容易漏检的一类。
先说结论：**能追，但对姿态敏感，不是"举起来就成"。**

**三个状态下的同一份测量**（同一个 `phone_check.py`，各 15 秒）：

| 手机状态 | 检出率 | 最高置信度 | 框尺寸 | 锁定率（`locked=true`） |
| :--- | ---: | ---: | ---: | ---: |
| 没入镜 | 0/452（0%） | — | — | 0/150 |
| 刚举起、握在手里偏低 | 3.5%（13/367） | **0.50** | 89×70 | 0/122 |
| **举正对镜头、屏朝外** | **98.5%（445/452）** | **0.87** | **249×435** | **91.3%（137/150）** |

**判读**：同一台手机、同一模型、同一相机，只因**姿态与距离**从 3.5% 变到 98.5%。
所以"追不到手机"的第一嫌疑永远是姿态，不是模型能力。

**对照实验（负结论，有用）**：把 `--min-score` 从 0.40 降到 **0.25**，
检出率**没有变化**（两次都是 0/451~452，当时手机未入镜）。
说明低分不是被阈值卡掉的，**别去调 `min_score` 来救小目标**。

**自然语言链路**（手机的实测回读）：

```
「用云台追手机」    → 快速通道 0.05s →「好，云台现在追手机。」
  设备回读：target_class=67 / cell_phone, state=LOCK, locked=true, pan=-1.20, tilt=-16.70
「云台现在在追什么」 →「云台现在追的是手机这一类。画面里现在有手机，pan -1.20 度、tilt -16.70 度。」
```

**入口**：`edgeagent/gimbal/host/phone_check.py`（板端 `/root/phone_check.py`）。
它同时采 9000 的检出流与 8080 的角度，把"检出"和"云台动没动"放在同一条时间线上判定 ——
因为舵机会因"丢目标回位"和"限位钳位"而转动，**"它转了"不等于"它在追手机"**。

**已知限制**：
- 手机离得太远（框 <60px）或只是侧边对着镜头时，检出会掉到 0；
- 屏幕朝镜头（亮着）比背面朝镜头好检 —— 背面是深色大平面，容易和衣服/桌面混。
- 手机框很小的时候，`--target-filter` 的 `ASPECT` 判据不介入（那是 person 专属），
  所以不会误拒；但如果框中心抖动，迟滞（`switch_frames=8`）会让它慢半拍才切。
### 2.16 YOLO「很多东西识别不出来」的定位（2026-12-09）

**起因**：用户反馈「bottle 一直闪、置信度有点低，追不了 bottle；yolo 感觉很多东西认不出来」。

**决定性证据：类别错，不是分数低。** 把 9000 的框画到 8080 同一帧快照上：

```
frame_id=4290  boxes=1
  chair          0.77  271x353      ← 画面里是一个黑色保温杯
```

置信度 0.77 **不低**，错在类别。而且这个 `chair` 框在 601 帧里出现 601 次（持续存在），
所以用户看到的"有东西在闪"= 云台在追一个被误判成椅子的杯子。

**阈值扫描（同一场景，只改 `--min-score`）**

| min_score | 检出类别与框数 |
| :--- | :--- |
| 0.40（生产） | person 362 @0.871、chair 362 @0.762 |
| 0.15 | person 363 @0.871、chair 363 @0.804 |
| **0.05** | chair 693 @0.413、dining table 48 @0.057、toilet 44 @0.060、person 1 @0.065 |

口径：各 12 秒、约 360 帧、同一摄像头与模型。

**结论（负结论，能省时间）**：降到 0.05 只多出一堆 0.05~0.08 的误检
（dining table / toilet），**始终没有 bottle**。
⇒ **不是分数被阈值卡掉，是模型没把它当 bottle。调 `min_score` 无效。**

**数据层复算（COCO128，941 个标注框，折算 640 输入边长）**

| 分位 | 边长 |
| :--- | ---: |
| p10 | 15.5 px |
| p25 | 27.9 px |
| p50 | 67.5 px |
| p90 | 322.2 px |

**30% 的框 <32px**、36% <40px。官方 COCO 小目标阈值正是 32×32；
YOLOv8 在 640 输入下 P3=80×80，32px 目标只剩 **4×4 个格子**。

类别份额：person 261 框（27.7%，中位 64.3px）、bottle **18 框（1.9%，中位 22.0px）**、
cell phone 8 框（0.9%）。**person 与 bottle 差 14 倍数据量、3 倍尺度** ——
这是"人一追一个准、杯子追不了"的数据层解释。

**能做什么**：靠近/选大目标（立刻见效）；提输入分辨率 640→960（**未实测**，
按面积估 NPU 约 17→38ms）；换 yolov8s（未实测）；补数据微调（周级，现不值得）。
**降 min_score 已证明无效，别试。**

详见 `docs/tech_notes/YOLO_DETECTION_LIMITS.md`（含复现命令与三个副产物 bug）。
### 2.17 BEV 雷达「没正确显示」的五个叠加 bug（2026-12-09）

用户反馈 `http://<board-ip>:8080/` 右上角雷达图不对。排查发现是**五个独立问题**，
每一个单独存在都足以让雷达看起来是坏的。

#### ① `--no-3d` 把雷达数据源一起关了（设计缺陷，主因）

```cpp
// 原来：一个 if 同时管两件事
if (ground && px->cfg.show_3d) {
    draw_3d_box(bgr, box3d, col, 2);
    bev_objects.push_back({name, box3d});   // ← 雷达的数据源
}
```

生产配置带 `--no-3d`（因为 3D 框的安装参数与实际不符），于是 **`bev_objects` 永远为空**，
雷达只剩空圈 + ego 三角。而面板本身画得很完整，用户看到的是一个"画好了但没数据"
的 UI —— 最容易被误判成"雷达坏了"的形态。

**修法**：拆成两个开关。`show_3d` 只管画立方体，`show_radar` 管雷达数据，新增 `--no-radar`。

#### ② `mount_h` / `pitch` 是从车载看板继承的

写死 `1.60m` / `+8°` —— 那是"相机装车顶、看 30 米外的路"的配置。
搬到桌面云架上：

| 底边 y | 反投影纵向距离（h=1.60, pitch=+8°） |
| ---: | ---: |
| 720（画面最底部） | **7.72 m** |
| 650 | 11.24 m |
| 600 | 16.81 m |
| 550 | 33.80 m |

**画面最底部的目标就有 7.7 米** —— 实测一个离镜头半米的保温杯被报成 **8.4m**。

**修法**：`--radar-height` 可配（桌面默认 0.45m）；pitch 跟随云台 tilt
（物理角 = 2 × tilt 指令单位，因为固件 `TILT_RANGE_DEG=45` 对应物理 ±90°）。

几何反推（`bev_calib.py`，扫 h × pitch）：

| mount_h | pitch | y=720 的距离 | 是否合桌面场景 |
| ---: | ---: | ---: | :--- |
| 0.30 | -10° | 0.53 m | ✅ |
| 0.35 | -8° | 0.67 m | ✅ |
| 0.45 | -10° | 0.79 m | ✅ |
| 1.60 | +8° | 7.72 m | ❌ |

#### ③ pitch 符号写反（改的过程中自己引入的）

第一版写成 `-2.0f * tilt`，tilt=-20 → **+40°（抬头看天）** → 所有地面射线飞到地平线以上
→ `estimate_3d_box` 全部返回 false → 雷达依然空白。
正确是 `+2.0f * tilt` = -40°（低头）。**这条靠"改完还是 0"才发现**，不是靠读代码。

#### ④ `BEVProjector` 里有三处写死的阈值

| 位置 | 原值 | 后果 |
| :--- | :--- | :--- |
| `ground_pt.x < 0.5f` | 0.5 m | 桌面目标都在 0.3m → **全部被拒** |
| 尺寸先验默认 `L=4.5, W=1.8, H=1.5` | 一辆轿车 | 半米外的杯子被当成 4.5 米长的车，框近端跑到相机背后 → `point_to_pixel` 失败 |
| `render_bev_radar` 里又一个 `longitudinal_m < 0.5f` | 0.5 m | 投影器放行的目标在这里**再被丢一次** |

修法：前两处改成可配/补全（cup/bottle/phone 0.15m、chair 0.6m、table 2.0m）；
第三处与投影器的 `min_fwd` 对齐，**不再各写一个**。

#### ⑤ 单个角点失败会让整个目标消失

目标贴近相机时，它的**顶部后侧**两个角落到相机平面后面（实测 `x = -0.04m`），
`point_to_pixel` 按 `z_c <= 0.1` 判失败 → 整个 `estimate_3d_box` 返回 false
→ 雷达没有点、3D 框也画不出。

修法：单角失败记 `NaN` 继续投影；**只要地面接触点有效，目标就进雷达**。
画 3D 框的代码改为"8 个角必须全部有效且在画面 +40px 内才画"，
否则角点坐标会爆到几万像素、`cv::line` 照样画出一条横穿全屏的长线。

#### 顺带修的三个显示问题

- **标签重叠**：`#1:5.0m` 和 `#2:8.4m` 直接叠成乱码 → 加防重叠（撞了往下推一行）
- **刻度写死** `{10,20,30,40,50}m` / `±10m`：range 改成 20m 后圈画到画布外 → 按 `range_fwd` 分 5 档
- **FOV 锥写死 32.5°**：`range_fwd=20` 时边线出界 → 按 `range_lat` 夹住

#### 验证

| 项 | 结果 |
| :--- | :--- |
| 生产配置（`--no-3d`）`objs3d` | **1**（修复前恒 0） |
| 雷达显示 | `#1:0.3m` 贴在 ego 旁；保温杯实际约 **0.3m** |
| 修复前同一目标 | 报 **8.4m** |
| 开 3D 框时 fps | **30.0**（无下降）、无崩溃 |
| `regress.py` | **27/27** |

**口径提醒**：雷达距离只对"目标就在地面上"成立。杯子在桌上、手机举在手里时，
框底不是地面接触点，距离仍会偏大。演示时用"人站着/车在路上"。
#### 2.4.5 复算校验（2026-12-09）

有人问「mAP@0.5 是什么」时，顺手把 0.6002 复算了一遍 —— 不是引旧数据，是真跑。

```bash
# 板端（numpy 环境），用 eval_map.py 同款逻辑：
/root/rknn_env/bin/python /root/map_onboard.py
#   图片 128，GT 框 929，预测框 3934
#   类别数 71
#   mAP@0.5 = 0.6002    ← 与本节记录完全一致
```

**踩到的坑（值得记）**：先在 PC 上用手写纯标准库版本复算，两次都**对不上**：

| 实现 | 结果 |
| :--- | ---: |
| 手写阶梯法（`rr>=r` 取最大 P） | 0.5884 |
| 手写线性插值（自己实现的 np.interp 等价） | 0.6654 |
| **板端 numpy 原版** | **0.6002** ✅ |

根因：`np.interp` 在 `mrec` 含**重复 recall 值**时的行为，和"先去重再插值"不等价。
`mrec = concatenate(([0.0], rec, [1.0]))` 里 `rec` 会出现大量相同值
（同一张图多个框命中不同 GT 时 recall 不变），我手写的去重逻辑取 `max`，
numpy 是按区间搜索的，两者结果不同。

**教训**：**评估指标的实现必须与既定口径用同一份代码**。"我自己也能算"这句话在
AP 这种带插值细节的指标上不成立 —— 差 0.01~0.07 完全可能，而这足以让
"量化掉点 -1.4%" 变成"-11%"，结论直接反向。宁可把数据传到板端用原脚本跑。
#### 2.4.6 和官方比：为什么"看起来我们更强"是个假象（2026-12-09）

有人问「为什么官方比我们强这么多，还是在未见过的数据上」——
**这个前提本身是错的：我们并不比官方强，而且官方那个数根本不是同一口径。**

##### 先更正一个错误数字

`2.4.3` 原来写着「官方 val2017 mAP@0.5 ≈ 0.644」。查证（2026-12-09）：

| 来源 | 给的指标 |
| :--- | :--- |
| [Ultralytics 官方 YOLOv8 表格](https://docs.ultralytics.com/models/yolov8/) | **只有 mAP@0.5:0.95 = 37.3**，params 3.2M / FLOPs 8.7B |
| [Roboflow leaderboard（2025-07 复测，同样 val2017）](https://playground.roboflow.com/models/ultralytics/yolov8) | mAP50-95 = **36.5**，mAP50 = **51.4**，small-object mAP = 17.4 |
| 本仓库旧文档 | 「mAP@0.5 ≈ 0.644」（**无出处，已删**） |

**0.644 是错的。** 真实的 @0.5 量级是 **~51**（第三方复测），不是 64。

##### 同口径算一遍我们的模型

既然之前只算了 @0.5，那就把 @0.5:0.95 也补上（板端 numpy，`map_5095.py`）：

| IoU 阈值 | mAP |
| :--- | ---: |
| 0.50 | 0.6002 |
| 0.55 | 0.5900 |
| 0.60 | 0.5644 |
| 0.65 | 0.5457 |
| 0.70 | 0.5247 |
| 0.75 | 0.4815 |
| 0.80 | 0.4068 |
| 0.85 | 0.3492 |
| 0.90 | 0.2684 |
| 0.95 | 0.1277 |
| **0.5:0.95 平均** | **0.4459** |

##### 三个差异，一个都不能忽略

| # | 差异 | 官方的 | 我们的 |
| :--- | :--- | :--- | :--- |
| ① | **数据集** | COCO **val**2017（5000 张，**没见过**） | COCO **train**2017 前 128 张（**训练时见过**） |
| ② | **类别集** | 80 类全部 | 只有 71 类出现过（mAP 只对出现过的类平均） |
| ③ | **IoU 口径** | 主表 0.5:0.95 | 原来只报 0.5 |

口径对齐之后：

| | mAP@0.5 | mAP@0.5:0.95 |
| :--- | ---: | ---: |
| 官方 YOLOv8n（val2017，没见过） | ~51.4（复测） | **37.3**（官方） |
| 我们 INT8（COCO128，**见过**） | 60.0 | **44.6** |

**44.6 − 37.3 = 7.3 个点。** 这 7 个点正好是"训练集 vs 验证集"的差距，
而不是"我们优化得好"。

##### 结论（对外只能这么说）

> **绝对精度不可横向比较**，因为数据集、类别集、IoU 口径三样全不同。
> 本项目唯一能站得住的说法是：
> **INT8 相对 FP32 掉 0.85 个 mAP 点（−1.4%），这是量化代价；**
> **绝对值 60.0 / 44.6 都偏乐观，因为 COCO128 是训练子集。**

**红线**：任何场合都不要说「我们的 mAP 比官方高」。这句话一经追问就崩。

##### 复现

```bash
# 板端（有 numpy）
/root/rknn_env/bin/python /root/map_5095.py
#   → mAP@0.5 = 0.6002，mAP@0.5:0.95 = 0.4459
```
---

### 2.18 MiniCPM5-2B 能不能替掉 Qwen3.5-2B（2026-12-10）

**结论先说：能跑，但不建议换 —— 卡在上下文长度，不是速度。**

#### 实测（板端，同一条件 ctx=4096 / thinking=off / greedy / 64 max_tokens）

| 项 | Qwen3.5-2B w8a8（现用） | MiniCPM5-2B w8a8（候选） |
| :--- | ---: | ---: |
| 模型文件 | 2.8 GB | **2.64 GiB**（2,830,181,700 B） |
| 加载时间 | 3.52 s | **2.65 s** |
| TTFT（首 token） | 0.33 s | **0.19 s** |
| 生成速度 | **14.90 tok/s** | 11.30 tok/s |
| 一次短答总耗时 | **1.00 s** | 3.46 s |
| RSS 峰值 | 2,258 MB | 2,516 MB |
| **上下文上限** | **16,384**（agent 用 8,192） | **4,096**（预转换版，改不了） |

**速度上 Qwen3.5-2B 反而更快**（14.9 vs 11.3 tok/s）。这跟第三方博客报的
「MiniCPM5-2B 10.9 tok/s、CP 值最高」量级一致 —— 差异来自我们的 prompt 更短、
锁频状态不同，不是谁测错了。

#### 真正的卡点：4,096 上下文装不下 agent 的一个请求

| 一项请求里有什么 | 估算 token |
| :--- | ---: |
| system prompt（实测提取） | ~605 |
| 10 个工具 schema 描述 | 1,600 ~ 2,700 |
| 对话历史 | 不定 |
| 工具返回（云台 `/status` 一条） | 200+ |
| **合计** | **极易撞 4,096** |

撞了会怎样：`rkllm_init` 阶段不报错（它只校验 `max_context_len <= 模型上限`），
但运行时 prompt 超了会被截断 —— **模型看不到后半段 system prompt 和部分工具定义**，
表现为"工具调错""忘了约束"。这比报错更难查。

**实测佐证**：我故意把 13,764 字节的长 prompt 塞进 4,096 上下文，
`rkllm_run` 返回 0（不报错），但耗时 37.82 s —— 说明它接受了，但行为不可预期。

#### 为什么是 4,096

预转换模型是 `oliver0804/MiniCPM5-2B-RK3588-rkllm-w8a8`（HF 上公开的第三方转档）。
模型自身的 `max_context_limit` 被压到 4096，写 8192 直接报：

```
E rkllm: Max_context[8192] must be less than the model's max_context_limit[4096]
```

上游 MiniCPM5-2B 原生支持 131,072 token，但**转档时压缩了**（大概率是为了省 KV cache 内存）。
要拿回长上下文只能自己重转 —— 需要一台 x86 + rkllm-toolkit + 30 GB 磁盘 + 几十分钟。

#### 另一个必须注意的点：thinking 关不掉

`RKLLMInput.enable_thinking = false` 设了也没用。MiniCPM5-2B 的回答里**固定带
`<think>` 块**（实测每次都出现），把它自己的推理过程也生成出来：

```
<think>
首先，用户要求我启动云台追踪。
然后，我需要用一句话来回答。
接着，我必须确保不解释，也不进行思考。
</think>
启动云台追踪。
```

这段思考占了生成 token 的一大半（37 段里大半是思考）。agent 场景要的是
"一句话一个动作"，这些 token 纯属浪费。`enable_thinking` 字段是给 Qwen3 系的，
MiniCPM5 的 thinking 由 chat template 的 token 控制，要关得改 template。

#### 结论

| 场景 | 建议 |
| :--- | :--- |
| **当前 agent（9 工具 + 多轮 + 长 system prompt）** | **不换**。4,096 装不下，换了会出难查的截断问题 |
| 单轮问答 / 短 prompt / 演示 | 可以考虑，TTFT 0.19s 比 Qwen 快 |
| 想要更强能力 | 换 MiniCPM5-2B 没意义（速度还慢），要换就换更大的（Qwen3-4B 之类），但 8 GB 内存吃紧 |

**红线**：不要因为"MiniCPM5-2B 是 2B 级 SOTA"就默认它更适合。
在端侧，**装得下** > **跑得快** > **能力强**。4,096 上下文是硬约束，
它先把"能不能装下"这一关判了死刑。

#### 复现

```bash
# 下载（2.64 GiB，约 30 分钟）
hf download oliver0804/MiniCPM5-2B-RK3588-rkllm-w8a8 \
    MiniCPM5-2B_RK3588_w8a8.rkllm --local-dir /root/models

# 同条件对比（ctx=4096 / thinking=off / greedy）
/root/bench2 /root/rkllm_deploy/qwen3.5-2b_w8a8_rk3588.rkllm "Qwen3.5-2B" "启动云台追踪。用一句话回答，不要解释，不要思考。" 4096 0
/root/bench2 /root/models/MiniCPM5-2B_RK3588_w8a8.rkllm        "MiniCPM5-2B" "启动云台追踪。用一句话回答，不要解释，不要思考。" 4096 0
```

**注意**：跑之前先 `pkill -9 rkllm_embodied_agent_p0` 并等 6 秒。
两个 rkllm 进程虽然能共存（实测），但每个要 ~2.3 GB IOVA，
4 GiB 的 IOMMU 跑不动三个。
---

### 2.19 Qwen3.5-2B 还能怎么优化（2026-12-10）

决定继续用 Qwen3.5-2B 之后，把"能优化的都量一遍"。**结论：硬件侧没有空间了，
唯一的杠杆是"少生成"和"收紧上限"。**

#### 先把时间拆开（真实 agent 一轮，tracker 同时跑）

| 阶段 | 实测 | 说明 |
| :--- | ---: | :--- |
| 预热（首轮 system prompt 编码） | **39 s** | 只在常驻进程启动时付一次 |
| 之后每轮 prefill | 0.4~1.9 s | 16~175 tok，**KV 复用已生效** |
| 之后每轮 generate | **1.6~20.8 s** | 16~191 tok @ ~10 tok/s，**时间主项** |

关键：`voice_gateway` 是用**双向管道**让 agent 常驻的（`fork/exec` 只发生一次），
所以那 39 秒不是每句话都付。之前误以为"每句 37 秒"是错的。

#### 逐项排查：哪些参数能提速度

| 项 | 实测 | 结论 |
| :--- | :--- | :--- |
| CPU governor | `performance`，A76 2.3 GHz / A55 1.8 GHz（满频） | **无空间** |
| NPU 频率 | 1.0 GHz（available 300M~1G，当前 1G） | **无空间** |
| DDR 频率 | 2112 MHz | **无空间** |
| 云台 tracker 抢 NPU | 14.66 → 11.56 tok/s（Core0 占 26%） | 有代价但不可避免（云台要在跑） |
| 贪心 vs 默认采样 | greedy 9.37 / default 10.36 tok/s | 默认采样反而**更快**，不改 |
| `enable_thinking=false` | 37 tok → **256 tok**（更长！） | 反对直觉，**不能关** |
| system prompt 加"简短"约束 | base 31 tok / sysnotink 62 tok | `tight` 版确实压到 8 tok，但**偶发失效** |
| prompt cache（文件级） | save 10.48s / load **11.31s** | **没命中**，反而更慢 |
| 同进程 KV 复用 | 第 1 轮 TTFT 5.79s → 第 2、3 轮 **0.33s** | ✅ **已生效**，这是有效的那个 |

**两条反直觉的实测结论，值得单独记：**

1. **`enable_thinking=false` 会让输出变长，不是变短。**
   关掉后模型不用 `<think>` 结构，反而自由发挥打到 `max_new_tokens` 上限
   （37 → 256 tok）。**这个开关不能碰。**

2. **文件级 `rkllm_load_prompt_cache` 没有命中。**
   按官方文档 `save_prompt_cache=1` 存了 38.34 MB 的 cache，
   `load_prompt_cache` 返回 0、加载耗时 0.04s，但 TTFT 从 10.48s 变成 11.31s。
   说明前缀没匹配上（`set_function_tools` 每次重建模板，可能差一个 token）。
   **同进程内的 KV 复用是有效的，跨进程的文件 cache 不是。**

#### 唯一落地的优化：`max_new_tokens` 512 → 192

| | 改前 | 改后 |
| :--- | ---: | ---: |
| 最坏生成延迟 | **51 s**（512 tok × 100ms） | **19 s**（192 tok） |
| 实测长尾覆盖 | 191 tok | 191 tok（刚好覆盖） |

依据：今天所有实测样本的 token 分布 8 / 15 / 16 / 27 / 31 / 37 / 48 / 61 /
77 / 90 / 99 / 107 / 148 / 191 —— 中位数约 70，长尾 191。
`512` 是长尾的 2.7 倍，纯浪费。

**语音交互场景下"偶尔等 51 秒"不可接受**，这个上限必须收紧。

#### 还没做但值得做的（按收益排序）

| # | 做法 | 预期收益 | 代价 |
| :--: | :--- | :--- | :--- |
| 1 | **让回答更短**（改 system prompt + few-shot） | 每减 10 tok 省 1 s | 可能损害信息量，需 A/B |
| 2 | **流式播报**（边生成边 TTS） | 感知延迟 = TTFT 0.33s，而非总耗时 | 要改 voice_gateway 的管道读取逻辑 |
| 3 | 工具调用改"少轮次"（一次拿全部状态） | 省掉中间轮 1.9s prefill | 要合并工具或改 prompt |
| 4 | 尝试 `open_rknpu2_lm_infer` 替代 rkllm | 社区报 +50%~2× | 第三方运行时，稳定性未知，工程量大 |
| 5 | 自己重转模型开更长上下文 | 只在需要长上下文时 | x86 + 30 GB + 几十分钟 |

**收益最大的是 #2 流式播报** —— 它不改模型、不动 NPU，
但把"用户等多久才听到第一个字"从 10 秒压到 0.33 秒。
这是体验上的数量级差别，不是百分比。

#### 复现

```bash
# 多轮 KV 复用验证（这个能证明 prefill 没重复算）
/root/bench_cache2 /root/rkllm_deploy/qwen3.5-2b_w8a8_rk3588.rkllm

# 采样参数影响
/root/bench_tok /root/rkllm_deploy/qwen3.5-2b_w8a8_rk3588.rkllm 128 greedy
/root/bench_tok /root/rkllm_deploy/qwen3.5-2b_w8a8_rk3588.rkllm 128 default

# thinking 开关（反直觉，别关）
/root/bench_think /root/rkllm_deploy/qwen3.5-2b_w8a8_rk3588.rkllm 1
/root/bench_think /root/rkllm_deploy/qwen3.5-2b_w8a8_rk3588.rkllm 0
```
---

### 2.20 流式播报：首段开口从 21.2s 压到 6.2s（2026-12-10）

语音链路的真正问题是**用户说完话要等十几秒才听到第一个字**。
这一节记录优化前后的实测，以及三个必须先修的基础故障。

#### 优化前的时间线（实测，4 轮取中位）

| 事件 | 时刻 |
| :--- | ---: |
| 发问 | 0.00 s |
| TTFT（第一个 token，但那是 `<tool_call>`） | 0.40 s |
| 终局段首字节（工具链跑完，开始说人话） | 3.80~4.97 s |
| **整轮结束（才开始播报）** | **11.5~17.1 s** |
| 用户听到第一个字 | **≈ 11.5~17.1 s** |

关键：`agent_ask()` 阻塞到 `EdgeAgent>` 提示符出现才返回，
拿到完整文本后才 `speak()`。**用户等的是"整轮生成完"。**

#### 优化后（实测同一条问题）

```
t=6.23s   第 1 段可播: "你好，我是 Rockchip RK3588 边缘嵌入式计算设备的智能运维 Agent。"
t=10.02s  第 2 段
t=13.41s  第 3 段
t=15.21s  第 4 段
t=21.24s  第 5 段 / 整轮结束
```

| 指标 | 改前 | 改后 | 变化 |
| :--- | ---: | ---: | :--- |
| 首段可播 | 11.5~17.1 s | **6.23 s** | **省 15.0 s（−71%）** |
| 整轮结束 | 21.24 s | 21.24 s | 不变（总时长由音频长度决定） |

**收益是"更早开口"，不是"更快结束"。** 对语音交互这是核心体验指标。

#### 三个必须先修的基础故障（都不是流式引入的，是原来就坏的）

##### ① `voice-gateway` 无限重启（NRestarts=693）

`ExecStartPre` 里第一行 `amixer -c 2 ...` **没有 `-` 前缀**，
而 card 2 现在是 `rockchiphdmiin`（HDMI 输入），没有 `Speaker` 控件
→ `amixer` 返回 1 → systemd 判定前置失败 → 中止启动
→ `Restart=on-failure` + `RestartSec=5` → **每 5 秒重启一次**。

修法：
- 声卡按**卡名**查编号（`awk '/rockchipes8388/'`），不写死 `-c 2`
- 整条命令加 `-` 前缀（尽力而为的硬件初始化，失败不该拦住启动）
- 逻辑搬进独立脚本 `services/vgw_mixer_init.sh`
  （systemd unit 会先做一遍自己的转义，内联 awk 的引号几乎必踩）

##### ② 扬声器/麦克风设备号全错

| | 配置里写的 | 实际 |
| :--- | :--- | :--- |
| 麦克风 | `hw:0,0` | **`hw:5,0`**（USB Webcam 自带） |
| 扬声器 | `hw:2,0` | **`hw:1,0`**（ES8388 耳机口） |

`hw:2,0` 现在根本没有播放节点（card 2 是 hdmiin），所以 `aplay` 直接失败
—— 日志显示"播报 0 段"，很隐蔽。

修法：unit 里改成实测值。**声卡编号跟 `/dev/videoNN` 一样随枚举顺序变**，
换板子/插拔 USB 后必须用 `arecord -l` / `aplay -l` 重新确认。

##### ③ `pkill -9 -x rkllm_embodied_agent_p0` 在这块板子上不起作用

Linux 的 `comm` 上限是 15 字符，而二进制名有 24 字符，
内核里存的是 `rkllm_embodied_`，`pkill -x` 比较的正是 `comm` → 一个也杀不掉。

正确做法：`pkill -f rkllm_embodied_agent_p0`（但 `-f` 会匹配到调用者自己，
脚本里要把命令拆成 `"rkllm_embodied""_agent_p0"` 避开）。

#### 实现要点（3 个坑，每个都会让方案失效）

##### ① 必须处理"半行"

`rkllm` 每个 token 一次 `write`，而模型的一整段话是**一行**（`\n` 只在段尾）。
原来的 `absorb()` 只在 `chunk.find('\n')` 成功的**完整行**上工作
→ **只按完整行流式 = 一句话都出不来**，要等整段结束。
必须给半行加切句路径。

##### ② 思考段不能直接播

实测 9/9 的「思考与决策」段首字节是 `<tool_call>`；终局段也有 1/10 是
（多轮工具循环的第 2 轮）。所以：
- 段落头出现 → `WARM`（缓冲，不播）
- 见到 `<tool_call>` / `<function=` → `LOCKED`（作废，已开播的立刻 `abort()`）
- 攒够正文 → `STREAMING`（逐句外送）

##### ③ 首段必须短（8~12 字）

TTS 实测拟合 `synth(c) ≈ 0.2 + 0.14·c` 秒。首段放 26 字要合成 4.1 秒，
把收益从 71% 拖到 36%。首段 12 字 → 3.35 秒后可听。

| 首段长度 | 首字可听 |
| ---: | ---: |
| 8 字 | 2.4 s |
| **12 字** | **3.35 s** |
| 26 字 | 6.6 s |
| 30 字 | 7.6 s |

#### 关键约束：TTS daemon 不能降级

| 路径 | 实测 |
| :--- | ---: |
| `tts_daemon`（常驻） | 短句 **0.5 s** + **0.14 s/字** |
| `fork/exec sherpa-onnx-offline-tts` | **5.2~8.5 s**（模型加载） |

**逐句 fork/exec 会让流式变成负收益**（3 段就是 15.6 秒，比整段播报还慢）。
所以：daemon 探活失败时整轮**回退到 `speak()`**，绝不做"一段 daemon 一段 fork"。

#### 复现

```bash
# 时间线验证（真实 agent + 真实切句逻辑）
bash /root/verify_stream_e2e.sh
#   → 首段可播 6.23s / 整轮 21.24s / 省 15.01s (71%)

# 服务状态
systemctl is-active voice-gateway     # active, NRestarts=0
journalctl -u voice-gateway -n 20 | grep -E "就绪|监听"
```

#### 未做的（诚实记录）

- **打断**：播报期间 ASR 被 `SIGSTOP` 冻结，用户喊"停"听不见。V1 不支持，
  要做需要把 `poll()` 同时挂到 ASR 和 agent 两个 fd 上（V2）。
- **合成/播放两级流水**：现在是串行（合成完再播），上流水后总时长还能再省
  约 9.7 秒（`Σ合成 + Σ播放` → `max(Σ合成, Σ播放)`）。
- **`enable_thinking=false` 不能开**：实测会让输出变长（37 → 256 tok），见 2.19。

### 2.21 路由判据测试：232 条，0.1 秒扫完（2026-12-11）

**背景**：2026-12-10 用户实测 8 条云台指令，4 条没执行、答成了现状。
逐个排查发现不是单点 bug，而是「字面子串路由」在分支顺序、入口条件、
守卫一致性三个维度同时失效。

**为什么要有纯函数测试**：以前每次改关键词表都要起模型跑 10 秒才验出来，
一天只能迭代几次。现在判据（`gimbal_intent.hpp`）是纯函数，
0.1 秒扫完整张表，且测试和主程序 include **同一份实现**，不会漂移。

| 套件 | 条数 | 覆盖 | 耗时 |
| :--- | ---: | :--- | ---: |
| `edgeagent/tests/test_class_route.cpp` | 134 | 云台意图路由 | < 0.1 s |
| `edgeagent/tests/test_guard.cpp` | 23 | 只读咨询 + 写操作签名 | < 0.1 s |
| `edgeagent/tests/test_routing.cpp` | 50 | ASR 纠错表 + 纠错前后对比 | < 0.1 s |
| `edgeagent/tests/test_closing.cpp` | 25 | 「关闭 X」全部说法 | < 0.1 s |
| **合计** | **232** | | **< 0.5 s** |

**复现**：

```bash
# 板端或 PC 均可（纯函数，不需要 NPU/模型）
cd /root/rkllm_deploy      # 板上；PC 用 edgeagent/agent 的路径
for t in test_class_route test_guard test_routing test_closing; do
    g++ -O2 -std=c++17 -I. -o /tmp/$t /path/to/$t.cpp && /tmp/$t | tail -2
done
#   → 全部通过：134/134, 23/23, 50/50, 25/25
```

**路由探针**（`edgeagent/tests/probe_route.cpp`）：把一句话的五层判据并排打出来，
用于「说了没反应」的快速定位 —— 不用起模型。

```
输入                 话题 停   启动 追   回中 类别       推断走向
关闭舵机跟踪     T     T     .     T     .     (空)        SET MODE hold
追人                 T     .     .     T     .     person       SET CLASS person
控制舵机上下点头 T     .     .     .     .     (空)        明确拒绝(做不到)
停止抗板           .     T     .     .     .     (空)        不进云台分支
```

**这一轮的数字（不含测试）**：

| 项 | 修前 | 修后 |
| :--- | :--- | :--- |
| 「关闭舵机跟踪摄像头」 | 只停追踪，UVC 没释放 | 停 gimbal 服务，`/dev/video83` 释放 |
| 「关闭摄像头」 | 掉 LLM 5 轮，`control_led(off)` 把灯关了 | 0.05 s，走快速通道 |
| 「关闭gimbal-tracker」 | 答"云台在跑，pan 1.2 度"（状态汇报） | 0.05 s，`systemctl stop` + 回读 |
| 问「有什么进程」 | 4 次 `control_led`，5 轮撞上限，0 字回答 | 0.05 s，直接读 systemd 拼一句话 |
| 重启后语音网关 | 每 5 s 重启一次，永远起不来 | `hw:3,0` 正确解析，50 s 就绪 |
| 云台 `GET STATUS` | `mode=hold locked=true` 自相矛盾 | `mode=hold locked=false` |

**诚实记录：这一层的能力上限**

`try_fast_path` 现在是 18 个分支、几百个关键词的字面匹配。
**同一个意图有无数种说法，靠 `find` 补永远补不完** —— 这一轮修了 4 条，
下一轮换个说法还会错。真正的解法是把 2B 模型当意图分类器
（输出结构化 intent，代码执行），而不是让它直接调工具。目前没做。

### 2.22 8090 MP4 看板与 C++ MOT 第一阶段（2026-12-12）

原版为 `a77be72`，新版为本地 `feature/cpp-mot-tracking` 默认配置。均未在看板中运行跟踪器。
[阶段报告和复现步骤](tech_notes/CPP_MOT_PHASE1.md)。下表不能与 §2.10 的带负载、200 次采样直接比较。

**条件**　RK3588 / Debian 11，GCC 10.2.1，OpenCV 4.5.1，Release `-O3 -DNDEBUG -mcpu=cortex-a76.cortex-a55`。
未绑核，performance，policy0/4/6 采样为 1800/2304/2304 MHz。开始与结束时项目服务均未运行。
原版先跑三轮，再跑新版三轮。每次启动同一视频，1920×1080、30 FPS、267 帧循环，640×640 推理，
1280×720 JPEG q80，保留源帧率节流。独立网络空间 18090，单个板内 Python 客户端轮询 stats，无拉流。

- 视频 `data/videos/highway_traffic.mp4` SHA-256 `2bff1074743fe24bf1fb9e9d9490103b0ede6dd079d8ba06b4b7dfb154451259`
- 模型 `data/models/yolov8n_dflfree_rk3588_i8.rknn` SHA-256 `b980b3dbf43855ec42b245ceb1c73a7f6d3cfcb8935832f99da7d593bb80f1de`
- 两者在 PC 和板上哈希一致。使用工程自带的 `librknnrt.so` 和板上已有的 `third_party/mpp`。

| 版本 / 轮 | 延迟样本 | 有效 FPS | total p50 / p95 (ms) | decode p50 (ms) | 进程 CPU % | 峰值 RSS MiB | 起止温度 °C |
|---|---:|---:|---:|---:|---:|---:|---:|
| 原版 1 | 1500 | 26.706 | 37.78 / 40.75 | 0.71 | 157.0 | 170.59 | 36.1 → 37.9 |
| 原版 2 | 1499 | 26.530 | 37.95 / 40.75 | 0.70 | 161.8 | 171.38 | 37.9 → 37.9 |
| 原版 3 | 1500 | 27.250 | 35.75 / 40.70 | 0.70 | 153.9 | 170.16 | 38.8 → 38.8 |
| 新版 1 | 1500 | 26.835 | 37.90 / 39.23 | 0.70 | 154.0 | 171.47 | 39.8 → 40.7 |
| 新版 2 | 1499 | 26.842 | 37.85 / 38.56 | 0.70 | 158.8 | 171.67 | 40.7 → 41.6 |
| 新版 3 | 1499 | 26.687 | 37.90 / 39.17 | 0.70 | 160.6 | 170.98 | 41.6 → 41.6 |

**读数方法**　每次 HTTP 返回后休眠 12 ms，按 `frame_id` 去重。预热前 100 帧，有效 FPS 取
`1500 / (收到第1600帧stats的monotonic秒数 - 收到第100帧stats的monotonic秒数)`，含节流，有端点轮询误差。
三轮中位数原版 **26.71 FPS**，新版 **26.84 FPS**。不据此宣称提速。延迟取第 101～1600 帧实际采到的
`total_ms`，p50 用中位数，p95 用升序第 ceil(0.95×样本数) 个值。原版第二轮漏采 #426，新版第二、三轮分别漏采
#1170、#1304，未插值。该计时从读帧到 JPEG 编码完成，**不含 JSON、发布锁、HTTP 和节流**。
三轮 p95 中位数为 **40.75 / 39.17 ms**。CPU 取进程 utime+stime 增量除以实时间，单核为 100%。
RSS 是采样最大值，温度取 thermal_zone0。各轮均见 loop_index 到 5。

**兼容性与分流**　含预热，逐轮同帧号交集 1600、1598、1599，对齐的 4797 对 JSON 键集合、帧号、圈号、
源帧率、分辨率、视频路径、检测数、3D 数、累计去重数和 dets 完全一致。耗时、uptime 和含 HUD 的 JPEG 字节数不要求相同。
另用临时插桩副本导出距离排序前的全部显示框，记录帧号、圈号、类别、分数、xyxy，浮点用 hexfloat。
原版、新版默认、新版 H=0.25 且 L=0.10 各 267 帧、1977 框，三份文件 `cmp` 一致，
SHA-256 均为 `fba6da784de04a68fb33b592c2ba730b7cccb9f0c871e5475f1c324ed9b3d206`。

- 单独开 L=0.10，另收集 **1381** 个同类 NMS 后的全类别低分框，尚未跨类去重或裁剪。显式把 H 调到 0.10 则显示 **2935** 框，H=0.90 显示 **0** 框。两种开关用途不同。
- 独立贪心跟踪器离线回放同一圈 **1794** 个 car 框，**1749** 次返回已确认 ID，出现同帧重复 ID 的帧数为 **0**。计数包含同车跨帧重复出现，未标注 GT，不能推断独立车辆数、换号率或遮挡恢复率。
- 独立跑 `verify_bev_dashboard.py`，两版均 **6/6**。10 秒拉流窗口原版 261 帧（26.06 FPS），新版 251 帧（25.07 FPS），无非法 JPEG。此前另一次验收与编译任务时段有重合，记录为 27.35 / 22.94 FPS，未混入上表。单窗口结果有波动，不能代替三轮性能测量。

### 2.23 8090 高分 IoU 跟踪与 BEV 联动（2026-12-12，本地分支）

**实测范围**　沿用 §2.22 的板、视频、模型、Release 构建和隔离网络。每种配置仅跑一轮，依次启动新进程，从头读取 MP4。单客户端轮询 /api/stats，无拉流。第 100 至 600 帧的发布帧数差除以单调时钟差，延迟统计第 101～600 帧（各采全 500 帧）。未开启插桩。与 §2.22 三轮数据分列。

| 配置 | 有效 FPS | total p50 / p95 (ms) | 关联 p50 / p95 (ms) | 绘制 p50 (ms) | JPEG p50 (ms) |
|---|---:|---:|---:|---:|---:|
| 1280×720 q80 off | 26.95 | 37.71 / 38.29 | — | 1.50 | 7.47 |
| 1280×720 q80 greedy | 25.00 | 39.31 / 42.26 | 0.013 / 0.014 | 2.34 | 7.54 |
| 1920×1080 q92 greedy | 21.56 | 46.42 / 47.10 | 0.012 / 0.014 | 3.24 | 17.32 |

- 同分辨率下开启 greedy 保留约 92.8% 的吞吐。track_ms 包含 car 选择、IoU 关联和绑定，draw_ms 包含画布复制、框、标签、尾迹、雷达和 HUD。total_ms 截止 JPEG 编码完成，未含发布与节流。1080P 同时提高了 JPEG 质量，无法单独归因于分辨率。此次没有长稳或 GT 测试。
- 两种 720P 模式另跑 `scripts/verify_bev_dashboard.py` 各 6/6 通过，10 秒拉流窗口分别 26.15 和 26.19 FPS。前 600 帧对齐 §2.22 原版首轮，off 的 JSON 键集合不变，三者的检测条目（忽略新增跟踪字段）、数量、去重数和帧号一致。
- 临时插桩另存每帧发布的 stats 和 JPEG，720P 连跑 535 帧、1080P 跑 267 帧。两种分辨率各自检查，已发布的确认 ID 无同帧重复、无同一段内 ID 变色、无同帧已确认车撞色。720P 第 1、268、535 帧已确认数均为 0，两圈对应帧 dets 一致。只验证了本片，超过 12 个色位时会复用颜色。无同帧重复 ID 不代表没有跨帧换号。
- 参考图与视频上半部未覆盖 HUD 和雷达的区域做灰度绝对差匹配，最接近的是第 121 帧（从 1 起）。1080P 同帧 6 个已确认 car 加 1 辆 bus。#2 在第 2～149 帧共 148 帧连续输出，#3 和 #4 在第 2～267 帧持续输出。视频和 BEV 从同一个 DrawItem 取 ID、颜色及估算距离。不同分辨率会改变前处理采样，不跨运行比较 ID。1080P off 与 greedy 前 121 帧检测条目一致。
- 1080P 演示从板端输出的全部 267 张 JPEG 在 PC 侧转码为 H.264 MP4，按原片 30 FPS 排列，8.90 秒。未补帧，播放帧率与实时吞吐分开。证据位于仓库上级 `_workbench/test_results/evmot2.scV5gDMH/`，包括 compare.html、EdgeVision-MOT-1080p.mp4、audit.py、trace.py、sample.py 和各轮原始日志。

**复现**　板端独立副本，已具备 data、third_party/mpp 和工程内 RKNN 库。命令不替换服务。

```bash
cmake -S edgevision -B build -DCMAKE_BUILD_TYPE=Release -DCROSS_COMPILE_RK3588=ON -DBUILD_TRACKING_TESTS=ON
cmake --build build --target edgevision_dashboard tracking_test threshold_test -j4
(cd build && ctest --output-on-failure)
unshare -n bash
ip link set lo up
# 在隔离网络空间内启动；需采样时在同一空间内另起客户端
./build/edgevision_dashboard --port 18090 --tracker greedy --width 1920 --height 1080 --quality 92 --max-frames 267
exit
```

**功能边界**　仅 car，连续两帧确认，失配超过 500 ms 删除。使用源时间，帧率元数据无效时可传 `--source-fps`，摄像头用单调时间。未实现 Kalman、匈牙利分配、低分续轨或生产逐帧日志。未做摄像头和整机服务回归。

### 2.24 8090 greedy 画面防抖（2026-12-12）

**复现**　沿用 §2.23 的视频、模型、隔离构建命令与 `--tracker greedy --width 1920 --height 1080 --quality 92 --max-frames 267`。在两版各自的临时副本中，给 `draw_labels` 加记录，分别保存视频和雷达上实际绘制的标签矩形。用同一 ID 在相邻两帧标签左上角的欧氏距离统计位移，跳动计数门槛取 25 像素（约一行标签高）。跨断帧不比较，p95 取升序第 ceil(0.95×N) 项。

| 1080P 区域 | 对齐的相邻帧 ID 对 | 单帧位移 ≥25 px（原 → 新） | 位移 p95 px（原 → 新） |
|---|---:|---:|---:|
| 主画面 | 1612 | 110 → 4 | 33.02 → 6 |
| BEV 雷达 | 1600 | 205 → 8 | 263.76 → 3 |

实测 267 帧中，原始检测数量有 128 次相邻帧变化。两版 API 的 dets、active_tracks、对象数、段号和帧号一致，主画面两版均有 1687 个已确认 ID 标签，雷达均有 1675 个，各帧已显示 ID 的集合一致。新版 720P 连跑 535 帧，两个回绕点均清状态，两圈相应帧标签坐标一致。这是标签稳定性指标，车辆本身移动也产生位移，不能衡量全部闪烁或换号。漏检时不补框，画面仍可能出现短时空缺。

**改动与代价**　仅在跟踪绘制层按源时间平滑车框、重新投影、保留标签排版、降低读数刷新频率（通常每 150 ms，明显距离变化提早刷新）。快速移动加强跟随。显示值有平滑和采样延迟，HTTP 仍返回本帧原始观测。未确认车辆及未跟踪类别保留细 2D 框、类别和有效雷达点，不抢大标签。未改检测门槛或关联算法。默认 off 不进入该绘制路径。

**独立测速**　正式构建不含插桩，1080P q92 greedy 单轮，第 100 到 600 帧，按 §2.23 方式测得 21.85 FPS，total_ms p95 48.28 ms，draw_ms p95 3.47 ms。CTest 2/2、看板验收 6/6。原始日志、测量脚本和视频在仓库上级 `_workbench/test_results/evstable.ll0EhEdb/`。左右视频左侧为 §2.23，右侧为本次实测，均按素材源帧率 30 FPS 播放。

### 2.25 8090 C++ 三阶段流水线（2026-12-13，本地未部署）

**问题与做法**　§2.24 的 1080P 看板跑不满 30 FPS。把读帧和预处理放到输入线程，把 JPEG 和发布放到输出线程。主线程按顺序用一个 RKNN context 推理、跟踪、绘制。异步让不同帧的工作重叠。串行与异步用相同的处理函数，都省去绘制前的一次整图 clone。默认仍为 `--pipeline serial --tracker off`，以下对照都开启 greedy。

**条件**　沿用 §2.22 的 RK3588、依赖、模型和高速公路视频，PC/板端视频 SHA-256 一致。1080P 源和输出、30 FPS 源节流、267 帧循环、640×640 推理、JPEG q92、默认阈值。仅测试进程限制在 CPU 4–7，大核 performance。A/B 无 HTTP 客户端，每次启动新进程，顺序为串异、异串、串异。两种模式都记录逐帧日志。每次预热 100 帧，统计 101～600 帧，500 个间隔含两次视频回绕。有效 FPS = 500000 / (第 600 帧 published_ms − 第 100 帧 published_ms)。P95 取升序第 475 项。表末行取各列三轮中位数。

| 模式 / 轮 | 有效 FPS | 读至发布 P50 / P95 ms | 发布间隔 P95 ms | JPEG P50 ms | 采样峰值 RSS MiB |
|---|---:|---:|---:|---:|---:|
| 串行 1 | 22.880 | 43.54 / 44.15 | 44.15 | 17.37 | 167.62 |
| 串行 2 | 22.913 | 43.48 / 44.04 | 44.05 | 17.29 | 168.12 |
| 串行 3 | 22.866 | 43.50 / 44.35 | 44.38 | 17.35 | 167.48 |
| 异步 1 | 30.001 | 44.40 / 46.91 | 34.24 | 17.34 | 178.89 |
| 异步 2 | 30.003 | 43.93 / 46.98 | 33.68 | 17.41 | 179.70 |
| 异步 3 | 29.998 | 44.69 / 46.97 | 34.20 | 17.41 | 180.40 |
| **串行中位** | **22.880** | **43.50 / 44.15** | **44.15** | **17.35** | **167.62** |
| **异步中位** | **30.001** | **44.40 / 46.97** | **34.20** | **17.41** | **179.70** |

- 同配置吞吐提高 **31.1%**，P95 延迟增加 **2.83 ms**，峰值 RSS 中位增加约 12.1 MiB（每 250 ms 采样）。异步 RKNN 调用 P50 三轮中位 16.16 ms，串行也是 16.16 ms。每次编码仍需约 17 ms。30 FPS 是视频节流上限，未由此推断最大算力。个别回绕和调度抖动仍在，异步三轮有效样本最大延迟为 99.12 ms。
- **调度对照**　先单独跑异步各 400 帧，预热 100 帧。默认调度 / CPU 4–7 各约 30 FPS，延迟 P95 分别 78.53 / 46.93 ms，预处理后等待 P95 分别 17.785 / 0.021 ms。只测一轮。绑核是测试条件，程序不会改变系统调度。与 §2.24 的未绑核单轮不可直接计算收益。
- **一致性**　6 × 600 帧的帧号、段号、源序号、目标计数、累计去重数、已确认数和 API dets（含 ID、颜色、BEV 坐标）六份摘要相同。每轮前 267 帧逐项对照 §2.24 记录，差异为 0。dets 最多 12 个有投影的目标，不能替代完整跟踪精度评测。三项 CTest 均通过。另用原验收脚本在 720P q80、未绑核、greedy 模式下测试，串行和异步各 6/6。
- **指标边界**　`latency_ms` 从开始读帧到更新发布槽并释放互斥锁，包括排队，不含入口节流、HTTP 传输、浏览器解码显示。旧 `stats.total_ms` 截至 JPEG 编完。异步 `pipeline_fps` 为近 30 个间隔的估计，串行仍为 1000/total_ms。正式吞吐用单调时钟的 `published_ms` 差值。除已包含在 `npu_ms` 的 DFL 解码以及包含在 `preprocess_ms` 的 letterbox ROI 拷贝外，分项按处理阶段计时。不要重复加总。

**长稳与真实收流**　异步、CPU 4–7，独立网络中 1 个板内客户端读 MJPEG 1800 秒。按帧核验边界、JPEG 起止标记、帧号严格递增、Content-Length 及同帧日志的 jpeg_bytes。客户端收到第 1～54002 帧，区间内跳帧 0。断开后发 SIGINT，流水线排空，总计发布并记录 54004 帧，回绕 202 次。按源序号对照 §2.24 的 267 帧，API dets、目标数和已确认数无差异，回绕的首帧均清空跟踪。板内单客户端的结果不能保证慢客户端或局域网不丢帧，HTTP 仍读最新一帧。

- 排除前 100 帧后 30.000 FPS，读至发布 P50 / P95 为 44.47 / 47.04 ms，发布间隔 P95 为 34.17 ms。超过 60 ms 的 319 帧中，308 帧在回绕后的前四帧内。最大值 107.99 ms 出现在第 29905 帧，源序号 0，读帧占 64.38 ms。回绕卡顿仍需处理。
- 每 5 秒读取进程 stat 和 thermal_zone0。平均 CPU 占用约 1.37 核，采样温度峰值 49°C。采样 RSS 峰值 182.69 MiB，第 5～10 分钟与最后 5 分钟 RSS 中位数 175.576 / 175.570 MiB，变化 −0.006 MiB，满足增长不超过 20 MiB 的目标。单次半小时观测无法排除更长时间的内存问题。
- 独立拉流再取串行、异步各 270 帧，按帧号对齐 §2.24 的 MJPEG。OpenCV 解码后排除含实时 HUD 的顶部 64 行，对剩余像素计算 SHA-256。两种模式各 270 帧全部匹配，含回绕后 3 帧。没有验证摄像头运动场景的换号率或主观闪烁改善。
- 默认参数单帧为 serial、跟踪关闭。禁用跟踪的异步单帧也正常。两种模式均拒绝覆盖同名指标文件。非法或缺失的 pipeline、空日志名均被拒绝。串行 SIGINT、异步 SIGTERM 在客户端收到 270 帧时触发，均发布 271 帧后正常退出。Release 队列单测连跑 30 次通过，Debug ASan/UBSan 三项单测通过，Agent/云台纯函数 134 + 23 + 50 + 25 条通过。未运行会控制设备和服务的整机回归。
- 30 分钟实测执行的是本机证据目录内 `soak.py long 1800`，读默认模型、视频，资源统计由 `audit.py` 离线完成。仓库版将路径显式传入、时长改为命名参数并整合资源汇总，另行实跑 30 秒验证。

**复现**　使用独立板端工程副本，备好 §2.22 的 data、第三方依赖，确认板端空闲。下列命令在 RK3588 本机工程根目录执行。隔离网络需要相应权限，每次指定全新的结果目录。

```bash
cmake -S edgevision -B build -DCMAKE_BUILD_TYPE=Release -DCROSS_COMPILE_RK3588=ON -DBUILD_TRACKING_TESTS=ON
cmake --build build --target edgevision_dashboard tracking_test threshold_test pipeline_test -j4
(cd build && ctest --output-on-failure)
unshare -n bash -c 'ip link set lo up && taskset -c 4-7 python3 scripts/bench_dashboard_pipeline.py ab'
unshare -n bash -c 'ip link set lo up && python3 scripts/soak_dashboard_pipeline.py long --seconds 1800'
```

本机证据在仓库忽略目录 `_test_results/pipeline_20261213/`。含改前备份、板端构建包、启动脚本、CTest、HTTP 验收、逐帧 JSONL 与资源记录。未部署服务，未测试摄像头、外网客户端或与语音同时争用资源的情形。

### 2.26 8090 车辆卡尔曼预测和两阶段关联（2026-12-13，本地未部署）

[实现范围、完整命令和审查报告](tech_notes/CPP_MOT_PHASE2.md)。使用 §2.22 的模型与高速视频，§2.25 的板卡、原生 Release 构建、异步管线、CPU 4–7、1080P q92 和隔离网络。保留原检测阈值 H=0.25 和同类 NMS=0.45。byte 的低分区间为 [0.10, 0.25)，高低关联 IoU 门槛分别 0.30、0.20，失配保留上限 500 ms。未增加神经网络。

**连续性对照**　同一段 highway_traffic.mp4 取首圈 267 帧。三组均记录相同的 1739 个高分、761 个低分 car 候选（每帧合计 P95 为 12），逐帧核对时间、索引、分数和画布坐标。high 指 byte 加 `--byte-high-only`。同号空档指一个视频段内某个已确认 ID 再次出现时，中间连续缺失的帧。不同 ID 同时缺失分别计数。换号和彻底消失可能不计入，因此结果不能作为换号率或人眼闪烁率。

| 跟踪方式 | 确认过的 ID 数 | 高分关联次数 | 低分续轨次数 | 同号空档段数 | 合计缺帧 | 仅缺 1 帧的段数 |
|---|---:|---:|---:|---:|---:|---:|
| greedy | 25 | 1687 | 0 | 50 | 129 | 26 |
| high | 27 | 1685 | 0 | 48 | 118 | 26 |
| byte | 23 | 1694 | 171 | 6 | 36 | 2 |

- 低分续轨共 66 段，其中 51 段在下一帧直接回到同号高分观测，覆盖 142 个低分帧。其余 15 段随即失配或片段结束。#6 在第 10～14 帧依靠低分续轨，第 15 帧回到高分。#30 第 157～172 帧连续 16 次低分续轨，第 173 帧回到高分。#29 第 193～206 帧仍有 14 帧空档。无实测观测时不补框。
- 每种模式另核对总计 535 帧（两圈加下一圈首帧）。三种跟踪模式的候选和关联在各自两圈内重复一致。off、greedy、high、byte 的高分检测条目、数量、去重计数与 §2.25 对齐，greedy 原有 ID 和颜色未变。同帧无重复 ID，回绕后首帧确认数为 0，所有低分 ID 与独立跟踪日志对应。
- 补测仓库的 car-detection.mp4（377 帧）和 person-bicycle-car-detection.mp4（647 帧）。三种跟踪模式在前者均有 2 段空档、缺 3 帧，后者均有 3 段空档、缺 5 帧。byte 分别低分续轨 4 次和 3 次，没有直接连到随后的同号高分观测。两个片段 car 候选数 P95 均为 1。缺少独立人工标注，不能据此判定低分匹配的正确率，未验证真实遮挡换号目标。

**性能**　关闭 track-log，打开 metrics-log。无 HTTP 客户端。三轮顺序 off/greedy/byte、greedy/byte/off、byte/off/greedy。每次启动新进程跑 1600 帧，丢弃前 100 帧，按 §2.25 公式用后 1500 个发布间隔计算有效 FPS。延迟为读帧开始至发布，P95 为升序第 1425 项。track_ms 包括选择 car、关联和 ID 绑定，draw_ms 包含框、标签、BEV 及 HUD。CPU 在进程存活期按用户态加内核态时间差除以墙钟差，RSS 每 250 ms 采样，温度每 5 秒采样。三轮各列分别取中位数。

| 模式 | 三轮 FPS | 三轮延迟 P95 ms | 延迟 P50 / P95 中位 ms | 关联 / 绘制 P95 中位 ms | 占用核数中位 | RSS 峰值中位 MiB |
|---|---|---|---:|---:|---:|---:|
| off | 29.992 / 30.001 / 29.999 | 45.796 / 45.876 / 45.809 | 43.378 / 45.809 | — / 1.99 | 1.331 | 181.49 |
| greedy | 30.000 / 29.997 / 30.000 | 46.919 / 46.984 / 45.929 | 44.110 / 46.919 | 0.015 / 2.98 | 1.357 | 180.89 |
| byte | 29.998 / 30.000 / 29.998 | 47.236 / 47.140 / 47.286 | 44.836 / 47.236 | 0.023 / 3.10 | 1.368 | 183.68 |

byte 相对 off 的有效吞吐保留约 100%，延迟 P95 增加约 3.1%，相对 greedy 增加约 0.32 ms。源视频节流上限为 30 FPS。三轮共 14400 帧，指标行数和帧号齐全。三种模式再分别关闭两类日志跑 HTTP 验收，均 6/6 通过。实际测试进程未部署到 8090 服务。

**其他验证**　Release 与独立 Debug ASan/UBSan 均 3/3 通过。tracking_test 的动态依赖无 OpenCV 或 RKNN。测试包括低分边界、低分孤框、失配后禁用低分复活、运动中漏帧找回、全局匹配与矩形门控。非法模式、零高阈值的 byte、无跟踪时请求轨迹日志、错误模式消融、阈值相等和空路径均被拒绝。显式 H=0.15 时 L 自动取 0.075，已有同名日志未覆盖。PC 上 `python -B -m unittest discover -s tests -p test_eval_tracks.py -v` 通过 4 项，使用测试夹具核验统计逻辑。

**byte 半小时收流**　CPU 4–7、1080P q92 异步，独立网络内单个本地 MJPEG 客户端。客户端读取帧号 1～54001，跳帧 0，JPEG 长度与对应日志均吻合。结束收流后 SIGINT 排空，总计发布 54003 帧。逐帧核对 202 次回绕，按源序号与首圈车数、dets（含 ID 和颜色）、低分记录、确认数一致。排除前 100 帧，30.000 FPS，读至发布 P50 / P95 为 44.48 / 47.23 ms，关联 P95 0.024 ms。每 5 秒采样，进程平均约 1.38 核，最高温度 49°C，RSS 峰值 182.88 MiB，第 5～10 分钟和最后 5 分钟中位数 175.14 / 175.76 MiB，变化 +0.62 MiB。超过 60 ms 的 322 帧中，300 帧位于回绕后的前四帧。最大值 131.61 ms 在第 31897 帧，源序号 123，预处理 66.22 ms，RKNN 调用 39.59 ms，原因未定。未测局域网慢客户端、摄像头和其他服务并发。

本机证据位于仓库忽略目录 `_test_results/byte_20261213/`。final/ 为 535 帧对照，perf/ 为三轮实测，qa/ 包含 HTTP 与 270 帧原始 MJPEG，clips/ 为补充视频关联日志，long/ 为半小时日志。verify.py 复核逐帧数据，video.py 生成演示。未将板端临时文件、视频、标注夹具或私密信息作为实测数据提交。

### 2.27 8090 H.264 硬解与 RGA 预处理（2026-12-14，本地未部署）

[实现、构建与复现](tech_notes/CPP_MEDIA_PHASE3.md)。沿用 §2.22 的板端模型和 highway_traffic.mp4，§2.26 的 async、byte、CPU 4–7、1080P q92 及原始 30 FPS 节流。单路、无 HTTP 客户端，逐帧写 metrics-log，关闭 track-log。板端 Debian 11，GCC 10.2.1，OpenCV 4.5.1，libavformat 58.45.100，libavcodec 58.91.100，libswscale 5.7.100，工程自带 librockchip_mpp.so.1，librga 的 pkg-config 报 2.1.0，运行时打印 API 1.8.1_[3]，内核驱动 v1.2.20。只用板上已有依赖。

**分组**　每种配置新进程跑 600 帧，预热 100 帧后按 §2.25 口径统计 500 个间隔。第一轮顺序为 OpenCV/CPU、MPP/CPU、MPP/center、OpenCV/center、OpenCV/RGA、MPP/RGA。后两轮各循环左移两位。共 18 次、10800 帧。下表取各列三轮中位数，三次 P95 另列。CPU 为看板进程用户态与内核态 CPU 时间之和除以采样墙钟间隔（1 核为 100%），含启动预热，进程 stat 每 250 ms 读取一次，RSS 为各轮采样峰值。外部 DMA、VPU 等设备资源不一定计入 RSS，未测整板功耗。

| 解码 / 预处理 | FPS | 三轮读帧至发布 P95 ms | P50 / P95 中位 ms | 采集 / 预处理 P50 ms | CPU 核 | RSS MiB |
|---|---:|---|---:|---:|---:|---:|
| OpenCV / CPU | 30.00 | 47.410 / 48.187 / 47.429 | 45.927 / 47.429 | 5.320 / 3.213 | 1.366 | 180.76 |
| MPP / CPU | 30.00 | 46.572 / 48.822 / 48.746 | 46.456 / 48.746 | 4.940 / 4.862 | 0.962 | 112.29 |
| MPP / center | 30.00 | 44.616 / 44.458 / 44.525 | 42.138 / 44.525 | 4.900 / 0.568 | 0.836 | 114.16 |
| OpenCV / center | 30.00 | 44.630 / 44.932 / 45.016 | 42.614 / 44.932 | 5.310 / 0.575 | 1.249 | 181.84 |
| OpenCV / RGA | 30.00 | 47.425 / 47.540 / 47.437 | 45.627 / 47.437 | 5.290 / 3.683 | 1.272 | 181.24 |
| MPP / RGA | 30.00 | 43.822 / 44.135 / 44.173 | 41.510 / 44.135 | 2.840 / 2.024 | 0.718 | 113.58 |

- **收益拆分**　单用 MPP，CPU 从 1.366 核降到 0.962 核，P95 反而增加约 1.32 ms。MPP 与 CPU 中心采样结合后，CPU 相对 OpenCV/CPU 降低 38.8%，P95 降低 6.1%。三轮有效窗口各含两次回绕，汇总 6 次回绕首帧 capture_ms 中位数从 52.22 降到 9.64 ms。原路径的 1500 个有效帧有 15 帧延迟超过 60 ms，新组合为 0 帧。这里的回绕样本量很小。30 FPS 是素材上限。
- **像素对照**　独立板端用同片 267 帧加回绕后 3 帧逐像素比较。MPP/CPU 的 BGR 画布、MPP/CPU 和 MPP/center 的有效 RGB 区域与原路径差异均为 0，灰边为 114。另用 car-detection.mp4（768×432、377+3 帧）对照，MPP/CPU 画布及有效 RGB 同样一致，非整数缩小跳过 center。高速片上 MPP/RGA 画布各通道绝对差均值为 1.109，OpenCV/RGA、MPP/RGA 有效 RGB 区域分别为 5.157、5.489（0～255）。两种 RGA 的 270 帧均有差异。
- **跟踪对照**　独立取 535 帧（两圈和下一圈首帧），四种非 center 配置记录车框，最终六组合再用三轮发布日志复核。OpenCV 和 MPP 各自搭配 CPU 或 center 的 API 检测、ID、色位、低分续轨、BEV 数据和计数摘要一致，逐项对齐 §2.26 首圈。另从客户端取 MPP/center 实际输出 270 张 JPEG，逐帧解码，去掉含实时耗时的顶部 64 行，其余像素与 §2.26 原版全部一致。
- **RGA 风险**　高速片首圈原版 1739 个高分 car 框。以 IoU ≥ 0.5 做同帧一对一匹配，OpenCV/RGA 共 1806 个框，其中 1642 个与原版匹配，MPP/RGA 共 1801 个框，其中 1640 个匹配。按 §2.26 同号空档统计，原版及 MPP/CPU 为 6 段、缺 36 帧，OpenCV/RGA 为 15 段、缺 42 帧，MPP/RGA 为 17 段、缺 53 帧。原检测只作一致性参考，没有人工 GT，无法据此计算精度或真实换号率。全 RGA 路径 P95 仅比 MPP/center 少 0.39 ms，暂保留为实验。
- **回归**　默认构建、只开 MPP、只开 RGA、两项全开均编译链接成功。Release CTest 三项通过，真实媒体验证单独运行。默认参数仍为 serial、off，原构建与全扩展构建的默认首帧键集合和 dets 相同。10 组非法配置或不受支持的输入被拒绝，包括 MPEG-4 Part 2 输入、缺失文件、缺失编译能力、不合法缩放。OpenCV/CPU、MPP/CPU、MPP/center、MPP/RGA 各自使用无日志进程跑 HTTP 验收，均 6/6。SIGTERM 在收到 270 帧后触发，发布 271 帧后正常退出。

**MPP + center 半小时收流**　首次尝试在约 600 秒结束，留下 18003 条逐帧记录但没有完整汇总，未计入以下数据。重测从新进程开始，日志独立落盘。使用 CPU 4–7、1080P q92、async、byte。网络命名空间内单个客户端连续拉流 1800 秒，收到 1～54002 帧，跳帧 0。客户端结束后发 SIGINT 并排空，总计发布 54003 帧。每帧 ID、段号、源序号、目标数、dets、低分与已确认轨迹和颜色逐项复核，202 次回绕，内容摘要与 §2.26 同帧数长稳记录一致。与客户端同帧的 JPEG 长度均吻合。

排除前 100 帧，吞吐 30.000 FPS，读至发布 P50 / P95 为 42.26 / 44.54 ms，发布间隔 P95 为 35.44 ms，回绕首帧 capture_ms 中位数 9.64 ms。超过 60 ms 共 2 帧，最大值 73.58 ms 在第 46723 帧，源序号 264，采集占 35.79 ms。平均进程 CPU 0.846 核，每 5 秒采样的最高板温 43.46°C，RSS 峰值 115.44 MiB。第 5～10 分钟和最后 5 分钟 RSS 中位数分别为 110.65 和 115.44 MiB，增加 4.79 MiB，低于 20 MiB 门槛。约第 1605 秒出现上升后维持至结束，未验证长时间内存趋势。未测外部网络或其他服务争用。

本机证据在忽略目录 `_test_results/hw_20261214/`，包含原始日志、构建与验证脚本、视频及哈希校验归档。以 `continuous/` 为完整半小时结果，`long/` 是中断记录。检查命令和各模式限制见 [审查报告](tech_notes/CPP_MEDIA_PHASE3.md)。

### 2.28 8090 RKNN 内存、INT8 后处理与多核（2026-12-14，本地未部署）

[实现与复现命令](tech_notes/CPP_NPU_PHASE4.md)。板卡与输入沿用 §2.27，RKNN Runtime 2.3.0、驱动 0.9.2。工程库与板载库的 SHA-256 相同。探针读到输入 NHWC 1×640×640×3、INT8、zp −128、scale 0.003921568859。框为 1×64×8400、zp −50、scale 0.1181124374，分类为 1×80×8400、zp −128、scale 0.003415440209。两输出都是仿射 INT8，逻辑和原生布局一致，无额外行填充。单帧两输出的应用数据量由浮点 4,838,400 字节降至 INT8 1,209,600 字节。这个计算不代表进程 RSS 或实际总线流量。

**看板实测**　单路 1080P q92、MPP、center、async、byte、CPU 4–7，源限速 30 FPS，无 HTTP 客户端，开 metrics-log，关 track-log。首轮按下表顺序，每轮左移两位。每配置三次新进程，各 600 帧，舍弃前 100 帧后按 §2.27 统计，其余列取三轮中位数。所有组吞吐四舍五入到两位均为 30.00 FPS。CPU 为进程占用核数，RSS 为 250 ms 采样峰值，设备分配内存可能未计入。

| I/O 与核心 | 三轮读帧到发布 P95 ms | 发布延迟 P50 / P95 ms | rknn_run P50 ms | 解码 P50 ms | 引擎整体 P50 ms | CPU 核 | RSS MiB |
|---|---|---:|---:|---:|---:|---:|---:|
| float auto | 44.525 / 44.559 / 44.524 | 42.169 / 44.525 | 14.811 | 0.71 | 16.19 | 0.837 | 114.04 |
| prealloc auto | 44.371 / 44.449 / 44.524 | 42.214 / 44.449 | 14.798 | 0.71 | 16.18 | 0.838 | 118.80 |
| int8 auto | 43.531 / 43.750 / 43.601 | 41.269 / 43.601 | 14.809 | 0.17 | 15.26 | 0.808 | 115.02 |
| dma auto | 43.362 / 43.406 / 43.197 | 40.992 / 43.362 | 14.803 | 0.17 | 15.02 | 0.801 | 112.86 |
| int8 all | 43.245 / 43.200 / 43.106 | 40.834 / 43.200 | 14.400 | 0.17 | 14.85 | 0.815 | 115.33 |

- 相对同轮组 float，dma 的引擎 P50 减 1.17 ms（7.2%），读至发布 P95 减 1.163 ms（2.6%），进程平均 CPU 少约 4.3%。单做浮点预分配，CPU 基本持平，峰值 RSS 中位数增约 4.76 MiB。int8 all 在这五组中 P95 最低，未测与其它 NPU 服务共享时的影响。
- 首版标量分类扫描的 int8 auto 解码 P50 为 1.01 ms，改用连续内存上的 NEON 最大值后降至 0.17 ms。dma 还把符号转换合并进中心采样，预处理 P50 由 0.702 降至 0.577 ms。首版与优化版各跑 9,000 帧，两个版本的逐帧检测、低分跟踪、ID、目标数及跨类去重数量都和 §2.27 的 MPP/center 记录一致。每次 600 帧摘要均为 `583d6dda493bcec644a32a0ed141128300d8b3fee93dbed086478893b9ff8bea`。无人工真值，不能据此推断检测精度变化。
- 优化版分组测量用本机存档 v2.tgz。最终候选把输入池初始化移到 HTTP 线程启动前，修正 RGA 缓冲区复用，独立命名离线测试程序并处理线程创建失败，增加收流脚本的 DMA 采样。未改 MPP/center 单帧推理逻辑。分组数据与最终候选的独立验收分开记录。

**最终候选 · 离线吞吐**　OpenCV 读完同一片 267 帧，中心采样得到 RGB 并缓存。各上下文预热 10 次，每轮共处理 267 帧，顺序按表循环左移一位，共三轮。统一起跑至线程结束，含输入、运行、取出、DFL、NMS、结果保存和线程等待。单帧耗时只计 run_inference。这里使用 int8 和 inputs_set，无视频节流、读帧、跟踪、绘制、JPEG 或 HTTP。三上下文各处理 89 帧。

| 配置 | 三轮总吞吐 FPS | 中位 FPS | 单帧 P50 / P95 中位 ms |
|---|---|---:|---:|
| 单上下文 core 0 | 66.372 / 66.554 / 66.538 | 66.538 | 15.022 / 15.063 |
| 单上下文 all | 68.076 / 68.290 / 68.136 | 68.136 | 14.541 / 14.642 |
| 三上下文分别绑 0、1、2 | 181.999 / 179.522 / 182.859 | 181.999 | 16.259 / 16.736 |

三上下文总吞吐为单核的 2.74 倍，单帧 P50 增加约 1.24 ms。单路跟踪未采用并发推理。先行 v2 构建三上下文中位为 184.947 FPS，两次构建的结果分开记录。浮点参考每圈高分 2,012 框、低分 1,451 框，预分配浮点、DMA 和九轮 INT8 的所有类别、分数、四个坐标以及框顺序均逐帧精确相等。

**最终候选 · 收流**　DMA auto，独立网络命名空间内经 18090 回环连接，120 秒，收到帧 1–3,602 无跳号，排空后共发布 3,603 帧，回绕 13 次。所有发布帧按全局帧号与 §2.27 的长稳记录对齐，检测、ID、低分续轨及跨类去重累计值一致。后者不会随视频回绕清零。排除前 100 帧，30.000 FPS，读至发布 P50 / P95 / 最大值为 41.113 / 43.448 / 46.682 ms，进程 CPU 0.812 核，每 5 秒采样峰值 RSS 107.74 MiB、最高温 43.46°C。可见 DMA-BUF 按 inode 去重，各次采样均为 25 个、51.49 MiB。RSS 与设备缓冲不能直接相加。未验证长时内存趋势和外部网络。

另取 270 帧看板实录，排除动态 HUD 顶部 64 行后，与 §2.27 原始 MJPEG 解码像素一致。INT8 与 DMA 各通过 6/6 项 HTTP 检查。证据在本机忽略目录 `_test_results/npu_20261214/`，含 measurements.tgz、playback.tar、acceptance.tgz、复核脚本及视频。

### 2.29 高速片左侧黑色轿车遮挡后换号（2026-12-14，本地未部署）

人工核对原片和 §2.28 输出，左侧黑色轿车从灰色 2 号车左边消失，从它右边露出。按车尾特征确认同一目标。旧版第 41–80 帧显示 13 号，第 115–193 帧显示 22 号。最后一次匹配时间 2633 ms，再次确认 3800 ms，相隔 1167 ms。帧号从 1 起算。原来的 500 ms 保留期在第 96 帧已超时，且两次观测框不相交。第四阶段的输出一致性核验保留了这个既有错误。

[跟踪器](../edgevision/tracking/tracker.cpp) 保持普通丢失时限。仅 byte 模式下，至少 5 次观测、丢失时小框被唯一且更靠前的大车框覆盖至少 70% 并接近其侧边，才记录遮挡车 ID。在连续高分匹配同一前车的条件下，旧轨迹从最后观测起最多保留 1500 ms。超过普通时限后退出常规匹配。只有另一侧连续两次高分观测确认的新轨迹，且横向位置、车顶高度、框尺寸相容、双向候选唯一，才允许恢复原 ID 和颜色。运动状态用新观测重建。低分不能复活旧轨迹，未观测时不画框，跨缺帧不连线。配置 `Config::occlusion_ms=0` 可关闭。greedy 与 off 路径不启用该规则。没有额外模型，也未用车牌、指定 ID 或帧号作算法输入。

**板端复现**　分别对修改前后源码使用独立构建目录。编译与运行在 RK3588 板端完成，使用独立网络命名空间，保持服务原状。

```bash
cmake -S edgevision -B build -DCMAKE_BUILD_TYPE=Release -DCROSS_COMPILE_RK3588=ON -DDASHBOARD_MPP=ON -DBUILD_TRACKING_TESTS=ON
cmake --build build --target tracking_test threshold_test pipeline_test edgevision_dashboard -j4
(cd build && ctest --output-on-failure)
unshare -n bash
ip link set lo up
taskset -c 4-7 build/edgevision_dashboard --port 18090 --video data/videos/highway_traffic.mp4 \
  --pipeline async --tracker byte --width 1920 --height 1080 --quality 92 --decoder mpp --preprocess center \
  --npu-io dma --max-frames 535 --metrics-log new.jsonl --track-log new.tracks
exit
python3 scripts/eval_tracks.py old.tracks new.tracks
```

- 对照版运行时使用 old 文件名。两版各 535 帧。逐帧比对候选索引、框、分数和匹配阶段完全相同。仅第 115–193 帧、第 382–460 帧共 158 条观测由 22 改为 13，其余车辆编号无变化。两圈都是同一遮挡事件。第 81–114 帧没有为 13 号画预测框。
- 同号空档数由 12 增至 14，原因是之前分成两个 ID 的车被正确续回，每圈多计一次空档。这个指标单独使用会误判。两版去掉前 100 帧后，跟踪 P50 / P95 分别为 0.0195 / 0.0227 ms 和 0.0210 / 0.0245 ms，仅单轮观察。
- CTest 3/3 通过。[跟踪单测](../edgevision/tests/tracking_test.cpp) 覆盖续回、色位与断点保留、低分拒绝、同侧返回、超时、前车丢失、跳帧、竞争和关闭。另从修复版 HTTP 连续收取 270 帧，排空后发布 271 帧，轨迹与修复版对照运行一致。慢放视频以 §2.28 的原始 MJPEG 和本次收流同帧并排，截取第 45–164 帧左侧区域，以 10 FPS 播放。
- 补测 car-detection.mp4（377 帧）和 person-bicycle-car-detection.mp4（647 帧）。使用默认 OpenCV、CPU、float 和 `--no-pace`，保持 async、byte、1080P q92，两版各 1,024 帧的 cars 记录逐帧一致。两段车少，尚不能判断密集交通中外观相近的车辆是否会误合并。
- 本机证据在 `_test_results/occlusion_20261214/`，包含两版源码归档、compare.sh、compare.py、extraclips.sh、记录和视频。该案例只能证明一个已知遮挡被修复。未评估全片真实换号率，不保证更长遮挡、同侧重现或前车失踪时的恢复。

### 2.30 网关、设备控制与语音互斥回归（2026-12-27，临时验证）

RK3588 原生编译，使用工作区版本、真实 UVC 和 RKNN 模型。异步看板、MPP 和跟踪 CTest 依赖另行维护的实验代码。下列数据是功能性检查，不能用来推算吞吐或识别率。服务回归通过临时 systemd drop-in 选择测试二进制，窗口结束后移除。未替换板上正式程序和配置。

| 检查 | 方法与结果 |
| --- | --- |
| 9000 | 两个订阅者各收 150 个完整 248 B 帧，序号均为 1–150。同时接入一个不读的客户端和 10 次短连接探针。SIGTERM 返回 0。 |
| 故障传播 | 占用端口、错误设备、测试链接注入初始化和推理失败，四组均退出 1。推理失败时客户端收到 0 字节。注入只返回错误，不提供检测框。 |
| 8088 与两个生产者 | 网关和云台分别启动。两个长连接都读到第 1 帧，8088 取到第 2 帧，原连接继续各收 30 帧。报警实读 0/255，常亮、熄灭、拒绝非法模式和恢复心跳均通过。 |
| 8080 / 8090 | 相机使用 USB by-path。预览单张 JPEG 80,026 字节，异步看板两次采样间隔约 0.5 s，帧号 1→17。预览和云台都在空闲 HTTP 连接存在时通过 6 s 内正常退出检查。 |
| 巡检 | 私有挂载隔离事件目录，临时阈值 20/18 °C，实际读数 37.0 °C，进入 THERMAL_ALERT，亮度 0/255。第二实例退出 3，首实例正常退出后心跳恢复。该试验只验证状态机，不代表芯片过热。 |
| Agent | `regress.py` 34/34，`explore.py` 15 项探测和 3 项副作用检查通过。板端 CTest 3/3。closing、guard、routing、intent_negative、class_route、target_select 分别通过 25、49、50、83、134、43 条。 |
| 语音父进程 | 用私有挂载切换 Agent，由真实 `voice_gateway --ask` 连续发问。启动推流、按单元名启动 edgevision、启动巡检均被互斥拒绝。预览占用相机时拒绝摄像头看板，随后仍返回芯片温度。此项未经过 ASR 或播报。 |
| 声学自检 | by-path 解析为麦克风卡 3、播放卡 2。本轮 Headphone Jack 为 on，播放窗口相对末秒基线为 −2.2 dB，低于 8 dB 门槛。端到端脚本在前置检查退出，唤醒和播报仍待实测。 |
| 部署 | 在板上临时目录测试 Agent 编译替换，随后故意令临时头文件编译失败，核对已安装的源文件、两个头文件和可执行文件校验值均未变。9 个 unit 经 `systemd-analyze verify` 无输出且返回 0。 |

当前工作树的复现入口为 [隔离构建脚本](../scripts/build/build_board_tests.sh) 和 [实机硬件回归](../edgevision/README.md#实机硬件回归)。脚本在板上生成 `gateway`、`fault`、`rpc`、`preview`、`gimbal` 和看板测试程序，禁止用故障注入版替换正式程序。默认检查基础看板。复现异步看板数据需使用支持异步流水线的版本，在 check_live.py 的摄像头参数后追加 `--pipeline async`。Agent 回归在空闲板上执行 `python3 regress.py --keep` 和 `python3 explore.py --keep`，需将测试脚本和 systemd 指向同一版程序。测试会真实启停服务。声学测试先确认 TTS 正在运行、麦克风空闲、扬声器可被麦克风听到，再运行 `bash loop_check.sh -v` 和 `bash test_e2e.sh`。本机脱敏证据位于 `_test_results/review_JQmfMeL2/evidence/`。

#### 2026-12-29 补验 · main 独立构建

板端从 `git archive ab929e6 deploy/cpp lab/agent lab/tests lab/voice lab/services lab/vision lab/build esp32_gimbal/host` 解包编译。核对压缩包 SHA-256 和 Git 提交号，使用板上 SDK、模型和设备。未包含本地未提交的跟踪、异步流水线、MPP 和 RKNN 实验改动。

- 网关、云台、预览、看板、Agent、巡检、8088 和语音网关共 8 个程序均完成原生编译，动态库均可解析。板端原来的 `/root/rkllm_deploy/gimbal_intent.hpp` 较旧，第一次编译 guard 测试误用了这个头。按 `g++ -O2 -std=c++17 -Ilab/agent -Ideploy/cpp/include` 重新构建 6 组测试，合计 384/384 通过。Agent 直接引用同目录的新头。
- 9000 的两个订阅者各收 150 帧，帧号均为 1–150，慢连接和 10 次探针未打断正常收流。四项故障检查通过，推理错误未发送检测数据。8088 LED 亮灭读数 0/255。8080 快照 73,838 字节，基础版 8090 间隔约 0.5 秒两次帧号为 1、16，预览与云台均能在空闲 HTTP 连接下正常退出。
- 回归 34/34，探索 15 项探测及 3 项副作用检查通过。巡检在独立挂载目录用临时阈值 20/18 °C 验证，实读 29.61 °C 触发告警，第二实例返回 3，退出恢复心跳。
- 真实语音网关 `--ask` 的纯文本入口拒绝三次冲突启动和一次相机抢占，随后能继续查询温度。未录音、未播音，尚未验证唤醒与语音问答。测试结束后移除临时服务覆盖配置，9 个服务保持 inactive / disabled，混音器状态文件前后相同。未正式部署。
- 本地脱敏证据在 `_test_results/evmain.Y7VSC9XB/evidence/`。

#### 2026-12-29 正式部署 · ab929e6

按用户要求跳过语音验收，基于上一次独立构建相同的源码归档重新在 RK3588 原生编译。6 组 C++ 测试合计 384/384 通过。正式看板链接时将 RUNPATH 设为 `/root/edgevision/third_party/mpp/lib`，使用与归档中 SHA-256 一致的系统 `librknnrt.so`。未替换系统共享库。

- 备份目录为板上 `/root/edgevision-backups/20261229-173825-ab929e6/`。先备份 32 个已有文件，再安装 36 个文件，新增 4 个头文件或脚本副本。安装后复核 36 个文件和 32 个备份的 SHA-256。8 个正式程序的动态库全部可解析，无临时目录依赖。
- 使用正式路径执行 Agent 回归 34/34，探索 15 项及 3 项副作用检查通过。仅重定向测试日志和输入文件，测试期间临时限制语音及 TTS 启动，结束后已移除限制。未录音、未播音，未测唤醒和语音问答。
- 通过 systemd 分别启动正式预览与摄像头看板。8080 收到 50,331 字节 JPEG，8090 两次采样帧号 8→19，输入为相机 by-path。两项均未重启且正常停止。独立网络命名空间复测正式文件时，网关和云台均能同时向两个订阅者与 8088 供帧，空闲 HTTP 连接下 SIGTERM 正常。巡检临时阈值 20/18 °C，真实温度 35.15 °C，告警灯亮灭值 0/255，重复启动退出 3。未改正式告警阈值。
- 9 个服务部署前后均为 inactive / disabled。LED 已恢复心跳，混音器一致，摄像头及服务端口已释放。脱敏证据在本机 `_test_results/evdeploy.lwhjS3Fz/evidence/`，板端备份目录下的 `acceptance/` 也有一份。
