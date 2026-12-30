idf_component_register(
    SRCS "ui.c" "ui_settings.c" "dir_reset.c" "mdi_icons.c" "img_sbahn_80.c" "img_airplane_22.c"
         "img_door_64.c" "img_cityjet_desiro.c" "img_cityjet_doppelstock.c"
         "img_wien_type_u.c" "img_wien_type_x.c" "img_u1_text.c" "img_u2_text.c" "img_o_text.c"
         "img_oebb_logo.c" "img_wl_logo.c"
    INCLUDE_DIRS "include"
    REQUIRES ha_mqtt
    PRIV_REQUIRES net transit lwip esp_timer heap fermax_io nvs_flash ambient ota
    EMBED_FILES "fonts/Montserrat-Medium.ttf" "fonts/materialdesignicons-webfont.ttf")

# LVGL allocator that puts all LVGL memory into PSRAM (CONFIG_LV_USE_CUSTOM_MALLOC).
# It has to live inside the LVGL library itself, because LVGL calls these functions.
idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
target_sources(${lvgl_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/lv_mem_psram.c")
