# ar-audioengine

A C++ framework for building real-time audio applications on Linux embedded boards powered by Qualcomm chipsets. 

The developer writes a simple audio callback (`render()`), and the engine takes care of the rest — setting up the [AudioReach](https://audioreach.github.io/index.html) pipeline that streams audio from the CPU through the Qualcomm Hexagon DSP to the hardware codec.

## Branches

Each branch builds on the one above it. This is the **`cpu-buffer`** branch.

| Branch | What it adds | QLI image | ADSP firmware | Also needs |
|---|---|---|---|---|
| `main` | The engine: `render()` once per period, audio read and written through AGM (RW mode) | QLI 1.8 or 2.1 (on 2.1: `-s 0 -e 0 -E 1`) | Stock | |
| `mmap` | MMAP mode (`-M`): the engine reads and writes the DSP's shared ring buffers. Blocks shorter than 1 ms. EVL route (`--evl`) | QLI 2.1; the Xenomai (EVL) image for `--evl` | Custom: frame duration | An ACDB with Shared Memory Pull/Push Mode graphs (the QLI 2.1 ACDB has none). For periods under 48 frames, an AGM PCM plugin with a smaller minimum period |
| `sync-start` | `mmap`, plus playback and capture Codec DMAs that start together | As `mmap` | Custom: frame duration, sync start | As `mmap`, plus the AGM branch [`codec-dma-early-device-prepare`](https://github.com/victorzappi/audioreach-graphmgr/tree/codec-dma-early-device-prepare) |
| `cpu-buffer` | Only the CPU-buffer route: the engine reads and writes the Codec DMAs' own buffers, and the DSP does nothing per block. `sync-start` without its MMAP and read/write routes | QLI 2.1 Xenomai (EVL) image | Custom: frame duration, sync start, CPU buffer, sync align, buffer layout | The AGM branch [`codec-dma-early-device-prepare`](https://github.com/victorzappi/audioreach-graphmgr/tree/codec-dma-early-device-prepare), the `ar_lpass_map` kernel module (`kernel/ar_lpass_map`), and the kernel's `fs_sync_va` ([kernel fork](https://github.com/victorzappi/kernel/commit/928c5ccd5913), on). The stock ACDB and AGM PCM plugin are fine |

**Custom ADSP firmware:** built from Qualcomm's proprietary ADSP sources
(ADSP.HT.5.5.c8-00256.2, `kodiak.adsp.prod`, for the QCS6490), with our changes to the
Codec DMA module. It is not published. A firmware with more changes also runs the
branches above it.

## How it works

AudioReach is Qualcomm's signal processing framework for audio on Linux. It manages graphs of processing modules running on the Hexagon DSP and routes audio between the application processor (CPU) and the codec.

ar-audioengine abstracts away the complexity of AudioReach's mixer controls, graph key values, and backend configuration. You write three functions:

- **`setup()`** — called once before audio starts; initialize your state here
- **`render()`** — called once per audio period; fill the audio buffer with samples
- **`cleanup()`** — called when audio stops; free your resources here

On this branch, AudioReach only sets the path up. The audio itself goes straight between
`render()` and the Codec DMA buffers, and the DSP does nothing per block (see
[CPU-buffer route](#cpu-buffer-route)):

```
mic → Codec → capture DMA buffer → render() → playback DMA buffer → Codec → speaker
```

DSP use cases are described by graphs — directed arrangements of processing modules. These graphs are selected at runtime by passing graph key values (GKVs) that identify the stream type, device, device post-processing, and instance.

For more details on AudioReach internals, see the [AudioReach documentation](https://audioreach.github.io/index.html) and the [AudioReach GitHub](https://github.com/Audioreach).

## Target platforms

ar-audioengine targets any Linux board or SoC that supports AudioReach and has a Qualcomm-released toolchain. This includes boards like the Qualcomm RB3 Gen2, with broader platform support expected as AudioReach adoption grows.

## Project structure

```
ar-audioengine/
├── core/                   # Engine source files
│   ├── main.cpp            # Entry point, command-line parsing, audio loop
│   ├── agm_mixer.cpp       # AudioReach graph and mixer control setup
│   ├── hw_mixer.cpp        # Hardware mixer path configuration
│   ├── pcm_utils.cpp       # PCM format utilities
│   ├── cpu_perf.cpp        # CPU affinity and performance-governor control
│   └── default_render.cpp  # Default sine wave renderer
├── include/                # Header files
│   ├── agm_mixer.h
│   ├── hw_mixer.h
│   ├── pcm_utils.h
│   ├── cpu_perf.h
│   ├── render.h            # The render API your project implements
│   ├── audioreach_mappings.h
│   └── optparse.h
├── projects/               # User audio projects
│   ├── sine/
│   │   └── render.cpp      # Example: sine wave generator
│   └── passthrough/
│       └── render.cpp      # Example: first capture channel -> all playback channels
├── CMakeLists.txt
├── LICENSE
└── README.md
```

## Building

ar-audioengine uses CMake. Build directly on the target board or cross-compile with the appropriate Qualcomm toolchain.

Some projects pull in dependencies tracked as git submodules (e.g. libsndfile, RTNeural). Clone the repo with submodules included:

```bash
git clone --recurse-submodules https://github.com/victorzappi/ar-audioengine.git
```

If you already cloned without that flag, fetch them into the existing checkout instead:

```bash
git submodule update --init --recursive
```

### Default project (built-in sine wave)

```bash
cmake -B build
cmake --build build
```

### Custom project

```bash
cmake -B build -DPROJECT_PATH=projects/sine
cmake --build build
```

The `PROJECT_PATH` can be relative to the source directory or absolute. The specified folder must contain a `render.cpp` file. All `.cpp` files in that folder are compiled, and the folder is added to the include path.

### Switching projects

CMake caches the project path. To switch, either delete the build directory:

```bash
rm -rf build
cmake -B build -DPROJECT_PATH=projects/another_project
cmake --build build
```

Or explicitly unset the variable:

```bash
cmake -B build -UPROJECT_PATH
cmake --build build
```

### Build options
```bash
# Debug build (default is Release with -O2)
cmake -B build -DCMAKE_BUILD_TYPE=Debug

# Custom board-specific config file paths
cmake -B build -DMIXER_PATHS=/path/to/mixer_paths.xml -DBACKEND_CONF_FILE=/path/to/backend_conf.xml -DCARDS_CONF_FILE=/path/to/card-defs.xml

# Without the EVL (Xenomai 4) route, for an SDK that has no libevl headers.
# The engine then runs only with --no-evl
cmake -B build -DEVL=OFF
```

If not passed, the default configuration XML files will target the [Qualcomm RB3 Gen 2](https://www.qualcomm.com/developer/hardware/rb3-gen-2-development-kit) board.\
All options can be combined in a single configure command.

### Clean

```bash
cmake --build build --target clean
```

### Cross-compilation

Source the environment of the SDK built with the QLI 2.1 Xenomai image, then pass the CMake toolchain file:
```bash
source /opt/qcom-wayland/2.1-xenomai/environment-setup-armv8-2a-qcom-linux
cmake -B build -DCMAKE_TOOLCHAIN_FILE="$OE_CMAKE_TOOLCHAIN_FILE" -DPROJECT_PATH=projects/sine
cmake --build build
```
If the path to the CMake toolchain file is not exported automatically, look for it in the SDK sysroot (_$OECORE_NATIVE_SYSROOT_). The path should look like this:
```bash
cmake -B build -DCMAKE_TOOLCHAIN_FILE="$OECORE_NATIVE_SYSROOT/usr/share/cmake/OEToolchainConfig.cmake" -DPROJECT_PATH=projects/sine
```

## Running

```bash
./build/ar_audioengine [options]
```

**Sound servers:** if the image runs PipeWire or PulseAudio, ar-audioengine works only
while the sound server is stopped. Stop it before running the engine, including its
socket, or the server starts again as soon as a client connects. With systemd user
units, for example:

```bash
# PipeWire
systemctl --user stop pipewire.socket pipewire-pulse.socket pipewire.service pipewire-pulse.service wireplumber.service
# PulseAudio
systemctl --user stop pulseaudio.socket pulseaudio.service
```

### Options

The engine always runs full duplex: the capture DMA paces the loop. Most options come in
playback and capture variants, using a case-symmetric convention: playback is the
lowercase letter, capture is the same letter upper-cased (e.g. `-w`/`-W` for the stream
graph key). The block (`-p`) is the same for both streams. The defaults are for the RB3
Gen 2 on QLI 2.1 with the stock ACDB.

Each stream's channel count and rate are not options: they come from the backend config
(`/etc/backend_conf.xml`, or `-DBACKEND_CONF_FILE` at build time), which is the format
the Codec DMAs run in. Both backends must have the same rate.

#### Shared

| Option | Description | Default |
|---|---|---|
| `-c`, `--virtual-card` | Virtual card number | `100` |
| `-s`, `--physical-card` | Physical card number | `0` |
| `-p`, `--period-size` | The block: frames per Codec DMA period, both streams | `960` |
| `-m`, `--cpu-affinity` | Pin the audio thread to this 0-based CPU index | `7` |
| `--no-cpu-affinity` | Don't choose a CPU for the audio thread | |
| `-g`, `--performance-governor` | Force every online CPU's scaling governor to `performance` for the run, restored on exit | `on` |
| `--no-performance-governor` | Leave the governors as they are | |
| `--evl` | Run the audio thread out-of-band under EVL (Xenomai 4) | `on` |
| `--no-evl` | Run the audio thread under Linux, without EVL | |
| `-h`, `--help` | Print help and exit | |
| `--verbose` | Print engine diagnostics (device/graph setup, mixer ctls, CPU pinning, DMA addresses...) | `off` |

The audio thread runs under EVL, on CPU 7 (isolated from Linux on the QLI 2.1 Xenomai images)
and with every CPU at its highest clock, so that Linux doesn't delay short blocks (see
"CPU-buffer route"). If the kernel or the build has no EVL, the engine stops and says so: it never falls
back to Linux by itself. Two kinds of project may need other settings:

- **System calls in `render()`**, as GPU and NPU inference may make: under EVL each one moves
  the audio thread back to Linux for that call (an in-band switch, counted at exit). Compare
  with `--no-evl`.
- **Threads started in `setup()`**, as ONNX Runtime can: they inherit the audio thread's CPU
  and priority, unless the project sets them itself. Use `--no-evl --no-cpu-affinity`: with
  EVL, the audio thread always stays on one CPU, the one it started on.

The performance governor needs write access to
`/sys/devices/system/cpu/cpu*/cpufreq/scaling_governor` (root, or matching
udev/permission setup) to actually take effect. If a CPU's governor isn't
writable (or has no cpufreq driver), it's skipped with a warning — the flag
never fails the run, it just silently has no effect on that CPU.

By default the engine only prints the startup banner and a message on
successful exit; errors and warnings always print regardless. Pass
`--verbose` to also see per-stream diagnostics (frontend/backend resolution,
PCM config, mixer ctl and graph setup, CPU pinning/governor changes, the DMAs).

#### Playback

| Option | Description | Default |
|---|---|---|
| `-d`, `--playback-virtual-device` | Virtual device number | `100` |
| `-e`, `--playback-physical-device` | Physical device number | `0` (`CODEC_DMA-LPAIF_WSA-RX-0`) |
| `-t`, `--playback-frontend-name` | Frontend device name | auto |
| `-k`, `--playback-backend-name` | Backend device name | auto |
| `-o`, `--playback-path` | Hardware mixer playback path | `speaker` |
| `-w`, `--streamrx` | Stream graph key value | `PCM_LL_PLAYBACK` |
| `-x`, `--streampp-rx` | Stream PP graph key value | `0` |
| `-y`, `--devicepp-rx` | Device PP graph key value | `DEVICEPP_RX_AUDIO_MBDRC` |
| `-z`, `--devicerx` | Device graph key value | `SPEAKER` |
| `-i`, `--instancerx` | Instance graph key value | `INSTANCE_1` |
| `--playback-watermark` | The playback Codec DMA's FIFO watermark, 1 to 8 32-bit words | one frame |

#### Capture

| Option | Description | Default |
|---|---|---|
| `-D`, `--capture-virtual-device` | Virtual device number | `101` |
| `-E`, `--capture-physical-device` | Physical device number | `1` (`CODEC_DMA-LPAIF_VA-TX-0`) |
| `-T`, `--capture-frontend-name` | Frontend device name | auto |
| `-K`, `--capture-backend-name` | Backend device name | auto |
| `-O`, `--capture-path` | Hardware mixer capture path | `speaker-mic` |
| `-W`, `--streamtx` | Stream graph key value | `RAW_RECORD` |
| `-X`, `--streampp-tx` | Stream PP graph key value | `0` |
| `-Y`, `--devicepp-tx` | Device PP graph key value | `0` |
| `-Z`, `--devicetx` | Device graph key value | `SPEAKER_MIC` |
| `-I`, `--instancetx` | Instance graph key value | `0` |
| `--capture-watermark` | The capture Codec DMA's FIFO watermark, 1 to 8 32-bit words | one frame |

Graph key values can be passed as strings (e.g., `SPEAKER` for playback,
`RAW_RECORD` for capture) or hex numbers; `0` leaves the key out. The stock QLI 2.1
`PCM_RECORD` graph includes Fluence, which the custom firmware does not open:
`RAW_RECORD` reaches the same capture Codec DMA.

### Example

4-frame blocks (83 us at 48 kHz):

```bash
./build/ar_audioengine -p 4
```

### Synchronized full-duplex start

When the second stream starts, the DSP enables the capture Codec DMA interface, waits
for the capture DMA's first word, and enables the playback interface 10 us later (on an I2S
port right away: see the RUBIK Pi 3 notes under "CPU-buffer route"). So the
playback DMA starts on the same playback-codec frame tick relative to the capture DMA on
every start. Enabled together, the two interfaces start at a random point of the codecs'
20.8 us frame, and the playback DMA ends up one frame closer to or further from the capture
DMA from one start to the next: that moved the round trip by up to one block, and at 3-frame
blocks it left some runs with late periods.

That is only the same every time if the two codecs' frame ticks are too. The playback (WSA)
and capture (VA) codecs count their 48 kHz frames from the same clock, each with its own
counter, and the kernel starts the two counters 102 to 123 us apart (measured) each time it
powers the codecs up. So without a fix, where the playback ticks fall relative to the
capture ticks changes at every power-up, anywhere in the frame; it moves the round trip by
up to a sample and the engine's time per block by up to a frame (see the CPU-buffer route).
When the playback ticks fall about halfway between capture ticks, the playback enable lands
on a tick, and the playback DMA can still start one frame either way (2 of 94 power-ups). The
kernel's `fs_sync_va` fixes it: the WSA driver restarts the VA counter right before starting
its own, with interrupts off, so the ticks line up at every power-up (-0.05 to +0.20 us over
46 power-ups on 13 boots). The 10 us delay then puts the playback enable halfway between two
playback ticks. See "CPU-buffer route" for how to turn it on.

`AE_START_STATUS=1` prints, at exit, when each interface was enabled and how many FIFO and
bus errors each DMA had.

```bash
AE_START_STATUS=1 ./build/ar_audioengine -p 4
```

Without the AGM branch
[`codec-dma-early-device-prepare`](https://github.com/victorzappi/audioreach-graphmgr/tree/codec-dma-early-device-prepare),
the interfaces still start together, but the capture codec powers up after the start,
which shifts capture by about 0.5 ms.

### CPU-buffer route

The engine works on the Codec DMAs' own double buffers, as Bela does. When the capture DMA
finishes a period, the engine reads it, calls `render()`, and writes the playback period 2
periods after it (in the double buffer, the one with the same index). The DSP does nothing
per block. From capture to playback takes 2 periods, at every block size and whatever
`render()` takes. With the kernel's `fs_sync_va`,
each block has one period less one frame from the end of its capture period until the
playback DMA reads it: 20.8 us at 2-frame blocks, 41.7 us at 3 frames and 62.6 us at 4
frames, the same at every power-up. Without it, the codecs' frame ticks fall anywhere
relative to each other and this time changes at every power-up by up to a frame: at 2-frame
blocks it was 10.6 to 31.4 us over 94 power-ups on 18 boots, and the 7 power-ups with less
than about 13 us had late periods.

The audio goes only through the DMA buffers. The graphs are still opened and started,
because the Codec DMA modules in them set up the DMAs, but no module runs per block. So
the graphs can be any that reach the speaker and the mic Codec DMAs, and the PCMs are
never read or written: the DMA block is the period given with `-p`, whatever period the
PCM opens with.

Besides the custom firmware with the CPU-buffer change, this needs:

- **The `ar_lpass_map` kernel module.** It maps the DMA buffers and registers into the
  engine, since the kernel has no `/dev/mem`. Build it against the board's kernel (a
  build tree prepared with `make modules_prepare`), then load it:
  ```bash
  make -C kernel/ar_lpass_map KDIR=<kernel build tree> ARCH=arm64 CROSS_COMPILE=aarch64-qcom-linux-
  ```
  ```bash
  insmod ar_lpass_map.ko
  ```
- **The kernel's `fs_sync_va`**, so the two codecs' frame ticks line up at every power-up
  (see "Synchronized full-duplex start"). It is a parameter of the WSA macro driver
  (`snd-soc-lpass-wsa-macro`), added by commit
  [`928c5cc`](https://github.com/victorzappi/kernel/commit/928c5ccd5913) of the kernel fork
  (branch `qcom-6.18.y-evl`), and off by default. Turn it on with a modprobe option, e.g.
  `/etc/modprobe.d/wsa-fs-sync-va.conf`:
  ```
  options snd_soc_lpass_wsa_macro fs_sync_va=1
  ```
  On a kernel without that commit, build the driver from the fork as a module for the
  board's kernel and put it in `/lib/modules/$(uname -r)/updates/` (then `depmod -a`). Check
  after a reboot (`Y` is on; it can also be switched at run time by writing 0 or 1):
  ```bash
  cat /sys/module/snd_soc_lpass_wsa_macro/parameters/fs_sync_va
  ```
- **A kernel with the glink fix**, commit
  [`cac96d6`](https://github.com/victorzappi/kernel/commit/cac96d678252) of the same fork.
  The engine runs without it, but on the EVL kernel without it about 1 boot in 15 to 30
  comes up with no sound card: the kernel's link to the ADSP breaks while it is set up.
  On a kernel without that commit, build `qcom_glink_smem` from the fork as a module and
  put it in `updates/` as above.
- **The backend config** for the channels and rate. The engine also checks the channel
  counts against what the firmware reports.
- **EVL** (on by default), with the audio thread on an isolated CPU (`-m`, CPU 7 by default).
  Without EVL (`--no-evl`) the loop polls in a busy wait, and Linux still interrupts it now
  and then.
- **The `performance` governor** (`-g`, on by default). The out-of-band audio thread may not count as load
  for the default `schedutil` governor, which can then leave its CPU at a low clock.

**Buffer layout.** The engine takes the layout from what the firmware reports, so the same
code runs on Codec DMA (RB3 Gen 2) and I2S (RUBIK Pi 3) endpoints. The DMAs move 32-bit
words, and a frame must be a whole number of them:

| Endpoint, format | In the buffer |
|---|---|
| Codec DMA, 16-bit | one sample per word, in the upper 16 bits (Qualcomm keeps 16-bit packing off) |
| I2S, 16-bit stereo | two samples per word, left in the lower half: one word per frame |
| I2S, 16-bit mono | carried as 2 channels (the I2S driver always opens an even number); the second half is skipped on capture and written as 0 |
| 24- and 32-bit, both | one sample per word, at the top (MSB-aligned) or at the bottom, as the firmware reports |

A layout where frames share a word (16-bit mono packed) is refused. The firmware's report
needs its `bit_width` and `data_align` fields (ADSP patch `cpu-buffer-layout.patch`).

**RUBIK Pi 3.** The I2S endpoint needs the I2S port of the firmware changes (ADSP patch
`i2s-port.patch`), and `ar_lpass_map` needs a third window over the I2S rings, which are in
LPASS memory at `0x03A1xxxx`:
```
options ar_lpass_map mem_base=0x03260000,0x0336c000,0x03a10000 mem_size=0xc000,0x3000,0x1000
```
Run it with the board's backend and mixer paths: `-s 0 -e 0 -E 1 -o headphones -O headset-mic
-z HEADPHONES -Z HEADPHONE_MIC -Y 0`. The onboard Ethernet chip used to put a click every
32 ms into the headset-mic input, a 31.25 Hz buzz. The click came from PCIe Clock PM on the
link of the USB 3 controller (`0000:01:00.0`), which the chip wakes every 32 ms, and the
board's image now turns Clock PM and ASPM off on that link with a udev rule. The idle mic
noise in the audio band is then about -55 dBFS RMS, the same as with the chip disconnected.
On an image without that rule, write 0 (as root) to `clkpm`, `l1_aspm` and `l0s_aspm` in
`/sys/bus/pci/devices/0000:01:00.0/link/`. On 2026-12-05 (QLI 2.1 Xenomai image for the Rubik,
`--evl -m 7 -g`): 4-frame blocks for 7.9 s and 2-frame blocks for 9.9 s, 0 late and 0
skipped periods, playback enabled 55 us after capture (aligned start), watermark 1 word.
On the Rubik the playback DMA is still reading the end of a block's period when the capture
period ends, and leaves it about 10 us later: the engine waits for it before writing, and each
block has one period plus 10 us. The I2S port's playback side can start only at one point in
each frame, about 11 us after each capture DMA word, so on I2S the engine asks for the
playback interface right at the capture DMA's first word, not 10 us after it. With 10 us the
enable landed within about 1 us of that point, and about half the starts came one frame late,
with the playback DMA leaving the period 31 us after the capture period instead of 10 us
(32 starts on 2026-12-18, 13 on 2026-12-25); right at the first word, 20 of 20 starts were
the intended one (2026-12-25). Until 2026-12-18 the engine wrote the first period the playback DMA had
not started, so that period changed with when `render()` ended: a `render()` ending within
those 10 or 31 us gave 1 period of latency instead of 2, and one ending close to them made
every block late (for the `nam` project, at some block sizes on about half the starts).
`fs_sync_va` is an RB3 item (its WSA and VA macros); the Rubik image's kernel has the glink fix.

At exit the engine reports any late playback periods (until 2026-12-18 it also reported
skipped ones: with a fixed period there are none). On the RB3 Gen 2 (QLI
2.1 Xenomai image, stock ACDB and AGM PCM plugin), `-m 7 -g`, 10 s per run:

| Block | With `--evl` | Without EVL |
|---|---|---|
| 4 frames (83 us) | no late or skipped periods (3 runs) | no late or skipped periods (3 runs) |
| 3 frames (63 us) | no late or skipped periods (3 runs) | |
| 2 frames (42 us) | no late or skipped periods (3 runs, and 3 more of 30 s) | |

Before the aligned start (both interfaces enabled together), without `-g`: 3, 2 and
960-frame blocks had no late or skipped periods with `--evl`; at 4 frames, 8 of 9 runs had
none, and one had 51,392 late and 7,346 skipped of 118,972 (cause not found). Without
either `-g` or EVL, runs at 4 frames had up to 250 late periods in 10 s.

#### Round-trip latency

Measured with the `latency_tester` project (`projects/latency_tester`): a pulse every
second on the speakers, and the samples until the mic hears it. The RB3 Gen 2 has no
line in or out, so a speaker faces the board's microphone (a TDK T5818 on the mainboard;
the speaker outputs are on the interposer). Built with
`-DPROJECT_PATH=projects/latency_tester`:

```bash
./build/ar_audioengine -p 2
```

With the speaker 1 cm from the mic, one run of 10 s per block size (8 pulses each), the
same for every pulse:

| Block | Round trip | Engine: 2 blocks | The rest |
|---|---|---|---|
| 2 frames | 34 samples (0.71 ms) | 4 | 30 |
| 3 frames | 36 samples (0.75 ms) | 6 | 30 |
| 4 frames | 38 samples (0.79 ms) | 8 | 30 |

The first pulse of each run measured one sample less. With the speaker a few cm away
(3 runs of 10 s per block size) every round trip was 3 samples longer: 37, 39 and 41
samples. Sound travels 0.71 cm in one sample at 48 kHz, so that was about 3 cm. These runs
were made before the kernel's `fs_sync_va`, so each at one codec phase. Over power-ups the
phase moved the round trip by up to a sample: 35, 36 or 37 samples at 2-frame blocks over
94 power-ups, with the speaker at one spot. With `fs_sync_va`, at the same spot, it was the
same at every power-up: 36 samples for the first pulse and 37 after, over 36 power-ups on
12 boots.

So the round trip is 2 blocks plus 30 samples: the codecs, the amplifier, the speaker, the
mic, 1.4 samples of air, and how far the playback DMA reads ahead of the capture DMA (the
same at every power-up with the aligned start and `fs_sync_va`). The microphone itself
takes under 30 us (TDK's T5818 datasheet): it only sends its 1-bit PDM stream, and the
filtering is in the QCS6490. An earlier run at 4-frame blocks, with the speaker about 9 cm from the mic,
measured 51 samples: 8 for the engine, and 13 more of air than at 1 cm.

The DMA FIFOs don't add to it. With 16-frame blocks the round trip was 62 samples
(2 x 16 + 30) with the default watermarks (one frame), with a playback watermark of 4 or
8 words (2 or 4 stereo frames) and with a capture watermark of 4 or 8 words, within one
sample. A deeper playback FIFO also removes the FIFO error that the playback DMA reports
at every start.

The tester prints the pulse's peak at the mic and the noise every second. Set
`--threshold` (default 0.1) between the two: at 1 cm the peak was -10.5 dBFS and the noise
about -60 dBFS; with the speakers about 10 cm away the peak was only -25 dBFS, below the
default threshold, and `--threshold 0.02` worked.

## Writing a project

Create a folder under `projects/` with at least a `render.cpp` file that implements the three callback functions declared in `render.h`:

```c
#include "render.h"

int setup(struct audio_ctx *ctx, void *user_data)
{
    // Initialize your state
    // ctx->sample_rate, ctx->period_size, ctx->channels (playback) and
    // ctx->in_channels (capture) are available
    return 0; // return non-zero on failure
}

void render(struct audio_ctx *ctx, void *user_data)
{
    // ctx->audio_in holds the captured samples: ctx->period_size * ctx->in_channels
    // Fill ctx->audio_out with samples in [-1.0, 1.0]
    // Buffer layout: interleaved channels
    // Buffer size: ctx->period_size * ctx->channels
    for (unsigned int n = 0; n < ctx->period_size; n++) {
        float sample = /* your synthesis here */;
        for (unsigned int c = 0; c < ctx->channels; c++)
            ctx->audio_out[n * ctx->channels + c] = sample;
    }
}

void cleanup(struct audio_ctx *ctx, void *user_data)
{
    // Free any resources
}
```

You can add additional `.cpp` and `.h` files in your project folder — they will be compiled and the folder will be in the include path.

### Network control: OSC and UDP

Two libraries, available to every project, connect it to the network: `Osc` sends and
receives Open Sound Control messages (for example from Pure Data or a phone app), and `Udp`
does the same with raw UDP packets.

```cpp
#include "OscReceiver.h"
#include <atomic>

static OscReceiver receiver;
static std::atomic<float> drive{0.5f};

// runs on the receiver's own thread, once per message
static void onMessage(oscpkt::Message *msg, const char *from, void *arg)
{
    float value;
    if (msg->match("/drive").popNumber(value).isOkNoMoreArgs())
        drive = value;
}

// in setup():    if (receiver.setup(7562, onMessage) != 0) return -1;
// in render():   float d = drive;
// in cleanup():  receiver.stop();
```

- `OscReceiver` and `UdpServer` call back from their own thread, which has normal priority
  and stays off the audio thread's CPU. Pass values on to `render()` through atomics.
- `OscSender` and `UdpClient` can send from `render()`: `send()` only puts the message in a
  queue, with no system call (so no in-band switch), and another thread sends it.

`projects/osc_control` is a complete example, with messages in both directions. The headers
in `libraries/Osc` and `libraries/Udp` describe every function.

## Dependencies

- [TinyALSA](https://github.com/tinyalsa/tinyalsa) — PCM and mixer interface
- [Expat](https://github.com/libexpat/libexpat) — XML parsing for backend configuration
- [AudioReach/AGM](https://github.com/Audioreach) — Audio Graph Manager libraries and headers
- POSIX threads (pthread)
- [oscpkt](http://gruntthepeon.free.fr/oscpkt/) — OSC message parsing (bundled in `libraries/Osc`, zlib license)

## License

BSD-3-Clause-Clear. See [LICENSE](LICENSE).

Portions of `agm_mixer.cpp` and `agm_mixer.h` are derived from AudioReach source code, copyright The Linux Foundation and Qualcomm Innovation Center, Inc. See the file headers for details.
