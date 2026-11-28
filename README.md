# Keyboard Sounds

A [Geode](https://geode-sdk.org) mod for Geometry Dash that plays **keyboard sounds** as you type or press keys. It has its **own volume**, so it doesn't depend on the game's Music or SFX volume.

## Features

- **Individual mode:** plays a random sound from your own `key1.wav`, `key2.wav`... files (no limit). Optional `space.wav`, `enter.wav` and `backspace.wav`.
- **Keypack mode:** uses one long audio file (`keyboard.wav`) and a `config.json` that sets the segment of each key (Mechvibes-style packs).
- **Play Outside Text Boxes:** also play sounds in menus and levels.
- **Disable In-Game:** mute the sounds while you're inside a level.
- **Volume:** 1 to 100, with a sample sound while you move the slider.

## Installation

1. Download `knowledhd.keyboard-sounds.geode` from the [latest release](../../releases/latest).
2. Put it in the `geode/mods` folder of your game, or install it through Geode.
3. Open the mod's settings in Geode to choose the mode and volume.

## Requirements

- Geometry Dash 2.2091
- Geode v6.0.0 or later
- Windows

## Using your own sounds

All files live together in the mod's `resources` folder.

- **Individual mode:** add `key1.wav`, `key2.wav`, `key3.wav`... in order, without skipping numbers.
- **Keypack mode:** replace `keyboard.wav` (16-bit PCM WAV) and `config.json` with the ones from another pack. The JSON must use the `definitions` and `timing` format (config version 2).

Short sounds (under 150 ms) with good volume are recommended, because the mod's volume control can't raise them above the original file's level.

## Building from source

You need the [Geode SDK and CLI](https://docs.geode-sdk.org/getting-started/) installed.

```
geode build
```

## Credits

- Keypack sounds: [cherrymx_black_abs](https://mechvibes.com/sound-packs/cherrymx-black-abs) by **Cosmo54**, MIT License. Includes sounds from the ¨Minecraft Creamy Keys Mod¨.
