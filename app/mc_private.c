#include "mc_private.h"
#include "crypto/tweetnacl.h"
#include "protocol.h"
#include "transmit.h"
#include <stdio.h>
#include <string.h>

extern void lora_mc_hmac_sha256(
    const uint8_t key[32], const uint8_t* message, size_t length, uint8_t digest[32]);
extern void lora_mc_sha256(const uint8_t* message, size_t length, uint8_t digest[32]);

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

size_t lora_mc_ack_packet(
    uint8_t out[8], const uint8_t hash[6], uint8_t hash_length,
    uint8_t hop_width, uint8_t discriminator) {
    if(!out || !hash || (hash_length != 4 && hash_length != 6) ||
       hop_width < 1 || hop_width > 3) return 0;
    out[0] = 0x0d; /* ACK, flood route, v1. */
    out[1] = (hop_width - 1) << 6;
    memcpy(out + 2, hash, hash_length);
    if(hash_length == 6) out[7] = discriminator;
    return hash_length + 2;
}

bool lora_mc_plain_ack_hash(const LoraPayloadResult* r, uint8_t hash[4]) {
    if(!r || !hash || r->meshtastic || r->status != LoraPayloadCrcOk ||
       !r->payload_complete || r->crc_repaired || r->length < 6 ||
       r->data[0] >> 6 || ((r->data[0] >> 2) & 15) != 3) return false;
    unsigned route = r->data[0] & 3;
    unsigned at = route == 0 || route == 3 ? 5 : 1;
    if(at >= r->length) return false;
    unsigned path = r->data[at++], width = (path >> 6) + 1;
    unsigned bytes = (path & 63) * width;
    if(width > 3 || bytes > r->length - at || r->length - at - bytes < 4)
        return false;
    memcpy(hash, r->data + at + bytes, 4);
    return true;
}

size_t lora_mc_direct_text_packet(
    uint8_t out[128], const LoraIdentity* identity, const uint8_t recipient[32],
    const char* text, uint32_t timestamp, uint8_t hop_width, uint8_t expected_ack[4]) {
    if(!out || !identity || !recipient || !text || hop_width < 1 || hop_width > 3 ||
       !identity->mc_public[0] || !recipient[0]) return 0;
    size_t text_len = strlen(text);
    if(!text_len || text_len > LORA_MT_MESSAGE_MAX) return 0;
    uint8_t secret[32], digest[32];
    if(lora_ed25519_exchange(secret, recipient, identity->mc_private)) return 0;
    out[0] = 0x09; /* TXT_MSG, flood route, v1. */
    out[1] = (hop_width - 1) << 6;
    out[2] = recipient[0];
    out[3] = identity->mc_public[0];
    size_t clear_len = 5 + text_len;
    size_t encrypted_len = (clear_len + 15) & ~(size_t)15;
    uint8_t* cipher = out + 6;
    memset(cipher, 0, encrypted_len);
    for(unsigned i = 0; i < 4; ++i) cipher[i] = (uint8_t)(timestamp >> (8 * i));
    cipher[4] = 0; /* first attempt, TXT_TYPE_PLAIN */
    memcpy(cipher + 5, text, text_len);
    if(expected_ack) {
        uint8_t input[5 + LORA_MT_MESSAGE_MAX + 32];
        memcpy(input, cipher, clear_len);
        memcpy(input + clear_len, identity->mc_public, 32);
        lora_mc_sha256(input, clear_len + 32, digest);
        memcpy(expected_ack, digest, 4);
        memset(input, 0, sizeof(input));
    }
    lora_aes128_ecb_encrypt(cipher, encrypted_len, secret);
    lora_mc_hmac_sha256(secret, cipher, encrypted_len, digest);
    out[4] = digest[0];
    out[5] = digest[1];
    memset(secret, 0, sizeof(secret));
    memset(digest, 0, sizeof(digest));
    return 6 + encrypted_len;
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
    uint8_t secret[32], digest[32], plain[255];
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
            size_t raw_len = 0;
            while(skip + raw_len < cipher_len && plain[skip + raw_len]) ++raw_len;
            size_t shown = raw_len < sizeof(r->text) - 1 ? raw_len : sizeof(r->text) - 1;
            for(size_t i = 0; i < shown; ++i) {
                uint8_t c = plain[skip + i];
                r->text[i] = c >= 32 && c != 127 ? c : ' ';
            }
            r->text[shown] = 0;
            snprintf(r->detail, sizeof(r->detail), "Private: %.38s", r->text);
            r->packet_type = 18;
            if(skip + raw_len < cipher_len) {
                /* MeshCore ACK = SHA256(timestamp, flags, text, key)[:4].
                 * Plain messages add an extended-attempt byte and a random
                 * packet discriminator; signed text uses a four-byte ACK. */
                uint8_t input[255 + 32], hash[32];
                unsigned prefix = text_type == 2 ? 9 : 5;
                memcpy(input, plain, prefix + raw_len);
                memcpy(input + prefix + raw_len,
                       text_type == 2 ? identity->mc_public : peer, 32);
                lora_mc_sha256(input, prefix + raw_len + 32, hash);
                memcpy(r->private_ack, hash, 4);
                if(text_type == 0) {
                    r->private_ack[4] = skip + raw_len + 1 < cipher_len ?
                                             plain[skip + raw_len + 1] :
                                             0;
                    r->private_ack_len = 6;
                } else
                    r->private_ack_len = 4;
                memset(input, 0, sizeof(input));
            }
        } else
            snprintf(r->detail, sizeof(r->detail), "Private text type %u", text_type);
    } else if(type == 8 && cipher_len >= 6) {
        unsigned path = plain[0], width = (path >> 6) + 1;
        unsigned at = 1 + (path & 63) * width;
        if(width <= 3 && at < cipher_len && (plain[at] & 15) == 3 &&
           cipher_len - at - 1 >= 4) {
            memcpy(r->receipt_hash, plain + at + 1, 4);
            r->receipt_valid = true;
            snprintf(r->detail, sizeof(r->detail), "Private path receipt");
        }
    } else if(type == 0 && cipher_len >= 5)
        snprintf(r->detail, sizeof(r->detail), "To Flipper: request type %u", plain[4]);
    else
        snprintf(r->detail, sizeof(r->detail), "To Flipper: MAC match type %u", type);
    memset(plain, 0, sizeof(plain));
    return true;
}
