#pragma once
#include <cstdint>
#include <cstring>
#include "esp_err.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"

namespace muse_eink {

// Ping-pong write inactive otadata half-sector with CRC32 and ABORTED/INVALID filtering.
static inline esp_err_t write_otadata_direct(const esp_partition_t *part)
{
    if (!part) return ESP_ERR_INVALID_ARG;
    const esp_partition_t *otadata = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, nullptr);
    if (!otadata) return ESP_ERR_NOT_FOUND;

    uint32_t ota_count = 0;
    uint32_t target_idx = UINT32_MAX;
    esp_partition_iterator_t it = esp_partition_find(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, nullptr);
    while (it != nullptr) {
        const esp_partition_t *p = esp_partition_get(it);
        if (p && p->subtype >= ESP_PARTITION_SUBTYPE_APP_OTA_0 &&
            p->subtype < ESP_PARTITION_SUBTYPE_APP_OTA_MAX) {
            if (p->address == part->address) {
                target_idx = ota_count;
            }
            ++ota_count;
        }
        it = esp_partition_next(it);
    }
    if (it) esp_partition_iterator_release(it);
    if (ota_count == 0 || target_idx == UINT32_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    const size_t half = otadata->size / 2;
    if (half < sizeof(esp_ota_select_entry_t)) return ESP_ERR_INVALID_SIZE;
    esp_ota_select_entry_t s0{}, s1{};
    const bool r0 = (esp_partition_read(otadata, 0, &s0, sizeof(s0)) == ESP_OK);
    const bool r1 = (esp_partition_read(otadata, half, &s1, sizeof(s1)) == ESP_OK);
    auto valid_ota_seq = [](bool ok, const esp_ota_select_entry_t &s) -> uint32_t {
        if (!ok || s.ota_seq == 0 || s.ota_seq == UINT32_MAX) return 0;
        if (s.ota_state == ESP_OTA_IMG_INVALID || s.ota_state == ESP_OTA_IMG_ABORTED) return 0;
        const uint32_t crc = esp_rom_crc32_le(UINT32_MAX,
                                              reinterpret_cast<const uint8_t *>(&s.ota_seq),
                                              sizeof(s.ota_seq));
        return (s.crc == crc) ? s.ota_seq : 0;
    };
    const uint32_t seq0 = valid_ota_seq(r0, s0);
    const uint32_t seq1 = valid_ota_seq(r1, s1);
    const uint32_t cur_max = (seq0 >= seq1) ? seq0 : seq1;
    const size_t target_off = (seq0 >= seq1) ? half : 0;
    uint32_t next_seq = (cur_max < UINT32_MAX - ota_count) ? (cur_max + 1) : 1;
    while (((next_seq - 1) % ota_count) != target_idx) ++next_seq;

    esp_err_t err = esp_partition_erase_range(otadata, target_off, half);
    if (err != ESP_OK) return err;

    esp_ota_select_entry_t entry{};
    memset(&entry, 0xFF, sizeof(entry));
    entry.ota_seq = next_seq;
    entry.ota_state = ESP_OTA_IMG_VALID;
    entry.crc = esp_rom_crc32_le(UINT32_MAX, reinterpret_cast<const uint8_t *>(&entry.ota_seq), sizeof(entry.ota_seq));
    return esp_partition_write(otadata, target_off, &entry, sizeof(entry));
}

}  // namespace muse_eink
