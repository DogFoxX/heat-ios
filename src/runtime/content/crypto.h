// What reading a PKG takes: SHA-256, and AES-128-XTS to decrypt. SHA-1 is for the names of functions.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace content {

using Digest = std::array<uint8_t, 32>;

Digest Sha256(const void *data, size_t bytes);
std::array<uint8_t, 20> Sha1(const void *data, size_t bytes);
Digest HmacSha256(const void *key, size_t key_bytes, const void *data, size_t bytes);

class XtsDecryptor {
  public:
    static constexpr size_t kSector = 0x1000;

    XtsDecryptor(const uint8_t tweak_key[16], const uint8_t data_key[16]);
    // In place; whole sectors, the first of which has the number.
    void Decrypt(uint8_t *data, size_t bytes, uint64_t sector) const;

  private:
    alignas(16) uint8_t tweak_keys_[11][16], data_keys_[11][16];
};

} // namespace content
