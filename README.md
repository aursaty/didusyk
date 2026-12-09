# DidUsyk

A slow, wise grandpa in an e-paper box: reads you books, brews tea by the
schedule, plays kalaha and keeps the time.

E-reader firmware for the **ZECTRIX NOTE4** e-paper devkit (ESP32-S3 N16R8,
4.2" 400x300 SSD2683 panel, three buttons).

## Features

- **Home screen**: tiles for the apps (Reader, Tea timer, Kalaha, Cards; 3 x 2 grid),
  with a Settings entry underneath (Wi-Fi, Device info, Power off). UP/DOWN walk through
  them, OK opens. Reader holds Continue reading, Library, Speed reading and
  Upload books.
- **Page reading**: word-wrapped, justified pages, fast partial page turns
  with a periodic full refresh, small/large font, three line spacings,
  jump to 25/50/75 %, position saved per book.
- **Speed reading (running words / RSVP)**: words flash at a fixed focus
  point with the recognition letter underlined, 60-900 wpm, 1-3 words per
  flash, longer pauses at punctuation and paragraphs. Shares the reading
  position with page mode; switch either way at any time.
- **Wi-Fi settings**: scan, pick a network, type the password on a 3-button
  on-screen keyboard. Credentials are stored in NVS and joined at boot.
- **Upload books**: open `http://<device-ip>/` in a browser on the same
  network. `.txt` is stored as is; `.epub` and `.fb2` are converted to text in
  the browser (needs internet there for JSZip).
- **Tea timer**: a gongfu brewing timer for [TeaDB](https://teadb.s1ngle.xyz)
  teas (port of the TeaDB Cardputer timer). Pair the device with a code shown
  on screen (web: Settings -> API keys -> Pair a device), pick a collection,
  then browse teas (search by name, filter by type and rating) or enter a
  tea's number (`#12` on the web). Search matches title, English name, vendor
  and origin; the keyboard has Latin and Ukrainian layouts. The timer follows the web schedule exactly, rings a bell chime on the
  speaker when a steep ends, ticks the last five seconds, and can rate the tea
  afterwards. Tea types show black-and-white versions of the web icons. A
  session runs offline once the tea has loaded.
- **Cards**: reviews your [BlaBlaCards](https://cards.heritage.red) words,
  offline. Pair once with the code shown on screen (web: Settings -> Pair a
  device). Opening the app uploads waiting answers and saves today's cards to
  flash; without Wi-Fi it uses the saved copy. The front shows the word; OK
  flips to the definition (large) with the translation under it, or the
  translation alone when there is no definition. On the back OK = knew it,
  UP = forgot (the card comes back later), hold UP leaves. Answers are written
  to flash at once and are refused while the clock is unset (connect to Wi-Fi
  once).
- **Kalaha** (Kalah, classic rules) against the device (easy or hard) or a
  second player. Sow counter-clockwise; the last stone in your store gives
  another turn; the last stone in an empty pit of yours captures the opposite
  pit. 6 pits with 4 stones by default, 3-8 pits and 1-8 stones in settings.
  Stones are drawn as dots; numbers are off unless turned on in the menu.
- Auto power-off after 20 minutes idle (never during a running or paused
  steep); hold DOWN 1.5 s to power off anywhere. The power-off screen shows a
  thermos, a stack of books with a cup, and a gongfu tea set.
- **Clock** in every header and in the page-reading status line (Kyiv time).
  Set from NTP when Wi-Fi is up and kept by the board's PCF8563 RTC while the
  device is off; idle screens update it each minute with a partial refresh.

## Buttons

Everywhere: **hold UP = back**, **hold DOWN (1.5 s) = power off**, and DOWN
turns the device on again (it is the hardware power key).

| Where | UP | DOWN | OK | hold OK |
|---|---|---|---|---|
| Menus | previous | next | select | context action (delete book in the library) |
| Page reading | previous page | next page | book menu | full refresh |
| Speed reading (paused) | -10 words | +10 words | play | menu |
| Speed reading (playing) | faster | slower | pause | menu |
| Home | previous tile | next tile | open | |
| Keyboard | previous key | next key | type key | next row |
| Kalaha | pit to the left | pit to the right | sow | menu (new game, numbers, settings) |
| Tea timer | previous steep | next steep | start / pause / next | restart, do the last one, end |
| Tea by number | digit +1 | digit -1 | next digit / find | find |
| Rating | +0.5 | -0.5 | save | |
| Cards (front) | | | flip | |
| Cards (back) | forgot | | knew it | |

## Build and flash

ESP-IDF 5.4+ (built with 5.5.6):

```
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```

If the port does not appear: hold BOOT (front OK button), press RESET, release BOOT.
Back up the factory flash first if you want to restore the stock firmware:
`python -m esptool --chip esp32s3 read_flash 0 0x1000000 note4_backup.bin`.

## Layout

| Path | Purpose |
|---|---|
| `components/zectrix_epd` | SSD2683 driver from the Zectrix reference firmware (MIT) |
| `main/board.*` | power latch, buttons (click/long/power hold), battery ADC, shared I2C bus |
| `main/wallclock.*` | clock: PCF8563 RTC + SNTP |
| `main/display.*`, `main/canvas.*` | framebuffer, dirty-rect partial refresh |
| `main/ui.*`, `main/text_input.*` | header, menus, dialogs, keyboard |
| `main/reader_app.cc` | pagination and page reading |
| `main/rsvp_app.cc` | speed reading |
| `main/wifi_*` | Wi-Fi manager and settings app |
| `main/upload_app.cc` | web upload server |
| `main/tea/` | tea timer: `timing.h` (steep schedule, copied from TeaDB), `tea_api.*` (TeaDB HTTPS client), `sound.*` (ES8311 synth), `tea_app.cc` (screens) |
| `main/cards/` | Cards app: `cards_api.*` (BlaBlaCards HTTPS client), `cards_store.*` (saved session and pending answers in flash), `cards_app.cc` (screens) |
| `main/kalaha/` | Kalaha rules and device opponent (`kalaha.*`) and screen (`kalaha_app.cc`) |
| `main/art.h`, `tools/generate_art.py` | generated tea icons, app tiles and power-off art and their generator |
| `main/library.*`, `main/text_source.*` | SPIFFS book store, UTF-8 to glyph mapping |
| `main/fonts.h`, `tools/generate_fonts.py` | generated bitmap fonts and their generator |

## Limits

- Fonts: PT Sans rasterized at 16/22/36 px covering ASCII plus the
  Windows-1251 set (Ukrainian, Russian, guillemets, dashes, ellipsis, No.).
  Text is converted from UTF-8 to that one-byte set when read. Accented
  Latin letters lose accents; other scripts show as `?`.
  Regenerate with `python tools/generate_fonts.py` (needs Pillow, fontTools).
- Books are stored as UTF-8 text on a ~12.9 MB SPIFFS partition (first boot
  formats it, which takes a while).
- Wi-Fi password and the TeaDB device key are stored unencrypted in NVS. The
  key can be revoked on the web.
- Tea names in Chinese show `?` (fonts cover Latin and Cyrillic only).
- Regenerate the art with `python tools/generate_art.py` (needs Pillow and
  resvg-py). `tools/art/tea_icons.json` is an export of the TeaDB web icons;
  the script's docstring shows how to refresh it.

## Licenses

`components/zectrix_epd` is MIT (Zectrix Lab), see `licenses/ZECTRIX_EPD_LICENSE.txt`.
Tea-type icons in `main/art.h` are adapted from TeaDB.
`main/fonts.h` is rasterized from PT Sans (ParaType), SIL OFL 1.1, see
`licenses/PT_SANS_OFL.txt`.
