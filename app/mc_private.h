#pragma once
#include "identity.h"
#include "payload.h"
#include <stddef.h>

/* Fill a signed, GPS-free chat-node flood advertisement. */
size_t lora_mc_advert_packet(
    uint8_t out[128], const LoraIdentity* identity, const char* name,
    uint32_t timestamp, uint8_t hop_width);
size_t lora_mc_ack_packet(
    uint8_t out[8], const uint8_t hash[6], uint8_t hash_length,
    uint8_t hop_width, uint8_t discriminator);
bool lora_mc_plain_ack_hash(const LoraPayloadResult* result, uint8_t hash[4]);
/* Encrypted private text to a contact with an unknown route: flood delivery. */
size_t lora_mc_direct_text_packet(
    uint8_t out[128], const LoraIdentity* identity, const uint8_t recipient[32],
    const char* text, uint32_t timestamp, uint8_t hop_width, uint8_t expected_ack[4]);

/* Authenticates and describes a private packet addressed to this identity.
 * For ordinary direct packets the caller supplies a known sender public key;
 * anonymous requests include their own sender public key. */
bool lora_mc_private_describe(
    LoraPayloadResult* result, const LoraIdentity* identity, const uint8_t sender_key[32]);
