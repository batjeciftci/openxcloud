// Pure C++17 procedural startup sound synthesizer: Final C ("Cloud Sax + Spark Dissolve").
// Header-only with standard math/container headers only so core boundaries stay clean.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

namespace xs::application {

constexpr int kBootChimeSampleRate = 48000;
constexpr int kBootChimeChannels = 2;
constexpr double kBootChimeDurationSec = 3.40;
constexpr size_t kBootChimeFrames = 163200;  // 48000 * 3.40
constexpr uint32_t kBootChimeMinDrainGraceMs = 200;
constexpr uint32_t kBootChimeMaxDrainGraceMs = 600;
constexpr uint32_t kBootChimeDefaultDrainGraceMs = 300;

inline uint32_t compute_boot_chime_drain_grace_ms(uint32_t buffer_bytes, int sample_rate,
                                                  int channels, int bytes_per_sample) {
    if (buffer_bytes == 0 || sample_rate <= 0 || channels <= 0 || bytes_per_sample <= 0) {
        return kBootChimeDefaultDrainGraceMs;
    }
    const uint64_t bytes_per_sec = static_cast<uint64_t>(sample_rate) *
                                   static_cast<uint64_t>(channels) *
                                   static_cast<uint64_t>(bytes_per_sample);
    if (bytes_per_sec == 0) return kBootChimeDefaultDrainGraceMs;
    const uint64_t buf_ms =
        (static_cast<uint64_t>(buffer_bytes) * 1000u + bytes_per_sec - 1u) / bytes_per_sec;
    return static_cast<uint32_t>(std::clamp<uint64_t>(
        buf_ms + 150u, kBootChimeMinDrainGraceMs, kBootChimeMaxDrainGraceMs));
}

namespace boot_chime_detail {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;

inline double midi_to_hz(double midi) {
    return 440.0 * std::exp2((midi - 69.0) * (1.0 / 12.0));
}

inline void pan_gains(double pan, float &gain_l, float &gain_r) {
    const double clamped = std::clamp(pan, -1.0, 1.0);
    const double angle = (clamped + 1.0) * (kPi * 0.25);
    gain_l = static_cast<float>(std::cos(angle));
    gain_r = static_cast<float>(std::sin(angle));
}

// Rotational oscillator: avoids per-sample sin/cos with periodic Newton renormalization.
struct Phasor {
    float c = 1.0f;
    float s = 0.0f;
    float dc = 1.0f;
    float ds = 0.0f;
    uint32_t steps = 0;

    void set_freq(double hz, double sr) {
        const double w = kTwoPi * hz / sr;
        if (w >= -0.25 && w <= 0.25) {
            const double w2 = w * w;
            dc = static_cast<float>(1.0 - w2 * (0.5 - w2 * (1.0 / 24.0)));
            ds = static_cast<float>(w * (1.0 - w2 * ((1.0 / 6.0) - w2 * (1.0 / 120.0))));
        } else {
            dc = static_cast<float>(std::cos(w));
            ds = static_cast<float>(std::sin(w));
        }
    }

    // Advances by one sample and returns sin(phase).
    float next_sin() {
        const float nc = c * dc - s * ds;
        const float ns = s * dc + c * ds;
        c = nc;
        s = ns;
        if ((++steps & 1023u) == 0u) {
            const float inv = 1.5f - 0.5f * (c * c + s * s);
            c *= inv;
            s *= inv;
        }
        return s;
    }
};

// Fast float tanh approximation (Padé-style rational clamped at |x| >= 3).
inline float fast_tanh(float x) {
    if (x <= -3.0f) return -1.0f;
    if (x >= 3.0f) return 1.0f;
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

struct CombFilter {
    std::vector<float> buf;
    size_t idx = 0;
    float store = 0.0f;
    float decay = 0.83f;
    float damp = 0.36f;

    CombFilter(size_t delay_len, float dec, float dmp)
        : buf(delay_len, 0.0f), decay(dec), damp(dmp) {}

    float process(float in) {
        const float out = buf[idx];
        store = out * (1.0f - damp) + store * damp;
        buf[idx] = in + store * decay;
        if (++idx >= buf.size()) idx = 0;
        return out;
    }
};

struct AllPassFilter {
    std::vector<float> buf;
    size_t idx = 0;
    float gain = 0.45f;

    AllPassFilter(size_t delay_len, float g) : buf(delay_len, 0.0f), gain(g) {}

    float process(float in) {
        const float delayed = buf[idx];
        const float out = delayed - in * gain;
        buf[idx] = in + delayed * gain;
        if (++idx >= buf.size()) idx = 0;
        return out;
    }
};

struct BiquadLowPass {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
    float a1 = 0.0f, a2 = 0.0f;
    float z1 = 0.0f, z2 = 0.0f;

    void set(double sr, double cutoff_hz, double q) {
        const double fc = std::clamp(cutoff_hz, 40.0, sr * 0.45);
        const double w0 = kTwoPi * fc / sr;
        const double cos_w = std::cos(w0);
        const double alpha = std::sin(w0) / (2.0 * q);
        const double a0 = 1.0 + alpha;
        b0 = static_cast<float>(((1.0 - cos_w) * 0.5) / a0);
        b1 = static_cast<float>((1.0 - cos_w) / a0);
        b2 = b0;
        a1 = static_cast<float>((-2.0 * cos_w) / a0);
        a2 = static_cast<float>((1.0 - alpha) / a0);
    }

    void copy_coeffs_from(const BiquadLowPass &other) {
        b0 = other.b0;
        b1 = other.b1;
        b2 = other.b2;
        a1 = other.a1;
        a2 = other.a2;
    }

    float process(float x) {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

inline bool chime_cancelled(const std::function<bool()> &should_cancel) {
    return should_cancel && should_cancel();
}

inline void render_kick(std::vector<float> &buf_l, std::vector<float> &buf_r,
                        double start_s, double amp, double punch_hz, double body_hz) {
    const double sr = static_cast<double>(kBootChimeSampleRate);
    const size_t n_total = buf_l.size();
    const size_t i0 = static_cast<size_t>(std::max(0.0, start_s * sr));
    const size_t len = static_cast<size_t>(0.34 * sr);
    const size_t atk_len = static_cast<size_t>(0.002 * sr);
    const size_t tap_len = static_cast<size_t>(0.008 * sr);

    const float freq_decay = static_cast<float>(std::exp(-1.0 / (0.036 * sr)));
    const float env_decay = static_cast<float>(std::exp(-1.0 / (0.135 * sr)));
    const float tap_decay = static_cast<float>(std::exp(-1.0 / (0.004 * sr)));
    const float inv_atk = 1.0f / static_cast<float>(std::max<size_t>(1, atk_len));

    float gain_l = 0.0f, gain_r = 0.0f;
    pan_gains(0.0, gain_l, gain_r);
    const float amp_f = static_cast<float>(amp);
    const float body_hz_f = static_cast<float>(body_hz);
    float freq_excess = static_cast<float>(punch_hz - body_hz);
    float env_exp = 1.0f;
    float tap_exp = 1.0f;

    Phasor body_osc;
    body_osc.set_freq(punch_hz, sr);
    Phasor tap_osc;
    tap_osc.set_freq(1150.0, sr);

    for (size_t k = 0; k < len && i0 + k < n_total; ++k) {
        if ((k & 7u) == 0u && k > 0u) {
            body_osc.set_freq(body_hz_f + freq_excess, sr);
        }
        const float atk = (k < atk_len) ? (static_cast<float>(k) * inv_atk) : 1.0f;
        const float env = atk * env_exp;
        const float body = fast_tanh(1.26f * body_osc.next_sin()) * env;
        const float tap = (k < tap_len) ? (tap_osc.next_sin() * tap_exp * 0.085f) : 0.0f;
        const float s = (body + tap) * amp_f;
        buf_l[i0 + k] += s * gain_l;
        buf_r[i0 + k] += s * gain_r;
        freq_excess *= freq_decay;
        env_exp *= env_decay;
        if (k < tap_len) tap_exp *= tap_decay;
    }
}

inline void render_rim(std::vector<float> &buf_l, std::vector<float> &buf_r,
                       double start_s, double amp, double pan) {
    const double sr = static_cast<double>(kBootChimeSampleRate);
    const size_t n_total = buf_l.size();
    const size_t i0 = static_cast<size_t>(std::max(0.0, start_s * sr));
    const size_t len = static_cast<size_t>(0.035 * sr);
    const size_t atk_len = static_cast<size_t>(0.0005 * sr);

    const float f1_decay = static_cast<float>(std::exp(-1.0 / (0.004 * sr)));
    const float env_decay = static_cast<float>(std::exp(-1.0 / (0.0085 * sr)));
    const float inv_atk = 1.0f / static_cast<float>(std::max<size_t>(1, atk_len));

    float gain_l = 0.0f, gain_r = 0.0f;
    pan_gains(pan, gain_l, gain_r);
    const float amp_f = static_cast<float>(amp);
    float f1_excess = 750.0f;
    float env_exp = 1.0f;

    Phasor p1;
    p1.set_freq(1650.0 + f1_excess, sr);
    Phasor p2;
    p2.set_freq(2950.0, sr);

    for (size_t k = 0; k < len && i0 + k < n_total; ++k) {
        if ((k & 7u) == 0u && k > 0u) {
            p1.set_freq(1650.0 + f1_excess, sr);
        }
        const float atk = (k < atk_len) ? (static_cast<float>(k) * inv_atk) : 1.0f;
        const float env = atk * env_exp;
        const float snap = (0.68f * p1.next_sin() + 0.32f * p2.next_sin()) * env * amp_f;
        buf_l[i0 + k] += snap * gain_l;
        buf_r[i0 + k] += snap * gain_r;
        f1_excess *= f1_decay;
        env_exp *= env_decay;
    }
}

inline void render_sub(std::vector<float> &buf_l, std::vector<float> &buf_r,
                       double start_s, double dur_s, double midi, double amp, double tau_s) {
    const double sr = static_cast<double>(kBootChimeSampleRate);
    const size_t n_total = buf_l.size();
    const size_t i0 = static_cast<size_t>(std::max(0.0, start_s * sr));
    const size_t len = static_cast<size_t>(dur_s * sr);
    const size_t atk_len = static_cast<size_t>(0.012 * sr);
    const size_t tail_len = (dur_s > 0.05) ? static_cast<size_t>(0.05 * sr) : 0u;
    const size_t tail_start = (tail_len > 0u && len > tail_len) ? (len - tail_len) : len;

    const float env_decay = static_cast<float>(std::exp(-1.0 / (tau_s * sr)));
    const float inv_atk = 1.0f / static_cast<float>(std::max<size_t>(1, atk_len));
    const float inv_tail = (tail_len > 0u) ? (1.0f / static_cast<float>(tail_len)) : 0.0f;

    float gain_l = 0.0f, gain_r = 0.0f;
    pan_gains(0.0, gain_l, gain_r);
    const float amp_f = static_cast<float>(amp);
    float env_exp = 1.0f;

    Phasor osc;
    osc.set_freq(midi_to_hz(midi), sr);

    for (size_t k = 0; k < len && i0 + k < n_total; ++k) {
        const float atk = (k < atk_len) ? (static_cast<float>(k) * inv_atk) : 1.0f;
        const float tail =
            (k > tail_start) ? std::max(0.0f, static_cast<float>(len - k) * inv_tail) : 1.0f;
        const float env = atk * tail * env_exp;
        const float s1 = osc.next_sin();
        const float wave = s1 + 0.14f * (2.0f * s1 * osc.c);
        const float s = fast_tanh(1.18f * wave) * env * amp_f;
        buf_l[i0 + k] += s * gain_l;
        buf_r[i0 + k] += s * gain_r;
        env_exp *= env_decay;
    }
}

inline void render_sax_note(std::vector<float> &buf_l, std::vector<float> &buf_r,
                            double start_s, double dur_s, double midi, double amp, double pan,
                            double release_s, double glide_from_midi, double glide_s,
                            const std::function<bool()> &should_cancel = {}) {
    static constexpr float kHarmonics[8] = {1.00f, 0.58f, 0.78f, 0.30f, 0.42f, 0.16f, 0.20f, 0.08f};
    static constexpr double kDetuneL[3] = {0.9964, 1.0000, 1.0024};
    static constexpr double kDetuneR[3] = {0.9976, 1.0000, 1.0036};

    const double sr = static_cast<double>(kBootChimeSampleRate);
    const double inv_sr = 1.0 / sr;
    const size_t n_total = buf_l.size();
    const size_t i0 = static_cast<size_t>(std::max(0.0, start_s * sr));
    const size_t len = static_cast<size_t>((dur_s + release_s) * sr);
    const size_t atk_len = static_cast<size_t>(0.018 * sr);
    const size_t dur_len = static_cast<size_t>(dur_s * sr);
    const size_t glide_len = (glide_s > 0.0) ? static_cast<size_t>(glide_s * sr) : 0u;
    const bool has_glide = glide_len > 0u;
    const bool has_vibrato = dur_s > 0.8;

    const float sustain_decay = static_cast<float>(std::exp(-1.0 / (0.085 * sr)));
    const float rel_decay =
        static_cast<float>(std::exp(-1.0 / (std::max(0.05, release_s * 0.34) * sr)));
    const float inv_atk = 1.0f / static_cast<float>(std::max<size_t>(1, atk_len));
    const float inv_tail_dur = 1.0f / static_cast<float>(std::max(0.20, dur_s + release_s - 0.24));

    float gain_l = 0.0f, gain_r = 0.0f;
    pan_gains(pan, gain_l, gain_r);
    const float amp_f = static_cast<float>(amp);
    constexpr float kVoiceScale = 1.0f / (2.65f * 3.0f);
    constexpr float kSatIn = 1.22f * 0.55f;
    constexpr float kSatOut = 1.0f / 0.55f;

    Phasor osc_l[3];
    Phasor osc_r[3];
    const double base_const_hz = midi_to_hz(midi);
    const double init_hz = has_glide ? midi_to_hz(glide_from_midi) : base_const_hz;
    for (int v = 0; v < 3; ++v) {
        osc_l[v].set_freq(init_hz * kDetuneL[v], sr);
        osc_r[v].set_freq(init_hz * kDetuneR[v], sr);
    }

    BiquadLowPass filt_l;
    BiquadLowPass filt_r;
    float sustain_exp = 1.0f;
    float rel_exp = 1.0f;

    for (size_t k = 0; k < len && i0 + k < n_total; ++k) {
        if ((k & 255u) == 0u && chime_cancelled(should_cancel)) return;
        const double t = static_cast<double>(k) * inv_sr;

        // Recompute pitch and phasor increments only every 16 samples during glide or vibrato.
        if ((has_glide || has_vibrato) && (k & 15u) == 0u) {
            double cur_midi = midi;
            if (has_glide && k < glide_len) {
                const double u = t / glide_s;
                const double ease = 1.0 - (1.0 - u) * (1.0 - u);
                cur_midi = glide_from_midi + (midi - glide_from_midi) * ease;
            }
            if (has_vibrato && t > 0.18) {
                cur_midi += 0.06 * std::min(1.0, (t - 0.18) / 0.28) * std::sin(kTwoPi * 4.8 * t);
            }
            const double base_hz = (cur_midi == midi) ? base_const_hz : midi_to_hz(cur_midi);
            for (int v = 0; v < 3; ++v) {
                osc_l[v].set_freq(base_hz * kDetuneL[v], sr);
                osc_r[v].set_freq(base_hz * kDetuneR[v], sr);
            }
        }

        float env = 1.0f;
        if (k < atk_len) {
            env = static_cast<float>(k) * inv_atk;
        } else if (k > dur_len) {
            env = rel_exp;
            rel_exp *= rel_decay;
        } else {
            env = 0.88f + 0.12f * sustain_exp;
            sustain_exp *= sustain_decay;
        }

        float sum_l = 0.0f;
        float sum_r = 0.0f;
        for (int v = 0; v < 3; ++v) {
            const float sl1 = osc_l[v].next_sin();
            const float two_cl = 2.0f * osc_l[v].c;
            const float sr1 = osc_r[v].next_sin();
            const float two_cr = 2.0f * osc_r[v].c;
            float sl_prev = 0.0f, sl_cur = sl1;
            float sr_prev = 0.0f, sr_cur = sr1;
            float vl = kHarmonics[0] * sl_cur;
            float vr = kHarmonics[0] * sr_cur;
            for (int h = 1; h < 8; ++h) {
                const float sl_next = two_cl * sl_cur - sl_prev;
                sl_prev = sl_cur;
                sl_cur = sl_next;
                vl += kHarmonics[h] * sl_cur;
                const float sr_next = two_cr * sr_cur - sr_prev;
                sr_prev = sr_cur;
                sr_cur = sr_next;
                vr += kHarmonics[h] * sr_cur;
            }
            sum_l += vl;
            sum_r += vr;
        }
        sum_l = fast_tanh(kSatIn * (sum_l * kVoiceScale)) * kSatOut;
        sum_r = fast_tanh(kSatIn * (sum_r * kVoiceScale)) * kSatOut;

        if ((k & 7u) == 0u) {
            // Velvet 2-pole filter sweep: 340 -> 2150 -> 900 -> 420 Hz.
            double cutoff = 900.0;
            if (t < 0.045) {
                cutoff = 340.0 + (2150.0 - 340.0) * (t / 0.045);
            } else if (t < 0.24) {
                cutoff = 2150.0 + (900.0 - 2150.0) * ((t - 0.045) / 0.195);
            } else {
                const double tail_u = std::clamp((t - 0.24) * static_cast<double>(inv_tail_dur), 0.0, 1.0);
                cutoff = 900.0 + (420.0 - 900.0) * tail_u;
            }
            filt_l.set(sr, cutoff, 0.92);
            filt_r.copy_coeffs_from(filt_l);
        }
        const float out_l = filt_l.process(sum_l) * env * amp_f;
        const float out_r = filt_r.process(sum_r) * env * amp_f;
        buf_l[i0 + k] += out_l * gain_l;
        buf_r[i0 + k] += out_r * gain_r;
    }
}

inline void render_cloud_pad(std::vector<float> &buf_l, std::vector<float> &buf_r,
                             double start_s, double dur_s, double attack_s, double decay_s,
                             double amp, const std::function<bool()> &should_cancel = {}) {
    static constexpr double kMidi[4] = {58.0, 65.0, 70.0, 74.0};  // Bb major
    static constexpr double kPan[4] = {-0.46, -0.46 + 0.92 / 3.0, -0.46 + 1.84 / 3.0, 0.46};
    const double sr = static_cast<double>(kBootChimeSampleRate);
    const size_t n_total = buf_l.size();
    const size_t i0 = static_cast<size_t>(std::max(0.0, start_s * sr));
    const size_t len = static_cast<size_t>(dur_s * sr);
    const size_t atk_len = static_cast<size_t>(attack_s * sr);
    const float inv_atk = 1.0f / static_cast<float>(std::max<size_t>(1, atk_len));
    const float rel_decay = static_cast<float>(std::exp(-1.0 / (decay_s * sr)));
    const float amp_f = static_cast<float>(amp * 0.48);

    for (int v = 0; v < 4; ++v) {
        const double hz = midi_to_hz(kMidi[v]);
        Phasor p1;
        p1.set_freq(hz * 0.9985, sr);
        Phasor p2;
        p2.set_freq(hz * 1.0015, sr);
        float gain_l = 0.0f, gain_r = 0.0f;
        pan_gains(kPan[v], gain_l, gain_r);
        gain_l *= amp_f;
        gain_r *= amp_f;
        float rel = 1.0f;

        for (size_t k = 0; k < len && i0 + k < n_total; ++k) {
            if ((k & 1023u) == 0u && chime_cancelled(should_cancel)) return;
            float env = 1.0f;
            if (k < atk_len) {
                const float atk = static_cast<float>(k) * inv_atk;
                env = atk * atk;
            } else {
                env = rel;
                rel *= rel_decay;
            }
            const float s1 = p1.next_sin();
            const float s2 = p2.next_sin();
            const float wave = 0.5f * (s1 + s2) + 0.16f * (2.0f * s1 * p1.c);
            const float scaled = wave * env;
            buf_l[i0 + k] += scaled * gain_l;
            buf_r[i0 + k] += scaled * gain_r;
        }
    }
}

inline void render_sparkle(std::vector<float> &buf_l, std::vector<float> &buf_r,
                           double start_s, double dur_s, double midi, double amp,
                           double pan, double decay_s,
                           const std::function<bool()> &should_cancel = {}) {
    const double sr = static_cast<double>(kBootChimeSampleRate);
    const size_t n_total = buf_l.size();
    const size_t i0 = static_cast<size_t>(std::max(0.0, start_s * sr));
    const size_t len = static_cast<size_t>(dur_s * sr);
    const size_t atk_len = static_cast<size_t>(0.008 * sr);
    const float inv_atk = 1.0f / static_cast<float>(std::max<size_t>(1, atk_len));

    const float d1 = static_cast<float>(std::exp(-1.0 / (decay_s * sr)));
    const float d2 = static_cast<float>(std::exp(-1.0 / (decay_s * 0.52 * sr)));
    const float d3 = static_cast<float>(std::exp(-1.0 / (decay_s * 0.28 * sr)));

    Phasor p1;
    p1.set_freq(midi_to_hz(midi), sr);
    float gain_l = 0.0f, gain_r = 0.0f;
    pan_gains(pan, gain_l, gain_r);
    const float amp_f = static_cast<float>(amp);
    gain_l *= amp_f;
    gain_r *= amp_f;

    float e1 = 1.0f;
    float e2 = 0.34f;
    float e3 = 0.12f;

    for (size_t k = 0; k < len && i0 + k < n_total; ++k) {
        if ((k & 1023u) == 0u && chime_cancelled(should_cancel)) return;
        const float atk = (k < atk_len) ? (static_cast<float>(k) * inv_atk) : 1.0f;
        const float s1 = p1.next_sin();
        const float c1 = p1.c;
        const float s2 = 2.0f * s1 * c1;
        const float s3 = s1 * (4.0f * c1 * c1 - 1.0f);
        const float bell = (s1 + s2 * e2 + s3 * e3) * (atk * e1);
        buf_l[i0 + k] += bell * gain_l;
        buf_r[i0 + k] += bell * gain_r;
        e1 *= d1;
        e2 *= d2;
        e3 *= d3;
    }
}

}  // namespace boot_chime_detail

inline std::vector<int16_t> synthesize_boot_chime_pcm(
    const std::function<bool()> &should_cancel = {}) {
    using namespace boot_chime_detail;
    constexpr double kBeat = 0.50;
    constexpr double kEig = 0.25;
    constexpr double kSix = 0.125;
    constexpr double kT0 = 0.04;
    constexpr size_t n = kBootChimeFrames;
    constexpr double sr = static_cast<double>(kBootChimeSampleRate);

    if (chime_cancelled(should_cancel)) return {};
    std::vector<float> dry_l(n, 0.0f);
    std::vector<float> dry_r(n, 0.0f);

    // Studio house kick: beats 0, 1, 2 (0.37), beat 3 (0.40), dissolving ghost beat 4 (0.16).
    render_kick(dry_l, dry_r, kT0 + 0.0 * kBeat, 0.37, 132.0, 48.0);
    render_kick(dry_l, dry_r, kT0 + 1.0 * kBeat, 0.37, 132.0, 48.0);
    render_kick(dry_l, dry_r, kT0 + 2.0 * kBeat, 0.37, 132.0, 48.0);
    render_kick(dry_l, dry_r, kT0 + 3.0 * kBeat, 0.40, 138.0, 46.0);
    render_kick(dry_l, dry_r, kT0 + 4.0 * kBeat, 0.16, 95.0, 46.0);
    if (chime_cancelled(should_cancel)) return {};

    // Understated silky rim: beats 1 and 3.
    render_rim(dry_l, dry_r, kT0 + 1.0 * kBeat, 0.08, +0.18);
    render_rim(dry_l, dry_r, kT0 + 3.0 * kBeat, 0.08, -0.18);

    // Off-beat pumping sub-bass.
    render_sub(dry_l, dry_r, kT0 + kEig, 0.30, 46.0, 0.18, 0.20);               // Bb2
    render_sub(dry_l, dry_r, kT0 + kBeat + kEig, 0.30, 49.0, 0.18, 0.20);       // Db3
    render_sub(dry_l, dry_r, kT0 + 2.0 * kBeat + kEig, 0.30, 51.0, 0.19, 0.20); // Eb3
    render_sub(dry_l, dry_r, kT0 + 3.0 * kBeat, 1.55, 46.0, 0.23, 0.65);        // Bb2
    if (chime_cancelled(should_cancel)) return {};

    // 3-voice warm muted sax hook.
    render_sax_note(dry_l, dry_r, kT0 + 0.0 * kSix, 0.34, 58.0, 0.26, -0.16, 0.16, 56.0, 0.05, should_cancel);
    if (chime_cancelled(should_cancel)) return {};
    render_sax_note(dry_l, dry_r, kT0 + 3.0 * kSix, 0.30, 61.0, 0.25, +0.18, 0.15, 61.0, 0.00, should_cancel);
    if (chime_cancelled(should_cancel)) return {};
    render_sax_note(dry_l, dry_r, kT0 + 6.0 * kSix, 0.32, 63.0, 0.26, -0.15, 0.15, 61.0, 0.04, should_cancel);
    if (chime_cancelled(should_cancel)) return {};
    render_sax_note(dry_l, dry_r, kT0 + 9.0 * kSix, 0.26, 65.0, 0.27, +0.16, 0.14, 65.0, 0.00, should_cancel);
    if (chime_cancelled(should_cancel)) return {};
    render_sax_note(dry_l, dry_r, kT0 + 12.0 * kSix, 1.50, 70.0, 0.26, 0.00, 1.20, 68.0, 0.05, should_cancel);
    if (chime_cancelled(should_cancel)) return {};

    // Warm Bb Major cloud pad cushion on Beat 4.
    render_cloud_pad(dry_l, dry_r, kT0 + 12.0 * kSix, 1.80, 0.08, 0.76, 0.11, should_cancel);
    if (chime_cancelled(should_cancel)) return {};

    // 4 floating fading crystal cloud sparkles.
    render_sparkle(dry_l, dry_r, kT0 + 12.0 * kSix, 1.45, 82.0, 0.16, -0.28, 0.70, should_cancel);  // Bb5
    if (chime_cancelled(should_cancel)) return {};
    render_sparkle(dry_l, dry_r, kT0 + 14.0 * kSix, 1.35, 86.0, 0.13, +0.30, 0.72, should_cancel);  // D6
    if (chime_cancelled(should_cancel)) return {};
    render_sparkle(dry_l, dry_r, kT0 + 16.0 * kSix, 1.25, 77.0, 0.09, -0.18, 0.74, should_cancel);  // F5
    if (chime_cancelled(should_cancel)) return {};
    render_sparkle(dry_l, dry_r, kT0 + 18.0 * kSix, 1.05, 82.0, 0.06, +0.18, 0.65, should_cancel);  // Bb5
    if (chime_cancelled(should_cancel)) return {};

    // Stereo studio reverb halo: 4 parallel damped combs + 2 series all-pass diffusers.
    CombFilter combs_l[4] = {
        {1327, 0.83f, 0.36f}, {1559, 0.83f, 0.36f}, {1823, 0.83f, 0.36f}, {2111, 0.83f, 0.36f}};
    CombFilter combs_r[4] = {
        {1373, 0.83f, 0.36f}, {1609, 0.83f, 0.36f}, {1877, 0.83f, 0.36f}, {2161, 0.83f, 0.36f}};
    AllPassFilter ap_l[2] = {{241, 0.45f}, {541, 0.45f}};
    AllPassFilter ap_r[2] = {{269, 0.45f}, {577, 0.45f}};

    constexpr float kWet = 0.33f;
    constexpr float kDry = 1.0f - 0.16f * kWet;
    const size_t fade_in_n = static_cast<size_t>(0.005 * sr);
    const size_t fade_out_n = static_cast<size_t>(0.450 * sr);
    const float fade_in_dc = static_cast<float>(std::cos(kPi / static_cast<double>(fade_in_n)));
    const float fade_in_ds = static_cast<float>(std::sin(kPi / static_cast<double>(fade_in_n)));
    const float fade_out_dc = static_cast<float>(std::cos(kPi / static_cast<double>(fade_out_n)));
    const float fade_out_ds = static_cast<float>(std::sin(kPi / static_cast<double>(fade_out_n)));
    float fi_c = 1.0f, fi_s = 0.0f;
    float fo_c = 1.0f, fo_s = 0.0f;
    float peak = 0.0f;

    for (size_t i = 0; i < n; ++i) {
        if ((i & 1023u) == 0u && chime_cancelled(should_cancel)) return {};
        const float in_l = dry_l[i];
        const float in_r = dry_r[i];
        const float mono_in = 0.5f * (in_l + in_r);
        float rev_l = 0.0f;
        float rev_r = 0.0f;
        for (int c = 0; c < 4; ++c) {
            rev_l += combs_l[c].process(mono_in);
            rev_r += combs_r[c].process(mono_in);
        }
        rev_l *= 0.25f;
        rev_r *= 0.25f;
        rev_l = ap_l[1].process(ap_l[0].process(rev_l));
        rev_r = ap_r[1].process(ap_r[0].process(rev_r));

        float ol = in_l * kDry + rev_l * kWet;
        float or_ = in_r * kDry + rev_r * kWet;

        float edge = 1.0f;
        if (i < fade_in_n) {
            edge *= 0.5f - 0.5f * fi_c;
            const float nc = fi_c * fade_in_dc - fi_s * fade_in_ds;
            const float ns = fi_s * fade_in_dc + fi_c * fade_in_ds;
            fi_c = nc;
            fi_s = ns;
        }
        if (i >= n - fade_out_n) {
            // Cosine ramp runs from pi -> 0 as i approaches n - 1, giving 1 -> 0 edge.
            edge *= 0.5f + 0.5f * fo_c;
            const float nc = fo_c * fade_out_dc - fo_s * fade_out_ds;
            const float ns = fo_s * fade_out_dc + fo_c * fade_out_ds;
            fo_c = nc;
            fo_s = ns;
        }
        ol *= edge;
        or_ *= edge;

        if (!std::isfinite(ol)) ol = 0.0f;
        if (!std::isfinite(or_)) or_ = 0.0f;
        dry_l[i] = ol;
        dry_r[i] = or_;
        const float abs_max = std::max(std::fabs(ol), std::fabs(or_));
        if (abs_max > peak) peak = abs_max;
    }

    // Peak normalize to -3.6 dBFS.
    const float target_peak = static_cast<float>(std::pow(10.0, -3.6 / 20.0));
    const float scale = (peak > 1e-6f) ? (target_peak / peak) : 0.0f;
    const float pcm_scale = scale * 32767.0f;

    std::vector<int16_t> pcm(n * static_cast<size_t>(kBootChimeChannels), 0);
    for (size_t i = 0; i < n; ++i) {
        const float fl = std::clamp(dry_l[i] * pcm_scale, -32767.0f, 32767.0f);
        const float fr = std::clamp(dry_r[i] * pcm_scale, -32767.0f, 32767.0f);
        pcm[i * 2] = static_cast<int16_t>(fl >= 0.0f ? fl + 0.5f : fl - 0.5f);
        pcm[i * 2 + 1] = static_cast<int16_t>(fr >= 0.0f ? fr + 0.5f : fr - 0.5f);
    }
    return pcm;
}

}  // namespace xs::application
