#include "core/chunker.hpp"
#include "core/crypto.hpp"

#include <blake3.h>
#include <zstd.h>

#include <algorithm>
#include <array>
#include <stdexcept>

namespace aoni {

namespace {
// Deterministic 256-entry 64-bit Gear table generated via SplitMix64.
constexpr std::array<uint64_t, 256> make_gear_table() {
    std::array<uint64_t, 256> t{};
    uint64_t x = 0x9e3779b97f4a7c15ULL;
    for (size_t i = 0; i < 256; ++i) {
        x += 0x9e3779b97f4a7c15ULL;
        uint64_t z = x;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        t[i] = z ^ (z >> 31);
    }
    return t;
}

constexpr auto GEAR = make_gear_table();
} // namespace

std::vector<ChunkSpan> fastcdc_split(
    const uint8_t* data,
    size_t len,
    size_t min_size,
    size_t avg_size,
    size_t max_size) {
    std::vector<ChunkSpan> out;
    if (len == 0) return out;

    // Normalized FastCDC masks around 1 MiB average (20 bits -> mask_s 21 bits, mask_l 19 bits).
    constexpr uint64_t MASK_S = 0x0000d90303530000ULL; // stricter before avg_size
    constexpr uint64_t MASK_L = 0x0000d90003530000ULL; // looser after avg_size

    size_t pos = 0;
    while (pos < len) {
        size_t rem = len - pos;
        if (rem <= min_size) {
            out.push_back({pos, rem});
            break;
        }
        size_t limit = std::min(rem, max_size);
        size_t normal = std::min(limit, avg_size);
        size_t i = min_size;
        uint64_t fp = 0;
        bool cut = false;

        for (; i < normal; ++i) {
            fp = (fp << 1) + GEAR[data[pos + i]];
            if ((fp & MASK_S) == 0) {
                cut = true;
                break;
            }
        }
        if (!cut) {
            for (; i < limit; ++i) {
                fp = (fp << 1) + GEAR[data[pos + i]];
                if ((fp & MASK_L) == 0) {
                    break;
                }
            }
        }
        size_t chunk_len = std::min(i + 1, limit);
        out.push_back({pos, chunk_len});
        pos += chunk_len;
    }
    return out;
}

std::string blake3_hex(const uint8_t* data, size_t len) {
    blake3_hasher hasher;
    blake3_hasher_init(&hasher);
    if (len > 0) blake3_hasher_update(&hasher, data, len);
    uint8_t digest[BLAKE3_OUT_LEN]{};
    blake3_hasher_finalize(&hasher, digest, BLAKE3_OUT_LEN);
    return bytes_to_hex(digest, BLAKE3_OUT_LEN);
}

std::string blake3_hex(const std::string& s) {
    return blake3_hex(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

ZstdCompressor::ZstdCompressor(int level) : cctx_(ZSTD_createCCtx()), level_(level) {
    if (!cctx_) throw std::runtime_error("ZSTD_createCCtx failed");
}

ZstdCompressor::~ZstdCompressor() {
    if (cctx_) ZSTD_freeCCtx(static_cast<ZSTD_CCtx*>(cctx_));
}

std::vector<uint8_t> ZstdCompressor::compress_smart(const uint8_t* data, size_t len, bool& was_compressed) {
    if (len < 128) {
        was_compressed = false;
        return std::vector<uint8_t>(data, data + len);
    }
    size_t bound = ZSTD_compressBound(len);
    std::vector<uint8_t> dst(bound);
    size_t csize = ZSTD_compressCCtx(static_cast<ZSTD_CCtx*>(cctx_), dst.data(), dst.size(), data, len, level_);
    if (ZSTD_isError(csize) || csize >= (len * 96) / 100) {
        was_compressed = false;
        return std::vector<uint8_t>(data, data + len);
    }
    dst.resize(csize);
    was_compressed = true;
    return dst;
}

std::vector<uint8_t> zstd_compress_smart(
    const uint8_t* data,
    size_t len,
    int level,
    bool& was_compressed) {
    ZstdCompressor comp(level);
    return comp.compress_smart(data, len, was_compressed);
}

std::vector<uint8_t> zstd_decompress_exact(const uint8_t* data, size_t len, size_t expected_raw_len) {
    std::vector<uint8_t> out(expected_raw_len);
    size_t res = ZSTD_decompress(out.data(), expected_raw_len, data, len);
    if (ZSTD_isError(res) || res != expected_raw_len) {
        throw std::runtime_error(std::string("ZSTD_decompress failed: ") + ZSTD_getErrorName(res));
    }
    return out;
}

} // namespace aoni
