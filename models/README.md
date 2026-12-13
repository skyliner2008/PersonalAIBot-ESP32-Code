# ESP-SR models (`srmodels.bin`)

Flashed into the `model` partition (`partitions_sr.csv`) by `tools/pio_sr_model.py` on every USB upload.
Read on the board by `audio/WakeWord.cpp` (`esp_srmodel_init("model")`). The board listens for one word at a
time, chosen in the settings (`set wakeword <key>`, default "Hi ESP") and swapped without a reboot (T145).
The list of words and their keys is `src/audio/WakeWordCatalog.h`; the host test `wake_word_pack_has_catalog`
checks that every word there is in this pack. See wiki 14.

All are WakeNet9 models from [esp-sr `model/wakenet_model`](https://github.com/espressif/esp-sr/tree/master/model/wakenet_model)
(master, 2026-10-31), ~285 KB each and the same ~24 KB of internal RAM on the board. "TTS" = trained on synthetic speech.

| Model | Wake word | Key | Trained on |
|---|---|---|---|
| `wn9_hiesp` | "Hi ESP" (**default**) | `hiesp` | recorded people; byte-identical to the pack in esp-sr 2.5.3 |
| `wn9_jarvis_tts` | "Jarvis" | `jarvis` | TTS (missed real Thai voices at 0.63, T064) |
| `wn9_alexa` | "Alexa" | `alexa` | recorded people |
| `wn9_himfive` | "Hi M Five" | `himfive` | recorded people |
| `wn9l_heygigi` | "Hey Gigi" | `heygigi` | TTS |
| `wn9_computer_tts` | "Computer" | `computer` | TTS |
| `wn9_sophia_tts` | "Sophia" | `sophia` | TTS |
| `wn9_mycroft_tts` | "Mycroft" | `mycroft` | TTS |
| `wn9_heywillow_tts` | "Hey Willow" | `heywillow` | TTS |

WakeNet10 models (`wn10_*`) are 0.8-1.6 MB each and were left out.

`srmodels.bin` (2.6 MB, partition `model` 3.25 MB) is committed (an exception to the `*.bin` rule in
`.gitignore`), so a fresh clone builds and flashes every word. A board updated over the air keeps the pack it was
flashed with: the menus offer only the words found in its partition. Without it the build would flash the framework's pack ("Hi ESP" only, 3.2 MB).

Rebuild (model dirs = the folders from the esp-sr repo):

```
python tools/pack_sr_models.py pack models/srmodels.bin <dir>/wn9_hiesp <dir>/wn9_jarvis_tts <dir>/wn9_alexa     <dir>/wn9_himfive <dir>/wn9l_heygigi <dir>/wn9_computer_tts <dir>/wn9_sophia_tts <dir>/wn9_mycroft_tts     <dir>/wn9_heywillow_tts
python tools/pack_sr_models.py list models/srmodels.bin
```

The models are Espressif's, redistributed under the ESPRESSIF MIT License (free for use on Espressif chips;
the notice travels with them): [`LICENSE-esp-sr.txt`](LICENSE-esp-sr.txt). Delete
`models/srmodels.bin` to fall back to the framework's pack ("Hi ESP" + VADNet + MultiNet, 3.2 MB).
