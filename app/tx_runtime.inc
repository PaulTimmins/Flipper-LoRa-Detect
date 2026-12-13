/* TX-only radio worker helpers. Included after the shared RX definitions. */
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
