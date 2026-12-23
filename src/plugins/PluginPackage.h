#pragma once

#include "plugins/PluginManifest.h"

#include <string>

// A package is a zip holding plugin.json, the library, optional text and pictures,
// files.json (every other file with its size and SHA-256) and files.json.sig, an Ed25519
// signature over the exact bytes of files.json.
namespace harken::plugins {

// The key whose packages this build accepts. Development and trial builds have none and
// accept unsigned packages; every other check is the same.
struct Trust {
    std::string publicKeyHex;
};

struct Checked {
    Problem problem = Problem::Broken;
    Manifest manifest;       // whatever plugin.json says, even when the rest is broken
    std::string fingerprint; // changes whenever any file changes
};

bool Unpack(const std::string& package, const std::string& folder);
Checked CheckFolder(const std::string& folder, const Trust& trust);

}
