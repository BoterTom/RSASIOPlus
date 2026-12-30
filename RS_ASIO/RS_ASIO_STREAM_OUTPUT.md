# Windows monitoring and streaming

Keep the ASIO output driver configured. Set `Enable=1` under `[Stream.Output]` in [RS_ASIO.ini](../dist/RS_ASIO.ini). Select a separate Windows playback device or the playback side of a virtual cable. In recording software, choose the recording side of that cable. There is one Windows stream. Old `Stream.Output2` entries are ignored.

## Choosing a buffer

Start with `BufferMilliseconds=0`, `PeriodMilliseconds=0` and `AdaptiveLatency=1`. The Windows audio engine sets the available period. The ASIO block size, sample rate and required filter lookahead determine how much source audio to keep.

- **Windows fill** starts at up to 1.5 engine periods, limited by device capacity. On eligible devices the target falls by up to one eighth of a period per step, down to 1.1 periods. With a 10 ms period the targets are 15, 13.75, 12.5, 11.25 and 11 ms. Repeated late wakeups can raise the target again.
- **Source reserve** includes FIR lookahead. At nominal 48 kHz the 81-tap clock correction filter needs 40 frames, or 0.83 ms. During startup the stream can briefly keep up to one extra period, capped at 10 ms, in case Windows immediately asks for more audio.
- **Manual control** accepts `BufferMilliseconds` from 5 to 500 ms. This sets the adaptive ceiling or the fixed target for one engine period plus the source reserve, subject to a minimum safe reserve. Use `AdaptiveLatency=0` for a fixed target.

## Adaptive latency in 1.35

The second successful volume setting on the same ASIO input starts a five-second stability check. Any volume value works. If the game skips this step or input volume control is disabled, the stream can start reducing its targets after 15 seconds of stable audio. This works independently of logging.

The controller lowers the source reserve first, then the Windows fill. Only one target can fall at a time, with at least five seconds between regular reductions. Source shortages and Windows timing have separate checks. A single low source warning or short packet requires half a second of recovery. Repeated source warnings postpone a regular reduction. A real underrun, overflow or pressure on the current Windows buffer restarts the stability check.

The stream measures the interval between successful writes, the change in Windows padding since the last write and the cost of preparing the next packet. It uses the greater of the elapsed interval and the estimated consumption time plus rendering time. The same render cost is counted only once. A rolling window tracks peak demand and the share of writes that would leave little headroom.

With a 10 ms period, 11.25 ms is a useful target. The last step to 11 ms saves another 0.25 ms. It requires at least 99% of recent writes to leave the full guard and enough margin for the peak. If the device needs more headroom, staying at 12.5 ms is normal.

## Recovery

When the source is briefly short of audio, the stream can send a smaller packet if Windows has enough queued audio for the next pass. With a 480-frame period and a 528-frame fill target, at most 18 frames can wait. At least 510 frames stay queued. Recent demand can tighten this limit. Rate correction replenishes the queue while playback continues. If the source runs out, the stream fades out and back in.

Until the first reduction, a new source underrun adds about 1 ms of reserve. After that it adds about 0.5 ms. A continuous gap counts once. The configured ceiling still applies. An isolated near miss or short write does not add reserve. Repeated near misses or separate short writes can add about 0.25 ms, subject to a cooldown. During playback the last preventive increase can be reversed after two quiet seconds if no actual dropout or endpoint pressure intervened.

Repeated pressure, empty Windows padding or a dropout just after a reduction can trigger a return to the previous level. The minimum also has extra protection against repeated short writes and a sustained loss of margin. The controller rebuilds the buffer in small steps from spare audio. It temporarily increases the source target during refill so devices running at the same speed can recover. Failed reductions have retry delays of 15, 30 and then 60 seconds. These apply to the failed level during the current connection.

With `AutoReconnect=1`, `Device=default` follows the Windows default playback device. Reconnection covers Windows output only.

## Reading the log

For one session, set `EnableLogging=1` and `EnableDebug=1` in `[Config]` and `Statistics=1` in `[Stream.Output]`. Close Rocksmith normally to flush the summary. Restore `EnableDebug=0` for regular play.

- **ASIO input volume hint** and **first adaptive reduction** show elapsed milliseconds from stream start. The summary identifies the fallback when no input hint arrived. Startup normally ends at the first reduction. A device already at both minimums enters playback after the stability check. Fixed mode skips these checks.
- **Underrun events/frames** count source exhaustion. **Deferred packets** count short writes where the stream could wait for more audio. **Empty padding reads** count observations of zero frames already queued in Windows. These counters describe different conditions.
- **Endpoint + source queue** estimates software buffering after each write. Compare the playback averages and p95/p99 across runs. Startup, playback and session summaries show the minimum, mean, maximum and percentiles. The session summary pools both phases. Percentiles use 0.1 ms bins through 50 ms and 1 ms bins up to 1000 ms. Hardware and downstream processing can add further latency.
- **Steady** reports the combined software queue for writes after both targets have stayed unchanged for 10 seconds in playback. It can include several stable levels. Use **playback** for comparisons with older logs.
- **Windows target** lists time spent at each fill level and the first time it held for 10 seconds with an unchanged reserve. Times are relative to stream start. A value of -1 means the condition was never met. **First Windows fill floor** records the first full write at the minimum. A single full write does not establish stability.
- **Write intervals p95/p99/max** use successful writes only. **Mean consumption** uses changes in padding on valid reads with audio remaining. Per-device statistics restart on reconnect.
- **Reductions reserve/fill** counts decreases. **Insufficient margin** means a proposed lower level needs more headroom. **Endpoint pressure** concerns the current level. **Retry hold** counts writes waiting to retry a failed step. **Failed steps/rollbacks completed** counts requests to return to the previous level and the full writes that complete those returns.
- **Target** covers one Windows period plus the source reserve. **Final endpoint + source queue** shows the last write only.
- **Clock drift** uses the Windows device position when available. Queue feedback continues to work on its own if timing data is unreliable.
