// Where bada-tide's pairing keys are kept on Linux (docs/bada-tide-v2.md §3): one file per
// translator, `$XDG_STATE_HOME/bada/tide-keys/<translator id>.key` (`~/.local/state/bada/tide-keys/`
// without it), never in the settings folder. A file holds the slot byte and K, 33 bytes; the folder
// is the user's only (0700), each file too (0600), and a file is written whole or not at all (a
// temporary file, then a rename). Any program of the same user can still read it.
#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include "tide.h"

namespace bada::tide {

// The folder: $XDG_STATE_HOME/bada/tide-keys, or ~/.local/state/bada/tide-keys.
std::filesystem::path KeysDir();

// The key stored for a translator, or nullopt (none, or a file that isn't one).
std::optional<PairKey> LoadKey(const std::filesystem::path& dir, const std::string& translator);
// Stores the key, replacing what was there. False, and `error` says why, if it couldn't.
bool SaveKey(const std::filesystem::path& dir, const std::string& translator, const PairKey& key, std::string* error);
// Forgets the key: its file is deleted. True when there is none any more.
bool ForgetKey(const std::filesystem::path& dir, const std::string& translator, std::string* error);

}  // namespace bada::tide
