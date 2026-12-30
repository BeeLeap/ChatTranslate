# ChatTranslate 0.2.0 配置、Provider 与隐私

本文件描述 0.2.0 源码实际接受的配置字段和行为。配置在模组 `enable()` 时读取一次；当前版本不支持运行中热重载，修改后需重启游戏。

## 配置位置

LeviLamina 为 `ChatTranslate` 分配的配置目录是模组目录下的 `config/`。将配置示例复制为：

```text
<实例目录>/mods/ChatTranslate/config/config.json
```

仓库提供两份可直接使用的配置：

- [config.fake.json](../config/config.fake.json)：不联网、不需要密钥的显式 Fake Provider，用于确认 Hook、排队、额外显示和退出统计。
- [config.example.json](../config/config.example.json)：OpenAI 兼容 Chat Completions Provider 的模板，需要设置密钥环境变量。

如果 `config.json` 不存在：首次 `enable()` 会创建配置目录并写入一份完整的自动生成配置（`enabled=true`、`provider=none`、`debugLogging=false`，带一个会被忽略的 `_comment` 说明），随后按该文件加载。无需手工创建目录；若创建失败（例如目录只读），模组仍使用安全默认值，原始聊天不受影响，并记录一条警告。编辑自动生成的配置后需重启游戏。**未配置 Provider 或密钥不会回退到 Fake Provider，也不会显示 Hello World 或伪造译文。**

## ModMenuBE 中文配置菜单

`.mcmod` 包内附带 [modmenu.json](../modmenu.json)，使用 ModMenuBE 官方支持的模组内适配器机制（按其 `v0.3.0` 的 `modmenu.schema.json` 与 `Adapter.cpp` 字段格式编写）。安装 ModMenuBE `0.3.0` 后：

1. 启动游戏，按 `F8` 打开 ModMenuBE。
2. 在模组列表中选择 `ChatTranslate`，打开“配置”。
3. 菜单直接读取并写回 `<实例>/mods/ChatTranslate/config/config.json`。所有页面标题、选项、下拉选项和说明都提供中文文本。
4. 菜单会提示保存后重启游戏。ChatTranslate 在下次 `enable()` 时按新的 JSON 重新校验并应用；不进行运行中热重载。

菜单覆盖全部配置字段（自动生成配置里的 `_comment` 被隐藏），分组为：

- **基础设置**：启用开关、目标语言、源语言（下拉选择自动检测或常用语言）；
- **消息范围**：翻译服务器改写的 Raw 文本（含头衔）、翻译服务器改写的 SystemMessage 文本；
- **翻译服务**：Provider 三选一、接口地址、模型名称、API 密钥（本地保存）、备用密钥环境变量名；
- **显示**：译文前缀、是否显示作者、译文/整行最大字节数；
- **性能与限制**：超时、并发、等待队列、每会话上限、原始消息长度；
- **Fake 测试（仅测试用）**：Fake 行为、延迟、前 N 次失败、Fake 标签；
- **调试**：逐条显示的调试日志开关。

滑杆的最小值/最大值/步长与 `Config.cpp` 的接受范围一致，下拉值使用解析器认可的字面值；修改后的整数、字符串、布尔值由 ModMenuBE 写回原 JSON 的类型，无需额外转换代码。`apiKey` 可直接粘贴真实 API 密钥，保存后只存在于本机 `config/config.json`（明文；不要分享、截图或提交该文件，ModMenuBE 生成的 `.bak` 文件也可能保留旧值）；该字段留空时才使用 `apiKeyEnv` 指定的环境变量。`apiKeyEnv` 只填写环境变量名，不能填密钥本身。

菜单定义位于 [modmenu.json](../modmenu.json)，是随包安装的普通文件；不安装 ModMenuBE 时 ChatTranslate 仍可独立运行。实际游戏内菜单渲染、中文显示和保存交互属于待用户执行的运行验收项。

## 字段

| 字段 | 默认 | 有效范围 / 取值 | 说明 |
| --- | --- | --- | --- |
| `enabled` | `true` | `true` / `false` | 总开关。`false` 时不安装 Hook、不启动 worker。 |
| `targetLanguage` | `"zh-CN"` | 1–32 字节，`A-Z a-z 0-9 - _` | 传给 Provider 的目标语言。 |
| `sourceLanguage` | `"auto"` | 同上 | `"auto"` 让 Provider 自动判断源语言。 |
| `provider` | `"none"` | `"none"`、`"fake"`、`"openai-compatible"`、`"google-free"`、`"mymemory"`、`"edge-free"` | `none` 表示不配置；`fake` 只能显式选择；后三个是免密钥的第三方翻译适配器。 |
| `endpoint` | OpenAI 官方 Chat Completions 地址 | `http://` 或 `https://`，≤ 2048 字节 | OpenAI 兼容服务的完整 POST 地址，可带查询参数。日志脱敏时只保留 scheme 和 host[:port]，去掉路径、查询、片段和用户信息。 |
| `googleEndpoint` | `https://translate.googleapis.com/translate_a/single` | `http://` 或 `https://`，≤ 2048 字节 | 仅 `google-free` 使用；Google 非官方网页翻译端点或其兼容反代地址。 |
| `myMemoryEndpoint` | `https://api.mymemory.translated.net/get` | 同上 | 仅 `mymemory` 使用；MyMemory 公共 API 或兼容反代地址。 |
| `edgeEndpoint` | `https://edge.microsoft.com/translate/translatetext` | 同上 | 仅 `edge-free` 使用；Microsoft Edge 无密钥浏览器端翻译端点或兼容反代地址。 |
| `model` | `"gpt-4o-mini"` | 1–128 字节 | 传给兼容服务的 `model`。 |
| `apiKey` | `""` | 空或 ≤ 4096 字节，有效 UTF-8，无控制字符 | 可选的本地 API 密钥；非空时优先使用，只保存在本机配置文件，明文保存，请勿分享或提交。日志/描述不会输出该值。 |
| `apiKeyEnv` | `"CHATTRANSLATE_API_KEY"` | 环境变量名，≤ 128 字节 | `apiKey` 留空时从该环境变量读取密钥；这里只填变量名。 |
| `timeoutMs` | `8000` | 250–60000 | 单次任务从提交开始的总期限；排队时间也计入。 |
| `concurrency` | `2` | 1–4 | 后台翻译 worker 并发数。 |
| `queueCapacity` | `64` | 1–128 | 等待 worker 的 FIFO 上限。 |
| `maxPendingPerSession` | `96` | 1–256 | 一个会话内等待、执行中和待显示结果的总上限。 |
| `maxMessageBytes` | `512` | 16–1024 | 原始正文的 UTF-8 字节上限；超过则跳过。 |
| `maxTranslationBytes` | `512` | 16–1024 | 译文（去首尾 ASCII 空白后）的字节上限；超过则整条跳过，不截断。 |
| `maxDisplayBytes` | `768` | 32–2048 | 最终额外一行的字节上限；前缀和可选作者也计入。 |
| `showAuthor` | `false` | `true` / `false` | 是否在额外行前显示 `作者: `。 |
| `prefix` | `"[译] "` | 0–32 字节，不能含控制字符 | 额外行的前缀；允许空字符串。 |
| `debugLogging` | `false` | `true` / `false` | 是否输出逐条显示的调试日志。日志只有 seq、会话、线程、长度等，不含作者、正文或译文。 |
| `acceptRawForwardedChat` | `false` | `true` / `false` | 可选放宽范围：额外把 `Raw(0)+MessageOnly` 当作服务器改写的玩家消息（来源 `ForwardedRaw`，作者留空，翻译整条服务器格式化文本）。Raw 也常用于公告/进出提示，开启后可能一并翻译；默认关闭。其余类型仍被拒绝。 |
| `acceptSystemMessageForwardedChat` | `false` | `true` / `false` | 可选放宽范围：额外把 `SystemMessage(6)+MessageOnly` 当作聊天栏里的服务器格式化文本（来源 `ForwardedSystem`，作者留空）。SystemMessage 也常用于公告/进出提示，开启后这些系统文本也会一起翻译；默认关闭。其他类型仍被拒绝。 |
| `fake.mode` | `"prefix"` | 见下文 | 仅 `provider=fake` 时使用。 |
| `fake.delayMs` | `0` | 0–60000 | `delay` 模式的模拟延迟。 |
| `fake.failuresBeforeSuccess` | `0` | 0–100 | 前 N 次请求按 `fake.mode` 行为执行，之后成功。 |
| `fake.label` | `"Fake译: "` | 1–32 字节，有效 UTF-8，无控制字符 | Fake 成功结果的前缀。 |

结构无效、类型不对或数值越界的字段会各自回退到默认值，并在启动日志里输出一条包含字段名的警告；其余合法字段仍然生效。整个 JSON 语法错误或根不是对象时，全部回退为安全默认值并警告一次。未知字段被忽略。

### 旧配置自动迁移

加载已有 0.2.0 配置时，如果缺少 `apiKey` 字段，会在本机 `config/config.json` 中自动补一个空字符串，使 ModMenuBE 能显示新增的字段；缺少 `acceptRawForwardedChat` 或 `acceptSystemMessageForwardedChat` 时也会补 `false`；缺少 `googleEndpoint`、`myMemoryEndpoint`、`edgeEndpoint` 时补默认的免密钥端点。若旧 `apiKeyEnv` 不是合法变量名、却明显像密钥（去除首尾空白后以 `sk-`、`sk_` 或 `Bearer ` 开头，且长度合法），会自动把该值迁移到 `apiKey`，把 `apiKeyEnv` 恢复为默认的 `CHATTRANSLATE_API_KEY`，并记录一条**不包含密钥值**的警告；启动日志中 `migrated=true`。迁移结果会写回本机配置，因此下次启动不会重复迁移；若目录不可写，则仅本次运行使用迁移后的内存配置并提示。其他非法 `apiKeyEnv`（例如普通拼写错误）不会被当作密钥使用。

## 免密钥翻译 Provider

以下 Provider 不需要 API key/token，但会把聊天正文发送给第三方服务；默认 `provider` 仍为 `none`，只有用户显式选择才会联网：

| `provider` 值 | 菜单中文名 | 请求方式 | 限制与风险 |
| --- | --- | --- | --- |
| `google-free` | 谷歌翻译（免费网页接口，无需密钥） | GET `translate_a/single?client=gtx&sl=…&tl=…&dt=t&q=…`；解析 `[0][*][0]` 句子片段并拼接 | 非官方网页端接口；可能 429、需代理或在部分地区不可达。实现者在测试网络直接请求该端点得到过 HTTP 429，因此未作为“稳定可用”声明。 |
| `mymemory` | MyMemory（免费接口，无需密钥） | GET `get?q=…&langpair=源\|目标`，`auto` 源语言映射为 `Autodetect`；解析 `responseData.translatedText` | 匿名每日额度有限；额度耗尽时可能 HTTP 200 且 `quotaFinished=true`/`responseStatus=429`，适配器会记为 `RateLimited`；译文质量来自翻译记忆/机器翻译。 |
| `edge-free` | 微软翻译（Edge 免费接口，无需密钥） | POST `translatetext?to=…&isEnterpriseClient=false[&from=…]`，正文为 JSON 字符串数组，使用带 `Edg/` 的兼容 User-Agent；不带 JWT | 非官方浏览器端点；旧 `/translate/auth` JWT 端点已返回 404，当前实现走仍可用的无鉴权 `translatetext`；未来可能变更或限流。`zh-CN`/`zh` 映射为 `zh-Hans`，`zh-TW` 映射为 `zh-Hant`；`auto` 时不发送 `from`。 |

三者都复用独立的 WinHTTP GET/POST 传输：系统代理、默认 TLS 校验、禁止重定向、响应上限 256 KiB、支持停止取消/超时。日志中的 Provider 描述使用脱敏 endpoint、`keySource=not-required`，不包含聊天内容。启用前请评估把聊天发送给这些第三方的隐私影响；不建议在包含敏感信息的服务器上使用公共免费端点。

## 服务器改写消息（Raw）范围

部分服务器会拦截玩家聊天、取消原版 Chat 包，再以带等级/头衔前缀的 Raw 文本重新广播。此类消息不再满足 `Chat + AuthorAndMessage`，因此默认不会被翻译。开启 `acceptRawForwardedChat` 后，门控额外接受 `TextPacketType::Raw(0) + MessageOnly`：

- 记录为 `ChatSource::ForwardedRaw`，作者为空，`message` 是服务器格式化后的整行文本（通常包含头衔/作者），翻译对象也是整行文本；
- `showAuthor=true` 不会额外添加作者（Raw 的作者为空），原文仍由游戏按原样显示；
- 只接受 `Raw + MessageOnly`，不接受 `Raw` 的其他异常正文分支，也不会放宽到 `Translate`、`SystemMessage`、`Whisper`、`Announcement`、`Popup`、`Tip`、TextObject 或 `CommandOutputPacket`；
- Raw 文本也用于系统公告、加入/离开提示等，开启后这些内容可能一并被翻译。要更精确地区分，需要服务器特定格式规则，当前版本没有这种规则；
- 默认关闭。可在 ModMenuBE 的“消息范围”中开启，也可直接修改 JSON 后重启。

如果开启后仍没有翻译，请打开 `debugLogging`，先退出世界回到标题，再查看 `latest.log` 中 `[CT][unsupported] type=... body=... count=...` 行和最后的 `[CT][unsupported] total=...` 行（退出游戏时还会再输出一次累计值，不依赖 `shutdown.log`）。该诊断统计所有线程上被拒绝的 MessageOnly/AuthorAndMessage/MessageAndParams 三类正文与 12 种 type 的组合，**不记录任何正文或作者**；它可用来确认服务器实际使用的数据包形状，再决定是否需要下一层范围扩展。若 `total=0` 且 `inbound=0`/`forwardedRaw=0`，则说明启用期间没有任何 `TextPacket::$read` 成功读取（或消息走了别的接收路径），而不是被某一层门控过滤。

## JukeboxPopup 不是聊天范围（r11 移除）

r10 曾根据 `[CT][unsupported] type=JukeboxPopup(4) body=MessageAndParams count=65` 增加一个默认关闭的 `acceptJukeboxPopupForwardedChat` 开关。用户开启后实测发现它翻译的是物品栏上方的 actionbar/提示文本，不是玩家聊天；r10 的 18 条 JukeboxPopup 中有 8 条被显示为译文，证明该形状是提示而不是聊天。因此 r11 完整删除这个开关、`ForwardedPopup` 来源、`forwardedPopup` 统计、相关代码/测试和 ModMenuBE 选项；旧配置里遗留的 `acceptJukeboxPopupForwardedChat` 字段会被忽略。现在 JukeboxPopup 仍按非支持类型拒绝并计入形状诊断，不要再把它打开。

## SystemMessage 改写文本（r12，默认关闭）

r11 日志里，聊天栏中的候选消息除 1 条 Raw 外只有 `SystemMessage(6)+MessageOnly`（3 条），而 57 条 JukeboxPopup 已确认是物品栏上方提示。r12 增加默认关闭的 `acceptSystemMessageForwardedChat`：

- 只接受 `TextPacketType::SystemMessage(6) + MessageOnly`，来源 `ForwardedSystem`，作者为空，翻译字面文本；
- SystemMessage 也常用于加入/离开、公告、服务器提示，开启后这些内容也会被翻译；默认关闭，可在 ModMenuBE“消息范围”打开；
- Popup、JukeboxPopup、Translate、Whisper、Announcement、Tip、TextObject 和命令输出仍不被接受；
- 调试日志写 `source=ForwardedSystem`，停止统计新增 `forwardedSystem`；
- 旧配置缺少该字段时自动补 `false` 并写回。

## 空作者 PlayerChat 与原文显示

The Hive 的日志出现 `source=PlayerChat authorBytes=0`：服务器把带头衔和作者名的完整行放进 `Chat+AuthorAndMessage` 的 `message` 字段，独立的 `author` 字段为空。`showAuthor=true` 的译文行仍然有作者，因为作者本就在被翻译的整行文本里。r8 曾尝试为此类消息补显原文，但用户复测发现原游戏已经显示该原行，补显导致原文重复；r9 已移除兜底。当前版本不自行显示原文，原文始终只由游戏原生聊天路径显示，ChatTranslate 只负责额外译文行。

## 发送到真实 Provider 的内容

仅当 `provider="openai-compatible"`、`endpoint`/`model` 有效且 `apiKey` 非空（或 `apiKey` 为空时 `apiKeyEnv` 指向的环境变量存在）时，模组才会发网络请求。每个支持范围内的玩家聊天产生**一次** POST，请求为：

- `model`：`model` 配置值。
- `messages`：一条 system 指令（将文本译为 `targetLanguage`，`sourceLanguage="auto"` 时自动检测源语言，要求只返回译文）和一条 user 消息（原始聊天正文）。
- `Authorization: Bearer <apiKey 或 apiKeyEnv 指向的密钥>`。
- 不发送作者名或 XUID；只发送正文和语言/模型参数。

适配器使用系统自带的 WinHTTP，写入方式为 Windows x64 可执行文件，不引入第三方 HTTP 库。行为：

- 使用系统代理设置；使用系统证书验证，不关闭 TLS 校验。
- 不跟随重定向（防止凭据被带到别的地址）。
- 响应体上限 256 KiB；只接受 `choices[0].message.content` 为字符串的 JSON。
- 单次请求，无自动重试；失败由计数和一次日志记录，后续消息继续独立处理。
- 到达 `timeoutMs` 或收到会话取消/停用信号时关闭在途 WinHTTP 请求句柄；停止流程有界等待 worker。

真实 Provider 的输出质量和可用性取决于所选服务；仓库不包含密钥，也没有把真实服务响应作为已验证证据。使用前请确认你信任该 endpoint 对聊天正文的处理方式。

## Fake Provider 行为

Fake Provider 只用于测试和离线演示。成功结果默认是 `fake.label + 原文`，因此会明确带 `Fake译:`（或 `fake.label` 配置值）而不与真实译文混淆。

| `fake.mode` | 行为 |
| --- | --- |
| `prefix` | 立即成功，返回 `fake.label + 原文`。 |
| `delay` | 可取消地等待 `fake.delayMs`；若延迟达到或超过请求剩余期限，则超时。 |
| `timeout` | 等待本次请求期限后返回超时。 |
| `rateLimited` | 返回限流错误，不重试。 |
| `networkError` | 返回网络错误，不重试。 |
| `exception` | 抛出测试异常，由调度器捕获并计为失败。 |

`fake.failuresBeforeSuccess=N` 会让前 N 次请求按 `fake.mode` 执行，之后成功。例如 `mode="rateLimited", failuresBeforeSuccess=2` 可验证“限流 → 不重试 → 后续消息恢复”。将 `mode="timeout", timeoutMs=3000, failuresBeforeSuccess=1` 可验证“首条超时、第二条恢复”。正常发布使用 `prefix` 或 `openai-compatible`。

## 长度、空消息和显示规则

- 原始消息为空或仅含 ASCII 空白：跳过，不调用 Provider。
- 原始消息超过 `maxMessageBytes` 或不是合法 UTF-8：跳过，计数。
- Provider 未配置、密钥缺失、密钥含换行：跳过入队，计数，原始聊天不受影响。
- 译文去掉首尾 ASCII 空白后为空：不显示。
- 译文与原文（去除首尾 ASCII 空白后）相同：不显示，避免重复。
- 译文不是合法 UTF-8，或超过 `maxTranslationBytes`：整条不显示，**不截断**，避免乱码。
- 加上作者（如果启用）和前缀后超过 `maxDisplayBytes`：整条不显示，不截断。
- 通过以上检查后才调用 `GuiData::displayClientMessage(line, std::nullopt, false)`；原文仍由游戏自己的聊天系统按原流程显示，模组只增加这一行。

没有做跨会话翻译缓存，因此不存在缓存把旧会话译文带到新会话的路径。

## 队列、超时与取消

- Hook 线程只做：调用原始读取、范围与客户端线程过滤、拷贝短字符串、非阻塞获取运行态/调度锁并入队。若运行态锁恰好被占用，会直接丢弃并计入 `droppedHookStateBusy`；若调度锁被占用，会直接丢弃并计入 `droppedBusy`；两种情况都不会等待锁。
- 队列有界：等待队列上限是 `queueCapacity`；等待、执行中、待显示结果的总未完成上限是 `queueCapacity + concurrency`；每会话另有 `maxPendingPerSession`。
- 每个被接受的任务在提交时获得截止时间，排队时间也算超时；超时任务不会调用 Provider，已发出的请求由 Provider 在期限或取消信号到达时结束。
- 每个被接受任务最多产生一个成功结果。失败、超时、取消都没有重试；结果携带原事件，不按完成顺序猜测配对。
- 离开关卡（`ClientExitLevelEvent`）和 `disable()` 会取消/丢弃旧会话所有等待、在途和待显示结果；新会话使用新的全局会话编号，旧回调即使晚到也会被丢弃。
- 结果不会在 worker 线程直接显示：worker 只把结果放入结果队列，再通过 `ll::thread::ClientThreadExecutor::getDefault().execute(...)` 安排客户端线程回调；回调在客户端线程取 `ClientInstance::getGuiData()` 并调用显示。

## 隐私与日志

- 默认日志不含聊天正文、译文、作者名、XUID、HTTP 响应体或密钥；只记录生命周期、配置字段（不含密钥）、错误类型、计数和脱敏 Provider 描述。
- 本地 `apiKey` 是唯一以明文保存密钥的位置（位于实例的 `mods/ChatTranslate/config/config.json`，ModMenuBE 的 `.bak` 备份可能保留旧值）。它不会写入仓库、默认测试配置、日志或 `shutdown.log`；如使用共享存档/实例，请自行保护或清理该目录。
- 启动日志的 Provider 行只记录 `keySource=config`、`keySource=environment` 或 `keySource=none` 和 `apiKey=configured`，不记录密钥。
- `openai-compatible` 的描述只显示去掉路径/查询/片段/用户信息后保留 scheme 和 host[:port] 的 endpoint、模型名和 `apiKey=configured`，不打印密钥。
- `debugLogging=true` 时，每条实际显示的日志包含 `seq`、`session`、当前线程号、累计显示数和相关字节长度；不包含文本内容。此选项默认关闭，建议只在测试会话中开启。
- Provider 失败日志按错误类型每个启用周期只打印一次，后续同类失败只增加计数；不会打印请求正文或响应体。
- 模组不会把聊天正文写入仓库、测试固定数据或 `shutdown.log`；运行数据只存在于内存和有界的进程内队列中。

## 退出统计

正常 `disable()` 会先原子停用回调与显示，再取消并 join worker，然后按 LeviLamina 状态选择：

- `GamingStatus::Stopping`：不调用 `unhook()`，detour 保持 inert 到进程结束，`mode=shutdown-keep-inert-hook removed=false`。
- 正常运行中禁用：调用 `unhook()`，成功时 `mode=unhook removed=true`。

同一行同时写入模组日志并同步追加到 `<实例>/mods/ChatTranslate/data/shutdown.log`。关键字段顺序和含义：

| 字段 | 含义 |
| --- | --- |
| `inbound` | 本次启用期间，客户端线程上收到的 `Chat(1)` + `AuthorAndMessage` 次数（含后续被跳过的）。 |
| `scheduled` | 被调度器接受、生成逻辑任务的数量。 |
| `displayed` | 真正调用 `GuiData::displayClientMessage` 成功的次数。 |
| `ignoredOtherThread` | 同一支持类型在非客户端线程（如本机集成的接收 worker）的读取次数；这些读取仍返回原始结果。 |
| `forwardedRaw` | 本次启用期间被接受的 `Raw+MessageOnly` 服务器转发文本数量（来源 `ForwardedRaw`）。 |
| `forwardedSystem` | 本次启用期间被接受的 `SystemMessage+MessageOnly` 服务器转发文本数量（来源 `ForwardedSystem`）。 |
| `translated` | Provider 成功且成功结果进入待显示队列的数量。 |
| `staleResults` / `cancelled` / `timedOut` / `failed` | 分别对应会话切换丢弃、取消、超时、其他 Provider 失败。 |
| `droppedQueueFull` / `droppedSessionLimit` / `droppedBusy` / `droppedHookStateBusy` | 队列满、会话上限、Hook 非阻塞入队遇调度锁竞争、Hook 非阻塞获取运行态锁失败导致的丢弃。 |
| `droppedProviderUnavailable` | 未配置 Provider/密钥时尝试提交的次数。 |
| `skippedEmpty` / `skippedTooLong` / `skippedInvalid` / `skippedNoSession` | 入队前的跳过原因。 |
| `displaySkippedEmpty` / `displaySkippedSame` / `displaySkippedTooLong` / `displaySkippedInvalid` / `displayNoClient` | 结果到达客户端后的跳过原因。 |
| `rateLimited` / `unauthorized` / `networkErrors` / `badResponses` / `serverErrors` / `providerExceptions` | 失败类型细分。 |
| `hookExceptions` | detour 回调抛出并被捕获的次数；此时仍返回原始读取结果。 |

完整字段的实际顺序以 [ChatRuntime.cpp](../src/mod/ChatRuntime.cpp) 的 `buildStopSummary` 为准；[analyze_logs.py](../tests/runtime/analyze_logs.py) 可校验 `latest.log` 与 `shutdown.log` 的最后一条停止记录完全一致。
