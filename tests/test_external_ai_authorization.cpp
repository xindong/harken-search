#include "ExternalAiAuthorization.h"
#include "ExternalAiAuthorizationStore.h"
#include "platform/filesystem.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>
#include <string>

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <unistd.h>
#endif

namespace {

namespace fs = std::filesystem;
using HarkenSearch::ExternalAiAccess;
using HarkenSearch::ExternalAiAuthorization;
using HarkenSearch::ExternalAiCapability;

std::string ReadText(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

int failures = 0;

void Check(bool condition, const char* description)
{
    std::cout << (condition ? "PASS: " : "FAIL: ") << description << '\n';
    failures += !condition;
}

ExternalAiAuthorization ParseOk(const std::string& json)
{
    ExternalAiAuthorization authorization;
    std::string error;
    const bool ok = ExternalAiAuthorization::Parse(json, authorization, error);
    Check(ok, ("parse: " + json.substr(0, 60)).c_str());
    if (!ok) {
        std::cout << "  error: " << error << '\n';
    }
    return authorization;
}

bool ParseRejected(const std::string& json)
{
    ExternalAiAuthorization authorization;
    std::string error;
    return !ExternalAiAuthorization::Parse(json, authorization, error) && !error.empty();
}

std::string Escape(const std::string& value)
{
    std::string escaped;
    for (const char unit : value) {
        if (unit == '\\' || unit == '"') {
            escaped.push_back('\\');
        }
        escaped.push_back(unit);
    }
    return escaped;
}

std::string Document(const std::string& root, const std::string& capabilities, bool enabled = true,
    bool sample = false, const std::string& libraryId = "library-a", const std::string& rootsJson = "")
{
    const std::string roots = rootsJson.empty() ? "[\"" + Escape(root) + "\"]" : rootsJson;
    return std::string("{\"libraryId\":\"") + libraryId + "\",\"enabled\":" + (enabled ? "true" : "false") +
        ",\"sampleLibrary\":" + (sample ? "true" : "false") + ",\"roots\":" + roots +
        ",\"capabilities\":" + capabilities + "}";
}

#ifdef __APPLE__
void CheckAuthorizationPaths(const fs::path& directory, const fs::path& regular,
    const HarkenSearch::ExternalAiSettings& stored)
{
    namespace fileSystem = Platform::FileSystem;
    using fileSystem::FilePathKind;
    using fileSystem::PathLinkMode;
    const auto missing = directory / "missing.json";
    const auto live = directory / "live.json";
    const auto dangling = directory / "dangling.json";
    const auto loop = directory / "loop.json";
    const auto malformed = directory / "malformed.json";
    const auto unreadable = directory / "unreadable.json";
    const auto badParent = regular / "child.json";
    fs::create_symlink(regular.filename(), live);
    fs::create_symlink(missing.filename(), dangling);
    fs::create_symlink(loop.filename(), loop);
    std::ofstream(malformed) << "{";
    fs::copy_file(regular, unreadable);

    const auto hasKinds = [](const fs::path& source, FilePathKind entry, FilePathKind target) {
        return fileSystem::QueryFilePathKind(source.u8string(), PathLinkMode::NoFollow) == entry &&
            fileSystem::QueryFilePathKind(source.u8string(), PathLinkMode::Follow) == target;
    };
    Check(hasKinds(missing, FilePathKind::Missing, FilePathKind::Missing), "path: absent on both axes");
    Check(hasKinds(live, FilePathKind::Symlink, FilePathKind::RegularFile), "path: live link and regular target");
    Check(hasKinds(dangling, FilePathKind::Symlink, FilePathKind::Missing), "path: dangling link and missing target");
    Check(hasKinds(loop, FilePathKind::Symlink, FilePathKind::Error), "path: link loop and failed target lookup");
    Check(hasKinds(directory, FilePathKind::Other, FilePathKind::Other), "path: existing directory");
    Check(hasKinds(badParent, FilePathKind::Error, FilePathKind::Error), "path: invalid parent is not absence");

    const auto load = [&](const fs::path& source, bool ok, bool entry, bool enabled, const char* expectedError) {
        auto settings = stored;
        std::string error;
        bool existed = !entry;
        return HarkenSearch::LoadExternalAiSettings(source.u8string(), stored.libraryId, settings, error, &existed) == ok &&
            existed == entry && settings.enabled == enabled && (expectedError ? error == expectedError : !error.empty());
    };
    constexpr auto notReadable = "authorization document is not a readable file";
    Check(load(missing, true, false, false, ""), "store: only absent entries get optional defaults");
    Check(load(live, true, true, true, ""), "store: reads a valid linked permission document");
    Check(load(dangling, false, true, false, notReadable), "store: rejects a dangling link without masking its entry");
    Check(load(loop, false, true, false, notReadable), "store: rejects a link loop without masking its entry");
    Check(load(directory, false, true, false, notReadable), "store: rejects a directory");
    Check(load(badParent, false, false, false, notReadable), "store: rejects a lookup error despite existed=false");
    Check(load(malformed, false, true, false, nullptr), "store: readable data can still fail parsing");

    if (geteuid() != 0) {
        fs::permissions(unreadable, fs::perms::none, fs::perm_options::replace);
        Check(hasKinds(unreadable, FilePathKind::RegularFile, FilePathKind::RegularFile) &&
                load(unreadable, false, true, false, "authorization document could not be read"),
            "store: a regular file can still be unreadable");
        fs::permissions(unreadable, fs::perms::owner_read, fs::perm_options::replace);
    }

    const auto publishTarget = directory / "publish-target";
    const auto sentinel = publishTarget / "keep";
    fs::create_directory(publishTarget);
    std::ofstream(sentinel) << "keep";
    std::string error;
    Check(!HarkenSearch::SaveExternalAiSettings(publishTarget.u8string(), stored, error) &&
            error == "authorization document could not be replaced atomically" && ReadText(sentinel) == "keep" &&
            !fs::exists(directory / "publish-target.pending"),
        "store: failed publish preserves the destination and removes the staged file");
}
#endif

}  // namespace

int main(int argc, char** argv)
{
    fs::path scratch = argc > 1 ? fs::u8path(argv[1]) : fs::current_path();
    const auto serial = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path base = scratch / ("external-ai-authorization-" + std::to_string(serial));
    const fs::path root = base / "Sfx";
    const fs::path prefixTwin = base / "Sfx2";
    const fs::path outside = base / "Elsewhere";
    fs::create_directories(root / "wind");
    fs::create_directories(prefixTwin / "wind");
    fs::create_directories(outside / "wind");

    const auto rootText = root.u8string();
    const auto prefixText = prefixTwin.u8string();
    const auto outsideText = outside.u8string();
    const auto insideFile = (root / "wind" / "door.wav").u8string();
    const auto prefixFile = (prefixTwin / "wind" / "door.wav").u8string();
    const auto outsideFile = (outside / "wind" / "door.wav").u8string();

    const std::string allRead = "{\"searchAudio\":\"read\",\"findSimilar\":\"read\",\"findFolders\":\"read\","
        "\"readFileName\":\"read\",\"readMetadata\":\"read\",\"editMetadata\":\"none\","
        "\"aiNamingMetadata\":\"read\"}";

    const auto allowed = ParseOk(Document(rootText, allRead));
    Check(allowed.enabled() && allowed.libraryId() == "library-a", "parsed switch and library identity");
    Check(allowed.Authorize(ExternalAiCapability::SearchAudio, "library-a", insideFile) == ExternalAiAccess::ReadOnly,
        "granted root returns read-only");
    Check(allowed.Authorize(ExternalAiCapability::AiNamingMetadata, "library-a", insideFile) == ExternalAiAccess::ReadOnly,
        "AI naming and tagging permission is independently scoped");
    Check(allowed.Authorize(ExternalAiCapability::SearchAudio, "library-a", rootText) == ExternalAiAccess::ReadOnly,
        "root itself is inside the grant");
    Check(allowed.Authorize(ExternalAiCapability::SearchAudio, "library-a", prefixFile) == ExternalAiAccess::Denied,
        "shared name prefix is not inside the root");
    Check(allowed.Authorize(ExternalAiCapability::SearchAudio, "library-a", outsideFile) == ExternalAiAccess::Denied,
        "sibling directory is denied");
    Check(allowed.Authorize(ExternalAiCapability::SearchAudio, "library-a", "") == ExternalAiAccess::Denied,
        "library-wide query without a target is denied");
    Check(allowed.Authorize(ExternalAiCapability::SearchAudio, "library-a", "wind/door.wav") == ExternalAiAccess::Denied,
        "relative path is denied");
    Check(allowed.Authorize(ExternalAiCapability::SearchAudio, "library-a", rootText + "/../Elsewhere/wind/door.wav") ==
            ExternalAiAccess::Denied,
        "traversal out of the root is denied");
    Check(allowed.Authorize(ExternalAiCapability::SearchAudio, "library-b", insideFile) == ExternalAiAccess::Denied,
        "another library identity is denied");

    // A directory the user added but did not tick stays in the document and
    // grants nothing; the ticked sibling keeps working.
    const std::string tickedRoots = "[{\"path\":\"" + Escape(rootText) + "\",\"enabled\":true}," +
        "{\"path\":\"" + Escape(prefixTwin.u8string()) + "\",\"enabled\":false}]";
    const auto partlyTicked = ParseOk(Document(rootText, allRead, true, false, "library-a", tickedRoots));
    Check(partlyTicked.roots().size() == 2, "unticked directory stays in the document");
    Check(partlyTicked.Authorize(ExternalAiCapability::SearchAudio, "library-a", insideFile) == ExternalAiAccess::ReadOnly,
        "ticked directory still grants");
    Check(partlyTicked.Authorize(ExternalAiCapability::SearchAudio, "library-a", prefixFile) == ExternalAiAccess::Denied,
        "unticked directory is not authorized");
    const std::string allUnticked = "[{\"path\":\"" + Escape(rootText) + "\",\"enabled\":false}]";
    const auto nothingTicked = ParseOk(Document(rootText, allRead, true, false, "library-a", allUnticked));
    Check(nothingTicked.Authorize(ExternalAiCapability::SearchAudio, "library-a", insideFile) == ExternalAiAccess::Denied,
        "no ticked directory denies every capability");

    const auto legacy = ParseOk(Document(rootText, allRead));
    Check(legacy.roots().size() == 1 && legacy.roots().front().enabled,
        "legacy string roots still count as ticked");

    const auto disabled = ParseOk(Document(rootText, allRead, false));
    Check(disabled.Authorize(ExternalAiCapability::FindFolders, "library-a", rootText) == ExternalAiAccess::Denied,
        "switch off denies every capability");

    const auto noRoots = ParseOk(Document(rootText, allRead, true, false, "library-a", "[]"));
    Check(noRoots.Authorize(ExternalAiCapability::ReadMetadata, "library-a", insideFile) == ExternalAiAccess::Denied,
        "no ticked directory denies access");

    const auto separateReads = ParseOk(Document(rootText,
        "{\"readFileName\":\"read\",\"readMetadata\":\"none\",\"editMetadata\":\"edit\"}"));
    Check(separateReads.Authorize(ExternalAiCapability::ReadFileName, "library-a", insideFile) ==
            ExternalAiAccess::ReadOnly,
        "file name read stays independent");
    Check(separateReads.Authorize(ExternalAiCapability::ReadMetadata, "library-a", insideFile) == ExternalAiAccess::Denied,
        "metadata read stays closed when only file names are granted");
    Check(separateReads.Authorize(ExternalAiCapability::EditMetadata, "library-a", insideFile) ==
            ExternalAiAccess::Editable,
        "metadata edit is granted only when configured");

    const auto reversedReads = ParseOk(Document(rootText, "{\"readFileName\":\"none\",\"readMetadata\":\"read\"}"));
    Check(reversedReads.Authorize(ExternalAiCapability::ReadFileName, "library-a", insideFile) == ExternalAiAccess::Denied,
        "file name read can be closed while metadata stays readable");

    const auto sample = ParseOk(Document(rootText, "{\"editMetadata\":\"edit\"}", true, true));
    Check(sample.Authorize(ExternalAiCapability::EditMetadata, "library-a", insideFile) == ExternalAiAccess::ReadOnly,
        "sample library never becomes editable");

    const auto revoked = ParseOk(Document(rootText, "{\"searchAudio\":\"read\",\"editMetadata\":\"none\"}"));
    Check(revoked.Authorize(ExternalAiCapability::EditMetadata, "library-a", insideFile) == ExternalAiAccess::Denied,
        "lowered capability applies to the next request");

    const auto shrunk = ParseOk(Document(rootText, "{\"searchAudio\":\"read\"}", true, false, "library-a",
        "[\"" + Escape(prefixText) + "\"]"));
    Check(shrunk.Authorize(ExternalAiCapability::SearchAudio, "library-a", insideFile) == ExternalAiAccess::Denied,
        "removing a root revokes it immediately");

    Check(ParseRejected("{\"libraryId\":\"a\"}"), "missing enabled is rejected");
    Check(ParseRejected("{\"libraryId\":\"\",\"enabled\":true}"), "empty library id is rejected");
    Check(ParseRejected(Document(rootText, "{\"searchAudio\":\"write\"}")), "unknown access level is rejected");
    Check(ParseRejected(Document(rootText, "{\"searchAudioo\":\"read\"}")), "misspelled capability is rejected");
    Check(ParseRejected(Document(rootText, "{}", true, false, "library-a", "[\"\"]")), "empty root is rejected");
    Check(ParseRejected("{\"libraryId\":\"a\",\"enabled\":true,\"rootz\":[]}"), "unknown field is rejected");

    // --- Per-library document store used by the settings page ---
    const std::string settingsDir = (base / "settings-root").u8string();
    const std::string libraryIdText = "0123456789abcdef0123456789abcdef";
    const std::string libraryPath = HarkenSearch::ExternalAiSettingsPath(settingsDir, libraryIdText);
    Check(!libraryPath.empty() && libraryPath.find("external-ai") != std::string::npos &&
            libraryPath.size() > 5 && libraryPath.substr(libraryPath.size() - 5) == ".json",
        "settings path places the document under external-ai/<library>.json");
    Check(HarkenSearch::ExternalAiSettingsPath(settingsDir, "../escape").empty(),
        "settings path refuses an identity that is not a plain file name");
    Check(HarkenSearch::ExternalAiSettingsPath("", "library-a").empty(), "settings path needs a settings directory");

    HarkenSearch::ExternalAiSettings defaultSettings;
    defaultSettings.libraryId = libraryIdText;
    std::string storeError;
    bool existed = true;
    Check(HarkenSearch::LoadExternalAiSettings(libraryPath, libraryIdText, defaultSettings, storeError, &existed),
        "missing document loads as a usable default");
    Check(!existed && !defaultSettings.enabled && defaultSettings.roots.empty(),
        "a library without a document starts disabled with no ticked directory");
    for (const auto capability : HarkenSearch::ExternalAiCapabilities) {
        Check(defaultSettings.capability(capability) == ExternalAiAccess::Denied,
            "a library without a document keeps every capability closed");
    }

    // The write bridge needs a secret the connector can only obtain by reading
    // the document the user saved. It is generated once and then kept.
    {
        HarkenSearch::ExternalAiSettings tokenSettings;
        tokenSettings.libraryId = libraryIdText;
        tokenSettings.enabled = true;
        const fs::path tokenPath = base / "token-document.json";
        std::string tokenError;
        Check(HarkenSearch::SaveExternalAiSettings(tokenPath.u8string(), tokenSettings, tokenError),
            "saving a document without a token succeeds");
        const std::string saved = ReadText(tokenPath);
        const auto tokenAt = saved.find("bridgeToken");
        Check(tokenAt != std::string::npos, "saved document carries a bridge token");
        HarkenSearch::ExternalAiSettings reloaded;
        Check(HarkenSearch::ParseExternalAiSettings(saved, libraryIdText, reloaded, tokenError),
            "document with bridge token parses");
        Check(reloaded.bridgeToken.size() == 64, "bridge token is 32 bytes of hex");
        reloaded.enabled = false;
        Check(HarkenSearch::SaveExternalAiSettings(tokenPath.u8string(), reloaded, tokenError),
            "resaving keeps the document writable");
        HarkenSearch::ExternalAiSettings keeps;
        Check(HarkenSearch::ParseExternalAiSettings(ReadText(tokenPath), libraryIdText, keeps, tokenError) &&
                keeps.bridgeToken == reloaded.bridgeToken,
            "resaving does not rotate the bridge token");
        HarkenSearch::ExternalAiAuthorization legacy;
        std::string legacyError;
        Check(HarkenSearch::ExternalAiAuthorization::Parse(Document(rootText, allRead), legacy, legacyError) &&
                legacy.bridgeToken().empty(),
            "legacy document without a bridge token still parses");
    }

    HarkenSearch::ExternalAiSettings stored;
    stored.libraryId = libraryIdText;
    stored.enabled = true;
    stored.roots = {{rootText, true}, {prefixText, false}};
    stored.capabilities[0] = ExternalAiAccess::ReadOnly;
    stored.capabilities[1] = ExternalAiAccess::ReadOnly;
    stored.capabilities[3] = ExternalAiAccess::ReadOnly;
    stored.capabilities[5] = ExternalAiAccess::Editable;
    // Fixed token so the on-disk bytes can be compared with the serializer.
    stored.bridgeToken = std::string(64, 'a');
    stored.capabilities[6] = ExternalAiAccess::ReadOnly;

    const std::string serialized = HarkenSearch::SerializeExternalAiSettings(stored);
    HarkenSearch::ExternalAiSettings reparsed;
    Check(!serialized.empty() &&
            HarkenSearch::ParseExternalAiSettings(serialized, libraryIdText, reparsed, storeError),
        "serialized document parses back for the same library");
    Check(reparsed.enabled == stored.enabled && reparsed.roots == stored.roots,
        "round trip keeps the switch and the ticked directories");
    bool capabilitiesMatch = true;
    for (const auto capability : HarkenSearch::ExternalAiCapabilities) {
        capabilitiesMatch = capabilitiesMatch && reparsed.capability(capability) == stored.capability(capability);
    }
    Check(capabilitiesMatch, "round trip keeps every capability level");
    Check(!HarkenSearch::ParseExternalAiSettings(serialized, "library-b", reparsed, storeError),
        "a document saved for one library is rejected for another");

    Check(HarkenSearch::SaveExternalAiSettings(libraryPath, stored, storeError), "document saves to disk");
    std::string savedBytes;
    {
        std::ifstream saved(libraryPath, std::ios::binary);
        savedBytes.assign((std::istreambuf_iterator<char>(saved)), std::istreambuf_iterator<char>());
    }
    Check(savedBytes == serialized, "saved file matches the serialized document");
    Check(savedBytes.size() >= 2 && static_cast<unsigned char>(savedBytes[0]) != 0xEF,
        "saved file has no byte order mark");

    stored.enabled = false;
    Check(HarkenSearch::SaveExternalAiSettings(libraryPath, stored, storeError),
        "saving again into an existing authorization directory succeeds");
    stored.enabled = true;
    Check(HarkenSearch::SaveExternalAiSettings(libraryPath, stored, storeError),
        "a later save replaces the previous document");
    HarkenSearch::ExternalAiSettings reloaded;
    existed = false;
    Check(HarkenSearch::LoadExternalAiSettings(libraryPath, libraryIdText, reloaded, storeError, &existed) &&
            existed && reloaded.enabled && reloaded.roots.size() == 2 &&
            reloaded.capability(ExternalAiCapability::EditMetadata) == ExternalAiAccess::Editable,
        "saved document loads back with the same grants");

    const auto connectorView = ParseOk(savedBytes);
    Check(connectorView.Authorize(ExternalAiCapability::ReadFileName, libraryIdText, insideFile) ==
            ExternalAiAccess::ReadOnly,
        "the connector accepts a document written by the settings store");

    auto draft = reloaded;
    draft.roots = {{outsideText, true}};
    draft.capabilities.fill(ExternalAiAccess::Editable);
    Check(HarkenSearch::SetExternalAiMasterSwitch(libraryPath, draft, false, storeError) && !draft.enabled,
        "turning off persists without a separate save");
    std::string disabledBytes;
    {
        std::ifstream saved(libraryPath, std::ios::binary);
        disabledBytes.assign((std::istreambuf_iterator<char>(saved)), std::istreambuf_iterator<char>());
    }
    auto savedDocument = nlohmann::json::parse(savedBytes);
    savedDocument["enabled"] = false;
    Check(nlohmann::json::parse(disabledBytes) == savedDocument,
        "turning off changes only the saved switch, not saved roots, capabilities or bridge token");
    Check(draft.roots.size() == 1 && draft.roots.front().path == outsideText &&
        draft.capability(ExternalAiCapability::SearchAudio) == ExternalAiAccess::Editable,
        "turning off leaves unsaved drafts in memory");
    Check(ParseOk(disabledBytes).Authorize(ExternalAiCapability::ReadFileName, libraryIdText, insideFile) ==
            ExternalAiAccess::Denied,
        "the connector denies existing grants immediately after the switch is turned off");
    Check(HarkenSearch::SetExternalAiMasterSwitch(libraryPath, draft, true, storeError) && draft.enabled,
        "turning on updates the draft");
    Check(HarkenSearch::LoadExternalAiSettings(libraryPath, libraryIdText, draft, storeError) && !draft.enabled,
        "reload cannot reopen the persisted closed authorization");
    Check(HarkenSearch::SetExternalAiMasterSwitch(libraryPath, draft, false, storeError) && !draft.enabled,
        "closing an already closed authorization is a no-op");

    const auto failureDirectory = base / "switch-failures";
    fs::create_directories(failureDirectory);
    const auto fixtureDocument = failureDirectory / "authorization.json";
    draft = stored;
    Check(HarkenSearch::SetExternalAiMasterSwitch(fixtureDocument.u8string(), draft, false, storeError) &&
            !draft.enabled && storeError.empty() && !fs::exists(fixtureDocument),
        "absent authorization can be closed without creating it");
    fs::create_directory(fixtureDocument);
    draft = stored;
    Check(!HarkenSearch::SetExternalAiMasterSwitch(fixtureDocument.u8string(), draft, false, storeError) &&
            draft.enabled && !storeError.empty(),
        "a directory at the authorization path is not a missing grant");
    fs::remove(fixtureDocument);
    Check(HarkenSearch::SaveExternalAiSettings(fixtureDocument.u8string(), stored, storeError),
        "enabled failure-test grant saves");

#ifdef _WIN32
    const HANDLE unreadable = CreateFileW(fixtureDocument.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(unreadable != INVALID_HANDLE_VALUE, "exclusive read-failure fixture opens");
    if (unreadable != INVALID_HANDLE_VALUE) {
        draft = stored;
        Check(!HarkenSearch::SetExternalAiMasterSwitch(fixtureDocument.u8string(), draft, false, storeError) &&
                draft.enabled && !storeError.empty(),
            "a sharing violation on the authorization file cannot report the switch closed");
        CloseHandle(unreadable);
        Check(ReadText(fixtureDocument) == serialized, "failed read leaves the old grant intact");
    }
    const HANDLE withoutDeleteShare = CreateFileW(fixtureDocument.c_str(), GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(withoutDeleteShare != INVALID_HANDLE_VALUE, "atomic replacement failure fixture opens");
    if (withoutDeleteShare != INVALID_HANDLE_VALUE) {
        auto stillEnabled = HarkenSearch::ExternalAiSettings{};
        Check(HarkenSearch::LoadExternalAiSettings(fixtureDocument.u8string(), libraryIdText, stillEnabled,
                  storeError) && stillEnabled.enabled,
            "the replacement failure fixture is still readable");
        draft = stored;
        Check(!HarkenSearch::SetExternalAiMasterSwitch(fixtureDocument.u8string(), draft, false, storeError) &&
                draft.enabled && !storeError.empty(),
            "failed atomic replacement cannot report the switch closed");
        CloseHandle(withoutDeleteShare);
        Check(ReadText(fixtureDocument) == serialized, "failed atomic replacement does not change the old grant");
    }
#endif

#ifdef __APPLE__
    CheckAuthorizationPaths(failureDirectory, fixtureDocument, stored);
#endif
    const auto pendingDocument = failureDirectory / "authorization.json.pending";
    fs::create_directory(pendingDocument);
    draft = stored;
    Check(!HarkenSearch::SetExternalAiMasterSwitch(fixtureDocument.u8string(), draft, false, storeError) &&
            draft.enabled && !storeError.empty() && ReadText(fixtureDocument) == serialized,
        "failed authorization staging leaves the old grant and reports failure");
    fs::remove(pendingDocument);
    Check(HarkenSearch::SetExternalAiMasterSwitch(fixtureDocument.u8string(), draft, false, storeError) &&
            !draft.enabled && !ParseOk(ReadText(fixtureDocument)).enabled(),
        "retry after the write fault is cleared persists the closed switch");

#ifdef __APPLE__
    const auto localParent = base / "launch roots";
    const auto localFirst = localParent / "First";
    const auto localSecond = localParent / "Second";
    fs::create_directories(localFirst);
    fs::create_directories(localSecond);
    const auto same = HarkenSearch::ExternalAiLinkRootFor({
        {"relative/disabled", false}, {localFirst.u8string(), true}, {localSecond.u8string(), true}});
    Check(!same.spansVolumes && same.path == localParent.u8string(),
        "Mac local siblings share their nearest ancestor and preserve POSIX paths");
    const auto unavailable = HarkenSearch::ExternalAiLinkRootFor({
        {localFirst.u8string(), true}, {(localParent / "Missing").u8string(), true}});
    Check(unavailable.path == localFirst.u8string(),
        "Mac keeps a connection available while a saved root is unmounted");
    Check(HarkenSearch::ExternalAiLinkRootFor({{"relative/enabled", true}}).path.empty(),
        "Mac needs an absolute launch root");
#else
    const auto mixed = HarkenSearch::ExternalAiLinkRootFor({{"C:/Synthetic/Disabled", false},
        {"E:/Synthetic/First", true}, {"e:/Synthetic/Sibling", true}, {"D:/Synthetic/Second", true}});
    Check(mixed.spansVolumes && mixed.path == "E:\\Synthetic\\First",
        "cross-drive directories launch from the first enabled root without widening it");
    const auto reversed = HarkenSearch::ExternalAiLinkRootFor({{"D:/Synthetic/Second", true},
        {"E:/Synthetic/First", true}});
    Check(reversed.spansVolumes && reversed.path == "D:\\Synthetic\\Second",
        "the launch root follows the saved order, not a preferred drive");
    const auto unsupported = HarkenSearch::ExternalAiLinkRootFor({{"E:/Synthetic/First", true},
        {"D:/Synthetic/Second", true}, {"//server/share/Sounds", true}});
    Check(unsupported.path.empty(), "an enabled non-local root still prevents one-click connection");
    const auto disabledRoots = HarkenSearch::ExternalAiLinkRootFor({{"E:/Synthetic/First", false},
        {"D:/Synthetic/Second", false}});
    Check(disabledRoots.path.empty(), "one-click connection still needs an enabled directory");
    const auto same = HarkenSearch::ExternalAiLinkRootFor({{"E:/Synthetic/First", true},
        {"D:/Synthetic/Disabled", false}, {"e:/Synthetic/Second", true}});
    Check(!same.spansVolumes && same.path == "E:\\Synthetic", "same-drive siblings share their nearest ancestor");
    const auto drive = HarkenSearch::ExternalAiLinkRootFor({{"E:/", true}, {"e:/Synthetic/First", true}});
    Check(!drive.spansVolumes && drive.path == "E:\\", "drive root already contains same-volume descendants");
    const auto separate = HarkenSearch::ExternalAiLinkRootFor({{"E:/First", true}, {"E:/Second", true}});
    Check(!separate.spansVolumes && separate.path == "E:\\", "same-volume siblings terminate at the drive root");

#endif

    {
        std::ofstream broken(libraryPath, std::ios::binary | std::ios::trunc);
        broken << "{\"libraryId\":\"" << libraryIdText << "\",\"enabled\":\"yes\"}";
    }
    HarkenSearch::ExternalAiSettings afterBroken;
    existed = false;
    Check(!HarkenSearch::LoadExternalAiSettings(libraryPath, libraryIdText, afterBroken, storeError, &existed) &&
            existed && !afterBroken.enabled,
        "a malformed document is reported instead of granting access");
    // Library identity shown on the settings page and copied into the connector command.
    const std::string idForward = HarkenSearch::ExternalAiLibraryIdForPath("C:/Sounds/Selected/Library.db");
    const std::string idBackward = HarkenSearch::ExternalAiLibraryIdForPath("c:\\sounds\\selected\\library.db");
    Check(!idForward.empty() && idForward.rfind("lib-", 0) == 0,
        "library identity uses the stable lib- prefix");
    Check(idForward == idBackward, "identity folds drive-letter case and slash style");
    Check(idForward != HarkenSearch::ExternalAiLibraryIdForPath("D:/Sounds/Selected/Library.db"),
        "a different library file gets a different identity");
    Check(HarkenSearch::ExternalAiLibraryIdForPath("").empty(), "an empty path has no library identity");
    bool identityCharactersValid = !idForward.empty() && idForward.size() <= 64;
    for (const char unit : idForward) {
        identityCharactersValid = identityCharactersValid &&
            ((unit >= '0' && unit <= '9') || (unit >= 'a' && unit <= 'z') || unit == '-');
    }
    Check(identityCharactersValid, "identity can name an authorization document");
    std::error_code ignored;
    fs::remove_all(base, ignored);
    std::cout << (failures == 0 ? "ALL PASS" : "FAILURES") << ": " << failures << '\n';
    return failures == 0 ? 0 : 1;
}
