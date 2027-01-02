### v2.7.27 (02/01/2027)
Improvements
- cOPIA: bidoo-dsp brought up to date (0477453, F-2197). Same sound: in the library, a vocoder bank whose carrier turns from mono to stereo now starts its right side from where the left side is, where it started it from where it had stopped and the right side clicked (F-2168). cOPIA's Vocoder slot plays its chord of saws as a mono carrier, so it never takes that path. Saved patches load and sound as before.

### v2.7.26 (30/12/2026)
Improvements
- maGma, póUPrè, oAï, cANARd, OUAIve, eDsaroS, SPORE, fREIN: a sample read from 0.9x to 1x (a slice, a sample or a grain played a little lower than it was recorded, a 44.1 kHz sample played at its own pitch in Rack at 48 kHz, which reads at 0.92x, fREIN's tape in the first tenth of a stop or the last tenth of a start, and as it catches up at 1x) now goes through the 32-tap Good kernel of bidoo-dsp's readers, cut at the sample's own Nyquist, where it went through Hermite (F-2151). The slow kernel under 0.9x and the fast one over 1x now blend into it, over 0.88 to 0.9x and 1x to 1.02x, where they blended into Hermite, so a speed that moves across 0.9x or 1x still does not jump. The images of the top of the band, which came through at -16 dB at 0.92x, -18 dB at 0.95x and -28 dB at 0.98x under a noise read, are now under -98 dB; fREIN's break from 0.97x to 0.9x puts them 103 dB under a tone near the top of the band, where they were 9 dB under it. The band stays flat to 0.41 of the sample's rate (19.7 kHz for a 48 kHz sample), a little softer above it (-2.5 dB at 23 kHz). A read at exactly 1x on whole frames is still the sample itself, bit for bit. **Saved patches change sound**: what these modules play from 0.88x to 1.02x loses a metallic fizz above the top of its band. A read from 0.9x to 1x costs more, about 20 to 25 ns a mono voice and 27 to 32 ns a stereo one where it took 9 to 11 and 13 to 15 ns: about 1.2 % of a core more for 16 stereo voices at 48 kHz; the dearest reads (faster than 1x, over the semitone under an octave) cost what they did. Saved patches load as before.
- maGma, póUPrè, oAï, cANARd, OUAIve, SPORE, eDsaroS: a sample read faster than 1x (a slice, a sample or a grain played higher than it was recorded, eDsaroS's short fade when a voice starts again) now goes through the 64-tap kernels of the slow reads, on copies of the sample at a half, a quarter, an eighth and a sixteenth of its rate made with a 90 dB half-band filter, where it went through Hermite on copies blended from one to the next (F-2152, F-2154). The read from 0.9x to 1x blends into the kernel from 1x to 1.02x, and each copy into the next over the semitone under 2x, 4x and 8x, so a speed that moves across 1x or an octave does not jump. What folded back from above the new Nyquist, at -1 to -35 dB under a noise read from 1.05x to 12x, is now under -95 dB (SPORE's grains, up to 4x, too); the top of the band no longer sags (it fell by up to 4.7 dB at 2.8x, 8.5 dB in SPORE; it now stays within 0.6 dB), and a constant sample read fast no longer dips over its first and last frames. **Saved patches change sound**: what these modules play faster than 1x loses a metallic fold-back and gets the top of its band back. A read faster than 1x costs more, about 21 ns a mono voice and 27 ns a stereo one (42 and 51 ns over the semitone under an octave, where it reads two copies) where it took 12 to 15 and 19 to 24 ns: about 2 % of a core for 16 stereo voices played higher at 48 kHz. The copies take 0.94 times the sample's memory where they took 1.9 times, and SPORE's live copy 0.5 MB where it took 1.5 MB (at 48 kHz). Saved patches load as before.
- maGma, póUPrè, oAï, cANARd, OUAIve, eDsaroS, SPORE, fREIN: a sample read slower than 0.9x (a slice, a sample or a grain played lower than it was recorded, fREIN's tape as it stops and starts again, eDsaroS's short fade when a voice starts again) now goes through the kernel cOPIA's slow heads and pARtiCuLeS's slow grains use, cut at the sample's own Nyquist and blended in from 0.88 to 0.9x, so a speed that moves across 0.9x does not jump: the images of the top of the band, which came through at -11 to -25 dB, are now under -100 dB. **Saved patches change sound**: what these modules play slower than 0.9x loses a faint metallic fizz above the original top of its band. fREIN's tape now records a NaN or an infinity at its input as 0: the slow read would have played one back as about 140 broken samples. A slow read costs more, about 18 ns a mono voice and 25 ns a stereo one where it took 5 and 7.5 ns: about 1.4 % of a core for 16 stereo voices played slower at 48 kHz, and in SPORE up to about 13 % with 200 grains played lower at once (0.3 % at its defaults). The kernel's table is built when the module is added, not on the audio thread. Saved patches load as before.
- cOPIA, pARtiCuLeS: bidoo-dsp brought up to date (7b6663d). A pARtiCuLeS grain read between 0.88x and 0.9x now blends its two kernels, as cOPIA's slow heads already did: a speed that wobbles around 0.9x moves the top of the band smoothly, where it jumped by several dB. cOPIA's Vocoder slot falls to rest sooner after its input stops (each band under -80 dB lets go within 10 ms), with the same sound while it plays. **Saved patches change sound** only for pARtiCuLeS grains read between 0.88x and 0.9x, a little, in the top of the band. Saved patches load as before.
- cOPIA: bidoo-dsp brought up to date (db342bd). Same sound: in the library, a vocoder bank whose band layout changes while it plays now crossfades from its old bands, and cOPIA's Vocoder slot lays out its sixteen bands once, before it plays. Saved patches load and sound as before.
- cOPIA: bidoo-dsp brought up to date (810d999). Same sound: the Vocoder slot still lays out its sixteen bands once, when the sample rate is set. The update brings the library's band-layout designer, one background thread shared by every cOPIA in the patch; it stays idle (it wakes four times a second and finds nothing to do) and ends with the last cOPIA. Saved patches load and sound as before.
- aCiDe, antN, cOPIA, mIXeTTe, pARtiCuLeS, REI: bidoo-dsp brought up to date (b46eb75). cOPIA's Tape, Grain, Stretch and VSpeed slots read their history slower than 0.9x through the kernel its slow loops and pARtiCuLeS's slow grains use, cut at the history's own Nyquist (blended in from 0.88 to 0.9x): the images of the top of the band, which came through at -9 to -16 dB, are now under -92 dB. The windowed sinc that antN, pARtiCuLeS and cOPIA's Pitch read through now falls to zero at its edge: a gliding read no longer leaves faint lines at -76 dB (-109 dB now), with the same response. The parts that rest in silence (aCiDe, mIXeTTe, REI, pARtiCuLeS, cOPIA) count the silence from their last sounding sample rather than from the end of its block, so they fall asleep up to a block sooner, under their threshold. **Saved patches change sound**: cOPIA's slow Tape, Grain, Stretch and VSpeed heads lose a faint metallic fizz above the top of the band; the other changes sit far under hearing. Saved patches load as before.
- cOPIA: bidoo-dsp brought up to date (ffa14d8). The Delay has three more modes (Tape echo, BBD, Diffuse) and a fifth knob, Free (a time of 1 ms to 2 s, Sync at its bottom); the Gate has a fifth knob, Mode (Pattern, Drawn, Level). RAND and MUTATE leave those two knobs where they are and draw the others as before. Saved patches load with their Delay mode, their Delay synced and their Gate on its pattern: same sound, except a synced Delay longer than 2.5 s (1/2 under 48 BPM), which now plays its whole time (it stopped at 2.5 s). About 9 MB more memory per cOPIA at 48 kHz (33 MB at 192 kHz), same CPU.
- maGma, póUPrè, oAï, eDsaroS, OUAIve, cANARd, EMILE, PRiSME, baR, mINIBar, liMonADe, πlOT: code that neighbouring modules copied from each other now lives in one place: the slice players' module (maGma, póUPrè), loading a sample and its menu and file drop (maGma, póUPrè, oAï, eDsaroS, OUAIve, cANARd), the zoomable sample screen (eDsaroS, OUAIve, cANARd), the drawing screens (EMILE, PRiSME), the two compressors' knobs (baR, mINIBar), the panel knobs and buttons, liMonADe's keypad and πlOT's two move directions. Patches load, save and sound the same.
- cOPIA: the Gate's Drawn and Level modes can be set in the slot's right-click menu, under its knobs when the slot plays the Gate: Drawn steps, a level for each of the 16 steps (Reset the steps puts back the drawn pattern they start with), and Level threshold, -60 to 0 dB, where 0 dB is a 5 V input (-24 dB by default). Each scene keeps its own, MORPH blends them like the knobs, RAND and MUTATE leave them alone, and a slot keeps them when it changes effect. They are saved in the patch; saved patches load with the same steps and threshold as before and sound the same.
- antN: plays the streams it refused as not supported: HLS (.m3u8, live or not: the playlist's audio in AAC or MP3, in plain audio, MPEG-TS or fMP4 segments), Ogg Opus, FLAC (plain or in Ogg), MP4 / M4A (AAC) and WAV. The status line names them (HLS AAC, Opus, FLAC, MP4 AAC, WAV...). Opus is decoded by libopus 1.5.2 (BSD-3-Clause), FLAC by dr_flac; nothing needs a paid licence. Encrypted HLS and DASH are still not played. The station menu has two FLAC stations, Radio Paradise and its Mellow mix. Saved patches load with their station and play as before: the menu's 123 stations were each played before and after the change.
- pARtiCuLeS: a grain played slower than 0.9x (lowered by TUNE, V/O or DETUNE) now reads the recording through a kernel cut at the recording's own Nyquist, so the images of the top of its band stay 90 dB down; they came through at -12 dB (bidoo-dsp brought up to date, fb3cbc6). **Saved patches change sound**: grains played lower lose a faint metallic fizz above the original top of the band, and the very top of that band, from 0.41 to 0.5 of the sample rate (above 19.7 kHz at 48 kHz, before the grain lowers it), is a little softer. Grains from 0.9x up sound as before, bit for bit. 64 grains an octave down take about 2.4 % more of a CPU core (21 % against 18.7 %).
- cOPIA: a loop read slower than 0.9x of its own samples (the clock under 0.9 of the tempo it was captured at, a loop captured at 120 BPM played under 108 BPM, or a loop captured at a lower sample rate than Rack's: 48 kHz in Rack at 96 kHz) now goes through the same kernel as pARtiCuLeS's slow grains, cut at the loop's own Nyquist, so the images of the top of its band stay 90 dB down; they came through at -6 to -60 dB, -12 dB for a partial at 0.48 of the loop's rate (23 kHz at 48 kHz, heard at 12.5 kHz when the loop plays an octave down). From 0.88 to 0.9x (105.6 to 108 BPM for that loop) the read blends from one kernel into the other, so a tempo that moves there does not change the top of the band by steps. The kernel is now chosen for the clock's tempo: with a cable at CLOCK, the one or two samples at each pulse that move half or one and a half as far no longer take another kernel. At the tempo a loop was captured at (up to 1.001x), the read always takes the kernel that keeps the band flat to 0.44 of the loop's rate; the free-running clock's rounding could give it the one cut from 0.41 (-1 dB at 19.7 kHz at 48 kHz, -7 dB at 20.6 kHz, -25 dB at 21.6 kHz). pARtiCuLeS: the same slow kernel for a recording brought to Rack's rate when REC goes on, when Rack's rate is over 1 / 0.9 of the recording's (a recording at 48 kHz in Rack at 96 kHz). **Saved patches change sound**: loops read under 0.9x and those recordings lose a faint metallic fizz above the original top of their band, and the very top of that band, from 0.41 to 0.5 of the loop's or recording's sample rate (above 19.7 kHz at 48 kHz, before the slow read lowers it; -6 dB at 0.455, 21.8 kHz), is a little softer; a loop played at the tempo it was captured at can get back the top of its band, above 19.7 kHz at 48 kHz; with a cable at CLOCK, a few samples a pulse change at every speed. With the free-running clock, loops read from 0.9x up (but 1 to 1.001x) sound as before, bit for bit, and so do recordings brought to a lower rate or up by less than 1 / 0.9 (44.1 to 48 kHz). CPU, on one core of an i9-12900K: a read under 0.88x takes 3.5 ns more a sample (21.4 against 17.9 ns), one in the blend 13.5 ns more (31.3 ns, 0.065 % of a core at 48 kHz), one at 1 to 1.001x 4.8 ns less (17.5 against 22.3 ns); cOPIA's whole engine with a loop at 0.5x shows no change above its noise (1.21 against 1.19 % of a core, the noise up to 0.04).
- cOPIA: a slot can play the Vocoder, last in the slot's effect list (Vocodr on the screen): the input's 16 bands, from 100 Hz to 8 kHz, played by a chord of four saws, in mono (the input's two sides summed, the same sound on both), with five knobs: Root, Chord (Octaves, Fifths, Major, Minor, Sus4, Maj7, Min7; Minor by default), Octave, Release and Formant. Its bands are bidoo-dsp's shared vocoder bank: their envelopes follow each band's power, Formant glides over 15 ms instead of jumping (no click when it moves), and once the input is exactly 0 (no signal at all, not just a quiet one) and every band has fallen 140 dB, the slot plays exact silence (3 s after the input stops at the default Release, 60 ms). Saved patches load with the same effects and sound the same.

Fixes
- antN: in an MP3 stream that sends an ID3 tag between two songs (a radio sending each song's title and cover), the last frame of the song before the tag (about 25 ms, or the whole song when it lasts under ten frames) is no longer lost, and the tag is skipped whole, as is an ID3v1 tag ending the song: antN searched for audio inside them, where a cover picture can hold bytes that look like an MP3 frame.
- antN: an MP3 stream that starts with an ID3 tag over 512 KB (a heavy cover picture) now plays; antN gave up as "not supported". A tag of any size is skipped, at the start and, in MP3 and AAC streams, when one comes again later. A stream that sends more than 32 MB of tags and no audio is still refused.
- antN: a live HLS radio that numbers its segments from 0 again, or lower than the last one played, without saying so, no longer makes antN replay segments or skip new ones: it plays on from the first new segment. A playlist that jumps past antN's place (segments lost) plays on from the start of its live window, or 12 segments from its live end in a long timeshift window, its decoders started again as when segments were lost before. An older playlist from a lagging server plays nothing again.
- antN: an MPEG-TS stream or segment whose first bytes are not a packet no longer starts out of step: a stray sync byte before the first packet could make antN miss the stream's first program table and the audio before the next one. A packet start is now confirmed by the next packet.
- cOPIA: the Delay's Free knob reads Sync at its bottom, where the Delay plays its synced time; it read 1 ms.
- cOPIA: a change of the Delay's mode while it echoes no longer clicks: for 20 ms both modes' loops play and crossfade (bidoo-dsp brought up to date, 16e92a9). The Delay sounds as before otherwise, and saved patches load and sound the same.
- cOPIA: Initialize now puts back each slot's filter frequency and type, its LIVE or LOOP source and its Chance weight, in every scene, as a new module has them; they kept their values. Saved patches load and sound the same.
- cOPIA: Initialize now gives the rest of what a new module has: every slot unmuted, scene 1 drawn by Rand as a new module draws it (its pattern, seed and knobs; Initialize left it empty) and the other scenes back to a new module's seed. Double-clicking Filter frequency in a slot's menu gives back a new slot's frequency; it gave 1000 Hz. Saved patches load and sound the same.
- cOPIA, sOUNAiRe, ratEaU, zOù MAï and enCORE: the sliders of their right-click menus are now one slider that frees its value when the menu closes; cOPIA's and sOUNAiRe's were never freed, a little memory lost each time one of their menus opened. Same menus and values.

### v2.7.25 (29/12/2026)
Improvements
- zOù MAï, enCORE, PILOT and rEgIStRE: their sources are laid out in smaller parts (zOù MAï and enCORE's data, engine and panel; their engine's and PILOT's process cut into steps; rEgIStRE's screen, keyboard, mouse and drawing in their own files). Nothing changes on the panel or in the sound. Saved patches and presets load as before.
- aCiDe, cOPIA, fiLTRe, liMonADe, mIXeTTe, pARtiCuLeS, REI, TIARE: bidoo-dsp brought up to date (8d19389). cOPIA, REI and pARtiCuLeS no longer work out tables on the audio thread the first time they play: cOPIA's parameter table and filter range, the reverb's line spread and pARtiCuLeS's read kernel are built when the module starts or the sample rate changes. cOPIA's dry signal now waits as long as its slowest effect at every sample rate (it was early between 50 and 51 kHz and between 100 and 102 kHz, rates Rack does not offer). Same sound.

### v2.7.24 (28/12/2026)
Improvements
- aCiDe, antN, baR, mINIBar, cOPIA, fLAME, mIXeTTe, pARtiCuLeS, REI, RICOCHET: bidoo-dsp brought up to date (9a66c49). The guards that turn a NaN or an infinity into 0 use a cheaper test with the same result, and the library's code is laid out in smaller files (cOPIA's effects, the reverbs' process loop); same sound.

Fixes
- mIXeTTe and aCiDe: the ladder filter no longer starts again from rest when its oversampling changes (mIXeTTe's ladder option switched while a ladder plays, aCiDe at a note that moves it between 2 x and 4 x). For about a quarter second it answered as a fresh filter: in mIXeTTe a burst of what it holds back, up to 60 dB over it; in aCiDe a note's start 26 to 33 dB off its sound (46 to 49 dB now). It now plays on from where it was, and costs half the CPU, same sound (bidoo-dsp's DiodeLadder: 62 -> 30 ns per step).
- cANARd: a patch whose sample is saved in it but whose sample name is damaged (not text) no longer crashes Rack as it loads; the sample loads, without its name.
- fREIN: a break or a start no longer begins with a faint echo of the one before (0.2 V of a 5 V signal, its first few milliseconds), and a polyphonic channel that arrives during a break starts from silence instead of playing what an earlier run left on the tape (up to 5 V). The tape is now read on what each channel recorded since the break or start only.
- zOù MAï, enCORE and their expanders: the small lit buttons draw VCV's bezel from Rack itself instead of a copy shipped in the plugin, same look; the plugin no longer ships VCV's PJ301M jack drawing either, which nothing used. HCTIP's pitch shifter source now carries the notice of Stephan M. Bernsee's smbPitchShift it is derived from (Wide Open License), and antN's menu and the README show FAAD2's copyright message: Code from FAAD2 is copyright (c) Nero AG, www.nero.com.
Saved patches and presets load as before.

### v2.7.23 (28/12/2026)
The first release since 2.7.19: it also brings 2.7.20, 2.7.21 and 2.7.22 below, which were not released on their own.

Improvements
- mIXeTTe: new right-click option "Auto gain: a makeup set by COMP keeps the loudness", under Track compressors (COMP), on by default. On, each compressor has the makeup of 2.7.22: a static gain set by its COMP knob alone (from the threshold, the ratio and the character's knee, as in FabFilter Pro-C), never by the signal, so it does not pump; at the default character and times a track keeps its loudness within about 2 dB (a mix at -18 dBFS loses 8.4 dB at COMP 1 without it, 2.1 dB with it). Off, the makeup is 0 dB: the compressor only lowers the track, nothing comes out louder than what went in, and the peaks fall with it. Switching it glides, without a click, and costs no CPU. A patch saved before the option loads with it on, as it sounded.
Saved patches and presets load as before.

### v2.7.22 (28/12/2026)
New modules
- mIXeTTe: a DJ live mixer, 44 HP. Sixteen stereo tracks, each with a long fader whose slot is its meter, CUE and MUTE beside it, a one-knob filter (off and transparent at the centre), three aux sends, a pan and a crossfader side (A, thru or B). Each track also has a compressor, after its filter and before its fader, its sends and its cue (the cue hears it compressed), its detector linked on both sides: COMP at 0 leaves the track untouched and costs nothing; turning it up lowers the threshold (to -20 dB, 0 dB being 5 V) and raises the ratio (to 4:1) together, with a makeup that keeps the loudness within about 2 dB; the small light beside it shows the gain reduction, full at 6 dB. The menu sets, for all sixteen, the character (VCA by default, clean and tight on drums and full loops; FET, Opto, Vari-Mu) and the attack and release (fast 1 / 60 ms, medium 10 / 150 ms by default, slow 30 / 400 ms); count about 0.13 % of a core at 48 kHz for each track whose COMP is up. The rows of track knobs are named once, upright, in the panel's left margin (FILTER, COMP, AUX, PAN). One scale reads both the fader (0 dB at the top) and the light, which shows the track's signal in dB under 10 V: green, amber from 2.5 V, red at 10 V, its peak held 1 s; a yellow line shows the level a LEVEL cable holds. The pan keeps the power constant: 0 dB at the centre, where the track passes untouched, +3 dB on the one side that is left when it is turned all the way; on a stereo track it is a balance. The sends follow the pan, the cue is heard before it. The filter's type is picked on the screen above the tracks (click: the next one, Shift-click: the one before, right-click: the list): DJ 12 dB, DJ 24 dB, ladder, band, phaser, comb, vowel, scream. Three aux buses, their stereo sends and returns on the panel, taken after or before the fader. On the master: a filter of the same eight types, the crossfader and its curve (from blend to cut), a phones output with its cue / main mix, and SYNC, which makes mute, cue and A / B wait for the next clock. CV inputs: track levels, track pans, track filters and track mutes (polyphonic, channel n for track n), crossfader, main filter. In the menu: CUE as solo, split cue (cue in the left ear, main in the right), a soft limiter on MAIN (on by default). The ladder is the one costly type, a diode ladder run near 192 kHz (4 times oversampled at 44.1 and 48 kHz, 2 times at 88.2 and 96, not above): count about 2.7 % of a core for each stereo track whose ladder knob is off the centre, nothing once its input has been silent (exact zeros) for 4.5 s; the seven other types cost next to nothing. A menu option runs the ladder at twice that oversampling, for twice its CPU; switching it restarts the ladder without a click.
Saved patches and presets load as before.

### v2.7.21 (24/12/2026)
Improvements
- All modules: bidoo-dsp brought up to date (62c7555): a NaN or an infinity at the input of the half-band filters, the oversamplers, the dynamics and the delay lines reads as 0 and no longer stays in their states; idle paths cost less CPU on silence.
Changes of sound
- REI, pARtiCuLeS: the reverbs' delay-line modulation is smoother, the highs' decay allows for the loss of the Hermite read, and the reverb is worked out less often. A slight change of tail and of high-frequency decay.
- cOPIA: the glitch and spectral effects, the reverbs and the delay lines inside are updated; the effects may sound slightly different at the same settings.
- BAFIS, TIARE, ACIDE, RICOCHET, baR, mINIBar: the half-band filters and the dynamics followers are updated, mostly guards against NaN and infinity; not meant to be audible with a normal signal.
Saved patches and presets load as before.

### v2.7.20 (22/12/2026)
Fixes
- BAFIS: no more click (the output pinned at 10 V for a few samples) in sin mode at high drive with a hot input (about 10 V at drive 10), at start, when a channel comes in, or after a NaN.
- baR, mINIBar: an infinite value at the input or side chain no longer mutes the lane for good; it is read as 0.
- fLAME: a NaN or infinite value at the input no longer locks AMP at 10 V.
- HCTIP: the 16 lanes' FFT frames are now spread over time instead of all falling on the same sample (lower CPU peaks); no change of sound.
- sOUNAiRe, cOPIA, pARtiCuLeS: recordings louder than 5 V (10 V for pARtiCuLeS, whose buffer is saved at half level) are no longer clipped when saved as FLAC; the file stores a gain and comes back at its level. Older files load as before. Such a file played outside Bidoo (or by an older Bidoo) sounds quieter, by the stored gain.
- cOPIA: a loop loaded while the other one is still fading out no longer overwrites it.
- cOPIA: memory per instance is now sized to the sample rate (about 25 MB at 48 kHz instead of 49 MB). The longest capture is now 32 s at any rate up to 96 kHz and 16 s at 192 kHz (it was 64 s at 48 kHz). Saved patches load as before.
- TIARE: while DIST moves, only the waves patched and the voices playing get their offset worked out again (less CPU); no change of sound.
- TIARE: the waves' DC offset is worked out once per wave instead of once per voice when DIST comes from the knob, and its fixed parts are cached (less CPU); no change of sound.
- cOPIA: installing a loop while the engine reads it now waits 50 ms at most, as meant (it could wait about 0.8 s on Windows).
Improvements
- BAFIS: polyphonic patches run four channels at once in SIMD, through the same 4x folder as one channel (below): about 10 % less CPU than 2.7.19 at 8 channels, where 4x one channel at a time would cost about 1.4x
- pErCO, lIMbO: a cutoff modulated by an audio-rate CV costs about three times less CPU on 16 channels (pErCO now filters four channels at once), no audible change (the cutoff's prewarp is within 4e-7 of the old one)
- fLAME: no more CPU peaks each time a history row is analysed (one FFT per sample at most, about half the worst-case cost in stereo), and nothing is recomputed while the box is empty. No change of sound
- PRiSME: a strummed chord no longer makes CPU spikes: on each new note only the voices whose settings moved are worked out again (about half the CPU at the peak), no change of sound
- SPORE: a NaN at the input no longer comes out again for 4 s, and moving the window shape (Tukey, Blackman) costs about ten times less CPU. No change of sound
- cOPIA, SOUNAIRE: a NaN at the input is no longer recorded into the loop or the recording (a float WAV holding a NaN loads it as silence)
- SOUNAIRE: changing the pool preset or rate no longer takes a lock on the audio thread
- antN: no more periodic dropouts or bits of the old station after a change: only the audio thread empties the buffer, and a tiny speed correction (within 0.5 %) keeps it filled against clock drift; the output is 9 samples later
- liMonADe: new right-click option "High-quality anti-aliasing": the treble stays steady during a pitch sweep (no breathing at each octave), and soft and hard sync alias far less in the treble (soft sync about 50 dB cleaner at high notes). The output is 0.25 ms late while it is on. On by default (turn it off in the right-click menu); a patch that saved the option keeps it
- ziNC: new right-click option "Smooth bass envelopes": the bands under about 300 Hz no longer follow each half period of the bass, so the grain in the low end goes away (ripple of a 100 Hz band from 5.8 dB to 0.07 dB), at the cost of a slower attack there. On by default (turn it off in the right-click menu); a patch that saved the option keeps it
- cANARd: in samples longer than about 5.8 min (48 kHz), the loop and slice points fall exactly on the frames set, and playing faster than 1x no longer aliases (the band-limited copies are built for any length). Saved patches load as before
- pARtiCuLeS: when the buffer is taken to a new sample rate, high content no longer folds back as aliasing (band-limited resampling from the DSP library instead of Hermite)
Changes of sound
- BAFIS: the folder now runs at 4x (it was 2x), for all three types: the sin fold at full drive no longer folds back (aliases about -78 dB instead of -17 dB), tanh and clip are cleaner too (about -64 and -61 dB instead of -40 and -38). A very slight change of phase in the highs; about 1.4x the CPU.
- fiLTRe: Ladder 24 and the Potion phaser use a faster tanh (a very slight change at high drive) and now run whole at 2x, driven or not: a hot input no longer folds the filter's harmonics back (aliases about -44 dB instead of -28 dB at full drive). Their dry goes through the same half-band filters, so MIX below 100 % does not comb; the dry of these two types is now very slightly phase-shifted in the highs. Their cutoff and phaser notches are prewarped at the new rate, so near 20 kHz they sit slightly differently. About 1.8x their CPU.
- fiLTRe: DRIVE fades its saturation in over its first 5 % instead of switching it on just above 0: no click when DRIVE (or its CV) crosses 0. A slight change of sound for DRIVE between 0 and 5 %, all types but DistComb; on the types that run at 1x the blend of the dry and the saturated signal (half a sample late) dulls the highs very slightly in that range.
- pARtiCuLeS: grains played faster than 1x are band-limited (64-tap kernel instead of Hermite): no more aliasing when pitched up, cleaner highs. The grain read costs about twice the CPU (64 grains with reverb: about 25 % of a core instead of 14 %), and each buffer takes about 3 times its memory (up to about 5 times for a loaded file at, just under or just over a power of two in length).
- cOPIA: loops read faster than captured are band-limited the same way (cleaner highs, less aliasing), at any speed: up to 2x with the 64-tap kernels, faster with the 2x kernel stretched (aliases about -99 dB at 2.5x, 3x and 4x). A read above 2x costs more, in proportion to its speed, up to 8x; above 8x the cost stays that of 8x and the top octave folds a little.
- fiLTRe: a fast CV on CUTOFF (audio-rate FM) is now followed every sample instead of every 16 samples: smooth, no more stepping, at more CPU while it plays. Slow CVs (LFO, envelope) keep the menu's rate.

### v2.7.19 (21/12/2026)
Improvements
- cOPIA: Drive gets four new curves (Warm, Tube, Tri fold, Degrade) and Filter five new types (HP+LP 12, HP+LP 24, Comb minus, Formant A, Formant B); the new choices have a fourth knob (Degrade, LP Cut). Saved patches keep their curve and type and sound the same.
- cOPIA: ten more effects for its slots, at the end of the list: Stretch, Varispeed, Pitch, Freeze, Smear, Scatter, Spread, Twist, Cascade, Corrupt. Saved patches keep their effects (a mapping onto a slot's effect knob now spans the longer list). The seven spectral ones (Freeze to Corrupt) work on frames of about 21 ms (48 kHz), so their slot comes out that much late while they play.
- cOPIA, pARtiCuLeS: DSP library updated, no change of sound.
- The package now carries the licence files of the third-party code it is built from (PFFFT, Signalsmith, minimp3, FAAD2, Resampler).
- One FFT library (PFFFT) instead of two, the newer one, for EMILE, FiLTRe, fLAME, sOUNAiRe, HCTIP, liMonADe, REI and cOPIA. No change of sound beyond FFT rounding.

### v2.7.18 (17/12/2026)
Improvements
- REI: with SHIMMER on, the pitch shifter's work is spread over time instead of falling on one sample every 21 ms (48 kHz): the same CPU on average, CPU peaks about 10 times lower. The shimmer's repeats come 10.7 ms later (48 kHz); nothing else changes
- bidoo-dsp copy synced to b448b91 (REI; pARtiCuLeS: no change of sound)
### v2.7.17 (17/12/2026)
Improvements
- pARtiCuLeS: right-click option "Polyphonic outputs" (off by default). L, R, GRAIN and ENV then carry one channel per V/O channel, dry and without the reverb
- fLAME: BAND L/R outputs are soft-limited above 8 V instead of reaching tens of volts with loud polyphonic cables
- pARtiCuLeS: the counter that hands the grains to the V/O channels in turn stays bounded (after more than two billion grains it could read outside the V/O channels). The order of the channels does not change
- bidoo-dsp copy synced (cOPIA, fLAME, pARtiCuLeS, REI and the modules using HistoryBuffer): no change of sound for the first two syncs; the last one makes HistoryBuffer clear its memory at once
### v2.7.16 (07/12/2026)
Improvements
- The modules using pffft (spectral and stretch processing) no longer crash when memory runs out while they set up an FFT: the setup fails cleanly instead (F-122). No change of sound
### v2.7.15 (06/12/2026)
Improvements
- REI: bidoo-dsp synced to 59c4f35. Prism's ramps step only the values that move (less CPU while a knob moves), and a change made during a Stretch EQ ramp lands the filters on the curve instead of a step off it. No change of sound outside those moves
### v2.7.14 (04/12/2026)
Changes of timing
- A pattern change sent on a clock is taken on that clock (HUITRE, SAISON or any module changing a pattern CV with the clock): in Rack each cable delays by one sample, so the new pattern reached the sequencer one sample after the clock and the step was taken on the old pattern. zOù MAï and enCORE played their old pattern once more (a change waits for the pattern's end), dTrOY and bordL took that step on the old pattern, rATEAU played the new pattern's start count one clock late, rEgIStRE started a part cued on a loop's last clock one loop late, PILOT went to the old scene for a sample. Now, while its pattern input is patched (rATEAU's PATTERN, rEgIStRE's PART or GO, PILOT's scene or bank inputs), a sequencer hears its clock, reset and run inputs (zOù MAï and enCORE also their track resets and G1 / G2, dTrOY and bordL their external gates; PILOT its MOVE, RESET and GO triggers) 4 samples late (0.09 ms at 44.1 kHz), so a change reaching it up to 4 samples after the clock is in place (HUITRE fed straight by the clock: 1 sample; a sample more for each module on the way). Patches with a pattern cable play 4 samples later than before; without one nothing changes
- cOPIA: a scene sent on a clock is taken on that clock. In Rack the SCENE cable delays by one sample, and cOPIA reads it once per 32-sample block: when the bar (or beat) line fell on the last samples of a block the scene came a whole bar (or beat) late (1 clock in 32 with the cable straight from the sequencer, 4 in 32 through four modules). While SCENE is patched, cOPIA's grid now runs 4 samples (0.08 ms at 48 kHz) late against its audio; its CAPTURE, IN / OUT and pad changes quantize to that grid too, and the BAR output stays on the clock (4 samples ahead of the grid); unpatched nothing changes, and the CPU is the same
Improvements
- HUITRE and SAISON are one module with 8 or 16 slots, the same panel, buttons and behaviour: a pattern button is black while not selected, flashes red while it waits for the next measure and is green once the pattern is sent (and while it plays); HUITRE lit orange and blinked, then red and green on white, SAISON's lights sat under a bezel
- SAISON: its gate outputs sit in a red GATE strip as HUITRE's (the panel is now generated, HUITRE's twice); its mode button is the house round button
- HUITRE: a new module's PTN knobs are SAISON's, 0.625 V per pattern (slots 1-8 reach patterns 1-8; they were 1.25 V apart, reaching patterns 1, 3, 5 ... 15). Saved patches keep their knobs and their pattern
- cOPIA and REI: bidoo-dsp synced to 21230c6. cOPIA's displays are worked out once per block (about 8 % less CPU, same sound); REI's shimmer and Prism fail cleanly when memory runs out instead of crashing (F-087). No change of sound beyond rounding (-120 dB or better over the first 2 s)
### v2.7.13 (30/11/2026)
Changes of sound
- TiARE: its audio outputs are now 6 samples later, and at audio rate every wave is centred and stays within ±5 V before band limiting (VCV's voltage standard). The analog saw had up to 3.4 V of DC: it now runs about +2.2 / -6.4 V (-6.4 with its edge's overshoot), 2.8 dB quieter. Saw, triangle and sine had up to 3 V of DC with phase distortion: each is centred at any X / Y and scaled down as much as needed to stay within ±5 V, so waves skewed by X / Y sound quieter; the analog square, centred by its AC coupling, likewise at extreme pulse widths. LFO mode is unchanged (the waves run -5 to +5 V there as before)
- aCiDe and TiARE no longer alias at high notes: aCiDe's oscillator is band limited and its ladder oversampled (inharmonic energy at C4 -66 dB -> -94 dB, C6 -31 dB -> -90 dB, C8 +22 dB -> -26 dB; a voice costs about twice the CPU at high notes, about the same under 300 Hz); TiARE's jumps and corners are band limited and its decimator sharper (no fold-back from C5)
- rICOcHEt: the record limiter (Digital, Diffuse, Reverse) no longer aliases on a 5 V signal (-33 dB near 14 kHz -> -49 dB, clean at 4 V); it now bends from 8 V. Self-oscillation is about 4 dB louder
- liMonADe: the wavetable no longer folds back (aliasing -46 dB at C4 -> -81 dB)
- EMILE: harmonics mode no longer distorts and folds back at rest (-30 dB -> -90 dB)
- PRiSME: the level no longer depends on the sample rate with BRIGHT or STRETCH up (it moved 3.1 dB between 44.1 and 96 kHz)
- cOPIA: the glitch effects' continuous parameters (knobs, CV, modulators) glide sample by sample instead of stepping every 32 samples; nothing changes while they stand still
Fixes
- Knob moves no longer step the output (zipper noise): lIMbO (CUTOFF, RESONANCE), pErCO (CUTOFF, RESONANCE), ziNC (band and output gains), HCTIP (PITCH), FiLTRe (CUTOFF, MIX), bAFIs (crossovers), REI (WIDTH, MOTION, DEPTH), TiARE (phase distortion X / Y), aCiDe (VOLUME, RESONANCE), ForK (PITCH)
- lIMbO, pErCO, ziNC, HCTIP: one NaN at the input no longer leaves the output NaN for good
- TiARE: a pulse at extreme widths with X and Y at their ends no longer bursts, a hard sync just past another edge no longer clicks, and a wave plugged in again (or back from LFO mode) starts from silence instead of its old state
- HCTIP and pARtiCuLeS: no click when the pitch shift moves through 0
### v2.7.12 (28/11/2026)
Improvements
- Factory presets for the sequencers, each holding a whole pattern (right-click > Preset): zOù MAï (house, breakbeat, trap hats and ratchets, euclidean polymeter, acid line, a 3-against-4 arpeggio, a generative melody), enCORE (micro timing, a triplet shuffle, speed ratios, fills and conditions, a jungle break), dTrOY and bordL (acid lines, arpeggios, ratchets, a brownian walk, probabilities), rEgIStRE (chord progression, bass and lead, polyrhythm, modulation, drums with rolls, verse and chorus), rATEAU (four on the floor, breakbeat, polyrhythm, triplets, shuffle, a clock divider), ChUTE and lATe (swing amounts). zOù MAï and enCORE start when RUN is pressed, the others as soon as a clock is patched
- Factory presets for the oscillators: liMonADe (ten wavetables: basic shapes, PWM strings, sync sweep, vowels, drawbar organ, bell, resonant bass, wavefolder, bitcrush, an evolving pad), ForK (vowels from a choir to a throat drone), BanCou (percussive and pad envelopes, LFOs, ramps, C4 oscillators, glide) and EMILE (saw, square, drawbar organ, a filter sweep, PWM and vowels on POS, glass, harmonic stairs: images shipped with the plugin, found on any computer; drawing on one starts a drawing from it)
- The samplers' file dialogs (oAï, maGma, póUPrè, OUAIve, cANARd, eDsaroS, pARtiCuLeS, sOUNAiRe) open in the last folder a sample was loaded, dropped or saved from, in any of them, kept between Rack sessions
- oAï, maGma, póUPrè: the pitch knob is TUNE, shown in semitones (±48), and its input V/O, 1 V an octave, 0 V the sample's own pitch; it was shown as a speed (x0.06 to x16). Patches keep their setting
- Every pitch input reads V/O on the panels (liMonADe's pitch jack, under FREQ, now has its box and name; EMILE, aCiDe, BanCou, FiLTRe and sOUNAiRe said VO or V/OCT), and the tooltips of every pitch input start with V/O
### v2.7.11 (28/11/2026)
New modules
- PRiSME: an additive voice (20 HP), 64 harmonics per note, up to 16 notes. Draw up to four spectra on its screen (A to D, bars in dB): MORPH (with its CV and, if you like, velocity) sets where along them each note starts, and SWEEP carries each note from there to the last spectrum in its time; BRIGHT tilts the spectrum, ODD/EVEN hollows it, STRETCH moves the partials off their multiples (bells, metal). A formant filter drawn over frequency (50 Hz to 12.8 kHz, five vowels as shapes) with its DEPTH, moved by FORMANT, its CV (1 V/oct) and, if you like, the note's envelope; it stays at fixed frequencies as the note moves. Each harmonic has its own envelope: it rises in ATTACK times its bar on the attack page, falls towards SUSTAIN in DECAY times its bar on the decay page (shorter for high harmonics with DAMP), and releases likewise; in loop mode each harmonic rises again once it has fallen, at its own pace, for evolving, shimmering tones. Brush (width on the mouse wheel), line, eraser, shapes, copy and clear, undo in Rack's history; the screen shows what the newest note plays. V/O, GATE, VEL polyphonic, CV for MORPH, BRIGHT, STRETCH and the formant; stereo L/R with SPREAD (odd harmonics left, even right) and a polyphonic output. Band-limited (no harmonic above 0.45 of the sample rate); about 5 % of one core for 16 notes of 64 harmonics. Sixteen factory presets: plucks, organ, bells, pads, clarinet, brass, electric piano, marimba, tubular bell, choir, sub bass, flute, gong, strings, an evolving shimmer
Improvements
- Every panel is now drawn by a script (tools/panels), the older ones migrated from their hand-drawn panels keeping their arrangement and picture: one box per jack (inputs black, outputs red), the theme's type, title and logo, buttons as round buttons lit orange where a light showed a state, screens drawn by the panel, full jacks where they fit; rATEAU keeps its red L of outputs
- antN: LISTEN is lit while the radio plays and blinks while it waits for the network (connecting, filling the buffer, or the buffer running low); off when stopped or after a failure, which the screen names
- EMILE plays the image as a waveform: the row under POS gives the harmonics of the note set by V/O and TUNE (C4 at 0 V), so V/O plays notes; CURVE sets how many harmonics (16 to 256). A new EMILE starts in this mode; patches made before keep the spectrum (right-click > Image read as), where V/O moves the timbre rather than a pitch
- EMILE: draw the image on its screen (right-click > Draw on the screen): brush, eraser and line, size (also the mouse wheel), a palette of seven colours, intensity, undo and redo in Rack's history (Ctrl+Z, Ctrl+Shift+Z, Edit menu), new or cleared canvas; a strip under the screen, always there, holds the draw switch, the palette, the eraser, a gradient tool (drag from nothing to the colour) and a clear button; it plays as you draw, is saved with the patch and can be saved as PNG. POS's CV is bipolar (±5 V sweeps the image around the knob) and the played row's line stays inside the screen. The RGBA names sit closer to their buttons
- fLAME: the CuCl₂ and CuSO₄ buttons light in their flames' blue and green; the buttons' names sit closer to them, further from the screen
- Factory presets for aCiDe, rICOcHEt, baR, bAFIs, ziNC, lIMbO, SPORE and TiARE, five each (right-click > Preset): from a classic squelch, a dub delay, a drum bus glue or a robot voice to a skewed LFO. They are written by scripts in tools/presets, and tools/tests/check_presets.py now checks every module's presets
- The titles of aCiDe, cOPIA, dOSE, FiLTRe, pARtiCuLeS, rEgIStRE, REI, rICOcHEt and sOUNAiRe sit at the height and size of the other modules' (16 px, baseline 16.875): they were lower and larger
- ziNC: the band knobs' tint follows each band's envelope (what moves the carrier, with ATTACK and DECAY) in dB, from -48 dB (blue) to -6 dB (red), so a 5 V signal colours them without pushing MOD; the tint goes straight from the knob's blue to the red of the output boxes
- ChUTE's screen is black, baR's meters in the house colours (pink level, grey RMS, orange peaks above the RMS), fLAME's six buttons are round buttons lit orange on the size and colour in use
- liMonADe: the screens and the right-click menu no longer wait for a long morph or FFT (the exports show "busy"); the dialogs remember their folder in the patch
- EMILE: the image is decoded and shrunk on the loading thread, the screen only shows it (no stall when a large PNG loads, no texture left behind when the module is deleted)
- CPU: REI's input and output levels, dTrOY and bordL's slides, EMILE's curve, SPORE's window shape, bAFIs's drive normalisation and OUAIve's speed are worked out less often or more cheaply, with the same sound
- TiARE and LoURdE play as many voices as their widest input (a polyphonic CV with a mono pitch played one voice); BISTROT reads a mono input on every channel
- lIMbO bypassed with only IN L patched keeps OUT R (it went silent); fLAME has a bypass (IN to BAND)
Fixes
- pARtiCuLeS: saving a patch while a new buffer came in could crash; recording on a buffer at another rate (a FLAC file, or after Rack's rate changed) resamples it first, so the grains keep their pitch
- ziNC's tinted knobs no longer tint the blue knobs of other Bidoo modules
- OUAIve loaded its file twice after a sample rate change
- πlOT: pasting or randomizing a scene is applied by the audio thread (it could be read half written)
- fLAME: changing the FFT size no longer clears 3.6 MB at once on the audio thread (a likely dropout)
- A damaged patch can no longer crash rEgIStRE, póUPrè, πlOT, zOù MAï, enCORE, OUAIve, cANARd, eDsaroS, maGma or oAï on load (a value of the wrong type, a track length of 0)
- A patch or preset saved with no sample empties oAï, maGma, póUPrè and OUAIve (they kept the sample loaded before)
- sOUNAiRe: slices read from a patch are sorted and kept 64 frames apart
- bAFIs: a NaN or infinite input no longer silences it until reset, and a channel that comes back starts clean
- ACnE: a patch saved with a track soloed starts with only that track open; Initialize, DIKTAT's root note from a mapped knob, HCTIP before the first rate change, SPORE's Initialize (clears the grains), rICOcHEt's clocked time after a rate change
- Knobs and buttons of ACnE, MOiRE and πlOT no longer crash in the module browser
- lambda: a damaged patch can no longer put huge voltages on its outputs (the six stages read from it are kept within ±12 V)
- ACnE's outputs, dOSE's MIX and cOPIA's outputs stay under 10 V (linear up to 8 V, then a soft bend), as a console's rails would keep a sum of many hot sources; fLAME's AMP outputs (a CV) stay within 0 to 10 V. Normal levels are unchanged
- Dark and Black themes: DIKTAT and ratEaU keep their screens black (the yellow text was on light grey), ratEaU's CLK box turns grey like its neighbours, πlOT's control area turns dark (it stayed near white), ziNC's band frequencies are written in the panel text's colour (black on dark grey before)
- zOù MAï + and enCORE +: rotation steps and lengths set while the expander is not beside its sequencer are kept in the patch (they came back at 1 and 16)

### v2.7.10 (28/11/2026)
Back
- enCORE and the enCORE Expander are back in the module browser: patches that use them open and play as before (2.7.8 opened them without these modules). zOù MAï's Fast clock mode stays, for those who prefer zOù MAï's grid

### v2.7.9 (27/11/2026)
Improvements
- The samplers' screens (sOUNAiRe, cOPIA, pARtiCuLeS, OUAIve, eDsaroS, cANARd): each column shows its RMS as a brighter core inside the peaks, so the loud parts and the tails read at a glance, and the waveform is drawn one column per pixel of the screen, so it stays sharp when Rack is zoomed in. A short sample, or a zoom in to the wave itself, is drawn as one continuous bright line (no core, the columns joined). cOPIA and pARtiCuLeS keep three times more points of their waveform (1536 and 1380), drawn one column per screen pixel
- rICOcHEt: the screen in dB (48 dB, lines at -12, -24 and -36 dB), so every repeat of a decaying train shows and not only the first; the input in blue (filled behind, outlined on top) and the echoes in pink with their RMS as a core, labelled IN / ECHOES; a dotted mark at each repeat of the delay time
- AIFF files are read by dr_wav, as WAV files are, in liMonADe and the samplers (OUAIve, eDsaroS, póUPrè, maGma, oAï, cANARd, pARtiCuLeS). AIFC files in 64-bit float and in little-endian 16-bit (sowt) now load (they failed or played as noise), and 8 to 24-bit AIFF come in a little closer to the file
- rICOcHEt: a new rICOcHEt starts in Digital with CHARACTER at 0 (it started in Tape at 40 %: a kick came back muffled). Tape and BBD at CHARACTER 0 are now nearly clean, a new tape and a new unit: a 5 V kick barely saturates and keeps its click and its body (Tape: -0.6 dB at 8 kHz, -2.3 dB at 16 kHz, were -2 and -8.4 dB); the colour comes with CHARACTER (drive, losses, wow, noise) as before. Patches that use Tape or BBD sound a little cleaner and brighter at the same settings
- rICOcHEt: with a clock, TIME picks a note value (1/32 to 4 bars, with triplets and dotted notes: 1/8., 1/4T...) counted on a beat, the clock's pulses per beat set in the right-click menu (4 on a new module, 16 for tOCAnTe's 1/64, 24 for a MIDI clock); a fast clock no longer makes triplets and dotted notes impossible. Patches made before load with 1 pulse per beat and keep their times
- rICOcHEt: Digital's CHARACTER is heard, on a kick too: at the top each repeat goes down to 3.5 kHz, a 10 kHz rate with aliasing and 8 bits (it stopped at 7 kHz, 20 kHz and 11 bits); at 0 Digital is still exact
Fixes
- rICOcHEt: TONE turned thin keeps the top of every repeat, so a kick's click comes back and only its body goes: its high pass now reaches full level at the top (it lost 1.8 dB at 5 kHz on every repeat) and goes up to 800 Hz (it went to 2 kHz, past the click)
- rICOcHEt with a clock: the time is held on a whole sample and follows only a real tempo change (over 2 samples or 0.2 %). A clock whose pulses fall a sample apart (tOCAnTe's 1/64 at 64 BPM, 2812.5 samples) moved it at every pulse, and Digital crossfaded two heads a sample apart over and over: each repeat a little duller
- ACnE: Shift + scroll over a grid knob moves its pair too (the paired output row, or the linked input's), as Shift + drag does; it moved only the knob under the mouse
General
- AudioFile removed (dr_wav does its work), and unused filter code (Biquad, FFTFilter, FFTSynth); the README names the modules that use each third-party library and shows the version

### v2.7.8 (26/11/2026)
Removed
- enCORE and the enCORE Expander: zOù MAï's Fast clock mode does what enCORE did. Patches that use them open without them (they are back in 2.7.10)
Improvements
- zOù MAï: two clock modes (right-click > Clock mode). Step, the default: one clock a step, the playhead moving between clocks at the measured rate, exactly as before (checked sample by sample against 2.7.7 on random patches, clocks, resets and pattern changes, tools/tests/zouseq_compare.cpp). Fast: 32 clocks a step at Speed x1 (tOCAnTe's /128 output) and the playhead moving on clocks only, so the sequence follows the clock exactly, even one that swings or changes speed inside a step. The knobs, lengths and trims are the same in both; switching keeps every track where it is; the track title shows "fast clock" in that mode
- zOù MAï: track speeds up to x8, with x5, x16/3 (6 clocks a step in the Fast mode: a 24 PPQN clock with 16th-note steps), x6 and x7
- tOCAnTe: the output that was labelled enCORE is now /128 (the same clock, 128 pulses per quarter, 32 per 16th-note step), the clock of zOù MAï's Fast mode
- bAFIs: each CV jack joined to its control by a short line, still 10 HP (the jacks a little lower under their controls, the rows a little closer, the frequency row 4 px higher); tOCAnTe's RESET and RUN output boxes fit their jacks

### v2.7.7 (26/11/2026)
Improvements
- enCORE: a track Speed of x16/3, between x5 and x6: a step of 6 clocks, so a MIDI clock (24 PPQN) drives 16th-note steps. The speeds are counted in 24ths of a step inside (eighths before), the same timing at every other speed; patches keep their speeds

### v2.7.6 (26/11/2026)
Improvements
- REI: rebuilt around the controls of Bidoo's Grotte reverb, on the same Prism engine (now with Prism's new voicing: no metallic tail, calmer dense modulation, darker early reflections, a clean shimmer), 22 HP instead of 7. SPACE: STYLE (the eight algorithms, a knob instead of the menu), SIZE, STRETCH (the decay time against the size's own, 25 to 400 %), PREDELAY (0-300 ms) with SYNC (Off, 1/4 to 1/32 of the CLOCK) and OFFSET, FREEZE. CHARACTER: MOTION (the modulation, a knob instead of the menu), DENSITY, DEPTH, AIR, WIDTH, BUILD (sparse early reflections thickening into the tail), MIX. SHIMMER: SHIMMER, TONE (the shimmer's own high cut, darker each pass), INTERVAL. DYNAMICS: DUCK (up to 30 dB), an auto GATE with HOLD and SYNC. Input and output levels (+-24 dB) and pans, the clip switch, a CLOCK input (one pulse per quarter note, 120 BPM without it). Every continuous control has its CV input. Factory presets redone
- REI: patches made with an older REI open converted (DECAY to STRETCH, DAMP to AIR, DRY and WET to MIX, the algorithm, pre-delay and modulation menus to STYLE, PREDELAY and MOTION) but sound different

### v2.7.5 (26/11/2026)
Removed
- µ and dFUZE: patches that use them open without them
Improvements
- aCiDe: a silent voice no longer computes anything (sound, filter or its settings): only the voices playing cost CPU; with zOù MAï's 8 tracks and 2 or 3 playing, about 2.4 times less. A note after a silence starts at another point of the oscillator's cycle; same level, no click
- OUAIve, CANARD: about 10 % lighter when played above the sample's own speed (the band-limited read no longer works out the same logarithm on every sample); same sound, bit for bit
- lIMbO: four channels computed at once: 16 channels 2.4 times lighter, 4 channels 2.4 times, mono a little lighter; same sound

### v2.7.4 (26/11/2026)
Improvements
- aCiDe: polyphonic, one voice per channel of V/OCT or GATE (up to 16), each with its own accent, slide and cutoff, resonance, env mod and decay CVs (a mono cable acts on every voice); OUT has one channel per voice. With mono cables it plays as before

### v2.7.3 (26/11/2026)
Improvements
- zOù MAï, enCORE: the Len. and Dist. knobs step through musical fractions of a step (1/32, 1/24, 1/16, 1/12, 3/32, 1/8, 1/6, 3/16, 1/4, 1/3, 3/8, 1/2, 2/3, 3/4, 7/8, 1, 4/3, 3/2, 2, 3, 4 ... 64), shown by name on the screen and in the tooltip, and typed as 3/16, 0.75 or fit. A context-menu option gives free knobs back (on a curve, fine at the short end)
- zOù MAï, enCORE: ratchets stay separate hits: with two pulses or more each gate lasts Len. but never more than half the gap to the next pulse (pulses closer than Len. merged into one long gate)
- zOù MAï, enCORE: Dist. on Fit (the bottom of the knob) spreads the pulses evenly over the trig's length: Len. 1 and 3 pulses is a triplet. Dist. 0 played a single pulse before
- enCORE: 96 ticks a step instead of 32 (32nds and triplets exact), still 32 clocks a step; patches saved before are scaled on load to the same times exactly

### v2.7.2 (25/11/2026)
Improvements
- HCTIP: polyphonic, one pitch shifter per channel of IN or the pitch CV; a mono input with a polyphonic pitch CV is a harmoniser (one shifted copy per CV channel). Patches with a polyphonic IN now get one output channel per input channel (it was summed)
- cANARd: polyphonic, one voice per channel of TRIG / GATE / V/O, each with its own head and its own slice, start, length and fade CVs (a mono CV acts on every voice): the sample in chords, or several slices at once. The screen shows a head per playing voice. Recording and the modes stay shared
- OUAIve: polyphonic, one voice per channel of TRIG / POS / V/O, each with its own head and slice: several slices at once from one trigger, or the sample in chords. The screen shows a head per playing voice
- OUAIve: the screen shows the loaded file's name between two arrows that load the previous or next WAV or AIFF of its folder (files the loader cannot read are skipped); the speed readout is gone (the input is V/O)

### v2.7.1 (25/11/2026)
Improvements
- REI: Hall, Room, Chamber, Plate and Cloud run 16 lines instead of 8, with deeper modulation and 24 diffused early reflections (bidoo-dsp's Prism, dense mode): smoother tails without metallic ringing, at the same level and decay. About twice the CPU on those algorithms. Patches made before sound different
- dFUZE: GVerb replaced by the 16-line network of Bidoo's Grotte reverb plus a cluster of diffused early reflections spread over the room size: dense from the first milliseconds (GVerb took 200 to 570 ms), no ringing on long times, true stereo, the knobs and levels kept. Patches made before sound different
- Theme: a new Follow Rack choice (now the default) shows Dark or Light as Rack's View > Use dark panels says, and switches with it. Themes saved before are ignored, so modules follow Rack until a theme is chosen again
- Factory presets for REI, dFUZE, FiLTRe, pARtiCuLeS and dIKT@T (right-click > Preset)
- lambda: a polyphonic clock runs one channel per voice; ziNC: a polyphonic carrier; baR: polyphonic
- ratEaU: Clear of a pattern mode can be undone; πlOT: the control fills of the menu can be undone
- Rack's bypass passes the signal on BAFIS, ziNC, SPORE, lATe, dFUZE and pErCO
- Tooltips on every zOù MAï and enCORE port; knobs that snap on zOù MAï, tOCAnTe, TiARE, dIKT@T; rICOcHEt's time can be typed as a ratio or in ms
- Lighter on the CPU: BAFIS (drive curves about 4x), BanCoù (5 to 6x), the samplers' reads, cANARd, eDsaroS, sOUNAIRe, tOCAnTe; BAFIS, ziNC and fLAME rest when nothing is patched; pARtiCuLeS loads files in the background
- The manual links point to the wiki pages; the expanders carry the Expander tag
Fixes
- sOUNAIRe: saving while a sample is written could corrupt the file; out-of-range values in a patch are clamped
- antN: a patch without a URL no longer crashes; the audio buffer is cleared when a new stream starts
- ACnE: the live mutes and solos are saved with the patch
- ratEaU: Clear ran on the interface thread while the engine played
- mOiRE, πlOT: a control moved from outside takes over again
- EMILE, HUITre, SAISON, lATe, lIMbO, bordL: small fixes (the pattern slot saved, very large images refused, a counter that could overflow, LIMBO's fades at any sample rate, bordL's Randomize)
- REI: Initialize starts a fresh reverb (the modulation went on from where it was)
- GVerb's sources removed: no module uses them any more

### v2.7.0 (25/11/2026)
Improvements
- rICOcHEt, pARtiCuLeS, REI: lighter on the CPU in the Windows builds, where the compiler's maths library is slow (bidoo-dsp's own sines and cached curves): rICOcHEt about 4.6x in Digital, 1.8x in Tape, 2.2x in Diffuse; pARtiCuLeS' grains 2.4x; REI 1.3x. The sound is unchanged (within -120 dB)
- ACnE: a polyphonic cable spreads its channels over the next inputs that have no cable (channel 1 on its own input, channel 2 on the next one, and so on; what finds no free input stays summed on its own input), so one cable from oAï, pOUPRE or mAGMA feeds one track per sample. A context-menu option, on for a new ACnE; patches made before it keep summing every channel into its input
- ACnE: level meters, a thin bar centred between the 16 input jacks (what reaches the track, after the polyphonic spread) and one left of each of the 8 output jacks, on the OUT zone widened to hold them (after VOLUME): green below -6 dB (5 V = 0 dB), amber up to 10 V, red at 10 V and over, with a peak line held for a second
Fixes
- ACnE, mOiRE: the coloured knobs turn from blue to pink as their value rises again (since Rack 2 every knob showed the colour of the last one drawn)
- REI: a patch made with the old REI (2.1.1 and older) opens with its ROOM SIZE as a DECAY below the top of the knob (0.9 at most) and its PITCH SHIFT as the nearest shimmer interval. Read as they were, a room size of 1 or more froze the reverb at once, so it took almost no input
- rICOcHEt: after a sample-rate change or a reset, Tape, Bbd and Reverse start as a fresh delay (their wow, flutter and noise kept part of what played before)
- The shared bidoo-dsp headers brought up to date (bidoo-dsp 26eb775) by its sync script

### v2.6.1 (22/11/2026)
Fixes
- rICOcHEt: its tags are now Delay and Effect only (Stereo is not one of Rack's tags)
- The shared delay line keeps a delay set before a sample-rate change inside its buffer (bidoo-dsp f4b1033); the sound is unchanged
- Built with the Rack 2.6.6 SDK

### v2.6.0 (11/11/2026)
New modules
- rEgIStRE: an indexed four-track sequencer (52 HP) played with the mouse and the keyboard. Each step holds two indices into its track's voltage tables (CV A, CV B; 100 entries from -5 to +10 V, built-in and user tables), a duration and a gate in clock pulses, smoothing and ratchet; up to 100 patterns per track; per-track clock divider and multiplier, gates or triggers; MATH (random, multiply, jitter, add, quantize) on a selection, pattern, track or part loop, reverse and rotate of one row; parts with loops and reset steps, cued by PART and GO at the end of a loop; 16 groups of steps (Euclidean selection, their own MATH, HIGH and LOW transforms switched by the X, Y and Z gates as steps play, slopes adding the X, Y and Z CVs); real-time, step and alter recording with punch in and out; RESET at once or at the end of a step, pattern or loop; HOLD and COMMIT; 16 named snapshots; MIDI file import; TRANSP input; polyphonic outputs; exact timing in whole pulses and samples; every edit undoable
- pARtiCuLeS: a granular player (32 HP). Grains from a stereo buffer, the live input recorded without end (20 s) or a loaded sample (WAV, AIFF, FLAC), up to 64 at once: POSITION, SPRAY and SCAN for where they come from, SIZE (1 ms to 2 s), free running (RATE, CHAOS from regular to random, RATE at 0 for TRIG only), on a clock (19 divisions with dotted and triplets, CHAOS skipping divisions) or on TRIG, COUNT grains at a time; each with its envelope (SHAPE from percussive to reversed, SOFT), pitch (TUNE, polyphonic V/O taken in turn, DETUNE free or on octaves and fifths), direction (forward, reverse, ping-pong, random) and pan (WIDTH); a 16-line reverb (DECAY, ROOM, TONE) with a shimmer upwards (a fourth, a fifth, one octave, an octave and a fifth, two octaves, or two intervals stacked left and right, as REI's) that cannot run away; FREEZE holds the buffer and the tail; GRAIN and ENV outputs; the buffer kept with the patch
Improvements
- sOUNAiRe, cANARd, OUAIve, eDsaroS, cOPIA: their screens drawn one way (src/WaveStyle.hpp): the waveform in hot pink where it plays (between start and end, the playing slice, the loop) and dimmed pink elsewhere, the loop shaded pink, start, end, loop points and cuts as yellow bars, and play heads as electric blue bars added onto the waveform, which they light up. sOUNAiRe's heads fade with their voice and its blue waveform stays a menu choice
- cOPIA: the screen shows what CAPTURE would take when there is no loop or a capture is armed (the input written in place over LENGTH under an orange head, fading with age), the new loop drawing itself while it records (the old one dimmed after the head), and the remix as a cyan outline over the loop, fading over one turn
- zOù MAï, enCORE: new per-track, per-pattern "Hold CV1 and CV2 between notes" option in the Track menu (undoable). CV1 and CV2 keep the last trig's value (a ramp's last pulse) while the gate is off, like V/O, instead of dropping to 0 V; the poly outputs follow. Off by default, and patches without it play exactly as before
- zOù MAï, enCORE: both screens are tables, one column per knob with its label over its value, centred on the knob; the P2 buttons clear the header rule, and long values such as scale names shrink to fit their cell instead of running into the next one
Fixes
- sOUNAiRe: no more clicks when REVERSE is switched while notes play (the head carries on from the same place, the other way), when a note reaches a reverse loop (the jump to LOOP OUT is crossfaded; a Reverse loop slice starts from its end at once), when LEVEL jumps (the gain glides over about 2 ms), when the filter mode changes (5 ms crossfade from the old mode) or when the cutoff CV jumps (it glides over about 2 ms)
- eDsaroS: no more clicks when a file is loaded while voices sound (each one fades out from the old sample) or when INIT, PEAK or SUSTAIN jump (the levels glide over 2 ms); the pitch input's caption reads V/O like cANARd's and OUAIve's, at GATE's size; the waveform is filled as in cANARd and sOUNAiRe (from the sample itself when zoomed in), with one play head per sounding voice instead of only the first one's
- OUAIve: the speed input is now V/O (a keyboard icon on the panel instead of the speedometer, in the style of the slices' chainsaw): exactly 1 V per octave, 0 V = the sample's own pitch, no longer through an attenuator; the speed knob is Tune in semitones and its CV amount knob is now Fine tune (a semitone either way)
- OUAIve: no more clicks when the slice count moves a playing slice's bounds past the head, when a file is loaded while one plays (the old one fades out), or when POS jumps in GATE mode (the head jumps with a 2 ms crossfade instead of sweeping across the sample)
- cOPIA: no more clicks in the loop: with a steady clock it no longer stalls a few samples before each pulse and jumps (the shared clock follower held the position too early), a new capture, CLEAR or a loop loaded from the patch crossfade from the loop heard, RESET and a clock that stops and comes back crossfade from where the loop was, the loop fades out while the clock stops instead of cutting, and MIX glides over about 5 ms. The effects no longer click when a block starts while their slot still sounds (Gate, Tape, Grain: the effect restarts with its output gliding from where it was) or when the first echo of Delay or the flanger's tap arrives (their input fades in with the slot)
- lIMbO: no more clicks when the gain boost jumps (CV or knob: it glides over about 3 ms) or when MODE switches between Linear and Saturated (5 ms crossfade from the old mode)
- rICOcHEt: no more clicks in Diffuse (every 3.2 s its all-passes jumped, and CHARACTER moved them in steps), in Digital when CHARACTER comes up from 0, or when TONE goes from thin to dark (their filters now start from the signal)
- cANARd: the speed input is now V/O (caption on the panel too): exactly 1 V per octave, 0 V = the sample's own pitch, added to the knob, now shown as Tune in semitones; before, its speed followed a close approximation of the curve
- cANARd: no more clicks when START, LENGTH or SLICE move the played region past the head (a jump fades out and in over 2 ms; a region gliding past it carries it along), when FADE jumps (its gain glides), when a new recording or a clear replaces the sample while it plays (the old one fades out), or when two jumps come within 2 ms (the first fade-out is no longer cut). Recording pressed right after adding the module now starts at once instead of being lost
- baR: the top of RATIO is now ∞:1, a true limiter: with lookahead, no sample passes above threshold + make-up gain, single-sample clicks included (a peak catcher ramps the gain down within the lookahead). Before, about 2-3 dB of sharp attacks got through at 20:1 and 100 % lookahead. Lower ratios sound exactly as before

### v2.5.0 (10/11/2026)
New modules
- FiLTRe: all 71 filter types of the Potion synth (28 HP), the same code as Potion: low, high, band, notch, shelves, morphing, dual, combs, phasers, formants, ring mod, downsample, diffuser, reverb. TYPE, CUTOFF, RES, DRIVE, MORPH and MIX with attenuverters and CV; stereo, up to 16 voices. The screen shows the spectrum of the output, the input behind it, and the measured curve of the selected filter with the current settings
- aCiDe: a mono acid bass voice (10 HP): saw or square, a diode ladder modelled from published analyses of the circuit, filter and volume envelopes, accent with its build-up, slide and VCA. V/OCT, GATE, ACCENT, SLIDE, CV on CUTOFF, RES, ENV MOD and DECAY. Plays directly from zOù MAï: GATE and V/O, CV1 for accent, CV2 for slide
- sAiSOn: a pattern launcher with 16 slots (20 HP), HUITre in two columns; slot n selects pattern n on zOù MAï, enCORE, dTrOY, bordL and ratEaU
- rICOcHEt: a stereo delay with six characters (14 HP): Digital, Tape, BBD, Lo-fi, Diffuse and Reverse, each with its own way of reacting to TIME (crossfade or pitch swoop). TIME up to 8 s or a ratio of a clock, FEEDBACK up to controlled self-oscillation, TONE, MIX, CHARACTER, SPREAD, ping-pong, freeze (button and gate), CV on TIME, FEEDBACK, TONE, MIX, CHARACTER and TYPE. Digital repeats are sample-exact
- dOSE: a polyphonic VCA (6 HP) whose envelope goes through a curve: CURVE at 0 % uses ENV as it is, turned left it is exponential and envelopes sound shorter, turned right it is logarithmic and they sound longer. Mono or polyphonic ENV (unplugged: gain 1), polyphonic CURVE CV with an attenuverter, LEVEL up to +6 dB, OUT, a MIX of all channels and ENV OUT with the shaped envelope. The screen shows the curve and each channel's envelope on it
Improvements
- cOPIA: the engine guards its inputs and its recorded history itself, and a slot whose output overflows restarts from silence
- aCiDe and FiLTRe: the voice and the filters recover by themselves from a NaN or an infinity
- FiLTRe: the same filter code as Potion 0.66.4 (its setup is skipped when nothing changed)
- rICOcHEt: costs almost nothing once silent and fully decayed (about 1.5 ns a sample instead of 30 to 84); on waking the wow, flutter and noise start again from their beginning
- The shared DSP code is the same as the Bidoo VST plugins' again (bidoo-dsp 4e6f6e2)
- fLAME: stereo. IN L and IN R (R follows L when unplugged), new BAND L / BAND R outputs with the audio inside the box's band (48 dB/oct high- and low-pass at its edges, no latency, edges glide so dragging does not click), and AMP L / AMP R (AMP L is the old OUT, so older cables stay). The screen is in dB, with a live spectrum redrawn every frame, a peak hold and a fading history, and scales for time (left), frequency (bottom) and level (right); new panel with the jacks in three boxes
- REI: changing the algorithm fades out and back in instead of clearing the buffers under the tail, the pre-delay crossfades when moved, the shimmer keeps its timing at every sample rate, and a NaN or infinity in the input is heard as silence; at 48 kHz with the settings held the sound is the same
- cOPIA: its reverb's modulation stays exact over long runs, SIZE glides, and a NaN or infinity in the input is heard as silence
- All modules: controls, jacks and lights placed through one shared system; small misalignments (mostly under 1 px, at most 1.6 px) corrected onto the panels' lines, labels and boxes
- aCiDe, FiLTRe, rICOcHEt, cOPIA, sOUNAiRe, dOSE: each jack's caption centred between the top of its box (or the jack above) and the jack; jacks centred in their boxes
- sOUNAiRe: new polyphonic CV inputs END, LP IN and LP OUT, added to their knobs (10 V = the whole sample) and followed while notes play, so an LFO can sweep a loop without clicks; the display follows them
- aCiDe, FiLTRe, cOPIA, sOUNAiRe, rICOcHEt: the jacks on the common rows, at the height of the older modules' bottom row, with larger screens and more room for the knobs
- sOUNAiRe, cOPIA: new panels in the look of the other modules, with the Light, Dark and Black themes; cOPIA draws its loop in pink and its lanes in yellow
- sOUNAiRe: the waveform is pink, blue is a choice in the menu (Waveform colour); grey keys and pads, the root, the played keys, the selected pad and the loop lines in yellow
- OUAIve, cANARd: the waveform is filled, no longer only its outline
- zOù MAï, enCORE: a row of 4 polyphonic outputs under the track outputs (GATE, V/O, CV1, CV2): 8 channels each, channel n = track n
- zOù MAï, enCORE: undo (Ctrl+Z) for erase, paste, random, up/down/left/right, notes, octaves, step and track on/off, solo, slide mode, labels, at trig, page, track and pattern level, each named in the Undo menu; undoing a knob puts the value back on the trig or track it was moved on, whatever is selected by then
- dTrOY, bordL: undo for paste, the slide, skip, play mode and count mode buttons, transpose, rotate and the Randomize menu lines; undoing a knob puts the value back on its pattern
- zOù MAï, enCORE: new trig conditions FIRST (first pass of the track since the pattern started or a reset) and LAST (each step's last turn before a requested pattern change)
- zOù MAï, enCORE: new track speeds x1/8, x1/4, x1/2, x3/4 and x3/2 besides the whole ones, exact over long runs
- zOù MAï, enCORE: much smaller patches: settings at their default are no longer saved
- zOù MAï, enCORE: euclidean fill of a track, Hits and Rotation in the Track menu, B over SEL or ON/OFF; only turns trigs on and off
- zOù MAï, enCORE: per-track swing, 50-75 %, on page 2 of the upper screen or in the Track menu: even-numbered steps start later, added to their trim
- zOù MAï, enCORE: ratchet ramps per trig, on page 2 of the lower screen (P2 button in the corner of each screen): CV1 End, CV2 End, Pitch (semitones per pulse) and Distance (each gap a percentage of the previous one)
- zOù MAï, enCORE (and expanders): 16 patterns; PTRN CV 0.625 V per pattern, 0-10 V adds 0-16 to the knob (was 1.25 V); patterns at their default are not saved
- dTrOY, bordL: PATTERN CV exactly 0.625 V per pattern (was about 0.66 V), as the other sequencers
- zOù MAï and enCORE (and expanders), dTrOY and bordL: one shared code each
- zOù MAï, enCORE: exact timing: positions, trims, lengths and pulse distances are integers, so the same musical position falls on the same sample at any speed, clock or platform, with no drift. Existing patches load, and can shift by a sample; zOù MAï's trigs right at a step or trim boundary and enCORE's behaviour fixes below can change how they play
Fixes
- sOUNAiRe: closing Rack or removing the module no longer crashes when it holds a sample it has not started to play yet, for instance while bypassed
- All modules, Dark and Black themes: labels on red output boxes are white, no longer dark grey on dark red; the same for a few labels on black shapes (RATEAU's CLK and RUN, the MU's icons)
- enCORE now behaves as zOù MAï: PRE is cleared on reset and on each loop and follows every trig, the next trig's condition is drawn ahead, a reset redraws the condition of step 0 even when the track is already on it, the pendulum plays 0..n-1..1 with no repeated last step and keeps what passes the turn; the clock is also read while stopped
- zOù MAï, enCORE: COUNT starts at 1 (the first cycle played one pass too many); a pulse lasts its length exactly; a trig that does not play no longer holds back the next trig trimmed early, and a trim on an exact sample plays on that sample; pendulum on a 1-step track plays every step
- zOù MAï: RUN or a reset between two clocks: the next steps stay on the clock's subdivisions (at fast speeds they ran early until the next clock, or were lost)
- dTrOY, bordL: the internal clock keeps exact time (up to one sample off over minutes); gate lengths and stage output pulses no longer depend on float rounding; existing patches can shift by a sample
- ratEaU: exact timing: position, events, time shift and pulse width are integers, so triggers fall on the same sample at any tempo and clock, with no drift (before, up to 3 samples off at the end of 10 minutes on the internal clock and more within it). Existing patches can shift by some samples, pulse lengths too. RESET between two clocks now waits for the next clock instead of firing the steps in between; a RESET up to 1 ms after a clock belongs to that clock
- zOù MAï, enCORE: random notes reach all 12 semitones (B never came up) and stay in the track's root and scale when it has one; random Val. and Base 1-100 (were 0-99); random track length up to 64 (was 63); full random speed over the whole range (was x1-x3); enCORE: random length and pulse distance over their whole range (length 0 no longer drawn)

### v2.4.0 (07/11/2026)
New modules
- cOPIA: a live resampler (34 HP) on the glitch engine of the Bidoo Mangle plugin. CAPTURE records 1 to 8 bars of the input from the next bar of the clock, then replays them through eight glitch slots (Repeat, Reverser, Slicer, Gate, Tape, Grain, Crush, Drive, Filter, Delay, Ring, Flanger, Phaser, Filter Pattern, Reactor) with lanes drawn on the display; eight scenes with pads, SCENE CV and a morph; PUNCH knobs; a new capture takes over on its bar without a gap; mix, remix, BAR, REC and LANES outputs; the loop is kept in the patch as FLAC
Fixes
- PILOT: the first move after loading a patch (or adding the module) no longer skips a scene: it goes to the top scene (or back to the bottom one when MORPH sits at the top)
- Library tags: duplicate aliases removed (lambda, BanCau); BanCau also tagged Function generator

### v2.3.0 (07/11/2026)
New in antN
- AAC (AAC-LC, HE-AAC v1/v2) and Ogg Vorbis streams besides MP3, format told from the stream itself; a status line shows the station, format, bitrate and rate, or why a stream does not play (HLS, Opus...); right-click > Stations: about 120 checked stations by continent, news & talk or music (list in res/stations.json)
Audio quality
- Sample players (OUAIve, cANARd, póUPrè, maGma, oAï, eDsaroS, SpORE, fREIN, antN): no more clicks on start, retrigger, stop, loop, choke and state changes; pitching up is anti-aliased; play positions in double precision (no detuning far into long samples); loaded files no longer delayed or cut at the end
- sOUNAiRe: files resampled to the patch rate, anti-aliased pitching up, constant-level loop crossfade (menu: linear or equal-power), smoother filter under audio-rate CV
- dFUZE: full-length diffusers (smoother, stereo tail); REI: no click on algorithm or pre-delay change, shimmer right at 96/192 kHz
- bAFIS: flat Linkwitz-Riley bands, oversampled distortion, near-linear at drive 1; lIMbO: boost no longer raises the resonance, Saturated mode oversampled; pErCO opens up to 21.6 kHz
- baR / mINIBar: continuous level detector (short releases work), smoothed make-up and mix, bypass keeps the look-ahead delay
- ziNC: 16 bands from 100 Hz to 14 kHz, even level across Q, faster envelopes; liMonADe: no harmonic drop at octave boundaries, no click on table changes
- HCTIP: bigger FFT at high sample rates; ForK: cleaner carriers; TiARE: better decimator; EMILE: same pitch at every sample rate
CPU
- Control-rate work (knobs, buttons, lights) every 16 samples in the sequencers, mixers and utilities, with timing unchanged; ratEaU, dTrOY, bordL, ACnE, DIKTAT, µ several times cheaper
- REI, dFUZE, HCTIP, SpORE, liMonADe, EMILE skip work on silence or with no output patched; lIMbO, HCTIP, ForK, TiARE, maGma, sOUNAiRe lighter
- Cached displays (fLAME, liMonADe, PILOT, sOUNAiRe); the module browser no longer re-reads settings every frame
Fixes
- maGma, oAï: two channels triggered on the same sample that choke each other: the lower channel plays, the higher one is cut (both were cut a sample later)
- eDsaroS: no NaN at note-off with release 0; enCORE: tracks at speeds 3, 5, 6 or 7 no longer drift; DilEMO hysteresis; PILOT blink and curve display; antN fades
- sOUNAiRe: no lost stretch voices after many sample swaps, no crash on load during autosave, NaN-safe inputs
- Samples load while a module is bypassed; cANARd saving no longer freezes the UI
- Themes: Blue and Green removed (Light, Dark, Black); sOUNAiRe has a single look and no Theme menu

### v2.2.0 (05/11/2026)
New modules
- sOUNAiRe: a 16-voice sampler (32 HP). KEYS mode plays one sample over a key range with loops and crossfades, reverse, legato, a multimode filter and Signalsmith time-stretch; SLICES mode cuts a loop at its transients (drums or tonal detector) and plays one slice per key or per trigger (TRIG, SLICE, RESET), each slice with its own play type, choke group, level, tune, pan and envelope. Clock sync, recording from its inputs, zoomable display with undo for the cuts, WAV export, sample kept in the patch as FLAC

Sequencers and clocks
- tOCAnTe: timing rewritten; RUN and RESET trigger inputs
- lATe: swing timing rewritten
- ChUTE: CV ranges fixed, gate on impact, polyphony
- µ: bipolar CV, 1V/oct BPM, can follow a clock, no CV dips
- ratEaU: rebuilt on a Trigger Riot style engine; RUN button and input for the internal clock; outputs named A1-A4 and B1-B4
- dTrOY and bordL: patterns read from their own data, armed reset, 1V/oct clock, bordL on dTrOY's engine; bordL slide, skip, play and count buttons can be MIDI mapped
- zOù MAï and enCORE (and expanders): many sequencing fixes, no crash on paste or page change, every control named, menu shortcuts fixed, RUN restarts every track
- πlOT and MOiRE: safe indexes, scenes spread over 0-10 V, polyphonic output, initialize resets everything, randomize can pick every control type; yellow WAIT fires one gate per arrival
- dIKT@T: root and scale CVs in range, polyphonic, root CV wraps, global mode works on any channel

Oscillators
- antN: streaming rewritten
- TiARE: oscillator core rewritten; pulse width, PWM and PW input on the panel (now 12 HP)
- liMonADe: wavetable oscillator rewritten; export to WAV and PNG; sync mode input works again; whole-table tools keep morphed tables as they reload
- ForK: vowels in tune, no DC, even level, 1V/oct formant CVs, polyphony; preset saved
- BanCoù: DUSG style slopes, real curves, 10 V, polyphony

Samplers
- OUAIve, eDsaroS, póUPrè, maGma, oAï, cANARd and EMILE reworked: shared slice engine, 1V/oct, worker threads for loading, many playback fixes
- cANARd: recordings and edited samples saved in the patch, WAV export exact
- eDsaroS: release plays to the end by default, link modes renamed

Effects, filters and utilities
- REI: now FadaBox's Prism reverb and shimmer; freeze on every algorithm
- dFUZE: stereo input, freeze restored
- baR and mINIBar: peak-hold detector, real meters, polyphonic mINIBar, bypass without lookahead delay
- pErCO, bAFIs, ziNC, lIMbO: soft limit, polyphony, fixed CVs and bands
- fREIN, SpOre, HCTIP, rabBIT, BISTROT, LoURdE, DilEMO, lambda, MS, Σ, dUKe, fLAME, HUITre: polyphony and fixes; rabBIT passes the signal clean with no bit switched
- Labels and tooltips corrected across the plugin

General
- Builds without warnings with Rack SDK 2.6.6, C++17, updated dr_wav, lodepng and AudioFile
- Documentation for every module in the wiki

### v2.1.1 (06/02/2023)
- zOù MAï and enCORE can copy/paste/randomize/erase per page thanks to Tavis

### v2.1.0 (12/01/2023)
- ANTn minimp3 config change for SIMD optimizations

### v2.0.29 (24/11/2022)
- ANTn minimp3 config change for OSX build compability

### v2.0.28 (22/11/2022)
- cANARd fix zoom issue

### v2.0.27 (30/10/2022)
- πlOT copy/paste scenes available on top and bottom scene buttons (can be applied between banks)
- πlOT controls behavior can be switched between "constant override" (default mode) i.e. it keeps its value until a scene is saved or the morph button is clicked, and not "constant override" meaning that the control jumps to its value when changing scene.

### v2.0.26 (11/10/2022)
- fix Zou triggers issue

### v2.0.25 (9/10/2022)
- ratEaU is available

### v2.0.24 (1/10/2022)
- πlOT fix OSX build

### v2.0.23 (1/10/2022)
- πlOT fix on gate mode
- rabBIT randomize implementation

### v2.0.22 (15/09/2022)
- πlOT can add masking tape on top of controls in order to display labels (use menu)

### v2.0.21 (07/09/2022)
- mem leaks fixes thanks to Filipe

### v2.0.20 (24/08/2022)
- pitchshifters sample rate change fix thanks to Filipe
- C++ fixes thanks to Filipe

### v2.0.19 (10/08/2022)
- all samplers are not case sensitive anymore on files extensions
- πlOT bank copy/paste capability
- enCORE fix PRE/!PRE probability issue
- antN better .pls .m3u links management
- dIKT@T root note on channels > 1 issue fixed
- cANARd sample position can be automated via index input in loop mode
- EMILE crash VCV under OS X when deleting module with an image loaded ... fixed

### v2.0.17 (21/07/2022)
- tOCAnTe upgrade for more divisions + dedicated output for enCORE sequencer
- DIKTAT some scales/modes added (all modules with quantization benefit from that upgrade)
- enCORE sequencer is a sibling of zOù MAï the difference is the clock management since enCORE needs 32 clock pulses per step so it is less precise in terms of step length/trim/retrig etc... but it does not suffer of bpm calculation changes on startup between the three first clock ticks.

### v2.0.16 (09/07/2022)
- zOù MAï pattern CV input rescaled

### v2.0.15 (06/07/2022)
- quantization issue in all modules fix
- zOù MAï track naming capability via menu

### v2.0.14 (19/05/2022)
- bordL random skip and slide fix
- liMonADe wave table and frame wav export, first step for wave table png export
- zOù MAï run button added
- zOù MAï CV1 and 2 range is now -10V +10V

### v2.0.13 (08/04/2022)
- changelog link update

### v2.0.12 (06/04/2022)
- rename VOID module class

### v2.0.10 (03/04/2021)
- liMonADe scan bug fixed when table is empty

### v2.0.9 (21/03/2022)
- last theme applied becomes the new default theme (modules are drawn accordingly in the browser once the application is restarted)
- bordL's skip, slide, play mode and count mode buttons should be OSC compliant
- bordL has some perf improvements

### v2.0.8 (27/01/2022)
- bAr and mINIBar attack and release params where inverted
- all modules have themes (light, dark, black, blue and green)

### v2.0.7 (08/01/2022)
- zOù MAï sync issues fixed
- zOù MAï VO quantization per track
- zOù MAï CV1 can be quantized too
- zOù MAï slide timing vs. rate constant per track
- zOù MAï slide base calculation per note, note length vs. 1 step length
- zOù MAï tools removed from interface, tools extended and moved in menu and accessible by "over" shortcuts (description/mapping in menu)
- zOù MAï expander with new features (each pattern has its own set of params) :
- zOù MAï Fill per track
- zOù MAï Force all rand steps per track
- zOù MAï Mute all rand steps (except dice  100% i.e. no rand) per track
- zOù MAï Transpose per track (0+10V or -4+6V base)
- zOù MAï Increase or decrease dice value for steps with rand dice less than 100% per track
- zOù MAï Rotate pattern left or right per track (rotate shift and length as params)

### v1.1.39 (26/09/2021)
- πlOT Orange mode for controls => Like in Red mode they are quantized in order to drive a VCO but they jump from note to note like in Yellow mode.
- πlOT sequencer can record controls values

### v1.1.38 (26/09/2021)
- πlOT gate time issue fixed
- πlOT sequencer mode 3 => negative snapshots fixed

### v1.1.37 (25/09/2021)
- πlOT UI redesigned
- πlOT red mode for controls = quantization to semi-tones + display of note when edited
- πlOT saving a scene release all the controls
- πlOT red wait mode for the sequencer = morph must reach min or max to change controls in yellow mode (jump) and to fire the gates of controls in green mode (gate)
- πlOT yellow wait mode for the sequencer = morph changes controls in yellow mode (jump) when a trig occurs and fires the gates of controls in green mode (gate)
- πlOT bezier curve morphing error fixed

### v1.1.36 (21/09/2021)
- πlOT custom morphing curve

### v1.1.32 (21/09/2021)
- MOiRE random button for target scene added
- πlOT is a kind of MOiRE++ with automorphing between scenes and more

### v1.1.31 (11/09/2021)
- maGma empty sample bug fix
- póUPrè empty sample bug fix

### v1.1.30 (30/05/2021)
- ACnE stereo link bug fixed

### v1.1.29 (03/03/2021)
- zOù MAï Sync issue on Reset and Pattern change fixed
- bordL & dTrOY lydian scale quantization fixed

### v1.1.28 (22/10/2020)
- ACnE ramp fix between snaphots
- ACnE ramp is applied on Solo and Mute
- zOù MAï run input reset clock fix

### v1.1.27 (13/10/2020)
- tOCAnTe reset and run outputs added
- zOù MAï run input

### v1.1.26 (02/10/2020)
- bAr and mINIBar compressor tag
- new tape stop module fREIN

### v1.1.25 (14/09/2020)
- zOù MAï latched buttons
- zOù MAï record V/O + gate capability

### v1.1.24 (12/09/2020)
- mINIBar shows side chain and input signals at the same time
- zOù MAï latched octave buttons

### v1.1.23 (12/09/2020)
- per-module manual URLs
- Res input added on FFilTr
- baR shows side chain and input signals at the same time

### v1.1.22 (31/05/2020)
- zOù MAï stops when clock is not active
- antN fix for some m3u

### v1.1.21 (03/05/2020)
- zOù MAï fix and optimization

### v1.1.20 (25/04/2020)
- dIKT@T is now polyphonic
- zOù MAï trig prob count issue fixed
- zOù MAï track randomization speed issue fixed

### v1.1.19 (25/04/2020)
- zOù MAï sync/reset/speed issues fixed
- zOù MAï PROB and SPEED are MIDI-MAP compliant

### v1.1.18 (20/04/2020)
- zOù MAï paste bug fixed
- zOù MAï track reset issue fixed

### v1.1.17 (20/04/2020)
- dIKT@T quantization fix
- dIKT@T note input display

### v1.1.16 (19/04/2020)
- liMonADe frame loading issue fixed
- 8re CV calibration issue fixed
- 8re gate type param added (full vs. pulse)
- NEW dIKT@T authoritarian quantizer
- all buttons skins redesigned

### v1.1.15 (04/04/2020)
- zOù MAï mini led buttons redesigned
- 8re (HUITre in french means oyster) is a pattern management tool for zOù MAï ... but not only

### v1.1.14 (27/03/2020)
- zOù MAï clock stability issue fixed
- pErCO cutoff issue at low sample rate

### v1.1.11 (08/02/2020)
- zOù MAï shift + left click fix for Mac OS X

### v1.1.10 (05/02/2020)
- MOiRE scene selection fixed
- ACnE autosave mode selection
- µ migration fixed
- liMonADe crash fix

### v1.1.9 (18/12/2019)
- cANARd can save samples again

### v1.1.8 (17/12/2019)
- maGma a channel can kill another one like oAï sampler
- maGma & póUPrè have 4 presets to slice their sample in 8, 16, 32 and 64 slices automatically

### v1.1.7 (17/12/2019)
- ACNe hold SHIFT pressed to move faders by pairs
- LoURdE skin reworked

### v1.1.6 (16/12/2019)
- All samplers i.e. OUAIve, cANARd, póUPrè, maGma and oAï now resample their samples accordingly to engine sample rate.
- ziNC inputs and controls are renamed (MOD vs. CARR)
- póUPrè, maGma and oAï parameters initialization fixed
- oAï KILL param added to stop another channel when trigged (CH/OH management for example)

### v1.1.5 (08/12/2019)
- zOù MAï shift + left click on track on/off button solo and select the track
- zOù MAï shift + left click on trig enable/disable the trig without using the mini keyboard

### v1.1.4 (07/12/2019)
- NEW oAï sampler

### v1.1.3 (05/12/2019)
- global skins cleaning
- NEW póUPrè sampler
- NEW maGma sampler

### v1.1.2 (30/11/2019)
- zOù MAï pattern change sync fix
- All plugins are v1.0 full compliant (getVoltage, getValue, setBrightness, ....)
- tOCAnTe Measure output fed by a PulseGenerator as other outputs

### v1.1.1 (21/11/2019)
- zOù MAï reborn

### v1.1.0 (12/11/2019)
- ACnE fix faders (trimpots) color gradient
- ACnE recording of faders movements doesn't jump anymore when using scenes automation
- ziNC fix frequency knobs color gradient depending on carrier signal

### v1.0.13 (25/10/2019)
- OUAIve, cANARd and liMonADe aiff format support
- liMonADe sync FFT computation after normalization and windowing

### v1.0.12 (21/10/2019)
- dTrOY add CV input for pitch sensitivity knob
- bordL add CV input for pitch sensitivity knob
- baR fix peak display
- mINIBar fix peak display
- bAFIs fix Drive param value display
- fix plugin.json Invalid license ID

### v1.0.11 (19/10/2019)
- *NEW* bAFIs (means mustache in Marseille's slang) Multiband distortion

### v1.0.10 (06/10/2019)
- dTrOY fix pitch knobs reset issue, and shift up and down buttons
- bordL fix pitch knobs reset issue, and shift up and down buttons

### v1.0.9 (03/10/2019)
- liMonADe fix framesize edition crash
- dTrOY fix pitch knobs range

### v1.0.8 (25/09/2019)
- liMonADe change frameSize text editor width
- baR add bypass led button
- mINIBar add bypass led button
- MOiRE fix jump led button click action

### v1.0.7 (27/08/2019)
- liMonADe fix inversion of waveform display
- OUAIve fix inversion of waveform display
- cANARd fix inversion of waveform display
- PeNEqUe fix inversion of waveform display
- OUAIve fix play speed x2 on stereo samples

### v1.0.6
- liMonADe small wavetables morphing issue fixed
- liMonADe frame number is now linked to the edited frame
- liMonADe frame size editor displays the correct value

### v1.0.5
- liMonADe wavetable loading bugfix
- OUAIve waveform display optimization
