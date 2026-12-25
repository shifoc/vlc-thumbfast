# Installs for the current user. No administrator rights needed.
param(
    [switch]$Uninstall,
    [string]$InstallDir = "$env:LOCALAPPDATA\vlc-thumbfast",
    [string]$VlcConfigDir = "$env:APPDATA\vlc",
    [switch]$Sandbox # for tests: skip the VLC checks and the environment variable
)
$ErrorActionPreference = 'Stop'
$pluginDir = "$InstallDir\plugin"

if (-not $Sandbox -and (Get-Process vlc, vlc-thumbfast -ErrorAction SilentlyContinue)) {
    throw 'VLC is running. Close it, then run this again.'
}
if (-not $Sandbox -and -not $Uninstall) {
    $vlc = "$env:ProgramFiles\VideoLAN\VLC\vlc.exe"
    if (-not (Test-Path $vlc)) { throw "64-bit VLC was not found at $vlc." }
    $version = (Get-Item $vlc).VersionInfo.FileMajorPart
    if ($version -ne 3) { throw "This plugin works with VLC 3 only. Found VLC $version." }
}

# Add or remove "thumbfast" in VLC's list of extra interfaces, keeping the others.
function Set-Extraintf([bool]$enable) {
    $file = "$VlcConfigDir\vlcrc"
    $utf8 = New-Object Text.UTF8Encoding $true # VLC writes this file with a BOM
    $lines = New-Object Collections.Generic.List[string]
    if (Test-Path $file) { $lines.AddRange([IO.File]::ReadAllLines($file)) }
    elseif (-not $enable) { return }
    $at = $lines.FindIndex({ param($l) $l -match '^extraintf=' })
    $current = @(if ($at -ge 0) { $lines[$at].Substring(10).Split(':') | Where-Object { $_ } })
    $new = @($current | Where-Object { $_ -ne 'thumbfast' })
    if ($enable) { $new += 'thumbfast' }
    if (($new -join ':') -eq ($current -join ':')) { return }
    $line = if ($new) { 'extraintf=' + ($new -join ':') } else { '#extraintf=' }
    if ($at -ge 0) { $lines[$at] = $line }
    else {
        $at = $lines.FindIndex({ param($l) $l -match '^#extraintf=' })
        if ($at -ge 0) { $lines[$at] = $line }
        else {
            $at = $lines.FindIndex({ param($l) $l -match '^\[core\]' })
            if ($at -lt 0) { $lines.Add('[core]'); $at = $lines.Count - 1 }
            $lines.Insert($at + 1, $line)
        }
    }
    New-Item -ItemType Directory -Force $VlcConfigDir | Out-Null
    if (Test-Path $file) { Copy-Item $file "$file.before-thumbfast" -Force }
    [IO.File]::WriteAllText($file, ($lines -join "`r`n") + "`r`n", $utf8)
}

# VLC finds plugins outside its own folder through VLC_PLUGIN_PATH.
function Set-PluginPath([bool]$enable) {
    if ($Sandbox) { return }
    $old = [Environment]::GetEnvironmentVariable('VLC_PLUGIN_PATH', 'User')
    $paths = @("$old".Split(';') | Where-Object { $_ -and $_ -ne $pluginDir })
    if ($enable) { $paths += $pluginDir }
    $new = $paths -join ';'
    if ($new -ne "$old") {
        [Environment]::SetEnvironmentVariable('VLC_PLUGIN_PATH', $(if ($new) { $new } else { $null }), 'User')
    }
}

$ours = 'plugin\libthumbfast_plugin.dll', 'vlc-thumbfast.exe', 'avcodec-62.dll', 'avformat-62.dll',
        'avutil-60.dll', 'swscale-9.dll', 'swresample-6.dll', 'FFMPEG-LICENSE.txt'
if ($Uninstall) {
    Set-Extraintf $false
    Set-PluginPath $false
    foreach ($f in $ours) { Remove-Item "$InstallDir\$f" -Force -ErrorAction SilentlyContinue }
    foreach ($d in $pluginDir, $InstallDir) { # only if nothing else is in there
        if ((Test-Path $d) -and -not (Get-ChildItem $d -Force)) { Remove-Item $d }
    }
    'Removed. VLC is back to how it was.'
} else {
    foreach ($f in $ours) { if (-not (Test-Path "$PSScriptRoot\files\$f")) { throw "Missing files\$f. Unpack or build everything first." } }
    New-Item -ItemType Directory -Force $pluginDir | Out-Null
    foreach ($f in $ours) { Copy-Item "$PSScriptRoot\files\$f" "$InstallDir\$f" -Force }
    Set-PluginPath $true
    Set-Extraintf $true
    'Installed. Start VLC, open a video and hover the seekbar.'
}
