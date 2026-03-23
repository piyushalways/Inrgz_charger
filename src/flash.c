/**
 * flash.c — Sensor data circular buffer + BLE bulk transfer
 *
 * Layout:
 *   Page 39 (0x27000): metadata — sequential 4-byte words, each = write_idx.
 *                       Blank = 0xFFFFFFFF. Scan forward to find last valid.
 *   Pages 40-47 (0x28000-0x2FFFF): 4096 x 8-byte sensor records.
 *
 * Write uses nrf_fstorage_sd (SoftDevice-safe async writes).
 * Metadata uses nrfx_nvmc direct writes (fast, single-word updates).
 */

#include "flash.h"
#include "ble_svc.h"
#include "app_config.h"

#include "nrf_fstorage.h"
#include "nrf_fstorage_sd.h"
#include "nrfx_nvmc.h"
#include "nrf_pwr_mgmt.h"
#include "app_error.h"
#include "nrf_log.h"

/* Callbacks defined in main.c */
extern void app_on_flash_transfer_done(void);

/* -------------------------------------------------------------------------
 * Flash layout constants
 * ---------------------------------------------------------------------- */
#define SLOT_ADDR(i)    (FLASH_DATA_START_ADDR + (uint32_t)(i) * FLASH_RECORD_SIZE)
#define PAGE_OF_SLOT(i) (FLASH_DATA_FIRST_PAGE + (uint32_t)(i) / FLASH_RECORDS_PER_PAGE)
#define PAGE_ADDR(pg)   ((uint32_t)(pg) * FLASH_PAGE_SIZE)

/* Metadata: 4-byte words in page 39 */
#define META_SLOTS_MAX  (FLASH_PAGE_SIZE / 4u)   /* 1024 slots */
#define META_ADDR(j)    (FLASH_META_ADDR + (uint32_t)(j) * 4u)
#define META_BLANK      0xFFFFFFFFu

/* -------------------------------------------------------------------------
 * State
 * ---------------------------------------------------------------------- */
static uint32_t g_write_idx = 0u;   /* next slot to write (0-4095, wraps) */
static uint32_t g_sync_idx  = 0u;   /* last synced slot */
static uint32_t g_meta_slot = 0u;   /* next free metadata slot */

/* Bulk transfer state */
static uint32_t g_tx_read_idx = 0u; /* slot being sent */
static uint16_t g_tx_conn_handle = 0xFFFFu;
static bool     g_tx_active = false;

/* -------------------------------------------------------------------------
 * fstorage instance
 * ---------------------------------------------------------------------- */
static void fstorage_evt_handler(nrf_fstorage_evt_t * p_evt)
{
    if (p_evt->result != NRF_SUCCESS) {
        NRF_LOG_ERROR("[FLASH] fstorage error 0x%08x addr=0x%08x",
                      p_evt->result, p_evt->addr);
    }
}

NRF_FSTORAGE_DEF(nrf_fstorage_t m_fs) =
{
    .evt_handler = fstorage_evt_handler,
    .start_addr  = FLASH_DATA_START_ADDR,
    .end_addr    = FLASH_DATA_END_ADDR - 1u,
};

/* Wait for pending fstorage operations to complete (with timeout) */
static bool flash_wait(void)
{
    uint32_t retries = 0u;
    while (nrf_fstorage_is_busy(&m_fs)) {
        (void)nrf_pwr_mgmt_run();
        if (++retries > 1000u) {
            NRF_LOG_ERROR("[FLASH] flash_wait timeout — giving up");
            return false;
        }
    }
    return true;
}

/* -------------------------------------------------------------------------
 * Metadata helpers
 * ---------------------------------------------------------------------- */
static uint32_t meta_read(uint32_t slot)
{
    return *(volatile const uint32_t *)META_ADDR(slot);
}

static void meta_write(uint32_t slot, uint32_t val)
{
    nrfx_nvmc_word_write(META_ADDR(slot), val);
    while (!nrfx_nvmc_write_done_check()) { /* wait ~85 µs */ }
}

static void meta_erase_page(void)
{
    /* Use nrfx_nvmc directly — metadata page outside fstorage range */
    (void)nrfx_nvmc_page_erase(FLASH_META_ADDR);
    while (!nrfx_nvmc_write_done_check()) { /* wait ~21 ms */ }
    g_meta_slot = 0u;
}

/* Save write_idx + sync_idx packed into one 32-bit word:
 * upper 16 bits = write_idx, lower 16 bits = sync_idx */
static void meta_save(void)
{
    if (g_meta_slot >= META_SLOTS_MAX) {
        /* Page full — erase and restart */
        meta_erase_page();
    }
    uint32_t packed = ((g_write_idx & 0xFFFFu) << 16u) | (g_sync_idx & 0xFFFFu);
    meta_write(g_meta_slot, packed);
    g_meta_slot++;
}

/* -------------------------------------------------------------------------
 * Scan functions
 * ---------------------------------------------------------------------- */

/* Find last valid metadata entry → restores write_idx and sync_idx */
static void meta_scan(void)
{
    g_write_idx = 0u;
    g_sync_idx  = 0u;
    g_meta_slot = 0u;
    for (uint32_t i = 0u; i < META_SLOTS_MAX; i++) {
        uint32_t val = meta_read(i);
        if (val == META_BLANK) {
            g_meta_slot = i;
            return;
        }
        g_write_idx = (val >> 16u) & 0xFFFFu;
        g_sync_idx  = val & 0xFFFFu;
    }
    /* All slots used — wrap happened, erase */
    meta_erase_page();
}

/* Scan data pages: advance write_idx past occupied records */
static void data_scan(void)
{
    /* Start from recovered write_idx and skip forward over occupied slots */
    for (uint32_t i = 0u; i < FLASH_RECORD_COUNT_MAX; i++) {
        uint32_t slot = (g_write_idx + i) % FLASH_RECORD_COUNT_MAX;
        /* Check if slot is blank (all 0xFF) */
        const uint32_t * p = (const uint32_t *)SLOT_ADDR(slot);
        if (p[0] == 0xFFFFFFFFu && p[1] == 0xFFFFFFFFu) {
            g_write_idx = slot;
            return;
        }
    }
    /* All slots occupied — buffer full, start over */
    g_write_idx = 0u;
}

/* -------------------------------------------------------------------------
 * Public API — init
 * ---------------------------------------------------------------------- */
void flash_init(void)
{
    APP_ERROR_CHECK(nrf_fstorage_init(&m_fs, &nrf_fstorage_sd, NULL));
    meta_scan();   /* recovers both write_idx and sync_idx from packed metadata */

    /* Validate recovered indices — corrupted metadata could give garbage */
    if (g_write_idx >= FLASH_RECORD_COUNT_MAX || g_sync_idx >= FLASH_RECORD_COUNT_MAX) {
        NRF_LOG_WARNING("[FLASH] metadata corrupted (write=%u sync=%u) — resetting",
                        g_write_idx, g_sync_idx);
        g_write_idx = 0u;
        g_sync_idx  = 0u;
    }

    data_scan();   /* adjusts write_idx forward past any extra records */
    NRF_LOG_INFO("[FLASH] ---- init ----");
    NRF_LOG_INFO("[FLASH] write=%u (0x%08x)  sync=%u (0x%08x)  unsynced=%u",
                 g_write_idx, SLOT_ADDR(g_write_idx),
                 g_sync_idx,  SLOT_ADDR(g_sync_idx),
                 flash_record_count());
    NRF_LOG_INFO("[FLASH] meta_slot=%u (0x%08x)", g_meta_slot, META_ADDR(g_meta_slot));
}

/* -------------------------------------------------------------------------
 * Public API — write record
 * ---------------------------------------------------------------------- */
void flash_write_record(const sensor_record_t * p_rec)
{
    uint32_t slot = g_write_idx;
    uint32_t addr = SLOT_ADDR(slot);

    /* If this slot is the first on a page, erase the page first */
    if ((slot % FLASH_RECORDS_PER_PAGE) == 0u) {
        uint32_t page = PAGE_OF_SLOT(slot);
        uint32_t page_start_slot = (page - FLASH_DATA_FIRST_PAGE) * FLASH_RECORDS_PER_PAGE;
        uint32_t page_end_slot   = page_start_slot + FLASH_RECORDS_PER_PAGE;

        /* If sync_idx is on this page, those records are lost (buffer full) */
        if (g_sync_idx >= page_start_slot && g_sync_idx < page_end_slot &&
            g_sync_idx != g_write_idx) {
            g_sync_idx = page_end_slot % FLASH_RECORD_COUNT_MAX;
            NRF_LOG_WARNING("[FLASH] sync jumped to %u — old records lost (buffer full)",
                            g_sync_idx);
        }

        ret_code_t err = nrf_fstorage_erase(&m_fs, PAGE_ADDR(page), 1u, NULL);
        if (err != NRF_SUCCESS) {
            NRF_LOG_ERROR("[FLASH] erase failed 0x%08x page=%u — skipping write", err, page);
            return;
        }
        flash_wait();
    }

    /* Write 8-byte record */
    ret_code_t err = nrf_fstorage_write(&m_fs, addr, p_rec,
                                         FLASH_RECORD_SIZE, NULL);
    if (err != NRF_SUCCESS) {
        NRF_LOG_ERROR("[FLASH] write failed 0x%08x addr=0x%08x — skipping", err, addr);
        return;  /* don't advance write_idx — retry at same slot next tick */
    }

    /* Advance write pointer */
    g_write_idx = (slot + 1u) % FLASH_RECORD_COUNT_MAX;
    NRF_LOG_INFO("[FLASH] wrote slot=%-4u addr=0x%08x  write=%u sync=%u unsynced=%u",
                 slot, addr, g_write_idx, g_sync_idx, flash_record_count());

    /* Save metadata after every write — 85µs NVMC, 1024 slots = ~17h before page erase */
    flash_wait();
    meta_save();
}

/* -------------------------------------------------------------------------
 * Public API — record count (unsynced records)
 * ---------------------------------------------------------------------- */
uint32_t flash_record_count(void)
{
    if (g_write_idx >= g_sync_idx) {
        return g_write_idx - g_sync_idx;
    }
    return FLASH_RECORD_COUNT_MAX - g_sync_idx + g_write_idx;
}

/* -------------------------------------------------------------------------
 * Public API — bulk BLE transfer
 * ---------------------------------------------------------------------- */
void flash_start_transfer(uint16_t conn_handle)
{
    g_tx_conn_handle = conn_handle;
    g_tx_read_idx    = g_sync_idx;
    g_tx_active      = true;
    NRF_LOG_INFO("[FLASH] ---- transfer start ----");
    NRF_LOG_INFO("[FLASH] sync=%u  write=%u  unsynced=%u records",
                 g_sync_idx, g_write_idx, flash_record_count());
}

void flash_send_next(void)
{
    if (!g_tx_active) { return; }

    uint32_t remaining = 0u;
    if (g_write_idx >= g_tx_read_idx) {
        remaining = g_write_idx - g_tx_read_idx;
    } else {
        remaining = FLASH_RECORD_COUNT_MAX - g_tx_read_idx + g_write_idx;
    }

    if (remaining == 0u) {
        /* Transfer complete */
        g_tx_active = false;
        g_sync_idx  = g_write_idx;
        flash_wait();
        meta_save();
        app_on_flash_transfer_done();
        NRF_LOG_INFO("[FLASH] ---- transfer done ----");
        NRF_LOG_INFO("[FLASH] sync updated to %u (0x%08x)", g_sync_idx, SLOT_ADDR(g_sync_idx));
        return;
    }

    /* Pack up to FLASH_TX_RECORDS_PER_PKT records into a notification */
    uint32_t batch = remaining;
    if (batch > FLASH_TX_RECORDS_PER_PKT) {
        batch = FLASH_TX_RECORDS_PER_PKT;
    }

    static uint8_t tx_buf[FLASH_TX_RECORDS_PER_PKT * FLASH_RECORD_SIZE];
    uint16_t       tx_len = 0u;

    for (uint32_t i = 0u; i < batch; i++) {
        uint32_t addr = SLOT_ADDR(g_tx_read_idx);
        const uint32_t * w = (const uint32_t *)addr;

        /* Skip blank slots — data lost due to power loss before commit */
        if (w[0] == 0xFFFFFFFFu && w[1] == 0xFFFFFFFFu) {
            NRF_LOG_WARNING("[FLASH] skip blank slot %u", g_tx_read_idx);
            g_tx_read_idx = (g_tx_read_idx + 1u) % FLASH_RECORD_COUNT_MAX;
            continue;
        }

        const uint8_t * p = (const uint8_t *)addr;
        for (uint32_t b = 0u; b < FLASH_RECORD_SIZE; b++) {
            tx_buf[tx_len++] = p[b];
        }
        g_tx_read_idx = (g_tx_read_idx + 1u) % FLASH_RECORD_COUNT_MAX;
    }

    /* Only notify if we have actual data */
    if (tx_len > 0u) {
        NRF_LOG_INFO("[FLASH] TX %u bytes:", tx_len);
        NRF_LOG_HEXDUMP_INFO(tx_buf, tx_len);
        ble_svc_flash_notify_record(tx_buf, tx_len);
    }
}
