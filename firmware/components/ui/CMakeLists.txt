idf_component_register(
    SRCS "ui.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES net transit lwip esp_timer
    EMBED_FILES "fonts/Montserrat-Medium.ttf")
