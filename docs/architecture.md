# XLink Studio 架构与交付范围

当前领域模型及新录制合同见 [S1 多接口领域模型与 XCAPv3](domain-model.md)。下文的单接口布局记录了 S0 基线。

## SDK 3.0 装配

Studio 0.12 的 Observer、Participant、可靠事务与对象流通过 SDK 3.0 Runtime 装配。独立 Router 和 Gateway 继续由各自的公共组件推进。应用端共用会话能力查询和操作证据视图。工程可绑定官方 Manifest 与资源报告。具体合同和历史读取见 [迁移说明](sdk3-migration.md)。

## 依赖和所有权

桌面、CLI 与 Python SDK 是入口。Session 负责输入顺序与采集分流，Engine 单所有者推进 SDK。部署保存不可变快照，帧及字段均有独立生命周期。采集线程持有帧副本，Qt 定时消费有界队列。CLI 和离线测试可以完全脱离 Qt 运行。

| 对象 | 当前表示与身份来源 |
|---|---|
| Device | 可选物理身份。没有设备 UID 时仅显示被观测的逻辑节点与 Flow |
| Runtime | SDK 分析上下文与隔离的本地执行者 |
| Node / Endpoint | 部署域、节点、端点和代次；Canonical 接纳时由 SDK 核对线上身份 |
| Interface / Link | 会话绑定一个输入接口及部署链路。再次打开创建独立会话 |
| Channel | 静态 CAN 分配、表示、传输映射代次和重组状态 |
| Flow | 部署内 ID、通信双方、语义和版本化业务 Schema |

Observer 的 SDK 实例仅在本地解释给定部署。界面不能由被动观察宣称远端已激活、通过身份认证或实际执行了操作。Compact 的身份来自部署；源时标存在性单独表达。Participant 的单帧提交与 Simulator 的私有网络入口独立。离线 Replay 通过文件和虚拟时钟提供输入。

## 数据路径

1. 平台驱动先取得原生帧，保留标准或扩展 ID、DLC、FD/BRS/ESI、错误/RTR 标志及软件接收时间。Linux 接收队列的丢失计数变动产生 gap 记录。
2. Session 分配递增记录号，先交给 Recorder，再推进 Engine。SDK 实现传输与端点接纳；完整消息的每一段保留原始记录号。错误、重复、超时和未知 Schema 有显式结果。
3. Host 仅在 SDK 校验通过后，依据 Schema 的小端字段布局解析和缩放。观察结果携带字段来源；应用可关联 REQUEST/RESPONSE 身份，端到端结算留给事务所有者。
4. Qt 约以 30 Hz 消费批次。帧表保留 2,048 条，显示队列溢出有计数。每个 Scope 曲线有界保存 10 秒或 20,000 点，以每个显示像素的极值保留尖峰。Capture 保留原始输入与时钟事件。
5. 回放按原顺序驱动相同 Session。定位从开始重建分段上下文，并于指定时刻开放显示。模拟部署修改后仍可用原会话文件恢复字段。

## 文件合同

会话目录中的 manifest.json 保存部署、Schema、版本、连接描述和时间来源。frames.xcap 由 8 字节签名 XCAPv2（亦可回读 v1） 加 CR LF 开始。每个块有小端 u32 载荷长度、记录数和 CRC32C，最多 256 条。记录按小端顺序保存 u64 序号、u64 微秒、u32 CAN ID、u32 丢失数量、u16 标志、u8 DLC、u8 长度与实际字节。字节流和数据报以独立类型保存有界载荷，数据报同时保存发送地址及端口。部署快照 SHA-256 与 Schema 指纹用于发现内容变化。全零块头标记正常结束。读取器恢复最后一个完整校验块，完整块校验失败时报错。SQLite 保存每块的文件偏移和首记录号，索引丢失不影响顺序回放。文件落盘抵达系统页缓存；断电耐久性需目标磁盘实测。抓包可含业务明文，保存目录由用户选择。

## 设计稿条目与验证状态

| 设计内容 | 工程落点 | 验收边界 |
|---|---|---|
| 独立内核、固定 SDK、模块化单体 | CMake、host.hpp、Peer、Engine | 固定 Compact 向量，Canonical Classic/FD 分段、CRC、代次、超时 |
| Schema、设备视图 | 部署 JSON、版本化字段、自动展示、Schema 编辑 | 内置速度样例；已有业务布局可声明为定长字段。此描述格式属于 Studio 工程配置 |
| 接入和原始收发 | 静态提供者注册，Virtual、SocketCAN、UART、TCP、UDP、离线 Replay、显式 CAN 单帧发送 | 实物 USB-CAN 能力与硬件只听另测 |
| 记录回放、背压、分析 | Recorder、Replay、Scope、SDK 准入算法 | 分块恢复、校验损坏、回放一致性、数据缺口、CAN PCAPNG 导出 |
| 八个工作空间 | Qt Network、Console、Inspector、Scope、Device、Schema、Lab、Replay | 设备页提供观测值；仿真和回放复用真实 SDK |
| 运行模式、权限、重连 | 默认观察、显式 Participant、隔离仿真、会话重新装配 | 重开接口建立新会话；无自动写入重试或物理控制回放 |
| Python 自动化 | sdk/python | CLI 协议与流式结果；确定性种子与故障 |
| 测试和交付 | CTest、Python 合同、Qt 离屏测试、CI | Linux / Windows 构建，Linux vcan，实体台架独立验收 |

## 外部合同和后续交付

SDK 2.3.0 已提供 M4 可靠交付和停等流、M5 路由与网关、M6 时间、安全和授权组件。Studio 0.2.0 通过已安装的 kernel、codec、transport、endpoint 和 Linux SocketCAN 目标运行现有 M3 工具。Studio 0.3.0 的 Participant 已接入持久端口、单所有者调度和有界 SAMPLE 发布。Studio 0.3.1 的 Transaction Service 通过 SDK Delivery 和 Messaging CAN 绑定提供受信单跳 RPC 和 EVENT。Studio 0.4.0 在同一所有者和 CAN 收发通道上装配 SDK Stream。每个会话共享一个有界存储工作线程，接收对象、持久前缀与授权引用保存在 SQLite 清单中。远端设备的业务接纳、持久化结果和时钟交换分别需要产品合同。

Universal Boot 负责升级策略、签名、掉电恢复与结果验证，Studio 仅作为任务客户端。后续服务扩展包括 ROS 2、OTA、HIL、外部设备 Profile 与可授权的进程隔离插件。原稿中的动态市场、大规模多连接调度、主动业务回放、台架最坏时延、72 小时稳定性等独立跟踪。发布记录需写明设备型号、驱动版本、总线速率、PC 和磁盘；虚拟记录吞吐只说明相应测试路径。

## S5 多链路网络

NetworkPlan 从设备的逻辑身份和链路映射编译两向路径、组播树与代理图。NetworkRouter 持有一个域的 SDK 路由表和各邻接的 CAN TX/RX，沿用 SessionManager 的协议执行线程与持久代次准入。GatewayRuntime 由产品回调核准原始上游期限，按 SDK 本地关联槽分别记录上下游身份。Network Lab 和主动会话使用相同的路由器、Delivery 端点与网关适配器。[部署、仿真与验证](network.md)

## Application ownership (0.13)

The Qt-free SessionCatalog owns Participant attachments and input workers. Every input start, including replay seek, receives its own identity. The last four finished input views remain available in the catalog. The raw Recorder precedes a 2,048-observation display ring. Each document advances its own cursor and can measure what it missed. Slow consumers copy immutable handles outside protocol execution.

The ProjectService validates candidate projects before publication. ParticipantConnection holds a scoped Host grant independently of the input being browsed. Selecting an Observer or Replay input disables its send controls. The running Participant can be explicitly selected again in Sessions. Project replacement, explicit connection replacement and shutdown settle the old grant. The Host validates each submission.

RecordQuery bounds archive reads to one worker plus one replaceable request. Both success and error results carry the issuing revision. Workbench scope changes invalidate reads, historical journal pages and in-flight topology queries, including an A → B → A switch. Operation history continues to use the same SessionManager projection as CLI and Python.
