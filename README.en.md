# Mic FX Bridge

[Project overview](README.md)

A free Windows app for sending your microphone through up to sixteen stored VST3 chains to up to three outputs. Each chain has eight effect slots. Only chains selected by enabled, healthy outputs process audio, with at most three distinct chains processing. Unused FX retain their settings and instances in memory.

## Requirements

Windows 10/11 x64, 64-bit VST3 plugins, and a virtual audio cable such as [VB-CABLE](https://vb-audio.com/Cable/). Plugins and the cable are installed separately. The app is English-only.

## Quick start

1. Get the ZIP from [Releases](https://github.com/Neu5Gc/mic-fx-bridge/releases), extract it, and run `Mic FX Bridge.exe`.
2. Select your microphone under **Microphone input** and choose its input channel.
3. In the upper-right **Output 1** card, choose **CABLE Input**, select **Chain 1** and keep **Output On** checked. Use **+ Add output** in the lower cards for up to two more destinations.
4. Add your VST3 effects. **Run bridge** and **Auto-recover** are on by default on first launch; later launches restore saved choices.
5. Select **CABLE Output** as the microphone in Discord, OBS, or your other app.

## Settings

Current settings, including all FX chains, save after **five seconds** without another edit and restore on startup. **Theme**, **DSP rate**, **Run bridge** and **Auto-recover** keep their latest values across presets and restarts. These controls autosave five seconds after the last global edit, even while FX continue reporting changes. Changing them does not mark a preset as modified. Named presets change only when explicitly saved. A star beside the selected preset means it has unsaved changes; this status also survives a restart.

- **Save preset** updates the selected preset, or asks for a name if none is selected.
- Under **Preset actions…**, **New preset…** starts with empty FX chains while keeping devices, output routing, buffers and gains. **Save As…** copies the current devices, routes, gains and FX chains, to a new name. **Rename…** changes the selected preset's name; **Delete…** removes that saved preset without changing the current settings or chains.
- Choose a preset in **Preset** to switch all devices, routes, gains and FX chains together. Modified presets ask whether to save first. Saving briefly pauses processing to capture FX state; New and switching reload the chains. A failed capture/load keeps the current configuration.
- Closing a modified named preset asks whether to save it: **Yes** saves the preset and exits, **No** exits without updating that preset, and **Cancel** keeps the app open. Current settings still autosave when choosing No. A save failure keeps the window open.

If an FX reports newer changes while a preset is being saved, the star remains.
An exit-Yes save then keeps the app open so those changes are not silently
discarded from the preset. Save again after editing stops, or choose No to exit
while keeping only the current settings autosave.

Switching away from a modified named preset also asks **Yes / No / Cancel**.
Yes saves it before switching; No keeps its saved version and backs up the current
state; Cancel stays on the current preset. Save failures or newer changes during
saving also keep the current preset. Clean presets switch directly. On a switch, Yes saves the source preset and applies the selected destination. The host checks actual routing and FX settings before prompting. With RX 11 Voice De-noise in adaptive mode, changes to the six learned noise levels alone do not trigger a save prompt.
New preset uses the same save question before clearing FX. Reselecting the current
modified preset with No restores its saved state; Yes saves the latest state first.

Settings stay in `%APPDATA%\MicVstBridge\MicVstBridge.settings`, even when you move the executable. `.bak`, `.startup-backup` and `settings-recovery` copies protect earlier settings. Presets are in `%APPDATA%\MicVstBridge\presets`; rename/delete preserve original files in its `recovery` / `deleted` subfolders. To back up or replace the current settings manually, close the app first, copy `MicVstBridge.settings`, then reopen. Keep the old file before replacing it. If a plugin does not report changes, close its editor to capture its state. Failed saves are reported in the app.

The status log shows startup restore time in two parts, preparing the graph and FX, then applying the graph and device settings.

## Audio controls

**Theme** selects Dark or Light.
All eight FX slots share the main page scroll with the endpoint cards.

**DSP rate** selects one sample rate for every FX chain (default48kHz). It is
independent of the actual **Device** rate shown on each endpoint card. Input is
converted to the DSP rate and outputs to their device rates when needed. Changing
DSP rate briefly pauses processing and prepares the plugins again; the value is
saved in current settings. Rates of32,44.1,48,88.2,96,176.4 and
192kHz are available. Matching input/DSP rates and same-driver ASIO return rates
skip conversion. Independent output devices always retain filtered clock matching,
even at matching nominal rates (about 0.66 ms of filter delay at 48 kHz, in addition
to their queue). Different rates can add input and output filter delay; a higher
DSP rate is not a lower-latency mode.

**Reconnect audio** reopens the configured device sessions. **Refresh device list** updates the selectors. Automatic recovery handles independent input and output devices separately; a shared ASIO duplex device reconnects as one unit.

Each main-screen card selects its endpoint's WASAPI shared,
WASAPI low-latency or ASIO backend. Set WASAPI buffers here and ASIO buffers in
the driver's **Driver panel**; the app shows the actual running size. ASIO requires
an installed driver. Mixed backends are supported; no Matrix dependency or virtual
driver is included. For voice-chat input, use an external virtual audio device.
The running size can differ from the requested size if a driver chooses a fallback.
Ordinary WASAPI shared commonly offers only its default size; the low-latency mode
requires driver support. **Driver panel** opens an active ASIO driver's controls.

For monitoring through the computer's built-in speakers/headphones, select that
device on an output card using WASAPI or WASAPI low latency. Realtek ASIO can
depend on the Windows default playback device; if its initialization fails,
check that default or use WASAPI. The app does not change Windows defaults.
Version0.6.10 preserves a valid current ASIO rate even when the driver's capability
list omits it and avoids a dummy Realtek stream before opening the selected route.

**Output queue** sets each independent output's clock-matching target. Lower values
may drop audio. Same-driver ASIO input/output bypasses this queue and shares one
driver-controlled device buffer. **Observe stability** checks the selected output's
transport counters and queue headroom with your current FX and workload. These
controls appear only on WASAPI output cards; ASIO buffers are driver-controlled. **Apply
suggestion** applies an estimate; retest it and try a longer session. This is not
an end-to-end latency measurement or stability guarantee. FX lookahead and downstream
apps add latency.

The four equally sized cards are arranged **Input / Output 1** above **Output 2 / Output 3**.
Each output offers chain, mode, device, channel, device buffer, queue and final gain.
Output 1 is on by default; **+ Add output** reveals an optional output's controls,
and choosing a device enables it. **Output On** mutes/unmutes only that destination
while keeping the device open. **Remove** clears an optional destination.
**Run bridge** stops all capture and output. Any output can use ASIO or either
WASAPI mode. One ASIO driver is opened once; shared-device outputs must use disjoint
channels and the same device buffer. Adding a shared output chooses a free pair
(or mono channel) and copies the shared device period; the chosen channel is visible.
Overlapping assignments are rejected instead of mixed.

Use the chain selector above the rack to edit a chain. **Add chain** creates an
empty chain; **Duplicate chain** copies the selected chain's FX and settings into
independent instances. **Rename chain** keeps its output assignments. Reassign a
chain's outputs before **Remove chain**. All outputs choosing the same chain share
its live edits and one FX processing pass. Different chains have separate FX state
and latency; the app does not delay faster chains to match slower ones.

For example, send a broadcast chain to **CABLE Input** for Discord/OBS and a separate
low-latency monitor chain to your interface's ASIO headphone output. Select the
same ASIO driver for microphone input and monitoring to retain the direct path.
In Discord, select **CABLE Output** as the microphone. Both chains use the same raw
microphone capture. Processing different chains costs more CPU. A chain stops
audio processing when no enabled, connected output uses it. Another output using
the same chain keeps it running once. Plugin settings and Active/Inactive choices
are preserved; internal audio state freezes, so a delay/reverb tail may continue
when used again. Input meters continue. Plugin-owned GUI/background work can
remain active. Old output queues are discarded on Off/On. Waking a mixed-rate
direct ASIO output briefly re-aligns shared capture conversion and may interrupt
peer outputs during that transition; matching-rate direct wake avoids this reset.

**Channel** under Audio output selects a stereo pair or one mono output (L/R average).
Channel labels use **1 (Mono)** or **1/2 (Stereo)**; hover over an output selector
to see the selected physical channel names. **Auto** selects the first outputs.
**Active / Inactive** preserves the FX settings while excluding it from processing
when inactive. Its slot darkens and its reported latency is excluded from the FX
total. **Bypass** uses the FX's built-in bypass when available, with host bypass
as a fallback. Unlike Inactive, the FX stays active and its latency may remain.
**Edit** opens its controls; **↑ / ↓** reorder;
**Remove** deletes it from the chain.

**Run bridge** starts/stops audio; **Auto-recover** retries device failures while running. Both default to on. **Browse VSTs / Add / Replace** select effects. Preset controls are described under Settings above. In the VST browser, **Rescan** refreshes results, **Add Folder** adds a search path, **Select File** picks a VST3 directly, **Load Selected VST** loads it and **Close** closes the browser.

## Meters

All four cards put the peak bar, peak/RMS readout and **CLIP** indicator in the
same position. The main input bar is after input gain, before FX; the **Raw input**
readout remains before gain. Output meters show the final emitted signal and read
zero when that output is muted. A marker on each bar and **Max ... dBFS** retain
the highest level since launch or the last reset, even below clipping and through
silence or reconnection. **Reset** clears that endpoint's maximum and clip history.
Sample peaks at or above 0 dBFS latch **CLIP**; click it to reset. Input clipping
includes raw and post-gain peaks; hover over **Raw input** for its separate maximum.
This is sample-peak monitoring, not true-peak detection or automatic limiting.
Lower your interface's gain if the raw input clips; software attenuation cannot
repair clipping that already happened in the microphone/interface.

**Gain** is explicit, defaults to 0 dB and ranges from -60 to +24 dB. Input gain
feeds both FX chains; each output has its own final gain after its chain and
resampling, without changing other outputs. Gain changes ramp over 10 ms and add
no buffering. Click the slider before adjusting it with the mouse wheel; moving
away or losing focus returns the wheel to page scrolling. Double-click the slider
to reset to 0 dB. There is no automatic gain,
EQ or limiter. FX latency is plugin-reported signal delay, not CPU time or measured
end-to-end latency. Processing peaks appear in the main status section.

## Upgrading

Built-in microphone measurement and correction were removed in 0.4.4. Old correction settings are ignored, not converted to VST presets. Keep a separate copy of your old settings for rollback; do not run old and new versions together.

Version 0.6.0 accepts older four-output settings only when Output 4 has no device assigned. Otherwise it preserves the file and refuses to load it: open 0.5.0, remove the fourth destination, save and close before retrying. Keep a separate backup for rollback.

## Beta notes

This executable is unsigned; Windows may show a SmartScreen warning. **The [GitHub Releases page](https://github.com/Neu5Gc/mic-fx-bridge/releases) is the only official distribution channel.** Other sites and reuploads are unofficial. If downloaded elsewhere, compare the file's SHA256 with the checksum on that official release before running it. Obtain the reference checksum from GitHub, not from the other download site. Do not run a file whose hash differs.

The program is distributed as one Windows ZIP, with one published SHA256 for that ZIP. In PowerShell, run `Get-FileHash -Algorithm SHA256 -LiteralPath '.\Mic-FX-Bridge-0.6.21-beta.1-windows-x64-en.zip'` and compare all 64 characters with the official ZIP checksum. A match verifies identical bytes, not a security audit. Third-party plugins run inside the app and can crash it. Device/driver/plugin compatibility varies.

[Report a problem](https://github.com/Neu5Gc/mic-fx-bridge/issues) with the app/plugin versions and steps to reproduce. Do not attach private recordings or unredacted settings.

## Licence and privacy

You may reuse the project's own code and artwork under the [MIT License](LICENSE) without publishing your changes. Keep the Mic FX Bridge copyright and permission notices in all copies or substantial portions.

From 0.4.11 onward, the combined application uses AGPLv3, with ASIO under GPLv3. Distributing a modified build under these terms requires making the corresponding source available to recipients. See [SOURCE.md](SOURCE.md) for attribution examples, dependency versions and build instructions.

No account, telemetry or cloud upload. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md), [PRIVACY.en.md](PRIVACY.en.md) and [SECURITY.md](SECURITY.md).

## Build from source

Install Git, CMake 3.22+ and Visual Studio 2022 Build Tools with Desktop development with C++ and a Windows SDK. Use the corresponding source archive described in SOURCE.md or clone the official repository for a published version. Run `powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Configuration Release` on a clean committed checkout. CMake fetches pinned JUCE 9.0.0 and applies the checked-in compatibility patches. The script performs a clean build and all automated tests, then writes `dist/0.6.21/en/Mic FX Bridge.exe`. This section is excluded from binary packages.
