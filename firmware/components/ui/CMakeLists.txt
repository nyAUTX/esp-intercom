idf_component_register(
    SRCS "ui.c" "ui_settings.c" "img_sbahn_80.c" "img_airplane_22.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES net transit lwip esp_timer heap
    EMBED_FILES "fonts/Montserrat-Medium.ttf")
