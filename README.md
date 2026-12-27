# Floral — Procedural Non-Overlapping Floral Watchface for Pebble

A native C Pebble watchface reproducing Lingdong Huang's MIT Media Lab project,
**"Filling Arbitrary Shapes with Non-Overlapping Procedural Floral Patterns"**
(<https://www.media.mit.edu/projects/non-overlapping-floral-patterns/overview/>),
running the full procedural generation pipeline on-device, with a **Clay (`@rebble/clay`)** settings page.

## Clay Settings Page

Open the watchface settings in the Pebble/Rebble phone app (or `pebble emu-app-config` in emulator) to configure:

- **Botanical Style** (`Preset`):
  - **Coral Blossom** — Side-profile coral blossoms, smooth veined mint leaves, twin buds.
  - **Golden Daisy** — 360° golden daisies, serrated sage leaves, 3-petal calyx buds.
  - **Pink Peony** — Layered rosette peonies, 3-lobed mint leaves, sepal-hugged buds.
- **Display Mode** (`DisplayMode`):
  - **Floral Digits** — Pure black background with the 4 time numerals filled by non-overlapping flowers, leaves, and filigree vines.
  - **Full Pattern + Medallion** — Full-screen floral tapestry framing a centered clock medallion.
- **Interaction** (`TapToSwitch`):
  - Toggle **Wrist Tap to Switch Style** on or off. When off, accelerometer tap listening is unsubscribed to save battery.

Settings persist on-watch via Pebble Storage (`persist_read_data` / `persist_write_data`).

## Supported Platforms

- **gabbro** — Pebble Round 2 (260×260 circular 64-color)
- **emery** — Pebble Time 2 (200×228 64-color)
- **flint** — Pebble 2 Duo (144×168 B&W woodcut)
- **basalt** — Pebble Time (144×168 64-color)
- **chalk** — Pebble Time Round (180×180 circular 64-color)
- **diorite** — Pebble 2 (144×168 B&W woodcut)

## Building & Running

```sh
pebble build                          # build .pbw + @rebble/clay bundle for all platforms
pebble install --emulator gabbro      # Pebble Round 2 (260x260 round color)
pebble emu-app-config --emulator gabbro   # open Clay settings page in browser
pebble emu-tap --emulator gabbro      # test wrist-tap preset switching
pebble install --emulator basalt      # Pebble Time (144x168 color)
pebble install --emulator emery       # Pebble Time 2 (200x228 color)
```
