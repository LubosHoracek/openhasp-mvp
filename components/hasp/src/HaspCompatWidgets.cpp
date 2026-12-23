#include "HaspCompatWidgets.hpp"
#include "Hasp.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "esp_log.h"

static const char *TAG = "WIDGET";

namespace {

/* ---- helpers ---- */

struct Holder
{
    std::vector<std::string> strs;
    std::vector<const char *> ptrs;
    std::vector<lv_point_precise_t> pts;
    std::vector<lv_calendar_date_t> dates;
    lv_draw_buf_t *canvas = nullptr;
};

void holder_free_cb(lv_event_t *e)
{
    Holder *h = (Holder *)lv_event_get_user_data(e);
    if (h->canvas)
        lv_draw_buf_destroy(h->canvas);
    delete h;
}

// Memory that LVGL keeps pointing to (maps, point arrays...) lives as long as the object
Holder *new_holder(lv_obj_t *obj)
{
    Holder *h = new Holder;
    lv_obj_add_event_cb(obj, holder_free_cb, LV_EVENT_DELETE, h);
    return h;
}

bool streq(const char *a, const char *b)
{
    return a && b && strcmp(a, b) == 0;
}

const char *jstr(JsonObjectConst j, const char *key)
{
    return j[key].is<const char *>() ? j[key].as<const char *>() : nullptr;
}

lv_color_t jcolor(Hasp &hasp, JsonVariantConst v, lv_color_t def)
{
    lv_color_t c = def;
    hasp.colors.fromJson(v, c);
    return c;
}

// ["a","b"] or "a\nb" -> strings (icons converted)
std::vector<std::string> str_list(JsonVariantConst v)
{
    std::vector<std::string> out;
    if (v.is<JsonArrayConst>()) {
        for (JsonVariantConst item : v.as<JsonArrayConst>())
            out.push_back(compat_convert_icons(item.as<const char *>() ? item.as<const char *>() : ""));
    } else if (v.is<const char *>()) {
        std::string s = compat_convert_icons(v.as<const char *>());
        size_t pos = 0;
        while (true) {
            size_t nl = s.find('\n', pos);
            out.push_back(s.substr(pos, nl == std::string::npos ? nl : nl - pos));
            if (nl == std::string::npos)
                break;
            pos = nl + 1;
        }
    }
    return out;
}

std::string join_lines(const std::vector<std::string> &v)
{
    std::string s;
    for (size_t i = 0; i < v.size(); i++) {
        if (i)
            s += '\n';
        s += v[i];
    }
    return s;
}

// A few LVGL built-in symbols selectable by name (icons for list/win/msgbox/imagebutton-less cases)
const char *symbol(const char *name)
{
    struct S { const char *n; const char *s; };
    static const S map[] = {
        {"audio", LV_SYMBOL_AUDIO}, {"video", LV_SYMBOL_VIDEO}, {"list", LV_SYMBOL_LIST}, {"ok", LV_SYMBOL_OK},
        {"close", LV_SYMBOL_CLOSE}, {"power", LV_SYMBOL_POWER}, {"settings", LV_SYMBOL_SETTINGS},
        {"home", LV_SYMBOL_HOME}, {"download", LV_SYMBOL_DOWNLOAD}, {"drive", LV_SYMBOL_DRIVE},
        {"refresh", LV_SYMBOL_REFRESH}, {"mute", LV_SYMBOL_MUTE}, {"volume", LV_SYMBOL_VOLUME_MAX},
        {"image", LV_SYMBOL_IMAGE}, {"edit", LV_SYMBOL_EDIT}, {"prev", LV_SYMBOL_PREV}, {"next", LV_SYMBOL_NEXT},
        {"play", LV_SYMBOL_PLAY}, {"pause", LV_SYMBOL_PAUSE}, {"stop", LV_SYMBOL_STOP}, {"left", LV_SYMBOL_LEFT},
        {"right", LV_SYMBOL_RIGHT}, {"plus", LV_SYMBOL_PLUS}, {"minus", LV_SYMBOL_MINUS}, {"eye", LV_SYMBOL_EYE_OPEN},
        {"warning", LV_SYMBOL_WARNING}, {"bell", LV_SYMBOL_BELL}, {"file", LV_SYMBOL_FILE}, {"dir", LV_SYMBOL_DIRECTORY},
        {"wifi", LV_SYMBOL_WIFI}, {"battery", LV_SYMBOL_BATTERY_FULL}, {"bluetooth", LV_SYMBOL_BLUETOOTH},
        {"call", LV_SYMBOL_CALL}, {"trash", LV_SYMBOL_TRASH}, {"save", LV_SYMBOL_SAVE}, {"copy", LV_SYMBOL_COPY},
        {"cut", LV_SYMBOL_CUT}, {"gps", LV_SYMBOL_GPS}, {"charge", LV_SYMBOL_CHARGE}, {"up", LV_SYMBOL_UP},
        {"down", LV_SYMBOL_DOWN}, {"keyboard", LV_SYMBOL_KEYBOARD}, {"usb", LV_SYMBOL_USB}, {"shuffle", LV_SYMBOL_SHUFFLE},
    };
    if (!name)
        return nullptr;
    for (const auto &m : map)
        if (strcmp(name, m.n) == 0)
            return m.s;
    return nullptr;
}

lv_dir_t parse_dir(const char *s, lv_dir_t def)
{
    if (streq(s, "up") || streq(s, "top")) return LV_DIR_TOP;
    if (streq(s, "down") || streq(s, "bottom")) return LV_DIR_BOTTOM;
    if (streq(s, "left")) return LV_DIR_LEFT;
    if (streq(s, "right")) return LV_DIR_RIGHT;
    return def;
}

lv_obj_t *find_ref(lv_obj_t *page, int page_id, JsonVariantConst id)
{
    if (id.isNull() || !page)
        return nullptr;
    char name[24];
    snprintf(name, sizeof(name), "p%db%d", page_id, id.as<int>());
    return lv_obj_find_by_name(page, name);
}

/* ---- per widget setup ---- */

void setup_label(Hasp &, lv_obj_t *obj, JsonObjectConst j)
{
    const char *m = jstr(j, "mode");
    if (m) {
        if (streq(m, "scroll")) lv_label_set_long_mode(obj, LV_LABEL_LONG_MODE_SCROLL);
        else if (streq(m, "circular") || streq(m, "loop")) lv_label_set_long_mode(obj, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
        else if (streq(m, "dot")) lv_label_set_long_mode(obj, LV_LABEL_LONG_MODE_DOTS);
        else if (streq(m, "wrap")) lv_label_set_long_mode(obj, LV_LABEL_LONG_MODE_WRAP);
        else if (streq(m, "clip") || streq(m, "crop")) lv_label_set_long_mode(obj, LV_LABEL_LONG_MODE_CLIP);
    }
    if (!j["recolor"].isNull())
        lv_label_set_recolor(obj, j["recolor"].as<bool>());
}

void setup_range_widgets(Hasp &hasp, const char *cls, lv_obj_t *obj, JsonObjectConst j)
{
    const char *m = jstr(j, "mode");
    if (streq(cls, "slider")) {
        if (streq(m, "range")) lv_slider_set_mode(obj, LV_SLIDER_MODE_RANGE);
        else if (streq(m, "symmetrical")) lv_slider_set_mode(obj, LV_SLIDER_MODE_SYMMETRICAL);
        if (!j["start"].isNull()) lv_slider_set_start_value(obj, j["start"].as<int>(), LV_ANIM_OFF);
    } else if (streq(cls, "bar")) {
        if (streq(m, "range")) lv_bar_set_mode(obj, LV_BAR_MODE_RANGE);
        else if (streq(m, "symmetrical")) lv_bar_set_mode(obj, LV_BAR_MODE_SYMMETRICAL);
        if (!j["start"].isNull()) lv_bar_set_start_value(obj, j["start"].as<int>(), LV_ANIM_OFF);
        if (!j["vertical"].isNull()) { /* orientation follows w/h in LVGL */ }
    } else if (streq(cls, "arc")) {
        if (streq(m, "symmetrical")) lv_arc_set_mode(obj, LV_ARC_MODE_SYMMETRICAL);
        else if (streq(m, "reverse")) lv_arc_set_mode(obj, LV_ARC_MODE_REVERSE);
        if (!j["rotation"].isNull()) lv_arc_set_rotation(obj, j["rotation"].as<int>());
        if (!j["bg_start"].isNull() || !j["bg_end"].isNull())
            lv_arc_set_bg_angles(obj, j["bg_start"] | 135, j["bg_end"] | 45);
        if (!j["start_angle"].isNull() && !j["end_angle"].isNull())
            lv_arc_set_angles(obj, j["start_angle"].as<int>(), j["end_angle"].as<int>());
        if (!j["change_rate"].isNull()) lv_arc_set_change_rate(obj, j["change_rate"].as<int>());
    }
    (void)hasp;
}

void setup_arclabel(Hasp &, lv_obj_t *obj, JsonObjectConst j)
{
    if (!j["radius"].isNull()) lv_arclabel_set_radius(obj, j["radius"].as<int>());
    if (!j["angle_start"].isNull()) lv_arclabel_set_angle_start(obj, j["angle_start"].as<int>());
    if (!j["angle_size"].isNull()) lv_arclabel_set_angle_size(obj, j["angle_size"].as<int>());
    if (streq(jstr(j, "dir"), "ccw")) lv_arclabel_set_dir(obj, LV_ARCLABEL_DIR_COUNTER_CLOCKWISE);
    if (!j["recolor"].isNull()) lv_arclabel_set_recolor(obj, j["recolor"].as<bool>());
}

void setup_roller(Hasp &, lv_obj_t *obj, JsonObjectConst j, bool created)
{
    if (!j["options"].isNull()) {
        const std::string opts = join_lines(str_list(j["options"]));
        lv_roller_set_options(obj, opts.c_str(), j["infinite"].as<bool>() ? LV_ROLLER_MODE_INFINITE : LV_ROLLER_MODE_NORMAL);
    }
    if (!j["rows"].isNull()) lv_roller_set_visible_row_count(obj, j["rows"].as<int>());
    if (!j["selected"].isNull()) lv_roller_set_selected(obj, j["selected"].as<int>(), LV_ANIM_OFF);
    (void)created;
}

void setup_dropdown(Hasp &, lv_obj_t *obj, JsonObjectConst j)
{
    if (!j["options"].isNull()) {
        const std::string opts = join_lines(str_list(j["options"]));
        lv_dropdown_set_options(obj, opts.c_str());
    }
    if (!j["selected"].isNull()) lv_dropdown_set_selected(obj, j["selected"].as<int>());
    if (jstr(j, "dir")) lv_dropdown_set_dir(obj, parse_dir(jstr(j, "dir"), LV_DIR_BOTTOM));
    if (const char *sym = symbol(jstr(j, "symbol"))) lv_dropdown_set_symbol(obj, sym);
}

void setup_textarea(Hasp &, lv_obj_t *obj, JsonObjectConst j)
{
    if (jstr(j, "placeholder")) lv_textarea_set_placeholder_text(obj, compat_convert_icons(jstr(j, "placeholder")).c_str());
    if (!j["one_line"].isNull()) lv_textarea_set_one_line(obj, j["one_line"].as<bool>());
    if (!j["password"].isNull()) lv_textarea_set_password_mode(obj, j["password"].as<bool>());
    if (!j["max_length"].isNull()) lv_textarea_set_max_length(obj, j["max_length"].as<int>());
    if (jstr(j, "accepted")) lv_textarea_set_accepted_chars(obj, jstr(j, "accepted"));
}

void setup_spinner(Hasp &, lv_obj_t *obj, JsonObjectConst j)
{
    if (!j["duration"].isNull() && !j["arc"].isNull())
        lv_spinner_set_anim_params(obj, j["duration"].as<int>(), j["arc"].as<int>());
    else if (!j["duration"].isNull())
        lv_spinner_set_anim_duration(obj, j["duration"].as<int>());
    else if (!j["arc"].isNull())
        lv_spinner_set_arc_sweep(obj, j["arc"].as<int>());
}

void setup_spinbox(Hasp &, lv_obj_t *obj, JsonObjectConst j)
{
    if (!j["digits"].isNull())
        lv_spinbox_set_digit_format(obj, j["digits"].as<int>(), j["decimals"].isNull() ? 0 : j["digits"].as<int>() - j["decimals"].as<int>());
    if (!j["step"].isNull()) lv_spinbox_set_step(obj, j["step"].as<int>());
    if (!j["min"].isNull() || !j["max"].isNull()) lv_spinbox_set_range(obj, j["min"] | 0, j["max"] | 100);
    if (!j["rollover"].isNull()) lv_spinbox_set_rollover(obj, j["rollover"].as<bool>());
    if (!j["val"].isNull()) lv_spinbox_set_value(obj, j["val"].as<int>());
}

void setup_led(Hasp &hasp, lv_obj_t *obj, JsonObjectConst j)
{
    if (!j["color"].isNull()) lv_led_set_color(obj, jcolor(hasp, j["color"], lv_color_hex(0xFF0000)));
    if (!j["brightness"].isNull()) lv_led_set_brightness(obj, j["brightness"].as<int>());
    if (!j["val"].isNull()) {
        if (j["val"].as<int>()) lv_led_on(obj);
        else lv_led_off(obj);
    }
}

void setup_line(Hasp &, lv_obj_t *obj, JsonObjectConst j)
{
    if (j["points"].is<JsonArrayConst>()) {
        Holder *h = new_holder(obj);
        for (JsonVariantConst p : j["points"].as<JsonArrayConst>())
            h->pts.push_back({ (lv_value_precise_t)p[0].as<int>(), (lv_value_precise_t)p[1].as<int>() });
        lv_line_set_points(obj, h->pts.data(), h->pts.size());
    }
    if (!j["y_invert"].isNull()) lv_line_set_y_invert(obj, j["y_invert"].as<bool>());
}

void setup_image(Hasp &hasp, lv_obj_t *obj, JsonObjectConst j)
{
    if (!j["angle"].isNull()) lv_image_set_rotation(obj, j["angle"].as<int>() * 10);
    if (!j["zoom"].isNull()) lv_image_set_scale(obj, j["zoom"].as<int>());
    if (!j["image_recolor"].isNull()) {
        lv_obj_set_style_image_recolor(obj, jcolor(hasp, j["image_recolor"], lv_color_white()), 0);
        lv_obj_set_style_image_recolor_opa(obj, j["image_recolor_opa"] | 255, 0);
    }
    if (jstr(j, "src")) {
        const char *src = jstr(j, "src");
        if (const char *sym = symbol(src + (strncmp(src, "sym:", 4) == 0 ? 4 : 0)); sym && strncmp(src, "sym:", 4) == 0)
            lv_image_set_src(obj, sym);
        else
            lv_image_set_src(obj, src);
    }
}

void setup_imagebutton(Hasp &, lv_obj_t *obj, JsonObjectConst j, bool created)
{
    (void)created;
    const struct { const char *key; lv_imagebutton_state_t st; } m[] = {
        { "src", LV_IMAGEBUTTON_STATE_RELEASED }, { "src_released", LV_IMAGEBUTTON_STATE_RELEASED },
        { "src_pressed", LV_IMAGEBUTTON_STATE_PRESSED }, { "src_disabled", LV_IMAGEBUTTON_STATE_DISABLED },
        { "src_checked", LV_IMAGEBUTTON_STATE_CHECKED_RELEASED },
        { "src_checked_pressed", LV_IMAGEBUTTON_STATE_CHECKED_PRESSED },
    };
    for (const auto &e : m) {
        if (const char *s = jstr(j, e.key)) {
            Holder *h = new_holder(obj);  // imagebutton keeps the pointer of the src string
            h->strs.push_back(s);
            lv_imagebutton_set_src_mid(obj, e.st, h->strs[0].c_str());
        }
    }
}

void setup_animimg(Hasp &, lv_obj_t *obj, JsonObjectConst j)
{
    if (j["frames"].is<JsonArrayConst>()) {
        Holder *h = new_holder(obj);
        for (JsonVariantConst f : j["frames"].as<JsonArrayConst>())
            h->strs.push_back(f.as<const char *>() ? f.as<const char *>() : "");
        for (auto &s : h->strs)
            h->ptrs.push_back(s.c_str());
        lv_animimg_set_src(obj, (const void **)h->ptrs.data(), h->ptrs.size());
    }
    lv_animimg_set_duration(obj, j["duration"] | 1000);
    lv_animimg_set_repeat_count(obj, j["repeat"] | LV_ANIM_REPEAT_INFINITE);
    lv_animimg_start(obj);
}

void canvas_line(lv_obj_t *c, int x0, int y0, int x1, int y1, lv_color_t col)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    while (true) {
        lv_canvas_set_px(c, x0, y0, col, LV_OPA_COVER);
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void setup_canvas(Hasp &hasp, lv_obj_t *obj, JsonObjectConst j, bool created)
{
    const int w = j["w"] | 100, h = j["h"] | 100;
    if (created) {
        Holder *hd = new_holder(obj);
        hd->canvas = lv_draw_buf_create(w, h, LV_COLOR_FORMAT_RGB565, 0);
        if (!hd->canvas) {
            ESP_LOGE(TAG, "canvas buffer %dx%d failed", w, h);
            return;
        }
        lv_canvas_set_draw_buf(obj, hd->canvas);
        lv_canvas_fill_bg(obj, lv_color_black(), LV_OPA_COVER);
    }
    if (!j["fill"].isNull()) lv_canvas_fill_bg(obj, jcolor(hasp, j["fill"], lv_color_black()), LV_OPA_COVER);

    // rects: [[x,y,w,h,"#color"]], circles: [[cx,cy,r,"#color"]], lines: [[x0,y0,x1,y1,"#color"]]
    if (j["rects"].is<JsonArrayConst>())
        for (JsonVariantConst r : j["rects"].as<JsonArrayConst>()) {
            const lv_color_t c = jcolor(hasp, r[4], lv_color_white());
            for (int y = r[1].as<int>(); y < r[1].as<int>() + r[3].as<int>(); y++)
                for (int x = r[0].as<int>(); x < r[0].as<int>() + r[2].as<int>(); x++)
                    lv_canvas_set_px(obj, x, y, c, LV_OPA_COVER);
        }
    if (j["circles"].is<JsonArrayConst>())
        for (JsonVariantConst r : j["circles"].as<JsonArrayConst>()) {
            const lv_color_t c = jcolor(hasp, r[3], lv_color_white());
            const int cx = r[0].as<int>(), cy = r[1].as<int>(), rad = r[2].as<int>();
            for (int y = -rad; y <= rad; y++)
                for (int x = -rad; x <= rad; x++)
                    if (x * x + y * y <= rad * rad)
                        lv_canvas_set_px(obj, cx + x, cy + y, c, LV_OPA_COVER);
        }
    if (j["lines"].is<JsonArrayConst>())
        for (JsonVariantConst r : j["lines"].as<JsonArrayConst>())
            canvas_line(obj, r[0].as<int>(), r[1].as<int>(), r[2].as<int>(), r[3].as<int>(),
                jcolor(hasp, r[4], lv_color_white()));
}

void setup_chart(Hasp &hasp, lv_obj_t *obj, JsonObjectConst j, bool created)
{
    const char *t = jstr(j, "chart_type");
    if (t) {
        if (streq(t, "line")) lv_chart_set_type(obj, LV_CHART_TYPE_LINE);
        else if (streq(t, "curve")) lv_chart_set_type(obj, LV_CHART_TYPE_CURVE);
        else if (streq(t, "bar")) lv_chart_set_type(obj, LV_CHART_TYPE_BAR);
        else if (streq(t, "stacked")) lv_chart_set_type(obj, LV_CHART_TYPE_STACKED);
        else if (streq(t, "scatter")) lv_chart_set_type(obj, LV_CHART_TYPE_SCATTER);
    }
    if (!j["points"].isNull()) lv_chart_set_point_count(obj, j["points"].as<int>());
    if (!j["min"].isNull() || !j["max"].isNull())
        lv_chart_set_axis_range(obj, LV_CHART_AXIS_PRIMARY_Y, j["min"] | 0, j["max"] | 100);
    if (!j["hdiv"].isNull() || !j["vdiv"].isNull())
        lv_chart_set_div_line_count(obj, j["hdiv"] | 3, j["vdiv"] | 5);
    if (streq(jstr(j, "update"), "circular")) lv_chart_set_update_mode(obj, LV_CHART_UPDATE_MODE_CIRCULAR);

    if (created && j["series"].is<JsonArrayConst>()) {
        for (JsonVariantConst s : j["series"].as<JsonArrayConst>()) {
            lv_chart_series_t *ser = lv_chart_add_series(obj, jcolor(hasp, s["color"], lv_palette_main(LV_PALETTE_BLUE)),
                LV_CHART_AXIS_PRIMARY_Y);
            if (!ser)
                continue;
            if (s["values"].is<JsonArrayConst>()) {
                const bool scatter = streq(t, "scatter");
                uint32_t i = 0;
                for (JsonVariantConst v : s["values"].as<JsonArrayConst>()) {
                    if (scatter && v.is<JsonArrayConst>())
                        lv_chart_set_next_value2(obj, ser, v[0].as<int>(), v[1].as<int>());
                    else
                        lv_chart_set_series_value_by_id(obj, ser, i, v.as<int>());
                    i++;
                }
            }
        }
        lv_chart_refresh(obj);
    }
}

void setup_scale(Hasp &hasp, lv_obj_t *obj, JsonObjectConst j, bool created)
{
    const char *m = jstr(j, "mode");
    if (m) {
        if (streq(m, "horizontal_top") || streq(m, "horizontal")) lv_scale_set_mode(obj, LV_SCALE_MODE_HORIZONTAL_TOP);
        else if (streq(m, "horizontal_bottom")) lv_scale_set_mode(obj, LV_SCALE_MODE_HORIZONTAL_BOTTOM);
        else if (streq(m, "vertical_left") || streq(m, "vertical")) lv_scale_set_mode(obj, LV_SCALE_MODE_VERTICAL_LEFT);
        else if (streq(m, "vertical_right")) lv_scale_set_mode(obj, LV_SCALE_MODE_VERTICAL_RIGHT);
        else if (streq(m, "round_inner")) lv_scale_set_mode(obj, LV_SCALE_MODE_ROUND_INNER);
        else if (streq(m, "round_outer") || streq(m, "round")) lv_scale_set_mode(obj, LV_SCALE_MODE_ROUND_OUTER);
    }
    if (!j["min"].isNull() || !j["max"].isNull()) lv_scale_set_range(obj, j["min"] | 0, j["max"] | 100);
    if (!j["ticks"].isNull()) lv_scale_set_total_tick_count(obj, j["ticks"].as<int>());
    if (!j["major"].isNull()) lv_scale_set_major_tick_every(obj, j["major"].as<int>());
    if (!j["labels"].isNull()) lv_scale_set_label_show(obj, j["labels"].as<bool>());
    if (!j["angle_range"].isNull()) lv_scale_set_angle_range(obj, j["angle_range"].as<int>());
    if (!j["rotation"].isNull()) lv_scale_set_rotation(obj, j["rotation"].as<int>());

    if (created && j["needle"].is<JsonObjectConst>()) {
        JsonObjectConst n = j["needle"];
        lv_obj_t *line = lv_line_create(obj);
        lv_obj_set_style_line_width(line, n["width"] | 4, 0);
        lv_obj_set_style_line_color(line, jcolor(hasp, n["color"], lv_palette_main(LV_PALETTE_RED)), 0);
        lv_obj_set_style_line_rounded(line, true, 0);
        lv_scale_set_line_needle_value(obj, line, n["length"] | 60, n["value"] | 0);
    }
}

void setup_calendar(Hasp &, lv_obj_t *obj, JsonObjectConst j, bool created)
{
    if (j["today"].is<JsonArrayConst>())
        lv_calendar_set_today_date(obj, j["today"][0].as<int>(), j["today"][1].as<int>(), j["today"][2].as<int>());
    if (j["shown"].is<JsonArrayConst>())
        lv_calendar_set_month_shown(obj, j["shown"][0].as<int>(), j["shown"][1].as<int>());
    if (j["highlight"].is<JsonArrayConst>()) {
        Holder *h = new_holder(obj);
        for (JsonVariantConst d : j["highlight"].as<JsonArrayConst>())
            h->dates.push_back({ (uint16_t)d[0].as<int>(), (uint8_t)d[1].as<int>(), (uint8_t)d[2].as<int>() });
        lv_calendar_set_highlighted_dates(obj, h->dates.data(), h->dates.size());
    }
    if (created) {
        const char *hd = jstr(j, "header");
        if (streq(hd, "dropdown")) lv_calendar_add_header_dropdown(obj);
        else if (streq(hd, "arrow")) lv_calendar_add_header_arrow(obj);
    }
}

void setup_keyboard(Hasp &, lv_obj_t *obj, JsonObjectConst j, lv_obj_t *page, int page_id)
{
    const char *m = jstr(j, "mode");
    if (m) {
        if (streq(m, "lower")) lv_keyboard_set_mode(obj, LV_KEYBOARD_MODE_TEXT_LOWER);
        else if (streq(m, "upper")) lv_keyboard_set_mode(obj, LV_KEYBOARD_MODE_TEXT_UPPER);
        else if (streq(m, "special")) lv_keyboard_set_mode(obj, LV_KEYBOARD_MODE_SPECIAL);
        else if (streq(m, "number")) lv_keyboard_set_mode(obj, LV_KEYBOARD_MODE_NUMBER);
    }
    if (!j["textarea"].isNull())
        if (lv_obj_t *ta = find_ref(page, page_id, j["textarea"]))
            lv_keyboard_set_textarea(obj, ta);
}

void list_add_item(lv_obj_t *list, JsonVariantConst item)
{
    if (item.is<const char *>()) {
        lv_list_add_button(list, nullptr, compat_convert_icons(item.as<const char *>()).c_str());
    } else if (item.is<JsonObjectConst>()) {
        JsonObjectConst o = item.as<JsonObjectConst>();
        if (o["header"].is<const char *>()) {
            lv_list_add_text(list, compat_convert_icons(o["header"].as<const char *>()).c_str());
            return;
        }
        const char *icon = symbol(jstr(o, "icon"));
        lv_list_add_button(list, icon, compat_convert_icons(jstr(o, "text") ? jstr(o, "text") : "").c_str());
    }
}

void setup_list(Hasp &, lv_obj_t *obj, JsonObjectConst j, bool created)
{
    if (created && j["items"].is<JsonArrayConst>())
        for (JsonVariantConst item : j["items"].as<JsonArrayConst>())
            list_add_item(obj, item);
}

void setup_menu(Hasp &, lv_obj_t *obj, JsonObjectConst j, bool created)
{
    if (!created || !j["pages"].is<JsonArrayConst>())
        return;
    std::vector<lv_obj_t *> pages;
    JsonArrayConst pj = j["pages"].as<JsonArrayConst>();
    for (JsonVariantConst p : pj)
        pages.push_back(lv_menu_page_create(obj, compat_convert_icons(p["title"] | "").c_str()));

    size_t idx = 0;
    for (JsonVariantConst p : pj) {
        lv_obj_t *page = pages[idx++];
        if (!p["items"].is<JsonArrayConst>())
            continue;
        lv_obj_t *section = lv_menu_section_create(page);
        for (JsonVariantConst it : p["items"].as<JsonArrayConst>()) {
            lv_obj_t *cont = lv_menu_cont_create(section);
            lv_obj_t *lbl = lv_label_create(cont);
            const char *text = it.is<const char *>() ? it.as<const char *>() : (it["text"] | "");
            lv_label_set_text(lbl, compat_convert_icons(text).c_str());
            if (it.is<JsonObjectConst>() && !it["link"].isNull()) {
                const size_t l = it["link"].as<size_t>();
                if (l < pages.size())
                    lv_menu_set_load_page_event(obj, cont, pages[l]);
            }
        }
    }
    if (!pages.empty())
        lv_menu_set_page(obj, pages[0]);
}

void setup_msgbox(Hasp &, lv_obj_t *obj, JsonObjectConst j, bool created)
{
    if (!created)
        return;
    if (jstr(j, "title")) lv_msgbox_add_title(obj, compat_convert_icons(jstr(j, "title")).c_str());
    if (jstr(j, "text")) lv_msgbox_add_text(obj, compat_convert_icons(jstr(j, "text")).c_str());
    if (j["buttons"].is<JsonArrayConst>())
        for (JsonVariantConst b : j["buttons"].as<JsonArrayConst>())
            lv_msgbox_add_footer_button(obj, compat_convert_icons(b.as<const char *>() ? b.as<const char *>() : "").c_str());
    if (j["close"].as<bool>()) lv_msgbox_add_close_button(obj);
}

void setup_spangroup(Hasp &hasp, lv_obj_t *obj, JsonObjectConst j, bool created)
{
    const char *m = jstr(j, "mode");
    if (streq(m, "break")) lv_spangroup_set_mode(obj, LV_SPAN_MODE_BREAK);
    else if (streq(m, "expand")) lv_spangroup_set_mode(obj, LV_SPAN_MODE_EXPAND);
    else if (streq(m, "fixed")) lv_spangroup_set_mode(obj, LV_SPAN_MODE_FIXED);
    if (!j["indent"].isNull()) lv_spangroup_set_indent(obj, j["indent"].as<int>());
    if (!j["max_lines"].isNull()) lv_spangroup_set_max_lines(obj, j["max_lines"].as<int>());
    if (streq(jstr(j, "overflow"), "ellipsis")) lv_spangroup_set_overflow(obj, LV_SPAN_OVERFLOW_ELLIPSIS);

    if (created && j["spans"].is<JsonArrayConst>()) {
        for (JsonVariantConst s : j["spans"].as<JsonArrayConst>()) {
            lv_span_t *span = lv_spangroup_add_span(obj);
            if (!span)
                continue;
            lv_span_set_text(span, compat_convert_icons(s["text"] | "").c_str());
            lv_style_t *st = lv_span_get_style(span);
            if (!s["color"].isNull()) lv_style_set_text_color(st, jcolor(hasp, s["color"], lv_color_white()));
            if (!s["font"].isNull())
                if (const lv_font_t *f = compat_font_for_size(hasp, s["font"].as<int>()))
                    lv_style_set_text_font(st, f);
            if (s["underline"].as<bool>()) lv_style_set_text_decor(st, LV_TEXT_DECOR_UNDERLINE);
            if (s["strike"].as<bool>()) lv_style_set_text_decor(st, LV_TEXT_DECOR_STRIKETHROUGH);
        }
        lv_spangroup_refresh(obj);
    }
}

void setup_table(Hasp &, lv_obj_t *obj, JsonObjectConst j)
{
    if (!j["rows"].isNull()) lv_table_set_row_count(obj, j["rows"].as<int>());
    if (!j["cols"].isNull()) lv_table_set_column_count(obj, j["cols"].as<int>());
    if (j["col_widths"].is<JsonArrayConst>()) {
        uint32_t c = 0;
        for (JsonVariantConst w : j["col_widths"].as<JsonArrayConst>())
            lv_table_set_column_width(obj, c++, w.as<int>());
    }
    if (j["cells"].is<JsonArrayConst>()) {
        uint32_t r = 0;
        for (JsonVariantConst row : j["cells"].as<JsonArrayConst>()) {
            uint32_t c = 0;
            for (JsonVariantConst cell : row.as<JsonArrayConst>()) {
                const char *s = cell.as<const char *>();
                lv_table_set_cell_value(obj, r, c, compat_convert_icons(s ? s : "").c_str());
                c++;
            }
            r++;
        }
    }
}

void setup_tabview(Hasp &, lv_obj_t *obj, JsonObjectConst j, bool created)
{
    if (created && j["tabs"].is<JsonArrayConst>())
        for (JsonVariantConst t : j["tabs"].as<JsonArrayConst>())
            lv_tabview_add_tab(obj, compat_convert_icons(t.as<const char *>() ? t.as<const char *>() : "").c_str());
    if (jstr(j, "tab_pos")) lv_tabview_set_tab_bar_position(obj, parse_dir(jstr(j, "tab_pos"), LV_DIR_TOP));
    if (!j["tab_size"].isNull()) lv_tabview_set_tab_bar_size(obj, j["tab_size"].as<int>());
    if (!j["active"].isNull()) lv_tabview_set_active(obj, j["active"].as<int>(), LV_ANIM_OFF);
}

void setup_tileview(Hasp &, lv_obj_t *obj, JsonObjectConst j, bool created)
{
    if (created) {
        const int n = j["tiles"] | 2;
        for (int i = 0; i < n; i++)
            lv_tileview_add_tile(obj, i, 0, LV_DIR_HOR);
    }
}

void setup_win(Hasp &, lv_obj_t *obj, JsonObjectConst j, bool created)
{
    if (!created)
        return;
    if (jstr(j, "title")) lv_win_add_title(obj, compat_convert_icons(jstr(j, "title")).c_str());
    if (j["buttons"].is<JsonArrayConst>())
        for (JsonVariantConst b : j["buttons"].as<JsonArrayConst>())
            lv_win_add_button(obj, symbol(b.as<const char *>()), j["button_w"] | 40);
}

void setup_buttonmatrix(Hasp &, lv_obj_t *obj, JsonObjectConst j)
{
    if (!j["options"].isNull()) {
        Holder *h = new_holder(obj);
        h->strs = str_list(j["options"]);
        for (auto &s : h->strs)
            h->ptrs.push_back(s.c_str());
        h->ptrs.push_back("");  // map terminator
        lv_buttonmatrix_set_map(obj, h->ptrs.data());
    }
    if (!j["checkable"].isNull() && j["checkable"].as<bool>())
        lv_buttonmatrix_set_button_ctrl_all(obj, LV_BUTTONMATRIX_CTRL_CHECKABLE);
    if (!j["one_checked"].isNull()) lv_buttonmatrix_set_one_checked(obj, j["one_checked"].as<bool>());
    if (!j["selected"].isNull()) lv_buttonmatrix_set_selected_button(obj, j["selected"].as<int>());
}

}  // namespace

/* ---- public ---- */

const char *compat_class_name(const char *obj)
{
    struct Map { const char *old; const char *cls; };
    static const Map map[] = {
        {"btn", "button"}, {"button", "button"}, {"label", "label"}, {"slider", "slider"}, {"bar", "bar"},
        {"checkbox", "checkbox"}, {"cb", "checkbox"}, {"switch", "switch"}, {"sw", "switch"}, {"arc", "arc"},
        {"arclabel", "arclabel"}, {"img", "image"}, {"image", "image"}, {"imgbtn", "imagebutton"},
        {"imagebutton", "imagebutton"}, {"animimg", "animimg"}, {"canvas", "canvas"}, {"dropdown", "dropdown"},
        {"roller", "roller"}, {"textarea", "textarea"}, {"ta", "textarea"}, {"obj", "object"}, {"object", "object"},
        {"container", "object"}, {"spinner", "spinner"}, {"spinbox", "spinbox"}, {"led", "led"}, {"line", "line"},
        {"chart", "chart"}, {"scale", "scale"}, {"calendar", "calendar"}, {"keyboard", "keyboard"},
        {"kb", "keyboard"}, {"list", "list"}, {"menu", "menu"}, {"msgbox", "msgbox"}, {"spangroup", "spangroup"},
        {"span", "spangroup"}, {"table", "table"}, {"tabview", "tabview"}, {"tileview", "tileview"},
        {"win", "win"}, {"window", "win"}, {"buttonmatrix", "buttonmatrix"}, {"btnmatrix", "buttonmatrix"},
    };
    for (const auto &m : map)
        if (strcmp(obj, m.old) == 0)
            return m.cls;
    return nullptr;
}

lv_obj_t *compat_create_widget(const char *cls, lv_obj_t *p)
{
    if (!strcmp(cls, "button")) return lv_button_create(p);
    if (!strcmp(cls, "label")) return lv_label_create(p);
    if (!strcmp(cls, "slider")) return lv_slider_create(p);
    if (!strcmp(cls, "bar")) return lv_bar_create(p);
    if (!strcmp(cls, "checkbox")) return lv_checkbox_create(p);
    if (!strcmp(cls, "switch")) return lv_switch_create(p);
    if (!strcmp(cls, "arc")) return lv_arc_create(p);
    if (!strcmp(cls, "arclabel")) return lv_arclabel_create(p);
    if (!strcmp(cls, "image")) return lv_image_create(p);
    if (!strcmp(cls, "imagebutton")) return lv_imagebutton_create(p);
    if (!strcmp(cls, "animimg")) return lv_animimg_create(p);
    if (!strcmp(cls, "canvas")) return lv_canvas_create(p);
    if (!strcmp(cls, "dropdown")) return lv_dropdown_create(p);
    if (!strcmp(cls, "roller")) return lv_roller_create(p);
    if (!strcmp(cls, "textarea")) return lv_textarea_create(p);
    if (!strcmp(cls, "object")) return lv_obj_create(p);
    if (!strcmp(cls, "spinner")) return lv_spinner_create(p);
    if (!strcmp(cls, "spinbox")) return lv_spinbox_create(p);
    if (!strcmp(cls, "led")) return lv_led_create(p);
    if (!strcmp(cls, "line")) return lv_line_create(p);
    if (!strcmp(cls, "chart")) return lv_chart_create(p);
    if (!strcmp(cls, "scale")) return lv_scale_create(p);
    if (!strcmp(cls, "calendar")) return lv_calendar_create(p);
    if (!strcmp(cls, "keyboard")) return lv_keyboard_create(p);
    if (!strcmp(cls, "list")) return lv_list_create(p);
    if (!strcmp(cls, "menu")) return lv_menu_create(p);
    if (!strcmp(cls, "msgbox")) return lv_msgbox_create(p);
    if (!strcmp(cls, "spangroup")) return lv_spangroup_create(p);
    if (!strcmp(cls, "table")) return lv_table_create(p);
    if (!strcmp(cls, "tabview")) return lv_tabview_create(p);
    if (!strcmp(cls, "tileview")) return lv_tileview_create(p);
    if (!strcmp(cls, "win")) return lv_win_create(p);
    if (!strcmp(cls, "buttonmatrix")) return lv_buttonmatrix_create(p);
    return nullptr;
}

bool compat_is_range_widget(const char *cls)
{
    return streq(cls, "slider") || streq(cls, "bar") || streq(cls, "arc");
}

// Child of a container widget: tab (tabview), tile (tileview), content area (win / msgbox)
lv_obj_t *compat_content_parent(lv_obj_t *c, JsonObjectConst json)
{
    if (lv_obj_check_type(c, &lv_tabview_class)) {
        lv_obj_t *content = lv_tabview_get_content(c);
        lv_obj_t *tab = lv_obj_get_child(content, json["tab"] | 0);
        return tab ? tab : content;
    }
    if (lv_obj_check_type(c, &lv_tileview_class)) {
        lv_obj_t *tile = lv_obj_get_child(c, json["tile"] | 0);
        return tile ? tile : c;
    }
    if (lv_obj_check_type(c, &lv_win_class))
        return lv_win_get_content(c);
    if (lv_obj_check_type(c, &lv_msgbox_class))
        return lv_msgbox_get_content(c);
    return c;
}

bool compat_set_text(const char *cls, lv_obj_t *obj, const char *text)
{
    if (streq(cls, "dropdown")) { lv_dropdown_set_text(obj, text); return true; }
    if (streq(cls, "arclabel")) { lv_arclabel_set_text(obj, text); return true; }
    return false;
}

void compat_setup_widget(
    Hasp &hasp, const char *cls, lv_obj_t *obj, JsonObjectConst j, lv_obj_t *page, int page_id, bool created)
{
    if (streq(cls, "label")) setup_label(hasp, obj, j);
    else if (compat_is_range_widget(cls)) setup_range_widgets(hasp, cls, obj, j);
    else if (streq(cls, "arclabel")) setup_arclabel(hasp, obj, j);
    else if (streq(cls, "roller")) setup_roller(hasp, obj, j, created);
    else if (streq(cls, "dropdown")) setup_dropdown(hasp, obj, j);
    else if (streq(cls, "textarea")) setup_textarea(hasp, obj, j);
    else if (streq(cls, "spinner")) setup_spinner(hasp, obj, j);
    else if (streq(cls, "spinbox")) setup_spinbox(hasp, obj, j);
    else if (streq(cls, "led")) setup_led(hasp, obj, j);
    else if (streq(cls, "line")) setup_line(hasp, obj, j);
    else if (streq(cls, "image")) setup_image(hasp, obj, j);
    else if (streq(cls, "imagebutton")) setup_imagebutton(hasp, obj, j, created);
    else if (streq(cls, "animimg")) setup_animimg(hasp, obj, j);
    else if (streq(cls, "canvas")) setup_canvas(hasp, obj, j, created);
    else if (streq(cls, "chart")) setup_chart(hasp, obj, j, created);
    else if (streq(cls, "scale")) setup_scale(hasp, obj, j, created);
    else if (streq(cls, "calendar")) setup_calendar(hasp, obj, j, created);
    else if (streq(cls, "keyboard")) setup_keyboard(hasp, obj, j, page, page_id);
    else if (streq(cls, "list")) setup_list(hasp, obj, j, created);
    else if (streq(cls, "menu")) setup_menu(hasp, obj, j, created);
    else if (streq(cls, "msgbox")) setup_msgbox(hasp, obj, j, created);
    else if (streq(cls, "spangroup")) setup_spangroup(hasp, obj, j, created);
    else if (streq(cls, "table")) setup_table(hasp, obj, j);
    else if (streq(cls, "tabview")) setup_tabview(hasp, obj, j, created);
    else if (streq(cls, "tileview")) setup_tileview(hasp, obj, j, created);
    else if (streq(cls, "win")) setup_win(hasp, obj, j, created);
    else if (streq(cls, "buttonmatrix")) setup_buttonmatrix(hasp, obj, j);
}
