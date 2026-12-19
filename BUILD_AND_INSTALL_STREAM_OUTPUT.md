# Build and test RSASIO+ 1.02

Install the Visual Studio 2022 C++ desktop workload with MSVC v143, x86 tools and a Windows SDK. Open an **x86 Native Tools Command Prompt** in the repository root.

## Build the game DLLs

```bat
msbuild RS_ASIO.sln /m /t:Rebuild /p:Configuration=Release /p:Platform=x86 /p:PlatformToolset=v143
```

The solution places both DLLs in `bin\Win32\Release`. Rocksmith 2014 uses the x86 build.

## Run the standalone tests

Run these commands from the repository root after building. Neither test requires the game or an ASIO interface.

```bat
cd bin
cl /nologo /O2 /EHsc /permissive- /std:c++17 ..\tests\AudioRingBufferStress.cpp
AudioRingBufferStress.exe
cl /nologo /O2 /Gy /EHsc /permissive- /std:c++17 /DINITGUID /DUNICODE /D_UNICODE /I..\RS_ASIO ..\tests\AudioProcessingTests.cpp ..\RS_ASIO\AudioProcessing.cpp ..\RS_ASIO\Utils.cpp /link /OPT:REF propsys.lib ole32.lib user32.lib
AudioProcessingTests.exe
cd ..
```

The first suite checks queue ordering, wrapping, clock tracking, startup recovery and FIR behavior. The second checks PCM round trips, fractional gain and saturation. Hardware timing and device reconnection need a separate game session.

## Package and install

From PowerShell in the repository root, run `./Package.ps1` to create a verified ZIP under `bin`. Choose a fresh output directory with `-Destination` for repeat runs. The original local packaging label is `RSIO+ 1.02`. The published archive uses the name `RSASIO-Plus-1.02-x86.zip`.

[Installation and configuration](README.md#quick-start) | [Stream settings](RS_ASIO/RS_ASIO_STREAM_OUTPUT.md)
