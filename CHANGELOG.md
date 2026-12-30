# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.2.1] - 2026-12-30

### Changed

- Relaxed the lip LeviLamina dependency from the exact `26.60.14` to the client template's
  `>26.60.6 <26.61.0` range, so lip can install the 0.2.1 package on any compatible 26.60.x
  client workspace instead of requiring one pinned patch release.

## [0.2.0] - 2026-12-30

### Added

- Formal Windows x64 client translation pipeline for ordinary player chat only:
  `TextPacketType::Chat(1)` with the `AuthorAndMessage` payload branch.
- Pure, game-independent core: immutable chat events, strict UTF-8/length validation, per-session
  sequence numbers, bounded FIFO scheduling, per-session pending limits, request deadlines,
  cancellation, and correct result-to-event pairing without content/time deduplication.
- Replaceable `ITranslationProvider` abstraction with a configurable deterministic Fake Provider
  (success, delay, timeout, exception, rate limit, network error, cancellation and out-of-order
  scheduling) and an OpenAI-compatible Chat Completions Provider implemented with Windows WinHTTP.
- Added three opt-in, no-user-key translation providers selectable in ModMenuBE:
  `google-free` (unofficial Google Translate web endpoint), `mymemory` (public translation-memory
  API with anonymous daily quota) and `edge-free` (Microsoft Edge's current keyless browser
  `translatetext` endpoint, POSTing a JSON string array with an Edge-compatible User-Agent, without
  the retired JWT auth step). All expose configurable endpoints, honor timeout/cancellation and
  report RateLimited/Unauthorized/Network/ServerError/BadResponse distinctly without retrying.
  These free third-party services may rate-limit, change or be unreachable; enabling them sends
  chat text to that third party and no key is required.
- Local JSON configuration at `mods/ChatTranslate/config/config.json`; invalid fields fall back
  independently to safe defaults with startup warnings. Config/examples document target and source
  languages, provider/endpoint/model/key environment variable, timeout, concurrency, queue and
  per-session limits, message/display limits, author/prefix options and debug logging.
- First enable creates a complete default `config.json` (`provider="none"`, no network) when the
  file is absent; an unwritable config directory falls back to in-memory safe defaults.
- Optional local `apiKey` in `config/config.json` for direct provider credentials (plain text,
  never logged or committed); when empty, `apiKeyEnv` remains the fallback. The ModMenuBE adapter
  exposes both fields and the Chinese descriptions warn not to put a raw key in `apiKeyEnv`.
- Legacy migration for 0.2.0 configs: adds a missing empty `apiKey`, and moves key-like `sk-…`,
  `sk_…` or `Bearer …` values accidentally pasted into `apiKeyEnv` into `apiKey` while restoring
  the default env name. The warning never includes the credential value.
- Opt-in `acceptRawForwardedChat` (default false, exposed under the ModMenuBE “消息范围” section):
  additionally treats `TextPacketType::Raw(0)+MessageOnly` as server-forwarded player text and
  records it as `ChatSource::ForwardedRaw`. Raw is also used for system/join messages, so enabling
  it may translate those too; `Translate`, `SystemMessage`, `Whisper`, `Announcement`, `Popup`,
  `Tip`, TextObject and command output are still rejected.
- Removed the r10 `acceptJukeboxPopupForwardedChat` experiment after user testing showed
  `JukeboxPopup(4)+MessageAndParams` is the actionbar/hint text above the hotbar, not player chat.
  The switch, `ForwardedPopup` source, `forwardedPopup` counter, ModMenuBE option and related code
  are gone; legacy `acceptJukeboxPopupForwardedChat` keys in old configs are ignored, and
  JukeboxPopup remains out of scope and visible only in shape diagnostics.
- Opt-in `acceptSystemMessageForwardedChat` (default false, ModMenuBE “消息范围” Chinese label):
  the r11 log showed the remaining chat-bar candidates were `SystemMessage(6)+MessageOnly`.
  When enabled this shape is accepted as `ChatSource::ForwardedSystem` and the summary adds
  `forwardedSystem`; JukeboxPopup/Popup/Whisper/Translate etc. remain rejected. Because
  SystemMessage is also used for announcements/join notices, enabling may translate those too.
- Debug-only rejected-shape diagnostics: counts of unsupported type/body enum combinations are
  collected across all threads and logged as `[CT][unsupported]` on leaving a level and again at
  normal exit when `debugLogging=true`, including an always-present `total=` line (no content,
  author, XUID or credential is logged). This distinguishes "no TextPacket::$read observed" from
  "rejected by shape". The exit summary adds `forwardedRaw`.
- Keep original chat display strictly in the vanilla path: an experimental r8 fallback that mirrored
  empty-author `PlayerChat` messages was removed after The Hive testing showed the game already
  renders the original line and the mirror produced duplicate originals. The current build adds
  only the translated line and no longer emits `originalFallback` diagnostics.
- Bundled `modmenu.json` adapter for ModMenuBE `0.3.0`: the mod's config screen is available from
  the in-game ModMenuBE menu with Chinese section titles, field labels, choice labels and
  descriptions covering every config field (provider/language/display/limits/Fake/debug). Saving
  prompts for a game restart; ChatTranslate still validates the JSON on next enable.
- New `ClientJoinLevelEvent` / `ClientExitLevelEvent` session handling: leaving a level invalidates
  the old session, cancels/discards its queued, in-flight and pending-display results, and a new
  join starts a fresh session and sequence without leaking old translations.
- Non-game automated test executable (`ChatTranslateTests`) covering the scope matrix, config
  fallback, display rules, queue/concurrency/session limits, timeouts/errors/no-retry/recovery,
  same-content messages, out-of-order result pairing, stale-session rejection, 100-message stress,
  and the real HTTP adapter against a local loopback server (including timeout and cancellation).
- Runtime helpers: local OpenAI-compatible mock endpoint, log analyzer, and a detailed manual
  acceptance guide. These helpers are not bundled into the mod.

### Changed

- `load()` no longer touches the hook or services. `enable()` loads config, starts the provider and
  scheduler, registers session listeners, and installs the sole `TextPacket::$read` detour.
  Re-enabling while active is ignored without a second hook install.
- Hook path now returns `origin()` unchanged for every success/failure and gates unsupported types
  before copying fields. Only the captured client thread is upgraded to a logical message; worker
  reads still run the original function and are counted in `ignoredOtherThread`.
- Hook-to-scheduler admission uses a non-waiting lock attempt; contention drops the new task as
  `droppedBusy` rather than blocking the packet path. No network, disk, logging, GUI or formatting
  occurs on the hook thread.
- Worker results return through `ClientThreadExecutor`; only the client thread formats and calls
  `GuiData::displayClientMessage`. Default display is `[译] <译文>` with no fake/PoC text.
- Stop order is atomic deactivation first, then listener removal, worker cancellation/join, and
  conditional unhook. `GamingStatus::Stopping` keeps the detour inert instead of calling `unhook()`.
- Synchronous `data/shutdown.log` keeps the final stop line even when the buffered logger loses its
  tail. The line now includes detailed bounded-queue, failure, skip, stale-session and display counters.
- Version/build metadata and documentation now target 0.2.0. The 0.1.2 PoC package, DLL, PDB,
  manifest, source snapshot and historical evidence are retained under `dist/poc-0.1.2/` and
  `docs/evidence/`.

### Security / privacy

- Optional local `apiKey` is stored only in the instance's `config/config.json` in plain text;
  it is never written to logs, tests, repository files or shutdown.log. `apiKeyEnv` remains the
  fallback when `apiKey` is empty. Provider descriptions redact URL query/fragment/user-info and
  never include the key.
- Default logs contain no chat body, translation text, author, XUID, HTTP body or credential.
  Optional debug logs contain only identifiers, thread/timing context and byte lengths.
- Missing provider/key/configuration never silently selects Fake Provider or displays fabricated
  translations; the original chat path stays unchanged and the failure is counted/warned once.
- OpenAI-compatible HTTP requests use normal TLS validation, follow no redirects, cap response
  size, make one POST per accepted task without automatic retry, and are cancellable by closing
  the in-flight WinHTTP request when the deadline or session cancellation arrives.

### Verification status

- Source, clean Xmake Release build/link, package validation and non-game automated tests are
  recorded in `docs/REPORT-0.2.0.md`.
- Game runtime acceptance (real client hook/session events/display, local and remote chat, unsupported
  type gating, exit/rejoin, 100-message stress, real provider failures/timeout, shutdown logs) has
  **not** been executed by the implementer for this version and remains to be filled in from actual
  test evidence. Do not interpret compiled/non-game-passing code as runtime acceptance.

### Changed

- Relicensed the project from CC0 1.0 to the MIT License.
- Added lip package metadata (`github.com/BeeLeap/ChatTranslate`, client variant, `mcmod`
  release asset) and a package logo using the BeeLeap organization avatar.

## [0.1.2] - 2026-12-29

### Added

- Persist the final stop counters synchronously to `data/shutdown.log` inside the mod directory.
  LeviLauncher/LeviLamina's buffered `latest.log` sink can lose this last line when another mod's
  exit guard ends the process during shutdown; the independent file retains the counters.

## [0.1.1] - 2026-12-29

### Fixed

- Count each delivered chat once: only the client-thread `TextPacket::$read` call is logged and queued
  for display; the receive-worker read still runs the untouched original but is ignored by the probe.
- Stop disabling the hook during game teardown while LeviLamina is in `GamingStatus::Stopping`, avoiding
  thread suspension during window destruction. The detour is left installed but inert until process exit.
- Report ignored worker reads and clean-shutdown counters in the stop log.

## [0.1.0] - 2026-12-29

### Added

- Initial `TextPacket::$read` receive probe and client-thread test message display.
