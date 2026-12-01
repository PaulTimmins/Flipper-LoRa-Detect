#include "../app/node_index.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t disk[40000];
static uint32_t used;

static bool read_at(void* ctx, uint32_t at, void* out, size_t len) {
    (void)ctx;
    if(at > used || len > used - at) return false;
    memcpy(out, disk + at, len);
    return true;
}
static bool write_at(void* ctx, uint32_t at, const void* data, size_t len) {
    (void)ctx;
    if(at > used || len > sizeof(disk) - at) return false;
    memcpy(disk + at, data, len);
    if(at + len > used) used = at + len;
    return true;
}
static uint32_t size(void* ctx) {
    (void)ctx;
    return used;
}

int main(void) {
    LoraNodeIndexIo io = {NULL, read_at, write_at, size};
    uint8_t first[32] = {0xCE, 0xAC}, second[32] = {0xCE, 0xAD};
    char name[33];
    uint8_t key[32];
    assert(lora_node_index_init(&io) && used == 1032);
    assert(lora_node_index_put(&io, first, "PaulHouse") == LoraNodeIndexUpdated);
    assert(lora_node_index_lookup(&io, first, 1, name) && !strcmp(name, "PaulHouse"));
    assert(lora_node_index_put(&io, second, "Another") == LoraNodeIndexUpdated);
    assert(!lora_node_index_lookup(&io, first, 1, name));
    assert(!lora_node_index_lookup_key(&io, first, 1, key));
    assert(lora_node_index_lookup(&io, first, 2, name) && !strcmp(name, "PaulHouse"));
    assert(lora_node_index_lookup_key(&io, first, 2, key) && !memcmp(key, first, 32));
    assert(lora_node_index_lookup(&io, second, 32, name) && !strcmp(name, "Another"));
    uint32_t before = used;
    assert(lora_node_index_put(&io, first, "Rooftop") == LoraNodeIndexUpdated);
    assert(lora_node_index_put(&io, first, "Rooftop") == LoraNodeIndexUnchanged);
    assert(used == before); /* same key updates in place */
    assert(lora_node_index_init(&io)); /* retained on another app start */
    assert(lora_node_index_lookup(&io, first, 2, name) && !strcmp(name, "Rooftop"));
    assert(lora_node_index_count(&io) == 2);
    assert(lora_node_index_contact(&io, 0, key, name) && !memcmp(key, first, 32) &&
           !strcmp(name, "Rooftop"));
    assert(lora_node_index_contact(&io, 1, key, name) && !memcmp(key, second, 32) &&
           !strcmp(name, "Another"));
    assert(!lora_node_index_contact(&io, 2, key, name));
    assert(!lora_node_index_lookup(&io, first, 4, name));
    puts("PASS persistent indexed node lookup, two-byte paths, collision and update");
}
