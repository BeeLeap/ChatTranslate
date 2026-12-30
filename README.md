# ChatTranslate

ChatTranslate 是一个面向 Windows x64 的 Minecraft Bedrock 客户端 LeviLamina 模组：把聊天栏里的玩家聊天翻译成目标语言，并在游戏原有消息之外额外显示一行译文。

它不修改、不替换、也不拦截原聊天；即使翻译失败、超时或未配置 Provider，原始聊天仍由游戏正常显示。

- 模组版本：`0.2.1`
- 定位：客户端模组（不适用于服务端）
- 协议基线：Minecraft Bedrock `1.26.60.5` + LeviLamina `26.60.14`

## 功能

- 默认翻译普通玩家聊天：`TextPacketType::Chat(1)` + `AuthorAndMessage`。
- 可选兼容服务器改写的消息：
  - `acceptRawForwardedChat`：`Raw(0)` + `MessageOnly`，来源 `ForwardedRaw`；
  - `acceptSystemMessageForwardedChat`：`SystemMessage(6)` + `MessageOnly`，来源 `ForwardedSystem`。
- 多种翻译 Provider：
  - OpenAI 兼容 Chat Completions 接口（使用 API key / 环境变量）；
  - Google 免费网页翻译、MyMemory、Microsoft Edge 免费翻译（不需要用户密钥）；
  - Fake：离线测试显示链路，不会冒充真实翻译。
- 翻译在后台异步执行，有队列、并发、字节数和超时上限；不可用或失败时不会阻塞原聊天。
- 结果通过客户端线程显示，离开/重新进入世界会隔离旧会话结果。
- 内置 ModMenuBE 中文配置适配器，也可以直接编辑 JSON。
- 日志默认不记录聊天正文或密钥；调试模式只额外记录消息形状、来源和长度等元数据。

## 消息范围

默认只处理：

| 类型 | 正文分支 | 来源名 | 默认 |
| --- | --- | --- | --- |
| `Chat(1)` | `AuthorAndMessage` | `PlayerChat` | 开启 |
| `Raw(0)` | `MessageOnly` | `ForwardedRaw` | 关闭，需打开 `acceptRawForwardedChat` |
| `SystemMessage(6)` | `MessageOnly` | `ForwardedSystem` | 关闭，需打开 `acceptSystemMessageForwardedChat` |

后两项是宽范围开关：`Raw` 和 `SystemMessage` 也经常用于公告、加入/离开提示或其他服务器文本，开启后这些内容也可能被翻译。

以下内容不在翻译范围内：`JukeboxPopup`、`Popup`、`Whisper`、`Announcement`、`Translate`、`Tip`、TextObject、命令输出，以及参数化本地化消息。特别是 `JukeboxPopup` 实测对应物品栏上方的 actionbar/提示文本，不是玩家聊天，不要把它纳入翻译。

`TextPacket::$read` 的 detour 会先调用并原样返回 `origin()`；消息范围检查发生在读取正文之前。调试日志里的 `[CT][unsupported] type=... body=... count=...` 只统计数据包形状，不记录正文。

## 翻译服务

| Provider 值 | 菜单名称 | 是否需要密钥 | 说明 |
| --- | --- | --- | --- |
| `none` | 不配置（不翻译） | 否 | 默认；不联网，只显示原文 |
| `fake` | Fake 测试（不联网） | 否 | 显示 `Fake译: ...`，用于验证显示链路 |
| `openai-compatible` | OpenAI 兼容接口 | 是 | 自定义 endpoint/model；`apiKey` 留空时使用 `apiKeyEnv` 指定的环境变量 |
| `google-free` | 谷歌翻译（免费网页接口，无需密钥） | 否 | Google 非官方网页端点；可能 429、被限流或在部分地区不可达 |
| `mymemory` | MyMemory（免费接口，无需密钥） | 否 | 公共翻译 API；有匿名每日额度，额度信息可能在 HTTP 200 中以 JSON 标记 |
| `edge-free` | 微软翻译（Edge 免费接口，无需密钥） | 否 | Microsoft Edge 当前无鉴权浏览器端点；旧 JWT 端点已退役，接口未来可能变化 |

三个免密钥 Provider 都会把聊天文本发送给对应第三方服务。它们不是 Google/Microsoft 的付费官方 SLA 接口。Google 免费端点在实现者网络探测时曾返回 HTTP 429，MyMemory 和 Edge 无鉴权端点当时可用；请根据自己的网络环境选择，并阅读 [配置说明](docs/CONFIGURATION.md) 中的限制说明。

### API 密钥

- 推荐把密钥只放在本机实例配置 `<实例>/mods/ChatTranslate/config/config.json`，或使用环境变量 `CHATTRANSLATE_API_KEY`。
- 不要把带有真实密钥的 `config.json`、`.bak` 备份或日志提交到仓库；仓库里有示例配置，但没有真实密钥。
- 免费 Provider 不需要填写 API key。

## 安装

lip 包 ID：`github.com/BeeLeap/ChatTranslate`（仅提供 `client` 变体）。发布后的 Release 会附带 `ChatTranslate.mcmod`、`ChatTranslate.mcmod.sha256` 以及客户端 ZIP。

1. 从 GitHub Releases 下载 `ChatTranslate.mcmod`，或用源码自行生成 `.mcmod` 包（见下方“从源码构建”）。
2. 在 LeviLauncher 中把模组导入到匹配 `1.26.60.5` 的实例；实例需安装 LeviLamina `26.60.14`（lip 依赖声明为 `>26.60.6 <26.61.0`，允许该系列内的其他 26.60.x 版本）。
3. 可选：如果安装 ModMenuBE `0.3.0`，按 `F8` 打开菜单，进入 `ChatTranslate` 的配置即可用中文界面修改设置；保存后按提示重启游戏。
4. 首次启用时若配置文件不存在，模组会在 `<实例>/mods/ChatTranslate/config/config.json` 创建一份安全默认配置（`provider="none"`），随后可编辑或通过 ModMenuBE 修改。

ChatTranslate 不需要安装 ModMenuBE 也能运行；`modmenu.json` 只是官方支持的文件适配器。当前版本不承诺运行中热重载，修改配置后请重启游戏。

### 配置示例

- OpenAI 兼容接口模板：[config/config.example.json](config/config.example.json)
- 离线 Fake 测试模板：[config/config.fake.json](config/config.fake.json)

所有字段、默认值、校验范围、消息范围和日志字段见 [配置说明](docs/CONFIGURATION.md)。

## 从源码构建

环境要求：Windows x64、Xmake、LLVM/clang-cl 和 Visual Studio C++ 工具链。Xmake 包版本已在 [xmake.lua](xmake.lua) 中固定。

```powershell
xmake f -y -p windows -a x64 -m release -c
xmake -r -y ChatTranslate
xmake -r -y ChatTranslateTests
xmake run ChatTranslateTests
python scripts/package_mcmod.py
```

构建输出位于 `bin/ChatTranslate/`（DLL、PDB、manifest 和 `modmenu.json`）。打包脚本会在 `dist/` 生成并校验 `ChatTranslate.mcmod` 与 `.sha256`；`.mcmod` 内包含四个成员：`manifest.json`、`ChatTranslate.dll`、`ChatTranslate.pdb`、`modmenu.json`。

`bin/`、`build/`、`.xmake/`、`dist/`、本地配置、日志和内部报告属于本机产物，已在 `.gitignore` 中排除，不会随源码提交到 GitHub。

## 测试

当前的非游戏自动化测试共 **34 项**，通过 `xmake run ChatTranslateTests` 运行；不需要启动 Minecraft。覆盖：

- 12 种 `TextPacket` 类型 × 3 种正文分支的范围矩阵；
- 空消息、超长输入、非法 UTF-8、空译文、与原文相同、超长译文/显示行的跳过规则；
- 队列、并发、会话上限、超时、取消和会话隔离；
- OpenAI 兼容、Google 免费翻译、MyMemory、Microsoft Edge 免费翻译的请求格式、响应解析、限流/错误分类和取消；
- 本地/环境变量密钥优先级、旧配置迁移、ModMenuBE 配置适配器字段与范围一致性；
- Fake Provider 的显示链路。

游戏内测试还需要确认客户端 Hook 安装、客户端线程、聊天显示、会话切换和退出统计。运行时测试辅助工具位于 [tests/runtime](tests/runtime/README.md)，不随模组加载：

- `bot-chat.js`：离线身份 Bedrock 聊天机器人；
- `mock_openai_provider.py`：本机 OpenAI 兼容 mock endpoint；
- `analyze_logs.py`：分析 `[CT]` 日志计数与重复显示，不读取聊天正文。

运行日志、测试输出和内部验证报告只留在本机，已由 `.gitignore` 排除。

## 项目结构

```text
src/core/                 纯业务核心：配置、文本规则、Provider、调度
src/mod/                  LeviLamina / TextPacket Hook / 客户端生命周期
config/                   示例配置（本地 config.json 被忽略）
tests/core_tests.cpp      34 项非游戏自动化测试
tests/runtime/            游戏内验收步骤与辅助脚本
scripts/package_mcmod.py  生成并校验 .mcmod
docs/CONFIGURATION.md     配置、Provider、隐私和统计字段
modmenu.json              ModMenuBE 中文配置适配器
xmake.lua                 构建与测试目标
manifest.json             模组清单
CHANGELOG.md              版本变更记录
```

## 隐私与限制

- 只有显式选择真实 Provider 后才会把聊天文本发送到对应接口；默认 `provider="none"`，不会联网。
- 聊天文本可能包含玩家个人信息；使用公共免费接口前请自行评估隐私影响。
- 公共免费端点可能限流、返回不同地区内容、要求代理或在未来失效；本项目不保证其长期可用性或翻译质量。
- 目前只支持 Windows x64，且仅针对 `1.26.60.5` + LeviLamina `26.60.14`；不保证其他版本、其他平台、服务端或热重载场景。
- 本项目不修改原聊天显示；额外的翻译行由游戏聊天系统追加显示。

## 许可

本项目采用 [MIT License](LICENSE)，允许使用、修改、再发布和商用，但需保留版权与许可声明。更多变更记录见 [CHANGELOG.md](CHANGELOG.md)。
