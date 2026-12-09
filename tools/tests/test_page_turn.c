#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "e0470_epaper_waveform.h"
#include "../../main/folio_page_turn.h"

#define PHYS_W 1216
#define PHYS_H 684
#define FB_BYTES (PHYS_W / 2 * PHYS_H)
#define DIFF_BYTES (PHYS_W * PHYS_H)
#define TEST_PHASES 12

static int rotation = EPD_ROT_INVERTED_PORTRAIT;
static uint8_t waveform_lut_data;
static EpdWaveformPhases test_phases = { TEST_PHASES, &waveform_lut_data, NULL };
static uint8_t panel_lut[37][64];
static bool use_panel_lut;
const EpdWaveform E0470_APPLY_WAVEFORM = { 0 };
static const int8_t* staged_line_phase;
static const int8_t* staged_cells;
static const uint8_t* staged_groups;
static const uint8_t* const* staged_tables;
static int staged_cols, ends[32];
static folio_turn_style_t current_style;
static bool current_reverse;
static int draw_calls, difference_calls, line_phase_calls, clear_calls;
static int poweron_calls, poweroff_calls, lut_builds;
static int fail_draw_tick = -1;
static int64_t fake_time_us;

int epd_get_rotation(void) { return rotation; }
void epd_poweron(void) { ++poweron_calls; }
void epd_poweroff(void) { ++poweroff_calls; }
int64_t esp_timer_get_time(void) { fake_time_us += 1000; return fake_time_us; }

const EpdWaveformPhases* e0470_waveform_phases(const EpdWaveform* waveform, int mode) {
    assert(waveform != NULL && mode == MODE_GL16);
    return &test_phases;
}

static uint32_t native_action(int frame,int index) {
    if (!use_panel_lut) return 1u + (unsigned)frame * 256 + index;
    return (panel_lut[frame][index / 4] >> (6 - 2 * (index % 4))) & 3;
}

void epd_build_1ppB_lut_1k(uint8_t* lut, const EpdWaveformPhases* phases, int frame) {
    assert(phases == &test_phases && frame >= 0 && frame < phases->phases);
    ++lut_builds;
    for(int i=0;i<256;++i)((uint32_t*)lut)[i]=native_action(frame,i);
}

EpdRect epd_difference_image_cropped(const uint8_t* to, const uint8_t* from, EpdRect crop_to,
    uint8_t* interlaced, bool* dirty_lines, uint8_t* col_dirtyness) {
    (void)to; (void)from; (void)dirty_lines; (void)col_dirtyness;
    assert(crop_to.x == 0 && crop_to.y == 0 && crop_to.width == PHYS_W && crop_to.height == PHYS_H);
    ++difference_calls;
    memset(interlaced, 0x42, DIFF_BYTES);
    return crop_to;
}

void epd_set_line_phase_luts(const uint8_t* const* phase_luts, const int8_t* line_phase) {
    assert(phase_luts && line_phase);
    ++line_phase_calls;
    staged_line_phase = line_phase;
    staged_tables=phase_luts;
}

void epd_set_col_phase_luts(const uint8_t* const* phase_luts, const int* x0, const int* x1,
                            const int8_t* phase, int band_count) {
    assert(band_count>0 && band_count<=32 && phase_luts);
    staged_tables=phase_luts;
    staged_cols=band_count;
    for(int c=0;c<band_count;++c){
        assert(x0[c]%16==0 && x1[c]%16==0 && x0[c]<x1[c]);
        assert(x0[c]==(c?x1[c-1]:0));
        ends[c]=x1[c];
    }
    assert(ends[band_count-1]==PHYS_W);
    staged_cells=phase;
}
void epd_set_col_phase_buffer(uint8_t* drive) { assert(drive && staged_cols>8); }
void epd_set_col_phase_groups(const uint8_t* groups) {
    staged_groups=groups;
}

void epd_clear_phase_luts(void) {
    ++clear_calls;
    staged_line_phase = NULL;
    staged_groups=NULL;staged_cells=NULL;
}

enum EpdDrawError epd_draw_base(EpdRect area, const uint8_t* data, EpdRect crop_to,
    enum EpdDrawMode mode, int temperature, const bool* drawn_lines,
    const uint8_t* drawn_columns, const EpdWaveform* waveform) {
    assert(area.x == 0 && area.y == 0 && area.width == PHYS_W && area.height == PHYS_H);
    assert(crop_to.x == 0 && crop_to.y == 0 && crop_to.width == PHYS_W && crop_to.height == PHYS_H);
    assert(data && mode == (MODE_PACKING_1PPB_DIFFERENCE | MODE_DU));
    assert(temperature == 25 && waveform == &E0470_APPLY_WAVEFORM);
    assert(drawn_lines && drawn_columns);

    int bands=staged_cells?staged_cols:1;
    uint32_t dark_bands = 0;
    for(int y=0;y<PHYS_H;++y) {
        bool active=false;
        for(int c=0;c<bands;++c) {
            int x=staged_cells?((c?ends[c-1]:0)+ends[c])/2:PHYS_W/2;
            int px,py,w,h;
            switch(rotation) {
                case EPD_ROT_PORTRAIT: px=y;py=PHYS_W-1-x;w=PHYS_H;h=PHYS_W;break;
                case EPD_ROT_INVERTED_PORTRAIT: px=PHYS_H-1-y;py=x;w=PHYS_H;h=PHYS_W;break;
                case EPD_ROT_LANDSCAPE: px=x;py=y;w=PHYS_W;h=PHYS_H;break;
                default: px=PHYS_W-1-x;py=PHYS_H-1-y;w=PHYS_W;h=PHYS_H;break;
            }
            int pos=current_reverse?w-1-px:px;
            if(current_style==FOLIO_TURN_BLINDS)pos=pos*4%w;
            int launch=pos*(current_style==FOLIO_TURN_SHADOW?24:8)/w;
            int bottom=(h-1-py)*8/h;
            if(current_style==FOLIO_TURN_DIAGONAL)launch+=bottom;
            if(current_style==FOLIO_TURN_CHEVRON)launch+=bottom<4?3-bottom:bottom-4;
            int age=draw_calls-launch;
            int length=test_phases.phases;
            int phase=staged_cells?staged_cells[(staged_groups?staged_groups[y]:0)*bands+c]:staged_line_phase[y];
            assert(phase==(age>=0 && age<length?age:-1));
            if(phase<0)continue;
            active=true;
            const uint32_t* lut=(const uint32_t*)staged_tables[phase];
            if(current_style==FOLIO_TURN_SHADOW && lut[255]==1) dark_bands |= 1u << launch;
            if(!y) {
                for(int to=0;to<16;to++)for(int from=0;from<16;from++){
                    int index=to*16+from;
                    uint32_t expected=native_action(phase,index);
                    if(current_style==FOLIO_TURN_SHADOW && from==to) {
                        int step=phase-(length-5)/2;
                        expected=0;
                        if(from==15 && step>=0 && step<5)expected=step<2?1:2;
                    }
                    assert(lut[index]==expected);
                }
            }
        }
        assert(drawn_lines[y]==active);
    }
    if (dark_bands) {
        while (!(dark_bands & 1u)) dark_bands >>= 1;
        assert((dark_bands & (dark_bands+1)) == 0);
    }
    assert(drawn_columns[0]==0xff);
    return draw_calls++==fail_draw_tick?EPD_DRAW_INVALID_CROP:EPD_DRAW_SUCCESS;
}

static void reset_calls(void) {
    draw_calls = difference_calls = line_phase_calls = clear_calls = 0;
    poweron_calls = poweroff_calls = 0;
    staged_line_phase = NULL;
    fail_draw_tick = -1;
}

static void exercise_turn(EpdiyHighlevelState* state, const EpdWaveform* waveform,
                          folio_turn_style_t style,bool reverse, bool fail) {
    memset(state->front_fb, 0xF0, FB_BYTES);
    memset(state->back_fb, 0xA0, FB_BYTES);
    reset_calls();
    current_reverse = reverse;
    current_style=style;
    if (fail) fail_draw_tick = style==FOLIO_TURN_SHADOW ? test_phases.phases/2 : 1;

    const bool result = folio_page_turn_animate(state, waveform, 23,style,reverse);
    assert(result == !fail);
    assert(difference_calls==1);
    assert(poweron_calls == 1 && poweroff_calls == 1);
    int ticks=test_phases.phases+7;
    if(style==FOLIO_TURN_SHADOW)ticks=test_phases.phases+23;
    if(style==FOLIO_TURN_DIAGONAL)ticks+=7;
    if(style==FOLIO_TURN_CHEVRON)ticks+=3;
    assert(draw_calls==(fail?fail_draw_tick+1:ticks));
    assert(clear_calls==draw_calls);
    bool rows=(rotation%2) && style!=FOLIO_TURN_DIAGONAL && style!=FOLIO_TURN_CHEVRON;
    assert(line_phase_calls==(rows?draw_calls:0));
    for(size_t i=0;i<FB_BYTES;++i){
        assert(state->front_fb[i]==0xF0);
        assert(state->back_fb[i]==(fail?0xA0:0xF0));
    }
}

int main(int argc, char** argv) {
    assert(argc==1 || argc==2);
    if (argc == 2) {
        FILE* input = fopen(argv[1], "rb");
        assert(input && fread(panel_lut,1,sizeof(panel_lut),input)==sizeof(panel_lut));
        assert(fgetc(input)==EOF && !ferror(input));
        fclose(input);
        use_panel_lut=true;
        test_phases.phases=(int)(sizeof(panel_lut)/sizeof(panel_lut[0]));
        test_phases.luts=&panel_lut[0][0];
    }
    uint8_t* front = malloc(FB_BYTES);
    uint8_t* back = malloc(FB_BYTES);
    uint8_t* difference = malloc(DIFF_BYTES);
    bool* dirty_lines = malloc(PHYS_H * sizeof(bool));
    uint8_t* dirty_columns = malloc(PHYS_W / 2);
    assert(front && back && difference && dirty_lines && dirty_columns);
    EpdWaveform waveform = { 0 };
    EpdiyHighlevelState state = {
        .front_fb = front, .back_fb = back, .difference_fb = difference,
        .dirty_lines = dirty_lines, .dirty_columns = dirty_columns, .waveform = &waveform,
    };

    for(rotation=0;rotation<4;++rotation)for(int style=FOLIO_TURN_RIPPLE;style<FOLIO_TURN_COUNT;++style){
        exercise_turn(&state,&waveform,style,false,false);
        int cached_builds=lut_builds;
        exercise_turn(&state,&waveform,style,true,false);
        exercise_turn(&state,&waveform,style,false,true);
        assert(lut_builds==cached_builds);
    }

    reset_calls();
    rotation = EPD_ROT_INVERTED_PORTRAIT;
    assert(!folio_page_turn_animate(&state, NULL, 23,FOLIO_TURN_RIPPLE,false) && draw_calls == 0);
    test_phases.phases = 0;
    assert(!folio_page_turn_animate(&state, &waveform, 23,FOLIO_TURN_RIPPLE,false) && draw_calls == 0);
    test_phases.phases = 6;
    assert(!folio_page_turn_animate(&state, &waveform, 23,FOLIO_TURN_SHADOW,false) && draw_calls == 0);
    test_phases.phases = 46;
    assert(!folio_page_turn_animate(&state, &waveform, 23,FOLIO_TURN_RIPPLE,false) && draw_calls == 0);
    test_phases.phases = TEST_PHASES;
    test_phases.phase_times = (int*)1;
    assert(!folio_page_turn_animate(&state, &waveform, 23,FOLIO_TURN_RIPPLE,false) && draw_calls == 0);
    test_phases.phase_times = NULL;
    test_phases.luts = NULL;
    assert(!folio_page_turn_animate(&state, &waveform, 23,FOLIO_TURN_RIPPLE,false) && draw_calls == 0);

    folio_page_turn_release();
    free(front); free(back); free(difference); free(dirty_lines); free(dirty_columns);
    puts("All five animations passed: four rotations, both directions, single paper shadow, native glyph transitions, interrupted scans and target buffers");
    return 0;
}
