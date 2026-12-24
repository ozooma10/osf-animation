includes("lib/commonlibsf")

-- CommonLib's automatic install defaults to every target. With two independent DLLs,
-- deploy only the target that just finished (the other may not have linked yet).
-- The profiling override deploys itself (see the engine target's after_build) and must
-- never reach CommonLib's install directory, which is the normal mod.
rule("commonlib.plugin")
    after_build(function (target)
        if target:installdir() and not target:values("osf.profiling") and not target:values("osf.test_only") and not has_config("test_asan") then
            import("core.project.task")
            task.run("install", {target = target:name()})
        end
    end)
rule_end()

set_project("OSF Animation")
set_version("2.2.1")
set_license("GPL-3.0")
set_languages("c++23")
set_warnings("allextra")

add_requires("fastgltf v0.9.0")
add_requires("ozz-animation 0.16.0")
add_requires("zlib 1.3.1")
add_requires("nlohmann_json 3.11.3")
add_requires("miniaudio 0.11.25")

add_rules("mode.debug", "mode.releasedbg")
add_rules("plugin.vsxmake.autoupdate")
add_includedirs("shared")

if os.isfile("../OSF HotPatch/xmake/hotpatch.lua") then
    includes("../OSF HotPatch/xmake/hotpatch.lua")
else
    option("hotpatch")
        set_default(false)
        set_showmenu(true)
        set_description("Enable dev-only /FUNCTIONPADMIN:16 hot-patchable prologue padding (never ship)")
    option_end()
    rule("osf.hotpatch")
        on_config(function (target)
            if has_config("hotpatch") then
                target:set("values", "osf.hotpatch", true)
                target:add("defines", "OSF_HOTPATCH=1")
                target:add("shflags", "/FUNCTIONPADMIN:16", "/OPT:NOREF", "/OPT:NOICF", "/DEBUG:FULL", "/INCREMENTAL:NO", { force = true })
            end
        end)
    rule_end()
end

option("test_asan")
    set_default(false)
    set_showmenu(true)
    set_description("Build desktop unit tests and CommonLibSF with MSVC AddressSanitizer (disables mod deploy)")
option_end()

if has_config("test_asan") then
    set_policy("build.sanitizer.address", true)
    add_cxxflags("/bigobj")
    add_ldflags("/INCREMENTAL:NO", { force = true })
end

includes("tools/xmake-development.lua")

target("OSF Animation")
    add_rules("commonlibsf.plugin", {
        name = "OSF Animation",
        author = "ozooma10",
        description = "OSF Animation - native animations and scenes for Starfield",
        email = "98544147+ozooma10@users.noreply.github.com"
    })
    add_rules("osf.hotpatch")

    add_packages("fastgltf", "ozz-animation", "zlib", "nlohmann_json", "miniaudio")
    add_files("src/**.cpp")
    configure_engine_development()
    add_headerfiles("src/**.h")
    add_includedirs("src")
    set_pcxxheader("src/pch.h")

    -- CommonLib deploys the DLL/PDB and these payloads through its install rule. The profiling override inherits every payload from the normal mod through MO2's virtual file system.
    if not has_config("profiling") and not has_config("test_asan") then
        for _, script in ipairs({"OSF", "OSFTypes", "OSFAdvanced", "OSFVoice"}) do
            add_installfiles("dist/Scripts/" .. script .. ".pex", { prefixdir = "Scripts" })
            add_installfiles("dist/Scripts/Source/" .. script .. ".psc", { prefixdir = "Scripts/Source" })
        end
        add_installfiles("dist/OSF/internal.osf.json", { prefixdir = "OSF" })
        add_installfiles("dist/SFSE/Plugins/OSF/Settings/schemas/osf.animation.engine.json", {
            prefixdir = "SFSE/Plugins/OSF/Settings/schemas"
        })

        after_build(function (target)
            local mods = os.getenv("XSE_SF_MODS_PATH")
            if mods then
                local plugins = path.join(mods, target:name(), "SFSE", "Plugins")
                -- Both components now ship explicit engine/browser schema names.
                os.tryrm(path.join(plugins, "OSF", "Settings", "schemas", "osf.animation.json"))
                os.tryrm(path.join(plugins, "OSF", "Settings", "schemas", "osf.animation.align.json"))
                os.tryrm(path.join(plugins, "OSF", "UI", "views", "osf.animation"))
                os.tryrm(path.join(plugins, "OSFUI", "views", "osf.animation"))
            end
        end)
    end
target_end()

includes("extensions/browser")
includes("test")
