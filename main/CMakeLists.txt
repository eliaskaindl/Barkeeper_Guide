idf_component_register(SRCS "captive_portal.c" "webserver.c" "wlan.c" "recipes.c" "barkeeperguide_main.c" "lcd1602.c" "Button.c" "Leds.c" "Scale.c" 
                       INCLUDE_DIRS "." 
                       REQUIRES esp_adc driver esp_wifi esp_netif esp_event nvs_flash esp_http_server lwip esp_timer log json console joltwallet__littlefs espressif__mdns espressif__led_strip
)