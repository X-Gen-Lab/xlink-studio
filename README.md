# XLink Studio

XLink Next 的 C++20 / Qt 6 嵌入式通信工程工作台。GUI、命令行与 Python 自动化共用 Host Engine、部署校验、记录和回放。Studio 0.12.0 使用 XLink SDK 3.0.0，在 Classic CAN 和 CAN FD 上提供单跳可靠通信、对象传输，以及静态多跳 RPC、组播和跨域代理。[路由与网关操作手册](docs/network.md)
[工作台导航、分屏和快捷键](docs/workbench.md)

单跳对象传输支持文件源、接收清单、SHA-256 校验与 Qt Streams 页面。[双端命令和检查点恢复](docs/streams.md)

## 启动

需要 CMake 3.21+、C++20 编译器、Qt 6.4+ Widgets、Qt Network / SerialPort / SerialBus、OpenSSL 3.x、SQLite3、nlohmann-json 3.10+、Python 3.10+ 和 Git。Ubuntu 可安装 `qt6-base-dev qt6-serialport-dev qt6-serialbus-dev libssl-dev libsqlite3-dev nlohmann-json3-dev ninja-build`。Windows 使用 MSYS2 UCRT64。运行 `CMAKE_GENERATOR=Ninja python tools/bootstrap.py`，再用 `bash tools/configure_windows.sh` 配置原生 Release 构建。完整 SDK 复验步骤见[验证记录](docs/verification.md)。该脚本校验并单独提取 OpenSSL 3.x 开发包。其余构建与测试命令相同，工具链清单见 CI。

```sh
python3 tools/bootstrap.py --test
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$PWD/build-sdk/install"
cmake --build build
ctest --test-dir build --output-on-failure
./build/xlink-studio
```

`-DSTUDIO_GUI=OFF` 生成无界面工具。已安装的 SDK 可直接通过 `CMAKE_PREFIX_PATH` 使用。SDK 提交固定为 `4c02983a99954e30453d18a4f8bb531def646fd2`。原有 `build-sdk` 使用旧版本时，指定新的 `--work build-sdk-2.3`，并将 CMake 前缀指向相应的 `install` 目录。

[四层工程样例](examples/chassis/chassis.xlink.json) 通过 SHA-256 引用类型定义、端点合同、设备 Profile 和部署清单。打开时校验版本、内容和端点方向；采集归档完整快照。GUI 资源树按已声明的 Device、Runtime、Node、Endpoint 分组。

## 在五分钟内验证一条链路

```sh
./build/xlink-cli simulate --project examples/velocity.json --count 3 --capture drive.xcap
./build/xlink-cli replay --session drive.xcap
./build/xlink-cli inspect --can-id 0x08000123 --data 0403020185ff2d00
./build/xlink-cli inspect --raw-only --can-id 0x08000123 --data 0403020185ff2d00
./build/xlink-cli budget --input examples/budget.json
```

第一条样本为 −123 mm/s 和 +45 mrad/s。每个字段列出相应记录号、字节偏移和长度。第三条命令使用内置示例部署；第四条演示无映射时的结果。离线回放使用会话自带的部署与 Schema。新录制须使用新的目录名。多域、多接口配置及 XCAPv3 见[领域模型与录制合同](docs/domain-model.md)。

在桌面选择「虚拟连接」，进入 Inspector 选中记录、点击字段以查看原始字节。Scope 可切换信号或冻结显示，Device 列出最后一次观测。Schema 页面可编辑、校验及另存部署。Lab 通过种子及故障选项运行仿真。先选择「记录到…」再开始连接即可保存会话。Replay 支持变速、暂停、单步，以及从起点重建状态后定位。

长期会话可绑定多条 CAN 接口，在独立协议线程收发 SDK SAMPLE，并报告每帧本地交接证据。事务工作区支持按部署 Schema 发起调用、查看回复原始帧和取消本地等待。示例工程和双端命令见[可靠事务](docs/transactions.md)。SAMPLE 命令示例和容量限制见[主动运行时](docs/participant-runtime.md)。

## Linux CAN

在系统已配置的 CAN 或 CAN FD 接口上执行以下命令。如无明确部署，实时监听默认仅输出原始记录。接收时间取自主机单调时钟。

```sh
./build/xlink-cli listen --interface can0 --seconds 20 --project examples/velocity.json --capture can0.xcap
```

主动发送由单独的 `send --participant` 入口向指定接口交接一帧，成功时报告 `driver_accepted`。软件只读监听与控制器硬件只听模式需分别确认。Windows 和 Linux 提供 Qt SerialBus 厂商插件入口，使用 `xlink-cli can-devices` 查询本机插件及设备，以 `qtcan://插件/设备` 指定接口。仅 Qt 虚拟后端完成自动验收。实体 USB-CAN 的型号与驱动单列验收。

## 其他传输和导出

`providers` 列出当前构建实际装入的适配器。UART 和 TCP 保留字节流；UDP 保留完整数据报、发送方和端口。三者共用采集回放入口。使用 `-DSTUDIO_EXTRA_IO=OFF` 可裁剪 Qt I/O 适配库，Host Engine 的公开类型与构建依赖保持独立。

```sh
./build/xlink-cli listen --interface udp://127.0.0.1:9900 --seconds 10 --capture udp.xcap
./build/xlink-cli listen --interface 'uart:///dev/ttyUSB0?baud=115200' --seconds 10
./build/xlink-cli listen --interface tcp://127.0.0.1:9901 --seconds 10
./build/xlink-cli analyze --session drive.xcap
./build/xlink-cli pcapng --session drive.xcap > drive.pcapng
python3 tools/performance.py ./build/xlink-cli
```

`analyze` 按 Flow 统计采样间隔、未观察到的序号、被动匹配请求与应答的往返耗时。P50/P95/P99 采用最近 1,024 次观测；最大值覆盖整个会话。纯采集可使用 `--capture-only --capture 新目录`。

PCAPNG 使用标准 SocketCAN 链路类型，附带原始记录号、丢帧统计与相对时间说明。跨平台二进制从 CI 的 Artifacts 获取；Linux 需要相应运行库。工程可在同一虚拟会话和回放中观察多个接口，物理输入也可通过独立窗口并行观察。Scope 可按接口、Flow 和字段固定多条曲线。

## 生成部署与 Schema

```sh
python3 tools/generate_deployment.py build-sdk/src/examples/generated/deployment.yaml --output build/generated
./build/xlink-cli validate --project build/generated/manifest.json
./build/xlink-cli sdk-deployment --manifest build/generated/manifest.json
```

生成 YAML 需要上游固定的 PyYAML 6.0.3，JSON 输入只需要 Python 与 C11 编译器。工作台通过 Open project 打开生成的 `manifest.json`，同时载入 `resource_report.json` 与官方 CAN 投影。所有声明的 Flow 都保留在证据中。当前能运行的投影范围由上游的 `studio.omitted_flows` 标注。 [迁移合同](docs/sdk3-migration.md)

### 导出历史 C11 与 Python 载荷

```sh
python3 tools/generate_codecs.py --cli ./build/xlink-cli --project examples/chassis/chassis.xlink.json --flow 70001 --name Velocity --out build/codecs
```

历史载荷导出按需从固定 Git 对象读取原 IDL 工具。一旦对象存在，本命令可离线运行。使用自定义 SDK 目录时传入 `--sdk-source 对应目录/src`。Studio 导出具有明确字段偏移的定长载荷。输出的 C 和 Python 类型使用原始整数，缩放和物理单位保留在 Studio 的 Schema。Qt Schema 页也可以单独导出 IDL。

## 自动化与验证

`sdk/python/xlink_host.py` 提供流式的 `Host.simulate()`、`listen()` 和 `replay()`，可通过 `XLINK_CLI` 指定可执行文件。CLI 的标准输出是逐行 JSON 观测，标准错误输出会话摘要。回放返回 3 表示已读取所有完整块但缺少完整结束标记，2 表示校验或 I/O 错误。

- [设计稿 22 节对照与 ADR](docs/decisions.md)
- [验证结果、吞吐与台架验收](docs/verification.md)
- [架构、证据边界与阶段验收](docs/architecture.md)
- [协议与采集合同测试](tests/contract.py)
- [Linux / Windows 构建与 vcan 验证](.github/workflows/build.yml)
- [XLink Next 规范](https://github.com/X-Gen-Lab/xgen-link/tree/9b788ff74d418c78e49a462bdba0dd1d674ccd4d/docs/specification)
