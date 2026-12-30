#include "xbox_protocol.hpp"

#include <cstddef>
#include <cstdint>

namespace xs {
namespace {


// Reads an SPS RBSP (raw bytes without Annex B start codes), skipping emulation-prevention
// bytes (00 00 03) on the fly so no allocation or copy is needed per frame.
class H264RbspReader {
public:
    H264RbspReader(const uint8_t *data, size_t size) : data_(data), size_(size) {}

    bool read_bit(bool &out) {
        if (bits_left_ == 0) {
            if (!next_byte()) return false;
            bits_left_ = 8;
        }
        out = (current_ & 0x80u) != 0;
        current_ <<= 1;
        bits_left_--;
        return true;
    }

    bool read_bits(int count, uint32_t &out) {
        uint32_t v = 0;
        for (int i = 0; i < count; i++) {
            bool bit = false;
            if (!read_bit(bit)) return false;
            v = (v << 1) | (bit ? 1u : 0u);
        }
        out = v;
        return true;
    }

    bool read_ue(uint32_t &out) {
        int leading = 0;
        bool bit = false;
        for (;;) {
            if (!read_bit(bit)) return false;
            if (bit) break;
            if (++leading > 31) return false;
        }
        uint32_t suffix = 0;
        for (int i = 0; i < leading; i++) {
            if (!read_bit(bit)) return false;
            suffix = (suffix << 1) | (bit ? 1u : 0u);
        }
        const uint64_t value = ((uint64_t{1} << leading) - 1) + suffix;
        if (value > 0xffffffffULL) return false;
        out = static_cast<uint32_t>(value);
        return true;
    }

    bool read_se() {
        uint32_t code = 0;
        return read_ue(code);
    }

private:
    bool next_byte() {
        while (pos_ < size_) {
            const uint8_t b = data_[pos_++];
            if (zero_run_ >= 2 && b == 3) {
                zero_run_ = 0;
                continue;
            }
            zero_run_ = b == 0 ? zero_run_ + 1 : 0;
            current_ = b;
            return true;
        }
        return false;
    }

    const uint8_t *data_ = nullptr;
    size_t size_ = 0;
    size_t pos_ = 0;
    uint8_t current_ = 0;
    int bits_left_ = 0;
    int zero_run_ = 0;
};

bool skip_h264_scaling_list(H264RbspReader &bits, int size) {
    int last_scale = 8;
    int next_scale = 8;
    for (int j = 0; j < size; j++) {
        if (next_scale != 0) {
            // delta_scale is signed Exp-Golomb; its exact value only matters for nextScale.
            uint32_t code = 0;
            if (!bits.read_ue(code)) return false;
            const int64_t delta =
                (code & 1u) ? static_cast<int64_t>(code / 2u + 1u) : -static_cast<int64_t>(code / 2u);
            next_scale = static_cast<int>(((static_cast<int64_t>(last_scale) + delta) % 256 + 256) % 256);
        }
        last_scale = next_scale == 0 ? last_scale : next_scale;
    }
    return true;
}

bool parse_h264_sps_dimensions(const uint8_t *nal, size_t size, uint32_t &width, uint32_t &height,
                               uint8_t &profile_idc_out, uint8_t &level_idc_out) {
    // nal[0] is the NAL header; SPS RBSP starts at nal[1].
    if (!nal || size < 2) return false;
    H264RbspReader bits(nal + 1, size - 1);
    uint32_t profile_idc = 0, constraint_flags = 0, level_idc = 0, ignored = 0;
    if (!bits.read_bits(8, profile_idc)) return false;
    if (!bits.read_bits(8, constraint_flags) || !bits.read_bits(8, level_idc)) return false;
    if (!bits.read_ue(ignored)) return false;  // seq_parameter_set_id

    uint32_t chroma_format_idc = 1;
    bool separate_colour_plane = false;
    if (profile_idc == 100 || profile_idc == 110 || profile_idc == 122 || profile_idc == 244 ||
        profile_idc == 44 || profile_idc == 83 || profile_idc == 86 || profile_idc == 118 ||
        profile_idc == 128 || profile_idc == 138 || profile_idc == 139 || profile_idc == 134 ||
        profile_idc == 135) {
        if (!bits.read_ue(chroma_format_idc) || chroma_format_idc > 3) return false;
        if (chroma_format_idc == 3) {
            bool separate = false;
            if (!bits.read_bit(separate)) return false;
            separate_colour_plane = separate;
        }
        if (!bits.read_ue(ignored) || !bits.read_ue(ignored)) return false;  // bit depths
        bool bypass = false;
        if (!bits.read_bit(bypass)) return false;
        bool scaling_present = false;
        if (!bits.read_bit(scaling_present)) return false;
        if (scaling_present) {
            const int count = chroma_format_idc != 3 ? 8 : 12;
            for (int i = 0; i < count; i++) {
                bool list_present = false;
                if (!bits.read_bit(list_present)) return false;
                if (list_present && !skip_h264_scaling_list(bits, i < 6 ? 16 : 64)) return false;
            }
        }
    }

    if (!bits.read_ue(ignored)) return false;  // log2_max_frame_num_minus4
    uint32_t poc_type = 0;
    if (!bits.read_ue(poc_type)) return false;
    if (poc_type == 0) {
        if (!bits.read_ue(ignored)) return false;
    } else if (poc_type == 1) {
        bool flag = false;
        if (!bits.read_bit(flag) || !bits.read_se() || !bits.read_se()) return false;
        uint32_t cycle = 0;
        if (!bits.read_ue(cycle) || cycle > 255) return false;
        for (uint32_t i = 0; i < cycle; i++)
            if (!bits.read_se()) return false;
    } else if (poc_type != 2) {
        return false;
    }
    if (!bits.read_ue(ignored)) return false;  // max_num_ref_frames
    bool gaps = false;
    if (!bits.read_bit(gaps)) return false;
    uint32_t width_mbs_minus1 = 0, height_map_units_minus1 = 0;
    if (!bits.read_ue(width_mbs_minus1) || !bits.read_ue(height_map_units_minus1)) return false;
    bool frame_mbs_only = false;
    if (!bits.read_bit(frame_mbs_only)) return false;
    if (!frame_mbs_only) {
        bool mb_adaptive = false;
        if (!bits.read_bit(mb_adaptive)) return false;
    }
    bool direct8x8 = false;
    if (!bits.read_bit(direct8x8)) return false;
    bool cropping = false;
    if (!bits.read_bit(cropping)) return false;
    uint32_t crop_left = 0, crop_right = 0, crop_top = 0, crop_bottom = 0;
    if (cropping) {
        if (!bits.read_ue(crop_left) || !bits.read_ue(crop_right) || !bits.read_ue(crop_top) ||
            !bits.read_ue(crop_bottom))
            return false;
    }

    const uint64_t coded_w = (uint64_t{width_mbs_minus1} + 1) * 16;
    const uint64_t coded_h = (uint64_t{height_map_units_minus1} + 1) * 16 * (frame_mbs_only ? 1 : 2);
    uint64_t sub_width = 1, sub_height = 1;
    if (chroma_format_idc != 0 && !separate_colour_plane) {
        if (chroma_format_idc == 1) {
            sub_width = 2;
            sub_height = 2;
        } else if (chroma_format_idc == 2) {
            sub_width = 2;
            sub_height = 1;
        }
    }
    const uint64_t crop_unit_x = sub_width;
    const uint64_t crop_unit_y = sub_height * (frame_mbs_only ? 1 : 2);
    const uint64_t crop_x = (uint64_t{crop_left} + crop_right) * crop_unit_x;
    const uint64_t crop_y = (uint64_t{crop_top} + crop_bottom) * crop_unit_y;
    if (coded_w <= crop_x || coded_h <= crop_y) return false;
    const uint64_t w = coded_w - crop_x;
    const uint64_t h = coded_h - crop_y;
    if (w == 0 || h == 0 || w > 8192 || h > 8192) return false;
    width = static_cast<uint32_t>(w);
    height = static_cast<uint32_t>(h);
    profile_idc_out = static_cast<uint8_t>(profile_idc);
    level_idc_out = static_cast<uint8_t>(level_idc);
    return true;
}

}  // namespace

H264AccessUnitInfo inspect_h264_access_unit(const uint8_t *data, size_t size) {
    H264AccessUnitInfo info;
    if (!data || size < 4) return info;
    auto find_start_code = [&](size_t from, size_t &code_pos, size_t &payload_pos) -> bool {
        for (size_t i = from; i + 2 < size; i++) {
            if (data[i] != 0 || data[i + 1] != 0) continue;
            if (data[i + 2] == 1) {
                code_pos = i;
                payload_pos = i + 3;
                return true;
            }
            if (i + 3 < size && data[i + 2] == 0 && data[i + 3] == 1) {
                code_pos = i;
                payload_pos = i + 4;
                return true;
            }
        }
        return false;
    };
    size_t code_pos = 0, payload = 0;
    if (!find_start_code(0, code_pos, payload)) return info;
    while (payload < size) {
        const uint8_t type = data[payload] & 0x1fu;
        if (type >= 1 && type <= 4) break;
        if (type == 5) {
            info.has_idr = true;
            if (info.width != 0 || info.height != 0) break;
        }

        size_t next_code = 0, next_payload = 0;
        const bool has_next = find_start_code(payload, next_code, next_payload);
        const size_t end = has_next ? next_code : size;
        if (type == 7 && info.width == 0 && info.height == 0) {
            uint32_t w = 0, h = 0;
            uint8_t profile_idc = 0, level_idc = 0;
            if (parse_h264_sps_dimensions(data + payload, end - payload, w, h, profile_idc, level_idc)) {
                info.width = w;
                info.height = h;
                info.profile_idc = profile_idc;
                info.level_idc = level_idc;
            }
            if (info.has_idr) break;
        }
        if (!has_next) break;
        payload = next_payload;
    }
    return info;
}

}  // namespace xs
