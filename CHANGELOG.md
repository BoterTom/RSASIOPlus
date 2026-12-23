# Changelog

## RSASIO+ 1.2

### Highlights

- **Earlier Windows playback.** RSASIO+ now queues the game mix when Rocksmith finishes a block. The Windows stream can start processing it before the next ASIO callback.
- **Shorter filter delay.** At 48 kHz, the new 81-tap Kaiser filter for clock correction cuts group delay from 64 to 40 frames, or **1.33 ms to 0.83 ms**. Direct ASIO monitoring at matching rates still bypasses resampling.
- **Less audio queued on larger Windows endpoints.** Adaptive mode starts with up to one and a half engine periods of audio, leaving room to increase the fill level if the playback thread wakes late.
- **Smoother recovery.** Smaller reserve adjustments and a limit on how fast clock correction can change help keep the stream steady after interruptions.

**Upgrading from 1.11** — Close Rocksmith, back up your files and replace both `avrt.dll` and `RS_ASIO.dll`. Keep your existing `RS_ASIO.ini`. For a first installation, follow the [quick start](https://github.com/BoterTom/RSASIOPlus/blob/v1.2/README.md#quick-start). Windows streaming remains optional and starts disabled in the supplied INI.

### Detailed changes

#### Windows streaming and latency

- Queue each completed game block once, including a block prepared before playback starts. Float32 stereo at unity gain goes directly into the ring buffer.
- Read contiguous batches from the ring buffer and use SSE2 to copy stereo samples while clearing non-finite values. Retain the recent samples needed to switch to FIR processing.
- Account for audio already held by the filter when calculating how much data to keep. Reset stale filter state when trimming excess audio or reconnecting.
- After startup, three near-empty readings within one second can raise the reserve by 0.25 ms. A playback gap raises it by 0.5 ms. Startup recovery keeps the larger 1 ms step.
- Pause clock learning after queue trims and gaps. Allow a return to direct playback after sustained clock stability at an aligned sample position.
- Retry Windows audio initialization with a compatible period and a fresh client. Respond to changes of the default playback device even during startup.

#### Resampling and sample accuracy

- Choose the Kaiser filter for each rate pair. The 44.1 to 48 kHz path uses 81 taps. The reverse conversion uses 129 taps. Larger downsampling ratios can use longer filters to suppress aliasing.
- Share immutable coefficient tables across compatible streams. Use exact phases for common fixed ratios and skip redundant calculations for mono input and integer downsampling.
- Extend AVX2 and SSE2 filtering to variable filter lengths. Add vectorized conversion for contiguous 16-bit PCM to and from Float32 and for 24-bit PCM to Float32.
- Round PCM samples when reducing bit depth and respect the valid bits in capture formats. Smooth volume changes over one millisecond across block boundaries.

#### ASIO, capture and device handling

- Process capture clients first. Prepare channel routes and sample converters at initialization and keep the host's device-list lock out of the callback.
- Request only the configured ASIO channels when supported. Fall back to opening all supported channels for drivers that require it, including ASIO4ALL.
- Preserve unread capture packets after `ReleaseBuffer(0)`, including their position and timestamp. Account for driver and filter delays when estimating the first captured frame's timestamp.
- Handle ASIO resynchronization and latency notifications. Invalidate stale streams after a driver reset or an external rate change. Reopening the device or restarting the game may be necessary.
- Improve Unicode support for driver names and paths. Distinguish drivers that share a DLL by their class IDs.
- Fix COM object lifetimes and clean up incomplete device initialization. Restore the original cabinet data if a 44.1 kHz impulse response update fails.

#### Diagnostics and development

- Add callback timing percentiles, queue submission time, Windows buffer depth, direct and filtered frame counts, and separate discard counts for startup and reconnection.
- Keep timing diagnostics behind the debug settings. The normal log still lists installed ASIO drivers.
- Add synthetic stream and callback benchmarks, frequency-response checks and expanded coverage for capture, PCM conversion and buffer recovery. Validate the three release files during packaging.

### FIR processing benchmark

| Stereo FIR path | 1.11 · 129 taps | 1.2 · 81 taps | Processing time saved |
| --- | ---: | ---: | ---: |
| AVX2 | 63.4 ns | 44.8 ns | **29.3%** |
| SSE2 | 112.8 ns | 75.8 ns | **32.8%** |

Time per stereo frame on the same test system, using the best of five runs of 200,000 frames per path. The optimized Windows x86 benchmark sweeps fractional phases at a nominal 1:1 ratio. It measures the filter alone. End-to-end latency and total CPU use depend on the driver, Windows audio period and the rest of the signal path.

## RSASIO+ 1.11

**Faster Float32 audio processing at matching sample rates.** This update optimizes stereo playback and mono capture on AVX2 systems. It also speeds up conversion between Float32 and 32-bit integer ASIO channels. Other CPUs continue to use the compatible processing path.

#### ASIO callback benchmark

| Game ↔ ASIO | 1.1 | 1.11 | Less processing time |
| --- | ---: | ---: | ---: |
| Float32 ↔ Float32 | 1.519 µs | 0.608 µs | 60.0% |
| Float32 ↔ Int32 | 2.651 µs | 0.631 µs | 76.2% |

Median of 10 run averages using a synthetic ASIO driver at 48 kHz, 64 frames, mono input and stereo output, with Windows streaming disabled. These figures measure callback execution time. Buffer sizes, FIR filtering and latency targets are unchanged.

**Upgrading from 1.1** — Close Rocksmith, replace `RS_ASIO.dll` and `avrt.dll`, and keep your existing `RS_ASIO.ini`.

## RSASIO+ 1.1

### Highlights

- **Faster FIR processing.** Automatic AVX2 selection reduced processing time by **44.6%** in the stereo filter benchmark. SSE2 remains available on older systems.
- **Cleaner sample-rate conversion.** A 129-tap filter now handles differences between Rocksmith and the ASIO interface. The Windows stream takes its audio directly from the game-rate mix, avoiding a second conversion through the interface rate.
- **Adaptive Windows buffering.** The stream can react to repeated near-empty buffers before audio cuts out. Short fades smooth the return to playback after a gap.
- **More reliable device handling.** The stream can follow changes to the Windows default output. ASIO startup now checks when the driver is ready after a rate change.
- **Optional diagnostics.** Leave `EnableDebug=0` for normal play. The standard log still lists available ASIO drivers when logging is enabled.

### Detailed changes

#### Audio quality and sample rates

- Replaced cubic interpolation on the ASIO input and output paths with a polyphase FIR filter. Downsampling now filters frequencies above the destination bandwidth to reduce aliasing.
- Kept direct ASIO playback and capture at matching rates. When conversion is required, the linear-phase filter adds 64 source frames of delay per converted path, about 1.33 ms at 48 kHz.
- Preserved fractional positions across buffer boundaries. Fixed a case where a 44.1 kHz game stream feeding a 192 kHz interface could request the next buffer one sample too late.
- Applied software volume changes gradually across a block. Kept the direct integer path at unity gain where conversion is unnecessary.
- Cleared unused low bits on capture and replaced non-finite floating-point samples with silence during conversion.
- Corrected the Windows integer output scaling so both polarities use the same gain before rounding and saturation.
- Kept 48 kHz as the game default. Supported builds report 44.1 kHz only after the rate change succeeds. If a write fails, the patcher attempts to restore earlier changes.

#### ASIO processing and stability

- Cached channel routes, sample formats and buffer pointers during setup. Reused preallocated stereo buffers in the audio callback.
- Added SIMD processing for stereo 16-bit PCM conversion and constant gain. Isolated AVX2 code in a separate compilation unit and checked both CPU and operating system support.
- Allowed different supported sample formats on individual ASIO channels. Added checks for invalid channel counts, driver buffer sizes, missing buffers and invalid buffer indices.
- Replaced the fixed five-second pause after changing sample rate with three consecutive matching readings, subject to a five-second timeout.
- Corrected render padding and signaled the first writable buffer when playback starts without a prefilled block.
- Reported the active buffer period after initialization. Capture now returns a frame position and timestamps in 100 ns units.
- Prevented resets while a client holds a buffer. Kept the parent audio client alive while capture or render services are in use.
- Fixed a reference leak when moving device enumerators. Released the callback lock before stopping the driver to reduce the risk of a shutdown stall.

#### Windows streaming and recovery

- Replaced startup polling with an event that wakes the worker when enough audio is queued. Trimmed excess startup audio before filling the endpoint.
- Corrected the reserve calculation to exclude FIR history and pending source-frame advances. Paused clock updates during underruns.
- After startup, three closely spaced low-buffer events can add about 0.5 ms of reserve. Stable playback allows the reserve to decrease again.
- Distinguished separate dropouts across consecutive render requests while counting one continuous interruption once.
- Used the reported Windows device period when falling back to standard shared mode.
- Added endpoint ID selection and prioritized exact device names over partial matches. With `Device=default` and `AutoReconnect=1`, the stream follows the default Windows output.
- Added progressive retry delays from 250 ms to 4 seconds and cleared stale audio before reconnecting.

#### Configuration, diagnostics and maintenance

- Skipped debug device wrappers, callback profiling and stream statistics when debugging is disabled. Standalone tests run separately from the game.
- With `EnableLogging=1` and `EnableDebug=1`, the log reports average and maximum ASIO callback time. Set `Statistics=1` under `[Stream.Output]` to include stream statistics.
- Separated the first 45 seconds of each Windows endpoint session from subsequent playback. Added reserve percentiles, retry counts and separate dropped and discarded frame totals.
- Serialized log entries across threads. Added support for UTF-8 BOMs, whitespace around INI keys and non-ASCII configuration paths.
- Bounded the cabinet impulse-response cache by both size and entry count. Evicted the oldest entries individually when space is needed.
- Added standalone tests for simultaneous capture and playback, rate conversion, queue recovery, signal conversion and diagnostic settings.

### Performance Measurements

#### FIR Processing Benchmark

| 129-tap stereo FIR | Time per stereo frame |
| --- | ---: |
| SSE2 | 115.8 ns |
| AVX2 | 64.1 ns |

**44.6% less processing time · 1.81× throughput** on the test system. Both paths produced identical output for the tested samples.

The benchmark used the best of five runs of 200,000 stereo frames per path in an optimized Windows x86 build. It measures filter processing only. End-to-end latency and total game CPU usage depend on the rest of the audio path.

## RSASIO+ 1.02 for Rocksmith 2014 Edition - Remastered

Monitor through ASIO and send the same stereo mix to USB headphones or a Windows playback endpoint. For OBS or Discord, route the stream through a virtual audio cable.

**[Download the Windows x86 ZIP](https://github.com/BoterTom/RSASIOPlus/releases/download/v1.02/RSASIO-Plus-1.02-x86.zip)** | [Quick start](https://github.com/BoterTom/RSASIOPlus#quick-start) | [Compare with the original](https://github.com/BoterTom/RSASIOPlus#comparison-with-rs-asio)

### Install or upgrade

1. Close Rocksmith and back up your files. Extract `avrt.dll`, `RS_ASIO.dll` and `RS_ASIO.ini` beside `Rocksmith2014.exe`. Use the **x86 ZIP** in Assets for the compiled files.
2. Copy your ASIO driver names and channel settings into the new INI. For a first install, launch once and find the exact driver name below `AsioHelpers::FindDrivers` in `RS_ASIO-log.txt`.
3. The extra Windows output is off by default. Set `Enable=1` under `[Stream.Output]` to use it. Keep your ASIO output configured.

### Changes since 1.01

- Automatic queue sizing with `BufferMilliseconds=0`. Manual values from 5 to 500 ms remain supported.
- A smaller starting reserve and faster recovery from launch interruptions during the first 45 seconds.
- One target increase per continuous dropout. A later gameplay interruption requires 12 stable seconds before the first decrease.
- Smoother clock correction and four-coefficient SSE2 interpolation with the same 129-tap filter.

### Results and limits

On one 48 kHz setup, the mean software reserve fell from 3.11 ms to 2.19 ms across separate 1.01 and 1.02 sessions. Underrun frames per minute went from 15.9 to 16.6. [See the test conditions](https://github.com/BoterTom/RSASIOPlus#measurements). These figures describe the additional Windows route only.

This release retains the tested binary label `RSIO+ 1.02` and upstream compatibility version `0.7.5`. Based on [mdias/rs_asio](https://github.com/mdias/rs_asio), distributed under the MIT license.

**SHA-256** of `RSASIO-Plus-1.02-x86.zip`

```text
25328355bcac7f5bd3f4b23fe25d46c12018017b0df084a998eb451c17081450
```

## 1.01 - Stream reliability

- Added an independent stereo WASAPI output with optional RAW mode, reconnection and session statistics.
- Separated file logging from verbose diagnostic output.
- Fixed stale output blocks, PCM gain precision, COM reference handling and virtual memory release.
- Consolidated streaming into a single Windows destination. Legacy `[Stream.Output2]` sections are ignored.
