#include "Scale.h"
#include "esp_adc/adc_oneshot.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rom/ets_sys.h"
#include <stdio.h>
#include "driver/gpio.h"
#include <stdarg.h>
#include "esp_log.h"

void __real_esp_log_writev(esp_log_level_t level, const char *tag, const char *format, va_list args);

void __wrap_esp_log_writev(esp_log_level_t level, const char *tag, const char *format, va_list args)
{
    __real_esp_log_writev(level, tag, format, args);
}

// =========================================================================
// HARDWARE & KALIBRIERUNGS-KONFIGURATION (ESP32-C3)
// =========================================================================
// ADC1 Kanäle am ESP32-C3:
// GPIO 0 -> ADC_CHANNEL_0
// GPIO 1 -> ADC_CHANNEL_1
// GPIO 2 -> ADC_CHANNEL_2
// GPIO 3 -> ADC_CHANNEL_3
// GPIO 4 -> ADC_CHANNEL_4
#define SCALE_ADC_UNIT ADC_UNIT_1
#define SCALE_ADC_CHANNEL ADC_CHANNEL_3 // Signal 'amp_out' an U14 Pin 5 (IO3)

// Anzahl der Einzelmessungen pro Lesevorgang (Oversampling gegen Rauschen)
#define OVERSAMPLING_SAMPLES 128

// Kalibrierungsfaktor (ADC-Rohwert-Änderung pro Gramm):
// - Aktuelle Wägezelle (ca. 1.56 mV/g): Startwert ~ 2.08f
// - 5-kg-Wägezelle (ca. 0.31 mV/g):     Startwert ~ 0.42f
const float SCALE_FACTOR = 2.236f;
// =========================================================================

static adc_oneshot_unit_handle_t adc1_handle = NULL;
long dynamic_point_zero = 0;

void init_scale()
{
    // 1. ADC1 Unit initialisieren
    adc_oneshot_unit_init_cfg_t init_config = {
        .unit_id = SCALE_ADC_UNIT,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_config, &adc1_handle));

    // 2. ADC-Kanal konfigurieren (12 Bit Auflösung, 12 dB Dämpfung für vollen Spannungsbereich)
    adc_oneshot_chan_cfg_t config = {
        .bitwidth = ADC_BITWIDTH_DEFAULT,
        .atten = ADC_ATTEN_DB_12,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc1_handle, SCALE_ADC_CHANNEL, &config));

    printf("Analog-Waage (ADC1 Kanal %d) erfolgreich initialisiert.\n", SCALE_ADC_CHANNEL);
}

int32_t scale_read_raw()
{
    if (adc1_handle == NULL)
    {
        return 0; // Fehler: init_scale() wurde nicht aufgerufen
    }

    int64_t sum = 0;
    int valid_samples = 0;
    int raw_sample = 0;

    // Oversampling: 128 schnelle ADC-Messungen mitteln, um Rauschen zu unterdrücken
    for (int i = 0; i < OVERSAMPLING_SAMPLES; i++)
    {
        if (adc_oneshot_read(adc1_handle, SCALE_ADC_CHANNEL, &raw_sample) == ESP_OK)
        {
            sum += raw_sample;
            valid_samples++;
        }
        ets_delay_us(50); // Kurze Pause (50 us) zwischen den Samples für bessere Störunterdrückung
    }

    if (valid_samples == 0)
    {
        return 0;
    }

    return (int32_t)(sum / valid_samples);
}

void scale_auto_tara()
{
    printf("Kalibrierung läuft... Bitte Waage nicht berühren!\n");
    int64_t sum = 0;
    int valid_measurement = 0;

    for (int i = 0; i < 20; i++)
    {
        int32_t raw_value = scale_read_raw();
        if (raw_value > 0)
        {
            sum += raw_value;
            valid_measurement++;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }

    if (valid_measurement > 0)
    {
        dynamic_point_zero = (long)(sum / valid_measurement);
    }
    else
    {
        dynamic_point_zero = 0;
    }

    printf("Waage erfolgreich genullt auf ADC-Wert: %ld\n", dynamic_point_zero);
}

float scale_get_weight_gram()
{
    int64_t sum = 0;
    int valid_measurement = 0;

    // 5 gemittelte Blöcke (insgesamt 5 x 128 = 640 ADC-Messungen)
    for (int i = 0; i < 5; i++)
    {
        int32_t raw_value = scale_read_raw();
        if (raw_value > 0)
        {
            sum += raw_value;
            valid_measurement++;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }

    if (valid_measurement == 0)
    {
        return 0.0f;
    }

    long averaged_raw_value = (long)(sum / valid_measurement);
    long difference = averaged_raw_value - dynamic_point_zero;

    float weight_g = (float)difference / SCALE_FACTOR;

    // Stabilisierungs-Filter (Totzone um 0 g für ruhige Anzeige)
    if (weight_g > -1.0f && weight_g < 1.0f)
    {
        weight_g = 0.0f;
    }

    return weight_g;
}

void scale_tara()
{
    printf("Waage wird tariert... Bitte nicht berühren!\n");
    int64_t sum = 0;
    int valid_measurement = 0;

    for (int i = 0; i < 10; i++)
    {
        int32_t raw_value = scale_read_raw();
        if (raw_value > 0)
        {
            sum += raw_value;
            valid_measurement++;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }

    if (valid_measurement > 0)
    {
        dynamic_point_zero = (long)(sum / valid_measurement);
        printf("Neu tariert auf ADC-Wert: %ld\n", dynamic_point_zero);
    }
    else
    {
        printf("Fehler: Tarieren fehlgeschlagen (keine stabilen Werte).\n");
    }
}

void scale_debug_print_all_adc()
{
    adc_oneshot_chan_cfg_t cfg = {
        .bitwidth = ADC_BITWIDTH_DEFAULT,
        .atten = ADC_ATTEN_DB_12,
    };
    int raw[5] = {0};
    for (int ch = 0; ch < 5; ch++)
    {
        adc_oneshot_config_channel(adc1_handle, (adc_channel_t)ch, &cfg);
        adc_oneshot_read(adc1_handle, (adc_channel_t)ch, &raw[ch]);
    }
    printf("ADC-Scan -> IO0:%d | IO1:%d | IO2:%d | IO3:%d | IO4:%d\n",
           raw[0], raw[1], raw[2], raw[3], raw[4]);
}