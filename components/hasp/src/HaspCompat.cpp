#include "HaspCompat.hpp"
#include "HaspCompatWidgets.hpp"
#include "Hasp.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"

static const char *TAG = "COMPAT";

namespace {

// Numbered pages (classic openHASP page N) -> tile of the pager tileview. Page 0 is the top layer
// (shown on every page). The tileview gives drag-to-swipe with the content following the finger + snapping.
std::map<int, lv_obj_t *> g_pages;
lv_obj_t *g_pager = nullptr;  // tileview

constexpr intptr_t ACT_PREV = -1;
constexpr intptr_t ACT_NEXT = -2;
constexpr intptr_t ACT_HOME = -3;

constexpr const char *MDI_FONT_PATH = "L:/materialdesignicons-webfont.ttf";
// Latin-Extended glyphs (Czech diacritics etc.) which the built-in ASCII-only Montserrat lacks
constexpr const char *LATIN_FONT_PATH = "L:/Montserrat-Medium.ttf";

bool pager_valid()
{
    return g_pager && lv_obj_is_valid(g_pager);
}

void drop_invalid_pages()
{
    if (!pager_valid()) {
        g_pager = nullptr;
        g_pages.clear();
        return;
    }
    for (auto it = g_pages.begin(); it != g_pages.end();) {
        if (it->first > 0 && !lv_obj_is_valid(it->second))
            it = g_pages.erase(it);
        else
            ++it;
    }
}

int active_page_number()
{
    if (!pager_valid())
        return 0;
    lv_obj_t *active = lv_tileview_get_tile_active(g_pager);
    for (const auto &[num, tile] : g_pages) {
        if (tile == active && num > 0)
            return num;
    }
    return 0;
}

void load_page_number(int num)
{
    auto it = g_pages.find(num);
    if (it != g_pages.end() && num > 0 && pager_valid()) {
        if (lv_screen_active() != lv_obj_get_screen(g_pager))
            lv_screen_load(lv_obj_get_screen(g_pager));
        lv_tileview_set_tile(g_pager, it->second, LV_ANIM_ON);
    }
}

void navigate(intptr_t action)
{
    drop_invalid_pages();

    int first = 0, last = 0, prev = 0, next = 0;
    const int cur = active_page_number();
    for (const auto &[num, tile] : g_pages) {
        if (num <= 0)
            continue;
        if (!first)
            first = num;
        last = num;
        if (num < cur)
            prev = num;
        if (num > cur && !next)
            next = num;
    }
    if (!first)
        return;

    int target = 0;
    if (action == ACT_HOME)
        target = first;
    else if (action == ACT_NEXT)
        target = next ? next : first;
    else if (action == ACT_PREV)
        target = prev ? prev : last;
    else if (action > 0)
        target = (int)action;

    if (target)
        load_page_number(target);
}

void action_cb(lv_event_t *e)
{
    navigate((intptr_t)lv_event_get_user_data(e));
}

lv_obj_t *get_or_create_page(Hasp &hasp, int num)
{
    (void)hasp;
    if (num == 0)
        return lv_layer_top();

    drop_invalid_pages();
    auto it = g_pages.find(num);
    if (it != g_pages.end())
        return it->second;

    if (!g_pager) {
        lv_obj_t *scr = lv_obj_create(nullptr);
        lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_pad_all(scr, 0, 0);
        lv_obj_set_style_border_width(scr, 0, 0);

        g_pager = lv_tileview_create(scr);
        lv_obj_set_size(g_pager, LV_PCT(100), LV_PCT(100));
        lv_obj_set_pos(g_pager, 0, 0);
        lv_obj_set_style_bg_opa(g_pager, LV_OPA_TRANSP, 0);
        lv_obj_set_style_pad_all(g_pager, 0, 0);
        lv_obj_set_style_border_width(g_pager, 0, 0);
        lv_obj_set_scrollbar_mode(g_pager, LV_SCROLLBAR_MODE_OFF);
        lv_screen_load(scr);
    }

    lv_obj_t *tile = lv_tileview_add_tile(g_pager, num - 1, 0, LV_DIR_HOR);
    lv_obj_set_style_bg_opa(tile, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(tile, 0, 0);
    lv_obj_set_style_pad_all(tile, 0, 0);
    lv_obj_set_style_radius(tile, 0, 0);
    g_pages[num] = tile;

    ESP_LOGI(TAG, "Created page %d (free internal %u, largest %u, min ever %u, PSRAM %u)", num,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    return tile;
}

// ---- Material Design Icons ----
// openHASP stores MDI codepoints U+F0xxx as U+Exxx (16 bit). The TTF uses the original U+F0xxx plane-15 codepoints.
bool g_mdi_failed = false;
bool g_mdi_probed = false;
bool g_have_mdi = false;
bool g_have_latin = false;
// The TTF is read from the file on demand (no RAM for the 1.2 MB font). LVGL draws from several threads and the
// TTF file stream (seek + read) is shared, so every access to the TTF font goes through this mutex.
SemaphoreHandle_t g_mdi_mutex = nullptr;

struct MdiGuard
{
    MdiGuard() { xSemaphoreTake(g_mdi_mutex, portMAX_DELAY); }
    ~MdiGuard() { xSemaphoreGive(g_mdi_mutex); }
};

// Wrapper state: the TTF font plus the codepoint range it is asked for
struct TtfWrap
{
    lv_font_t *ttf;
    uint32_t lo, hi;
};

bool mdi_dsc_cb(const lv_font_t *f, lv_font_glyph_dsc_t *dsc, uint32_t letter, uint32_t next)
{
    const TtfWrap *w = (const TtfWrap *)f->user_data;
    if (letter < w->lo || letter > w->hi)
        return false;  // not in this font; avoids useless lookups (and log spam)
    MdiGuard g;
    return w->ttf->get_glyph_dsc(w->ttf, dsc, letter, next);
}

const void *mdi_bitmap_cb(lv_font_glyph_dsc_t *g, lv_draw_buf_t *buf)
{
    const lv_font_t *wrap = g->resolved_font;
    lv_font_t *ttf = ((const TtfWrap *)wrap->user_data)->ttf;
    MdiGuard guard;
    g->resolved_font = ttf;  // the TTF callbacks look their own state up through this
    const void *r = ttf->get_glyph_bitmap(g, buf);
    g->resolved_font = wrap;
    return r;
}

void mdi_release_cb(const lv_font_t *f, lv_font_glyph_dsc_t *g)
{
    lv_font_t *ttf = ((const TtfWrap *)f->user_data)->ttf;
    MdiGuard guard;
    if (ttf->release_glyph)
        ttf->release_glyph(ttf, g);
}

// Thread-safe wrapper around a TTF font (a RAM copy of the font struct with guarded callbacks)
lv_font_t *mdi_wrap(lv_font_t *ttf, uint32_t lo, uint32_t hi)
{
    lv_font_t *w = new lv_font_t(*ttf);
    w->user_data = new TtfWrap{ ttf, lo, hi };
    w->get_glyph_dsc = mdi_dsc_cb;
    w->get_glyph_bitmap = mdi_bitmap_cb;
    w->release_glyph = mdi_release_cb;
    return w;
}

bool file_exists(const char *path)
{
    lv_fs_file_t f;
    if (lv_fs_open(&f, path, LV_FS_MODE_RD) != LV_FS_RES_OK)
        return false;
    lv_fs_close(&f);
    return true;
}

bool mdi_available()
{
    if (g_mdi_probed)
        return !g_mdi_failed;
    g_mdi_probed = true;
    g_mdi_failed = true;

    g_mdi_mutex = xSemaphoreCreateMutex();
    if (!g_mdi_mutex)
        return false;
    g_mdi_failed = false;

    g_have_mdi = file_exists(MDI_FONT_PATH);
    g_have_latin = file_exists(LATIN_FONT_PATH);
    if (!g_have_mdi)
        ESP_LOGW(TAG, "%s not found - icons will be hidden. Upload it via FTP and reboot.", MDI_FONT_PATH);
    if (!g_have_latin)
        ESP_LOGW(TAG, "%s not found - accented characters will be missing.", LATIN_FONT_PATH);
    return true;
}

// Converts openHASP icon codepoints (U+E000..U+F8FF, UTF-8 EE 80 80 .. EF A3 BF) to the MDI plane-15 codepoints
// (4 byte UTF-8), or drops them when the MDI font isn't available. Leading spaces are trimmed.
std::string convert_icons(const char *s)
{
    const bool keep = mdi_available() && g_have_mdi;
    std::string out;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        if (p[0] == 0xEE || (p[0] == 0xEF && p[1] >= 0x80 && p[1] <= 0xA3)) {
            if (!p[1] || !p[2])
                break;
            const uint32_t cp = ((p[0] & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
            p += 2;
            if (!keep)
                continue;
            const uint32_t m = 0xF0000u + (cp - 0xE000u);
            out.push_back((char)(0xF0 | (m >> 18)));
            out.push_back((char)(0x80 | ((m >> 12) & 0x3F)));
            out.push_back((char)(0x80 | ((m >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (m & 0x3F)));
            continue;
        }
        out.push_back((char)*p);
    }
    size_t b = out.find_first_not_of(' ');
    return b == std::string::npos ? std::string() : out.substr(b);
}

// Font = nearest built-in Montserrat, with the MDI TTF (same size) as fallback for icon glyphs.
std::map<int, lv_font_t *> g_font_cache;

const lv_font_t *font_for_size(Hasp &hasp, int size)
{
    if (size < 8)
        return nullptr;
    char name[24];
    for (int d = 0; d <= 40; d += 2) {
        for (int sign = -1; sign <= 1; sign += 2) {
            const int s = size + sign * d;
            if (s < 8)
                continue;
            snprintf(name, sizeof(name), "montserrat_%d", s);
            const lv_font_t *base = hasp.fonts.getByName(name);
            if (!base)
                continue;

            if (!mdi_available())
                return base;
            auto cached = g_font_cache.find(s);
            if (cached != g_font_cache.end())
                return cached->second;

            // Chain: built-in Montserrat -> Latin-Extended TTF -> MDI icons TTF
            lv_font_t *tail = nullptr;
            if (g_have_mdi) {
                if (lv_font_t *t = lv_tiny_ttf_create_file(MDI_FONT_PATH, s))
                    tail = mdi_wrap(t, 0xF0000, 0xFFFFF);
                else
                    ESP_LOGE(TAG, "Failed to load MDI font at size %d", s);
            }
            if (g_have_latin) {
                if (lv_font_t *t = lv_tiny_ttf_create_file(LATIN_FONT_PATH, s)) {
                    lv_font_t *w = mdi_wrap(t, 0x80, 0xFFFF);  // everything beyond ASCII
                    w->fallback = tail;
                    tail = w;
                } else {
                    ESP_LOGE(TAG, "Failed to load Latin font at size %d", s);
                }
            }
            if (!tail)
                return base;

            lv_font_t *combined = new lv_font_t(*base);  // RAM copy so we can set the fallback
            combined->fallback = tail;
            g_font_cache[s] = combined;
            ESP_LOGI(TAG, "Extended font ready at size %d", s);
            return combined;
        }
    }
    return nullptr;
}

void set_range(const char *cls, lv_obj_t *obj, int mn, int mx)
{
    if (!strcmp(cls, "slider")) lv_slider_set_range(obj, mn, mx);
    else if (!strcmp(cls, "bar")) lv_bar_set_range(obj, mn, mx);
    else if (!strcmp(cls, "arc")) lv_arc_set_range(obj, mn, mx);
}

void set_value(const char *cls, lv_obj_t *obj, int v)
{
    if (!strcmp(cls, "slider")) lv_slider_set_value(obj, v, LV_ANIM_OFF);
    else if (!strcmp(cls, "bar")) lv_bar_set_value(obj, v, LV_ANIM_OFF);
    else if (!strcmp(cls, "arc")) lv_arc_set_value(obj, v);
}

void set_text(const char *cls, lv_obj_t *obj, const char *text)
{
    if (!strcmp(cls, "label")) {
        lv_label_set_text(obj, text);
    } else if (!strcmp(cls, "checkbox")) {
        lv_checkbox_set_text(obj, text);
    } else if (!strcmp(cls, "button")) {
        lv_obj_t *lbl = lv_obj_find_by_name(obj, "t");
        if (!lbl) {
            lbl = lv_label_create(obj);
            lv_obj_set_name(lbl, "t");
            lv_obj_center(lbl);
        }
        lv_label_set_text(lbl, text);
    } else if (!strcmp(cls, "textarea")) {
        lv_textarea_set_text(obj, text);
    } else {
        compat_set_text(cls, obj, text);
    }
}

intptr_t parse_action(const char *a)
{
    if (!a || !*a) return 0;
    if (!strcmp(a, "prev") || !strcmp(a, "back") || !strcmp(a, "previous")) return ACT_PREV;
    if (!strcmp(a, "next")) return ACT_NEXT;
    if (!strcmp(a, "home")) return ACT_HOME;
    const char *p = a;
    if (*p == 'p') ++p;
    if (!strncmp(p, "age", 3)) p += 3;
    if (*p >= '0' && *p <= '9') return atoi(p);
    return 0;
}

// Splits "bg_color10" -> ("bg_color", LV_PART_INDICATOR), "radius20" -> ("radius", LV_PART_KNOB)
lv_style_selector_t split_part(const char *key, std::string &base)
{
    base = key;
    size_t n = base.size();
    if (n > 2 && base[n - 2] == '1' && base[n - 1] == '0') {
        base.resize(n - 2);
        return LV_PART_INDICATOR;
    }
    if (n > 2 && base[n - 2] == '2' && base[n - 1] == '0') {
        base.resize(n - 2);
        return LV_PART_KNOB;
    }
    if (n > 2 && base[n - 2] == '3' && base[n - 1] == '0') {
        base.resize(n - 2);
        return LV_PART_ITEMS;
    }
    if (n > 2 && base[n - 2] == '4' && base[n - 1] == '0') {
        base.resize(n - 2);
        return LV_PART_SELECTED;
    }
    if (n > 2 && base[n - 2] == '5' && base[n - 1] == '0') {
        base.resize(n - 2);
        return LV_PART_CURSOR;
    }
    return LV_PART_MAIN;
}

// Resolves the generic "color" property to the style that makes up the visible color of the widget
void map_main_color(const char *cls, std::string &base, lv_style_selector_t &part)
{
    if (!strcmp(cls, "button") || !strcmp(cls, "object")) {
        base = "bg_color";
    } else if (!strcmp(cls, "slider") || !strcmp(cls, "bar")) {
        base = "bg_color";
        part = LV_PART_INDICATOR;
    } else if (!strcmp(cls, "switch")) {
        base = "bg_color";
        part = (lv_style_selector_t)LV_PART_INDICATOR | (lv_style_selector_t)LV_STATE_CHECKED;
    } else if (!strcmp(cls, "arc") || !strcmp(cls, "spinner")) {
        base = "arc_color";
        part = LV_PART_INDICATOR;
    } else if (!strcmp(cls, "line")) {
        base = "line_color";
    } else {
        base = "text_color";
    }
}

bool scroll_disabled_for(const char *cls)
{
    static const char *const list[] = { "button", "label", "checkbox", "switch", "led", "image", "imagebutton",
        "animimg", "bar", "slider", "arc", "arclabel", "spinner", "spinbox", "line", "object", "canvas", "chart",
        "scale", "calendar", "spangroup", "buttonmatrix", "keyboard", "msgbox" };
    for (const char *c : list)
        if (!strcmp(cls, c))
            return true;
    return false;
}

}  // namespace

// Wrappers for HaspCompatWidgets.cpp
std::string compat_convert_icons(const char *text)
{
    return convert_icons(text ? text : "");
}

const lv_font_t *compat_font_for_size(Hasp &hasp, int size)
{
    return font_for_size(hasp, size);
}

bool hasp_compat_is_classic(JsonObjectConst json)
{
    if (!json["class"].isNull())
        return false;
    return json["obj"].is<const char *>() || !json["page"].isNull() || !json["id"].isNull();
}

bool hasp_compat_parse(Hasp &hasp, JsonObjectConst json, HaspParseContext &ctx)
{
    const char *obj_type = json["obj"].as<const char *>();  // nullptr when absent

    /* ---- page selection: {"page":N}, alone or as part of an object record ---- */
    if (!json["page"].isNull()) {
        const int num = json["page"].as<int>();
        const bool update_only = !obj_type && !json["id"].isNull();
        drop_invalid_pages();
        if (update_only && num != 0 && !g_pages.count(num)) {
            // An update must not create an empty page because of a wrong number
            ESP_LOGW(TAG, "Page %d does not exist, update of id %d ignored", num, json["id"].as<int>());
            return false;
        }
        ctx.current_page = get_or_create_page(hasp, num);
        if (!ctx.current_page)
            return false;
    }
    if (!obj_type && json["id"].isNull())
        return true;  // plain page record

    /* ---- object record ---- */
    const char *cls = nullptr;
    if (obj_type) {
        cls = compat_class_name(obj_type);
        if (!cls) {
            ESP_LOGW(TAG, "Unsupported object type '%s'", obj_type);
            return false;
        }
    }

    if (ctx.current_page == nullptr)
        ctx.current_page = hasp.current_page();
    lv_obj_t *page = ctx.current_page;

    int page_id = 0;  // page 0 = top layer
    for (const auto &[num, tile] : g_pages) {
        if (tile == page)
            page_id = num;
    }
    const int id = json["id"] | 0;
    char name[24];
    snprintf(name, sizeof(name), "p%db%d", page_id, id);

    // Optional container: {"parent":<id>, "tab":N | "tile":N} puts the object inside tabview/tileview/win/...
    lv_obj_t *parent_obj = page;
    if (!json["parent"].isNull()) {
        char pname[24];
        snprintf(pname, sizeof(pname), "p%db%d", page_id, json["parent"].as<int>());
        if (lv_obj_t *container = lv_obj_find_by_name(page, pname))
            parent_obj = compat_content_parent(container, json);
        else
            ESP_LOGW(TAG, "%s: parent %d not found", name, json["parent"].as<int>());
    }

    bool created = false;
    lv_obj_t *obj = lv_obj_find_by_name(page, name);
    if (!cls) {
        // "obj" is only needed to create an object; page + id identify an existing one
        cls = obj ? (const char *)lv_obj_get_user_data(obj) : nullptr;
        if (!cls) {
            ESP_LOGW(TAG, "%s does not exist (\"obj\" is required to create it)", name);
            return false;
        }
    }
    if (obj && (!lv_obj_get_user_data(obj) || strcmp((const char *)lv_obj_get_user_data(obj), cls) != 0)) {
        // Same page/id used for two different widget types: skip instead of treating one as the other
        ESP_LOGW(TAG, "%s already exists as a different widget, ignoring '%s' (duplicate id?)", name, cls);
        return false;
    }
    if (!obj) {
        obj = compat_create_widget(cls, parent_obj);
        if (!obj) {
            ESP_LOGW(TAG, "Cannot create '%s'", cls);
            return false;
        }
        created = true;
        lv_obj_set_name(obj, name);
        lv_obj_set_user_data(obj, (void *)cls);  // canonical class name (static string), used to detect id clashes
        if (scroll_disabled_for(cls))
            lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
        // Dragging a slider/arc (or swiping inside a tabview) must not also swipe the page
        if (compat_is_range_widget(cls) || !strcmp(cls, "tabview") || !strcmp(cls, "tileview"))
            lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLL_CHAIN_HOR);
    }

    const char *action = json["action"] | "";
    bool has_min = false, has_max = false, has_val = false;
    int vmin = 0, vmax = 100, val = 0;
    const char *text = nullptr;
    int border_width = -1;
    const char *value_str = nullptr;
    int value_font = 0, value_ofs_x = 0, value_ofs_y = 0;
    bool has_value_color = false;
    lv_color_t value_color = {};

    for (JsonPairConst kv : json) {
        const char *key = kv.key().c_str();
        JsonVariantConst v = kv.value();

        if (!strcmp(key, "obj") || !strcmp(key, "id") || !strcmp(key, "page") || !strcmp(key, "comment") ||
            !strcmp(key, "action") || !strcmp(key, "tag") || !strcmp(key, "auto_size") ||
            !strcmp(key, "parent") || !strcmp(key, "tab") || !strcmp(key, "tile"))
            continue;

        if (!strcmp(key, "value_str")) { value_str = v.as<const char *>(); continue; }
        if (!strcmp(key, "value_font")) { value_font = v.as<int>(); continue; }
        if (!strcmp(key, "value_ofs_x")) { value_ofs_x = v.as<int>(); continue; }
        if (!strcmp(key, "value_ofs_y")) { value_ofs_y = v.as<int>(); continue; }
        if (!strcmp(key, "value_color")) { has_value_color = hasp.colors.fromJson(v, value_color); continue; }

        std::string base;
        lv_style_selector_t part = split_part(key, base);
        lv_color_t color;

        // "color" = the main color of the widget (led handles its own)
        if (base == "color" && strcmp(cls, "led") != 0)
            map_main_color(cls, base, part);

        const bool is_color =
            base == "color" || (base.size() > 6 && base.compare(base.size() - 6, 6, "_color") == 0);
        if (is_color && !hasp.colors.fromJson(v, color)) {
            ESP_LOGW(TAG, "%s: invalid color for '%s' (use a name, #RGB or #RRGGBB)", name, key);
            continue;
        }

        if (base == "x") lv_obj_set_x(obj, v.as<int>());
        else if (base == "y") lv_obj_set_y(obj, v.as<int>());
        else if (base == "w") lv_obj_set_width(obj, v.as<int>());
        else if (base == "h") lv_obj_set_height(obj, v.as<int>());
        else if (base == "bg_color" && hasp.colors.fromJson(v, color)) {
            lv_obj_set_style_bg_color(obj, color, part);
            lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, part);
            if (part == LV_PART_MAIN) lv_obj_set_style_bg_grad_dir(obj, LV_GRAD_DIR_NONE, 0);
        } else if (base == "border_color" && hasp.colors.fromJson(v, color)) {
            lv_obj_set_style_border_color(obj, color, part);
        } else if (base == "border_width") {
            border_width = v.as<int>();
            lv_obj_set_style_border_width(obj, border_width, part);
            lv_obj_set_style_border_opa(obj, border_width > 0 ? LV_OPA_COVER : LV_OPA_TRANSP, part);
        } else if (base == "radius") {
            lv_obj_set_style_radius(obj, v.as<int>(), part);
        } else if (base == "text_color" && hasp.colors.fromJson(v, color)) {
            lv_obj_set_style_text_color(obj, color, part);
        } else if (base == "text_font") {
            if (const lv_font_t *f = font_for_size(hasp, v.as<int>()))
                lv_obj_set_style_text_font(obj, f, 0);
        } else if (base == "text") {
            text = v.as<const char *>();
        } else if (base == "min") { vmin = v.as<int>(); has_min = true; }
        else if (base == "max") { vmax = v.as<int>(); has_max = true; }
        else if (base == "val") { val = v.as<int>(); has_val = true; }
        else if (base == "hidden") {
            if (v.as<bool>()) lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
        } else if (base == "enabled") {
            if (v.as<bool>()) lv_obj_remove_state(obj, LV_STATE_DISABLED);
            else lv_obj_add_state(obj, LV_STATE_DISABLED);
        } else if (base == "checkable") {
            if (v.as<bool>()) lv_obj_add_flag(obj, LV_OBJ_FLAG_CHECKABLE);
            else lv_obj_remove_flag(obj, LV_OBJ_FLAG_CHECKABLE);
        } else if (base == "checked") {
            if (v.as<bool>()) lv_obj_add_state(obj, LV_STATE_CHECKED);
            else lv_obj_remove_state(obj, LV_STATE_CHECKED);
        } else if (base == "opacity") {
            lv_obj_set_style_opa(obj, v.as<int>(), 0);
        } else if (base == "pad_all") { lv_obj_set_style_pad_all(obj, v.as<int>(), part);
        } else if (base == "pad_left") { lv_obj_set_style_pad_left(obj, v.as<int>(), part);
        } else if (base == "pad_right") { lv_obj_set_style_pad_right(obj, v.as<int>(), part);
        } else if (base == "pad_top") { lv_obj_set_style_pad_top(obj, v.as<int>(), part);
        } else if (base == "pad_bottom") { lv_obj_set_style_pad_bottom(obj, v.as<int>(), part);
        } else if (base == "text_align") {
            const char *a = v.as<const char *>();
            lv_text_align_t al = LV_TEXT_ALIGN_AUTO;
            if (a && !strcmp(a, "left")) al = LV_TEXT_ALIGN_LEFT;
            else if (a && !strcmp(a, "center")) al = LV_TEXT_ALIGN_CENTER;
            else if (a && !strcmp(a, "right")) al = LV_TEXT_ALIGN_RIGHT;
            lv_obj_set_style_text_align(obj, al, part);
        } else if (base == "letter_space") { lv_obj_set_style_text_letter_space(obj, v.as<int>(), part);
        } else if (base == "line_color" && hasp.colors.fromJson(v, color)) { lv_obj_set_style_line_color(obj, color, part);
        } else if (base == "line_width") { lv_obj_set_style_line_width(obj, v.as<int>(), part);
        } else if (base == "line_rounded") { lv_obj_set_style_line_rounded(obj, v.as<bool>(), part);
        } else if (base == "arc_color" && hasp.colors.fromJson(v, color)) { lv_obj_set_style_arc_color(obj, color, part);
        } else if (base == "arc_width") { lv_obj_set_style_arc_width(obj, v.as<int>(), part);
        } else if (base == "arc_rounded") { lv_obj_set_style_arc_rounded(obj, v.as<bool>(), part);
        } else if (base == "shadow_width") { lv_obj_set_style_shadow_width(obj, v.as<int>(), part);
        } else if (base == "shadow_color" && hasp.colors.fromJson(v, color)) { lv_obj_set_style_shadow_color(obj, color, part);
        } else if (base == "shadow_offset_y") { lv_obj_set_style_shadow_offset_y(obj, v.as<int>(), part);
        } else {
            ESP_LOGD(TAG, "%s: ignoring unsupported property '%s'", name, key);
        }
    }

    // Button: text is a child label; pure icon text falls back to a built-in symbol for navigation actions
    const intptr_t act = parse_action(action);
    if (text) {
        std::string t = convert_icons(text);
        if (t.empty() && !strcmp(cls, "button")) {
            if (act == ACT_PREV) t = LV_SYMBOL_LEFT;
            else if (act == ACT_NEXT) t = LV_SYMBOL_RIGHT;
            else if (act == ACT_HOME) t = LV_SYMBOL_HOME;
        }
        if (!t.empty() || strcmp(cls, "button") != 0)
            set_text(cls, obj, t.c_str());
    }

    // "value" overlay (typically an icon): its own label centred on the object with an offset
    if (value_str) {
        const std::string t = convert_icons(value_str);
        lv_obj_t *vl = lv_obj_find_by_name(obj, "v");
        if (!vl && !t.empty()) {
            vl = lv_label_create(obj);
            lv_obj_set_name(vl, "v");
        }
        if (vl) {
            lv_label_set_text(vl, t.c_str());
            lv_obj_align(vl, LV_ALIGN_CENTER, value_ofs_x, value_ofs_y);
            if (const lv_font_t *f = font_for_size(hasp, value_font))
                lv_obj_set_style_text_font(vl, f, 0);
            if (has_value_color)
                lv_obj_set_style_text_color(vl, value_color, 0);
        }
    }

    if (compat_is_range_widget(cls)) {
        if (has_min || has_max) set_range(cls, obj, vmin, vmax);
        if (has_val) set_value(cls, obj, val);
    } else if (has_val && (!strcmp(cls, "switch") || !strcmp(cls, "checkbox") || !strcmp(cls, "button"))) {
        // val 1/0 = checked / unchecked
        if (val) lv_obj_add_state(obj, LV_STATE_CHECKED);
        else lv_obj_remove_state(obj, LV_STATE_CHECKED);
    }

    // Widget specific properties (options, series, items, tabs...)
    compat_setup_widget(hasp, cls, obj, json, page, page_id, created);

    if (act != 0) {
        lv_obj_remove_event_cb(obj, action_cb);  // an update replaces the action instead of adding another one
        lv_obj_add_event_cb(obj, action_cb, LV_EVENT_CLICKED, (void *)act);
    }

    ESP_LOGD(TAG, "%s (%s) created/updated", name, cls);
    return true;
}
