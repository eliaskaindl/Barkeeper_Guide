#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "Leds.h"
#include "Scale.h"
#include "recipes.h"
#include "wlan.h"
#include "nvs_flash.h"
#include "webserver.h"
#include "captive_portal.h"
#include <math.h>
#include "esp_wifi.h"

#define USE_SCALE 1

typedef enum
{
    STATE_START = 0,
    STATE_PLACE_GLASS = 1,
    STATE_MENU = 2,
    STATE_ICE_OPTION = 3,
    STATE_POURING = 4,
    STATE_FINISHED = 5,
    STATE_WAIT_REMOVE = 6
} AppState;

AppState current_state = STATE_START;
int selected_drink_idx = 0;
int current_ingredient_idx = 0;
int stable_measurements = 0;
bool force_skip_ingredient = false;
float fake_weight = 0.0f;
float recipe_scale_factor = 1.0f;
extern volatile int cancel_requested;

void setup_hardware(void)
{
    init_matrix();
#if USE_SCALE == 1
    init_scale();

    printf("Fuehre System-Tarieren beim Booten durch...\n");
    scale_auto_tara();
#else
    printf("SIMULATION MODE: Hardware-Initialisierung wird uebersprungen.\n");
#endif
}

void handle_state_start(void)
{
    current_state = STATE_MENU;
}

void handle_state_menu(void)
{
    if (bestellter_drink > 0)
    {
        selected_drink_idx = bestellter_drink - 1;
        bestellter_drink = 0;
        eis_auswahl = 0;
        current_state = STATE_ICE_OPTION;
    }
}

void handle_state_ice_option(void)
{
    if (eis_auswahl > 0)
    {
        if (eis_auswahl == 1)
        {
            recipe_scale_factor = 1.0f;
            printf("Option 'Ohne Eis' gewaehlt (Faktor 1.0).\n");
        }
        else if (eis_auswahl == 2)
        {
            recipe_scale_factor = 0.8f;
            printf("Option 'Mit Eis' gewaehlt (Faktor 0.8).\n");
        }

        eis_auswahl = 0;
        current_state = STATE_PLACE_GLASS;
    }
}

void handle_state_place_glass(void)
{
#if USE_SCALE == 1
    float weight = scale_get_weight_gram();
    web_current_weight = weight;

    static int glass_stable_cnt = 0;
    static float last_glass_weight = 0.0f;

    if (weight > 40.0f)
    {
        if (fabsf(weight - last_glass_weight) < 2.0f)
        {
            glass_stable_cnt++;
            if (glass_stable_cnt >= 80) // 800 ms komplett ruhiger Stand
            {
                glass_stable_cnt = 0;
                last_glass_weight = 0.0f;
                printf("Glas stabil erkannt (%.1fg)! Tariere...\n", weight);

                scale_tara();
                printf("Tariert! Starte Mix-Vorgang...\n");

                current_ingredient_idx = 0;
                stable_measurements = 0;
                force_skip_ingredient = false;
                current_state = STATE_POURING;
            }
        }
        else
        {
            glass_stable_cnt = 0;
            last_glass_weight = weight;
        }
    }
    else
    {
        glass_stable_cnt = 0;
        last_glass_weight = 0.0f;
    }
#else
    static int sim_wait_counter = 0;
    sim_wait_counter++;

    if (sim_wait_counter > 200 || skip_requested == 1)
    {
        printf("SIMULATION: Glas fiktiv erkannt! Starte Mix-Vorgang...\n");
        fake_weight = 0.0f;
        current_ingredient_idx = 0;
        stable_measurements = 0;
        current_state = STATE_POURING;

        skip_requested = 0;
        sim_wait_counter = 0;
    }
#endif
}

void handle_state_pouring(void)
{
    Drink *current_drink = &drinks[selected_drink_idx];
    Ingredient *current_ing = &current_drink->ingredients[current_ingredient_idx];
    float target = current_ing->target_weight * recipe_scale_factor;

#if USE_SCALE == 1
    float weight = scale_get_weight_gram();
#else
    fake_weight += 0.15f;
    float weight = fake_weight;
#endif

    web_current_weight = weight;

    // LED-Ring alle 50 ms (20 Hz) aktualisieren, um unnoetige Stromspitzen zu vermeiden
    static int led_update_cnt = 0;
    if (++led_update_cnt >= 5)
    {
        led_update_cnt = 0;
        led_set_progress(weight, target, current_ing->r, current_ing->g, current_ing->b);
    }

    if (weight >= target || force_skip_ingredient)
    {
        stable_measurements++;
        // 15 Durchlaeufe (150 ms) stabil ueber Zielgewicht (oder sofort bei Web-Skip)
        if (stable_measurements >= 15 || force_skip_ingredient)
        {
            force_skip_ingredient = false;
            stable_measurements = 0;
            clear_led();

            printf("Zutat %s fertig!\n", current_ing->name);
            vTaskDelay(pdMS_TO_TICKS(1000));
            current_ingredient_idx++;

            if (current_ingredient_idx >= current_drink->num_ingredients)
            {
                current_state = STATE_FINISHED;
            }
            else
            {
#if USE_SCALE == 1
                scale_tara(); // Fuer die naechste Zutat wieder auf 0.0 g tarieren
#else
                fake_weight = 0.0f;
#endif
                vTaskDelay(pdMS_TO_TICKS(500));
            }
        }
    }
    else
    {
        stable_measurements = 0;
    }
}

void handle_state_finished(void)
{
    printf("Drink fertig! Bitte entnehmen.\n");

#if USE_SCALE == 1
    led_set_progress(100, 100, 0, 255, 0);
    vTaskDelay(pdMS_TO_TICKS(3000));
    clear_led();
#else
    vTaskDelay(pdMS_TO_TICKS(1000));
#endif

    current_state = STATE_WAIT_REMOVE;
}

void handle_state_wait_remove(void)
{
#if USE_SCALE == 1
    float current_weight = scale_get_weight_gram();
    web_current_weight = current_weight;

    // Glas wurde mit auf 0.0 g tariert -> beim Abnehmen faellt das Gewicht deutlich ins Minus
    static int remove_detect_cnt = 0;
    if (current_weight < -25.0f)
    {
        remove_detect_cnt++;
        if (remove_detect_cnt >= 15)
        {
            remove_detect_cnt = 0;
            printf("Glas entfernt. System setzt sich zurueck...\n");
            vTaskDelay(pdMS_TO_TICKS(1500));

            scale_tara(); // Waage wieder fuer den naechsten Kunden auf 0.0 g nullen
            current_ingredient_idx = 0;
            current_state = STATE_MENU;
        }
    }
    else
    {
        remove_detect_cnt = 0;
    }
#else
    static int sim_remove_counter = 0;
    sim_remove_counter++;

    if (sim_remove_counter > 400 || skip_requested == 1)
    {
        printf("SIMULATION: Glas fiktiv entnommen. Zurueck zum Menue...\n");

        fake_weight = 0.0f;
        skip_requested = 0;
        sim_remove_counter = 0;
        eis_auswahl = 0;
        bestellter_drink = 0;
        current_ingredient_idx = 0;

        current_state = STATE_MENU;
    }
#endif
}

void app_main(void)
{
    nvs_flash_init();
    start_wlan_hotspot();
    esp_wifi_set_max_tx_power(40); // Begrenzt Sendeleistung auf 10 dBm (halbiert ADC-Stoerimpulse)
    start_webserver();
    setup_hardware();
    xTaskCreate(dns_server_task, "dns_server", 4096, NULL, 4, NULL);

    while (1)
    {
        aktueller_status = current_state;

        snprintf(web_drink_name, sizeof(web_drink_name), "%s", drinks[selected_drink_idx].name);
        snprintf(web_ing_name, sizeof(web_ing_name), "%s", drinks[selected_drink_idx].ingredients[current_ingredient_idx].name);
        web_target_weight = drinks[selected_drink_idx].ingredients[current_ingredient_idx].target_weight * recipe_scale_factor;

        // Skip-Logik für Web-Interface (funktioniert jetzt sowohl mit Waage als auch in Simulation)
        if (skip_requested == 1)
        {
            skip_requested = 0;
            if (current_state == STATE_PLACE_GLASS)
            {
#if USE_SCALE == 1
                scale_tara();
#endif
                current_state = STATE_POURING;
                current_ingredient_idx = 0;
                stable_measurements = 0;
                fake_weight = 0.0f;
            }
            else if (current_state == STATE_POURING)
            {
#if USE_SCALE == 1
                force_skip_ingredient = true;
#else
                fake_weight = web_target_weight;
#endif
            }
            else if (current_state == STATE_FINISHED)
            {
                current_state = STATE_WAIT_REMOVE;
            }
            else if (current_state == STATE_WAIT_REMOVE)
            {
#if USE_SCALE == 1
                scale_tara();
#endif
                current_state = STATE_MENU;
                current_ingredient_idx = 0;
                fake_weight = 0.0f;
            }
        }

        // Harter Abbruch durch Web-Interface
        if (cancel_requested == 1)
        {
            cancel_requested = 0;
            printf("NOT-AUS: Vorgang durch Web-Interface abgebrochen!\n");

            clear_led();
            recipe_scale_factor = 1.0f;
            fake_weight = 0.0f;
            current_ingredient_idx = 0;
            stable_measurements = 0;
            force_skip_ingredient = false;
            eis_auswahl = 0;
            bestellter_drink = 0;

#if USE_SCALE == 1
            scale_tara();
#endif
            current_state = STATE_MENU;
        }

        switch (current_state)
        {
        case STATE_START:
            handle_state_start();
            break;
        case STATE_PLACE_GLASS:
            handle_state_place_glass();
            break;
        case STATE_MENU:
            handle_state_menu();
            break;
        case STATE_ICE_OPTION:
            handle_state_ice_option();
            break;
        case STATE_POURING:
            handle_state_pouring();
            break;
        case STATE_FINISHED:
            handle_state_finished();
            break;
        case STATE_WAIT_REMOVE:
            handle_state_wait_remove();
            break;
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}