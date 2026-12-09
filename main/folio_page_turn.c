/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * Staggered GL16 scans adapted from kiikoread's e0470_page_turn (9a47dbd).
 */

#include "folio_page_turn.h"
#include "e0470_epaper_waveform.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include <string.h>

enum { BANDS=8, BLINDS=4, SHADOW_BANDS=24, MAX_COLS=BANDS*BLINDS, MAX_PHASES=45, MAX_LINES=2048, TICK_US=11090 };
static const char* TAG="folio_turn";
static uint8_t (*s_lut)[1024];
static const uint8_t* s_lut_ptr[MAX_PHASES];
static bool s_lut_shadow;
static const EpdWaveformPhases* s_lut_src;
static int s_lut_n, s_last_result;
static uint8_t s_row_band[MAX_LINES] DRAM_ATTR;
static int8_t s_line_phase[MAX_LINES] DRAM_ATTR;

int folio_page_turn_last_result(void) { return s_last_result; }

void folio_page_turn_release(void) {
    heap_caps_free(s_lut);
    s_lut=NULL;s_lut_src=NULL;s_lut_n=0;
}

// Only bare paper gets the moving shadow. Leave changed glyphs and images on
// their direct GL16 transition. Two dark ticks and three white ticks approximate
// the panel's 13:18 full-travel ratio at normal scan speed.
static const uint8_t paper_pulse[] = {1, 1, 2, 2, 2};

static bool build_luts(const EpdWaveformPhases* gl, bool shadow) {
    const int pulse_ticks = (int)sizeof(paper_pulse);
    if (shadow && gl->phases < pulse_ticks + 2) return false;
    if (!s_lut) {
        s_lut=heap_caps_aligned_alloc(16,sizeof(*s_lut)*MAX_PHASES,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if (!s_lut) return false;
    }
    if (s_lut_src==gl && s_lut_n==gl->phases && s_lut_shadow==shadow) return true;
    const int start = (gl->phases - pulse_ticks) / 2;
    for (int p=0;p<gl->phases;++p) {
        epd_build_1ppB_lut_1k(s_lut[p],gl,p);
        if (shadow) {
            uint32_t* actions = (uint32_t*)s_lut[p];
            for (int gray = 0; gray < 15; ++gray) actions[gray * 16 + gray] = 0;
            int step = p - start;
            actions[0xff] = step >= 0 && step < pulse_ticks ? paper_pulse[step] : 0;
        }
        s_lut_ptr[p]=s_lut[p];
    }
    s_lut_src=gl;s_lut_n=gl->phases;s_lut_shadow=shadow;
    return true;
}

static int8_t phase_at(int tick,int launch,int count) {
    int phase=tick-launch;
    return phase>=0 && phase<count ? (int8_t)phase : -1;
}

static int travel_delay(folio_turn_style_t style,int position,int extent,bool reverse) {
    if(reverse)position=extent-1-position;
    if(style==FOLIO_TURN_BLINDS)position=position*BLINDS%extent;
    int bands=style==FOLIO_TURN_SHADOW?SHADOW_BANDS:BANDS;
    return position*bands/extent;
}
static int cross_delay(folio_turn_style_t style,int from_bottom) {
    if(style==FOLIO_TURN_DIAGONAL)return from_bottom;
    if(style==FOLIO_TURN_CHEVRON)return from_bottom<BANDS/2 ? BANDS/2-1-from_bottom : from_bottom-BANDS/2;
    return 0;
}

static enum EpdDrawError scan_turn(EpdiyHighlevelState* hl,const EpdWaveformPhases* gl,
                                    folio_turn_style_t style,bool right_to_left) {
    const int w=epd_width(),h=epd_height();
    const EpdRect area=epd_full_screen();
    enum EpdRotation rotation=epd_get_rotation();
    bool portrait=rotation==EPD_ROT_PORTRAIT || rotation==EPD_ROT_INVERTED_PORTRAIT;
    bool across_reversed=right_to_left;
    if(rotation==EPD_ROT_INVERTED_PORTRAIT || rotation==EPD_ROT_INVERTED_LANDSCAPE)
        across_reversed=!across_reversed;
    bool bottom_at_end=rotation==EPD_ROT_INVERTED_PORTRAIT || rotation==EPD_ROT_LANDSCAPE;
    bool shaped=style==FOLIO_TURN_DIAGONAL || style==FOLIO_TURN_CHEVRON;
    int cols=portrait?(shaped?BANDS:1):
        style==FOLIO_TURN_BLINDS?MAX_COLS:style==FOLIO_TURN_SHADOW?SHADOW_BANDS:BANDS;
    if (h>MAX_LINES || h<SHADOW_BANDS || w<16*cols || w%16) return EPD_DRAW_INVALID_CROP;
    if (!build_luts(gl,style==FOLIO_TURN_SHADOW)) return EPD_DRAW_NO_PHASES_AVAILABLE;
    const int count=gl->phases;
    const uint8_t* const* tables=s_lut_ptr;

    // Each physical row selects a group. A landscape or shaped transition
    // also shifts the launch time along the physical columns of that row.
    int max_row=0,max_col=0;
    int x0[MAX_COLS],x1[MAX_COLS],col_delay[MAX_COLS];
    for (int row=0;row<h;++row) {
        int bottom=(bottom_at_end?h-1-row:row)*BANDS/h;
        int delay=portrait?travel_delay(style,row,h,across_reversed):
            cross_delay(style,bottom);
        s_row_band[row]=delay;
        if(delay>max_row)max_row=delay;
    }
    for (int col=0;col<cols;++col) {
        x0[col]=16*((w/16)*col/cols);
        x1[col]=16*((w/16)*(col+1)/cols);
        col_delay[col]=portrait?cross_delay(style,bottom_at_end?cols-1-col:col):
            travel_delay(style,col,cols,across_reversed);
        if(col_delay[col]>max_col)max_col=col_delay[col];
    }

    uint8_t* drive=NULL;
    if(cols>BANDS) {
        drive=heap_caps_aligned_alloc(16,(size_t)w*h/4,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(!drive)return EPD_DRAW_NO_PHASES_AVAILABLE;
    }
    epd_difference_image_cropped(hl->front_fb,hl->back_fb,area,hl->difference_fb,
                                 hl->dirty_lines,hl->dirty_columns);
    memset(hl->dirty_columns,0xff,(size_t)w/2);
    for (int tick=0;tick<count+max_row+max_col;++tick) {
        const int64_t start=esp_timer_get_time();
        // Two-dimensional modes use at most eight groups of eight columns.
        int8_t phases[BANDS*BANDS];
        for(int row=0;row<h;++row) {
            int age=tick-s_row_band[row];
            hl->dirty_lines[row]=age>=0 && age<count+max_col;
            if(cols==1)s_line_phase[row]=phase_at(tick,s_row_band[row],count);
        }
        if(cols==1)epd_set_line_phase_luts(tables,s_line_phase);
        else {
            for(int group=0;group<=max_row;++group)
                for(int col=0;col<cols;++col)
                    phases[group*cols+col]=phase_at(tick,group+col_delay[col],count);
            epd_set_col_phase_luts(tables,x0,x1,phases,cols);
            if(max_row)epd_set_col_phase_groups(s_row_band);
            if(drive)epd_set_col_phase_buffer(drive);
        }
        enum EpdDrawError error=epd_draw_base(area,hl->difference_fb,area,
            MODE_PACKING_1PPB_DIFFERENCE|MODE_DU,25,hl->dirty_lines,hl->dirty_columns,&E0470_APPLY_WAVEFORM);
        epd_clear_phase_luts();
        if (error!=EPD_DRAW_SUCCESS) {heap_caps_free(drive);return error;}
        int64_t remaining=TICK_US-(esp_timer_get_time()-start);
        if (remaining>0) esp_rom_delay_us((uint32_t)remaining);
    }
    heap_caps_free(drive);
    memcpy(hl->back_fb,hl->front_fb,(size_t)w*h/2);
    return EPD_DRAW_SUCCESS;
}

bool folio_page_turn_animate(EpdiyHighlevelState* hl,const EpdWaveform* waveform,int temperature,
                             folio_turn_style_t style,bool right_to_left) {
    (void)temperature;
    s_last_result=-1;
    if (!hl || !hl->front_fb || !hl->back_fb || !hl->difference_fb || !hl->dirty_lines ||
        !hl->dirty_columns || !waveform || style<=FOLIO_TURN_NORMAL || style>=FOLIO_TURN_COUNT) return false;
    const EpdWaveformPhases* gl=e0470_waveform_phases(waveform,MODE_GL16);
    if (!gl || !gl->luts || gl->phases<1 || gl->phases>MAX_PHASES || gl->phase_times) return false;

    const int64_t start=esp_timer_get_time();
    epd_poweron();
    enum EpdDrawError error=scan_turn(hl,gl,style,right_to_left);
    epd_poweroff();
    s_last_result=error==EPD_DRAW_SUCCESS ? 1 : (int)error;
    ESP_LOGI(TAG,"style=%d rtl=%d wall=%d ms err=%d",(int)style,right_to_left,
             (int)((esp_timer_get_time()-start)/1000),(int)error);
    return error==EPD_DRAW_SUCCESS;
}
