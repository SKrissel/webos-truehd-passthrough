# TrueHD Passthrough

An app for rooted LG webOS TVs that passes Dolby TrueHD, including Atmos, from the Jellyfin app unchanged over eARC
to a sound system. Out of the box the TV cannot play TrueHD from apps at all: Jellyfin converts it to AAC and Atmos is
lost.

| The app | How does it work? |
|---|---|
| ![The app, switched on](docs/app.png) | ![The explanation in the app](docs/help.png) |

- One switch for TrueHD passthrough; switching on or off takes about a second
- Optional: switches on by itself when the TV starts
- A short notice on the TV when a film starts with TrueHD, and another one when the TV decodes it itself instead
- The length of the last film and whether any sound was lost
- Fixes the audio track order, so Jellyfin plays the track you choose (can be switched off on its own)
- Nothing on the TV is overwritten: the changed files are bind-mounted over the originals, a restart undoes everything
- Explains in the app what it changes and why; the details show every step
- English and German, following the language of the TV

## Requirements

- A rooted LG TV with [Homebrew Channel](https://github.com/webosbrew/webos-homebrew-channel) and root access
- A sound system on eARC that plays Dolby TrueHD and Atmos
- The [Jellyfin app for webOS](https://github.com/jellyfin/jellyfin-webos), or another app that hands TrueHD to the
  player of the TV (untested)

**Built for and tested on a single TV:** an LG G4 (OLED55G48LW) with webOS 11.2.0 and a Sonos Arc. The app changes a
few bytes in LG libraries and only does so if it knows them exactly (checked by SHA-256). On any other model or webOS
version it says "This TV is not supported" and changes nothing. Supporting another TV needs a new recipe, see
[Development](#development). Reports are welcome.

## Installation

1. Download the `.ipk` file from the [latest release](https://github.com/SKrissel/webos-truehd-passthrough/releases/latest).
2. Install it with your usual tool for homebrew apps, for example webOS Dev Manager.
3. Open **TrueHD Passthrough** and switch on **TrueHD passthrough**. Switch on **Switch on with the TV** if it should
   start by itself after a restart.
4. In the Jellyfin app, open the settings for playback and switch on **TrueHD**. Leave **DTS** on as well: Jellyfin
   counts audio tracks only among the formats it thinks the TV can play, so with DTS off a film that also has a DTS
   track may play the wrong one.

Play a film with a TrueHD track. After a few seconds the notice appears, and the sound system should show Dolby Atmos.

## Usage

| Row | Effect |
|---|---|
| TrueHD passthrough | On: the changed files are mounted and the players restarted. A running playback ends. |
| Audio tracks in the right order | See [Audio tracks](#audio-tracks). Takes effect at once while passthrough is on. |
| Switch on with the TV | Adds the app to the autostart of Homebrew Channel. |
| Notice when playing | A toast when a film starts with TrueHD (Atmos), or when it is not passed through. |
| How does it work? | The explanation in place of the details; Back returns. |

Up and Down move between the rows and scroll the details or the explanation, OK switches, Back closes. The pointer of
the Magic Remote works too.

While it is switched off, switch off **TrueHD** in the Jellyfin app, or films with TrueHD stay silent.

### Removing it

Switch off **TrueHD passthrough** and **Switch on with the TV**, then delete the app. A restart of the TV also removes
all mounts. Left behind is the folder `/home/root/truehd` with the plugin and the changed copies; it does nothing on
its own and can be deleted.

## How it works

The player of the TV is built on GStreamer. The app adds a small GStreamer plugin, `truehdmat`, and changes how the
player treats TrueHD:

1. **Packing.** The element `truehdmatpack` packs TrueHD access units into MAT frames (IEC 61937-9), the form in which
   TrueHD travels over HDMI and eARC. The packing is a port of FFmpeg's `spdifenc`.
2. **Decoder path.** The player has no path for TrueHD from apps, but its DTS decoder path can feed raw data to the
   DSP. Three LG libraries accept `audio/x-truehd` on that path, and the DSP is told to expect MAT (codec 22) as a
   raw feed.
3. **Injection.** The plugin takes the MAT frames at the input of LG's audio decoder and feeds them as "ES" buffers
   into LG's audio sink. That is the path the TV uses to pass Dolby Digital Plus to eARC unchanged. The sink sends
   them to the eARC output, the sound system unpacks them.
4. **Registry.** The player only loads plugins listed in its GStreamer registry and never rescans it. The app appends
   one entry for the plugin to a copy of the registry.

| File on the TV | Change |
|---|---|
| `/usr/lib/gstreamer-1.0/libgstlgaudiodec.so` | 5 changes: DTS sink caps and mime map accept TrueHD; codec 22 (MAT), raw feed |
| `/usr/lib/gstreamer-1.0/libgstdecproxy.so` | sink caps accept `audio/x-truehd` |
| `/usr/lib/gstreamer-1.0/libgstfakedec.so` | sink caps accept `audio/x-truehd` |
| `/usr/lib/gstreamer-1.0/libgstplayback.so` | 2 jumps in the track sorting of decodebin3 (option "tracks") |
| `/mnt/lg/flash/data/gst_1_0_registry.arm.bin` | the three caps as above, plus the entry for the plugin |

The app copies the originals to `/home/root/truehd/patched`, changes the copies byte by byte as listed in
[`app/files/recipes`](app/files/recipes), checks every result by SHA-256 and bind-mounts it over the original. No LG
file is part of this repository or the app.

### Safety

- Before switching on, every original is checked by SHA-256. Anything unknown, for example after a webOS update:
  nothing is changed.
- If a mount fails halfway, everything is undone. Switching off checks that the originals are back.
- The plugin only injects while the eARC output passes sound unmixed (ALSA control `Sndout EARC Outputtype`, ct 6/7
  and mo 0). A watchdog stops it for the current film if the audio sink gets stuck.
- Emergency stop: `touch /tmp/truehdmat-stop`. Off for good without the app: `touch /home/root/truehd/inject.disabled`.
- Autostart: if the TV restarts within 90 seconds of an autostart, the next one is skipped until you allow it again in
  the app. This protects against a start that does not survive.

### Audio tracks

decodebin3 in the player moves tracks marked as default to the front, but Jellyfin counts tracks in file order. In a
film with the default track not first, Jellyfin then plays a different track than the one you chose. The option
"Audio tracks in the right order" removes the two jumps that do this, so the player keeps the file order. Side effect:
apps that choose no track start with the first track of the file instead of the default one.

### Logs

- `/home/root/truehd/truehd.log`: what the app did (also shown in the app)
- `/tmp/truehdmat.log`: the plugin, one line per event, stats every 60 s, UTC timestamps
- `/tmp/truehdmat.state`: the current or last playback, read by the app (`problem=decoded` when the TV decodes
  TrueHD itself, `problem=watchdog` when the injection was stopped)
- Settings of the plugin: [`plugin/truehdmat.conf`](plugin/truehdmat.conf)

## Known limits

- **TrueHD is only passed through over eARC.** When the TV mixes the sound itself, for example with the TV speakers,
  it decodes TrueHD on its own and plays it like any other format; after 5 seconds the app shows a notice. Tested
  with the TV speakers and a Bluetooth speaker; the optical output and sound systems without TrueHD have not been
  tried.
- If the watchdog stops the injection, TrueHD is silent for the rest of that playback; the app shows a notice. Start
  the film again.
- DTS from DVD files (VOB, MPEG program streams) may stay silent while the app is on: the patch reuses the caps entry
  LG's decoder uses for that kind of DTS. DTS in MKV is not affected.
- Only tested with TrueHD Atmos at 48 kHz. TrueHD without Atmos and 96 kHz have not been tried yet.
- Dolby Digital Plus 7.1 still reaches the sound system as stereo, and DTS-HD/DTS:X as DTS 5.1. That is how the TV
  handles them, with or without the app.
- Rarely, switching from TrueHD back to a Dolby Digital Plus track during playback leaves it silent. Starting the
  film again helps.
- The TV shows its own message about Dolby Atmos as well.

## Development

```sh
npm install           # ares-package for the .ipk
npm test              # the control script with real bind mounts in a namespace, then the app in headless Chromium
npm run package       # dist/de.skrworks.truehd_<version>_all.ipk
npm run deploy        # package, copy to the TV over telnet, install, switch on again if it was on
```

`npm test` needs `unshare` and busybox; the UI test needs a headless Chromium (Playwright's, or set `CHROME`).
Deploying uses Telnet with root access: write the address of the TV to `.tv-host` or set `TV_HOST`.

Both tests and `tools/make_files.py` need the TV's original files in `tv-files/` (not part of the repository). Copy
them from the TV **while the app is switched off**:

```
/usr/lib/gstreamer-1.0/libgstlgaudiodec.so
/usr/lib/gstreamer-1.0/libgstdecproxy.so
/usr/lib/gstreamer-1.0/libgstfakedec.so
/usr/lib/gstreamer-1.0/libgstplayback.so
/mnt/lg/flash/data/gst_1_0_registry.arm.bin
```

### The plugin

Source in [`plugin/src`](plugin/src): `gsttruehdmat.c` (the element and its settings), `matpack.c` (packing),
`inject.c` (injection into LG's audio sink).

```sh
LG_SRC=/path/to/lg-src plugin/build.sh        # plugin/build/arm/libgsttruehdmat.so, in Docker
SAMPLE=/path/to/truehd.thd plugin/test.sh     # natively on x86 with GStreamer 1.24, in Docker
python3 tools/make_files.py                   # app/files: plugin, settings, registry entry, recipe
```

Building needs LG's open source release for the TV (opensource.lge.com): the sysroot `lib32-recipe-sysroot-gstcore`
(glibc 2.35, glib 2.72) as `sysroot/` and LG's GStreamer 1.24 sources as `gstreamer/`. The tests need a raw TrueHD
Atmos stream at 48 kHz of 5 to 20 seconds, for example `mkvextract film.mkv tracks 1:truehd.thd`.

### Another TV

A recipe in `app/files/recipes` describes one firmware: the SHA-256 of each original, the offsets with old and new
bytes, and the SHA-256 of each result. The app picks the recipe whose originals match. For another model the offsets
have to be found again in its libraries; `tools/make_files.py` and `tools/gstreg.py` (a parser for the binary
GStreamer registry) help with the rest.

- `app/init/truehd-ctl.sh`: switching on and off, autostart, options, status (runs as root through Homebrew Channel)
- `app/js/main.js`, `tv.js`, `i18n.js`: the app, the calls to the script, the texts

## License

The app is under the [MIT license](LICENSE). The plugin in [`plugin/`](plugin) is under the
[LGPL 2.1 or later](plugin/COPYING), as its packing is based on FFmpeg.

Not affiliated with LG, Dolby, Jellyfin or Sonos. Dolby, Dolby Atmos and Dolby TrueHD are trademarks of Dolby
Laboratories.
