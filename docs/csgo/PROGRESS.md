# 经典 CS:GO GC 移植进度

上游为 [Svenmax/csgo_gc，f6a4c80](https://github.com/Svenmax/csgo_gc/tree/f6a4c80ec62a8bebbf4cf0c0abd848e72ff74fe8)。移植代码沿用 [BSD-2-Clause 声明](../../dll/gc_csgo/LICENSE)。目标为经典 CS:GO。CS2 不在验证范围内。

## 第一阶段　协议和握手

- 为 730 和 4465480 接入同一个独立的客户端或服务端 GC 实例。复用 GBE 的封包、队列和回调，隔离 TF2 消息处理。
- 从上游提取所需 protobuf 定义到 gamecoordinator.csgo。客户端 4004 内嵌游戏资料、9110 和 SOCache，另发 9110 与 9194。服务端 4005 使用同一 Welcome 结构，内含服务器 cookie。
- 已在 Linux 和 Windows 目标生成协议文件并在 Linux 完成握手源文件的语法检查。全库链接和行为验证见第五阶段。

## 第二阶段　库存与玩家资料

- 移植上游 KeyValues 格式的配置、物品、属性、装备、默认装备和库存订阅，适配 C++17。客户端按 AppID 和 SteamID 分开存档，变更先写临时文件再替换。
- 通过独立的 CSOEconItem 编码稀有度和皮肤属性。支持 1059 装备、1077 移动、9156 预览和旧版 1050 刷新。账号经验、三种段位、称赞和地区来自配置。
- Linux 语法检查修正了字符串属性依赖，Windows 交叉编译已通过库存核心源文件。持久化和协议回归见第五阶段。

## 第三阶段　局域网同步

- 为现有 GameServer_Items_Messages 增加通用载荷，CS:GO 会话内容留在独立协议中。服务端从玩家连接回调请求已装备库存，按会话、玩家 ID、物品归属、版本和数量校验快照。
- 初次订阅使用 24，后续对比快照生成创建、销毁和批量更新。断开后发送 25，连接期间定时刷新。服务端只转发当前玩家已装备物品的 StatTrak 更新。
- Linux 已完成同步源文件语法检查。双进程验证见第五阶段。

## 第四阶段　物品操作

- 接入经典结构体消息和 protobuf 请求，覆盖开箱、贴纸与刮除、改名、移除名字、删除、喷漆解封、仓储、合成及 StatTrak。解析请求时检查长度、字符串结束符和贴纸槽位。
- 开箱读取游戏的 items_game.txt、可选的 items_extra.txt 和配置中的稀有度权重。无有效掉落时不消耗箱子或钥匙。
- 功能覆盖和未验证项见第五阶段。

## 第五阶段　构建、兼容性与验证

本次验证基于 GBE Fork `23892358` 和本工作区的移植修改。生成的库是 `api_regular` Release x64。客户端和服务器采用相同的协议定义。

| 项目 | 实测范围 | 结果 |
| --- | --- | --- |
| Linux x64 | GCC 13，构建 `libsteam_api.so`、GC 单元测试和集成测试 | 通过 |
| Windows x64 | Linux 上的 clang-cl 18、lld-link、xwin，构建 `steam_api64.dll` 和 GC 测试，Wine 运行 | 通过 |
| SDK 接口 | 两个动态库各自核对 1265 个公开导出名称。每个库用 570、730、4465480 分别运行 10 次 SDK 初始化、握手、短缓冲区重试、关闭，使用发行包样例，无游戏文件 | 通过 |
| 独立协议 | 逐项核对上游 53 个完整消息或枚举定义和 43 个消息编号。私有 `InventorySession` 只在 GBE 节点间使用 | 通过 |
| 客户端与服务端 | 两个 CS:GO AppID 下的直接与封装消息、目标 Job ID、4004、4005、9110、9194、加入服务器和组队应答 | 通过 |
| 离线库存 | 皮肤与磨损、装备和默认装备、移动、改名与移除、贴纸与刮除、开箱、删物品、仓储存取、喷漆解封、十件合成、StatTrak、存档重载和 1050 旧协议。另用 730 验证迁移旧 JSON 后保留原文件 | 通过 |
| 无效请求 | 错误端点、截断数据、错误改名道具、空钥匙与错误钥匙、贴纸槽越界、重复合成输入、仓储物品装备、未装备物品和离线后的计数更新 | 通过 |
| Linux 双进程 | 两轮 570、730、4465480。使用独立存档和隔离的回环网络，检查 CS:GO 订阅、装备新增和移除、双向计数与退订 | 通过 |
| Wine 及跨平台双进程 | Windows 主机和客户端均在 Wine 下运行、Linux 主机与 Wine 客户端、Wine 主机与 Linux 客户端。三种组合均运行 570、730、4465480 | 通过 |
| Dota 2 与 TF2 | 两平台均通过 `test_gc_refactor`、`test_gc_proto`、Dota 2 连续 100 局及生命周期测试、TF2 旧式与 protobuf 两种欢迎包和库存测试 | 通过 |
| 内存和未定义行为 | Linux ASan、泄漏检测和 UBSan 下运行完整离线用例，以及一轮双进程回环用例 | 通过 |

### 补充回归测试

离线集成测试在 730 和 4465480 下增加了以下检查。

- 个人存档有无效物品或默认装备时，操作另一件有效物品后，原文件逐字节保持不变。仓储内的物品尝试从位置 55 移到 56 后，重载并查看仓储内容，位置仍为 55。
- 使用普通和紧凑两种 ID 构造旧库存，验证按武器和涂装查询稀有度、正常升级、拒绝降级，以及存档与物品集合等级不符时保留全部材料。
- 箱号超过 32 位时不会命中其他掉落表，箱子和钥匙均保留。附加表语法错误或合并时出现标量与块冲突，仍能使用基础表。
- 玩家先连接、服务端后发封装握手时，分别检查临时直接消息已读取和未读取两种顺序。在同一进程内模拟底层断开和重连，验证重新订阅能取得断线期间的变更、恢复计数，并确认正式离服后不再订阅。

### 自动生成饰品与双机联机

- 730 和 4465480 的库存测试覆盖按物品定义和涂装去重、分类开关、StatTrak、磨损限制、保留原物品和装备、服务端装备筛选、贴纸分箱、取出和存档重载。
- 使用经典版 1.38.8.1 的物品表，默认生成 9,113 款饰品。6,711 张贴纸分装在 14 个存储组件中。Linux 和 Windows 均从游戏界面取出过贴纸。重启后两端日志均显示新增 0 件、新建 0 个存储组件。
- 双机测试使用 AppID 4465480，Windows x86 `steamclient.dll` 在 `ar_baggage` 开房，Linux x64 `libsteam_api.so` 经 EasyTier 直连。游戏内 `status` 显示两人在线、无机器人。Windows 装备骷髅匕首（525，涂装 59），Linux 装备蝴蝶刀（515，涂装 1105）。两把刀在游戏内显示正确，Linux 观战时能看到 Windows 玩家的涂装。
- Windows 的服务端 GC 日志中，两条库存订阅分别包含对应的刀型和涂装。Linux 主动重连时，服务端收到取消订阅和新的装备订阅。重连后的蝴蝶刀保持装备，离服时再次取消订阅。
- 在 `ar_baggage` 和 `cs_italy` 上共记录 12 次 Linux 进服和离服。新版的 8 次订阅均包含蝴蝶刀涂装，旧库对照组的 4 次订阅保留原有装备。两组游戏内的网络丢包读数都有波动。
- 第一次在 Linux 对局中执行 `quit` 时，客户端在 `Host_Shutdown` 后收到 SIGSEGV，退出码为 139。Windows 已收到离服消息，库存存档可正常重载。新版随后 3 轮（含 1 轮使用调试器）和旧库 2 轮均正常退出。未能复现首次异常，原因尚未确定。

### 如何复现

从仓库根目录运行。预先准备项目的 Linux 依赖、Windows x64 交叉编译环境和两个平台的 protobuf 生成文件。Windows 的命令使用已有的 CMake 构建目录。工程生成方法见[架构指南](../ARCHITECTURE_AND_DEBUGGING.md)。需要原始定义比对时，把 `csgo_gc` 检出到同级目录，使用本记录指定的版本。

```bash
python3 tests/gc_refactor/check_csgo_proto.py ../csgo_gc
third-party/common/linux/premake/premake5 --genproto --os=linux gmake
make -C build/project/gmake/linux -j2 config=release_x64 api_regular test_gc_refactor test_gc_proto
build/linux/gmake/release/tests/gc_refactor/test_gc_refactor_x64
build/linux/gmake/release/tests/gc_refactor/test_gc_proto_x64
bash tests/gc_refactor/run_gc_integration.sh
LAN_ROUNDS=2 bash tests/gc_refactor/run_gc_integration.sh --lan
JOBS=2 bash tests/gc_refactor/run_gc_integration.sh --sanitize
JOBS=2 bash tests/gc_refactor/run_gc_integration.sh --sanitize --lan
cmake --build build/project/msvc/win_release --parallel 2 --target api_regular test_gc_refactor test_gc_proto test_gc_integration
"${WINE:-wine}" build/win/msvc/release/tests/gc_refactor/test_gc_refactor_x64.exe
"${WINE:-wine}" build/win/msvc/release/tests/gc_refactor/test_gc_proto_x64.exe
bash tests/gc_refactor/run_gc_integration.sh --wine
for lib in build/linux/gmake/release/regular/x64/libsteam_api.so build/win/msvc/release/regular/x64/steam_api64.dll; do
    bash tests/gc_refactor/check_gc_exports.sh "$lib"
    bash tests/gc_refactor/run_gc_integration.sh --library "$lib"
done
```

`--lan` 需要 Linux 网络命名空间、`unshare` 和 `ip`。`--wine` 与 Windows 动态库测试需要 Wine，后者还需要 MinGW-w64。可设置 `WINE` 指定 Wine 可执行文件，设置 `ABSL_SOURCE_DIR` 指向 sanitizer 构建使用的本地 Abseil 源码。

双进程可指定 Windows 进程的角色。运行前应先配置好 Windows Release 交叉编译目录，并在单独的 Wine 环境中运行。

```bash
LAN_WINE_PEER=guest bash tests/gc_refactor/run_gc_integration.sh --lan
LAN_WINE_PEER=host bash tests/gc_refactor/run_gc_integration.sh --lan
LAN_WINE_PEER=both bash tests/gc_refactor/run_gc_integration.sh --lan
```

### 尚未验证

- 开箱测试使用自建物品表，尚未逐一实测所有箱子、掉落概率、贴纸、模型、历史版本、基础武器改名与贴纸组合、布章和特殊物品。
- 双机实测范围为 Windows 监听服务器和 Linux 客户端直连。专用服务器、反向开房、自动发现、网络中断恢复、多人同时换装和长时间运行尚未实测。
- 旧 JSON 文件导入测试覆盖普通 ID 和常见属性。紧凑 ID 已测试内存中的旧物品转换，未覆盖完整 JSON 文件迁移及全部旧版自定义属性。
- 目标限于经典 CS:GO 离线库存与可信局域网 GC。未移植上游独立启动器、WebSocket 编辑器、商店、涂鸦签名或外部服务。CS2 和官方在线服务不在本次支持范围内。
