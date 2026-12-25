# Translate VLC

[![Subtitles for the films that came without them](site/og.png)](https://thekindofme.github.io/translate-vlc/)

**[Hear it on the project page](https://thekindofme.github.io/translate-vlc/)**, with subtitles it wrote for five languages.

Open a movie in VLC, choose **Subtitle > Sub Track > AI English**, and read along.
Everything runs on your own computer. Nothing is uploaded.

- Tested with Hindi, Tamil, Japanese, Chinese, Korean and English speech. The models know many more
  languages, among them Telugu, Bengali, Marathi and Malayalam, but those are untested here.
- English subtitles, plus a second track in the language that is spoken.
- Subtitles that came with the movie and run early, late, or at the wrong speed are repaired. VLC
  switches to the repaired copy by itself and tells you. Your files are never changed.
- A movie without subtitles is worked on as soon as you open it, so they are there when you turn
  them on. Results are kept, so the next viewing starts at once.

## Install

Needs Linux on a 64-bit PC, VLC 3 (made and tested with the snap; the apt version should work too), 12 GB of disk, and `ffmpeg g++ make curl`.
A graphics card with 6 GB or more is strongly recommended. It is tested on NVIDIA; AMD and Intel should work too. It also runs
without one, slowly.

```bash
git clone https://github.com/thekindofme/translate-vlc
cd translate-vlc
./install.sh
```

It installs for your user only, without root. `./uninstall.sh` puts everything back.

## Without VLC

```bash
translate-vlc generate movie.mkv          # writes movie.en.ai.srt and movie.hi.ai.srt
translate-vlc sync movie.mkv bad.srt      # writes bad.synced.srt
translate-vlc doctor                      # what is installed, what is missing
```

## Settings

`~/.config/translate-vlc/config`, all optional:

```
pregenerate = auto     # auto: right away for movies without subtitles. always. never: only when you pick the track
quality = best         # light: smaller models, less graphics memory
device = gpu           # cpu: leave the graphics card alone
```

## Good to know

- It makes mistakes. It has been tested on people reading aloud, so expect more errors in real films,
  most of all in songs, shouting and crosstalk. Names are often spelled by ear.
- Picture-based subtitles (Blu-ray, DVD) cannot be repaired, only text ones.
- Streams from the internet are not covered, only files.
- If subtitles do not show up: `translate-vlc doctor`, then `journalctl --user -u translate-vlc`.

## How it works

The add-on inside VLC (`plugin/aisubs.c`) only talks to a socket and shows text, so nothing the
models do can stall or crash playback. The engine (`engine/`) starts with the first movie and exits a
few minutes after the last. It reads the movie's sound ahead of the playhead with ffmpeg, finds the
speech, transcribes it, and translates sentence by sentence, nearest scene first.

`make test` runs the unit tests. `tests/tools/` plays movies in a hidden VLC, distorts subtitles to
check the repair (`synctest.py`), and hammers the engine (`churn.py`).

## Credits and licences

This project's own code is under the [LGPL 2.1 or later](LICENSE), like VLC's plugin interface. The models and libraries
have their own licences, listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

Not made or endorsed by VideoLAN. VLC is a trademark of VideoLAN.
