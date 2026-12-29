# Windows monitoring and streaming

Keep the ASIO output driver configured. Set `Enable=1` under `[Stream.Output]` in [RS_ASIO.ini](../dist/RS_ASIO.ini). Select a separate Windows playback device or the playback side of a virtual cable. In recording software, choose the recording side of that cable. There is one Windows stream. Old `Stream.Output2` entries are ignored.

## Choosing a buffer

Start with `BufferMilliseconds=0`, `PeriodMilliseconds=0` and `AdaptiveLatency=1`. The Windows audio engine sets the available period. The ASIO block size, sample rate and required filter lookahead determine how much source audio to keep.

- **Windows fill** starts at up to 1.5 engine periods, limited by device capacity. On eligible devices the target falls by up to one eighth of a period per step, down to 1.1 periods. With a 10 ms period the targets are 15, 13.75, 12.5, 11.25 and 11 ms. Repeated late wakeups can raise the target again.
- **Source reserve** includes FIR lookahead. At nominal 48 kHz the 81-tap clock correction filter needs 40 frames, or 0.83 ms. During startup the stream can briefly keep up to one extra period, capped at 10 ms, in case Windows immediately asks for more audio.
- **Manual control** accepts `BufferMilliseconds` from 5 to 500 ms. This sets the adaptive ceiling or the fixed target for one engine period plus the source reserve, subject to a minimum safe reserve. Use `AdaptiveLatency=0` for a fixed target.

## Adaptive latency in 1.33

The second successful volume setting on the same ASIO input starts a five-second stability check. Any volume value works. If the game skips this step or input volume control is disabled, the stream can start reducing its targets after 15 seconds of stable audio. This works independently of logging.

The controller reduces one target at a time, starting with the source reserve and then the Windows fill. Regular reductions are at least five seconds apart. A single minor timing warning or short packet requires half a second of recovery. Two warnings in the last five seconds postpone the next regular reduction until the older warning leaves the window. A real underrun, overflow, or wake late enough to exhaust the proposed fill restarts the stability check. Later volume changes do not restart it.

## Recovery

When the source is briefly short of audio, the stream can send a smaller packet if Windows has enough queued audio for the next pass. At a 480-frame period and a 528-frame fill target, up to 18 frames can wait for the next packet. At least 510 frames stay queued. Rate correction replenishes the queue while playback continues. If the source runs out, the stream fades out and back in.

Until the first reduction, a new source underrun adds about 1 ms of reserve. After that it adds about 0.5 ms. A continuous gap counts once. The configured ceiling still applies. An isolated near miss or short write does not add reserve. Repeated near misses or separate short writes can add about 0.25 ms, subject to a cooldown. During playback the last preventive increase can be reversed after two quiet seconds if no actual dropout or endpoint pressure intervened.

With `AutoReconnect=1`, `Device=default` follows the Windows default playback device. Reconnection covers Windows output only.

## Reading the log

For one session, set `EnableLogging=1` and `EnableDebug=1` in `[Config]` and `Statistics=1` in `[Stream.Output]`. Close Rocksmith normally to flush the summary. Restore `EnableDebug=0` for regular play.

- **ASIO input volume hint** and **first adaptive reduction** show elapsed milliseconds from stream start. The summary identifies the fallback when no input hint arrived. Startup ends at the first reduction. Fixed mode skips these checks.
- **Underrun events/frames** count source exhaustion. **Deferred packets** count short writes where the stream could wait for more audio. **Empty padding reads** count observations of zero frames already queued in Windows. These counters describe different conditions.
- **Endpoint + source queue** estimates software buffering after each write. Compare the playback averages and p95/p99 across runs. Startup, playback and session summaries show the minimum, mean, maximum and percentiles. The session summary pools both phases. Percentiles use 0.1 ms bins through 50 ms and 1 ms bins up to 1000 ms. Hardware and downstream processing can add further latency.
- **Reductions reserve/fill** counts target decreases. **Holds** counts writes by the main reason for waiting. Wake jitter is a small timing warning. Endpoint pressure means low padding or a wake that could exhaust the next target. Settling means a recent warning still delays a reduction. **First Windows fill floor** records elapsed time to the first full write at the minimum target.
- **Target** covers one Windows period plus the source reserve. **Final endpoint + source queue** shows the last write only.
- **Clock drift** uses the Windows device position when available. Queue feedback continues to work on its own if timing data is unreliable.
