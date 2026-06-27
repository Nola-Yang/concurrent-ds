#pragma once

// XXHash32 (32-bit) by Stephan Brumme, used here under its permissive terms.
//   Original: https://github.com/stbrumme/xxhash  (zlib license)
// Trimmed to the single-shot path we need: hashing a 4-byte integer key.

#include <cstdint>

namespace concurrent::detail {

class XXHash32 {
public:
    static std::uint32_t hash(const void* input, std::uint64_t length, std::uint32_t seed) {
        XXHash32 hasher(seed);
        hasher.add(input, length);
        return hasher.finish();
    }

private:
    static constexpr std::uint32_t kPrime1 = 2654435761U;
    static constexpr std::uint32_t kPrime2 = 2246822519U;
    static constexpr std::uint32_t kPrime3 = 3266489917U;
    static constexpr std::uint32_t kPrime4 = 668265263U;
    static constexpr std::uint32_t kPrime5 = 374761393U;
    static constexpr std::uint32_t kBufferSize = 16;

    std::uint32_t state_[4];
    unsigned char buffer_[kBufferSize];
    unsigned int bufferSize_ = 0;
    std::uint64_t totalLength_ = 0;

    explicit XXHash32(std::uint32_t seed) {
        state_[0] = seed + kPrime1 + kPrime2;
        state_[1] = seed + kPrime2;
        state_[2] = seed;
        state_[3] = seed - kPrime1;
    }

    static std::uint32_t rotl(std::uint32_t x, unsigned char bits) {
        return (x << bits) | (x >> (32 - bits));
    }

    static void process(const void* data, std::uint32_t& s0, std::uint32_t& s1,
                        std::uint32_t& s2, std::uint32_t& s3) {
        const auto* block = static_cast<const std::uint32_t*>(data);
        s0 = rotl(s0 + block[0] * kPrime2, 13) * kPrime1;
        s1 = rotl(s1 + block[1] * kPrime2, 13) * kPrime1;
        s2 = rotl(s2 + block[2] * kPrime2, 13) * kPrime1;
        s3 = rotl(s3 + block[3] * kPrime2, 13) * kPrime1;
    }

    bool add(const void* input, std::uint64_t length) {
        if (!input || length == 0) return false;
        totalLength_ += length;
        const auto* data = static_cast<const unsigned char*>(input);
        if (bufferSize_ + length < kBufferSize) {
            while (length-- > 0) buffer_[bufferSize_++] = *data++;
            return true;
        }
        const unsigned char* stop = data + length;
        const unsigned char* stopBlock = stop - kBufferSize;
        if (bufferSize_ > 0) {
            while (bufferSize_ < kBufferSize) buffer_[bufferSize_++] = *data++;
            process(buffer_, state_[0], state_[1], state_[2], state_[3]);
        }
        std::uint32_t s0 = state_[0], s1 = state_[1], s2 = state_[2], s3 = state_[3];
        while (data <= stopBlock) {
            process(data, s0, s1, s2, s3);
            data += 16;
        }
        state_[0] = s0; state_[1] = s1; state_[2] = s2; state_[3] = s3;
        bufferSize_ = static_cast<unsigned int>(stop - data);
        for (unsigned int i = 0; i < bufferSize_; i++) buffer_[i] = data[i];
        return true;
    }

    std::uint32_t finish() const {
        std::uint32_t result = static_cast<std::uint32_t>(totalLength_);
        if (totalLength_ >= kBufferSize) {
            result += rotl(state_[0], 1) + rotl(state_[1], 7) +
                      rotl(state_[2], 12) + rotl(state_[3], 18);
        } else {
            result += state_[2] + kPrime5;
        }
        const unsigned char* data = buffer_;
        const unsigned char* stop = data + bufferSize_;
        for (; data + 4 <= stop; data += 4)
            result = rotl(result + *reinterpret_cast<const std::uint32_t*>(data) * kPrime3, 17) * kPrime4;
        while (data != stop)
            result = rotl(result + (*data++) * kPrime5, 11) * kPrime1;
        result ^= result >> 15;
        result *= kPrime2;
        result ^= result >> 13;
        result *= kPrime3;
        result ^= result >> 16;
        return result;
    }
};

// Hash a 32-bit key to a well-mixed 32-bit value. Open-addressed tables are very
// sensitive to clustering, so we run keys through xxHash rather than using them
// (or a cheap multiply) directly as the index.
inline std::uint32_t hash_u32(std::uint32_t key) {
    return XXHash32::hash(&key, sizeof(key), 0);
}

}  // namespace concurrent::detail
