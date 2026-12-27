# Build and test RSASIO+ 1.31

Install the Visual Studio 2022 C++ desktop workload with MSVC v143, x86 tools and a Windows SDK. Open an **x86 Native Tools Command Prompt** in the repository root.

## Build the game DLLs

```bat
msbuild RS_ASIO.sln /m /t:Rebuild /p:Configuration=Release /p:Platform=x86 /p:PlatformToolset=v143
```

The solution places both DLLs in `bin\Win32\Release`. Rocksmith 2014 uses the x86 build.

## Run the standalone tests

From PowerShell 7 in the repository root, run the suite with the same x86 tools. The script can also locate Visual Studio using vswhere.

```powershell
./tests/Run.ps1
```

The suite checks ring buffer ordering, adaptive buffering, PCM conversion, filter response, simulated ASIO devices and Windows streaming. It also runs the FIR, callback and stream benchmarks. Use `./tests/Run.ps1 -BenchmarkOnly` to run the stream and callback benchmarks alone. To compare ASIO callbacks with the original project, add `-Source <path-to-upstream-RS_ASIO> -BuildDir bin/upstream-bench`. The upstream project has no Windows stream benchmark. The tests run without Rocksmith or audio hardware. Use a real device to evaluate audible glitches and end-to-end latency.

## Package and install

From PowerShell in the repository root, run `./Package.ps1` to create a verified ZIP under `bin`. Choose a fresh output directory with `-Destination` for repeat runs. The local packaging label is `RSASIO+ 1.31`. The published archive uses the name `RSASIO-Plus-1.31-x86.zip`.

[Installation and configuration](README.md#quick-start) | [Stream settings](RS_ASIO/RS_ASIO_STREAM_OUTPUT.md)
