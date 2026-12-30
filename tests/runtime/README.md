# ChatTranslate 0.2.0 运行验收指南

> 本文件是运行验收步骤和判定标准，不是通过记录。请在匹配的 `Minecraft 1.26.60.5` + `LeviLamina 26.60.14` 实例上执行并记录结果。日志、截图、内部报告、发布包和本机 `config/config.json` 已由 `.gitignore` 排除，只留在本机，不要提交到 GitHub。

只在匹配版本上验收。优先使用可丢弃的客户端实例、临时世界和临时离线 BDS；不要修改真实存档或原始 `D:\myserver`。客户端日志在实例的 `logs/latest.log`，模组同步退出日志在 `mods/ChatTranslate/data/shutdown.log`。

## 1. 生成并安装测试配置

先退出游戏。下文以 `$instance` 代表**可丢弃**的 `1.26.60.05` 实例目录；不要对整个 `Instances` 批量操作。

### Fake Provider（不联网）

```powershell
$instance = '<你的匹配实例目录>'
$modDir = Join-Path $instance 'mods\ChatTranslate'
New-Item -ItemType Directory -Force -Path (Join-Path $modDir 'config') | Out-Null
Copy-Item .\config\config.fake.json (Join-Path $modDir 'config\config.json') -Force
```

`config.fake.json` 已显式设置 `provider="fake"`、`prefix="[译] "`、`label="Fake译: "`、`debugLogging=true`。成功聊天在屏幕上应出现原文和额外一行 `[译] Fake译: <原文>`；这说明显示链路，**不是真实翻译**。`Fake译:` 是刻意保留的标签。

### OpenAI 兼容 Provider

把 [config.example.json](../../config/config.example.json) 复制为同一 `config.json`，填写自选的 endpoint/model，并把测试密钥填进 `apiKey`（只保存在本机 `config.json`，明文；不要提交或分享该文件）。不愿在 JSON 中保存密钥时，可以让 `apiKey` 留空，改为在启动 Minecraft 的进程环境中设置 `apiKeyEnv` 指向的变量。环境变量方式示例：

```powershell
$env:CHATTRANSLATE_API_KEY = '<仅用于本次测试的密钥>'
```

密钥值不会被模组日志打印；若使用环境变量，从图形界面启动器启动时需要在启动器的环境变量设置中提供同名变量，或从已设置该变量的终端启动启动器。不要把真实密钥写进本仓库、证据日志或提交历史；使用本地 `apiKey` 时请保护/清理 `config.json` 及 ModMenuBE 生成的 `.bak`。

没有 `config.json` 时，首次启用应自动创建 `config/config.json`（`provider="none"` 的安全默认值）并在日志中出现 `createdDefault=true`；仅有 `provider="none"`、或 `openai-compatible` 的 `apiKey` 与备用环境变量都为空时，原始聊天不受影响，并给出一次可操作警告；不会显示 Fake 或 Hello World。旧配置把 `sk-…` 值误填在 `apiKeyEnv` 时，升级后日志应出现 `migrated=true` 和一条不含密钥值的迁移警告，并在配置文件中看到值已进入 `apiKey`、`apiKeyEnv` 恢复为默认变量名。

改配置后重新启动游戏。当前版本不承诺运行中热重载。

如果实例已安装 ModMenuBE `0.3.0`，更新后的 `.mcmod` 会附带中文菜单适配器。按 `F8` 打开 ModMenuBE，进入 `ChatTranslate` 的配置即可修改同一份 `config/config.json`，无需手工复制文件；验收步骤见下文场景 I。

## 2. 验收场景

### A. 干净实例加载与配置提示

1. 使用空聊天记录的新日志目录启动实例。
2. 确认模组版本是 `0.2.0`。
3. 在 `latest.log` 搜索 `[CT]`：
   - 只能有一次 `[CT][hook] installed: target=TextPacket::$read ... run=1 clientTid=<tid> session=<id>`。
   - 不应出现 `[ChatTranslate PoC]` 或 `Hello World`。
   - 日志应包含 `[CT][provider] ready=...`、`[CT][engine]` 和 `[CT][config] path=... createdDefault=...`；没有配置文件的干净实例应出现 `createdDefault=true` 且磁盘上生成 `config/config.json`。
   - 使用 `config.fake.json` 时应有 `ready=true`；未配置/缺密钥时应有一次 `[CT][provider]` 警告且没有请求。
4. 记录 `installed` 的完整行和 `latest.log` 路径。

### B. 本机普通聊天（至少 3 条）

在本地世界或本机集成世界发送至少 3 条普通玩家聊天。建议使用长度不同的纯 ASCII 测试串，便于只靠日志长度配对，例如 `local-one`、`local-two-22`、`local-three-333`。确认：

- 原文仍显示，且没有被替换、删除或修改。
- 每条形如 `[译] Fake译: <原文>` 的额外行**只显示一次**，顺序不串。
- 调试日志中每个 `seq` 有且仅有一条 `[CT][display] ... shown=true ...`，且 `[CT][display]` 的 `tid` 与 `installed` 的 `clientTid` 相同（客户端线程）。
- `originalBytes` / `translatedBytes` 与测试串及 Fake 标签长度相符。
- 本机集成路径的 `ignoredOtherThread` 可大于 0；专用服务器路径通常为 0。

### C. 远程玩家聊天（至少 3 条）

1. 准备临时离线 BDS（从原始 `.bak` 复制到临时目录），使用独立世界，设置 `online-mode=false`，服务端版本应与基线一致。
2. 用 `tests/runtime/bot-chat.js` 发送至少 3 条不同正文；该脚本只依赖测试目录的 Node 包，不随模组加载：

   ```powershell
   npm install --prefix tests/runtime bedrock-protocol@3.62.0
   node tests/runtime/bot-chat.js --username BotAlice --message remote-one
   node tests/runtime/bot-chat.js --username BotBob --message remote-two-22
   node tests/runtime/bot-chat.js --username BotCarol --message remote-three-333
   ```

3. 对每条确认原文可见、额外译文行各一次、`seq` 与 `[CT][display]` 一一配对、日志线程是客户端线程。
4. 保存服务端 stdout/连接日志、机器人发送日志和客户端 `latest.log`。

### D. 非支持类型与命令输出门控

在同一会话触发：

- 玩家加入/离开提示；
- 系统消息/公告/耳语等非 `Chat` 类型；
- `/help` 等命令输出。

判定：

- `inbound` 只增加普通 `Chat(1)`，不增加这些类型。
- 不产生它们的 `[CT][display]`、译文或测试显示。
- `CommandOutputPacket` 不被 ChatTranslate Hook；如果它在游戏里正常显示，不应有对应的 `[CT]` 行。
- 不要用未支持的 `Translate`/`Raw`/`Popup` 等类型“看起来有翻译”来判通过。

### E. 退出到标题、重进与完整重启

1. Fake 配置使用 `debugLogging=true`。在一个会话发送一条普通聊天；如需更清晰地看取消，可把 `fake.mode` 设为 `delay`、`fake.delayMs` 设为 `5000`，发送后立刻退出世界。
2. 回到标题，等待至少一个客户端 tick，再进入同一世界/服务器。确认日志出现 `[CT][session] end` 与新的 `[CT][session] begin`；期间不能出现旧聊天的新 `[CT][display]`。进入新会话后再发聊天，必须仍能正常配对显示。
3. 完整退出游戏，再启动并进入世界；`installed` 应每次启动仅一次（`run` 从 1 开始），不能沿用旧会话的待显示结果。
4. 保留每次启动独立的 `latest.log` 和 `shutdown.log` 追加行；不要覆盖历史证据。

### F. 100 条远程压力

```powershell
node tests/runtime/bot-chat.js --username StressBot --count 100 --interval-ms 40 --prefix stress
```

默认配置下应记录：

- 100 条 Chat 全部 `inbound`、`scheduled` 和 `displayed`，没有 `droppedQueueFull`、`droppedSessionLimit`、`droppedBusy`、`timedOut`、`failed` 或崩溃；
- 正文 `stress-001` 到 `stress-100` 唯一、各出现一次，`seq` 在会话内连续且与显示一一对应；
- 如果同会话还有 2 条加入/离开提示，它们不会进入 Chat 统计，也不应新增译文行。

如果测试使用慢 Provider，应分别记录实际 `timeoutMs`、队列上限和丢弃计数；慢服务下丢弃属于有界策略结果，不能把它报告成“100 条全部成功”。

### G. Provider 失败、超时、限流和恢复

#### 用 Fake 快速验证调度行为

- 将 `fake.mode` 设为 `rateLimited`，`fake.failuresBeforeSuccess=2`，`timeoutMs=3000`。连续发 3 条：前 2 条不应显示额外行且日志各有一次 `RateLimited`（每种错误只记录一次，其余计数），第 3 条恢复成功。
- 将 `fake.mode` 设为 `timeout`，`fake.failuresBeforeSuccess=1`，`timeoutMs=3000`。第 1 条超时后第 2 条应恢复；检查 `timedOut` 和 `failed`。
- Fake 的 `networkError`、`exception` 同理；`delay` 可用于验证延迟与取消。

#### 用本机真实 HTTP 路径验证适配器

终端 A：

```powershell
python tests/runtime/mock_openai_provider.py --port 18080 --fail-first 2 --failure-status 429 --expected-key test-key
```

测试 `config.json` 中设置：

```json
{
  "provider": "openai-compatible",
  "endpoint": "http://127.0.0.1:18080/v1/chat/completions",
  "model": "mock-model",
  "apiKey": "test-key",
  "apiKeyEnv": "CHATTRANSLATE_API_KEY",
  "timeoutMs": 3000,
  "debugLogging": true
}
```

上面把测试密钥直接放在本地 `apiKey`；也可将 `apiKey` 留空并在启动环境中把 `CHATTRANSLATE_API_KEY` 设为测试值 `test-key`，日志的 `keySource` 会相应为 `config` 或 `environment`。连续发 3 条：前 2 条应分别得到 `RateLimited`，服务器日志只看到 1 次请求/条且无自动重试；第 3 条应显示 `[译] Mock译: <原文>`。这验证的是本机真实 HTTP 适配器路径，不等同于某个公网服务可用。

要验证超时，可改跑 `--delay-ms 5000` 并把 `timeoutMs` 设为 `1000`；要验证错误密钥，可把 `CHATTRANSLATE_API_KEY` 设为非 `test-key` 值，应得到 `Unauthorized` 且无译文。修改测试参数后重启测试服务器/客户端并保留对应日志。

### H. 正常退出与统计一致性

完全退出游戏后：

1. 在 `logs/latest.log` 中查找最后的 `[CT][hook] stopped:`。
2. 在 `mods/ChatTranslate/data/shutdown.log` 中找最后一条 `[CT][hook] stopped:`。
3. 两条记录应**逐字相同**。至少核对：

   ```text
   [CT][hook] stopped: mode=shutdown-keep-inert-hook removed=false inbound=<n> scheduled=<n> displayed=<n> ignoredOtherThread=<n> ...
   ```

4. 在正常游戏退出时，`mode` 应为 `shutdown-keep-inert-hook`、`removed=false`；运行中真正禁用（非本次默认承诺的热重载）才应是 `mode=unhook`。
5. 用辅助脚本复核（只读日志，不读取正文）：

   ```powershell
   python tests/runtime/analyze_logs.py `
     --latest "<实例>\logs\latest.log" `
     --shutdown "<实例>\mods\ChatTranslate\data\shutdown.log" `
     --json-out "docs/evidence/runtime-0.2.0-<场景>-summary.json"
   ```

   重点看 `installedCount`、各会话 `displayedTrue/duplicateSeq/tids`、`latestStopFields` 和 `stopLinesExactlyEqual`。同时人工查看原文/额外行是否都在屏幕上出现。

### I. ModMenuBE 中文配置菜单

1. 安装 ModMenuBE `0.3.0` 与更新后的 ChatTranslate `0.2.0` 包，确认 `mods/ChatTranslate/modmenu.json` 已随包安装。
2. 启动游戏，按 `F8` 打开 ModMenuBE，在模组列表中找到 `ChatTranslate`。
3. 打开“配置”或“设置”按钮，确认看到“聊天翻译设置”页面，所有分组标题、选项标签、下拉选项和说明均为中文：
   - 基础设置：启用聊天翻译、目标语言、源语言；
   - 消息范围：翻译服务器改写的 Raw 文本（含头衔）；
   - 翻译服务：翻译服务类型、接口地址、模型名称、API 密钥（直接填写，本地保存）、备用密钥环境变量名；
   - 显示：译文前缀、在译文前显示作者、译文最大字节数、整行最大字节数；
   - 性能与限制：单条请求超时、翻译并发数、等待队列上限、每会话未完成任务上限、原始消息最大字节数；
   - Fake 测试：Fake 行为、Fake 延迟、前几次请求按 Fake 行为处理、Fake 结果标签；
   - 调试：输出逐条显示的调试日志。
4. 将翻译服务类型从 `不配置（不翻译）` 改为 `Fake 测试（不联网）`，保存并按提示重启。确认 `mods/ChatTranslate/config/config.json` 的 `provider` 已变为 `fake`，重启后聊天出现 `[译] Fake译: <原文>`。
5. 再通过菜单修改 `prefix`、`showAuthor`、`targetLanguage` 等字段并保存重启；确认配置文件相应值改变，聊天译文行按新设置显示。
6. 检查关闭菜单/重启后 `mods/ChatTranslate/config/config.json.bak`（若存在）没有影响加载，且 `latest.log` 没有配置非法回退警告。
7. 选 `openai-compatible`，在“API 密钥（直接填写，本地保存）”填入测试密钥，保存并重启；确认 `latest.log` 的 Provider 行出现 `ready=true keySource=config`、不再出现“环境变量未设置”警告，聊天能够进入翻译管线。测试真实公钥/密钥时不要保存包含该值的截图或分享配置。
8. 记录截图（菜单页面）、保存前后的配置差异（隐藏密钥值）和相关日志。此场景的通过必须以实际菜单操作和保存/重启后的结果为据，不能只凭 `modmenu.json` 能解析判通过。

### J. 服务器改写的 Raw 玩家聊天

适用于服务器取消原版 Chat、改成带等级/头衔前缀的 Raw 文本重新广播的场景。当前版本不确定这种服务器的具体包形状，因此该场景同时验证可选的放宽门控和形状诊断。

1. 在 ModMenuBE `ChatTranslate → 配置 → 消息范围` 中开启 **“翻译服务器改写的 Raw 文本（含头衔）”**（`acceptRawForwardedChat=true`），保存并重启。该开关默认关闭。
2. 进入该服务器，发/观察普通玩家消息。预期原文仍显示，并额外出现 `[译] <译文>`；如果开启 `showAuthor`，由于 Raw 文本没有独立 author 字段，不会重复加作者前缀，翻译的是服务器给出的整行格式化文本。
3. 打开 `debugLogging` 后逐条日志应出现 `source=ForwardedRaw`；正常退出后的 `shutdown.log` 中 `forwardedRaw` 计数应增加，而 `Translate`、`SystemMessage`、`Whisper` 等类型仍不计入。加入/离开或公告如果恰好也用 Raw 发送，会同样被翻译；请确认你是否接受这个取舍。
4. 如果开启后仍无译文：保持 `debugLogging=true`，复现后**先退出世界回到标题**（触发会话结束诊断），再在 `latest.log` 查找 `[CT][unsupported] type=... body=... count=...` 以及 `[CT][unsupported] total=...`。这些行只包含消息形状和计数，不包含正文、作者或密钥。把 `type/body/count` 发给开发者即可决定是否需要下一层精确规则（不要发 config.json 或密钥）。
5. 若 `[CT][unsupported] total=0` 且 `inbound=0`/`forwardedRaw=0`，则启用期间没有观察到任何 `TextPacket::$read` 成功读取；这通常意味着该服务器消息没有走已 Hook 的读取入口（或当时没有实际发送消息）。保留从 `installed` 到 `session end` 的完整 `latest.log` 复现记录。

### K. 空作者 PlayerChat（The Hive 样例）

1. 保持 `acceptRawForwardedChat=true`、`debugLogging=true`。进入 The Hive 并发送一条玩家聊天，观察聊天栏。
2. 预期只出现一行原始服务器格式（含头衔/作者）和一行形如 `[译] <译文>` 的额外行，原文不能重复。`latest.log` 中应有 `source=PlayerChat authorBytes=0` 的译文日志，不应再有 `originalFallback=true` 日志。
3. 退出世界后 `shutdown.log` 不再包含 `originalFallback` 字段；`displayed` 只统计译文行。若原文仍出现两次，保留聊天截图、时间点和 `latest.log` 并反馈。
4. 作者含头衔的整行文本由服务器放在 `message` 中；`authorBytes=0` 不代表译文没有作者，翻译对象和游戏原生显示的原文都保留服务器给出的作者/头衔文字。

### L. JukeboxPopup 提示不应翻译（已移除）

用户实测确认该形状对应物品栏上方的 actionbar/提示文本，不是玩家聊天。r11 已移除 r10 的 `acceptJukeboxPopupForwardedChat` 开关和 `ForwardedPopup` 来源。复测时 `latest.log` 的 `[CT][unsupported]` 仍可能出现 `JukeboxPopup(4) MessageAndParams` 计数，这是预期行为：它只用于诊断，不应再有 `source=ForwardedPopup` 的显示日志。

### M. SystemMessage 服务器转发文本

1. 保持 `debugLogging=true`，在聊天栏中实际出现未翻译玩家消息后退出世界；若 `[CT][unsupported]` 有 `SystemMessage(6) body=MessageOnly` 且 JukeboxPopup 只是物品栏上方提示，则可在 ModMenuBE `消息范围` 中开启 **“翻译服务器改写的 SystemMessage 文本”**，保存并重启。
2. 再发/观察聊天栏消息：调试日志应出现 `source=ForwardedSystem` 的显示行，退出统计 `forwardedSystem` 增加；原文仍由游戏显示，不补显、不重复。
3. SystemMessage 也用于公告/进出提示，开启后这些内容可能一起被翻译；若出现不想翻译的系统文本，关闭该开关并保留日志。JukeboxPopup 不应再有译文，仍只计入 `[CT][unsupported]`。

### N. 免密钥翻译 Provider

1. 在 ModMenuBE `翻译服务` 中把“翻译服务类型”改为“谷歌翻译（免费网页接口）”“MyMemory（免费接口）”或“微软翻译（Edge 免费接口）”；API 密钥可留空。保存并重启。
2. 先发 1 条普通聊天验证译文。`latest.log` 应出现 `[CT][provider] ready=true keySource=not-required ...`；若失败，应有一次 `[CT][provider] failure=...` 类型（RateLimited/Network/Timeout/BadResponse/ServerError/Unauthorized），不会无限重试。
3. 三个服务的可达性不同：Google 可能 429/被墙；MyMemory 有匿名额度，可能 HTTP 200 但 `quotaFinished=true`；Edge 是非官方浏览器端点。若一个失败，可切换另一个复测，不要把单次成功当作长期 SLA。
4. 开启 `debugLogging=true` 后，显示日志使用 `source=PlayerChat`/`ForwardedRaw`/`ForwardedSystem` 等原有来源，与 Provider 选择无关；`displayed` 只统计译文行。若需要排障，请只提供 `[CT][provider]` 错误类型和 `[CT][display]` 行，不提供 `config.json` 或聊天正文。
5. 验证隐私：默认日志/`shutdown.log` 不应出现聊天正文、API key 或完整 URL 查询参数；`config.json` 中若填了 `apiKey` 仍为本地明文，请勿分享。

## 3. 证据保存约定

- 历史 `docs/evidence/` 文件只读；不要改写它们。新增文件名带 `0.2.0` 和日期/场景，例如 `runtime-0.2.0-2026-12-30-local.log`、`shutdown-0.2.0-2026-12-30-local.log`、`runtime-0.2.0-2026-12-30-remote.log`、`bds-stdout-0.2.0-2026-12-30.log`。
- 证据目录、日志、报告和本机配置均被 `.gitignore` 排除；不要使用 `git add -f` 强制加入。
- 日志可能包含游戏账号名和服务器地址；外传前自行检查。模组自身默认不写正文/译文，但 Minecraft、LeviLamina 或其他模组可能写。不要用带真实密钥的日志做证据。
- 每个场景记录：DLL/包 SHA-256、Minecraft/LeviLamina 版本、配置类型、执行时间、结果（通过/失败/未验证）、原始日志路径和任何截图。
- 若发现失败，先保留原始日志，不修改旧证据；修复后重新构建并完整重跑受影响的场景。

## 4. 当前未验证项

截至 0.2.0 交付时，以下仍必须由实际运行确认，不能从编译或自动化测试推断：

- `TextPacket::$read` 0.2.0 detour 在真实客户端上的安装次数、线程过滤和退出行为；
- `ClientJoinLevelEvent`/`ClientExitLevelEvent` 在退出标题、切世界、断线重连、完整重启时是否正确结束旧会话并开启新会话；
- 译文行是否确实由客户端聊天系统显示、与原始消息并存、与每条原文正确配对；
- 真实 OpenAI 兼容 Provider（以及任何公网服务）的端到端结果和失败恢复；本仓库只验证了适配器到本机回环 HTTP 服务；
- 100 条压力、Provider 失败/超时/限流和正常退出的实际游戏内表现；
- ModMenuBE `0.3.0` 菜单中中文适配器是否被加载、所有控件是否正确渲染、保存/重启后是否按新值工作。
- 游戏内本地 `apiKey` 保存/使用，以及旧 `apiKeyEnv` 误填密钥的启动迁移（本次修复针对用户报告的 `invalid 'apiKeyEnv'` 日志；由用户复测）。
- 服务器改写 Raw 文本的 `acceptRawForwardedChat` 开关、`ForwardedRaw` 来源、实际包形状（`[CT][unsupported]` 诊断）和聊天效果。
