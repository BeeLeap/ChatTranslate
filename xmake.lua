add_rules("mode.release")

add_repositories("levimc-repo https://github.com/LiteLDev/xmake-repo.git")

-- The PoC is client-only. 26.60.14 targets Minecraft for Windows 1.26.60.5.
add_requires("levilamina 26.60.14", {configs = {target_type = "client"}})
add_requires("levibuildscript 0.6.3")
add_requires("nlohmann_json 3.12.0")

if not has_config("vs_runtime") then
    set_runtimes("MD")
end

target("ChatTranslate")
    add_rules("@levibuildscript/linkrule")
    add_rules("@levibuildscript/modpacker", {
        modName = "ChatTranslate",
        modFile = "ChatTranslate.dll",
        modVersion = "0.2.1",
        modPlatform = "client"
    })
    add_defines(
        "NOMINMAX",
        "UNICODE",
        "_HAS_CXX23=1",
        "_WIN32_WINNT=0x0A00",
        "WINVER=0x0A00",
        "CHATTRANSLATE_VERSION=\"0.2.1\""
    )
    add_cxflags(
        "/EHa",
        "/utf-8",
        "/W4",
        "/w44265",
        "/w44289",
        "/w44296",
        "/w45263",
        "/w44738",
        "/w45204",
        "-Wno-microsoft-cast",
        "-Wno-invalid-offsetof",
        "-Wno-c++2b-extensions",
        "-Wno-microsoft-include",
        "-Wno-overloaded-virtual",
        "-Wno-ignored-qualifiers",
        "-Wno-missing-field-initializers",
        "-Wno-potentially-evaluated-expression",
        "-Wno-pragma-system-header-outside-header",
        {tools = {"clang_cl"}}
    )
    set_toolchains("clang-cl")
    add_packages("levilamina", "levibuildscript", "nlohmann_json")
    add_syslinks("winhttp", "ws2_32")
    set_kind("shared")
    set_languages("c++20")
    set_symbols("debug")
    add_headerfiles("src/**.h")
    add_files("src/**.cpp")
    add_includedirs("src")
    after_build(function(target)
        -- The package step needs the ModMenuBE adapter next to the DLL/PDB/manifest.
        if target:name() == "ChatTranslate" then
            os.mkdir(path.join(os.projectdir(), "bin", "ChatTranslate"))
            os.cp(
                path.join(os.projectdir(), "modmenu.json"),
                path.join(os.projectdir(), "bin", "ChatTranslate", "modmenu.json")
            )
        end
    end)

target("ChatTranslateTests")
    set_default(false)
    set_kind("binary")
    set_toolchains("clang-cl")
    set_languages("c++20")
    set_symbols("debug")
    add_defines("NOMINMAX", "UNICODE", "_WIN32_WINNT=0x0A00", "WINVER=0x0A00")
    add_cxflags(
        "/EHa",
        "/utf-8",
        "/W4",
        "/w44265",
        "/w44289",
        "/w44296",
        "/w45263",
        "/w44738",
        "/w45204",
        "-Wno-microsoft-cast",
        "-Wno-invalid-offsetof",
        "-Wno-c++2b-extensions",
        "-Wno-microsoft-include",
        "-Wno-overloaded-virtual",
        "-Wno-ignored-qualifiers",
        "-Wno-missing-field-initializers",
        "-Wno-potentially-evaluated-expression",
        "-Wno-pragma-system-header-outside-header",
        {tools = {"clang_cl"}}
    )
    add_packages("nlohmann_json")
    add_syslinks("winhttp", "ws2_32")
    add_headerfiles("tests/**.h")
    add_files("tests/core_tests.cpp", "src/core/**.cpp")
    add_includedirs("src")
