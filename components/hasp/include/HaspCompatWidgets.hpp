#pragma once

#include <ArduinoJson.h>
#include <string>

#include "lvgl.h"

class Hasp;

// Shared helpers implemented in HaspCompat.cpp
std::string compat_convert_icons(const char *text);
const lv_font_t *compat_font_for_size(Hasp &hasp, int size);

// Widget support implemented in HaspCompatWidgets.cpp
const char *compat_class_name(const char *obj);                       // classic name -> canonical class, or nullptr
lv_obj_t *compat_create_widget(const char *cls, lv_obj_t *parent);    // nullptr if unsupported
lv_obj_t *compat_content_parent(lv_obj_t *container, JsonObjectConst json);  // tab / tile / window content child parent
bool compat_is_range_widget(const char *cls);

/** Applies the widget specific properties. `created` is true only the first time the object is built. */
void compat_setup_widget(
    Hasp &hasp, const char *cls, lv_obj_t *obj, JsonObjectConst json, lv_obj_t *page, int page_id, bool created);

/** `text` handling for the widgets where it is not a plain label (button, checkbox, dropdown, ...). */
bool compat_set_text(const char *cls, lv_obj_t *obj, const char *text);
