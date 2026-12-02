#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace aoni {

struct ChunkSpan {
    size_t offset = 0;
    size_t length = 0;
};

/// FastCDC (Content-Defined Chunking) using Gear rolling hash.
/// Min 256 KiB, Avg 1 MiB, Max 4 MiB — ideal balance for speed and deduplication.
std::vector<ChunkSpan> fastcdc_split(
    const uint8_t* data,
    size_t len,
    size_t min_size = 256 * 1024,
    size_t avg_size = 1024 * 1024,
    size_t max_size = 4 * 1024 * 1024);

/// Compute 256-bit BLAKE3 hex hash (SIMD accelerated).
std::string blake3_hex(const uint8_t* data, size_t len);
std::string blake3_hex(const std::string& s);

/// Reusable Zstandard compression context (avoids reallocating ~4 MiB per small file).
class ZstdCompressor {
public:
    explicit ZstdCompressor(int level = 3);
    ~ZstdCompressor();
    ZstdCompressor(const ZstdCompressor&) = delete;
    ZstdCompressor& operator=(const ZstdCompressor&) = delete;

    std::vector<uint8_t> compress_smart(const uint8_t* data, size_t len, bool& was_compressed);
private:
    void* cctx_ = nullptr;
    int level_ = 3;
};

/// Compress with Zstandard. Sets `was_compressed = false` and returns raw copy if
/// compressed size >= 96% of raw size (automatic incompressible-data skip).
std::vector<uint8_t> zstd_compress_smart(
    const uint8_t* data,
    size_t len,
    int level,
    bool& was_compressed);

std::vector<uint8_t> zstd_decompress_exact(const uint8_t* data, size_t len, size_t expected_raw_len);

} // namespace aoni
