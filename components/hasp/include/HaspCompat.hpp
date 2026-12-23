#pragma once

#include <ArduinoJson.h>

#include "utils/HaspParseContext.hpp"

class Hasp;

/**
 * @brief Compatibility layer for the classic openHASP 0.7 `pages.jsonl` format.
 *
 * Classic records look like `{"page":1}` (select/create page), `{"obj":"btn","id":4,"x":5,...}`
 * (object on the current page) and `page 0` = objects shown on every page.
 * `"obj"` is only required to create an object. Updates need just page + id: `{"page":1,"id":4,"text":"Hi"}`.
 * They carry no `"class"` key, which the native parser requires.
 *
 * @return `true` when the record was recognised as classic format (handled, even if only partially),
 *         `false` when it is not a classic record and the native parser should handle it.
 */
bool hasp_compat_is_classic(JsonObjectConst json);

/** Handles one classic record. Must run on the LVGL thread / with the LVGL lock held. */
bool hasp_compat_parse(Hasp &hasp, JsonObjectConst json, HaspParseContext &ctx);
