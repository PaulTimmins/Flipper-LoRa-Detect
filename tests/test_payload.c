#include "../app/payload.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static uint16_t test_crc16(const uint8_t* data, unsigned length) {
    uint16_t crc = 0;
    for(unsigned i = 0; i < length; ++i) {
        crc ^= (uint16_t)data[i] << 8;
        for(unsigned bit = 0; bit < 8; ++bit)
            crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
    }
    return crc;
}

static const uint8_t recovery_clear[20] = {
    0x15, 0x00, 0x11, 0x52, 0x10, 0x27, 0x88, 0x03, 0x54, 0x29,
    0x80, 0x63, 0x91, 0x35, 0x0b, 0xe1, 0x7a, 0x53, 0x26, 0x42};
static bool recovery_validator(LoraPayloadResult* r, void* context) {
    unsigned* calls = context;
    ++*calls;
    return r->length == sizeof(recovery_clear) &&
           !memcmp(r->data, recovery_clear, sizeof(recovery_clear));
}
static void prepare_crc_recovery(LoraPayload* p, const unsigned* errors, unsigned count) {
    lora_payload_init(p, NULL, NULL);
    p->has_crc = true;
    p->result.length = sizeof(recovery_clear);
    p->result.sf = 7;
    p->result.payload_complete = true;
    p->result.crc_present = true;
    p->need = 2 * sizeof(recovery_clear) + 4;
    p->nibble_count = p->need;
    unsigned whitening = 255;
    for(unsigned i = 0; i < sizeof(recovery_clear); ++i) {
        unsigned encoded = recovery_clear[i] ^ whitening;
        p->nibbles[2 * i] = encoded & 15;
        p->nibbles[2 * i + 1] = encoded >> 4;
        unsigned fb =
            ((whitening >> 7) ^ (whitening >> 5) ^ (whitening >> 4) ^ (whitening >> 3)) & 1;
        whitening = ((whitening << 1) | fb) & 255;
    }
    uint16_t crc = test_crc16(recovery_clear, sizeof(recovery_clear) - 2) ^
                   recovery_clear[sizeof(recovery_clear) - 1] ^
                   (recovery_clear[sizeof(recovery_clear) - 2] << 8);
    for(unsigned i = 0; i < 4; ++i)
        p->nibbles[2 * sizeof(recovery_clear) + i] = (crc >> (4 * i)) & 15;
    for(unsigned i = 0; i < p->need; ++i) {
        for(unsigned v = 0; v < 16; ++v)
            p->metrics[i][v] = -127;
        p->metrics[i][p->nibbles[i]] = 0;
    }
    for(unsigned i = 0; i < count; ++i) {
        unsigned pos = errors[i], correct = p->nibbles[pos];
        p->nibbles[pos] ^= 1;
        p->metrics[pos][correct] = -1;
        p->metrics[pos][p->nibbles[pos]] = 0;
    }
    whitening = 255;
    for(unsigned i = 0; i < sizeof(recovery_clear); ++i) {
        p->result.data[i] =
            (p->nibbles[2 * i] | (p->nibbles[2 * i + 1] << 4)) ^ whitening;
        unsigned fb =
            ((whitening >> 7) ^ (whitening >> 5) ^ (whitening >> 4) ^ (whitening >> 3)) & 1;
        whitening = ((whitening << 1) | fb) & 255;
    }
    p->result.received_crc = p->nibbles[40] | (p->nibbles[41] << 4) |
                             (p->nibbles[42] << 8) | (p->nibbles[43] << 12);
    p->result.computed_crc = test_crc16(p->result.data, 18) ^ p->result.data[19] ^
                             (p->result.data[18] << 8);
}

int main(void) {
    LoraPayloadResult r = {0};
    r.length = r.decoded_bytes = 26;
    r.data[0] = 0x21; /* PATH, flood route. */
    r.data[1] = 0x42; /* Two hops, two bytes per hash. */
    r.data[2] = 0xCE;
    r.data[3] = 0xAC;
    r.data[4] = 0xF8;
    r.data[5] = 0x83;
    r.data[6] = 0x3F;
    r.data[7] = 0xFD;
    assert(lora_payload_describe(&r) && r.packet_type == 8);
    assert(!strcmp(r.detail, "via CEAC>F883") && !strcmp(r.route_hint, r.detail));
    assert(!r.name[0] && r.hops == 2);
    r.data[1] = 0x40; /* Encrypted returned route; no visible outer hops. */
    r.data[2] = 0x3F;
    r.data[3] = 0xFD;
    assert(lora_payload_describe(&r) && !strcmp(r.detail, "0 hops 3F<-FD"));
    assert(!strcmp(r.route_hint, r.detail));
    r.data[1] = 0xC1; /* Reserved four-byte hash width. */
    assert(!lora_payload_describe(&r) && r.packet_type == -1 && !r.route_hint[0]);
    memset(&r, 0, sizeof(r));
    r.length = r.decoded_bytes = 30;
    r.data[0] = 0x20; /* Transport flood adds four codes before path length. */
    r.data[5] = 0x83; /* Three hops, three-byte hashes. */
    uint8_t path3[] = {0x01, 0x02, 0x03, 0xAA, 0xBB, 0xCC, 0x10, 0x20, 0x30};
    memcpy(r.data + 6, path3, sizeof(path3));
    assert(lora_payload_describe(&r) && r.packet_type == 8 && r.hops == 3);
    assert(!strcmp(r.detail, "via 010203>AABBCC>102030"));
    assert(!strcmp(r.route_hint, "via 010203>AABBCC>102030"));
    memset(&r, 0, sizeof(r));
    r.length = 111;
    r.data[0] = 0x11;
    r.data[102] = 0x82;
    memcpy(r.data + 103, "TestNode", 8);
    assert(lora_payload_describe(&r));
    assert(r.packet_type == 4 && r.node_type == 2 && !strcmp(r.name, "TestNode"));
    r.data[1] = 0xff; /* path extends beyond the packet */
    assert(!lora_payload_describe(&r) && r.packet_type == -1 && !r.name[0]);
    r.data[1] = 0;
    r.data[102] = 0x92; /* position indicated but truncated */
    r.length = 107;
    assert(!lora_payload_describe(&r) && !r.name[0]);
    r.length = 111;
    r.data[102] = 0x82;
    r.data[103] = 1;
    assert(lora_payload_describe(&r) && r.name[0] == '?');
    r.data[0] = 0x13; /* transport-direct routing prefix */
    assert(!lora_payload_describe(&r));
    r.data[0] = 0xd1; /* unsupported version */
    assert(!lora_payload_describe(&r));
    memset(&r, 0, sizeof(r));
    r.length = r.decoded_bytes = 120;
    r.payload_complete = true;
    r.status = LoraPayloadDamaged;
    r.data[0] = 0x12;
    r.data[1] = 6; /* Corrupted route length: body actually starts at byte 2. */
    r.data[102] = 0x92;
    memcpy(r.data + 111, "PXulHous#", 9);
    uint8_t original[255];
    memcpy(original, r.data, sizeof(original));
    assert(lora_payload_describe(&r) && r.packet_type == 4);
    assert(!strcmp(r.name, "PXulHous#") && strstr(r.detail, "inferred"));
    assert(r.status == LoraPayloadDamaged && !memcmp(original, r.data, sizeof(original)));
    r.data[103] = 0x92; /* A second plausible name layout is ambiguous. */
    lora_payload_describe(&r);
    assert(!r.name[0]);
    r.data[103] = 0;
    r.status = LoraPayloadCrcOk;
    lora_payload_describe(&r);
    assert(!r.name[0]); /* No layout guessing on verified data. */
    uint32_t rng = 7;
    for(unsigned n = 0; n < 10000; ++n) {
        r.length = n % 256;
        for(unsigned j = 0; j < r.length; ++j) {
            rng = 1664525u * rng + 1013904223u;
            r.data[j] = rng >> 24;
        }
        lora_payload_describe(&r);
        assert(memchr(r.name, 0, sizeof(r.name)));
    }
    LoraPayload* p = malloc(sizeof(*p));
    assert(p);
    lora_payload_init(p, NULL, NULL);
    LoraDetection e = {.sf = 11, .bandwidth = 250000, .sync = 0x2b};
    assert(!lora_payload_start(p, &e));
    e.sf = 7;
    e.bandwidth = 62500;
    e.sync = 0x12;
    assert(!lora_payload_start(p, &e)); /* no preamble history */
    p->active = true;
    lora_payload_init(p, NULL, NULL);
    assert(!p->active && !p->pulse_count && !p->advert_copies);
    /* A truncated capture must not classify its zero-initialized data as REQ. */
    p->active = true;
    p->header = false;
    p->result.length = 22;
    p->result.packet_type = -1;
    p->nibble_count = 4;
    p->nibbles[0] = p->nibbles[1] = 15;
    p->nibbles[2] = p->nibbles[3] = 0;
    lora_payload_end(p);
    assert(!p->active && !p->result.payload_complete);
    assert(p->result.status == LoraPayloadDamaged && p->result.packet_type == -1);
    assert(p->result.decoded_bytes == 2 && p->result.data[0] == 0 && p->result.data[1] == 0xfe);
    LoraPayloadResult full = p->result;
    full.payload_complete = true;
    assert(lora_payload_better(&full, &p->result));
    LoraPayloadResult prior = p->result;
    prior.format_score = 4;
    assert(lora_payload_better(&prior, &p->result));
    prior.quality = -1;
    assert(!lora_payload_better(&prior, &p->result));
    lora_payload_init(p, NULL, NULL);
    p->active = p->header = true;
    lora_payload_end(p);
    assert(p->result.status == LoraPayloadHeaderFailed && !p->result.decoded_bytes);
    static const unsigned two_errors[] = {8, 33};
    prepare_crc_recovery(p, two_errors, 2);
    unsigned validator_calls = 0;
    p->channel_mac = recovery_validator;
    p->context = &validator_calls;
    assert(lora_payload_recover_crc(p));
    assert(validator_calls && p->result.public_mac_ok);
    assert(p->result.crc_repaired && p->result.crc_corrections == 2);
    assert(p->result.received_crc == p->result.computed_crc);
    assert(!memcmp(p->result.data, recovery_clear, sizeof(recovery_clear)));
    static const unsigned four_errors[] = {8, 15, 33, 42};
    prepare_crc_recovery(p, four_errors, 4);
    for(unsigned pos = 4; pos <= 14; pos += 2) {
        if(pos == 8) continue;
        p->metrics[pos][p->nibbles[pos] ^ 1] = -2; /* plausible wrong decoys */
    }
    assert(lora_payload_recover_crc(p));
    assert(p->result.crc_corrections == 4);
    assert(!memcmp(p->result.data, recovery_clear, sizeof(recovery_clear)));
    static const unsigned crc_error[] = {41};
    prepare_crc_recovery(p, crc_error, 1);
    assert(lora_payload_recover_crc(p) && p->result.crc_corrections == 1);
    assert(!memcmp(p->result.data, recovery_clear, sizeof(recovery_clear)));
    prepare_crc_recovery(p, NULL, 0);
    assert(!lora_payload_recover_crc(p) && !p->result.crc_repaired);
    static const unsigned too_many[] = {8, 10, 15, 33, 42};
    prepare_crc_recovery(p, too_many, 5);
    uint8_t damaged[sizeof(recovery_clear)];
    memcpy(damaged, p->result.data, sizeof(damaged));
    assert(!lora_payload_recover_crc(p) && !p->result.crc_repaired);
    assert(!memcmp(p->result.data, damaged, sizeof(damaged)));
    prepare_crc_recovery(p, two_errors, 2);
    p->has_crc = false;
    assert(!lora_payload_recover_crc(p) && !p->result.crc_repaired);
    p->has_crc = true;
    p->result.meshtastic = true;
    assert(!lora_payload_recover_crc(p));
    p->result.meshtastic = false;
    p->result.length = 133;
    p->need = 2 * p->result.length + 4;
    p->nibble_count = p->need;
    assert(!lora_payload_recover_crc(p));
    free(p);
    puts("PASS payload parser bounds, malformed frames, unsupported PHY, and reset");
}
