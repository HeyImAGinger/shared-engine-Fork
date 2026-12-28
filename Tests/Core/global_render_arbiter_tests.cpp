#include <iostream>
#include <limits>

#include "Runtime/Core/Rendering/AnimatorPacingPolicy.h"
#include "Runtime/Core/Rendering/GlobalRenderArbiter.h"
#include "Runtime/Core/Rendering/UnityRuntimeTuningPolicy.h"
#include "Runtime/Core/Sessions/SpriteCacheEvictionPolicy.h"

namespace {

using namespace single_window::core::rendering;

int g_failures = 0;

void Expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << "\n";
        ++g_failures;
    }
}

void TestWorldPassesArbitrationAndReplay() {
    GlobalRenderArbiter arbiter;
    Expect(arbiter.VisibleContext() == GlobalRenderArbiter::kNoRenderContext,
           "No visible render context selected by default (no slot-zero convention)");
    Expect(arbiter.AppliedWorldPasses(), "World passes enabled by default");

    // Background context 2 opens a fullscreen view (e.g. world map): must NOT mutate visible context 1.
    const auto p1 = arbiter.SetVisibleContext(1u);
    Expect(!p1.apply_world_passes && p1.world_passes_enabled,
           "Switching to context 1 preserves enabled world passes");

    Expect(!arbiter.RequestWorldPasses(2u, false),
           "Background context 2 cannot disable live URP world passes");
    Expect(arbiter.AppliedWorldPasses(), "Live world passes remain enabled for visible context 1");
    Expect(!arbiter.DesiredWorldPasses(2u), "Context 2 desired world passes recorded as false");

    // Switching focus to context 2 must replay context 2's desired false state.
    const auto p2 = arbiter.SetVisibleContext(2u);
    Expect(p2.apply_world_passes && !p2.world_passes_enabled,
           "Switching to context 2 replays world_passes=false");
    Expect(!arbiter.AppliedWorldPasses(), "Live world passes updated to false for context 2");

    // Visible context 2 closes its fullscreen view: applies immediately.
    Expect(arbiter.RequestWorldPasses(2u, true),
           "Visible context 2 applies world_passes=true immediately");
    Expect(arbiter.AppliedWorldPasses(), "Live world passes updated to true");

    // Switching back to context 1 when both desire true requires no redundant URP mutation.
    const auto p3 = arbiter.SetVisibleContext(1u);
    Expect(!p3.apply_world_passes && p3.world_passes_enabled,
           "No redundant replay when state already matches");

    // Background context 2 disables world passes again, then closes: ResetContext restores default true.
    Expect(!arbiter.RequestWorldPasses(2u, false), "Background context 2 suppressed");
    arbiter.ResetContext(2u);
    Expect(arbiter.DesiredWorldPasses(2u), "ResetContext restores default world_passes=true");
}

void TestPipelineReinitAndVolumeGating() {
    GlobalRenderArbiter arbiter;
    arbiter.SetVisibleContext(1u);

    Expect(arbiter.CanReinitPipeline(1u), "Visible context 1 allowed to reinit render pipeline");
    Expect(!arbiter.CanReinitPipeline(0u), "Background context 0 blocked from reinit render pipeline");
    Expect(!arbiter.CanReinitPipeline(2u), "Background context 2 blocked from reinit render pipeline");
    Expect(!arbiter.CanReinitPipeline(GlobalRenderArbiter::kMaxRenderContexts),
           "Out-of-range context rejected");

    Expect(arbiter.ShouldVolumeBeEnabled(1u), "Visible context 1 post-process volume enabled");
    Expect(!arbiter.ShouldVolumeBeEnabled(0u), "Background context 0 post-process volume disabled");
    Expect(!arbiter.ShouldVolumeBeEnabled(2u), "Background context 2 post-process volume disabled");

    arbiter.SetVisibleContext(2u);
    Expect(!arbiter.ShouldVolumeBeEnabled(1u), "Previously visible context 1 volume now disabled");
    Expect(arbiter.ShouldVolumeBeEnabled(2u), "Newly visible context 2 volume now enabled");

    // Game voluntarily disables post-process volume on context 1: returning to context 1 must keep it disabled.
    arbiter.RecordDesiredPostProcessEnabled(1u, false);
    Expect(!arbiter.DesiredPostProcessEnabled(1u), "Context 1 desired post-process recorded as false");
    arbiter.SetVisibleContext(1u);
    Expect(!arbiter.ShouldVolumeBeEnabled(1u),
           "Visible context 1 stays disabled when game disabled its volume");
    arbiter.RecordDesiredPostProcessEnabled(1u, true);
    Expect(arbiter.ShouldVolumeBeEnabled(1u), "Visible context 1 re-enables once game desires it");
    arbiter.RecordDesiredPostProcessEnabled(2u, false);
    arbiter.ResetContext(2u);
    Expect(arbiter.DesiredPostProcessEnabled(2u),
           "ResetContext restores default post-process desired=true");
}

void TestMapPassOwnership() {
    GlobalRenderArbiter arbiter;
    for (int i = 0; i < 20; ++i) {
        Expect(arbiter.DesiredMapPassActive(0u), "Context 0 map pass active by default");
        Expect(arbiter.DesiredMapPassActive(1u), "Context 1 map pass active by default");
        Expect(arbiter.DesiredMapPassActive(2u), "Context 2 map pass active by default");

        arbiter.SetMapPassSuspended(1u, true);
        Expect(arbiter.IsMapPassSuspended(1u) && !arbiter.DesiredMapPassActive(1u),
               "Context 1 logical suspension recorded");
        Expect(!arbiter.IsMapPassSuspended(2u) && arbiter.DesiredMapPassActive(2u),
               "Other context remains active independent of context 1");

        // Changing visible context must never overwrite logical map-pass suspension.
        arbiter.SetVisibleContext(2u);
        Expect(!arbiter.DesiredMapPassActive(1u), "Focus switch preserves context 1 suspension");
        Expect(arbiter.DesiredMapPassActive(2u), "Focus switch preserves context 2 active state");

        arbiter.SetMapPassSuspended(2u, true);
        arbiter.SetMapPassSuspended(1u, false);
        Expect(arbiter.DesiredMapPassActive(1u), "Context 1 resumes independently");
        Expect(!arbiter.DesiredMapPassActive(2u), "Context 2 retains its own suspension");

        arbiter.ResetContext(2u);
        Expect(!arbiter.IsMapPassSuspended(2u) && arbiter.DesiredMapPassActive(2u),
               "Reopened context has no stale suspension");
    }

    arbiter.SetMapPassSuspended(GlobalRenderArbiter::kMaxRenderContexts, true);
    Expect(!arbiter.IsMapPassSuspended(GlobalRenderArbiter::kMaxRenderContexts),
           "Reject invalid context");
    Expect(arbiter.DesiredMapPassActive(GlobalRenderArbiter::kMaxRenderContexts),
           "Invalid context defaults active");

    arbiter.SetMapPassSuspended(2u, true);
    arbiter.SetVisibleContext(2u);
    Expect(arbiter.RequestWorldPasses(2u, false), "Visible context may suspend world passes");
    arbiter.ResetContext(2u);
    Expect(arbiter.VisibleContext() == GlobalRenderArbiter::kNoRenderContext &&
               !arbiter.AppliedWorldPasses(),
           "Retirement clears visible context to sentinel and preserves actual pipeline state");
    Expect(arbiter.SetVisibleContext(1u).apply_world_passes,
           "Next owner reconciles actual state");

    arbiter.SetMapPassSuspended(1u, true);
    arbiter.ResetAll();
    Expect(arbiter.VisibleContext() == GlobalRenderArbiter::kNoRenderContext,
           "ResetAll clears visible context to sentinel");
    Expect(!arbiter.IsMapPassSuspended(1u) && arbiter.DesiredMapPassActive(1u),
           "ResetAll clears suspended passes");
}

void TestMapEnvironmentArbitration() {
    GlobalRenderArbiter arbiter;
    arbiter.SetVisibleContext(1u);

    // Background context 2 loading a map before visible context 1 has loaded any map must not request restore.
    const auto early_hidden = arbiter.RecordMapEnvironmentApplied(2u);
    Expect(!early_hidden.restore_visible, "No restore when visible context has no map environment yet");
    Expect(arbiter.HasMapEnvironment(2u) && !arbiter.HasMapEnvironment(1u),
           "Readiness tracked per context");
    Expect(arbiter.AppliedMapEnvironmentContext() == 2u, "Live environment currently owned by context 2");

    // Visible context 1 loads its map: takes live ownership with no extra replay.
    Expect(arbiter.ShouldForwardMapEnvironmentWrite(1u), "Visible context forwards map shader writes");
    Expect(!arbiter.ShouldForwardMapEnvironmentWrite(2u), "Background context suppresses map shader writes");
    const auto vis_load = arbiter.RecordMapEnvironmentApplied(1u, true);
    Expect(!vis_load.restore_visible, "Visible context load needs no restore");
    Expect(arbiter.AppliedMapEnvironmentContext() == 1u, "Visible context 1 owns live map environment");

    // Background context 2 captures its shader snapshot while suppressing live GPU writes:
    // visible context 1 keeps live ownership with zero restore needed.
    const auto hidden_suppressed = arbiter.RecordMapEnvironmentApplied(2u, false);
    Expect(!hidden_suppressed.restore_visible, "Suppressed background load needs no restore");
    Expect(arbiter.HasMapEnvironment(2u), "Background context snapshot recorded as ready");
    Expect(arbiter.AppliedMapEnvironmentContext() == 1u, "Visible context 1 keeps live GPU ownership");

    // Switching tabs to context 2 must replay context 2's snapshot once; staying on context 2 is a no-op.
    const auto to_2 = arbiter.SetVisibleContext(2u);
    Expect(to_2.apply_map_environment, "Tab switch to context 2 replays context 2 map environment");
    Expect(arbiter.AppliedMapEnvironmentContext() == 2u,
           "Context 2 owns live map environment after switch");
    const auto stay_2 = arbiter.SetVisibleContext(2u);
    Expect(!stay_2.apply_map_environment,
           "No redundant replay when context 2 already owns environment");

    // Legacy direct-overwrite path still triggers immediate restore when applied_to_live_gpu=true.
    arbiter.SetVisibleContext(1u);
    const auto hidden_overwrite = arbiter.RecordMapEnvironmentApplied(2u, true);
    Expect(hidden_overwrite.restore_visible && hidden_overwrite.target_context == 1u,
           "Direct background overwrite requests restore of visible context 1");
    Expect(arbiter.AppliedMapEnvironmentContext() == 1u, "Live ownership returns to visible context 1");

    // Failed replay invalidation forces the next switch to retry.
    arbiter.InvalidateAppliedMapEnvironment();
    Expect(arbiter.AppliedMapEnvironmentContext() == GlobalRenderArbiter::kNoRenderContext,
           "Invalidation clears applied owner");
    const auto retry_2 = arbiter.SetVisibleContext(2u);
    Expect(retry_2.apply_map_environment, "Switch after invalidation retries environment replay");

    // 20 session open/close cycles leave no stale map environment state.
    for (int i = 0; i < 20; ++i) {
        arbiter.SetVisibleContext(1u);
        const auto over = arbiter.RecordMapEnvironmentApplied(2u);
        Expect(over.restore_visible && over.target_context == 1u,
               "Cycle background transition restores context 1");
        arbiter.ResetContext(2u);
        Expect(!arbiter.HasMapEnvironment(2u), "ResetContext clears closed context map environment");
        const auto back_to_2 = arbiter.SetVisibleContext(2u);
        Expect(!back_to_2.apply_map_environment,
               "Closed/reopened context has no stale environment to replay");
    }
}

void TestTargetFrameRateArbitration() {
    GlobalRenderArbiter arbiter{};
    arbiter.SetVisibleContext(1u);

    // Visible session applies user FPS preference (144 FPS).
    const auto user_144 = arbiter.RequestTargetFrameRate(1u, 144, false);
    Expect(user_144.should_apply && user_144.value == 144, "Visible session sets user 144 FPS");
    Expect(arbiter.DesiredTargetFrameRate() == 144, "Desired FPS recorded as 144");

    // Hidden session loading its options (e.g. 60 FPS) must NOT override foreground 144 FPS.
    const auto hidden_opt = arbiter.RequestTargetFrameRate(2u, 60, false);
    Expect(!hidden_opt.should_apply, "Hidden session cannot override foreground FPS");
    Expect(arbiter.DesiredTargetFrameRate() == 144, "Desired FPS remains 144");

    // Accountless neutral shell cannot override player FPS.
    const auto neutral_opt = arbiter.RequestTargetFrameRate(0u, 30, false, true);
    Expect(!neutral_opt.should_apply, "Neutral shell cannot override player FPS");

    // Hidden session enters PreLoadMap and lowers global FPS to 30 via inlined icall:
    //    visible session is NOT loading -> ReconcileTargetFrameRate restores 144 immediately!
    arbiter.SetMapLoadActive(2u, true);
    const auto fix_bg = arbiter.ReconcileTargetFrameRate(30);
    Expect(fix_bg.has_value() && *fix_bg == 144,
           "Background map load dropping FPS to 30 is immediately restored to 144");
    arbiter.SetMapLoadActive(2u, false);

    // Overlapping PreLoadMap on visible (1) and hidden (2):
    //    Session 1 lowers FPS to 30; session 2 saves 30; session 1 finishes and restores 144;
    //    session 2 finishes and its finally tries to restore stale 30 -> MUST restore 144!
    arbiter.SetMapLoadActive(1u, true);
    arbiter.SetMapLoadActive(2u, true);
    // While visible session 1 is actively loading, reconcile tolerates transient 30.
    Expect(!arbiter.ReconcileTargetFrameRate(30).has_value(),
           "Visible map load may transiently throttle while active");
    arbiter.SetMapLoadActive(1u, false);
    const auto fin_1 = arbiter.RequestTargetFrameRate(1u, 144, true);
    Expect(fin_1.should_apply && fin_1.value == 144, "Session 1 finally restores 144");
    arbiter.SetMapLoadActive(2u, false);
    const auto fin_2 = arbiter.RequestTargetFrameRate(2u, 30, true);
    Expect(fin_2.should_apply && fin_2.value == 144,
           "Session 2 overlapping finally trying to restore stale 30 is clamped back to 144");
    Expect(arbiter.DesiredTargetFrameRate() == 144, "User FPS stayed 144 throughout overlap");

    // User changes FPS in options from 144 -> 60 -> -1 (unlimited): accepted cleanly.
    const auto user_60 = arbiter.RequestTargetFrameRate(1u, 60, false);
    Expect(user_60.should_apply && user_60.value == 60, "User change to 60 FPS applied");
    Expect(arbiter.DesiredTargetFrameRate() == 60, "Desired FPS updated to 60");
    const auto user_unlim = arbiter.RequestTargetFrameRate(1u, -1, false);
    Expect(user_unlim.should_apply && user_unlim.value == -1, "User change to unlimited (-1) applied");
    Expect(arbiter.DesiredTargetFrameRate() == -1, "Desired FPS updated to -1");

    // Neutral shell writing 30 FPS before any player session is visible must NOT latch 30 FPS,
    //    and authoritative user FPS from DofusOptionsContainer.fps blocks transient 25/30 FPS
    //    transition closures even when called outside PreLoadMap (inside_map_load == false).
    arbiter.ResetAll();
    const auto neutral_boot_30 = arbiter.RequestTargetFrameRate(0u, 30, false, true);
    Expect(neutral_boot_30.should_apply && neutral_boot_30.value == 30,
           "Neutral shell pre-account write forwards without latching");
    Expect(!arbiter.DesiredTargetFrameRate().has_value(),
           "Neutral shell must never latch desired FPS");
    Expect(!arbiter.ReconcileTargetFrameRate(30).has_value() &&
               !arbiter.DesiredTargetFrameRate().has_value(),
           "Passive reconcile before visible player session must not latch 30 FPS");

    arbiter.SetVisibleContext(1u);
    arbiter.SetAuthoritativeTargetFrameRate(60);
    Expect(arbiter.IsTargetFrameRateAuthoritative() && arbiter.DesiredTargetFrameRate() == 60,
           "Authoritative FPS option sets desired 60 FPS");

    // Transient 30 FPS / 25 FPS map-transition closures running outside PreLoadMap on visible slot
    // must be clamped back to authoritative 60 FPS instead of overwriting user preference!
    const auto trans_30 = arbiter.RequestTargetFrameRate(1u, 30, false, false);
    Expect(trans_30.should_apply && trans_30.value == 60,
           "Transient 30 FPS outside PreLoadMap clamped to authoritative 60 FPS");
    Expect(arbiter.DesiredTargetFrameRate() == 60, "Authoritative 60 FPS preserved");

    const auto trans_25 = arbiter.RequestTargetFrameRate(1u, 25, false, false);
    Expect(trans_25.should_apply && trans_25.value == 60,
           "Transient 25 FPS outside PreLoadMap clamped to authoritative 60 FPS");

    // Hidden slot transition closure suppressed completely.
    const auto hidden_30 = arbiter.RequestTargetFrameRate(2u, 30, false, false);
    Expect(!hidden_30.should_apply, "Hidden slot transition FPS write suppressed");

    // User explicitly choosing 30 FPS in Options updates authoritative preference cleanly.
    arbiter.SetAuthoritativeTargetFrameRate(30);
    Expect(arbiter.DesiredTargetFrameRate() == 30, "Explicit user 30 FPS option honored");
    const auto explicit_30 = arbiter.RequestTargetFrameRate(1u, 30, false, false);
    Expect(explicit_30.should_apply && explicit_30.value == 30, "Explicit user 30 FPS applied");

    // Minimized OS window caps live FPS to kMinimizedWindowFpsCap (20) without altering
    //    desired_target_frame_rate_, and restores user FPS immediately when un-minimized.
    arbiter.SetAuthoritativeTargetFrameRate(144);
    arbiter.SetWindowMinimized(true);
    Expect(arbiter.IsWindowMinimized(), "Minimized state tracked");
    const auto min_reconcile = arbiter.ReconcileTargetFrameRate(144);
    Expect(min_reconcile.has_value() && *min_reconcile == GlobalRenderArbiter::kMinimizedWindowFpsCap,
           "Minimized window caps live 144 FPS to 20 FPS");
    Expect(!arbiter.ReconcileTargetFrameRate(GlobalRenderArbiter::kMinimizedWindowFpsCap).has_value(),
           "Already at minimized cap needs no redundant write");
    Expect(arbiter.DesiredTargetFrameRate() == 144, "Minimizing never overwrites desired 144 FPS");

    // Unlimited (-1) also caps to 20 FPS while minimized, and restores to -1 when restored.
    arbiter.SetAuthoritativeTargetFrameRate(-1);
    const auto min_unlim = arbiter.ReconcileTargetFrameRate(-1);
    Expect(min_unlim.has_value() && *min_unlim == GlobalRenderArbiter::kMinimizedWindowFpsCap,
           "Minimized window caps unlimited (-1) FPS to 20 FPS");
    arbiter.SetWindowMinimized(false);
    const auto restore_unlim = arbiter.ReconcileTargetFrameRate(GlobalRenderArbiter::kMinimizedWindowFpsCap);
    Expect(restore_unlim.has_value() && *restore_unlim == -1,
           "Un-minimizing restores authoritative unlimited (-1) FPS immediately");

    // User cap lower than 20 FPS (e.g. 15 FPS) stays at 15 FPS while minimized.
    arbiter.SetAuthoritativeTargetFrameRate(15);
    arbiter.SetWindowMinimized(true);
    Expect(arbiter.EffectiveTargetFrameRate(15) == 15,
           "Minimized cap never raises a lower user FPS limit");
    arbiter.SetWindowMinimized(false);
}

void TestUnityRuntimeTuningAndUnloadScheduler() {
    Expect(kAsyncUploadTimeSliceMs == 1 && kLoadingBudgetMaintainIntervalNs == 1'000'000'000ull,
           "Async uploads retain their 1 ms time slice and one-second refresh interval");

    // Asset unload scheduler: periodic 10 min, deferred while busy, close cleanup + working-set trim.
    AssetUnloadScheduler sched{};
    std::uint64_t t = 1'000'000'000ull;
    Expect(sched.Poll(t, false) == AssetUnloadScheduleAction::None, "Initial poll arms periodic timer");
    Expect(sched.Poll(t + kPeriodicAssetUnloadIntervalNs - 1u, false) == AssetUnloadScheduleAction::None,
           "No unload before 10 min interval");
    // Busy loading defers periodic unload by 15 s.
    Expect(sched.Poll(t + kPeriodicAssetUnloadIntervalNs, true) == AssetUnloadScheduleAction::None,
           "Busy loading defers periodic unload");
    Expect(sched.Poll(t + kPeriodicAssetUnloadIntervalNs + kPeriodicAssetUnloadDeferNs - 1u, false) ==
               AssetUnloadScheduleAction::None,
           "Periodic unload stays deferred until 15 s grace elapses");
    Expect(sched.Poll(t + kPeriodicAssetUnloadIntervalNs + kPeriodicAssetUnloadDeferNs, false) ==
               AssetUnloadScheduleAction::RunPeriodicUnload,
           "Periodic unload triggers once idle after defer grace");

    // Close cleanup triggers after 3 s delay, followed by working-set trim 2.5 s later.
    const std::uint64_t t_close = t + 2 * kPeriodicAssetUnloadIntervalNs;
    sched.ScheduleCloseCleanup(t_close);
    Expect(sched.HasPendingCloseCleanup(), "Close cleanup pending");
    Expect(sched.Poll(t_close + kCloseAssetCleanupDelayNs - 1u, false) == AssetUnloadScheduleAction::None,
           "Close cleanup waits 3 s for scene unload");
    Expect(sched.Poll(t_close + kCloseAssetCleanupDelayNs, true) == AssetUnloadScheduleAction::RunCloseUnload,
           "Close cleanup runs after 3 s delay");
    Expect(sched.Poll(t_close + kCloseAssetCleanupDelayNs + kCloseMemoryTrimDelayNs - 1u, false) ==
               AssetUnloadScheduleAction::None,
           "Working-set trim waits 2.5 s after close unload");
    Expect(sched.Poll(t_close + kCloseAssetCleanupDelayNs + kCloseMemoryTrimDelayNs, false) ==
               AssetUnloadScheduleAction::RunCloseWorkingSetTrim,
           "Working-set trim fires 2.5 s after close unload");
    Expect(!sched.HasPendingCloseCleanup(), "Close cleanup sequence complete");
}

void TestMapLoadMaintenance() {
    constexpr std::uint64_t sec = 1'000'000'000ull;
    using Unload = AssetUnloadScheduleAction;
    RuntimeMaintenancePolicy startup;
    Expect(startup.Poll(sec, 1, false).budget == BudgetAction::None,
           "A load on the first frame keeps the client budget");
    Expect(startup.Poll(sec + 1, 0, false).budget == BudgetAction::None,
           "A first-frame load also requires a full idle interval");
    Expect(startup.Poll(2 * sec, 0, false).budget == BudgetAction::ApplyIdle,
           "Idle throttle resumes at the interval boundary");

    RuntimeMaintenancePolicy policy;
    policy.Poll(sec, 0, false);
    for (std::uint64_t cycle = 0; cycle < 20; ++cycle) {
        const auto t = (2 + 610 * cycle) * sec;
        const auto idle = policy.Poll(t, 0, false);
        Expect(idle.budget == BudgetAction::ApplyIdle, "Idle settings are refreshed");
        const auto capped = policy.ResolveBudget(idle.budget, {6, 2});
        Expect(capped.upload_ms == 1 && capped.priority == 1, "Both settings are capped");
        const auto loading = policy.Poll(t + sec, 2, false);
        const auto released = policy.ResolveBudget(loading.budget, {1, 4});
        Expect(loading.budget == BudgetAction::Restore && released.upload_ms == 6 &&
               !released.priority, "Release only the values still owned by this host");
        policy.ScheduleCloseCleanup(t + 2 * sec);
        const auto hidden = policy.Poll(t + 600 * sec, 1, false);
        Expect(hidden.budget == BudgetAction::None && hidden.unload == Unload::None &&
               hidden.purge == AssetPurge::None, "A hidden load defers all shared cleanup");
        const auto close = policy.Poll(t + 600 * sec + 1, 0, false);
        Expect(close.budget == BudgetAction::None && close.unload == Unload::RunCloseUnload &&
               close.purge == AssetPurge::Immediate, "One close sweep serves both deadlines");
        Expect(close.SweepSprites(0) && !hidden.SweepSprites(2),
               "The last close still sweeps sprites, pending maps do not");
        const auto repeated = policy.Poll(t + 600 * sec + 2, 0, false);
        Expect(repeated.purge == AssetPurge::None && repeated.unload == Unload::None,
               "The elapsed periodic deadline does not issue another sweep");
        Expect(policy.Poll(t + 604 * sec, 1, false).unload == Unload::None,
               "A new load also holds a due trim");
        Expect(policy.Poll(t + 605 * sec, 0, false).unload == Unload::RunCloseWorkingSetTrim,
               "Post-close trim runs once after loading");
    }

    RuntimeMaintenancePolicy periodic;
    periodic.Poll(sec, 0, false);
    periodic.Poll(2 * sec, 0, false);
    const auto assets = periodic.Poll(61 * sec, 0, false);
    Expect(!assets.SweepSprites(0) && assets.SweepSprites(1), "Routine sweeps require a live account");
    Expect(periodic.Poll(602 * sec, 1, false).unload == Unload::None,
           "Active maps defer the periodic unload");
    Expect(periodic.Poll(603 * sec, 0, true).unload == Unload::None,
           "Booting still defers a periodic unload after a map completes");
    Expect(periodic.Poll(617 * sec, 0, false).unload == Unload::None,
           "A startup deferral retains its full grace interval");
    Expect(periodic.Poll(618 * sec, 0, false).unload == Unload::RunPeriodicUnload,
           "The deferred unload resumes after the startup grace period");

    RuntimeMaintenancePolicy partial;
    RuntimeMaintenancePolicy booting;
    booting.Poll(sec, 0, false);
    booting.ScheduleCloseCleanup(2 * sec);
    const auto busy = booting.Poll(62 * sec, 0, true);
    Expect(busy.unload == Unload::None && busy.purge == AssetPurge::None,
           "A pending session startup must protect assets from another slot's close and sweep");
    Expect(booting.Poll(63 * sec, 0, false).unload == Unload::RunCloseUnload,
           "The deferred close must still execute once startup finishes");
    RuntimeMaintenancePolicy shared;
    shared.Poll(sec, 0, false);
    int probes = 0;
    auto active = [&] { ++probes; return false; };
    for (std::uint64_t cycle = 0; cycle < 20; ++cycle) {
        const auto t = (2 + 610 * cycle) * sec;
        shared.ScheduleCloseCleanup(t);
        const auto blocked = shared.Poll(t + 600 * sec, 0, false, active);
        Expect(blocked.purge == AssetPurge::None && blocked.unload == Unload::None,
               "An outstanding provider blocks cleanup even between map loads");
        shared.Poll(t + 600 * sec + 1, 0, false, active);
        Expect(probes == static_cast<int>(cycle + 1), "Avoid per-frame cache walks while blocked");
        Expect(shared.Poll(t + 601 * sec, 0, false).unload == Unload::RunCloseUnload,
               "Close request survives resource contention");
        Expect(shared.Poll(t + 604 * sec, 0, false, [] { return false; }).unload == Unload::None,
               "A pending unload prevents a trim");
        Expect(shared.Poll(t + 605 * sec, 0, false).unload == Unload::RunCloseWorkingSetTrim,
               "Trim follows completion exactly once");
    }
    const auto writes = partial.ResolveBudget(BudgetAction::ApplyIdle, {std::nullopt, 0});
    Expect(!writes.upload_ms && writes.priority == 1, "Missing bindings remain untouched");
    const auto restore = partial.ResolveBudget(BudgetAction::Restore, {std::nullopt, 1});
    Expect(!restore.upload_ms && restore.priority == 0, "Zero is a valid saved priority");
    Expect(!partial.ResolveBudget(BudgetAction::Restore, {1, 1}).priority,
           "A restored setting cannot be replayed into another session");

    // Continuous background provider traffic must not starve sprite/animation sweeps forever,
    // while still keeping Resources.UnloadUnusedAssets deferred. Active unloads or an
    // unavailable probe (Blocked) must NEVER be bypassed by the anti-starvation cap.
    Expect(kPinnedAsyncUploadBufferSizeMb == 64, "Pinned async upload ring buffer stays bounded at 64 MiB");
    RuntimeMaintenancePolicy starved;
    starved.Poll(sec, 0, false);
    auto busy_providers = [] { return ResourceIdleState::BusyProviders; };
    auto hard_blocked = [] { return ResourceIdleState::Blocked; };
    const auto first_defer = starved.Poll(61 * sec, 0, false, busy_providers);
    Expect(first_defer.purge == AssetPurge::None && first_defer.unload == Unload::None,
           "Initial busy provider defers scheduled purge");
    const auto before_cap = starved.Poll(61 * sec + kMaxPurgeResourceDeferralNs - sec, 0, false, busy_providers);
    Expect(before_cap.purge == AssetPurge::None && before_cap.unload == Unload::None,
           "Purge remains deferred before anti-starvation cap");
    const auto at_cap = starved.Poll(61 * sec + kMaxPurgeResourceDeferralNs, 0, false, busy_providers);
    Expect(at_cap.purge == AssetPurge::Scheduled && at_cap.unload == Unload::None,
           "Anti-starvation cap allows scheduled purge without triggering UnloadUnusedAssets");

    RuntimeMaintenancePolicy blocked_policy;
    blocked_policy.Poll(sec, 0, false);
    Expect(blocked_policy.Poll(61 * sec, 0, false, hard_blocked).purge == AssetPurge::None,
           "Blocked state defers scheduled purge");
    Expect(blocked_policy.Poll(61 * sec + kMaxPurgeResourceDeferralNs * 2u, 0, false, hard_blocked).purge ==
               AssetPurge::None,
           "Blocked state (unloading or unavailable probe) never triggers forced purge");
    // Transitioning from BusyProviders to Blocked resets the anti-starvation timer.
    RuntimeMaintenancePolicy reset_on_block;
    reset_on_block.Poll(sec, 0, false);
    Expect(reset_on_block.Poll(61 * sec, 0, false, busy_providers).purge == AssetPurge::None,
           "Start busy-provider deferral window");
    Expect(reset_on_block.Poll(61 * sec + kMaxPurgeResourceDeferralNs - sec, 0, false, hard_blocked).purge ==
               AssetPurge::None,
           "Entering Blocked resets anti-starvation window");
    Expect(reset_on_block.Poll(61 * sec + kMaxPurgeResourceDeferralNs, 0, false, busy_providers).purge ==
               AssetPurge::None,
           "Resuming BusyProviders after Blocked requires a fresh deferral window");
}

void TestAnimatorPacingAndWorkerScaling() {
    // Hidden tab looping decorative animator is held right below step threshold.
    Animator2DPacingInput hidden{};
    hidden.now = 10.0f;
    hidden.last_frame_time = 9.90f;
    hidden.frame_rate = 25;
    hidden.frame_count = 12;
    hidden.session_rendered = false;
    hidden.looping = true;
    hidden.initialized = true;
    hidden.active = true;
    const auto d_hidden = ComputeAnimator2DPacing(hidden);
    Expect(d_hidden.action == Animator2DPacingAction::HoldUnrendered,
           "Hidden tab looping animator held right below step threshold");
    Expect((hidden.now - d_hidden.adjusted_last_frame_time) < (1.0f / 25.0f),
           "Adjusted last_frame_time keeps elapsed strictly below frame duration");

    // Non-looping combat/spell/movement animation on hidden tab MUST NOT be held.
    hidden.looping = false;
    Expect(ComputeAnimator2DPacing(hidden).action == Animator2DPacingAction::None,
           "Non-looping animation on hidden tab continues advancing normally");

    // Visible tab after a frame spike clamps to pre-buffered Pending next frame.
    Animator2DPacingInput vis{};
    vis.now = 20.0f;
    vis.last_frame_time = 19.80f;  // 5 frames elapsed at 25 FPS
    vis.frame_rate = 25;
    vis.frame_count = 10;
    vis.current_frame = 3;
    vis.stored_frame_index = 4;
    vis.buffer_state = Animator2DBufferState::Pending;
    vis.session_rendered = true;
    vis.looping = true;
    vis.initialized = true;
    vis.active = true;
    const auto d_vis = ComputeAnimator2DPacing(vis);
    Expect(d_vis.action == Animator2DPacingAction::ClampToBufferedStep,
           "Visible tab spike clamps step to already-buffered Pending frame");
    Expect(static_cast<int>((vis.now - d_vis.adjusted_last_frame_time) * 25.0f) == 1,
           "Clamped visible delta equals exactly 1 frame");
    vis.current_frame = vis.frame_count + 3;
    Expect(ComputeAnimator2DPacing(vis).action == Animator2DPacingAction::None,
           "Out-of-range frame must not alias a valid buffered frame");
    vis.current_frame = -2;
    vis.stored_frame_index = 0;
    Expect(ComputeAnimator2DPacing(vis).action == Animator2DPacingAction::None,
           "Only the initial frame sentinel may precede frame zero");
    vis.current_frame = vis.frame_count - 1;
    Expect(ComputeAnimator2DPacing(vis).action == Animator2DPacingAction::ClampToBufferedStep,
           "Valid last frame wraps to zero");

    // Elastic worker scaling stays bounded and monotonic.
    Expect(ComputeExtraAnimatorWorkers(2u) == 0u, "2-core CPU spawns 0 extra workers");
    Expect(ComputeExtraAnimatorWorkers(4u) == 1u, "4-core CPU spawns 1 extra worker");
    Expect(ComputeExtraAnimatorWorkers(16u) == kMaxExtraAnimatorWorkers,
           "16-core CPU caps at kMaxExtraAnimatorWorkers");
    Expect(ComputeActiveExtraAnimatorWorkers(10, 4u) == 0u, "Low queue wakes 0 extra workers");
    Expect(ComputeActiveExtraAnimatorWorkers(20, 4u) == 1u, "Queue >= 16 wakes 1 extra worker");
    Expect(ComputeActiveExtraAnimatorWorkers(100, 4u) == 3u, "Queue >= 96 wakes 3 extra workers");
    Expect(ComputeActiveExtraAnimatorWorkers(1000, 100u) == kMaxOverrideAnimatorWorkers,
           "Worker demand cannot exceed the supported override");
}

void TestSpriteCacheEvictionPolicy() {
    using namespace single_window::core::sessions;
    Expect(ComputeSpriteCacheWarmFloor(1u) == 64u, "1 session warm floor = 64");
    Expect(ComputeSpriteCacheWarmFloor(2u) == 128u, "2 sessions warm floor = 128");
    Expect(ComputeSpriteCacheWarmFloor(5u) == 192u, "5 sessions warm floor capped at 192");
    Expect(ComputeSpriteCacheWarmFloor(std::numeric_limits<std::size_t>::max() / 2 + 1u) ==
           kSpriteWarmFloorMax, "Large session counts cannot wrap the warm floor");

    UnusedSpriteTracker tracker{};
    std::vector<std::uintptr_t> evict;
    const std::vector<std::uintptr_t> unused = {101u, 102u, 103u, 104u};

    // First observation at t=1000: records timestamps, evicts nothing before 5-min grace.
    tracker.ObserveAndSelectExpired(unused, 200u, 192u, 1000u, kSpriteGraceMs, 64u, evict);
    Expect(evict.empty() && tracker.TrackedCount() == 4u, "Sprites not evicted before grace period");

    // Sprite 102 becomes referenced again at t=150000 -> dropped from tracker.
    tracker.ObserveAndSelectExpired({101u, 103u, 104u}, 200u, 192u, 150000u, kSpriteGraceMs, 64u, evict);
    Expect(evict.empty() && tracker.TrackedCount() == 3u, "Re-referenced sprite removed from tracker");

    // At t=1000 + grace: 101, 103, 104 expire, bounded by total - warm_floor (200 - 198 = 2).
    tracker.ObserveAndSelectExpired({101u, 103u, 104u}, 200u, 198u, 1000u + kSpriteGraceMs,
                                    kSpriteGraceMs, 64u, evict);
    Expect(evict.size() == 2u, "Eviction respects warm floor cap");

    for (unsigned cycle = 0; cycle < 20; ++cycle) {
        tracker.Reset();
        tracker.ObserveAndSelectExpired({11u, 22u}, 200u, 128u, 1u, kSpriteGraceMs, 64u, evict);
        tracker.ObserveAndSelectExpired({22u}, 200u, 128u, 10u, kSpriteGraceMs, 0u, evict);
        Expect(evict.empty() && tracker.TrackedCount() == 1u,
               "A paused eviction budget still observes renewed references");
        tracker.ObserveAndSelectExpired({}, 200u, 128u, 20u, kSpriteGraceMs, 64u, evict);
        Expect(tracker.TrackedCount() == 0u, "An empty unused set resets every pending grace period");
        tracker.ObserveAndSelectExpired({0u, 11u, 22u, 22u}, 200u, 128u, kSpriteGraceMs + 1u,
                                        kSpriteGraceMs, 64u, evict);
        Expect(evict.empty() && tracker.TrackedCount() == 2u,
               "Reused identities need a fresh grace period and null entries remain untracked");
        tracker.ObserveAndSelectExpired({11u, 22u}, 200u, 128u, 2u * kSpriteGraceMs + 1u,
                                        kSpriteGraceMs, 64u, evict);
        Expect(evict.size() == 2u && tracker.TrackedCount() == 0u,
               "Continuously unused sprites expire once");
    }
}

}  // namespace

int main() {
    TestWorldPassesArbitrationAndReplay();
    TestPipelineReinitAndVolumeGating();
    TestMapPassOwnership();
    TestMapEnvironmentArbitration();
    TestTargetFrameRateArbitration();
    TestUnityRuntimeTuningAndUnloadScheduler();
    TestMapLoadMaintenance();
    TestAnimatorPacingAndWorkerScaling();
    TestSpriteCacheEvictionPolicy();

    if (g_failures > 0) {
        std::cerr << "GlobalRenderArbiter tests FAILED with " << g_failures << " failure(s).\n";
        return 1;
    }
    std::cout << "PASS: GlobalRenderArbiter tests passed (8 suites).\n";
    return 0;
}
