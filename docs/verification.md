# SDK 2.3 基线迁移与验证记录

## S0 交付范围

Studio 从 `88bef76355e7fc4d0acca9612dc3daf018ea7581` 迁移至产品版本 0.2.0，SDK 固定为 `4c02983a99954e30453d18a4f8bb531def646fd2`。核对时 SDK 的 main 已到 2.4.0（`9fa8caa`）。本次构建使用锁定的 2.3.0 提交。Studio 继续提供 M3 单跳工具，主动事务、流、跨域、XCAPv3 和新工作台归后续里程碑。[依赖锁](../dependencies/xlink.json)

| 变更位置 | 实现决策 |
|---|---|
| CMake、bootstrap | 从安装包精确查找 2.3.0 的 kernel、codec、transport、endpoint，Linux 增加 socketcan_transport。bootstrap 构建至 M6 的 SDK 组件，Linux 启用 security_linux。 |
| Peer、Engine、Simulation、部署校验、SocketCAN | 使用 SDK 的公共端点、帧几何、Compact、Canonical 和准入接口。观察器在 RX 接纳后登记原始记录，在内核投递前完成字节索引。记录中只保存解析出的偏移和记录号。 |
| 录制与发布包 | manifest 增加 Studio 和 SDK 版本。bootstrap 在 SDK 安装目录登记核对过的提交。普通外部 2.3.0 安装包缺少该记录时，`sdk_commit` 为 JSON null。发布包的 `share/xlink-studio/build-info.json` 同时给出预期提交和实际来源。 |
| C/Python 载荷生成 | SDK 2.3 已归档旧工具。bootstrap 单独保存上游 `60d20e5:tools/xlink/idl.py`，生成时直接读取该 Git 对象。Host 运行时只链接 SDK 2.3 的产物。 |
| Windows | 配置脚本校验 MSYS2 的 OpenSSL 3.6.5 安装包摘要，显式链接对应的 UCRT64 静态 Crypto 库。打包时携带来源与许可。安装后测试检查 PE 导入，防止使用 3.x 头文件时意外链接到其他主版本。 |

## S0 原生发布验收

提交 `b1633ce` 的 Ubuntu 24.04 和 Windows Server 2022 CI 均通过。Linux 同时执行 SDK、Studio、无 Qt Host 和 vcan 验证。Windows 执行 SDK、五项 MCU 归档复验、Studio、载荷编解码及清理 PATH 后的便携包测试。[S0 CI 和发布包](https://github.com/X-Gen-Lab/xlink-studio/actions/runs/47288838116)

## S0 本地实测

| 验证入口 | 结果与边界 |
|---|---|
| SDK，Linux x86-64 | 从锁定提交进行干净构建，39/39 CTest 通过。包括 Linux 安全提供者、C++ codec 及重定位后的 C11/C++17 消费者。 |
| Studio，Linux Qt 6.8.2 | 4/4 CTest 通过。CLI 合同覆盖 16 项用例。另执行了上游载荷生成、C11 编译运行、Python 编解码、已安装 CLI 的来源检查、已安装工作台的 offscreen 自测。 |
| Studio，Linux Headless | 关闭 GUI 及 Qt I/O 后，1/1 CTest 通过。CLI 动态依赖中无 Qt。另用上游直接安装、无来源标记的 SDK 构建并录制，归档中的提交为 null。 |
| 历史 XCAPv2 与字段证据 | 夹具由 0.1.0 CLI 以种子 19 录制，含两轮 Compact、Classic、FD、REQUEST 和 RESPONSE。2.3 读取 39 条原始记录，可见 38 条观测，10 条完成解码。全部 JSON 观测的规范化 SHA-256 与旧版一致，2 组 RPC 被动匹配。重复分段测试另核对字段引用的是最先接纳的原始帧。[夹具](../tests/fixtures/studio-0.1.0) |
| Linux SocketCAN | 在 QEMU 启动的 Debian 6.12.117 内核上加载 can、can-raw、can-dev、vcan，用 MTU 72 的 vcan0 运行 SDK 和 Studio 验收程序。256 B SAMPLE 分别经 76 个 Classic 帧及 6 个 FD 帧送达。Studio 实收标准帧、扩展帧、FD 帧，采集与回放逐行一致。 |
| Windows x64 产物 | 使用原生 UCRT64 GCC 16.2、Qt 6.12.1、OpenSSL 3.6.5 生成 PE。执行环境为 Linux/Wine。Studio 4/4 CTest 通过，包含 Qt Virtual CAN 和 offscreen。另通过 Windows PE 导入检查、安装来源检查和 C11/Python 载荷生成合同。另在仅保留 Windows 系统目录的 PATH 下启动便携工作台并枚举 virtualcan。Windows 原生结果登记在上节。 |
| 软件吞吐 | 同一云主机对 30 万个虚拟 Compact 样本做一次 Release 测量。纯采集 163,379 样本/秒，采集并解码 104,109 样本/秒，回放解码 177,931 样本/秒。适用条件为 8 B 输入、两个 i16 字段、关闭 UI 和逐条输出。 |

### Windows 上游测试的可移植性

在 Wine / UCRT64 下直接运行上游 36 项测试，首次有 7 项未通过。五项 MCU 归档用 `sorted(Path)` 排列输入再计算哈希，Windows Python 和 POSIX Python 的路径排序不同。另有一个 CAN 向量夹具将标准管道用于二进制 I/O，以及一个反复配置和编译安装消费者的用例触及上游的 90 秒总超时。

Windows 验证脚本对向量夹具启用二进制标准流，为安装消费者预留 600 秒，并把五个原始归档复验脚本交给 MSYS 的 POSIX Python 执行。向量、归档哈希、断言及 SDK 生产源均取自固定提交。UCRT64 / Wine 下 31/31 项通过，包括全部 18 项 SDK 合同、二进制管道向量及安装消费者。其余五项归档脚本均已在 Linux 完整通过。另用 MSYS 的 POSIX Python 在 Wine 中按上游函数复算 13 份归档输入，全部匹配。Wine 上 MSYS Python 启动嵌套 CMake 时返回 `Bad address`，五项脚本在 后续 Windows 原生 runner 完成全链路复验。[Windows 验证入口](../tools/verify_windows_sdk.sh)

### 复验命令

Linux 从新的 SDK 目录开始。SDK 的 C++ 测试会使用上游锁定的 GoogleTest。

```sh
python3 tools/bootstrap.py --test
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$PWD/build-sdk/install"
cmake --build build --parallel 3
ctest --test-dir build --output-on-failure
python3 tests/codecs.py build/xlink-cli build-sdk/src
cmake --install build --prefix dist
python3 tests/installed.py dist
cmake -S . -B build-headless -G Ninja -DCMAKE_BUILD_TYPE=Release -DSTUDIO_GUI=OFF -DSTUDIO_EXTRA_IO=OFF -DCMAKE_PREFIX_PATH="$PWD/build-sdk/install"
cmake --build build-headless --parallel 3
ctest --test-dir build-headless --output-on-failure
```

在已配置且支持 CAN FD 的 vcan0 上执行以下两项。

```sh
build-sdk/build/tests/xlink_transport_socketcan vcan0
python3 tests/socketcan.py build/xlink-cli vcan0 examples/velocity.json
```

Windows 使用 MSYS2 UCRT64 shell，完整 SDK 复验使用 CMake 3.28 以上版本和 MSYS 的 `/usr/bin/python3`。原生构建、依赖打包及清理 PATH 后的运行命令见 [CI 工作流](../.github/workflows/build.yml)。

```sh
CMAKE_GENERATOR=Ninja python tools/bootstrap.py
bash tools/verify_windows_sdk.sh
bash tools/configure_windows.sh
cmake --build build --parallel 3
ctest --test-dir build --output-on-failure
python tests/codecs.py build/xlink-cli build-sdk/src
```

物理 HIL、实体 USB-CAN、总线仲裁和硬件时间戳仍待指定台架验收。虚拟总线和 Wine 结果分别只登记在其实际运行环境下。


## Studio 0.1.0 的历史验证记录

协议库固定到 xgen-link 的 60d20e55f128695ca25a5b47bcb42e168e936283。Linux 主机上游配置关闭 Wire v1，打开 M2/M3、示例及测试，13 项 CTest 通过。规范基线有 52 个编码及逐跳向量、35 个预算向量、9 条行为轨迹和 144 个状态转换。

Studio 的 CTest 通过真实入口覆盖以下边界：

| 入口 | 检查内容 |
|---|---|
| CLI / Python 合同 | Compact 固定字节与来源，未知映射、未知 Schema、代次错误、规范冲突；Classic / FD 重组与逐字段反查；超时、重复、CRC 损坏；历史数据重放与截断恢复；PCAPNG 布局、工程资源指纹、被动 RPC 关联和 16 个并发 CLI 会话 |
| typed I/O | 本地 UDP 大数据报、零长数据报和发送方保留，TCP 字节重组，Unix PTY 串口，记录后回放一致 |
| Qt CAN 插件 | 两个独立进程通过 Qt virtualcan 交换一条速度样本，接收端通过真实 SDK 解码 |
| Qt 工作台 | 离屏打开窗口，运行虚拟连接，用 Inspector 和 Device 核对同一记录 |
| Linux vcan | 两个 SocketCAN 入口实收标准帧、扩展帧和 FD 帧，验证原始过滤边界并比对录制与回放 |
| Windows | UCRT64 原生构建、CLI / Qt 合同、Qt 平台插件及运行库打包；以 CI 产物为准 |

### 0.1.0 虚拟负载实测

云主机 Linux x86_64，GCC 14.2，Release。以 `python3 tools/performance.py ./build/xlink-cli --count 300000` 生成 30 万个 8 B Compact 样本，每条解出两个 i16。下表为单次运行，含进程启动，关闭逐条 JSON 文本输出及绘图。

| 路径 | 耗时 | 样本/秒 |
|---|---:|---:|
| 仿真生成、解码 | 2.070 s | 144,925 |
| 仿真生成、原始采集与 SQLite 索引 | 1.841 s | 162,989 |
| 仿真生成、解码并采集 | 3.587 s | 83,632 |
| 离线回放与解码 | 2.168 s | 138,406 |

该次采集目录约 10.85 MB。高吞吐数字只适用于表中相应路径。增加记录大小、磁盘延迟、曲线数、并行链路或在线输出，需要重新测量。当前 10 万条/秒在原始采集路径达到，边解码边记录的测量值低于此数。

另以 100 Hz、25,920,000 个周期推进 72 小时虚拟时间，实耗约 204 秒，所有样本均解码。此用例检验逻辑时钟推进及长序列；真实进程持续 72 小时、热插拔、磁盘耗尽和设备长期稳定性留给指定参考 PC 与台架。

另在 50 条 Flow 上分别以 1 kHz 虚拟节拍生成两个信号，5 万条报文全部解码并记录，共 10 万个信号值。16 个并发 CLI 会话各装配 256 个逻辑节点的用例通过。Linux 离屏 Qt 工作台在一次运行中完成启动及两条样本的交互自测共 0.256 秒，空闲两秒后 RSS 为 39,524 KiB。这些数值不含物理显示合成器。Host Engine 无 Qt 构建通过，并以 AddressSanitizer 和 UndefinedBehaviorSanitizer 验证过主机合同套件。

## 真机验收

1. 记录 PC、操作系统、CPU、磁盘、适配器型号、硬件和驱动版本、CAN 仲裁/数据速率、监听模式以及部署快照。
2. 使用 `can-devices` 或系统接口列表核对设备。物理只听能力以厂商工具或独立分析仪确认。当前实现使用主机单调时间。
3. 在已配置台架用 `listen --interface … --project … --capture 新目录 --seconds 60` 采集，比较独立分析仪和 Studio 的 ID、DLC、FD 标志、有效样本数与缺口。
4. 拔出再接入适配器，观察会话终止与重新装配；使单节点换代后注入旧回复，核对目标代次和相邻节点的记录。
5. 按参考负载长时间运行，记录资源、帧率、磁盘高水位、UI 刷新间隔及丢失。达到要求后再登记硬件型号、可证明的发送完成点和验证范围。

## 可复查的资格记录

安装包内的 `share/xlink-studio/tools/qualification.py` 支持软件测量和独立台架记录比对。输出必须是新目录，每份报告包含状态、实际被测二进制 SHA-256 和时间。只有连续运行到终止断言、收发计数相等且事件丢失为零的浸泡测试才返回成功。显示与无界面构建均可运行。

```sh
python3 share/xlink-studio/tools/qualification.py software --bin-dir bin --project share/xlink-studio/examples/two-domain.json --seconds 259200 --output wall-72h
python3 share/xlink-studio/tools/qualification.py compare-trace --cli bin/xlink-cli --capture capture.xcap --reference independent-can.jsonl --output trace-check
```

台架人员需用独立分析仪记录与 Studio 相同的采集区间、方向和接口，按采集顺序导出 JSONL。每行提供接口编号 `interface`、整数 `can_id`、Studio 帧标志位 `flags`、原始 `dlc` 和有效载荷 HEX `data`。比较逐帧进行，遇到差异给出首个序号，空记录、显式缺口或不完整归档均导致失败。硬件型号、驱动、比特率、时间测量、拔插与 Bus-Off 行为需随独立台架记录登记。两份痕迹相等只说明这个区间内的顺序和帧内容一致。

Linux 自动化通过对子进程施加实际文件大小上限触发归档写入失败，并检查不完整归档状态。Windows 的短时软件路径由其原生 CI 执行。虚拟输入、Qt 离屏和短时测试在报告中保留各自的运行条件。
