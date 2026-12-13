# Repository split

Two public Flipper apps use the same receive and decode code:

| App | Repository | App ID | Role |
| --- | --- | --- | --- |
| LoRa Detect | [Flipper-LoRa-Detect-RX](https://github.com/PaulTimmins/Flipper-LoRa-Detect-RX) | `lora_detect_rx` | Receive-only catalog candidate |
| LoRa Mesh TX | [Flipper-LoRa-Detect](https://github.com/PaulTimmins/Flipper-LoRa-Detect) | `lora_detect` | Experimental transmitter and receiver |

The RX repository is the source of truth for detection, decoding, profiles, crypto, SD indexes, logging, the chat keyboard, and the packet listening screen. This repository pins it as the `rx/` Git submodule. The `app/` links point to files in that submodule. The TX-only waveform, packet builders, radio send path, composer, and TX menu stay in this repository. `tx_runtime.inc`, `tx_ui.inc`, and `tx_input.inc` are included into the TX app's translation unit because they need its radio state and menu model. Both apps include the shared `listen_ui.inc` and supply their own footer and status hook. The RX app has its own entry point and receive-only menu.

Clone this repository with `git clone --recurse-submodules`. After an RX change is merged and tested, update `rx/` to its new commit, then build both apps and run each repository's host checks. CI uses recursive submodule checkout. Keep TX-specific code out of the RX repository, including inactive compile-time branches. The RX repository must remain independently buildable and reviewable.

Existing TX app settings and logs stay under `/ext/apps_data/lora_detect/`. The RX app keeps its own files under `/ext/apps_data/lora_detect_rx/`.
