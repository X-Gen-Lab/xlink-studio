# S1 多接口领域模型与 XCAPv3

## 部署版本 2

工作区提供逻辑设备、执行域、节点和端点。接口连接物理链路，绑定将一个逻辑 Flow 放到指定接口上的 CAN 通道。一个 Flow 可复用多个绑定。支持同 CAN ID 出现在不同链路，也支持相同 Node ID 在不同域出现。每个 Observer 拥有独立的 SDK 接纳上下文。

```mermaid
flowchart LR
    Device --> Runtime
    Runtime --> Node
    Node --> Endpoint
    Runtime --> Interface
    Interface --> Link
    Flow --> Endpoint
    Binding --> Flow
    Binding --> Interface
```

[双域示例](../examples/two-domain.json)在两条独立链路复用相同的 CAN ID 和节点编号。两个不同的 Runtime 属于同一个设备，另一个 Runtime 同时接入两条链路。

| 字段 | 含义 |
|---|---|
| `links[].id` / `generation` | 物理链路与其装配代次 |
| `interfaces[].id` / `link` | Host 接口及对应链路 ID |
| `devices[].uid` | 工程声明的物理设备身份 |
| `runtimes[].interfaces` | Runtime 在共享链路上的接口 |
| `nodes[].domain` / `id` / `generation` | 逻辑节点所在域、节点编号和生命周期 |
| `nodes[].endpoints` | 属于该节点的端点编号 |
| `flows[].source` / `destination` | `[domain, node, endpoint, generation]` |
| `bindings[]` | `interface`、`can_id`、`mode`、逻辑 `flow` 和映射 `generation` |

同一物理链路上的 CAN ID 有统一逻辑含义。在同一接口重复配置一个 CAN ID 会拒绝。声明了 Runtime 所有权时，其节点的端点和链路必须与对应 Flow 一致。跨域路径留给网关里程碑。第 1 版文档导入时转换为同一逻辑模型，保留原始 JSON 及部署指纹。Host 以只读 DeploymentSnapshot 装配解码器。

CLI 用 `--interface-id` 选择物理输入对应的部署接口。Qt 在连接实物时提供接口选择。虚拟会话和回放在同一会话输入中处理全部接口。事务关联、采样统计、曲线和字段证据以接口为边界。监视两个接口上的同一逻辑事务时，会分别显示观察结果。

```sh
xlink-cli validate --project examples/two-domain.json
xlink-cli simulate --project examples/two-domain.json --count 2 --capture two-can.xcap
xlink-cli replay --session two-can.xcap
xlink-cli analyze --session two-can.xcap
xlink-cli pcapng --session two-can.xcap > two-can.pcapng
```

## XCAPv3 原始记录

会话目录使用 `manifest.json`、`records.xcap` 和可重建的 `index.sqlite`。Manifest 的格式号为 3，包含会话 ID、时钟来源、构建来源、不可变部署快照及其 SHA-256。记录号在整个归档中按入队顺序递增。帧在协议解析前进入原始记录队列。

文件以 `XCAPv3\\r\\n` 开头。块头由三个小端 u32 组成，依次表示载荷字节数、记录数和载荷 CRC32C。每块最多 256 条，全零块头表示正常结束。每条记录以小端编码，顺序为 u64 记录号、u64 相对单调微秒、u16 接口 ID、u64 链路代次、u32 CAN ID、u32 丢包数、u16 标志、u8 DLC、u8 实际帧长度及数据。字节流和数据报沿用其独立记录类型。接口和链路代次均为零表示会话级时钟推进。尾部不完整时可回读完整块，CRC 错误会终止读取。刷新到操作系统页缓存是当前记录器可观测的完成点。

每个映射的解析证据可引用组成报文的原始记录。输出标注本地观测、驱动交接或本地协议接纳来源。PCAPNG 导出以独立接口描述块关联各接口上的 CAN 原始帧。旧版 XCAP 只读回放，历史记录缺少逐帧接口及链路代次时沿用文件中已有的信息。

多服务历史事件留给后续里程碑。XEVT 将独立记录活动操作、策略和状态迁移，引用原始归档。当前 `replay` 用随会话归档的部署重新分析原始输入。历史事件及当前解析结果在后续服务中各存一份证据。回放路径只调用 Observer。

## 验收覆盖

- CLI 真实 SDK 以同 CAN ID 解码两个域。检验源代次、映射代次、每个字段的组成帧和 PCAPNG 接口号。
- 验证共享链路冲突、含糊的物理输入选择、未声明端点和 Runtime 未接入路径。
- CLI、Python 和 Qt 通过真实入口读取采集数据。Qt 离屏测试在同一虚拟会话投影两个接口。
- 原有固定向量、分段、RPC 被动关联、XCAPv2 回放、PCAPNG 和故障合同继续执行。
