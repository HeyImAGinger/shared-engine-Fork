#include "Runtime/Adapters/Compatibility/Dofus/ProfileLoader.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "Runtime/Adapters/Compatibility/Dofus/ProfileSchemaValidator.h"
#include "Runtime/Adapters/Compatibility/Dofus/StrictJson.h"

namespace single_window::adapters::compatibility::dofus {

std::optional<EmbeddedProfilePayload> LoadEmbeddedProfileFromCurrentModule() noexcept {
#ifdef _WIN32
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&LoadEmbeddedProfileFromCurrentModule),
            &mod) ||
        mod == nullptr) {
        return std::nullopt;
    }
    constexpr std::size_t kMaxEmbeddedBytes = 4u * 1024u * 1024u;
    auto read_rc = [&](unsigned res_id) noexcept -> std::optional<std::string_view> {
        HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(res_id), MAKEINTRESOURCEW(10));
        if (res == nullptr) {
            return std::nullopt;
        }
        const DWORD sz = SizeofResource(mod, res);
        if (sz == 0u || static_cast<std::size_t>(sz) > kMaxEmbeddedBytes) {
            return std::nullopt;
        }
        HGLOBAL hglobal = LoadResource(mod, res);
        if (hglobal == nullptr) {
            return std::nullopt;
        }
        const void* ptr = LockResource(hglobal);
        if (ptr == nullptr) {
            return std::nullopt;
        }
        return std::string_view(static_cast<const char*>(ptr), static_cast<std::size_t>(sz));
    };
    const auto profile_bytes = read_rc(kEmbeddedProfileResourceId);
    const auto symbols_bytes = read_rc(kEmbeddedSymbolsResourceId);
    if (!profile_bytes.has_value() || !symbols_bytes.has_value()) {
        return std::nullopt;
    }
    return EmbeddedProfilePayload{*profile_bytes, *symbols_bytes};
#else
    return std::nullopt;
#endif
}

namespace {

bool IsPlausibleVersionDigits(std::string_view v) noexcept {
    if (v.size() < 5u || v.size() > 32u) return false;
    int dots = 0;
    for (char c : v) {
        if (c == '.') {
            ++dots;
        } else if (!std::isdigit(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return dots == 2 || dots == 3;
}

bool IsPlausibleUnityEngineVersion(std::string_view v) noexcept {
    if (v.size() < 6u || v.size() > 32u) return false;
    int dots = 0;
    bool has_letter = false;
    for (char c : v) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (c == '.') {
            ++dots;
        } else if (std::isalpha(uc)) {
            has_letter = true;
        } else if (!std::isdigit(uc)) {
            return false;
        }
    }
    return dots >= 2 && has_letter;
}

// Reads Unity's embedded engine version from `<DataDir>/globalgamemanagers` header
// (SerializedFile format >= 22 stores the null-terminated version string at offset 48,
// earlier formats at offset 20) without requiring platform version APIs.
std::optional<std::string> ReadInstalledEngineVersion(const std::filesystem::path& data_dir) {
    const auto ggm = data_dir / "globalgamemanagers";
    std::ifstream file(ggm, std::ios::binary);
    if (!file.is_open()) return std::nullopt;
    std::array<unsigned char, 128> hdr{};
    file.read(reinterpret_cast<char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
    const auto read_len = static_cast<std::size_t>(file.gcount());
    if (read_len < 32u) return std::nullopt;

    const std::uint32_t fmt_ver =
        (static_cast<std::uint32_t>(hdr[8]) << 24u) |
        (static_cast<std::uint32_t>(hdr[9]) << 16u) |
        (static_cast<std::uint32_t>(hdr[10]) << 8u) |
        static_cast<std::uint32_t>(hdr[11]);
    const std::size_t ver_off = (fmt_ver >= 22u) ? 48u : 20u;
    if (ver_off >= read_len) return std::nullopt;

    std::string ver;
    for (std::size_t i = ver_off; i < read_len && hdr[i] != 0u && ver.size() < 32u; ++i) {
        if (hdr[i] < 0x20u || hdr[i] >= 0x7Fu) return std::nullopt;
        ver.push_back(static_cast<char>(hdr[i]));
    }
    if (!IsPlausibleUnityEngineVersion(ver)) return std::nullopt;
    return ver;
}

constexpr std::size_t kMaxReleaseJsonBytes = 256u * 1024u;
constexpr std::size_t kMaxProfileFileBytes = 4u * 1024u * 1024u;

std::optional<std::string> ReadBoundedFile(
    const std::filesystem::path& path,
    std::size_t max_bytes) {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (!ec && sz > max_bytes) {
        return std::nullopt;
    }
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        return std::nullopt;
    }
    std::string content;
    if (!ec && sz > 0u) {
        content.reserve(static_cast<std::size_t>(sz));
    }
    std::array<char, 8192> chunk{};
    while (file.good()) {
        file.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const std::streamsize got = file.gcount();
        if (got <= 0) {
            break;
        }
        if (content.size() + static_cast<std::size_t>(got) > max_bytes) {
            return std::nullopt;
        }
        content.append(chunk.data(), static_cast<std::size_t>(got));
    }
    if (file.bad()) {
        return std::nullopt;
    }
    return content;
}

std::optional<std::string> ReadClientVersionFromReleaseJson(
    const std::filesystem::path& release_json_path) {
    const auto content = ReadBoundedFile(release_json_path, kMaxReleaseJsonBytes);
    if (!content.has_value()) return std::nullopt;
    const auto parsed = ParseStrictJson(*content);
    if (!parsed.Ok() || !parsed.root.IsObject()) return std::nullopt;
    const auto& obj = std::get<JsonObject>(parsed.root.value);

    const auto* ver_v = FindJsonField(obj, "version");
    if (ver_v == nullptr || !ver_v->IsString()) return std::nullopt;
    std::string ver = std::get<std::string>(ver_v->value);
    if (const auto us = ver.rfind('_'); us != std::string::npos) {
        ver = ver.substr(us + 1u);
    }
    if (!IsPlausibleVersionDigits(ver)) return std::nullopt;
    return ver;
}

std::optional<std::string> ReadInstalledClientVersion(const std::filesystem::path& client_root) {
    return ReadClientVersionFromReleaseJson(client_root / "release.json");
}

bool SameObservedFingerprint(
    const ClientFingerprint& a,
    const ClientFingerprint& b) noexcept {
    return a.client_version == b.client_version &&
           a.engine_version == b.engine_version &&
           a.assembly_sha256 == b.assembly_sha256 &&
           a.metadata_sha256 == b.metadata_sha256 &&
           a.player_sha256 == b.player_sha256 &&
           a.profile_provenance == b.profile_provenance &&
           a.catalog_revision == b.catalog_revision;
}

bool IsPlainEntry(const std::filesystem::path& path, std::filesystem::file_type expected) {
    std::error_code ec;
    if (std::filesystem::symlink_status(path, ec).type() != expected) return false;
#ifdef _WIN32
    // A junction can be reported as a directory by the standard library.
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
#endif
    return expected != std::filesystem::file_type::regular || std::filesystem::hard_link_count(path, ec) == 1u;
}

std::optional<std::vector<std::filesystem::path>> DiscoverProfileFiles(const std::filesystem::path& profiles_root) {
    using std::filesystem::file_type;
    if (!IsPlainEntry(profiles_root, file_type::directory)) return std::nullopt;
    std::vector<std::filesystem::path> paths;
    auto consider = [&](const std::filesystem::path& directory) {
        const auto candidate = directory / "profile.json";
        std::error_code error;
        const auto type = std::filesystem::symlink_status(candidate, error).type();
        if (type == file_type::not_found) return true;
        if (error || type != file_type::regular) return false;
        paths.push_back(candidate);
        return true;
    };
    if (!consider(profiles_root)) return std::nullopt;
    // A partial scan cannot establish that the matching profile is unique.
    std::error_code ec;
    std::filesystem::directory_iterator it(profiles_root, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        const auto type = it->symlink_status(ec).type();
        if (ec || type == file_type::symlink) return std::nullopt;
        if (type == file_type::directory &&
            (!IsPlainEntry(it->path(), file_type::directory) || !consider(it->path()))) return std::nullopt;
    }
    if (ec) return std::nullopt;
    std::sort(paths.begin(), paths.end());
    return paths;
}

std::optional<std::filesystem::path> FindUniqueIl2CppMetadataPath(
    const std::filesystem::path& client_root) {
    std::error_code ec;
    if (!std::filesystem::is_directory(client_root, ec)) {
        return std::nullopt;
    }
    std::optional<std::filesystem::path> found;
    for (const auto& entry : std::filesystem::directory_iterator(client_root, ec)) {
        if (ec) {
            break;
        }
        if (!entry.is_directory(ec)) {
            continue;
        }
        const std::string dir_name = entry.path().filename().string();
        if (dir_name.size() < 5u || dir_name.compare(dir_name.size() - 5u, 5u, "_Data") != 0) {
            continue;
        }
        const auto candidate = entry.path() / "il2cpp_data" / "Metadata" / "global-metadata.dat";
        if (std::filesystem::is_regular_file(candidate, ec)) {
            if (found.has_value()) {
                return std::nullopt;
            }
            found = candidate;
        }
    }
    return found;
}

}  // namespace

const char* ProfileLoadStatusName(ProfileLoadStatus status) noexcept {
    switch (status) {
        case ProfileLoadStatus::Loaded: return "Loaded";
        case ProfileLoadStatus::MissingRequiredObservation: return "MissingRequiredObservation";
        case ProfileLoadStatus::ProfileDirectoryNotFound: return "ProfileDirectoryNotFound";
        case ProfileLoadStatus::ProfileMissing: return "ProfileMissing";
        case ProfileLoadStatus::InvalidJson: return "InvalidJson";
        case ProfileLoadStatus::DuplicateJsonKey: return "DuplicateJsonKey";
        case ProfileLoadStatus::UnsupportedSchemaVersion: return "UnsupportedSchemaVersion";
        case ProfileLoadStatus::InvalidProfileField: return "InvalidProfileField";
        case ProfileLoadStatus::UnknownClientVersion: return "UnknownClientVersion";
        case ProfileLoadStatus::AssemblyHashMismatch: return "AssemblyHashMismatch";
        case ProfileLoadStatus::MetadataHashMismatch: return "MetadataHashMismatch";
        case ProfileLoadStatus::EngineVersionMismatch: return "EngineVersionMismatch";
        case ProfileLoadStatus::PlayerHashMismatch: return "PlayerHashMismatch";
        case ProfileLoadStatus::AmbiguousProfile: return "AmbiguousProfile";
        case ProfileLoadStatus::ProvenanceMismatch: return "ProvenanceMismatch";
        case ProfileLoadStatus::RevisionMismatch: return "RevisionMismatch";
        case ProfileLoadStatus::CatalogMissing: return "CatalogMissing";
        case ProfileLoadStatus::CatalogHashMismatch: return "CatalogHashMismatch";
        case ProfileLoadStatus::CatalogMetadataMismatch: return "CatalogMetadataMismatch";
        case ProfileLoadStatus::InvalidSymbolCatalog: return "InvalidSymbolCatalog";
        case ProfileLoadStatus::MissingMandatoryCapability: return "MissingMandatoryCapability";
        case ProfileLoadStatus::RuntimePlayabilityClaimRejected: return "RuntimePlayabilityClaimRejected";
        case ProfileLoadStatus::AlreadyLoadedDifferentClient: return "AlreadyLoadedDifferentClient";
    }
    return "Unknown";
}

core::diagnostics::CapabilityCheckResult ProfileLoadResult::ToReadinessResult() const {
    using core::diagnostics::CapabilityCheckResult;
    using core::diagnostics::ReadinessReason;

    CapabilityCheckResult out{};
    out.runtime_playability_verified = false;
    out.detail = detail;
    out.declared_mask = profile != nullptr ? profile->DeclaredCapabilitiesMask() : declared_mask;
    out.static_compatible_mask =
        profile != nullptr ? profile->EffectiveCapabilitiesMask() : available_mask;
    out.available_mask = 0u;
    out.missing_mandatory_mask = missing_mandatory_mask;
    out.unavailable_optional_mask = unavailable_optional_mask;

    if (Succeeded()) {
        out.precheck_admitted = true;
        out.reason = ReadinessReason::Admitted;
        return out;
    }

    out.precheck_admitted = false;
    switch (status) {
        case ProfileLoadStatus::MissingMandatoryCapability:
            out.reason = ReadinessReason::MissingMandatoryCapability;
            break;
        case ProfileLoadStatus::AmbiguousProfile:
        case ProfileLoadStatus::ProvenanceMismatch:
        case ProfileLoadStatus::RevisionMismatch:
            out.reason = ReadinessReason::AmbiguousConfiguration;
            break;
        case ProfileLoadStatus::MissingRequiredObservation:
        case ProfileLoadStatus::ProfileDirectoryNotFound:
        case ProfileLoadStatus::ProfileMissing:
        case ProfileLoadStatus::InvalidJson:
        case ProfileLoadStatus::DuplicateJsonKey:
        case ProfileLoadStatus::UnsupportedSchemaVersion:
        case ProfileLoadStatus::InvalidProfileField:
        case ProfileLoadStatus::CatalogMissing:
        case ProfileLoadStatus::InvalidSymbolCatalog:
        case ProfileLoadStatus::RuntimePlayabilityClaimRejected:
            out.reason = ReadinessReason::InvalidConfiguration;
            break;
        default:
            out.reason = ReadinessReason::CompatibilityRejected;
            break;
    }
    return out;
}

std::optional<std::string> ProfileLoader::ReadFileBytes(const std::filesystem::path& path) {
    if (!IsPlainEntry(path, std::filesystem::file_type::regular)) return std::nullopt;
    auto content = ReadBoundedFile(path, kMaxProfileFileBytes);
    if (!content.has_value()) {
        return std::nullopt;
    }
    ++file_read_count_;
    return content;
}

ProfileLoadResult ProfileLoader::LoadOnce(const ProfileLoadRequest& request) {
    return LoadOnceInternal(request, /*allow_absent_client_version=*/false);
}

ProfileLoadResult ProfileLoader::LoadOnceInternal(
    const ProfileLoadRequest& request,
    bool allow_absent_client_version) {
    if (cached_profile_ != nullptr) {
        ProfileLoadResult cached{};
        cached.runtime_playability_verified = false;
        if (request.profiles_root != cached_profiles_root_ ||
            !SameObservedFingerprint(request.observed, cached_observed_) ||
            request.required_mandatory_mask != cached_required_mask_) {
            cached.status = ProfileLoadStatus::AlreadyLoadedDifferentClient;
            cached.detail =
                "ProfileLoader already validated a different client/root/request for this host.";
            return cached;
        }
        cached.status = ProfileLoadStatus::Loaded;
        cached.detail = "Returned startup-validated immutable compatibility profile (zero disk reads).";
        cached.profile = cached_profile_;
        cached.declared_mask = cached_profile_->DeclaredCapabilitiesMask();
        cached.available_mask = cached_profile_->EffectiveCapabilitiesMask();
        cached.missing_mandatory_mask =
            request.required_mandatory_mask & ~cached_profile_->EffectiveCapabilitiesMask();
        cached.unavailable_optional_mask = cached_profile_->UnavailableOptionalMask();
        cached.discovered_candidates = cached_candidates_;
        cached.loaded_from_embedded = cached_from_embedded_;
        return cached;
    }

    ProfileLoadResult res = LoadAndValidateFromDisk(request, allow_absent_client_version);
    if (res.Succeeded()) {
        cached_profile_ = res.profile;
        cached_candidates_ = res.discovered_candidates;
        cached_profiles_root_ = request.profiles_root;
        cached_observed_ = request.observed;
        cached_required_mask_ = request.required_mandatory_mask;
        cached_from_embedded_ = res.loaded_from_embedded;
    }
    return res;
}

ProfileLoadResult ProfileLoader::LoadInstalledClientOnce(
    const InstalledClientLoadRequest& request) {
    if (cached_profile_ != nullptr) {
        ProfileLoadResult cached{};
        cached.runtime_playability_verified = false;
        if (!cached_from_installed_client_ ||
            request.client_root != cached_client_root_ ||
            request.profiles_root != cached_profiles_root_ ||
            request.required_mandatory_mask != cached_required_mask_) {
            cached.status = ProfileLoadStatus::AlreadyLoadedDifferentClient;
            cached.detail =
                "ProfileLoader already validated a different installed client/root for this host.";
            return cached;
        }
        cached.status = ProfileLoadStatus::Loaded;
        cached.detail =
            "Returned startup-validated immutable installed-client profile (zero disk reads).";
        cached.profile = cached_profile_;
        cached.declared_mask = cached_profile_->DeclaredCapabilitiesMask();
        cached.available_mask = cached_profile_->EffectiveCapabilitiesMask();
        cached.missing_mandatory_mask =
            request.required_mandatory_mask & ~cached_profile_->EffectiveCapabilitiesMask();
        cached.unavailable_optional_mask = cached_profile_->UnavailableOptionalMask();
        cached.discovered_candidates = cached_candidates_;
        cached.loaded_from_embedded = cached_from_embedded_;
        return cached;
    }

    ProfileLoadResult out{};
    out.runtime_playability_verified = false;
    out.unavailable_optional_mask = core::diagnostics::kOptionalCountersMask;

    const auto metadata_path = FindUniqueIl2CppMetadataPath(request.client_root);
    if (!metadata_path.has_value()) {
        out.status = ProfileLoadStatus::MissingRequiredObservation;
        out.detail = "Unable to locate a unique Unity IL2CPP global-metadata.dat under client_root.";
        return out;
    }
    const auto asm_sha = ComputeFileSha256Hex(request.client_root / "GameAssembly.dll");
    const auto meta_sha = ComputeFileSha256Hex(*metadata_path);
    const auto player_sha = ComputeFileSha256Hex(request.client_root / "UnityPlayer.dll");
    ++client_fingerprint_count_;
    if (!asm_sha.has_value() || !meta_sha.has_value() || !player_sha.has_value()) {
        out.status = ProfileLoadStatus::MissingRequiredObservation;
        out.detail = "Unable to hash installed client binaries for compatibility matching.";
        return out;
    }

    const auto data_dir = metadata_path->parent_path().parent_path().parent_path();
    const auto observed_client_ver = ReadInstalledClientVersion(request.client_root);
    const auto observed_engine_ver = ReadInstalledEngineVersion(data_dir);
    if (!observed_engine_ver.has_value()) {
        out.status = ProfileLoadStatus::MissingRequiredObservation;
        out.detail =
            "Unable to observe installed engine_version (globalgamemanagers) independently of candidate profiles.";
        return out;
    }

    // Match installed binaries strictly from client_root (three binary SHA-256 hashes +
    // globalgamemanagers engine_version, plus optional local release.json cross-check)
    // without depending on any external launcher metadata path.
    ProfileLoadRequest req{};
    req.profiles_root = request.profiles_root;
    if (observed_client_ver.has_value()) {
        req.observed.client_version = *observed_client_ver;
    }
    req.observed.engine_version = *observed_engine_ver;
    req.observed.assembly_sha256 = *asm_sha;
    req.observed.metadata_sha256 = *meta_sha;
    req.observed.player_sha256 = *player_sha;
    req.required_mandatory_mask = request.required_mandatory_mask;
    req.embedded_profile = request.embedded_profile;
    ProfileLoadResult res = LoadOnceInternal(req, /*allow_absent_client_version=*/!observed_client_ver.has_value());
    if (res.Succeeded()) {
        cached_from_installed_client_ = true;
        cached_client_root_ = request.client_root;
    }
    return res;
}

ProfileLoadResult ProfileLoader::LoadAndValidateFromDisk(
    const ProfileLoadRequest& request,
    bool allow_absent_client_version) {
    ProfileLoadResult out{};
    out.runtime_playability_verified = false;
    out.unavailable_optional_mask = core::diagnostics::kOptionalCountersMask;

    if ((!allow_absent_client_version && request.observed.client_version.empty()) ||
        request.observed.engine_version.empty() ||
        request.observed.assembly_sha256.empty() ||
        request.observed.metadata_sha256.empty()) {
        out.status = ProfileLoadStatus::MissingRequiredObservation;
        out.detail = "Observed client version, engine version, assembly SHA-256, and metadata SHA-256 are required.";
        return out;
    }
    if (!IsValidLowercaseSha256Hex(request.observed.assembly_sha256) ||
        !IsValidLowercaseSha256Hex(request.observed.metadata_sha256) ||
        (!request.observed.player_sha256.empty() &&
         !IsValidLowercaseSha256Hex(request.observed.player_sha256))) {
        out.status = ProfileLoadStatus::MissingRequiredObservation;
        out.detail = "Observed SHA-256 fingerprint must be 64 lowercase hexadecimal characters.";
        return out;
    }

    std::error_code ec;
    const bool has_disk_root =
        !request.profiles_root.empty() &&
        std::filesystem::exists(request.profiles_root, ec);
    if (!has_disk_root) {
        if (request.embedded_profile.has_value()) {
            return LoadAndValidateEmbedded(
                request, *request.embedded_profile, allow_absent_client_version);
        }
        out.status = ProfileLoadStatus::ProfileDirectoryNotFound;
        out.detail = "Compatibility profiles directory does not exist.";
        return out;
    }
    if (!std::filesystem::is_directory(request.profiles_root, ec)) {
        out.status = ProfileLoadStatus::ProfileDirectoryNotFound;
        out.detail = "Compatibility profiles directory does not exist.";
        return out;
    }

    const auto profile_paths = DiscoverProfileFiles(request.profiles_root);
    if (!profile_paths) {
        out.status = ProfileLoadStatus::InvalidProfileField;
        out.detail = "Incomplete or redirected profile directory.";
        return out;
    }
    if (profile_paths->empty()) {
        out.status = ProfileLoadStatus::ProfileMissing;
        out.detail = "No profile.json found under compatibility profiles root.";
        return out;
    }

    // Parse every discovered profile.json strictly so corrupt entries are never skipped silently.
    std::vector<ParsedProfileHeader> headers;
    headers.reserve(profile_paths->size());
    for (const auto& path : *profile_paths) {
        const auto bytes = ReadFileBytes(path);
        if (!bytes.has_value()) {
            out.status = ProfileLoadStatus::ProfileMissing;
            out.detail = "Unable to read profile.json.";
            return out;
        }
        ++json_parse_count_;
        const JsonParseOutcome parsed = ParseStrictJson(*bytes);
        if (!parsed.Ok()) {
            out.status = parsed.error == JsonErrorKind::DuplicateKey
                ? ProfileLoadStatus::DuplicateJsonKey
                : ProfileLoadStatus::InvalidJson;
            out.detail = parsed.detail;
            return out;
        }

        ParsedProfileHeader header{};
        std::string field_err;
        const ProfileLoadStatus field_st = ValidateProfileJson(parsed.root, path.parent_path(), header, field_err);
        if (field_st != ProfileLoadStatus::Loaded) {
            out.status = field_st;
            out.detail = std::move(field_err);
            return out;
        }

        CatalogCandidate cand{};
        cand.provenance = header.provenance;
        cand.catalog_revision = header.catalog_revision;
        cand.assembly_sha256 = header.assembly_sha256;
        cand.metadata_sha256 = header.metadata_sha256;
        cand.symbols_digest = header.symbols_sha256;
        out.discovered_candidates.push_back(std::move(cand));
        headers.push_back(std::move(header));
    }

    std::vector<const ParsedProfileHeader*> fingerprint_matched;
    std::vector<const ParsedProfileHeader*> version_matches;
    bool any_assembly_match = false;
    bool any_metadata_match = false;
    for (const auto& h : headers) {
        const bool asm_ok = (h.assembly_sha256 == request.observed.assembly_sha256);
        const bool meta_ok = (h.metadata_sha256 == request.observed.metadata_sha256);
        const bool player_ok =
            h.unity_player_sha256.empty() || request.observed.player_sha256.empty() ||
            h.unity_player_sha256 == request.observed.player_sha256;
        if (asm_ok) any_assembly_match = true;
        if (asm_ok && meta_ok) any_metadata_match = true;
        if (asm_ok && meta_ok && player_ok) {
            fingerprint_matched.push_back(&h);
        }
        if (!request.observed.client_version.empty() &&
            h.client_version == request.observed.client_version) {
            version_matches.push_back(&h);
        }
    }
    if (request.observed.profile_provenance.empty() && fingerprint_matched.size() > 1u) {
        out.status = ProfileLoadStatus::AmbiguousProfile;
        out.detail = "Multiple compatibility profiles match the installed client fingerprints.";
        return out;
    }

    const std::vector<const ParsedProfileHeader*>* base_candidates = nullptr;
    if (allow_absent_client_version && request.observed.client_version.empty()) {
        if (fingerprint_matched.empty()) {
            if (!any_assembly_match) {
                out.status = ProfileLoadStatus::AssemblyHashMismatch;
                out.detail = "Observed GameAssembly.dll SHA-256 does not match any compatibility profile.";
            } else if (!any_metadata_match) {
                out.status = ProfileLoadStatus::MetadataHashMismatch;
                out.detail = "Observed global-metadata.dat SHA-256 does not match any compatibility profile.";
            } else {
                out.status = ProfileLoadStatus::PlayerHashMismatch;
                out.detail = "Observed UnityPlayer.dll SHA-256 does not match any compatibility profile.";
            }
            return out;
        }
        base_candidates = &fingerprint_matched;
    } else {
        if (version_matches.empty()) {
            out.status = ProfileLoadStatus::UnknownClientVersion;
            out.detail = "No compatibility profile matches the observed client version.";
            return out;
        }
        base_candidates = &version_matches;
    }

    std::vector<const ParsedProfileHeader*> selected_candidates;
    if (!request.observed.profile_provenance.empty()) {
        for (const auto* h : *base_candidates) {
            if (h->provenance == request.observed.profile_provenance) {
                selected_candidates.push_back(h);
            }
        }
        if (selected_candidates.empty()) {
            out.status = ProfileLoadStatus::ProvenanceMismatch;
            out.detail = "No profile matches the requested provenance for this client version.";
            return out;
        }
    } else {
        selected_candidates = *base_candidates;
    }

    if (selected_candidates.size() > 1u) {
        out.status = ProfileLoadStatus::AmbiguousProfile;
        out.detail = "Multiple compatibility profiles match without unique provenance selection; refusing merge or fallback.";
        return out;
    }

    const ParsedProfileHeader& chosen = *selected_candidates[0];
    if (request.observed.assembly_sha256 != chosen.assembly_sha256) {
        out.status = ProfileLoadStatus::AssemblyHashMismatch;
        out.detail = "Observed GameAssembly.dll SHA-256 does not match profile.";
        return out;
    }
    if (request.observed.metadata_sha256 != chosen.metadata_sha256) {
        out.status = ProfileLoadStatus::MetadataHashMismatch;
        out.detail = "Observed global-metadata.dat SHA-256 does not match profile.";
        return out;
    }
    if (request.observed.engine_version != chosen.engine_version) {
        out.status = ProfileLoadStatus::EngineVersionMismatch;
        out.detail = "Observed Unity engine version does not match profile.";
        return out;
    }
    if (!chosen.unity_player_sha256.empty() &&
        !request.observed.player_sha256.empty() &&
        request.observed.player_sha256 != chosen.unity_player_sha256) {
        out.status = ProfileLoadStatus::PlayerHashMismatch;
        out.detail = "Observed UnityPlayer.dll SHA-256 does not match profile.";
        return out;
    }
    if (!request.observed.catalog_revision.empty() &&
        request.observed.catalog_revision != chosen.catalog_revision) {
        out.status = ProfileLoadStatus::RevisionMismatch;
        out.detail = "Observed catalog revision does not match profile.";
        return out;
    }

    const std::filesystem::path symbols_path = chosen.directory / chosen.symbols_file;
    if (!std::filesystem::is_regular_file(symbols_path, ec)) {
        out.status = ProfileLoadStatus::CatalogMissing;
        out.detail = "Referenced symbols catalog file is missing.";
        return out;
    }

    const auto symbols_bytes = ReadFileBytes(symbols_path);
    if (!symbols_bytes.has_value()) {
        out.status = ProfileLoadStatus::CatalogMissing;
        out.detail = "Unable to read referenced symbols catalog file.";
        return out;
    }

    return ValidateChosenProfileAndSymbols(
        request, chosen, *symbols_bytes, /*loaded_from_embedded=*/false, std::move(out));
}

ProfileLoadResult ProfileLoader::LoadAndValidateEmbedded(
    const ProfileLoadRequest& request,
    const EmbeddedProfilePayload& embedded,
    bool allow_absent_client_version) {
    ProfileLoadResult out{};
    out.runtime_playability_verified = false;
    out.unavailable_optional_mask = core::diagnostics::kOptionalCountersMask;

    if (embedded.profile_json.empty() || embedded.profile_json.size() > kMaxProfileFileBytes) {
        out.status = ProfileLoadStatus::ProfileMissing;
        out.detail = "Embedded profile.json payload is missing or exceeds size limit.";
        return out;
    }
    if (embedded.symbols_json.empty() || embedded.symbols_json.size() > kMaxProfileFileBytes) {
        out.status = ProfileLoadStatus::CatalogMissing;
        out.detail = "Embedded symbols.json payload is missing or exceeds size limit.";
        return out;
    }

    ++json_parse_count_;
    const JsonParseOutcome parsed = ParseStrictJson(embedded.profile_json);
    if (!parsed.Ok()) {
        out.status = parsed.error == JsonErrorKind::DuplicateKey
            ? ProfileLoadStatus::DuplicateJsonKey
            : ProfileLoadStatus::InvalidJson;
        out.detail = parsed.detail;
        return out;
    }

    ParsedProfileHeader chosen{};
    std::string field_err;
    const ProfileLoadStatus field_st = ValidateProfileJson(parsed.root, {}, chosen, field_err);
    if (field_st != ProfileLoadStatus::Loaded) {
        out.status = field_st;
        out.detail = std::move(field_err);
        return out;
    }

    CatalogCandidate cand{};
    cand.provenance = chosen.provenance;
    cand.catalog_revision = chosen.catalog_revision;
    cand.assembly_sha256 = chosen.assembly_sha256;
    cand.metadata_sha256 = chosen.metadata_sha256;
    cand.symbols_digest = chosen.symbols_sha256;
    out.discovered_candidates.push_back(std::move(cand));

    if ((!allow_absent_client_version || !request.observed.client_version.empty()) &&
        chosen.client_version != request.observed.client_version) {
        out.status = ProfileLoadStatus::UnknownClientVersion;
        out.detail = "Embedded compatibility profile does not match the observed client version.";
        return out;
    }
    if (!request.observed.profile_provenance.empty() &&
        chosen.provenance != request.observed.profile_provenance) {
        out.status = ProfileLoadStatus::ProvenanceMismatch;
        out.detail = "Embedded profile does not match the requested provenance for this client version.";
        return out;
    }
    if (request.observed.assembly_sha256 != chosen.assembly_sha256) {
        out.status = ProfileLoadStatus::AssemblyHashMismatch;
        out.detail = "Observed GameAssembly.dll SHA-256 does not match embedded profile.";
        return out;
    }
    if (request.observed.metadata_sha256 != chosen.metadata_sha256) {
        out.status = ProfileLoadStatus::MetadataHashMismatch;
        out.detail = "Observed global-metadata.dat SHA-256 does not match embedded profile.";
        return out;
    }
    if (request.observed.engine_version != chosen.engine_version) {
        out.status = ProfileLoadStatus::EngineVersionMismatch;
        out.detail = "Observed Unity engine version does not match embedded profile.";
        return out;
    }
    if (!chosen.unity_player_sha256.empty() &&
        !request.observed.player_sha256.empty() &&
        request.observed.player_sha256 != chosen.unity_player_sha256) {
        out.status = ProfileLoadStatus::PlayerHashMismatch;
        out.detail = "Observed UnityPlayer.dll SHA-256 does not match embedded profile.";
        return out;
    }
    if (!request.observed.catalog_revision.empty() &&
        request.observed.catalog_revision != chosen.catalog_revision) {
        out.status = ProfileLoadStatus::RevisionMismatch;
        out.detail = "Observed catalog revision does not match embedded profile.";
        return out;
    }

    return ValidateChosenProfileAndSymbols(
        request, chosen, embedded.symbols_json, /*loaded_from_embedded=*/true, std::move(out));
}

ProfileLoadResult ProfileLoader::ValidateChosenProfileAndSymbols(
    const ProfileLoadRequest& request,
    const ParsedProfileHeader& chosen,
    std::string_view symbols_bytes,
    bool loaded_from_embedded,
    ProfileLoadResult out) {
    if (ComputeSha256Hex(symbols_bytes) != chosen.symbols_sha256) {
        out.status = ProfileLoadStatus::CatalogHashMismatch;
        out.detail = "symbols.json SHA-256 does not match profile.json symbols_sha256 (altered or stale catalog).";
        return out;
    }

    ++json_parse_count_;
    const JsonParseOutcome sym_parsed = ParseStrictJson(symbols_bytes);
    if (!sym_parsed.Ok()) {
        out.status = sym_parsed.error == JsonErrorKind::DuplicateKey
            ? ProfileLoadStatus::DuplicateJsonKey
            : ProfileLoadStatus::InvalidJson;
        out.detail = sym_parsed.detail;
        return out;
    }

    std::array<SymbolBinding, kSemanticSymbolCount> bindings{};
    std::vector<StaticIsolationClassSpec> static_isolation{};
    SharedOptionsCatalogSpec shared_options{};
    std::string sym_err;
    const ProfileLoadStatus sym_status = ValidateSymbolsJson(
        sym_parsed.root,
        chosen,
        bindings,
        static_isolation,
        shared_options,
        sym_err);
    if (sym_status != ProfileLoadStatus::Loaded) {
        out.status = sym_status;
        out.detail = std::move(sym_err);
        return out;
    }

    if (core::diagnostics::HasCapability(chosen.declared_mandatory_mask,
            core::diagnostics::CapabilityId::SecondaryCompositorIsolation)) {
        if (static_isolation.empty()) {
            out.status = ProfileLoadStatus::InvalidSymbolCatalog;
            out.detail = "Secondary compositor isolation requires a non-empty isolation table.";
            return out;
        }
        if (!shared_options.Present()) {
            out.status = ProfileLoadStatus::InvalidSymbolCatalog;
            out.detail = "Secondary compositor isolation requires a non-empty shared_options catalog.";
            return out;
        }
    }
    ValidatedSymbolCatalog catalog(std::move(bindings));
    const std::uint32_t declared_mask = chosen.declared_mandatory_mask | chosen.declared_optional_mask;
    const std::uint32_t static_compatible = ComputeStaticCompatibleCapabilities(declared_mask, catalog);
    const std::uint32_t missing_mandatory =
        (request.required_mandatory_mask | chosen.declared_mandatory_mask) & ~static_compatible;
    const std::uint32_t unavailable_optional =
        core::diagnostics::kOptionalCountersMask & ~static_compatible;

    out.declared_mask = declared_mask;
    out.available_mask = static_compatible;
    out.missing_mandatory_mask = missing_mandatory;
    out.unavailable_optional_mask = unavailable_optional;

    if (missing_mandatory != 0u) {
        out.status = ProfileLoadStatus::MissingMandatoryCapability;
        out.detail = "One or more mandatory capabilities or required semantic symbols are missing.";
        return out;
    }

    ValidatedProfileData data{};
    data.schema_version = chosen.schema_version;
    data.client_version = chosen.client_version;
    data.engine_version = chosen.engine_version;
    data.assembly_sha256 = chosen.assembly_sha256;
    data.metadata_sha256 = chosen.metadata_sha256;
    data.unity_player_sha256 = chosen.unity_player_sha256;
    data.provenance = chosen.provenance;
    data.catalog_revision = chosen.catalog_revision;
    data.symbols_file = chosen.symbols_file;
    data.symbols_sha256 = chosen.symbols_sha256;
    data.declared_capabilities_mask = declared_mask;
    data.effective_capabilities_mask = static_compatible;
    data.unavailable_optional_mask = unavailable_optional;
    data.static_only = chosen.static_only;
    data.symbols = std::move(catalog);
    data.static_isolation = std::move(static_isolation);
    data.shared_options = std::move(shared_options);

    out.profile = std::make_shared<const ValidatedCompatibilityProfile>(std::move(data));
    out.status = ProfileLoadStatus::Loaded;
    out.loaded_from_embedded = loaded_from_embedded;
    out.detail = unavailable_optional == 0u
        ? "Versioned compatibility profile and symbol catalog validated (static precheck only)."
        : "Versioned compatibility profile validated; optional diagnostic counters unavailable (static precheck only).";
    return out;
}

}  // namespace single_window::adapters::compatibility::dofus
