# Third-party software

This repository contains no third-party code. The programs it builds, and the release zips, use:

## FFmpeg

Loaded as separate, unmodified DLLs (`avcodec`, `avformat`, `avutil`, `swscale`,
`swresample`). You can replace them with your own compatible build.

- License: GNU LGPL version 3 for the BtbN `lgpl-shared` build named in the README. The full
  text is in `files\FFMPEG-LICENSE.txt` next to the DLLs.
- Version in releases 1.0.0 and 1.0.1: n8.1.4-49-gaa9f7a5289, build of 2026-12-25
- Source of that version:
  <https://github.com/FFmpeg/FFmpeg/tree/aa9f7a5289e6f597d472ac07999080a699975ce7>
- Build scripts and bundled libraries: <https://github.com/BtbN/FFmpeg-Builds>

## VLC

The plugin is loaded by VLC and calls `libvlccore`, which is not distributed here.

- License: GNU LGPL version 2.1 or later
- Source: <https://code.videolan.org/videolan/vlc>

VLC is a trademark of VideoLAN.
