-- A separate consumer of deployed DLLs. Only test-compose.ps1 stages it.
target("OSFComposeProbe")
    set_default(false)
    set_values("osf.test_only", true)
    set_targetdir("$(builddir)/compose-probe")
    add_rules("commonlibsf.plugin", {name = "OSFComposeProbe", author = "OSF", description = "Private compose probe"})
    add_files("ComposeProbe.cpp")
    add_includedirs("../src", "../../OSF Locomotion/include")
    set_pcxxheader("../src/pch.h")
target_end()

target("osf-import-test")
    set_kind("binary")
    set_default(false)
    add_packages("fastgltf", "ozz-animation", "zlib", "nlohmann_json")
    add_files("../src/Serialization/GLTFImport.cpp", "../src/Util/Gzip.cpp", "ImportTest.cpp")
    add_includedirs("../src")

target("osf-browser-boundary-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_deps("commonlibsf")
    add_packages("nlohmann_json")
    add_files("BrowserBoundaryTest.cpp", "LegacySceneAdapterTest.cpp", "../src/Util/NativeMainThreadQueue.cpp",
              "../src/API/HostRequirements.cpp", "HostRequirementsTest.cpp",
              "../extensions/browser/src/API/EngineClient.cpp", "../extensions/browser/src/API/UIBridgeCatalog.cpp",
              "../extensions/browser/src/API/BrowserClipLibrary.cpp", "BrowserClipLibraryTest.cpp",
              "../extensions/browser/src/Serialization/BrowserPreferences.cpp",
              "../extensions/browser/src/API/BrowserCatalogJson.cpp", "BrowserCatalogJsonTest.cpp",
              "../extensions/browser/src/Serialization/ClipDurationCache.cpp")
    add_includedirs("../extensions/browser/src", "../src", "../src/API")
    set_pcxxheader("../extensions/browser/src/pch.h")

-- xmake run osf-af-import-test <clip.af> <skeleton.rig>
target("osf-af-import-test")
    set_kind("binary")
    set_default(false)
    add_packages("ozz-animation", "zlib")
    add_files("../src/Serialization/AFImport.cpp", "../src/Util/Ba2.cpp", "AFImportTest.cpp")
    add_includedirs("../src")

target("osf-af-fixture-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_packages("ozz-animation", "zlib")
    add_files("../src/Serialization/AFImport.cpp", "../src/Util/Ba2.cpp", "AFFixtureTest.cpp")
    add_includedirs("../src")

target("osf-persistence-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_files("../src/Serialization/PersistenceBroker.cpp", "PersistenceTest.cpp")
    add_includedirs("../src")

target("osf-native-scene-event-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_deps("commonlibsf")
    add_files("../src/API/NativeSceneEventRegistry.cpp",
              "NativeSceneEventTest.cpp")
    add_includedirs("../src")
    set_pcxxheader("../src/pch.h")

target("osf-compose-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_files("ComposeTest.cpp")
    add_includedirs("../src")

target("osf-hook-teardown-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_deps("commonlibsf")
    add_files("../src/Animation/AnimationHooks.cpp", "HookTeardownTest.cpp")
    add_includedirs("../src")
    set_pcxxheader("../src/pch.h")

target("osf-world-reset-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_deps("commonlibsf")
    add_packages("nlohmann_json", "ozz-animation")
    add_files("../src/Serialization/SaveSafety.cpp", "../src/Serialization/PersistenceHost.cpp",
              "../src/Serialization/PersistenceBroker.cpp", "../src/Util/NativeMainThreadQueue.cpp",
              "WorldResetTest.cpp")
    add_includedirs("../src")
    set_pcxxheader("../src/pch.h")

target("osf-scene-launcher-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_deps("commonlibsf")
    add_packages("nlohmann_json", "ozz-animation")
    add_files("../src/Scene/SceneLauncher.cpp", "../src/Util/ClipPath.cpp", "SceneLauncherTest.cpp")
    add_includedirs("../src")
    set_pcxxheader("../src/pch.h")

target("osf-frame-clock-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_files("../src/Util/ClipPath.cpp", "../src/Util/NativeMainThreadQueue.cpp", "../src/Util/RegistryFileReader.cpp", "FrameClockTest.cpp")
    add_includedirs("../src")

target("osf-orbit-camera-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_files("../src/Camera/OrbitCamera.cpp", "OrbitCameraTest.cpp")
    add_includedirs("../src")

target("osf-playback-session-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_deps("commonlibsf")
    add_packages("ozz-animation", "nlohmann_json")
    add_files("../src/Animation/Scene.cpp", "../src/API/ContactLandmarkResolver.cpp", "../src/Preparation/Coordinator.cpp",
              "../src/Animation/ClipPoseFilter.cpp", "../src/Util/ClipPath.cpp", "PlaybackSessionTest.cpp")
    add_includedirs("../src")
    set_pcxxheader("../src/pch.h")

target("osf-clip-duration-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_deps("commonlibsf")
    add_packages("nlohmann_json", "ozz-animation", "zlib")
    add_files("../src/Serialization/ClipDurations.cpp", "../src/Serialization/ClipDurationProbe.cpp",
              "../extensions/browser/src/Serialization/ClipDurationCache.cpp",
              "../src/Util/ClipPath.cpp", "../src/Util/Gzip.cpp", "ClipDurationTest.cpp")
    add_includedirs("../extensions/browser/src", "../src", "../src/API")
    set_pcxxheader("../src/pch.h")

target("osf-additive-pose-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_files("AdditivePoseTest.cpp")
    add_includedirs("../src")

target("osf-sound-registry-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_deps("commonlibsf")
    add_packages("nlohmann_json", "miniaudio")
    add_defines("OSF_AUDIO_TEST")
    add_files("../src/Registry/SoundRegistry.cpp", "../src/Util/RegistryFileReader.cpp", "../src/Audio/SoundService.cpp",
              "../src/Audio/OneShotMedia.cpp", "../src/Audio/VoiceService.cpp", "../src/Audio/VoiceBuffer.cpp",
              "../src/Audio/VoiceDecoder.cpp", "SoundRegistryTest.cpp", "SoundServiceTest.cpp", "VoiceBufferTest.cpp")
    add_includedirs("../src")
    set_pcxxheader("../src/pch.h")
    set_rundir("fixtures")

target("osf-scene-registry-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_deps("commonlibsf")
    add_packages("nlohmann_json", "ozz-animation")
    add_files("../src/Animation/Scene.cpp", "../src/Registry/ContentRegistry.cpp", "../src/Registry/ContentContact.cpp",
              "../src/Registry/ContentRoles.cpp", "../src/Registry/ContentTracks.cpp", "../src/Registry/LegacyContent14.cpp",
              "../src/Registry/ContentRegistryClips.cpp", "../src/Registry/ContentProviders.cpp",
              "../src/Util/ClipPath.cpp", "../src/Util/RegistryFileReader.cpp", "../src/Util/Species.cpp", "../src/API/CatalogBuilder.cpp",
              "../src/Serialization/ClipDurations.cpp", "ContentRegistryTest.cpp", "CatalogBuilderTest.cpp", "ContentProvidersTest.cpp",
              "LoopGlobalsTest.cpp")
    add_includedirs("../src")
    set_pcxxheader("../src/pch.h")
    set_rundir("fixtures")

target("osf-import-smoke-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_packages("fastgltf", "ozz-animation", "zlib", "nlohmann_json")
    add_files("../src/Serialization/GLTFImport.cpp", "../src/Util/Gzip.cpp", "ImportSmokeTest.cpp")
    add_includedirs("../src")

target("osf-actor-state-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_files("../src/ActorState/Store.cpp", "../src/Preparation/Coordinator.cpp", "ActorStateTest.cpp")
    add_includedirs("../src")

target("osf-preparation-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    add_files("../src/Preparation/Coordinator.cpp", "PreparationTest.cpp")
    add_includedirs("../src")

-- Profiler core with OSF_PROFILING=1; ProfilerNoopTest.cpp is the production (no-define) expansion.
target("osf-profiler-test")
    set_kind("binary")
    set_default(false)
    add_tests("default")
    if has_config("test_asan") then
        add_runenvs("ASAN_OPTIONS", "allocator_may_return_null=1")
    end
    add_packages("zlib", "nlohmann_json")
    add_files("../shared/Profiling/Profiler.cpp", "../shared/Profiling/AllocationHooks.cpp",
              "../src/Util/Gzip.cpp", "ProfilerTest.cpp", { defines = "OSF_PROFILING=1" })
    add_files("ProfilerNoopTest.cpp")
    add_includedirs("../src")
