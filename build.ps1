# Builds dist\ from source. Needs 64-bit MinGW gcc on PATH and FFmpeg in ffmpeg\ (see README).
param([switch]$Test)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
if (-not (Test-Path ffmpeg\include\libavcodec)) { throw 'FFmpeg is missing. See "Building" in README.md.' }
if (Test-Path dist) { Remove-Item dist -Recurse -Force }
New-Item -ItemType Directory -Force build, dist\files\plugin | Out-Null

$flags = '-O2', '-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wno-cast-function-type',
         '-Werror=implicit-function-declaration', '-Werror=int-conversion'
$ffmpeg = '-Lffmpeg/lib', '-lavformat', '-lavcodec', '-lswscale', '-lavutil'
function Run($exe) { & $exe @args; if ($LASTEXITCODE) { throw "$exe failed" } }

Run dlltool -d src/libvlccore.def -l build/libvlccore.a
Run gcc @flags -shared -s src/plugin.c build/libvlccore.a -static -o dist/files/plugin/libthumbfast_plugin.dll
Run gcc @flags -municode -mwindows -s -Iffmpeg/include src/helper.c src/decode.c @ffmpeg `
    -loleacc -lole32 -loleaut32 -lgdi32 -o dist/files/vlc-thumbfast.exe
Copy-Item ffmpeg\bin\*.dll dist\files
# The LGPL v3 builds on the GPL v3, so both texts must be shipped.
Get-Content ffmpeg\LICENSE.txt, licenses\GPL-3.0.txt | Set-Content dist\files\FFMPEG-LICENSE.txt
Copy-Item install.ps1, Install.cmd, Uninstall.cmd, README.md, LICENSE, THIRD_PARTY_NOTICES.md dist
if ($Test) {
    Run gcc @flags -municode -Iffmpeg/include tests/decode_test.c src/decode.c @ffmpeg -o build/decode_test.exe
    Copy-Item ffmpeg\bin\*.dll build
}
'Built dist\'
