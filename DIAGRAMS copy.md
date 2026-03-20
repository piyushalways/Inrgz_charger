# DUSQ Smart Charger — System Diagrams

> VS Code: open preview with **Ctrl + Shift + V**

---

## 1 — Physical World → Software Layers

*Read top-to-bottom: physical events enter at the top, software decisions come out at the bottom.*

```mermaid
graph TB
    subgraph PHYS ["PHYSICAL WORLD"]
        Ph_Lid["Lid magnet<br/>opens / closes"]
        Ph_USB["USB cable<br/>plug / unplug"]
        Ph_Sound["Ambient sound<br/>airborne pressure"]
        Ph_Light["Ambient light<br/>lux level"]
        Ph_Volt["Battery & temp<br/>analog voltages"]
    end

    subgraph PINS ["nRF52810 I/O PINS"]
        Pi_Hall["P0.28  Hall sensor<br/>pull-up  LOW = closed"]
        Pi_USB["P0.30  USB detect<br/>no-pull  HIGH = present"]
        Pi_PDM["P0.07 PDM CLK<br/>P0.08 PDM DIN"]
        Pi_I2C["P0.26 SDA<br/>P0.27 SCL  400 kHz"]
        Pi_AIN["P0.29 AIN5  temp<br/>P0.31 AIN7  batt"]
    end

    subgraph PERIPH ["nRF52810 PERIPHERALS"]
        Pe_GPIOTE["GPIOTE PORT<br/>toggle sense  low-power wake"]
        Pe_PDM["PDM peripheral<br/>buf = 512 x int16<br/>ISR fires on full"]
        Pe_TWI["TWI0  400 kHz<br/>APDS9306 addr 0x52"]
        Pe_ADC["SAADC 10-bit<br/>ch0 AIN5  ch1 AIN7<br/>gain = 1/6  Vref = 0.6V"]
    end

    subgraph EVTS ["EVENT FLAGS   g_events   nrf_atomic_u32_t"]
        Ev_HU["bit0 EVT_HALL_CHANGE<br/>bit1 EVT_USB_CHANGE"]
        Ev_SEN["bit2 EVT_SENSOR_TICK<br/>bit3 EVT_MIC_START<br/>bit10 EVT_MIC_DONE"]
        Ev_TMR["bit4 EVT_BLE_ADV_TIMEOUT<br/>bit5 EVT_HAPTIC_TICK<br/>bit8 EVT_AUTH_TIMEOUT<br/>bit9 EVT_LED_OFF<br/>bit11 EVT_BOOST_OFF"]
        Ev_BLE["bit6 EVT_BLE_WRITE<br/>bit7 EVT_FLASH_TX"]
    end

    subgraph SW ["STATE MACHINE + MODULE CALLS"]
        SM["state_machine_process<br/>SLOW_ADV / FAST_ADV<br/>CONNECTED / AUTHENTICATED<br/>FLASH_TRANSFER"]
        Out_IO["io.c<br/>P0.17 BOOST_EN<br/>P0.22-24 RGB LED<br/>P0.13 PWM haptic"]
        Out_FL["flash.c<br/>sensor_record_t 8B<br/>pages 40-47 @ 0x28000"]
        Out_BLE["ble_svc.c<br/>notify lux / dB / batt<br/>176B record burst"]
    end

    Ph_Lid --> Pi_Hall
    Ph_USB --> Pi_USB
    Ph_Sound --> Pi_PDM
    Ph_Light --> Pi_I2C
    Ph_Volt --> Pi_AIN

    Pi_Hall --> Pe_GPIOTE
    Pi_USB --> Pe_GPIOTE
    Pi_PDM --> Pe_PDM
    Pi_I2C --> Pe_TWI
    Pi_AIN --> Pe_ADC

    Pe_GPIOTE -->|"nrf_atomic_u32_or"| Ev_HU
    Pe_PDM -->|"ISR: compute_db done"| Ev_SEN
    RTC1_N["RTC1  app_timer<br/>7 virtual timers<br/>55s / 60s / 30s..."] --> Ev_SEN
    RTC1_N --> Ev_TMR
    SD_BLE_N["SoftDevice<br/>BLE write event"] --> Ev_BLE

    Ev_HU --> SM
    Ev_SEN --> SM
    Ev_TMR --> SM
    Ev_BLE --> SM

    SM --> Out_IO
    SM --> Out_FL
    SM --> Out_BLE
```

---

## 2 — Boot Sequence

*Exact init order with real register values and addresses.*

```mermaid
flowchart TD
    A(["Power-on / Reset"]) --> B["NRF_LOG_INIT<br/>timestamp source = NRF_RTC1->COUNTER"]
    B --> C["APP_SCHED_INIT<br/>queue depth = 16  max event = 4 B"]
    C --> D["timers_init<br/>7 x app_timer_create on RTC1"]
    D --> E["io_init<br/>VBAT_EN P0.15 HIGH  VBUS_EN P0.16 HIGH<br/>BOOST_EN P0.17 LOW  LEDs P0.22-24 HIGH<br/>GPIOTE: P0.28 toggle+pull  P0.30 toggle+nopull"]
    E --> F["flash_init<br/>meta_scan page 39 @ 0x27000 -> g_write_idx<br/>data_scan pages 40-47 @ 0x28000 -> first blank slot<br/>LOG: write / sync / unsynced counts"]
    F --> G["sensors_init<br/>SAADC: ch0 AIN5  ch1 AIN7  gain 1/6  Vref 0.6V<br/>TWI0 P0.26/27 -> APDS9306 0x52 write ALS_EN=0x02<br/>PDM P0.07/08  buf = 512 x int16"]
    G --> H["ble_svc_init<br/>sd_ble_enable -> RAM from 0x200023D8<br/>base UUID 23D1BCEA-5F78-2315-DEEF-...<br/>5 services  ADV name = DUSQ-Charger"]
    H --> I["wdt_init<br/>timeout = 5000 ms<br/>PAUSE_SLEEP_HALT"]
    I --> J["start m_sensor_timer<br/>60 000 ms REPEATING"]
    J --> K["start m_mic_start_timer<br/>55 000 ms ONE-SHOT"]
    K --> L{"io_hall_is_closed ?<br/>P0.28 == LOW"}
    L -->|"YES — lid closed"| M["P0.17 BOOST_EN HIGH<br/>start m_boost_off_timer 7 200 000 ms"]
    L -->|"NO — lid open"| N["P0.17 BOOST_EN LOW"]
    M --> O["enter_slow_adv<br/>ADV_INTERVAL = 2000 ms<br/>state = SYS_SLOW_ADV"]
    N --> O
    O --> P(["Main Event Loop"])
```

---

## 3 — System State Machine

*All 7 states with entry actions and exact trigger conditions.*

```mermaid
stateDiagram-v2
    [*] --> SYS_INIT

    SYS_INIT --> SYS_SLOW_ADV : boot complete

    note right of SYS_SLOW_ADV
        ADV interval: 2000 ms
        sensor + flash cycle running
        idle power: ~5 uA avg
    end note

    SYS_SLOW_ADV --> SYS_FAST_ADV : EVT_HALL_CHANGE or EVT_USB_CHANGE
    SYS_FAST_ADV --> SYS_SLOW_ADV : EVT_BLE_ADV_TIMEOUT 10 s

    note right of SYS_FAST_ADV
        ADV interval: 40 ms
        window: 10 s max
    end note

    SYS_SLOW_ADV --> SYS_CONNECTED : phone connects
    SYS_FAST_ADV --> SYS_CONNECTED : phone connects

    note right of SYS_CONNECTED
        start auth_timer 30 s
        MTU negotiated: 185 B
        DLE negotiated: 251 B
        conn interval: 100-200 ms
    end note

    SYS_CONNECTED --> SYS_AUTHENTICATED : write AuthPIN 00 00 00 00 00 00
    SYS_CONNECTED --> SYS_SLOW_ADV : EVT_AUTH_TIMEOUT 30 s -> disconnect

    note right of SYS_AUTHENTICATED
        auth_timer stopped
        sensor notify enabled
        haptic control enabled
    end note

    SYS_AUTHENTICATED --> SYS_FLASH_TRANSFER : phone writes Transfer char 0x152A

    note right of SYS_FLASH_TRANSFER
        22 records per BLE notify
        176 B payload per packet
        sync_idx advances per batch
    end note

    SYS_FLASH_TRANSFER --> SYS_AUTHENTICATED : all records sent
    SYS_AUTHENTICATED --> SYS_SLOW_ADV : BLE disconnected
    SYS_FLASH_TRANSFER --> SYS_SLOW_ADV : BLE disconnected

    SYS_SLOW_ADV --> SYS_ERROR : app_error_fault_handler
    SYS_FAST_ADV --> SYS_ERROR : app_error_fault_handler
    SYS_CONNECTED --> SYS_ERROR : app_error_fault_handler
    SYS_AUTHENTICATED --> SYS_ERROR : app_error_fault_handler

    note right of SYS_ERROR
        WDT fires after 5 s
        (does NOT tick during WFI)
    end note

    SYS_ERROR --> [*] : WDT reset
```

---

## 4 — Sensor Signal Chain

*Four parallel pipelines: raw physics to packed 8-byte flash record.*

```mermaid
flowchart LR
    subgraph TEMP ["Temperature  MCP9700  via SAADC ch0"]
        T1["P0.29<br/>AIN5"] --> T2["SAADC<br/>10-bit<br/>code 0-1023"] --> T3["V_mv =<br/>code x 3600<br/>/ 1024"] --> T4["T_C =<br/>V_mv - 500<br/>/ 10"] --> T5["int8_t<br/>-40 to +125 C<br/>0x7F = error"]
    end

    subgraph BATT ["Battery Voltage  via SAADC ch1"]
        B1["P0.31<br/>AIN7"] --> B2["SAADC<br/>10-bit<br/>code 0-1023"] --> B3["V_pin =<br/>code x 3600<br/>/ 1024"] --> B4["V_batt =<br/>V_pin x 2<br/>1:2 divider"] --> B5["pct =<br/>V_batt - 3300<br/>/ 9"]
    end

    subgraph LIGHT ["Light  APDS9306-065  via TWI0"]
        L1["P0.26/27<br/>SDA/SCL"] --> L2["TWI0<br/>0x52<br/>write 0x00=0x02<br/>ALS enable"] --> L3["read<br/>reg 0x0D<br/>3 bytes"] --> L4["raw20 =<br/>b0 | b1<<8<br/>| b2<<16<br/>lux = raw20>>4"] --> L5["uint16_t<br/>lux<br/>0xFFFF = error"]
    end

    subgraph SOUND ["Sound  PDM microphone"]
        S1["P0.07 CLK<br/>P0.08 DIN"] --> S2["PDM<br/>ISR fill<br/>512 x int16"] --> S3["DC =<br/>sum / 512<br/>remove bias"] --> S4["MAV =<br/>sum|s-DC|<br/>/ 512"] --> S5["dB =<br/>floor log2 MAV<br/>x 6"] --> S6["uint8_t<br/>dB<br/>0 = silence"]
    end

    T5 --> REC["sensor_record_t<br/>timestamp  u32  4B<br/>temp       i8   1B<br/>dB         u8   1B<br/>lux        u16  2B<br/>total = 8 bytes"]
    B5 --> REC
    L5 --> REC
    S6 --> REC

    REC --> FLASH_W["flash_write_record<br/>slot = g_write_idx<br/>addr = 0x28000 + idx x 8"]
    REC --> BLE_N["ble_svc_notify_sensor<br/>lux U16 + dB U8<br/>batt% U8  if authenticated"]
```

---

## 5 — BLE Services Architecture

*All 5 services and 15 characteristics with sizes and permissions.*

```mermaid
graph LR
    PHONE["Phone App<br/>MTU = 185 B<br/>DLE = 251 B<br/>interval 100-200 ms<br/>name: DUSQ-Charger"]

    PHONE <-->|"step 1: connect"| A_SVC

    subgraph A_SVC ["Auth Service  0x1523"]
        A1["AuthPIN  0x1524<br/>Write + Notify  6 B<br/>send 6 x 0x00 to unlock"]
    end

    subgraph SE_SVC ["Sensor Service  0x1525"]
        SE1["Lux  0x1526<br/>Notify  2 B"]
        SE2["dB  0x1527<br/>Notify  1 B"]
        SE3["Status  0x1530<br/>Read + Notify  10 B"]
    end

    subgraph FL_SVC ["Flash Service  0x1528"]
        FL1["Count  0x1529<br/>Read  2 B<br/>unsynced record count"]
        FL2["Transfer  0x152A<br/>Write  1 B<br/>trigger bulk download"]
        FL3["Records  0x152B<br/>Notify  176 B<br/>22 records x 8 B per pkt"]
        FL4["TimeSync  0x152C<br/>Write  4 B<br/>set epoch timestamp"]
    end

    subgraph HA_SVC ["Haptic Service  0x152D"]
        HA1["Control  0x152E<br/>Write  1 B<br/>0x01 start  0x00 stop"]
        HA2["Status  0x152F<br/>Read + Notify  1 B"]
        HA3["Intensity  0x1531<br/>Write  1 B<br/>0-100 percent"]
        HA4["Timer  0x1532<br/>Write  4 B<br/>duration ms"]
    end

    subgraph BA_SVC ["Battery Service  0x180F  SIG standard"]
        BA1["Level  0x2A19<br/>Notify  1 B<br/>0-100 percent"]
    end

    A_SVC -->|"step 2: auth<br/>unlocks all"| SE_SVC
    A_SVC -->|"step 2: auth"| FL_SVC
    A_SVC -->|"step 2: auth"| HA_SVC
    A_SVC --> BA_SVC
```

---

## 6 — Flash Memory Layout + Circular Buffer

*From physical address map to the ring buffer logic and async commit chain.*

```mermaid
graph TB
    subgraph ADDRMAP ["nRF52810 Flash Address Map"]
        M_SD["0x00000 - 0x18FFF<br/>SoftDevice S112 v7.2.0<br/>100 KB  read-only"]
        M_APP["0x19000 - 0x26FFF<br/>Application code<br/>56 KB"]
        M_META["0x27000 - 0x27FFF  Page 39<br/>Metadata  NVMC direct writes<br/>1024 x 4B words  crash-recovery index"]
        M_DATA["0x28000 - 0x2FFFF  Pages 40-47<br/>Sensor records  fstorage_sd async<br/>8 pages x 512 records x 8 B = 32 KB = 4096 slots max"]
        M_SD --- M_APP --- M_META --- M_DATA
    end

    subgraph RING ["Ring Buffer — 4096 Slots"]
        R_W["g_write_idx  0-4095<br/>next slot to write<br/>saved to meta on page boundary"]
        R_S["g_sync_idx  0-4095<br/>last slot downloaded to phone<br/>advances on transfer done"]
        R_C["Unsynced count<br/>write >= sync:  write - sync<br/>write less than sync wrapped:  4096 - sync + write"]
        R_W -.-> R_C
        R_S -.-> R_C
    end

    subgraph COMMIT ["Write Commit Chain"]
        C1["flash_write_record<br/>called from sensor tick"] --> C2["nrf_fstorage_write 8B<br/>queued in SD buffer<br/>returns immediately"]
        C2 --> C3["sd_app_evt_wait<br/>CPU sleeps  WDT paused"]
        C3 --> C4["SoftDevice wakes<br/>commits fstorage queue<br/>to flash hardware"]
        C4 --> C5["fstorage_evt_handler<br/>data physically written<br/>power-safe from here"]
        C4 -->|"every 512 records<br/>page boundary"| C6["flash_wait sync<br/>NVMC meta_save<br/>4B word -> 0x27000"]
    end

    M_META -->|"boot: meta_scan<br/>restore g_write_idx"| R_W
    M_DATA -->|"boot: data_scan<br/>find first blank slot"| R_W
    R_C -->|"flash_send_next<br/>22 rec x 8B = 176B pkt"| R_S
```

---

## 7 — Main Event Loop — All 12 Event Handlers

*One full iteration: WDT feed to sleep, with every event flag and its action.*

```mermaid
graph TB
    LOOP_TOP(["loop iteration start"]) --> WDT_F["nrf_drv_wdt_channel_feed<br/>reset 5 s WDT counter"]
    WDT_F --> SCHED_E["app_sched_execute<br/>drain deferred callbacks"]
    SCHED_E --> FETCH_E["evts = nrf_atomic_u32_and_fetch_clear<br/>atomically read + clear g_events"]
    FETCH_E --> CHK_E{"evts != 0 ?"}
    CHK_E -->|"yes"| SM_P["state_machine_process evts<br/>check each bit in turn"]
    CHK_E -->|"no"| FLUSH_L
    SM_P --> FLUSH_L["NRF_LOG_FLUSH<br/>drain RTT ring buffer"]
    FLUSH_L --> SLEEP_L["nrf_pwr_mgmt_run<br/>sd_app_evt_wait  WFI<br/>WDT does NOT tick during sleep"]
    SLEEP_L -->|"any wake source sets bit<br/>nrf_atomic_u32_or g_events"| LOOP_TOP

    SM_P --> H0["bit0  EVT_HALL_CHANGE<br/>hall closed? -> BOOST_EN HIGH  boost_timer 7200s<br/>hall open?   -> BOOST_EN LOW  stop timer<br/>led_show_battery_level<br/>if adv state -> enter_fast_adv 40ms"]

    SM_P --> H1["bit1  EVT_USB_CHANGE<br/>led_show_battery_level<br/>if adv state -> enter_fast_adv 40ms"]

    SM_P --> H2["bit2  EVT_SENSOR_TICK  every 60s<br/>boot_seconds += 60<br/>sensors_read_all -> temp dB lux<br/>flash_write_record 8B<br/>if authenticated -> ble_svc_notify_sensor<br/>restart m_mic_start_timer 55s"]

    SM_P --> H3["bit3  EVT_MIC_START  at t=55s<br/>nrfx_pdm_start<br/>P0.07/08 armed<br/>ISR fills 512 int16 buf"]

    SM_P --> H4["bit4  EVT_BLE_ADV_TIMEOUT  10s<br/>if FAST_ADV -> enter_slow_adv<br/>ADV_INTERVAL = 2000 ms"]

    SM_P --> H5["bit5  EVT_HAPTIC_TICK<br/>io_haptic_stop  PWM duty 0<br/>ble_svc_haptic_notify_status 0x00"]

    SM_P --> H6["bit6  EVT_BLE_WRITE<br/>ble_svc_notify_status<br/>10-byte status packet to phone"]

    SM_P --> H7["bit7  EVT_FLASH_TX<br/>if FLASH_TRANSFER state:<br/>flash_send_next<br/>22 records x 8B = 176B notify"]

    SM_P --> H8["bit8  EVT_AUTH_TIMEOUT  30s<br/>ble_svc_disconnect<br/>state -> SYS_SLOW_ADV"]

    SM_P --> H9["bit9  EVT_LED_OFF  5s<br/>io_led_all_off<br/>P0.22-24 all HIGH"]

    SM_P --> H10["bit10  EVT_MIC_DONE<br/>dB stored in m_pdm_db<br/>consumed at next SENSOR_TICK"]

    SM_P --> H11["bit11  EVT_BOOST_OFF  7200s<br/>io_boost_enable false<br/>P0.17 LOW  2h auto-off"]
```
