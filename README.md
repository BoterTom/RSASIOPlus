![RSASIO+ for Rocksmith 2014 Remastered. ASIO monitoring and Windows streaming.](docs/rsasio-plus.svg)

<p align="center">
  <a href="https://github.com/BoterTom/RSASIOPlus/releases/download/v1.02/RSASIO-Plus-1.02-x86.zip"><strong>Download v1.02 for Windows (x86)</strong></a>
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

## Quick start

**Already using RS ASIO?** Close the game, back up your current files and replace both DLLs from the [release ZIP](https://github.com/BoterTom/RSASIOPlus/releases/tag/v1.02). Keep your working driver and channel settings. Copy the [stream section](RS_ASIO/RS_ASIO_STREAM_OUTPUT.ini.example) into your INI once, then jump to [Choose your output](#3-choose-your-output).

### 1. Install the three files

1. Use the Steam edition of Rocksmith 2014 Remastered on Windows. Install the **32-bit ASIO driver** for your interface, even on 64-bit Windows. Start at 48 kHz if your interface supports it.
2. In Steam, right-click the game and choose **Manage > Browse local files**. Close the game and back up any existing files with the names listed below.
3. Download **[RSASIO-Plus-1.02-x86.zip](https://github.com/BoterTom/RSASIOPlus/releases/download/v1.02/RSASIO-Plus-1.02-x86.zip)** from the release assets. Extract the three files directly beside `Rocksmith2014.exe`.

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

- **Headphones:** use `default` or a unique part of the Windows playback device name. The first matching device wins.
- **OBS or Discord:** set `Device` to the cable's playback endpoint, for example `CABLE Input`. In OBS add an **Audio Input Capture** source and choose the recording endpoint, for example `CABLE Output`. In Discord choose that recording endpoint as the input. A virtual cable must already be installed for this route.
- **Check the result:** look for `WASAPI output started` in the log. If you hear an echo, turn off duplicate monitoring in your recording software. For timing-sensitive playing, listen directly through the ASIO interface.

> [!IMPORTANT]
> Keep the ASIO output driver configured. The Windows stream copies the processed game mix from that output. Leave `EnableWasapiOutputs=0` for this setup. Put INI comments on separate lines.

## Comparison with RS ASIO

The baseline is [mdias/rs_asio at 3538497](https://github.com/mdias/rs_asio/commit/3538497e6c193ebabdb31bee17766dd6e371e02a). Both editions support ASIO input and output, driver/host/custom block sizes and optional 44.1 kHz operation.

| Capability | Original RS ASIO | RSASIO+ 1.02 |
| --- | --- | --- |
| Monitor through ASIO while recording | [External routing or hardware loopback](https://github.com/mdias/rs_asio/blob/3538497e6c193ebabdb31bee17766dd6e371e02a/docs/streaming/README.md) | Built-in copy to one Windows playback endpoint |
| Separate USB headphones | Select Windows output or route externally | Keep ASIO active and choose the headphones by name |
| Buffer control for the extra output | No built-in Windows mirror | Automatic sizing, manual ceiling or fixed target |
| Independent device clocks | Handled by the external routing setup | Queue feedback and a 129-tap stereo resampler |
| Windows stream recovery | Depends on external routing | Optional reconnection every 1.5 seconds |
| Diagnostics | Driver enumeration and setup logs | Driver list, optional debug trace and session statistics |

### Other changes in this fork

- **Audio callback:** the ASIO producer writes to a bounded stereo ring buffer. A separate worker handles Windows playback. Batch reads reduce synchronization work in the render loop.
- **Audio integrity:** missing playback blocks produce silence instead of replaying stale audio. Integer PCM gain retains fractional percentages, and widening conversions clear unused low bits.
- **Stability:** corrected COM device releases and virtual memory cleanup. Buffer notifications and capture timestamps now share the same lock.
- **Control:** disable logging or enable detailed diagnostics independently. The normal log still lists installed ASIO drivers. [See the full configuration](dist/RS_ASIO.ini).

## Measurements

The original project has no equivalent built-in Windows mirror to benchmark. The following measurements compare **two RSASIO+ builds** on one setup with a 48 kHz source, 64-frame ASIO blocks and a 10 ms WASAPI period.

| Windows stream metric | 1.01 | 1.02 |
| --- | ---: | ---: |
| Stream duration | 8 min 02 s | 16 min 28 s |
| Starting queue target | 14.69 ms | 12.65 ms |
| Final queue target | 12.69 ms | 12.15 ms |
| Mean software reserve after rendering | 3.11 ms | 2.19 ms |
| Underrun events / affected frames | 1 / 128 | 3 / 273 |
| Frames dropped / discarded | 0 / 0 | 0 / 0 |

The mean reserve fell by **0.91 ms (29%)** using unrounded log values. Underrun frames per minute rose slightly from **15.9 to 16.6**. The sessions differed in duration and workload. These logs measure queued audio only. They cannot establish an improvement in instrument-to-headphone latency or native ASIO performance over upstream.

## Tuning and troubleshooting

| Symptom | What to check |
| --- | --- |
| No driver appears | Set `EnableLogging=1`, check that the driver includes 32-bit support and consult the [interface list](UPSTREAM.md#audio-interfaces-reported-to-work-well). |
| Game audio works but the stream is silent | Check `[Asio.Output]`, `Enable=1` under `[Stream.Output]`, and the Windows device name. Try a different endpoint if ASIO holds the same device exclusively. |
| Only the Windows stream crackles | Try `AdaptiveLatency=0` and `BufferMilliseconds=18` as a fixed starting point. Increase gradually if the log still reports underruns. |
| The ASIO output also crackles | Raise the block size one step in the ASIO driver panel. Keep `BufferSizeMode=driver` while testing. |
| Unsure which build loaded | The 1.02 DLL logs `RSIO+ 1.02`, its original build label. The upstream compatibility version is `0.7.5`. |

<details>
<summary><strong>How automatic buffering responds to interruptions</strong></summary>

With `BufferMilliseconds=0`, the starting target depends on the endpoint period, ASIO block size, sample rate and filter lookahead. The reserve covers the next render request and timing variation. One continuous shortage triggers one increase.

During the first 45 seconds, the target can decrease after three stable seconds. After a later interruption, it waits 12 stable seconds and then steps down every five seconds. The actual queue follows gradually. Each new stream starts with a fresh calculation.

Set `Statistics=1` and `EnableLogging=1`, then close the game to see the final target, minimum and average reserve, clock correction, underruns and dropped frames. [Detailed stream settings](RS_ASIO/RS_ASIO_STREAM_OUTPUT.md)

</details>

<details>
<summary><strong>How to uninstall</strong></summary>

Close Rocksmith. Remove the three files installed from the ZIP and restore the copies you backed up. Restore your previous Rocksmith.ini values if you changed them.

</details>

## Source and credits

[Build and test](BUILD_AND_INSTALL_STREAM_OUTPUT.md) &middot; [Release notes](CHANGELOG.md) &middot; [Original documentation](UPSTREAM.md) &middot; [MIT license](LICENSE)

Thanks to **Micael Dias** and the [RS ASIO contributors](https://github.com/mdias/rs_asio/graphs/contributors) for the original project. RSASIO+ is maintained independently.
