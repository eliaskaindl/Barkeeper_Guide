#include "Scale.h"
#include "esp_adc/adc_oneshot.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rom/ets_sys.h"
#include <stdio.h>
#include <stdarg.h>
#include "esp_log.h"
#include <math.h>

void __real_esp_log_writev(esp_log_level_t level, const char *tag, const char *format, va_list args);

void __wrap_esp_log_writev(esp_log_level_t level, const char *tag, const char *format, va_list args)
{
    __real_esp_log_writev(level, tag, format, args);
}

#define SCALE_ADC_UNIT ADC_UNIT_1
#define SCALE_ADC_CHANNEL ADC_CHANNEL_3
#define OVERSAMPLING_SAMPLES 64
#define SAMPLE_DELAY_US 30

const float SCALE_FACTOR = 2.236f;

static adc_oneshot_unit_handle_t adc1_handle = NULL;
static int32_t adc_offset = 0;
static float filtered_weight = 0.0f;
static bool filter_initialized = false;
static float med_buf[5] = {0.0f};
static int med_idx = 0;
long dynamic_point_zero = 0;

void init_scale()
{
    adc_oneshot_unit_init_cfg_t init_config = {
        .unit_id = SCALE_ADC_UNIT,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_config, &adc1_handle));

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
        return 0;
    }

    int64_t sum = 0;
    int valid_samples = 0;
    int raw_sample = 0;

    for (int i = 0; i < OVERSAMPLING_SAMPLES; i++)
    {
        if (adc_oneshot_read(adc1_handle, SCALE_ADC_CHANNEL, &raw_sample) == ESP_OK)
        {
            sum += raw_sample;
            valid_samples++;
        }
        ets_delay_us(SAMPLE_DELAY_US);
    }

    if (valid_samples == 0)
    {
        return 0;
    }

    return (int32_t)(sum / valid_samples);
}

static float get_median5(void)
{
    float sorted[5];
    for (int i = 0; i < 5; i++)
    {
        sorted[i] = med_buf[i];
    }
    for (int i = 0; i < 4; i++)
    {
        for (int j = i + 1; j < 5; j++)
        {
            if (sorted[j] < sorted[i])
            {
                float tmp = sorted[i];
                sorted[i] = sorted[j];
                sorted[j] = tmp;
            }
        }
    }
    return sorted[2];
}

void scale_tara()
{
    printf("Kalibrierung laeuft... Bitte Waage nicht beruehren!\n");
    int64_t sum = 0;
    int valid_measurements = 0;

    for (int i = 0; i < 25; i++)
    {
        int32_t raw_value = scale_read_raw();
        if (raw_value > 0)
        {
            sum += raw_value;
            valid_measurements++;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    adc_offset = (valid_measurements > 0) ? (int32_t)(sum / valid_measurements) : 0;
    dynamic_point_zero = (long)adc_offset;
    filtered_weight = 0.0f;
    filter_initialized = false;
    for (int i = 0; i < 5; i++)
    {
        med_buf[i] = 0.0f;
    }
    med_idx = 0;

    printf("Waage erfolgreich genullt auf ADC-Wert: %ld\n", (long)adc_offset);
}

void scale_auto_tara()
{
    scale_tara();
}

float scale_get_weight_gram()
{
    int32_t raw_avg = scale_read_raw();
    if (raw_avg == 0)
    {
        return 0.0f;
    }

    float current_weight = ((float)(raw_avg - adc_offset)) / SCALE_FACTOR;

    if (!filter_initialized)
    {
        for (int i = 0; i < 5; i++)
        {
            med_buf[i] = current_weight;
        }
        filtered_weight = current_weight;
        filter_initialized = true;
    }
    else
    {
        med_buf[med_idx] = current_weight;
        med_idx = (med_idx + 1) % 5;
        float clean_weight = get_median5();

        // Adaptiver Tiefpass: Schnelles Nachziehen bei Glas aufstellen/abnehmen (> 18 g), sonst starke Glättung
        if (fabsf(clean_weight - filtered_weight) > 18.0f)
        {
            filtered_weight = (0.50f * clean_weight) + (0.50f * filtered_weight);
        }
        else
        {
            filtered_weight = (0.06f * clean_weight) + (0.94f * filtered_weight);
        }
    }
    // Nullpunkt-Totzone gegen Restrauschen im Leerlauf
    if (fabsf(filtered_weight) < 2.5f)
    {
        return 0.0f;
    }
    return filtered_weight;
}
