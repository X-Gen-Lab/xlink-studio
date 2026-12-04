# S2 双向 CAN 端口与 SAMPLE 发布

这次交付将 SocketCAN 和 Qt CAN 装配为持久端口。端口由会话线程创建和调用，收发在同一个连接上执行。Observer 端口面向只读采集。Participant 端口由明确选择的物理接口和部署通道装配。回放仍由 Observer 处理。

端口接收有界批次，发布请求携带独立发送票据和绝对单调期限。到达期限时拒绝提交。SocketCAN 通过 SDK Linux 端口交接发送副本，Qt CAN 通过框架交接拥有自身数据的帧。当前两种端口提供 DriverAccepted 证据。Qt CAN 将待写队列限制在 64 条，停止时检查队列排空，并等待后端离开 ClosingState。SDK 拥有单通道记录、分段、速率和过期状态。关闭装配前取消未完成的 SDK 任务并回收副本。

## 验收入口

两个独立进程分别运行监听器和发送器。自动验收使用监听器的 `--ready` 事件，事件在 CAN 端口建立之后输出到标准错误。下面使用 Qt 虚拟 CAN 连接，部署中的 Flow 与 payload 尺寸需匹配。显式传入的路径驻留上界用于 SDK 的传输 ID 回绕隔离。

```sh
xlink-cli listen --interface 'qtcan://virtualcan/can1?fd=1' --project examples/velocity.json
xlink-cli publish-sample --participant --interface 'qtcan://virtualcan/can1?fd=1' \
  --project examples/velocity.json --flow 70001 --data 85ff2d00 \
  --sequence 1 --count 3 --period-us 10000 --residence-us 100000
```

标准错误输出本地交接的帧数与释放的记录数。接收器在同一次连接中独立确认 Compact、Classic Canonical 和 CAN FD Canonical 样本值与序号。重复收发测试通过相同对象验证连接复用、接口身份、期限拒绝、观察者权限和关闭后的访问。

内存虚拟端口使用有界队列，虚拟时钟用于确定性验证期限和背压。可靠 EVENT 和 RPC 由 S3 接入。

## 长期会话与命令

Studio 0.3.0 提供工作区级 `SessionManager`。每次 `open` 分配进程内唯一会话代次。`start` 成功时，所有配置端口均已打开，每个会话有自己的所有者线程和单调时钟期限。会话可绑定多个部署接口。Participant 端口同时绑定域、节点号和节点代次，发送时校验 Flow 源身份。Observer 端口只接收。工程中可复用 CAN ID 和节点号。部署中的本地身份及映射由操作者确认，设备身份认证归 S7。

下面在已有部署和已配置的 CAN 接口上打开一个长期 Participant。每行输入一个 JSON 命令，每行输出一个 JSON 响应。会话启动成功时先输出一次快照。

```sh
xlink-cli session --project examples/velocity.json --interface vcan0 --participant
```

```jsonl
{"command":"publish","interface":1,"flow":70001,"data":"85ff2d00","sequence":1,"count":3,"residence_us":100000}
{"command":"wait","publication":1}
{"command":"events","limit":64}
{"command":"inspect"}
{"command":"stop"}
```

`publish` 返回本地排队编号。`wait` 取走对应发布的本地结果，`events` 取走一批原始输入和逐帧发送票据。慢消费者会在 `inspect.event_drops` 看到丢弃的事件数。每个接收记录带接口、链路代次和连续分配的本地记录号。JSON 控制通道仅保存有界最近待取事件；长期原始采集使用 `listen --capture`。驱动接纳数与 SDK 本地释放数分别累计。SDK 驱动 BUSY、期限到达、会话关闭均保留已接纳帧数。主线程等待输入或消费结果时，所有者继续工作。`stop` 和标准输入 EOF 都会执行关闭流程。停止之后可以取回已排队工作的终态。CLI 最多保留 256 个待取发布结果。

多个接口通过 `--ports ports.json` 绑定。以下端口文件配合 `examples/two-domain.json`，并且只有显式给出 `--participant` 才能开启配置中的发送权限。

```json
[
  {"interface":10,"source":"vcan0","role":"participant","local_node":[1,257,7]},
  {"interface":20,"source":"vcan1","role":"observer"}
]
```

单接口部署只有一个 SAMPLE 发布节点时，CLI 可以从部署推导本地身份。存在多个候选时须在端口文件选择 `local_node`。同一会话内每条使用过的通道保留 SDK 端点、速率和传输 ID 状态。首次发布确定该通道的 period、residence 和最大 lifetime，后续请求须满足相同的合同。跨会话重新装配前，操作者需保证旧在途帧已隔离并核对相应的链路与映射代次。

## 调度与关闭

每个所有者复用一个等待器，联合处理命令通知、驱动读写就绪和 SDK 最近期限。Linux 无 Qt 路径使用 eventfd 和 ppoll。Qt CAN 使用所有者线程上的 Qt 事件循环，内存虚拟端口在入队和释放容量时唤醒对端。每次轮转限制 RX 和 SDK 工作量。端口忙且驱动仍报告可写时，重试最短间隔为 1 ms。无工作的所有者等待事件。显示层没有协议定时职责。

`stop` 关闭新命令入口，结算积压命令，取消尚在推进的 SDK 副本，然后停止接收、排空和关闭驱动。每个端口提供同步复制合同。驱动无法确认排空或关闭时，会话保存故障，进程隔离该端口资源，并阻止按相同配置源重新打开。隔离资源占用进程的端口额度直至退出。进程内最多 256 个活动或隔离端口，每工作区最多 64 个会话，每会话最多 32 个接口。默认未结算命令上限为 32，可消费事件上限为 1024。Native CAN 的物理完成点、Bus-Off 及热插拔仍需硬件台架验收。

## 回归入口

`studio.runtime-session` 覆盖多接口共用 CAN ID、双向真实 SDK 传输、跨命令继续使用通道、旧会话拒绝、慢消费者、空闲等待、关闭部分已发送的任务，以及故障端口隔离。`studio.runtime-blocked-gui` 在真实 Qt 事件回调内阻塞主线程，检查同一套 Host 合同。Qt VirtualCAN 和 Linux vcan 上的 `tests/session_cli.py` 使用两个长期 CLI 进程双向交换 Classic Canonical 记录。物理 HIL 独立验收。

Qt VirtualCAN 插件将进程内虚拟总线服务绑定到首次连接的线程。Studio 在独立的 Qt 事件线程初始化该插件，首个会话关闭后其他会话仍可继续使用虚拟总线。每个会话的 CAN 端口和 SDK 仍由自己的所有者线程推进。测试覆盖同进程多节点、首个会话退出、替换会话及再次连接。`can-devices --plugin virtualcan` 可查询插件实际提供的接口。
