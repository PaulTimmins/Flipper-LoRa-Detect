# Background decoder regression check

`device_check.c` includes the real application workers. It runs live receive while
replaying one bounded saved snippet, injects 32 busy arrivals through `detected`,
and writes the retained history and completion status. It does not transmit.
The temporary app has no screen or button handler; allow it to finish (up to two
minutes plus worker shutdown). Only run it when the device is available for testing.

To stage a temporary ufbt project, copy `device_check.c` as `check.c`, and copy
`app/*.{c,h}` into the same
directory, along with `app/crypto/` as a subdirectory. Use this manifest:

```python
App(appid="lora_check", name="LoRa Check", apptype=FlipperAppType.EXTERNAL,
    entry_point="lora_check_app", requires=["gui"], stack_size=4096,
    sources=["check.c", "payload.c", "detector.c", "report.c", "protocol.c", "channel_catalog.c",
             "mc_public.c", "transmit_packet.c", "transmit_wave.c", "chat_keyboard.c", "identity.c", "identity_name.c",
             "crypto/tweetnacl.c"])
```

Prepare at most 8192 pulse words from a bounded SF7/BW62500 capture, including
preamble history. Each little-endian uint32 contains duration in microseconds in
bits 0–30 and high level in bit 31. Upload it to
`/ext/apps_data/lora_detect/check.bin`, then run `ufbt launch` in the staging folder.
Read `/ext/apps_data/lora_detect/check.txt` after completion.

For the private three-advert fixture, require `done=1`, `progress=100`, `seeded=3`,
`retained=3`, `skipped>=32`, no rows stuck in states 1 or 6, and the expected candidate
name in one row with state 3 (unverified). Inspect `lost` for receive starvation.
While the test runs, check that USB CLI `loader info` responds. Remove the test
FAP, input and report afterward, and reinstall/launch the production app.

## Integrated TX smoke check (0.6, 2026-10-11)

On official 1.4.3 / API 87.1, main-app MeshCore text was recovered from RTL-SDR IQ
with valid CRC/Public MAC (`Flipper bench: TEST 6`). Centered-chirp LongFast text
was independently recovered with valid CRC/default-key decrypt (`Flipper TEST 10`).
The main app subsequently logged a CRC-valid network rebroadcast with hop limit
3 -> 2, and the user confirmed the message in chat from `!b73539f8`.
The local MT NodeInfo request was also recovered from IQ with valid CRC, port 4,
want_response=true and hop limit zero. A subsequent packet addressed to the saved
Flipper ID was logged but failed receive CRC; do not count it as a verified reply.

CLI button smoke test passed: Left does not modify the channel, including in the
menu; Channel saves and reloads across app restart; Watch/Scan toggles save; Right
opens the four-action TX menu and OK emits one burst. TX returns to reception and
USB remains responsive, with approximately 12.5 KB total free heap. While running,
use small CLI storage chunks (512 bytes), since the default 8192-byte read buffer
can exceed the largest free block. Upload with the app closed; reconnect the CLI
before launching to release transfer allocations.

Private recording evidence is in `captures/tx-main/` (not committed). The host
check `check_transmit.py` demodulates the actual packed bitstream independently,
checks crypto with Python cryptography/HMAC, and rejects an undersized buffer.

The MC local query (tag 12) elicited a 40-byte repeater reply with the same tag,
key prefix `4E75BDF0`, RSSI -71 dBm. Its CRC failed, so the final UI counts such
a result as `?`, separately from CRC-checked `OK` replies. The SDR stalled during
that query recording; do not treat the partial IQ file as waveform validation.
Query classification tests cover mismatched tags, invalid routes, tentative vs
CRC-checked MC replies, and matched/unmatched MT request IDs.

Composer smoke check: the stock keyboard was used to type `Test`. Save opened the
preview without consuming a packet sequence; Back/edit and keyboard cancel also
left the sequence unchanged. Subsequent MC Public and LongFast sends each logged
the exact composed text, then returned to RX. The app remained responsive with
about 9.9 KB free while the keyboard was open and 11.2 KB after closing it.

Chat keyboard replacement smoke check: typed `A b!` using the visible Space key
and 123 punctuation page, selected Done, then explicitly sent once. The device
log recorded `Sent on MC Public: A b!`. The keyboard freed its view on Done,
and the app remained running and returned to reception. Build and diff checks passed.

Hop-width menu smoke check: existing radio v1 settings migrated with channel and
flood route preserved and width defaulting to 2. USB button tests cycled 2 -> 3
-> 1 -> 2, verified v2 saved bytes, restarted the app, and confirmed the next
selection was 3. Restored 2 and left reception running. No RF test send was
needed; host tests cover the generated path byte and waveform CRC.

Decoder-memory regression: the expanded app previously started without a decoder
(about 29 KB heap free after startup), and the startup-only allocation never
recovered. With the 20 KB lossless packed capture and deferred allocation, CLI
thread inspection confirms LoRaDecode exists with 10,168 bytes free. After one
MC numbered test send, LoRaDecode was actively processing RX again (about 40% CPU)
with 9,768 bytes free. The full host suite, packed capture boundary tests, and
maximum-length waveform tests pass with the smaller shared buffer.

Identity/name smoke check (2026-10-11): first launch on official 1.4.3 generated
independent saved keys and preserved the existing MT node number. The Name
keyboard saved a one-character edit; an app restart preserved both that name and
the identity file digest. Restored the original generated name through the
keyboard. No private key bytes were printed or exported. A maximum-name MT local
NodeInfo query logged `Sent; listening (no ACK)` (sequence 26), then thread
inspection showed LoRaDecode actively processing again. This checks device TX
completion and RX recovery, not independent over-the-air receipt of that query.
The current 16 KB capture plus temporary 2 KB TX extension passes the full host
suite, including maximum-length waveform recovery and independent Ed25519/X25519
checks. SD-card migration to another physical device was not hardware-tested.

CRC candidate recovery (local build, 2026-11-30): the host unit test repairs
synthetic one-, two-, and four-nibble errors, including an error in the received
CRC; it rejects already-valid packets, no-CRC and MT packets, five-error cases,
and packets beyond the stored metric window. The full host suite passes, and
official 1.4.3/API87.1 and 1.5.1/API88.2 SDK builds complete. Replaying three
saved RAW files produced no new repaired packets, so no field recovery-rate gain
is claimed. No on-device memory or timing check was possible without a connected
Flipper; check decoder availability and responsiveness before releasing this
change broadly.

Live 1.5.1 smoke check (2026-11-30): the first local build launched and logged
MeshCore detections, but `top` showed no LoRaDecode thread. The largest free heap
block was 26,416 bytes, smaller than the decoder workspace, so capture decoding
could not start despite 41 KB total free. The pulse-history ring was reduced
from 256 to 160 entries, retaining more than the 32-symbol preamble needs.
Host tests, including edge-refinement waveforms, pass; on-device confirmation
followed on the replacement build. `top` then showed LoRaDecode running with
about 11 KB free heap and a 1,284-byte minimum unused decoder stack. Live
traffic produced a CRC-valid 34-byte packet and a 40-byte one-nibble repair
labeled `crc_repaired_tentative`; the latter was an encrypted request with no
independent channel MAC. The app and USB CLI remained responsive. A live Public
message did not arrive during this short check, so MAC-assisted repair ranking
still has only host coverage.

SD catalogue smoke check (2026-11-30): uploaded `channels.bin` (81,375 bytes)
and the catalogue-enabled app on official 1.5.1. LoRaDecode stayed present with
about 9 KB free heap. Eight received MeshCore group packets carried channel
hash `0x8D`; the indexed bucket contained 19 suggestions, none passed the
channel MAC. The app correctly left their channel names unknown and continued
logging CRC-valid packets. Decoder stack minimum unused space was 1,172 bytes.
The successful catalogue MAC fixture was host-tested; no catalogue channel
match was heard during this device check.

GPS-free advert / addressed-private build (2026-11-30): the independent host
test verified the Ed25519 signature, no-location appdata, X25519 shared secret,
private ciphertext MAC/decrypt, and coherent demodulation of the 110-byte OOK
advert waveform to an exact packet and LoRa CRC. On official 1.5.1, the first
on-device signing path overflowed the radio worker stack. Signing was moved to
the decoder thread. The device log then recorded `TX action=6 id=88 ... Sent`;
the nearby repeater initially did not report a new node. A subsequent send of
the lower-memory build was received as the Flipper advertisement, as confirmed
by the user on the MeshCore node.
The first 6 KB decoder-stack build later exhausted heap under live reception.
The final build uses a 5 KB decoder stack and four retained results per capture;
after a live completed decode, `top` showed LoRaDecode and LoRaRx running, about
6.7 KB free heap, and 2.3 KB minimum unused decoder stack. A full queue now
skips the decode job rather than asserting. A first live private text packet was
CRC-valid but shown as encrypted because its sender's full-key advert arrived
41 seconds later. Independent replay with the now-cached key authenticated and
decrypted that packet as `Test!`. The ACK-enabled build starts on official 1.5.1
with about 5.2 KB free heap and 2.5 KB unused decoder stack before new traffic.
Live private decryption and remote delivery acknowledgment still need a second
message after the sender-key cache is populated.

Contact-list / outbound private build (2026-11-30): the first picker attempted
to open `nodes.idx` through a second SD handle while the decoder held it and
blocked the app UI. The picker was changed to request pages from the decoder's
existing handle without waiting in the GUI thread. On official firmware 1.5.1,
the list and Up/Down/Back controls worked. The user selected PaulTest, sent a
private message, and confirmed that PaulTest received it. The host test also
decrypted the generated packet independently and generated its bounded waveform.

Receipt-display build (2026-11-30): the recent outbound ACK hash is matched
against CRC-valid plain ACKs and MAC-authenticated encrypted Path returns.
Hashes of ACKs transmitted by the Flipper are kept briefly so repeater echoes
are removed from traffic history. The user confirmed inbound private text
remained visible after those echoes. Sending `Test` to PaulTest displayed
`MC DM delivered`, `PaulTest`, `Delivered: Test` on the Flipper.
