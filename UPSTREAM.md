# RSASIO+ compatibility guide

Use this reference to check whether your ASIO driver can work with **Rocksmith 2014 Edition – Remastered** and to find settings reported by other players. The setup advice covers **RSASIO+ 1.35**. The [device list](#audio-interfaces-reported-to-work-well) comes from the original [RS ASIO project](https://github.com/mdias/rs_asio).

[Quick start](README.md#quick-start) · [Interface list](#audio-interfaces-reported-to-work-well) · [Sample rates](#native-441-khz-sample-rate) · [Streaming](docs/streaming/README.md) · [Known issues](#known-issues)

## How to use

Start with the Steam edition on Windows. Rocksmith is a 32-bit application, so your ASIO driver needs a **32-bit component**, even on 64-bit Windows.

1. Close the game. In Steam, choose **Manage → Browse local files**. Back up your current DLLs and INI files.
2. Download the Windows x86 ZIP from [RSASIO+ releases](https://github.com/BoterTom/RSASIOPlus/releases/latest). Place `avrt.dll`, `RS_ASIO.dll` and `RS_ASIO.ini` beside `Rocksmith2014.exe`.
3. In the existing `[Audio]` section of `Rocksmith.ini`, check `ExclusiveMode=1` and `Win32UltraLowLatencyMode=1`. Follow the [configuration steps](#basic-configuration-guide) below.

### Basic configuration guide

1. Leave `EnableLogging=1` in `RS_ASIO.ini`. Start Rocksmith once, close it and open `RS_ASIO-log.txt` in the game folder. Find the driver names below `AsioHelpers::FindDrivers`.
2. For one guitar and stereo playback through the same interface, copy the exact driver name into `Driver=` under both `[Asio.Output]` and `[Asio.Input.0]`. Leave unused driver lines blank. The [INI template](dist/RS_ASIO.ini) shows all available sections.
3. Set `BaseChannel=0` for the first stereo pair. Under `[Asio.Input.0]`, use `Channel=0` for the first input or `Channel=1` for the second.
4. Restart the game and choose [Real Tone Cable](https://github.com/mdias/rs_asio/issues/275#issuecomment-1120386256) for your instrument. Disable NoCableLauncher and similar input replacements while testing.

Start with **48 kHz** and `BufferSizeMode=driver`. Adjust the buffer in the interface's control panel with the game closed. If you hear crackling, raise it one supported step. Once playback is stable, try a smaller buffer. Change one setting per run so you can tell which change helped.

| Setting in `[Asio]` | What it controls |
| --- | --- |
| `BufferSizeMode=driver` | Uses the buffer the ASIO driver reports. |
| `BufferSizeMode=host` | Requests a supported size close to the game's requested duration. |
| `BufferSizeMode=custom` | Requests the frame count in `CustomBufferSize`. Choose a size the driver supports. |
| `ResamplingMode=Auto` | Tries to match the game rate and can convert at the current driver rate if the switch fails. |
| `ResamplingMode=Always` | Keeps the driver's current rate when available and converts if the rates differ. |
| `ResamplingMode=Disabled` | Requires the driver to run at the game rate. |

#### Native 44.1 kHz sample rate

If your interface runs at 44.1 kHz, first try the default 48 kHz game rate with `ResamplingMode=Auto`. To run the game itself at 44.1 kHz, change the existing `GameSampleRate44100` entry to `1` under `[Config]` in `RS_ASIO.ini` and set the interface to 44.1 kHz. Set the entry back to `0` for 48 kHz.

The September 2022 and December 2024 Learn & Play builds include code paths for this option. The original project reported a runtime test on the September build and a code check only on Learn & Play. Earlier builds keep 48 kHz. Check the log for `GameSampleRate: PATCHED` to confirm activation. Cabinet impulse responses are converted as they load.

44.1 kHz is the only alternative game rate. An ASIO interface running at a higher rate can use conversion while the game keeps its normal rate for note detection.

### Streaming while using RS ASIO

Keep your driver selected under `[Asio.Output]`. Enable `[Stream.Output]` to send a stereo copy of the game mix to one Windows playback device while monitoring through ASIO.

[USB headphones](docs/streaming/README.md#usb-headphones) · [OBS Studio](docs/streaming/README.md#obs-studio) · [Discord screen sharing](docs/streaming/README.md#discord) · [Buffering and diagnostics](RS_ASIO/RS_ASIO_STREAM_OUTPUT.md)

### How to remove/uninstall

Close Rocksmith. Remove the three files installed from the ZIP, restore any files you backed up and revert changes to `Rocksmith.ini`.

### Using RS ASIO on Linux

The [WineASIO discussion](https://github.com/mdias/rs_asio/issues/99) and [archived Ubuntu 12.04 instructions](docs/linux/ubuntu_1204_lts.md) document community experiments with the original project. Compatibility of the extra Windows output under Wine or Proton remains unverified.

## Audio interfaces reported to work well

The 182 entries below preserve the [upstream interface reports](https://github.com/mdias/rs_asio/blob/3538497e6c193ebabdb31bee17766dd6e371e02a/README.md#audio-interfaces-reported-to-work-well), including virtual drivers. The links describe specific setups and may refer to older software. A listing does not establish that a particular driver version, buffer size or Windows streaming setup has been tested with RSASIO+ 1.35.

Expand the group for your manufacturer. Use the linked notes to identify channels and driver quirks, then apply the relevant settings to your current INI.

<details>
<summary><strong>A–E</strong> · 38 entries</summary>

- [Alesis Core 1](https://github.com/mdias/rs_asio/issues/115)
- [Antelope Audio Zen Go](https://github.com/mdias/rs_asio/issues/294#issuecomment-2212061137)
- [Antelope Audio Zen Tour](https://github.com/mdias/rs_asio/issues/294)
- [Arturia AudioFuse](https://github.com/mdias/rs_asio/issues/114)
- [Arturia MiniFuse 1](https://github.com/mdias/rs_asio/issues/287)
- [Arturia MiniFuse 2](https://github.com/mdias/rs_asio/issues/282)
- [Asus Strix Soar](docs/asus_strix_soar/README.md)
- [Audient Evo 4](docs/audient_evo_4/README.md)
- [Audient Evo 16](docs/audient_evo_4/README.md)
- [Audient iD14 Mk II](https://github.com/mdias/rs_asio/issues/553)
- [Audient iD4](https://github.com/mdias/rs_asio/issues/295)
- Audient iD22
- [Avid Mbox Studio](https://github.com/mdias/rs_asio/issues/467)
- [Behringer GUITAR 2 USB](https://github.com/mdias/rs_asio/issues/246), using ASIO4ALL
- [Behringer MIC2 USB](docs/behringer_mic2usb/README.md), using ASIO4ALL
- [Behringer U-Phoria UM2](https://github.com/mdias/rs_asio/issues/7) — reported with a legacy ASIO driver
- [Behringer UMC22](https://github.com/mdias/rs_asio/issues/326) — reported with a legacy ASIO driver
- Behringer UMC1820
- [Behringer UMC202HD](https://github.com/mdias/rs_asio/issues/610)
- [Behringer UMC204](https://github.com/mdias/rs_asio/issues/156)
- [Behringer UMC204HD](https://github.com/mdias/rs_asio/issues/161)
- [Behringer UMC404HD](https://github.com/mdias/rs_asio/issues/13)
- [Behringer XENYX Q502USB](https://github.com/mdias/rs_asio/issues/132) — reported with a legacy ASIO driver
- [Behringer XR18](https://github.com/mdias/rs_asio/issues/72)
- [Blackstar BEAM Solo](https://github.com/mdias/rs_asio/issues/575)
- [BOSS Gigcaster (GCS-8)](docs/boss_gcs_8/README.md)
- [BOSS GT-1](https://github.com/mdias/rs_asio/issues/494)
- [BOSS Katana-Air](https://github.com/mdias/rs_asio/issues/359)
- [BOSS Katana MkII](docs/katana_mk2/README.md)
- [Creative Live! Audio A3](https://github.com/mdias/rs_asio/issues/412)
- [Creative Sound Blaster Z](https://github.com/mdias/rs_asio/issues/191)
- [Darkglass Element](https://github.com/mdias/rs_asio/issues/258)
- [Devine Centro 2i2o](https://github.com/mdias/rs_asio/issues/513#issuecomment-2733642765)
- [Donner Livejack Lite 2 In 2 Out](https://github.com/mdias/rs_asio/issues/595)
- ESI MAYA22 USB
- [ESI MAYA44 eX](https://github.com/mdias/rs_asio/issues/134) · [Driver notes](#known-issues)
- [ESI U22 XT](https://github.com/mdias/rs_asio/issues/458)
- [ESI UGM96](https://github.com/mdias/rs_asio/issues/250) · [Driver notes](#known-issues)

</details>

<details>
<summary><strong>F</strong> · 25 entries</summary>

- [Fender Link I/O](https://github.com/mdias/rs_asio/issues/565)
- [Fender Mustang Micro Plus](https://github.com/mdias/rs_asio/issues/558#issuecomment-3139856047)
- [Fifine Ampli1](docs/fifine_ampli1/README.md), using ASIO4ALL
- [Focusrite Clarett 2Pre Thunderbolt](https://github.com/mdias/rs_asio/issues/146)
- [Focusrite Clarett 4Pre USB](https://github.com/mdias/rs_asio/issues/42)
- [Focusrite Clarett 8Pre USB](https://github.com/mdias/rs_asio/issues/158)
- [Focusrite Saffire 6 USB 2.0](https://github.com/mdias/rs_asio/issues/116)
- Focusrite Saffire Pro 40
- [Focusrite Scarlett 2i2 1st Gen](https://github.com/mdias/rs_asio/issues/330) · [Driver notes](#known-issues)
- [Focusrite Scarlett 2i2 2nd Gen](https://github.com/mdias/rs_asio/issues/126) · [Driver notes](#known-issues)
- [Focusrite Scarlett 2i2 3rd Gen](https://github.com/mdias/rs_asio/issues/208) · [Driver notes](#known-issues)
- [Focusrite Scarlett 2i2 4th Gen](https://github.com/mdias/rs_asio/issues/405#issuecomment-1876314996) · [Driver notes](#known-issues)
- [Focusrite Scarlett 2i4 1st Gen](https://github.com/mdias/rs_asio/issues/133) · [Driver notes](#known-issues)
- Focusrite Scarlett 2i4 2nd Gen · [Driver notes](#known-issues)
- Focusrite Scarlett 4i4 3rd Gen · [Driver notes](#known-issues)
- Focusrite Scarlett 6i6 2nd Gen · [Driver notes](#known-issues)
- [Focusrite Scarlett 8i6 3rd Gen](https://github.com/mdias/rs_asio/issues/208) · [Driver notes](#known-issues)
- [Focusrite Scarlett 16i16 4th Gen](https://github.com/mdias/rs_asio/issues/405#issuecomment-2527560680) · [Driver notes](#known-issues)
- [Focusrite Scarlett 18i8 2nd Gen](docs/focusrite_scarlett_18i8_2nd_gen_OR_asio_link_pro/README.md) · [Driver notes](#known-issues)
- Focusrite Scarlett 18i8 3rd Gen · [Driver notes](#known-issues)
- Focusrite Scarlett 18i20 2nd Gen · [Driver notes](#known-issues)
- [Focusrite Scarlett Solo 2nd Gen](docs/focusrite_solo_2-3/README.md) · [Driver notes](#known-issues)
- [Focusrite Scarlett Solo 3rd Gen](docs/focusrite_solo_2-3/README.md) · [Driver notes](#known-issues)
- [Focusrite Scarlett Solo 4th Gen](docs/focusrite_solo_4/README.md) · [Driver notes](#known-issues)
- [Fractal Audio AXE FX III](https://github.com/mdias/rs_asio/issues/347)

</details>

<details>
<summary><strong>G–M</strong> · 40 entries</summary>

- [Hotone Ampero II Stage](https://github.com/mdias/rs_asio/issues/444)
- [Hotone Ampero II Stomp](https://github.com/mdias/rs_asio/issues/444)
- [Hotone Jogg](https://github.com/mdias/rs_asio/issues/533)
- [IK Multimedia AXE I/O](https://github.com/mdias/rs_asio/issues/147)
- [IK Multimedia AXE I/O ONE](https://github.com/mdias/rs_asio/issues/490)
- [IK Multimedia iRig](https://github.com/mdias/rs_asio/issues/164), using ASIO4ALL
- [IK Multimedia iRig HD 2](https://github.com/mdias/rs_asio/issues/117)
- [IK Multimedia iRig HD X](https://github.com/mdias/rs_asio/issues/435)
- [IK Multimedia iRig Pro Duo I/O](docs/irig_pro_duo_io/README.md)
- [JackRouter ASIO driver](https://github.com/mdias/rs_asio/issues/303)
- Juli@ XTe
- Lexicon Alpha
- [Line 6 AMPLIFi 75](https://github.com/mdias/rs_asio/issues/97) — see linked limitations
- [Line 6 HX Stomp](https://github.com/mdias/rs_asio/issues/251)
- [Line 6 POD Go](https://github.com/mdias/rs_asio/pull/171)
- M-Audio 2x2
- [M-Audio AIR 192|4](https://github.com/mdias/rs_asio/issues/98)
- [M-Audio Fast Track 2](https://github.com/mdias/rs_asio/issues/175)
- [M-Audio Fast Track Pro USB](https://github.com/mdias/rs_asio/issues/225) — clock issues reported
- [M-Audio Fast Track Ultra 8R](https://github.com/mdias/rs_asio/issues/135)
- [M-Audio M-Track](https://github.com/mdias/rs_asio/issues/637), using ASIO4ALL
- M-Audio M-Track Plus II
- [M-Audio M-Track Solo](https://github.com/mdias/rs_asio/issues/207) · [32-bit driver crash report](https://github.com/mdias/rs_asio/issues/562)
- [M-Audio M-Track Duo](https://github.com/mdias/rs_asio/issues/207)
- [M-Audio MobilePre mkII](https://github.com/mdias/rs_asio/issues/15)
- [M-Audio ProFire 2626](https://github.com/mdias/rs_asio/issues/212#issuecomment-917706302)
- [Mackie Big Knob Studio+](https://github.com/mdias/rs_asio/issues/385)
- [Mackie Onyx 1620i](https://github.com/mdias/rs_asio/issues/239)
- [Mackie Onyx Artist 1x2](https://github.com/mdias/rs_asio/issues/211)
- [Mackie Onyx Producer 2x2](https://github.com/mdias/rs_asio/issues/211)
- [Merging Anubis](https://github.com/mdias/rs_asio/issues/578)
- [MIDIPLUS Studio S](docs/midiplus_studio_s/README.md)
- [Miditech AUDIOLINK III](https://github.com/mdias/rs_asio/issues/512), using ASIO4ALL
- [Mooer Steep I](https://github.com/mdias/rs_asio/issues/524), using WineASIO (Steam Deck + Proton 9.0)
- [Monoprice Stage Right STi12](https://github.com/mdias/rs_asio/issues/357)
- MOTU 2408 mk3
- [MOTU M2](https://github.com/mdias/rs_asio/issues/151)
- [MOTU M4](https://github.com/mdias/rs_asio/issues/240)
- MOTU UltraLite AVB
- [MOTU Ultralite mk4](https://github.com/mdias/rs_asio/issues/95)

</details>

<details>
<summary><strong>N–R</strong> · 33 entries</summary>

- [Native Instruments Audio Kontrol 1](https://github.com/mdias/rs_asio/issues/131)
- [Native Instruments Komplete Audio 1](https://github.com/mdias/rs_asio/issues/118)
- [Native Instruments Komplete Audio 2](https://github.com/mdias/rs_asio/issues/120)
- Native Instruments Komplete Audio 6
- [Native Instruments Rig Kontrol 2](https://github.com/mdias/rs_asio/issues/214)
- [Native Instruments Rig Kontrol 3](https://github.com/mdias/rs_asio/issues/536)
- [Neumann MT 48](https://github.com/mdias/rs_asio/issues/578)
- [Neural DSP Nano Cortex](https://github.com/mdias/rs_asio/issues/529)
- [Neural DSP Quad Cortex](https://github.com/mdias/rs_asio/issues/294)
- [NUX Mighty Air](https://github.com/mdias/rs_asio/issues/364)
- [NUX Mighty Lite BT MKII](https://github.com/mdias/rs_asio/issues/446)
- [NUX Mighty Plug](https://github.com/mdias/rs_asio/issues/117)
- [NUX Mighty Plug Pro](https://github.com/mdias/rs_asio/issues/117)
- [NUX Mighty Space](https://github.com/mdias/rs_asio/issues/627)
- [Positive Grid Spark 40](https://github.com/mdias/rs_asio/issues/218) — sample rate limitations reported in July 2024
- [PreSonus AudioBox Go](https://github.com/mdias/rs_asio/issues/606)
- [PreSonus AudioBox iTwo](https://github.com/mdias/rs_asio/issues/140)
- [PreSonus AudioBox USB 96](https://github.com/mdias/rs_asio/issues/140)
- [PreSonus ioStation 24c](https://github.com/mdias/rs_asio/issues/542)
- PreSonus Quantum 2
- [PreSonus Quantum ES 4](https://github.com/mdias/rs_asio/issues/496)
- [PreSonus Studio 24c](https://github.com/mdias/rs_asio/issues/280)
- [PreSonus StudioLive AR12c](https://github.com/mdias/rs_asio/issues/196)
- ReaRoute ASIO (REAPER virtual ASIO router)
- RME Babyface PRO
- RME HDSPe AIO
- RME Multiface with HDSPe PCIe
- Roland Rubix 22
- Roland Rubix 44
- [Roland UA-1G](https://github.com/mdias/rs_asio/issues/291#issuecomment-1179084242)
- [Roland UA-55](docs/roland_ua_55/README.md)
- [Roland V-Studio 100](https://github.com/mdias/rs_asio/issues/91)
- [Røde AI-1](https://github.com/mdias/rs_asio/issues/339)

</details>

<details>
<summary><strong>S–Z</strong> · 46 entries</summary>

- [Solid State Logic SSL12](https://github.com/mdias/rs_asio/issues/167)
- [Solid State Logic SSL2+](https://github.com/mdias/rs_asio/issues/167)
- [Solid State Logic SSL2+ MkII](https://github.com/mdias/rs_asio/issues/167#issuecomment-3352581100)
- Sonicake Sonic Cube — the report uses input channel 1
- [SoundCraft Notepad-8FX](https://github.com/mdias/rs_asio/issues/86)
- [SoundCraft Notepad-12FX](https://github.com/mdias/rs_asio/issues/86)
- [SoundCraft Ui24R](https://github.com/mdias/rs_asio/issues/528)
- Sound Devices MixPre-6 II
- [Steinberg CI1](https://github.com/mdias/rs_asio/issues/268)
- [Steinberg IXO12](https://github.com/mdias/rs_asio/issues/495)
- [Steinberg MR816 CSX](https://github.com/mdias/rs_asio/issues/448)
- [Steinberg UR12](docs/steinberg_ur12/README.md)
- [Steinberg UR22](docs/steinberg_ur12/README.md)
- [Steinberg UR22mkII](docs/steinberg_ur12/README.md)
- [Steinberg UR22C](https://github.com/mdias/rs_asio/issues/124)
- [Steinberg UR24C](https://github.com/mdias/rs_asio/issues/341)
- [Steinberg UR44C](https://github.com/mdias/rs_asio/issues/130)
- [Sterling Harmony H224](https://github.com/mdias/rs_asio/issues/390)
- [SuZhou UTECK's Guitar-Cube Chord A](https://github.com/mdias/rs_asio/issues/92)
- Swissonic UA-2x2
- [TASCAM US-1200](https://github.com/mdias/rs_asio/issues/590)
- [TASCAM US-1x2](https://github.com/mdias/rs_asio/issues/266)
- [TASCAM US-4x4HR](https://github.com/mdias/rs_asio/issues/402)
- [TC HELICON Blender](https://github.com/mdias/rs_asio/issues/407)
- [Teyun Q22](https://github.com/mdias/rs_asio/issues/520), using ASIO4ALL
- [Teyun Q24](https://github.com/mdias/rs_asio/issues/427), using ASIO4ALL
- [TOPPING E2X2 OTG USB](https://github.com/mdias/rs_asio/issues/647)
- [Universal Audio Apollo Twin USB](https://github.com/mdias/rs_asio/issues/307) — reported with an older driver
- [Universal Audio Volt 1](docs/universal_audio_volt1/README.md)
- [Universal Audio Volt 2 USB](https://github.com/mdias/rs_asio/issues/462)
- [Universal Audio Volt 276](docs/universal_audio_volt_276/README.md)
- [XTONE Smart Stomp](docs/xtone_smartstomp/README.md), using ASIO4ALL
- [Yamaha AG06 USB Mixing Console](https://github.com/mdias/rs_asio/issues/81)
- [Yamaha THR10II](https://github.com/mdias/rs_asio/issues/210)
- [Yamaha THR30IIW](https://github.com/mdias/rs_asio/issues/210)
- [Zoom AMS-22](https://github.com/mdias/rs_asio/issues/518)
- [Zoom G2.1NU](https://github.com/mdias/rs_asio/issues/400)
- [Zoom G2.1DM](https://github.com/mdias/rs_asio/issues/400)
- Zoom H2N
- [Zoom H6](https://github.com/mdias/rs_asio/issues/198)
- [Zoom LiveTrak L-8](https://github.com/mdias/rs_asio/issues/584)
- Zoom R24
- [Zoom U-22](https://github.com/mdias/rs_asio/issues/179)
- [Zoom U-44](https://github.com/mdias/rs_asio/issues/334)
- Zoom UAC-2
- [ZOOM UAC-232](https://github.com/mdias/rs_asio/issues/431)

</details>

## Known issues

| Symptom | What to check |
| --- | --- |
| Driver missing from the log | Confirm that the driver package includes x86 ASIO support. [Some Focusrite users reported missing 32-bit support](https://github.com/mdias/rs_asio/issues?q=label%3A%22no%2032-bit%20ASIO%20driver%22) after driver version 4.102.4. Check your specific package. |
| A Focusrite interface crackles or stays silent | Some users reported success with 48, 96 or 192 frames. Try these only if your driver supports them. In custom mode, match `CustomBufferSize` to the driver's setting. [One report](https://github.com/mdias/rs_asio/issues/411) also describes testing stereo 24-bit, 48 kHz Windows playback. |
| The game loses ASIO audio after a device change | Close the game, reconnect the interface, check its settings and relaunch. The driver control panel is external. `AutoReconnect` applies to the extra Windows output only. |
| The game hangs or crashes on exit | Upstream reports mention some ESI drivers and ASIO4ALL. Leave `EnableRefCountHack=` blank for automatic handling. If a driver hangs, try `1` in the affected ASIO section and revert if it does not help. |
| Low notes stop registering | Check `RS_ASIO-log.txt` for `WARNING: ASIO input buffer size`. The warning appears when the input block exceeds 4 ms. Try the suggested smaller size in the driver panel. |
| Only the additional Windows output crackles | Keep the working ASIO settings. See [Windows buffering and recovery](RS_ASIO/RS_ASIO_STREAM_OUTPUT.md) for the separate stream controls. |

## Donating

The original RS ASIO project is by **Micael Dias** and contributors. Its [donation information](https://github.com/mdias/rs_asio/blob/3538497e6c193ebabdb31bee17766dd6e371e02a/README.md#donating) supports the upstream developer. RSASIO+ is an independent fork under the [MIT license](LICENSE).
