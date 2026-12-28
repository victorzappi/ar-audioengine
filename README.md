# ar-audioengine

A C++ framework for building real-time audio applications on Linux embedded boards powered by Qualcomm chipsets. 

The developer writes a simple audio callback (`render()`), and the engine takes care of the rest — setting up the [AudioReach](https://audioreach.github.io/index.html) pipeline that streams audio from the CPU through the Qualcomm Hexagon DSP to the hardware codec.

## How it works

AudioReach is Qualcomm's signal processing framework for audio on Linux. It manages graphs of processing modules running on the Hexagon DSP and routes audio between the application processor (CPU) and the codec.

ar-audioengine abstracts away the complexity of AudioReach's mixer controls, graph key values, and backend configuration. You write three functions:

- **`setup()`** — called once before audio starts; initialize your state here
- **`render()`** — called once per audio period; fill the audio buffer with samples
- **`cleanup()`** — called when audio stops; free your resources here

The engine handles the full AudioReach signal chain:

```
CPU (your render callback) → AudioReach → Hexagon DSP → Codec → Audio Output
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
```

If not passed, the default configuration XML files will target the [Qualcomm RB3 Gen 2](https://www.qualcomm.com/developer/hardware/rb3-gen-2-development-kit) board with Qualcomm Linux 1.8 (other boards: see [Board settings](#board-settings)).\
All options can be combined in a single configure command.

### Clean

```bash
cmake --build build --target clean
```

### Cross-compilation

Source the Qualcomm SDK environment, then pass the CMake toolchain file:
```bash
source /opt/qcom-wayland/1.6/environment-setup-armv8-2a-qcom-linux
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

### Board settings

Some of the values the engine needs change from board to board, and even between two
Linux images on the same board: the sound card and PCM device numbers, the names of
the hardware mixer paths, the device graph key values, and where the image keeps the
board's mixer paths, backend configuration and card definition XML files. They depend
on the board's audio hardware (codecs, amplifiers, which audio interfaces are wired)
and on how its Linux image sets up the sound card and AudioReach.

The engine's defaults are the values of the Qualcomm RB3 Gen 2 with Qualcomm Linux
(QLI) 1.8. On any other board or image, pass that board's values: the numbers, mixer
paths and graph key values on the command line (see [Options](#options)), and the XML
file locations when you configure the build (see [Build options](#build-options)).

The table lists the boards tested so far, and it will grow as more boards are tested.

| Setting | Option | RB3 Gen 2, QLI 1.8 (defaults) | RUBIK Pi 3, QLI 1.5 |
|---|---|---|---|
| Virtual card | `-c` | `100` | `100` |
| Physical card | `-s` | `0` | `0` |
| Playback virtual device | `-d` | `100` | `100` |
| Playback physical device | `-e` | `2` | `2` |
| Capture virtual device | `-D` | `101` | `101` |
| Capture physical device | `-E` | `3` | `3` |
| Playback mixer path | `-o` | `speaker` | `headphones` |
| Capture mixer path | `-O` | `speaker-mic` | `headset-mic` |
| Playback device graph key value | `-z` | `SPEAKER` | `SPEAKER` |
| Capture device graph key value | `-Z` | `SPEAKER_MIC` | `SPEAKER_MIC` |
| Playback device PP graph key value | `-y` | `DEVICEPP_RX_AUDIO_MBDRC` | `DEVICEPP_RX_AUDIO_MBDRC` |
| Capture device PP graph key value | `-Y` | `DEVICEPP_TX_AUDIO_FLUENCE_SMECNS` | `DEVICEPP_TX_AUDIO_FLUENCE_SMECNS` |
| Mixer paths file | `-DMIXER_PATHS` | `/etc/mixer_paths_QCS6490_RB3Gen2.xml` | `/etc/mixer_paths_qcm6490_idp.xml` |
| Backend configuration file | `-DBACKEND_CONF_FILE` | `/etc/backend_conf.xml` | `/etc/backend_conf.xml` |
| Card definitions file | `-DCARDS_CONF_FILE` | `/etc/card-defs.xml` | `/etc/card-defs.xml` |

#### RUBIK Pi 3 (QLI 1.5)

On the RUBIK Pi 3, audio goes through the 3.5 mm headset jack (ES8316 codec). On its
QLI 1.5 image, PulseAudio runs as a system service, so stop it first, as root:

```bash
systemctl stop pulseaudio.service
```

Then configure the build with the board's mixer paths file, build, and run with the
board's values (when cross-compiling, add the toolchain file to the first command, as in
[Cross-compilation](#cross-compilation)):

```bash
cmake -B build -DMIXER_PATHS=/etc/mixer_paths_qcm6490_idp.xml
cmake --build build
./build/ar_audioengine -c 100 -s 0 -d 100 -e 2 -D 101 -E 3 -o headphones -O headset-mic -z SPEAKER -Z SPEAKER_MIC -y DEVICEPP_RX_AUDIO_MBDRC -Y DEVICEPP_TX_AUDIO_FLUENCE_SMECNS
```

### Options

The engine runs full duplex (playback + capture) by default. Pass `-u` /
`--no-capture` for playback only. Most options come in playback and capture
variants, using a case-symmetric convention: playback is the lowercase letter,
capture is the same letter upper-cased (e.g. `-b`/`-B` for bits). The rate/period
options are set once and copied to both streams (per-stream overrides exist as
long options).

#### Shared

| Option | Description | Default |
|---|---|---|
| `-c`, `--virtual-card` | Virtual card number | `100` |
| `-s`, `--physical-card` | Physical card number | `0` |
| `-p`, `--period-size` | Period size (both streams) | `960` |
| `-q`, `--period-count` | Period count (both streams) | `4` |
| `-r`, `--rate` | Sample rate (both streams) | `48000` |
| `-u`, `--no-capture` | Disable capture (playback only) | full duplex on |
| `-a`, `--echo-reference` | Enable the capture←playback echo reference path (only applied when capture is active) | `off` |
| `-m`, `--cpu-affinity` | Pin the audio thread to this 0-based CPU index | unset (no affinity) |
| `-g`, `--performance-governor` | Force every online CPU's scaling governor to `performance` for the run, restored on exit | `off` |
| `-h`, `--help` | Print help and exit | |
| `--verbose` | Print engine diagnostics (device/graph setup, mixer ctls, CPU pinning...) | `off` |

`--performance-governor` needs write access to
`/sys/devices/system/cpu/cpu*/cpufreq/scaling_governor` (root, or matching
udev/permission setup) to actually take effect. If a CPU's governor isn't
writable (or has no cpufreq driver), it's skipped with a warning — the flag
never fails the run, it just silently has no effect on that CPU.

By default the engine only prints the startup banner and a message on
successful exit; errors and warnings always print regardless. Pass
`--verbose` to also see per-stream diagnostics (frontend/backend resolution,
PCM config, mixer ctl and graph setup, CPU pinning/governor changes).

#### Playback

| Option | Description | Default |
|---|---|---|
| `-d`, `--playback-virtual-device` | Virtual device number | `100` |
| `-e`, `--playback-physical-device` | Physical device number | `2` |
| `-t`, `--playback-frontend-name` | Frontend device name | auto |
| `-k`, `--playback-backend-name` | Backend device name | auto |
| `-n`, `--playback-channels` | Number of channels | `2` |
| `-b`, `--playback-bits` | Bits per sample | `16` |
| `-f`, `--playback-float` | Use floating-point PCM | `off` |
| `-o`, `--playback-path` | Hardware mixer playback path | `speaker` |
| `-w`, `--streamrx` | Stream graph key value | `PCM_LL_PLAYBACK` |
| `-x`, `--streampp-rx` | Stream PP graph key value | `0` |
| `-y`, `--devicepp-rx` | Device PP graph key value | `DEVICEPP_RX_AUDIO_MBDRC` |
| `-z`, `--devicerx` | Device graph key value | `SPEAKER` |
| `-i`, `--instancerx` | Instance graph key value | `INSTANCE_1` |
| `--playback-period-size` / `-count` / `--playback-rate` | Per-stream overrides of the shared values | shared |

#### Capture

| Option | Description | Default |
|---|---|---|
| `-D`, `--capture-virtual-device` | Virtual device number | `101` |
| `-E`, `--capture-physical-device` | Physical device number | `3` |
| `-T`, `--capture-frontend-name` | Frontend device name | auto |
| `-K`, `--capture-backend-name` | Backend device name | auto |
| `-N`, `--capture-channels` | Number of channels | `2` |
| `-B`, `--capture-bits` | Bits per sample | `16` |
| `-F`, `--capture-float` | Use floating-point PCM | `off` |
| `-O`, `--capture-path` | Hardware mixer capture path | `speaker-mic` |
| `-W`, `--streamtx` | Stream graph key value | `PCM_RECORD` |
| `-X`, `--streampp-tx` | Stream PP graph key value | `0` |
| `-Y`, `--devicepp-tx` | Device PP graph key value | `DEVICEPP_TX_AUDIO_FLUENCE_SMECNS` |
| `-Z`, `--devicetx` | Device graph key value | `SPEAKER_MIC` |
| `-I`, `--instancetx` | Instance graph key value | `INSTANCE_1` |
| `--capture-period-size` / `-count` / `--capture-rate` | Per-stream overrides of the shared values | shared |

Graph key values can be passed as strings (e.g., `SPEAKER` for playback,
`PCM_RECORD` for capture) or hex numbers.

### Example

```bash
./build/ar_audioengine -c 100 -d 100 -k CODEC_DMA-LPAIF_WSA-RX-0 -s 0 -e 0
```

## Writing a project

Create a folder under `projects/` with at least a `render.cpp` file that implements the three callback functions declared in `render.h`:

```c
#include "render.h"

int setup(struct audio_ctx *ctx, void *user_data)
{
    // Initialize your state
    // ctx->sample_rate, ctx->channels, ctx->period_size are available
    return 0; // return non-zero on failure
}

void render(struct audio_ctx *ctx, void *user_data)
{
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
  queue, with no system call, and another thread sends it.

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
