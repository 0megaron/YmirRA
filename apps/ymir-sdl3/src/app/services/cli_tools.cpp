#include "cli_tools.hpp"

#include "retroachievements_hash.hpp"

#include <ymir/core/hash.hpp>
#include <ymir/media/cd_device/cd_device_image.hpp>
#include <ymir/media/loader/loader.hpp>
#include <ymir/sys/backup_ram.hpp>

#include <algorithm>
#include <istream>
#include <optional>
#include <ostream>
#include <utility>

namespace app::tools {

namespace {

    // Makes a value safe to print as a tab-separated field. Backup RAM names and comments are padded with spaces (or
    // NULs), which are removed too.
    std::string Sanitize(std::string value) {
        std::replace_if(value.begin(), value.end(), [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
        while (!value.empty() && (value.back() == ' ' || value.back() == '\0')) {
            value.pop_back();
        }
        return value;
    }

    std::string Utf8(const std::filesystem::path &path) {
        const auto u8 = path.u8string();
        return std::string(reinterpret_cast<const char *>(u8.data()), u8.size());
    }

    std::filesystem::path PathFromUtf8(const std::string &text) {
        return std::filesystem::path(std::u8string(text.begin(), text.end()));
    }

    // File names in a Backup RAM are padded (up to 11 characters) but the list shown to the user has the padding removed.
    // This finds the exact stored name for a name given without padding.
    std::optional<std::string> ResolveName(ymir::bup::BackupMemory &memory, const std::string &requested) {
        const std::string wanted = Sanitize(requested);
        for (const auto &info : memory.List()) {
            if (Sanitize(info.header.filename) == wanted) {
                return info.header.filename;
            }
        }
        return std::nullopt;
    }

    // Opens an existing Backup RAM image. Uses `LoadFrom`, which never creates, resizes or formats anything, so a file
    // that is not a valid backup memory is rejected untouched and this cannot damage an unrelated file.
    // (`CreateFrom`, in contrast, formats any file that doesn't have a valid header.)
    // If `writable` is false the image is opened copy-on-write, i.e. changes are never written to the file.
    bool OpenImage(ymir::bup::BackupMemory &memory, const std::filesystem::path &image, bool writable,
                   std::string &error) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(image, ec)) {
            error = "no existe el archivo: " + Utf8(image);
            return false;
        }

        switch (memory.LoadFrom(image, !writable, ec)) {
        case ymir::bup::BackupMemoryImageLoadResult::Success: break;
        case ymir::bup::BackupMemoryImageLoadResult::InvalidSize:
            error = "el tamaño del archivo no corresponde a una memoria de partidas de Saturn: " + Utf8(image);
            return false;
        case ymir::bup::BackupMemoryImageLoadResult::OutOfMemoryError:
            error = "no hay memoria suficiente para abrir: " + Utf8(image);
            return false;
        case ymir::bup::BackupMemoryImageLoadResult::FilesystemError:
        default: error = "no se pudo leer el archivo: " + (ec ? ec.message() : Utf8(image)); return false;
        }
        if (ec) {
            error = ec.message();
            return false;
        }
        if (!memory.IsHeaderValid()) {
            error = "el archivo no tiene un formato de memoria de partidas válido: " + Utf8(image);
            return false;
        }
        return true;
    }

} // namespace

int RunDiscInfoTool(std::istream &in, std::ostream &out) {
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        const auto path = PathFromUtf8(line);

        std::string raHash, ymirHash, serial, title;

        if (auto hash = app::services::ComputeSaturnDiscHash(path)) {
            raHash = *hash;
        }

        ymir::media::Disc disc;
        if (ymir::media::LoadDisc(path, disc, false, [](ymir::media::MessageType, std::string) {})) {
            if (disc.header.IsValid()) {
                serial = disc.header.productNumber;
                title = disc.header.gameTitle;
            }
            // Building the device reads the file system, which is what the emulator uses to identify the disc
            ymir::media::ImageCDDevice device{std::move(disc)};
            const auto &fs = device.GetFilesystem();
            if (fs.IsValid()) {
                ymirHash = ymir::ToString(fs.GetHash());
            }
        }

        if (raHash.empty() && ymirHash.empty()) {
            out << "ERR\t\t\t\t\t" << line << '\n';
        } else {
            out << "OK\t" << raHash << '\t' << ymirHash << '\t' << Sanitize(serial) << '\t' << Sanitize(title) << '\t'
                << line << '\n';
        }
        out.flush();
    }
    return 0;
}

int BackupList(const std::filesystem::path &image, std::ostream &out, std::ostream &err) {
    ymir::bup::BackupMemory memory;
    std::string error;
    if (!OpenImage(memory, image, false, error)) {
        err << "error: " << error << '\n';
        return 1;
    }

    out << "#INFO\t" << memory.GetTotalBlocks() << '\t' << memory.GetUsedBlocks() << '\t' << memory.GetBlockSize()
        << '\n';
    for (const auto &info : memory.List()) {
        out << Sanitize(info.header.filename) << '\t' << Sanitize(info.header.comment) << '\t'
            << static_cast<int>(info.header.language) << '\t' << info.header.date << '\t' << info.size << '\t'
            << info.numBlocks << '\n';
    }
    return 0;
}

int BackupDelete(const std::filesystem::path &image, const std::string &filename, std::ostream &out,
                 std::ostream &err) {
    ymir::bup::BackupMemory memory;
    std::string error;
    if (!OpenImage(memory, image, true, error)) {
        err << "error: " << error << '\n';
        return 1;
    }
    const auto stored = ResolveName(memory, filename);
    if (!stored || !memory.Delete(*stored)) {
        err << "error: no existe la partida «" << filename << "» en esa memoria\n";
        return 1;
    }
    out << "deleted\n";
    return 0;
}

int BackupCopy(const std::filesystem::path &sourceImage, const std::string &filename,
               const std::filesystem::path &destImage, bool overwrite, std::ostream &out, std::ostream &err) {
    ymir::bup::BackupMemory source;
    std::string error;
    if (!OpenImage(source, sourceImage, false, error)) {
        err << "error: " << error << '\n';
        return 1;
    }
    const auto storedName = ResolveName(source, filename);
    const auto file = storedName ? source.Export(*storedName) : std::nullopt;
    if (!file) {
        err << "error: no existe la partida «" << filename << "» en la memoria de origen\n";
        return 1;
    }

    ymir::bup::BackupMemory dest;
    if (!OpenImage(dest, destImage, true, error)) {
        err << "error: " << error << '\n';
        return 1;
    }
    switch (dest.Import(*file, overwrite)) {
    case ymir::bup::BackupFileImportResult::Imported: out << "imported\n"; return 0;
    case ymir::bup::BackupFileImportResult::Overwritten: out << "overwritten\n"; return 0;
    case ymir::bup::BackupFileImportResult::FileExists:
        err << "error: la partida ya existe en el destino\n";
        return 3;
    case ymir::bup::BackupFileImportResult::NoSpace:
        err << "error: no hay espacio suficiente en la memoria de destino\n";
        return 4;
    }
    return 1;
}

} // namespace app::tools
