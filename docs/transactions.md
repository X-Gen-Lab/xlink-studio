# S3 单跳可靠事务

Studio 0.3.1 将 SDK 2.3.0 的 Delivery、Messaging CAN、Canonical 和 Transport 装配到 Participant 的所有者线程。在同一域的受信 CAN 链路上，客户端可调用 RPC 或发送要求 RECEIVED / DELIVERED 确认的 EVENT。只有在目标端部署了匹配的业务处理器时才有相应服务。示例服务用于验证字段编解码和结果回送。

## 在虚拟总线上运行两个节点

工程 `examples/reliable-services.json` 定义客户端节点 257、服务端节点 258、接口 10，以及两个业务服务。第一次使用一条新建、独占的虚拟总线时，在两个终端依次运行下列命令并保持两个进程打开。Windows 便携包使用 `bin/xlink-cli.exe`，工程文件位于 `share/xlink-studio/examples`。

```sh
xlink-cli session --participant --project examples/reliable-services.json --interface 'qtcan://virtualcan/can1?fd=1' --isolation-ref fresh-virtual-pair --generation-store state/epochs.db --echo-service 100 --accept-event 101
xlink-cli session --participant --project examples/reliable-services.json --interface 'qtcan://virtualcan/can1?fd=1' --isolation-ref fresh-virtual-pair --generation-store state/epochs.db
```

在客户端逐行输入。打开时的 `running` 表示端口启动，`transaction.services` 的 `active` 表示该方向的接收映射已过隔离等待期。

```json
{"command":"transaction.services"}
{"command":"transaction.submit","service":100,"fields":{"linear_velocity":-123,"angular_velocity":45},"timeout_us":2400000}
{"command":"transaction.inspect","operation":1}
{"command":"transaction.submit","service":101,"data":"85ff2d00","timeout_us":2400000}
{"command":"transaction.list"}
```

RPC 的成功结果含 `response="85ff2d00"`、`remote="reported_success"` 和反馈末帧。EVENT 的 `completion="peer_delivered"` 记录业务入口接纳，`remote="unknown"` 表示业务最终结果未知。操作号来自 submit 响应。可使用 `transaction.cancel` 结束本地等待、`transaction.forget` 移除已结算记录，二者均取 `operation` 参数。标准输入 EOF 或 `stop` 关闭会话。

## 部署与身份

每个服务声明请求和反馈 CAN ID、模式、两端域/节点/端点/节点代次、映射代次、请求 Schema 和 RPC 成功响应 Schema。两条 CAN 路径需在同一接口的链路上独占。CLI 接受完整的原始整数字段或定长十六进制载荷。字段按工程 Schema 的偏移、小端序和类型范围编码。服务 ID 选取部署绑定，线上身份由 SDK 分配。RPC 的业务返回码由产品约定，本版本约定零为报告成功，非零为报告失败。

每个节点代次共用一个 SDK 标识分配器。Operation ID 在 Studio 会话内索引操作，Message ID 属于发送节点，Transaction ID 标识 RPC。SDK 的合法消息号和事务号均可从零开始。操作键保留在本地操作快照中。跨重启业务去重、持久提交、远端最终结果查询需要产品接口及设备记录。

`--isolation-ref` 引用产品已确认的部署依据，包括旧方向关闭、所有队列排空、映射已确认和最长驻留时间。现场需提供对应证据。SDK 在声明的驻留时间到期后开放接收。静默区间、开始速率、突发量与 8 位传输号窗口共同约束链路。若超出 SDK 接受窗口，映射退役。两端需隔离旧流量并采用新的部署代次。

同一部署管理范围使用固定的本地 SQLite 状态库。启动时，在同一个 FULL 同步事务中登记本地节点代次及各方向的通道映射代次。第二次打开已用身份会收到拒绝。再次运行示例应关闭两端，确认总线排空，更新工程中两端节点代次和服务的映射代次，再使用原状态库启动。状态库的回滚、丢失及跨主机的重复节点配置需要产品恢复流程。它的内容是本地方向的代次高水位，操作载荷与结算记录只保留在本次 Host 会话内。

## 资源、期限与证据

- 每个部署最多 32 项服务，每个服务配置 1–32 个待定槽或接收历史槽。等待时间使用 Host 单调时钟的绝对期限。SDK 根据 retry、retry span、max attempts 和路径驻留期限管理重试与历史保留。服务端以 result hold 约束完成后的结果保留。槽耗尽产生背压。
- `attempts_us` 记录 SDK 发起且被下层 COPY 接纳的业务尝试。每个 CAN 帧的驱动接纳单独进入 `events`，含会话、服务和 TxTicket。一次成功 COPY 可以对应多个 CAN 帧。
- 操作快照含部署修订、两端身份、接口、链路和映射代次、Schema 标识、绝对期限、尝试时间线和业务结果。匹配成功时还保留终结反馈的原始末帧及会话记录号。通过 `events` 可以消费会话的原始帧批次，队列溢出由 `inspect.event_drops` 计数。持久化原始流量可另开 Observer 执行 `listen --capture`，该采集具有自己的记录号。
- 已接纳 RPC 的本地超时或取消保留 `remote=unknown`。同一次 SDK 重试保持原业务身份。业务超时后再发一个新操作需要显式提交。
- Host 服务端处理器在所有者线程接收借用载荷，须有界、同步、不可重入。返回空结果表示无副作用的背压。RPC 回复通过 SDK 的 resolve 写入结果历史。回调结束后借用载荷失效。文件访问、外部阻塞操作和长时任务需要产品端另行装配。
- 多个订阅者可各自使用 `transaction.changes` 和序号游标读取最近 256 次状态变化。返回 gap 表示需重新取得全量快照。Qt 使用此游标更新表格。
- 会话最多保留 256 条操作，显式移除终态记录后可释放容量。经产品验证的较新对端节点代次可通过 C++ 的 retirePeer 隔离旧操作和通道，然后装配新部署。

## Qt 和 Python

Qt 打开示例工程，进入 Transactions，选择业务服务、填写接口与隔离依据，点击“打开事务参与会话”。可按 Schema 填写原始字段，选择一行查看身份、期限、重试、原始反馈和结果。显示刷新与协议推进分属不同线程。默认工程没有声明可靠服务，事务按钮保持禁用。

Python 的 TransactionSession 通过持久 JSONL CLI 进程访问同一 Host。ports.json 格式沿用 Participant 会话，例如 `[{"interface":10,"source":"vcan0","role":"participant","local_node":[1,257,7]}]`。

```python
from xlink_host import Host, TransactionSession

with TransactionSession(Host(), "examples/reliable-services.json", "ports.json",
                        "state/epochs.db", "deployment-record-17") as session:
    operation = session.submit(100, {"linear_velocity": -123, "angular_velocity": 45}, 2400000)
    snapshot = session.inspect(operation)
```

## 验收入口

`studio.transactions` 使用两个真实 SDK 节点和受控虚拟 CAN 端口，覆盖请求或响应丢失、同身份内容冲突、待定槽与历史背压、驱动 BUSY、本地取消、期限、跨代次旧反馈及多域并发。Qt 离屏测试从事务页连接、发起、观察超时并关闭在途操作。Python 合同通过两个独立 CLI 进程在 Qt VirtualCAN 及 Linux vcan 上交换 Classic RPC 和 FD EVENT。Windows 实体 USB-CAN 和物理 MCU 台架单列验收。
