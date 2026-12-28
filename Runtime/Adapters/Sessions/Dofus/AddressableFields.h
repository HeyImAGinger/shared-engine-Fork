#pragma once

#include <string>

namespace single_window::adapters::sessions::dofus {

// Projected once from the validated catalog for this host.
struct AddressableFields {
    std::string instance;
    std::string manager;
    std::string operation_cache;
    std::string status;
    std::string progress_callback;
    std::string delegate_target;
    std::string request;
    std::string request_owner;
    std::string request_namespace;
    std::string bundle_request;
    std::string bundle_owner;
    std::string bundle_namespace;
    std::string completion_callback;
    std::string result_handles;
    std::string handle_operation;
    std::string handle_version;
    std::string operation_version;
    std::string reference_count;
    std::string entries;
    std::string count;
    std::string hash;
    std::string key;
    std::string value;
    std::string free_count;

    bool Complete() const noexcept {
        return !instance.empty() &&
               !manager.empty() &&
               !operation_cache.empty() &&
               !status.empty() &&
               !progress_callback.empty() &&
               !delegate_target.empty() &&
               !request.empty() &&
               !request_owner.empty() &&
               !bundle_request.empty() &&
               !bundle_owner.empty() &&
               !completion_callback.empty() &&
               !result_handles.empty() &&
               !handle_operation.empty() &&
               !handle_version.empty() &&
               !operation_version.empty() &&
               !reference_count.empty() &&
               !entries.empty() &&
               !count.empty() &&
               !hash.empty() &&
               !key.empty() &&
               !value.empty() &&
               !free_count.empty();
    }
};

}  // namespace single_window::adapters::sessions::dofus
