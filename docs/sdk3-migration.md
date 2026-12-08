# XLink Studio 0.12 Runtime 迁移

SDK 锁定为 [XLink 3.0.0 的 9b788ff](https://github.com/X-Gen-Lab/xgen-link/tree/9b788ff74d418c78e49a462bdba0dd1d674ccd4d)。Studio 使用已安装的 CMake 组件包及 SDK 的 Full 构建配置。Linux 额外使用 SDK 的 SocketCAN 端口，Qt CAN 和虚拟端口继续通过 Host 的平台接口提供服务。

| 范围 | 3.0 入口 | 回归合同 |
|---|---|---|
| Observer 和帧仿真 | `endpoint_can`、`can`、`codec`。Observer 用独立的 `xlink_t` 推进本地采纳 | Compact 固定向量、Classic/FD 重组、原始字节引用、记录与回放、错误和重复序号 |
| Participant SAMPLE | `xlink_publish_until`，通过 SDK Codec 和 CAN TX 交接给 Provider | 权限、精确生命周期、背压、序号、接口隔离、阻塞 GUI 的情况下继续调度 |
| 可靠事务 | `xlink_rpc_call`、`xlink_event_send`、`xlink_ingress`、`xlink_rpc_reply`、`xlink_cancel` | 请求与反馈丢失、代次、历史、取消及期限，事务数据与 XCAP 证据关联 |
| 对象流 | 每次有效会话中的对象合同装配 SDK Stream Runtime，使用 SDK 的 open、write、grant、finish、cancel | 绝对信用、FIN_ACK、存储、校验和恢复。完整保留 SDK 重放窗口后释放 |
| 路由与网关 | 3.0 Router、Network CAN、Gateway 和 Runtime 中的交付引擎 | 三链路静态路径、组播、跨域两段 RPC、反馈路径、原始证据 |
| 工程生成 | 官方 `tools/config/xlink_config.py` | 验证生成的 C11 装配与 Schema，用 Studio 导入官方 Manifest、采集和回读 Compact，并在虚拟 CAN 上执行官方投影中的 RPC |
| 历史读取 | 现有 XCAP 读入、旧版 Deployment JSON、历史载荷导出 | XCAPv2 仍可读取，XCAPv3 保留原始采集 SDK 元数据，离线重新分析使用当前 SDK |

Studio 在同一个会话所有者线程上推进已装配的 SDK 实例。每笔事务仍使用本机节点的共享消息身份分配器。CAN RX 绑定、安全接纳和平台 I/O 位于 Runtime 外层。Peer 换代用 SDK Delivery 的公共重新绑定接口，Router 和 Gateway 继续使用独立的公共组件。

## 官方部署产物

打开 `manifest.json` 时读取同目录的 `resource_report.json` 和 Manifest 声明的 `studio.json`。导入会核对路径、代次、Schema、发送及反馈 CAN ID、可靠参数及预算。录制保存完整 Manifest、资源报告和各自的摘要。资源报告的结果属于 SDK 条件模型，可通过 `xlink-cli sdk-deployment --manifest FILE` 查看，使用不含 CAN 投影的工程时也可查询声明。

当前 SDK 的官方 Studio 投影覆盖部分受信的单跳 CAN Flow。示例工程中的本地 Flow 保留在 Manifest，原生生成角色用上游夹具执行。Studio 的现有静态多跳、网关和动态对象流继续通过 Studio 工程开放。当前包中，未投影的 SDK 3 部署以及 UART/UDP 协议承载只能查看其声明，UART/UDP 原始观测沿用 Provider。端到端保护、可信源龄及远端部署需要产品合同和独立验证。

## 会话查询

会话 JSONL 的 `capabilities` 命令提供能力、接口、绑定和不可用原因。`operations` 返回事务和对象流的统一视图，其中会话、部署摘要、操作类型和操作 ID 共同构成身份。本地结算、对端反馈、持久前缀和对象校验采用独立证据。Qt 的 Operations 与 Python 的 `operation_history()` 使用同一 Host 投影。

## 复验

```sh
python3 tools/bootstrap.py --test
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$PWD/build-sdk/install" -DSTUDIO_SDK_SOURCE="$PWD/build-sdk/src"
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

禁用 `STUDIO_GUI` 和 `STUDIO_EXTRA_IO` 可以复验无 Qt Host。Linux 的 vcan 由原生 CI 配置。实体适配器时延、总线仲裁、断电和硬件时间戳在台架验收时记录。

安装包内的生成入口与 Qt Project 使用同一个依赖锁。参考部署位于 `share/xlink-studio/examples/sdk3-generated-robot.json`。选择与锁一致的 SDK 源码后，可在 Project 中生成并打开 Manifest，或从安装目录运行：

```sh
python3 share/xlink-studio/tools/generate_deployment.py share/xlink-studio/examples/sdk3-generated-robot.json --sdk-source /path/to/XLink --output generated
bin/xlink-cli validate --project generated/manifest.json
```
