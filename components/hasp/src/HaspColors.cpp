#include "HaspColors.hpp"
#include "Hasp.hpp"  // Complete definition of Hasp

#include <cstdlib>
#include <cstring>
#include <strings.h>

static const char *TAG = "COLR";

// HTML color names
static const struct
{
    const char *name;
    uint32_t rgb;
} named_colors[] = {
    { "black", 0x000000 },
    { "white", 0xFFFFFF },
    { "red", 0xFF0000 },
    { "green", 0x008000 },
    { "lime", 0x00FF00 },
    { "blue", 0x0000FF },
    { "yellow", 0xFFFF00 },
    { "orange", 0xFFA500 },
    { "purple", 0x800080 },
    { "magenta", 0xFF00FF },
    { "fuchsia", 0xFF00FF },
    { "cyan", 0x00FFFF },
    { "aqua", 0x00FFFF },
    { "pink", 0xFFC0CB },
    { "brown", 0xA52A2A },
    { "gray", 0x808080 },
    { "grey", 0x808080 },
    { "silver", 0xC0C0C0 },
    { "maroon", 0x800000 },
    { "navy", 0x000080 },
    { "olive", 0x808000 },
    { "teal", 0x008080 },
    { "gold", 0xFFD700 },
    { "violet", 0xEE82EE },
    { "indigo", 0x4B0082 },
    { "crimson", 0xDC143C },
    { "coral", 0xFF7F50 },
    { "salmon", 0xFA8072 },
    { "turquoise", 0x40E0D0 },
    { "skyblue", 0x87CEEB },
    { "darkgray", 0xA9A9A9 },
    { "darkgrey", 0xA9A9A9 },
    { "lightgray", 0xD3D3D3 },
    { "lightgrey", 0xD3D3D3 },
};

HaspColors::HaspColors(Hasp &parent) : parent(parent)
{}

bool HaspColors::fromJson(JsonVariantConst value, lv_color_t &color) const
{
    if (!value.is<const char *>())
        return false;

    const char *str = value.as<const char *>();

    if (str[0] != '#') {
        for (const auto &named : named_colors) {
            if (strcasecmp(str, named.name) == 0) {
                color = lv_color_hex(named.rgb);
                return true;
            }
        }
        return false;
    }

    char *end;
    unsigned long rgb = strtoul(str + 1, &end, 16);

    if (*end != '\0' || end == str + 1 || rgb > 0xFFFFFF)
        return false;

    // "#RGB" is short for "#RRGGBB"
    color = strlen(str) == 4 ? lv_color_hex3(rgb) : lv_color_hex(rgb);
    return true;
}

void HaspColors::toJson(lv_color_t color, JsonVariant value) const
{
    char buffer[8];
    uint32_t rgb = lv_color_to_u32(color) & 0xFFFFFF;
    snprintf(buffer, sizeof(buffer), "#%06X", (unsigned int)rgb);

    value.set(buffer);
}