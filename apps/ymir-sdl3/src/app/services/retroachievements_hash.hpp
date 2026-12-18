#pragma once

#include <filesystem>
#include <iosfwd>
#include <optional>
#include <string>

namespace app::services {

/// @brief Computes the RetroAchievements hash of a Sega Saturn disc image (any format supported by Ymir, including CHD).
/// Returns `std::nullopt` if the image could not be read or is not a valid Saturn disc.
std::optional<std::string> ComputeSaturnDiscHash(const std::filesystem::path &path);

/// @brief Command line tool used by external programs (such as the game launcher) to identify discs without starting
/// the emulator. Reads disc image paths from `in`, one per line, and writes one line per path to `out`:
///   OK<TAB><hash><TAB><path>
///   ERR<TAB><TAB><path>
/// @return the process exit code
int RunHashTool(std::istream &in, std::ostream &out);

} // namespace app::services
