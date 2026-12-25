# Third-party software

This repository contains no third-party code. The programs it builds use:

## FFmpeg

Loaded as separate, unmodified DLLs (`avcodec`, `avformat`, `avutil`, `swscale`,
`swresample`). You can replace them with your own compatible build.

- License: GNU LGPL version 3 for the BtbN `lgpl-shared` build named in the README. The build
  script copies its license text to `dist\files\FFMPEG-LICENSE.txt`.
- Source: <https://ffmpeg.org> and <https://git.ffmpeg.org/ffmpeg.git>
- Build scripts and bundled libraries: <https://github.com/BtbN/FFmpeg-Builds>

## VLC

The plugin is loaded by VLC and calls `libvlccore`, which is not distributed here.

- License: GNU LGPL version 2.1 or later
- Source: <https://code.videolan.org/videolan/vlc>

VLC is a trademark of VideoLAN.
