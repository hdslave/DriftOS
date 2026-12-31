#include "services/interop/sp16/StockZip.h"

#include "services/store/Pace.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <limits>
#include <set>

namespace services::interop::sp16
{
namespace
{
using Bytes = std::vector<std::byte>;
template <typename T>
using R = base::Result<T>;

// PKWARE APPNOTE 4.3.7 / 4.3.12 / 4.3.16 record signatures and fields.
constexpr std::uint32_t kLocalSig = 0x04034b50u, kCentralSig = 0x02014b50u, kEndSig = 0x06054b50u;
constexpr std::size_t kLocalSize = 30, kCentralSize = 46, kEndSize = 22; // lint-ok: fixed record sizes
constexpr std::size_t kMaxComment = 0xffff;
constexpr std::uint16_t kVersion = 20;          // lint-ok: "2.0" (deflate)
constexpr std::uint16_t kFlagUtf8 = 1u << 11;   // lint-ok: general purpose bit 11
constexpr std::uint16_t kFlagEncrypted = 1u;
constexpr std::uint16_t kStored = 0, kDeflated = 8; // lint-ok: zip method ids
constexpr std::uint16_t kDosTime = 0, kDosDate = (1u << 5) | 1u; // 1980-01-01 00:00 (deterministic)

std::uint16_t get16(std::span<const std::byte> b, std::size_t at) noexcept
{
    return static_cast<std::uint16_t>(static_cast<unsigned>(b[at]) | (static_cast<unsigned>(b[at + 1]) << 8));
}
std::uint32_t get32(std::span<const std::byte> b, std::size_t at) noexcept
{
    return static_cast<std::uint32_t>(get16(b, at)) | (static_cast<std::uint32_t>(get16(b, at + 2)) << 16);
}
void put16(Bytes& out, std::uint32_t v)
{
    out.push_back(static_cast<std::byte>(v & 0xffu));
    out.push_back(static_cast<std::byte>((v >> 8) & 0xffu));
}
void put32(Bytes& out, std::uint32_t v)
{
    put16(out, v & 0xffffu);
    put16(out, v >> 16);
}
void putBytes(Bytes& out, std::span<const std::byte> b) { out.insert(out.end(), b.begin(), b.end()); }

R<Bytes> rawDeflate(std::span<const std::byte> in, int level)
{
    z_stream z {};
    if (deflateInit2(&z, level, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) // lint-ok: zlib memLevel default
        return R<Bytes>::failure("The package cannot be written (zlib)");
    Bytes out(deflateBound(&z, static_cast<uLong>(in.size())) + 1); // never empty (zlib refuses a null buffer)
    z.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(in.data()));
    z.avail_in = static_cast<uInt>(in.size());
    z.next_out = reinterpret_cast<Bytef*>(out.data());
    z.avail_out = static_cast<uInt>(out.size());
    const int rc = deflate(&z, Z_FINISH);
    const auto n = z.total_out;
    deflateEnd(&z);
    if (rc != Z_STREAM_END)
        return R<Bytes>::failure("The package cannot be written (zlib)");
    out.resize(static_cast<std::size_t>(n));
    return out;
}

R<Bytes> rawInflate(std::span<const std::byte> in, std::size_t expected)
{
    z_stream z {};
    if (inflateInit2(&z, -MAX_WBITS) != Z_OK)
        return R<Bytes>::failure("The package cannot be read (zlib)");
    Bytes out(expected + 1); // one byte more: zlib refuses an empty output buffer, and a longer stream shows
    z.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(in.data()));
    z.avail_in = static_cast<uInt>(in.size());
    z.next_out = reinterpret_cast<Bytef*>(out.data());
    z.avail_out = static_cast<uInt>(out.size());
    const int rc = inflate(&z, Z_FINISH);
    const auto n = z.total_out;
    inflateEnd(&z);
    if (rc != Z_STREAM_END || n != expected)
        return R<Bytes>::failure("The package is damaged", "an entry does not inflate to its size");
    out.resize(expected);
    return out;
}
} // namespace

std::uint32_t crc32(std::span<const std::byte> b) noexcept
{
    uLong c = ::crc32(0L, Z_NULL, 0);
    std::size_t k = 0;
    while (k < b.size())
    {
        const auto n = static_cast<uInt>(std::min<std::size_t>(b.size() - k, 1u << 30)); // lint-ok: uInt chunks
        c = ::crc32(c, reinterpret_cast<const Bytef*>(b.data() + k), n);
        k += n;
    }
    return static_cast<std::uint32_t>(c);
}

bool isPlainEntryName(std::string_view name) noexcept
{
    if (name.empty() || name.size() > 255 || name == "." || name == "..") // lint-ok: FAT name limit
        return false;
    for (const char c : name)
        if (c == '/' || c == '\\' || c == ':' || c == '\0')
            return false;
    return true;
}

bool isFolderEntryName(std::string_view name) noexcept
{
    constexpr std::size_t kLongest = 1024;
    if (name.size() > kLongest)
        return false;
    for (;;)
    {
        const auto slash = name.find('/');
        const auto part = name.substr(0, slash);
        if (! isPlainEntryName(part) || part.back() == ' ' || part.back() == '.' ||
            std::any_of(part.begin(), part.end(), [](char c) {
                return static_cast<unsigned char>(c) < ' ' || std::string_view("*?\"<>|").find(c) != std::string_view::npos;
            }))
            return false;
        if (slash == std::string_view::npos)
            return true;
        name.remove_prefix(slash + 1);
    }
}

namespace
{
bool allowed(std::string_view name, ZipNames names) noexcept
{
    return names == ZipNames::Folders ? isFolderEntryName(name) : isPlainEntryName(name);
}
} // namespace

R<std::vector<ZipEntry>> readZip(std::span<const std::byte> b, std::size_t maxEntryBytes)
{
    return readZipEntries(b, maxEntryBytes, {});
}

namespace
{
struct Directory
{
    std::size_t at = 0, end = 0;
    int count = 0;
};

R<Directory> findDirectory(std::span<const std::byte> b)
{
    using Out = R<Directory>;
    const auto damaged = [](std::string detail) { return Out::failure("The package is damaged", std::move(detail)); };
    if (b.size() < kEndSize)
        return damaged("shorter than an end record");
    // The end of central directory record: the last one within the comment's reach.
    std::size_t end = std::string::npos;
    const std::size_t lowest = b.size() > kEndSize + kMaxComment ? b.size() - kEndSize - kMaxComment : 0;
    for (std::size_t at = b.size() - kEndSize + 1; at-- > lowest;)
        if (get32(b, at) == kEndSig && at + kEndSize + get16(b, at + 20) == b.size()) // lint-ok: comment length field
        {
            end = at;
            break;
        }
    if (end == std::string::npos)
        return damaged("no end of central directory");
    const std::uint16_t count = get16(b, end + 10);                                     // lint-ok: field offset
    const std::uint32_t dirSize = get32(b, end + 12), dirAt = get32(b, end + 16);       // lint-ok: field offsets
    if (get16(b, end + 4) != 0 || get16(b, end + 6) != 0 || get16(b, end + 8) != count) // lint-ok: disk fields
        return Out::failure("The package spans several disks");
    if (count == 0xffff || dirAt == 0xffffffffu)
        return Out::failure("The package is too large (zip64)");
    constexpr std::uint32_t kMaxCentralDirBytes = 16u << 20;
    if (count > kMaxZipEntries)
        return Out::failure("The package has too many files");
    if (dirSize > kMaxCentralDirBytes)
        return damaged("central directory too large");
    if (static_cast<std::uint64_t>(dirAt) + dirSize > end)
        return damaged("central directory out of range");
    return Directory {dirAt, end, count};
}
} // namespace

std::vector<std::string> zipNames(std::span<const std::byte> b)
{
    const auto directory = findDirectory(b);
    std::vector<std::string> names;
    if (! directory)
        return names;
    auto at = directory->at;
    for (int k = 0; k < directory->count; ++k)
    {
        if (at + kCentralSize > directory->end || get32(b, at) != kCentralSig)
            return {};
        const std::size_t name = get16(b, at + 28), rest = get16(b, at + 30) + get16(b, at + 32); // lint-ok: field offsets
        if (at + kCentralSize + name + rest > directory->end)
            return {};
        names.emplace_back(reinterpret_cast<const char*>(b.data() + at + kCentralSize), name);
        at += kCentralSize + name + rest;
    }
    return names;
}

R<std::vector<ZipEntry>> readZipEntries(std::span<const std::byte> b, std::size_t maxEntryBytes, std::string_view suffix)
{
    using Out = R<std::vector<ZipEntry>>;
    const auto damaged = [](std::string detail) { return Out::failure("The package is damaged", std::move(detail)); };
    const auto directory = findDirectory(b);
    if (! directory)
        return directory.error();
    auto [at, end, count] = directory.value();
    std::vector<ZipEntry> entries;
    entries.reserve(static_cast<std::size_t>(count));
    for (int k = 0; k < count; ++k)
    {
        if (at + kCentralSize > end || get32(b, at) != kCentralSig)
            return damaged("central directory record");
        const std::uint16_t flags = get16(b, at + 8), method = get16(b, at + 10);       // lint-ok: field offsets
        const std::uint32_t crc = get32(b, at + 16), csize = get32(b, at + 20), usize = get32(b, at + 24); // lint-ok
        const std::uint16_t nameLen = get16(b, at + 28), extraLen = get16(b, at + 30), commentLen = get16(b, at + 32); // lint-ok
        const std::uint32_t local = get32(b, at + 42);                                  // lint-ok: field offset
        if (at + kCentralSize + nameLen + extraLen + commentLen > end)
            return damaged("central directory name");
        ZipEntry e;
        e.name.assign(reinterpret_cast<const char*>(b.data() + at + kCentralSize), nameLen);
        at += kCentralSize + nameLen + extraLen + commentLen;
        if (! suffix.empty())
        {
            // Project sticks are case insensitive. Reject ambiguous matches before inflating another file.
            if (e.name.size() < suffix.size() ||
                ! std::equal(suffix.rbegin(), suffix.rend(), e.name.rbegin(), [](unsigned char x, unsigned char y) {
                    return std::tolower(x) == std::tolower(y);
                }))
                continue;
            if (! entries.empty())
                return damaged("multiple project sidecars");
        }
        if ((flags & kFlagEncrypted) != 0)
            return Out::failure("The package is encrypted");
        if (method != kStored && method != kDeflated)
            return Out::failure("The package uses an unknown compression", e.name);
        if (! isPlainEntryName(e.name))
        {
            if (! e.name.empty() && e.name.back() == '/' && usize == 0)
                continue; // a folder entry (some zip tools add them): nothing to extract
            return Out::failure("The package holds a file in a folder or with an unsafe name", e.name);
        }
        if (usize > maxEntryBytes || (method == kStored && csize != usize))
            return Out::failure("A file in the package is too large", e.name);
        if (static_cast<std::uint64_t>(local) + kLocalSize > end || get32(b, local) != kLocalSig)
            return damaged("local header of " + e.name);
        const std::size_t data = local + kLocalSize + get16(b, local + 26) + get16(b, local + 28); // lint-ok: name/extra
        if (static_cast<std::uint64_t>(data) + csize > end)
            return damaged("data of " + e.name);
        const auto raw = b.subspan(data, csize);
        if (method == kStored)
            e.data.assign(raw.begin(), raw.end());
        else
        {
            auto in = rawInflate(raw, usize);
            if (! in)
                return in.error();
            e.data = std::move(in.value());
        }
        e.level = method;
        if (crc32(e.data) != crc)
            return damaged("checksum of " + e.name);
        for (const auto& seen : entries)
            if (seen.name == e.name)
                return damaged("two files named " + e.name);
        entries.push_back(std::move(e));
    }
    return entries;
}

R<Bytes> writeZip(std::span<const ZipEntry> entries)
{
    using Out = R<Bytes>;
    if (entries.size() > kMaxZipEntries)
        return Out::failure("Too many files for one package");
    Bytes out, dir;
    for (const auto& e : entries)
    {
        if (! isPlainEntryName(e.name))
            return Out::failure("A file name cannot go into a package", e.name);
        if (e.data.size() >= std::numeric_limits<std::uint32_t>::max())
            return Out::failure("A file is too large for a package (zip64)", e.name);
        Bytes packed;
        const bool deflated = e.level > 0;
        if (deflated)
        {
            auto d = rawDeflate(e.data, std::min(e.level, 9)); // lint-ok: zlib's best level
            if (! d)
                return d.error();
            packed = std::move(d.value());
        }
        const auto& payload = deflated ? packed : e.data;
        const std::uint32_t crc = crc32(e.data);
        const auto offset = out.size();
        if (offset >= std::numeric_limits<std::uint32_t>::max() - payload.size())
            return Out::failure("The package is too large (zip64)");
        const auto method = deflated ? kDeflated : kStored;
        const auto name = std::as_bytes(std::span(e.name.data(), e.name.size()));
        put32(out, kLocalSig);
        put16(out, kVersion);
        put16(out, kFlagUtf8);
        put16(out, method);
        put16(out, kDosTime);
        put16(out, kDosDate);
        put32(out, crc);
        put32(out, static_cast<std::uint32_t>(payload.size()));
        put32(out, static_cast<std::uint32_t>(e.data.size()));
        put16(out, static_cast<std::uint32_t>(name.size()));
        put16(out, 0);
        putBytes(out, name);
        putBytes(out, payload);

        put32(dir, kCentralSig);
        put16(dir, kVersion);
        put16(dir, kVersion);
        put16(dir, kFlagUtf8);
        put16(dir, method);
        put16(dir, kDosTime);
        put16(dir, kDosDate);
        put32(dir, crc);
        put32(dir, static_cast<std::uint32_t>(payload.size()));
        put32(dir, static_cast<std::uint32_t>(e.data.size()));
        put16(dir, static_cast<std::uint32_t>(name.size()));
        put16(dir, 0); // extra
        put16(dir, 0); // comment
        put16(dir, 0); // disk
        put16(dir, 0); // internal attributes
        put32(dir, 0); // external attributes
        put32(dir, static_cast<std::uint32_t>(offset));
        putBytes(dir, name);
    }
    const auto dirAt = out.size();
    putBytes(out, dir);
    put32(out, kEndSig);
    put16(out, 0);
    put16(out, 0);
    put16(out, static_cast<std::uint32_t>(entries.size()));
    put16(out, static_cast<std::uint32_t>(entries.size()));
    put32(out, static_cast<std::uint32_t>(dir.size()));
    put32(out, static_cast<std::uint32_t>(dirAt));
    put16(out, 0);
    return out;
}

namespace
{
constexpr std::size_t kStreamChunkBytes = 64 * 1024;
constexpr std::int64_t kCacheDropBytes = 1024 * 1024;
constexpr std::uint32_t kMaxZip32 = std::numeric_limits<std::uint32_t>::max();
} // namespace

ZipFileWriter::ZipFileWriter(base::os::OutputFile& out, ZipNames names) : out_(out), names_(names) {}

base::Result<void> ZipFileWriter::addBytes(std::string_view name, std::span<const std::byte> data, int level)
{
    std::size_t offset = 0;
    return addStream(name, level, [&](std::span<std::byte> dst) -> base::Result<std::size_t> {
        if (offset >= data.size())
            return std::size_t {0};
        const auto n = std::min(dst.size(), data.size() - offset);
        std::memcpy(dst.data(), data.data() + offset, n);
        offset += n;
        return n;
    });
}

base::Result<void> ZipFileWriter::addStream(
    std::string_view name, int level,
    const std::function<base::Result<std::size_t>(std::span<std::byte>)>& readChunk,
    const std::atomic<bool>* cancel)
{
    using Out = R<void>;
    if (finished_)
        return Out::failure("The package is already finished");
    if (count_ >= kMaxZipEntries)
        return Out::failure("Too many files for one package");
    if (! allowed(name, names_))
        return Out::failure("A file name cannot go into a package", std::string(name));
    if (pos_ >= kMaxZip32 - (kLocalSize + name.size()))
        return Out::failure("The package is too large (zip64)");

    const bool deflated = level > 0;
    const auto method = deflated ? kDeflated : kStored;
    const auto localOffset = pos_;
    Bytes header;
    header.reserve(kLocalSize + name.size());
    put32(header, kLocalSig);
    put16(header, kVersion);
    put16(header, kFlagUtf8);
    put16(header, method);
    put16(header, kDosTime);
    put16(header, kDosDate);
    put32(header, 0); // crc placeholder (patched below)
    put32(header, 0); // csize placeholder
    put32(header, 0); // usize placeholder
    put16(header, static_cast<std::uint32_t>(name.size()));
    put16(header, 0);
    putBytes(header, std::as_bytes(std::span(name.data(), name.size())));
    if (auto w = out_.write(static_cast<std::int64_t>(pos_), header); ! w)
        return w;
    pos_ += header.size();

    std::vector<std::byte> inBuf(kStreamChunkBytes), outBuf(deflated ? kStreamChunkBytes : 0);
    z_stream z {};
    bool zOpen = false;
    struct ZGuard
    {
        z_stream* z;
        bool* open;
        ~ZGuard()
        {
            if (*open)
                deflateEnd(z);
        }
    } zGuard {&z, &zOpen};
    if (deflated)
    {
        if (deflateInit2(&z, std::min(level, 9), Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) // lint-ok
            return Out::failure("The package cannot be written (zlib)");
        zOpen = true;
    }

    const auto writeOut = [&](std::span<const std::byte> bytes) -> Out {
        if (bytes.empty())
            return {};
        if (pos_ >= kMaxZip32 - bytes.size())
            return Out::failure("The package is too large (zip64)");
        if (auto w = out_.write(static_cast<std::int64_t>(pos_), bytes); ! w)
            return w;
        pos_ += bytes.size();
        if (auto a = out_.writeAlong(static_cast<std::int64_t>(pos_)); ! a)
            return a;
        return {};
    };

    uLong crc = ::crc32(0L, Z_NULL, 0);
    std::uint64_t usize = 0, csize = 0;
    for (;;)
    {
        if (cancel != nullptr && cancel->load(std::memory_order_relaxed))
            return Out::failure("Cancelled");
        auto got = readChunk(inBuf);
        if (! got)
            return got.error();
        const std::size_t n = got.value();
        if (n > inBuf.size())
            return Out::failure("The package cannot be written", "invalid chunk size");
        if (n == 0)
            break;
        if (usize >= kMaxZip32 - n)
            return Out::failure("A file is too large for a package (zip64)", std::string(name));
        usize += n;
        crc = ::crc32(crc, reinterpret_cast<const Bytef*>(inBuf.data()), static_cast<uInt>(n));
        if (! deflated)
        {
            if (auto w = writeOut({inBuf.data(), n}); ! w)
                return w;
            csize += n;
        }
        else
        {
            z.next_in = reinterpret_cast<Bytef*>(inBuf.data());
            z.avail_in = static_cast<uInt>(n);
            while (z.avail_in > 0)
            {
                z.next_out = reinterpret_cast<Bytef*>(outBuf.data());
                z.avail_out = static_cast<uInt>(outBuf.size());
                const int rc = deflate(&z, Z_NO_FLUSH);
                if (rc != Z_OK)
                    return Out::failure("The package cannot be written (zlib)");
                const auto produced = outBuf.size() - static_cast<std::size_t>(z.avail_out);
                if (produced > 0)
                {
                    if (csize >= kMaxZip32 - produced)
                        return Out::failure("A file is too large for a package (zip64)", std::string(name));
                    if (auto w = writeOut({outBuf.data(), produced}); ! w)
                        return w;
                    csize += produced;
                }
            }
        }
        services::store::Pace::point(n);
    }

    if (deflated)
    {
        z.next_in = Z_NULL;
        z.avail_in = 0;
        for (;;)
        {
            z.next_out = reinterpret_cast<Bytef*>(outBuf.data());
            z.avail_out = static_cast<uInt>(outBuf.size());
            const int rc = deflate(&z, Z_FINISH);
            if (rc != Z_OK && rc != Z_STREAM_END)
                return Out::failure("The package cannot be written (zlib)");
            const auto produced = outBuf.size() - static_cast<std::size_t>(z.avail_out);
            if (produced > 0)
            {
                if (csize >= kMaxZip32 - produced)
                    return Out::failure("A file is too large for a package (zip64)", std::string(name));
                if (auto w = writeOut({outBuf.data(), produced}); ! w)
                    return w;
                csize += produced;
            }
            if (rc == Z_STREAM_END)
                break;
        }
        deflateEnd(&z);
        zOpen = false;
    }

    // Patch crc32, compressed size, and uncompressed size back into the local header (offset + 14).
    Bytes patch;
    patch.reserve(12);
    put32(patch, static_cast<std::uint32_t>(crc));
    put32(patch, static_cast<std::uint32_t>(csize));
    put32(patch, static_cast<std::uint32_t>(usize));
    if (auto w = out_.write(static_cast<std::int64_t>(localOffset + 14), patch); ! w)
        return w;

    put32(dir_, kCentralSig);
    put16(dir_, kVersion);
    put16(dir_, kVersion);
    put16(dir_, kFlagUtf8);
    put16(dir_, method);
    put16(dir_, kDosTime);
    put16(dir_, kDosDate);
    put32(dir_, static_cast<std::uint32_t>(crc));
    put32(dir_, static_cast<std::uint32_t>(csize));
    put32(dir_, static_cast<std::uint32_t>(usize));
    put16(dir_, static_cast<std::uint32_t>(name.size()));
    put16(dir_, 0); // extra
    put16(dir_, 0); // comment
    put16(dir_, 0); // disk
    put16(dir_, 0); // internal attributes
    put32(dir_, 0); // external attributes
    put32(dir_, static_cast<std::uint32_t>(localOffset));
    putBytes(dir_, std::as_bytes(std::span(name.data(), name.size())));
    ++count_;
    return {};
}

base::Result<void> ZipFileWriter::finish()
{
    using Out = R<void>;
    if (finished_)
        return Out::failure("The package is already finished");
    if (pos_ >= kMaxZip32 - dir_.size() - kEndSize)
        return Out::failure("The package is too large (zip64)");
    const auto dirAt = pos_;
    Bytes tail;
    tail.reserve(dir_.size() + kEndSize);
    putBytes(tail, dir_);
    put32(tail, kEndSig);
    put16(tail, 0);
    put16(tail, 0);
    put16(tail, static_cast<std::uint32_t>(count_));
    put16(tail, static_cast<std::uint32_t>(count_));
    put32(tail, static_cast<std::uint32_t>(dir_.size()));
    put32(tail, static_cast<std::uint32_t>(dirAt));
    put16(tail, 0);
    if (auto w = out_.write(static_cast<std::int64_t>(pos_), tail); ! w)
        return w;
    pos_ += tail.size();
    if (auto s = out_.sync(); ! s)
        return s;
    out_.dropCache(0, 0);
    finished_ = true;
    return {};
}

base::Result<ZipFileReader> ZipFileReader::open(const std::filesystem::path& path, std::size_t maxEntryBytes,
                                                ZipNames names)
{
    using Out = R<ZipFileReader>;
    const auto damaged = [](std::string detail) { return Out::failure("The package is damaged", std::move(detail)); };
    auto opened = base::os::InputFile::open(path.string());
    if (! opened)
        return Out::failure("Could not read " + path.filename().string(), opened.error().detail);
    auto in = std::move(opened.value());
    const auto fileSize = static_cast<std::uint64_t>(in.size());
    if (fileSize < kEndSize)
        return damaged("shorter than an end record");

    const auto tailLen = static_cast<std::size_t>(std::min<std::uint64_t>(fileSize, kEndSize + kMaxComment));
    const auto tailOff = fileSize - tailLen;
    Bytes tail(tailLen);
    if (in.read(static_cast<std::int64_t>(tailOff), tail.data(), tailLen) != tailLen)
        return Out::failure("Could not read " + path.filename().string(), "short read");

    std::size_t endRel = std::string::npos;
    for (std::size_t at = tailLen - kEndSize + 1; at-- > 0;)
        if (get32(tail, at) == kEndSig && at + kEndSize + get16(tail, at + 20) == tailLen) // lint-ok: comment length
        {
            endRel = at;
            break;
        }
    if (endRel == std::string::npos)
        return damaged("no end of central directory");

    const std::uint64_t end = tailOff + endRel;
    const std::uint16_t count = get16(tail, endRel + 10);                                     // lint-ok: field offset
    const std::uint32_t dirSize = get32(tail, endRel + 12), dirAt = get32(tail, endRel + 16); // lint-ok: field offsets
    if (get16(tail, endRel + 4) != 0 || get16(tail, endRel + 6) != 0 || get16(tail, endRel + 8) != count) // lint-ok
        return Out::failure("The package spans several disks");
    if (count == 0xffff || dirAt == 0xffffffffu)
        return Out::failure("The package is too large (zip64)");
    constexpr std::uint32_t kMaxCentralDirBytes = 16u << 20;
    if (count > kMaxZipEntries)
        return Out::failure("The package has too many files");
    if (dirSize > kMaxCentralDirBytes)
        return damaged("central directory too large");
    if (static_cast<std::uint64_t>(dirAt) + dirSize > end)
        return damaged("central directory out of range");

    Bytes cd(dirSize);
    if (dirSize > 0 && in.read(static_cast<std::int64_t>(dirAt), cd.data(), dirSize) != dirSize)
        return damaged("central directory unreadable");

    std::vector<EntryInfo> entries;
    entries.reserve(count);
    std::set<std::string> seen;
    std::size_t at = 0;
    for (int k = 0; k < count; ++k)
    {
        if (at + kCentralSize > dirSize || get32(cd, at) != kCentralSig)
            return damaged("central directory record");
        const std::uint16_t flags = get16(cd, at + 8), method = get16(cd, at + 10);       // lint-ok: field offsets
        const std::uint32_t crc = get32(cd, at + 16), csize = get32(cd, at + 20), usize = get32(cd, at + 24); // lint-ok
        const std::uint16_t nameLen = get16(cd, at + 28), extraLen = get16(cd, at + 30), commentLen = get16(cd, at + 32);
        const std::uint32_t local = get32(cd, at + 42); // lint-ok: field offset
        if (at + kCentralSize + nameLen + extraLen + commentLen > dirSize)
            return damaged("central directory name");
        std::string name(reinterpret_cast<const char*>(cd.data() + at + kCentralSize), nameLen);
        at += kCentralSize + nameLen + extraLen + commentLen;
        if ((flags & kFlagEncrypted) != 0)
            return Out::failure("The package is encrypted");
        if (method != kStored && method != kDeflated)
            return Out::failure("The package uses an unknown compression", name);
        if (! allowed(name, names))
        {
            if (! name.empty() && name.back() == '/' && usize == 0)
                continue; // folder entry
            return Out::failure("The package holds a file in a folder or with an unsafe name", name);
        }
        if (usize > maxEntryBytes || (method == kStored && csize != usize))
            return Out::failure("A file in the package is too large", name);
        if (static_cast<std::uint64_t>(local) + kLocalSize > dirAt)
            return damaged("local header of " + name);
        Bytes lh(kLocalSize);
        if (in.read(static_cast<std::int64_t>(local), lh.data(), kLocalSize) != kLocalSize || get32(lh, 0) != kLocalSig)
            return damaged("local header of " + name);
        const std::uint64_t dataOffset = static_cast<std::uint64_t>(local) + kLocalSize +
                                         get16(lh, 26) + get16(lh, 28); // lint-ok: name/extra
        if (dataOffset + csize > dirAt)
            return damaged("data of " + name);
        auto key = name;
        if (names == ZipNames::Folders)
            std::transform(key.begin(), key.end(), key.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (! seen.insert(std::move(key)).second)
            return damaged("two files named " + name);
        entries.push_back({std::move(name), method, crc, csize, usize, local, dataOffset});
    }
    return ZipFileReader(std::move(in), std::move(entries));
}

base::Result<Bytes> ZipFileReader::readEntry(std::size_t index, std::size_t maxBytes) const
{
    if (index >= entries_.size())
        return R<Bytes>::failure("The package is damaged", "entry index out of range");
    const auto& e = entries_[index];
    if (e.usize > maxBytes)
        return R<Bytes>::failure("A file in the package is too large", e.name);
    Bytes out;
    out.reserve(e.usize);
    if (auto r = streamEntry(index, [&](std::span<const std::byte> chunk) -> R<void> {
            out.insert(out.end(), chunk.begin(), chunk.end());
            return {};
        });
        ! r)
        return r.error();
    return out;
}

base::Result<void> ZipFileReader::streamEntry(
    std::size_t index, const std::function<base::Result<void>(std::span<const std::byte>)>& onChunk,
    const std::atomic<bool>* cancel) const
{
    using Out = R<void>;
    if (index >= entries_.size())
        return Out::failure("The package is damaged", "entry index out of range");
    const auto& e = entries_[index];
    std::vector<std::byte> inBuf(kStreamChunkBytes);
    std::vector<std::byte> outBuf(e.method == kDeflated ? kStreamChunkBytes : 0);

    z_stream z {};
    bool zOpen = false;
    struct ZGuard
    {
        z_stream* z;
        bool* open;
        ~ZGuard()
        {
            if (*open)
                inflateEnd(z);
        }
    } zGuard {&z, &zOpen};
    if (e.method == kDeflated)
    {
        if (inflateInit2(&z, -MAX_WBITS) != Z_OK)
            return Out::failure("The package cannot be read (zlib)");
        zOpen = true;
    }

    uLong crc = ::crc32(0L, Z_NULL, 0);
    std::uint64_t readTotal = 0, outTotal = 0;
    std::int64_t dropFrom = static_cast<std::int64_t>(e.dataOffset), dropped = dropFrom;
    bool streamEnded = e.method != kDeflated;
    while (readTotal < e.csize)
    {
        if (cancel != nullptr && cancel->load(std::memory_order_relaxed))
            return Out::failure("Cancelled");
        const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(inBuf.size(), e.csize - readTotal));
        const auto pos = static_cast<std::int64_t>(e.dataOffset + readTotal);
        if (in_.read(pos, inBuf.data(), want) != want)
            return Out::failure("The package is damaged", "short read of " + e.name);
        readTotal += want;
        if (e.method == kStored)
        {
            outTotal += want;
            crc = ::crc32(crc, reinterpret_cast<const Bytef*>(inBuf.data()), static_cast<uInt>(want));
            if (auto r = onChunk({inBuf.data(), want}); ! r)
                return r;
        }
        else
        {
            z.next_in = reinterpret_cast<Bytef*>(inBuf.data());
            z.avail_in = static_cast<uInt>(want);
            while (z.avail_in > 0 && ! streamEnded)
            {
                if (cancel != nullptr && cancel->load(std::memory_order_relaxed))
                    return Out::failure("Cancelled");
                z.next_out = reinterpret_cast<Bytef*>(outBuf.data());
                z.avail_out = static_cast<uInt>(outBuf.size());
                const int rc = inflate(&z, Z_NO_FLUSH);
                if (rc != Z_OK && rc != Z_STREAM_END)
                    return Out::failure("The package is damaged", "cannot inflate " + e.name);
                const auto produced = outBuf.size() - static_cast<std::size_t>(z.avail_out);
                if (produced > 0)
                {
                    if (outTotal + produced > e.usize)
                        return Out::failure("The package is damaged", "an entry does not inflate to its size");
                    outTotal += produced;
                    crc = ::crc32(crc, reinterpret_cast<const Bytef*>(outBuf.data()), static_cast<uInt>(produced));
                    if (auto r = onChunk({outBuf.data(), produced}); ! r)
                        return r;
                    services::store::Pace::point(produced);
                }
                if (rc == Z_STREAM_END)
                    streamEnded = true;
            }
            if (streamEnded && z.avail_in > 0)
                return Out::failure("The package is damaged", "trailing bytes in " + e.name);
        }
        const auto nowEnd = static_cast<std::int64_t>(e.dataOffset + readTotal);
        if (nowEnd - dropped >= kCacheDropBytes)
        {
            in_.dropCache(dropped, nowEnd - dropped);
            dropped = nowEnd;
        }
        services::store::Pace::point(want);
    }
    if (e.method == kDeflated && ! streamEnded)
    {
        for (;;)
        {
            if (cancel != nullptr && cancel->load(std::memory_order_relaxed))
                return Out::failure("Cancelled");
            z.next_in = Z_NULL;
            z.avail_in = 0;
            z.next_out = reinterpret_cast<Bytef*>(outBuf.data());
            z.avail_out = static_cast<uInt>(outBuf.size());
            const int rc = inflate(&z, Z_FINISH);
            if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR)
                return Out::failure("The package is damaged", "cannot inflate " + e.name);
            const auto produced = outBuf.size() - static_cast<std::size_t>(z.avail_out);
            if (produced > 0)
            {
                if (outTotal + produced > e.usize)
                    return Out::failure("The package is damaged", "an entry does not inflate to its size");
                outTotal += produced;
                crc = ::crc32(crc, reinterpret_cast<const Bytef*>(outBuf.data()), static_cast<uInt>(produced));
                if (auto r = onChunk({outBuf.data(), produced}); ! r)
                    return r;
                services::store::Pace::point(produced);
            }
            if (rc == Z_STREAM_END)
            {
                streamEnded = true;
                break;
            }
            if (produced == 0)
                break;
        }
    }
    if (static_cast<std::int64_t>(e.dataOffset + readTotal) > dropped)
        in_.dropCache(dropped, static_cast<std::int64_t>(e.dataOffset + readTotal) - dropped);
    if (! streamEnded || outTotal != e.usize)
        return Out::failure("The package is damaged", "an entry does not inflate to its size");
    if (static_cast<std::uint32_t>(crc) != e.crc)
        return Out::failure("The package is damaged", "checksum of " + e.name);
    (void) dropFrom;
    return {};
}

base::Result<void> ZipFileReader::extractEntry(std::size_t index, base::os::OutputFile& out,
                                               const std::atomic<bool>* cancel) const
{
    std::int64_t pos = 0;
    return streamEntry(
        index,
        [&](std::span<const std::byte> chunk) -> R<void> {
            if (auto w = out.write(pos, chunk); ! w)
                return w;
            pos += static_cast<std::int64_t>(chunk.size());
            return out.writeAlong(pos);
        },
        cancel);
}

base::Result<bool> ZipFileReader::entryEqualsFile(std::size_t index, const std::filesystem::path& file) const
{
    if (index >= entries_.size())
        return false;
    const auto& e = entries_[index];
    auto opened = base::os::InputFile::open(file.string());
    if (! opened || opened->size() != static_cast<std::int64_t>(e.usize))
        return false;
    auto& other = opened.value();
    std::vector<std::byte> cmpBuf(kStreamChunkBytes);
    std::int64_t pos = 0, dropped = 0;
    std::atomic<bool> stop {false};
    bool equal = true;
    auto r = streamEntry(
        index,
        [&](std::span<const std::byte> chunk) -> R<void> {
            if (other.read(pos, cmpBuf.data(), chunk.size()) != chunk.size() ||
                ! std::equal(chunk.begin(), chunk.end(), cmpBuf.begin()))
            {
                equal = false;
                stop.store(true, std::memory_order_relaxed);
                return R<void>::failure("mismatch");
            }
            pos += static_cast<std::int64_t>(chunk.size());
            if (pos - dropped >= kCacheDropBytes)
            {
                other.dropCache(dropped, pos - dropped);
                dropped = pos;
            }
            return {};
        },
        &stop);
    if (pos > dropped)
        other.dropCache(dropped, pos - dropped);
    if (! equal)
        return false;
    if (! r)
        return r.error();
    return true;
}
} // namespace services::interop::sp16
