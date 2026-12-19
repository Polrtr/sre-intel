#include "sre/image.hpp"
#include "sre/framebuffer.hpp"

#include <cstring>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// CRC32 (PNG uses the same polynomial as zlib)
// ---------------------------------------------------------------------------

std::uint32_t crc32_table[256];

bool crc_table_initialised = false;

void init_crc32() {
    if (crc_table_initialised) return;
    for (std::uint32_t n = 0; n < 256; ++n) {
        std::uint32_t c = n;
        for (int k = 0; k < 8; ++k)
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        crc32_table[n] = c;
    }
    crc_table_initialised = true;
}

std::uint32_t crc32_update(std::uint32_t crc, const std::uint8_t* data,
                           std::size_t len) {
    crc = crc ^ 0xFFFFFFFFu;
    for (std::size_t i = 0; i < len; ++i)
        crc = crc32_table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

std::uint32_t crc32_chunk(const std::uint8_t type[4],
                          const std::uint8_t* data, std::size_t len) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (int i = 0; i < 4; ++i)
        crc = crc32_table[(crc ^ type[i]) & 0xFF] ^ (crc >> 8);
    crc = crc32_update(crc, data, len);
    return crc ^ 0xFFFFFFFFu;
}

// ---------------------------------------------------------------------------
// RFC 1951 bit reader (LSB-first)
// ---------------------------------------------------------------------------

class BitReader {
public:
    BitReader(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size), byte_pos_(0), buffer_(0), nbits_(0) {}

    // Returns the next bit (0 or 1), or -1 at end of stream.
    int read_bit() {
        if (nbits_ == 0) {
            if (byte_pos_ >= size_) return -1;
            buffer_ = data_[byte_pos_++];
            nbits_ = 8;
        }
        const int bit = static_cast<int>(buffer_ & 1u);
        buffer_ >>= 1;
        --nbits_;
        return bit;
    }

    // Reads n bits LSB-first (bit 0 is the first read). Returns 0xFFFFFFFF
    // on end-of-stream.
    std::uint32_t read_bits(int n) {
        std::uint32_t val = 0;
        for (int i = 0; i < n; ++i) {
            const int b = read_bit();
            if (b < 0) return 0xFFFFFFFFu;
            val |= static_cast<std::uint32_t>(b) << i;
        }
        return val;
    }

    // Discard remaining bits in the current byte so the next read starts at
    // a byte boundary.
    void align_to_byte() { nbits_ = 0; }

    std::size_t byte_pos() const noexcept { return byte_pos_; }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t byte_pos_;
    std::uint32_t buffer_;
    int nbits_;
};

// ---------------------------------------------------------------------------
// Canonical Huffman decode (RFC 1951 3.2.2)
// ---------------------------------------------------------------------------

class Huffman {
public:
    Huffman() = default;

    // Build code tables from symbol bit-lengths (length == 0 => unused).
    void build(const std::vector<std::uint8_t>& lengths) {
        std::fill(std::begin(min_code_), std::end(min_code_), 0);
        std::fill(std::begin(max_code_), std::end(max_code_), 0);
        std::fill(std::begin(first_index_), std::end(first_index_), -1);

        int bl_count[16] = {0};
        for (std::size_t s = 0; s < lengths.size(); ++s)
            if (lengths[s] != 0) bl_count[lengths[s]]++;

        int code = 0;
        int next_code[16] = {0};
        for (int bits = 1; bits <= 15; ++bits) {
            code = (code + bl_count[bits - 1]) << 1;
            next_code[bits] = code;
        }

        sorted_.clear();
        sorted_.reserve(lengths.size());
        for (std::size_t s = 0; s < lengths.size(); ++s) {
            const int l = lengths[s];
            if (l == 0) continue;
            sorted_.push_back(static_cast<int>(s));
        }
        // Sort symbols by (length, symbol value) so codes are contiguous per
        // length. Lengths are small (<= 15); insertion over buckets is fine.
        for (int bits = 1; bits <= 15; ++bits) {
            first_index_[bits] = static_cast<int>(sorted_.size());
            for (std::size_t s = 0; s < lengths.size(); ++s) {
                if (lengths[s] == static_cast<std::uint8_t>(bits))
                    sorted_.push_back(static_cast<int>(s));
            }
        }

        code = 0;
        int nextc[16] = {0};
        for (int bits = 1; bits <= 15; ++bits) {
            code = (code + bl_count[bits - 1]) << 1;
            nextc[bits] = code;
        }
        for (std::size_t i = 0; i < sorted_.size(); ++i) {
            const int s = sorted_[i];
            const int l = lengths[s];
            const int c = nextc[l]++;
            if (min_code_[l] == 0 && s != -1) min_code_[l] = c;
            max_code_[l] = c;
            // store symbol into parallel array aligned with sorted_
        }
        // Rebuild: min/max code per length and symbol lookup
        std::fill(std::begin(min_code_), std::end(min_code_), 0x7FFFFFFF);
        std::fill(std::begin(max_code_), std::end(max_code_), -1);
        code = 0;
        for (int bits = 1; bits <= 15; ++bits) {
            code = (code + bl_count[bits - 1]) << 1;
            nextc[bits] = code;
        }
        // first_index_: index of first symbol of each length in sorted-by-length order
        std::fill(std::begin(first_index_), std::end(first_index_), -1);
        {
            std::vector<int> order(lengths.size());
            for (std::size_t s = 0; s < lengths.size(); ++s) order[s] = static_cast<int>(s);
            // stable sort by length
            for (int bits = 1; bits <= 15; ++bits) {
                first_index_[bits] = -1;
            }
            int pos = 0;
            sorted_.clear();
            for (int bits = 1; bits <= 15; ++bits) {
                if (bl_count[bits] == 0) continue;
                first_index_[bits] = pos;
                for (std::size_t s = 0; s < lengths.size(); ++s)
                    if (lengths[s] == static_cast<std::uint8_t>(bits)) {
                        sorted_.push_back(static_cast<int>(s));
                        ++pos;
                    }
            }
        }
        // assign canonical codes
        {
            int nextc2[16] = {0};
            int cc = 0;
            for (int bits = 1; bits <= 15; ++bits) {
                cc = (cc + bl_count[bits - 1]) << 1;
                nextc2[bits] = cc;
            }
            for (std::size_t i = 0; i < sorted_.size(); ++i) {
                const int s = sorted_[i];
                const int l = lengths[s];
                const int c = nextc2[l]++;
                if (c < min_code_[l]) min_code_[l] = c;
                if (c > max_code_[l]) max_code_[l] = c;
            }
        }
        built_ = true;
    }

    bool built() const noexcept { return built_; }

    // Decode one symbol, reading bits MSB-first (first bit read is the
    // symbol's most significant code bit). Returns the symbol, or -1 on
    // error / incomplete code.
    int decode(BitReader& br) {
        int code = 0;
        int len = 0;
        while (true) {
            const int bit = br.read_bit();
            if (bit < 0) return -1;
            code = (code << 1) | bit;
            ++len;
            if (len <= 15 && min_code_[len] != 0x7FFFFFFF &&
                code >= min_code_[len] && code <= max_code_[len]) {
                const int offset = first_index_[len] + (code - min_code_[len]);
                return sorted_[offset];
            }
            if (len > 15) return -1;
        }
    }

private:
    int min_code_[16];
    int max_code_[16];
    int first_index_[16];
    std::vector<int> sorted_;
    bool built_ = false;
};

// ---------------------------------------------------------------------------
// RFC 1951 fixed Huffman tables
// ---------------------------------------------------------------------------

void build_fixed_lengths(std::vector<std::uint8_t>& lit_len,
                         std::vector<std::uint8_t>& dist) {
    lit_len.assign(288, 0);
    dist.assign(32, 0);
    for (int s = 0; s <= 143; ++s) lit_len[s] = 8;
    for (int s = 144; s <= 255; ++s) lit_len[s] = 9;
    for (int s = 256; s <= 279; ++s) lit_len[s] = 7;
    for (int s = 280; s <= 287; ++s) lit_len[s] = 8;
    for (int s = 0; s < 32; ++s) dist[s] = 5;
}

// Length base / extra bits for symbols 257..285 (index = sym-257)
const int k_length_base[31] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258, 0, 0};
const int k_length_extra[31] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0, 0, 0};

// Distance base / extra bits for symbols 0..29
const int k_dist_base[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385};
const int k_dist_extra[30] = {
    0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3,
    4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7};

// Code-length-code order (RFC 1951 3.2.5)
const int k_clcl_order[19] = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

// ---------------------------------------------------------------------------
// RFC 1951 inflate
// ---------------------------------------------------------------------------

class Inflater {
public:
    Inflater(BitReader& br, std::vector<std::uint8_t>& out)
        : br_(br), out_(out) {}

    std::string run() {
        for (;;) {
            const int bfinal = static_cast<int>(br_.read_bits(1));
            if (bfinal < 0) return "unexpected end of deflate stream";
            const int btype = static_cast<int>(br_.read_bits(2));
            if (btype < 0) return "unexpected end of deflate stream";
            if (btype == 0) {
                if (auto e = stored_block(); !e.empty()) return e;
            } else if (btype == 1) {
                if (auto e = fixed_block(); !e.empty()) return e;
            } else if (btype == 2) {
                if (auto e = dynamic_block(); !e.empty()) return e;
            } else {
                return "invalid deflate block type (3)";
            }
            if (bfinal) break;
        }
        return {};
    }

private:
    std::string stored_block() {
        br_.align_to_byte();
        const std::uint32_t len = br_.read_bits(16);
        const std::uint32_t nlen = br_.read_bits(16);
        if (len == 0xFFFFFFFFu || nlen == 0xFFFFFFFFu)
            return "unexpected end of stored block header";
        if ((len ^ 0xFFFFu) != nlen) return "invalid stored block length";
        out_.reserve(out_.size() + len);
        for (std::uint32_t i = 0; i < len; ++i) {
            const int b = br_.read_bits(8);
            if (b < 0) return "unexpected end of stored block data";
            out_.push_back(static_cast<std::uint8_t>(b));
        }
        return {};
    }

    std::string fixed_block() {
        std::vector<std::uint8_t> lit_len, dist;
        build_fixed_lengths(lit_len, dist);
        return decode_block(lit_len, dist);
    }

    std::string dynamic_block() {
        const std::uint32_t hlit = br_.read_bits(5) + 257;
        const std::uint32_t hdist = br_.read_bits(5) + 1;
        const std::uint32_t hclen = br_.read_bits(4) + 4;
        if (hlit == 0xFFFFFFFFu || hdist == 0xFFFFFFFFu || hclen == 0xFFFFFFFFu)
            return "unexpected end of dynamic block header";

        std::vector<std::uint8_t> cl_len(19, 0);
        for (std::uint32_t i = 0; i < hclen; ++i) {
            const int v = static_cast<int>(br_.read_bits(3));
            if (v < 0) return "unexpected end of code-length lengths";
            cl_len[k_clcl_order[i]] = static_cast<std::uint8_t>(v);
        }
        Huffman cl_huff;
        cl_huff.build(cl_len);
        if (!cl_huff.built()) return "invalid code-length code";

        auto read_lengths = [&](std::uint32_t count,
                                std::vector<std::uint8_t>& lengths) {
            lengths.assign(count, 0);
            std::uint32_t i = 0;
            while (i < count) {
                const int sym = cl_huff.decode(br_);
                if (sym < 0) return std::string("invalid code-length symbol");
                if (sym < 16) {
                    lengths[i++] = static_cast<std::uint8_t>(sym);
                } else if (sym == 16) {
                    if (i == 0) return std::string("repeat with no previous length");
                    const std::uint32_t rep =
                        3 + br_.read_bits(2);
                    if (rep == 0xFFFFFFFFu) return std::string("unexpected end of repeat");
                    const std::uint8_t prev = lengths[i - 1];
                    for (std::uint32_t r = 0; r < rep && i < count; ++r)
                        lengths[i++] = prev;
                } else if (sym == 17) {
                    const std::uint32_t rep = 3 + br_.read_bits(3);
                    if (rep == 0xFFFFFFFFu) return std::string("unexpected end of repeat");
                    for (std::uint32_t r = 0; r < rep && i < count; ++r)
                        lengths[i++] = 0;
                } else if (sym == 18) {
                    const std::uint32_t rep = 11 + br_.read_bits(7);
                    if (rep == 0xFFFFFFFFu) return std::string("unexpected end of repeat");
                    for (std::uint32_t r = 0; r < rep && i < count; ++r)
                        lengths[i++] = 0;
                } else {
                    return std::string("invalid code-length symbol");
                }
            }
            return std::string{};
        };

        std::vector<std::uint8_t> lit_len, dist;
        std::string e = read_lengths(hlit, lit_len);
        if (!e.empty()) return e;
        e = read_lengths(hdist, dist);
        if (!e.empty()) return e;
        // Distance codes with zero length: a single distance code of length 1
        // is invalid; an empty distance code list is allowed when no
        // distances appear.
        return decode_block(lit_len, dist);
    }

    std::string decode_block(const std::vector<std::uint8_t>& lit_len,
                             const std::vector<std::uint8_t>& dist) {
        Huffman lit_huff, dist_huff;
        lit_huff.build(lit_len);
        dist_huff.build(dist);
        if (!lit_huff.built()) return "invalid literal/length code";
        if (!dist_huff.built() && !dist.empty()) return "invalid distance code";

        for (;;) {
            const int sym = lit_huff.decode(br_);
            if (sym < 0) return "invalid literal/length symbol";
            if (sym < 256) {
                out_.push_back(static_cast<std::uint8_t>(sym));
            } else if (sym == 256) {
                return {};
            } else {
                const int index = sym - 257;
                if (index < 0 || index >= 31)
                    return "invalid length symbol";
                int length = k_length_base[index];
                const int lextra = k_length_extra[index];
                if (lextra > 0) {
                    const int extra = static_cast<int>(br_.read_bits(lextra));
                    if (extra < 0) return "unexpected end of length extra";
                    length += extra;
                }
                const int dsym = dist_huff.decode(br_);
                if (dsym < 0) return "invalid distance symbol";
                if (dsym < 0 || dsym >= 30) return "invalid distance symbol";
                int distance = k_dist_base[dsym];
                const int dextra = k_dist_extra[dsym];
                if (dextra > 0) {
                    const int extra = static_cast<int>(br_.read_bits(dextra));
                    if (extra < 0) return "unexpected end of distance extra";
                    distance += extra;
                }
                if (distance == 0 || distance > static_cast<int>(out_.size()))
                    return "invalid backward distance";
                const std::size_t copy_start = out_.size() - static_cast<std::size_t>(distance);
                for (int i = 0; i < length; ++i)
                    out_.push_back(out_[copy_start + i]);
            }
        }
    }

    BitReader& br_;
    std::vector<std::uint8_t>& out_;
};

std::string inflate(const std::uint8_t* data, std::size_t size,
                    std::vector<std::uint8_t>& out) {
    if (size < 2) return "deflate stream too short";
    const std::uint8_t cmf = data[0];
    const std::uint8_t flg = data[1];
    const int cm = cmf & 0x0F;
    const int cinfo = (cmf >> 4) & 0x0F;
    if (cm != 8) return "deflate compression method != 8";
    if (cinfo > 7) return "invalid deflate window size";
    if (((cmf * 256 + flg) % 31) != 0) return "deflate FCHECK invalid";
    if (flg & 0x20) return "deflate preset dictionary not supported";
    BitReader br(data + 2, size - 2);
    Inflater inf(br, out);
    return inf.run();
}

// ---------------------------------------------------------------------------
// PNG filter reversal
// ---------------------------------------------------------------------------

int paeth(int a, int b, int c) {
    int p = a + b - c;
    int pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

std::size_t bytes_per_pixel(int color_type, int bit_depth) {
    switch (color_type) {
    case 0: return bit_depth == 8 ? 1 : 2; // greyscale
    case 2: return 3; // RGB
    case 3: return 1; // palette index
    case 4: return 2; // greyscale + alpha
    case 6: return 4; // RGBA
    default: return 0;
    }
}

// Unfilter one scanline. `prev` is the previous scanline (filtered bytes,
// length bpp*width, or empty for the first row). `cur` includes the leading
// filter byte. `out` receives bpp*width unfiltered bytes.
std::string unfilter_row(int filter, int bpp, std::size_t width,
                         const std::uint8_t* cur, const std::uint8_t* prev,
                         std::vector<std::uint8_t>& out) {
    const std::size_t n = static_cast<std::size_t>(bpp) * width;
    out.assign(cur, cur + n);
    std::uint8_t* o = out.data();
    for (std::size_t i = 0; i < n; ++i) {
        const int a = i >= static_cast<std::size_t>(bpp)
            ? static_cast<int>(o[i - bpp]) : 0;
        const int b = prev ? static_cast<int>(prev[i]) : 0;
        const int c = (prev && i >= static_cast<std::size_t>(bpp))
            ? static_cast<int>(prev[i - bpp]) : 0;
        int v = static_cast<int>(o[i]);
        switch (filter) {
        case 1: v = (v + a) & 0xFF; break;   // Sub
        case 2: v = (v + b) & 0xFF; break;   // Up
        case 3: v = (v + ((a + b) >> 1)) & 0xFF; break; // Average
        case 4: v = (v + paeth(a, b, c)) & 0xFF; break; // Paeth
        case 0: break;                        // None
        default: return std::string("unknown PNG filter ") +
                      std::to_string(filter);
        }
        o[i] = static_cast<std::uint8_t>(v);
    }
    return {};
}

// Convert a raw scanline (bpp bytes/pixel) of a given colour type to RGBA8.
std::string convert_row(int color_type, std::size_t bpp, std::size_t width,
                        const std::uint8_t* in, const std::uint8_t* palette,
                        std::uint8_t* out) {
    for (std::size_t x = 0; x < width; ++x) {
        const std::uint8_t* p = in + x * bpp;
        std::uint8_t* o = out + x * 4;
        switch (color_type) {
        case 0: { // greyscale
            const std::uint8_t g = p[0];
            o[0] = g; o[1] = g; o[2] = g; o[3] = 255;
            break; }
        case 2: { // RGB
            o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o[3] = 255;
            break; }
        case 6: { // RGBA
            o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o[3] = p[3];
            break; }
        case 3: { // palette
            if (!palette) return std::string("PNG palette colour type without PLTE chunk");
            const std::uint8_t idx = p[0];
            o[0] = palette[idx * 3];
            o[1] = palette[idx * 3 + 1];
            o[2] = palette[idx * 3 + 2];
            o[3] = 255;
            break; }
        default: return std::string("unsupported PNG colour type ") +
                     std::to_string(color_type);
        }
    }
    return {};
}

} // namespace

namespace sre {

// ---------------------------------------------------------------------------
// decode_png
// ---------------------------------------------------------------------------

Result decode_png(const std::string& path, Image& out) {
    init_crc32();

    std::ifstream file(path, std::ios::binary);
    if (!file) return Result::fail("cannot open PNG file: " + path);

    std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(file)),
                                   std::istreambuf_iterator<char>());
    if (data.size() < 8) return Result::fail("PNG file too small");

    // Signature: 89 50 4E 47 0D 0A 1A 0A
    static const std::uint8_t k_sig[8] = {0x89, 0x50, 0x4E, 0x47,
                                          0x0D, 0x0A, 0x1A, 0x0A};
    if (std::memcmp(data.data(), k_sig, 8) != 0)
        return Result::fail("not a PNG file: bad signature");

    std::size_t pos = 8;
    int width = 0, height = 0, bit_depth = 0, color_type = 0;
    int compression = 0, filter_method = 0, interlace = 0;
    std::vector<std::uint8_t> idat;
    std::vector<std::uint8_t> palette;
    bool have_ihdr = false, have_idat = false;

    while (pos + 8 <= data.size()) {
        const std::uint32_t len =
            (static_cast<std::uint32_t>(data[pos]) << 24) |
            (static_cast<std::uint32_t>(data[pos + 1]) << 16) |
            (static_cast<std::uint32_t>(data[pos + 2]) << 8) |
            static_cast<std::uint32_t>(data[pos + 3]);
        if (len > data.size() - pos - 8)
            return Result::fail("PNG chunk length exceeds file");
        const std::uint8_t type[4] = {data[pos + 4], data[pos + 5],
                                      data[pos + 6], data[pos + 7]};
        const std::uint8_t* chunk = data.data() + pos + 8;

        if (type[0] == 'I' && type[1] == 'H' && type[2] == 'D' &&
            type[3] == 'R') {
            if (len < 13) return Result::fail("IHDR chunk too short");
            width = (chunk[0] << 24) | (chunk[1] << 16) | (chunk[2] << 8) | chunk[3];
            height = (chunk[4] << 24) | (chunk[5] << 16) | (chunk[6] << 8) | chunk[7];
            bit_depth = chunk[8];
            color_type = chunk[9];
            compression = chunk[10];
            filter_method = chunk[11];
            interlace = chunk[12];
            have_ihdr = true;
        } else if (type[0] == 'P' && type[1] == 'L' && type[2] == 'T' &&
                   type[3] == 'E') {
            palette.assign(chunk, chunk + len);
        } else if (type[0] == 'I' && type[1] == 'D' && type[2] == 'A' &&
                   type[3] == 'T') {
            idat.insert(idat.end(), chunk, chunk + len);
            have_idat = true;
        } else if (type[0] == 'I' && type[1] == 'E' && type[2] == 'N' &&
                   type[3] == 'D') {
            break;
        }
        pos += 12 + len;
    }

    if (!have_ihdr) return Result::fail("PNG has no IHDR chunk");
    if (!have_idat) return Result::fail("PNG has no IDAT chunk");
    if (interlace != 0)
        return Result::fail("interlaced PNG not supported");
    if (compression != 0)
        return Result::fail("PNG compression method != 0");
    if (filter_method != 0)
        return Result::fail("PNG filter method != 0");
    if (bit_depth != 8 &&
        !(color_type == 0 && bit_depth == 16))
        return Result::fail("only 8-bit PNG (and 16-bit greyscale) supported");

    const std::size_t bpp = bytes_per_pixel(color_type, bit_depth);
    if (bpp == 0) return Result::fail("unsupported PNG colour type");

    // 16-bit greyscale: truncate high byte (8-bit effective)
    const bool convert16 = (color_type == 0 && bit_depth == 16);

    // Inflate
    std::vector<std::uint8_t> raw;
    if (auto err = inflate(idat.data(), idat.size(), raw); !err.empty())
        return Result::fail("PNG inflate failed: " + err);

    // Unfilter + convert
    const std::size_t row_bytes = static_cast<std::uint64_t>(bpp) * width;
    const std::size_t filtered_row = 1 + row_bytes;
    if (raw.size() < static_cast<std::size_t>(height) * filtered_row)
        return Result::fail("PNG IDAT data truncated");

    Image img;
    img.width = width;
    img.height = height;
    img.row_pitch = static_cast<std::uint32_t>(width) * 4u;
    img.rgba8.resize(static_cast<std::size_t>(height) * img.row_pitch);

    std::vector<std::uint8_t> prev_row(row_bytes);
    std::vector<std::uint8_t> cur_row(row_bytes);
    std::vector<std::uint8_t> unfiltered(row_bytes);
    std::vector<std::uint8_t> rgba_row(width * 4);

    std::size_t at = 0;
    for (int y = 0; y < height; ++y) {
        const std::uint8_t filter = raw[at++];
        std::memcpy(cur_row.data(), raw.data() + at, row_bytes);
        at += row_bytes;
        if (auto err = unfilter_row(filter, static_cast<int>(bpp), width,
                                    cur_row.data(),
                                    y == 0 ? nullptr : prev_row.data(),
                                    unfiltered); !err.empty())
            return Result::fail("PNG filter error on row " +
                                std::to_string(y) + ": " + err);
        if (auto err = convert_row(color_type, bpp, width,
                                   unfiltered.data(),
                                   palette.empty() ? nullptr : palette.data(),
                                   rgba_row.data()); !err.empty())
            return Result::fail("PNG colour conversion error on row " +
                                std::to_string(y) + ": " + err);
        std::memcpy(img.rgba8.data() + static_cast<std::size_t>(y) * img.row_pitch,
                    rgba_row.data(), width * 4);
        std::memcpy(prev_row.data(), cur_row.data(), row_bytes);
    }

    out = std::move(img);
    return Result::ok_result("PNG decoded to RGBA8");
}

// ---------------------------------------------------------------------------
// RFC 1951 stored-block deflate encoder (no compression, always valid)
// ---------------------------------------------------------------------------

std::vector<std::uint8_t> deflate_stored(const std::uint8_t* data,
                                         std::size_t size) {
    // zlib wrapper: CMF=0x08 (deflate, window 15), FLG with FCHECK.
    std::vector<std::uint8_t> out;
    out.push_back(0x08);
    std::uint8_t flg = 0;
    const std::uint16_t fcheck = (31 - ((0x08 * 256) % 31)) % 31;
    flg = static_cast<std::uint8_t>(fcheck);
    out.push_back(flg);

    std::size_t at = 0;
    while (at < size) {
        const std::size_t chunk = std::min<std::size_t>(size - at, 0xFFFF);
        // stored block: BFINAL, BTYPE=00
        const bool last = (at + chunk >= size);
        out.push_back(static_cast<std::uint8_t>((last ? 1 : 0) | (0 << 1)));
        const std::uint16_t len = static_cast<std::uint16_t>(chunk);
        const std::uint16_t nlen = static_cast<std::uint16_t>(~len & 0xFFFF);
        out.push_back(static_cast<std::uint8_t>(len & 0xFF));
        out.push_back(static_cast<std::uint8_t>((len >> 8) & 0xFF));
        out.push_back(static_cast<std::uint8_t>(nlen & 0xFF));
        out.push_back(static_cast<std::uint8_t>((nlen >> 8) & 0xFF));
        out.insert(out.end(), data + at, data + at + chunk);
        at += chunk;
    }
    // Adler-32 of the uncompressed data (value 1 for empty is fine).
    std::uint32_t a = 1, b = 0;
    for (std::size_t i = 0; i < size; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    const std::uint32_t adler = (b << 16) | a;
    out.push_back(static_cast<std::uint8_t>((adler >> 24) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((adler >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((adler >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(adler & 0xFF));
    return out;
}

// ---------------------------------------------------------------------------
// encode_png / encode_png_framebuffer
// ---------------------------------------------------------------------------

Result encode_png(const std::string& path, std::int32_t width,
                  std::int32_t height, const std::uint8_t* rgba8,
                  std::uint32_t row_pitch) {
    if (width <= 0 || height <= 0 || !rgba8)
        return Result::fail("invalid PNG encode dimensions");

    std::vector<std::uint8_t> raw;
    raw.reserve(static_cast<std::size_t>(height) * (1 + width * 4));
    for (int y = 0; y < height; ++y) {
        raw.push_back(0); // filter: None
        const std::uint8_t* row = rgba8 + static_cast<std::size_t>(y) * row_pitch;
        raw.insert(raw.end(), row, row + static_cast<std::size_t>(width) * 4);
    }

    const std::vector<std::uint8_t> compressed = deflate_stored(raw.data(), raw.size());

    // IHDR: width, height, bitdepth 8, colortype 6 (RGBA), comp 0, filter 0, interlace 0
    std::uint8_t ihdr[13];
    ihdr[0] = (width >> 24) & 0xFF; ihdr[1] = (width >> 16) & 0xFF;
    ihdr[2] = (width >> 8) & 0xFF; ihdr[3] = width & 0xFF;
    ihdr[4] = (height >> 24) & 0xFF; ihdr[5] = (height >> 16) & 0xFF;
    ihdr[6] = (height >> 8) & 0xFF; ihdr[7] = height & 0xFF;
    ihdr[8] = 8;  ihdr[9] = 6;  ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;

    std::ofstream file(path, std::ios::binary);
    if (!file) return Result::fail("cannot create PNG file: " + path);

    auto write_chunk = [&](const char type[4], const std::uint8_t* data,
                           std::size_t len) {
        std::uint8_t header[8];
        header[0] = (len >> 24) & 0xFF; header[1] = (len >> 16) & 0xFF;
        header[2] = (len >> 8) & 0xFF; header[3] = len & 0xFF;
        std::memcpy(header + 4, type, 4);
        const std::uint32_t crc = crc32_chunk(
            reinterpret_cast<const std::uint8_t*>(type), data, len);
        std::uint8_t crcb[4];
        crcb[0] = (crc >> 24) & 0xFF; crcb[1] = (crc >> 16) & 0xFF;
        crcb[2] = (crc >> 8) & 0xFF; crcb[3] = crc & 0xFF;
        file.write(reinterpret_cast<const char*>(header), 8);
        file.write(reinterpret_cast<const char*>(data),
                   static_cast<std::streamsize>(len));
        file.write(reinterpret_cast<const char*>(crcb), 4);
        return file.good();
    };

    static const std::uint8_t k_sig[8] = {0x89, 0x50, 0x4E, 0x47,
                                          0x0D, 0x0A, 0x1A, 0x0A};
    file.write(reinterpret_cast<const char*>(k_sig), 8);

    const char k_ihdr[4] = {'I','H','D','R'};
    if (!write_chunk(k_ihdr, ihdr, 13)) return Result::fail("PNG write failed (IHDR)");
    const char k_idat[4] = {'I','D','A','T'};
    if (!write_chunk(k_idat, compressed.data(), compressed.size()))
        return Result::fail("PNG write failed (IDAT)");
    const char k_iend[4] = {'I','E','N','D'};
    if (!write_chunk(k_iend, nullptr, 0)) return Result::fail("PNG write failed (IEND)");

    return Result::ok_result("PNG encoded");
}

bool encode_png_framebuffer(const std::string& path, const Framebuffer& fb) {
    const std::int32_t w = fb.width();
    const std::int32_t h = fb.height();
    const std::uint32_t row_pitch = static_cast<std::uint32_t>(w) * 4u;
    const auto& pixels = fb.pixels();
    std::vector<std::uint8_t> rgba8(static_cast<std::size_t>(w) * h * 4);
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        rgba8[i * 4] = pixels[i].r;
        rgba8[i * 4 + 1] = pixels[i].g;
        rgba8[i * 4 + 2] = pixels[i].b;
        rgba8[i * 4 + 3] = pixels[i].a;
    }
    return encode_png(path, w, h, rgba8.data(), row_pitch).ok;
}

} // namespace sre
