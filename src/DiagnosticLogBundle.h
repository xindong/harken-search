#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>

struct DiagLogSnapshot;

namespace aris::update {
struct PersistedUpdateState;
}

namespace HarkenSearch {

struct DiagnosticLogBuildLabels {
    std::string_view version;
    std::string_view buildId;
};

enum class DiagnosticLogBundleStatus {
    Written,
    InvalidRoot,
    EncodeFailed,
    WriteFailed,
    PublishFailed,
    NameUnavailable,
    PermissionDenied,
};

struct DiagnosticLogBundleResult {
    DiagnosticLogBundleStatus status = DiagnosticLogBundleStatus::EncodeFailed;
    std::filesystem::path path;
    bool empty = false;
};

// Synchronous worker API. The root is a local output directory; path is set
// only after successful publication. Labels, when supplied, are build data.
[[nodiscard]] DiagnosticLogBundleResult WriteDiagnosticLogBundle(
    const DiagLogSnapshot& snapshot, const std::filesystem::path& root,
    std::optional<DiagnosticLogBuildLabels> labels = std::nullopt) noexcept;

enum class DiagnosticBundleInputStatus { Included, Disabled, Missing, Unavailable };

struct DiagnosticSupportBundleResult {
    DiagnosticLogBundleResult archive;
    DiagnosticBundleInputStatus diagnostics = DiagnosticBundleInputStatus::Unavailable;
    DiagnosticBundleInputStatus updateState = DiagnosticBundleInputStatus::Unavailable;
};

[[nodiscard]] DiagnosticSupportBundleResult WriteDiagnosticSupportBundle(
    int64_t clickMs, const DiagLogSnapshot* snapshot,
    const aris::update::PersistedUpdateState& state, const std::filesystem::path& root,
    std::optional<DiagnosticLogBuildLabels> labels = std::nullopt) noexcept;

} // namespace HarkenSearch
