# Analog FPV (`analog`)

Analog 5.8 GHz video on the DJI Goggles 3 and Goggles N3, received by their own radio. No receiver module, no PC, nothing
to solder: **ANALOG** is one more aircraft in the stock Select Aircraft menu.

```
VTX ))) the goggles' O4 radio ─ receive hook ─USB─► analog_view ─ FM, NTSC/PAL ─► VIDEO0, below the stock UI
```

Status: **stable** on the Goggles 3 with firmware 01.00.1600 (build 38460), **new** on the Goggles N3 with firmware
01.00.0900 (build 29024), see [Goggles N3](#goggles-n3). On anything else the mod changes nothing. Tested with one NTSC
transmitter, on the bench and in flight. What was validated and what was not is in
[docs/safety.md](https://github.com/tinkerglass-org/tinkerglass/blob/main/docs/safety.md).

## Using it

1. Middle button > **Status** > **Switch** > **ANALOG**. If a channel is remembered it tunes straight to it; on the first
   entry the matrix opens on **R1 (5658 MHz)**. Press **OK** to tune or move to another channel.
   From R1 with no saved channel, **Up → OK** opens search options without scanning.
   To tune the saved channel from the matrix, press **Up** until you reach the top bar.
   If the band pager (**Main 5** or **More 5**) is selected, press **Left**. Press **OK** on
   **last** (saved channel in digital mode) or **live** (current channel in analog mode) to tune.
2. Another channel, or a new search: **More > tinkerglass > Mods > Analog FPV > Band and channel** (the page's first row).
   The left rail switches between **Matrix** (default: 5x8 Band × Channel grid starting on your last channel, with a top
   **last** or **live** quick-tune bar and a **Main 5 / More 5** band pager), **Detected** (hits from the last scan, strongest first),
   and **Search** (optional one-shot band scan, or **Live Spectrum** for a continuous frequency-sorted sweep highlighting
   the cleanest channel). OK on any channel tunes it, remembers it and closes the page. The console's Home
   shows whether analog is on, the channel and the picture's state.
3. Back to O4: choose the aircraft in the same menu. The radio restarts with DJI's firmware.

### Quick bar

Over the analog picture, push the joystick **up**: a bar opens at the foot of the screen, where DJI's camera
settings open over an O4 picture.

| Tile | |
|---|---|
| Search | OK: a new search of the band, then the channel list. With a picture on air it asks for a second OK (`OK?`), as the list does: a search takes the picture away for about 13 s (9 s at 10 MHz) |
| Band | Up/Down: the band letter |
| Channel | Up/Down: the channel number |
| Frequency | what band and channel give; **OK TO TUNE** over it while they are not tuned yet |
| Signal | the picture's level, bars from its sync, NTSC or PAL; green with a picture, amber with a carrier only |

Left/Right move between Search, Band and Channel. Up/Down only choose; a choice not yet tuned shows in
amber. OK on Band or Channel tunes it; Back closes without tuning, and so does 10 s without a key. Only
channels the radio takes (5470 to 5969 MHz) are offered: band X, L1-4, D1-3, U1-7 and H8 are skipped.
In DJI's menus and panels the joystick stays theirs: the picture's process (`view/quickkey.c`) claims the key
through core.display's lease, which keeps it from the UI only while the UI shows nothing that takes the buttons.

| | |
|---|---|
| Channels | bands A, B, E, F, R and the others of the list between 5472 and 5967 MHz |
| Antennas | Goggles 3: four of the six at a time, combined; the left and the right one each from the fold-out or the headband. Goggles N3: all four, combined |
| No signal | the noise stays visible, always: a pilot may still see something in it. DJI's message box names the channel |
| Interference | lines torn by short bursts (Wi-Fi) are replaced by the previous field's, for two fields at most |
| Recording | the Record button and the shortcut bar, with the goggles' own recorder: every field, 59.94 fps with NTSC and 50 with PAL (29.97 and 25 where DJI's capture is not the one we know), the goggles' UI is in it. The file lasts as long as the flight: the recorder's frame rate is set to the camera's for each recording and given back after, and the frame times of a finished recording are made even |
| Album | the picture pauses while a video plays and comes back by itself |
| Flying O4 | ANALOG, a search and a new channel are refused while a connected O4 aircraft is armed, and for 10 s after its link is lost |
| Sleep | no screensaver and no sleep while analog is on, with a signal or without: switch the goggles off after flying |
| Camera view | a double tap on the goggles does nothing while analog is on: DJI's camera view cannot show beside the picture, and switching it off crashed DJI's media service again and again. Analog chosen while the camera view is on closes it first; if it does not close, analog is refused with a message |

O4's link, battery and connection displays are hidden while analog is on.

### Settings

In More > tinkerglass > Mods > Analog FPV (or `tg config analog key=value`):

| Setting | Default | What it does |
|---|---|---|
| `bandwidth` | 20 MHz | 20 MHz has less grain and stronger colour on a weak link; 10 MHz leaves the radio more spare time. The picture starts again within a second when it changes. |
| `antennas` | All four | All four antennas combined on the goggles, the best two, or the best one alone. The picture starts again within a second when it changes. |
| `picture_shape` | 4:3 | `16:9` fills the whole panel (1920x1080), for a camera that sends 16:9: in an analog signal it looks squeezed in 4:3 (1440x1080). `Native 2x` centres 1280x960 with doubled pixels across and exact 2x NTSC height (4:3 on PAL), keeping the OSD crisp. The signal does not say which it is. The picture starts again a second or two after it changes. |
| `click_filter` | Phase impulses | White and black dots of a weak signal. `Single samples`: a sample of frequency far outside both neighbours is replaced by their mean. `Phase impulses`: a sample of phase thrown off and back goes midway (about 2.5 dB better on recordings, see [FM-CLICKS.md](FM-CLICKS.md)). `Off`. A `1` or `0` saved before these choices counts as the default. Applies at once. |
| `channel_filter` | on | All four antennas: a 6 MHz low-pass on the combined signal before its phase is taken. Applies at once. |
| `steady_black` | on | Each line takes the black level and the sync height learnt from clean lines instead of its own back porch's: fewer bright and dark stripes on a weak link and no dark band after a Wi-Fi burst. Applies at once. |
| `weak_picture` | on | On a weak link the decoder narrows its bandwidth as the noise grows (below): much less grain and colour confetti, softer detail and paler colour on small things. A strong picture is decoded exactly as with it off. Applies at once. |
| `sync_flywheel` | on | Line and field syncs are taken only near where the camera's timing puts them, and missed ones are replaced by that prediction: at the edge of range the picture stays noisy but tears and jumps by rows or fields far less often (none in the bench test at -86 dB). Another timing (a camera or transmitter restarted) is taken after a few pulses agree on it. Off: any sync pulse is taken, as before. Measurements in [SYNC.md](SYNC.md). Applies at once. |
| `hold_lost_lines` | on | Lines with nothing of the picture left (the signal gone for a moment) show the frame before's, up to two frames in a row; a weak picture is still shown as it is. Applies at once. |
| `temporal_filter` | on | Mixes still parts of the picture with the frame before, for less grain; how much follows the noise the decoder measures on the sync pulses, and on a weak link it also mends the dots that clicks leave. Applies at once. |
| `enhance_picture` | on | Four things. **Weave:** where nothing moves the picture is made of both fields' lines instead of one field's: thin edges and the flight controller's text stand still (alone, each field shows them half a line higher or lower than the other, 30 times a second) and show more detail. Where something moves, each field is shown alone, as everywhere with it off. **Sharpness:** fine detail across the picture is made stronger; an edge goes at most 12 codes past what is around it, so the text gets no wide halo. Grain is smoothed instead, more in the dark, where cameras have most of it, and so are the dots under the text on a coloured background. **Black:** a camera that sends its black too high looks pale and bright; the darkest half percent of the picture is brought down, slowly and by 40 codes of 219 at most, and a gentle curve darkens the shadows a little more; white stays. **Colour:** the false colour at steep edges (the fringes of the text) and in the text's white is taken out, the camera's colour noise is smoothed and shown weaker in the dark, and the rest is up to an eighth stronger; beside very steep edges and in near white real colour fades too. Sharpness and stronger colour do less as noise grows. Uses no later field. Applies at once. |
| `search_on_open` | off | Off by default: opening the channel picker goes straight to the matrix on your last channel without scanning. When on, opening in analog mode searches automatically if the last search is older than 10 minutes or found no video (never while a picture is on air or an O4 aircraft is armed). |
| `cp_offload` | on | All four antennas: the radio's idle second core (CP, `hook/cp_hook.c`) combines them instead of the goggles, and sends the combined I/Q (31 MB/s instead of 123 MB/s). The goggles still run `channel_filter` and take the phase. Without that core the goggles combine as before. The picture starts again within a second when it changes. |

Every picture also writes `radio.log` beside `analog.status`: every 10 s the fields, sync, noise, the weak-picture level (`weak`, 0 off), signal, gain and
the samples lost to the ring and to pauses, the fields with rows that came too late for the panel (clear and noisy
ones apart), and each break of the stream with how long it was silent.

### Gain

The hook looks at each frame (0.26 ms with all four antennas, else 0.53) and writes the gain register of the radio chips itself
([view/fastgain.h](view/fastgain.h)): 6 or 12 dB down as soon as samples come within 2.5 dB of full scale, 2 to 4 dB up
every 2 ms once the signal has been low for 16 ms, which is longer than most fades. It does so whatever `antennas` is. The
external amplifiers stay on, as switching them takes a new receive window. The hook reports the gain in each frame's header.

If it finds a window it cannot work in, or a chip does not answer, it leaves the gain alone, and within half a second the
goggles choose it ([view/gain.h](view/gain.h)), as they always did before: from the levels of the last second, with a new
window for each change. Samples that clip were then cut after 30 to 200 ms, a change cost a few lines, and at 20 MHz one in
500 to 1000 stalled the radio.

With one or two antennas received, one that clips counts too, although it is not the one chosen: it would otherwise stay shut
out at the gain a weaker one needs.

Measured on the goggles on 2026-12-12, on the desk:

- A transmitter switched on next to them, all four antennas at 20 MHz, twice each: the samples clipped for 2 ms, with the
  goggles choosing the gain for 51 and 202 ms.
- The gain thrown up by about 25 dB behind the hook's back, four times a second, in each `antennas` setting at 10 and 20 MHz: the
  samples were loud for 0.8 to 1.7 ms on average, 2.1 at most. No restart of the radio; no sample lost, except 0.03 % with
  all four at 20 MHz.
- A chip made to seem dead: the goggles took over within half a second, at 10 and 20 MHz.
- In flight, all four antennas at 20 MHz, about 9 minutes with a signal from -22 to -90 dB: some 5800 changes, no restart of
  the radio, at most 0.04 % of the samples lost in 10 s; the goggles never had to take over.
- O4 after it, without a restart of the goggles: the aircraft linked, and analog came back (tried once).

Not tried: several transmitters on the air (with the amplifiers always on, a strong one nearby may disturb more).

## Limits

- At 10 MHz the sharpest edges, those of the OSD, get a faint echo.
- A change of gain costs no picture. Only while the goggles choose the gain (the fallback) and at 20 MHz, about one change in
  500 to 1000 stalls the radio, which restarts: a few seconds without a picture.
- The picture starts about a second after a channel change, up to about 10 s when the radio has to start first. The first
  picture after that takes some 0.3 s more: changes of bandwidth, receivers and antenna modes count from the second receive
  window on, and the hook waits for it. Before 2026-12-12 it did not, and a first picture could run on two antennas only.
- PAL was developed on synthetic signals; with real cameras it is confirmed by pilots' reports, not by measurements.
- From the camera to the eye it took about 27 ms, about 6 ms more than a Skyzone 04X Pro with the same camera (NTSC; filmed
  at 240 fps before 2026-12-18; the goggles' own part has become about a millisecond shorter since, by its own clocks).
- Three to four seconds after a picture begins the panel blinks, sometimes a few times: it is set to the camera's rate.

## Goggles N3

Firmware 01.00.0900 only. The N3 runs the Goggles 3's code; what differs is in `contract.json` per platform and in what follows.
The measurements in the other chapters are the Goggles 3's.

- **Radio.** Four antennas, none in the headband. DJI's firmware receives with two of them; words in its RAM turn on the others.
  Its search knows two slots and gives only one of them a bandwidth of its own, so another bandwidth takes a tune. What was
  measured on the way is in [N3-receiver-notes.md](N3-receiver-notes.md).
- **Panel.** An LCD of 60 Hz whose timing is not ours to set. For NTSC its pixel clock runs 0.1 % slower, for PAL the panel goes to
  DJI's own 50 Hz mode, and the clock follows the camera from there. A picture's end puts both back, the service does after one
  that died, and the next picture after a service that did.
- **Menu.** DJI's UI has no More menu on the N3. The tinkerglass console is the first row of the main menu (middle button), so where
  this file says More > tinkerglass, it is **tinkerglass** there.
- **2.4 GHz.** DJI's module stays on: how to put it to sleep is not known here. Keep the goggles some metres from a 2.4 GHz
  transmitter's antenna and check the link before take-off.

On one Goggles N3 with one NTSC transmitter (2026-12-19): in flight at 10 MHz (one stream of 23 minutes) and at 20 MHz (some
minutes), no restart of the radio, no sample lost; recordings, and going between O4 with an aircraft and analog. On a weak
signal 10 MHz looked a little better to the pilot and 20 MHz had the better colours. Other pilots flew it on their own N3s, with PAL
cameras too, and reported no problems (2026-12-20).

## How it works

**The radio.** The goggles' O4 radio is a chip of its own (Sparrow2) with several cores, loaded by a DJI service at
every boot. `view/load.c` restarts it the way that service does and adds a small program, the receive hook
([hook/hook.c](hook/hook.c)), to free RAM of its application core. O4's search for an aircraft then runs as always;
the hook has it listen on our channel, holds it there and sends the samples' phase over a USB channel the firmware
leaves unused, 15.36 million a second. One table in the radio's RAM is changed so that the search accepts all analog
channels. The search is moved off O4's channels before it starts, or the radio would link with an O4 aircraft that is on.
The radio always gets the O4 Air Unit Pro's images with a blank pairing, whatever aircraft was chosen last (DJI keeps a
set and a pairing per aircraft type), and DJI's service stays off while analog is on: it would write the radio's
pairing back over the chosen aircraft's. Leaving analog starts the radio and the service as DJI does.

**The antennas.** The search listens with all four receivers at once, and each has a power meter. The hook looks at them
every millisecond and picks the strongest one that does not clip ([view/antenna.h](view/antenna.h)). A change takes effect at a
millisecond's boundary; the samples before and after it are joined in phase, so it does not show. With two antennas
combined the hook sends the phase of the best one and of the strongest other one, and the goggles add them
([view/pair.c](view/pair.c)): the second is turned onto the first by their mean phase difference, and each weighed by its
phase noise. A pair stays at least 40 ms. Two antennas share the radio's buffer cleanly only in the same path mode, which
the radio's start-up calibration sets per antenna (the whole part of a delay of about 4 samples); the hook moves every
antenna to the same mode, with its filter shifted to keep the delay, before it combines.

With all four (the default) the radio's dump engine itself writes 8-bit I/Q of all four antennas into the bytes a pair
of 16-bit ones takes (it does so for a mask of three or four antennas). When `cp_offload` is on (default), `view/load.c`
also loads a volatile companion image ([hook/cp_hook.c](hook/cp_hook.c)) into free ITCM of the radio's idle 624 MHz CP
Cortex-M7 core (after verifying the stock FreeRTOS Idle instruction word). CP computes the 4-antenna MRC weights and DC
bias and combines in a Thumb-2 DSP loop ([hook/cp_mrc4.h](hook/cp_mrc4.h)). It sends the combined I/Q, 8 bits each, and not
its phase: `channel_filter` only helps before the phase is taken, and its 7 taps fit on the goggles but not in the CP's
budget. A weak signal is a step or two of those 8 bits, so the sum is sent up to 8 times finer, by the last frame's peak
(`cp_up`): whole steps would cost it 1 to 2 dB (simulated).

It goes out in small pieces (`IQP_FMT_IQ8_MRC4`: the four antennas' powers, then 2016 samples, 2 camera lines, 4 KiB). The CP
polls the ring's write pointer and combines each piece as soon as its last sample is in (0.10 of the 0.13 ms a piece takes);
the radio's other core only puts the header on and hands the buffer to the USB controller as it is, without the firmware's copy
and without the empty packet that ends a transfer. So eight pieces run into one transfer of the goggles, which
[view/radio.c](view/radio.c) does not wait for: it sees each piece's last word arrive in the transfer's memory. The kernel maps
that memory uncached, so it is read through a second, cached mapping, found once at the start by signing the pages and looking for
the signatures in the RAM the kernel does not call reserved ([view/ram_free.h](view/ram_free.h)); where `/dev/mem` refuses,
through the slow one. The piece is cleaned in the thread that received it. The radio's core sleeps at
nearly every tick of its clock, between two pieces: the radio's other tasks need that time, or it goes down. A piece waits
under 0.04 ms for it (simulated).

Measured on a G3 at 20 MHz, all four antennas, a picture on the bench (2026-12-19; the CPU at another time than in older tables):

| | whole frames from the CP, 0.75 ms ahead | small pieces, 0.4 ms ahead |
|---|---|---|
| a sample from the goggles' USB to the panel, mean | 2.10 ms | 1.21 to 1.23 ms |
| the radio's own delay, ring to USB, mean | 0.29 ms | 0.12 ms |
| fields with rows too late for the panel | 0.04 % | 0.06 to 0.08 % |
| samples lost | 0 % | 0 % |
| goggles idle | 33.5 % | 32.4 to 32.6 % |

With `cp_offload` off, or when the CP does not answer, the hook passes `IQ8X4` on in whole frames and the goggles
combine all four antennas on Linux NEON ([view/mrc4.c](view/mrc4.c)).
The 8-bit rounding is about 16 times coarser than the 16-bit samples', so the gain goes up to +35 dB instead of +20 in this mode.

**The headband's antennas.** The Goggles 3 have six antennas for the radio's four receivers. The crossed pair in the middle
has two of its own; the left and the right receiver each have a switch between a fold-out antenna and one in the headband.
DJI's firmware picks among them for O4, on reference signals of the aircraft. For analog it names the fold-outs, so until
now the headband's were never in use. Both switches are pins of the radio (0x5200c818, bits 0 and 1), and a switch goes over
in about 1 us without losing a sample.

With `cp_offload` the hook looks at the antenna not in use inside the vertical blanking, the left side in one field and
the right in the next ([view/headband.h](view/headband.h)): 50 us of samples, counted only as far as they have the
transmitter in common with another receiver, so that a noisy antenna does not pass for a good one. What decides is the
sum of all four receivers, averaged over 8 looks (a quarter of a second; at first from the 4th on): from 5 % more on,
the antennas change places, also in the blanking. The combining leaves its weights alone during a look and takes fresh
ones after a change. The goggles tell the radio with each request where the fields are. With no picture for a second
there is nothing to spoil, and the looks go on at any time. With `sync_flywheel` off, or a picture it has not locked
onto for a second, the fold-outs are in use. Simulated with fading at 10 m/s and antennas 6 dB apart: 1.2 to 1.3 dB more
in the weakest tenth of the time. In flight (2026-12-14, some 8 minutes) it was 0.14 dB on average: the fold-outs were
mostly the better ones. The headband's help where a fold-out is covered, folded or badly turned. radio.log has a line
every 10 s: the share of the looks with the headband's antenna in use (left/right), looks a second, changes, and the sum
in dB against the same looks with the fold-outs.

**The picture.** `analog_view` ([view/view.c](view/view.c) has the map of its threads) takes out the receiver's DC offset,
demodulates, decodes line by line and scales every line as it comes in. It is shown on the video plane below the stock UI.
A single-sample spike in the demodulated video, which is what a click of the receiver is, is replaced by the mean of its two
neighbours (and only if it lies outside their range by more than 1.3 rad: edges are left as they are).

**The panel.** The lines are written into the picture that is on the panel, 0.4 ms before it draws them (0.75 ms without the small
pieces: whole frames come late more often), instead of
collecting a field first. For that the panel has to run exactly as fast as the camera: its timing is set once per picture,
to the camera's field rate (NTSC 59.94 Hz, PAL 50 Hz) within 20 millionths, and from then on its pixel clock follows the
camera: the fraction of the PLL it comes from is moved by some millionths, up to 250 while the lines are far from where they
should be (there some 3 s after the picture begins), so that they stay that far ahead for the whole
flight ([view/pace.h](view/pace.h), [view/trim.c](view/trim.c)). One to three fields in a thousand have a strip of rows
that comes too late for that and is shown one refresh later. Where the PLL is not the one known, the timing alone is set,
within a few millionths, and the lines are 1 to 6 ms ahead. Every field goes to the panel this way, also in noise: only the
pacer's measurements wait for a clear picture. Before the timing is set, and if setting it fails three times, whole fields are
shown instead.

**The service.** `analog_view serve` owns the radio from the moment it leaves O4 until it is back there. It runs the
picture or a search as a child process; one that dies or hangs is started again, the second time with a freshly loaded
radio. After four failures, and on every way out, the radio is restarted with the stock firmware.

**The stock UI.** The preload adds the ANALOG row (below), hides what belongs to O4, and passes the Record button to
DJI's recorder.

**A question of DJI's, asked once.** While O4's background recorder is idle, DJI's UI keeps asking the media service for
the last background clip, and the service decodes part of every stored clip each time. In analog that went on for the whole
flight. The preload keeps the first answer while analog runs ([clip_poll.c](clip_poll.c)); measured on the bench with eight
clips stored: the four cores' idle 15.5 % -> 23 %.

A weak burst can still carry reliable colour: the decoder checks whether its phase agrees across lines (PAL: every second line).

**A weak picture gets less bandwidth.** FM noise grows with frequency, so at full bandwidth a weak picture is mostly grain
and colour confetti. The decoder measures the noise on every sync pulse; once a field's median passes about CNR 16 the
detail lift after the line comb turns into a gentle low-pass, colour is smoothed across and down the lines and faint
colour (noise on grey) is taken out, more as the noise grows. NTSC colour then switches on and off from the burst averaged
over lines instead of line by line, which removes grey bands. A strong picture is decoded bit for bit as before. The cost
is softer detail, paler and slightly spread colour on small things, and a few lines of colour shift downwards, all only on
a weak link. Measured offline on flight footage through a simulated link and on captures at the edge of range: luma error
-2 to -5 dB, colour noise -5 to -12 dB from CNR 12 down to 2; not yet in flight, not with a PAL camera, not at the
10 MHz bandwidth. `weak_picture` off keeps the full bandwidth at any noise.

## Files

In the mod's data folder (`analog_dir` in [contract/device.json](https://github.com/tinkerglass-org/tinkerglass/blob/main/contract/device.json)):

| File | Who writes | What |
|---|---|---|
| `analog.cmd` | UI, channel list | appended commands: `set-mode analog band R ch 5 freq 5806`, `set-mode digital`, `search [live] all\|common [id]` |
| `analog.conf` | UI, channel list, service | `key=value`, atomic: `mode`, the remembered channel, `scan_bands` (1: a first search only of the common bands) |
| `analog.status` | service, picture | `state`, `link`, `video`, `noise`, `sync`, `lines` (% of lines whose sync came on time; from 50 there is a `link`, and after two seconds `video`, also where the transmitter measures as noisy), `signal_db`, `channel`, `freq_mhz`, `standard` |
| `scan-results.txt` | search | `band ch freq nf level est_dbm hit` |
| `radio-clock` | picture | how far the radio's clock is off the goggles', in ppm |
| `radio` | service | the boot in which the radio is ours; without a running service the UI starts one to clean up |
| `analog-enter`, `menu.cmd`, `analog-leave` | the preload | a press in Select Aircraft, on its way to the entry worker |
| `service.lock`, `list.lock` | service; list, playback | one service; the picture pauses while the second one is held |
| `flying` | the preload | there while an O4 aircraft is armed: the list and the service leave the radio alone |
| `files.lock` | whoever changes `analog.cmd` or `analog.conf` | held for the change ([files_lock.h](files_lock.h)) |

In the mod's run folder (`run/analog/`):

| File | Who writes | What |
|---|---|---|
| `status` | the preload's entry worker | Home's row, card, LIVE line and pill ([docs/mods.md](https://github.com/tinkerglass-org/tinkerglass/blob/main/docs/mods.md), Home): off (grey, the remembered channel), starting or searching (amber), a search done or the list open (blue), a picture (green: channel, standard, signal), no video (amber), the service gave up (red) |
| `service.log` | service and its children | what they print, emptied at 256 KiB; the console's Logs shows it as Analog |

Live Spectrum snapshots travel over a RAM-only abstract-namespace `AF_UNIX` `SOCK_DGRAM` socket bound by `channels` (no files written in `run/analog/` during continuous sweeps).

## The ANALOG row

The class map is in [RE-aircraft-switch.md](RE-aircraft-switch.md). Three pointers in `libew_gls.so` are replaced from
a late thread:

| Pointer | Replacement |
|---|---|
| `DuStatusMenuUavSwitchItemMenuDataSource` vtable slot 11, `Size` | stock count + 1 |
| same vtable, slot 12, `At` | the extra index returns a copy of a stock tile with our title and picture |
| GOT entry of `DuStatusMenuUavSwitchDataSource_OnSetToSetUavType` | the ANALOG index runs our action, the rest goes to the stock setter |

Each pointer must hold what the dynamic linker bound it to, or nothing is replaced. Another mod may wrap these
functions (`aircraft_list` wraps `At` to leave rows out); the replacements then call through its wrapper, and the
ANALOG row stays after DJI's rows, with a copy of the first aircraft tile that is listed.

## Safety

- **The mod only receives.** The hook has no command to transmit and refuses writes to the transmitter's registers.
  Whether DJI's firmware sends anything by itself while it searches for an aircraft was not measured.
- **The 2.4 GHz link to DJI's remotes is off while analog is on**, on the Goggles 3 only ([view/gfsk.c](view/gfsk.c)). It is a module of its
  own that hops over its channels without a remote too. Its DJI service is stopped and the module put to sleep the way
  DJI leaves it with the goggles off: its radio off, its clock on. The goggles have no clock of their own and take the
  time from this one at the next start. A module that does not answer is held in reset instead (answers still queued
  for DJI's service are read before ours is sent, so only a fresh one counts); its clock then stands still, and
  goggles switched off in analog start with the time they had when analog started. Leaving analog starts the
  service, which wakes the module and sets it up again. After a killed service the next one does; if the modded UI is
  gone as well, a power cycle does. Held in reset, the module was measured silent; asleep, not yet. In the first minute
  after the goggles' start it stays on, as DJI's updater asks it for its version then. During analog a remote has no
  link over it and cannot be paired. Goggles in ham mode have the country's 2.4 GHz channels after analog until an O4
  aircraft links.
- **O4 gets its own radio back.** The channel table is changed only while analog is on: every way out of analog restarts
  the radio with DJI's firmware and tables. If the service and the modded UI are both killed at once, a power cycle does.
- **DJI's radio firmware stays as it is.** The hook is only ever in the radio's RAM and is loaded anew each time analog
  starts. With the mod installed and boot start on, the goggles come back in the mode used last, analog included.
- **Known firmware only.** The UI's build number, every pointer that is replaced, and the radio firmware's words that
  are about to change are compared first. If one differs, it is left alone.
- **The panel gets its timing back.** Analog changes its blanking only, for 59.94 or 50 Hz, with DJI's own calls, and goes back to
  the mode it found when the picture ends. A timing of one's own must not stay: DJI's player would bring the panel to a standstill after a
  video. After a crash it stays until the picture begins and ends again, or a power cycle. The Goggles N3 get no timing of
  ours, only DJI's 50 Hz mode for PAL; after a crash the service sets the 60 Hz mode again.
- **The panel's clock gets its rate back.** While a picture is shown, the fraction of the PLL behind the panel's pixel clock
  is written directly, by at most 250 millionths (on the Goggles N3 from 999 below DJI's rate, 21 in PAL): the kernel has no call for it and never changes it after boot. The DSI
  link's reference, the front camera's clock and the second display path come from the same PLL and move with it. It is
  written only where the device tree names the known PLL, marks its rate as one the kernel leaves alone, and its
  registers read as its own rate, or as what a run that was killed may have left of it. While it follows, it moves by
  10 millionths a refresh at most; it is put back in one step: by the picture when it ends, by the service after a
  picture that died or was killed and on every way back to digital. After a killed service it stays, within that
  range, until the next picture starts, or a power cycle; so it does where the service cannot reach it, which it says
  in its log.
- No writes to `/system`, `/vendor` or any partition.

## Build and test

```sh
./tg dev build --only=analog
npx tsx --test mods/analog/test/*.test.ts      # rows, list, entry, service, picture, panel, antennas, gain
./tg dev push --mods=analog                    # RAM install; a reboot undoes it
./tg logs --mod=analog                         # expect "installed: ANALOG added to Select Aircraft"
```

On the goggles `bin/analog_view -f 5843` shows a channel and prints its statistics every 2 s (leave analog first);
`analog_view load <hook>` and `analog_view stock` restart the radio with the hook or without.

## Reception HUD

Antennas with their bars, channel, signal level and goggles battery (`view/hud.c`, drawn by `view/g3_analog_hud.h`).
core.display shows it as its overlay card, so it takes no button and hides under DJI's menus, dialogs and the quick bar;
DJI's recorder records the UI, so it is in recordings. A thread of the viewer at normal priority looks five times a second,
redraws only when something shown changed and publishes only the changed pixels. It takes no lock of the picture's threads.
Settings > Analog FPV: Reception HUD (`Center`, `Right`, `Left`, `Off`), HUD position (`Top`, `Middle`, `Bottom`) and HUD
size; a change shows within a second.

- Place: `Center` (default) draws a slim single-row pill at the top, or at the bottom with `Bottom`; `Right` and `Left` sit in
  the black bar beside a 4:3 picture at Top, Middle, or Bottom, clear of the flight controller's OSD (over a 16:9 picture they
  draw a compact strip). In the right bar they keep clear of DJI's recording time and of "No video signal"; at the bottom a
  message of DJI's during a picture still covers the same place.
- Battery: the goggles' battery percentage and charging indicator are read from `dji_sys`'s blackbox log every 2 s (`--%`
  after about 14 s without a new report). DJI's own icon is hidden only while the HUD is on the screen and has a value
  (`hud_battery` in analog.status, core.display's `overlay_shown`).
- Antennas: those in use are lit. A2 and A3 become H2 and H3 while that receiver is on its antenna in the headband, and the
  icon lights that half of the band over the goggles instead of the fold-out antenna. With all four combined each has the bars of its own power; with two, both have the
  stronger one's, the only level known. 4/3/2/1 bars from -55/-65/-75/-85 dB.
- Colour: how well the picture holds, from the lines whose sync came on time in the last second: green (cyan with one
  antenna) from about 80 %, amber from about 60 %, red below and on NO SIG (`video` in analog.status, where the bars are
  hidden). Amber too when the strongest antenna has been down to one bar for about two seconds, before the picture fails.
  Not the measured noise.
- Level: `signal_db`, the frames' peak less the gain: dB, not an RSSI.
- The dump engine's mask bits 0..3 are R0 R1 A2 A3 (AnalG3N's names): R0 and R1 are the crossed pair in the middle of
  the headset, A2 the left and A3 the right of the antennas that fold out (covered by hand, 2026-12-13).

## Credits

The order does not mean roles; everyone here made the mod better.

- [MacieGx](https://github.com/MacieGx): the first version of the mod, combining the four antennas, gain control, picture sync, recording
- [yi5](https://github.com/0x796935) (0x796935): antenna combining on the radio's CP core, the reception HUD, the Native 2x picture, the click filter's threshold
- [LAP87](https://github.com/LAP87): [OpenDJI](https://github.com/LAP87/OpenDJI), where the receive hook, its loader, the sample format and the video decoder come from
- [dmitrii-galantsev](https://github.com/dmitrii-galantsev): weak NTSC colour, a faster scaler, the channel page in the console, leaving analog without DJI's dialog
- [IIIEBA](https://github.com/IIIEBA): the quick bar
- [FLORIANSV35](https://github.com/FLORIANSV35): button sounds on the quick bar, the smoothed antenna power behind the HUD's bars
- [Zuim](https://github.com/zuim): the display code, from PC Display; working together with Aircraft list; the channel list from the Status menu
- [stv0g](https://github.com/stv0g): key hints drawn as keycaps, safer file writing
- [TamairNV](https://github.com/TamairNV) (Tamer Vassib): the first port to the Goggles N3, which the one here began from
- [wrexik](https://github.com/wrexik) (Kryštof Šebek): N3 gain and scan slot work, tests for both goggles
- [FelipeCris](https://github.com/FelipeCris): proposed automatic colour control, PAL line averaging and the strided input in OpenDJI PR 6; written anew here

Thank you also to everyone who tested the mod, reported problems and shared ideas.

The receive hook, the sample format and the video decoder (`hook/`, `view/iq_pack.h`, `view/fm_cvbs_demod.*`) and the
way to load the hook into the radio (`view/load.c`) come from [OpenDJI](https://github.com/LAP87/OpenDJI) by LAP87 and
contributors, under the MIT licence ([view/LICENSE.OpenDJI](view/LICENSE.OpenDJI)). Thank you!

The click filter's threshold comes from [OpenDJI PR 15](https://github.com/LAP87/OpenDJI/pull/15) by 0x796935.

The reception HUD's renderer (`view/g3_analog_hud.h`) is from [AnalG3N](https://codeberg.org/yi5/AnalG3N) by yi5, here
under this repository's AGPL-3.0-or-later with the author's permission; its changes are listed in its header.

The display code (`view/screen.c`) is a reduced version of [PC Display](../pcdisplay)'s.
