#include "mc_private.h"
#include "crypto/tweetnacl.h"
#include "protocol.h"
#include <stdio.h>
#include <string.h>

extern void lora_mc_hmac_sha256(
    const uint8_t key[32], const uint8_t* message, size_t length, uint8_t digest[32]);

size_t lora_mc_advert_packet(
    uint8_t out[128], const LoraIdentity* identity, const char* name,
    uint32_t timestamp, uint8_t hop_width) {
    if(!out || !identity || !lora_name_valid(name) || hop_width < 1 || hop_width > 3)
        return 0;
    size_t name_len = strlen(name);
    uint8_t message[53];
    memcpy(message, identity->mc_public, 32);
    for(unsigned i = 0; i < 4; ++i) message[32 + i] = (uint8_t)(timestamp >> (8 * i));
    message[36] = 0x81; /* Chat node with name, deliberately no location flag. */
    memcpy(message + 37, name, name_len);
    out[0] = 0x11; /* ADVERT, flood route, v1. */
    out[1] = (hop_width - 1) << 6; /* Zero initial hops. */
    memcpy(out + 2, message, 36);
    if(lora_ed25519_sign_expanded(
           out + 38, message, 37 + name_len, identity->mc_private, identity->mc_public))
        return 0;
    memcpy(out + 102, message + 36, name_len + 1);
    return 103 + name_len;
}

bool lora_mc_private_describe(
    LoraPayloadResult* r, const LoraIdentity* identity, const uint8_t sender_key[32]) {
    if(!r || !identity || r->meshtastic || r->status != LoraPayloadCrcOk ||
       !r->payload_complete || r->crc_repaired || r->length < 7 || r->data[0] >> 6)
        return false;
    unsigned type = (r->data[0] >> 2) & 15;
    if(type != 0 && type != 1 && type != 2 && type != 7 && type != 8) return false;
    unsigned route = r->data[0] & 3;
    unsigned at = route == 0 || route == 3 ? 5 : 1;
    if(at >= r->length) return false;
    unsigned path = r->data[at++];
    unsigned width = (path >> 6) + 1;
    unsigned bytes = (path & 63) * width;
    if(width > 3 || bytes > 64 || bytes > r->length - at) return false;
    at += bytes;
    if(at >= r->length || r->data[at++] != identity->mc_public[0]) return false;
    const uint8_t* peer;
    if(type == 7) {
        if(r->length - at < 34) return false;
        peer = r->data + at;
        at += 32;
    } else {
        if(!sender_key || r->length - at < 3 || r->data[at] != sender_key[0]) return false;
        peer = sender_key;
        ++at;
    }
    if(!peer || r->length - at < 18 || (r->length - at - 2) % 16) return false;
    uint8_t secret[32], digest[32], plain[240];
    if(lora_ed25519_exchange(secret, peer, identity->mc_private)) return false;
    const uint8_t* cipher = r->data + at + 2;
    size_t cipher_len = r->length - at - 2;
    lora_mc_hmac_sha256(secret, cipher, cipher_len, digest);
    if((digest[0] ^ r->data[at]) | (digest[1] ^ r->data[at + 1])) {
        memset(secret, 0, sizeof(secret));
        return false;
    }
    memcpy(plain, cipher, cipher_len);
    lora_aes128_ecb_decrypt(plain, cipher_len, secret);
    memset(secret, 0, sizeof(secret));
    if(type == 2 && cipher_len >= 6) {
        unsigned text_type = plain[4] >> 2;
        unsigned skip = text_type == 2 ? 9 : 5;
        if((text_type == 0 || text_type == 2) && cipher_len > skip) {
            size_t n = 0;
            while(skip + n < cipher_len && plain[skip + n] && n < sizeof(r->text) - 1) {
                uint8_t c = plain[skip + n];
                r->text[n++] = c >= 32 && c != 127 ? c : ' ';
            }
            r->text[n] = 0;
            snprintf(r->detail, sizeof(r->detail), "Private: %.38s", r->text);
            r->packet_type = 18;
        } else
            snprintf(r->detail, sizeof(r->detail), "Private text type %u", text_type);
    } else if(type == 0 && cipher_len >= 5)
        snprintf(r->detail, sizeof(r->detail), "To Flipper: request type %u", plain[4]);
    else
        snprintf(r->detail, sizeof(r->detail), "To Flipper: MAC match type %u", type);
    memset(plain, 0, sizeof(plain));
    return true;
}
