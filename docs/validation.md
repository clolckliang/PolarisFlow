# 如何验证插帧结果

[返回快速开始](../README.md) · [查看算法与实机测试计划](design.md)

三项验证回答不同问题。先确定程序按时序输出正确数量的帧，再判断两个后端的结果是否一致，最后把生成帧与留出的真实帧比较。前两项通过也可能出现画质回退。

## 1. 检查时序和后端

按 README 构建并运行 CTest。可用 `ctest --test-dir build-vk -C Release -N` 查看注册的测试。若找不到 Python 3，CMake 会跳过 `cli`。

| 测试 | 覆盖范围 |
| --- | --- |
| `core` | 分数帧率、平移的方向与中点、切镜边界、UV 顺序、异常输入、部分块和平坦区域 |
| `cli` | 输出长度、片尾保持、拒绝截断文件和覆盖已有文件 |
| `gpu-parity` | 比较 CPU 与 Vulkan 的位移、SAD 及中间帧。要求两个 Vulkan 相关 CMake 选项都开启 |

下列结果来自代码提交 [bd08f33](https://github.com/clolckliang/PolarisFlow/commit/bd08f33e600fa433a10fadbda9ff95a25c96825a)，环境为 Linux x86-64、GCC 14.2、Release、FFmpeg 7.1.6、Mesa lavapipe（设备名 llvmpipe，LLVM 19.1.7）。这是软件 Vulkan 验证，不能据此估计 RX 590 的帧耗时。

README 中的 320×180、24 → 60 fps 示例使用半径 4。输入 24 帧，输出 60 帧，切镜数为 0。CPU 与 Vulkan 输出相同。若 FFmpeg 构建或测试源不同，先比较输入哈希，再比较同一环境中的两种输出。

| 文件 | SHA-256 |
| --- | --- |
| 输入 | `7d464d7b24aa4495e39b4734675715574b35e55d1a8c39ed19a20079da2a7163` |
| 两种输出 | `21babf02d935028abed367320f4ab3e87c0f9cb49951a6c1b92851cc0eaa3a86` |

## 2. 留出奇数帧，单独衡量插帧画质

用 FFmpeg 的 testsrc2 生成 61 帧 60p 画面，编号 0 到 60。只将 31 张偶数帧交给转换器，按 30 → 60 fps 重建。程序按输入时长输出 62 帧，其中第 61 号是片尾保持帧。检查所有偶数帧是否原样保留，画质评分只使用 1、3、…、59 这 30 个位置。

先累计所有待测像素的平方误差，再按 8-bit 峰值 255 计算 Y 平面 PSNR。色度、局部重影和时间稳定性仍需单独检查。

| 方法 | Y-PSNR，越高越好 |
| --- | ---: |
| 保持前帧 | 28.71 dB |
| 前后帧逐像素平均，半整数向上取整 | 31.00 dB |
| PolarisFlow，CPU，半径 4 | 29.83 dB |

本例中 PolarisFlow 比直接平均低 1.17 dB。优先检查运动边缘、遮挡和低纹理区域的错误匹配。一段合成样片只能提供回归基线，不能判断电影观感或与 Bluesky FRC 的优劣。

本次 61 帧源数据的 SHA-256 为 `760cca3c52c2f32c6eb731b12e062c64eeb95b2264edb9080b0702b426c18caa`。

### 复现方法

将下方代码保存为已创建的构建目录中的 `build/check_quality.py`，使用 Python 3.8 以上版本和 PATH 中的 FFmpeg。脚本在临时目录生成测试文件，不需要下载片源。运行时保留 Python 的断言检查。

```powershell
python build/check_quality.py build/Release/pf-convert.exe
```

```sh
python3 build/check_quality.py build/pf-convert
```

```python
from pathlib import Path
from tempfile import TemporaryDirectory
import hashlib
import math
import subprocess
import sys

exe = Path(sys.argv[1]).resolve()
pixels = 320 * 180
size = pixels * 3 // 2
raw = subprocess.check_output([
    "ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=size=320x180:rate=60",
    "-frames:v", "61", "-pix_fmt", "nv12", "-f", "rawvideo", "pipe:1"
])
assert len(raw) == 61 * size
print("source", hashlib.sha256(raw).hexdigest())
frames = [raw[i:i + size] for i in range(0, len(raw), size)]
with TemporaryDirectory() as folder:
    src, dst = (Path(folder) / name for name in ("in.nv12", "out.nv12"))
    src.write_bytes(b"".join(frames[::2]))
    subprocess.run([str(exe), "320", "180", "30", "60", str(src), str(dst), "4"], check=True)
    out = dst.read_bytes()

assert len(out) == 62 * size
assert all(out[i*size:(i+1)*size] == frames[i] for i in range(0, 61, 2))
assert out[-size:] == frames[-1]
sse = dict(hold=0, average=0, polaris=0)
for i in range(1, 60, 2):
    left, ref, right = (frames[j][:pixels] for j in (i-1, i, i+1))
    pred = out[i*size:i*size + pixels]
    for a, y, b, p in zip(left, ref, right, pred):
        sse["hold"] += (a-y)**2
        sse["average"] += ((a+b+1)//2-y)**2
        sse["polaris"] += (p-y)**2
for name, error in sse.items():
    score = 10*math.log10(255**2 * 30 * pixels / error) if error else math.inf
    print(f"{name:8} {score:.2f} dB")
```

## 3. RX 590 实机记录

每次只改变一个变量，如搜索半径、匹配器或同步方式。使用同一份输入、帧率和输出环境。先记下 `pf-probe` 的结果与 Vulkan 实际选中的设备，再记录下面的字段。还未实现的阶段填“未测”。

| 记录项 | 需要的信息 |
| --- | --- |
| 环境 | 提交号、构建类型、Windows 版本、GPU、驱动、显示刷新率 |
| 素材 | 输入哈希、尺寸、帧率、位深、场景、总帧数 |
| 配置 | 后端、半径、预热帧数、计时样本数 |
| 正确性 | 输入输出帧数、切镜位置、首个差异帧或一致性哈希 |
| 画质 | 留出帧 Y-PSNR、最差帧编号、边缘重影或撕裂的时间点 |
| 性能 | 每对输入帧的运动搜索时间、每个输出帧的合成时间、传输与等待时间，分别记 P50/P95/P99 |
| 播放 | 接入播放器后记录丢帧、音画偏移、跳转恢复、字幕和呈现时间 |

例如 24 → 60 fps 每秒约有 24 个源帧间隔、60 个输出时刻。不要把一次双向搜索的耗时按每个输出帧重复相加。显示间隔约为 16.67 ms，实际能否连续呈现还取决于解码、队列及渲染器。

## 4. 用 MVUtensils 作离线对照

[MVUtensils](https://github.com/myrsloik/mvutensils) 是 VapourSynth 的运动估计与补偿插件。这里通过 Python 单独调用，PolarisFlow 的播放器和离线核心都不依赖该插件。参考[上游实现](https://github.com/myrsloik/mvutensils/tree/858d6c9909fc5f6c1c53ffb7189e7ffaf177032a)，工程声明 GPL-2.0-or-later。本次测量使用发布的 Python 包。准备好 FFmpeg、CPU 转换器，在独立 Python 环境运行。

```sh
python -m pip install numpy==2.3.5 vapoursynth==82 vapoursynth-mvutensils==10
python tools/compare_mvu.py build/pf-convert
```

Windows 的转换器参数可换成 `build/Release/pf-convert.exe`。测试环境为 Linux x86-64、Python 3.12。输入 SHA-256 为 `760cca3c52c2f32c6eb731b12e062c64eeb95b2264edb9080b0702b426c18caa`。使用第 2 节的同一批 30 张留出帧。将 NV12 原样拆成 YUV420P8 三平面，验证各方法保留的原帧。MVUtensils 使用 8×8 块、AnalyseMany 的 radius=1 和 FlowFPS 的 blend=True。radius 指时间范围，PolarisFlow 的 4 指空间搜索半径。

| 方法 | Y-PSNR |
| --- | ---: |
| 前帧保持 | 28.71 dB |
| PolarisFlow CPU | 29.83 dB |
| 两帧平均 | 31.00 dB |
| MVU 整像素、无重叠 | 30.80 dB |
| MVU 整像素、重叠 4 | 31.05 dB |
| MVU 半像素、无重叠 | 31.09 dB |
| MVU 半像素、重叠 4 | 31.23 dB |
| 同上，仅关闭 extramask | 31.22 dB |

这组对照只改变 MVUtensils 内部的 pel、overlap 和 extramask。半像素与重叠合计提高 0.43 dB，无法解释两个实现之间的全部差距。下一组实验在 PolarisFlow 上单独加入半像素细化，固定同一输入和计时方法，再比较重叠块。还需要实拍平移、快速遮挡、细线、硬切和 24 → 60 的非中点相位。单段合成样片的分数不能预测电影观感或 RX 590 帧耗时。
