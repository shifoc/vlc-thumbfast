# vlc-thumbfast

Hover VLC's seekbar and see the video at that point. Inspired by
[thumbfast](https://github.com/po5/thumbfast) for mpv. For 64-bit VLC 3 on Windows.

![A thumbnail of 2:30 above the seekbar while the video plays at 0:05](docs/screenshot.png)

- Works windowed and in fullscreen.
- Thumbnails are made on demand. Nothing is generated ahead or written to disk.
- The nearest keyframe shows first, then the exact frame once the pointer rests.
- Playback is never touched: decoding happens in a separate, lower-priority process.

## Install

1. Download the zip from the [latest release](https://github.com/shifoc/vlc-thumbfast/releases/latest)
   and extract all of it. Or [build it yourself](#building).
2. Close VLC.
3. Run `Install.cmd`. Windows may warn you because the files are not signed.
4. Open VLC and hover the seekbar.

No administrator rights needed. The installer:

- copies the files to `%LOCALAPPDATA%\vlc-thumbfast`,
- adds that `plugin` folder to your user's `VLC_PLUGIN_PATH`,
- adds `thumbfast` to `extraintf` in `%APPDATA%\vlc\vlcrc`, keeping what is there. The
  previous file is saved as `vlcrc.before-thumbfast`.

`Uninstall.cmd`, in the same folder, undoes all three. If you reset VLC's preferences, run `Install.cmd` again.

## Limits

- Local files only. Network shares may work but are untested. No streams, discs or audio.
- VLC's normal interface only, not custom skins.
- VLC 3 only. VLC 4 has a different plugin interface.
- The files are not code-signed.

## How it works

| File | Role |
| --- | --- |
| `src/plugin.c` | Loaded by VLC. Starts the helper and tells it which file is playing. |
| `src/helper.c` | Finds the seekbar, follows the mouse, shows the thumbnail. |
| `src/decode.c` | Seeks and decodes with FFmpeg. Uses the GPU above 1200 lines. |

The seekbar's exact position comes from VLC itself through MSAA, the interface screen
readers use, so toolbar layout and display scaling don't matter. The helper exits when
VLC does. If the helper fails, VLC carries on without thumbnails.

Thumbnail size and timings are constants at the top of `src/helper.c`. Set the environment
variable `THUMBFAST_NO_GPU=1` if a graphics driver causes trouble.

## Building

1. Put 64-bit MinGW `gcc` on PATH.
2. Get `ffmpeg-n8.1-latest-win64-lgpl-shared-8.1.zip` from
   [BtbN/FFmpeg-Builds](https://github.com/BtbN/FFmpeg-Builds/releases) and unpack it so that
   `ffmpeg\include`, `ffmpeg\lib` and `ffmpeg\bin` exist here.
3. Run `powershell -ExecutionPolicy Bypass -File build.ps1`. The result is in `dist\`.

With `-Test`, `build\decode_test.exe <video>` is built too. It checks ten positions in a video
and reports timing and any frame that is off.

## Tested with

VLC 3.0.24 on Windows 11, one monitor at 125% scaling. H.264, HEVC (8 and 10-bit, up to 4K), VP9,
MPEG-2 and Xvid, in MKV, MP4, WebM, TS and AVI. Monitors with different scaling are untested.

If something doesn't work, open an issue with your VLC and Windows versions, display scaling, and
the video's format.

## License

[MIT](LICENSE). FFmpeg and VLC have their own licenses, see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

Not affiliated with VideoLAN or with the mpv thumbfast project. No code from thumbfast is used.
