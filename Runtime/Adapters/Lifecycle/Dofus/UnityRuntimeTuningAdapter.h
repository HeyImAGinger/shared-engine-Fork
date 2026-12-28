#pragma once

#include <atomic>
#include <cstdint>
#include <optional>

#include "Runtime/Adapters/Lifecycle/Dofus/InlineDetour.h"
#include "Runtime/Core/Rendering/UnityRuntimeTuningPolicy.h"

namespace single_window::adapters::lifecycle::dofus {

struct UnityRuntimeTuningStats {
    bool stack_trace_disabled = false;
    bool loading_budget_ready = false;
    bool unload_assets_ready = false;
    bool async_upload_buffer_pinned = false;
    std::int32_t pinned_async_upload_buffer_mb = 0;
    std::uint64_t async_upload_buffer_writes_suppressed = 0u;
    std::uint64_t periodic_unloads = 0u;
    std::uint64_t close_unloads = 0u;
    std::uint64_t working_set_trims = 0u;
    std::uint64_t unloads_completed = 0u;
};

// Applies public Unity runtime performance/memory settings (log stack trace suppression,
// async upload ring-buffer pinning, async upload time slice, background loading priority,
// and scheduled Resources.UnloadUnusedAssets + working-set trim). Zero obfuscated symbols.
class UnityRuntimeTuningAdapter final {
public:
    UnityRuntimeTuningAdapter() = default;
    ~UnityRuntimeTuningAdapter();

    UnityRuntimeTuningAdapter(const UnityRuntimeTuningAdapter&) = delete;
    UnityRuntimeTuningAdapter& operator=(const UnityRuntimeTuningAdapter&) = delete;

    bool Bind(void* game_assembly_module) noexcept;
    void Reset() noexcept;

    core::rendering::LoadingBudget ReadLoadingBudget() const noexcept;
    void ApplyLoadingBudget(const core::rendering::LoadingBudget& budget) noexcept;
    bool ExecuteUnloadAction(core::rendering::AssetUnloadScheduleAction action) noexcept;
    bool PollUnloadPending() noexcept;

    // Invoked by x64 detours when client code writes stripped-getter Unity settings.
    void HandleClientAsyncUploadBufferSizeWrite(std::int32_t size_mb, const void* method) noexcept;
    void HandleClientAsyncUploadTimeSliceWrite(std::int32_t slice_ms, const void* method) noexcept;
    void HandleClientBackgroundLoadingPriorityWrite(std::int32_t priority, const void* method) noexcept;

    UnityRuntimeTuningStats Stats() const noexcept;

private:
    using SetStackTraceLogTypeFn = void (*)(std::int32_t log_type, std::int32_t stack_trace_type, const void* method);
    using SetInt32SettingFn = void (*)(std::int32_t value, const void* method);
    friend struct LoadingBudgetProbe;
    struct SettingBinding {
        std::int32_t (*read)(const void*) = nullptr;
        SetInt32SettingFn write = nullptr;
        std::optional<std::int32_t> shadow{};
        bool Ready() const noexcept { return write != nullptr && (read != nullptr || shadow.has_value()); }
    };
    using UnloadUnusedAssetsFn = void* (*)(const void* method);
    using GcCollectFn = void (*)(std::int32_t generation, const void* method);

    void InstallSetterDetours() noexcept;

    SetStackTraceLogTypeFn set_stack_trace_log_type_ = nullptr;
    SettingBinding upload_slice_{};
    SettingBinding loading_priority_{};
    SetInt32SettingFn set_upload_buffer_size_ = nullptr;
    InlineDetour upload_buffer_size_detour_{};
    InlineDetour upload_slice_detour_{};
    InlineDetour loading_priority_detour_{};
    std::atomic<std::uint64_t> buffer_writes_suppressed_{0u};
    bool applying_host_budget_ = false;
    UnloadUnusedAssetsFn unload_unused_assets_ = nullptr;
    bool (*is_done_)(void*, const void*) = nullptr;
    std::uintptr_t (*new_handle_)(void*, bool) = nullptr;
    void* (*get_target_)(std::uintptr_t) = nullptr;
    void (*free_handle_)(std::uintptr_t) = nullptr;
    std::uintptr_t unload_handle_ = 0u;
    void* operation_class_ = nullptr;
    void* (*new_array_)(void*, std::uintptr_t) = nullptr;
    void (*store_reference_)(void*, void**, void*) = nullptr;
    std::uint32_t array_header_bytes_ = 0u;
    GcCollectFn gc_collect_ = nullptr;

    UnityRuntimeTuningStats stats_{};
};

}  // namespace single_window::adapters::lifecycle::dofus
