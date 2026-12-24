# Moonbow

An electric guitar with an electronic bow, for Ableton Move. It is an instrument module for [Schwung](https://github.com/charlesvestal/schwung).

It models a steel string, the hands playing it, a pickup, an amp and a speaker. There are no samples. It plays one note at a time. It was inspired by the EBow.

## Install

In Schwung Manager (`http://move.local:7700`), open the modules page, expand Install Custom Module, and either paste this repository's URL or upload `moonbow-module.tar.gz` from the [latest release](../../releases/latest).

If you are updating, restart the Move afterwards so that it loads the new version.

## Playing

- Hold a pad. The bow brings the note in and holds it for as long as you do.
- While holding, tap another pad up to four semitones away for a hammer-on. Lift it for a pull-off.
- Tap a pad further away and the note slides there over the frets.
- Pad pressure moves the bow: louder, brighter, and a higher harmonic comes forward.
- Pitch bend covers two semitones each way. The mod wheel adds vibrato.

## Controls

Knobs:

1. Voice: 0% flute, 35% clarinet, 65% guitar, 100% violin, and everything between
2. Swell: how slowly the bow brings the note in
3. Harmonics: 50% blooms into the octave, 100% into the fifth above it
4. Pick: 0% is bow only; higher adds a picked attack
5. Vibrato Rate: 1 to 9 Hz
6. Vibrato: depth
7. Release: how long the note fades after you let go
8. Slide: time per fret

In the menu: Tone, Grab (bow strength; at 0% notes die away naturally) and Hold (While Held, or Until Next Note).

For a plain picked guitar, set Pick to 100%, and Grab and Harmonics to 0%.

Every control has a plain name and a readable value for Schwung's screen reader.

## Check it on your Move

This loads the instrument in its own process, plays one note and reports the tuning and processor load:

```
ssh root@move.local python3 /data/UserData/schwung/modules/sound_generators/moonbow/check.py
```

## Build

```
CC=aarch64-linux-gnu-gcc sh scripts/build.sh
```

Pushing a tag such as `v0.4.0` builds, tests and publishes a release.

## Credits

String decay and stiffness were measured from the [FreePats FSBS electric guitar](https://github.com/freepats/electric-guitar-FSBS-direct) recordings (CC0). No recordings are included.

EBow is a trademark of its owner, Gregory Heet (Heet Sound Products). This project is not affiliated with or endorsed by Heet Sound Products or Ableton.

## License

MIT
