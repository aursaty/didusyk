# NOTE4 Tea Timer — Design

Date: 2026-12-05

## Intent

Add a gongfu brewing timer for TeaDB to the NOTE4 reader firmware (`C:\dev\esp32\reader`), so the e-ink devkit can run a tea session at the table. It does what the Cardputer timer (`C:\dev\python\teadb\cardputer`) already does: pick a tea from TeaDB, steep through the session with chimes, and rate the tea at the end. Two things change for the e-ink screen and 3 buttons:

- The TeaDB tea-type icons are shown in black and white, in a style close to the web app's.
- One button scheme covers the whole firmware: hold UP = back, hold DOWN = power off/on.

Sounds and the screen flow come from the Cardputer. The power-off screen is also redrawn as an illustration (see Power-off screen below).

## Goals

- A new **Tea timer** item in the main menu. It shares the firmware's Wi-Fi, settings, UI widgets, fonts and display code.
- Timing identical to the web and the Cardputer (`calculateSchedule` semantics, the "do the last one" switch).
- Chimes on the board's ES8311 speaker, reusing the Cardputer synth and its note tables.
- Pairing by device code. No password or API-key typing.
- B/W tea-type icons derived from `frontend/src/utils/teaIcons.ts`.
- A new firmware-wide button scheme (below), applied to every existing app.
- A new power-off illustration: a book, a thermos and a Chinese gongfu tea set.

## Non-goals

- The Cardputer easter egg game.
- Editing teas beyond the rating, offline rating queue, session history.
- Photos on the device.
- Changing the partition table. That would wipe uploaded books.
- Chinese glyphs in fonts. Tea names in Chinese show `?`, the existing reader limit.

## Anti-goals

- Timing that disagrees with the web timer for the same tea.
- A countdown that drifts or a chime that fires late (e.g. waiting for an e-ink refresh or an HTTP call).
- The device auto-powering off in the middle of a steep.
- An accidental power-off from a brief DOWN hold.
- Breaking existing reader features while remapping buttons.

## Approaches considered

1. **Tea app inside the reader firmware** (chosen). It reuses Wi-Fi, NVS, UI, fonts and partial refresh, and fits the existing 3 MB factory app slot.
2. A separate firmware image. Rejected: switching apps needs OTA slots or reflashing, and changing partitions wipes the books.
3. Porting the Cardputer Arduino code wholesale. Rejected: the reader is plain ESP-IDF, and only the platform-free parts port cleanly (`timing.h`, synth math, note tables, screen logic).

## Firmware-wide buttons (user decision)

| Gesture | Meaning |
|---|---|
| click UP / DOWN | move / previous-next (unchanged) |
| click OK | select / act (unchanged) |
| **hold UP** (0.7 s) | **back**, everywhere: menus, dialogs, reader (close book), speed reading (menu/close), keyboard (cancel), all tea screens |
| **hold DOWN** (1.5 s) | **power off**, everywhere, including the keyboard. Replaces the 3 s hold. 1.5 s rather than 0.7 s guards against slips |
| **DOWN** while off | **power on**: wakes from deep sleep on USB (ext0 on GPIO18, replacing OK/GPIO0) |
| hold OK | context action where one exists: delete book in the library (was hold UP), full refresh in the reader (was hold UP), next row in the keyboard |

Moves required in existing apps:
- Reader: hold DOWN (switch to speed reading) becomes an item in the book menu. Hold UP (full refresh) moves to hold OK.
- Speed reading: back moves from hold OK to hold UP. Its current hold UP/DOWN uses move into its menu.
- Library: delete moves from hold UP to hold OK (`ui::Menu` `context_index`).
- Keyboard (user decision: keep the current 40-key grid): click UP/DOWN = previous/next key, click OK = type, **hold OK = jump to the next row** (wraps through the control row), hold UP = cancel. The `OK`/`esc` keys stay. Footer: `UP/DN key  OK type  hold OK row  hold UP back`.
- Footers, the Device info text and the README button table are updated to match.

**On battery**, power-on goes through the hardware latch (`BOARD_VBAT_LATCH`, GPIO17). The builder must check which physical button can power the board up from the latched-off state. If DOWN can't do it in hardware, keep whatever button can, and say so in the power-off screen text and the README. Don't fake it.

`kPowerHold` becomes 1.5 s. A DOWN hold sends `kLongPress` at 0.7 s and `kPowerHold` at 1.5 s. DOWN's `kLongPress` gets no meaning anywhere, so nothing fires before the power-off.

## Tea timer app

### Code layout (builder may adjust)

- `main/tea/timing.h`: copied verbatim from `teadb/cardputer/src/timing.h`. Keep the header comment saying it must match backend/frontend. Copy `test/test_timing.cpp` next to it as a host test (`g++ -std=c++17`).
- `main/tea/tea_api.{h,cc}`: TeaDB client on `esp_http_client` + `esp_crt_bundle_attach` (the IDF bundle works in IDF; the Arduino crash doesn't apply). Host `https://teadb.s1ngle.xyz`, auth header `X-API-Key`. JSON via cJSON (IDF component `json`). Same API surface as `cardputer/src/api.h`: `listDatabases`, `startPairing`, `pollPairing`, `loadTeas` (whole collection; PSRAM makes the RAM cap irrelevant), `teaByNumber`, `listTeaTypes`, `rateTea`. A 401 clears the stored key and sends the user to pairing. Timeouts about 5 s.
- `main/tea/sound.{h,cc}`: port of `cardputer/src/sound.cpp` (see Sound).
- `main/tea/tea_app.cc`: screens. Entry point `void RunTeaApp();` declared in `apps.h`.
- `main/tea/icons.h`: generated, never hand-edited.
- `tools/generate_icons.py` + `tools/art/*.svg`: generator for the icons and the power-off art.
- Settings in NVS through the existing `settings::` helpers, keys prefixed `tea_`: `tea_api_key`, `tea_db_id`, `tea_db_name`, `tea_volume`. Wi-Fi comes from the existing `WifiManager`, with no separate credentials.

### Screens

Taken from the Cardputer flow, adapted to 3 buttons. Every screen uses `ui::DrawHeader` with the title, Wi-Fi and battery.

1. **Entry.** No Wi-Fi: offer the existing Wi-Fi settings app. No API key: go to Pair. No collection: go to Collection. Play `Sfx::Startup` when the app opens.
2. **Tea home** (menu): Browse teas · Tea by number · Settings. The header subtitle shows the active collection.
3. **Settings** (menu): Pair device · Collection · Volume (0–100 in steps of 10, plays the Done chime when changed) · Test sounds.
4. **Pair**: `POST /device-pairings`. Show the code large (`K7Q-4M2`, huge font) and "Enter at teadb.s1ngle.xyz → Settings". Poll every 3 s until approved (save the key) or expired (offer retry). Hold UP cancels.
5. **Collection**: list from `GET /databases`. If there's only one, pick it automatically.
6. **Browse**: loads the whole collection once, cached in RAM for 10 minutes. Each row has a small type icon, `#number`, the title (and vendor/year as the menu value). The first row is **Filter: <type> · ≥<rating>**. OK on it opens a filter menu: type from `GET /tea-types` plus "any", minimum rating 0–5, Reload. Filtering is local. No free-text search (no keyboard needed); finding a tea by name on the web and entering its number covers that.
7. **By number**: digit picker. Shows `#  0 1 2`. Digit by digit: UP/DOWN change the current digit, OK moves to the next digit, OK on the last confirms (leading zeros ignored). Start the picker at the highest tea number in the cached collection, if one is cached, so the digit count is right. Clicks only; hold UP = back. Then `GET .../teas/by-number/{n}`. On 404: "No tea #n".
8. **Ready**: large type icon (left), title, type label (+ GABA mark), water °C, leaf g, steep 1 time, planned steeps. OK = start.
9. **Timer**: title, `Steep 3 / 8` (or `Steep 10 · extra`), large MM:SS countdown, progress bar, this steep's seconds and °C, LAST marker, status line (Ready / Steeping / Paused / Pour now / Session done).
   - click OK: start / pause / resume; after a steep ends, go to the next steep (OK does it at once; otherwise it happens by itself 10 s after the chime, left ready to start).
   - click UP / DOWN: next / previous steep.
   - hold OK: a small menu with Restart steep · Do the last one (only if `overrides.last`) · End session.
   - hold UP: back = End session → Rate.
   - Sounds exactly as on the Cardputer: Tick/Tock for the last 5 s, Done chime (or SessionDone after the last one), Next/Prev blips on step change.
10. **Rate**: stars 0–5 in half steps. UP/DOWN ±0.5, OK saves via `PUT /teas/{id}`, hold UP skips. 403 → "Viewers can't rate". On a network error, retry once, then show the error with Retry / Skip. Then back to Tea home.

### Timer on e-ink

- Use the Cardputer `Session` logic: `endMs` from `esp_timer_get_time()/1000`, display rounded up. The chime is triggered by the loop's tick check, never by a display refresh.
- The loop waits on `Board::WaitButton` with a timeout until the next whole-second boundary (≤ 1 s), so button presses respond immediately.
- Each second, redraw only the countdown and progress bar region with a fast partial refresh. Do a full refresh when a steep ends (status "Pour now") and when entering the screen, to clear ghosting. If a partial refresh takes long enough to delay the next second, skip a frame rather than drift; time is always derived from `endMs`.
- Countdown digits: generate one extra large digits-only font (about 96 px, `0-9:`) with `tools/generate_fonts.py`, keeping PT Sans.
- No HTTP while the timer screen is open. A session runs offline once the tea has loaded.
- The 20-minute idle auto power-off must not fire while a session is Running or Paused in the timer screen. The timer screen's own loop doesn't use `ui::WaitButton`'s idle timeout. It may power off after 20 min idle in Ready/Done states, same as elsewhere.

### Sound

- The NOTE4 has an **ES8311** codec + speaker amp. The stock firmware (xiaozhi-based) uses `Es8311AudioCodec` over I2S + I2C.
- **Pin map is not known yet.** The builder must find the I2C SDA/SCL, I2S MCLK/BCLK/WS/DOUT and the amp-enable GPIO (Zectrix NOTE4 wiki/dev guide, Zectrix reference firmware, or the xiaozhi board config). The factory flash backup at `C:\dev\esp32\note4_factory_backup.bin` can be checked if nothing else works. Pins must not clash with the EPD pins or the buttons/latch in `board.h`.
- Driver: the `espressif/esp_codec_dev` managed component, output only, 16 kHz or 12 kHz mono 16-bit (12 kHz matches the synth). Enable the amp only while sound is playing, to save battery.
- Port the synth: keep `render()`, the timbres, all note tables and the `Sfx` enum (drop the egg-game entries). Replace M5 Speaker's channel mixer with a small mixer task: up to 4 melody voices + 1 one-shot channel, summed with clipping into an I2S write loop. On underrun write silence. The `play(Sfx)` API stays non-blocking from any task.
- Volume from `tea_volume` via `esp_codec_dev_set_out_vol`.
- If the codec fails to initialise, the app runs silently and logs it. The timer must still work.

### Icons

- Source: the 12 family icons in `teadb/frontend/src/utils/teaIcons.ts` (white, green, yellow, oolong, red, black, sheng, shu, puerh, dark, herbal, other) and `GabaIcon.vue`. The type → icon mapping copies `teaIconId()` / `family()` from `frontend/src/utils/tea.ts` into C++.
- Style (user decision: "similar to what's in the web app"): keep the folk two-layer look. The **front shape is solid black**. The **offset shadow** (the darker copy nudged down-right) becomes a **50 % ordered dither**. Details on the front (veins etc.) become white. Shapes stay recognisable at small size.
- Sizes (user: "icons could be bigger on the tea card"): 40 px (browse rows), 128 px (Ready tea card), 64 px (timer). Rendered 1-bit at exact size, never scaled at runtime.
- `tools/generate_icons.py`: extracts the SVG strings from `teaIcons.ts` (or a checked-in copy, so the build doesn't depend on the teadb repo), rasterises with `resvg`/`cairosvg` + Pillow, applies the style rule, and writes packed 1-bit bitmaps into `main/icons.h`. Same pattern as `generate_fonts.py`. Add a `--preview` mode that writes a PNG sheet for review.
- Needs a `Canvas::Bitmap(x, y, w, h, data, invert)` blit if `canvas` doesn't already have one.

### Power-off screen

- Replace the text-only screen in `ui::PowerOff()` with an illustration that stays on the panel while the device is off. Scene: a **book**, a **thermos** and a **Chinese gongfu tea set** (gaiwan, fairness pitcher, two or three small cups, on a tea tray). Same folk style as the icons: solid black shapes, dithered shadows, white detail lines.
- Drawn as an SVG at 400×~220 in `tools/art/poweroff.svg`. It goes through the same generator into `icons.h` (about 11 KB packed). Below it, one line of small text with the wake hint (e.g. "Hold DOWN to wake", corrected to whatever button actually powers the board on).
- Full refresh, then the panel sleeps as today.

## Integration

- `app_main.cc` main menu: add **Tea timer** (value = active collection or "not paired") between Speed reading and Upload books.
- `apps.h`: `void RunTeaApp();`.
- `main/CMakeLists.txt`: new sources, `REQUIRES esp_http_client esp-tls json esp_driver_i2s esp_driver_i2c` (as needed). `idf_component.yml` in `main/` for `espressif/esp_codec_dev`. Enable `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE` (default full bundle) in `sdkconfig.defaults`.
- README: add the Tea timer section, the new button table, and sound/pairing notes.
- Version bump to 1.1.0.

## Left to the builder

- Exact layouts and spacing within 400×300, as long as the countdown dominates the timer screen.
- The art itself (drawing the SVGs) and the dither pattern details.
- Mixer internals and the sample rate.
- Splitting `tea_app.cc` if it grows large.
