![RSASIO+ for Rocksmith 2014 Remastered](docs/rsasio-plus.svg)

<p align="center">
  <a href="https://github.com/BoterTom/RSASIOPlus/releases/download/v1.35/RSASIO-Plus-1.35-x86.zip"><img src="https://img.shields.io/badge/Download%20v1.35-Windows%20x86-55E5CA?style=for-the-badge&amp;labelColor=112B36" alt="Download RSASIO+ 1.35 for Windows (x86 ZIP)"></a>
</p>

<p align="center">
  <a href="#quick-start">Quick start</a> &nbsp;·&nbsp;
  <a href="#streaming">Streaming</a> &nbsp;·&nbsp;
  <a href="#performance">Performance</a> &nbsp;·&nbsp;
  <a href="#troubleshooting">Troubleshooting</a> &nbsp;·&nbsp;
  <a href="https://github.com/BoterTom/RSASIOPlus/releases/tag/v1.35">Release notes</a>
</p>

# RSASIO+ for Rocksmith 2014 Remastered

**Low-latency guitar and bass audio for Rocksmith on Windows.** RSASIO+ (RS ASIO Plus) builds on [Micael Dias’s RS ASIO](https://github.com/mdias/rs_asio) with higher-quality sample rate conversion, faster audio processing and fixes for playback and capture. It works with your existing ASIO driver and channel settings.

| What RSASIO+ adds | What it does |
| --- | --- |
| **Audio quality** | FIR filters suppress aliasing when the game and interface run at different sample rates. Matching rates bypass resampling. |
| **Performance** | AVX2 and SSE2 speed up filtering and sample conversion. [See the benchmarks](#performance). |
| **Stability and bug fixes** | Fixes stale capture timestamps, missed resync requests and startup stalls. The ASIO callback can deliver new input while the game reads the previous block. |
| **Optional Windows audio** | Keep monitoring through ASIO while a stereo copy goes to [USB headphones](#usb-headphones), [OBS Studio](#obs-studio) or a [Discord screen share](#discord). |

## Quick start

### 1. Install the files

Use the Steam edition of Rocksmith 2014 Remastered on Windows. The game needs a **32-bit ASIO driver** even on 64-bit Windows. Start with your interface at **48 kHz**.

1. Close Rocksmith. In Steam, right-click the game and select **Manage → Browse local files**.
2. Back up any existing files with the same names. Extract `avrt.dll`, `RS_ASIO.dll` and `RS_ASIO.ini` from the [Windows ZIP](https://github.com/BoterTom/RSASIOPlus/releases/download/v1.35/RSASIO-Plus-1.35-x86.zip) beside `Rocksmith2014.exe`.
3. In `Rocksmith.ini`, check that the existing `[Audio]` section has `ExclusiveMode=1` and `Win32UltraLowLatencyMode=1`.

### 2. Connect your guitar or bass

Launch the game once, then close it. The first launch can be silent. Open `RS_ASIO-log.txt` and copy the exact driver name listed under `AsioHelpers::FindDrivers`.

In **`RS_ASIO.ini`**, edit the existing sections below. Replace both occurrences of `Your ASIO Driver` with the name from the log.

```ini
[Asio.Output]
Driver=Your ASIO Driver
BaseChannel=0

[Asio.Input.0]
Driver=Your ASIO Driver
Channel=0
```

`Channel=0` selects the first physical input. Use `Channel=1` for the second. `BaseChannel=0` selects the first stereo output pair. Leave unused driver lines blank.

### 3. Check the signal

Restart Rocksmith, select **Real Tone Cable** for the instrument and open the tuner. If the tuner responds and you hear the guitar through your interface, ASIO is ready. For interface monitoring alone, you're done.

[Interface compatibility](UPSTREAM.md#audio-interfaces-reported-to-work-well) · [Device guides](docs/README.md) · [Full INI template](dist/RS_ASIO.ini)

## Streaming

Keep the ASIO output driver configured. In `RS_ASIO.ini`, set `Enable=1` under **`[Stream.Output]`** and leave `EnableWasapiOutputs=0` under `[Config]`. Restart the game after editing.

<details>
<summary><strong>Show the full [Stream.Output] configuration</strong></summary>

Keep your working input and output settings. Add this section once if it is missing. If it already exists, edit the existing lines.

```ini
[Stream.Output]
Enable=1
Type=WindowsAudio
Device=default
BufferMilliseconds=0
PeriodMilliseconds=0
VolumePercent=100
AdaptiveLatency=1
RawMode=0
Statistics=1
AutoReconnect=1
```

</details>

### USB headphones

Choose your headphones as the default Windows playback device and use `Device=default`. To leave your Windows default unchanged, set `Device=` to the headphones' exact playback name. The ASIO output stays active.

### OBS Studio

For a game-only track, use a virtual cable such as [VB-CABLE](https://vb-audio.com/Cable/). Send the game into the cable's **playback** side and record from its **recording** side.

| In | Select |
| --- | --- |
| RSASIO+ → `[Stream.Output]` | `Device=CABLE Input` |
| OBS → Sources → **Audio Input Capture** | **CABLE Output** |

Play a note and check the OBS meter. Listen through your ASIO interface and leave OBS monitoring off for this source to avoid an echo.

### Discord

1. In `RS_ASIO.ini`, set `Enable=1` and `Device=CABLE Input` under `[Stream.Output]` for [VB-CABLE](https://vb-audio.com/Cable/). Restart Rocksmith.
2. Join a voice channel in the Discord desktop app on Windows. Keep your usual microphone selected.
3. Click **Share Your Screen**, select the **Rocksmith 2014** game window or share the entire screen, enable sound and click **Go Live**.

[Streaming guide](docs/streaming/README.md) · [Buffer settings and diagnostics](RS_ASIO/RS_ASIO_STREAM_OUTPUT.md)

## Performance

With a 10 ms Windows audio period, RSASIO+ 1.35 can lower the Windows buffer target from **15 ms to 11.25 ms** and try **11 ms** when recent writes leave enough headroom. These figures cover the Windows buffer only. The game audio queue and hardware add their own delay. At matching sample rates, ASIO bypasses resampling.

<details>
<summary><strong>See the 1.2 vs 1.31 benchmarks</strong></summary>

| Processing time per block | 1.2 | 1.31 | Time saved |
| --- | ---: | ---: | ---: |
| Windows stereo FIR · 480 frames | 31.149 µs | 21.877 µs | 29.8% |
| ASIO Float32 · 48 kHz · 64 frames | 0.5635 µs | 0.5335 µs | 5.3% |
| ASIO Float32 · 44.1 kHz · 64 frames | 9.5848 µs | 5.5746 µs | 41.8% |
| ASIO Float32 · 96 kHz · 64 frames | 5.9872 µs | 2.9078 µs | 51.4% |

One optimized x86 run per version with a simulated 48 kHz game. The Windows test times the renderer. The ASIO test times the driver callback with streaming off. Small differences can reflect scheduling noise. Measuring the delay from guitar input to headphones requires a hardware loopback.

[All 16 measurements and test conditions](CHANGELOG.md#performance-measurements)

</details>

## Troubleshooting

| Symptom | First check |
| --- | --- |
| Driver missing from the log | Set `EnableLogging=1`, then confirm that the driver package includes 32-bit ASIO support. |
| The tuner gets no signal | Check `[Asio.Input.0]`, the physical input number and the **Real Tone Cable** setting. |
| ASIO works but the extra output is silent | Look for `WASAPI output started` in the log. Try the exact Windows playback device name. |
| Only the Windows stream crackles | Try `AdaptiveLatency=0` and `BufferMilliseconds=18` as a fixed starting point. |
| The interface also crackles | Raise the ASIO buffer one step in the driver's control panel. |
| Low notes stop registering | Check the log for `WARNING: ASIO input buffer size` and try the smaller block size it suggests. |

<details>
<summary><strong>Collect a diagnostic log or uninstall</strong></summary>

For one session, set `EnableLogging=1` and `EnableDebug=1` in `[Config]` and `Statistics=1` in `[Stream.Output]`. Close Rocksmith normally to write the summary. Restore `EnableDebug=0` for regular play.

To uninstall, close Rocksmith, remove the three installed files from the game folder and restore any backups and previous `Rocksmith.ini` settings.

</details>

---

[Source code](https://github.com/BoterTom/RSASIOPlus) · [Build and test](BUILD_AND_INSTALL_STREAM_OUTPUT.md) · [Changelog](CHANGELOG.md) · [Original contributors](https://github.com/mdias/rs_asio/graphs/contributors) · [MIT license](LICENSE)
