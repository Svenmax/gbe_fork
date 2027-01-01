# GBE Fork 模块化架构与排障扩展指南

本文档说明重构后的 Game Coordinator（GC）与多游戏扩展架构、运行期排障方法，以及新增 Dota 2（`570`）或经典 CS:GO（`730`、`4465480`）协议功能的标准流程。

---

## 1. 目录与模块分层

客户端和服务端各有自己的 GC、收件队列和库存。Dota 2 两端经由 `DotaSessionHub` 共享房间和对局状态。经典 CS:GO 的个人库存保存在客户端，服务器按连接订阅装备。下表列出请求从 SDK 进入、路由、修改状态到投递的主要位置。

| 目录 / 文件 | 职责说明 |
| :--- | :--- |
| `dll/diag/gbe_diag_log.{h,cpp}` | 跨平台线程安全诊断日志器（常驻句柄、毫秒时间戳、`[p:<pid>][t:<tid>]` 进程/线程 ID、`[CLIENT_GC]`/`[SERVER_GC]` 实例标识、作用域过滤） |
| `dll/diag/gc_packet_recorder.{h,cpp}` | GC 报文飞行记录仪（`GBE_TRACE_PACKETS=1`），自动将已知 EMsg 反序列化为可读 Protobuf 文本 |
| `dll/patches/binary_patch_engine.{h,cpp}` | 跨平台安全内存补丁引擎（精确扫描 PE `.text` / ELF `PT_LOAD(PF_X)` / Mach-O `__TEXT` 可执行段，杜绝越界段错误与 `DllMain` Loader Lock 死锁） |
| `dll/gc_common/gc_wire_envelope.{h,cpp}` & `gc_msg_headers.h` | Valve GC 通用二进制头与信封编解码（统一解包/回包 Direct `0x80000000` 与 Wrapped `5452 ClientToGC` / `5453 ClientFromGC`） |
| `dll/gc_common/gc_message_router.h` | O(1) GC 路由表（内置重复 EMsg 覆盖拦截、Direct/Wrapped 通道许可校验、未注册消息安全拒绝） |
| `dll/gc_common/vpk_vdf_reader.{h,cpp}` | Source 1/2 通用 VPK v1/v2 解包器与 Valve KeyValues (VDF) 文本解析器 |
| `dll/game_profiles/app_profile_policy.{h,cpp}` | 按 AppID 隔离的运行期策略表（登录态覆盖、票据取消广播抑制、LAN P2P 重连拦截等），消除散落硬编码 `570` |
| `dll/steam_game_coordinator.cpp`、`dll/dll/steam_game_coordinator.h` | 实现 `ISteamGameCoordinator`，管理启停、游戏配置、全局锁、SDK 回调与诊断。按配置将请求分发到 Dota、经典 CS:GO 或通用物品处理器 |
| `dll/gc_common/gc_message_queue.{h,cpp}` | 保存即时和延时消息，处理欢迎包等待、取消、读取重试和回调顺序 |
| `dll/gc_common/gc_inventory.{h,cpp}` | 保存本地和远端库存，读写 `items.json`，转换物品 ID，跟踪请求及超时 |
| `dll/gc_common/gc_item_codec.{h,cpp}` | 构造物品、欢迎与重生消息，保留旧 TF2 二进制格式、Protobuf 版本差异及 Portal 2 和 Dota 的字段规则 |
| `dll/gc_common/gc_inventory_transport.cpp` | 协调器的库存网络入口，处理对端请求、响应、广播和 SDK 通知 |
| `dll/gc_tf2/tf2_item_handlers.cpp` | 处理物品移动、装备和删除等命令 |
| `dll/dota2/dota_gc_coordinator.{h,cpp}` | `DotaGcCoordinator` 负责本实例的连接事件、轮询与消息投递，通过宿主队列接口与 `Steam_Game_Coordinator` 解耦 |
| `dll/dota2/dota_session_hub.{h,cpp}` & `dota_session_state.h` | 同进程 `CLIENT_GC` 与 `SERVER_GC` 共享唯一的 `DotaLobbyState`，通过锁保护读写并记录 `[LOBBY_FSM]`。当 `TryMutateLobby` 的回调返回 `false` 时，丢弃候选状态并保留原版本号 |
| `dll/dota2/dota_match_state.{h,cpp}` | 定义本地开局、等待玩家、选人、策略时间和赛后阶段的转换规则，按比赛代次管理全英雄选择模式的计时器，合并同一条 `7034` 中的连接、英雄与队伍信息 |
| `dll/dota2/dota_lobby_lan_sync.cpp` | 读取 Matchmaking 快照，合并 LAN 更新，提交前复核大厅版本号与比赛阶段 |
| `dll/dota2/dota_lobby_delivery.cpp` | 投递大厅共享对象（SO），处理客户端补发与开局快照同步 |
| `dll/dota2/dota_lobby_kv.{h,cpp}` | 统一处理 `gbe_dota_*` 键值的编码、房间发现、访客刷新、房主移交和成员槽位保留。输入来自已复制的大厅和昵称数据 |
| `dll/steam_matchmaking.cpp` | `GetLobbySnapshot` 在同一把锁下复制房间和成员数据。`UpdateLobbyDataBatch` 将房主的一组修改合并为一次大厅广播，访客仅向房主提交自己的成员数据 |
| `dll/dota2/dota_lobby_service.{h,cpp}` | 对房间状态执行创建、加入、修改、换位、腾空槽位及计数，不发送消息 |
| `dll/dota2/dota_lobby_match_handlers.cpp` | 解析房间命令、校验请求、调用房间服务、提交状态并组织响应 |
| `dll/dota2/dota_invite_handlers.cpp`、`dota_spectator_handlers.cpp` | 分别处理邀请与 SourceTV 观战 |
| `dll/dota2/dota_match_lifecycle.cpp` | 处理比赛结束、放弃、结算及清理 |
| `dll/dota2/dota_chat_presence.cpp` | Dota 2 聊天频道（7009/7010/7272/7273）、解说席广播频道及 Rich Presence 状态栏同步（全量统一于 `GcDeliveryContext`） |
| `dll/dota2/dota_econ_handlers.cpp` | Dota 2 登录饰品注入、VPK 全饰品解锁、商店购买（2510）、宝箱/捆绑包、款式解锁与宝石打孔（1087） |
| `dll/dota2/dota_gc_dispatch.cpp` | Direct 和 Wrapped 解码、Client/Server Hello 握手与统一路由注册 |
| `dll/dota2/dota_postlogin_handlers.cpp` | 构造登录同步流，处理登录后请求 |
| `dll/dota2/dota_welcome_proto_builders.cpp` | Dota 2 Client/Server Welcome 欢迎包、账户/资料响应及玩家饰品 SO 缓存构造函数库 |
| `dll/dota2/dota_lobby_so_builders.cpp` | Dota 2 大厅 SO（2004/2011/2014/2015/2016/24/25/26/29）、房间列表、邀请与聊天报文解析/构造函数库 |
| `dll/dota2/dota_proto_wire_patchers.cpp` | 底层 Protobuf Wire 编解码、抓包模板运行时字节/Varint 修补与诊断摘要函数库 |
| `dll/dota2/dota_capture_templates.{h,cpp}` | 官方抓包二进制/Hex 模板常量库（集中单次定义，消除跨编译单元膨胀） |
| `dll/gc_dota/dota_gcmessages.proto` | Dota 2 官方协议布局强类型 Protobuf 定义 |
| `dll/gc_csgo/csgo_gcmessages.proto`、`csgo_gc_coordinator.{h,cpp}` | 经典 CS:GO 独立协议、实例生命周期、握手和玩家资料 |
| `dll/gc_csgo/csgo_inventory*.cpp`、`csgo_legacy.cpp` | 物品和装备变更、SOCache、旧式结构体消息、旧库存导入 |
| `dll/gc_csgo/csgo_lan.cpp` | 通过 GBE 可靠通道交换装备、物品确认和 StatTrak，断网时支持同进程本地服务器 |

### 消息与状态的生命周期

- SDK 入口持有 `global_mutex`。延时消息使用单调时钟，同一到期时间按插入顺序处理。取出延时项后运行就绪回调，再加入可读队列并通知 SDK。等待欢迎包时仅放行延时队列中的 `4004` 和 `4005`，读取后经过 200 毫秒再放行其他到期项。
- 缓冲区不足会保留队首，调用方可以重试。成功读取后先出队，再通知下一条可用消息，最后运行已读取回调。回调可以再次投递或取消消息。清空消息保留欢迎状态，关闭 GC 时重置欢迎状态。
- 先在房间快照上执行业务操作，再通过会话中心提交。网络发送和 SDK 通知留在提交之外。单侧 GC 重启保留对局，整个客户端销毁时释放共享会话。

> 历史早期开发阶段文档已归档至 `docs/dota2/archive/`，仅供背景查阅。

---

## 2. 快速排查问题（Troubleshooting 实战指南）

### 2.1 环境变量开关（默认静默，按需显式开启）

为避免在普通用户环境残留每局日志文件，当 `GBE_LOG`、`GBE_LOG_PATH` 与 `GBE_TRACE_PACKETS` 均未设置时，诊断日志器默认处于 `off` 静默状态；设置以下任一环境变量即可按需开启，无需重新编译：

```bash
# 开启详细诊断日志（支持 off / error / warn / info / debug / trace；debug 级别默认抑制高频 GC_POLL 空队列轮询）
export GBE_LOG=debug

# 指定日志输出路径（若仅设置 GBE_LOG_PATH 而未设 GBE_LOG，会自动启用 debug 级别；
# 若设置了 GBE_LOG=debug 但未设 GBE_LOG_PATH，则生成带 8 位随机编号的 gbe_gc_debug_<随机编号>.log）
export GBE_LOG_PATH=/tmp/gbe_dota2.log

# 开启 GC 报文飞行记录仪：自动按 AppID 严格隔离并打印收发方向、符号化 EMsg 名称与解码后的 Protobuf 字段内容！
export GBE_TRACE_PACKETS=1

# 可选：按作用域精确过滤日志（以 '-' 开头排除噪声作用域，或正向白名单过滤）
export GBE_LOG_FILTER="LOBBY_FSM,GC_PKT_TAP,GC_DOTA_LOBBY"
```

### 2.2 三步定位常见故障

1. **看 `[GC_PKT_TAP]`（协议收发层）**：
   检查客户端发出的 `TX->GC` 报文是 `mode=direct` 还是 `mode=wrapped`，`job=0x...` 是否与我方回包 `RX<-GC` 的 `job` 一致，以及解码出的 `proto={...}` 字段是否缺失。
2. **看 `[CLIENT_GC:0x...]` vs `[SERVER_GC:0x...]`（双端实例层）**：
   Dota 2 局域网房主进程内同时运行客户端 GC 与服务端 GC。日志前缀直接标明当前操作来自哪个实例，一眼区分是房主本地客户端还是内置 Dedicated Server 触发了逻辑。
3. **看 `[LOBBY_FSM]`（状态流转层）**：
   每次跨实例房间状态变更、端口更新或重置都会输出单行状态跳变：
   ```text
   [SERVER_GC:0x7f...] [LOBBY_FSM] transition lobby=29822... active:1->1 state:1->2 game_state:0->2 phase:serversetup_synced->run_queued server:0x0->0x140... connect='192.168.1.10:27015' reason=7041_launch
   ```
   若出现无法重连、卡加载或结算未清理，直接检索 `LOBBY_FSM` 即可定位哪一次 `reason` 改写了状态。

---

## 3. 如何新增功能

### 3.1 新增一条 Dota 2 GC 消息处理器

1. **定义 `.proto` 结构**：在 `dll/gc_dota/dota_gcmessages.proto`（`package gamecoordinator.dota;`）中按官方抓包字段号和 Wire 类型（注意区分 `uint64` varint 与 `fixed64`！）添加请求与响应 message，并在 `dll/diag/gc_packet_recorder.cpp` 中登记 EMsg 名称以支持自动解码录制。
2. **重新生成 Proto 代码**：
   ```bash
   ./third-party/common/linux/premake/premake5 --file=premake5.lua --genproto --os=linux gmake
   ```
3. **编写业务处理函数**：在 `DotaGcCoordinator` 中声明，根据领域归属放入 `dll/dota2/dota_lobby_match_handlers.cpp`、`dota_chat_presence.cpp` 或 `dota_econ_handlers.cpp`，使用 `SendGcPacket(delivery, resp_emsg, inner_payload)` 或 `gbe::gc::BuildOutboundGcReply` 回包。
4. 在 `dll/dota2/dota_gc_dispatch.cpp` 的 `DotaGcCoordinator::UnifiedRouter()` 中调用 `r.Register`。同一处理器接收 Direct 和 Wrapped 两种请求。在协议或集成测试中检查两种响应信封和目标 Job ID。

### 3.2 扩展经典 CS:GO（AppID 730 和 4465480）

1. `gbe::csgo::SupportsApp` 选择适用的 AppID。公共 GC 负责创建每个端点各自的 `CsgoGcCoordinator`。专用处理器均在 `dll/gc_csgo/` 下，未识别的请求不会转交给 TF2。
2. 在 `csgo_gcmessages.proto` 的 `gamecoordinator.csgo` 包中追加上游定义和消息编号。运行 `--genproto` 生成源码。用 `python3 tests/gc_refactor/check_csgo_proto.py ../csgo_gc` 对照上游，并在增加定义时更新预期数量。
3. 在 `csgo_gc_coordinator.cpp` 的 `GcMessageRouter<Impl>` 注册 EMsg，处理 Direct 和 `5452/5453` Wrapped GC。旧版非 protobuf 请求由 `csgo_legacy.cpp` 解析。通过 `tests/gc_refactor/csgo_integration.h` 检查对应消息字段及库存变化。
4. [使用说明](csgo/README.md)介绍配置、存档和联机方式。[移植记录](csgo/PROGRESS.md)列出验证范围。

---

## 4. 本地编译与回归单测

```bash
# 1. 生成 Protobuf 源码与工程文件
./third-party/common/linux/premake/premake5 --file=premake5.lua --genproto --os=linux gmake

# 2. 编译核心动态库、无头回归单元测试与 Protobuf 协议集成测试
make -C build/project/gmake/linux -j$(nproc) config=release_x64 api_regular steamclient_experimental test_gc_refactor test_gc_proto

# 3. 运行测试套件（验证日志器、Direct/Wrapped 信封编解码、防覆盖路由表、VPK/VDF 边界防护、内存补丁段扫描、DotaSessionHub 状态机及强类型 Protobuf/SO 构造器）
./build/linux/gmake/release/tests/gc_refactor/test_gc_refactor_x64
./build/linux/gmake/release/tests/gc_refactor/test_gc_proto_x64

# 4. 直接加载 release 库，调用公开 SDK 接口，连续初始化和关闭 10 次
bash tests/gc_refactor/check_gc_exports.sh build/linux/gmake/release/regular/x64/libsteam_api.so
ldd -r build/linux/gmake/release/regular/x64/libsteam_api.so
bash tests/gc_refactor/run_gc_integration.sh --library build/linux/gmake/release/regular/x64/libsteam_api.so

# 5. 复用 api_regular 目标文件，运行双 GC 集成测试和隔离的双进程联机测试
bash tests/gc_refactor/run_gc_integration.sh
LAN_ROUNDS=5 bash tests/gc_refactor/run_gc_integration.sh --lan
```

动态库测试通过 SDK 取得 `SteamGameCoordinator001`，每次初始化都发送 `4006`，用短缓冲区读取 `4004` 后重试，检查 CS:GO 的 9110 和 9194，并在部分循环中保留未读消息关闭。下一次初始化时队列应为空。

离线集成还检查经典 CS:GO 两个 AppID 下的握手、玩家资料、库存操作、StatTrak、存档和重载，以及 TF2 在 `20110413` 和 `20110414` 两个版本的欢迎包及物品存档。Dota 用例在同一客户端连续运行 100 局，交替发送 Direct 和 Wrapped 请求。每局检查比赛 ID、队列、房间列表和赛后频道。单个 GC 暂时关闭时保留对局，整个 Steam 客户端销毁时清理共享会话。最后一项测试在比赛中途关闭 SDK，再在原进程初始化。

`--lan` 需要 Linux 的 `unshare`、`ip` 和创建用户及网络命名空间的权限。每轮两个进程使用各自的身份、端口和存档，只在回环网络通信。经典 CS:GO 用例检查装备订阅、创建、销毁、计数更新和取消订阅。Dota 2 用例依次验证发现房间、加入、换位、房间修改、踢人、访客重进、房主移交和原房主重进。命名空间创建失败时脚本会退出。

排查踢人后房主仍看到旧成员时，先检查房主的 `7081 → 26` 和访客的 `25 → 7102`。在 `26` 中，`2004` 的字段 120 和 `2016` 的字段 1 必须保留相同的成员索引。空槽使用长度为零的子消息，单字节 `00` 是非法的 Protobuf 字段标签。踢人后的空槽索引应出现在 `2004` 的字段 123 中，字段 121 仅保留在房间内的成员索引。访客重进后还需核对房主是否收到了新槽位。

`--sanitize` 使用独立目录 `build/gc-sanitizers`。首次构建会在该目录用 ASan 编译 Protobuf 和配套的 Abseil，避免容器注解及内存布局不一致。可用 `ABSL_SOURCE_DIR` 指向与 Protobuf 匹配的本地 Abseil 源码。模拟器和集成测试同时启用 ASan 与 UBSan。ThreadSanitizer 单独运行，覆盖共享会话的并发写入、快照与重连信息读取。

```bash
JOBS=2 bash tests/gc_refactor/run_gc_integration.sh --sanitize
LAN_ROUNDS=5 JOBS=2 bash tests/gc_refactor/run_gc_integration.sh --sanitize --lan
bash tests/gc_refactor/run_gc_tsan.sh
```

Windows x64 交叉构建环境准备好后，可在 Linux 上用 Wine 运行同一组双 GC 集成用例。脚本复用 `api_regular` 的目标文件，在临时目录中禁用联网并隔离存档。默认使用 `wine` 命令，设置 `WINE` 环境变量可指定其他 Wine 可执行文件。

```bash
./build_win_cross.sh --release api_regular test_gc_refactor test_gc_proto test_gc_integration
wine build/win/msvc/release/tests/gc_refactor/test_gc_refactor_x64.exe
wine build/win/msvc/release/tests/gc_refactor/test_gc_proto_x64.exe
bash tests/gc_refactor/run_gc_integration.sh --wine release

# 检查已构建的 DLL，需要 x86_64-w64-mingw32-g++ 编译 SDK 测试程序
bash tests/gc_refactor/run_gc_integration.sh --library build/win/msvc/release/regular/x64/steam_api64.dll
```

排查跨机器同步时，先核对 Dota 大厅 ID、Steam 大厅 ID 和比赛 ID。访客收到缺失的字段时保留原值，收到显式空字符串时会清空房间密码或 `lan_host_ping_location`。比赛进行中，房主采用服务器 `7034` 已确认的队伍、英雄与连接状态。离线测试覆盖快照合并和协议收发，实际网络时序与游戏界面仍需多机联测。


## 5. 持续集成与验收边界

向 `dev` 提交 PR 时，`emu-pull-request.yml` 运行 Linux 单元、协议、动态库加载、离线和双进程 LAN 测试。Windows x64 Release 使用 VS 工程构建 regular、单元、协议和两个测试程序。在 Git Bash 下可复用原生测试步骤。

```bash
out=build/win/vs2026/release
bash tests/gc_refactor/check_gc_exports.sh "$out/regular/x64/steam_api64.dll"
bash tests/gc_refactor/run_gc_integration.sh --native-windows "$out"
```

两个平台均以 `6f52da1d` 的 1,265 个公开 SDK 导出名为基线。脚本用 `nm` 或 `llvm-readobj` 提取名称并对排序后的列表校验 SHA-256。该检查可发现导出名增删。函数签名和虚表顺序还需审查 SDK 头文件，并用实际库执行接口调用。Linux 内部 C++ 符号不属于这份名单。

`gc-stability.yml` 支持手动运行和每日 UTC 19:17 调度。Linux 全量集成在 ASan、UBSan 下运行离线用例和 5 轮 LAN，另一个任务用 TSan 运行无头并发测试。GitHub 托管环境的结果以 Actions 实际运行记录为准。
