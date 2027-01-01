#pragma once

#undef _DLL

#include <string>
#include <stdint.h>
#include <string>
#include <mutex>
#include <vector>

#include "zip.h"

#include "ship/resource/File.h"
#include "ship/resource/Resource.h"
#include "ship/resource/archive/Archive.h"

namespace Ship {
struct File;

/**
 * @brief Archive implementation backed by a ZIP file (.o2r format).
 *
 * O2rArchive uses libzip to expose a Ship::Archive over a standard ZIP container.
 * The ".o2r" format is the successor to the MPQ-based ".otr" format and requires
 * no optional build flags to enable.
 *
 * Files can be loaded on several threads at once. They share one `zip_t*` and take turns
 * to read from it, but each unpacks its file on its own.
 */
class O2rArchive final : virtual public Archive {
  public:
    /**
     * @brief Constructs an O2rArchive for the given ZIP file path.
     * @param archivePath Absolute or relative filesystem path to the ".o2r" file.
     */
    O2rArchive(const std::string& archivePath);
    ~O2rArchive();

    /**
     * @brief Opens the ZIP file via libzip and lists its files.
     * @return true if the file was opened successfully.
     */
    bool Open();

    /**
     * @brief Closes the ZIP file and releases libzip resources.
     * @return true on success.
     */
    bool Close();

    /**
     * @brief Writes raw data to a file entry inside the ZIP archive.
     * @param filename Target path within the archive.
     * @param data     Raw bytes to write.
     * @return true on success.
     */
    bool WriteFile(const std::string& filename, const std::vector<uint8_t>& data);

    /**
     * @brief Loads a file from the archive by its virtual path.
     * @param filePath Virtual path of the file within the ZIP.
     * @return Loaded File with a populated buffer, or nullptr if not found.
     */
    std::shared_ptr<File> LoadFile(const std::string& filePath);

    /**
     * @brief Loads a file from the archive by its 64-bit hash.
     * @param hash CRC/hash of the file path.
     * @return Loaded File with a populated buffer, or nullptr if not found.
     */
    std::shared_ptr<File> LoadFile(uint64_t hash);

  private:
    zip_t* mZipArchive;
    std::mutex mZipMutex; // for mZipArchive
};
} // namespace Ship
