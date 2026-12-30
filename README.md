<div align="center">

<img src="assets/icon.png" width="80" alt="TruongRadar app icon">

# TruongRadar

See which side a new sound comes from.

[![Download Windows installer](https://img.shields.io/badge/Windows_installer-0A84FF?style=for-the-badge)](https://github.com/iant4093/TruongRadar/releases/download/v1.0.3/TruongRadar-Windows-Setup.exe)
[![Download x64 ZIP](https://img.shields.io/badge/x64_ZIP-454952?style=for-the-badge)](https://github.com/iant4093/TruongRadar/releases/download/v1.0.3/TruongRadar-Windows-x64.zip)
[![Download ARM64 ZIP](https://img.shields.io/badge/ARM64_ZIP-454952?style=for-the-badge)](https://github.com/iant4093/TruongRadar/releases/download/v1.0.3/TruongRadar-Windows-arm64.zip)

[![CI](https://github.com/iant4093/TruongRadar/actions/workflows/ci.yml/badge.svg)](https://github.com/iant4093/TruongRadar/actions/workflows/ci.yml)
![Windows release](https://img.shields.io/badge/Windows_x64_%26_ARM64-v1.0.3-555555)

</div>

TruongRadar is a free, open-source Windows app for Deaf and hard-of-hearing players. A steady engine on the right can stay visible while a new sound lights up the left. The radar leaves your playback settings alone.

## New sounds

Choose **Radar → Response → New sounds** to highlight sudden changes. If an engine drones on the right and a quieter sound starts on the left, the arrow can point left even while the engine is louder. A change with no clear stereo lead gets no new arrow. **Balanced** remains the default.

These examples come from the Windows overlay renderer. The top row shows the same left cue in two styles. The bottom row shows examples with separate surround channels.

| Center arcs · left | Screen edges · left |
| --- | --- |
| ![A short arc and arrow to the left of center](docs/screenshots/event-arcs.png) | ![A vertical bar and arrow on the left edge](docs/screenshots/event-edges.png) |
| **Center arcs · front left and rear right** | **Mini radar · rear left and right side** |
| ![Arrows at the upper left and lower right](docs/screenshots/event-surround.png) | ![Arrows at the lower left and directly to the right](docs/screenshots/event-mini.png) |

**Stereo gives left and right.** Front and rear cues need a speaker map and a game that sends separate surround channels. An arrow shows a change in the audio mix. It cannot identify an enemy, a footstep or an exact bearing.

## Screenshots

<table>
  <tr>
    <td width="50%"><img src="docs/screenshots/1-radar.png" alt="Radar controls with a preview of curved sound cues"><p align="center"><sub><b>Center arcs</b></sub></p></td>
    <td width="50%"><img src="docs/screenshots/2-edges.png" alt="Sound indicators along the edges of the preview"><p align="center"><sub><b>Screen edges</b></sub></p></td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/screenshots/3-mini.png" alt="Compact circular radar preview"><p align="center"><sub><b>Mini radar</b></sub></p></td>
    <td width="50%"><img src="docs/screenshots/4-source.png" alt="Audio source and direction controls"><p align="center"><sub><b>Audio source</b></sub></p></td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/screenshots/5-guide.png" alt="Steps to check surround output and compare it with a familiar scene"><p align="center"><sub><b>Surround setup</b></sub></p></td>
    <td width="50%"><img src="docs/screenshots/6-settings.png" alt="Settings for shortcuts, appearance and startup"><p align="center"><sub><b>Settings</b></sub></p></td>
  </tr>
</table>

## Features

- Show cues in a click-through overlay, a separate window or both.
- Choose one app and its child processes, or all audio on a playback device.
- Highlight new sounds, soften steady backgrounds or follow continuous levels.
- Adjust cue size, color, outline and persistence. Give either side extra emphasis.
- Save a profile for each game. Start the radar before launching a saved game and cancel the wait from the app, tray or pause shortcut.

## Install

Use **Windows 11 x64 or ARM64** for per-app capture. On Windows 10 22H2 x64, choose an **All apps** output. [Microsoft’s per-app audio API](https://learn.microsoft.com/en-us/samples/microsoft/windows-classic-samples/applicationloopbackaudio-sample/) requires build 20348 or later.

On x64, run the installer for your Windows account. On either architecture, extract the matching ZIP and open `TruongRadar.exe`. This release has no Windows publisher signature. Compare your download with `SHA256SUMS` on the [release page](https://github.com/iant4093/TruongRadar/releases/tag/v1.0.3). GitHub build attestations are included.

**Updating TruongRadar** · Quit from the tray or press **Ctrl + Q** in TruongRadar, then run the new installer or replace your extracted copy. Existing profiles stay in place. You may need to select a pinned display once more. Choose **Automatic** if you want the radar to follow the main or secondary display when your setup changes.

## Try it by sight

1. On **Radar**, open **Mixed sounds** and select **Overlapping sounds**. In this silent demo, **New sounds** with **Standard** detection picks out the brief left cue, **Clear side** follows the louder right side and **Balanced** shows both. **Strong only** filters out this quiet hit.
2. Start your game and let it play audio. Under **Listen to**, select the game to exclude other apps such as Discord. Choose **Show on** and a display.
3. Select **Start radar** and switch back to the game. Press **Ctrl + Alt + R** to pause or resume. By default, closing the controls sends the app to the system tray.

**Next session.** Select your saved profile and press **Start radar** even if the game is closed. While waiting, the app checks for an audio session matching the saved executable path. It captures no audio and keeps both displays hidden. One matching process starts the radar. If several copies are running, select the one you want under **Listen to**. **Cancel wait** and the pause shortcut cancel the search. Closing the game returns the radar to paused.

**Adding another game.** Choose **Profiles → New** before selecting a different game under **Listen to**. Otherwise the new selection replaces the source in your current profile.

**Per-app capture is stereo.** A longer arc or bar means stronger audio on that side. Equal sides can mean centered speech or several sounds at once. The radar cannot identify footsteps, distance, elevation or player positions.

**Optional surround check.** On **Audio source**, select an **All apps** output and **Check output channels**. Pause other audio and set a comfortable volume. Only **Play test sounds** starts the tones. Read the results on screen or stop at any time. A passing check describes the Windows output. If the game also sends separate surround channels, choose **Audio source → Direction → Speaker map**. Selecting a source resets **Direction** to **Left and right**.

**Capture status.** A short overlay message shows connection changes. In **Appearance**, choose **Status always** to keep a visible indicator during quiet scenes.

## Tune the cues

| Goal | Setting |
| --- | --- |
| See a brief sound over a louder steady background | Choose **Radar → Response → New sounds**. Start with **Detection → Standard**. |
| Get fewer arrows or pick up softer changes | In **New sounds**, select **Detection → Strong only** for fewer arrows or **Sensitive** for softer changes. **Cue strength** in that menu adjusts the displayed size independently. |
| Keep a steady sound visible while highlighting a new one | Use **Balanced** under **Response**. |
| Both sides light up almost constantly | Choose **Radar → Response → Clear side**. With left and right cues, only the side with a clear lead lights up. Close matches and very quiet sounds keep both sides dark. |
| Reduce the effect of background noise | Try **Quiet**. For a direct view of the ongoing levels, use **Continuous**. |
| Make one side easier to notice | Choose **Appearance → Emphasis → Stronger left** or **Stronger right**. This only changes the visual outline. |
| Tell which side stands out when both are active | Choose **Appearance → Emphasis → Stronger cue**. A brighter outline appears as the gap between the displayed levels grows. Equal or nearly equal sides get no extra outline. |
| Keep brief sounds visible longer | Increase **Persistence**. Lower it if cues seem to linger. |
| Move between pages using the keyboard | Press **Ctrl + 1** through **Ctrl + 5**. Use **Tab** to move between controls and **Enter** to select. |

**New sounds** compares increases across frequency bands with recent background levels. The arrow fades after the change. Adjust **Appearance → Persistence** to change how long brief cues last. In a surround mix, one sound can reach several speakers. The app filters weaker copies of simultaneous changes while allowing distinct frequency bands to stand out. Similar sounds happening together can still merge.

**Clear side** compares left and right before applying cue strength and persistence. A lead of at least 6 dB lights that side immediately. A smaller lead of at least 4 dB needs a second reading 8 ms later to reduce flashes. Once lit, a 3 dB lead keeps the cue visible. Sounds below −54 dBFS are ignored. Switching sides clears the old cue immediately. A brief hit can appear for one refresh and fade for up to 60 ms in silence.

To try it without playing any audio, choose **Left and right** coverage and **Clear side**. Open the silent **Side check** demo. Watch for left, dark, right, dark. Both channels stay active throughout the demo. They have the same strength during the dark intervals.

The filter can hide a quieter second sound. Choose **Balanced** to see both. Mono, **Activity only** and discrete multichannel speaker maps keep their usual behavior.

## Troubleshooting

| What you see | What to try |
| --- | --- |
| Game missing or no signal | Reopen the source list while the game plays audio. If needed, select its output. All apps on that device can trigger cues, including chat. |
| Waiting for game audio | Launch the saved game and let it play sound. If an update moved the game, or more than one copy is running, select the running game under **Listen to**. |
| Overlay missing | Focus the selected game. Try borderless or windowed mode, or choose **Separate window**. |
| Chat or notifications light up the radar | Under **Listen to**, choose the running game instead of an **All apps** output. This excludes separate apps such as Discord. Voice chat mixed into the game itself can still appear. |
| Choose display | The saved display is unavailable. Reconnect it or select a new destination on **Radar**. |
| Quiet | Capture is connected. No recent sound crossed the detection threshold. |
| View hidden | Switch back to the game or open a live display. Capture pauses automatically while all views are hidden. |
| Shortcut won't resume | Open TruongRadar from the tray. Check that the game is playing audio and that the saved display is available. Select the source again if needed. |
| Temporary settings | Open the settings folder from **Settings**. Keep a copy of `settings.json` before renaming it with TruongRadar closed. Reopen the app to start fresh. |
| Misleading directions | If a mixer expands stereo to surround, use **Left and right**. For mono, use **Activity only**. |

## Privacy and game rules

Audio stays in memory. TruongRadar never accesses your microphone, saves audio or sends telemetry. Saved app profiles include the local path to the selected executable. Preferences and profiles live in `%LOCALAPPDATA%\TruongRadar`.

TruongRadar uses Windows playback audio and desktop windows. It does not inject code into games or read game memory. **Check each publisher’s rules before playing.** Compatibility and permission vary, including when you use a second screen.

## Tech

| Area | Stack |
| --- | --- |
| App | C++20, Win32, Direct2D panels and transparent Windows overlays |
| Audio | Windows Audio Session API (WASAPI) loopback |
| Delivery | GitHub Actions, Inno Setup and ZIP |

## Build and test

Install Visual Studio 2022 with **Desktop development with C++**, a recent Windows SDK and PowerShell 7.2 or later.

```powershell
pwsh -File ./build.ps1 -Test
pwsh -File ./installer/package.ps1
pwsh -File ./tests/install.ps1
```

On an ARM64 PC, add `-Arch arm64` to each command and use the Visual Studio ARM64 tools. Packaging writes the portable ZIP and checksums to `dist/`. The x64 build also verifies a pinned Inno Setup download and builds an installer. The installer test uses an isolated folder to check startup, repair and removal.

On x64, pass `-TestUpgrade` to `tests/install.ps1` to test an in-place upgrade from the verified v1.0.1 download and check that user files survive removal.

### What the tests cover

- The spatial tests render isolated sounds at known directions using [Microsoft X3DAudio](https://learn.microsoft.com/en-us/windows/win32/api/x3daudio/nf-x3daudio-x3daudiocalculate). The x64 CI job also uses [OpenAL Soft loopback](https://openal-soft.org/openal-extensions/SOFT_loopback.txt). To include that test locally, run `./build.ps1 -Test -OpenALTest` on x64. The build checks the downloaded SDK against a pinned SHA-256 digest. The app ships without this dependency.
- Synthetic encounters use independently timed audio packets and redraws, with stereo and surround fixtures. The tests distinguish isolated hits from overlapping sounds and include quiet periods, restarts, stale packets and near-center controls.
- Short stereo transitions check that a loud effect fading on one side cannot make the next centered sound appear to come from the other side. Separate cases check true reversals, short final packets and resumed streams.
- The rendering tests compare 576 moving frames pixel by pixel with fresh redraws across all three styles, including odd preview sizes and large cues.
- The hosted Windows tests launch the extracted ZIP, visit all five pages, start and cancel a game wait, exercise both demo displays and check profile persistence after restarting. These checks do not measure live game FPS, physical speaker placement or audio-to-display latency.

### Measure performance

Run `pwsh -File ./build.ps1 -Benchmark` for an offscreen 60 Hz workload. It generates synthetic 48 kHz audio in memory, analyzes every sample, and draws each combination of layout, destination and response with the control preview open. It never plays sound, opens a capture device or reads your desktop.

After a test or benchmark build, you can repeat a specific case. This example runs all three layouts at 60 Hz with 7.1 input, both displays and the live preview.

```powershell
./build/x64/benchmark/performance.exe 20 60 1 1 2 -1 0 8 1080
```

Arguments in order are duration in seconds, refresh rate (30 or 60), timing (0 for replay or 1 for paced), preview (0 or 1), destination (0 overlay, 1 window, 2 both), style (0 arcs, 1 edges, 2 mini), response (0 Balanced, 1 Quiet, 2 Continuous, 3 Clear side, 4 New sounds), channel count (1, 2, 6 or 8) and overlay height in pixels. Use -1 to sweep destinations, styles or responses, and 0 for all channel counts.

For a heavier workload, add a final `1` after the height. This selects a 300 px radius, 30 px thickness, **Stronger cue** emphasis and an always-visible status indicator. The default is `0` for standard sizing.

- **Replay** processes the requested number of frames without sleeping. `cpu_pct` estimates total CPU use at the target rate from process CPU time per frame across all logical processors. Use long runs to reduce timer rounding.
- **Paced** uses the live display clock. Check `hz_observed`, `p95_gap_ms` between frame starts and `p95_ms` for processing and drawing. Windows CPU counters can miss short bursts of work in paced runs.

Results depend on hardware and display settings. These tests exclude live device capture, game load, desktop composition and the time until pixels appear on a monitor.

To compare native Windows runners, open **Actions → CI → Run workflow**. Both optional tests report CPU as a percentage of the runner's total logical processor capacity.

- **Offscreen benchmark** includes 720 replay cases per architecture at 30 and 60 Hz with the preview open and closed. There are also 17 timed runs at 60 Hz, each lasting 15 seconds. Two use stereo screen edges with Clear side and New sounds. The remaining 15 cover every style and response with 7.1 audio, overlay, companion and preview active together. The CSV includes raw CPU time, elapsed time, frame count, time outside the blocking wait, and counts of draws over budget and frame intervals over 25 ms.
- **Visible 7.1 test** runs all 15 combinations at both default and maximum cue sizes on disposable Windows desktops. It requests 1920 × 1080 and records the actual resolution. Each 15-second case uses the overlay, a 480 × 480 companion window and a 420 × 392 preview at 60 Hz. The test checks the drawable area before and after timing. At maximum size it verifies direction changes, silence, recovery after an upload failure and detaching the overlay. The CSV reports how many panels shared fitted images (`composed`). A `verification` of 1 means the panel bitmap checks passed. A 2 also confirms the colors at the visible panel positions. On readable desktops at least 1600 × 1000 the test also checks the left and right overlay cues against two black test windows. These additional checks run after timing and only at maximum size.

A separate observer sums the time Windows scheduled all benchmark threads during each measured interval (`scheduled_pct`). The same row includes the ordinary process counter (`cpu_pct`). Short periodic workloads can fall between counter samples or coincide with them repeatedly, so these columns can differ. The observer receives Windows thread and context switch events in memory, discards unrelated events and saves only aggregate measurements. It is excluded from TruongRadar and the regular benchmark. Neither measurement includes CPU used by other processes such as the Windows compositor. Actual CPU use can exceed 1%, especially at maximum size or higher display scaling.

The overlay keeps the selected size. With large cues, compatible panels can share one fitted image. For example, a 300 px ring can appear at half scale in the preview, including its line width and arrows. Screen edges use a separate square guide. Windows receives the bitmap dimensions on every update so an old direction clears when the new one appears. If an upload fails, the panel switches to drawing the same image directly. If you hide the overlay, change contrast settings or resize a panel beyond the supported range, that panel draws independently and its scale may change.

Independent panels can switch to cached bitmaps when Direct2D submissions are consistently slow. The benchmark reports how many used these bitmaps in `bitmap_panels`. The panel comparison repeats one 7.1 workload with automatic selection, the original window target when available and cached bitmaps. These overrides apply only to the benchmark executable.

TruongRadar is licensed under the [MIT License](LICENSE).
