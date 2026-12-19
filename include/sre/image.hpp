#pragma once

// PNG encoder/decoder with a self-contained RFC 1951 inflate/deflate.
// Used to load a real user-supplied game texture (e.g. xbs_splash.png) and to
// write the single-frame result as sre-intel-frame.png. No external image
// library is required, keeping the run self-contained on modest hardware.
// Supported: bit depth 8, colour types 0 (greyscale), 2 (RGB), 6 (RGBA);
// filter methods 0-4; interlace 0; compression method 0 (deflate, stored /
// fixed / dynamic Huffman blocks). Colour type 3 (palette) is decoded to
// RGBA when the palette chunk is present.
// Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include "sre/core.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace sre {

// Forward declared to avoid a circular include with framebuffer.hpp.
class Framebuffer;

// Decoded image in RGBA8, row-major, row_pitch bytes per row.
struct Image {
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::uint32_t row_pitch = 0;
    std::vector<std::uint8_t> rgba8; // height * row_pitch bytes
};

// Decode a PNG file into RGBA8. Returns a descriptive error for unsupported
// colour types, interlaced streams or truncated data instead of inventing
// pixels.
Result decode_png(const std::string& path, Image& out);

// Encode an RGBA8 image to a PNG file using stored (uncompressed) DEFLATE
// blocks -- valid PNG, decodable everywhere, no compression stage needed.
Result encode_png(const std::string& path, std::int32_t width,
                  std::int32_t height, const std::uint8_t* rgba8,
                  std::uint32_t row_pitch);

// Convenience: encode a Framebuffer's RGBA8 pixels (row pitch = width*4).
bool encode_png_framebuffer(const std::string& path, const Framebuffer& fb);

} // namespace sre
