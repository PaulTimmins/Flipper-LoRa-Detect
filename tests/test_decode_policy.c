#include "../app/decode_policy.h"
#include <assert.h>
#include <string.h>

int main(void) {
    LoraPayloadResult r = {0};
    r.status = LoraPayloadCrcOk;
    r.payload_complete = true;
    r.length = 22;
    r.data[0] = 0x0a; /* direct TXT_MSG */
    r.data[1] = 0x40; /* two-byte hop width, no hops */
    r.data[2] = 0x31; /* destination */
    r.data[3] = 0x44; /* source */
    assert(lora_decode_foreign_direct(&r, 1, 1, 0x72));
    assert(!lora_decode_foreign_direct(&r, 1, 1, 0x31));
    assert(!lora_decode_foreign_direct(&r, 1, 2, 0x72));
    r.crc_repaired = true;
    assert(!lora_decode_foreign_direct(&r, 1, 1, 0x72));
    r.crc_repaired = false;
    r.status = LoraPayloadDamaged;
    assert(!lora_decode_foreign_direct(&r, 1, 1, 0x72));
    r.status = LoraPayloadCrcOk;
    r.data[1] = 0x7f; /* malformed, 63 two-byte hops */
    assert(!lora_decode_foreign_direct(&r, 1, 1, 0x72));
    r.data[1] = 0x40;
    r.data[0] = 0x15; /* group chat: no destination */
    assert(!lora_decode_foreign_direct(&r, 1, 1, 0x72));
    return 0;
}
