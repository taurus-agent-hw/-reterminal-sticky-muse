#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t bitmap_index;
    uint8_t box_w;
    uint8_t box_h;
    int8_t ofs_x;
    int8_t ofs_y;
    uint8_t adv_w;
} muse_cjk_hd_glyph_t;

extern const uint16_t muse_font_cjk_hd_22_cps[];
extern const muse_cjk_hd_glyph_t muse_font_cjk_hd_22_dsc[];
extern const uint8_t muse_font_cjk_hd_22_bitmap[];
extern const uint16_t muse_font_cjk_hd_22_count;
extern const uint8_t muse_font_cjk_hd_22_line_height;
extern const uint8_t muse_font_cjk_hd_22_ascent;

#ifdef __cplusplus
}
#endif
