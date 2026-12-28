#include "Runtime/Adapters/Lifecycle/Dofus/UnityRuntimeTuningAdapter.h"

#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace single_window::adapters::lifecycle::dofus {

namespace {

std::atomic<UnityRuntimeTuningAdapter*> g_active_tuning_adapter{nullptr};
std::atomic<void*> g_trampoline_set_upload_buffer_size{nullptr};
std::atomic<void*> g_trampoline_set_upload_slice{nullptr};
std::atomic<void*> g_trampoline_set_loading_priority{nullptr};

using SetInt32SettingFn = void (*)(std::int32_t value, const void* method);

SetInt32SettingFn LoadTrampoline(const std::atomic<void*>& slot) noexcept {
    void* raw = slot.load(std::memory_order_acquire);
    SetInt32SettingFn fn = nullptr;
    if (raw != nullptr) {
        std::memcpy(&fn, &raw, sizeof(fn));
    }
    return fn;
}

#if defined(_WIN32) && defined(_M_X64)
void DetourSetAsyncUploadBufferSize(std::int32_t size_mb, const void* method) noexcept {
    if (auto* adapter = g_active_tuning_adapter.load(std::memory_order_acquire)) {
        adapter->HandleClientAsyncUploadBufferSizeWrite(size_mb, method);
        return;
    }
    if (auto fn = LoadTrampoline(g_trampoline_set_upload_buffer_size)) {
        fn(size_mb, method);
    }
}

void DetourSetAsyncUploadTimeSlice(std::int32_t slice_ms, const void* method) noexcept {
    if (auto* adapter = g_active_tuning_adapter.load(std::memory_order_acquire)) {
        adapter->HandleClientAsyncUploadTimeSliceWrite(slice_ms, method);
        return;
    }
    if (auto fn = LoadTrampoline(g_trampoline_set_upload_slice)) {
        fn(slice_ms, method);
    }
}

void DetourSetBackgroundLoadingPriority(std::int32_t priority, const void* method) noexcept {
    if (auto* adapter = g_active_tuning_adapter.load(std::memory_order_acquire)) {
        adapter->HandleClientBackgroundLoadingPriorityWrite(priority, method);
        return;
    }
    if (auto fn = LoadTrampoline(g_trampoline_set_loading_priority)) {
        fn(priority, method);
    }
}
#endif

template <typename Fn>
void ResolveExport(void* module_handle, const char* export_name, Fn& out) noexcept {
    out = nullptr;
#ifdef _WIN32
    if (module_handle == nullptr || export_name == nullptr) {
        return;
    }
    if (FARPROC p = GetProcAddress(static_cast<HMODULE>(module_handle), export_name)) {
        std::memcpy(&out, &p, sizeof(out));
    }
#else
    (void)module_handle;
    (void)export_name;
#endif
}

template <typename Fn>
bool LoadMethodPointer(const void* method_info, Fn& out) noexcept {
    out = nullptr;
    if (method_info == nullptr) {
        return false;
    }
    void* raw = nullptr;
    std::memcpy(&raw, method_info, sizeof(raw));
    if (raw == nullptr) {
        return false;
    }
    std::memcpy(&out, &raw, sizeof(out));
    return true;
}

}  // namespace

UnityRuntimeTuningAdapter::~UnityRuntimeTuningAdapter() {
    Reset();
}

void UnityRuntimeTuningAdapter::Reset() noexcept {
    upload_buffer_size_detour_.Uninstall();
    upload_slice_detour_.Uninstall();
    loading_priority_detour_.Uninstall();
    UnityRuntimeTuningAdapter* expected = this;
    if (g_active_tuning_adapter.compare_exchange_strong(
            expected, nullptr, std::memory_order_acq_rel, std::memory_order_acquire)) {
        g_trampoline_set_upload_buffer_size.store(nullptr, std::memory_order_release);
        g_trampoline_set_upload_slice.store(nullptr, std::memory_order_release);
        g_trampoline_set_loading_priority.store(nullptr, std::memory_order_release);
    }
    if (unload_handle_) free_handle_(unload_handle_);
    unload_handle_ = 0u;
    operation_class_ = nullptr;
    new_array_ = nullptr;
    store_reference_ = nullptr;
    array_header_bytes_ = 0u;
    new_handle_ = nullptr;
    get_target_ = nullptr;
    free_handle_ = nullptr;
    is_done_ = nullptr;
    set_stack_trace_log_type_ = nullptr;
    upload_slice_ = {};
    loading_priority_ = {};
    set_upload_buffer_size_ = nullptr;
    buffer_writes_suppressed_.store(0u, std::memory_order_relaxed);
    applying_host_budget_ = false;
    unload_unused_assets_ = nullptr;
    gc_collect_ = nullptr;
    stats_ = {};
}

UnityRuntimeTuningStats UnityRuntimeTuningAdapter::Stats() const noexcept {
    UnityRuntimeTuningStats snapshot = stats_;
    snapshot.async_upload_buffer_writes_suppressed =
        buffer_writes_suppressed_.load(std::memory_order_relaxed);
    return snapshot;
}

void UnityRuntimeTuningAdapter::HandleClientAsyncUploadBufferSizeWrite(
    std::int32_t size_mb, const void* method) noexcept {
    (void)size_mb;
    (void)method;
    // A session ending its load must not shrink the shared buffer during another load.
    buffer_writes_suppressed_.fetch_add(1u, std::memory_order_relaxed);
}

void UnityRuntimeTuningAdapter::HandleClientAsyncUploadTimeSliceWrite(
    std::int32_t slice_ms, const void* method) noexcept {
    if (!applying_host_budget_) {
        upload_slice_.shadow = slice_ms;
    }
    if (auto fn = LoadTrampoline(g_trampoline_set_upload_slice)) {
        fn(slice_ms, method);
    } else if (upload_slice_.write != nullptr && !upload_slice_detour_.IsInstalled()) {
        upload_slice_.write(slice_ms, method);
    }
}

void UnityRuntimeTuningAdapter::HandleClientBackgroundLoadingPriorityWrite(
    std::int32_t priority, const void* method) noexcept {
    if (!applying_host_budget_) {
        loading_priority_.shadow = priority;
    }
    if (auto fn = LoadTrampoline(g_trampoline_set_loading_priority)) {
        fn(priority, method);
    } else if (loading_priority_.write != nullptr && !loading_priority_detour_.IsInstalled()) {
        loading_priority_.write(priority, method);
    }
}

void UnityRuntimeTuningAdapter::InstallSetterDetours() noexcept {
#if defined(_WIN32) && defined(_M_X64)
    // Publish this adapter before installing any setter detours so the first client call
    // always sees an initialized owner and valid trampoline.
    UnityRuntimeTuningAdapter* expected_none = nullptr;
    if (!g_active_tuning_adapter.compare_exchange_strong(
            expected_none, this, std::memory_order_acq_rel, std::memory_order_acquire)) {
        return;
    }
    if (set_upload_buffer_size_ != nullptr) {
        void* target = nullptr;
        std::memcpy(&target, &set_upload_buffer_size_, sizeof(target));
        if (upload_buffer_size_detour_.Install(
                target,
                reinterpret_cast<void*>(&DetourSetAsyncUploadBufferSize),
                &g_trampoline_set_upload_buffer_size) == DetourStatus::Installed) {
            if (auto fn = LoadTrampoline(g_trampoline_set_upload_buffer_size)) {
                fn(core::rendering::kPinnedAsyncUploadBufferSizeMb, nullptr);
                stats_.async_upload_buffer_pinned = true;
                stats_.pinned_async_upload_buffer_mb = core::rendering::kPinnedAsyncUploadBufferSizeMb;
            }
        }
    }
    // Dofus strips get_asyncUploadTimeSlice and get_backgroundLoadingPriority in release
    // IL2CPP builds. Shadow client writes via setter detours so idle/active pacing still works.
    if (upload_slice_.write != nullptr && upload_slice_.read == nullptr) {
        void* target = nullptr;
        std::memcpy(&target, &upload_slice_.write, sizeof(target));
        if (upload_slice_detour_.Install(
                target,
                reinterpret_cast<void*>(&DetourSetAsyncUploadTimeSlice),
                &g_trampoline_set_upload_slice) == DetourStatus::Installed) {
            upload_slice_.shadow = core::rendering::kDefaultAsyncUploadTimeSliceMs;
        }
    }
    if (loading_priority_.write != nullptr && loading_priority_.read == nullptr) {
        void* target = nullptr;
        std::memcpy(&target, &loading_priority_.write, sizeof(target));
        if (loading_priority_detour_.Install(
                target,
                reinterpret_cast<void*>(&DetourSetBackgroundLoadingPriority),
                &g_trampoline_set_loading_priority) == DetourStatus::Installed) {
            loading_priority_.shadow = core::rendering::kDefaultBackgroundLoadingPriority;
        }
    }
    stats_.loading_budget_ready = upload_slice_.Ready() || loading_priority_.Ready();
#endif
}

bool UnityRuntimeTuningAdapter::Bind(void* game_assembly_module) noexcept {
    Reset();
#if defined(_WIN32) && defined(_M_X64)
    if (game_assembly_module == nullptr) {
        return false;
    }
    void* (*domain_get)() = nullptr;
    const void** (*domain_get_assemblies)(const void*, std::size_t*) = nullptr;
    const void* (*assembly_get_image)(const void*) = nullptr;
    void* (*class_from_name)(const void*, const char*, const char*) = nullptr;
    const void* (*class_get_method)(void*, const char*, int) = nullptr;

    ResolveExport(game_assembly_module, "il2cpp_domain_get", domain_get);
    ResolveExport(game_assembly_module, "il2cpp_domain_get_assemblies", domain_get_assemblies);
    ResolveExport(game_assembly_module, "il2cpp_assembly_get_image", assembly_get_image);
    ResolveExport(game_assembly_module, "il2cpp_class_from_name", class_from_name);
    ResolveExport(game_assembly_module, "il2cpp_class_get_method_from_name", class_get_method);
    if (!domain_get || !domain_get_assemblies || !assembly_get_image || !class_from_name || !class_get_method) {
        return false;
    }
    void* domain = domain_get();
    std::size_t asm_count = 0u;
    const void** asms = domain ? domain_get_assemblies(domain, &asm_count) : nullptr;
    if (!asms || asm_count == 0u) {
        return false;
    }
    auto find_class = [&](const char* ns, const char* name) -> void* {
        for (std::size_t i = 0u; i < asm_count; ++i) {
            const void* img = assembly_get_image(asms[i]);
            if (img != nullptr) {
                if (void* cls = class_from_name(img, ns, name)) {
                    return cls;
                }
            }
        }
        return nullptr;
    };

    if (void* app_cls = find_class("UnityEngine", "Application")) {
        LoadMethodPointer(class_get_method(app_cls, "SetStackTraceLogType", 2), set_stack_trace_log_type_);
        LoadMethodPointer(class_get_method(app_cls, "get_backgroundLoadingPriority", 0), loading_priority_.read);
        LoadMethodPointer(class_get_method(app_cls, "set_backgroundLoadingPriority", 1), loading_priority_.write);
    }
    if (void* qs_cls = find_class("UnityEngine", "QualitySettings")) {
        LoadMethodPointer(class_get_method(qs_cls, "get_asyncUploadTimeSlice", 0), upload_slice_.read);
        LoadMethodPointer(class_get_method(qs_cls, "set_asyncUploadTimeSlice", 1), upload_slice_.write);
        LoadMethodPointer(class_get_method(qs_cls, "set_asyncUploadBufferSize", 1), set_upload_buffer_size_);
    }
    if (void* res_cls = find_class("UnityEngine", "Resources")) {
        LoadMethodPointer(class_get_method(res_cls, "UnloadUnusedAssets", 0), unload_unused_assets_);
    }
    if (void* operation = find_class("UnityEngine", "AsyncOperation")) {
        operation_class_ = operation;
        LoadMethodPointer(class_get_method(operation, "get_isDone", 0), is_done_);
        std::uint32_t (*header_size)() = nullptr;
        ResolveExport(game_assembly_module, "il2cpp_array_new", new_array_);
        ResolveExport(game_assembly_module, "il2cpp_gc_wbarrier_set_field", store_reference_);
        ResolveExport(game_assembly_module, "il2cpp_array_object_header_size", header_size);
        if (header_size) array_header_bytes_ = header_size();
    }
    ResolveExport(game_assembly_module, "il2cpp_gchandle_new", new_handle_);
    ResolveExport(game_assembly_module, "il2cpp_gchandle_get_target", get_target_);
    ResolveExport(game_assembly_module, "il2cpp_gchandle_free", free_handle_);
    if (void* gc_cls = find_class("System", "GC")) {
        LoadMethodPointer(class_get_method(gc_cls, "Collect", 1), gc_collect_);
    }

    InstallSetterDetours();

    // Disable managed stack trace resolution on routine Log and Warning messages while
    // keeping full traces on Error, Assert, and Exception.
    if (set_stack_trace_log_type_ != nullptr) {
        constexpr std::int32_t kLogTypeWarning = 2;
        constexpr std::int32_t kLogTypeLog = 3;
        constexpr std::int32_t kStackTraceNone = 0;
        set_stack_trace_log_type_(kLogTypeLog, kStackTraceNone, nullptr);
        set_stack_trace_log_type_(kLogTypeWarning, kStackTraceNone, nullptr);
        stats_.stack_trace_disabled = true;
    }

    stats_.loading_budget_ready = upload_slice_.Ready() || loading_priority_.Ready();
    stats_.unload_assets_ready = unload_unused_assets_ && is_done_ && new_handle_ && get_target_ &&
        free_handle_ && operation_class_ && new_array_ && store_reference_ &&
        array_header_bytes_ != 0u && array_header_bytes_ % alignof(void*) == 0u;
    if (!stats_.unload_assets_ready) unload_unused_assets_ = nullptr;

    return stats_.stack_trace_disabled || stats_.loading_budget_ready ||
           stats_.unload_assets_ready || stats_.async_upload_buffer_pinned;
#else
    (void)game_assembly_module;
    return false;
#endif
}

core::rendering::LoadingBudget UnityRuntimeTuningAdapter::ReadLoadingBudget() const noexcept {
    core::rendering::LoadingBudget current{};
    if (upload_slice_.Ready()) {
        current.upload_ms = upload_slice_.read ? upload_slice_.read(nullptr) : *upload_slice_.shadow;
    }
    if (loading_priority_.Ready()) {
        current.priority = loading_priority_.read ? loading_priority_.read(nullptr) : *loading_priority_.shadow;
    }
    return current;
}

void UnityRuntimeTuningAdapter::ApplyLoadingBudget(const core::rendering::LoadingBudget& budget) noexcept {
    struct ScopeGuard {
        bool& flag;
        bool prev;
        explicit ScopeGuard(bool& f) noexcept : flag(f), prev(f) { flag = true; }
        ~ScopeGuard() noexcept { flag = prev; }
    } guard(applying_host_budget_);

    if (budget.upload_ms && upload_slice_.Ready()) {
        if (upload_slice_detour_.IsInstalled()) {
            if (auto fn = LoadTrampoline(g_trampoline_set_upload_slice)) {
                fn(*budget.upload_ms, nullptr);
            }
        } else {
            upload_slice_.write(*budget.upload_ms, nullptr);
        }
        if (upload_slice_.shadow.has_value()) {
            upload_slice_.shadow = *budget.upload_ms;
        }
    }
    if (budget.priority && loading_priority_.Ready()) {
        if (loading_priority_detour_.IsInstalled()) {
            if (auto fn = LoadTrampoline(g_trampoline_set_loading_priority)) {
                fn(*budget.priority, nullptr);
            }
        } else {
            loading_priority_.write(*budget.priority, nullptr);
        }
        if (loading_priority_.shadow.has_value()) {
            loading_priority_.shadow = *budget.priority;
        }
    }
}

bool UnityRuntimeTuningAdapter::PollUnloadPending() noexcept {
    if (!unload_handle_) return false;
    auto* holder = static_cast<std::uint8_t*>(get_target_(unload_handle_));
    if (!holder) return true;
    void* operation = nullptr;
    std::memcpy(&operation, holder + array_header_bytes_, sizeof(operation));
    if (!operation || !is_done_(operation, nullptr)) return true;
    free_handle_(unload_handle_);
    unload_handle_ = 0u;
    ++stats_.unloads_completed;
    return false;
}

bool UnityRuntimeTuningAdapter::ExecuteUnloadAction(
    core::rendering::AssetUnloadScheduleAction action) noexcept {
    using Action = core::rendering::AssetUnloadScheduleAction;
    if (PollUnloadPending()) return false;
    switch (action) {
    case Action::RunCloseUnload:
    case Action::RunPeriodicUnload: {
        if (unload_unused_assets_ == nullptr) {
            return false;
        }
        // Root a one-element AsyncOperation[] before starting irreversible work. A failed
        // reservation leaves no pending request and a later cleanup can safely retry.
        void* holder = new_array_(operation_class_, 1u);
        if (!holder) return false;
        const auto handle = new_handle_(holder, true);
        if (!handle) return false;
        if (get_target_(handle) != holder) {
            free_handle_(handle);
            return false;
        }
        // A callback during collection can poll us before Unity returns the operation.
        // The empty slot then counts as pending and prevents reentrant cleanup.
        unload_handle_ = handle;
        if (action == Action::RunCloseUnload && gc_collect_ != nullptr) {
            gc_collect_(0, nullptr);
        }
        void* operation = unload_unused_assets_(nullptr);
        if (!operation) {
            unload_handle_ = 0u;
            free_handle_(handle);
            return false;
        }
        auto* data = static_cast<std::uint8_t*>(holder) + array_header_bytes_;
        store_reference_(holder, reinterpret_cast<void**>(data), operation);
        if (action == Action::RunCloseUnload) ++stats_.close_unloads;
        else ++stats_.periodic_unloads;
        return true;
    }

    case Action::RunCloseWorkingSetTrim:
        if (gc_collect_ != nullptr) {
            gc_collect_(0, nullptr);
        }
#ifdef _WIN32
        SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
#endif
        ++stats_.working_set_trims;
        return true;

    case Action::None:
    default:
        return false;
    }
}

}  // namespace single_window::adapters::lifecycle::dofus
