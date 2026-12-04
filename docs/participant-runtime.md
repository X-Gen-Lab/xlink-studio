# S2 双向 CAN 端口与 SAMPLE 发布

这次交付将 SocketCAN 和 Qt CAN 装配为持久端口。端口由会话线程创建和调用，收发在同一个连接上执行。Observer 端口面向只读采集。Participant 端口由明确选择的物理接口和部署通道装配。回放仍由 Observer 处理。

端口接收有界批次，发布请求携带独立发送票据和绝对单调期限。到达期限时拒绝提交。SocketCAN 通过 SDK Linux 端口交接发送副本，Qt CAN 通过框架交接拥有自身数据的帧。当前两种端口提供 DriverAccepted 证据。Qt CAN 将待写队列限制在 64 条，停止时检查队列排空，并等待后端离开 ClosingState。SDK 拥有单通道记录、分段、速率和过期状态。关闭装配前取消未完成的 SDK 任务并回收副本。

## 验收入口

两个独立进程分别运行监听器和发送器。自动验收使用监听器的 `--ready` 事件，事件在 CAN 端口建立之后输出到标准错误。下面使用 Qt 虚拟 CAN 连接，部署中的 Flow 与 payload 尺寸需匹配。显式传入的路径驻留上界用于 SDK 的传输 ID 回绕隔离。

```sh
xlink-cli listen --interface 'qtcan://virtualcan/can7?fd=1' --project examples/velocity.json
xlink-cli publish-sample --participant --interface 'qtcan://virtualcan/can7?fd=1' \
  --project examples/velocity.json --flow 70001 --data 85ff2d00 \
  --sequence 1 --count 3 --period-us 10000 --residence-us 100000
```

标准错误输出本地交接的帧数与释放的记录数。接收器在同一次连接中独立确认 Compact、Classic Canonical 和 CAN FD Canonical 样本值与序号。重复收发测试通过相同对象验证连接复用、接口身份、期限拒绝、观察者权限和关闭后的访问。

本分支包含 S2 双向端口及单通道 SAMPLE 交付。内存虚拟端口使用有界队列，虚拟时钟用于确定性验证期限和背压。跨会话管理器、唤醒事件队列、可观测发送生命周期以及 UI 隔离测试仍归 S2。可靠 EVENT 和 RPC 由 S3 接入。
