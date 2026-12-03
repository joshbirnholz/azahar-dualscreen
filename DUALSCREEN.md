# Azahar for Dualscreen

This is [Azahar](https://github.com/azahar-emu/azahar), the 3DS emulator, with
a few additions for [Dualscreen](https://github.com/joshbirnholz/dual-screen),
which plays 3DS games with Azahar's libretro core. libretro has no way to scan
an amiibo, answer a game's own keyboard or feed the 3DS cameras, so this fork
adds a small C API for them: `src/citra_libretro/dualscreen/dualscreen_azahar.h`.

- **amiibo**: Dualscreen holds an amiibo dump to the console, and the game
  writes its save data back into that file as it would a real figure.
- **The game's keyboard**: the game's own software keyboard (naming a save,
  say) asks Dualscreen, which shows its keyboard, instead of being answered at
  once with the console's user name.
- **The cameras**: the 3DS's cameras see the picture Dualscreen hands over,
  such as a phone's camera, instead of black.

Without Dualscreen asking for any of it, this core is stock Azahar.

The `dualscreen` branch holds these changes on top of upstream's `master`.
`.github/workflows/dualscreen.yml` builds the libretro core for Linux and
Windows on every push to it and publishes them as the rolling
[nightly](../../releases/tag/nightly) release, which Dualscreen downloads and
updates from when Settings > System > 3DS Emulator is set to Azahar for
Dualscreen.
