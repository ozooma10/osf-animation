#include "Audio/SoundService.h"
#include "Audio/WwiseBackend.h"
#include "API/OSFEngineAPI.h"
#include "Check.h"
#include "Testing/D3QualificationState.h"
#include "Util/MonotonicClock.h"
#include <array>
#include <condition_variable>
#include <future>
#include <thread>
#include <unordered_set>

namespace
{
    using OSF::Test::Check;
    std::mutex fakeLock;
    std::condition_variable fakeCV;
    bool holdPrepare{}, prepareEntered{}, holdPost{}, postEntered{}, rejectNext{};
    std::size_t prepareCount{};
    std::vector<std::wstring> preparedPaths;
    std::uint32_t nextVoice{1};
    std::unordered_set<std::uint64_t> emitterIds;
    std::vector<std::uint64_t> retiredEmitters;
    std::vector<std::uint32_t> posted, stopped;
    std::vector<void*> cookies;
    bool endDuringPost{};
    void End(void* cookie) { OSF::Audio::OneShotMedia::EndOfEvent(1, &cookie); }
    std::uint32_t Post()
    {
        std::unique_lock l(fakeLock);
        postEntered = true; fakeCV.notify_all();
        if (!fakeCV.wait_for(l, std::chrono::seconds(5), [] { return !holdPost; }))
            Check(false, "fake submission gate expired");
        if (rejectNext) { rejectNext = false; return 0; }
        posted.push_back(nextVoice);
        return nextVoice++;
    }
    void Arm(bool submission = false)
    {
        std::lock_guard l(fakeLock);
        prepareEntered = postEntered = false;
        prepareCount = 0; preparedPaths.clear();
        holdPrepare = !submission; holdPost = submission;
    }
    void Await(bool submission = false)
    {
        std::unique_lock l(fakeLock);
        Check(fakeCV.wait_for(l, std::chrono::seconds(5), [=] { return submission ? postEntered : prepareEntered; }),
            "audio job reached deterministic gate");
    }
    void AwaitPreparations(std::size_t count)
    {
        std::unique_lock l(fakeLock);
        Check(fakeCV.wait_for(l, std::chrono::seconds(5), [=] { return prepareCount == count; }),
            "audio workers reached deterministic preparation gates");
    }
    void Release()
    {
        { std::lock_guard l(fakeLock); holdPrepare = holdPost = false; }
        fakeCV.notify_all();
    }
    std::size_t Posts() { std::lock_guard l(fakeLock); return posted.size(); }
    void RejectNext() { std::lock_guard l(fakeLock); rejectNext = true; }
    std::uint32_t Last() { std::lock_guard l(fakeLock); return posted.back(); }
    bool Stopped(std::uint32_t voice)
    {
        std::lock_guard l(fakeLock);
        return std::ranges::find(stopped, voice) != stopped.end();
    }
}

// Link the production service/worker to a deterministic backend; never call the game.
namespace OSF::Audio::Wwise
{
    std::uint64_t PrepareRoleEmitter(RE::Actor*) { emitterIds.insert(77); return 77; }
    bool RoleEmitterCurrent(std::uint64_t id) { return !id || emitterIds.contains(id); }
    std::vector<std::uint64_t> TickRoleEmitters() {
        auto ids = std::exchange(retiredEmitters,{});
        for (auto id : ids) emitterIds.erase(id);
        return ids;
    }
    void ResetRoleEmitters() { emitterIds.clear(); }
    std::optional<std::uint32_t> ParseEventSpec(std::string_view value)
    { return value == "event:test" ? std::optional<std::uint32_t>(1) : std::nullopt; }
    bool IsWwiseExternalSource(std::string_view value) { return value.ends_with(".wav"); }
    PreparedMedia PrepareExternalFile(const std::wstring& path)
    {
        std::unique_lock l(fakeLock);
        prepareEntered = true; fakeCV.notify_all();
        ++prepareCount; preparedPaths.push_back(path); fakeCV.notify_all();
        if (!fakeCV.wait_for(l, std::chrono::seconds(5), [] { return !holdPrepare; }))
            Check(false, "fake preparation gate expired");
        if(path.ends_with(L"missing.wav")) return {};
        static std::byte byte;
        return {&byte, 1, RE::BGSAudio::AkCodecID::kPCM};
    }
    OwnedMedia PrepareUncachedFile(const std::wstring& path)
    {
        if (!PrepareExternalFile(path).data) return {};
        // Model the byte budget with a short allocation. This backend never reads the samples.
        const auto size = path.ends_with(L"large.wav") ? 64u << 20 : 16u;
        return {std::unique_ptr<void, OwnedMedia::Free>(_aligned_malloc(16, 16)), size, RE::BGSAudio::AkCodecID::kPCM};
    }
    std::uint32_t PostPreparedFile(const PreparedMedia&, std::uint64_t, void* cookie)
    {
        const auto id = Post();
        if (cookie && id) {
            cookies.push_back(cookie);
            if (endDuringPost) End(cookie);
        }
        return id;
    }
    std::uint32_t PostEvent(std::uint32_t, std::uint64_t) { return Post(); }
    bool StopVoice(std::uint32_t voice)
    {
        std::lock_guard l(fakeLock); stopped.push_back(voice); return true;
    }
}

void TestSoundService()
{
    using namespace OSF::API;
    Check(kOSFEngineAPIVersion == 0x00010000u &&
        EngineTableSupported(0x00010000u, kOSFEngineAPIVersion,
        sizeof(OSFEngineAPI), EngineRequiredSize(0x00010000u)) &&
        !EngineTableSupported(0x00010000u, kOSFEngineAPIVersion,
        sizeof(OSFEngineAPI) - 1, EngineRequiredSize(0x00010000u)) &&
        EngineTableSupported(0x00010000u, kOSFEngineAPIVersion + 1,
        sizeof(OSFEngineAPI), EngineRequiredSize(0x00010000u)) &&
        !EngineTableSupported(0x00010001u, kOSFEngineAPIVersion,
        sizeof(OSFEngineAPI), EngineRequiredSize(0x00010001u)),
        "services 1.0 validates its full table boundary and minor compatibility");
    {
        OSF::Testing::D3QualificationState::CpuWindow window;
        Check(!window.Started() && !window.Snapshot(), "D3 CPU baseline is unavailable until the render thread is known");
        window.Observe({17, 1000, 5000});
        window.Observe({17, 1600, 5050});
        const auto interval = *window.Snapshot();
        Check(interval.first.ticks100ns == 5000 && interval.last.ticks100ns - interval.first.ticks100ns == 50 &&
            interval.first.atNs == 1000 && interval.last.atNs == 1600,
            "first D3 trial excludes historical thread CPU and reports the actual sampled time window");
        window.Reset();
        Check(!window.Started() && !window.Snapshot(), "new D3 trial cannot reuse the previous CPU baseline");
        window.Observe({17, 2000, 0});
        Check(window.Started() && window.Snapshot()->first.ticks100ns == 0, "a measured zero counter is distinct from an unavailable reading");
        window.Observe({18, 2400, 6000});
        Check(window.Snapshot()->first.thread == 18 && window.Snapshot()->first.ticks100ns == 6000,
            "a replaced render thread starts its own CPU measurement window");
        window.Observe({18, 2600, 10});
        Check(window.Snapshot()->first.atNs == 2600 && window.Snapshot()->first.ticks100ns == 10,
            "a reset CPU counter cannot produce an unsigned measurement delta");
    }
    auto& service = OSF::Audio::SoundService::GetSingleton();
    service.StopAll();
    const auto voice = service.CreateChannel(), contact = service.CreateChannel(), unrelated = service.CreateChannel();
    Check(voice && contact && unrelated && voice != contact && contact != unrelated, "independent opaque channels");
    Check(service.PlayChannel(voice, "event:test"), "voice starts"); const auto v = Last();
    Check(service.PlayChannel(contact, "event:test"), "contact starts"); const auto c = Last();
    Check(service.PlayChannel(unrelated, "event:test"), "other owner starts"); const auto u = Last();
    Check(!Stopped(v) && !Stopped(c), "contact and unrelated owner do not replace voice");
    Check(service.CloseChannel(voice) && Stopped(v) && !Stopped(c) && !Stopped(u), "closing voice preserves other channels");
    Check(!service.CloseChannel(voice) && !service.PlayChannel(voice, "event:test"), "retired handles cannot be reused");
    Check(!service.PlayChannel(contact, "../outside.wav") && !service.PlayChannel(contact, "C:/outside.wav") &&
        !service.PlayChannel(contact, "$pool") && !service.PlayChannel(0, "event:test"), "public channel validates specs and handles");

    RejectNext();
    Check(!service.PlayChannel(contact, "event:test") && !Stopped(c), "rejected event preserves the current voice");
    RejectNext();
    Check(service.PlayChannel(contact, "rejected.wav"), "file admission does not imply Wwise acceptance");
    Check(service.WaitIdleForTest() && !Stopped(c), "rejected file preserves the current voice");
    Arm(); Check(service.PlayChannel(contact, "held.wav"), "older replacement queued"); Await();
    RejectNext(); auto acceptedBefore = Posts();
    Check(!service.PlayChannel(contact, "event:test"), "newer event rejected"); Release();
    Check(service.WaitIdleForTest() && Posts() == acceptedBefore + 1 && Stopped(c),
        "failed newer request does not invalidate an older pending replacement");

    // Cancel a decoded/queued request before submission, then prove the worker finished without posting.
    auto channel = service.CreateChannel(); auto before = Posts();
    Arm(); Check(service.PlayChannel(channel, "held.wav"), "file queued"); Await();
    Check(service.CloseChannel(channel), "close does not wait for decoding"); Release();
    Check(service.WaitIdleForTest() && Posts() == before, "closed scope never reaches backend submission");

    channel = service.CreateChannel(); before = Posts();
    Arm(); Check(service.PlayChannel(channel, "held.wav"), "world-reset file queued"); Await();
    service.StopAll(); Release();
    Check(service.WaitIdleForTest() && Posts() == before, "world reset during preparation prevents submission");
    Check(!service.PlayChannel(channel, "event:test"), "world reset revokes handles");

    // A newer published request prevents a late older completion on the same channel.
    channel = service.CreateChannel(); Arm();
    Check(service.PlayChannel(channel, "held.wav"), "older file queued"); Await();
    Check(service.PlayChannel(channel, "event:test"), "newer event publishes"); before = Posts();
    const auto newer = Last(); Release();
    Check(service.WaitIdleForTest() && Posts() == before && !Stopped(newer), "obsolete completion cannot post over newer voice");
    service.CloseChannel(channel);

    // If posting wins the lock, Close waits for it and stops that ID before returning.
    channel = service.CreateChannel(); Arm(true);
    auto play = std::async(std::launch::async, [&] { return service.PlayChannel(channel, "event:test"); });
    Await(true);
    auto close = std::async(std::launch::async, [&] { return service.CloseChannel(channel); });
    Check(close.wait_for(std::chrono::milliseconds(30)) == std::future_status::timeout, "close serializes with an in-progress post");
    Release(); Check(play.get() && close.get() && Stopped(Last()), "post winner is stopped before close returns");

    // Legacy slots keep their authored-tail policy but gain the world/sequence commit check.
    Arm(); before = Posts(); service.Play(77, "held.wav"); Await();
    service.StopAll(); Release();
    Check(service.WaitIdleForTest() && Posts() == before, "legacy slot cannot post after world reset");
    Arm(); service.Play(77, "held.wav"); Await(); service.Play(77, "event:test"); before = Posts(); Release();
    Check(service.WaitIdleForTest() && Posts() == before, "legacy older completion cannot post over published replacement");
    service.StopAll();

    // Authored playback can join a consumer-owned channel without affecting other slots.
    auto bound = service.CreateChannel();
    auto competitor = service.CreateChannel();
    Check(service.BindSlot(91,bound) && !service.BindSlot(91,competitor), "actor sound binding cannot steal another owner");
    service.Play(91,"event:test"); const auto authored=Last();
    Check(service.PlayChannel(bound,"event:test") && Stopped(authored), "generated and authored sound share one channel");
    Arm(); before=Posts(); service.Play(91,"held.wav"); Await();
    service.CloseChannel(bound); Release();
    Check(service.WaitIdleForTest() && Posts()==before, "closing scope cancels authored queued work");
    Check(service.BindSlot(91,competitor), "closing releases actor binding for a fresh scope");
    service.StopAll();

    // Reclaim a default owner's waiting jobs before either worker can finish decoding,
    // while preserving the unrelated job that already occupies the queue.
    const auto blockedA = service.CreateChannel(), blockedB = service.CreateChannel();
    const auto cancelledOwner = service.CreateChannel(), survivingOwner = service.CreateChannel();
    const auto replacementOwner = service.CreateChannel();
    Arm();
    Check(service.PlayChannel(blockedA, "blocked-a.wav") && service.PlayChannel(blockedB, "blocked-b.wav"),
        "default capacity workers admitted");
    AwaitPreparations(2);
    bool filled = true;
    for (int i = 0; i < 255; ++i) filled &= service.PlayChannel(cancelledOwner, "cancelled-waiting.wav");
    Check(filled && service.PlayChannel(survivingOwner, "surviving-waiting.wav") &&
        !service.PlayChannel(replacementOwner, "overflow.wav"), "default requests fill the bounded queue without coalescing");
    Check(service.CloseChannel(cancelledOwner), "closing default owner reclaims its waiting jobs");
    filled = true;
    for (int i = 0; i < 255; ++i) filled &= service.PlayChannel(replacementOwner, "replacement-waiting.wav");
    Check(filled && !service.PlayChannel(replacementOwner, "overflow.wav"),
        "default close immediately restores exactly its queue capacity");
    Release();
    Check(service.WaitIdleForTest(), "default capacity run completed");
    {
        std::lock_guard l(fakeLock);
        Check(std::ranges::find(preparedPaths, std::wstring(L"Data\\cancelled-waiting.wav")) == preparedPaths.end() &&
            std::ranges::find(preparedPaths, std::wstring(L"Data\\surviving-waiting.wav")) != preparedPaths.end(),
            "close skips cancelled preparation and preserves unrelated queued work");
    }
    service.StopAll();

    // World replacement also clears legacy jobs, which have no owned channel.
    const auto oldWorldA = service.CreateChannel(), oldWorldB = service.CreateChannel();
    Arm(); before = Posts();
    Check(service.PlayChannel(oldWorldA, "old-world-a.wav") && service.PlayChannel(oldWorldB, "old-world-b.wav"),
        "world capacity workers admitted");
    AwaitPreparations(2);
    filled = true;
    for (int i = 0; i < 128; ++i) {
        filled &= service.PlayChannel(oldWorldA, "old-world-owned.wav");
        service.Play(1000 + i, "old-world-legacy.wav");
    }
    Check(filled && !service.PlayChannel(oldWorldB, "overflow.wav"), "owned and legacy requests fill the old-world queue");
    service.StopAll();
    const auto newWorld = service.CreateChannel();
    filled = true;
    for (int i = 0; i < 256; ++i) filled &= service.PlayChannel(newWorld, "new-world.wav");
    Check(filled && !service.PlayChannel(newWorld, "overflow.wav"),
        "world reset immediately restores the entire queue capacity");
    Release();
    Check(service.WaitIdleForTest() && Posts() > before, "new-world playback proceeds after reclaimed capacity");
    {
        std::lock_guard l(fakeLock);
        Check(std::ranges::find(preparedPaths, std::wstring(L"Data\\old-world-owned.wav")) == preparedPaths.end() &&
            std::ranges::find(preparedPaths, std::wstring(L"Data\\old-world-legacy.wav")) == preparedPaths.end(),
            "world reset removes owned and legacy waiting jobs before preparation");
    }
    service.StopAll();

    // Both workers are executing. Hundreds of replacements must occupy only one waiting
    // slot per opted channel, leaving admission capacity for an unrelated default owner.
    const auto latest = service.CreateChannel(true), latestPeer = service.CreateChannel(true);
    const auto defaultOwner = service.CreateChannel();
    Arm(); before=Posts();
    Check(service.PlayChannel(latest,"running-a.wav") && service.PlayChannel(latestPeer,"running-b.wav"),"coalescing workers admitted");
    AwaitPreparations(2);
    bool allAccepted=true;
    for(int i=0;i<400;++i) allAccepted &= service.PlayChannel(latest,"queued-"+std::to_string(i)+".wav");
    Check(allAccepted && service.PlayChannel(latestPeer,"peer-latest.wav") &&
        service.PlayChannel(defaultOwner,"unrelated.wav"),"coalescing occurs before global capacity rejection");
    Check(!service.PlayChannel(latest,"../invalid.wav"),"invalid replacement does not supersede latest pending");
    Release();
    Check(service.WaitIdleForTest() && Posts()==before+3,"only newest per channel and unrelated owner post after preparation");
    {
        std::lock_guard l(fakeLock);
        Check(preparedPaths.size()==5 && std::ranges::find(preparedPaths,std::wstring(L"Data\\queued-399.wav"))!=preparedPaths.end(),
            "superseded waiting jobs never prepare media");
    }
    service.StopAll();

    // Expiry is independent of supersession, includes pre-admission age, and preserves
    // the already playing voice. The default owner has no implicit expiry.
    const auto expiring=service.CreateChannel(true,30);
    Check(service.PlayChannel(expiring,"event:test"),"expiring channel starts"); const auto preserved=Last();
    const auto old=OSF::Util::MonotonicNs()-100000000;
    Check(!service.PlayChannel(expiring,"old.wav",old) && !service.PlayChannel(expiring,"event:test",old) && !Stopped(preserved),
        "expired file and event admissions preserve current voice");
    Check(!service.PlayChannel(expiring,"future.wav",OSF::Util::MonotonicNs()+1000000000),"future source timestamp rejected");
    Arm(); before=Posts(); Check(service.PlayChannel(expiring,"expires-in-prepare.wav"),"fresh deadline admitted"); Await();
    std::this_thread::sleep_for(std::chrono::milliseconds(45)); Release();
    Check(service.WaitIdleForTest() && Posts()==before && !Stopped(preserved),"expiry after preparation suppresses submission without a newer request");
    const auto timeless=service.CreateChannel();
    Check(service.PlayChannel(timeless,"old-default.wav",old) && service.WaitIdleForTest() && Posts()==before+1,
        "default channels do not acquire an implicit age limit");
    service.CloseChannel(expiring); service.CloseChannel(timeless);

    const auto failedReplacement=service.CreateChannel(true);
    Check(service.PlayChannel(failedReplacement,"event:test"),"opted channel has a current voice"); const auto stillPlaying=Last();
    Arm(); before=Posts(); Check(service.PlayChannel(failedReplacement,"held.wav"),"opted older request prepares"); Await();
    Check(service.PlayChannel(failedReplacement,"missing.wav"),"newer missing media is admitted before preparation");
    Release();
    Check(service.WaitIdleForTest() && Posts()==before && !Stopped(stillPlaying),
        "failed opted replacement preserves playing voice without reviving superseded work");
    service.CloseChannel(failedReplacement);

    // Close/world reset still fence opted channels while both waiting and executing.
    for(bool world : {false,true}) {
        const auto owner=service.CreateChannel(true,1000);
        Arm(); before=Posts(); Check(service.PlayChannel(owner,"held.wav"),"opted cancellation request queued"); Await();
        for(int i=0;i<10;++i) service.PlayChannel(owner,"waiting.wav");
        if(world) service.StopAll(); else service.CloseChannel(owner);
        Release(); Check(service.WaitIdleForTest() && Posts()==before,"opted cancellation drains without late posts");
    }

    // The private qualification runner uses the same ownership transition after
    // individual posts and before a load. Unselected sentinel channels survive.
    using OSF::Testing::D3QualificationState::CloseChannels;
    using OSF::Testing::D3QualificationState::ReplaceChannels;
    std::array<std::uint64_t, 3> qualificationChannels{
        service.CreateChannel(), service.CreateChannel(), service.CreateChannel()};
    std::array<std::uint32_t, 3> qualificationVoices{};
    for (std::size_t i = 0; i < qualificationChannels.size(); ++i) {
        Check(service.PlayChannel(qualificationChannels[i], "event:test"), "D3 individual post starts");
        qualificationVoices[i] = Last();
    }
    const auto originalChannels = qualificationChannels;
    const auto createChannel = [&] { return service.CreateChannel(); };
    const auto closeChannel = [&](std::uint64_t owned) { return service.CloseChannel(owned); };
    Check(ReplaceChannels(std::span(qualificationChannels).first(2), createChannel, closeChannel) &&
        Stopped(qualificationVoices[0]) && Stopped(qualificationVoices[1]) && !Stopped(qualificationVoices[2]),
        "D3 load retires overwritten voices while preserving the independent sentinel");
    Check(!service.PlayChannel(originalChannels[0], "event:test") &&
        !service.PlayChannel(originalChannels[1], "event:test"), "D3 load cannot orphan previous post handles");
    for (std::size_t i = 0; i < 2; ++i) {
        Check(service.PlayChannel(qualificationChannels[i], "event:test"), "D3 replacement channel starts");
        qualificationVoices[i] = Last();
    }
    CloseChannels(qualificationChannels, closeChannel);
    Check(std::ranges::all_of(qualificationChannels, [](auto owned) { return owned == 0; }) &&
        std::ranges::all_of(qualificationVoices, Stopped), "D3 end closes every owned replacement and sentinel");

    qualificationChannels[0] = service.CreateChannel();
    const auto beforeFailedLoad = qualificationChannels[0];
    Check(service.PlayChannel(beforeFailedLoad, "event:test"), "D3 pre-failure post starts");
    const auto beforeFailedVoice = Last();
    std::uint64_t partialChannel{};
    int allocations = 0;
    Check(!ReplaceChannels(std::span(qualificationChannels).first(2), [&]() -> std::uint64_t {
        return ++allocations == 1 ? (partialChannel = service.CreateChannel()) : 0;
    }, closeChannel), "D3 load reports partial channel allocation failure");
    Check(Stopped(beforeFailedVoice) && qualificationChannels[0] == 0 && qualificationChannels[1] == 0 &&
        partialChannel && !service.PlayChannel(partialChannel, "event:test"),
        "D3 allocation failure closes partial replacements and leaves no owned handles behind");

    const auto emitter = service.PrepareRoleEmitter(nullptr); // deterministic fake actor
    const auto performance = service.CreateChannel();
    Check(service.PlayChannel(performance, "event:test", OSF::Util::MonotonicNs(), emitter),
        "an independently owned channel can submit to an actor emitter");
    const auto actorVoice = Last();
    service.Play(42,"event:test",emitter); const auto positionedVoice = Last();
    Check(!Stopped(actorVoice), "authored role sounds leave an independent performance channel playing");
    Arm(); service.Play(43,"held.wav",emitter); Await(); before = Posts();
    retiredEmitters.push_back(emitter);
    service.TickRoleEmitters(); Release();
    Check(service.WaitIdleForTest() && Posts() == before && Stopped(positionedVoice) && Stopped(actorVoice),
        "actor unload stops published spatial voices and rejects pending spatial submissions");
    service.PrepareRoleEmitter(nullptr);
    service.CloseChannel(performance);
    service.Play(42,"event:test",emitter); const auto resetSpatialVoice = Last();
    service.StopAll(); before = Posts(); service.Play(42,"event:test",emitter);
    Check(Stopped(resetSpatialVoice) && Posts() == before && emitterIds.empty(),
        "world reset stops spatial voices and unregisters emitters before stale submissions");

    // One-shot buffers survive all stop paths until the corresponding end callback.
    using Lifetime = OSF::Audio::SoundService::FileLifetime;
    const auto playOnce = [&](std::uint64_t id, const std::string& file, std::uint64_t object = 0) {
        return service.PlayChannel(id, file, 0, object, Lifetime::OneShot);
    };
    const auto retained = [&](std::size_t expected, std::size_t bytes) {
        const auto stats = service.InspectOneShots();
        return stats.count == expected && stats.bytes == bytes && stats.posted - stats.reaped == expected;
    };
    const auto once = service.CreateChannel(true);
    Check(!playOnce(0,"a.wav") && !playOnce(once,"../file.wav") && !playOnce(once,"C:/file.wav") &&
        !playOnce(once,"event:test") && !playOnce(once,"$pool.wav") && !playOnce(once,"/a.wav") &&
        !playOnce(once,std::string("a\0.wav",6)), "one-shot requires a channel and a literal Data file");
    Check(playOnce(once,"one.wav") && service.WaitIdleForTest() && retained(1,16), "temporary post retained");
    const auto initial = Last();
    const auto firstCookie = cookies.back();
    RejectNext();
    Check(playOnce(once,"bad.wav") && service.WaitIdleForTest() &&
        playOnce(once,"missing.wav") && service.WaitIdleForTest() && !Stopped(initial) && retained(1,16),
        "failed Wwise post or failed decode keeps the old voice without retaining a new buffer");
    Check(playOnce(once,"one.wav") && service.WaitIdleForTest() && Stopped(initial) && retained(2,32),
        "replacement retains both buffers until Wwise ends the old voice");
    const auto replacement = Last();
    const auto secondCookie = cookies.back();
    End(firstCookie);
    Check(retained(2,32), "Wwise callback only signals completion");
    service.TickRoleEmitters();
    Check(retained(1,16) && service.CloseChannel(once) && Stopped(replacement), "old end cannot clear new playing ID");
    service.TickRoleEmitters();
    Check(retained(1,16), "close is not a release fence");
    End(secondCookie);
    service.TickRoleEmitters();
    const auto reused = service.CreateChannel();
    Check(retained(0,0) && playOnce(reused,"reuse.wav") && service.WaitIdleForTest(), "slot reused after end");
    auto currentCookie = cookies.back();
    End(firstCookie);
    OSF::Audio::OneShotMedia::EndOfEvent(8, &currentCookie);
    OSF::Audio::OneShotMedia::EndOfEvent(1, nullptr);
    service.TickRoleEmitters();
    Check(retained(1,16), "stale or unrelated callbacks cannot release a reused slot");
    const auto natural = Last();
    End(currentCookie);
    service.TickRoleEmitters();
    Check(retained(0,0) && service.CloseChannel(reused) && !Stopped(natural), "natural end clears the matching voice");

    for (int mode = 0; mode != 3; ++mode) {
        const auto owner = service.CreateChannel();
        const auto object = service.PrepareRoleEmitter(nullptr);
        Check(playOnce(owner,"playing.wav",object) && service.WaitIdleForTest(), "one-shot actor voice started");
        const auto active = Last();
        before = Posts();
        Arm();
        Check(playOnce(owner,"decoding.wav",object), "second temporary job admitted");
        Await();
        if (mode == 0) service.CloseChannel(owner);
        if (mode == 1) { retiredEmitters.push_back(object); service.TickRoleEmitters(); }
        if (mode == 2) service.StopAll();
        Release();
        Check(service.WaitIdleForTest() && Posts() == before && Stopped(active) && retained(1,16),
            "close, unload and world reset reject an in-flight post and retain the stopped media");
        End(cookies.back());
        service.TickRoleEmitters();
        Check(retained(0,0), "delayed end after teardown releases temporary media");
        service.StopAll();
    }
    const auto capped = service.CreateChannel();
    for (int i = 0; i < 2; ++i) Check(playOnce(capped,"large.wav") && service.WaitIdleForTest(), "large clip submitted");
    const auto full = Last();
    Check(playOnce(capped,"excess.wav") && service.WaitIdleForTest() && Last() == full && !Stopped(full) &&
        retained(2,OSF::Audio::OneShotMedia::kMaxBytes), "byte cap refuses a replacement without releasing live memory");
    End(cookies[cookies.size()-2]); End(cookies.back());
    service.TickRoleEmitters();
    constexpr auto limit = OSF::Audio::OneShotMedia::kSlots;
    const auto base = cookies.size();
    for (std::size_t i = 0; i <= limit; ++i)
        Check(playOnce(capped,"full.wav") && service.WaitIdleForTest(), "worker processed slot limit trial");
    Check(retained(limit,limit*16) && cookies.size() == base + limit, "missing callback bounded by slot count");
    std::thread callbacks([&] {
        for (auto i = base; i < cookies.size(); ++i) End(cookies[i]);
    });
    service.TickRoleEmitters();
    callbacks.join();
    service.TickRoleEmitters();
    Check(retained(0,0), "batch of concurrent callbacks recovers the full pool");
    endDuringPost = true;
    for (int i = 0; i < 512; ++i) {
        Check(playOnce(capped,"line"+std::to_string(i)+".wav") && service.WaitIdleForTest() && retained(1,16),
            "immediate callback survived publication");
        service.TickRoleEmitters();
        Check(retained(0,0), "temporary audio remains bounded over hundreds of plays");
    }
    endDuringPost = false;
    service.StopAll();

    std::vector<std::uint64_t> handles;
    for (std::size_t i = 0; i < 4096; ++i) handles.push_back(service.CreateChannel());
    Check(handles.back() != 0 && service.CreateChannel() == 0, "channel ownership is bounded");
    const auto retired = handles.back(); service.CloseChannel(retired);
    const auto fresh = service.CreateChannel();
    Check(fresh && fresh != retired, "retired IDs are not recycled");
    service.StopAll();
}
