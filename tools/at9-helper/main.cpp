// RetroTile - One-shot root helper payload that encodes /data/retrotile/.at9_in.pcm
// (raw 48 kHz stereo signed 16-bit PCM) into /data/retrotile/.at9_out.at9 using
// Sony's native /system/common/lib/libSceAt9Enc.sprx.
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later

#include <ps5/kernel.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <unistd.h>
#include <vector>

extern "C" int sceKernelLoadStartModule(const char *path, std::size_t args, const void *argp,
                                        std::uint32_t flags, const void *opt, int *res);

namespace
{

constexpr const char *kInPath = "/data/retrotile/.at9_in.pcm";
constexpr const char *kOutPath = "/data/retrotile/.at9_out.at9";
constexpr const char *kErrPath = "/data/retrotile/.at9_err.txt";
constexpr const char *kDonePath = "/data/retrotile/.at9_done";

struct SceAt9EncParam
{
    std::uint32_t size;               // +0x00: 0x34
    std::uint32_t channels;           // +0x04: 2
    std::uint32_t samplingRate;       // +0x08: 48000
    std::uint32_t bitRateKbps;        // +0x0c: 144
    std::uint32_t wordLengthBytes;    // +0x10: 2 (int16 PCM)
    std::uint32_t framesInSuperframe; // +0x14: 4
    std::uint32_t dualMode;           // +0x18: 0
    std::uint32_t isbd;               // +0x1c: 0
    std::uint32_t loopStart;          // +0x20: 0
    std::uint32_t loopEnd;            // +0x24: 0
    std::uint32_t loopCount;          // +0x28: 0
    std::uint32_t configFormat;       // +0x2c: 0
    std::uint32_t outConfigData;      // +0x30: output
};
static_assert(sizeof(SceAt9EncParam) == 0x34);

using At9QueryMemFn = std::int32_t (*)(SceAt9EncParam *, std::int32_t *, std::int32_t *);
using At9CreateFn = std::int32_t (*)(void *, SceAt9EncParam *, std::int32_t, std::int32_t *);
using At9EncodeFn = std::int32_t (*)(void *, const void *, void *, std::uint32_t, std::uint32_t,
                                     std::uint32_t *, std::uint32_t *, std::int32_t *);
using At9FlushFn = std::int32_t (*)(void *, void *, std::uint32_t, std::uint32_t *, std::int32_t *);

void write_file(const char *path, const void *data, std::size_t size)
{
    const int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return;
    const auto *p = static_cast<const unsigned char *>(data);
    std::size_t off = 0;
    while (off < size)
    {
        const ssize_t w = ::write(fd, p + off, size - off);
        if (w <= 0)
            break;
        off += static_cast<std::size_t>(w);
    }
    ::close(fd);
}

void finish_err(const std::string &msg)
{
    write_file(kErrPath, msg.data(), msg.size());
    write_file(kDonePath, "0\n", 2);
}

} // namespace

int main()
{
    std::vector<unsigned char> pcm;
    {
        const int fd = ::open(kInPath, O_RDONLY);
        if (fd < 0)
        {
            finish_err("cannot open .at9_in.pcm");
            return 1;
        }
        unsigned char buf[16384];
        ssize_t n = 0;
        while ((n = ::read(fd, buf, sizeof(buf))) > 0)
            pcm.insert(pcm.end(), buf, buf + n);
        ::close(fd);
    }
    const std::size_t pcm_size = pcm.size() & ~std::size_t(3);
    if (pcm_size < 4096)
    {
        finish_err("PCM input too short");
        return 1;
    }

    int res = 0;
    const int h = sceKernelLoadStartModule("/system/common/lib/libSceAt9Enc.sprx", 0, nullptr, 0,
                                           nullptr, &res);
    if (h < 0)
    {
        char msg[96];
        std::snprintf(msg, sizeof(msg), "load libSceAt9Enc.sprx failed (0x%x)",
                      static_cast<unsigned>(h));
        finish_err(msg);
        return 1;
    }

    const pid_t pid = ::getpid();
    std::uint32_t kh = 0;
    (void)kernel_dynlib_handle(pid, "libSceAt9Enc.sprx", &kh);
    const std::uint32_t use_h = kh != 0 ? kh : static_cast<std::uint32_t>(h);
    auto fn_query = reinterpret_cast<At9QueryMemFn>(
        kernel_dynlib_dlsym(pid, use_h, "sceAt9EncQueryMemSize"));
    auto fn_create = reinterpret_cast<At9CreateFn>(
        kernel_dynlib_dlsym(pid, use_h, "sceAt9EncCreateEncoder"));
    auto fn_encode =
        reinterpret_cast<At9EncodeFn>(kernel_dynlib_dlsym(pid, use_h, "sceAt9EncEncode"));
    auto fn_flush = reinterpret_cast<At9FlushFn>(kernel_dynlib_dlsym(pid, use_h, "sceAt9EncFlush"));
    if (fn_query == nullptr || fn_create == nullptr || fn_encode == nullptr || fn_flush == nullptr)
    {
        finish_err("libSceAt9Enc symbols unavailable");
        return 1;
    }

    constexpr std::uint32_t kRate = 48000;
    constexpr std::uint32_t kChannels = 2;
    constexpr std::uint32_t kBitrateKbps = 192;
    constexpr std::uint32_t kFramesPerSuper = 4;
    constexpr std::uint32_t kSuperSamples = 256u * kFramesPerSuper;
    constexpr std::uint32_t kSuperBytes = (kBitrateKbps * 1000u / 8u) * kSuperSamples / kRate; // 512
    constexpr std::uint32_t kEncoderDelay = 256;

    SceAt9EncParam param = {};
    param.size = sizeof(SceAt9EncParam);
    param.channels = kChannels;
    param.samplingRate = kRate;
    param.bitRateKbps = kBitrateKbps;
    param.wordLengthBytes = 2;
    param.framesInSuperframe = kFramesPerSuper;
    param.loopStart = 0xFFFFFF01u; // SCE_AT9_ENC_PARAM_DEFAULT (nbands: auto)
    param.loopEnd = 0xFFFFFF01u;   // SCE_AT9_ENC_PARAM_DEFAULT (isband: auto)
    param.loopCount = 0xFFFFFF01u; // SCE_AT9_ENC_PARAM_DEFAULT (gradmode: auto)

    std::int32_t mem_size = 0;
    std::int32_t internal_rc = 0;
    std::int32_t rc = fn_query(&param, &mem_size, &internal_rc);
    if (rc != 0 || mem_size <= 0)
    {
        char msg[96];
        std::snprintf(msg, sizeof(msg), "sceAt9EncQueryMemSize failed (0x%x / %d)",
                      static_cast<unsigned>(rc), internal_rc);
        finish_err(msg);
        return 1;
    }

    std::vector<std::uint64_t> work((static_cast<std::size_t>(mem_size) + 7u) / 8u, 0);
    rc = fn_create(work.data(), &param, mem_size, &internal_rc);
    if (rc != 0)
    {
        char msg[96];
        std::snprintf(msg, sizeof(msg), "sceAt9EncCreateEncoder failed (0x%x / %d)",
                      static_cast<unsigned>(rc), internal_rc);
        finish_err(msg);
        return 1;
    }

    const std::size_t total_pcm_frames = pcm_size / 4u;
    std::vector<unsigned char> payload;
    payload.reserve((total_pcm_frames / kSuperSamples + 4u) * kSuperBytes);

    const unsigned char *in_ptr = pcm.data();
    std::size_t in_rem = pcm_size;
    unsigned char out_buf[4096];
    while (in_rem > 0)
    {
        const std::uint32_t chunk =
            static_cast<std::uint32_t>(std::min<std::size_t>(in_rem, kSuperSamples * 4u));
        std::uint32_t out_bytes = 0;
        std::uint32_t used_bytes = 0;
        rc = fn_encode(work.data(), in_ptr, out_buf, chunk, sizeof(out_buf), &out_bytes,
                       &used_bytes, &internal_rc);
        if (rc != 0)
        {
            char msg[96];
            std::snprintf(msg, sizeof(msg), "sceAt9EncEncode failed (0x%x / %d)",
                          static_cast<unsigned>(rc), internal_rc);
            finish_err(msg);
            return 1;
        }
        if (out_bytes > 0)
            payload.insert(payload.end(), out_buf, out_buf + out_bytes);
        if (used_bytes == 0)
            break;
        in_ptr += used_bytes;
        in_rem -= used_bytes;
    }
    for (int i = 0; i < 8; ++i)
    {
        std::uint32_t out_bytes = 0;
        rc = fn_flush(work.data(), out_buf, sizeof(out_buf), &out_bytes, &internal_rc);
        if (rc != 0 || out_bytes == 0)
            break;
        payload.insert(payload.end(), out_buf, out_buf + out_bytes);
    }
    if (payload.empty())
    {
        finish_err("libSceAt9Enc produced no output");
        return 1;
    }

    unsigned char cfg[4] = {};
    std::memcpy(cfg, &param.outConfigData, 4);
    if (cfg[0] != 0xFE && cfg[3] == 0xFE)
    {
        std::swap(cfg[0], cfg[3]);
        std::swap(cfg[1], cfg[2]);
    }

    static constexpr unsigned char kAt9Guid[16] = {
        0xd2, 0x42, 0xe1, 0x47, 0xba, 0x36, 0x8d, 0x4d,
        0x88, 0xfc, 0x61, 0x65, 0x4f, 0x8c, 0x83, 0x6c};
    auto put16 = [](std::vector<unsigned char> &v, std::uint16_t x) {
        v.push_back(static_cast<unsigned char>(x));
        v.push_back(static_cast<unsigned char>(x >> 8));
    };
    auto put32 = [](std::vector<unsigned char> &v, std::uint32_t x) {
        v.push_back(static_cast<unsigned char>(x));
        v.push_back(static_cast<unsigned char>(x >> 8));
        v.push_back(static_cast<unsigned char>(x >> 16));
        v.push_back(static_cast<unsigned char>(x >> 24));
    };

    std::vector<unsigned char> out;
    out.reserve(256 + payload.size());
    out.insert(out.end(), {'R', 'I', 'F', 'F'});
    put32(out, 0);
    out.insert(out.end(), {'W', 'A', 'V', 'E'});

    out.insert(out.end(), {'f', 'm', 't', ' '});
    put32(out, 52);
    put16(out, 0xFFFE);
    put16(out, static_cast<std::uint16_t>(kChannels));
    put32(out, kRate);
    put32(out, kBitrateKbps * 1000u / 8u);
    put16(out, static_cast<std::uint16_t>(kSuperBytes));
    put16(out, 0);
    put16(out, 34);
    put16(out, static_cast<std::uint16_t>(kSuperSamples));
    put32(out, 0x00000003u);
    out.insert(out.end(), kAt9Guid, kAt9Guid + 16);
    put32(out, 1u); // versionInfo = 1 (matches Sony at9tool / PS5 Home Screen)
    out.insert(out.end(), cfg, cfg + 4);
    put32(out, 0u);

    const auto total_samples = static_cast<std::uint32_t>(total_pcm_frames);
    out.insert(out.end(), {'f', 'a', 'c', 't'});
    put32(out, 12);
    put32(out, total_samples);
    put32(out, kEncoderDelay);
    put32(out, kEncoderDelay);

    // smpl chunk matching Sony at9tool byte-for-byte
    out.insert(out.end(), {'s', 'm', 'p', 'l'});
    put32(out, 60);
    put32(out, 0);      // dwManufacturer
    put32(out, 0);      // dwProduct
    put32(out, 20833u); // dwSamplePeriod (1e9 / 48000 = 0x5161)
    put32(out, 60u);    // dwMIDIUnityNote (0x3c)
    put32(out, 0);      // dwMIDIPitchFraction
    put32(out, 0);      // dwSMPTEFormat
    put32(out, 0);      // dwSMPTEOffset
    put32(out, 1u);     // dwSampleLoops
    put32(out, 24u);    // cbSamplerData (0x18)
    put32(out, 0);      // dwIdentifier
    put32(out, 0);      // dwType (forward loop)
    put32(out, kEncoderDelay);
    put32(out, total_samples > 0 ? (total_samples + kEncoderDelay - 1u) : kEncoderDelay);
    put32(out, 0);
    put32(out, 0);

    out.insert(out.end(), {'d', 'a', 't', 'a'});
    put32(out, static_cast<std::uint32_t>(payload.size()));
    out.insert(out.end(), payload.begin(), payload.end());
    if ((payload.size() & 1u) != 0)
        out.push_back(0);

    const auto riff_sz = static_cast<std::uint32_t>(out.size() - 8);
    out[4] = static_cast<unsigned char>(riff_sz);
    out[5] = static_cast<unsigned char>(riff_sz >> 8);
    out[6] = static_cast<unsigned char>(riff_sz >> 16);
    out[7] = static_cast<unsigned char>(riff_sz >> 24);

    write_file(kOutPath, out.data(), out.size());
    write_file(kDonePath, "1\n", 2);
    return 0;
}
