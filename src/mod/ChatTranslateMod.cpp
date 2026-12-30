#include "mod/ChatTranslateMod.h"

#include "core/Version.h"
#include "mod/ChatRuntime.h"

#include "ll/api/io/Logger.h"
#include "ll/api/mod/RegisterHelper.h"

namespace chattranslate {

ChatTranslateMod& ChatTranslateMod::getInstance() {
    static ChatTranslateMod instance;
    return instance;
}

bool ChatTranslateMod::load() {
    auto& runtime = mod::ChatRuntime::getInstance();
    runtime.onLoad();
    getSelf().getLogger().info(
        "[CT] ChatTranslate v{} loaded (client-only); load() did not install hooks, listeners or workers",
        kVersion
    );
    return true;
}

bool ChatTranslateMod::enable() {
    auto& logger = getSelf().getLogger();
    auto& runtime = mod::ChatRuntime::getInstance();
    if (!runtime.start(logger, getSelf().getConfigDir() / "config.json")) {
        logger.error("[CT] enable failed safely: the mod is inactive and the original chat path is unchanged");
        return false;
    }
    return true;
}

bool ChatTranslateMod::disable() {
    // ChatRuntime writes the same stop line as latest.log synchronously to this
    // file because LeviLamina's buffered sink can lose its tail during teardown.
    (void)mod::ChatRuntime::getInstance().stop(getSelf().getDataDir() / "shutdown.log");
    return true;
}

} // namespace chattranslate

LL_REGISTER_MOD(chattranslate::ChatTranslateMod, chattranslate::ChatTranslateMod::getInstance());
