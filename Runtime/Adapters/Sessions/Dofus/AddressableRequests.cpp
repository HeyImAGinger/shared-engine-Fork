#include "Runtime/Adapters/Sessions/Dofus/UiMemoryCleanupAdapter.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>

namespace single_window::adapters::sessions::dofus {

void* UiMemoryCleanupAdapter::ReadReference(void* object, const char* field) const noexcept {
    void* cls = object ? object_get_class_(object) : nullptr;
    void* member = cls ? class_get_field_from_name_(cls, field) : nullptr;
    if (!member || (field_get_flags_(member) & 0x10)) return nullptr;
    void* type = class_from_type_(field_get_type_(member));
    if (!type || class_is_valuetype_(type)) return nullptr;
    void* result = nullptr;
    field_get_value_(object, member, &result);
    return result;
}

void UiMemoryCleanupAdapter::InspectRequest(void* operation, ResourceActivity& activity) const noexcept {
    // Follow the provider's existing progress delegate without invoking it. Request
    // completion and provider completion may be delivered in different frames.
    void* progress = ReadReference(operation, fields_.progress_callback.c_str());
    void* provider = ReadReference(progress, fields_.delegate_target.c_str());
    void* type = provider ? object_get_class_(provider) : nullptr;
    if (!type) return;
    // Both providers can use the same member name. Select by declaring type,
    // so a rename of either field is independent of the other provider.
    void* outer = class_get_declaring_type_(type);
    const char* ns = class_get_namespace_(outer ? outer : type);
    const char* name = class_get_name_(type);
    const char* parent = outer ? class_get_name_(outer) : nullptr;
    if (!ns || !name || (outer && !parent)) return;
    auto matches = [&](const std::string& space, std::string_view owner) {
        if (space != ns) return false;
        if (!outer) return owner == name;
        const auto split = owner.find('+');
        return split != std::string_view::npos && owner.substr(0, split) == parent &&
               owner.substr(split + 1) == name;
    };
    const bool asset = matches(fields_.request_namespace, fields_.request_owner);
    const bool bundle = matches(fields_.bundle_namespace, fields_.bundle_owner);
    if (asset == bundle) return;
    void* request = ReadReference(provider, (asset ? fields_.request : fields_.bundle_request).c_str());
    if (!request) return;  // Groups and providers waiting for dependencies have no request.
    ++activity.requests;
    void* cls = object_get_class_(request);
    if (!cls || !async_operation_class_ || !is_done_ ||
        (cls != async_operation_class_ && !class_is_subclass_of_(cls, async_operation_class_, false))) {
        ++activity.unreadable;
        return;
    }
    if (ReadReference(request, fields_.completion_callback.c_str())) ++activity.callbacks;
    auto read = [&](const void* getter) -> void* {
        if (!getter) return nullptr;
        void* error = nullptr;
        void* boxed = runtime_invoke_(getter, request, nullptr, &error);
        return boxed && !error ? object_unbox_(boxed) : nullptr;
    };
    if (auto* done = static_cast<const std::uint8_t*>(read(is_done_))) {
        if (*done) ++activity.done;
    } else {
        ++activity.unreadable;
        return;
    }
    if (auto* value = static_cast<const float*>(read(progress_))) {
        if (std::isfinite(*value) && *value >= 0.f && *value <= 1.f) {
            const int pct = static_cast<int>(*value * 100.f);
            if (activity.min_progress_pct < 0 || pct < activity.min_progress_pct) activity.min_progress_pct = pct;
            activity.max_progress_pct = std::max(activity.max_progress_pct, pct);
        }
    }
}

ResourceActivity UiMemoryCleanupAdapter::ScanOperations(
    const char* entries, std::size_t count, std::size_t stride,
    std::size_t hash_offset, std::size_t value_offset, bool details) const noexcept {
    ResourceActivity activity{};
    // Field offsets include the boxed header. Dictionary arrays store unboxed entries.
    if (!object_header_bytes_ || hash_offset < object_header_bytes_ || value_offset < object_header_bytes_) return {};
    hash_offset -= object_header_bytes_;
    value_offset -= object_header_bytes_;
    if (!entries || count > 65536u || stride < sizeof(void*) || stride > 1024u ||
        hash_offset > stride - sizeof(std::int32_t) || value_offset > stride - sizeof(void*)) return {};
    void* previous = nullptr;
    void* status_field = nullptr;
    for (std::size_t i = 0; i < count; ++i) {
        const auto* entry = entries + i * stride;
        std::int32_t hash = -1;
        std::memcpy(&hash, entry + hash_offset, sizeof(hash));
        if (hash < 0) continue;
        void* op = nullptr;
        std::memcpy(&op, entry + value_offset, sizeof(op));
        void* cls = op ? object_get_class_(op) : nullptr;
        if (!cls) return {};
        if (previous != cls) {
            status_field = class_get_field_from_name_(cls, fields_.status.c_str());
            if (!status_field || (field_get_flags_(status_field) & 0x10)) return {};
            void* type = class_from_type_(field_get_type_(status_field));
            std::uint32_t alignment = 0;
            if (!type || !class_is_valuetype_(type) ||
                class_value_size_(type, &alignment) != sizeof(std::int32_t)) return {};
            previous = cls;
        }
        std::int32_t status = -1;
        field_get_value_(op, status_field, &status);
        if (status == 1 || status == 2) continue;  // Succeeded or Failed.
        if (status != 0) return {};
        ++activity.pending;
        if (!details) break;  // The maintenance gate only needs the first pending operation.
        InspectRequest(op, activity);
    }
    activity.available = true;
    return activity;
}

ResourceActivity UiMemoryCleanupAdapter::InspectResourceActivity(bool details) const noexcept {
    // Read the live cache on the main thread. Never retain an entry across a frame
    // or call a getter that initializes Addressables during host startup.
    if (!addr_.instance_field || !class_is_valuetype_ || !array_header_bytes_) return {};
    void* owner = nullptr;
    field_static_get_value_(addr_.instance_field, &owner);
    void* manager = ReadReference(owner, fields_.manager.c_str());
    void* cache = ReadReference(manager, fields_.operation_cache.c_str());
    if (!cache) return {};
    void* count_field = class_get_field_from_name_(object_get_class_(cache), fields_.count.c_str());
    if (!count_field || (field_get_flags_(count_field) & 0x10)) return {};
    void* count_type = class_from_type_(field_get_type_(count_field));
    if (!count_type || std::strcmp(class_get_name_(count_type), "Int32") != 0) return {};
    std::int32_t count = 0;
    field_get_value_(cache, count_field, &count);
    if (count < 0) return {};
    if (!count) return ResourceActivity{true};
    void* array = ReadReference(cache, fields_.entries.c_str());
    if (!array || static_cast<std::uint32_t>(count) > array_length_(array)) return {};
    void* entry = class_get_element_class_(object_get_class_(array));
    if (!entry || !class_is_valuetype_(entry)) return {};
    void* hash = class_get_field_from_name_(entry, fields_.hash.c_str());
    void* value = class_get_field_from_name_(entry, fields_.value.c_str());
    if (!hash || !value) return {};
    void* hash_type = class_from_type_(field_get_type_(hash));
    void* value_type = class_from_type_(field_get_type_(value));
    if (!hash_type || std::strcmp(class_get_name_(hash_type), "Int32") != 0 ||
        !value_type || class_is_valuetype_(value_type)) return {};
    const auto stride = class_array_element_size_(entry);
    if (stride <= 0) return {};
    return ScanOperations(static_cast<const char*>(array) + array_header_bytes_,
                          static_cast<std::size_t>(count), static_cast<std::size_t>(stride),
                          field_get_offset_(hash), field_get_offset_(value), details);
}

}  // namespace single_window::adapters::sessions::dofus
