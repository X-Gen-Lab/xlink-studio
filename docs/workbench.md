# XLink Studio 工作台

在左侧活动栏选择任务，在 Explorer 中打开文档。Project 编辑和校验部署，Network 查看静态路由与双向预算，Monitor 查看报文、信号和示波器，Operate 处理发送、事务和对象传输，Lab 运行确定性仿真与预算分析，Sessions 打开采集和回放。

中心标签支持关闭、重开和左右或上下分屏。View → Layouts 提供工程设计、在线调试、网络诊断和离线分析布局。关闭文档后其运行中的操作继续由 Host 推进。Inspector 显示工程对象的部署依据或所选记录的观测内容。Activity log 保留最近 512 项通知。

Ctrl+P 搜索资源，Ctrl+Shift+P 打开命令面板，Ctrl+B 和 Ctrl+J 切换资源树和日志，Ctrl+Tab 切换文档，F6 冻结或继续波形显示。主题与版本化布局存入当前用户的 QSettings。Settings 下的 Language 在下次启动时切换工作台语言。会话权限和对外发送须重新取得。

## 会话、连接和证据

Connections 将实际编入的 Provider 映射到连接表单。SocketCAN 采用操作系统配置的位时序，Qt CAN 可请求 FD，UART 可设置波特率，UDP 与 TCP 可指定地址和端口。会话目录显示输入、归档回放和 Participant 的独立 ID、部署指纹、来源和结束原因。各输入会话持有独立队列。在会话目录中切换观察对象时，其他活动输入继续采集。进入明确的停止或工程关闭流程时异步清理。

事务与对象传输在同一工作窗口共用应用级 SessionController。只有部署指纹、接口、节点代次、物理来源、隔离依据、代次存储均相同时才复用参与会话。最后一个业务附件释放时关闭 Host 资源。应用以有界事件环向读取者分别提供游标与覆盖计数。

原始发送必须在连接管理器中明确选择 Participant、接口、本地节点、CAN ID 和帧格式。连接管理器根据已编入的 Provider 和接口实际绑定列出可配置操作。操作控件根据读写模式、当前会话授权及在途任务更新可用状态，Host 在提交时再次校验。Host 在单所有者线程复核每次发送，并拒绝挪用可靠业务或路由绑定。软件观察、模拟和回放期间，发送控件不可用。在 Sessions 查看输入会话的时间和记录，在网络图选择节点可在全局 Inspector 查看部署身份和代次。

## Monitor

Traffic 的过滤器支持按接口编号或链路名、域、节点、Flow、CAN ID、原始记录号、时间、方向、状态和数值信号筛选。条件用 `&&` 连接，如 `domain == 1 && node == 20` 或 `signal.linear_velocity < 0`。缺少相应证据的字段不会匹配。查询错误时保留上一个有效筛选。

实时表支持 10,000 到 50,000 条记录。记录离开缓存后，Find raw record 根据采集所属会话从 XCAP 分块索引查找并校验原始帧，索引缺失时在后台顺序读取。Query archive 在独立进程中用同一套类型化条件重新分析归档，每页显示 100 条匹配记录。CLI 的 query 和 Python 的 Host.query 提供相同的分页合同。Scope 支持独立右轴叠加、同步游标、上升沿触发和 CSV 导出。切换或固定信号时从当前会话的有界 Signal Store 加载已有数据。冻结保留显示快照，后台继续接收样本，已知采集缺口会断开曲线。

## 工程草稿与 Network

在 Project 的 Resources 树中右键创建、复制、修改或删除部署对象。Find references 和 Go to referenced definition 定位当前模型内的关联对象。删除前可以在草稿副本上检查影响。违反当前 Host 引用合同的修改会显示验证错误。Fields、Byte layout、Source 和 Deployment diff 共享草稿。保存草稿后，可另开会话采用该部署。会话清单包含采集时的部署指纹。

Network 的 Declared 显示声明路径及双向预算。Observed 从选中归档读取通道活动和原始记录号。Local runtime 列出该部署的本地会话。Deployment diff 将当前部署与编辑中的草稿比较。在拓扑上选择带代次的节点，打开 Traffic 后单击 Filter selected node，可按完整身份筛选。跨代次报文会被排除。Observed 的归档查询可使用当前光标的时间上界。

Generate SDK 3 deployment 调用选定 SDK 源码中的官方配置工具，需要本机 Python、上游指定版本的 PyYAML 和 C11 编译器。生成物写入新目录。打开生成的 manifest.json 可查看完整声明、CAN 投影及官方资源报告。生成的投影在工程编辑器中只读，修改部署应编辑原始输入并重新生成。已装配的运行时版本为 3.0.0。

## 操作与证据记录

使用连接管理器分别创建 Observer、Replay、Simulator 和限定范围的 Participant。Sessions 中双击运行中的输入会话可切换观察对象。关闭文档会保留在途业务，切换工程会结束旧工程的任务。SAMPLE 需要指定已声明的 Flow、周期、驻留上界和本地寿命。RPC 与 EVENT 根据所选业务 Schema 生成输入字段，显示原始整数与编码结果，超出范围或无法按比例编码时禁止提交。Operations 按会话和部署列出事务与对象传输，关闭后的索引保留最近 512 项。

选择 Record to 后再打开 Participant，或在命令行的 session 命令上指定 `--capture NEW_DIRECTORY`。Host 在 SDK 入口之前为接收帧分配归档记录号。XEVT 的驱动交接、事务状态和结束事件携带同一个归档身份。只有持有反馈记录号的事件能定位相应原始帧。归档工作线程处理磁盘写入。队列资源耗尽或写入失败时会话进入故障结算。Events 按每页 200 项读取历史日志。回放时可从已选时间添加人工标注，标注写入独立文件。

## 运行一份测试计划

```sh
xlink-cli lab-run --project examples/routed-robot.json --plan examples/routed-rpc-test.json --output reply-loss
```

该计划让虚拟网丢弃第一份 RPC 回复，检查恢复后的载荷、处理器执行次数和远端报告。结果目录包含原计划、断言报告和每次调用的独立 XCAP。每条断言使用 JSON Pointer 引用真实 SDK 仿真输出。断言不成立时 CLI 返回 3。Python 的 `Host.run_lab` 返回同一报告，Qt 的 Run test plan 可选取同一份 JSON 文件。

## 软件资格验证

```sh
ctest --test-dir build --output-on-failure
build/xlink-studio --interaction-profile examples/velocity.json interaction.json
build/studio_soak examples/two-domain.json 259200
```

interaction-profile 测量虚拟输入期间实际文档激活与重绘。studio_soak 在同一进程中以单调墙钟运行指定秒数，记录 SDK 发布数量、驱动接纳、接收及队列丢弃。真实适配器的发送完成点、硬件时间戳、Bus-Off、热插拔和机器人混合负载另行验收。

## 多会话文档

在 Sessions 中选择 Observer、Simulator 或 Replay 行，使用 Open session Traffic 或 Open session Scope 打开独立文档。相同部署、会话和类型会复用原标签。不同会话可分屏，分别筛选报文、选择信号、冻结与测量。表内的缺口数属于当前文档的订阅游标。关闭标签会释放其显示订阅，采集继续。最多同时打开 16 个会话文档，刚结束的四个输入可重新打开。布局只保存通用文档，重启后需显式连接。

## 通信诊断

Monitor 的 Overview 支持按会话分析与对比。Flow 的到达周期使用当前采集时钟，峰峰抖动取最近 1,024 个有效间隔的最大值与最小值之差。采集缺口会切断连续性。Timeline 保留最近 256 条语义事件，列出更早事件数和原始记录引用。归档保留完整输入。两个会话使用相同部署指纹时，比较同接口、链路代次、Flow 的周期中位数；跨会话时钟关系始终单独表达。

Network 可在声明图上叠加指定时刻之前的观测流量，边的提示包含原始记录号。Local runtime 标出当前 Host 实际装配的本地身份。Capture 链路吞吐仅统计接收记录。具有完整通道映射和部署帧耗时上界时才显示负载模型，硬件实测负载仍需独立输入。

CLI 使用 `xlink-cli analyze --session CURRENT --compare REFERENCE`，Python 使用 `Host.diagnostics(current, reference)`。事务快照列出从接纳到首个尝试、从最后一次尝试到本地结算的时长。Stream 速率按本次装配后新增的连续前缀和 Host 单调时间计算，恢复前已确认的前缀会扣除。

在线运行时可以直接与参考归档比较，未启用录制的输入也可使用。在线侧取本会话最近至多 2,048 条观测，回放侧读取归档。比较量为对应 Flow 在各自窗口内的周期中位数差值。

Inspector 按 Node、Flow、原始记录和业务操作展示属性。两个会话的 Traffic 分屏均向 Inspector 提供各自的会话和部署指纹。查看声明节点时远端状态为 Unknown。选中 Operations 面板中的条目可以分别查看本地状态、远端结果和证据来源，Details 保留完整原始快照。
