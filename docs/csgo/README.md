# 经典 CS:GO 离线库存和局域网

适用于经典 CS:GO（Source 1）的 AppID 730 和 4465480。此模块在 GBE 进程内处理 GC 消息，不连接官方匹配或物品服务。此处的 730 兼容性仅针对经典版。请勿将测试结果外推到 CS2。

## 启用和存档

1. 使用同一版本的 GBE 客户端和服务器，确认双方运行同一游戏版本、同一 AppID。两个 AppID 均会自动选择 CS:GO GC。已有的 `steam_settings/gc.json` 如果指定了其他游戏，请改成 `{"gc_profile":"csgo"}`。
2. 从发行包的 `steam_settings.EXAMPLE/csgo/` 或源码的 `post_build/steam_settings.EXAMPLE/csgo/` 选取需要的文件，复制到 GBE 的 `steam_settings/csgo/`。不需要启动上游 launcher，也不需要另行运行 GC 服务器。
3. 在游戏关闭时编辑 UTF-8 文本。客户端先查找 GBE 当前 AppID 存档下的 `inventory/csgo_<SteamID64>.txt`。没有存档时，使用 `steam_settings/csgo/inventory.txt` 初始化。两者都不存在时，尝试读取该 AppID 原有的 GBE `items.json`。
4. 首次变更后库存会写入个人存档。此后编辑个人存档才会生效。要重新套用初始库存，先备份并移走个人存档。730 与 4465480 的存档彼此独立。不要在多个进程中同时写同一份存档。

旧 JSON 读取支持基础物品信息、装备、常见数字属性与自定义名称。旧格式没有专用稀有度，导入时默认为普通。导入使用新的 CS:GO 物品 ID 布局，保留旧文件。无法解析的现有 KeyValues 存档不会被自动覆盖。

| 文件 | 内容 |
| --- | --- |
| `config.txt` | 等级、经验、称赞、竞技与搭档及头号特训段位、地区、货币、开箱权重 |
| `inventory.txt` | 初始库存、皮肤属性、装备和默认装备，兼容上游 KeyValues 格式 |
| `items_extra.txt` | 可选的上游补充掉落表，配合游戏自身的物品定义使用 |

`config.txt` 的 `item_schema_path` 默认是 `csgo/scripts/items/items_game.txt`，相对于游戏进程工作目录。也可以指定本机完整路径，Windows 路径可用正斜杠。发行包不包含游戏的物品定义。若缺少匹配的定义，基础库存和常见皮肤属性仍可读取，依赖掉落表或基础物品定义的操作可能无法生成物品。没有有效掉落时不消耗箱子或钥匙。

## 库存示例

下例创建一件已有皮肤和 StatTrak 计数的物品。每件物品使用唯一的非零 32 位本地编号。库存中的完整物品 ID 还包含账号信息，请勿直接填入 Steam 市场物品 ID。

```text
"items"
{
    "1"
    {
        "def_index" "7"
        "inventory" "1"
        "level" "1"
        "quality" "9"
        "rarity" "6"
        "attributes" { "6" "38" "7" "12" "8" "0.25" "80" "12" "81" "0" }
        "equipped_state" { "2" "15" }
    }
}
```

属性编号 6、7、8 分别是涂装、种子和磨损，80 是计数，81 是计数类型。装备表按阵营填写槽位。请使用当前版本支持的物品定义和槽位。`destroy_used_items` 默认为 1，开箱、贴纸和改名会消耗对应物品。设为 0 可在本地保留这些消耗品。

## 本地和局域网

- 仅在本机运行时，客户端和同进程的本地服务器可在 `disable_networking=1` 下交换装备和计数。
- 跨机器时，在双方的 `steam_settings/configs.main.ini` 中将 `[main::connectivity]` 下的 `disable_networking` 设为 0。每名玩家需使用不同的 SteamID。若局域网广播不可达，可以在 `steam_settings/custom_broadcasts.txt` 中逐行填写对端的 `IP:GBE监听端口`。
- 启动兼容的局域网服务器，在游戏中加入，或用游戏控制台的 `connect 主机IP:游戏端口`。游戏端口和 GBE 监听端口用途不同。加入和退出游戏触发服务器库存订阅与取消订阅。
- 仅在可信局域网中使用。服务端接收已装备物品、默认装备和公开玩家资料。完整库存快照不发送到对端。单次会话消息上限为 256 KiB，每个装备分组最多 64 项。服务端只为已订阅且已装备的物品转发击杀计数。
- 本模块不提供公网自动匹配、在线交易、商店结算、WebSocket 编辑器或涂鸦签名服务。

## 测试范围

自动化测试通过 Steam GC 接口检查回包内容、保存和重载、离线客户端与服务端交互。双进程测试覆盖 Linux 原生、Wine 下的 Windows 版本和二者交叉联机。测试使用隔离回环网络和独立存档，模拟玩家连接回调。开箱测试使用自建的小型物品表。未在真实游戏客户端、原生 Windows 或两台实体机器上验证。开发记录在源码的 `docs/csgo/PROGRESS.md`。

移植自 [Svenmax/csgo_gc](https://github.com/Svenmax/csgo_gc) 的 f6a4c80 版本。版权和许可条款见源码 `dll/gc_csgo/LICENSE` 或发行包 `LICENSE.csgo_gc.txt`。
