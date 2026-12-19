# Changelog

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
