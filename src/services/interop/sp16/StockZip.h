// The zip container of the stock packages (.tpkg SAVE AS PACKAGE, .scn EXPORT SCENE; research notes "packages"): a
// plain PKWARE zip with every entry at the root, each either stored (the project trees, already zlib-compressed inside
// their "vltrgzip" container) or raw-deflated (the samples at level 1, their .dat sidecars at level 5).
//
// The reader takes what any zip tool makes (stored or deflate, data descriptors, the central directory as the truth;
// no zip64, no encryption, no multi-disk) within bounds: kMaxZipEntries entries, each at most `maxEntryBytes` once
// inflated, names without "..", absolute paths or backslash tricks (a package never needs folders: a name with a '/' is
// refused too). The writer writes the subset the unit writes: local headers with sizes and CRC up front, a central
// directory, no extra fields, UTF-8 names flagged (bit 11), a fixed DOS timestamp (deterministic files).
// DriftOS's own packages (domain/DriftPackage) keep files in folders: ZipNames::Folders, for the streaming pair only.
// Pure (no file access); the package code reads and writes the files.
#pragma once

#include "base/Result.h"
#include "base/os/File.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace services::interop::sp16
{
inline constexpr std::size_t kMaxZipEntries = 4096;

struct ZipEntry
{
    std::string name;
    std::vector<std::byte> data; // inflated
    int level = 0;               // writer: 0 = stored, 1–9 = raw deflate at that level; reader: 0 stored, 8 = deflated
};

std::uint32_t crc32(std::span<const std::byte>) noexcept;

// A safe entry name: not empty, no '/', '\\', ':', NUL, no "." / "..", at most 255 bytes.
bool isPlainEntryName(std::string_view name) noexcept;
// "folder/file": each part plain, and a name that every disk takes (FAT: none of * ? " < > |, no space or '.' at the end).
bool isFolderEntryName(std::string_view name) noexcept;

enum class ZipNames : std::uint8_t
{
    Flat,   // isPlainEntryName
    Folders // isFolderEntryName; two that differ only in their case are the same
};

base::Result<std::vector<ZipEntry>> readZip(std::span<const std::byte> bytes, std::size_t maxEntryBytes);
// Inspect a single side file by suffix before replacing a package, without inflating its samples.
// A non-empty suffix is case insensitive and must identify at most one entry.
base::Result<std::vector<ZipEntry>> readZipEntries(std::span<const std::byte> bytes, std::size_t maxEntryBytes,
                                                   std::string_view suffix);
// The entries' names alone: none for a damaged file.
std::vector<std::string> zipNames(std::span<const std::byte> bytes);
base::Result<std::vector<std::byte>> writeZip(std::span<const ZipEntry> entries);

// Streaming zip writer: writes local headers with placeholders, streams each entry through a fixed 64 KiB buffer
// (no data descriptor bit, compatible with stock 1.60), patches crc/csize/usize back into the local header, and writes
// the central directory + EOCD on finish(). Writes through OutputFile::writeAlong() and paces via store::Pace.
class ZipFileWriter
{
public:
    explicit ZipFileWriter(base::os::OutputFile& out, ZipNames names = ZipNames::Flat);

    base::Result<void> addBytes(std::string_view name, std::span<const std::byte> data, int level);
    // `readChunk(buf)` fills up to buf.size() bytes and returns the count (0 = EOF).
    base::Result<void> addStream(std::string_view name, int level,
                                 const std::function<base::Result<std::size_t>(std::span<std::byte>)>& readChunk,
                                 const std::atomic<bool>* cancel = nullptr);
    base::Result<void> finish();

private:
    base::os::OutputFile& out_;
    ZipNames names_;
    std::vector<std::byte> dir_;
    std::uint64_t pos_ = 0;
    std::size_t count_ = 0;
    bool finished_ = false;
};

// Streaming zip reader: reads only the EOCD and central directory into memory, then reads/extracts/compares one entry
// at a time in 64 KiB chunks while dropping page cache behind it.
class ZipFileReader
{
public:
    struct EntryInfo
    {
        std::string name;
        std::uint16_t method = 0; // 0 = stored, 8 = deflated
        std::uint32_t crc = 0;
        std::uint32_t csize = 0;
        std::uint32_t usize = 0;
        std::uint64_t localOffset = 0;
        std::uint64_t dataOffset = 0;
    };

    static base::Result<ZipFileReader> open(const std::filesystem::path& path, std::size_t maxEntryBytes,
                                            ZipNames names = ZipNames::Flat);
    const std::vector<EntryInfo>& entries() const noexcept { return entries_; }

    // Reads a small entry whole (refuses if usize > maxBytes).
    base::Result<std::vector<std::byte>> readEntry(std::size_t index, std::size_t maxBytes) const;
    // Streams an entry's inflated bytes through `onChunk`, verifying exact usize and CRC32.
    base::Result<void> streamEntry(std::size_t index,
                                   const std::function<base::Result<void>(std::span<const std::byte>)>& onChunk,
                                   const std::atomic<bool>* cancel = nullptr) const;
    base::Result<void> extractEntry(std::size_t index, base::os::OutputFile& out,
                                    const std::atomic<bool>* cancel = nullptr) const;
    // True iff `file` has the same length and exact inflated contents as entry `index`.
    base::Result<bool> entryEqualsFile(std::size_t index, const std::filesystem::path& file) const;

private:
    ZipFileReader(base::os::InputFile in, std::vector<EntryInfo> entries)
        : in_(std::move(in)), entries_(std::move(entries))
    {
    }
    base::os::InputFile in_;
    std::vector<EntryInfo> entries_;
};
} // namespace services::interop::sp16
