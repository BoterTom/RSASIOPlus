# Windows monitoring and streaming

Keep the ASIO output driver configured. Set `Enable=1` under `[Stream.Output]` in [RS_ASIO.ini](../dist/RS_ASIO.ini). Select a separate Windows playback device or the playback side of a virtual cable. In recording software, choose the recording side of that cable. There is one Windows stream. Old `Stream.Output2` entries are ignored.

## Choosing a buffer

Start with `BufferMilliseconds=0`, `PeriodMilliseconds=0` and `AdaptiveLatency=1`. The Windows audio engine sets the available period. The ASIO block size, sample rate and required filter lookahead determine how much source audio to keep.

- **Windows fill** starts at up to 1.5 engine periods, limited by device capacity. After 45 seconds and at least 15 quiet seconds, the target can decrease in steps of one eighth of a period to 1.25 periods on eligible devices. Late wakeups can raise it again. For a 10 ms period the downward steps are 15, 13.75 and 12.5 ms.
- **Source reserve** includes FIR lookahead. At nominal 48 kHz the 81-tap clock correction filter needs 40 frames, or 0.83 ms. During startup the stream can briefly keep up to one extra period, capped at 10 ms, in case Windows immediately asks for more audio.
- **Manual control** accepts `BufferMilliseconds` from 5 to 500 ms. This sets the adaptive ceiling or the fixed target for one engine period plus the source reserve, subject to a minimum safe reserve. Use `AdaptiveLatency=0` for a fixed target.

## Recovery

When the source is briefly short of audio, the stream can send a smaller packet if Windows has enough queued audio for the next pass. Rate correction replenishes the queue while playback continues. If the source runs out, the stream fades out and back in.

During the first 45 seconds, a continuous shortage raises the reserve once. After three stable seconds the reserve can decrease by about 1 ms every three seconds. During gameplay, three near-empty readings or two separate short-packet episodes within a second can add about 0.25 ms, subject to a cooldown. A gap can add 0.5 ms. After a gap the controller waits 12 stable seconds before reducing the reserve, then five seconds between reductions.

With `AutoReconnect=1`, `Device=default` follows the Windows default playback device. Reconnection covers Windows output only.

## Reading the log

For one session, set `EnableLogging=1` and `EnableDebug=1` in `[Config]` and `Statistics=1` in `[Stream.Output]`. Close Rocksmith normally to flush the summary. Restore `EnableDebug=0` for regular play.

- **Underrun events/frames** count source exhaustion. **Deferred packets** count short writes where the stream could wait for more audio. **Empty padding reads** count observations of zero frames already queued in Windows. These counters describe different conditions.
- **Target** covers one Windows period plus the source reserve. **Final endpoint + source queue** estimates the duration of audio queued on both sides after the last write. Hardware and downstream processing can add further latency.
- **Clock drift** uses the Windows device position when available. Queue feedback continues to work on its own if timing data is unreliable.
