#include "ship/resource/archive/O2rArchive.h"

#include "ship/Context.h"
#include "ship/window/Window.h"
#include "spdlog/spdlog.h"
#include <unordered_map>
#include <zlib.h>

namespace Ship {
O2rArchive::O2rArchive(const std::string& archivePath) : Archive(archivePath) {
    mZipArchive = nullptr;
}

O2rArchive::~O2rArchive() {
    SPDLOG_TRACE("destruct o2rarchive: {}", GetPath());
    Close();
}

// Unpacks what a zip file calls "deflated". Returns false if the data is damaged.
static bool Inflate(const std::vector<char>& packed, std::vector<char>& data, uint32_t crc) {
    z_stream stream = {};
    if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) { // negative: without zlib's own header
        return false;
    }
    stream.next_in = (Bytef*)packed.data();
    stream.avail_in = (uInt)packed.size();
    stream.next_out = (Bytef*)data.data();
    stream.avail_out = (uInt)data.size();
    const int result = inflate(&stream, Z_FINISH);
    inflateEnd(&stream);
    return result == Z_STREAM_END && stream.avail_out == 0 &&
           crc32(crc32(0, nullptr, 0), (const Bytef*)data.data(), (uInt)data.size()) == crc;
}

std::shared_ptr<File> O2rArchive::LoadFile(uint64_t hash) {
    const std::string& filePath =
        *Context::GetRawInstance()->GetResourceManager()->GetArchiveManager()->HashToString(hash);
    return LoadFile(filePath);
}

// Any thread may load files. Only one at a time can read from the archive, so just the packed data is taken while the
// others wait, which is quick, and every thread unpacks its own. A second zip_t for the same archive would be no way
// around this: opening one reads the whole directory again, and with tens of thousands of files in it the game would
// stand still for a quarter of a second.
std::shared_ptr<File> O2rArchive::LoadFile(const std::string& filePath) {
    auto fileToLoad = std::make_shared<File>();
    std::vector<char> packed;
    struct zip_stat zipEntryStat;
    zip_stat_init(&zipEntryStat);
    {
        const std::lock_guard<std::mutex> lock(mZipMutex);
        if (mZipArchive == nullptr) { // Open() hasn't been called
            mZipArchive = zip_open(GetPath().c_str(), ZIP_RDONLY, nullptr);
        }
        if (mZipArchive == nullptr) {
            SPDLOG_TRACE("Failed to open file {} from zip archive {}. Archive not open.", filePath, GetPath());
            return nullptr;
        }

        auto zipEntryIndex = zip_name_locate(mZipArchive, filePath.c_str(), 0);
        if (zipEntryIndex < 0) {
            SPDLOG_TRACE("Failed to find file {} in zip archive  {}.", filePath, GetPath());
            return nullptr;
        }

        if (zip_stat_index(mZipArchive, zipEntryIndex, 0, &zipEntryStat) != 0) {
            SPDLOG_TRACE("Failed to get entry information for file {} in zip archive  {}.", filePath, GetPath());
            return nullptr;
        }

        // Filesize 0, no logging needed
        if (zipEntryStat.size == 0) {
            SPDLOG_TRACE("Failed to load file {}; filesize 0", filePath, GetPath());
            return nullptr;
        }

        constexpr zip_uint64_t NEEDED = ZIP_STAT_COMP_METHOD | ZIP_STAT_COMP_SIZE | ZIP_STAT_CRC;
        constexpr zip_uint64_t ZLIB_LIMIT = 0x7FFFFFFF;
        const bool unpackLater = (zipEntryStat.valid & NEEDED) == NEEDED &&
                                 zipEntryStat.comp_method == ZIP_CM_DEFLATE &&
                                 zipEntryStat.encryption_method == ZIP_EM_NONE && zipEntryStat.size < ZLIB_LIMIT &&
                                 zipEntryStat.comp_size < ZLIB_LIMIT;

        struct zip_file* zipEntryFile =
            zip_fopen_index(mZipArchive, zipEntryIndex, unpackLater ? ZIP_FL_COMPRESSED : 0);
        if (!zipEntryFile) {
            SPDLOG_TRACE("Failed to open file {} in zip archive  {}.", filePath, GetPath());
            return nullptr;
        }

        fileToLoad->Buffer = std::make_shared<std::vector<char>>();
        std::vector<char>& target = unpackLater ? packed : *fileToLoad->Buffer;
        target.resize(unpackLater ? zipEntryStat.comp_size : zipEntryStat.size);
        if (zip_fread(zipEntryFile, target.data(), target.size()) != (zip_int64_t)target.size()) {
            SPDLOG_ERROR("Error reading file {} in zip archive  {}.", filePath, GetPath());
        }

        if (zip_fclose(zipEntryFile) != 0) {
            SPDLOG_TRACE("Error closing file {} in zip archive  {}.", filePath, GetPath());
        }
    }

    if (!packed.empty()) {
        fileToLoad->Buffer->resize(zipEntryStat.size);
        if (!Inflate(packed, *fileToLoad->Buffer, zipEntryStat.crc)) {
            SPDLOG_ERROR("File {} in zip archive {} is damaged.", filePath, GetPath());
        }
    }

    fileToLoad->IsLoaded = true;

    return fileToLoad;
}

bool O2rArchive::Open() {
    const std::lock_guard<std::mutex> lock(mZipMutex);
    if (mZipArchive != nullptr) {
        zip_close(mZipArchive);
    }
    mZipArchive = zip_open(GetPath().c_str(), ZIP_CREATE, nullptr);
    if (mZipArchive == nullptr) {
        SPDLOG_ERROR("Failed to load zip file \"{}\"", GetPath());
        return false;
    }

    auto zipNumEntries = zip_get_num_entries(mZipArchive, 0);
    for (auto i = 0; i < zipNumEntries; i++) {
        auto zipEntryName = zip_get_name(mZipArchive, i, 0);

        // It is possible for directories to have entries in a zip
        // file, we don't want those indexed as files in the archive
        if (zipEntryName[strlen(zipEntryName) - 1] == '/') {
            continue;
        }

        IndexFile(zipEntryName);
    }

    return true;
}

bool O2rArchive::Close() {
    const std::lock_guard<std::mutex> lock(mZipMutex);
    bool success = true;

    if (mZipArchive != nullptr) {
        if (zip_close(mZipArchive) == -1) {
            SPDLOG_ERROR("Failed to close zip file \"{}\"", GetPath());
            success = false;
        }
        mZipArchive = nullptr;
    }

    return success;
}

bool O2rArchive::WriteFile(const std::string& filePath, const std::vector<uint8_t>& data) {
    const std::lock_guard<std::mutex> lock(mZipMutex);
    if (!mZipArchive) {
        SPDLOG_ERROR("Cannot write to zip: Archive is not open.");
        return false;
    }

    // Create a new zip source from the data buffer
    zip_source_t* source = zip_source_buffer(mZipArchive, data.data(), data.size(), 0);
    if (!source) {
        SPDLOG_ERROR("Failed to create zip source for file \"{}\"", filePath);
        return false;
    }

    // Add or replace the file in the zip archive
    if (zip_file_add(mZipArchive, filePath.c_str(), source, ZIP_FL_ENC_UTF_8 | ZIP_FL_OVERWRITE) < 0) {
        SPDLOG_ERROR("Failed to add file \"{}\" to ZIP", filePath);
        zip_source_free(source);
        return false;
    }

    // Save changes to disk
    if (zip_close(mZipArchive) < 0) {
        zip_error_t* error = zip_get_error(mZipArchive);
        SPDLOG_ERROR("Failed to save changes to zip archive: {} ({})", zip_error_strerror(error),
                     zip_error_code_zip(error));
        zip_discard(mZipArchive); // Close zip and discard changes
        mZipArchive = nullptr;    // The next LoadFile opens it again
        return false;
    }

    SPDLOG_INFO("Successfully wrote file: {}", filePath);

    // Reopen the zip file so that it may continued to be used by libultraship
    mZipArchive = zip_open(GetPath().c_str(), ZIP_CREATE, nullptr);
    if (mZipArchive == nullptr) {
        SPDLOG_ERROR("Failed to reopen zip file after writing.");
        return false;
    }

    IndexFile(filePath);

    // Success
    return true;
}

} // namespace Ship
