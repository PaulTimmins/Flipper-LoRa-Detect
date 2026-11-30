#include "../app/channel_catalog.h"
#include "../app/transmit.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const uint8_t* data;
    size_t length;
} MemoryFile;

static bool read_at(void* context, uint32_t offset, void* out, size_t length) {
    MemoryFile* f = context;
    if(offset > f->length || length > f->length - offset) return false;
    memcpy(out, f->data + offset, length);
    return true;
}

static void put32(uint8_t* out, uint32_t value) {
    for(unsigned i = 0; i < 4; ++i) out[i] = value >> (8 * i);
}

static bool find_channel(const LoraMcChannel* channel, void* context) {
    LoraMcChannel* expected = context;
    return !strcmp(channel->name, expected->name) &&
           !memcmp(channel->key, expected->key, sizeof(channel->key));
}

int main(void) {
    FILE* file = fopen("../catalog/channels.bin", "rb");
    assert(file);
    assert(!fseek(file, 0, SEEK_END));
    long length = ftell(file);
    assert(length > 1040 && length < 131072);
    rewind(file);
    uint8_t* data = malloc((size_t)length);
    assert(data && fread(data, 1, (size_t)length, file) == (size_t)length);
    fclose(file);
    MemoryFile f = {.data = data, .length = (size_t)length};
    static const char* screenshot_names[] = {
        "#tgmeshtest", "#wardriving", "#test", "#longfast", "#bot",
        "#weather", "#chicago", "#eastsidemesh", "#michmesh",
        "#pikachu-monitor", "#public", "#pikachu-messages"};
    LoraMcChannel channel = {0};
    for(unsigned i = 0; i < sizeof(screenshot_names) / sizeof(screenshot_names[0]); ++i) {
        assert(lora_mc_channel_init(&channel, screenshot_names[i]));
        assert(lora_catalog_foreach(channel.hash, read_at, &f, find_channel, &channel));
    }
    data[0] ^= 1;
    assert(!lora_catalog_foreach(channel.hash, read_at, &f, find_channel, &channel));
    free(data);

    static const uint8_t public_key[16] = {
        0x8b, 0x33, 0x87, 0xe9, 0xc5, 0xcd, 0xea, 0x6a,
        0xc9, 0xe5, 0xed, 0xba, 0xa1, 0x15, 0xcd, 0x72};
    uint8_t mini[1040 + 1 + 16 + 6] = {0};
    memcpy(mini, "MCCAT001", 8);
    put32(mini + 8, 1);
    for(unsigned i = 0; i <= 256; ++i)
        put32(mini + 12 + 4 * i, 1040 + (i > 0x11 ? 23 : 0));
    mini[1040] = 6;
    memcpy(mini + 1041, public_key, 16);
    memcpy(mini + 1057, "public", 6);
    f = (MemoryFile){.data = mini, .length = sizeof(mini)};
    LoraPayloadResult r = {0};
    r.length = lora_mc_test_packet(r.data, 1, 1700000000, false);
    r.payload_complete = true;
    assert(lora_catalog_describe(&r, read_at, &f));
    assert(r.public_mac_ok && !strcmp(r.channel_name, "public"));
    assert(strstr(r.text, "Flipper bench: TEST 1"));
    r.data[r.length - 1] ^= 1;
    assert(!lora_catalog_describe(&r, read_at, &f));
    puts("PASS indexed catalogue, custom hashtag, MAC checked message, and malformed input");
}
