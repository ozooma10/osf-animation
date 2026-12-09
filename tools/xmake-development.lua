option("animation_smoke")
    set_default(false)
    set_showmenu(true)
    set_description("Enable the private development-only Animation smoke mailbox")
option_end()

option("profiling")
    set_default(false)
    set_showmenu(true)
    set_description("Build the development-only in-house profiler override DLL (never packaged)")
option_end()

-- Applied in the engine target scope so source paths are relative to the project root.
function configure_engine_development()
    if has_config("animation_smoke") then
        add_defines("OSF_ANIMATION_SMOKE")
        add_includedirs("extensions/browser/sdk")
    else
        remove_files("src/Testing/**.cpp")
    end

    if not has_config("profiling") then
        remove_files("src/Profiling/**.cpp")
        return
    end

    set_values("osf.profiling", true)
    add_defines("OSF_PROFILING=1")
    add_files("shared/Profiling/Profiler.cpp", "shared/Profiling/AllocationHooks.cpp")
    after_build(function (target)
        local mods = os.getenv("XSE_SF_MODS_PATH")
        if not mods or has_config("test_asan") then
            return
        end
        -- DLL/PDB only; enable at higher MO2 priority than the normal mod, disable after profiling.
        local root = path.join(mods, "OSF Animation Profiling")
        local plugins = path.join(root, "SFSE", "Plugins")
        os.mkdir(plugins)
        local ok = try { function () os.cp(target:targetfile(), plugins .. "/"); return true end }
        if not ok then
            print("[OSF] profiling DLL is busy (game running?) - override NOT updated. Close the game and rebuild.")
            return
        end
        if os.isfile(target:symbolfile()) then
            os.cp(target:symbolfile(), plugins .. "/")
        end
        io.writefile(path.join(root, "meta.ini"), [[
[General]
gameName=Starfield
modid=0
version=]] .. (target:version() or "dev") .. [[-profile
category="-1,"
comments=Development-only profiler override for OSF Animation. Enable at higher conflict priority than the normal mod.
notes=Contains only OSF Animation.dll and its PDB. Disable after profiling. Never package.
]])
        print("[OSF] deployed development-only profiling override to " .. root)
    end)
end
