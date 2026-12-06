# Open Vocal Studio 1.3.11 (VST3 + standalone)

A complete lead-vocal channel for Windows in one plugin. It cleans up the recording (noise, room, plosives), corrects the pitch naturally, tames resonances, sibilance and harshness, sets the tone, controls the dynamics and adds a plate or room reverb and a short delay synced to your DAW. A Linux beta is also available (see [Linux (beta)](#linux-beta)).

![Open Vocal Studio: the plugin window](docs/screenshot.png)

**Download:** get the latest version from the [Releases](https://github.com/aloomens/open-vocal-studio/releases) page (the program zip, plus the source zip).

## License: free software (GNU AGPLv3)

Open Vocal Studio is free software, released under the **GNU Affero General Public License version 3** (see [LICENSE.txt](LICENSE.txt)). Copyright (C) 2026 Al Oomens.

- **You may** use it for anything, including commercial recordings, and share it with anyone.
- **If you share it**, pass on the license and offer the source code (share `OpenVocalStudio-<version>-source.zip` with the program zip).
- **If you change it and share your version**, your changes must be released under the same license.
- **There is no warranty.** See the license for the exact terms.

It's built with JUCE (AGPLv3), the Steinberg VST3 and ASIO SDKs (GPLv3), on Linux the LV2 SDK (ISC), and the DeepFilterNet3 model (MIT / Apache-2.0); see [THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt). Click the **OPEN VOCAL STUDIO** title in the plugin to see the license notice and the contact for questions, ideas and problems.

## Help & feedback

- **Questions** ("how do I...?"): [Discussions Q&A](https://github.com/aloomens/open-vocal-studio/discussions/categories/q-a).
- **Ideas and feature requests:** [Discussions Ideas](https://github.com/aloomens/open-vocal-studio/discussions/categories/ideas), where others can upvote them, or a [feature request](https://github.com/aloomens/open-vocal-studio/issues/new/choose).
- **Problems:** a [bug report](https://github.com/aloomens/open-vocal-studio/issues/new/choose). Please include the Open Vocal Studio version (next to the title), your DAW, your Windows (or Linux) version and the steps that show the problem.
- **Linux beta:** tell us how it works in the [Linux beta discussion](https://github.com/aloomens/open-vocal-studio/discussions).
- **Email:** [openstudio.plugins@gmail.com](mailto:openstudio.plugins@gmail.com), for anything, especially if you don't have a GitHub account.

## Quick start

1. Insert Open Vocal Studio on a vocal track (mono or stereo; it outputs stereo).
2. Pick a preset: **Natural Polish** (default), **Pop Lead**, **Intimate Ballad**, **Rock Lead**, **Spoken Word** or **Tracking (Low Latency)**.
3. Play 10–30 seconds of the vocal with **ANALYZE** on, then click it again. It sets the tone EQ to match a polished vocal curve and sets the key and scale for pitch correction.
4. Use the **PROCESSED | ORIGINAL** switch at the top to compare. The lit button is what you hear: PROCESSED (green) is Open Vocal Studio's sound, ORIGINAL (gold) is the untouched input. The original is level-matched, so louder never fools you into thinking it's better.
5. In the standalone app you can also open a recording, play it through Open Vocal Studio and save it processed (see **FILE** below).

## Linux (beta)

An experimental Linux build (64-bit Intel/AMD) is published as a separate **pre-release** on the [Releases](https://github.com/aloomens/open-vocal-studio/releases) page: `OpenVocalStudio-<version>-linux-x64-beta.zip`. It is the same program built natively for Linux, as a VST3 plugin, an LV2 plugin and a standalone app. It passes the same automated tests as the Windows build and loads in Ardour, but few people have tried it yet. Please report how it works for you in the Linux beta discussion or by email.

- **Needs** glibc 2.38 or newer (Ubuntu 24.04, Debian 13, Fedora 39, Linux Mint 22 or later), X11 or XWayland, and ALSA, JACK or PipeWire.
- **Install:** unzip it and run `./install.sh`, which copies the plugins to `~/.vst3` and `~/.lv2`, or copy the two folders there yourself. The app runs from anywhere. The INSTALL.txt in the zip has the details.
- **On Linux:**
  - the standalone app's file player reads MP3 with JUCE's own decoder; WAV, AIFF, FLAC and Ogg work as on Windows;
  - the LV2 has a fixed stereo input, and your DAW feeds a mono track into it;
  - the neural denoiser uses a little more CPU than on Windows (about 11 % of one core in Mix mode in a test, against 8 %).
- **Build it yourself** from the source zip (Ubuntu/Debian package names):

```sh
sudo apt install build-essential cmake ninja-build pkg-config libasound2-dev libjack-jackd2-dev \
  libfreetype-dev libfontconfig1-dev libx11-dev libxcomposite-dev libxcursor-dev libxext-dev \
  libxinerama-dev libxrandr-dev libxrender-dev libglu1-mesa-dev mesa-common-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build
sh Tools/package-linux.sh    # optional: makes the zip in dist/
```

## What's new in 1.3.11

- **Your own presets.** **Save** and **Delete** next to the preset box keep your own sounds under **My Presets**, shared by the app and the plugin (see [Presets](#presets)). "(edited)" shows when knobs have moved since a preset was loaded.
- **Presets hold the sound, not the song.** Factory presets and your own no longer change **Input**, **Output**, **Key**, **Scale**, the note buttons or **PROCESSED | ORIGINAL**. Picking a preset used to reset the key to C chromatic.
- **An ON switch on every section** (CLEAN, PITCH, TONE, TONE EQ, DYNAMICS, SPACE), to hear what each one does. Off sounds exactly like its knobs at zero, with the same latency and no clicks; the settings are kept, and the section is dimmed. Projects from before 1.3.11 open with every section on. **Flat** in TONE EQ is now called **Reset EQ**.
- **More natural pitch correction:**
  - in Mix mode the corrector judges each note from the input before the denoiser, which lets it look about 77 ms ahead (was 35 ms); the latency is unchanged;
  - a voice sitting near the halfway point between two allowed notes is corrected gently instead of being pushed to one of them, and a voice already on another allowed note is left there;
  - in fast legato passages, the moments between two notes stay as sung.

  On a real vocal (316 notes, Mix mode, Chromatic), notes that ended further from their pitch than they were sung went from 47 to 12, and notes within 20 cents from 74 % to 80 %.
- **Clearer pitch display:** PITCH's title row says what it corrects to ("Corrects to C Major: ..." or "Corrects to all 12 notes (Chromatic)"); Key is dimmed with Chromatic, which doesn't use it; note buttons outside the Scale are dimmed, because they're not used; the detected key reads "Heard: ...".
- **Breath works on real recordings.** It did almost nothing before: its detector turned away most real breaths. It now listens to the raw input (in Mix mode about 165 ms ahead, so a whole breath is caught from its first moment), tells breath from voice by how periodic the sound is, compares it with the voice's own level, and turns breaths down by up to 20 dB. A new **B** meter in DYNAMICS shows it working. In Track mode it can only catch a breath after about 100 ms.
- **De-ess works on real vocals.** Its threshold sat at the voice's loudest level, where real esses never reach, so it hardly ever acted. It now starts about 40 dB below that level, which is where sibilance actually sits.
- **De-room no longer warbles at high settings.** It compares room and voice over a third of an octave, with smoother gain changes. 100 % now does about what 80 % did.
- **Resonance is more selective.** It works from 1.2 kHz up, only on narrow peaks that ring for at least 80-160 ms (a vowel's formants move on sooner), at most 8 dB. At 100 % it no longer dulls a clean voice.
- **Settings come back exactly.** Some hosts (and pluginval's tests) could leave a switch slightly off its step, such as Pitch Correction, a note button, DELAY or SYNC; reopening a project could then miss restoring it. Each control's exact position is now saved too, and older projects load as before.
- **Linux:** the standalone app file is now called `OpenVocalStudio` (no spaces).
- **Linux crash fixed:** switching Mix / Track mode or pitch correction while the DAW restarted its audio (a new sample rate or buffer size, a device restart, loading a project) could run the plugin's setup twice at once and crash the DAW, and so could removing the plugin (or closing the project) just after such a switch. Found with pluginval while testing this release; Windows wasn't affected.
- **Tests:** VocalTest gains checks for the section switches, setup during a Mode change on two threads (the Linux crash above), pitch targets (Key, Scale and the note buttons at 44.1, 48 and 96 kHz), Breath, De-ess at real levels, De-room's warble and Resonance, plus tools that measure the pitch correction and every control on a recording (`--diag-pitchfile`, `--diag-controls`, `--diag-breathfile`).
- Your projects load as before (with every section on). Breath, De-ess, De-room and Resonance sound different at the same settings, so check vocals mixed with them.

## What's new in 1.3.2

- **Linux beta:** a native Linux build with VST3, LV2 and the standalone app, published as a separate pre-release (see [Linux (beta)](#linux-beta)). The Windows download is unchanged apart from the points below.
- **About box:** it now gives the contact for questions, ideas and problems: openstudio.plugins@gmail.com or GitHub Discussions.
- **Plugin info:** DAWs that show a plugin's vendor details now list the website and the contact email.
- **Building from source:** the `DfnCheck` developer test (Windows-only) is skipped on other systems, so the source zip builds on Linux as it is.
- **Tests:** `PluginHostTest` also checks that the editor opens, and on Linux tests the LV2 as well as the VST3.
- No change to the sound; projects and presets load as before. A THE_LAB run on 1.3.2 gives the same numbers as on 1.3.1.

## What's new in 1.3.1

- **Key detection finds the right key.** A song in C, whose vocal sits on D for much of the time, read as D minor. Two things went wrong:
  - the detector listened only to the sung melody, one pitch at a time, so on chords or a full mix it heard phantom low notes;
  - it matched that against Krumhansl & Kessler's 1982 key profiles, which take a heavily used second note (D in C major) for a minor tonic.

  Now:
  - it reads the key from the whole spectrum of the input, before any cleanup, so a full mix works too;
  - when it hears a solo voice, it counts the sung notes themselves instead;
  - it matches against Temperley's 2007 key profiles, which give a major key's second note real weight;
  - it estimates the tuning, so a song at A = 432 Hz lands right;
  - outside ANALYZE it slowly forgets (about a minute), so the "Detected" key follows the song that's playing.

  On the vocal that read as D minor, it now says C major. On synthetic melodies, chords and songs in all 12 keys it gets 364 of 408 right; the old method got 189 of 300 on the first three of those sets. The "% sure" next to the detected key now reads 100 % when the key clearly leads; ANALYZE and **Use Detected** set it from 15 %.
- **Pitch correction handles legato.** After a smooth glide to a new note, the slowly moving note center used to drift over from the old note: for a moment the voice was pulled toward the notes in between, then past the new one, and the new note was corrected only after about half a second. Now a glide that settles on a new pitch starts a new note right there:
  - a note 20 cents sharp after a glide is corrected to 0.2 cents (was +19);
  - the largest overshoot after a note change is 4.6 cents (was 23.6).
- **Corrections arrive on time.** Each decision now uses the 20–40 ms of what follows in the same note, which the grain placement had to wait for anyway (the latency is unchanged):
  - after a scoop into a note, the overshoot is 2.3 cents (was 13.9);
  - on a slow drift within a note, 10 cents (was 15);
  - **Speed** at 100 % now flattens vibrato (to 55 %) as a fast setting should; it used to widen it (to 112 %).
- **New, more natural defaults: Strength 85 %, Speed 45 %, Tolerance 5 cents** (were 70 %, 35 %, 8 cents), and so in the Natural Polish preset:
  - Speed 45 % is the fastest setting that still leaves vibrato alone (99 %); slower settings don't keep more of the singing, they only lag more;
  - a note 30 cents off now ends 9 cents off (was 15), one 15 cents off ends about 6 cents off, and notes within 5 cents are left alone.

  Your projects keep their own settings; the other presets keep their own pitch character.
- **Measured with THE_LAB:**
  - with pitch correction off, every number is the same as 1.3.0;
  - with it on, buffer sizes, recall, sessions and knob moves are all exact or clean;
  - its distortion warning with pitch correction on is the test tone being corrected (999.76 Hz is 21 cents above B5 and moves 13.6 cents toward it). See "Measuring Open Vocal Studio with THE_LAB".

## What's new in 1.3.0

- **Vocal Studio is now called Open Vocal Studio.** It's the same plugin, with the same ID, so your projects and presets load as before. The installer removes the old "Vocal Studio.vst3"; if you copy the plugin by hand, delete the old one yourself, or your DAW sees two copies. The standalone app asks for its audio device setup once, because its settings are kept under the new name.
- **A look shared with Clean Tone Studio and Open Mastering Studio:**
  - the title reads OPEN VOCAL in white and STUDIO in blue, with the version right after it;
  - section titles have a short underline;
  - knob values are plain text with their units ("60 %", "80 Hz", "+1.5 dB", "25 ms", "1.6 s", "8.0 cents"), and your DAW shows the same text;
  - buttons that stay lit are in capitals (ANALYZE, PROCESSED, ON, SYNC, LOOP); buttons that do something once are not: **Use Detected**, **Flat**, **Open...** and **Save Processed...**.
- **The info line** at the top right shows the latency, the denoiser in use and how far ORIGINAL is turned to match the processed level ("original −0.6 dB"). The mode is in the Mode box next to it.
- The sound hasn't changed: a THE_LAB run on 1.3.0 gives the same numbers as on 1.2.6.

## What's new in 1.2.6

- **Play a file and save it processed, in the standalone app.** A new FILE strip at the bottom of the standalone window (the plugin doesn't need one: it gets its audio from the DAW):
  - **OPEN...** loads a recording: WAV, AIFF, FLAC, MP3 or Ogg Vorbis, mono or stereo, up to 30 minutes.
  - **PLAY / STOP**, **LOOP** and a position bar you can click or drag. A file at a different sample rate from the sound card's is converted as it plays.
  - **SAVE PROCESSED** runs the whole file through a copy of the chain with the current settings. It writes a 24-bit stereo WAV at the file's own sample rate, with the latency taken out so it lines up with the original. When Reverb or Delay is on, 4 s are added at the end for the tail. It saves in the background, so you can keep listening.
  - **LIVE | FILE** chooses what you're processing. LIVE is the sound card's input, so singing through the app works exactly as before.
  - In the tests, playing a file gives exactly the same output as the same audio coming in through the input, and the saved file matches it sample for sample.
- **A/B is now a PROCESSED | ORIGINAL switch.** The lit button shows what you're hearing. The single A/B COMPARE button didn't show which one was playing.
- **USE DETECTED says what it did.** It's a one-shot button: it copies the detected key into Key and Scale, and the status line now confirms it ("Key set to A minor."). It's greyed out until a key has been detected. Clicked that early, it used to set C major without a word; now it says to sing a little longer and leaves Key and Scale alone.
- **The Doubler goes further.** The one knob now turns up three things together:
  - the copies' level, up to 3 dB below the voice (1.2.5 stopped at 6 dB below);
  - how far their timing wanders, up to ±3 ms (was ±1.6–2 ms);
  - and with it the slight detuning that a real second take has, up to about 8 cents, with a slower wander so it never warbles.

  Most of the extra is in the upper half of the knob; at 30 % it sounds much as before.

## Measuring Open Vocal Studio with THE_LAB

THE_LAB measures with noise, steady tones, sweeps and pink-noise "music". That's exactly what a vocal denoiser is built to remove. With **Denoise above 0**, in either mode:

- the sweep comes out 17–21 dB down;
- the steady tone is removed after a few seconds;
- the "music" is about 20 LU quieter;
- because the denoiser adapts to those signals over several seconds, THE_LAB also reports controls that "stay broken", a sound that "shifts" between sample rates, and a transport failure.

**The Doubler** above 0 trips THE_LAB too, for a different reason. Its two copies sit on slowly wandering delays, so the output is never quite the same twice. THE_LAB then can't measure a frequency response (every point reads the same), reports that left and right differ, finds sidebands around its test tone and flags controls as "staying broken".

How THE_LAB decides a control "stays broken": it compares the sound after the control returns with the sound before it moved, within one run. Anything that changes over time fails that, whichever control moved. With the Doubler at 100 %, THE_LAB even flagged Reverb Mix with the reverb off, Delay Mix with the delay off and Pitch Tolerance with pitch correction off: controls that do nothing in that setup.

All of this is by design: making those runs pass would make the denoiser worse at its job and the Doubler stop sounding like a second take.

**To measure the channel itself, set Denoise and Doubler to 0** (Doubler is 0 in every preset except Pop Lead). That's how every clean run below was made:

- 1.2.5, both modes, pitch correction on or off; 1.2.6 and 1.3.0 in Mix mode; 1.3.1 in Mix mode with pitch correction on or off and in Track mode with it on; 1.3.2 in Mix mode: Stress GOOD, Software GOOD, 0 extremes failures;
- exact latency and bypass;
- identical output at every buffer size;
- sample rates within 0.3 dB.

This also explains two older THE_LAB findings I couldn't reproduce at the time: the 96 vs 48 kHz difference (1.1.0) and the −16 dB Track-mode sweep (1.2.0). Both disappear at Denoise 0.

**With pitch correction on**, THE_LAB's distortion test warns, and in Track mode calls it aliasing. That's its 999.76 Hz test tone being corrected: it sits 21 cents above B5, so at the default settings it moves 13.6 cents to 991.7 Hz. THE_LAB still measures at 999.76 Hz, where little is left, so its "THD" and "spur" figures there are about 30 dB too high. Rendered here, the moved tone's second harmonic is at −51 dB (`VocalTest --diag-labtone`). Turn pitch correction off to measure the rest of the channel.

In Track mode, a 6.3 kHz tone also shows tiny spurs every 750 Hz below it, at −87 dB and lower. They come from the low-latency spectral stage's 64-sample frames (resonance, smooth, de-ess), not from pitch correction, and Mix mode has none.

With the Doubler at 100 %, the parts THE_LAB can judge are clean too: no clicks when controls move, identical output at every buffer size, after recall and in two instances, and sample rates within 0.5 dB.

## What's new in 1.2.5

- **New Consonant control** (TONE section, with a **K** meter under DYNAMICS). It softens the click of hard consonants (K, T, hard C) for just that moment, with a dynamic dip around 3.5 kHz. Vowels and sibilance are left to the other controls. In Mix mode it shares De-plosive's 3 ms look-ahead, so it adds no latency. In a test, a K burst comes out 6 dB (Track mode) to 8 dB (Mix mode) quieter at 100 %, and the vowels around it don't change. It starts at 0 %, so your projects and presets sound as before; try 30–50 % on a clicky take.
- **Reverb has a lit OFF / PLATE / ROOM switch** instead of a drop-down, like the PITCH ON and DELAY buttons. Controls of a section that's off are dimmed: the reverb's when Reverb is off, the delay's when Delay is off, and pitch correction's when it's off. You can still set them in advance.
- **The version is shown** under the VOCAL STUDIO title, and in the standalone app's title bar.
- **The first phrase after room tone isn't squashed any more.** The denoiser cleans room tone to near-silence. The rider and compressor used to learn that as the voice's level, then compress the first phrase hard while they caught up over several seconds. Now, when the level stays more than 12 dB above what they learned for 0.3 s, they take it at once. A short shout doesn't trigger this.
- **Pitch correction leaves tones above the singing range alone.** A whistle, a high-pitched whine or a test tone above about 1.1 kHz was taken for a low note (a multiple of its period) and pitch-shifted. Tones at 1.5–10 kHz now pass untouched.
- **The host shows the preset you picked.** A preset chosen in the plugin window used to leave the host showing the previous one.
- **Exactly the same output at every buffer size, also while Consonant, De-plosive, the EQ or the Rumble filter are moving.** They used to time their filter updates by the position inside the host's buffer.

## What's new in 1.2.1

After a THE_LAB measurement of 1.2.0 in Track mode (Denoise 60 %, pitch correction on), these were fixed:

- **Track mode no longer fades long notes.** Its spectral denoiser learned anything lasting more than about 2 s as noise, a held note included, and turned it down by up to 18 dB. (This release also said that was THE_LAB's −16 dB frequency response. It wasn't: that comes from the denoiser removing THE_LAB's own test signals; see "Measuring Open Vocal Studio with THE_LAB" above.) It now has the same voice guard as the neural denoiser: a sung note that stands well above the quietest moments of the last 6 s loses at most 2 dB. A steady tone through Track mode now loses 1.7 dB (1.2.0: 15.5 dB).
- **Pitch correction holds steady in noise.** Background noise pulled the pitch measurement sharp and now and then made it slip an octave, so on a noisy take the correction could wander by ±20 cents. Now:
  - the pitch is measured on a high-passed copy of the input;
  - a reading that jumps away for a frame or two is ignored (a real note change is followed after 30 ms).

  On a tone with noise only 15 dB down, the correction now stays within 2 cents of its target.
- **The rider and compressor follow a lasting level drop.** If the voice got more than 15 dB quieter for good (a quieter take, or the Input turned down), they kept the old level, so the compressor stopped compressing. After 2 s at the new level they now relearn it within about 4 s. The de-esser and smoothing got the same fix.
- **Pitch correction lines up again after a setting change.** On a steady tone, after Strength or Tolerance moved and came back, the output never lined up with an untouched copy again. While the pitch holds perfectly still, the shifted grains now drift onto a grid that depends only on the input (at most 0.2 % per period, inaudible). A sung voice never triggers this.

**What THE_LAB may still show, by design:**

- In Track mode, too, a constant tone counts as noise once it has lasted about 6 s, like a hum.
- If there's noise in the signal, pitch correction keeps the same pitch and level after Strength or Tolerance moves and comes back. Its waveform doesn't line up exactly with an untouched copy, though: the phase of a shifted signal depends on its history.

(Later runs showed that THE_LAB's "stays broken" results came from the denoiser, not from pitch correction: with Denoise at 0 and pitch correction on, THE_LAB reports no extremes failures.)

## What's new in 1.2.0

After a THE_LAB measurement of 1.1.0, these were fixed:

- **Stopping and starting the DAW no longer changes the level afterwards.** The denoiser keeps its state through digital silence and continues from the last full frame of signal. The rider and compressor hold their gain while the level falls away, and wait 0.4 s after silence before they relearn the voice's level. They also no longer ride up a fading phrase tail or a breath. After a 2 s stop, the level comes back within 0.7 dB of an uninterrupted run (1.1.0: up to 2 dB).
- **A constant buzz or hum is removed again.** In 1.1.0 the denoiser's voice guard could mistake a constant, tonal buzz for a voice and protect it. Now the guard measures the noise floor from every frame, so a steady buzz counts as noise: 38 dB of a 100 Hz buzz is removed. A sung note is still protected, because it stands well above the quieter frames between phrases. A long held note now loses about 4 dB through the whole default chain (1.1.0: 7 dB).

**What THE_LAB will still show, by design.** Open Vocal Studio is built to keep the voice and remove everything else, and THE_LAB measures with test tones, sweeps and noise, which aren't a voice.

- At the default Denoise of 60 %, a constant test tone or sweep is treated like hum or whine and turned down by up to about 24 dB. THE_LAB reports this as a low gain at 1 kHz and as "level-dependent" or "time-variant".
- Pitch correction moves a 999.76 Hz test tone toward B5 (987.77 Hz), which THE_LAB lists as a non-harmonic peak at 995 Hz.
- The output limiter (−1 dBTP) turns down test signals that peak near 0 dBFS.

To measure the channel itself, set Denoise to 0 and turn pitch correction off.

THE_LAB also reported an 18.6 dB difference at 960 Hz between 96 and 48 kHz. I couldn't reproduce it. With white and pink noise at −12 to −40 dBFS, measured over the first seconds or later, every stage matches within 0.2 dB. The exception is the neural denoiser, which differs by up to 4 dB, and only in bands below 200 Hz where it has already removed 16–40 dB of the noise.

## What's new in 1.1.0

After a THE_LAB measurement of 1.0.0, these were fixed:

- **The neural denoiser runs inside the plugin.** Open Vocal Studio now has its own DeepFilterNet3 engine instead of ONNX Runtime. It runs frame by frame on the audio thread, and its output matches the original model in ONNX Runtime to within 0.000002. That gives:
  - **no memory allocation while audio plays** (1.0.0 allocated in every buffer);
  - **the same output on every run and at every buffer size** (1.0.0 could differ when a DAW rendered faster than real time);
  - **Mix-mode latency of about 167 ms instead of 637 ms**;
  - **no 20 MB DLL** in the package.
- **Steady notes and test tones survive.** The denoiser's voice guard now recognizes tonal frames. The resonance control only reacts to what rises above the voice's usual shape, so a steady tone isn't treated as a resonance.
- **Pitch correction:**
  - It leaves the first 60 ms of each note alone, until it can tell a held note from a glide.
  - After a correction it drifts back into exact alignment with the input. In 1.0.0 a sweep could come out time-shifted, which THE_LAB read as inverted polarity.
  - Its tiny DC offset is gone: the rumble filter now comes after it.
- **New tests** (VocalTest) reproduce THE_LAB's checks: a steady tone, sweep polarity, Rumble Filter extremes, 48 vs 96 kHz on noise, run-to-run repeatability and a count of memory allocations in the audio callback.

**By design:** Open Vocal Studio processes the voice in mono. A stereo input is summed, so a left-only input also comes out on the right, which THE_LAB reports as channel leakage. The doubler, delay and reverb are stereo around the mono voice.

## Presets

**Factory presets:** Natural Polish (the default), Pop Lead, Intimate Ballad, Rock Lead, Spoken Word and Tracking (Low Latency).

**Your own presets:** **Save** (next to the preset box) names the current sound and keeps it under **My Presets**; if the name exists, the button changes to **Replace**. **Delete** removes one of yours (click twice; it goes to the Recycle Bin). "(edited)" after the name means knobs have moved since it was loaded; pick it again to go back. Your presets are `.ovspreset` files in `Documents\Open Vocal Studio\Presets` (`~/Documents/Open Vocal Studio/Presets` on Linux), shared by the app and the plugin; an open window picks up presets saved elsewhere within about 2 seconds. Copy the folder to move them to another computer. Your DAW's program list shows the factory presets; your own are in the plugin's preset box, and a project remembers which one it uses.

**What a preset saves:** the sound. Every knob and switch in CLEAN, PITCH, TONE, TONE EQ, DYNAMICS and SPACE, including the sections' ON switches, the tone EQ curve, and Mix / Track mode (the Tracking preset switches to Track).

**What a preset leaves alone** (factory presets and your own), because it belongs to your recording, your mix or your song rather than the sound:

- **PROCESSED | ORIGINAL**: a listening aid.
- **Input** and **Output**: the levels for this recording and this mix.
- **Key**, **Scale** and the **note buttons**: the song's key (ANALYZE and **Use Detected** set them).

(Before 1.3.11, presets also set Input, Output, Key, Scale and the note buttons; picking one reset the key to C chromatic.)

## Two modes

| Mode | Latency (48 kHz) | Use it for |
|---|---|---|
| **Mix (best quality)** | about 167 ms, reported to the DAW, which compensates automatically | Mixing. Uses the neural denoiser and the finest analysis. |
| **Track (low latency)** | 5.8 ms with pitch correction off, 55 ms with it on | Recording through the plugin. Spectral denoiser and shorter analysis windows. |

Cubase and other DAWs compensate plugin latency on playback, so in Mix mode everything stays in time. Don't monitor a live singer through Mix mode. Switch to Track mode (or the Tracking preset) while recording, then back to Mix.

## Signal chain

The vocal is processed in mono (a voice is a mono source); the doubler, delay and reverb are stereo around it.

Each section (CLEAN, PITCH, TONE, TONE EQ, DYNAMICS, SPACE) has an **ON** switch. Off sounds exactly like its knobs at zero, with the same latency and no clicks; its controls are dimmed but keep their settings, and can be set in advance. Input and Output aren't switched.

**Input → Denoise → De-plosive + Consonant → Pitch → Rumble filter → [Spectral stage: De-room, Resonance, Smooth, De-ess] → Breath → Tone EQ + Air → Rider → Compressor → Doubler / Delay / Reverb → Output → True-peak limiter (−1 dBTP)**

### CLEAN

- **Denoise**: removes noise, hum, hiss, room tone and headphone bleed around the voice.
  - In Mix mode it uses **DeepFilterNet3**, a neural network trained to separate a voice from noise. Open Vocal Studio runs it with its own streaming engine: about 0.36 ms of work per 10 ms frame (under 4% of one CPU core). It adds 40 ms of latency, never allocates memory, and gives the same result every time.
  - A **voice guard** stops it from thinning long, steady sung notes. A frame that is clearly a voice (far above the noise floor, or tonal) can lose only 2-3 dB; gaps and noise get the full cleanup.
  - In Track mode (or if the neural engine can't load) it uses a classic spectral denoiser (minimum statistics with a Wiener gain), with the same voice guard.
- **De-room**: pulls back room reflections and reverb recorded with the voice (late-reverberation suppression). It compares the room's estimated level with the voice over a third of an octave and changes its gains smoothly, so even 100 % doesn't warble on vibrato.
- **De-plosive**: detects low-frequency bursts (P, B) and applies a dynamic low shelf only during them. At rest it's exactly flat. In Mix mode a 3 ms look-ahead catches the start of the burst.
- **Rumble Cut**: 24 dB/oct high-pass, 20–300 Hz (default 80 Hz).
- **Input**: gain before everything.

### PITCH

Natural pitch correction: it corrects the **center** of each note and leaves how it's sung alone.

- **Pitch tracking:** YIN at about 12 kHz, refined at the full sample rate, so it's sub-cent accurate up to high notes. It works on a high-passed copy of the input, so low-frequency noise can't pull it sharp. A reading that jumps away for a frame or two (an octave slip in noise or breath) is ignored.
- **Note center:** a slow average of the sung pitch is pulled toward the nearest allowed note. Vibrato, scoops and expressive bends stay exactly as sung.
- **Notes:** each note starts after silence, at a jump, or (legato) where a glide settles on a new pitch; its center starts there instead of drifting over from the previous note. The first 60 ms of a note stay as sung (scoops are natural).
- **In between notes:** a voice near the halfway point between two allowed notes is corrected less and less toward the midpoint, instead of being pushed to one of them; a voice clearly on another allowed note is left there; and in a fast legato passage, the moments between two notes stay as sung.
- **Slides** (pitch moving faster than about 4 semitones/s) fade the correction out, so glides between notes sound natural.
- **Timing:** each correction is worked out with what follows in the same note, so the center doesn't lag behind the voice. In Track mode that is the next 20 ms (the time the grain placement needs anyway). In Mix mode the corrector listens to the input before the denoiser, which already delays the voice, so it looks about 77 ms ahead at no extra latency.
- **Shifting:** TD-PSOLA. It shifts the pitch without moving the formants, so the voice keeps its character, with sub-sample grain placement. With Strength at 0 the corrector is bit-transparent. On a sung voice, its result is as clean as a perfect re-synthesis at the new pitch.

The controls:

- **Strength** (default 85 %): how far an off note is pulled. 100 % means all the way.
- **Speed** (default 45 %): how quickly the correction follows. Up to about 45 % vibrato stays as sung; low settings fix only the long-term intonation but lag more; high settings tighten the pitch and flatten vibrato (100 % leaves about half of it).
- **Tolerance** (default 5 cents): deviations smaller than this are left alone.
- **Key / Scale**: choose from Chromatic, Major, Minor, Harmonic Minor, Melodic Minor, Major and Minor Pentatonic, Blues, Dorian and Mixolydian. **ANALYZE** or **Use Detected** sets them from the key detector:
  - it reads the input's spectrum (harmonic pitch-class profile, tuning estimated), or the sung notes when it hears a solo voice;
  - it matches that against Temperley's key profiles;
  - the detected key and how sure it is ("Heard: C major (80% sure)") are shown next to **Use Detected**, which copies the key once and is greyed out until a key is clear enough; pitch correction uses only Key and Scale, never the heard key directly;
  - outside ANALYZE it follows roughly the last minute of music.

  Chromatic corrects to all 12 notes and doesn't use Key, so Key is dimmed then.
- **Note buttons**: turn a note off to keep the correction away from it. Notes outside the Scale are dimmed, because they aren't used.
- **Corrects to**: PITCH's title row says which notes it pulls toward ("Corrects to C Major: ..." or "Corrects to all 12 notes (Chromatic)").
- **Readout**: the current note and how many cents are being corrected.

### TONE

- **Resonance**: finds narrow regions above 1.2 kHz that ring well above the voice's own usual shape and turns them down only while they ring, by at most 8 dB. A peak has to last 80–160 ms first: a vowel's formants move on sooner, so they're left alone, and so are the harmonics (the analysis is smoothed across frequency).
- **Smooth**: softens a harsh 2–5 kHz edge when it pokes out relative to the rest of the voice.
- **De-ess**: reduces only the sibilant band (above about 4.5 kHz) when an S rises above a threshold that follows the voice's level (real esses sit about 30–40 dB below the loudest sung frames; higher settings reach lower). The rest of the voice isn't dulled.
- **Consonant**: softens the click of hard consonants (K, T, hard C). It reacts to a short burst in the 1.8–9 kHz band that rises suddenly and carries most of the sound at that moment, and dips around 3.5 kHz for just that moment. A vowel's onset doesn't qualify, and a held S only at its very start (De-ess handles the rest). At 0 % (the default) it's exactly flat.
- **Breath**: turns down breaths between phrases, by up to 20 dB. It listens to the raw input: a breath is sound without a pitch period, below the voice's own level (learned from sung frames) and above the background. Higher settings turn breaths down further and also catch louder ones. In Mix mode it hears about 165 ms ahead, so a whole breath is turned down from its first moment; in Track mode it can only catch a breath after about 100 ms.
- **Air**: high shelf above 12 kHz.

### TONE EQ

Nine bands an octave apart (63 Hz to 8 kHz, plus a 12.5 kHz shelf). **ANALYZE** measures the long-term spectrum of the voice and fits the bands toward a reference curve for a finished lead vocal. The match is 80% of the difference, at most ±6 dB per band, and it never boosts the deep lows. You can edit the bands afterwards. **EQ Amount** scales them; **Reset EQ** sets them all back to 0 dB. The display shows the EQ curve, with the live reduction of the spectral stage shaded underneath.

### DYNAMICS

- **Rider**: evens out the level between phrases (up to the set range in dB) before the compressor, so the compressor can work gently.
- **Compress**: vocal compressor whose threshold follows the voice's own level, so the same setting gives the same control at any input level. Both the rider and the compressor follow a lasting change of level: a drop after 2 s, a jump of more than 12 dB after 0.3 s (the voice coming in after room tone). A single quiet word or a short shout doesn't move them.
  - Soft knee.
  - Program-dependent release: short peaks recover fast, sustained compression slowly.
  - Automatic make-up gain.

The meters show the rider's gain, the compressor's reduction, de-essing (S), de-plosive (P), Consonant (K) and Breath (B).

### SPACE

- **Reverb**: the **OFF / PLATE / ROOM** switch shows the active choice lit.
  - **Plate** is bright and dense, with no early reflections.
  - **Room** is shorter and darker, with early reflections.
  - **Off** turns it off; its controls are then dimmed (as are the delay's when Delay is off, and pitch correction's when it's off).
  - Both are a 16-line feedback delay network with frequency-dependent decay. Controls: Mix, Decay, Pre-delay and **Duck** (the reverb backs off while the voice sings and blooms in the gaps).
- **Delay**: a short slap delay.
  - Free time is 60–150 ms. With **SYNC** on, it follows the DAW tempo with note values from 1/64 to 1/8, including triplets and dotted values.
  - Controls: Feedback, Mix, Duck and Width (ping-pong).
- **Doubler**: double-tracked width, made from two short (12 and 19 ms), slowly wandering delays panned left and right. The knob raises the copies' level (up to 3 dB below the voice), how far their timing wanders (up to ±3 ms) and, with it, their slight detuning (up to about 8 cents). Low settings give a subtle width, high settings a clear second take.

### OUTPUT

Output gain, input/output meters and the true-peak limiter (−1 dBTP, 4× oversampled detection) that keeps the plugin from ever clipping.

### FILE (standalone app only)

The strip at the bottom of the standalone window plays a recording through Open Vocal Studio and saves it processed.

- **LIVE | FILE**: what you process. LIVE is the sound card's input; FILE is the loaded recording.
- **Open...**: WAV, AIFF, FLAC, MP3 or Ogg Vorbis, mono or stereo, up to 30 minutes. A file at a different sample rate from the sound card's is converted as it plays.
- **PLAY / STOP**, **LOOP**, and the position bar (click or drag to move).
- **Save Processed...**: the whole file through a copy of the chain with the current settings, as a 24-bit stereo WAV at the file's own sample rate. The latency is taken out, so the result lines up with the original. With Reverb or Delay on, 4 s are added at the end for the tail. Saving runs in the background, and the status line shows its progress.

For a sample-exact line-up with the original, use WAV, AIFF or FLAC: Windows' MP3 decoder keeps the encoder's short silence (a few tens of milliseconds) at the start of the file.

## Measurements and tests

Measured results are in [Reports/measurements.md](Reports/measurements.md). Run `VocalTest.exe --lab Reports\measurements.md` to regenerate them. The tests cover:

- **Latency:** reported equals measured in both modes at 44.1, 48 and 96 kHz.
- **Transparency:**
  - neutral settings null to −137 dB at 48 kHz;
  - the output is bit-identical at any host block size, also while Consonant and De-plosive are at work;
  - silence in gives silence out.
- **Safety:**
  - no clicks when any control jumps from one end to the other;
  - the true peak stays under −1 dBTP with every control at maximum;
  - no NaN or Inf values.
- **Each processor:**
  - pitch correction lands off notes within about 1 cent;
  - the de-esser takes 7.5 dB off sibilance and leaves the vowels alone, also with esses at real levels (far below the vowels);
  - Breath turns down breaths between phrases and leaves the singing alone, in both modes;
  - De-room doesn't warble on a vibrato note in a reverberant room, and Resonance turns down a lasting ring while leaving a clean voice alone;
  - each section's ON switch: off is bit-identical to its knobs at zero, with the same latency and no clicks;
  - Key, Scale and the note buttons send each note to the nearest allowed note, in both modes at 44.1, 48 and 96 kHz;
  - the de-plosive takes 10 dB off a thump;
  - Consonant takes 6–8 dB off the burst of a K and leaves the vowels within 0.3 dB;
  - the denoisers raise the SNR on real speech;
  - a long, steady note survives the cleanup, in both modes;
  - pitch correction holds a tone in noise within 3 cents of its target;
  - the rider and compressor follow a lasting level drop, and don't squash the first phrase after room tone;
  - pitch correction leaves tones above the singing range alone;
  - after a pitch setting moves and returns, a steady tone lines up with an untouched copy again;
  - Analyze finds the key and fixes the tone of a deliberately boxy, dull voice; Use Detected leaves Key and Scale alone until a key has been detected.
- **Key detection:**
  - ANALYZE finds the key of a song in C whose verse leans on D, F and A (1.3.0 said D minor), of a melody over chords in E minor, of a song tuned to A = 432 Hz, and of chords alone in Track mode;
  - a solo melody ("Mary Had a Little Lamb") is right in all 12 keys;
  - the running detected key follows a change of song.

  `VocalTest.exe --diag-key` compares methods on 408 tests in all 12 keys; `--diag-keyfile <files>` reads recordings.
- **Natural correction:** on sung phrases with known pitch curves,
  - notes reached by a glide are corrected and not overshot;
  - vibrato is kept at the default Speed and flattened at 100 %;
  - scoops stay as sung;
  - a slow drift is followed without a large overshoot.

  `--diag-natural` and `--diag-defaults` have the full measurements, and `--diag-labtone` renders THE_LAB's distortion tones.
- **On your own recordings:** `--diag-pitchfile <file> [--key K --scale S --track]` lists every note before and after pitch correction and saves the corrected WAV; `--diag-controls <file> [--only Name]` measures what each control does to the recording; `--diag-breathfile <file>` lists the breaths it finds.
- **File player (standalone):** a played file gives exactly the same output as the same audio through the input; Save Processed matches live processing sample for sample with the latency taken out; a 44.1 kHz file plays at the right pitch and level at 48 kHz. `VocalTest.exe --diag-load <files>` opens files with the app's loader (WAV, AIFF and FLAC load bit-exact).
- **Recall and CPU:** state recall and the CPU cost per mode.

Also:

- `PitchCheck.exe` checks the pitch corrector on its own.
- `DfnCheck.exe` checks the neural engine on its own (chunked streaming against one-pass processing, and against the original model in ONNX Runtime).
- `PluginHostTest.exe "…\Open Vocal Studio.vst3"` loads the finished VST3 the way a DAW does.

## Building

On Linux, see [Linux (beta)](#linux-beta) for the packages and commands; the rest of this section is for Windows.

You need Visual Studio 2022 (Build Tools) and CMake 3.22 or newer. Unpack the source to a short path such as `C:\src`, because deep folders run into Windows' 260-character path limit.

```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
```

```powershell
cmake --build build --config Release
```

```powershell
pwsh -File Tools\package.ps1
```

`external/` holds JUCE 8.0.4, the ASIO SDK and the DeepFilterNet3 ONNX model files, which the build embeds in the plugin.

From the GitHub repository, JUCE comes in as a git submodule (pinned to 8.0.4), so clone with `--recursive`, or run `git submodule update --init` after a plain clone. The source zip on the Releases page already contains everything.

The source zip also holds ONNX Runtime 1.32.0 in `external/onnxruntime` (headers and the Windows x64 DLL from Microsoft's NuGet package); the git repository leaves it out. Only the `DfnCheck` developer test uses it, to check Open Vocal Studio's own engine against the original model, and the build skips that test when it's missing. The plugin and app don't contain it.
