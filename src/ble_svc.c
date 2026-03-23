/**
 * ble_svc.c — BLE service layer
 *
 * Services:
 *   Auth     (0x1523): auth char (W+Notify)
 *   Sensor   (0x1525): lux (Notify), dB (Notify), status (R+Notify)
 *   Flash    (0x1528): count (R), transfer (W), record (Notify), timesync (W)
 *   Haptic   (0x152D): control (W), status (R+Notify), intensity (W), timer (W)
 *   Battery  (0x180F): standard BAS
 */

#include "ble_svc.h"
#include "ble_config.h"
#include "app_config.h"
#include "sensors.h"
#include "flash.h"
#include "io.h"

#include "ble.h"
#include "ble_hci.h"
#include "ble_srv_common.h"
#include "ble_advdata.h"
#include "ble_conn_params.h"
#include "ble_conn_state.h"
#include "nrf_sdh.h"
#include "nrf_sdh_ble.h"
#include "nrf_sdh_soc.h"
#include "nrf_ble_gatt.h"
#include "ble_bas.h"
#include "app_error.h"
#include "app_timer.h"
#include "nrf_log.h"

/* Callbacks implemented in main.c */
extern void app_on_ble_connected(uint16_t conn_handle);
extern void app_on_ble_authenticated(void);
extern void app_on_ble_disconnected(void);
extern void app_on_flash_transfer_start(void);
extern void app_on_flash_transfer_done(void);
extern void app_on_time_sync(uint32_t epoch);
extern void app_on_haptic_manual(bool on);
extern void app_on_haptic_countdown(uint32_t duration_s);
extern void app_on_haptic_cancel(void);

/* -------------------------------------------------------------------------
 * Module state
 * ---------------------------------------------------------------------- */
static uint16_t m_conn_handle = BLE_CONN_HANDLE_INVALID;
static uint8_t  m_uuid_type;
static uint8_t  m_adv_handle = BLE_GAP_ADV_SET_HANDLE_NOT_SET;
static bool     m_authenticated = false;

/* Advertising encode buffers — static, reused for slow/fast */
static uint8_t m_adv_buf[BLE_GAP_ADV_SET_DATA_SIZE_MAX];
static uint8_t m_sr_buf[BLE_GAP_ADV_SET_DATA_SIZE_MAX];

static ble_gap_adv_data_t m_adv_data = {
    .adv_data      = { .p_data = m_adv_buf, .len = 0 },
    .scan_rsp_data = { .p_data = m_sr_buf,  .len = 0 },
};

/* -------------------------------------------------------------------------
 * Service + characteristic handles
 * ---------------------------------------------------------------------- */
static uint16_t m_auth_svc_handle;
static uint16_t m_sensor_svc_handle;
static uint16_t m_flash_svc_handle;
static uint16_t m_haptic_svc_handle;

static ble_gatts_char_handles_t m_auth_char_handles;
static ble_gatts_char_handles_t m_lux_char_handles;
static ble_gatts_char_handles_t m_db_char_handles;
static ble_gatts_char_handles_t m_temp_char_handles;
static ble_gatts_char_handles_t m_status_char_handles;
static ble_gatts_char_handles_t m_count_char_handles;
static ble_gatts_char_handles_t m_record_char_handles;
static ble_gatts_char_handles_t m_timesync_char_handles;
static ble_gatts_char_handles_t m_haptic_ctl_handles;
static ble_gatts_char_handles_t m_haptic_status_handles;
static ble_gatts_char_handles_t m_haptic_intensity_handles;
static ble_gatts_char_handles_t m_haptic_timer_handles;

/* Haptic stored values */
static uint8_t  m_haptic_intensity = 50u;    /* default 50% */
static uint32_t m_haptic_duration_s = 0u;    /* seconds, 0 = no auto-stop */

/* -------------------------------------------------------------------------
 * SDK modules
 * ---------------------------------------------------------------------- */
NRF_BLE_GATT_DEF(m_gatt);
BLE_BAS_DEF(m_bas);

/* Forward declaration must precede NRF_SDH_BLE_OBSERVER */
static void ble_evt_handler(ble_evt_t const * p_ble_evt, void * p_context);
NRF_SDH_BLE_OBSERVER(m_ble_obs, APP_BLE_OBSERVER_PRIO, ble_evt_handler, NULL);

/* -------------------------------------------------------------------------
 * Characteristic add helper
 * ---------------------------------------------------------------------- */
#define PROP_R    (1u << 1)
#define PROP_W    (1u << 3)
#define PROP_N    (1u << 4)   /* notify */

static ret_code_t char_add(uint16_t                   svc_handle,
                            uint16_t                   uuid_val,
                            uint8_t                    props,
                            uint8_t const            * p_init_val,
                            uint16_t                   init_len,
                            uint16_t                   max_len,
                            ble_gatts_char_handles_t * p_handles)
{
    ble_uuid_t ble_uuid;
    ble_uuid.type = m_uuid_type;
    ble_uuid.uuid = uuid_val;

    ble_gatts_char_md_t char_md = {0};
    char_md.char_props.read           = (props & PROP_R) ? 1u : 0u;
    char_md.char_props.write          = (props & PROP_W) ? 1u : 0u;
    char_md.char_props.write_wo_resp  = 0u;
    char_md.char_props.notify         = (props & PROP_N) ? 1u : 0u;

    ble_gatts_attr_md_t attr_md = {0};
    BLE_GAP_CONN_SEC_MODE_SET_OPEN(&attr_md.read_perm);
    BLE_GAP_CONN_SEC_MODE_SET_OPEN(&attr_md.write_perm);
    attr_md.vloc    = BLE_GATTS_VLOC_STACK;
    attr_md.vlen    = (init_len != max_len) ? 1u : 0u;

    ble_gatts_attr_t attr_char_value = {0};
    attr_char_value.p_uuid    = &ble_uuid;
    attr_char_value.p_attr_md = &attr_md;
    attr_char_value.init_len  = init_len;
    attr_char_value.init_offs = 0;
    attr_char_value.max_len   = max_len;
    attr_char_value.p_value   = (uint8_t *)(uintptr_t)p_init_val;

    /* CCCD for notifiable characteristics */
    ble_gatts_attr_md_t cccd_md = {0};
    if (char_md.char_props.notify) {
        BLE_GAP_CONN_SEC_MODE_SET_OPEN(&cccd_md.read_perm);
        BLE_GAP_CONN_SEC_MODE_SET_OPEN(&cccd_md.write_perm);
        cccd_md.vloc = BLE_GATTS_VLOC_STACK;
        char_md.p_cccd_md = &cccd_md;
    }

    return sd_ble_gatts_characteristic_add(svc_handle,
                                           &char_md,
                                           &attr_char_value,
                                           p_handles);
}

/* -------------------------------------------------------------------------
 * BLE stack init
 * ---------------------------------------------------------------------- */
static void ble_stack_init(void)
{
    APP_ERROR_CHECK(nrf_sdh_enable_request());

    uint32_t ram_start = 0;
    APP_ERROR_CHECK(nrf_sdh_ble_default_cfg_set(APP_BLE_CONN_CFG_TAG, &ram_start));
    APP_ERROR_CHECK(nrf_sdh_ble_enable(&ram_start));

    NRF_LOG_INFO("[BLE] Stack init, RAM start=0x%08x", ram_start);
}

/* -------------------------------------------------------------------------
 * GAP
 * ---------------------------------------------------------------------- */
static void gap_params_init(void)
{
    ble_gap_conn_sec_mode_t sec_mode;
    BLE_GAP_CONN_SEC_MODE_SET_OPEN(&sec_mode);
    APP_ERROR_CHECK(sd_ble_gap_device_name_set(&sec_mode,
                                               (uint8_t const *)BLE_DEVICE_NAME,
                                               sizeof(BLE_DEVICE_NAME) - 1u));

    ble_gap_conn_params_t gap_conn_params = {
        .min_conn_interval = BLE_MIN_CONN_INTERVAL,
        .max_conn_interval = BLE_MAX_CONN_INTERVAL,
        .slave_latency     = BLE_SLAVE_LATENCY,
        .conn_sup_timeout  = BLE_CONN_SUP_TIMEOUT,
    };
    APP_ERROR_CHECK(sd_ble_gap_ppcp_set(&gap_conn_params));
}

/* -------------------------------------------------------------------------
 * GATT
 * ---------------------------------------------------------------------- */
static void gatt_evt_handler(nrf_ble_gatt_t * p_gatt, nrf_ble_gatt_evt_t const * p_evt)
{
    if (p_evt->evt_id == NRF_BLE_GATT_EVT_ATT_MTU_UPDATED) {
        NRF_LOG_INFO("[BLE] MTU updated: %u", p_evt->params.att_mtu_effective);
    }
}

static void gatt_init(void)
{
    APP_ERROR_CHECK(nrf_ble_gatt_init(&m_gatt, gatt_evt_handler));
    APP_ERROR_CHECK(nrf_ble_gatt_att_mtu_periph_set(&m_gatt, BLE_MTU_SIZE));
}

/* -------------------------------------------------------------------------
 * Services
 * ---------------------------------------------------------------------- */
static void services_init(void)
{
    /* Register custom base UUID */
    ble_uuid128_t base = BLE_BASE_UUID;
    APP_ERROR_CHECK(sd_ble_uuid_vs_add(&base, &m_uuid_type));

    ble_uuid_t svc_uuid;
    svc_uuid.type = m_uuid_type;

    static const uint8_t zero2[2] = {0};
    static const uint8_t zero1[1] = {0};

    /* --- Auth Service ---------------------------------------------------- */
    svc_uuid.uuid = UUID_AUTH_SERVICE;
    APP_ERROR_CHECK(sd_ble_gatts_service_add(BLE_GATTS_SRVC_TYPE_PRIMARY,
                                             &svc_uuid, &m_auth_svc_handle));
    APP_ERROR_CHECK(char_add(m_auth_svc_handle, UUID_AUTH_CHAR,
                             PROP_W | PROP_N,
                             zero1, 1u, AUTH_PIN_LEN, &m_auth_char_handles));

    /* --- Sensor Service (0x1525) ----------------------------------------- */
    svc_uuid.uuid = UUID_SENSOR_SERVICE;
    APP_ERROR_CHECK(sd_ble_gatts_service_add(BLE_GATTS_SRVC_TYPE_PRIMARY,
                                             &svc_uuid, &m_sensor_svc_handle));
    APP_ERROR_CHECK(char_add(m_sensor_svc_handle, UUID_LUX_CHAR,
                             PROP_R | PROP_N,
                             zero2, 2u, 2u, &m_lux_char_handles));
    APP_ERROR_CHECK(char_add(m_sensor_svc_handle, UUID_DB_CHAR,
                             PROP_R | PROP_N,
                             zero1, 1u, 1u, &m_db_char_handles));
    APP_ERROR_CHECK(char_add(m_sensor_svc_handle, UUID_TEMP_CHAR,
                             PROP_R | PROP_N,
                             zero1, 1u, 1u, &m_temp_char_handles));

    static uint8_t status_init[10] = {0};
    APP_ERROR_CHECK(char_add(m_sensor_svc_handle, UUID_STATUS_CHAR,
                             PROP_R | PROP_N,
                             status_init, 10u, 10u, &m_status_char_handles));

    /* --- Flash Data Service (0x152A) ------------------------------------- */
    svc_uuid.uuid = UUID_FLASH_SERVICE;
    APP_ERROR_CHECK(sd_ble_gatts_service_add(BLE_GATTS_SRVC_TYPE_PRIMARY,
                                             &svc_uuid, &m_flash_svc_handle));
    APP_ERROR_CHECK(char_add(m_flash_svc_handle, UUID_COUNT_CHAR,
                             PROP_R,
                             zero2, 2u, 2u, &m_count_char_handles));

    static uint8_t record_init[FLASH_TX_RECORDS_PER_PKT * FLASH_RECORD_SIZE];
    APP_ERROR_CHECK(char_add(m_flash_svc_handle, UUID_RECORD_CHAR,
                             PROP_W | PROP_N,
                             record_init,
                             (uint16_t)sizeof(record_init),
                             (uint16_t)sizeof(record_init),
                             &m_record_char_handles));
    APP_ERROR_CHECK(char_add(m_flash_svc_handle, UUID_TIMESYNC_CHAR,
                             PROP_W,
                             zero1, 1u, 4u, &m_timesync_char_handles));

    /* --- Haptic Motor Service (0x152F) ----------------------------------- */
    svc_uuid.uuid = UUID_HAPTIC_SERVICE;
    APP_ERROR_CHECK(sd_ble_gatts_service_add(BLE_GATTS_SRVC_TYPE_PRIMARY,
                                             &svc_uuid, &m_haptic_svc_handle));
    APP_ERROR_CHECK(char_add(m_haptic_svc_handle, UUID_HAPTIC_CTL_CHAR,
                             PROP_W,
                             zero1, 1u, 1u, &m_haptic_ctl_handles));
    APP_ERROR_CHECK(char_add(m_haptic_svc_handle, UUID_HAPTIC_INTENSITY_CHAR,
                             PROP_R | PROP_W,
                             zero1, 1u, 1u, &m_haptic_intensity_handles));
    APP_ERROR_CHECK(char_add(m_haptic_svc_handle, UUID_HAPTIC_TIMER_CHAR,
                             PROP_W,
                             zero1, 1u, 4u, &m_haptic_timer_handles));
    APP_ERROR_CHECK(char_add(m_haptic_svc_handle, UUID_HAPTIC_STATUS_CHAR,
                             PROP_R | PROP_N,
                             zero1, 1u, 1u, &m_haptic_status_handles));

    /* --- Battery Service (standard BAS) ---------------------------------- */
    ble_bas_init_t bas_init = {0};
    bas_init.evt_handler          = NULL;
    bas_init.support_notification = true;
    bas_init.p_report_ref         = NULL;
    bas_init.initial_batt_level   = 50u;
    bas_init.bl_rd_sec            = SEC_OPEN;
    bas_init.bl_cccd_wr_sec       = SEC_OPEN;
    bas_init.bl_report_rd_sec     = SEC_OPEN;
    APP_ERROR_CHECK(ble_bas_init(&m_bas, &bas_init));

    NRF_LOG_INFO("[BLE] Services registered");
}

/* -------------------------------------------------------------------------
 * Connection parameters
 * ---------------------------------------------------------------------- */
static void conn_params_error_handler(uint32_t nrf_error)
{
    APP_ERROR_HANDLER(nrf_error);
}

static void conn_params_init(void)
{
    ble_conn_params_init_t cp_init = {
        .p_conn_params                  = NULL,
        .first_conn_params_update_delay = APP_TIMER_TICKS(BLE_FIRST_CONN_PARAMS_UPDATE_DELAY_MS),
        .next_conn_params_update_delay  = APP_TIMER_TICKS(BLE_NEXT_CONN_PARAMS_UPDATE_DELAY_MS),
        .max_conn_params_update_count   = BLE_MAX_CONN_PARAMS_UPDATE_COUNT,
        .start_on_notify_cccd_handle    = BLE_GATT_HANDLE_INVALID,
        .disconnect_on_fail             = false,
        .evt_handler                    = NULL,
        .error_handler                  = conn_params_error_handler,
    };
    APP_ERROR_CHECK(ble_conn_params_init(&cp_init));
}

/* -------------------------------------------------------------------------
 * Advertising
 * ---------------------------------------------------------------------- */
static void advertising_data_init(void)
{
    /* Build advertising data: flags + device name */
    ble_advdata_t advdata = {0};
    advdata.name_type = BLE_ADVDATA_FULL_NAME;
    advdata.flags     = BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE;

    /* Scan response: custom service UUID */
    ble_uuid_t adv_uuids[1] = {{ .uuid = UUID_AUTH_SERVICE, .type = m_uuid_type }};
    ble_advdata_t srdata = {0};
    ble_advdata_uuid_list_t uuid_list = { .uuid_cnt = 1, .p_uuids = adv_uuids };
    srdata.uuids_complete = uuid_list;

    m_adv_data.adv_data.len      = BLE_GAP_ADV_SET_DATA_SIZE_MAX;
    m_adv_data.scan_rsp_data.len = BLE_GAP_ADV_SET_DATA_SIZE_MAX;
    APP_ERROR_CHECK(ble_advdata_encode(&advdata, m_adv_data.adv_data.p_data,
                                       &m_adv_data.adv_data.len));
    APP_ERROR_CHECK(ble_advdata_encode(&srdata, m_adv_data.scan_rsp_data.p_data,
                                       &m_adv_data.scan_rsp_data.len));
}

static void advertising_start_with_interval(uint32_t interval)
{
    ble_gap_adv_params_t adv_params = {0};
    adv_params.properties.type = BLE_GAP_ADV_TYPE_CONNECTABLE_SCANNABLE_UNDIRECTED;
    adv_params.filter_policy   = BLE_GAP_ADV_FP_ANY;
    adv_params.interval        = interval;
    adv_params.duration        = BLE_GAP_ADV_TIMEOUT_GENERAL_UNLIMITED;
    adv_params.primary_phy     = BLE_GAP_PHY_1MBPS;

    ret_code_t err = sd_ble_gap_adv_set_configure(&m_adv_handle,
                                                   &m_adv_data, &adv_params);
    APP_ERROR_CHECK(err);

    err = sd_ble_gap_adv_start(m_adv_handle, APP_BLE_CONN_CFG_TAG);
    if (err != NRF_ERROR_CONN_COUNT) {
        APP_ERROR_CHECK(err);
    }
}

/* -------------------------------------------------------------------------
 * GATTS write handler
 * ---------------------------------------------------------------------- */
static void on_write(ble_evt_t const * p_ble_evt)
{
    ble_gatts_evt_write_t const * p_write = &p_ble_evt->evt.gatts_evt.params.write;

    /* Auth characteristic */
    if (p_write->handle == m_auth_char_handles.value_handle) {
        if (p_write->len == AUTH_PIN_LEN &&
            memcmp(p_write->data, AUTH_PIN, AUTH_PIN_LEN) == 0) {
            NRF_LOG_INFO("[BLE] Auth OK");
            m_authenticated = true;
            app_on_ble_authenticated();
        } else {
            NRF_LOG_WARNING("[BLE] Auth FAIL tried: %02x %02x %02x BUT expected: 00 00 00",
                p_write->len>0u ? p_write->data[0] : 0xFFu,
                p_write->len>1u ? p_write->data[1] : 0xFFu,
                p_write->len>2u ? p_write->data[2] : 0xFFu);
        }
        return;
    }

    /* TimeSync characteristic — only when authenticated */
    if (p_write->handle == m_timesync_char_handles.value_handle) {
        if (p_write->len >= 4u) {
            uint32_t epoch;
            memcpy(&epoch, p_write->data, 4u);
            app_on_time_sync(epoch);
        }
        return;
    }

    /* Record characteristic — write 0x01 starts bulk transfer */
    if (p_write->handle == m_record_char_handles.value_handle) {
        if (m_authenticated) {
            app_on_flash_transfer_start();
            NRF_LOG_INFO("[BLE] Flash transfer triggered via Record char");
        }
        return;
    }

    /* Haptic control — manual on/off, only when authenticated */
    if (p_write->handle == m_haptic_ctl_handles.value_handle) {
        if (m_authenticated && p_write->len >= 1u) {
            if (p_write->data[0] == 0x01u) {
                app_on_haptic_cancel();  /* cancel any active countdown */
                app_on_haptic_manual(true);
                NRF_LOG_INFO("[BLE] Haptic manual ON intensity=%u%%", m_haptic_intensity);
            } else {
                app_on_haptic_manual(false);
                NRF_LOG_INFO("[BLE] Haptic manual OFF");
            }
        }
        return;
    }

    /* Haptic intensity */
    if (p_write->handle == m_haptic_intensity_handles.value_handle) {
        if (p_write->len >= 1u) {
            m_haptic_intensity = p_write->data[0];
            if (m_haptic_intensity > 100u) { m_haptic_intensity = 100u; }
            NRF_LOG_INFO("[BLE] Haptic intensity set: %u%%", m_haptic_intensity);
        }
        return;
    }

    /* Haptic timer — countdown alarm, starts immediately on write */
    if (p_write->handle == m_haptic_timer_handles.value_handle) {
        if (m_authenticated && p_write->len >= 4u) {
            memcpy(&m_haptic_duration_s, p_write->data, 4u);
            if (m_haptic_duration_s > 86400u) { m_haptic_duration_s = 86400u; }
            if (m_haptic_duration_s > 0u) {
                app_on_haptic_countdown(m_haptic_duration_s);
                ble_svc_haptic_notify_status(2u);
                NRF_LOG_INFO("[BLE] Haptic countdown START %u s", m_haptic_duration_s);
            } else {
                app_on_haptic_cancel();
                ble_svc_haptic_notify_status(0u);
                NRF_LOG_INFO("[BLE] Haptic countdown CANCELLED");
            }
        }
        return;
    }
}

/* -------------------------------------------------------------------------
 * BLE event handler
 * ---------------------------------------------------------------------- */
static void ble_evt_handler(ble_evt_t const * p_ble_evt, void * p_context)
{
    (void)p_context;

    switch (p_ble_evt->header.evt_id)
    {
        case BLE_GAP_EVT_CONNECTED:
            m_conn_handle   = p_ble_evt->evt.gap_evt.conn_handle;
            m_authenticated = false;
            app_on_ble_connected(m_conn_handle);
            NRF_LOG_INFO("[BLE] Connected handle=0x%04x", m_conn_handle);
            break;

        case BLE_GAP_EVT_DISCONNECTED:
            m_conn_handle   = BLE_CONN_HANDLE_INVALID;
            m_authenticated = false;
            app_on_ble_disconnected();
            NRF_LOG_INFO("[BLE] Disconnected reason=0x%02x",
                         p_ble_evt->evt.gap_evt.params.disconnected.reason);
            break;

        case BLE_GAP_EVT_PHY_UPDATE_REQUEST:
        {
            ble_gap_phys_t phys = { .rx_phys = BLE_GAP_PHY_AUTO,
                                    .tx_phys = BLE_GAP_PHY_AUTO };
            (void)sd_ble_gap_phy_update(p_ble_evt->evt.gap_evt.conn_handle, &phys);
            break;
        }

        case BLE_GATTS_EVT_WRITE:
            on_write(p_ble_evt);
            break;

        case BLE_GATTS_EVT_HVN_TX_COMPLETE:
            /* Flash bulk transfer: notify main loop to send next batch */
            app_evt_set(EVT_FLASH_TX);
            break;

        case BLE_GAP_EVT_SEC_PARAMS_REQUEST:
            /* No pairing — reject */
            sd_ble_gap_sec_params_reply(p_ble_evt->evt.gap_evt.conn_handle,
                                        BLE_GAP_SEC_STATUS_PAIRING_NOT_SUPP,
                                        NULL, NULL);
            break;

        case BLE_GATTS_EVT_SYS_ATTR_MISSING:
            sd_ble_gatts_sys_attr_set(m_conn_handle, NULL, 0, 0);
            break;

        default:
            break;
    }
}

/* -------------------------------------------------------------------------
 * Public API — init
 * ---------------------------------------------------------------------- */
void ble_svc_init(void)
{
    NRF_LOG_INFO("[BLE]  ---- init ----");
    ble_stack_init();
    gap_params_init();
    gatt_init();
    services_init();
    conn_params_init();
    advertising_data_init();
    NRF_LOG_INFO("[BLE] Init complete");
}

/* -------------------------------------------------------------------------
 * Public API — advertising
 * ---------------------------------------------------------------------- */
void ble_svc_advertising_start_slow(void)
{
    (void)sd_ble_gap_adv_stop(m_adv_handle);
    advertising_start_with_interval(BLE_ADV_INTERVAL_SLOW);
    NRF_LOG_INFO("[BLE] Adv SLOW");
}

void ble_svc_advertising_start_fast(void)
{
    (void)sd_ble_gap_adv_stop(m_adv_handle);
    advertising_start_with_interval(BLE_ADV_INTERVAL_FAST);
    NRF_LOG_INFO("[BLE] Adv FAST");
}

void ble_svc_advertising_stop(void)
{
    (void)sd_ble_gap_adv_stop(m_adv_handle);
}

/* -------------------------------------------------------------------------
 * Public API — status queries
 * ---------------------------------------------------------------------- */
bool ble_svc_is_authenticated(void)
{
    return m_authenticated;
}

uint16_t ble_svc_conn_handle(void)
{
    return m_conn_handle;
}

void ble_svc_disconnect(void)
{
    if (m_conn_handle != BLE_CONN_HANDLE_INVALID) {
        (void)sd_ble_gap_disconnect(m_conn_handle,
                                    BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    }
}

/* -------------------------------------------------------------------------
 * Notify helper
 * ---------------------------------------------------------------------- */
static bool notify_enabled(uint16_t cccd_handle)
{
    if (m_conn_handle == BLE_CONN_HANDLE_INVALID) {
        return false;
    }
    uint8_t  cccd_val[2];
    uint16_t cccd_len = sizeof(cccd_val);
    ble_gatts_value_t val = {
        .len     = cccd_len,
        .offset  = 0,
        .p_value = cccd_val,
    };
    if (sd_ble_gatts_value_get(m_conn_handle, cccd_handle, &val) != NRF_SUCCESS) {
        return false;
    }
    return ble_srv_is_notification_enabled(cccd_val);
}

static void notify_u8(uint16_t value_handle, uint16_t cccd_handle, uint8_t val)
{
    if (!notify_enabled(cccd_handle)) { return; }
    uint16_t len = 1u;
    ble_gatts_hvx_params_t hvx = {
        .handle = value_handle,
        .type   = BLE_GATT_HVX_NOTIFICATION,
        .offset = 0,
        .p_len  = &len,
        .p_data = &val,
    };
    (void)sd_ble_gatts_hvx(m_conn_handle, &hvx);
}

static void notify_u16(uint16_t value_handle, uint16_t cccd_handle, uint16_t val)
{
    if (!notify_enabled(cccd_handle)) { return; }
    uint8_t  buf[2] = { (uint8_t)(val), (uint8_t)(val >> 8u) };
    uint16_t len = 2u;
    ble_gatts_hvx_params_t hvx = {
        .handle = value_handle,
        .type   = BLE_GATT_HVX_NOTIFICATION,
        .offset = 0,
        .p_len  = &len,
        .p_data = buf,
    };
    (void)sd_ble_gatts_hvx(m_conn_handle, &hvx);
}

static void notify_buf(uint16_t value_handle, uint16_t cccd_handle,
                       const uint8_t * p_data, uint16_t len)
{
    if (!notify_enabled(cccd_handle)) { return; }
    uint16_t l = len;
    ble_gatts_hvx_params_t hvx = {
        .handle = value_handle,
        .type   = BLE_GATT_HVX_NOTIFICATION,
        .offset = 0,
        .p_len  = &l,
        .p_data = p_data,
    };
    (void)sd_ble_gatts_hvx(m_conn_handle, &hvx);
}

/* -------------------------------------------------------------------------
 * Public API — notifications
 * ---------------------------------------------------------------------- */
void ble_svc_notify_sensor(const sensor_record_t * p_rec, uint8_t batt_pct)
{
    if (m_conn_handle == BLE_CONN_HANDLE_INVALID || !m_authenticated) { return; }
    notify_u16(m_lux_char_handles.value_handle,
               m_lux_char_handles.cccd_handle,
               p_rec->lux);
    notify_u8(m_db_char_handles.value_handle,
              m_db_char_handles.cccd_handle,
              p_rec->db);
    notify_u8(m_temp_char_handles.value_handle,
              m_temp_char_handles.cccd_handle,
              (uint8_t)p_rec->temp);
    ble_bas_battery_level_update(&m_bas, batt_pct, m_conn_handle);
}

void ble_svc_notify_status(void)
{
    if (m_conn_handle == BLE_CONN_HANDLE_INVALID) { return; }

    uint32_t rec_count = flash_record_count();
    uint8_t  buf[10] = {
        (uint8_t)app_sys_state(),
        io_usb_is_connected() ? 1u : 0u,
        io_boost_is_enabled() ? 1u : 0u,
        io_hall_is_closed()   ? 1u : 0u,
        (uint8_t)(rec_count & 0xFFu),
        (uint8_t)((rec_count >> 8u) & 0xFFu),
        sensors_batt_percent(),
        0u,   /* haptic_active — updated by haptic notify */
        0u, 0u,
    };

    /* Update the stored value */
    ble_gatts_value_t val = {
        .len     = sizeof(buf),
        .offset  = 0,
        .p_value = buf,
    };
    (void)sd_ble_gatts_value_set(m_conn_handle, m_status_char_handles.value_handle, &val);

    notify_buf(m_status_char_handles.value_handle,
               m_status_char_handles.cccd_handle,
               buf, sizeof(buf));
}

void ble_svc_flash_notify_record(const uint8_t * p_data, uint16_t len)
{
    if (m_conn_handle == BLE_CONN_HANDLE_INVALID) { return; }
    if (!notify_enabled(m_record_char_handles.cccd_handle)) {
        NRF_LOG_WARNING("[BLE] Records CCCD not enabled — subscribe to 0x152D first");
        return;
    }
    uint16_t l = len;
    ble_gatts_hvx_params_t hvx = {
        .handle = m_record_char_handles.value_handle,
        .type   = BLE_GATT_HVX_NOTIFICATION,
        .offset = 0,
        .p_len  = &l,
        .p_data = p_data,
    };
    (void)sd_ble_gatts_hvx(m_conn_handle, &hvx);
}

void ble_svc_update_flash_count(void)
{
    uint16_t count = (uint16_t)flash_record_count();
    uint8_t buf[2] = { (uint8_t)(count), (uint8_t)(count >> 8u) };
    ble_gatts_value_t val = { .len = 2u, .offset = 0, .p_value = buf };
    (void)sd_ble_gatts_value_set(m_conn_handle,
                                  m_count_char_handles.value_handle, &val);
}

void ble_svc_haptic_notify_status(uint8_t status)
{
    notify_u8(m_haptic_status_handles.value_handle,
              m_haptic_status_handles.cccd_handle,
              status);
}

uint8_t ble_svc_haptic_intensity(void)
{
    return m_haptic_intensity;
}

void ble_svc_bas_update(uint8_t pct)
{
    ble_bas_battery_level_update(&m_bas, pct, m_conn_handle);
}
