/**
 * PDM Mic Audio Streaming — T3902 on nRF52810
 *
 * Streams raw 16-bit PCM binary over RTT channel 1.
 * Debug messages on RTT channel 0.
 *
 * T3902 config: SELECT=LOW → RIGHT channel → sample on RISING edge
 */

#include <stdint.h>
#include <stdbool.h>
#include "nrf.h"
#include "nrf_gpio.h"
#include "nrfx_pdm.h"
#include "SEGGER_RTT.h"
#include "app_error.h"

/* ------------------------------------------------------------------ */
/* Pin definitions (matches charger PCB schematic)                     */
/* ------------------------------------------------------------------ */
#define PDM_CLK_PIN      7   /* P0.07 */
#define PDM_DATA_PIN     8   /* P0.08 */
#define PDM_SELECT_PIN   6   /* P0.06  LOW = RIGHT channel (T3902) */

/* ------------------------------------------------------------------ */
/* PDM config                                                          */
/* ------------------------------------------------------------------ */
#define PDM_BUF_SIZE     256          /* samples per callback */
#define WARMUP_BLOCKS    6            /* discard first ~20 ms of startup noise */

/* ------------------------------------------------------------------ */
/* RTT channel 1 — binary audio output (4 KB buffer)                   */
/* ------------------------------------------------------------------ */
#define RTT_AUDIO_CH     1
static char m_rtt_audio_buf[4096];

/* ------------------------------------------------------------------ */
/* PDM double-buffer                                                   */
/* ------------------------------------------------------------------ */
static int16_t  m_pdm_buf[2][PDM_BUF_SIZE];
static uint8_t  m_buf_idx    = 0;
static volatile uint32_t m_total_bufs = 0;

/* ------------------------------------------------------------------ */
/* PDM event handler (ISR context)                                     */
/* ------------------------------------------------------------------ */
static void pdm_handler(nrfx_pdm_evt_t const *p_evt)
{
    if (p_evt->buffer_requested)
    {
        m_buf_idx ^= 1;
        nrfx_pdm_buffer_set(m_pdm_buf[m_buf_idx], PDM_BUF_SIZE);
    }

    if (p_evt->buffer_released != NULL)
    {
        m_total_bufs++;
        if (m_total_bufs <= WARMUP_BLOCKS)
        {
            return;
        }

        /* Write raw 16-bit PCM binary to RTT channel 1 */
        SEGGER_RTT_Write(RTT_AUDIO_CH, p_evt->buffer_released,
                         PDM_BUF_SIZE * sizeof(int16_t));
    }
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */
int main(void)
{
    /* --- RTT channel 1: binary audio ------------------------------ */
    SEGGER_RTT_ConfigUpBuffer(RTT_AUDIO_CH, "Audio",
                              m_rtt_audio_buf, sizeof(m_rtt_audio_buf),
                              SEGGER_RTT_MODE_NO_BLOCK_SKIP);

    SEGGER_RTT_printf(0, "Firmware started.\n");

    /* --- T3902 SELECT pin: LOW = RIGHT channel -------------------- */
    nrf_gpio_cfg_output(PDM_SELECT_PIN);
    nrf_gpio_pin_clear(PDM_SELECT_PIN);

    /* --- PDM init ------------------------------------------------- */
    nrfx_pdm_config_t cfg = NRFX_PDM_DEFAULT_CONFIG(PDM_CLK_PIN,
                                                      PDM_DATA_PIN);
    cfg.mode       = NRF_PDM_MODE_MONO;
    cfg.edge       = NRF_PDM_EDGE_LEFTRISING;
    cfg.clock_freq = NRF_PDM_FREQ_1032K;
    cfg.gain_l     = 0x50;
    cfg.gain_r     = 0x50;

    ret_code_t err = nrfx_pdm_init(&cfg, pdm_handler);
    SEGGER_RTT_printf(0, "PDM init: %d\n", err);

    err = nrfx_pdm_start();
    SEGGER_RTT_printf(0, "PDM start: %d\n", err);

    SEGGER_RTT_printf(0, "Streaming audio on RTT ch1...\n");

    /* --- Main loop: ISR handles everything ------------------------ */
    for (;;)
    {
        __WFE();
    }
}
