# Windows monitoring and streaming

Configure the ASIO output driver first. Enable the single [Stream.Output] section in [the annotated INI](../dist/RS_ASIO.ini). Select a separate Windows playback device or the playback side of a virtual cable. In recording software, select the recording side of that cable. Old Stream.Output2 entries are ignored.

The target includes one Windows period and a reserve for FIR lookahead, ASIO callback timing and jitter. BufferMilliseconds=0 selects a device-dependent target. Values from 5 through 500 ms set a manual target or adaptive ceiling, subject to the minimum reserve. With AdaptiveLatency=0 the target stays fixed, including in automatic mode.

During the first 45 seconds of each endpoint session, a continuous shortage raises the reserve once. After three stable seconds the reserve can decrease by about 1 ms every three seconds. A gap during gameplay requires 12 stable seconds before the first decrease and five seconds between further reductions. The clock controller moves the actual queue toward this target gradually. Logged depths describe software buffering, not input-to-speaker latency. Reconnection only covers Windows output.

In adaptive mode, the endpoint starts with up to 1.5 Windows audio periods of data. The fill level can grow after late wakeups. The software reserve includes FIR lookahead. At 48 kHz the 81-tap clock correction filter contributes 40 frames, or 0.83 ms.

After startup, three near-empty readings in a one-second window can add 0.25 ms of reserve. A playback gap raises the reserve by 0.5 ms. With AutoReconnect=1, Device=default follows the Windows default output.

For session statistics, set EnableLogging=1 and EnableDebug=1 in [Config] and Statistics=1 in [Stream.Output]. Leave EnableDebug=0 during normal play.
