# DUSQ Smart Charger — System Flow Diagrams

---

## 1 — Module Architecture

```mermaid
graph LR
    ISR["ISR Context<br/>(GPIOTE / RTC1 / PDM)"]
    EVENTS["g_events<br/>nrf_atomic_u32_t"]
    MAIN["main.c<br/>State Machine"]

    ISR -->|"nrf_atomic_u32_or"| EVENTS
    EVENTS -->|"fetch + clear"| MAIN

    MAIN -->|"io_boost_enable<br/>io_led_set<br/>io_haptic_start"| IO["io.c<br/>GPIO · GPIOTE<br/>PWM0 haptic"]
    MAIN -->|"sensors_read_all<br/>sensors_start_mic"| SENS["sensors.c<br/>SAADC · TWI<br/>PDM mic"]
    MAIN -->|"flash_write_record<br/>flash_send_next"| FLASH["flash.c<br/>fstorage_sd<br/>NVMC meta"]
    MAIN -->|"ble_svc_notify_sensor<br/>ble_svc_advertising_start"| BLE["ble_svc.c<br/>5 Services<br/>Auth · DLE · MTU"]

    IO -->|"EVT_HALL_CHANGE<br/>EVT_USB_CHANGE"| EVENTS
    SENS -->|"EVT_MIC_DONE"| EVENTS
    BLE -->|"EVT_BLE_WRITE<br/>EVT_FLASH_TX<br/>app_on_ble_connected"| MAIN
    FLASH -->|"app_on_flash_transfer_done"| MAIN

    APP_TIMER["app_timer<br/>RTC1 virtual timers"] -->|"EVT_SENSOR_TICK<br/>EVT_MIC_START<br/>EVT_BOOST_OFF<br/>EVT_AUTH_TIMEOUT<br/>EVT_BLE_ADV_TIMEOUT<br/>EVT_HAPTIC_TICK<br/>EVT_LED_OFF"| EVENTS
```

---

## 2 — Boot Sequence

```mermaid
flowchart TD
    A([Power On / Reset]) --> B["NRF_LOG_INIT<br/>NRF_LOG_DEFAULT_BACKENDS_INIT"]
    B --> C["APP_SCHED_INIT"]
    C --> D["timers_init<br/>7 app_timer created"]
    D --> E["io_init<br/>GPIO outputs · GPIOTE · PWM0"]
    E --> F["flash_init<br/>meta_scan + data_scan<br/>restore write_idx"]
    F --> G["sensors_init<br/>SAADC · TWI · PDM"]
    G --> H["ble_svc_init<br/>SD enable · GAP · GATT<br/>5 services · advertising"]
    H --> I["wdt_init<br/>5s timeout · PAUSE_SLEEP_HALT"]
    I --> J["Start m_sensor_timer 60s<br/>Start m_mic_start_timer 55s"]
    J --> K{Lid closed?}
    K -->|Yes| L["BOOST_EN HIGH<br/>boost_timer_reset 7200s"]
    K -->|No| M["BOOST_EN LOW"]
    L --> N["enter_slow_adv<br/>SYS_SLOW_ADV"]
    M --> N
    N --> O(["Main Event Loop"])
```

---

## 3 — System State Machine

```mermaid
stateDiagram-v2
    [*] --> SYS_INIT
    SYS_INIT --> SYS_SLOW_ADV : boot complete

    SYS_SLOW_ADV --> SYS_FAST_ADV : EVT_HALL_CHANGE or EVT_USB_CHANGE
    SYS_FAST_ADV --> SYS_SLOW_ADV : EVT_BLE_ADV_TIMEOUT (10s)
    SYS_FAST_ADV --> SYS_CONNECTED : BLE connected

    SYS_SLOW_ADV --> SYS_CONNECTED : BLE connected
    SYS_CONNECTED --> SYS_AUTHENTICATED : auth OK (correct PIN within 30s)
    SYS_CONNECTED --> SYS_SLOW_ADV : EVT_AUTH_TIMEOUT (30s) → disconnect

    SYS_AUTHENTICATED --> SYS_FLASH_TRANSFER : phone writes Transfer char
    SYS_FLASH_TRANSFER --> SYS_AUTHENTICATED : transfer complete

    SYS_AUTHENTICATED --> SYS_SLOW_ADV : BLE disconnected
    SYS_FLASH_TRANSFER --> SYS_SLOW_ADV : BLE disconnected

    SYS_SLOW_ADV --> SYS_ERROR : app_error_fault_handler
    SYS_FAST_ADV --> SYS_ERROR : app_error_fault_handler
    SYS_CONNECTED --> SYS_ERROR : app_error_fault_handler
    SYS_AUTHENTICATED --> SYS_ERROR : app_error_fault_handler
    SYS_ERROR --> [*] : WDT reset after 5s
```

---

## 4 — Sensor Pipeline (60s cycle)

```mermaid
sequenceDiagram
    participant RTC1 as RTC1<br/>(app_timer)
    participant MAIN as main.c
    participant PDM as PDM mic
    participant SAADC as SAADC
    participant TWI as TWI/APDS9306
    participant FLASH as flash.c
    participant SD as SoftDevice
    participant BLE as BLE Central

    RTC1 ->> MAIN: EVT_MIC_START (t=55s)
    MAIN ->> PDM: nrfx_pdm_start()
    PDM -->> PDM: capture 512 samples (ISR)
    PDM ->> MAIN: EVT_MIC_DONE<br/>compute_db → DC removed → MAV → log2×6

    RTC1 ->> MAIN: EVT_SENSOR_TICK (t=60s)
    MAIN ->> SAADC: saadc_sample_convert ch0 → temp_c
    SAADC -->> MAIN: int8_t temp
    MAIN ->> SAADC: saadc_sample_convert ch1 → batt_mv
    SAADC -->> MAIN: uint16_t batt_mv
    MAIN ->> TWI: reg=0x0D read 3 bytes
    TWI -->> MAIN: uint16_t lux
    MAIN ->> MAIN: pack sensor_record_t<br/>{timestamp, temp, db, lux}

    MAIN ->> FLASH: flash_write_record(&rec)
    FLASH ->> SD: nrf_fstorage_write (queued)
    FLASH -->> MAIN: returns immediately

    alt connected + authenticated
        MAIN ->> BLE: ble_svc_notify_sensor(&rec)
    end

    MAIN ->> RTC1: restart m_mic_start_timer 55s

    SD -->> FLASH: fstorage_evt_handler (committed)
```

---

## 5 — BLE Auth Flow

```mermaid
sequenceDiagram
    participant PHN as Phone
    participant SD as SoftDevice
    participant MAIN as main.c
    participant BLE as ble_svc.c

    PHN ->> SD: BLE connect
    SD ->> MAIN: app_on_ble_connected()
    MAIN ->> MAIN: state → SYS_CONNECTED<br/>start auth_timer 30s

    PHN ->> SD: request MTU=185, DLE=251
    SD ->> BLE: BLE_GATTC_EVT_EXCHANGE_MTU_RSP

    alt PIN correct (6 zero bytes) within 30s
        PHN ->> BLE: write Auth char [00 00 00 00 00 00]
        BLE ->> MAIN: app_on_ble_authenticated()
        MAIN ->> MAIN: state → SYS_AUTHENTICATED<br/>stop auth_timer
        MAIN ->> PHN: notify Status char
    else wrong PIN
        PHN ->> BLE: write Auth char [xx xx xx xx xx xx]
        BLE ->> BLE: NRF_LOG_WARNING Auth FAIL tried: xx...
    else timeout (30s, no correct PIN)
        MAIN ->> MAIN: EVT_AUTH_TIMEOUT
        MAIN ->> SD: ble_svc_disconnect()
        SD ->> PHN: BLE disconnect
        MAIN ->> MAIN: state → SYS_SLOW_ADV
    end

    alt phone requests flash transfer
        PHN ->> BLE: write Transfer char
        BLE ->> MAIN: app_on_flash_transfer_start()
        MAIN ->> MAIN: state → SYS_FLASH_TRANSFER
        loop until all records sent
            MAIN ->> PHN: notify Record char (batch)
            PHN -->> MAIN: EVT_FLASH_TX (HVN_TX_COMPLETE)
        end
        MAIN ->> MAIN: state → SYS_AUTHENTICATED
    end
```

---

## 6 — Flash Write Lifecycle

```mermaid
flowchart TD
    A(["flash_write_record called"]) --> B{First slot<br/>on this page?}
    B -->|Yes| C{Unsynced records<br/>on that page?}
    C -->|No — safe| D["nrf_fstorage_erase<br/>flash_wait until done"]
    C -->|Yes — protected| E["Skip erase<br/>(data would be lost)"]
    B -->|No| E
    D --> F["nrf_fstorage_write 8 bytes<br/>(queued to SD — returns immediately)"]
    E --> F
    F --> G["g_write_idx++<br/>NRF_LOG_DEBUG wrote slot addr"]
    G --> H{write_idx<br/>% 512 == 0?}
    H -->|Yes page boundary| I["flash_wait until write committed<br/>meta_save write_idx to page 39"]
    H -->|No| J(["return to main loop"])
    I --> J

    J --> K["sd_app_evt_wait<br/>(sleep)"]
    K --> L["SoftDevice wakes<br/>commits fstorage queue"]
    L --> M["fstorage_evt_handler<br/>log error if any"]
    M --> N(["Data physically in flash"])
```

---

## 7 — Main Event Loop

```mermaid
flowchart TD
    A(["Enter main loop"]) --> B["nrf_drv_wdt_channel_feed<br/>reset WDT 5s"]
    B --> C["app_sched_execute<br/>drain deferred callbacks"]
    C --> D["evts = atomic fetch+clear g_events"]
    D --> E{evts != 0?}
    E -->|Yes| F["state_machine_process evts"]
    F --> G
    E -->|No| G["NRF_LOG_FLUSH<br/>flush RTT buffer"]
    G --> H["nrf_pwr_mgmt_run<br/>sd_app_evt_wait WFI"]
    H --> I{Wake source?}
    I -->|"RTC1 tick (app_timer)"| J["ISR: nrf_atomic_u32_or g_events"]
    I -->|"GPIOTE (hall / USB)"| J
    I -->|"PDM buffer ready"| J
    I -->|"SD BLE event"| K["SD dispatches BLE handler<br/>(ble_svc.c callbacks)"]
    I -->|"fstorage commit done"| L["fstorage_evt_handler"]
    J --> A
    K --> A
    L --> A
```
