# S5 静态路由、组播与跨域 RPC

Studio 0.5.0 使用固定版 SDK 2.3.0 的 network、network_can、gateway、messaging 和 transport。部署、观察、候选差异、已装配的本地运行时分别有可查询的来源。仿真使用独立的节点身份、收发队列、单调虚拟时钟和 SDK 实例。

## 查看工程

在 Qt 中打开 `examples/routed-robot.json`，进入 Network。路径选择器按 RPC 展开请求和反馈的每一跳。图上的节点名称来自工程。悬停在路径行可以查看该跳的 CAN 分段数、接口、映射代次、队列与处理开销、最大封包和租约。网关行列出两个服务和上游回程预留。

```sh
xlink-cli topology --project examples/routed-robot.json --service 1
xlink-cli topology --project current.json --compare candidate.json
xlink-cli network-lab --project examples/routed-robot.json --service 1 --data 01020304 --drop-response
xlink-cli network-lab --project examples/routed-robot.json --service 2 --authorization lab-read-motor --data 01020304 --capture bridge.xcap
xlink-cli topology --session bridge.xcap
xlink-cli network-lab --project examples/routed-robot.json --group 1 --data 01020304
```

工程使用四条物理链路。域 1 的 Host 到 Bridge 穿过两台路由器，依次经过 Classic CAN、CAN FD 和 CAN FD。域 2 的 Bridge 到 Motor 再经过一条 Classic CAN。各链路有意复用同一对正向和反馈 CAN ID。两个域也复用了节点号。示例的终端业务是有界回显，`network-lab` 只在进程内传送实际 SDK 分段帧。

## 部署合同

- `devices[].runtimes` 声明节点的域、代次、端点和可接入接口。`network.channels` 绑定相邻两个节点、接口、两个方向的 CAN ID、链路介质、映射代次和最大封包。每个邻接项占用一条本机 SDK Router 链路。相同物理链路上的正反向映射必须互不冲突。
- `network.rpc` 绑定两端身份、请求与返回 Schema、独立的 `forward` 和 `feedback` 通道列表、跳数和独占期限。当前配置编译为 SDK 的精确静态路由。两条路径均须连通、无环并满足每一跳的容量。SDK 执行逐跳减一、租约到时拒绝及队列重试。非零 `lease_us` 从本地路由器装配时起算，零表示常驻。
- 声明的 `frame_us` 是该通道负载下单帧最坏传输成本。`queue_us` 是覆盖整个封包全部仲裁、阻塞和干扰的排队上界，`process_us` 覆盖非重叠的处理成本。Studio 通过 SDK 分段器取得仲裁次数，用 `xlink_transport_admit` 验证每跳，再求正向、业务、反馈之和。请求和反馈可使用不同路径。该结果依赖部署所填的上界，需要台架测量佐证。`record_period_us`、`silence_us` 和 `residence_us` 共同约束有界传输窗口。接口上的源速率、设备调度和并发试验由部署方验证。
- `network.groups` 以根节点、组地址、组代次和有序通道树描述分发。树可同时包含本地订阅与远端分支。SDK 在发布之前预留整个分支集合，并按组身份去重。同一共享接口经不同邻居转发时，两侧须声明 `shared_bus`。
- `network.gateways` 绑定一个上游 RPC 和一个下游 RPC。网关两侧逻辑身份须属于同一个物理 Device。请求和返回 Schema 对应一致。SDK 校验完整代理图的秩递减，并用两套独立 Delivery 实例分配与结算事务。部署中的授权引用描述应当核对的策略，业务授权由本地策略回调给出。

## 运行本地路由器

每台路由器只启用自己实际拥有的 Participant 节点及其完整接口集合。下例让 Relay A 在两个已经隔离并排空的 Linux 虚拟 CAN 接口之间转发。两个物理链路的驱动、邻接端和映射须与部署一致。

```json
[
  {"interface":1,"source":"vcan0","role":"participant","local_node":[1,10,3]},
  {"interface":2,"source":"vcan1","role":"participant","local_node":[1,10,3]}
]
```

```sh
xlink-cli session --project examples/routed-robot.json --ports relay-a.json --participant --router --isolation-ref isolated-lab-bus --generation-store epochs.db
```

输入 `{"command":"network.inspect"}` 查看本地绑定、每向实际接收与驱动接纳的帧数、最近路由结果和事务状态。发送端在其自己的长期会话中以 `{"command":"network.submit","service":1,"data":"01020304"}` 发起请求。演示终端可在 Bridge 上显式添加 `--route-echo 1`。Python 使用同包的 `RoutedSession.submit_routed()` 、`publish_group()` 和 `network()`。来自同一主机其他 SocketCAN 套接字的帧可能带有本地回显标志。运行时按输入接口、入向 CAN ID、链路代次和 SDK 记录身份接纳。

发送组播可用 `{"command":"network.group","group":1,"data":"01020304"}`，回执说明本地 SDK 已接纳。多个操作共用一个方向的带宽。消耗完允许的突发量后，调用方需按部署的 `record_period_us` 安排后续样本。观察 `network.inspect` 的逐跳结果可发现组播在额度恢复前到期。常规会话只在显式选择 `--router` 时装配这些本地运行时。进程重新启动时，须核实隔离条件并提高本地节点及映射代次，代次状态库应持续保留。

C++ 产品通过 `SessionConfig.routing` 注入业务处理器及可选的 `ProxyAdmission`。代理需要同一所有者线程上的两套域身份、已准入路径和经过业务策略确认的**原始上游绝对期限**。重试应返回同一依据的期限。授权回调按规则、操作令牌和请求内容返回有效期限或拒绝。示例的命令行授权字符串只用于隔离仿真；上线产品应接入自己的授权及可信时间合同。

## 证据与验证

`topology --project` 产生部署声明。`--compare` 产生候选工程的 JSON Patch。`topology --session` 读取采集绑定的部署和原始帧，输出每条有活动证据的物理方向、首末记录号和采集缺口。仿真捕获保留虚拟时钟来源。`verified_topology` 在缺少设备管理证明时返回 null。设备在线状态、物理身份、远端路由配置版本仍需独立证据。

`network.inspect` 的驱动接纳、下一跳接纳、目的端处理器执行和调用端响应分别记录。网关在其本地所有者线程读取 SDK 2.3 为已接纳代理工作写入的关联槽，复制两端服务、代次、操作令牌与期限。每笔代理有两个 M4 身份。不同域的事务编号可以都为零。SDK 保留的代理错误码为 0xF0 到 0xF5；业务处理器不能借用这些结果码。超时记为本地等待终止，远端结果保持 unknown。

`studio.network` 验证 NW-01 到 NW-10 和真实 Host 独立会话。它包含首份响应丢失、跳数耗尽、出口 BUSY、租约边界、组播去重与原子预留、代理环拒绝、链路换代及两域本地网关。Linux 还在三条内核 vcan 上运行四个独立 CLI 进程。`studio.network-cli` 检查采集来源与配置差异，`studio.network-workspace` 通过 Qt 离屏检查路径选择和接口明细。物理 CAN 和设备安全时间由后续 HIL 验证。
