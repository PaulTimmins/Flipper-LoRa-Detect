#include "../app/node_cache.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void advert(LoraNodeCache* cache, uint8_t hash, uint8_t suffix, const char* name) {
    LoraPayloadResult packet = {0};
    size_t len = strlen(name);
    assert(len && len <= 32);
    packet.data[0] = 0x11; /* advert, flood */
    packet.data[1] = 0; /* path */
    packet.data[2] = hash;
    packet.data[3] = suffix;
    packet.data[102] = 0x82; /* repeater with name */
    memcpy(packet.data + 103, name, len);
    packet.length = 103 + len;
    packet.status = LoraPayloadCrcOk;
    packet.payload_complete = true;
    packet.packet_type = 4;
    memcpy(packet.name, name, len + 1);
    lora_node_cache_observe(cache, &packet);
}

static bool route_lookup(void* context, const uint8_t* prefix, unsigned length, char name[33]) {
    (void)context;
    if(length != 2 || prefix[0] != 0xce || prefix[1] != 0xac) return false;
    strcpy(name, "PaulHouse");
    return true;
}

int main(void) {
    LoraNodeCache cache = {0};
    advert(&cache, 0x3f, 1, "PaulHouse");
    advert(&cache, 0xfd, 2, "Subty");
    LoraPayloadResult request = {0};
    request.data[0] = 0x01; /* encrypted request, flood */
    request.data[1] = 0;
    request.data[2] = 0x3f;
    request.data[3] = 0xfd;
    request.length = 6;
    request.packet_type = 0;
    request.status = LoraPayloadCrcOk;
    request.payload_complete = true;
    assert(lora_node_cache_enrich(&cache, &request, NULL, NULL));
    assert(strstr(request.detail, "Subty?") && strstr(request.detail, "PaulHous?"));
    assert(strstr(request.detail, "subtype hidden"));

    LoraPayloadResult anon = {0};
    anon.data[0] = 0x1d; /* anonymous request, flood */
    anon.data[1] = 0;
    anon.data[2] = 0x3f;
    anon.data[3] = 0xfd;
    anon.data[4] = 2;
    anon.length = 38;
    anon.packet_type = 7;
    anon.status = LoraPayloadCrcOk;
    anon.payload_complete = true;
    assert(lora_node_cache_enrich(&cache, &anon, NULL, NULL));
    assert(strstr(anon.detail, "Subty?") && strstr(anon.detail, "PaulHou?"));
    assert(strstr(anon.detail, "subtype hidden"));

    advert(&cache, 0x3f, 3, "Collision");
    assert(lora_node_cache_enrich(&cache, &anon, NULL, NULL));
    assert(!strstr(anon.detail, "PaulHou"));
    request.status = LoraPayloadDamaged;
    assert(!lora_node_cache_enrich(&cache, &request, NULL, NULL));
    LoraPayloadResult group = {0};
    group.data[0] = 0x15;
    group.data[1] = 0x41; /* one hop, two-byte path hashes */
    group.data[2] = 0xce;
    group.data[3] = 0xac;
    group.length = 5;
    group.packet_type = 5;
    group.status = LoraPayloadCrcOk;
    group.payload_complete = true;
    assert(lora_node_cache_enrich(&cache, &group, route_lookup, NULL));
    assert(!strcmp(group.route_hint, "CEAC PaulHouse?"));
    LoraPayloadResult path = group;
    path.packet_type = 8;
    strcpy(path.route_hint, "via CEAC>F883");
    assert(lora_node_cache_enrich(&cache, &path, route_lookup, NULL));
    assert(!strcmp(path.route_hint, "via CEAC>F883"));
    puts("PASS advert cache name hints, anonymous source key, collision and CRC guard");
}
