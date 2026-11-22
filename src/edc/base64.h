// Standard-alphabet base64 (RFC 4648, with padding) for the tunnel wire protocol.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

std::string base64Encode(const uint8_t* data, size_t len);
// Appends the encoding to `out` (no temporary string): the streaming response path builds frames in place.
void base64Append(std::string& out, const uint8_t* data, size_t len);
// Exact decoded size for a well-formed string of `len` chars, or (size_t)-1 if the length is invalid.
size_t base64DecodedSize(const char* s, size_t len);
// Strict decode: returns false on invalid characters, misplaced padding or bad length.
bool base64Decode(const char* s, size_t len, std::string& out);
