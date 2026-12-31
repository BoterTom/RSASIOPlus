param([string]$Source = "$PSScriptRoot/../RS_ASIO", [string]$BuildDir = "$PSScriptRoot/../bin/test13", [switch]$BenchmarkOnly)
$ErrorActionPreference = 'Stop'
$src = (Resolve-Path -LiteralPath $Source).Path
$plus = Test-Path -LiteralPath "$src/WasapiStreamOutput.cpp"
if (!$plus -and !$BenchmarkOnly) { throw "For upstream sources use -BenchmarkOnly." }
$defines = if ($plus) { '/DPLUS' } else { '/DINITGUID' }
if (!$env:VCToolsInstallDir -or $env:VSCMD_ARG_TGT_ARCH -ne 'x86') {
    $vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (!$vs) { throw "MSVC x86 required" }
    Import-Module "$vs/Common7/Tools/Microsoft.VisualStudio.DevShell.dll"
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments "-arch=x86 -host_arch=x64"
}
New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null
Push-Location -LiteralPath $BuildDir
try {
    function Invoke-Compiler {
        & cl.exe /nologo /O2 /Gy /DNDEBUG $defines /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /MT /EHsc /permissive- /fp:precise /std:c++17 /I"$src" @args
        if ($LASTEXITCODE) { throw "Compiler failed" }
    }
    function Invoke-Suite([string]$Name,[string[]]$Objects,[string[]]$Extra=@()) {
        Invoke-Compiler "$PSScriptRoot/$Name.cpp" @Objects /link /OPT:REF user32.lib ole32.lib uuid.lib advapi32.lib propsys.lib @Extra
        if ($Name -eq 'StreamOutputTests') {
            foreach ($a in 0,1) { foreach ($b in 0,1) {
                & "./$Name.exe" $a $b
                if ($LASTEXITCODE) { throw "$Name $a $b failed" }
            }}
        } else {
            & "./$Name.exe"
            if ($LASTEXITCODE) { throw "$Name failed" }
        }
    }
    $common = 'AudioProcessing','Utils','Log'
    $stream = @()
    $objs = @()
    if ($plus) {
        Invoke-Compiler /MP /c /arch:AVX2 "$src/FirAvx2.cpp" "$src/AudioAvx2.cpp"
        $common += 'stdafx','DebugWrapperDevicePropertyStore'
        $stream += 'WasapiStreamOutput'
        $objs += 'AudioAvx2.obj','FirAvx2.obj'
    }
    $client = 'AsioSharedHost','RSAsioAudioCaptureClient','RSAsioAudioClient','RSAsioAudioClientServiceBase','RSAsioAudioEndpointVolume','RSAsioAudioRenderClient','RSAsioDevice','RSAsioDevicePropertyStore'
    $files = ($common + $stream + $client) | ForEach-Object { "$src/$_.cpp" }
    Invoke-Compiler /MP /c @files
    $objs += @($common | ForEach-Object {"$_.obj"})
    $all = $objs + @(($stream + $client) | ForEach-Object {"$_.obj"})
    if (!$BenchmarkOnly) {
        Invoke-Suite AudioRingBufferStress @('FirAvx2.obj')
        Invoke-Suite AudioProcessingTests $objs
        Invoke-Suite SpectrumTests @('FirAvx2.obj')
        $enumUnits = 'RSBaseDeviceEnum','RSAggregatorDeviceEnum','RSDeviceCollection','DebugDeviceEnum',
            'DebugWrapperDevice','DebugWrapperEndpoint','DebugWrapperAudioClient','DebugWrapperAudioEndpointVolume',
            'DebugWrapperCaptureClient','DebugWrapperRenderClient'
        Invoke-Compiler /MP /c @($enumUnits | ForEach-Object { "$src/$_.cpp" })
        Invoke-Suite AsioClientTests ($all + @($enumUnits | ForEach-Object { "$_.obj" }))
        Invoke-Suite StreamOutputTests ($objs + 'WasapiStreamOutput.obj')
    }
    if ($plus) {
        Invoke-Suite StreamBench ($objs + 'WasapiStreamOutput.obj')
        if (!$BenchmarkOnly) { Invoke-Suite RateBridgeTests @('FirAvx2.obj') }
    }
    Invoke-Suite CallbackBench $all
} finally { Pop-Location }
