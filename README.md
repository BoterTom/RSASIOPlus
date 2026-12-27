![RSASIO+ for Rocksmith 2014 Remastered. ASIO monitoring and Windows streaming.](docs/rsasio-plus.svg)

<p align="center">
  <a href="https://github.com/BoterTom/RSASIOPlus/releases/download/v1.31/RSASIO-Plus-1.31-x86.zip"><strong>Download v1.31 for Windows (x86)</strong></a>
  &nbsp; &middot; &nbsp; <a href="#quick-start">Quick start</a>
  &nbsp; &middot; &nbsp; <a href="#comparison-with-rs-asio">Compare editions</a>
  &nbsp; &middot; &nbsp; <a href="#measurements">Measurements</a>
  &nbsp; &middot; &nbsp; <a href="CHANGELOG.md">Changelog</a>
</p>

# RSASIO+

**Hear your guitar through your ASIO interface while OBS records the same game mix.** RSASIO+ adds a second route for the stereo output of **Rocksmith 2014 Edition - Remastered**. Send it to USB headphones, a Windows playback device or a virtual audio cable. Your ASIO output stays active.

This is an independent fork of [Micael Dias's RS ASIO](https://github.com/mdias/rs_asio). It keeps the original driver and channel settings. The extra Windows output is optional and starts disabled.

| You want to... | Listen through | Set in `[Stream.Output]` |
| --- | --- | --- |
| Play through your interface | Interface headphones or speakers | `Enable=0` |
| Listen on separate USB headphones | Windows playback device | `Enable=1` and `Device=default` if those headphones are the default |
| Record with OBS or share in Discord | Interface headphones | `Enable=1` and `Device=` set to the playback side of a virtual cable |

**New in [1.31](CHANGELOG.md)** · Adaptive Windows streaming can hold less queued audio on stable devices, recover smoothly from short packets and process stereo FIR blocks in 29.8% less time than 1.2. Your existing 1.2 settings still work.

## Quick start

**Upgrading from RSASIO+ 1.2?** Close the game, back up your files and replace both DLLs together. Keep your existing `RS_ASIO.ini`.

**Switching from the original RS ASIO?** Close the game, back up your current files and replace both DLLs from the [release ZIP](https://github.com/BoterTom/RSASIOPlus/releases/tag/v1.31). Keep your working driver and channel settings. Copy the [stream section](RS_ASIO/RS_ASIO_STREAM_OUTPUT.ini.example) into your INI once, then jump to [Choose your output](#3-choose-your-output).

### 1. Install the three files

1. Use the Steam edition of Rocksmith 2014 Remastered on Windows. Install the **32-bit ASIO driver** for your interface, even on 64-bit Windows. Start at 48 kHz if your interface supports it.
2. In Steam, right-click the game and choose **Manage > Browse local files**. Close the game and back up any existing files with the names listed below.
3. Download **[RSASIO-Plus-1.31-x86.zip](https://github.com/BoterTom/RSASIOPlus/releases/download/v1.31/RSASIO-Plus-1.31-x86.zip)** from the release assets. Extract the three files directly beside `Rocksmith2014.exe`.

| File | Purpose |
| --- | --- |
| `avrt.dll` | Loads RS ASIO when the game starts |
| `RS_ASIO.dll` | Handles ASIO routing and the optional Windows output |
| `RS_ASIO.ini` | Stores driver names, channels, buffering and logging settings |

### 2. Connect your instrument

Open **Rocksmith.ini** and check these entries under the existing `[Audio]` section.

```ini
[Audio]
ExclusiveMode=1
Win32UltraLowLatencyMode=1
```

Launch the game once and close it. The first launch discovers drivers. Audio may be silent until you select one. Open **RS_ASIO-log.txt** and find `AsioHelpers::FindDrivers`. Copy the driver name that appears below it, without the timestamp or `[INFO]` prefix.

In **RS_ASIO.ini**, edit the existing sections. Replace both example names with the exact name from your log. This example uses the first instrument input and the first stereo output pair on one interface.

```ini
[Asio.Output]
Driver=Your ASIO Driver
BaseChannel=0

[Asio.Input.0]
Driver=Your ASIO Driver
Channel=0
```

Channels start at zero. For the second physical input, use `Channel=1`. Leave the other `Driver=` fields empty unless you need a second player or a vocal microphone. Start the game, select **Real Tone Cable** for the instrument and check that you can hear and tune it.

### 3. Choose your output

For interface monitoring alone, you're done. For USB headphones or recording, edit the existing block in **RS_ASIO.ini** and restart the game.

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

- **Headphones:** use `default` or a unique part of the Windows playback device name. Exact names take priority over partial matches. An endpoint ID also works.
- **OBS or Discord:** set `Device` to the cable's playback endpoint, for example `CABLE output`. In OBS add an **Audio Input Capture** source and choose the recording endpoint, for example `CABLE Output`. In Discord choose that recording endpoint as the input or stream the game. A virtual cable must already be installed for this route. Virtual cable or default headphones will be picked up by discord screenshare.
- **Check the result:** look for `WASAPI output started` in the log. If you hear an echo, turn off duplicate monitoring in your recording software. For timing-sensitive playing, listen directly through the ASIO interface.

> [!IMPORTANT]
> Keep the ASIO output driver configured. The Windows stream receives a copy of the game mix before conversion to the ASIO device format. Leave `EnableWasapiOutputs=0` for this setup. Put INI comments on separate lines.

## Comparison with RS ASIO

The baseline is [mdias/rs_asio at 3538497](https://github.com/mdias/rs_asio/commit/3538497e6c193ebabdb31bee17766dd6e371e02a). Both editions support ASIO input and output, driver/host/custom block sizes and optional 44.1 kHz operation.

| Capability | Original RS ASIO | RSASIO+ 1.31 |
| --- | --- | --- |
| Monitor through ASIO while recording | [External routing or hardware loopback](https://github.com/mdias/rs_asio/blob/3538497e6c193ebabdb31bee17766dd6e371e02a/docs/streaming/README.md) | Built-in copy to one Windows playback endpoint |
| Separate USB headphones | Select Windows output or route externally | Keep ASIO active and choose the headphones by name |
| Buffer control for the extra output | No built-in Windows mirror | Automatic sizing, manual ceiling or fixed target |
| Independent device clocks | Handled by the external routing setup | Queue feedback, optional hardware clock estimates and a variable-length Kaiser resampler |
| Windows stream recovery | Depends on external routing | Follows the default device and retries after 250 ms to 4 s |
| Diagnostics | Driver enumeration and setup logs | Driver list, optional debug trace and session statistics |

### Other changes in this fork

- **Audio callback:** the game queues completed blocks in a bounded stereo ring buffer as soon as it releases them. A separate worker handles Windows playback. Batch reads reduce synchronization work in the render loop.
- **Audio integrity:** missing playback blocks produce silence instead of replaying stale audio. Integer PCM gain retains fractional percentages, and widening conversions clear unused low bits.
- **Stability:** corrected COM device releases and virtual memory cleanup. The ASIO callback can publish new input while the game reads its previous capture packet.
- **Control:** disable logging or enable detailed diagnostics independently. The normal log still lists installed ASIO drivers. [See the full configuration](dist/RS_ASIO.ini).

## Measurements

**Windows buffering.** With a 10 ms engine period and enough capacity, the adaptive fill target can now fall from 15 to 13.75 to **12.5 ms** after stable playback. The source reserve is separate. It already accounts for the filter's 40 frames of lookahead at 48 kHz.

**Filter delay.** The fixed 96 → 48 kHz filter now adds **0.625 ms**, down from 0.667 ms in 1.2. ASIO at matching rates bypasses the filter.

### Processing time per block

| Path · game / driver format | Frames | 1.2 | 1.31 | Time saved |
| --- | ---: | ---: | ---: | ---: |
| Windows · dynamic FIR | 480 | 31.149 µs | 21.877 µs | 29.8% |
| Windows · direct | 480 | 0.288 µs | 0.286 µs | 0.7% |
| ASIO 48 kHz · Float32 / Float32 | 64 | 0.5635 µs | 0.5335 µs | 5.3% |
| ASIO 44.1 kHz · Float32 / Float32 | 64 | 9.5848 µs | 5.5746 µs | 41.8% |
| ASIO 96 kHz · Float32 / Float32 | 64 | 5.9872 µs | 2.9078 µs | 51.4% |

One optimized x86 run per version with a simulated 48 kHz game. The Windows rows cover the renderer alone. ASIO rows cover the driver callback with streaming off. Small differences can reflect scheduling noise. Measuring end-to-end latency requires a hardware loopback.

[All 16 measurements, test conditions and recovery results](CHANGELOG.md#performance-measurements)

## Tuning and troubleshooting

| Symptom | What to check |
| --- | --- |
| No driver appears | Set `EnableLogging=1`, check that the driver includes 32-bit support and consult the [interface list](UPSTREAM.md#audio-interfaces-reported-to-work-well). |
| Game audio works but the stream is silent | Check `[Asio.Output]`, `Enable=1` under `[Stream.Output]`, and the Windows device name. Try a different endpoint if ASIO holds the same device exclusively. |
| Only the Windows stream crackles | Try `AdaptiveLatency=0` and `BufferMilliseconds=18` as a fixed starting point. Increase gradually if the log still reports underruns. |
| The ASIO output also crackles | Raise the block size one step in the ASIO driver panel. Keep `BufferSizeMode=driver` while testing. |
| Unsure which build loaded | The startup log shows `RSASIO+ 1.31`. The upstream compatibility version is `0.7.5`. |

<details>
<summary><strong>How automatic buffering responds to interruptions</strong></summary>

With `BufferMilliseconds=0`, the target depends on the Windows period, ASIO block size, sample rate and filter lookahead. Each session starts with a fresh calculation.

Adaptive mode starts with up to 1.5 Windows periods in the endpoint. After the first 45 seconds and at least 15 quiet seconds, it can step down to 1.25 periods when the device supports it. Late wakeups can raise the target again.

The source reserve follows its own schedule. During startup it can decrease after three stable seconds. After a playback gap, it waits 12 stable seconds and then steps down every five seconds. A short packet can preserve playback when Windows already has enough audio queued.

For one diagnostic session, set `EnableLogging=1` and `EnableDebug=1` under `[Config]`, plus `Statistics=1` under `[Stream.Output]`. Close the game to see the final queue depths, clock correction, underruns, short packets and dropped frames. [Detailed stream settings](RS_ASIO/RS_ASIO_STREAM_OUTPUT.md)

</details>

<details>
<summary><strong>How to uninstall</strong></summary>

Close Rocksmith. Remove the three files installed from the ZIP and restore the copies you backed up. Restore your previous Rocksmith.ini values if you changed them.

</details>

## Source and credits

[Build and test](BUILD_AND_INSTALL_STREAM_OUTPUT.md) &middot; [Release notes](CHANGELOG.md) &middot; [Original documentation](UPSTREAM.md) &middot; [MIT license](LICENSE)

Thanks to **Micael Dias** and the [RS ASIO contributors](https://github.com/mdias/rs_asio/graphs/contributors) for the original project. RSASIO+ is maintained independently.
