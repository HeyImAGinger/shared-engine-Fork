#include "Experiments/SingleWindowHost/SingleWindowLiveHost.h"

#include <chrono>
#include <iomanip>
#include <locale>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define PSAPI_VERSION 2
#include <windows.h>
#include <psapi.h>
#endif

namespace single_window::experiments::host {
namespace {

constexpr std::uint64_t kSecond = 1'000'000'000ull;
using Action = core::rendering::AssetUnloadScheduleAction;

struct ProcessMemory {
    std::int64_t committed = -1;
    std::int64_t resident = -1;
    std::int64_t private_resident = -1;
    std::int64_t peak_commit = -1;
};

ProcessMemory ReadProcessMemory() noexcept {
    ProcessMemory result;
#ifdef _WIN32
    // Same EX2 layout and EX fallback as the multi-window sampler for older SDKs.
    struct ExtendedCounters {
        PROCESS_MEMORY_COUNTERS_EX base;
        SIZE_T private_working_set;
        ULONG64 shared_commit;
    } memory{};
    auto& base = memory.base;
    auto query = [&](DWORD size) {
        base.cb = size;
        return K32GetProcessMemoryInfo(GetCurrentProcess(),
            reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), size) != 0;
    };
    const bool extended = query(sizeof(memory));
    if (extended || query(sizeof(base))) {
        result.committed = static_cast<std::int64_t>(base.PrivateUsage);
        result.resident = static_cast<std::int64_t>(base.WorkingSetSize);
        result.peak_commit = static_cast<std::int64_t>(base.PeakPagefileUsage);
        if (extended && memory.private_working_set && memory.private_working_set <= base.WorkingSetSize)
            result.private_resident = static_cast<std::int64_t>(memory.private_working_set);
    }
#endif
    return result;
}

double MiB(std::int64_t bytes) noexcept {
    return bytes < 0 ? -1.0 : static_cast<double>(bytes) / 1048576.0;
}

const char* ActionName(Action action) noexcept {
    switch (action) {
    case Action::RunCloseUnload: return "close_unload";
    case Action::RunCloseWorkingSetTrim: return "trim";
    case Action::RunPeriodicUnload: return "periodic_unload";
    default: return "none";
    }
}

}  // namespace

void SingleWindowLiveHost::ConfigureMemoryProfile() {
    memory_profile_ = {};
    if (log_path_.empty()) return;
    bool enabled = false;
#ifdef _WIN32
    wchar_t value[2]{};
    enabled = GetEnvironmentVariableW(L"SINGLE_WINDOW_MEMORY_PROFILE", value, 2) == 1 && value[0] == L'1';
#endif
    std::error_code ec;
    if (!enabled && (client_root_.empty() || !std::filesystem::is_regular_file(
            std::filesystem::symlink_status(client_root_ / "single-window-memory.flag", ec)))) return;
    memory_profile_.path = log_path_.parent_path() / "single-window-memory.log";
    AppendLogLine(memory_profile_.path, "memory_start interval_s=15");
    LogLine("memory_profile=enabled interval_s=15");
}

void SingleWindowLiveHost::RecordMemoryProfile(
    std::uint64_t now_ns, std::size_t live_accounts, std::size_t pending, bool starting,
    Action action, bool succeeded) {
    auto& state = memory_profile_;
    const bool reset = !state.last_sample_ns || now_ns < state.last_sample_ns;
    const bool unloading = perf_.unload_started_ns != 0u;
    if (!reset && action == Action::None && state.unloading == unloading &&
        now_ns - state.last_sample_ns < kSecond) return;

    const auto begin = std::chrono::steady_clock::now();
    std::uint64_t phases = 0;
    bool closing = false;
    for (const auto& slot : slots_) {
        phases = (phases << 4) | static_cast<std::uint64_t>(slot.phase);
        closing |= slot.phase == SlotPhase::Disconnecting || slot.phase == SlotPhase::DisconnectFailed;
    }
    const bool changed = reset || phases != state.phases || state.unloading != unloading;
    state.unloading = unloading;
    if (changed || action != Action::None) {
        // Do not attribute a pre-close low water mark to the next set of sessions.
        state.last_change_ns = now_ns;
        state.phases = phases;
        state.private_low = state.private_high = -1;
        state.heap = {};
    }
    state.last_sample_ns = now_ns;
    const auto process = ReadProcessMemory();
    // Capture bursts before the next regular report, without scanning registries every second.
    const auto delta = !reset && state.last_private >= 0 && process.committed >= 0
        ? process.committed - state.last_private : 0;
    state.last_private = process.committed;
    const bool burst = delta >= 64 * 1024 * 1024 && now_ns - state.last_report_ns >= 5 * kSecond;
    if (process.committed >= 0) {
        if (state.private_low < 0 || process.committed < state.private_low) state.private_low = process.committed;
        if (process.committed > state.private_high) state.private_high = process.committed;
    }
    const auto used = perf_.gc_probe.UsedBytes();
    state.heap.Observe(used);
    if (!changed && !burst && action == Action::None && now_ns - state.last_report_ns < 15 * kSecond) return;
    state.last_report_ns = now_ns;

    const auto heap = perf_.gc_probe.HeapBytes();
    const auto unity = perf_.unity_mem_probe.Sample();
    const auto& ui = perf_.ui_memory_cleanup.Stats();
    const auto& tuning = perf_.runtime_tuning.Stats();
    std::int64_t handles = -1;
#ifdef _WIN32
    DWORD count = 0;
    if (GetProcessHandleCount(GetCurrentProcess(), &count)) handles = count;
#endif
    std::ostringstream line;
    line.imbue(std::locale::classic());
    line << std::fixed << std::setprecision(2)
         << "memory_sample uptime_s=" << (now_ns - perf_.host_start_ts_ns) / kSecond
         << " frame=" << perf_.presentation_frames << " accounts=" << live_accounts
         << " stable_s=" << (now_ns - state.last_change_ns) / kSecond
         << " pending=" << pending << " starting=" << starting << " closing=" << closing
         << " action=" << ActionName(action) << " applied=" << succeeded
         << " burst=" << burst
         << " private_mb=" << MiB(process.committed) << " private_min_mb=" << MiB(state.private_low)
         << " private_max_mb=" << MiB(state.private_high) << " peak_commit_mb=" << MiB(process.peak_commit)
         << " private_ws_mb=" << MiB(process.private_resident) << " rss_mb=" << MiB(process.resident)
         << " handles=" << handles << " gc_heap_mb=" << MiB(heap ? heap : -1)
         << " gc_used_mb=" << MiB(used ? used : -1) << " gc_min_mb=" << MiB(state.heap.minimum_bytes)
         << " gc_samples=" << state.heap.samples << " unity_used_mb=" << MiB(unity.total_used_bytes)
         << " unity_res_mb=" << MiB(unity.total_reserved_bytes) << " gfx_mb=" << MiB(unity.gfx_used_bytes)
         << " tex_mb=" << MiB(unity.texture_bytes) << " tex_cnt=" << unity.texture_count
         << " mesh_mb=" << MiB(unity.mesh_bytes) << " audio_mb=" << MiB(unity.audio_used_bytes)
         << " obj_cnt=" << unity.object_count << " sprites_live=" << ui.last_sprite_cache_count
         << " sprites_released=" << ui.sprite_handles_released << " sprites_blocked=" << ui.sprite_releases_blocked
         << " unloads=" << tuning.periodic_unloads + tuning.close_unloads << " trims=" << tuning.working_set_trims
         << " unloading=" << unloading << " unloads_completed=" << tuning.unloads_completed;
    if (owned_audio_backend_) {
        line << " fmod_tracked=" << owned_audio_backend_->TrackedContinuousEventCount()
             << " fmod_tracks=" << owned_audio_backend_->TrackDescriptorCount()
             << " fmod_instances=" << owned_audio_backend_->SyntheticMusicCount();
    }
    std::size_t hidden = 0;
    for (std::size_t i = 0; i < kMaxSlots; ++i) {
        const auto& view = ViewAt(i);
        hidden += view.hidden_roots.size() + view.hidden_visuals.size() + view.paused_inputs.size();
    }
    line << " hidden_handles=" << hidden;
    if (secondary_bootstrap_) {
        const auto& boot = *secondary_bootstrap_;
        const auto snapshot = boot.InspectRetention();
        line << " minimized=" << boot.IsWindowMinimized()
             << " anim_deferred=" << boot.DeferredAnimatedAssetCount()
             << " skins_pending=" << boot.PendingDeferredSkinsCount()
             << " entities_pending=" << boot.PendingEntityPopulationCount()
             << " retention=" << snapshot.available;
        if (snapshot.available) {
            line << " weak_tracking=" << snapshot.weak_tracking
                 << " delegate_capacity=" << snapshot.delegate_capacity
                 << " unitask_retired=" << snapshot.retired.runners
                 << " delegate_retired=" << snapshot.retired.delegates
                 << " tween_retired=" << snapshot.retired.tweens
                 << " unitask_expired=" << snapshot.expired.runners
                 << " delegate_expired=" << snapshot.expired.delegates
                 << " tween_expired=" << snapshot.expired.tweens;
            std::size_t tasks = 0, delegates = 0, tweens = 0;
            for (std::size_t i = 0; i < kMaxSlots; ++i) {
                const auto& current = snapshot.current[i];
                if (i && !snapshot.generations[i] && !snapshot.static_handles[i]) continue;
                tasks += current.runners;
                delegates += current.delegates;
                tweens += current.tweens;
                line << " slot" << i << "=" << snapshot.generations[i] << "," << current.runners
                     << "," << current.delegates << "," << current.tweens << "," << snapshot.static_handles[i]
                     << "," << boot.InspectPopulation(i).transition_calls;
            }
            line << " unitask_current=" << tasks << " delegate_current=" << delegates << " tween_current=" << tweens;
        }
    }
    line << " probe_us=" << std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - begin).count();
    AppendLogLine(state.path, line.str());
    state.private_low = state.private_high = -1;
    state.heap = {};
}

}  // namespace single_window::experiments::host
