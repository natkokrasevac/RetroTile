// ps5fwdgen - Image encoders for forwarder art.
// Copyright (C) 2026 heydemoura
// SPDX-License-Identifier: GPL-3.0-or-later
//
// image.cpp - see image.hpp.
//
// The BC7 (mode 6) encoder and the DDS (DX10) header writer below are a direct
// port of the encoder used by https://ps5-forwarder.mph.am (its bundled module
// 1212). The integer math is transcribed verbatim from the JavaScript so the
// output is bit-identical for the same RGBA input: the same endpoint fit
// (`s`), the same `(x+1)>>1` rounding and clamp to 0..127, the same
// `2*i+parity` reconstruction, the same interpolation table, the same
// endpoint-swap-when-first-index-high-bit rule, and the same LSB-first bit
// packing.

#include "fwd/image.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <utility>

// The build compiles third_party with -w, but this translation unit is built
// with -Wall -Wextra, so silence stb's warnings around the implementation
// includes. The include paths resolve from the repo root (the build passes
// -Isrc and uses the repo root as an include dir), hence the "third_party/..."
// spelling.
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunknown-warning-option"
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wunused-but-set-variable"
#pragma clang diagnostic ignored "-Wsign-compare"
#pragma clang diagnostic ignored "-Wsign-conversion"
#pragma clang diagnostic ignored "-Wcast-qual"
#pragma clang diagnostic ignored "-Wdouble-promotion"
#pragma clang diagnostic ignored "-Wimplicit-int-conversion"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpragmas"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#include "third_party/stb/stb_image.h"
#include "third_party/stb/stb_image_write.h"
#include "third_party/stb/stb_image_resize2.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace fwd
{
namespace
{

// ---------------------------------------------------------------------------
// BC7 mode-6 encoder (port of module 1212's `i`, `s` and the inner packer).
// ---------------------------------------------------------------------------

// 4-bit interpolation weights (JS: `a=[0,4,9,...,64]`).
constexpr int kWeights[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 56, 60, 64};

// Port of `s(A,e,t)`: given 4 input channel values `in`, pick the parity (p-bit)
// that minimizes reconstruction error, write the 7-bit endpoint values into
// `ep7` and the reconstructed 8-bit values into `recon8`. Returns the parity.
int fit_endpoint(const int in[4], int ep7[4], int recon8[4])
{
    int parity = 0;
    long long best = -1; // stands in for JS `1/0` (+Infinity)
    for (int e = 0; e <= 1; ++e)
    {
        long long err = 0;
        for (int c = 0; c < 4; ++c)
        {
            int s = (in[c] - e + 1) >> 1;
            if (s < 0)
                s = 0;
            if (s > 127)
                s = 127;
            err += std::abs(2 * s + e - in[c]);
        }
        if (best < 0 || err < best)
        {
            best = err;
            parity = e;
        }
    }
    for (int c = 0; c < 4; ++c)
    {
        int v = (in[c] - parity + 1) >> 1;
        if (v < 0)
            v = 0;
        if (v > 127)
            v = 127;
        ep7[c] = v;
        recon8[c] = 2 * v + parity;
    }
    return parity;
}

// Port of the inner anonymous packer. `texels` holds 16 RGBA texels (64 ints),
// `out` receives the 16-byte BC7 block.
void encode_block(const int texels[64], unsigned char out[16])
{
    int mn[4] = {255, 255, 255, 255};
    int mx[4] = {0, 0, 0, 0};
    for (int t = 0; t < 16; ++t)
    {
        for (int c = 0; c < 4; ++c)
        {
            int a = texels[4 * t + c];
            if (a < mn[c])
                mn[c] = a;
            if (a > mx[c])
                mx[c] = a;
        }
    }

    // r/oo: 7-bit endpoints; l/cc: reconstructed 8-bit endpoints.
    int r[4], l[4], oo[4], cc[4];
    int d = fit_endpoint(mn, r, l);
    int g = fit_endpoint(mx, oo, cc);

    // Interpolated palette: 16 entries (one per weight).
    int h[64];
    for (int A = 0; A < 16; ++A)
    {
        int w = kWeights[A];
        for (int c = 0; c < 4; ++c)
        {
            h[4 * A + c] = (l[c] * (64 - w) + cc[c] * w + 32) >> 6;
        }
    }

    // Choose the nearest palette entry for each texel.
    int B[16];
    for (int t = 0; t < 16; ++t)
    {
        int best = 0;
        long long bestd = -1;
        for (int s = 0; s < 16; ++s)
        {
            long long dist = 0;
            for (int c = 0; c < 4; ++c)
            {
                int diff = texels[4 * t + c] - h[4 * s + c];
                dist += static_cast<long long>(diff) * diff;
            }
            if (bestd < 0 || dist < bestd)
            {
                bestd = dist;
                best = s;
            }
        }
        B[t] = best;
    }

    // BC7 mode 6 requires the first index's high bit to be 0; if not, invert
    // all indices and swap the endpoints (and their parities).
    if (B[0] >= 8)
    {
        for (int i = 0; i < 16; ++i)
            B[i] = 15 - B[i];
        for (int i = 0; i < 4; ++i)
        {
            int tmp = r[i];
            r[i] = oo[i];
            oo[i] = tmp;
        }
        int tmp = d;
        d = g;
        g = tmp;
    }

    for (int i = 0; i < 16; ++i)
        out[i] = 0;

    int bitpos = 0;
    auto u = [&](int value, int bits)
    {
        for (int s = 0; s < bits; ++s)
        {
            if ((value >> s) & 1)
            {
                out[(bitpos + s) >> 3] |= static_cast<unsigned char>(1 << ((bitpos + s) & 7));
            }
        }
        bitpos += bits;
    };

    u(64, 7); // mode-6 header (7 bits = 0b1000000)
    for (int A = 0; A < 4; ++A)
    {
        u(r[A], 7);
        u(oo[A], 7);
    }
    u(d, 1);
    u(g, 1);
    u(B[0], 3);
    for (int A = 1; A < 16; ++A)
        u(B[A], 4);
}

// Port of `i(A,w,h)`: gather 4x4 blocks row-major and pack each to BC7.
std::vector<unsigned char> bc7_encode(const unsigned char *rgba, int w, int h)
{
    int nbx = w >> 2;
    int nby = h >> 2;
    std::vector<unsigned char> blocks(static_cast<std::size_t>(nbx) * nby * 16);
    int texels[64];
    std::size_t c = 0;
    for (int by = 0; by < nby; ++by)
    {
        for (int bx = 0; bx < nbx; ++bx)
        {
            for (int a = 0; a < 4; ++a)
            {
                std::size_t base = (static_cast<std::size_t>(4 * by + a) * w + 4 * bx) * 4;
                for (int e = 0; e < 4; ++e)
                {
                    std::size_t src = base + static_cast<std::size_t>(4 * e);
                    int idx = (4 * a + e) * 4;
                    texels[idx] = rgba[src];
                    texels[idx + 1] = rgba[src + 1];
                    texels[idx + 2] = rgba[src + 2];
                    texels[idx + 3] = rgba[src + 3];
                }
            }
            encode_block(texels, blocks.data() + c);
            c += 16;
        }
    }
    return blocks;
}

// Port of `l(...)`: wrap BC7 blocks in a 148-byte DDS (DX10) header.
void put_u32(std::vector<unsigned char> &v, std::size_t off, std::uint32_t val)
{
    v[off + 0] = static_cast<unsigned char>(val & 0xff);
    v[off + 1] = static_cast<unsigned char>((val >> 8) & 0xff);
    v[off + 2] = static_cast<unsigned char>((val >> 16) & 0xff);
    v[off + 3] = static_cast<unsigned char>((val >> 24) & 0xff);
}

std::vector<unsigned char> wrap_dds(const std::vector<unsigned char> &blocks, int out_w, int out_h)
{
    std::vector<unsigned char> out(148 + blocks.size(), 0);
    out[0] = 68;             // 'D'
    out[1] = 68;             // 'D'
    out[2] = 83;             // 'S'
    out[3] = 32;             // ' '
    put_u32(out, 4, 124);    // header size
    put_u32(out, 8, 528391); // DDSD flags (verbatim from JS)
    put_u32(out, 12, static_cast<std::uint32_t>(out_h));
    put_u32(out, 16, static_cast<std::uint32_t>(out_w));
    put_u32(out, 20, static_cast<std::uint32_t>(blocks.size())); // linearSize
    put_u32(out, 28, 1);                                         // mipCount
    put_u32(out, 76, 32);                                        // pixelformat size
    put_u32(out, 80, 4);                                         // DDPF_FOURCC
    out[84] = 68;                                                // 'D'
    out[85] = 88;                                                // 'X'
    out[86] = 49;                                                // '1'
    out[87] = 48;                                                // '0'
    put_u32(out, 108, 4096);                                     // DDSCAPS_TEXTURE
    // DX10 header at offset 128.
    put_u32(out, 128, 98); // DXGI_FORMAT_BC7_UNORM
    put_u32(out, 132, 3);  // D3D10_RESOURCE_DIMENSION_TEXTURE2D
    put_u32(out, 136, 0);  // miscFlag
    put_u32(out, 140, 1);  // arraySize
    put_u32(out, 144, 0);  // miscFlags2
    std::memcpy(out.data() + 148, blocks.data(), blocks.size());
    return out;
}

// stb_image_write sink into a std::vector.
void png_write_cb(void *ctx, void *data, int size)
{
    auto *v = static_cast<std::vector<unsigned char> *>(ctx);
    const unsigned char *p = static_cast<const unsigned char *>(data);
    v->insert(v->end(), p, p + size);
}

} // namespace

bool decode_image(const unsigned char *data, std::size_t size, int &w, int &h,
                  std::vector<unsigned char> &out_rgba)
{
    if (data == nullptr || size == 0)
        return false;
    int comp = 0;
    unsigned char *px = stbi_load_from_memory(data, static_cast<int>(size), &w, &h, &comp, 4);
    if (px == nullptr)
        return false;
    out_rgba.assign(px, px + static_cast<std::size_t>(w) * h * 4);
    stbi_image_free(px);
    return true;
}

std::vector<unsigned char> make_icon_png_rgba_sized(const unsigned char *rgba, int w, int h,
                                                    int out_side)
{
    if (rgba == nullptr || w <= 0 || h <= 0 || out_side <= 0)
        return {};

    // Center-crop to a square of side = min(w, h).
    int side = std::min(w, h);
    int ox = (w - side) / 2;
    int oy = (h - side) / 2;
    std::vector<unsigned char> square(static_cast<std::size_t>(side) * side * 4);
    for (int y = 0; y < side; ++y)
    {
        const unsigned char *srow = rgba + (static_cast<std::size_t>(y + oy) * w + ox) * 4;
        std::memcpy(square.data() + static_cast<std::size_t>(y) * side * 4, srow,
                    static_cast<std::size_t>(side) * 4);
    }

    // Resize to out_side x out_side (sRGB-aware, high quality).
    std::vector<unsigned char> icon(static_cast<std::size_t>(out_side) * out_side * 4);
    if (stbir_resize_uint8_srgb(square.data(), side, side, 0, icon.data(), out_side, out_side, 0,
                                STBIR_RGBA) == nullptr)
    {
        return {};
    }

    std::vector<unsigned char> out;
    if (stbi_write_png_to_func(png_write_cb, &out, out_side, out_side, 4, icon.data(),
                               out_side * 4) == 0)
    {
        return {};
    }
    return out;
}

std::vector<unsigned char> make_icon_png_rgba(const unsigned char *rgba, int w, int h)
{
    return make_icon_png_rgba_sized(rgba, w, h, kIconSize);
}

std::vector<unsigned char> make_logo_png(const unsigned char *data, std::size_t size, int max_w,
                                         int max_h)
{
    int w = 0, h = 0;
    std::vector<unsigned char> rgba;
    if (!decode_image(data, size, w, h, rgba) || w <= 0 || h <= 0)
        return {};
    int out_w = w;
    int out_h = h;
    if (max_w > 0 && max_h > 0 && (w > max_w || h > max_h))
    {
        const double scale =
            std::min(static_cast<double>(max_w) / w, static_cast<double>(max_h) / h);
        out_w = std::max(1, static_cast<int>(std::lround(w * scale)));
        out_h = std::max(1, static_cast<int>(std::lround(h * scale)));
    }
    const unsigned char *src = rgba.data();
    std::vector<unsigned char> resized;
    if (out_w != w || out_h != h)
    {
        resized.resize(static_cast<std::size_t>(out_w) * static_cast<std::size_t>(out_h) * 4u);
        if (stbir_resize_uint8_srgb(rgba.data(), w, h, 0, resized.data(), out_w, out_h, 0,
                                    STBIR_RGBA) == nullptr)
            return {};
        src = resized.data();
    }
    std::vector<unsigned char> out;
    if (stbi_write_png_to_func(png_write_cb, &out, out_w, out_h, 4, src, out_w * 4) == 0)
        return {};
    return out;
}

std::vector<unsigned char> make_icon_png(const unsigned char *data, std::size_t size)
{
    int w = 0, h = 0;
    std::vector<unsigned char> rgba;
    if (!decode_image(data, size, w, h, rgba))
        return {};
    return make_icon_png_rgba(rgba.data(), w, h);
}

std::vector<unsigned char> make_poster_icon_png(const unsigned char *data, std::size_t size)
{
    int w = 0, h = 0;
    std::vector<unsigned char> rgba;
    if (!decode_image(data, size, w, h, rgba))
        return {};
    if (w == h)
        return make_icon_png_rgba(rgba.data(), w, h);

    // How much detail each line across the long side holds: the sum of the steps
    // in brightness between neighbouring pixels. A plain or softly shaded
    // background scores next to nothing; a logo, lettering or a picture scores high.
    const bool tall = h > w;
    const int length = tall ? h : w;
    const int across = tall ? w : h;
    const auto light = [&](int along, int cross)
    {
        const unsigned char *p =
            rgba.data() +
            (static_cast<std::size_t>(tall ? along : cross) * w + (tall ? cross : along)) * 4;
        return (p[0] * 54 + p[1] * 183 + p[2] * 19) >> 8;
    };
    std::vector<long> detail(static_cast<std::size_t>(length), 0);
    long most = 0;
    for (int along = 0; along < length; ++along)
    {
        long sum = 0;
        for (int cross = 1; cross < across; ++cross)
            sum += std::abs(light(along, cross) - light(along, cross - 1));
        detail[static_cast<std::size_t>(along)] = sum;
        most = std::max(most, sum);
    }
    // The stretch of lines that hold artwork, and the square cut around its middle.
    int first = 0;
    int last = length - 1;
    if (most > 0)
    {
        const long enough = most / 8;
        while (first < last && detail[static_cast<std::size_t>(first)] < enough)
            ++first;
        while (last > first && detail[static_cast<std::size_t>(last)] < enough)
            --last;
    }
    const int start = std::clamp((first + last + 1) / 2 - across / 2, 0, length - across);

    std::vector<unsigned char> square(static_cast<std::size_t>(across) * across * 4);
    for (int y = 0; y < across; ++y)
        std::memcpy(
            square.data() + static_cast<std::size_t>(y) * across * 4,
            rgba.data() +
                (static_cast<std::size_t>(y + (tall ? start : 0)) * w + (tall ? 0 : start)) * 4,
            static_cast<std::size_t>(across) * 4);
    return make_icon_png_rgba(square.data(), across, across);
}

std::vector<unsigned char> make_background_dds_rgba_sized(const unsigned char *rgba, int w, int h,
                                                          int out_w, int out_h)
{
    if (rgba == nullptr || w <= 0 || h <= 0 || out_w <= 0 || out_h <= 0)
        return {};

    // backgroundRgba(): COVER scale factor so the image fills the out_w x out_h
    // canvas, then center-crop the overflow.
    double t = std::max(static_cast<double>(out_w) / w, static_cast<double>(out_h) / h);
    long sw = std::lround(w * t);
    long sh = std::lround(h * t);
    if (sw < out_w)
        sw = out_w;
    if (sh < out_h)
        sh = out_h;

    std::vector<unsigned char> scaled(static_cast<std::size_t>(sw) * static_cast<std::size_t>(sh) *
                                      4);
    if (stbir_resize_uint8_srgb(rgba, w, h, 0, scaled.data(), static_cast<int>(sw),
                                static_cast<int>(sh), 0, STBIR_RGBA) == nullptr)
    {
        return {};
    }

    // Center-crop to exactly out_w x out_h.
    std::vector<unsigned char> canvas(static_cast<std::size_t>(out_w) * out_h * 4);
    int ox = static_cast<int>((sw - out_w) / 2);
    int oy = static_cast<int>((sh - out_h) / 2);
    for (int y = 0; y < out_h; ++y)
    {
        const unsigned char *srow =
            scaled.data() +
            (static_cast<std::size_t>(y + oy) * static_cast<std::size_t>(sw) + ox) * 4;
        unsigned char *drow = canvas.data() + static_cast<std::size_t>(y) * out_w * 4;
        std::memcpy(drow, srow, static_cast<std::size_t>(out_w) * 4);
    }

    std::vector<unsigned char> blocks = bc7_encode(canvas.data(), out_w, out_h);
    return wrap_dds(blocks, out_w, out_h);
}

std::vector<unsigned char> make_background_dds_rgba(const unsigned char *rgba, int w, int h)
{
    return make_background_dds_rgba_sized(rgba, w, h, kBackgroundWidth, kBackgroundHeight);
}

std::vector<unsigned char> make_background_dds(const unsigned char *data, std::size_t size)
{
    int w = 0, h = 0;
    std::vector<unsigned char> rgba;
    if (!decode_image(data, size, w, h, rgba))
        return {};
    return make_background_dds_rgba(rgba.data(), w, h);
}

std::vector<unsigned char> make_background_dds_sized(const unsigned char *data, std::size_t size,
                                                     int out_w, int out_h)
{
    int w = 0, h = 0;
    std::vector<unsigned char> rgba;
    if (!decode_image(data, size, w, h, rgba))
        return {};
    return make_background_dds_rgba_sized(rgba.data(), w, h, out_w, out_h);
}

std::vector<unsigned char> encode_png_rgba(const unsigned char *rgba, int w, int h)
{
    if (rgba == nullptr || w <= 0 || h <= 0)
        return {};
    std::vector<unsigned char> out;
    if (stbi_write_png_to_func(png_write_cb, &out, w, h, 4, rgba, w * 4) == 0)
        return {};
    return out;
}

bool write_png_file(const char *path, const unsigned char *rgba, int w, int h)
{
    return stbi_write_png(path, w, h, 4, rgba, w * 4) != 0;
}

namespace
{

// Reads `bits` bits from a 128-bit block, LSB first.
std::uint32_t bc7_bits(const unsigned char *block, int &pos, int bits)
{
    std::uint32_t value = 0;
    for (int i = 0; i < bits; ++i, ++pos)
        value |= static_cast<std::uint32_t>((block[pos >> 3] >> (pos & 7)) & 1u) << i;
    return value;
}

// Decodes one mode-6 block to 16 RGBA pixels (row-major). False if the block
// is not mode 6.
bool bc7_decode_mode6(const unsigned char *block, unsigned char out[64])
{
    int pos = 0;
    if (bc7_bits(block, pos, 7) != 0x40u) // mode 6: six zero bits then a one
        return false;
    std::uint32_t e[8]; // R0 R1 G0 G1 B0 B1 A0 A1, 7 bits each
    for (std::uint32_t &v : e)
        v = bc7_bits(block, pos, 7);
    const std::uint32_t p0 = bc7_bits(block, pos, 1);
    const std::uint32_t p1 = bc7_bits(block, pos, 1);
    const std::uint32_t c0[4] = {(e[0] << 1) | p0, (e[2] << 1) | p0, (e[4] << 1) | p0,
                                 (e[6] << 1) | p0};
    const std::uint32_t c1[4] = {(e[1] << 1) | p1, (e[3] << 1) | p1, (e[5] << 1) | p1,
                                 (e[7] << 1) | p1};
    static const std::uint32_t kWeights[16] = {0,  4,  9,  13, 17, 21, 26, 30,
                                               34, 38, 43, 47, 51, 55, 60, 64};
    for (int i = 0; i < 16; ++i)
    {
        const std::uint32_t index = bc7_bits(block, pos, i == 0 ? 3 : 4);
        const std::uint32_t w = kWeights[index];
        for (int ch = 0; ch < 4; ++ch)
            out[i * 4 + ch] =
                static_cast<unsigned char>((c0[ch] * (64u - w) + c1[ch] * w + 32u) >> 6);
    }
    return true;
}

std::uint32_t get_u32(const unsigned char *p)
{
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

} // namespace

bool decode_bc7_dds(const unsigned char *dds, std::size_t size, int &w, int &h,
                    std::vector<unsigned char> &out_rgba, int max_width)
{
    if (dds == nullptr || size < 148 || std::memcmp(dds, "DDS ", 4) != 0 ||
        std::memcmp(dds + 84, "DX10", 4) != 0 || get_u32(dds + 128) != 98u)
        return false;
    const int height = static_cast<int>(get_u32(dds + 12));
    const int width = static_cast<int>(get_u32(dds + 16));
    if (width <= 0 || height <= 0 || (width & 3) != 0 || (height & 3) != 0)
        return false;
    const std::size_t blocks_x = static_cast<std::size_t>(width) / 4;
    const std::size_t blocks_y = static_cast<std::size_t>(height) / 4;
    if (size - 148 < blocks_x * blocks_y * 16)
        return false;

    const int step = (max_width > 0 && width > max_width) ? 2 : 1;
    w = width / step;
    h = height / step;
    out_rgba.assign(static_cast<std::size_t>(w) * h * 4, 0);
    const unsigned char *block = dds + 148;
    unsigned char px[64];
    for (std::size_t by = 0; by < blocks_y; ++by)
    {
        for (std::size_t bx = 0; bx < blocks_x; ++bx, block += 16)
        {
            if (!bc7_decode_mode6(block, px))
                return false;
            for (int y = 0; y < 4; y += step)
            {
                const std::size_t oy = (by * 4 + static_cast<std::size_t>(y)) / step;
                for (int x = 0; x < 4; x += step)
                {
                    const std::size_t ox = (bx * 4 + static_cast<std::size_t>(x)) / step;
                    std::memcpy(&out_rgba[(oy * static_cast<std::size_t>(w) + ox) * 4],
                                &px[(y * 4 + x) * 4], 4);
                }
            }
        }
    }
    return true;
}

namespace
{

struct BadgeStyle
{
    const char *label;
    const char *file;
    unsigned char r, g, b;
    bool dark_pill = false;
};

BadgeStyle badge_for_target(const std::string &target)
{
    if (target == "PPSA99248" || target == "PPSA98510")
        return {"PS1", "ps1.png", 28, 32, 42, false};
    if (target == "PPSA99203" || target == "PPSA99249")
        return {"PS2", "ps2.png", 0, 55, 145, false};
    if (target == "PPSA99008" || target == "PPSA99016")
        return {"SWITCH", "switch.png", 220, 16, 26, false};
    if (target == "PPSA99360")
        return {"NINTENDO", "nintendo.png", 220, 16, 26, false};
    if (target == "PPSA99021")
        return {"SWITCH 2", "switch-2.png", 220, 16, 26, false};
    if (target == "PPSA50011" || target == "PPSA83600" || target == "PPSA50360" ||
        target == "PPSA93442")
        return {"X360", "x360.png", 16, 124, 16, false};
    if (target == "PPSA99764")
        return {"GC", "gc.png", 91, 75, 154, false};
    if (target == "PPSA99002")
        return {"STEAM", "steam.png", 23, 26, 33, false};
    if (target == "PPSA99247")
        return {"DC", "dreamcast.png", 224, 96, 32, false};
    if (target == "PPSA98642")
        return {"SATURN", "saturn.png", 38, 72, 160, false};
    if (target == "PPSA98646" || target == "PPSA99922")
        return {"SNES", "snes.png", 96, 76, 164, false};
    if (target == "PPSA98643" || target == "PPSA99925")
        return {"PCE", "tg16.png", 214, 90, 28, false};
    if (target == "PPSA99921" || target == "PPSA98645")
        return {"GENESIS", "genesis.png", 24, 90, 178, false};
    if (target == "PPSA98647")
        return {"VB", "nintendo.png", 196, 24, 34, false};
    if (target == "PPSA99924")
        return {"ARCADE", "mame.png", 40, 44, 56, false};
    if (target == "PPSA99927")
        return {"ATARI", "atari-2600.png", 180, 42, 34, false};
    return {nullptr, nullptr, 0, 0, 0, false};
}

bool read_file_bytes(const std::string &path, std::vector<unsigned char> &out)
{
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (file == nullptr)
        return false;
    out.clear();
    unsigned char buf[4096];
    std::size_t got = 0;
    while ((got = std::fread(buf, 1, sizeof(buf), file)) > 0)
        out.insert(out.end(), buf, buf + got);
    const bool ok = std::ferror(file) == 0 && !out.empty();
    std::fclose(file);
    return ok;
}

float sd_round_box(float px, float py, float cx, float cy, float hx, float hy, float r)
{
    const float qx = std::fabs(px - cx) - hx + r;
    const float qy = std::fabs(py - cy) - hy + r;
    const float ox = std::max(qx, 0.0f);
    const float oy = std::max(qy, 0.0f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - r;
}

float sd_segment(float px, float py, float ax, float ay, float bx, float by)
{
    const float pax = px - ax;
    const float pay = py - ay;
    const float bax = bx - ax;
    const float bay = by - ay;
    const float denom = bax * bax + bay * bay;
    float h = denom > 1e-6f ? (pax * bax + pay * bay) / denom : 0.0f;
    h = std::clamp(h, 0.0f, 1.0f);
    const float dx = pax - bax * h;
    const float dy = pay - bay * h;
    return std::sqrt(dx * dx + dy * dy);
}

struct Seg
{
    float x0, y0, x1, y1;
};

float glyph_width_ratio(char c)
{
    if (c == 'I')
        return 0.45f;
    if (c == 'W')
        return 1.15f;
    return 0.82f;
}

float sd_glyph(char c, float px, float py, float gx, float gy, float gw, float gh)
{
    auto seg = [&](float x0, float y0, float x1, float y1)
    { return sd_segment(px, py, gx + x0 * gw, gy + y0 * gh, gx + x1 * gw, gy + y1 * gh); };
    float d = 1e6f;
    auto poly = [&](std::initializer_list<std::pair<float, float>> pts)
    {
        auto it = pts.begin();
        if (it == pts.end())
            return;
        auto prev = *it++;
        for (; it != pts.end(); ++it)
        {
            d = std::min(d, seg(prev.first, prev.second, it->first, it->second));
            prev = *it;
        }
    };
    switch (c)
    {
    case 'P':
        d = std::min(d, seg(0.16f, 0.02f, 0.16f, 0.98f));
        poly({{0.16f, 0.02f},
              {0.62f, 0.02f},
              {0.82f, 0.12f},
              {0.86f, 0.27f},
              {0.82f, 0.42f},
              {0.62f, 0.52f},
              {0.16f, 0.52f}});
        break;
    case 'S':
        poly({{0.84f, 0.15f},
              {0.66f, 0.02f},
              {0.34f, 0.02f},
              {0.16f, 0.16f},
              {0.16f, 0.33f},
              {0.34f, 0.46f},
              {0.68f, 0.54f},
              {0.86f, 0.68f},
              {0.86f, 0.85f},
              {0.66f, 0.98f},
              {0.34f, 0.98f},
              {0.14f, 0.85f}});
        break;
    case '1':
        poly({{0.24f, 0.22f}, {0.54f, 0.02f}, {0.54f, 0.98f}});
        d = std::min(d, seg(0.22f, 0.98f, 0.84f, 0.98f));
        break;
    case '2':
        poly({{0.16f, 0.22f},
              {0.34f, 0.02f},
              {0.66f, 0.02f},
              {0.84f, 0.18f},
              {0.84f, 0.36f},
              {0.16f, 0.98f},
              {0.86f, 0.98f}});
        break;
    case '3':
        poly({{0.18f, 0.15f},
              {0.38f, 0.02f},
              {0.68f, 0.02f},
              {0.84f, 0.17f},
              {0.84f, 0.35f},
              {0.66f, 0.48f},
              {0.44f, 0.48f}});
        poly({{0.66f, 0.48f},
              {0.86f, 0.63f},
              {0.86f, 0.83f},
              {0.66f, 0.98f},
              {0.36f, 0.98f},
              {0.16f, 0.84f}});
        break;
    case '6':
        poly({{0.78f, 0.10f},
              {0.58f, 0.02f},
              {0.34f, 0.06f},
              {0.16f, 0.30f},
              {0.16f, 0.74f},
              {0.34f, 0.98f},
              {0.66f, 0.98f},
              {0.84f, 0.80f},
              {0.84f, 0.58f},
              {0.66f, 0.44f},
              {0.34f, 0.44f},
              {0.16f, 0.60f}});
        break;
    case '0':
        poly({{0.50f, 0.02f},
              {0.76f, 0.12f},
              {0.86f, 0.36f},
              {0.86f, 0.64f},
              {0.76f, 0.88f},
              {0.50f, 0.98f},
              {0.24f, 0.88f},
              {0.14f, 0.64f},
              {0.14f, 0.36f},
              {0.24f, 0.12f},
              {0.50f, 0.02f}});
        break;
    case 'W':
        poly({{0.06f, 0.02f}, {0.26f, 0.98f}, {0.50f, 0.30f}, {0.74f, 0.98f}, {0.94f, 0.02f}});
        break;
    case 'I':
        d = std::min(d, seg(0.50f, 0.02f, 0.50f, 0.98f));
        break;
    case 'T':
        d = std::min(d, seg(0.08f, 0.02f, 0.92f, 0.02f));
        d = std::min(d, seg(0.50f, 0.02f, 0.50f, 0.98f));
        break;
    case 'C':
        poly({{0.84f, 0.18f},
              {0.66f, 0.02f},
              {0.36f, 0.02f},
              {0.16f, 0.22f},
              {0.16f, 0.78f},
              {0.36f, 0.98f},
              {0.66f, 0.98f},
              {0.84f, 0.82f}});
        break;
    case 'H':
        d = std::min(d, seg(0.16f, 0.02f, 0.16f, 0.98f));
        d = std::min(d, seg(0.84f, 0.02f, 0.84f, 0.98f));
        d = std::min(d, seg(0.16f, 0.49f, 0.84f, 0.49f));
        break;
    case 'X':
        d = std::min(d, seg(0.16f, 0.02f, 0.84f, 0.98f));
        d = std::min(d, seg(0.84f, 0.02f, 0.16f, 0.98f));
        break;
    case 'G':
        poly({{0.84f, 0.18f},
              {0.66f, 0.02f},
              {0.36f, 0.02f},
              {0.16f, 0.22f},
              {0.16f, 0.78f},
              {0.36f, 0.98f},
              {0.66f, 0.98f},
              {0.84f, 0.82f},
              {0.84f, 0.52f},
              {0.52f, 0.52f}});
        break;
    default:
        break;
    }
    return d;
}

void blend_over(unsigned char *dst, float r, float g, float b, float a)
{
    if (a <= 0.001f)
        return;
    const float inv = 1.0f - a;
    dst[0] = static_cast<unsigned char>(std::clamp(r * a + dst[0] * inv, 0.0f, 255.0f));
    dst[1] = static_cast<unsigned char>(std::clamp(g * a + dst[1] * inv, 0.0f, 255.0f));
    dst[2] = static_cast<unsigned char>(std::clamp(b * a + dst[2] * inv, 0.0f, 255.0f));
    dst[3] = 255;
}

} // namespace

std::vector<unsigned char> stamp_platform_badge_png(const std::vector<unsigned char> &png,
                                                    const std::string &target_title_id,
                                                    const std::string &badges_dir,
                                                    const std::string &badge_override)
{
    if (png.empty() || badge_override == "none")
        return png;
    BadgeStyle style = badge_for_target(target_title_id);
    std::string chosen_file;
    if (!badge_override.empty())
        chosen_file = badge_override;
    else if (style.file != nullptr)
        chosen_file = style.file;
    if (chosen_file.empty() && style.label == nullptr)
        return png;

    int w = 0;
    int h = 0;
    std::vector<unsigned char> rgba;
    if (!decode_image(png.data(), png.size(), w, h, rgba) || w < 64 || h < 64)
        return png;

    const float scale = static_cast<float>(w) / 512.0f;

    // Prefer the bundled official platform logo PNG inside a crisp white pill
    // (matching Sony's native PS5 home-screen badge aesthetic).
    if (!badges_dir.empty() && !chosen_file.empty())
    {
        std::vector<unsigned char> logo_bytes;
        int lw = 0;
        int lh = 0;
        std::vector<unsigned char> logo_rgba;
        if (read_file_bytes(badges_dir + "/" + chosen_file, logo_bytes) &&
            decode_image(logo_bytes.data(), logo_bytes.size(), lw, lh, logo_rgba) && lw > 0 &&
            lh > 0)
        {
            // Trim transparent borders around the logo so padding is uniform.
            int min_x = lw;
            int min_y = lh;
            int max_x = -1;
            int max_y = -1;
            for (int y = 0; y < lh; ++y)
            {
                for (int x = 0; x < lw; ++x)
                {
                    if (logo_rgba[(static_cast<std::size_t>(y) * lw + x) * 4 + 3] > 16)
                    {
                        min_x = std::min(min_x, x);
                        min_y = std::min(min_y, y);
                        max_x = std::max(max_x, x);
                        max_y = std::max(max_y, y);
                    }
                }
            }
            if (max_x >= min_x && max_y >= min_y)
            {
                const int cw = max_x - min_x + 1;
                const int ch = max_y - min_y + 1;
                std::vector<unsigned char> cropped(static_cast<std::size_t>(cw) * ch * 4);
                for (int y = 0; y < ch; ++y)
                {
                    std::memcpy(&cropped[static_cast<std::size_t>(y) * cw * 4],
                                &logo_rgba[(static_cast<std::size_t>(min_y + y) * lw + min_x) * 4],
                                static_cast<std::size_t>(cw) * 4);
                }
                const float max_logo_w = 196.0f * scale;
                const float max_logo_h = 34.0f * scale;
                const float fit = std::min(max_logo_w / static_cast<float>(cw),
                                           max_logo_h / static_cast<float>(ch));
                const int rw = std::max(1, static_cast<int>(std::lround(cw * fit)));
                const int rh = std::max(1, static_cast<int>(std::lround(ch * fit)));
                std::vector<unsigned char> resized(static_cast<std::size_t>(rw) * rh * 4);
                stbir_resize_uint8_linear(cropped.data(), cw, ch, cw * 4, resized.data(), rw, rh,
                                          rw * 4, STBIR_RGBA);

                const float pad_x = 18.0f * scale;
                const float pad_y = 11.0f * scale;
                const float pill_w = static_cast<float>(rw) + pad_x * 2.0f;
                const float pill_h = static_cast<float>(rh) + pad_y * 2.0f;
                const float margin = 20.0f * scale;
                const float radius = 12.0f * scale;

                const float cx = static_cast<float>(w) - margin - pill_w * 0.5f;
                const float cy = static_cast<float>(h) - margin - pill_h * 0.5f;
                const float hx = pill_w * 0.5f;
                const float hy = pill_h * 0.5f;

                const int x0 = std::max(0, static_cast<int>(cx - hx - 14.0f * scale));
                const int y0 = std::max(0, static_cast<int>(cy - hy - 10.0f * scale));
                const int x1 = std::min(w - 1, static_cast<int>(cx + hx + 14.0f * scale));
                const int y1 = std::min(h - 1, static_cast<int>(cy + hy + 18.0f * scale));

                for (int y = y0; y <= y1; ++y)
                {
                    for (int x = x0; x <= x1; ++x)
                    {
                        const float px = static_cast<float>(x) + 0.5f;
                        const float py = static_cast<float>(y) + 0.5f;
                        unsigned char *dst = &rgba[(static_cast<std::size_t>(y) * w + x) * 4];

                        const float d_sh =
                            sd_round_box(px, py, cx, cy + 4.0f * scale, hx, hy, radius);
                        if (d_sh < 10.0f * scale)
                        {
                            const float sh_a =
                                std::clamp(1.0f - (d_sh + 1.0f) / (11.0f * scale), 0.0f, 1.0f);
                            blend_over(dst, 0.0f, 0.0f, 0.0f, sh_a * sh_a * 0.55f);
                        }

                        const float d_box = sd_round_box(px, py, cx, cy, hx, hy, radius);
                        if (d_box < 1.2f)
                        {
                            const float fill_a = std::clamp(0.5f - d_box, 0.0f, 1.0f) * 0.96f;
                            if (style.dark_pill)
                            {
                                blend_over(dst, 18.0f, 20.0f, 26.0f, fill_a);
                                const float border = 2.0f * scale;
                                if (d_box > -border)
                                {
                                    const float rim_a =
                                        std::clamp(0.5f - d_box, 0.0f, 1.0f) *
                                        std::clamp(d_box + border, 0.0f, 1.0f) * 0.45f;
                                    blend_over(dst, 255.0f, 255.0f, 255.0f, rim_a);
                                }
                            }
                            else
                            {
                                blend_over(dst, 255.0f, 255.0f, 255.0f, fill_a);
                            }
                        }
                    }
                }

                const int lx0 = static_cast<int>(std::lround(cx - static_cast<float>(rw) * 0.5f));
                const int ly0 = static_cast<int>(std::lround(cy - static_cast<float>(rh) * 0.5f));
                for (int y = 0; y < rh; ++y)
                {
                    const int dy = ly0 + y;
                    if (dy < 0 || dy >= h)
                        continue;
                    for (int x = 0; x < rw; ++x)
                    {
                        const int dx = lx0 + x;
                        if (dx < 0 || dx >= w)
                            continue;
                        const unsigned char *src =
                            &resized[(static_cast<std::size_t>(y) * rw + x) * 4];
                        const float a = static_cast<float>(src[3]) / 255.0f;
                        unsigned char *dst = &rgba[(static_cast<std::size_t>(dy) * w + dx) * 4];
                        blend_over(dst, static_cast<float>(src[0]), static_cast<float>(src[1]),
                                   static_cast<float>(src[2]), a);
                    }
                }
                return make_icon_png_rgba(rgba.data(), w, h);
            }
        }
    }

    if (style.label == nullptr)
        return png;

    const float glyph_h = 28.0f * scale;
    const float glyph_gap = 6.0f * scale;
    const float stroke_r = 2.6f * scale;
    const std::size_t len = std::strlen(style.label);

    float text_w = 0.0f;
    for (std::size_t i = 0; i < len; ++i)
    {
        text_w += glyph_h * glyph_width_ratio(style.label[i]);
        if (i + 1 < len)
            text_w += glyph_gap;
    }

    const float pad_x = 20.0f * scale;
    const float pill_h = 56.0f * scale;
    const float pill_w = text_w + pad_x * 2.0f;
    const float margin = 22.0f * scale;
    const float radius = 14.0f * scale;

    const float cx = static_cast<float>(w) - margin - pill_w * 0.5f;
    const float cy = static_cast<float>(h) - margin - pill_h * 0.5f;
    const float hx = pill_w * 0.5f;
    const float hy = pill_h * 0.5f;

    const int x0 = std::max(0, static_cast<int>(cx - hx - 14.0f * scale));
    const int y0 = std::max(0, static_cast<int>(cy - hy - 10.0f * scale));
    const int x1 = std::min(w - 1, static_cast<int>(cx + hx + 14.0f * scale));
    const int y1 = std::min(h - 1, static_cast<int>(cy + hy + 18.0f * scale));

    const float text_x0 = cx - text_w * 0.5f;
    const float text_y0 = cy - glyph_h * 0.5f;

    for (int y = y0; y <= y1; ++y)
    {
        for (int x = x0; x <= x1; ++x)
        {
            const float px = static_cast<float>(x) + 0.5f;
            const float py = static_cast<float>(y) + 0.5f;
            unsigned char *dst = &rgba[(static_cast<std::size_t>(y) * w + x) * 4];

            // Soft drop shadow
            const float d_sh = sd_round_box(px, py, cx, cy + 4.0f * scale, hx, hy, radius);
            if (d_sh < 10.0f * scale)
            {
                const float sh_a =
                    std::clamp(1.0f - (d_sh + 1.0f) / (11.0f * scale), 0.0f, 1.0f);
                blend_over(dst, 0.0f, 0.0f, 0.0f, sh_a * sh_a * 0.55f);
            }

            // Pill fill + crisp border highlight
            const float d_box = sd_round_box(px, py, cx, cy, hx, hy, radius);
            if (d_box < 1.2f)
            {
                const float fill_a = std::clamp(0.5f - d_box, 0.0f, 1.0f) * 0.94f;
                blend_over(dst, static_cast<float>(style.r), static_cast<float>(style.g),
                           static_cast<float>(style.b), fill_a);
                const float border_a =
                    std::clamp(1.0f - std::fabs(d_box + 1.0f * scale) / (1.3f * scale), 0.0f,
                               1.0f) *
                    0.32f;
                blend_over(dst, 255.0f, 255.0f, 255.0f, border_a);
            }

            // Crisp vector glyphs
            if (d_box < 0.0f)
            {
                float gx = text_x0;
                float min_d = 1e6f;
                for (std::size_t i = 0; i < len; ++i)
                {
                    const float gw = glyph_h * glyph_width_ratio(style.label[i]);
                    min_d = std::min(min_d, sd_glyph(style.label[i], px, py, gx, text_y0, gw,
                                                     glyph_h));
                    gx += gw + glyph_gap;
                }
                const float text_a = std::clamp(0.6f - (min_d - stroke_r), 0.0f, 1.0f);
                blend_over(dst, 255.0f, 255.0f, 255.0f, text_a);
            }
        }
    }

    return make_icon_png_rgba(rgba.data(), w, h);
}

std::vector<unsigned char> make_badge_preview_png(const std::string &badge_path)
{
    std::vector<unsigned char> bytes;
    int lw = 0;
    int lh = 0;
    std::vector<unsigned char> logo_rgba;
    if (!read_file_bytes(badge_path, bytes) ||
        !decode_image(bytes.data(), bytes.size(), lw, lh, logo_rgba) || lw <= 0 || lh <= 0)
        return {};

    int min_x = lw, min_y = lh, max_x = -1, max_y = -1;
    for (int y = 0; y < lh; ++y)
    {
        for (int x = 0; x < lw; ++x)
        {
            if (logo_rgba[(static_cast<std::size_t>(y) * lw + x) * 4 + 3] > 16)
            {
                min_x = std::min(min_x, x);
                min_y = std::min(min_y, y);
                max_x = std::max(max_x, x);
                max_y = std::max(max_y, y);
            }
        }
    }
    if (max_x < min_x || max_y < min_y)
        return {};

    const int cw = max_x - min_x + 1;
    const int ch = max_y - min_y + 1;
    std::vector<unsigned char> cropped(static_cast<std::size_t>(cw) * ch * 4);
    for (int y = 0; y < ch; ++y)
    {
        std::memcpy(&cropped[static_cast<std::size_t>(y) * cw * 4],
                    &logo_rgba[(static_cast<std::size_t>(min_y + y) * lw + min_x) * 4],
                    static_cast<std::size_t>(cw) * 4);
    }

    constexpr int kOut = 256;
    const float fit = std::min(204.0f / static_cast<float>(cw), 140.0f / static_cast<float>(ch));
    const int rw = std::max(1, static_cast<int>(std::lround(cw * fit)));
    const int rh = std::max(1, static_cast<int>(std::lround(ch * fit)));
    std::vector<unsigned char> resized(static_cast<std::size_t>(rw) * rh * 4);
    stbir_resize_uint8_linear(cropped.data(), cw, ch, cw * 4, resized.data(), rw, rh, rw * 4,
                              STBIR_RGBA);

    // Crisp white background so monochrome black badges pop cleanly in the dark picker.
    std::vector<unsigned char> canvas(static_cast<std::size_t>(kOut) * kOut * 4, 255);
    const int ox = (kOut - rw) / 2;
    const int oy = (kOut - rh) / 2;
    for (int y = 0; y < rh; ++y)
    {
        for (int x = 0; x < rw; ++x)
        {
            const unsigned char *src = &resized[(static_cast<std::size_t>(y) * rw + x) * 4];
            unsigned char *dst = &canvas[(static_cast<std::size_t>(oy + y) * kOut + (ox + x)) * 4];
            blend_over(dst, static_cast<float>(src[0]), static_cast<float>(src[1]),
                       static_cast<float>(src[2]), static_cast<float>(src[3]) / 255.0f);
        }
    }

    std::vector<unsigned char> out;
    if (stbi_write_png_to_func(png_write_cb, &out, kOut, kOut, 4, canvas.data(), kOut * 4) == 0)
        return {};
    return out;
}

} // namespace fwd
