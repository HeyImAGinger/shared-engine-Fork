#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

namespace single_window::core::rendering {

inline constexpr std::int32_t kAsyncUploadTimeSliceMs = 1;
inline constexpr std::int32_t kBackgroundLoadingPriorityBelowNormal = 1;

inline constexpr std::uint64_t kLoadingBudgetMaintainIntervalNs = 1'000'000'000ull;   // 1 s
inline constexpr std::uint64_t kDeferredAssetPurgeIntervalNs = 60'000'000'000ull;
inline constexpr std::uint64_t kPeriodicAssetUnloadIntervalNs = 600'000'000'000ull;   // 10 min
inline constexpr std::uint64_t kPeriodicAssetUnloadDeferNs = 15'000'000'000ull;       // 15 s
inline constexpr std::uint64_t kCloseAssetCleanupDelayNs = 3'000'000'000ull;          // 3 s
inline constexpr std::uint64_t kCloseMemoryTrimDelayNs = 2'500'000'000ull;            // 2.5 s

enum class AssetUnloadScheduleAction : std::uint8_t {
    None = 0,
    RunCloseUnload = 1,
    RunCloseWorkingSetTrim = 2,
    RunPeriodicUnload = 3,
};

// Pure deterministic scheduler for post-close and periodic unused-asset unloads.
class AssetUnloadScheduler final {
public:
    void ScheduleCloseCleanup(std::uint64_t now_ns,
                              std::uint64_t delay_ns = kCloseAssetCleanupDelayNs) noexcept {
        if (now_ns == 0u) return;
        next_close_unload_ns_ = now_ns + delay_ns;
    }

    void Reset() noexcept {
        next_close_unload_ns_ = 0u;
        next_close_trim_ns_ = 0u;
        next_periodic_unload_ns_ = 0u;
    }

    AssetUnloadScheduleAction Poll(std::uint64_t now_ns, bool busy_loading) noexcept {
        if (now_ns == 0u) {
            return AssetUnloadScheduleAction::None;
        }
        if (next_close_unload_ns_ != 0u && now_ns >= next_close_unload_ns_) {
            next_close_unload_ns_ = 0u;
            next_periodic_unload_ns_ = now_ns + kPeriodicAssetUnloadIntervalNs;
            next_close_trim_ns_ = now_ns + kCloseMemoryTrimDelayNs;
            return AssetUnloadScheduleAction::RunCloseUnload;
        }
        if (next_close_trim_ns_ != 0u && now_ns >= next_close_trim_ns_) {
            next_close_trim_ns_ = 0u;
            return AssetUnloadScheduleAction::RunCloseWorkingSetTrim;
        }
        if (next_periodic_unload_ns_ == 0u) {
            next_periodic_unload_ns_ = now_ns + kPeriodicAssetUnloadIntervalNs;
            return AssetUnloadScheduleAction::None;
        }
        if (next_close_unload_ns_ != 0u || now_ns < next_periodic_unload_ns_) {
            return AssetUnloadScheduleAction::None;
        }
        if (busy_loading) {
            next_periodic_unload_ns_ = now_ns + kPeriodicAssetUnloadDeferNs;
            return AssetUnloadScheduleAction::None;
        }
        next_periodic_unload_ns_ = now_ns + kPeriodicAssetUnloadIntervalNs;
        return AssetUnloadScheduleAction::RunPeriodicUnload;
    }

    bool HasPendingCloseCleanup() const noexcept {
        return next_close_unload_ns_ != 0u || next_close_trim_ns_ != 0u;
    }

private:
    std::uint64_t next_close_unload_ns_ = 0u;
    std::uint64_t next_close_trim_ns_ = 0u;
    std::uint64_t next_periodic_unload_ns_ = 0u;
};

struct LoadingBudget {
    std::optional<std::int32_t> upload_ms;
    std::optional<std::int32_t> priority;
};

enum class BudgetAction { None, ApplyIdle, Restore };
enum class AssetPurge { None, Scheduled, Immediate };

struct MaintenancePlan {
    BudgetAction budget = BudgetAction::None;
    AssetPurge purge = AssetPurge::None;
    AssetUnloadScheduleAction unload = AssetUnloadScheduleAction::None;

    bool SweepSprites(std::size_t live_accounts) const noexcept {
        return purge != AssetPurge::None &&
               (live_accounts || unload == AssetUnloadScheduleAction::RunCloseUnload ||
                unload == AssetUnloadScheduleAction::RunPeriodicUnload);
    }
};

// The loading queue is shared. A closing tab must not discard a cleanup
// request or interrupt a different tab that is still acquiring assets.
class RuntimeMaintenancePolicy final {
public:
    void ScheduleCloseCleanup(std::uint64_t now_ns) noexcept {
        scheduler_.ScheduleCloseCleanup(now_ns);
    }

    std::uint64_t LastPurgeNs() const noexcept { return last_purge_ns_; }

    MaintenancePlan Poll(std::uint64_t now_ns, std::size_t pending_loads, bool starting) noexcept {
        MaintenancePlan plan;
        if (!now_ns) return plan;
        if (!last_purge_ns_) {
            last_purge_ns_ = now_ns;
            if (!pending_loads) return plan;
        }
        if (now_ns < last_purge_ns_) last_purge_ns_ = now_ns;
        if (pending_loads) {
            last_budget_ns_ = now_ns;
            if (idle_applied_) plan.budget = BudgetAction::Restore;
            idle_applied_ = false;
            return plan;
        }

        if (!last_budget_ns_ || now_ns < last_budget_ns_ ||
            now_ns - last_budget_ns_ >= kLoadingBudgetMaintainIntervalNs) {
            last_budget_ns_ = now_ns;
            plan.budget = BudgetAction::ApplyIdle;
            idle_applied_ = true;
        }
        plan.unload = scheduler_.Poll(now_ns, starting);
        // A close and the periodic sweep can become due on the same frame.
        // One purge at the stronger level satisfies both.
        if (plan.unload == AssetUnloadScheduleAction::RunCloseUnload) {
            plan.purge = AssetPurge::Immediate;
        } else if (plan.unload == AssetUnloadScheduleAction::RunPeriodicUnload ||
                   now_ns - last_purge_ns_ >= kDeferredAssetPurgeIntervalNs) {
            plan.purge = AssetPurge::Scheduled;
        }
        if (plan.purge != AssetPurge::None) last_purge_ns_ = now_ns;
        return plan;
    }

    LoadingBudget ResolveBudget(BudgetAction action, const LoadingBudget& current) noexcept {
        return {ResolveSetting(action, current.upload_ms, kAsyncUploadTimeSliceMs, saved_.upload_ms),
                ResolveSetting(action, current.priority, kBackgroundLoadingPriorityBelowNormal, saved_.priority)};
    }

private:
    using Setting = std::optional<std::int32_t>;
    static Setting ResolveSetting(BudgetAction action, Setting current, std::int32_t idle,
                                  Setting& saved) noexcept {
        if (action == BudgetAction::Restore) {
            // A newer client write takes precedence over our previous value.
            const auto restore = current == idle ? saved : std::nullopt;
            saved.reset();
            return restore;
        }
        if (action != BudgetAction::ApplyIdle || !current || current == idle) return std::nullopt;
        saved = current;
        return idle;
    }

    AssetUnloadScheduler scheduler_{};
    LoadingBudget saved_{};
    std::uint64_t last_purge_ns_ = 0u;
    std::uint64_t last_budget_ns_ = 0u;
    bool idle_applied_ = false;
};

}  // namespace single_window::core::rendering
