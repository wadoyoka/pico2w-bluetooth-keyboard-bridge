#include "device_filter.h"

#include <string.h>

namespace bridge {

namespace {

constexpr uint8_t kAdFlags = 0x01;
constexpr uint8_t kAdIncompleteUuid16 = 0x02;
constexpr uint8_t kAdCompleteUuid16 = 0x03;
constexpr uint8_t kAdShortenedName = 0x08;
constexpr uint8_t kAdCompleteName = 0x09;
constexpr uint8_t kAdAppearance = 0x19;

constexpr uint8_t kFlagLeLimitedDiscoverable = 0x01;
constexpr uint8_t kFlagLeGeneralDiscoverable = 0x02;

constexpr uint16_t kUuidHid = 0x1812;

constexpr uint16_t kAppearanceGenericHid = 0x03C0;
constexpr uint16_t kAppearanceKeyboard = 0x03C1;

uint16_t read_le16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

void copy_name(const uint8_t *data, uint8_t len, char (&dst)[32]) {
    size_t n = len < sizeof(dst) - 1 ? len : sizeof(dst) - 1;
    memcpy(dst, data, n);
    dst[n] = '\0';
}

}  // namespace

bool cod_is_keyboard(uint32_t class_of_device) {
    const uint32_t major = (class_of_device >> 8) & 0x1F;
    const bool keyboard_bit = (class_of_device & 0x40) != 0;
    return major == 0x05 && keyboard_bit;
}

void le_adv_parse(const uint8_t *data, uint8_t len, LeAdvInfo *info, bool merge) {
    if (!merge) {
        *info = LeAdvInfo();
    }
    bool have_complete_name = false;
    uint8_t pos = 0;
    while (pos < len) {
        const uint8_t field_len = data[pos];  // type + data の長さ
        if (field_len == 0) {
            break;
        }
        if (pos + 1 + field_len > len) {
            break;  // 壊れている
        }
        const uint8_t type = data[pos + 1];
        const uint8_t *payload = &data[pos + 2];
        const uint8_t payload_len = field_len - 1;

        switch (type) {
        case kAdFlags:
            if (payload_len >= 1 &&
                (payload[0] & (kFlagLeLimitedDiscoverable | kFlagLeGeneralDiscoverable))) {
                info->discoverable = true;
            }
            break;
        case kAdIncompleteUuid16:
        case kAdCompleteUuid16:
            for (uint8_t i = 0; i + 1 < payload_len; i += 2) {
                if (read_le16(&payload[i]) == kUuidHid) {
                    info->has_hid_uuid = true;
                }
            }
            break;
        case kAdAppearance:
            if (payload_len >= 2) {
                info->has_appearance = true;
                info->appearance = read_le16(payload);
            }
            break;
        case kAdCompleteName:
            copy_name(payload, payload_len, info->name);
            have_complete_name = true;
            break;
        case kAdShortenedName:
            if (!have_complete_name) {
                copy_name(payload, payload_len, info->name);
            }
            break;
        default:
            break;
        }
        pos += 1 + field_len;
    }
}

bool le_adv_is_keyboard(const LeAdvInfo &info) {
    if (!info.discoverable) {
        return false;
    }
    if (info.has_appearance && info.appearance != 0) {
        if (info.appearance == kAppearanceKeyboard) {
            return true;
        }
        if (info.appearance == kAppearanceGenericHid) {
            return info.has_hid_uuid;
        }
        return false;  // マウス、ゲームパッド、スマホなど
    }
    return info.has_hid_uuid;
}

}  // namespace bridge
