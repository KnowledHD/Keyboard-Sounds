# Keyboard Sounds

A simple mod that adds **keyboard sounds** to every key press. It works inside text boxes and, if you enable it, outside of them too: in menus and levels.

It has its **own volume**, so it doesn't depend on the game's Music or SFX volume.

It also comes with two modes:

## Individual

Uses separate sound files. Each key press plays a random one.

Remember to name your files like this:

- `key1.wav`, `key2.wav`, `key3.wav`... There's no limit, add as many as you want, but keep them in order and don't skip numbers.
- `space.wav`, `enter.wav` and `backspace.wav` are optional. If they're missing, those keys use one of the normal sounds.

## Keypack

Uses a full keyboard pack: one long audio file and a JSON that says which part of it belongs to each key, like Mechvibes-style packs.

- `keyboard.wav`: the audio, in **16-bit PCM WAV** format.
- `config.json`: the file with the timing of each key.

Each key plays its own part of the audio. If a key has several, one is picked at random. Keys that aren't in the JSON don't make any sound, lol.

The JSON must use the `definitions` and `timing` format, like the pack included with the mod (config version 2).

## Settings

- **Enabled:** turns the mod's sounds on or off.
- **Mode:** choose between Individual and Keypack. You can only use one at a time.
- **Play Outside Text Boxes:** if enabled, keys also make sound in menus and levels. Disabled by default.
- **Volume:** from 1 to 100. Moving the slider plays a sample key sound at that volume.

## Using your own sounds

All files live together in the mod's `resources` folder, inside `geode/resources/` in your game install, in the folder named after the mod ID.

- For **Individual** mode, add your own `key1.wav`, `key2.wav`, `key3.wav`...
- For **Keypack** mode, replace `keyboard.wav` and `config.json` with the ones from another pack.

You can find a wide variety of packs at: https://mechvibes.com/sound-packs

If you use custom sounds, short ones (under 150 ms) with good volume are recommended, because the mod's volume control can't raise them above the original file's level.

## Notes

- If you change files in the folder, restart the game so they get loaded.
- Made with Geode.


## Credits

- Keypack sounds: [cherrymx_black_abs](https://mechvibes.com/sound-packs/cherrymx-black-abs) by **Cosmo54**, MIT License. “Includes sounds from the Minecraft Creamy Keys Mod”.