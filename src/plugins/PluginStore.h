#pragma once

#include "plugins/PluginPackage.h"

#include <string>
#include <vector>

// The folder plugins are installed in:
//   <root>/<id>/<version>-<fingerprint>/   one installed plugin
//   <root>/.staging/                       packages being looked at
//   <root>/removed.txt                     folders to delete on the next start
//   <root>/crashed.txt                     the plugin that took Harken down, if one did
// A library that was loaded stays open until Harken exits, so nothing is deleted or
// overwritten while running: a new version goes next to the old one.
namespace harken::plugins {

class Store {
public:
    Store(std::string root, Trust trust);

    struct Staged {
        Checked checked;
        std::string folder;
    };

    // On start, before anything is loaded: finishes removals and clears leftovers.
    void CleanUp() const;
    // The folder of every installed plugin, "<id>/<version>-<fingerprint>", one per id.
    std::vector<std::string> List() const;
    Checked Check(const std::string& installed) const;
    // plugin.json on its own, without checking that the plugin is intact.
    std::optional<Manifest> Describe(const std::string& installed) const;
    std::string ReadText(const std::string& installed, const std::string& file) const;
    std::string Path(const std::string& installed) const;

    // Unpacks and checks a package without installing it. May run on any thread.
    Staged Stage(const std::string& package) const;
    void Discard(const Staged& staged) const;
    // Installs it and retires every other version. Empty when the folder cannot be written.
    std::string Commit(const Staged& staged) const;
    bool Remove(const std::string& id) const;

    // Names a plugin for as long as it might take Harken down. TakeRisk returns the one that
    // did, whether it was named here or found by the crash handler.
    void NoteRisk(const std::string& installed) const;
    void ClearRisk() const;
    std::string TakeRisk() const;

private:
    std::vector<std::string> FoldersOf(const std::string& id) const;
    std::vector<std::string> Removed() const;
    bool SaveRemoved(const std::vector<std::string>& folders) const;

    std::string root_;
    Trust trust_;
};

}
