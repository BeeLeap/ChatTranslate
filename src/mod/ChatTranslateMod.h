#pragma once

#include "ll/api/mod/NativeMod.h"

namespace chattranslate {

class ChatTranslateMod {
public:
    static ChatTranslateMod& getInstance();

    ChatTranslateMod() : mSelf(*ll::mod::NativeMod::current()) {}

    [[nodiscard]] ll::mod::NativeMod& getSelf() const { return mSelf; }

    /// @return True if the mod was loaded successfully.
    bool load();

    /// @return True if the runtime is active or safely disabled by configuration.
    bool enable();

    /// @return True after the runtime has finished its bounded shutdown path.
    bool disable();

private:
    ll::mod::NativeMod& mSelf;
};

} // namespace chattranslate
