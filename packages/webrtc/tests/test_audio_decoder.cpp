// Host tests for AudioDecoder using real libopus:
//  - Small backward RTP timestamp deltas are dropped as late/duplicate without resetting.
//  - Large backward discontinuities (> kMaxReorderSamples) reset decoder state and rebase.
//  - Forward 1-frame loss decodes in-band FEC (matching reference decode_fec=1, distinct from PLC).
//  - Multi-frame loss uses PLC then FEC on the frame immediately preceding the arrived packet,
//    capped at kMaxPlcSamples (100 ms).
//  - Null/empty packets are ignored and corrupt packets fall back cleanly from FEC to PLC.
#include <opus/opus.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "audio_decoder.hpp"

using xs::AudioDecoder;

namespace {

int g_checks = 0;
int g_fail = 0;

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        g_checks++;                                                                          \
        if (!(cond)) {                                                                       \
            g_fail++;                                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
        }                                                                                    \
    } while (0)

#define CHECK_EQ(a, b)                                                                       \
    do {                                                                                     \
        g_checks++;                                                                          \
        auto _a = (a);                                                                       \
        auto _b = (b);                                                                       \
        if (!(_a == _b)) {                                                                   \
            g_fail++;                                                                        \
            fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b);           \
        }                                                                                    \
    } while (0)

constexpr int kFrameSamples = 960;  // 20 ms at 48 kHz
constexpr int kMaxFrame = 5760;

struct EncodedStream {
    std::vector<std::vector<std::byte>> packets;
};

EncodedStream encode_voip_fec_stream(int num_frames) {
    int err = 0;
    OpusEncoder *enc = opus_encoder_create(AudioDecoder::kSampleRate, AudioDecoder::kChannels,
                                           OPUS_APPLICATION_VOIP, &err);
    CHECK(err == OPUS_OK && enc != nullptr);
    CHECK_EQ(opus_encoder_ctl(enc, OPUS_SET_BITRATE(64000)), OPUS_OK);
    CHECK_EQ(opus_encoder_ctl(enc, OPUS_SET_INBAND_FEC(1)), OPUS_OK);
    CHECK_EQ(opus_encoder_ctl(enc, OPUS_SET_PACKET_LOSS_PERC(50)), OPUS_OK);
    CHECK_EQ(opus_encoder_ctl(enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE)), OPUS_OK);

    EncodedStream out;
    std::vector<int16_t> pcm(kFrameSamples * AudioDecoder::kChannels);
    unsigned char buf[4000];
    constexpr double kTwoPi = 6.28318530717958647692;
    for (int f = 0; f < num_frames; ++f) {
        for (int i = 0; i < kFrameSamples; ++i) {
            const double t = static_cast<double>(f * kFrameSamples + i) / AudioDecoder::kSampleRate;
            const double env = 0.6 + 0.4 * std::sin(kTwoPi * 3.0 * t);
            const double s = env * (0.5 * std::sin(kTwoPi * 220.0 * t) +
                                    0.3 * std::sin(kTwoPi * 440.0 * t) +
                                    0.2 * std::sin(kTwoPi * 660.0 * t));
            const auto sample = static_cast<int16_t>(s * 16000.0);
            pcm[i * 2] = sample;
            pcm[i * 2 + 1] = sample;
        }
        const int nbytes = opus_encode(enc, pcm.data(), kFrameSamples, buf, sizeof(buf));
        CHECK(nbytes > 0);
        std::vector<std::byte> pkt(static_cast<size_t>(nbytes));
        for (int b = 0; b < nbytes; ++b) pkt[static_cast<size_t>(b)] = std::byte{buf[b]};
        out.packets.push_back(std::move(pkt));
    }
    opus_encoder_destroy(enc);
    return out;
}

std::vector<int16_t> ref_decode(OpusDecoder *dec, const std::vector<std::byte> *pkt, int frame_size,
                                int decode_fec) {
    std::vector<int16_t> pcm(static_cast<size_t>(frame_size) * AudioDecoder::kChannels);
    const unsigned char *data = pkt ? reinterpret_cast<const unsigned char *>(pkt->data()) : nullptr;
    const auto len = pkt ? static_cast<opus_int32>(pkt->size()) : 0;
    const int n = opus_decode(dec, data, len, pcm.data(), frame_size, decode_fec);
    CHECK(n > 0);
    pcm.resize(static_cast<size_t>(n) * AudioDecoder::kChannels);
    return pcm;
}

void test_backward_discontinuity(const EncodedStream &stream) {
    AudioDecoder dec;
    int blocks = 0;
    int samples = 0;
    auto collect = [&](const int16_t *, int n) {
        blocks++;
        samples += n;
    };

    for (int i = 0; i < 5; ++i) {
        dec.decode(stream.packets[i].data(), stream.packets[i].size(),
                   static_cast<uint32_t>(i * kFrameSamples), collect);
    }
    CHECK_EQ(blocks, 5);
    CHECK_EQ(samples, 5 * kFrameSamples);
    const uint32_t next_ts = 5u * kFrameSamples;

    // Duplicate and boundary reorder packets are dropped silently.
    blocks = samples = 0;
    dec.decode(stream.packets[4].data(), stream.packets[4].size(), next_ts - kFrameSamples, collect);
    CHECK_EQ(blocks, 0);
    CHECK_EQ(samples, 0);
    dec.decode(stream.packets[4].data(), stream.packets[4].size(),
               next_ts - static_cast<uint32_t>(AudioDecoder::kMaxReorderSamples), collect);
    CHECK_EQ(blocks, 0);
    CHECK_EQ(samples, 0);
    CHECK_EQ(dec.decoded(), static_cast<uint64_t>(5 * kFrameSamples));

    // Genuine backward jump (> 1 s) resets state, rebases next_ts_, and emits PCM.
    const uint32_t rebased_ts = next_ts - static_cast<uint32_t>(AudioDecoder::kMaxReorderSamples + 1);
    dec.decode(stream.packets[5].data(), stream.packets[5].size(), rebased_ts, collect);
    CHECK_EQ(blocks, 1);
    CHECK_EQ(samples, kFrameSamples);
    CHECK_EQ(dec.concealed(), uint64_t{0});
    CHECK_EQ(dec.decoded(), static_cast<uint64_t>(6 * kFrameSamples));

    // Next packet after the rebased timestamp continues cleanly without concealment.
    blocks = samples = 0;
    dec.decode(stream.packets[6].data(), stream.packets[6].size(), rebased_ts + kFrameSamples, collect);
    CHECK_EQ(blocks, 1);
    CHECK_EQ(samples, kFrameSamples);
    CHECK_EQ(dec.concealed(), uint64_t{0});

    // INT32_MIN delta (0x80000000u) also triggers reset + rebase safely.
    blocks = samples = 0;
    const uint32_t half_wrap_ts = (rebased_ts + 2u * kFrameSamples) + 0x80000000u;
    dec.decode(stream.packets[7].data(), stream.packets[7].size(), half_wrap_ts, collect);
    CHECK_EQ(blocks, 1);
    CHECK_EQ(samples, kFrameSamples);
    CHECK_EQ(dec.concealed(), uint64_t{0});
}

void test_inband_fec_single_frame_loss(const EncodedStream &stream) {
    bool found_distinct_fec = false;
    for (size_t drop_idx = 12; drop_idx + 1 < stream.packets.size(); ++drop_idx) {
        int err_fec = 0;
        int err_plc = 0;
        OpusDecoder *ref_fec =
            opus_decoder_create(AudioDecoder::kSampleRate, AudioDecoder::kChannels, &err_fec);
        OpusDecoder *ref_plc =
            opus_decoder_create(AudioDecoder::kSampleRate, AudioDecoder::kChannels, &err_plc);
        CHECK(err_fec == OPUS_OK && ref_fec != nullptr);
        CHECK(err_plc == OPUS_OK && ref_plc != nullptr);

        AudioDecoder actual;
        std::vector<std::vector<int16_t>> got_blocks;
        auto collect = [&](const int16_t *pcm, int n) {
            got_blocks.emplace_back(pcm, pcm + static_cast<size_t>(n) * AudioDecoder::kChannels);
        };

        for (size_t i = 0; i < drop_idx; ++i) {
            actual.decode(stream.packets[i].data(), stream.packets[i].size(),
                          static_cast<uint32_t>(i * kFrameSamples), collect);
            (void)ref_decode(ref_fec, &stream.packets[i], kMaxFrame, 0);
            (void)ref_decode(ref_plc, &stream.packets[i], kMaxFrame, 0);
        }

        const auto &after_drop = stream.packets[drop_idx + 1];
        const auto expected_fec = ref_decode(ref_fec, &after_drop, kFrameSamples, 1);
        const auto expected_fec_normal = ref_decode(ref_fec, &after_drop, kMaxFrame, 0);
        const auto expected_plc = ref_decode(ref_plc, nullptr, kFrameSamples, 0);
        (void)ref_decode(ref_plc, &after_drop, kMaxFrame, 0);

        got_blocks.clear();
        actual.decode(after_drop.data(), after_drop.size(),
                      static_cast<uint32_t>((drop_idx + 1) * kFrameSamples), collect);
        CHECK_EQ(got_blocks.size(), size_t{2});
        CHECK_EQ(actual.concealed(), static_cast<uint64_t>(kFrameSamples));
        if (got_blocks.size() == 2) {
            CHECK(got_blocks[0] == expected_fec);
            CHECK(got_blocks[1] == expected_fec_normal);
            if (expected_fec != expected_plc) {
                CHECK(got_blocks[0] != expected_plc);
                found_distinct_fec = true;
            }
        }

        opus_decoder_destroy(ref_fec);
        opus_decoder_destroy(ref_plc);
        if (found_distinct_fec) break;
    }
    CHECK(found_distinct_fec);
}

void test_multiframe_gap_and_cap(const EncodedStream &stream) {
    constexpr size_t kDropStart = 16;
    int err = 0;
    OpusDecoder *ref = opus_decoder_create(AudioDecoder::kSampleRate, AudioDecoder::kChannels, &err);
    CHECK(err == OPUS_OK && ref != nullptr);

    AudioDecoder actual;
    std::vector<std::vector<int16_t>> got_blocks;
    auto collect = [&](const int16_t *pcm, int n) {
        got_blocks.emplace_back(pcm, pcm + static_cast<size_t>(n) * AudioDecoder::kChannels);
    };

    for (size_t i = 0; i < kDropStart; ++i) {
        actual.decode(stream.packets[i].data(), stream.packets[i].size(),
                      static_cast<uint32_t>(i * kFrameSamples), collect);
        (void)ref_decode(ref, &stream.packets[i], kMaxFrame, 0);
    }

    // 2-frame loss: PLC for the first missing frame, in-band FEC for the frame right before arrival.
    const auto &after_two = stream.packets[kDropStart + 2];
    const auto exp_plc0 = ref_decode(ref, nullptr, kFrameSamples, 0);
    const auto exp_fec1 = ref_decode(ref, &after_two, kFrameSamples, 1);
    const auto exp_norm = ref_decode(ref, &after_two, kMaxFrame, 0);

    got_blocks.clear();
    actual.decode(after_two.data(), after_two.size(),
                  static_cast<uint32_t>((kDropStart + 2) * kFrameSamples), collect);
    CHECK_EQ(got_blocks.size(), size_t{3});
    CHECK_EQ(actual.concealed(), static_cast<uint64_t>(2 * kFrameSamples));
    if (got_blocks.size() == 3) {
        CHECK(got_blocks[0] == exp_plc0);
        CHECK(got_blocks[1] == exp_fec1);
        CHECK(got_blocks[2] == exp_norm);
    }
    opus_decoder_destroy(ref);

    // Huge forward gap (1 s) is capped at kMaxPlcSamples (100 ms = 5 frames of 20 ms).
    got_blocks.clear();
    const uint64_t concealed_before = actual.concealed();
    const uint32_t jump_ts = static_cast<uint32_t>((kDropStart + 3) * kFrameSamples) +
                             static_cast<uint32_t>(AudioDecoder::kSampleRate);
    actual.decode(stream.packets[kDropStart + 3].data(), stream.packets[kDropStart + 3].size(), jump_ts,
                  collect);
    CHECK_EQ(actual.concealed() - concealed_before,
             static_cast<uint64_t>(AudioDecoder::kMaxPlcSamples));
    CHECK_EQ(got_blocks.size(), size_t{6});  // 4 PLC + 1 FEC + 1 decoded
}

void test_empty_and_corrupt_packet(const EncodedStream &stream) {
    AudioDecoder dec;
    int blocks = 0;
    auto collect = [&](const int16_t *, int) { blocks++; };
    dec.decode(nullptr, 0, 0, collect);
    CHECK_EQ(blocks, 0);

    dec.decode(stream.packets[0].data(), stream.packets[0].size(), 0, collect);
    CHECK_EQ(blocks, 1);

    // Corrupt packet after a 1-frame gap falls back from FEC to PLC without crashing.
    const std::byte bad[4] = {std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF}};
    blocks = 0;
    dec.decode(bad, sizeof(bad), 2u * kFrameSamples, collect);
    CHECK_EQ(blocks, 1);
    CHECK_EQ(dec.concealed(), static_cast<uint64_t>(kFrameSamples));
    CHECK_EQ(dec.errors(), uint64_t{1});
}

}  // namespace

int main() {
    const EncodedStream stream = encode_voip_fec_stream(40);
    test_backward_discontinuity(stream);
    test_inband_fec_single_frame_loss(stream);
    test_multiframe_gap_and_cap(stream);
    test_empty_and_corrupt_packet(stream);

    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
