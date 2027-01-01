#pragma once
// Minimal SHA-256 / HMAC-SHA256 (no external dependencies, offline build).
// Used to authenticate Project Session packets. Verified in tests against
// the FIPS 180-4 "abc" vector and RFC 4231 HMAC test case 1.
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace div5::crypto {

using Digest = std::array<std::uint8_t, 32>;

Digest sha256(const std::uint8_t* data, std::size_t len);
Digest sha256(const std::vector<std::uint8_t>& data);
Digest sha256(const std::string& data);

Digest hmac_sha256(const std::vector<std::uint8_t>& key,
                   const std::uint8_t* data, std::size_t len);
Digest hmac_sha256(const std::vector<std::uint8_t>& key,
                   const std::vector<std::uint8_t>& data);

bool constant_time_equal(const std::uint8_t* a, const std::uint8_t* b,
                         std::size_t len);
std::string to_hex(const Digest& d);

}  // namespace div5::crypto
