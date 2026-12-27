param([string]$Destination = (Join-Path $PSScriptRoot 'bin'))
$ErrorActionPreference = 'Stop'
$version = (Select-String -Path "$PSScriptRoot/RS_ASIO/Version.h" -Pattern '^#define RSASIO_PLUS_VERSION "([^"]+)"').Matches.Groups[1].Value
if (!$version) { throw "Version missing" }
$label = "RSASIO+ $version"
$folder = Join-Path $Destination $label
$archive = "$folder.zip"
if ((Test-Path -LiteralPath $folder) -or (Test-Path -LiteralPath $archive)) {
    throw "Choose a destination without an existing $label package."
}
$release = Join-Path $PSScriptRoot 'bin\Win32\Release'
$files = @((Join-Path $release 'RS_ASIO.dll'), (Join-Path $release 'avrt.dll'), (Join-Path $PSScriptRoot 'dist\RS_ASIO.ini'))
foreach ($file in $files[0..1]) {
    $bytes = [IO.File]::ReadAllBytes($file)
    $pe = [BitConverter]::ToInt32($bytes,60)
    if ([BitConverter]::ToUInt32($bytes,$pe) -ne 0x4550 -or [BitConverter]::ToUInt16($bytes,$pe+4) -ne 0x14c) { throw "Expected x86 DLL $file" }
}
$binary = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($files[0]))
foreach ($tag in $label,'RSASIO_GetVersion','adaptivelatency','autoreconnect','statistics') {
    if (!$binary.Contains($tag)) { throw "Missing build marker $tag" }
}
$ini = Get-Content -Raw -LiteralPath $files[2]
if (!$ini.StartsWith("; $label`n") -and !$ini.StartsWith("; $label`r`n")) { throw "INI version mismatch" }
if ($ini -match '(?im)^Driver=\S' -or $ini -match '(?im)^CheckForUpdates=') { throw "Unexpected device or updater setting" }
if (!$binary.Contains("deferred packets/frames") -or !$binary.Contains("ReleaseBuffer to queue")) { throw "Unexpected engine build" }
if (!$ini.Contains('[Stream.Output]') -or $ini.Contains('[Stream.Output2]')) { throw 'Unexpected configuration' }
New-Item -ItemType Directory -Path $folder | Out-Null
Copy-Item -LiteralPath $files -Destination $folder
[IO.Compression.ZipFile]::CreateFromDirectory($folder,$archive)
$zip = [IO.Compression.ZipFile]::OpenRead($archive)
try {
    if ($zip.Entries.Count -ne 3) { throw 'Unexpected file count' }
    foreach ($file in $files) {
        $name = [IO.Path]::GetFileName($file)
        $entry = $zip.GetEntry($name)
        $stream = $entry.Open()
        try {
            $expected = (Get-FileHash -LiteralPath $file).Hash
            if ((Get-FileHash -InputStream $stream).Hash -ne $expected) { throw "Mismatch $name" }
            "$name $($entry.Length) $expected"
        } finally { $stream.Dispose() }
    }
} finally { $zip.Dispose() }
$archive
