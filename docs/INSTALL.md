# Install LoRa Mesh TX — no compiler required

1. Download **lora_detect-1.5.1.fap** for official firmware 1.5.1, or **lora_detect-1.4.3.fap** for official 1.4.3, plus **channels.bin**, from the [GitHub Releases page](https://github.com/PaulTimmins/Flipper-LoRa-Detect/releases). Expand **Assets** if needed. The Source code archives are for developers; they are not the app.
2. Connect your Flipper Zero to your computer with USB and open [qFlipper](https://flipper.net/pages/downloads).
3. Close any running app on the Flipper. In qFlipper, open **File Manager → SD Card → apps → Sub-GHz**. Create the Sub-GHz folder if it does not exist.
4. Remove the old `lora_detect.fap` or earlier firmware-specific copy. Rename the downloaded file to `lora_detect.fap`, then copy it into that folder. Keep only one LoRa Detect FAP there so the Apps menu has one entry.
5. In File Manager, copy `channels.bin` to **SD Card → apps_data → lora_detect → channels.bin**. Create the folders if needed. The app still runs without this optional file.
6. On the Flipper, open **Apps → Sub-GHz → LoRa Mesh TX**.

An SD card is required. No Python, compiler, Codex, external LoRa module, or custom firmware is needed. Presets and the icon are built into the app. Settings and logs are created on the SD card automatically. Replacing the app preserves them.

## Supported build

This prerelease builds for **official firmware 1.4.3 and 1.5.1, hardware target f7**. The 1.5.1 build was device-tested with live MeshCore packets and the SD channel catalogue. The 1.4.3 build passes its official SDK build and host checks. Flipper apps embed a firmware API version. If a later firmware update changes the major API version, download a newly built app; renaming the file does not change compatibility.

`SHA256SUMS.txt` contains the checksums of both release binaries and `channels.bin`. This is an experimental release, with native-node and SDR interoperability demonstrated but no measured delivery-rate or range guarantee.

## First use

- **Hold OK:** settings; **Name** edits the sender name. **MC hashtag** sets one optional MeshCore hashtag channel. Select Channel and Watch/Scan mode here.
- **Short OK:** wake the screen.
- **Right:** send menu. Choose a numbered test, local discovery, or write a message for MeshCore Public or Meshtastic LongFast.
- **Write message:** type with the visible Space and punctuation keys; Done previews, then OK sends once. Back cancels/returns to editing.
- **Back from the listening screen:** exit.

Logging, sound, automatic backlight, Thorough decoding, and both public-chat decoders default on. MeshCore hop hashes default to 2 bytes and are configurable. The MC hashtag starts empty. Enter `#pikachu-messages` (use the keyboard’s 123 page for `#`) and select Done to save it; erase the name and select Done to disable it. Public decoding remains a separate setting. Existing saved settings take precedence. Decoding takes time; the radio continues detecting while a payload is processed.

`channels.bin` is an optional, hash-indexed snapshot of public community channel names plus `#pikachu-messages`, `#tgmeshtest`, `#eastsidemesh`, `#michmesh`, and `#pikachu-monitor`. It is consulted only for MeshCore group text packets after the saved channel and Public checks. A candidate name is shown only after its channel MAC matches. The file stays on the SD card; replacing the app does not remove it. Replace it with a newer release copy when updating the catalogue. A separate `nodes.idx` file is created automatically as the app hears named MeshCore adverts. It persists across app restarts and needs no manual install.

TX uses fixed US network profiles: MeshCore 910.525 MHz and Meshtastic LongFast 906.875 MHz. It is an experimental internal-radio OOK-sideband transmitter, not a native LoRa modem. It emits mirrored components and harmonics; emission compliance has not been measured. On provisioned US devices, it uses the documented temporary in-memory region exception for its carrier and restores the original region. No persistent region file is changed. It does not provide arbitrary-frequency TX or a general non-US exception. See the main README for methods and limitations.

## Logs and updates

Logs live in `SD Card/apps_data/lora_detect/`. The iPhone Flipper app can open `LoRa Logs.txt` through its File Manager; reopen to refresh. Files may contain node names, messages, and other received traffic—review before sharing.

For updates, download the new `.fap`, exit LoRa Detect, and replace the existing file through qFlipper. This prerelease is distributed through GitHub, not yet through the Apps Catalog.

## Identity files

Version 0.8 generates separate per-device MeshCore and Meshtastic keypairs on
first launch and preserves valid existing MT node IDs. Keys remain stable when
you rename the device. MeshCore Public uses the saved name; Meshtastic announces
it through the local NodeInfo query. The shared public-channel keys do not change.
The MC flood advert is signed without a GPS field. Addressed MC private packets
can be decrypted when a full sender key is in `nodes.idx`. Authenticated private
text gets an automatic flood ACK; an encrypted return path is not yet sent.
The **MC contacts / DM** transmitter browses the same SD index and sends an
encrypted, one-shot flood message to a selected public key. Matching receipts
from plain ACKs or authenticated Path returns show the sent text and contact;
echoes of the Flipper's own ACKs stay out of the traffic view. Advert names and keys are not signature-verified
on the Flipper.
`identity.bin`
contains private keys: keep backups private and never include it in a release.
