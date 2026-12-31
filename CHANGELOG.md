# Changelog

## RSASIO+ 1.4

RSASIO+ 1.4 improves guitar capture, fixes missed audio notifications and adds support for four more ASIO sample formats. Existing `RS_ASIO.ini` files remain compatible.

### Guitar input and stereo playback

- Process a mono guitar signal once through conversion, volume changes and resampling. If the game requests the same input on both channels, copy the processed signal to both sides. Independent stereo inputs, game output and the Windows stream retain their channel layouts.
- Combine sample conversion and steady gain in the AVX2 and SSE2 capture paths. Keep volume changes smooth across short audio blocks.
- Preserve integer precision at full volume. Round directly to the requested PCM bit depth when Windows uses a wider container, avoiding a second rounding step.
- Support `Int32LSB24`, `Int32LSB20`, `Int32LSB18` and `Int32LSB16` for ASIO input and output. The driver selects the format automatically.

### ASIO stability and compatibility

- Fix a missed wakeup when Rocksmith requests a capture packet again with `ReleaseBuffer(0)` while a newer packet is waiting.
- In `BufferSizeMode=host`, reuse the block size already negotiated by the first client on a shared driver. Input and output can now request different block durations and use compatible standard or extensible Windows audio formats.
- Wake waiting audio clients when the driver requests a reset or unexpectedly changes sample rate. Report the device as unavailable and handle errors when stopping the driver.
- Skip setup of disabled ASIO endpoints and consistently honor disabled software volume controls.
- Release driver libraries and audio interfaces on initialization failures. Retry device enumeration after an error without keeping an incomplete list.

### Audio processing and cleanup

- Avoid clearing silent game buffers twice when direct ASIO handles playback. Preserve silence for streaming and resampling.
- Reuse fixed parts of capture timestamps and simplify how the resampler calculates the number of input frames needed for each block.
- Simplify the sample conversion table, remove unused code and reduce duplicate work in device discovery and debug logging.
- Keep the existing FIR filters and adaptive Windows streaming behavior.

### Diagnostics

- With `EnableLogging=1` and `EnableDebug=1`, show Direct or Resampled mode, sample formats and the converter used at full volume for each ASIO route.
- Summarize driver-reported overloads, resync requests and reset requests when the last client stops.
- Show fractional milliseconds for audio blocks, warn about incomplete stereo output pairs and check driver limits before suggesting a smaller input buffer.

## RSASIO+ 1.35

RSASIO+ 1.35 helps the Windows audio stream hold a lower buffer and recover more smoothly when timing changes. The ASIO buffer size and resampling filters are unchanged.

### Adaptive Windows streaming

- **Lower buffering on stable devices.** RSASIO+ now measures the audio Windows consumed, the time between successful writes and the time spent rendering each packet. Small timing variations can pass the stability check when the queue still has enough audio.
- **A more cautious final step.** With a 10 ms Windows period, the controller can hold 11.25 ms of audio and try 11 ms when at least 99% of recent writes leave enough headroom. The peak demand must also fit. Other periods scale automatically.
- **Separate checks for the game and Windows.** A late game block and a delayed Windows write now affect different parts of the decision. The controller still lowers one buffer target at a time.
- **Safer short writes.** Recent demand limits how much audio can wait for the next packet. Samples stay in order, and the stream keeps enough audio queued for the next Windows pass.
- **More reliable recovery.** If a lower target proves unstable, the stream returns to the previous level in small steps. It can rebuild headroom even when the source and output clocks run at exactly the same speed. Repeated failures delay the next attempt by 15, 30 and then 60 seconds.

### ASIO and audio processing

- Skip redundant clearing of active outputs on multichannel interfaces. Silent or missing blocks still clear every output.
- Convert mono input once when both channels use the same signal. Preserve sample precision when duplicating it to stereo.
- Avoid unnecessary timestamp conversions on systems with a 10 MHz performance counter. Reuse queue measurements and sample counts during rendering.
- Keep valid hardware clock estimates available while the controller adjusts to a new buffer target. Reset timing history when the Windows device reconnects.

### Diagnostics and configuration

- Add a `steady` queue summary after 10 seconds without a target change. The existing startup, playback and session summaries remain available.
- Show time spent at each Windows target, write interval percentiles, failed reductions and completed recoveries. These statistics require logging, debug mode and stream statistics to be enabled.
- Report blank or invalid `BufferMilliseconds` and `PeriodMilliseconds` values with the INI line number, valid range and setting kept in use.

## RSASIO+ 1.33

- **Earlier buffer adjustments.** When Rocksmith sets an ASIO input's volume a second time, RSASIO+ can reduce buffering after five seconds of stable playback. Without that signal, it waits for 15 stable seconds.
- **Lower buffering on supported devices.** The Windows playback target can drop to 1.1 audio periods. At that target, RSASIO+ can still defer a few frames to the next write when the game delivers audio late.
- **Faster recovery.** An isolated timing spike no longer restarts the full stability check. Repeated delays and real audio gaps still trigger extra protection.
- **Clearer debug logs.** Startup, playback and session summaries now show minimum, average, maximum, P95 and P99 queue times. The log also explains what held back further buffer reductions.

## RSASIO+ 1.31

### Highlights

- **Lower Windows buffering on stable devices.** With a 10 ms audio period and enough endpoint capacity, adaptive mode can now step down from 15 to 13.75 to **12.5 ms** of queued Windows audio. It restores headroom if the playback thread starts waking late.
- **Smoother recovery when game audio arrives late.** If Windows already has enough audio to keep playing, RSASIO+ can send a shorter packet, preserve the next samples and refill the queue without a fade.
- **More reliable ASIO capture.** The driver callback no longer waits for the game's audio buffer lock. The game can hold a capture packet while the next one arrives, without adding a queued period.
- **Less processing per block.** Compared with 1.2, the Windows stereo FIR renderer took **29.8% less time**. With a 48 kHz game and a 64-frame ASIO buffer, Float32 callbacks took **5.3% less time at 48 kHz**, **41.8% less at 44.1 kHz** and **51.4% less at 96 kHz**.

**Upgrading from 1.2** — Close Rocksmith, back up your files and replace both `avrt.dll` and `RS_ASIO.dll` from `RSASIO-Plus-1.31-x86.zip`. Keep your working `RS_ASIO.ini`. The settings are unchanged. For a new installation, follow the [quick start](https://github.com/BoterTom/RSASIOPlus/blob/v1.31/README.md#quick-start). The supplied INI leaves the driver names blank and Windows streaming disabled.

### Detailed changes since 1.2

#### Windows streaming and startup

- Calculate how many frames can be rendered before requesting a WASAPI buffer. Account for the fractional position, current clock correction and samples already held by the filter.
- Defer up to one eighth of a Windows period when at least one full period plus one eighth will remain queued. Preserve sample order and FIR history across packets. Keep the existing fade for a real shortage.
- Continue correcting the queue when each new game block supplies exactly one period. Count the outstanding shortfall once and suspend long-term drift learning until the queue catches up.
- Separate packet sizing from rate selection. When rates match, delay the first switch to FIR if reading ahead would cause a gap. Avoid switching back to direct playback during recovery.
- Allow up to one extra period of audio at startup, capped at 10 ms, to cover an immediate first Windows request. Let unused headroom drain gradually.
- Fix a startup stall when the ring buffer cannot reach its threshold in whole game blocks. Keep the final block's extra samples and trim only a larger backlog. Recheck the queue if a startup notification is missed.

#### Adaptive latency and clock synchronization

- Control Windows endpoint fill separately from the source reserve. Wait at least 45 seconds after startup and require 15 quiet seconds before lowering the fill target. Step down by one eighth of a period to a minimum of 1.25 periods on eligible devices.
- Use the actual wake interval and remaining Windows audio to detect scheduling pressure. Grow the target in small steps only when source audio is available. Fixed buffering remains available with `AdaptiveLatency=0`.
- Distinguish late Windows wakeups from a temporary source shortage. After startup, two separate deferrals within one second can raise the source reserve by 0.25 ms, subject to a cooldown.
- Sample `IAudioClock` about four times per second when available. Estimate relative clock drift over at least 12 seconds, reject stale or noisy samples and fall back to queue feedback when the clock is unavailable.

#### ASIO playback, capture and timing

- Publish completed playback buffers atomically and release them only after the callback finishes reading. Use atomic snapshots for pending frame counts and wait for active callbacks to finish before closing event handles.
- Rotate three capture buffers with one pending packet. Preserve the packet on loan to the game, including its sample position and timestamp after `ReleaseBuffer(0)`. Flag discontinuities when unread input is replaced.
- Track resynchronization requests per client and reset both conversion directions. Carry fractional sample positions across blocks and account for known skipped input when advancing capture positions.
- Refresh driver latency outside the ASIO callback after a change notification. Distinguish a valid zero latency from an unknown value. Mark stale timestamps as unreliable while retaining the audio. Preserve new notifications received during a query.
- Include filter delay in reported stream latency. Correct the first captured sample's timestamp for its fractional position in the incoming ASIO block.
- Use one gain snapshot for both outputs. Reuse the prepared Float32 mix where possible, keep the direct PCM path at unity gain and avoid applying a pending block's volume ramp twice after restart.
- Avoid clearing partially routed outputs twice when a playback block is silent.

#### Resampling, PCM and memory

- Use a symmetric 121-tap equiripple halfband filter for fixed 96 → 48 kHz conversion. Its group delay drops from 64 to 60 input frames, or **0.667 to 0.625 ms**. Windows clock correction at nominal 48 kHz retains the 81-tap Kaiser filter. Matching-rate ASIO bypasses conversion.
- Process contiguous stereo Float32 blocks in one AVX2 FIR call. Keep the per-sample path for fades, shortages and oversized packets. Retain double-precision accumulation.
- Add AVX2 and SSE2 kernels for fixed mono FIR processing, vectorize symmetric integer downsampling and prepare zero coefficients once. Reuse the AVX2 output converter after resampling.
- Extend vectorized PCM conversion, consolidate Float32 checks for non-finite samples and remove the unused stream copy from the ASIO renderer.
- Store fixed mono samples in one channel and mirror only the history needed by the FIR. A 1,024-frame stereo ring with 129 taps now uses **9,216 bytes** for samples, down from 16,384 bytes.

#### Diagnostics and regression tests

- Report source underruns, short packets, newly deferred frames, largest outstanding shortfall and empty Windows padding readings separately. Show the minimum free reserve after FIR lookahead, endpoint fill, combined queue depth and time to the reserve floor.
- Record clock drift, the longest game submission interval, implicit ASIO silence and unread capture replacements. Keep up to eight incident snapshots for the closing log. Show driver and filter delays separately and remove duplicate shutdown statistics.
- Check short packet continuity, startup with whole game blocks, clock drift and fallback, ASIO buffer ownership, resynchronization, restart and latency notifications. The synthetic suite passed eight game/driver rate pairs and all four logging/debug combinations.
- Test the fixed filter's frequency response and spectral images on converted tones. Verify impulse peak positions across block boundaries in 12 mono and stereo cases. Add `-BenchmarkOnly` support for running the ASIO comparison against upstream sources.

### Performance measurements

Mean processing time per block, measured in microseconds. Lower is better.

| Path · game / driver format | Frames | 1.2 | 1.31 | Time saved |
| --- | ---: | ---: | ---: | ---: |
| Windows · dynamic FIR | 480 | 31.149 µs | 21.877 µs | 29.8% |
| Windows · direct | 480 | 0.288 µs | 0.286 µs | 0.7% |
| ASIO 48 kHz · Float32 / Float32 | 32 | 0.5476 µs | 0.5113 µs | 6.6% |
| ASIO 48 kHz · Float32 / Float32 | 64 | 0.5635 µs | 0.5335 µs | 5.3% |
| ASIO 44.1 kHz · Float32 / Float32 | 64 | 9.5848 µs | 5.5746 µs | 41.8% |
| ASIO 96 kHz · Float32 / Float32 | 64 | 5.9872 µs | 2.9078 µs | 51.4% |
| ASIO 48 kHz · Float32 / Int32 | 64 | 0.6072 µs | 0.5732 µs | 5.6% |
| ASIO 48 kHz · PCM16 / Int32 | 64 | 1.5495 µs | 1.5113 µs | 2.5% |

<details>
<summary>More ASIO block sizes at 48 kHz</summary>

| Path · game / driver format | Frames | 1.2 | 1.31 | Time saved |
| --- | ---: | ---: | ---: | ---: |
| ASIO 48 kHz · Float32 / Float32 | 128 | 0.5883 µs | 0.5641 µs | 4.1% |
| ASIO 48 kHz · Float32 / Float32 | 256 | 0.6446 µs | 0.6047 µs | 6.2% |
| ASIO 48 kHz · PCM16 / Int32 | 32 | 1.0556 µs | 1.0267 µs | 2.7% |
| ASIO 48 kHz · PCM16 / Int32 | 128 | 2.5346 µs | 2.5010 µs | 1.3% |
| ASIO 48 kHz · PCM16 / Int32 | 256 | 4.4784 µs | 4.4782 µs | <0.1% |
| ASIO 48 kHz · Float32 / Int32 | 32 | 0.5808 µs | 0.5444 µs | 6.3% |
| ASIO 48 kHz · Float32 / Int32 | 128 | 0.6682 µs | 0.6171 µs | 7.6% |
| ASIO 48 kHz · Float32 / Int32 | 256 | 0.7615 µs | 0.7157 µs | 6.0% |

</details>

**Method.** One optimized Windows x86 run per version on the same system. The 1.31 measurements use the final test build with the same audio code as the release. The [ASIO benchmark](https://github.com/BoterTom/RSASIOPlus/blob/v1.31/tests/CallbackBench.cpp) averaged 30,000 callbacks after warmup with a simulated 48 kHz game, mono capture, stereo playback and Windows streaming disabled. The [Windows benchmark](https://github.com/BoterTom/RSASIOPlus/blob/v1.31/tests/StreamBench.cpp) timed the renderer alone across 2,000 stereo blocks after warmup. The dynamic FIR test alternated between ±200 ppm of clock correction.

Small differences can reflect scheduling noise. These timings measure audio processing work. Total game CPU usage and guitar-to-headphones latency depend on the rest of the system. The 2.5 ms reduction above applies to the Windows fill target when the device can sustain it. Measuring end-to-end latency requires a hardware loopback.

**Recovery check.** After a six-frame shortage, a simulated 48 kHz endpoint received exactly 480 frames per wake for 1,200 periods. Playback stayed continuous in both runs. The 720-frame fill recovered after 0.69 s starting on FIR and 2.49 s starting on direct playback. These durations describe the queue refilling while audio continued to play.

**Filter check.** The fixed 96 → 48 kHz filter measured a maximum linear gain error of 5.96 × 10⁻⁶ through 21 kHz and a maximum stopband amplitude of 5.93 × 10⁻⁶ from 28 kHz.

[Full source comparison from v1.2 to v1.31](https://github.com/BoterTom/RSASIOPlus/compare/v1.2...v1.31)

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
