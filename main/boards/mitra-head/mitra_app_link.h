// Mitra head: Bluetooth LE link for the RoboSketch app (github.com/MeetM0/RoboSketchx, not ours to change).
// Nordic UART Service (the app's default), advertised as "Mitra": RX 6e400002 (write / write without response),
// TX 6e400003 (notify). Moved here from the motion board (firmware/mitra/ble.py, removed 2026-12-08).
// The NimBLE callback only splits bytes: realtime '!' / Ctrl-X / '?' set flags at once, the rest goes to a stream
// buffer. The app task turns lines into motion lines (mitra_grbl.h -> MitraMotion stream job) - it may block while
// the motion queue is full, the NimBLE host task never does. Doc: head/xiaozhi/APP_LINK.md.
#pragma once

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/stream_buffer.h>
#include <freertos/task.h>
#include <atomic>
#include <string>

#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "mitra_grbl.h"
#include "mitra_motion.h"

class MitraAppLink {
public:
    static MitraAppLink& Get() { static MitraAppLink l; return l; }

    void Start() {
        rx_ = xStreamBufferCreate(2048, 1);
        if (nimble_port_init() != ESP_OK) { ESP_LOGE(TAG, "NimBLE init failed: no app link"); return; }
        ble_hs_cfg.sync_cb = [] { Get().OnSync(); };
        ble_hs_cfg.reset_cb = [](int reason) { ESP_LOGW(TAG, "BLE reset %d", reason); };
        ble_svc_gap_init();
        ble_svc_gatt_init();
        int rc = ble_gatts_count_cfg(kServices);
        if (rc == 0) rc = ble_gatts_add_svcs(kServices);
        if (rc != 0) { ESP_LOGE(TAG, "GATT setup failed %d", rc); return; }
        ble_svc_gap_device_name_set(kName);
        ble_att_set_preferred_mtu(400);
        xTaskCreatePinnedToCore([](void* p) { static_cast<MitraAppLink*>(p)->Loop(); }, "mitra_app", 6144, this, 3, nullptr, 1);
        nimble_port_freertos_init([](void*) { nimble_port_run(); nimble_port_freertos_deinit(); });
    }

    bool Connected() const { return conn_ != BLE_HS_CONN_HANDLE_NONE; }

private:
    static constexpr const char* TAG = "MitraApp";
    static constexpr const char* kName = "Mitra";

    StreamBufferHandle_t rx_ = nullptr;
    std::atomic<uint16_t> conn_{BLE_HS_CONN_HANDLE_NONE};
    std::atomic<int> payload_{20};
    std::atomic<bool> stop_req_{false}, status_req_{false}, gone_{false};
    uint8_t own_addr_type_ = 0;
    bool job_open_ = false;               // this app job has a MitraMotion stream

    // 6E400001-B5A3-F393-E0A9-E50E24DCCA9E (little-endian bytes)
    static inline const ble_uuid128_t kSvcUuid = BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
                                                                  0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e);
    static inline const ble_uuid128_t kRxUuid = BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
                                                                 0x93, 0xf3, 0xa3, 0xb5, 0x02, 0x00, 0x40, 0x6e);
    static inline const ble_uuid128_t kTxUuid = BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
                                                                 0x93, 0xf3, 0xa3, 0xb5, 0x03, 0x00, 0x40, 0x6e);
    static inline uint16_t tx_val_handle_ = 0;

    // ---------------- NimBLE side (host task: never blocks) ----------------
    static int Access(uint16_t, uint16_t, ble_gatt_access_ctxt* ctxt, void*) {
        if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
        uint8_t buf[520];
        uint16_t len = 0;
        if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &len) != 0) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        Get().OnBytes(buf, len);
        return 0;
    }

    void OnBytes(const uint8_t* d, size_t n) {
        uint8_t keep[520];
        size_t k = 0;
        for (size_t i = 0; i < n; i++) {
            uint8_t b = d[i];
            if (b == '!' || b == 0x18) {                           // feed hold / soft reset: stop at once (also
                stop_req_ = true;                                  // while the app task waits in a full queue)
                MitraMotion::Get().Stop();
            }
            else if (b == '?') status_req_ = true;
            else if (b == '~') continue;                           // resume: nothing to resume
            else keep[k++] = b;
        }
        if (k && xStreamBufferSend(rx_, keep, k, 0) != k) ESP_LOGW(TAG, "app sent more than the buffer holds");
    }

    static inline const ble_gatt_chr_def kChars[] = {
        {.uuid = &kRxUuid.u, .access_cb = Access, .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP},
        {.uuid = &kTxUuid.u, .access_cb = Access, .flags = BLE_GATT_CHR_F_NOTIFY, .val_handle = &tx_val_handle_},
        {},
    };
    static inline const ble_gatt_svc_def kServices[] = {
        {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &kSvcUuid.u, .characteristics = kChars},
        {},
    };

    void OnSync() {
        ble_hs_util_ensure_addr(0);
        ble_hs_id_infer_auto(0, &own_addr_type_);
        Advertise();
    }

    void Advertise() {
        ble_hs_adv_fields f = {};
        f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
        f.name = (uint8_t*)kName;
        f.name_len = strlen(kName);
        f.name_is_complete = 1;
        ble_gap_adv_set_fields(&f);
        ble_hs_adv_fields r = {};                                  // the 128-bit UUID does not fit next to the name
        r.uuids128 = &kSvcUuid;
        r.num_uuids128 = 1;
        r.uuids128_is_complete = 1;
        ble_gap_adv_rsp_set_fields(&r);
        ble_gap_adv_params p = {};
        p.conn_mode = BLE_GAP_CONN_MODE_UND;
        p.disc_mode = BLE_GAP_DISC_MODE_GEN;
        int rc = ble_gap_adv_start(own_addr_type_, nullptr, BLE_HS_FOREVER, &p, GapEvent, nullptr);
        if (rc != 0 && rc != BLE_HS_EALREADY) ESP_LOGW(TAG, "advertising failed %d", rc);
    }

    static int GapEvent(ble_gap_event* e, void*) {
        auto& l = Get();
        switch (e->type) {
            case BLE_GAP_EVENT_CONNECT:
                if (e->connect.status == 0) {
                    l.conn_ = e->connect.conn_handle;
                    l.payload_ = 20;
                    ESP_LOGI(TAG, "app connected");
                } else {
                    l.Advertise();
                }
                break;
            case BLE_GAP_EVENT_DISCONNECT:
                l.conn_ = BLE_HS_CONN_HANDLE_NONE;
                l.gone_ = true;                                    // app gone mid-job: stop (it re-syncs on reconnect)
                if (l.job_open_) MitraMotion::Get().Stop();
                ESP_LOGI(TAG, "app disconnected");
                l.Advertise();
                break;
            case BLE_GAP_EVENT_ADV_COMPLETE:
                l.Advertise();
                break;
            case BLE_GAP_EVENT_MTU:
                l.payload_ = e->mtu.value > 23 ? e->mtu.value - 3 : 20;
                break;
            default:
                break;
        }
        return 0;
    }

    // ---------------- app task ----------------
    // Replies are collected and sent several per notification (SendReplies). One notification per "ok" came in bursts
    // of 50+ with the app's bigger packets and could use up the radio's buffers, which incoming writes need too.
    std::string out_;
    void Reply(const std::string& s) {
        if (stop_req_ || gone_) return;                            // a stop is pending: its banner answers
        out_ += s + "\r\n";
        if (out_.size() >= 200) SendReplies();
    }

    void SendReplies() {
        if (out_.empty()) return;
        std::string b;
        b.swap(out_);
        uint16_t c = conn_;
        if (stop_req_ || gone_ || c == BLE_HS_CONN_HANDLE_NONE) return;
        for (size_t i = 0; i < b.size();) {
            size_t n = std::min(b.size() - i, (size_t)(int)payload_);
            int tries = 0;
            while (true) {
                os_mbuf* om = ble_hs_mbuf_from_flat(b.data() + i, n);
                int rc = om ? ble_gatts_notify_custom(c, tx_val_handle_, om) : BLE_HS_ENOMEM;   // om is consumed
                if (rc == 0) break;
                if (rc != BLE_HS_ENOMEM || ++tries > 50) { ESP_LOGW(TAG, "notify failed %d", rc); return; }
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            i += n;
        }
    }

    void StopJob(bool banner) {
        auto& m = MitraMotion::Get();
        if (job_open_ || m.Busy()) m.Stop();
        for (int i = 0; i < 300 && m.Busy(); i++) vTaskDelay(pdMS_TO_TICKS(10));   // the C6 stops within one step
        job_open_ = false;
        xStreamBufferReset(rx_);
        stop_req_ = false;
        gone_ = false;
        out_.clear();
        if (banner) { Reply(MitraGrbl::BANNER); SendReplies(); }
    }

    void Loop() {
        MitraGrbl grbl(MitraGrbl::Io{
            [this](const std::string& s) { Reply(s); },
            [this](const std::string& s, std::string& why) {
                SendReplies();                                     // before a full queue may block here
                auto& m = MitraMotion::Get();
                if (!job_open_) {
                    why = m.StreamBegin("the app's drawing");
                    if (!why.empty()) return false;
                    job_open_ = true;
                }
                return m.StreamPush(s, why);
            },
            [this]() {
                auto& m = MitraMotion::Get();
                SendReplies();
                m.StreamEnd();
                job_open_ = false;
                return m.StreamWait();
            }},
            MitraMotion::ZX0, MitraMotion::ZX1, MitraMotion::ZY0, MitraMotion::ZY1);
        std::string line;
        uint8_t buf[128];
        TickType_t last_rx = xTaskGetTickCount();
        while (true) {
            if (gone_) { StopJob(false); grbl.NewJob(); line.clear(); }
            // the app went quiet mid-job without disconnecting (crash, phone asleep): the job would block voice
            // drawings for ever. While it is still sending, a full queue blocks THIS task, so silence here = gone.
            if (job_open_ && xTaskGetTickCount() - last_rx > pdMS_TO_TICKS(120000)) {
                ESP_LOGW(TAG, "app silent for 2 min mid-job: stopping it");
                StopJob(false);
                grbl.NewJob();
                line.clear();
            }
            if (stop_req_) {
                ESP_LOGI(TAG, "stop from the app");
                StopJob(true);
                grbl.NewJob();
                line.clear();
            }
            if (status_req_) { status_req_ = false; Reply(grbl.Status(MitraMotion::Get().Busy())); }
            size_t n = xStreamBufferReceive(rx_, buf, sizeof(buf), pdMS_TO_TICKS(20));
            if (n) last_rx = xTaskGetTickCount();
            for (size_t i = 0; i < n && !stop_req_ && !gone_; i++) {
                char c = (char)buf[i];
                if (c == '\n' || c == '\r') {
                    if (!line.empty()) { grbl.Line(line); line.clear(); }
                } else if (line.size() < 256) {
                    line += c;
                }
            }
            SendReplies();
            if (n) last_rx = xTaskGetTickCount();   // a full queue may have blocked us for minutes: not silence
        }
    }
};
