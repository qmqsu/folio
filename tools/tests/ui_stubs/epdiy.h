#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef struct { int x, y, width, height; } EpdRect;
typedef struct { int unused; } EpdWaveform;
typedef struct { int phases; const uint8_t* luts; const int* phase_times; } EpdWaveformPhases;
typedef struct {
    uint8_t* framebuffer;
    uint8_t* front_fb;
    uint8_t* back_fb;
    uint8_t* difference_fb;
    bool* dirty_lines;
    uint8_t* dirty_columns;
    const EpdWaveform* waveform;
} EpdiyHighlevelState;
enum EpdDrawError {
    EPD_DRAW_SUCCESS = 0,
    EPD_DRAW_INVALID_CROP = 0x10,
    EPD_DRAW_NO_PHASES_AVAILABLE = 0x20,
};
enum EpdRotation {
    EPD_ROT_LANDSCAPE = 0,
    EPD_ROT_PORTRAIT = 1,
    EPD_ROT_INVERTED_LANDSCAPE = 2,
    EPD_ROT_INVERTED_PORTRAIT = 3,
};
enum EpdDrawMode {
    MODE_GC16 = 1,
    MODE_GL16 = 2,
    MODE_DU = 4,
    MODE_PACKING_1PPB_DIFFERENCE = 0x10,
};
static inline int epd_width(void) { return 1216; }
static inline int epd_height(void) { return 684; }
static inline EpdRect epd_full_screen(void) { return (EpdRect){0, 0, 1216, 684}; }
int epd_rotated_display_width(void);
int epd_rotated_display_height(void);
void epd_draw_pixel(int x, int y, uint8_t color, uint8_t* framebuffer);
void epd_fill_rect(EpdRect rect, uint8_t color, uint8_t* framebuffer);
void epd_draw_rect(EpdRect rect, uint8_t color, uint8_t* framebuffer);
void epd_hl_set_all_white(EpdiyHighlevelState* state);
void epd_poweron(void);
void epd_poweroff(void);
void epd_clear(void);
float epd_ambient_temperature(void);
enum EpdDrawError epd_hl_update_screen_from_white(EpdiyHighlevelState* state, int mode, int temperature);
enum EpdDrawError epd_hl_update_screen_full(EpdiyHighlevelState* state, int mode, int temperature);
enum EpdDrawError epd_hl_update_screen(EpdiyHighlevelState* state, int mode, int temperature);
enum EpdDrawError epd_hl_update_area(EpdiyHighlevelState* state, int mode, int temperature,EpdRect area);
int epd_get_rotation(void);
void epd_set_rotation(enum EpdRotation rotation);
void epd_build_1ppB_lut_1k(uint8_t* lut, const EpdWaveformPhases* phases, int frame);
EpdRect epd_difference_image_cropped(const uint8_t* to, const uint8_t* from, EpdRect crop_to,
    uint8_t* interlaced, bool* dirty_lines, uint8_t* col_dirtyness);
enum EpdDrawError epd_draw_base(EpdRect area, const uint8_t* data, EpdRect crop_to,
    enum EpdDrawMode mode, int temperature, const bool* drawn_lines,
    const uint8_t* drawn_columns, const EpdWaveform* waveform);
void epd_set_line_phase_luts(const uint8_t* const* phase_luts, const int8_t* line_phase);
void epd_set_col_phase_luts(const uint8_t* const* phase_luts, const int* x0, const int* x1,
                            const int8_t* phase, int band_count);
void epd_clear_phase_luts(void);
/* Optional aligned width*height/4 scratch for the next full-screen column-phase scan. */
void epd_set_col_phase_buffer(uint8_t* drive);
void epd_set_col_phase_groups(const uint8_t* line_groups);
