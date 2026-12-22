// ps5fwdgen - Convert audio (MP4/AAC, MP3, WAV) to PS5 ATRAC9 natively on PS5
// via the bundled one-shot root helper (assets/at9-helper/at9-enc.elf -> libSceAt9Enc.sprx),
// streaming decoded PCM directly to disk (~64 KB RAM peak) to stay well within
// the 128 MiB process heap.
// Copyright (C) 2026 heydemoura / natko
// SPDX-License-Identifier: GPL-3.0-or-later

#include "net/at9_convert.hpp"

#include "audio/at9.hpp"
#include "audio/mp4_aac.hpp"
#include "audio/wav.hpp"
#include "net/http.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__PROSPERO__) || defined(__ORBIS__)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wsign-compare"
#pragma clang diagnostic ignored "-Wconversion"
#endif
#include "../../third_party/dr_libs/dr_mp3.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace net
{

namespace
{

constexpr const char *kConvertUrl = "https://ps5-forwarder.mph.am/api/convert-at9";

#if defined(__PROSPERO__) || defined(__ORBIS__)

constexpr const char *kInPath = "/data/retrotile/.at9_in.pcm";
constexpr const char *kOutPath = "/data/retrotile/.at9_out.at9";
constexpr const char *kErrPath = "/data/retrotile/.at9_err.txt";
constexpr const char *kDonePath = "/data/retrotile/.at9_done";
constexpr std::size_t kTargetRate = 48000;
constexpr std::size_t kMaxFrames =
    static_cast<std::size_t>(fwd::at9::kMaxMusicSeconds * static_cast<double>(kTargetRate));

bool read_file_bytes(const char *path, std::vector<unsigned char> &out)
{
    out.clear();
    std::FILE *f = std::fopen(path, "rb");
    if (f == nullptr)
        return false;
    unsigned char buf[16384];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        out.insert(out.end(), buf, buf + n);
    const bool ok = std::ferror(f) == 0 && !out.empty();
    std::fclose(f);
    return ok;
}

// Streaming linear resampler + writer to 48 kHz stereo s16le PCM file (~16 KB RAM).
struct PcmStreamWriter
{
    std::FILE *file = nullptr;
    std::size_t skip_frames = 0;
    std::size_t skipped_frames = 0;
    std::size_t written_frames = 0;
    double sum_sq = 0.0;
    int peak = 0;
    double src_pos = 0.0;
    std::vector<std::int16_t> out_chunk;

    void account_samples(const std::int16_t *samples, std::size_t count)
    {
        for (std::size_t i = 0; i < count; ++i)
        {
            const int s = static_cast<int>(samples[i]);
            sum_sq += static_cast<double>(s) * static_cast<double>(s);
            const int absv = s < 0 ? -s : s;
            if (absv > peak)
                peak = absv;
        }
    }

    bool write_chunk(const std::int16_t *in, std::size_t in_frames, int src_rate, int src_ch)
    {
        if (file == nullptr || in == nullptr || in_frames == 0 || src_rate <= 0 || src_ch <= 0 ||
            written_frames >= kMaxFrames)
            return true;

        const std::size_t rem_frames = kMaxFrames - written_frames;
        if (src_rate == static_cast<int>(kTargetRate) && src_ch == 2)
        {
            std::size_t offset = 0;
            if (skipped_frames < skip_frames)
            {
                const std::size_t to_skip = std::min(in_frames, skip_frames - skipped_frames);
                skipped_frames += to_skip;
                offset = to_skip;
            }
            if (offset >= in_frames)
                return true;
            const std::size_t take = std::min(in_frames - offset, rem_frames);
            const std::int16_t *ptr = in + offset * 2u;
            if (std::fwrite(ptr, sizeof(std::int16_t) * 2u, take, file) != take)
                return false;
            account_samples(ptr, take * 2u);
            written_frames += take;
            return true;
        }

        const double ratio = static_cast<double>(src_rate) / static_cast<double>(kTargetRate);
        out_chunk.clear();
        while (src_pos < static_cast<double>(in_frames) && written_frames < kMaxFrames)
        {
            if (skipped_frames < skip_frames)
            {
                ++skipped_frames;
                src_pos += ratio;
                continue;
            }
            const std::size_t idx = std::min(static_cast<std::size_t>(src_pos), in_frames - 1);
            const std::size_t idx1 = std::min(idx + 1, in_frames - 1);
            const float frac = static_cast<float>(src_pos - static_cast<double>(idx));
            const int c1 = src_ch >= 2 ? 1 : 0;
            const float l =
                static_cast<float>(in[idx * static_cast<std::size_t>(src_ch)]) * (1.0f - frac) +
                static_cast<float>(in[idx1 * static_cast<std::size_t>(src_ch)]) * frac;
            const float r =
                static_cast<float>(in[idx * static_cast<std::size_t>(src_ch) + c1]) * (1.0f - frac) +
                static_cast<float>(in[idx1 * static_cast<std::size_t>(src_ch) + c1]) * frac;
            const auto sl = static_cast<std::int16_t>(std::clamp(std::lrintf(l), -32768L, 32767L));
            const auto sr = static_cast<std::int16_t>(std::clamp(std::lrintf(r), -32768L, 32767L));
            out_chunk.push_back(sl);
            out_chunk.push_back(sr);
            ++written_frames;
            src_pos += ratio;
        }
        src_pos -= static_cast<double>(in_frames);
        if (src_pos < 0.0)
            src_pos = 0.0;
        if (!out_chunk.empty())
        {
            if (std::fwrite(out_chunk.data(), sizeof(std::int16_t), out_chunk.size(), file) !=
                out_chunk.size())
                return false;
            account_samples(out_chunk.data(), out_chunk.size());
        }
        return true;
    }
};

// Streaming in-place pass over kInPath: gentle PS5 Home Screen loudness normalization
// (~-18 dBFS RMS, peak-limited to 0.92) + smooth 0.5 s cosine fade-in & 2.5 s fade-out.
void postprocess_pcm_file(const char *path, std::size_t total_frames, double sum_sq, int peak)
{
    if (total_frames == 0 || peak <= 0)
        return;
    const double total_samples = static_cast<double>(total_frames) * 2.0;
    const double rms = std::sqrt(sum_sq / total_samples);
    constexpr double kTargetRms = 0.125 * 32767.0; // ~-18 dBFS, matches retail PS5 tiles
    double gain = (rms > 32.0) ? (kTargetRms / rms) : 1.0;
    gain = std::clamp(gain, 0.25, 2.5);
    const double max_gain = (0.92 * 32767.0) / static_cast<double>(peak);
    if (gain > max_gain)
        gain = max_gain;

    const std::size_t fade_in = std::min<std::size_t>(kTargetRate / 2u, total_frames / 4u);
    const std::size_t fade_out =
        std::min<std::size_t>((kTargetRate * 5u) / 2u, total_frames / 4u);
    constexpr double kPi = 3.14159265358979323846;

    std::FILE *f = std::fopen(path, "r+b");
    if (f == nullptr)
        return;
    std::vector<std::int16_t> buf(8192); // 4096 stereo frames (~16 KB)
    std::size_t frame_idx = 0;
    while (frame_idx < total_frames)
    {
        const long pos = std::ftell(f);
        const std::size_t want_frames =
            std::min<std::size_t>(buf.size() / 2u, total_frames - frame_idx);
        const std::size_t got = std::fread(buf.data(), sizeof(std::int16_t) * 2u, want_frames, f);
        if (got == 0)
            break;
        for (std::size_t i = 0; i < got; ++i)
        {
            const std::size_t cur = frame_idx + i;
            double env = gain;
            if (fade_in > 0 && cur < fade_in)
            {
                const double t = static_cast<double>(cur) / static_cast<double>(fade_in);
                env *= 0.5 * (1.0 - std::cos(kPi * t));
            }
            if (fade_out > 0 && cur + fade_out >= total_frames)
            {
                const double rem = static_cast<double>(total_frames - 1u - cur);
                const double t = rem / static_cast<double>(fade_out);
                env *= 0.5 * (1.0 - std::cos(kPi * std::clamp(t, 0.0, 1.0)));
            }
            for (int c = 0; c < 2; ++c)
            {
                const double s =
                    static_cast<double>(buf[i * 2u + static_cast<std::size_t>(c)]) * env;
                buf[i * 2u + static_cast<std::size_t>(c)] =
                    static_cast<std::int16_t>(std::lrint(std::clamp(s, -32768.0, 32767.0)));
            }
        }
        if (std::fseek(f, pos, SEEK_SET) != 0)
            break;
        if (std::fwrite(buf.data(), sizeof(std::int16_t) * 2u, got, f) != got)
            break;
        frame_idx += got;
    }
    std::fclose(f);
}

// Stream-decode MP4/AAC, MP3, or WAV directly to kInPath (~64 KB peak heap).
bool stream_decode_to_pcm_file(const std::vector<unsigned char> &audio, const char *out_path,
                               double start_seconds, bool &out_supported, std::string &error)
{
    out_supported = false;
    if (audio.size() < 12)
    {
        error = "audio buffer too small";
        return false;
    }

    std::FILE *f = std::fopen(out_path, "wb");
    if (f == nullptr)
    {
        error = "cannot create .at9_in.pcm";
        return false;
    }
    PcmStreamWriter writer;
    writer.file = f;
    if (start_seconds > 0.5)
        writer.skip_frames =
            static_cast<std::size_t>(start_seconds * static_cast<double>(kTargetRate));
    bool ok = false;

    if (audio[4] == 'f' && audio[5] == 't' && audio[6] == 'y' && audio[7] == 'p')
    {
        out_supported = true;
        fwd::aac::Mp4Stream dec;
        std::vector<std::int16_t> pcm;
        constexpr std::size_t kStep = 32768;
        ok = true;
        for (std::size_t off = 0; off < audio.size() && writer.written_frames < kMaxFrames;
             off += kStep)
        {
            const std::size_t len = std::min(kStep, audio.size() - off);
            pcm.clear();
            if (!dec.feed(audio.data() + off, len, pcm))
            {
                error = dec.error().empty() ? "AAC decode failed" : dec.error();
                ok = false;
                break;
            }
            if (!pcm.empty() && dec.sample_rate() > 0 && dec.channels() > 0)
            {
                const std::size_t frames = pcm.size() / static_cast<std::size_t>(dec.channels());
                if (!writer.write_chunk(pcm.data(), frames, dec.sample_rate(), dec.channels()))
                {
                    error = "failed writing .at9_in.pcm";
                    ok = false;
                    break;
                }
            }
        }
    }
    else if (std::memcmp(audio.data(), "RIFF", 4) == 0 &&
             std::memcmp(audio.data() + 8, "WAVE", 4) == 0)
    {
        out_supported = true;
        const hui::audio::DecodedWav wav = hui::audio::decode_wav(
            std::string_view(reinterpret_cast<const char *>(audio.data()), audio.size()));
        if (!wav.ok())
        {
            error = wav.error;
        }
        else
        {
            std::vector<std::int16_t> chunk(8192);
            ok = true;
            std::size_t off = 0;
            while (off < wav.samples.size() && writer.written_frames < kMaxFrames)
            {
                const std::size_t n = std::min(chunk.size(), wav.samples.size() - off) & ~std::size_t(1);
                if (n == 0)
                    break;
                for (std::size_t i = 0; i < n; ++i)
                {
                    const float s = std::clamp(wav.samples[off + i], -1.0f, 1.0f);
                    chunk[i] = static_cast<std::int16_t>(std::lrintf(s * 32767.0f));
                }
                if (!writer.write_chunk(chunk.data(), n / 2u, 48000, 2))
                {
                    error = "failed writing .at9_in.pcm";
                    ok = false;
                    break;
                }
                off += n;
            }
        }
    }
    else
    {
        drmp3 mp3 = {};
        if (drmp3_init_memory(&mp3, audio.data(), audio.size(), nullptr))
        {
            out_supported = true;
            const int rate = static_cast<int>(mp3.sampleRate);
            const int ch = static_cast<int>(mp3.channels);
            if (rate > 0 && ch > 0)
            {
                std::vector<std::int16_t> chunk(4096u * static_cast<std::size_t>(ch));
                ok = true;
                while (writer.written_frames < kMaxFrames)
                {
                    const drmp3_uint64 got = drmp3_read_pcm_frames_s16(&mp3, 4096, chunk.data());
                    if (got == 0)
                        break;
                    if (!writer.write_chunk(chunk.data(), static_cast<std::size_t>(got), rate, ch))
                    {
                        error = "failed writing .at9_in.pcm";
                        ok = false;
                        break;
                    }
                }
            }
            drmp3_uninit(&mp3);
        }
    }

    const bool closed = std::fclose(f) == 0;
    if (ok && closed && writer.written_frames > 0)
    {
        postprocess_pcm_file(out_path, writer.written_frames, writer.sum_sq, writer.peak);
        (void)::chmod(out_path, 0666);
        return true;
    }
    (void)::unlink(out_path);
    if (out_supported && error.empty())
        error = "decoded audio is empty";
    return false;
}

bool send_elf_to_elfldr(const std::vector<unsigned char> &elf, std::string &error)
{
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
    {
        error = "socket() failed for elfldr";
        return false;
    }
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(9021);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0)
    {
        ::close(fd);
        error = "elfldr (127.0.0.1:9021) is not running";
        return false;
    }
    std::size_t off = 0;
    while (off < elf.size())
    {
        const ssize_t w = ::send(fd, elf.data() + off, elf.size() - off, 0);
        if (w <= 0)
        {
            ::close(fd);
            error = "failed sending at9-enc.elf to elfldr";
            return false;
        }
        off += static_cast<std::size_t>(w);
    }
    ::close(fd);
    return true;
}

bool encode_pcm_file_via_helper(std::vector<unsigned char> &out_at9, std::string &error)
{
    std::vector<unsigned char> elf;
    if (!read_file_bytes("/app0/assets/at9-helper/at9-enc.elf", elf) &&
        !read_file_bytes("/data/homebrew/PPSA99940/assets/at9-helper/at9-enc.elf", elf))
    {
        error = "missing assets/at9-helper/at9-enc.elf";
        return false;
    }

    (void)::unlink(kOutPath);
    (void)::unlink(kErrPath);
    (void)::unlink(kDonePath);

    if (!send_elf_to_elfldr(elf, error))
        return false;

    bool done = false;
    for (int i = 0; i < 400; ++i)
    {
        struct stat st = {};
        if (::stat(kDonePath, &st) == 0)
        {
            done = true;
            break;
        }
        ::usleep(50 * 1000);
    }

    std::vector<unsigned char> err_bytes;
    const bool has_out = done && read_file_bytes(kOutPath, out_at9);
    if (!has_out)
        (void)read_file_bytes(kErrPath, err_bytes);

    (void)::unlink(kOutPath);
    (void)::unlink(kErrPath);
    (void)::unlink(kDonePath);

    if (has_out && out_at9.size() > 12 && out_at9[0] == 'R' && out_at9[1] == 'I' &&
        out_at9[2] == 'F' && out_at9[3] == 'F')
        return true;

    if (!err_bytes.empty())
        error.assign(err_bytes.begin(), err_bytes.end());
    else if (!done)
        error = "at9-enc.elf timed out";
    else
        error = "at9-enc.elf produced invalid output";
    return false;
}

#endif

} // namespace

bool decode_mp3_s16(const unsigned char *data, std::size_t size,
                    std::vector<std::int16_t> &out_pcm, int &out_sample_rate, int &out_channels)
{
    out_pcm.clear();
    out_sample_rate = 0;
    out_channels = 0;
    if (data == nullptr || size == 0)
        return false;
    drmp3 mp3 = {};
    if (!drmp3_init_memory(&mp3, data, size, nullptr))
        return false;
    const int rate = static_cast<int>(mp3.sampleRate);
    const int ch = static_cast<int>(mp3.channels);
    if (rate > 0 && ch > 0)
    {
        // Cap preview decode to 86s to avoid blowing the 128 MiB process heap on long MP3s.
        const std::size_t max_frames = static_cast<std::size_t>(rate) * 86u;
        out_pcm.reserve(std::min<std::size_t>(max_frames, static_cast<std::size_t>(rate) * 30u) *
                        static_cast<std::size_t>(ch));
        std::vector<std::int16_t> chunk(4096u * static_cast<std::size_t>(ch));
        std::size_t total = 0;
        while (total < max_frames)
        {
            const std::size_t want = std::min<std::size_t>(4096, max_frames - total);
            const drmp3_uint64 got = drmp3_read_pcm_frames_s16(&mp3, want, chunk.data());
            if (got == 0)
                break;
            out_pcm.insert(out_pcm.end(), chunk.begin(),
                           chunk.begin() + static_cast<std::ptrdiff_t>(got) * ch);
            total += static_cast<std::size_t>(got);
        }
        out_sample_rate = rate;
        out_channels = ch;
    }
    drmp3_uninit(&mp3);
    return !out_pcm.empty();
}

bool convert_to_at9(const std::vector<unsigned char> &audio, const std::string &filename,
                    std::vector<unsigned char> &at9, std::string &error, double start_seconds)
{
#if defined(__PROSPERO__) || defined(__ORBIS__)
    static std::mutex s_mu;
    std::lock_guard<std::mutex> lock(s_mu);
    (void)::mkdir("/data/retrotile", 0777);

    bool supported = false;
    std::string local_err;
    if (stream_decode_to_pcm_file(audio, kInPath, start_seconds, supported, local_err))
    {
        const bool ok = encode_pcm_file_via_helper(at9, error);
        (void)::unlink(kInPath);
        return ok;
    }
    if (supported)
    {
        error = local_err.empty() ? "local audio decode failed" : local_err;
        return false;
    }
#else
    (void)start_seconds;
#endif

    if (audio.size() > kAt9UploadLimit)
    {
        error = "the file is too large to convert (2 MB at most)";
        return false;
    }
    const Response response = post_file(kConvertUrl, "file", filename, audio, 180000);
    const bool looks_at9 = response.body.size() > 12 && response.body[0] == 'R' &&
                           response.body[1] == 'I' && response.body[2] == 'F' &&
                           response.body[3] == 'F';
    if (response.status == 200 && looks_at9)
    {
        at9 = response.body;
        return true;
    }
    if (response.status == 0)
        error = response.error.empty() ? "conversion failed" : response.error;
    else
        error = "conversion HTTP " + std::to_string(response.status);
    return false;
}

} // namespace net
