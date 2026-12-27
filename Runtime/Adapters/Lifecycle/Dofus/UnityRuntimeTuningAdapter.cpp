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

void UnityRuntimeTuningAdapter::Reset() noexcept {
    set_stack_trace_log_type_ = nullptr;
    upload_slice_ = {};
    loading_priority_ = {};
    unload_unused_assets_ = nullptr;
    gc_collect_ = nullptr;
    stats_ = {};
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
    }
    if (void* res_cls = find_class("UnityEngine", "Resources")) {
        LoadMethodPointer(class_get_method(res_cls, "UnloadUnusedAssets", 0), unload_unused_assets_);
    }
    if (void* gc_cls = find_class("System", "GC")) {
        LoadMethodPointer(class_get_method(gc_cls, "Collect", 1), gc_collect_);
    }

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
    stats_.unload_assets_ready = (unload_unused_assets_ != nullptr);

    return stats_.stack_trace_disabled || stats_.loading_budget_ready || stats_.unload_assets_ready;
#else
    (void)game_assembly_module;
    return false;
#endif
}

core::rendering::LoadingBudget UnityRuntimeTuningAdapter::ReadLoadingBudget() const noexcept {
    core::rendering::LoadingBudget current{};
    if (upload_slice_.Ready()) current.upload_ms = upload_slice_.read(nullptr);
    if (loading_priority_.Ready()) current.priority = loading_priority_.read(nullptr);
    return current;
}

void UnityRuntimeTuningAdapter::ApplyLoadingBudget(const core::rendering::LoadingBudget& budget) const noexcept {
    if (budget.upload_ms && upload_slice_.Ready()) upload_slice_.write(*budget.upload_ms, nullptr);
    if (budget.priority && loading_priority_.Ready()) loading_priority_.write(*budget.priority, nullptr);
}

bool UnityRuntimeTuningAdapter::ExecuteUnloadAction(
    core::rendering::AssetUnloadScheduleAction action) noexcept {
    using Action = core::rendering::AssetUnloadScheduleAction;
    switch (action) {
    case Action::RunCloseUnload:
        if (unload_unused_assets_ == nullptr) {
            return false;
        }
        if (gc_collect_ != nullptr) {
            gc_collect_(0, nullptr);
        }
        (void)unload_unused_assets_(nullptr);
        ++stats_.close_unloads;
        return true;

    case Action::RunCloseWorkingSetTrim:
        if (gc_collect_ != nullptr) {
            gc_collect_(0, nullptr);
        }
#ifdef _WIN32
        SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
#endif
        ++stats_.working_set_trims;
        return true;

    case Action::RunPeriodicUnload:
        if (unload_unused_assets_ == nullptr) {
            return false;
        }
        (void)unload_unused_assets_(nullptr);
        ++stats_.periodic_unloads;
        return true;

    case Action::None:
    default:
        return false;
    }
}

}  // namespace single_window::adapters::lifecycle::dofus
