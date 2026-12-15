/**
 *
 * Use as is. No guarantees.
 */
#include <pebble.h>

#include "../debug.h"
#include "communication.h"
#include "../constant.h"
#include "trend.h"



// trend config
trend_config config = {
    .bgl_type = BGL_TYPE_MG_DL
};

/**
 * File contains functions for drawing the trend image from a list of BGL values vs time
 */

static void trend_layer_callback(Layer *layer, GContext *ctx);

void trend_init(Layer *layer) {

    config.layer = layer;
    config.bgl.initialized = 0;
    if (persist_exists(STORED_TREND)) {
        uint8_t *tmp = malloc(sizeof(config.bgl)); 
        if (tmp != NULL) {
            persist_read_data(STORED_TREND, tmp, sizeof(config.bgl));
            int32_t *tmp_time = (int32_t *) tmp; 
            if ((int32_t)time(NULL) - *tmp_time > 5 * SECONDS_PER_MINUTE || tmp[4] != TREND_MARKER) {
                persist_delete(STORED_TREND);
                WARNING(TREND_LOG "Could not load data");
                // do nothing, values will remain zero
                config.bgl.initialized = 0;
            } else {
                memcpy(&config.bgl, tmp, sizeof(config.bgl));
            }
            free(tmp);
        }
    }

    /* check for accidental weirdness
     *
     */

    if (config.bgl.initialized == 1 && (config.bgl.size == 0 || config.bgl.index >  (uint16_t) (sizeof(config.bgl.values) / sizeof(trend_bgl_value)))) {
        WARNING("Trend Reset due to invalid state");
        config.bgl.initialized = 0;
        config.bgl.index = 0;
        config.bgl.size = 0;
    } else if (config.bgl.initialized && trend_detect_gap(true)) {
        // reset if a gap is detected
        config.bgl.initialized = 0;
        config.bgl.index = 0;
        config.bgl.size = 0;
    }

    /*
     * trend settings
     */
    config.critical_color = persist_exists(SET_BGL_CRITICAL_COLOUR) ? GColorFromHEX(persist_read_int(SET_BGL_CRITICAL_COLOUR)) : COLOR_FALLBACK(GColorRed, GColorWhite);
    config.high_color = persist_exists(SET_BGL_HIGH_COLOUR) ? GColorFromHEX(persist_read_int(SET_BGL_HIGH_COLOUR)) : COLOR_FALLBACK(GColorOrange, GColorWhite);
    config.average_color = persist_exists(SET_BGL_AVERAGE_COLOUR) ? GColorFromHEX(persist_read_int(SET_BGL_AVERAGE_COLOUR)) : COLOR_FALLBACK(GColorYellow, GColorWhite);
    config.good_color = persist_exists(SET_BGL_GOOD_COLOUR) ? GColorFromHEX(persist_read_int(SET_BGL_GOOD_COLOUR)) : COLOR_FALLBACK(GColorGreen, GColorWhite);
    config.low_color = persist_exists(SET_BGL_LOW_COLOUR) ? GColorFromHEX(persist_read_int(SET_BGL_LOW_COLOUR)) : COLOR_FALLBACK(GColorBlue, GColorWhite);
    config.high_line_color = persist_exists(SET_HIGH_LINE_COLOUR) ? GColorFromHEX(persist_read_int(SET_HIGH_LINE_COLOUR)) : COLOR_FALLBACK(GColorRed, GColorWhite);
    config.low_line_color = persist_exists(SET_LOW_LINE_COLOUR) ? GColorFromHEX(persist_read_int(SET_LOW_LINE_COLOUR)) : COLOR_FALLBACK(GColorBlue, GColorWhite);

    /* Colors */
    config.bgl_low = persist_exists(SET_BGL_LOW) ? persist_read_int(SET_BGL_LOW) : 72;
    config.bgl_average = persist_exists(SET_BGL_AVERAGE) ? persist_read_int(SET_BGL_AVERAGE) : 144;
    config.bgl_high = persist_exists(SET_BGL_HIGH) ? persist_read_int(SET_BGL_HIGH) : 190;
    config.bgl_critical = persist_exists(SET_BGL_CRITICAL) ? persist_read_int(SET_BGL_CRITICAL) : 210;

    /* Styles */
    config.style = persist_exists(SET_TREND_STYLE) ? persist_read_int(SET_TREND_STYLE) : TREND_STYLE_DOTS;
    config.hl_line_style = persist_exists(SET_LINE_STYLE) ? persist_read_int(SET_LINE_STYLE) : TREND_LINE_STYLE_SOLID;

    /* Line widths */
    config.trend_width = persist_exists(SET_TREND_WIDTH) ? persist_read_int(SET_TREND_WIDTH) : 4;
    config.line_width = persist_exists(SET_LINE_WIDTH) ? persist_read_int(SET_LINE_WIDTH) : 4;

    /* Values for high/low lines */
    config.bgl_high_line = persist_exists(SET_HIGH_LINE_VALUE) ? persist_read_int(SET_HIGH_LINE_VALUE) : 180;
    config.bgl_low_line = persist_exists(SET_LOW_LINE_VALUE) ? persist_read_int(SET_LOW_LINE_VALUE) : 72;
    config.bgl_high_limit = persist_exists(SET_HIGH_LIMIT) ? persist_read_int(SET_HIGH_LIMIT) : 250;
    config.bgl_low_limit = persist_exists(SET_LOW_LIMIT) ? persist_read_int(SET_LOW_LIMIT) : 40;

    /* Hour lines */
    config.hour_line_color = COLOR_FALLBACK(GColorLightGray, GColorWhite);
    config.hour_line_width = persist_exists(SET_HOUR_WIDTH) ? persist_read_int(SET_HOUR_WIDTH) : 1;
    config.hour_line_style = persist_exists(SET_HOUR_STYLE) ? persist_read_int(SET_HOUR_STYLE) : TREND_LINE_STYLE_SOLID;
    config.hour_line_enabled = persist_exists(SET_HOUR_ENABLED) ? persist_read_int(SET_HOUR_ENABLED) : 0;

    /* other */
    config.auto_adjust_max = persist_exists(SET_AUTO_ADJUST_MAX) ? persist_read_int(SET_AUTO_ADJUST_MAX) : 0;

    DEBUG(TREND_LOG "Trend init: %d %d %d", config.bgl.initialized, config.bgl.index, config.bgl.size);

    TRACE(TREND_LOG "Setting callback");
    layer_set_update_proc((Layer *) config.layer, trend_layer_callback);
    layer_set_hidden(config.layer, false);
    trend_draw();
}

void trend_deinit(void) {

    if (config.layer != NULL) {
        layer_set_hidden(config.layer, true);
    }
    // store data for recovery
    config.bgl.stored_time = time(NULL);
    config.bgl.marker = TREND_MARKER;
    persist_write_data(STORED_TREND, &config.bgl, sizeof(config.bgl));
    // in case this isn't a program exit, invalidate
    config.layer = NULL;
    config.bgl.initialized = 0;
}


static inline void draw_bgl_point(trend_bgl_value value, int16_t x, GRect bounds, GContext *ctx) {
    /**
     * Since the trend image is just a graph, we do not need to know the 
     * actual type of data
     */

    if (value < config.bgl_low_limit || value > config.bgl_high_limit) return;

    GColor color = config.good_color;

    if (value > config.bgl_high) color = config.critical_color;
    else if (value > config.bgl_high) color = config.high_color;
    else if (value > config.bgl_average) color = config.average_color;
    else if (value < config.bgl_low) color = config.low_color;

    graphics_context_set_stroke_color(ctx, color);
    
    GPoint point = {x, BGL_TO_Y(value, config, bounds)};
    graphics_draw_circle(ctx, point, 0);

}

static inline void draw_bgl_line(trend_bgl_value value, trend_bgl_value value2, int16_t x1, int16_t x2, GRect bounds, GContext *ctx) {

    /**
     * Since the trend image is just a graph, we do not need to know the 
     * actual type of data
     */

    // ignore zero/extreme values, single high value will stay to allow line into the graph
    if (value < config.bgl_low_limit || value2 < config.bgl_low_limit) return;
    if (value2 > config.bgl_high_limit && value2 > config.bgl_high_limit) return;

    GColor color = config.good_color;

    if (value > config.bgl_high) color = config.high_color;
    else if (value > config.bgl_average) color = config.average_color;
    else if (value < config.bgl_low) color = config.low_color;

    color = COLOR_FALLBACK(color, GColorWhite); // b/w compatability

    graphics_context_set_stroke_color(ctx, color);
    
    GPoint point = {x1, BGL_TO_Y(value, config, bounds)};
    GPoint point2 = {x2, BGL_TO_Y(value2, config, bounds)};

    graphics_draw_line(ctx, point, point2);

}

/**
 * t is the fractional distance between x0 and x1
 */
static inline int16_t lerp(int32_t y0, int32_t y1, uint32_t t) {
    if (t == 0) return y0;
    if (t == 1 << 16) return y1;
    return ((y0 << 16) + (t * (y1 - y0))) >> 16;
}

// only allow dots on aplite to save memory
static bool draw_trend(Layer *layer, GContext *ctx) {

    graphics_context_set_stroke_width(ctx, config.trend_width); // constant

    GRect bounds = layer_get_bounds(layer);
    //set the trend height bounds to be less the line width to make sure we don't lose it when it borderst the top of the layer.
    bounds.size.h = bounds.size.h - config.line_width;
#ifdef PBL_PLATFORM_APLITE
    bool interp = true; // do not interp on lines 
#else
    bool interp = config.style == TREND_STYLE_DOTS ? (bounds.size.w > config.bgl.size) : false; // do not interp on lines 
#endif
    int32_t t = 0;
    int32_t interval = ((config.bgl.size - 1) << 16) / bounds.size.w;
    int index = 0;
    TRACE(TREND_LOG "Layer Width: %d array %d ", bounds.size.w, config.bgl.size);
    TRACE(TREND_LOG "Interp settings: [%d] :: %d", interp, interval);
    TRACE(TREND_LOG "Line width: %d", config.line_width);
#ifndef PBL_PLATFORM_APLITE
    if (config.style == TREND_STYLE_DOTS) {
        TRACE(TREND_LOG "Style dotted");
        // simplified
#endif
        for (int i = 0; i < bounds.size.w; i++) {
            if (interp) {
                // do not draw if zero, e.g. missing data
                if (config.bgl.values[(config.bgl.index + index + 1) % (config.bgl.size)] != 0 && config.bgl.values[(config.bgl.index + index) % (config.bgl.size)] != 0) {
                    int16_t y0 = lerp(
                            config.bgl.values[(config.bgl.index + index) % (config.bgl.size)], 
                            config.bgl.values[(config.bgl.index + index + 1) % (config.bgl.size)], 
                            t);
                    draw_bgl_point(y0, i, bounds, ctx);
                }
                t += interval;
                if (t >= (1 << 16)) index++;
                t %= 1 << 16;
            } else {
                // do not draw if zero, e.g. missing data
                if (config.bgl.values[(config.bgl.index + i) % (config.bgl.size)] != 0) {
                    draw_bgl_point(config.bgl.values[(config.bgl.index + i) % (config.bgl.size)], i, bounds, ctx); 
                }
            }
        }
#ifndef PBL_PLATFORM_APLITE
    } else if (config.style == TREND_STYLE_LINES) {
        TRACE(TREND_LOG "Style lines");
        if (interp) {
            for (int i = 0; i < bounds.size.w; i++) {
                // do not draw if zero, e.g. missing data
                if (config.bgl.values[(config.bgl.index + index + 1) % (config.bgl.size)] != 0 && config.bgl.values[(config.bgl.index + index) % (config.bgl.size)] != 0) {
                    int16_t y0 = lerp(
                            config.bgl.values[(config.bgl.index + index) % (config.bgl.size)], 
                            config.bgl.values[(config.bgl.index + index + 1) % (config.bgl.size)], 
                            t);
                    int16_t y1 = lerp(
                            config.bgl.values[(config.bgl.index + index) % (config.bgl.size)], 
                            config.bgl.values[(config.bgl.index + index + 1) % (config.bgl.size)], 
                            t += interval);
                    draw_bgl_line(y0, y1, i, i+1, bounds, ctx);
                }
                if (t >= (1 << 16)) {
                    index++;
                    t %= 1 << 16;
                }
            }
        } else {
            // currently forced path
            uint32_t t = (bounds.size.w << 16) / (config.bgl.size - 1); 
            for (uint32_t i = 0, j = 0; i < ((uint32_t) bounds.size.w << 16); i += t, j++) {
                // do not draw if zero, e.g. missing data
                if (config.bgl.values[(config.bgl.index + j + 1) % (config.bgl.size)] != 0 && config.bgl.values[(config.bgl.index + j) % (config.bgl.size)] != 0) {
                    draw_bgl_line(
                            config.bgl.values[(config.bgl.index + j) % (config.bgl.size)],
                            config.bgl.values[(config.bgl.index + j + 1) % (config.bgl.size)],
                            i >> 16, (i+t) >> 16, bounds, ctx); 
                }
            }
        }
    }
#endif
    return true;
}

static bool draw_trend_lines(Layer *layer, GContext *ctx) {

    // top is 0,0
    // excape if no line needs to be drawn
    GRect bounds = layer_get_bounds(layer);
    int16_t h = 0;
    int16_t l = 0;
    h = BGL_TO_Y(config.bgl_high_line, config, bounds); 
    l = BGL_TO_Y(config.bgl_low_line, config, bounds); 
    TRACE(TREND_LOG "Draw lines, high: %d, low %d", h, l);

#ifndef PBL_PLATFORM_APLITE
    const float hour_interval = (float) bounds.size.w / (float) config.bgl.hours + 1; // rounding happens at drawing
    // drawing
    int w = 0, s = 0;
#endif
    graphics_context_set_stroke_width(ctx, config.line_width);
#ifndef PBL_PLATFORM_APLITE
    switch (config.hl_line_style) {
        case TREND_LINE_STYLE_EDGES:
            if (config.bgl_high_line) {
                graphics_context_set_stroke_color(ctx, COLOR_FALLBACK(config.high_line_color, GColorWhite));
                graphics_draw_line(ctx, (GPoint) { 0, h }, (GPoint) { bounds.size.w / 5, h});
                graphics_draw_line(ctx, (GPoint) { bounds.size.w - (bounds.size.w / 5), h }, (GPoint) { bounds.size.w, h});

            }
            if (config.bgl_low_line) {
                graphics_context_set_stroke_color(ctx, COLOR_FALLBACK(config.low_line_color, GColorWhite));
                graphics_draw_line(ctx, (GPoint) { 0, l }, (GPoint) { bounds.size.w / 5, l});
                graphics_draw_line(ctx, (GPoint) { bounds.size.w - (bounds.size.w / 5), l }, (GPoint) { bounds.size.w, l});
            }
            break;
        default:
        case TREND_LINE_STYLE_SOLID:
#endif
            TRACE(TREND_LOG "Lines -> Solid");
            if (config.bgl_high_line) {
                graphics_context_set_stroke_color(ctx, COLOR_FALLBACK(config.high_line_color, GColorWhite));
                graphics_draw_line(ctx, (GPoint) { 0, h }, (GPoint) { bounds.size.w, h});
            }
            if (config.bgl_low_line) {
                graphics_context_set_stroke_color(ctx, COLOR_FALLBACK(config.low_line_color, GColorWhite));
                graphics_draw_line(ctx, (GPoint) { 0, l }, (GPoint) { bounds.size.w, l});
            }
#ifndef PBL_PLATFORM_APLITE
            break;
        case TREND_LINE_STYLE_DOTTED_SPARSE:
            TRACE(TREND_LOG "Lines -> Dotted with extra space");
            s = config.line_width;
            // fall through
        case TREND_LINE_STYLE_DOTTED:
            TRACE(TREND_LOG "Lines -> Dotted");
            s += 1 + config.line_width;
            if (config.bgl_high_line) {
                graphics_context_set_stroke_color(ctx, COLOR_FALLBACK(config.high_line_color, GColorWhite));
                graphics_context_set_fill_color(ctx, COLOR_FALLBACK(config.high_line_color, GColorWhite));
                for (int x = 0; x < bounds.size.w; x+=s) {
                    graphics_fill_rect(ctx, (GRect) 
                            { 
                                { x, h },
                                { config.line_width, config.line_width } 
                            }, 1, GCornerNone);
                }
            }
            if (config.bgl_low_line) {
                graphics_context_set_stroke_color(ctx, COLOR_FALLBACK(config.low_line_color, GColorWhite));
                graphics_context_set_fill_color(ctx, COLOR_FALLBACK(config.low_line_color, GColorWhite));
                for (int x = 0; x < bounds.size.w; x+=s) {
                    graphics_fill_rect(ctx, (GRect) 
                            { 
                                { x, l },
                                { config.line_width, config.line_width } 
                            }, 1, GCornerNone);
                }
            }
            break;
        case TREND_LINE_STYLE_DASHED_WIDE:
            TRACE(TREND_LOG "Lines -> Dashed - wide");
            s = config.line_width;
            // fall through
        case TREND_LINE_STYLE_DASHED:
            TRACE(TREND_LOG "Lines -> Dashed");
            s += 3 + config.line_width;
            w = config.line_width;
            if (config.bgl_high_line) {
                graphics_context_set_stroke_color(ctx, COLOR_FALLBACK(config.high_line_color, GColorWhite));
                for (int x = 0; x < bounds.size.w; x+=s+w) {
                    graphics_draw_line(ctx, (GPoint) { x, h }, (GPoint) { x+w, h});
                }
            }
            if (config.bgl_low_line) {
                graphics_context_set_stroke_color(ctx, COLOR_FALLBACK(config.low_line_color, GColorWhite));
                for (int x = 0; x < bounds.size.w; x+=s+w) {
                    graphics_draw_line(ctx, (GPoint) { x, l }, (GPoint) { x+w, l});
                }
            }
            break;
    }
    s = 0;
    w = 0;

    graphics_context_set_stroke_width(ctx, config.hour_line_width);
    graphics_context_set_stroke_color(ctx, COLOR_FALLBACK(config.hour_line_color, GColorWhite));
    graphics_context_set_fill_color(ctx, COLOR_FALLBACK(config.hour_line_color, GColorWhite));
    if (config.hour_line_enabled) {
        for (float i = hour_interval; (int) i < bounds.size.w; i += hour_interval) {
            // yes we use float here
            s = 0;
            switch (config.hour_line_style) {
                default:
                case TREND_LINE_STYLE_SOLID:
                    graphics_draw_line(ctx, (GPoint) { (int) i, 0 }, (GPoint) { (int) i, bounds.size.h});
                    break;
                case TREND_LINE_STYLE_DASHED:
                    s = config.hour_line_width;
                // fall through
                case TREND_LINE_STYLE_DASHED_WIDE:
                    s += 3 + config.hour_line_width;
                    w = (config.hour_line_width*3) >> 1;
                    for (int y = 0; y < bounds.size.h; y+=s+w) {
                        graphics_draw_line(ctx, (GPoint) { i, y }, (GPoint) { i, y+w});
                    }
                    break;
                case TREND_LINE_STYLE_DOTTED_SPARSE:
                    s = config.hour_line_width;;
                // fall through
                case TREND_LINE_STYLE_DOTTED:
                    s += 1 + config.hour_line_width;
                    for (int y = 0; y < bounds.size.h; y+=s) {
                        graphics_fill_rect(ctx, (GRect) 
                                { 
                                    { i - (config.hour_line_width >> 1), y },
                                    { config.hour_line_width, config.hour_line_width } 
                                }, 1, GCornerNone);
                    }
                    break;
                case TREND_LINE_STYLE_EDGES:
                    graphics_draw_line(ctx, (GPoint) { (int) i, 0 }, (GPoint) { (int) i, bounds.size.h / 5});
                    graphics_draw_line(ctx, (GPoint) { (int) i, bounds.size.h - (bounds.size.h / 5) }, (GPoint) { (int) i, bounds.size.h});
                    break;
            }
        }
    }
#endif
    return true;
}

void trend_layer_callback(Layer *layer, GContext *ctx) {

    TRACE("Drawing trend");
    // auto scale
    int16_t highest = 0, limit = config.bgl_high_limit;
    if (config.auto_adjust_max) {
        for (int i = 0; i < config.bgl.size; i++) {
            if (config.bgl.values[i] > highest) highest = config.bgl.values[i];
        }
        if (highest <= config.bgl_high_line) {
            config.bgl_high_limit = config.bgl_high_line + (config.bgl_high_line / 20); 
        } else {
            config.bgl_high_limit = highest; 
        }
    }

    TRACE(TREND_LOG "Drawing high/low lines");
    draw_trend_lines(layer, ctx);

    if (config.bgl.initialized) {
        TRACE(TREND_LOG "Drawing trend line");
        TRACE(TREND_LOG "Trend values:");
#if defined(DEBUG_LEVEL) && DEBUG_LEVEL == DEBUG_APP_TRACE
        WARNING(TREND_LOG "Dataset: %d index %d", config.bgl.size, config.bgl.index);
        int i = 0, y = config.bgl.size / 10;
        char line[100];
        for (; i < config.bgl.size;) {
            int s = 0, o = i;
            for (int j = 0; j < y && i < config.bgl.size; j++, i++) {
                s += snprintf(&line[s], sizeof(line) - s, "%d ", config.bgl.values[i]);
            }
            WARNING(TREND_LOG "[%3d-%3d]: %s", o, i, line);
        }
#endif
        draw_trend(layer, ctx);
    }
    config.redraw = 0; 

    if (config.auto_adjust_max) config.bgl_high_limit = limit;
}

void trend_draw(void) {

    DEBUG(TREND_LOG "Marking trend layer dirty");
    config.redraw = 1;
    if (config.layer != NULL) layer_mark_dirty(config.layer);
}


/*
 * Update functions
 */

void trend_set_series(comm_bgl_series *values) {
    // there is a race condition where the series can be 
    TRACE(TREND_LOG "Trend set series"); 
    if (!config.bgl.initialized) {
        DEBUG("Initializing");
        config.bgl.size = values->length > sizeof(config.bgl.values) /sizeof(trend_bgl_value) ? sizeof(config.bgl.values) / sizeof(trend_bgl_value) : values->length;
        config.bgl.index = 0;
        config.bgl.initialized = 1;
        memset(config.bgl.values, 0x00, sizeof(config.bgl.values));
        config.bgl_type = values->bgl_values[0].is_mmol ? BGL_TYPE_MMOL_L : BGL_TYPE_MG_DL;
        config.bgl.hours = (values->length * 5) / 60;
    }
    TRACE("Parsing data: %d", values->length);
    for (int i = 0; i < values->length && i < PBL_DISPLAY_WIDTH; i++) {
        TRACE("TREND DATA: %d %d", i, values->bgl_values[i].value);
        config.bgl.values[config.bgl.index % (config.bgl.size)] = values->bgl_values[i].value;
        config.bgl.index++;
        config.bgl.index = config.bgl.index % (config.bgl.size);
    }
    trend_draw();
}

void trend_set_value(comm_bgl_data *value) {

    TRACE(TREND_LOG "Trend set value");
    config.bgl.values[config.bgl.index % (config.bgl.size)] = value->bgl.value;
    config.bgl.index++;
    config.bgl.index = config.bgl.index % (config.bgl.size);
    trend_draw();

}

bool trend_receiver(Tuple *data) {

    bool rv = true;
    if (data->key < 300 || data->key > 400) return false; // out of scope
    
    DEBUG("Trend key: %d", data->key);
    switch (data->key) {
        case SET_BGL_CRITICAL_COLOUR:
            persist_write_int(SET_BGL_CRITICAL_COLOUR, data->value->int32);
            config.critical_color = GColorFromHEX(data->value->int32);
            break;
        case SET_BGL_HIGH_COLOUR:
            persist_write_int(SET_BGL_HIGH_COLOUR, data->value->int32);
            config.high_color = GColorFromHEX(data->value->int32);
            break;
        case SET_BGL_AVERAGE_COLOUR:
            persist_write_int(SET_BGL_AVERAGE_COLOUR, data->value->int32);
            config.average_color = GColorFromHEX(data->value->int32);
            break;
        case SET_BGL_GOOD_COLOUR:
            persist_write_int(SET_BGL_GOOD_COLOUR, data->value->int32);
            config.good_color = GColorFromHEX(data->value->int32);
            break;
        case SET_BGL_LOW_COLOUR:
            persist_write_int(SET_BGL_LOW_COLOUR, data->value->int32);
            config.low_color = GColorFromHEX(data->value->int32);
            break;
        case SET_LOW_LINE_COLOUR:
            persist_write_int(SET_LOW_LINE_COLOUR, data->value->int32);
            config.low_line_color = GColorFromHEX(data->value->int32);
            break;
        case SET_HIGH_LINE_COLOUR:
            persist_write_int(SET_HIGH_LINE_COLOUR, data->value->int32);
            config.high_line_color = GColorFromHEX(data->value->int32);
            break;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wzero-length-bounds"
        case SET_LINE_STYLE:
            persist_write_int(SET_LINE_STYLE, data->value->data[0] - 0x30);
            config.hl_line_style = data->value->data[0] - 0x30;
            break;
        case SET_TREND_STYLE:
            persist_write_int(SET_TREND_STYLE, data->value->data[0] - 0x30);
            config.style = data->value->data[0] - 0x30;
            break;
        case SET_HOUR_STYLE:
            persist_write_int(SET_HOUR_STYLE, data->value->data[0] - 0x30);
            config.hour_line_style = data->value->data[0] - 0x30;
            break;
#pragma GCC diagnostic pop
        case SET_LINE_WIDTH:
            persist_write_int(SET_LINE_WIDTH, data->value->int32);
            config.line_width = data->value->int32;
            break;
        case SET_TREND_WIDTH:
            persist_write_int(SET_TREND_WIDTH, data->value->int32);
            config.trend_width = data->value->int32;
            break;
        case SET_BGL_LOW:
            persist_write_int(SET_BGL_LOW, data->value->int32);
            config.bgl_low = data->value->int32;
            break;
        case SET_BGL_AVERAGE:
            persist_write_int(SET_BGL_AVERAGE, data->value->int32);
            config.bgl_average = data->value->int32;
            break;
        case SET_BGL_HIGH:
            persist_write_int(SET_BGL_HIGH, data->value->int32);
            config.bgl_high = data->value->int32;
            break;
        case SET_BGL_CRITICAL:
            persist_write_int(SET_BGL_CRITICAL, data->value->int32);
            config.bgl_critical = data->value->int32;
            break;
        case SET_HOUR_ENABLED:
            persist_write_int(SET_HOUR_ENABLED, data->value->int8);
            config.hour_line_enabled = data->value->int8;
            break;
        case SET_HOUR_WIDTH:
            persist_write_int(SET_HOUR_WIDTH, data->value->int8);
            config.hour_line_width = data->value->int8;
            break;
        case SET_AUTO_ADJUST_MAX:
            persist_write_int(SET_AUTO_ADJUST_MAX, data->value->int8);
            config.auto_adjust_max = data->value->int8;
            break;
        default:
            DEBUG("Not a trend key: %d", data->key);
            rv = false;
            break;
    }
    if (rv) trend_draw();
    return rv;
}


void trend_set_high_line(comm_high_limit value) {

    DEBUG("High line limit: %hd %hd", value.high_line, value.high_limit);
    config.bgl_high_line = value.high_line;
    config.bgl_high_limit = value.high_limit;
    persist_write_int(SET_HIGH_LINE_VALUE, config.bgl_high_line);
    persist_write_int(SET_HIGH_LIMIT, config.bgl_high_limit);
    trend_draw();
}

void trend_set_low_line(comm_low_limit value) {

    DEBUG("Low line limit: %hd %hd", value.low_line, value.low_limit);
    config.bgl_low_line = value.low_line;
    config.bgl_low_limit = value.low_limit;
    persist_write_int(SET_LOW_LINE_VALUE, config.bgl_low_line);
    persist_write_int(SET_LOW_LIMIT, config.bgl_low_limit);
    trend_draw();
}

int trend_isinitialized(void) { return config.bgl.initialized; }
int16_t trend_last_value(void) {  return config.bgl.values[config.bgl.index]; }
void trend_reset(void) { config.bgl.initialized = 0; }

void trend_set_hidden(bool value) {
    if (config.layer != NULL) layer_set_hidden(config.layer, value);
}

// should be improved
bool trend_detect_gap(bool all) {
    if (!trend_isinitialized() || config.bgl.size == 0) {
        ERROR("Failed: %d %d", config.bgl.size, config.bgl.index);
        return false;
    }
    // check for gaps
    DEBUG("Detecting gap");
    bool gap = false;
    int limit = all ? config.bgl.size : 10;
    int start = all ? 0 : (config.bgl.index % config.bgl.size) - 10;
    if (start < 0) start = 0;
    for (int i = 0; i < limit; i++) {
        if (config.bgl.values[((int) start + i) % config.bgl.size] == 0) {
            gap = true;
            INFO("Gap found: %d %d", i, ((int) config.bgl.index - i) % config.bgl.size);
            break; // missing value detected
        }
    }
    return gap;
}

