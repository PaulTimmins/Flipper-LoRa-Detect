#include <furi.h>
#include <furi/core/memmgr_heap.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include "chat_keyboard.h"
#include "capture_codec.h"
#include "channel_catalog.h"
#include "node_cache.h"
#include "node_index.h"
#include "mc_private.h"
#include "decode_policy.h"
#include <gui/view_dispatcher.h>
#include <input/input.h>
#include <notification/notification_messages.h>
#include <storage/storage.h>
#include <subghz/devices/devices.h>
#include <subghz/devices/cc1101_int/cc1101_int_interconnect.h>
#include <stdio.h>
#include <string.h>
#include "detector.h"
#include "payload.h"
#include "profiles.h"
#include "report.h"
#include "protocol.h"
#include "transmit.h"
#include <toolbox/saved_struct.h>

#define HISTORY       8
#define STREAM_BYTES  6144
#define CAPTURE_WORDS 6144
#define PRE_WORDS     256

typedef struct {
    LoraDetection event;
    uint32_t frequency, count, tick, generation;
    int rssi;
    uint8_t payload_state, payload_length, copies;
    uint8_t crc_corrections;
    int8_t packet_type;
    uint8_t query_reply;
    char name[33], detail[48];
} Heard;
typedef struct {
    Heard heard[HISTORY];
    unsigned count, scroll, requested, active;
    bool survey, logging, log_error, radio_error, stop, details, decode_available;
    uint32_t drops, rate, headroom, decode_started, decode_skipped;
    uint32_t hold_private_until;
    unsigned decode_progress;
    bool decoding, sound, mt_crypto, mc_crypto, backlight, settings_open, settings_error,
        settings_wait_release;
    uint8_t decode_mode, setting_row;
    bool tx_menu, tx_pending, tx_busy, tx_cancel, flood, tx_review;
    bool contacts_open, contact_valid, contacts_loading;
    uint16_t contact_count, contact_row, contact_first;
    char contact_names[4][33], tx_contact[33];
    uint8_t contact_hashes[4][2];
    char tx_preview[LORA_MT_MESSAGE_MAX + 1];
    uint8_t tx_row, mc_hop_bytes;
    bool identity_ready, name_invalid, channel_invalid;
    char node_name[LORA_NAME_MAX + 1];
    char hashtag[LORA_MC_CHANNEL_MAX + 1];
    uint32_t tx_sequence, tx_node, listen_until, query_tag, query_replies, query_tentative;
    char tx_status[40];
} Model;
typedef struct {
    FuriMutex* mutex;
    FuriMessageQueue* input;
    FuriStreamBuffer* stream;
    FuriThread* worker;
    FuriThread* decode_worker;
    FuriMessageQueue* decode_jobs;
    ViewPort* viewport;
    NotificationApp* notifications;
    Storage* storage;
    File* catalog_file;
    File* node_file;
    const SubGhzDevice* radio;
    LoraDetector detector;
    LoraPayload* payload;
    int16_t (*advert_metrics)[16];
    Model model, draw_model;
    unsigned profile;
    LoraTxWave tx_wave;
    ViewDispatcher* keyboard;
    bool keyboard_saved;
    char draft[LORA_MT_MESSAGE_MAX + 1];
    LoraIdentity identity;
    uint8_t tx_advert_packet[128];
    uint32_t tx_advert_timestamp;
    uint8_t tx_advert_width;
    char tx_advert_name[LORA_NAME_MAX + 1];
    size_t tx_advert_length;
    bool tx_advert_ready;
    uint8_t tx_expected_ack[4];
    struct {
        uint8_t hash[4];
        uint32_t tick;
        char contact[33], text[LORA_MT_MESSAGE_MAX + 1];
        bool pending;
    } sent_dm[4];
    uint8_t sent_dm_next;
    uint8_t contact_cursor_key[32], tx_recipient[32];
    bool contact_request, contact_newest;
    char tx_private_text[LORA_MT_MESSAGE_MAX + 1];
    uint8_t ack_packets[4][8], ack_lengths[4];
    uint8_t ack_head, ack_tail, ack_count;
    uint8_t own_ack_hashes[4][4], own_ack_next;
    uint32_t own_ack_ticks[4];
    LoraMcChannel channel;
    LoraNodeCache node_cache;
    uint32_t next_tx, tx_cooldown;
    int32_t utc_offset;
    uint32_t generation;
    struct {
        uint32_t pre[PRE_WORDS];
        uint16_t data[CAPTURE_WORDS];
        unsigned pre_write, pre_count, count;
        uint64_t time_us, base_us, end_us, until_us;
        uint32_t frequency, bandwidth, generation, deadline;
        uint8_t decode_mode;
        bool mt_crypto, mc_crypto;
        LoraMcChannel channel;
        struct {
            uint64_t time_us;
            int rssi;
            uint32_t timestamp;
        } signals[8];
        unsigned signal_count;
        /* The same 2.5-second capture rarely contains four complete packets.
         * Retaining four results preserves the usual burst while freeing
         * heap for SD writes and the signed advert's decoder thread. */
        LoraPayloadResult best[4];
        unsigned best_count;
        bool capturing, busy;
    } capture;
    /* ISR writes; worker snapshots only with interrupts masked. Once loss is
     * latched, discard until RX is stopped and the whole stream is reset. */
    volatile bool overrun;
    volatile uint32_t dropped, pulses;
} App;

static bool catalog_read_at(void* context, uint32_t offset, void* out, size_t length);
static bool node_read_at(void* context, uint32_t offset, void* out, size_t length);
static bool node_write_at(void* context, uint32_t offset, const void* data, size_t length);
static uint32_t node_size(void* context);
static bool node_lookup(void* context, const uint8_t* prefix, unsigned length, char name[33]);

typedef struct {
    uint8_t logging, sound, decode_mode, mt_crypto, backlight, scanning, mc_crypto;
} Settings;
#define SETTINGS_COUNT 12
static const uint8_t setting_ids[] = {11, 12, 7, 8, 9, 10, 0, 1, 2, 3, 6, 4};
static const LoraTxAction tx_actions[] =
    {LoraTxMcText, LoraTxMcQuery, LoraTxMcCompose, LoraTxMcAdvert, LoraTxMcDirect,
     LoraTxMtText, LoraTxMtQuery, LoraTxMtCompose};
static const char* tx_names[] = {
    "MC Public test",
    "MC local repeaters",
    "MC write message",
    "MC flood advert",
    "MC contacts / DM",
    "MT LongFast test",
    "MT local node query",
    "MT write message"};
static const uint8_t tx_preset[] = {0x02, 0x0D, 0x03, 0x07, 0x08, 0x32, 0x0B, 0x06, 0x10,
                                    0x0E, 0x11, 0x83, 0x12, 0x30, 0x13, 0,    0x14, 0,
                                    0x18, 0x18, 0x1D, 0x91, 0x21, 0xB6, 0x22, 0x11, 0,
                                    0,    0,    0x27, 0,    0,    0,    0,    0,    0};
static const char* decode_names[] = {"Off", "Quick", "Thorough"};
static const NotificationMessage packet_tone = {
    .type = NotificationMessageTypeSoundOn,
    .data.sound = {.frequency = 880, .volume = 0.5f}};
static const NotificationSequence packet_sound =
    {&packet_tone, &message_delay_100, &message_sound_off, NULL};
static int32_t generate_identity(void* context) {
    lora_identity_generate(context);
    return 0;
}
static void load_identity(App* a) {
    const char* path = EXT_PATH("apps_data/lora_detect/identity.bin");
    uint8_t uid[12] = {0};
    size_t size = furi_hal_version_uid_size();
    if(size > sizeof(uid)) size = sizeof(uid);
    memcpy(uid, furi_hal_version_uid(), size);
    bool exists = storage_file_exists(a->storage, path);
    bool loaded = saved_struct_load(path, &a->identity, sizeof(a->identity), 0xBA, 1);
    /* A corrupt existing identity must never silently reset keys or packet IDs. */
    if(exists && !loaded) return;
    bool copied = loaded && memcmp(uid, a->identity.device_uid, sizeof(uid));
    if(!loaded || copied) {
        memset(&a->identity, 0, sizeof(a->identity));
        memcpy(a->identity.device_uid, uid, sizeof(uid));
        uint32_t node = 0;
        if(!copied)
            saved_struct_load(EXT_PATH("apps_data/lora_detect/node.bin"), &node, 4, 0xB9, 1);
        if(node < 4 || node == UINT32_MAX || node == 0xf11f0001) {
            const uint8_t* mac = furi_hal_version_get_ble_mac();
            node = ((uint32_t)mac[2] << 24) | ((uint32_t)mac[3] << 16) | ((uint32_t)mac[4] << 8) |
                   mac[5];
            while(node < 4 || node == UINT32_MAX)
                node = furi_hal_random_get();
        }
        a->identity.mt_node = node;
        /* Key generation has a larger stack, released before RX/decoder startup. */
        FuriThread* generator =
            furi_thread_alloc_ex("LoRaKeys", 8192, generate_identity, &a->identity);
        furi_thread_start(generator);
        furi_thread_join(generator);
        furi_thread_free(generator);
        if(!saved_struct_save(path, &a->identity, sizeof(a->identity), 0xBA, 1)) return;
    }
    if(a->identity.mt_node < 4 || a->identity.mt_node == UINT32_MAX || !a->identity.mc_public[0] ||
       a->identity.mc_public[0] == 255)
        return;
    a->model.tx_node = a->identity.mt_node;
    a->model.identity_ready = true;
    char name[LORA_NAME_MAX + 1] = {0};
    if(!copied &&
       saved_struct_load(EXT_PATH("apps_data/lora_detect/name.bin"), name, sizeof(name), 0xBB, 1) &&
       name[LORA_NAME_MAX] == 0 && lora_name_valid(name)) {
        memcpy(a->model.node_name, name, sizeof(name));
    } else {
        snprintf(
            a->model.node_name,
            sizeof(a->model.node_name),
            "Flipper %02X%02X%02X%02X",
            a->identity.mc_public[0],
            a->identity.mc_public[1],
            a->identity.mc_public[2],
            a->identity.mc_public[3]);
        if(!saved_struct_save(
               EXT_PATH("apps_data/lora_detect/name.bin"),
               a->model.node_name,
               sizeof(name),
               0xBB,
               1))
            a->model.identity_ready = false;
    }
}
static void load_settings(App* a) {
    Settings saved = {1, 1, 2, 1, 1, 0, 1};
    Settings loaded;
    if(saved_struct_load(
           EXT_PATH("apps_data/lora_detect/settings.bin"), &loaded, sizeof(loaded), 0xAD, 4) &&
       loaded.logging <= 1 && loaded.sound <= 1 && loaded.decode_mode <= 2 &&
       loaded.mt_crypto <= 1 && loaded.backlight <= 1 && loaded.scanning <= 1 &&
       loaded.mc_crypto <= 1) {
        saved = loaded;
    } else {
        /* Migrate older settings while leaving scanning off by default. */
        uint8_t old[6] = {0};
        bool v3 =
            saved_struct_load(EXT_PATH("apps_data/lora_detect/settings.bin"), old, 6, 0xAD, 3);
        bool v2 = !v3 && saved_struct_load(
                             EXT_PATH("apps_data/lora_detect/settings.bin"), old, 5, 0xAD, 2);
        bool valid =
            v3 || v2 ||
            saved_struct_load(EXT_PATH("apps_data/lora_detect/settings.bin"), old, 4, 0xAD, 1);
        if(valid && old[0] <= 1 && old[1] <= 1 && old[2] <= 2 && old[3] <= 1 &&
           (!(v2 || v3) || old[4] <= 1) && (!v3 || old[5] <= 1)) {
            saved.logging = old[0];
            saved.sound = old[1];
            saved.decode_mode = old[2];
            saved.mt_crypto = old[3];
            if(v2 || v3) saved.backlight = old[4];
            if(v3) saved.scanning = old[5];
        }
    }
    a->model.logging = saved.logging;
    a->model.sound = saved.sound;
    a->model.decode_mode = saved.decode_mode;
    a->model.mt_crypto = saved.mt_crypto;
    a->model.backlight = saved.backlight;
    a->model.survey = saved.scanning;
    a->model.mc_crypto = saved.mc_crypto;
    char hashtag[LORA_MC_CHANNEL_MAX + 1] = {0};
    if(saved_struct_load(
           EXT_PATH("apps_data/lora_detect/hashtag.bin"), hashtag, sizeof(hashtag), 0xBC, 1) &&
       hashtag[LORA_MC_CHANNEL_MAX] == 0 && lora_mc_channel_init(&a->channel, hashtag))
        memcpy(a->model.hashtag, hashtag, sizeof(hashtag));
    uint8_t radio[3] = {0, 1, 2};
    if(!saved_struct_load(EXT_PATH("apps_data/lora_detect/radio.bin"), radio, 3, 0xAE, 2)) {
        /* Preserve channel/route from v1; new width defaults to two bytes. */
        radio[0] = 0;
        radio[1] = 1;
        saved_struct_load(EXT_PATH("apps_data/lora_detect/radio.bin"), radio, 2, 0xAE, 1);
        radio[2] = 2;
    }
    a->model.mc_hop_bytes = radio[2] >= 1 && radio[2] <= 3 ? radio[2] : 2;
    a->model.requested = radio[0] < LORA_PROFILE_COUNT ? radio[0] : 0;
    a->profile = a->model.requested;
    a->model.flood = radio[1] == 1;
    a->next_tx = furi_hal_random_get() & 0x7fffffffU;
    saved_struct_load(EXT_PATH("apps_data/lora_tx_bench/sequence.bin"), &a->next_tx, 4, 0xB7, 1);
    saved_struct_load(EXT_PATH("apps_data/lora_detect/sequence.bin"), &a->next_tx, 4, 0xB7, 1);
    if(!a->next_tx) a->next_tx = 1;
    saved_struct_load(
        EXT_PATH("apps_data/lora_tx_bench/utc_offset.bin"), &a->utc_offset, 4, 0xB8, 1);
    if(a->utc_offset < -50400 || a->utc_offset > 50400) a->utc_offset = 0;
    load_identity(a);
    snprintf(a->model.tx_status, sizeof(a->model.tx_status), "Select action, OK sends once");
}
static void save_settings(App* a) {
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    Settings saved = {
        a->model.logging,
        a->model.sound,
        a->model.decode_mode,
        a->model.mt_crypto,
        a->model.backlight,
        a->model.survey,
        a->model.mc_crypto};
    uint8_t radio[3] = {a->model.requested, a->model.flood, a->model.mc_hop_bytes};
    furi_mutex_release(a->mutex);
    bool ok = storage_simply_mkdir(a->storage, EXT_PATH("apps_data/lora_detect")) &&
              saved_struct_save(
                  EXT_PATH("apps_data/lora_detect/settings.bin"), &saved, sizeof(saved), 0xAD, 4);
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    a->model.settings_error =
        !ok || !saved_struct_save(EXT_PATH("apps_data/lora_detect/radio.bin"), radio, 3, 0xAE, 2);
    furi_mutex_release(a->mutex);
}

static uint32_t ticks_to_ms(uint32_t ticks) {
    return (uint32_t)((uint64_t)ticks * 1000 / furi_kernel_get_tick_frequency());
}

static void rx_callback(bool level, uint32_t duration, void* context) {
    App* a = context;
    ++a->pulses;
    uint32_t word = (level ? 0x80000000u : 0) | (duration & 0x7fffffffu);
    if(a->overrun || duration > 0x7fffffffu ||
       furi_stream_buffer_send(a->stream, &word, sizeof(word), 0) != sizeof(word)) {
        a->overrun = true;
        ++a->dropped;
    }
}

static void log_event(App* a, const Heard* h) {
    bool ok = storage_simply_mkdir(a->storage, EXT_PATH("apps_data/lora_detect"));
    File* file = storage_file_alloc(a->storage);
    if(ok)
        ok = storage_file_open(
            file, EXT_PATH("apps_data/lora_detect/detections.csv"), FSAM_WRITE, FSOM_OPEN_APPEND);
    if(ok && storage_file_size(file) == 0) {
        const char* header =
            "uptime_ms,frequency_hz,bandwidth_hz,sf,sync,preamble,period_us,rssi_dbm,label\n";
        ok = storage_file_write(file, header, strlen(header)) == strlen(header);
    }
    if(ok) {
        char line[180];
        int n = snprintf(
            line,
            sizeof(line),
            "%lu,%lu,%lu,%u,%d,%lu,%.3f,%d,%s\n",
            (unsigned long)ticks_to_ms(h->tick),
            (unsigned long)h->frequency,
            (unsigned long)h->event.bandwidth,
            h->event.sf,
            h->event.sync,
            (unsigned long)h->event.preamble_symbols,
            (double)h->event.period_us,
            h->rssi,
            lora_detection_label(&h->event));
        ok = n > 0 && n < (int)sizeof(line) && storage_file_write(file, line, n) == (size_t)n;
    }
    storage_file_close(file);
    storage_file_free(file);
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    a->model.log_error = !ok;
    furi_mutex_release(a->mutex);
}

#define traffic_type lora_traffic_type

/* Stream bounded chunks to avoid putting a maximum packet dump on the stack. */
static bool write_packet_hex(File* file, const LoraPayloadResult* r, bool lines) {
    char hex[65];
    for(size_t offset = 0; offset < r->decoded_bytes; offset += 32) {
        size_t n = lora_report_hex(hex, sizeof(hex), r, offset);
        if(!n || storage_file_write(file, hex, n) != n) return false;
        if(lines && storage_file_write(file, "\n", 1) != 1) return false;
    }
    return true;
}

static bool log_packet_hex(App* a, const LoraPayloadResult* r, int rssi, uint32_t timestamp) {
    File* file = storage_file_alloc(a->storage);
    bool ok = storage_file_open(
        file, EXT_PATH("apps_data/lora_detect/packets.csv"), FSAM_WRITE, FSOM_OPEN_APPEND);
    if(ok && storage_file_size(file) == 0) {
        const char* header =
            "timestamp,frequency_hz,bandwidth_hz,sf,coding_rate,network,rssi_dbm,detection_us,status,complete,crc_present,received_crc,computed_crc,declared_bytes,recovered_bytes,combined_copies,hex\n";
        ok = storage_file_write(file, header, strlen(header)) == strlen(header);
    }
    if(ok) {
        char row[256], signal[16] = "";
        if(rssi != 1000) snprintf(signal, sizeof(signal), "%d", rssi);
        int n = snprintf(
            row,
            sizeof(row),
            "%lu,%lu,%lu,%u,%u,%s,%s,%llu,%s,%u,%u,%04X,%04X,%u,%u,%u,",
            (unsigned long)timestamp,
            (unsigned long)a->capture.frequency,
            (unsigned long)a->capture.bandwidth,
            r->sf,
            r->coding_rate,
            r->meshtastic ? "MT" : "MC",
            signal,
            (unsigned long long)r->detection_time,
            r->status == LoraPayloadCrcOk        ? "crc_ok" :
            r->crc_repaired                      ? "crc_repaired_tentative" :
            r->status == LoraPayloadHeaderFailed ? "header_failed" :
            !r->payload_complete                 ? "incomplete" :
            r->crc_present                       ? "crc_failed" :
                                                   "no_crc",
            r->payload_complete,
            r->crc_present,
            r->received_crc,
            r->computed_crc,
            r->length,
            r->decoded_bytes,
            r->combined_copies);
        ok = n > 0 && n < (int)sizeof(row) && storage_file_write(file, row, n) == (size_t)n;
        if(ok) ok = write_packet_hex(file, r, false);
        if(ok) ok = storage_file_write(file, "\n", 1) == 1;
    }
    storage_file_close(file);
    storage_file_free(file);
    return ok;
}

/* Plain UTF-8 text for the stock iPhone app's file viewer. */
static bool
    log_phone_report(App* a, const LoraPayloadResult* result, int rssi, uint32_t timestamp) {
    File* file = storage_file_alloc(a->storage);
    bool ok =
        storage_simply_mkdir(a->storage, EXT_PATH("apps_data/lora_detect")) &&
        storage_file_open(
            file, EXT_PATH("apps_data/lora_detect/LoRa Logs.txt"), FSAM_WRITE, FSOM_OPEN_APPEND);
    if(ok && storage_file_size(file) == 0) {
        const char* header = "LoRa Detect - traffic log\n\n"
                             "Logging defaults on. Hold OK opens settings.\n"
                             "Finished decode results appear below, oldest first.\n"
                             "Reopen this file on your phone to refresh.\n"
                             "Dates use the Flipper's clock at detection.\n"
                             "Names/types marked UNVERIFIED are tentative.\n"
                             "No node signatures are verified.\n\n";
        ok = storage_file_write(file, header, strlen(header)) == strlen(header);
    }
    if(ok && result) {
        char when[40] = "Detection time unavailable", entry[512];
        if(timestamp) {
            DateTime dt;
            datetime_timestamp_to_datetime(timestamp, &dt);
            snprintf(
                when,
                sizeof(when),
                "%04u-%02u-%02u %02u:%02u:%02u",
                dt.year,
                dt.month,
                dt.day,
                dt.hour,
                dt.minute,
                dt.second);
        }
        size_t n = lora_report_format(
            entry,
            sizeof(entry),
            result,
            when,
            a->capture.frequency,
            rssi,
            traffic_type(result->packet_type));
        ok = n && storage_file_write(file, entry, n) == n;
        if(ok && result->text[0]) {
            const char* label = result->packet_type == 17 ?
                                    "Hashtag channel MAC matched; sender unverified\nChat: " :
                                result->packet_type == 18 ?
                                    "Private two-byte MAC matched; sender key from advert cache\nChat: " :
                                result->packet_type == 46 ?
                                    "Matched sent-message receipt\nSent text: " :
                                result->public_mac_ok ?
                                    "Public channel MAC matched; sender unverified\nChat: " :
                                    "Chat: ";
            ok = storage_file_write(file, label, strlen(label)) == strlen(label);
            if(ok && result->packet_type == 17) {
                char channel_line[48];
                int length = snprintf(
                    channel_line, sizeof(channel_line), "Channel: %s\n",
                    result->channel_name[0] ? result->channel_name : "Unknown");
                ok = length > 0 && length < (int)sizeof(channel_line) &&
                     storage_file_write(file, channel_line, length) == (size_t)length;
            }
            size_t len = strlen(result->text);
            if(ok) ok = storage_file_write(file, result->text, len) == len;
            if(ok) ok = storage_file_write(file, "\n\n", 2) == 2;
        }
        if(ok) {
            int used = snprintf(
                entry,
                sizeof(entry),
                "Payload hex: %u/%u bytes recovered%s\n",
                result->decoded_bytes,
                result->length,
                result->status == LoraPayloadHeaderFailed ? " (declared length untrusted)" : "");
            ok = used > 0 && used < (int)sizeof(entry) &&
                 storage_file_write(file, entry, used) == (size_t)used;
            if(ok) ok = write_packet_hex(file, result, true);
            if(ok) ok = storage_file_write(file, "\n", 1) == 1;
        }
    }
    storage_file_close(file);
    storage_file_free(file);
    return ok;
}

static void log_payload(App* a, const LoraPayloadResult* r, int rssi, uint32_t timestamp) {
    File* file = storage_file_alloc(a->storage);
    bool ok =
        storage_simply_mkdir(a->storage, EXT_PATH("apps_data/lora_detect")) &&
        storage_file_open(
            file, EXT_PATH("apps_data/lora_detect/traffic.csv"), FSAM_WRITE, FSOM_OPEN_APPEND);
    if(ok && storage_file_size(file) == 0) {
        const char* header =
            "decoded_uptime_ms,frequency_hz,rssi_dbm,length,status,type,name,combined_copies\n";
        ok = storage_file_write(file, header, strlen(header)) == strlen(header);
    }
    if(ok) {
        char name[67], line[256], signal[16] = "";
        if(rssi != 1000) snprintf(signal, sizeof(signal), "%d", rssi);
        unsigned j = 0;
        for(unsigned i = 0; r->name[i] && i < sizeof(r->name) - 1; ++i) {
            if(r->name[i] == '"') name[j++] = '"';
            name[j++] = r->name[i];
        }
        name[j] = 0;
        int n = snprintf(
            line,
            sizeof(line),
            "%lu,%lu,%s,%u,%s,%s,\"%s\",%u\n",
            (unsigned long)ticks_to_ms(furi_get_tick()),
            (unsigned long)a->capture.frequency,
            signal,
            r->length,
            r->status == LoraPayloadCrcOk   ? "crc_ok_signature_unchecked" :
            r->crc_repaired                 ? "crc_repaired_tentative" :
            r->status == LoraPayloadDamaged ? "unverified" :
                                              "header_failed",
            traffic_type(r->packet_type),
            name,
            r->combined_copies);
        ok = n > 0 && n < (int)sizeof(line) && storage_file_write(file, line, n) == (size_t)n;
    }
    storage_file_close(file);
    storage_file_free(file);
    bool report_ok = log_phone_report(a, r, rssi, timestamp);
    bool hex_ok = log_packet_hex(a, r, rssi, timestamp);
    ok = ok && report_ok && hex_ok;
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    a->model.log_error = !ok;
    furi_mutex_release(a->mutex);
}

static void cancel_pending(App* a) {
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    for(unsigned i = 0; i < a->model.count; ++i)
        if(a->model.heard[i].payload_state == 6) a->model.heard[i].payload_state = 5;
    furi_mutex_release(a->mutex);
}

static void payload_decoded(const LoraPayloadResult* raw, void* context) {
    App* a = context;
    LoraPayloadResult parsed = *raw;
    if(parsed.meshtastic && parsed.payload_complete)
        lora_mt_describe(&parsed, a->capture.mt_crypto);
    else if(!parsed.meshtastic) {
        if(lora_mc_public_describe(&parsed, a->capture.mc_crypto))
            snprintf(parsed.channel_name, sizeof(parsed.channel_name), "Public");
        else if(lora_mc_channel_describe(&parsed, &a->capture.channel))
            snprintf(parsed.channel_name, sizeof(parsed.channel_name), "%s", a->capture.channel.name);
        else if(a->catalog_file)
            lora_catalog_describe(&parsed, catalog_read_at, a->catalog_file);
        if(parsed.channel_name[0])
            snprintf(parsed.detail, sizeof(parsed.detail), "%.20s: %.25s", parsed.channel_name, parsed.text);
        const LoraNodeCacheEntry* node = lora_node_cache_observe(&a->node_cache, &parsed);
        if(node && a->node_file) {
            LoraNodeIndexIo io = {a->node_file, node_read_at, node_write_at, node_size};
            if(lora_node_index_put(&io, node->key, node->name) == LoraNodeIndexUpdated)
                storage_file_sync(a->node_file);
        }
        lora_node_cache_enrich(
            &a->node_cache, &parsed, a->node_file ? node_lookup : NULL, a->node_file);
    }
    const LoraPayloadResult* result = &parsed;
    unsigned best = 0;
    for(; best < a->capture.best_count; ++best)
        if(a->capture.best[best].detection_time == result->detection_time) break;
    if(best == a->capture.best_count) {
        if(best == COUNT_OF(a->capture.best)) return;
        ++a->capture.best_count;
    } else if(!lora_payload_better(result, &a->capture.best[best]))
        return;
    a->capture.best[best] = *result;
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    for(unsigned i = 0; i < a->model.count; ++i) {
        Heard* h = &a->model.heard[i];
        if(h->event.time_us == result->detection_time && h->generation == a->capture.generation &&
           h->frequency == a->capture.frequency) {
            unsigned reply = lora_query_reply_state(result, a->model.query_tag);
            if(reply > h->query_reply) {
                if(h->query_reply == 1 && a->model.query_tentative) --a->model.query_tentative;
                if(reply == 2)
                    ++a->model.query_replies;
                else
                    ++a->model.query_tentative;
                h->query_reply = reply;
            }
            h->payload_state = result->status == LoraPayloadCrcOk   ? 4 :
                               result->status == LoraPayloadDamaged ? 3 :
                                                                      2;
            h->payload_length = result->length;
            h->crc_corrections = result->crc_corrections;
            h->packet_type = result->packet_type;
            h->copies = result->combined_copies;
            if((result->packet_type == 16 || result->packet_type == 17) &&
               result->channel_name[0]) {
                /* The channel identifies this chat; use both remaining lines
                 * for consecutive message text rather than repeating its type. */
                snprintf(h->name, sizeof(h->name), "%.32s", result->channel_name);
                snprintf(h->detail, sizeof(h->detail), "%.47s", result->text);
            } else {
                memcpy(h->name, result->name, sizeof(h->name));
                memcpy(h->detail, result->detail, sizeof(h->detail));
            }
            break;
        }
    }
    furi_mutex_release(a->mutex);
}

static uint8_t capture_start(App* a);

static void detected(const LoraDetection* event, void* context) {
    App* a = context;
    Heard h = {
        .event = *event,
        .frequency = lora_profiles[a->profile].frequency,
        .count = 1,
        .tick = furi_get_tick(),
        .rssi = (int)subghz_devices_get_rssi(a->radio)};
    h.packet_type = -1;
    h.generation = a->generation;
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    bool decode = a->model.decode_mode != 0, sound = a->model.sound;
    bool backlight = a->model.backlight;
    furi_mutex_release(a->mutex);
    if(backlight) notification_message(a->notifications, &sequence_display_backlight_on);
    if(sound) notification_message(a->notifications, &packet_sound);
    if(a->payload && decode && lora_payload_supported(event)) h.payload_state = capture_start(a);
    if(h.payload_state == 6 && a->capture.signal_count < COUNT_OF(a->capture.signals)) {
        a->capture.signals[a->capture.signal_count].time_us = event->time_us;
        a->capture.signals[a->capture.signal_count].timestamp = furi_hal_rtc_get_timestamp();
        a->capture.signals[a->capture.signal_count++].rssi = h.rssi;
    }
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    Model* m = &a->model;
    /* Busy packets were not captured: do not let them evict the in-flight
     * packet or its results. They are still counted and logged below. */
    if(h.payload_state == 7) {
        ++m->decode_skipped;
        bool logging = m->logging;
        furi_mutex_release(a->mutex);
        if(logging) log_event(a, &h);
        return;
    }
    unsigned index = 0;
    for(; index < m->count; ++index) {
        Heard* old = &m->heard[index];
        if(!h.payload_state && old->frequency == h.frequency && old->event.sf == event->sf &&
           old->event.bandwidth == event->bandwidth && old->event.sync == event->sync) {
            h.count = old->count + 1;
            break;
        }
    }
    if(index == m->count && m->count < HISTORY) ++m->count;
    if(index >= HISTORY) index = HISTORY - 1;
    memmove(&m->heard[1], &m->heard[0], index * sizeof(Heard));
    m->heard[0] = h;
    bool logging = m->logging;
    furi_mutex_release(a->mutex);
    notification_message(a->notifications, &sequence_blink_green_10);
    if(logging) log_event(a, &h);
}

/* Radio worker records bounded snippets; it never performs payload decoding. */
static uint8_t capture_start(App* a) {
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    bool busy = a->capture.busy;
    if(!busy) {
        a->capture.busy = true;
        a->model.decode_progress = 0;
        a->capture.decode_mode = a->model.decode_mode;
        a->capture.mt_crypto = a->model.mt_crypto;
        a->capture.mc_crypto = a->model.mc_crypto;
        a->capture.channel = a->channel;
    }
    furi_mutex_release(a->mutex);
    if(busy) return a->capture.capturing ? 6 : 7;
    a->capture.count = 0;
    uint64_t span = 0;
    for(unsigned j = 0; j < a->capture.pre_count; ++j) {
        uint32_t word =
            a->capture
                .pre[(a->capture.pre_write + PRE_WORDS - a->capture.pre_count + j) % PRE_WORDS];
        furi_check(capture_pack(a->capture.data, &a->capture.count, CAPTURE_WORDS, word));
        span += word & 0x7fffffffu;
    }
    a->capture.base_us = a->capture.time_us - span;
    a->capture.frequency = lora_profiles[a->profile].frequency;
    a->capture.bandwidth = lora_profiles[a->profile].bandwidth;
    a->capture.generation = a->generation;
    a->capture.until_us = a->capture.time_us + 2500000;
    a->capture.deadline = furi_get_tick() + furi_ms_to_ticks(2500);
    a->capture.signal_count = 0;
    a->capture.capturing = true;
    return 6;
}

static void capture_finish(App* a) {
    a->capture.capturing = false;
    a->capture.end_us = a->capture.time_us;
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    a->model.decoding = true;
    a->model.decode_progress = 0;
    a->model.decode_started = furi_get_tick();
    a->model.decode_skipped = 0;
    for(unsigned i = 0; i < a->model.count; ++i)
        if(a->model.heard[i].payload_state == 6) a->model.heard[i].payload_state = 1;
    furi_mutex_release(a->mutex);
    uint8_t job = 1;
    if(furi_message_queue_put(a->decode_jobs, &job, 0) != FuriStatusOk) {
        /* TX signing and radio captures share the one-slot worker queue. A
         * late capture can race the signer; keep RX alive and mark it skipped. */
        furi_mutex_acquire(a->mutex, FuriWaitForever);
        for(unsigned i = 0; i < a->model.count; ++i)
            if(a->model.heard[i].generation == a->capture.generation &&
               a->model.heard[i].payload_state == 1)
                a->model.heard[i].payload_state = 7;
        ++a->model.decode_skipped;
        a->model.decoding = false;
        a->capture.busy = false;
        furi_mutex_release(a->mutex);
    }
}

static void capture_feed(App* a, uint32_t word) {
    a->capture.time_us += word & 0x7fffffffu;
    a->capture.pre[a->capture.pre_write] = word;
    a->capture.pre_write = (a->capture.pre_write + 1) % PRE_WORDS;
    if(a->capture.pre_count < PRE_WORDS) ++a->capture.pre_count;
    if(a->capture.capturing) {
        bool stored = capture_pack(a->capture.data, &a->capture.count, CAPTURE_WORDS, word);
        if(!stored || a->capture.count == CAPTURE_WORDS ||
           a->capture.time_us >= a->capture.until_us)
            capture_finish(a);
    }
}

static void replay_detected(const LoraDetection* e, void* context) {
    App* a = context;
    lora_payload_start(a->payload, e);
}

static bool decode_cancelled(void* context) {
    /* Let the GUI, USB and RX threads run between expensive symbols. */
    furi_delay_tick(1);
    App* a = context;
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    bool stop = a->model.stop || a->model.decode_mode == 0 || a->model.tx_pending ||
                a->model.tx_busy || a->ack_count || a->contact_request;
    furi_mutex_release(a->mutex);
    return stop;
}

static bool decode_channel_mac(LoraPayloadResult* r, void* context) {
    App* a = context;
    if(a->capture.mc_crypto && lora_mc_public_describe(r, true)) return true;
    /* Keep SD I/O out of the recursive CRC search on the 4 KB worker stack.
     * Catalogue MAC checks run in payload_decoded after search returns. */
    return lora_mc_channel_describe(r, &a->capture.channel);
}

static bool catalog_read_at(void* context, uint32_t offset, void* out, size_t length) {
    File* file = context;
    return storage_file_seek(file, offset, true) && storage_file_read(file, out, length) == length;
}

static bool node_read_at(void* context, uint32_t offset, void* out, size_t length) {
    return catalog_read_at(context, offset, out, length);
}

static bool node_write_at(void* context, uint32_t offset, const void* data, size_t length) {
    File* file = context;
    /* The SD API rejects an absolute seek on a newly created empty file.
     * Sequential header and record appends already sit at EOF. */
    return (offset == storage_file_tell(file) || storage_file_seek(file, offset, true)) &&
           storage_file_write(file, data, length) == length;
}

static uint32_t node_size(void* context) {
    return storage_file_size(context);
}

static bool node_lookup(void* context, const uint8_t* prefix, unsigned length, char name[33]) {
    LoraNodeIndexIo io = {context, node_read_at, node_write_at, node_size};
    return lora_node_index_lookup(&io, prefix, length, name);
}

static void refresh_contacts(App* a, bool newest) {
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    a->contact_request = true;
    a->contact_newest = newest;
    a->model.contacts_loading = true;
    a->model.contact_valid = false;
    furi_mutex_release(a->mutex);
}

/* Only the decoder thread touches its open index handle. GUI requests replace
 * older pending requests and never wait on SD I/O or a long decode. */
static void service_contacts(App* a) {
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    bool request = a->contact_request;
    bool newest = a->contact_newest;
    unsigned row = a->model.contact_row;
    a->contact_request = false;
    furi_mutex_release(a->mutex);
    if(!request) return;
    unsigned count = 0, first = 0;
    char names[4][33] = {{0}};
    uint8_t hashes[4][2] = {{0}}, selected[32] = {0};
    bool valid = false;
    if(a->node_file) {
        LoraNodeIndexIo io = {a->node_file, node_read_at, node_write_at, node_size};
        count = lora_node_index_count(&io);
        if(newest && count) row = count - 1;
        if(count && row >= count) row = count - 1;
        first = row < 3 ? 0 : row - 2;
        if(first + 4 > count) first = count > 4 ? count - 4 : 0;
        for(unsigned i = 0; i < 4 && first + i < count; ++i) {
            uint8_t key[32];
            if(lora_node_index_contact(&io, first + i, key, names[i])) {
                hashes[i][0] = key[0];
                hashes[i][1] = key[1];
                if(first + i == row) {
                    memcpy(selected, key, 32);
                    valid = true;
                }
            }
        }
    }
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    if(a->contact_request) {
        furi_mutex_release(a->mutex);
        return;
    }
    a->model.contact_count = count;
    a->model.contact_row = row;
    a->model.contact_first = first;
    a->model.contact_valid = valid;
    a->model.contacts_loading = false;
    memcpy(a->model.contact_names, names, sizeof(names));
    memcpy(a->model.contact_hashes, hashes, sizeof(hashes));
    memcpy(a->contact_cursor_key, selected, sizeof(selected));
    furi_mutex_release(a->mutex);
}

/* Run private-key work after the payload callback has unwound. In particular,
 * this avoids stacking X25519 on top of the bounded CRC recovery search. */
static void describe_addressed_private(App* a) {
    if(!a->model.identity_ready) return;
    for(unsigned i = 0; i < a->capture.best_count; ++i) {
        LoraPayloadResult* r = &a->capture.best[i];
        if(r->meshtastic || r->status != LoraPayloadCrcOk || !r->payload_complete ||
           r->length < 6 || (r->packet_type != 0 && r->packet_type != 1 &&
                             r->packet_type != 2 && r->packet_type != 7 &&
                             r->packet_type != 8))
            continue;
        uint8_t sender[32];
        const uint8_t* peer = NULL;
        if(r->packet_type != 7 && a->node_file) {
            unsigned at = (r->data[0] & 3) == 0 || (r->data[0] & 3) == 3 ? 5 : 1;
            if(at < r->length) {
                unsigned path = r->data[at++];
                at += (path & 63) * ((path >> 6) + 1);
                if(at + 1 < r->length && r->data[at] == a->identity.mc_public[0]) {
                    LoraNodeIndexIo io = {a->node_file, node_read_at, node_write_at, node_size};
                    if(lora_node_index_lookup_key(&io, r->data + at + 1, 1, sender))
                        peer = sender;
                }
            }
        }
        if(!lora_mc_private_describe(r, &a->identity, peer)) continue;
        furi_mutex_acquire(a->mutex, FuriWaitForever);
        for(unsigned j = 0; j < a->model.count; ++j) {
            Heard* heard = &a->model.heard[j];
            if(heard->event.time_us == r->detection_time &&
               heard->generation == a->capture.generation &&
               heard->frequency == a->capture.frequency) {
                heard->packet_type = r->packet_type;
                memcpy(heard->detail, r->detail, sizeof(heard->detail));
            }
        }
        furi_mutex_release(a->mutex);
    }
}

/* Only a four-byte hash derived from our own sent plaintext can label an ACK.
 * Flood private replies normally carry that hash inside an authenticated PATH
 * envelope; plain ACKs may arrive on other routes. */
static bool describe_outbound_receipts(App* a) {
    bool matched = false;
    for(unsigned i = 0; i < a->capture.best_count; ++i) {
        LoraPayloadResult* r = &a->capture.best[i];
        uint8_t hash[4];
        if(r->receipt_valid)
            memcpy(hash, r->receipt_hash, 4);
        else if(!lora_mc_plain_ack_hash(r, hash))
            continue;
        furi_mutex_acquire(a->mutex, FuriWaitForever);
        for(unsigned j = 0; j < COUNT_OF(a->sent_dm); ++j) {
            if(!a->sent_dm[j].pending || memcmp(hash, a->sent_dm[j].hash, 4) ||
               furi_get_tick() - a->sent_dm[j].tick > furi_ms_to_ticks(300000))
                continue;
            r->packet_type = 46;
            snprintf(r->name, sizeof(r->name), "%s", a->sent_dm[j].contact);
            snprintf(r->text, sizeof(r->text), "%s", a->sent_dm[j].text);
            snprintf(r->detail, sizeof(r->detail), "Delivered: %.36s", r->text);
            snprintf(a->model.tx_status, sizeof(a->model.tx_status),
                     "Delivered to %.24s", a->sent_dm[j].contact);
            for(unsigned k = 0; k < a->model.count; ++k) {
                Heard* heard = &a->model.heard[k];
                if(heard->event.time_us == r->detection_time &&
                   heard->generation == a->capture.generation &&
                   heard->frequency == a->capture.frequency) {
                    heard->packet_type = r->packet_type;
                    memcpy(heard->name, r->name, sizeof(heard->name));
                    memcpy(heard->detail, r->detail, sizeof(heard->detail));
                }
            }
            matched = true;
            break;
        }
        furi_mutex_release(a->mutex);
    }
    return matched;
}

/* Repeaters can bounce our own receipt back seconds later. Remove only packets
 * whose ACK hash equals one we transmitted; keep the earlier private text at
 * the top of the screen and retain unrelated ACKs. */
static bool suppress_own_ack_echoes(App* a) {
    bool removed = false;
    for(unsigned i = 0; i < a->capture.best_count;) {
        LoraPayloadResult* r = &a->capture.best[i];
        uint8_t hash[4];
        if(!lora_mc_plain_ack_hash(r, hash)) {
            ++i;
            continue;
        }
        furi_mutex_acquire(a->mutex, FuriWaitForever);
        bool own = false;
        for(unsigned j = 0; j < COUNT_OF(a->own_ack_hashes); ++j)
            if(a->own_ack_ticks[j] &&
               furi_get_tick() - a->own_ack_ticks[j] <= furi_ms_to_ticks(120000) &&
               !memcmp(hash, a->own_ack_hashes[j], 4)) own = true;
        if(own) {
            for(unsigned j = 0; j < a->model.count; ++j) {
                Heard* h = &a->model.heard[j];
                if(h->event.time_us == r->detection_time &&
                   h->generation == a->capture.generation &&
                   h->frequency == a->capture.frequency) {
                    memmove(h, h + 1, (a->model.count - j - 1) * sizeof(*h));
                    --a->model.count;
                    if(j < a->model.scroll) --a->model.scroll;
                    if(a->model.scroll >= a->model.count)
                        a->model.scroll = a->model.count ? a->model.count - 1 : 0;
                    break;
                }
            }
        }
        furi_mutex_release(a->mutex);
        if(!own) {
            ++i;
            continue;
        }
        memmove(r, r + 1, (a->capture.best_count - i - 1) * sizeof(*r));
        --a->capture.best_count;
        removed = true;
    }
    return removed;
}

static int32_t decode_worker(void* context) {
    App* a = context;
    File* catalog_file = storage_file_alloc(a->storage);
    if(storage_file_open(
           catalog_file, EXT_PATH("apps_data/lora_detect/channels.bin"), FSAM_READ, FSOM_OPEN_EXISTING))
        a->catalog_file = catalog_file;
    else {
        storage_file_free(catalog_file);
        catalog_file = NULL;
    }
    File* node_file = storage_file_alloc(a->storage);
    bool node_open = storage_file_open(
           node_file, EXT_PATH("apps_data/lora_detect/nodes.idx"), FSAM_READ_WRITE,
           FSOM_OPEN_ALWAYS);
    if(node_open) {
        LoraNodeIndexIo io = {node_file, node_read_at, node_write_at, node_size};
        if(lora_node_index_init(&io)) a->node_file = node_file;
    }
    if(!a->node_file) {
        if(node_open) storage_file_close(node_file);
        storage_file_free(node_file);
        node_file = NULL;
    }
    for(;;) {
        service_contacts(a);
        furi_mutex_acquire(a->mutex, FuriWaitForever);
        bool stop = a->model.stop;
        furi_mutex_release(a->mutex);
        if(stop) break;
        uint8_t job;
        if(furi_message_queue_get(a->decode_jobs, &job, furi_ms_to_ticks(100)) != FuriStatusOk)
            continue;
        if(job == 2 || job == 3) {
            size_t length = job == 2 ?
                lora_mc_advert_packet(
                    a->tx_advert_packet, &a->identity, a->tx_advert_name,
                    a->tx_advert_timestamp, a->tx_advert_width) :
                lora_mc_direct_text_packet(
                    a->tx_advert_packet, &a->identity, a->tx_recipient,
                    a->tx_private_text, a->tx_advert_timestamp, a->tx_advert_width,
                    a->tx_expected_ack);
            furi_mutex_acquire(a->mutex, FuriWaitForever);
            a->tx_advert_length = length;
            a->tx_advert_ready = true;
            furi_mutex_release(a->mutex);
            continue;
        }
        a->capture.best_count = 0;
        static const float phases[] = {0, -0.5f, -0.25f, 0.25f, 0.5f};
        unsigned passes = a->capture.decode_mode == 2 ? COUNT_OF(phases) : 1;
        for(unsigned phase = 0; phase < passes; ++phase) {
            lora_payload_init(a->payload, payload_decoded, a);
            a->payload->advert_metrics = a->advert_metrics;
            a->payload->channel_mac = decode_channel_mac;
            a->payload->phase_bias = phases[phase] * 1000000.0f / a->capture.bandwidth;
            a->payload->cancelled = decode_cancelled;
            a->payload->time_us = a->capture.base_us;
            LoraDetector detector;
            lora_detector_init(&detector, a->capture.bandwidth, replay_detected, a);
            detector.time_us = a->capture.base_us;
            unsigned pulses = 0;
            for(unsigned i = 0; i < a->capture.count;) {
                if((pulses++ & 31) == 0) {
                    furi_mutex_acquire(a->mutex, FuriWaitForever);
                    stop = a->model.stop || a->model.decode_mode == 0 || a->model.tx_pending ||
                           a->model.tx_busy || a->ack_count || a->contact_request;
                    a->model.decode_progress =
                        (phase * a->capture.count + i) * 100 / (passes * a->capture.count);
                    furi_mutex_release(a->mutex);
                    if(stop) break;
                    furi_delay_tick(1);
                }
                uint32_t word;
                if(!capture_unpack(a->capture.data, a->capture.count, &i, &word)) break;
                lora_payload_feed(a->payload, word >> 31, word & 0x7fffffffu);
                lora_detector_feed(&detector, word >> 31, word & 0x7fffffffu);
            }
            if(stop) break;
            lora_payload_end(a->payload);
            describe_addressed_private(a);
            if(describe_outbound_receipts(a)) break;
            if(suppress_own_ack_echoes(a) && a->capture.best_count == 0 &&
               a->capture.signal_count == 1) break;
            bool need_ack = false;
            for(unsigned i = 0; i < a->capture.best_count; ++i)
                need_ack |= a->capture.best[i].private_ack_len != 0;
            if(need_ack) break;
            if(a->model.identity_ready &&
               (lora_decode_foreign_direct(
                    a->capture.best, a->capture.best_count, a->capture.signal_count,
                    a->identity.mc_public[0]) ||
                (a->capture.best_count == 1 && a->capture.signal_count == 1 &&
                 a->capture.best[0].packet_type == 18 &&
                 a->capture.best[0].status == LoraPayloadCrcOk)))
                break;
        }
        furi_mutex_acquire(a->mutex, FuriWaitForever);
        bool logging = a->model.logging && !a->model.stop;
        furi_mutex_release(a->mutex);
        if(logging)
            for(unsigned i = 0; i < a->capture.best_count; ++i) {
                const LoraPayloadResult* result = &a->capture.best[i];
                int rssi = 1000;
                uint32_t timestamp = 0;
                for(unsigned j = 0; j < a->capture.signal_count; ++j)
                    if(a->capture.signals[j].time_us == result->detection_time) {
                        rssi = a->capture.signals[j].rssi;
                        timestamp = a->capture.signals[j].timestamp;
                    }
                log_payload(a, result, rssi, timestamp);
            }
        furi_mutex_acquire(a->mutex, FuriWaitForever);
        for(unsigned i = 0; i < a->capture.best_count; ++i) {
            const LoraPayloadResult* result = &a->capture.best[i];
            if(!result->private_ack_len || a->ack_count == COUNT_OF(a->ack_packets)) continue;
            bool queued = false;
            for(unsigned j = 0; j < a->ack_count; ++j) {
                unsigned slot = (a->ack_head + j) % COUNT_OF(a->ack_packets);
                if(!memcmp(a->ack_packets[slot] + 2, result->private_ack, 4)) queued = true;
            }
            if(queued) continue;
            uint8_t* packet = a->ack_packets[a->ack_tail];
            a->ack_lengths[a->ack_tail] = lora_mc_ack_packet(
                packet, result->private_ack, result->private_ack_len,
                a->model.mc_hop_bytes, (uint8_t)furi_hal_random_get());
            if(!a->ack_lengths[a->ack_tail]) continue;
            a->ack_tail = (a->ack_tail + 1) % COUNT_OF(a->ack_packets);
            ++a->ack_count;
        }
        for(unsigned i = 0; i < a->model.count; ++i) {
            Heard* h = &a->model.heard[i];
            if(h->generation == a->capture.generation && h->payload_state == 1)
                h->payload_state = stop ? 5 : 8;
        }
        a->model.decoding = false;
        a->model.decode_progress = 100;
        a->capture.busy = false;
        bool wake_display = !stop && !a->model.stop && a->model.backlight;
        furi_mutex_release(a->mutex);
        if(wake_display) notification_message(a->notifications, &sequence_display_backlight_on);
    }
    a->catalog_file = NULL;
    if(catalog_file) {
        storage_file_close(catalog_file);
        storage_file_free(catalog_file);
    }
    a->node_file = NULL;
    if(node_file) {
        storage_file_close(node_file);
        storage_file_free(node_file);
    }
    return 0;
}

/* Called only with RX stopped (also true at initial setup). */
static void tune(App* a) {
    const LoraProfile* p = &lora_profiles[a->profile];
    subghz_devices_idle(a->radio);
    furi_stream_buffer_reset(a->stream);
    a->overrun = false;
    lora_detector_init(&a->detector, p->bandwidth, detected, a);
    if(a->capture.capturing) {
        a->capture.capturing = false;
        cancel_pending(a);
        furi_mutex_acquire(a->mutex, FuriWaitForever);
        a->capture.busy = false;
        furi_mutex_release(a->mutex);
    }
    a->capture.pre_count = a->capture.pre_write = 0;
    a->capture.time_us = 0;
    ++a->generation;
    subghz_devices_load_preset(a->radio, FuriHalSubGhzPresetCustom, lora_presets[p->preset]);
    subghz_devices_set_frequency(a->radio, p->frequency);
    subghz_devices_flush_rx(a->radio);
    subghz_devices_start_async_rx(a->radio, rx_callback, a);
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    a->model.active = a->profile;
    furi_mutex_release(a->mutex);
}

/* TX and RX share one radio worker. No decoder may access borrowed RAM until
 * TX completes; the decoder clears capture.busy after its final log write. */
static bool tx_cancelled(void* context) {
    App* a = context;
    furi_delay_tick(1);
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    bool cancel = a->model.stop || a->model.tx_cancel;
    furi_mutex_release(a->mutex);
    return cancel;
}
static LevelDuration tx_next(void* context) {
    App* a = context;
    bool level;
    uint32_t duration = lora_tx_next(&a->tx_wave, &level);
    return duration ? level_duration_make(level, duration) : level_duration_reset();
}
static bool tx_frequency(uint32_t frequency) {
    if(furi_hal_region_is_frequency_allowed(frequency)) {
        furi_hal_subghz_set_frequency_and_path(frequency);
        return true;
    }
    const FuriHalRegion* original = furi_hal_region_get();
    if(!original || strcmp(original->country_code, "US") || original->bands_count > 16 ||
       frequency < 902300000U || frequency > 927700000U)
        return false;
    size_t size = sizeof(FuriHalRegion) + original->bands_count * sizeof(FuriHalRegionBand);
    FuriHalRegion* saved = malloc(size);
    FuriHalRegion* temporary = malloc(size + sizeof(FuriHalRegionBand));
    if(!saved || !temporary) {
        free(saved);
        free(temporary);
        return false;
    }
    memcpy(saved, original, size);
    memcpy(temporary, original, size);
    temporary->bands[temporary->bands_count++] = (FuriHalRegionBand){
        .start = frequency, .end = frequency, .power_limit = -10, .duty_cycle = 50};
    furi_hal_region_set(temporary);
    furi_hal_subghz_set_frequency_and_path(frequency);
    furi_hal_region_set(saved);
    return true;
}
static void transmit_once(App* a) {
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    LoraTxAction action = tx_actions[a->model.tx_row];
    char message[LORA_MT_MESSAGE_MAX + 1];
    snprintf(message, sizeof(message), "%s", a->draft);
    bool flood = a->model.flood;
    uint8_t mc_hop_bytes = a->model.mc_hop_bytes;
    uint32_t node = a->model.tx_node;
    bool identity_ready = a->model.identity_ready;
    char name[LORA_NAME_MAX + 1];
    memcpy(name, a->model.node_name, sizeof(name));
    a->model.tx_busy = true;
    furi_mutex_release(a->mutex);
    const char* outcome = "Cancelled";
    bool sent = false;
    uint32_t sequence = a->next_tx,
             timestamp = (uint32_t)((int64_t)furi_hal_rtc_get_timestamp() + a->utc_offset);
    bool mt = action == LoraTxMtText || action == LoraTxMtQuery || action == LoraTxMtCompose;
    bool query = action == LoraTxMcQuery || action == LoraTxMtQuery;
    bool composed = action == LoraTxMcCompose || action == LoraTxMtCompose ||
                    action == LoraTxMcDirect;
    uint32_t carrier = mt ? 906875000U : 910483750U;
    if(!identity_ready) {
        outcome = "Identity save/load failed";
        goto done;
    }
    if((int32_t)(furi_get_tick() - a->tx_cooldown) < 0) {
        outcome = "Cooldown; try again shortly";
        goto done;
    }
    /* Cancel an unfinished capture, then wait for any decoder job to release
     * both buffers. The pending flag also cancels inside slow symbol searches. */
    if(a->capture.capturing) {
        a->capture.capturing = false;
        cancel_pending(a);
        furi_mutex_acquire(a->mutex, FuriWaitForever);
        a->capture.busy = false;
        furi_mutex_release(a->mutex);
    }
    for(;;) {
        furi_mutex_acquire(a->mutex, FuriWaitForever);
        bool busy = a->capture.busy;
        furi_mutex_release(a->mutex);
        if(!busy) break;
        if(tx_cancelled(a)) goto done;
    }
    if(tx_cancelled(a)) goto done;
    a->tx_wave = (LoraTxWave){
        .first = (uint8_t*)a->capture.data,
        .first_size = sizeof(a->capture.data),
        .second = (uint8_t*)a->payload,
        .second_size = a->payload ? sizeof(*a->payload) : 0,
        .cancelled = tx_cancelled,
        .context = a};
    uint8_t packet[128];
    size_t length = 0;
    if(action == LoraTxMcAdvert || action == LoraTxMcDirect) {
        if(!a->decode_jobs) {
            outcome = "Decoder memory unavailable";
            goto done;
        }
        furi_mutex_acquire(a->mutex, FuriWaitForever);
        a->tx_advert_timestamp = timestamp;
        a->tx_advert_width = mc_hop_bytes;
        memcpy(a->tx_advert_name, name, sizeof(name));
        if(action == LoraTxMcDirect)
            memcpy(a->tx_private_text, message, sizeof(a->tx_private_text));
        a->tx_advert_ready = false;
        furi_mutex_release(a->mutex);
        uint8_t job = action == LoraTxMcAdvert ? 2 : 3;
        if(furi_message_queue_put(a->decode_jobs, &job, furi_ms_to_ticks(1000)) != FuriStatusOk) {
            outcome = "Signer busy";
            goto done;
        }
        uint32_t deadline = furi_get_tick() + furi_ms_to_ticks(5000);
        for(;;) {
            furi_mutex_acquire(a->mutex, FuriWaitForever);
            bool ready = a->tx_advert_ready;
            if(ready) length = a->tx_advert_length;
            furi_mutex_release(a->mutex);
            if(ready) break;
            if(tx_cancelled(a) || (int32_t)(furi_get_tick() - deadline) >= 0) {
                outcome = action == LoraTxMcAdvert ? "Advert signing timeout" :
                                                       "Private compose timeout";
                goto done;
            }
        }
        if(length) memcpy(packet, a->tx_advert_packet, length);
    } else
        length = composed ?
            lora_tx_message(
                packet, mt, message, sequence, timestamp, node, flood, mc_hop_bytes, name) :
            lora_tx_packet(packet, action, sequence, timestamp, node, flood, mc_hop_bytes, name);
    if(!length || !lora_tx_waveform(&a->tx_wave, packet, length, mt)) {
        outcome = "Waveform failed / cancelled";
        goto done;
    }
    uint32_t next = sequence + 1;
    if(!next ||
       !saved_struct_save(EXT_PATH("apps_data/lora_detect/sequence.bin"), &next, 4, 0xB7, 1)) {
        outcome = "Sequence save failed; no TX";
        goto done;
    }
    a->next_tx = next;
    if(tx_cancelled(a)) goto done;
    furi_hal_subghz_load_custom_preset(tx_preset);
    if(!tx_frequency(carrier)) {
        outcome = "Region blocks TX";
        goto done;
    }
    if(!furi_hal_subghz_start_async_tx(tx_next, a)) {
        outcome = "Radio TX failed";
        goto restore;
    }
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    snprintf(
        a->model.tx_status, sizeof(a->model.tx_status), "Sending #%lu...", (unsigned long)sequence);
    furi_mutex_release(a->mutex);
    uint32_t started = furi_get_tick();
    while(!furi_hal_subghz_is_async_tx_complete() && !tx_cancelled(a) &&
          furi_get_tick() - started < furi_ms_to_ticks(2000)) {
    }
    sent = furi_hal_subghz_is_async_tx_complete();
    furi_hal_subghz_stop_async_tx();
    outcome = sent ? (action == LoraTxMcDirect ? "Sent; awaiting receipt" :
                                                    "Sent; listening (no ACK)") :
                     "TX stopped / timed out";
    a->tx_cooldown = furi_get_tick() + furi_ms_to_ticks(query || action == LoraTxMcAdvert ? 60000 : 5000);
restore:
    /* Clear cached exception before RX restores its normal preset/frequency. */
    furi_hal_subghz_set_frequency(carrier);
done:
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    a->model.tx_pending = a->model.tx_busy = false;
    a->model.tx_sequence = sequence;
    snprintf(a->model.tx_status, sizeof(a->model.tx_status), "%s", outcome);
    if(sent) {
        if(action == LoraTxMcDirect) {
            unsigned slot = a->sent_dm_next;
            memcpy(a->sent_dm[slot].hash, a->tx_expected_ack, 4);
            a->sent_dm[slot].tick = furi_get_tick();
            memcpy(a->sent_dm[slot].contact, a->model.tx_contact,
                   sizeof(a->sent_dm[slot].contact));
            memcpy(a->sent_dm[slot].text, message, sizeof(a->sent_dm[slot].text));
            a->sent_dm[slot].pending = true;
            a->sent_dm_next = (slot + 1) % COUNT_OF(a->sent_dm);
        }
        a->profile = mt ? 1 : 0;
        a->model.requested = a->profile;
        a->model.survey = false;
        a->model.tx_menu = false;
        a->model.tx_review = false;
        a->model.scroll = 0;
        a->model.listen_until = query ? furi_get_tick() + furi_ms_to_ticks(60000) : 0;
        a->model.query_tag = query ? sequence : 0;
        a->model.query_replies = a->model.query_tentative = 0;
    }
    bool logging = a->model.logging;
    furi_mutex_release(a->mutex);
    tune(a); /* Listen before doing any filesystem work. */
    if(logging) {
        File* file = storage_file_alloc(a->storage);
        if(storage_file_open(
               file,
               EXT_PATH("apps_data/lora_detect/LoRa Logs.txt"),
               FSAM_WRITE,
               FSOM_OPEN_APPEND)) {
            char line[160];
            int n = snprintf(
                line,
                sizeof(line),
                "TX action=%u id=%lu UTC=%lu: %s; %s\n\n",
                action,
                (unsigned long)sequence,
                (unsigned long)timestamp,
                outcome,
                query ? "local query" :
                action == LoraTxMcAdvert ? "flood advert" :
                action == LoraTxMcDirect ? "private flood" :
                flood ? "flood test" :
                        "local test");
            storage_file_write(file, line, n);
            if(sent && composed) {
                n = snprintf(
                    line,
                    sizeof(line),
                    "Sent on %s: %s\n\n",
                    mt ? "LongFast" : action == LoraTxMcDirect ? "MC private" : "MC Public",
                    message);
                storage_file_write(file, line, n);
            }
        }
        storage_file_free(file);
    }
    if(sent) save_settings(a);
}

/* A private text ACK has no ciphertext. Build it only after the message MAC
 * matched, then use the same bounded OOK path as manual MeshCore transmission. */
static void transmit_auto_ack(App* a) {
    if(a->capture.capturing) {
        a->capture.capturing = false;
        cancel_pending(a);
        furi_mutex_acquire(a->mutex, FuriWaitForever);
        a->capture.busy = false;
        furi_mutex_release(a->mutex);
    }
    for(;;) {
        furi_mutex_acquire(a->mutex, FuriWaitForever);
        bool busy = a->capture.busy;
        furi_mutex_release(a->mutex);
        if(!busy || tx_cancelled(a)) break;
    }
    uint8_t packet[8], length = 0;
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    if(a->ack_count) {
        length = a->ack_lengths[a->ack_head];
        memcpy(packet, a->ack_packets[a->ack_head], length);
        a->ack_head = (a->ack_head + 1) % COUNT_OF(a->ack_packets);
        --a->ack_count;
    }
    a->model.tx_busy = true;
    furi_mutex_release(a->mutex);
    bool sent = false;
    if(length && !tx_cancelled(a)) {
        a->tx_wave = (LoraTxWave){
            .first = (uint8_t*)a->capture.data,
            .first_size = sizeof(a->capture.data),
            .second = (uint8_t*)a->payload,
            .second_size = a->payload ? sizeof(*a->payload) : 0,
            .cancelled = tx_cancelled,
            .context = a};
        if(lora_tx_waveform(&a->tx_wave, packet, length, false)) {
            furi_hal_subghz_load_custom_preset(tx_preset);
            if(tx_frequency(910483750U)) {
                if(furi_hal_subghz_start_async_tx(tx_next, a)) {
                    uint32_t started = furi_get_tick();
                    while(!furi_hal_subghz_is_async_tx_complete() && !tx_cancelled(a) &&
                          furi_get_tick() - started < furi_ms_to_ticks(2000)) {
                    }
                    sent = furi_hal_subghz_is_async_tx_complete();
                    furi_hal_subghz_stop_async_tx();
                }
                furi_hal_subghz_set_frequency(910483750U);
            }
        }
    }
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    if(sent && length >= 6) {
        unsigned slot = a->own_ack_next;
        memcpy(a->own_ack_hashes[slot], packet + 2, 4);
        a->own_ack_ticks[slot] = furi_get_tick();
        a->own_ack_next = (slot + 1) % COUNT_OF(a->own_ack_hashes);
        a->model.hold_private_until = furi_get_tick() + furi_ms_to_ticks(60000);
    }
    a->model.tx_busy = false;
    a->profile = 0;
    a->model.requested = 0;
    a->model.survey = false;
    bool logging = a->model.logging;
    furi_mutex_release(a->mutex);
    tune(a);
    if(logging) {
        File* file = storage_file_alloc(a->storage);
        if(file && storage_file_open(
                       file, EXT_PATH("apps_data/lora_detect/LoRa Logs.txt"),
                       FSAM_WRITE, FSOM_OPEN_APPEND)) {
            const char* line = sent ? "TX MeshCore private ACK: sent\n\n" :
                                      "TX MeshCore private ACK: failed\n\n";
            storage_file_write(file, line, strlen(line));
            storage_file_close(file);
        }
        if(file) storage_file_free(file);
    }
}

/* Called only by RX, before processing captures or TX. Allocate after core
 * services have started; retry when USB/loader temporary allocations disappear.
 * Keep 8 KB for the decoder thread, GUI, storage and TX allocations. The
 * advert combining scratch is optional when launcher/RPC services use RAM. */
static void try_decoder_alloc(App* a) {
    if(a->payload || memmgr_get_free_heap() < sizeof(LoraPayload) + 8192 ||
       memmgr_heap_get_max_free_block() < sizeof(LoraPayload))
        return;
    a->payload = malloc(sizeof(LoraPayload));
    memset(a->payload, 0, sizeof(*a->payload));
    a->decode_jobs = furi_message_queue_alloc(1, sizeof(uint8_t));
    a->decode_worker = furi_thread_alloc_ex("LoRaDecode", 5120, decode_worker, a);
    if(memmgr_get_free_heap() > sizeof(int16_t[264][16]) + 4096 &&
       memmgr_heap_get_max_free_block() >= sizeof(int16_t[264][16]))
        a->advert_metrics = malloc(sizeof(int16_t[264][16]));
    furi_thread_set_priority(a->decode_worker, FuriThreadPriorityNormal);
    furi_thread_start(a->decode_worker);
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    a->model.decode_available = true;
    furi_mutex_release(a->mutex);
}

static int32_t worker(void* context) {
    App* a = context;
    subghz_devices_init();
    a->radio = subghz_devices_get_by_name(SUBGHZ_DEVICE_CC1101_INT_NAME);
    if(!a->radio) {
        furi_mutex_acquire(a->mutex, FuriWaitForever);
        a->model.radio_error = true;
        furi_mutex_release(a->mutex);
        subghz_devices_deinit();
        return 0;
    }
    subghz_devices_reset(a->radio);
    tune(a);
    uint32_t hop = furi_get_tick(), stats = hop, previous_pulses = 0;
    uint32_t min_free = STREAM_BYTES, memory_check = 0;
    bool was_survey = false;
    for(;;) {
        furi_mutex_acquire(a->mutex, FuriWaitForever);
        bool stop = a->model.stop, survey = a->model.survey, decode = a->model.decode_mode != 0;
        unsigned requested = a->model.requested;
        bool tx = a->model.tx_pending;
        bool ack = a->ack_count != 0;
        furi_mutex_release(a->mutex);
        if(stop) break;
        if(!a->payload && furi_get_tick() - memory_check >= furi_ms_to_ticks(1000)) {
            memory_check = furi_get_tick();
            try_decoder_alloc(a);
        }
        if(ack) {
            subghz_devices_stop_async_rx(a->radio);
            transmit_auto_ack(a);
            hop = furi_get_tick();
            continue;
        }
        if(tx) {
            subghz_devices_stop_async_rx(a->radio);
            transmit_once(a);
            hop = furi_get_tick();
            continue;
        }
        if(!decode && a->capture.capturing) {
            a->capture.capturing = false;
            cancel_pending(a);
            furi_mutex_acquire(a->mutex, FuriWaitForever);
            a->capture.busy = false;
            furi_mutex_release(a->mutex);
        }
        uint32_t now = furi_get_tick();
        if(a->capture.capturing && (int32_t)(now - a->capture.deadline) >= 0) capture_finish(a);
        if(survey && !was_survey) hop = now;
        was_survey = survey;
        if(requested != a->profile || (survey && now - hop >= furi_ms_to_ticks(10000))) {
            if(requested == a->profile) {
                requested = (a->profile + 1) % LORA_PROFILE_COUNT;
                furi_mutex_acquire(a->mutex, FuriWaitForever);
                /* Do not overwrite a manual selection arriving during this hop. */
                if(a->model.requested == a->profile) a->model.requested = requested;
                furi_mutex_release(a->mutex);
            }
            subghz_devices_stop_async_rx(a->radio);
            a->profile = requested;
            tune(a);
            hop = now;
        }
        uint32_t words[64];
        size_t free_bytes = furi_stream_buffer_spaces_available(a->stream);
        if(free_bytes < min_free) min_free = free_bytes;
        size_t bytes =
            furi_stream_buffer_receive(a->stream, words, sizeof(words), furi_ms_to_ticks(20));
        FURI_CRITICAL_ENTER();
        bool lost = a->overrun;
        uint32_t drops = a->dropped, pulses = a->pulses;
        FURI_CRITICAL_EXIT();
        if(lost) {
            subghz_devices_stop_async_rx(a->radio);
            tune(a);
            min_free = 0;
        } else {
            for(size_t i = 0; i < bytes / sizeof(uint32_t); ++i) {
                if(a->payload) capture_feed(a, words[i]);
                lora_detector_feed(&a->detector, words[i] >> 31, words[i] & 0x7fffffffu);
            }
        }
        if(now - stats >= furi_ms_to_ticks(1000)) {
            furi_mutex_acquire(a->mutex, FuriWaitForever);
            a->model.rate =
                (uint32_t)((uint64_t)(pulses - previous_pulses) * 1000 / ticks_to_ms(now - stats));
            a->model.drops = drops;
            a->model.headroom = min_free;
            furi_mutex_release(a->mutex);
            stats = now;
            previous_pulses = pulses;
            min_free = STREAM_BYTES;
        }
    }
    subghz_devices_stop_async_rx(a->radio);
    subghz_devices_idle(a->radio);
    subghz_devices_sleep(a->radio);
    subghz_devices_deinit();
    return 0;
}

static void draw(Canvas* canvas, void* context) {
    App* a = context;
    /* GUI service has a small stack: keep the history snapshot in app storage. */
    Model* m = &a->draw_model;
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    *m = a->model;
    furi_mutex_release(a->mutex);
    if(m->tx_menu) {
        canvas_set_font(canvas, FontSecondary);
        if(m->contacts_open) {
            char line[48];
            snprintf(line, sizeof(line), "MC contacts %u/%u", m->contact_count ? m->contact_row + 1 : 0,
                     m->contact_count);
            canvas_draw_str(canvas, 0, 8, line);
            canvas_draw_line(canvas, 0, 10, 127, 10);
            if(m->contacts_loading) canvas_draw_str(canvas, 0, 30, "Loading contacts...");
            else if(!m->contact_count) canvas_draw_str(canvas, 0, 30, "No saved adverts yet");
            for(unsigned i = 0; i < 4 && m->contact_first + i < m->contact_count; ++i) {
                snprintf(line, sizeof(line), "%c %.15s %02X%02X",
                         m->contact_first + i == m->contact_row ? '>' : ' ',
                         m->contact_names[i][0] ? m->contact_names[i] : "(invalid)",
                         m->contact_hashes[i][0], m->contact_hashes[i][1]);
                canvas_draw_str(canvas, 0, 21 + i * 10, line);
            }
            canvas_draw_str(canvas, 0, 64, "OK compose  Back: TX");
            return;
        }
        if(m->tx_review) {
            char heading[40];
            if(tx_actions[m->tx_row] == LoraTxMcDirect) {
                snprintf(heading, sizeof(heading), "To %.18s", m->tx_contact);
                canvas_draw_str(canvas, 0, 8, heading);
            } else canvas_draw_str(canvas, 0, 8, tx_names[m->tx_row]);
            char line[23];
            for(unsigned i = 0; i < 3; ++i) {
                size_t offset = i * 22, n = strlen(m->tx_preview);
                snprintf(line, sizeof(line), "%.22s", offset < n ? m->tx_preview + offset : "");
                canvas_draw_str(canvas, 0, 23 + i * 10, line);
            }
            canvas_draw_str(canvas, 0, 54,
                            tx_actions[m->tx_row] == LoraTxMcDirect ? "Private / Flood" :
                            m->flood ? "Route: Flood" : "Route: Local");
            canvas_draw_str(canvas, 0, 64, "OK send  Back edit");
            return;
        }
        canvas_draw_str(canvas, 0, 8, "Transmit / compose");
        char row[48];
        unsigned first = m->tx_row < 4 ? 0 : m->tx_row - 3;
        for(unsigned i = first; i < first + 4 && i < COUNT_OF(tx_actions); ++i) {
            snprintf(row, sizeof(row), "%c %s", m->tx_row == i ? '>' : ' ', tx_names[i]);
            canvas_draw_str(canvas, 0, 20 + (i - first) * 9, row);
        }
        canvas_draw_str(canvas, 0, 57, m->tx_status);
        canvas_draw_str(canvas, 0, 64, m->tx_busy ? "Back: cancel" : "Back: listening screen");
        return;
    }
    if(m->settings_open) {
        canvas_set_font(canvas, FontSecondary);
        char title[32];
        snprintf(
            title, sizeof(title), "Settings %u/%u (saved)", m->setting_row + 1, SETTINGS_COUNT);
        canvas_draw_str(canvas, 0, 8, title);
        const char* labels[] = {
            "Logging",
            "Packet sound",
            "Decode",
            "MT LongFast chat",
            "Auto backlight",
            "Scanning",
            "MC Public chat",
            "Channel",
            "Mode",
            "TX route",
            "MC hop bytes",
            "Name",
            "MC hashtag"};
        const char* values[] = {
            m->logging ? "On" : "Off",
            m->sound ? "On" : "Off",
            decode_names[m->decode_mode],
            m->mt_crypto ? "On" : "Off",
            m->backlight ? "On" : "Off",
            m->survey ? "On" : "Off",
            m->mc_crypto ? "On" : "Off",
            lora_profiles[m->requested].name,
            m->survey ? "Scan" : "Watch",
            m->flood ? "Flood" : "Local",
            m->mc_hop_bytes == 1 ? "1" :
            m->mc_hop_bytes == 2 ? "2" :
                                   "3",
            m->identity_ready ? m->node_name : "Identity error",
            m->hashtag[0] ? m->hashtag : "(none)"};
        char row[48];
        unsigned first = m->setting_row < 5 ? 0 : m->setting_row - 4;
        for(unsigned i = first; i < first + 5 && i < SETTINGS_COUNT; ++i) {
            snprintf(
                row,
                sizeof(row),
                "%c %s: %s",
                i == m->setting_row ? '>' : ' ',
                labels[setting_ids[i]],
                values[setting_ids[i]]);
            canvas_draw_str(canvas, 0, 18 + (i - first) * 9, row);
        }
        canvas_draw_str(
            canvas,
            0,
            64,
            m->channel_invalid ? "Use #name, no spaces" :
            m->name_invalid   ? "No colon or edge spaces" :
            m->settings_error ? "Save failed - check SD" :
                                "Right/OK change  Back close");
        return;
    }
    const LoraProfile* p = &lora_profiles[m->active];
    char text[80];
    canvas_set_font(canvas, FontSecondary);
    snprintf(
        text,
        sizeof(text),
        "%lu.%04lu %s%s",
        (unsigned long)(p->frequency / 1000000),
        (unsigned long)((p->frequency % 1000000) / 100),
        m->survey ? "SCAN" : "WATCH",
        m->log_error ? " ERR" : (m->logging ? " REC" : ""));
    canvas_draw_str(canvas, 0, 8, text);
    canvas_draw_str(canvas, 0, 18, p->name);
    canvas_draw_line(canvas, 0, 20, 127, 20);
    if(m->radio_error)
        canvas_draw_str(canvas, 0, 34, "Radio unavailable");
    else if(!m->count) {
        canvas_draw_str(canvas, 0, 32, "Listening for LoRa...");
        snprintf(
            text,
            sizeof(text),
            "%lu edges/s free %lu",
            (unsigned long)m->rate,
            (unsigned long)m->headroom);
        canvas_draw_str(canvas, 0, 43, text);
        snprintf(text, sizeof(text), "Lost pulses: %lu", (unsigned long)m->drops);
        canvas_draw_str(canvas, 0, 54, text);
    } else {
        unsigned shown = m->scroll < m->count ? m->scroll : 0;
        if(shown == 0 && m->count > 1 &&
           (m->heard[0].payload_state == 6 || m->heard[0].payload_state == 1) &&
           m->heard[1].packet_type == 18 &&
           (int32_t)(m->hold_private_until - furi_get_tick()) > 0)
            shown = 1;
        const Heard* h = &m->heard[shown];
        if(m->details && (h->payload_state || h->event.sync == 0x12)) {
            bool path_route = h->packet_type == 8 && !h->name[0] &&
                              (!strncmp(h->detail, "via ", 4) ||
                               !strncmp(h->detail, "0 hops ", 7));
            unsigned path_split = 22;
            if(path_route && strlen(h->detail) > path_split) {
                while(path_split > 4 && h->detail[path_split - 1] != '>') --path_split;
                if(path_split <= 4) path_split = 22;
            }
            const char* status = h->payload_state == 4 ? "CRC OK / sig unchecked" :
                                 h->payload_state == 3 ? "Partial decode?" :
                                 h->payload_state == 2 ? "Header not recovered" :
                                 h->payload_state == 5 ? "Decode interrupted" :
                                 h->payload_state == 1 ? "Decoding..." :
                                 h->payload_state == 6 ? "Capturing..." :
                                 h->payload_state == 7 ? "Skipped while busy" :
                                 h->payload_state == 8 ? "No payload recovered" :
                                 !m->decode_mode       ? "Decode: Off" :
                                 m->decode_available   ? "Unsupported PHY" :
                                                         "Decode: low memory";
            if((h->packet_type == 16 || h->packet_type == 17) && h->name[0])
                snprintf(text, sizeof(text), "%.22s", h->name);
            else if(path_route)
                snprintf(
                    text, sizeof(text), "Path%s %ddBm %uB", h->payload_state == 4 ? "" : "?",
                    h->rssi, h->payload_length);
            else
                snprintf(
                    text,
                    sizeof(text),
                    "%s%s",
                    h->packet_type >= 0 ? traffic_type(h->packet_type) : status,
                    h->packet_type >= 0 && h->payload_state != 4 ? "?" : "");
            canvas_draw_str(canvas, 0, 30, text);
            if((h->packet_type == 16 || h->packet_type == 17) && h->name[0])
                snprintf(text, sizeof(text), "%.22s", h->detail);
            else
                snprintf(
                    text,
                    sizeof(text),
                    "%.*s",
                    (int)path_split,
                    path_route          ? h->detail :
                    h->name[0]          ? h->name :
                    h->detail[0]        ? h->detail :
                    h->packet_type >= 0 ? "Name not recovered" :
                                          "");
            canvas_draw_str(canvas, 0, 41, text);
            if(path_route && strlen(h->detail) > 22)
                snprintf(text, sizeof(text), "%.22s", h->detail + path_split);
            else if(path_route)
                snprintf(text, sizeof(text), "%s", h->payload_state == 4 ? "CRC OK" : "tentative");
            else if(h->payload_state == 4)
                snprintf(text, sizeof(text), "%ddBm %uB CRC OK", h->rssi, h->payload_length);
            else if(h->crc_corrections)
                snprintf(
                    text,
                    sizeof(text),
                    "%ddBm %uB repair? %u",
                    h->rssi,
                    h->payload_length,
                    h->crc_corrections);
            else
                snprintf(text, sizeof(text), "%ddBm %uB tentative", h->rssi, h->payload_length);
            if((h->packet_type == 16 || h->packet_type == 17) && h->name[0])
                snprintf(
                    text, sizeof(text), "%.22s",
                    strlen(h->detail) > 22 ? h->detail + 22 : "");
            else if(h->packet_type == 18 ||
               h->packet_type == 33 || h->packet_type == 46) {
                /* Show the preview in place of the generic confidence line. */
                snprintf(text, sizeof(text), "%.22s", h->detail);
            }
            canvas_draw_str(canvas, 0, 52, text);
            if(m->listen_until && (int32_t)(m->listen_until - furi_get_tick()) > 0) {
                snprintf(
                    text,
                    sizeof(text),
                    "Listen %lus %lu OK/%lu?",
                    (unsigned long)(ticks_to_ms(m->listen_until - furi_get_tick()) / 1000),
                    (unsigned long)m->query_replies,
                    (unsigned long)m->query_tentative);
            } else if(m->decoding) {
                snprintf(
                    text,
                    sizeof(text),
                    "Decode %u%% %lus",
                    m->decode_progress,
                    (unsigned long)(ticks_to_ms(furi_get_tick() - m->decode_started) / 1000));
            } else if(m->decode_progress == 100) {
                snprintf(
                    text, sizeof(text), "Done / %lu skipped", (unsigned long)m->decode_skipped);
            } else {
                snprintf(text, sizeof(text), "Hold OK: menu  Right: TX");
            }
            canvas_draw_str(canvas, 0, 64, text);
            return;
        }
        snprintf(
            text,
            sizeof(text),
            "%s x%lu",
            lora_detection_label(&h->event),
            (unsigned long)h->count);
        canvas_draw_str(canvas, 0, 31, text);
        snprintf(
            text,
            sizeof(text),
            "SF%u %lu.%luk %ddBm",
            h->event.sf,
            (unsigned long)(h->event.bandwidth / 1000),
            (unsigned long)((h->event.bandwidth % 1000) / 100),
            h->rssi);
        canvas_draw_str(canvas, 0, 42, text);
        snprintf(
            text,
            sizeof(text),
            "%lu.%03lu %lus ago%s",
            (unsigned long)(h->frequency / 1000000),
            (unsigned long)((h->frequency % 1000000) / 1000),
            (unsigned long)(ticks_to_ms(furi_get_tick() - h->tick) / 1000),
            m->drops ? " !loss" : "");
        canvas_draw_str(canvas, 0, 53, text);
    }
    if(m->listen_until && (int32_t)(m->listen_until - furi_get_tick()) > 0) {
        snprintf(
            text,
            sizeof(text),
            "Listen %lus %lu OK/%lu?",
            (unsigned long)(ticks_to_ms(m->listen_until - furi_get_tick()) / 1000),
            (unsigned long)m->query_replies,
            (unsigned long)m->query_tentative);
        canvas_draw_str(canvas, 0, 64, text);
    } else
        canvas_draw_str(canvas, 0, 64, "Hold OK: menu  Right: TX");
}

static void keyboard_done(void* context) {
    App* a = context;
    a->keyboard_saved = true;
    view_dispatcher_stop(a->keyboard);
}
static bool keyboard_back(void* context) {
    App* a = context;
    view_dispatcher_stop(a->keyboard);
    return true;
}
static void
    edit_text(App* a, Gui* gui, char* buffer, size_t limit, const char* title, bool allow_empty) {
    a->keyboard_saved = false;
    view_port_enabled_set(a->viewport, false);
    View* text = chat_keyboard_alloc(buffer, limit, title, allow_empty, keyboard_done, a);
    a->keyboard = view_dispatcher_alloc();
    view_dispatcher_set_event_callback_context(a->keyboard, a);
    view_dispatcher_set_navigation_event_callback(a->keyboard, keyboard_back);
    view_dispatcher_attach_to_gui(a->keyboard, gui, ViewDispatcherTypeFullscreen);
    view_dispatcher_add_view(a->keyboard, 0, text);
    view_dispatcher_switch_to_view(a->keyboard, 0);
    view_dispatcher_run(a->keyboard);
    view_dispatcher_remove_view(a->keyboard, 0);
    chat_keyboard_free(text);
    view_dispatcher_free(a->keyboard);
    a->keyboard = NULL;
    view_port_enabled_set(a->viewport, true);
}
static void edit_name(App* a, Gui* gui) {
    char name[LORA_NAME_MAX + 1];
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    memcpy(name, a->model.node_name, sizeof(name));
    furi_mutex_release(a->mutex);
    edit_text(a, gui, name, LORA_NAME_MAX, "Node name", false);
    if(!a->keyboard_saved) return;
    bool valid = lora_name_valid(name);
    bool ok =
        valid &&
        saved_struct_save(EXT_PATH("apps_data/lora_detect/name.bin"), name, sizeof(name), 0xBB, 1);
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    if(ok) memcpy(a->model.node_name, name, sizeof(name));
    a->model.settings_error = !ok;
    a->model.name_invalid = !valid;
    a->model.channel_invalid = false;
    furi_mutex_release(a->mutex);
}
static void edit_channel(App* a, Gui* gui) {
    char name[LORA_MC_CHANNEL_MAX + 1];
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    memcpy(name, a->model.hashtag, sizeof(name));
    furi_mutex_release(a->mutex);
    edit_text(a, gui, name, LORA_MC_CHANNEL_MAX, "MC hashtag", true);
    if(!a->keyboard_saved) return;
    LoraMcChannel channel = {0};
    bool valid = !name[0] || lora_mc_channel_init(&channel, name);
    bool ok = valid && saved_struct_save(
                           EXT_PATH("apps_data/lora_detect/hashtag.bin"),
                           name,
                           sizeof(name),
                           0xBC,
                           1);
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    if(ok) {
        a->channel = channel;
        memcpy(a->model.hashtag, name, sizeof(name));
    }
    a->model.settings_error = !ok;
    a->model.channel_invalid = !valid;
    a->model.name_invalid = false;
    furi_mutex_release(a->mutex);
}
static void compose_message(App* a, Gui* gui) {
    bool mt = tx_actions[a->model.tx_row] == LoraTxMtCompose;
    bool direct = tx_actions[a->model.tx_row] == LoraTxMcDirect;
    size_t limit = mt || direct ? LORA_MT_MESSAGE_MAX :
                                  lora_mc_message_limit(a->model.node_name);
    a->draft[limit] = 0;
    edit_text(a, gui, a->draft, limit,
              mt ? "LongFast" : direct ? "MC private" : "MC Public", false);
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    a->model.tx_review = a->keyboard_saved && a->draft[0];
    snprintf(a->model.tx_preview, sizeof(a->model.tx_preview), "%s", a->draft);
    furi_mutex_release(a->mutex);
    view_port_enabled_set(a->viewport, true);
}

static void input(InputEvent* event, void* context) {
    App* a = context;
    furi_message_queue_put(a->input, event, 0);
}

int32_t lora_detect_app(void* context) {
    UNUSED(context);
    App* a = malloc(sizeof(App));
    memset(a, 0, sizeof(*a));
    a->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    a->input = furi_message_queue_alloc(8, sizeof(InputEvent));
    a->stream = furi_stream_buffer_alloc(STREAM_BYTES, sizeof(uint32_t));
    a->notifications = furi_record_open(RECORD_NOTIFICATION);
    a->storage = furi_record_open(RECORD_STORAGE);
    storage_simply_mkdir(a->storage, EXT_PATH("apps_data/lora_detect"));
    load_settings(a);
    a->model.log_error = !log_phone_report(a, NULL, 1000, 0);
    a->model.details = true;
    a->viewport = view_port_alloc();
    view_port_draw_callback_set(a->viewport, draw, a);
    view_port_input_callback_set(a->viewport, input, a);
    Gui* gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(gui, a->viewport, GuiLayerFullscreen);
    a->worker = furi_thread_alloc_ex("LoRaRx", 4096, worker, a);
    furi_thread_start(a->worker);
    bool running = true;
    while(running) {
        InputEvent event;
        if(furi_message_queue_get(a->input, &event, furi_ms_to_ticks(100)) == FuriStatusOk) {
            bool save = false, preview_sound = false, wake_screen = false, compose = false,
                 rename = false, edit_hashtag = false, refresh_list = false,
                 newest_contact = false;
            furi_mutex_acquire(a->mutex, FuriWaitForever);
            Model* m = &a->model;
            if(m->tx_menu) {
                if(m->contacts_open &&
                   (event.type == InputTypeShort || event.type == InputTypeRepeat)) {
                    if(event.key == InputKeyBack && event.type == InputTypeShort)
                        m->contacts_open = false;
                    else if(event.key == InputKeyUp && m->contact_row) {
                        --m->contact_row;
                        refresh_list = true;
                    } else if(event.key == InputKeyDown &&
                              m->contact_row + 1 < m->contact_count) {
                        ++m->contact_row;
                        refresh_list = true;
                    } else if(event.key == InputKeyOk && event.type == InputTypeShort &&
                              m->contact_valid) {
                        memcpy(a->tx_recipient, a->contact_cursor_key, 32);
                        unsigned shown = m->contact_row - m->contact_first;
                        memcpy(m->tx_contact, m->contact_names[shown], sizeof(m->tx_contact));
                        m->contacts_open = false;
                        a->draft[0] = 0;
                        compose = true;
                    }
                } else if(event.type == InputTypeShort) {
                    if(event.key == InputKeyBack) {
                        if(m->tx_busy || m->tx_pending)
                            m->tx_cancel = true;
                        else if(m->tx_review) {
                            m->tx_review = false;
                            compose = true;
                        } else
                            m->tx_menu = false;
                    } else if(!m->tx_busy && !m->tx_pending) {
                        if(!m->tx_review && event.key == InputKeyUp)
                            m->tx_row =
                                (m->tx_row + COUNT_OF(tx_actions) - 1) % COUNT_OF(tx_actions);
                        if(!m->tx_review && event.key == InputKeyDown)
                            m->tx_row = (m->tx_row + 1) % COUNT_OF(tx_actions);
                        if(event.key == InputKeyOk) {
                            LoraTxAction action = tx_actions[m->tx_row];
                            if(!m->tx_review && action == LoraTxMcDirect) {
                                m->contacts_open = true;
                                refresh_list = newest_contact = true;
                            } else if(!m->tx_review &&
                                      (action == LoraTxMcCompose || action == LoraTxMtCompose))
                                compose = true;
                            else {
                                m->tx_pending = true;
                                m->tx_review = false;
                            }
                            m->tx_cancel = false;
                            if(!m->contacts_open)
                                snprintf(m->tx_status, sizeof(m->tx_status), "Preparing...");
                        }
                    }
                }
            } else if(m->settings_open) {
                if(m->settings_wait_release) {
                    if(event.type == InputTypeRelease && event.key == InputKeyOk)
                        m->settings_wait_release = false;
                } else if(event.type == InputTypeShort || event.type == InputTypeRepeat) {
                    if(event.key == InputKeyBack)
                        m->settings_open = false;
                    else if(event.key == InputKeyUp)
                        m->setting_row = (m->setting_row + SETTINGS_COUNT - 1) % SETTINGS_COUNT;
                    else if(event.key == InputKeyDown)
                        m->setting_row = (m->setting_row + 1) % SETTINGS_COUNT;
                    else if(event.key == InputKeyRight || event.key == InputKeyOk) {
                        if(setting_ids[m->setting_row] == 0) m->logging = !m->logging;
                        if(setting_ids[m->setting_row] == 1) {
                            m->sound = !m->sound;
                            preview_sound = m->sound;
                        }
                        if(setting_ids[m->setting_row] == 2)
                            m->decode_mode = (m->decode_mode + 1) % 3;
                        if(setting_ids[m->setting_row] == 3) m->mt_crypto = !m->mt_crypto;
                        if(setting_ids[m->setting_row] == 4) m->backlight = !m->backlight;
                        if(setting_ids[m->setting_row] == 5) m->survey = !m->survey;
                        if(setting_ids[m->setting_row] == 6) m->mc_crypto = !m->mc_crypto;
                        if(setting_ids[m->setting_row] == 7)
                            m->requested = (m->requested + 1) % LORA_PROFILE_COUNT;
                        if(setting_ids[m->setting_row] == 8) m->survey = !m->survey;
                        if(setting_ids[m->setting_row] == 9) m->flood = !m->flood;
                        if(setting_ids[m->setting_row] == 10)
                            m->mc_hop_bytes = m->mc_hop_bytes % 3 + 1;
                        if(setting_ids[m->setting_row] == 11)
                            rename = true;
                        else if(setting_ids[m->setting_row] == 12)
                            edit_hashtag = true;
                        else
                            save = true;
                    }
                }
            } else if(event.type == InputTypeShort || event.type == InputTypeRepeat) {
                switch(event.key) {
                case InputKeyBack:
                    running = false;
                    break;
                case InputKeyLeft:
                    /* Deliberately inactive: no accidental channel changes. */
                    break;
                case InputKeyRight:
                    if(event.type == InputTypeShort) m->tx_menu = true;
                    wake_screen = true;
                    break;
                case InputKeyOk:
                    if(event.type == InputTypeShort) wake_screen = true;
                    break;
                case InputKeyUp:
                    if(m->scroll) --m->scroll;
                    break;
                case InputKeyDown:
                    if(m->scroll + 1 < m->count) ++m->scroll;
                    break;
                default:
                    break;
                }
            } else if(event.type == InputTypeLong && event.key == InputKeyOk) {
                m->settings_open = true;
                m->settings_wait_release = true;
            } else if(event.type == InputTypeLong && event.key == InputKeyUp) {
                m->details = !m->details;
            }
            furi_mutex_release(a->mutex);
            if(refresh_list) refresh_contacts(a, newest_contact);
            if(compose) compose_message(a, gui);
            if(rename) edit_name(a, gui);
            if(edit_hashtag) edit_channel(a, gui);
            if(wake_screen) notification_message(a->notifications, &sequence_display_backlight_on);
            if(save) save_settings(a);
            if(preview_sound) notification_message(a->notifications, &packet_sound);
        }
        view_port_update(a->viewport);
    }
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    a->model.stop = true;
    furi_mutex_release(a->mutex);
    furi_thread_join(a->worker);
    furi_thread_free(a->worker);
    if(a->decode_worker) {
        furi_thread_join(a->decode_worker);
        furi_thread_free(a->decode_worker);
        furi_message_queue_free(a->decode_jobs);
    }
    view_port_enabled_set(a->viewport, false);
    gui_remove_view_port(gui, a->viewport);
    view_port_free(a->viewport);
    furi_record_close(RECORD_GUI);
    furi_record_close(RECORD_STORAGE);
    furi_record_close(RECORD_NOTIFICATION);
    furi_stream_buffer_free(a->stream);
    furi_message_queue_free(a->input);
    furi_mutex_free(a->mutex);
    free(a->advert_metrics);
    free(a->payload);
    free(a);
    return 0;
}
