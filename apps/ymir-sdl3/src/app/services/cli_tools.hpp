#pragma once

#include <filesystem>
#include <iosfwd>
#include <string>

namespace app::tools {

/// @brief Reads disc image paths from `in` (one per line) and prints, for each one, a line to `out`:
///   OK<TAB><RetroAchievements hash><TAB><Ymir hash><TAB><product number><TAB><title><TAB><path>
///   ERR<TAB><TAB><TAB><TAB><TAB><path>
/// The Ymir hash is the identifier used for the folder name of the save states of the disc.
/// Fields that could not be determined are left empty.
int RunDiscInfoTool(std::istream &in, std::ostream &out);

/// @brief Lists the files of a Backup RAM image (internal memory or backup RAM cartridge). Never modifies the image.
/// Output: a line `#INFO<TAB>totalBlocks<TAB>usedBlocks<TAB>blockSize` followed by one line per file:
///   filename<TAB>comment<TAB>language<TAB>date (minutes since 01/01/1980)<TAB>size in bytes<TAB>blocks
/// @return 0 on success
int BackupList(const std::filesystem::path &image, std::ostream &out, std::ostream &err);

/// @brief Deletes a file from a Backup RAM image.
/// @return 0 on success
int BackupDelete(const std::filesystem::path &image, const std::string &filename, std::ostream &out, std::ostream &err);

/// @brief Copies a file from a Backup RAM image into another one.
/// Prints `imported` or `overwritten` on success.
/// @return 0 on success, 3 if the file already exists in the destination (and `overwrite` is false),
///         4 if the destination doesn't have enough free space, 1 for any other error
int BackupCopy(const std::filesystem::path &sourceImage, const std::string &filename,
               const std::filesystem::path &destImage, bool overwrite, std::ostream &out, std::ostream &err);

} // namespace app::tools
