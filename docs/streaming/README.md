# Stream Rocksmith 2014 with ASIO

Use your interface for low-latency monitoring and send one stereo copy of the game's audio to a Windows playback device. Listen on USB headphones, record the game in OBS Studio or share it with friends on Discord.

[ASIO setup](../../README.md#quick-start) · [USB headphones](#usb-headphones) · [OBS Studio](#obs-studio) · [Discord screen sharing](#discord) · [Troubleshooting](#troubleshooting)

## Enable the Windows output

First get sound through the ASIO interface. Keep its driver name in `[Asio.Output]`. RSASIO+ creates the extra stream inside the ASIO playback client, so clearing the driver name stops that stream too.

1. Close Rocksmith and back up `RS_ASIO.ini`.
2. Under `[Config]`, keep `EnableAsio=1` and `EnableWasapiOutputs=0`. The latter controls the playback devices the game sees. The stereo copy has its own switch.
3. In the existing `[Stream.Output]` section, set `Enable=1` and choose a playback device below. If the section is missing, add it once.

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

Restart Rocksmith after changing the INI. With logging enabled, look for `WASAPI output started` in `RS_ASIO-log.txt`.

## USB headphones

If your headphones are the default Windows playback device, use `Device=default`. Otherwise copy their playback name into `Device=`. A unique part of the name also works. If several devices match, use the full name or Windows endpoint ID.

With `AutoReconnect=1`, the default route follows changes to the Windows default playback device. A named route keeps targeting the selected device. The ASIO driver still handles your instrument and its own outputs.

## OBS Studio

Choose one of these routes to avoid recording the game twice.

### Record only the game

Use a virtual audio cable such as [VB-CABLE](https://vb-audio.com/Cable/). Its two endpoints have opposite roles. Audio enters the cable through the Windows playback device and leaves it through the recording device.

| Signal path | Setting |
| --- | --- |
| Rocksmith → RSASIO+ | Keep your ASIO interface in `[Asio.Output]` |
| RSASIO+ → VB-CABLE | Under `[Stream.Output]`, set `Device=CABLE Input` |
| VB-CABLE → OBS | In **Sources**, add **Audio Input Capture** and select **CABLE Output** |
| Your instrument → your ears | Listen through the ASIO interface and leave OBS monitoring off for this source |

Keep the Windows default output on your speakers or headphones so unrelated desktop sounds stay out of the cable. For a game-only recording, exclude other desktop sources from the mix. Add your microphone as a separate OBS source if needed.

### Record what you hear on USB headphones

Send the Windows copy to your headphones. In OBS, add **Audio Output Capture** and choose that same playback device. Other audio playing through the device can also enter the recording. If OBS already captures it through Desktop Audio, use only one capture source.

Play a note, check the meter and listen to a short recording. See [OBS audio sources](https://obsproject.com/kb/audio-sources) for the difference between input and output capture.

## Discord

### Share Rocksmith with game audio and your microphone

1. Install [VB-CABLE](https://vb-audio.com/Cable/) on Windows and close Rocksmith.
2. In `RS_ASIO.ini`, edit these two lines in the existing `[Stream.Output]` section. Keep your interface driver selected under `[Asio.Output]`.

   ```ini
   [Stream.Output]
   Enable=1
   Device=CABLE Input
   ```

3. Save the file and launch Rocksmith. Listen through your ASIO interface.
4. Open the Discord desktop app and join a voice channel or call. Leave your usual microphone selected under **User Settings → Voice & Video**.
5. Click **Share Your Screen**, choose **Rocksmith 2014** under **Applications**, turn on sound and click **Go Live**.

## Troubleshooting

| What you hear | What to check |
| --- | --- |
| Silence in both outputs | Restore the [ASIO setup](../../README.md#quick-start) first. Check that the 32-bit driver appears under `AsioHelpers::FindDrivers`. |
| Interface works, stream is silent | Check the selected playback device and the startup log. If the ASIO driver has exclusive use of that device, try a separate endpoint. |
| Multiple devices match the name | Use the complete playback name. For duplicate names use the endpoint ID. |
| OBS meter stays flat | With a cable, capture the recording side using **Audio Input Capture**. With headphones, capture the playback device using **Audio Output Capture**. |
| Echo or doubling | Check for duplicate global and scene sources. Turn off duplicate monitoring. |
| Only the Windows copy crackles | Try `AdaptiveLatency=0` and `BufferMilliseconds=18` as a fixed starting point. Increase gradually if necessary. |

For a diagnostic run, enable `EnableLogging=1` and `EnableDebug=1` under `[Config]`, plus `Statistics=1` under `[Stream.Output]`. Close the game normally to write the summary. Restore `EnableDebug=0` after testing.

[Adaptive buffering and log fields](../../RS_ASIO/RS_ASIO_STREAM_OUTPUT.md) · [Complete INI](../../dist/RS_ASIO.ini) · [Interface compatibility](../../UPSTREAM.md#audio-interfaces-reported-to-work-well)
