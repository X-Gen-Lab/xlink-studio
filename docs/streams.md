# S4 单跳对象传输

Studio 0.4.0 使用 SDK 2.3.0 的停等 Stream、Canonical 与 Messaging CAN。工程声明一个方向的两个端点、正向和反馈 CAN ID、最大块、绝对信用窗口、重试、驻留、静默、空闲及历史期限。每条链路在一个会话中同时准入一个批量传输，历史保留期计入该预留。上限为每块 4096 B、每对象 4,294,967,295 B。空对象也需完成 OPEN、FIN 和对象校验。

## 双端示例

使用随包的 `examples/object-stream.json`。准备新建的虚拟 CAN 总线和本地日志对象。两个进程加载同一份部署。接收端采用部署指定的对象身份及本地存储位置，须由操作者或产品服务显式装配。这些元数据通过受权交接传给两端。程序不会从线上 OPEN 选取本地路径或自动信任对端声明的内容。

```sh
xlink-cli object-describe --file log.bin --type log
```

创建两份端口文件。Qt VirtualCAN 在 Linux 与 Windows 都支持下列示例，Linux SocketCAN 可以使用已配置的 vcan0。

```json
[{"interface":10,"role":"participant","source":"qtcan://virtualcan/can1?fd=1","local_node":[1,257,7]}]
```

发送端保存为 sender.json。接收端的 receiver.json 使用 `local_node=[1,258,9]`。在两个终端分别启动长期会话。

```sh
xlink-cli session --participant --ports sender.json --project examples/object-stream.json --isolation-ref fresh-test-bus --generation-store epochs.db
xlink-cli session --participant --ports receiver.json --project examples/object-stream.json --isolation-ref fresh-test-bus --generation-store epochs.db
```

下面是发送内容为三个 ASCII 字节 abc 时的完整命令。输入其他文件时将两端对象描述替换为 object-describe 的实际结果。新传输的清单路径必须是新文件。授权引用应对应产品的对象交接依据。

```json
{"command":"stream.start","service":200,"object":{"type":"log","size":3,"sha256":"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},"source_file":"log.bin","start_paused":true,"manifest":"sent.db","authorization_reference":"test-log"}
```

接收端使用发送端实际返回的 protocol_stream_id，零也是合法值。本例使用 start_paused，先取得实际流号。接收方装配完成后，在发送端输入 `{"command":"stream.resume","transfer":1}` 开始发送 OPEN。Qt 的“先分配流号”选项使用相同合同。

```json
{"command":"stream.start","service":200,"object":{"type":"log","size":3,"sha256":"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},"incoming_stream":0,"manifest":"received.db","authorization_reference":"test-log"}
{"command":"stream.inspect","transfer":1}
```

两个会话各自返回 Host transfer_id，后续操作使用对应会话的该标识。发送方观察到 finished 且 fin_ack_received 为 true 时已取得 FIN_ACK。接收方完成 SHA-256 校验并提交本地对象后，可从清单导出到新文件。

```sh
xlink-cli stream-manifest --manifest received.db
xlink-cli stream-export --manifest received.db --output received-log.bin
```

导出在目标目录组装临时文件，再次校验整对象 SHA-256，再以硬链接发布完整文件。目标文件必须尚未存在，目标文件系统须支持硬链接。SQLite 清单和数据块构成可独立携带的接收对象库；复制清单应在关闭写入进程后进行，或使用 SQLite 一致性备份。

## 进度与控制

| 证据字段 | 产生条件 |
|---|---|
| source_read | 已从文件读取到的前缀，包括单个预取块 |
| locally_queued | 发送 SDK 已复制的数据前缀 |
| peer_confirmed | 对端 ACK 经过 SDK 身份、代次、流号和偏移检查后的前缀 |
| accepted_prefix | 接收 SDK 已交给有界存储队列的前缀 |
| durable_offset | 接收端 SQLite FULL 同步事务已提交的连续前缀，发送方仅可显示受权检查点的历史值 |
| credit_limit | 排他的绝对字节上界；重复相同上界不会增加额度 |
| verified_local | 本地接收端已验证完整 SHA-256 并提交接收对象 |
| fin_ack_received | 发送端收到匹配的 FIN_ACK，反馈记录号可反查本会话原始事件 |

每个会话仅有一个协议所有者。哈希、按块读写和清单更新在独立的会话存储线程执行，每个已装配流最多有一项待完成存储工作。接收端存储忙时保留 SDK 原始记录，写入失败会结束本地传输。普通 ACK 表示接收前缀。FIN_ACK 的业务含义取决于接收端产品合同，固件签名、安装与启动由升级系统验证。

`stream.pause` 和 `stream.resume` 控制新块提交或新的绝对授信。已进入 SDK 的块继续按 SDK 的时限重试。暂停超过空闲期限后需要重新装配。`stream.cancel` 结束本地传输并由 SDK 尝试通知对端。在接收端开始时传 `"auto_credit":false` 可由 `{"command":"stream.grant","transfer":1,"limit":256}` 显式推进信用。`stream.list` 枚举操作；`stream.forget` 可回收归档快照。业务记录达到会话容量时须先回收已归档项。

## 重启与恢复

1. 通过产品接口查询受权的接收端持久检查点。C++ 使用 TransferRequest.recovery，返回经过产品确认的接收清单和连续前缀 SHA-256。内置离线提供者读取受信位置的接收方清单。CLI / Python 的 receiver_checkpoint 参数使用这一提供者。
2. 按部署合同关闭旧方向，排空队列，验证身份，更新两端所需的节点代次和通道映射代次。使用同一本地代次高水位库。重新打开后的 SDK 分配全新的流标识。
3. 先在发送端引用旧的发送清单、原始文件和接收检查点，再在接收端用新流号装配原接收清单。提供者应返回同一次恢复所依据的不可变证据。使用离线数据库交接时可向发送端提供关闭后的接收清单副本。
4. 核对两端逻辑身份、前一部署摘要、旧流号、对象类型、长度、SHA-256 及授权。验证接收前缀 SHA-256，同时核对源文件前缀。从接收端实际持久偏移重新开始。本地已确认 400 B 而接收检查点仅 256 B 时，恢复偏移为 256 B。
5. 新清单记录原检查点依据及新运行身份。没有可信持久检查点时只能显式开始新传输。远端管理与密钥协商需要独立的产品协议。

## 验证入口

`studio.streams` 使用真实 SDK 和隔离 CAN 注入逻辑偏移缺口、DATA ACK 丢失与 FIN_ACK 丢失，检查重复块、异步写入背压、信用幂等、文件内容、对象不匹配和失败恢复。另有取消测试持有真实 SQLite 写锁直至协议历史期结束，检查在途块的最终持久偏移、取消记录和下一笔传输的准入。恢复合同测试覆盖过期代次、变更授权、变更对象、重用流号及错误前缀。`studio.stream-api` 与 Linux vcan 工作流通过两个独立 CLI 进程完成退出、重新装配、从检查点恢复和导出。`studio.stream-workspace` 从 Qt 离屏页面发起真实会话并检查对端缺席时的终态。物理硬件的断电持久性、总线负载和驱动完成点由 HIL 台架验收。
