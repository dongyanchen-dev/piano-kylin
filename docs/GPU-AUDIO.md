# GPU and audio bring-up notes

Two problems cost most of the time on this board; both are documented here so
the next person does not repeat the search.

## 1. Qt 5.12 crashes inside Mesa 26's GLX

### Symptom

Every Qt widget that touches GLX dies:

```
ukui-search, ukui-panel, peony-qt-desktop, ukui-settings-daemon
  -> SIGSEGV in libGLX_mesa.so.0 +0x4dc8c
```

while standalone GL clients are perfectly happy:

```
glxgears           -> Adreno (TM) 830v1, OpenGL 4.6, Mesa 26.2.6
google-chrome      -> renders fine on the same stack
```

### Root cause

Mesa prints this on every GLX client:

```
Xlib is not thread-safe.  This should never be the case starting with XLib 1.8.
Either upgrade XLib or call XInitThreads() from your app.
```

Mesa 24+ refuses to run its multithreaded GLX paths unless the application has
called `XInitThreads()`. Qt 5.12 speaks to the server through **libxcb** and
never initialises Xlib, so `_XInitTFlag` stays clear and Mesa takes the
defensive path that segfaults.

### Fix

`device/libxinitthreads.c` is a nine-line shim whose constructor calls
`XInitThreads()` before anything else runs:

```sh
gcc -shared -fPIC -o /usr/local/lib/libxinitthreads.so \
    device/libxinitthreads.c -lX11
```

`device/10-piano-gpu` points `LD_PRELOAD` at it for the desktop session and
adds the locally built libglvnd 1.7 / Mesa 26.2.6 / image paths.

**Keep it in `Xsession.d`, never in `/etc/environment`.** A global
`LD_PRELOAD` also lands on Xorg itself, which then fails to start and takes the
whole desktop with it (observed: endless restart loop, ~143 core dumps in 25 s).

### Verified

```
ukui-panel   loads libgallium-26.2.6.so + libGLX_mesa.so.0.0.0, stays up
ukui-search  exit 0 (previously crashed once a second)
Xorg         loads libgallium-26.2.6.so -> glamor compositing on the GPU
```

### Dead ends (do not retry)

| Attempt | Result |
| --- | --- |
| newer libglvnd 1.7 alone | still crashes; not a glvnd bug |
| `QT_XCB_GL_INTEGRATION=xcb_egl` | still crashes |
| `LIBGL_DRI3_DISABLE=1` | still crashes |
| Mesa 25.0.7 | does not know the GPU (`chip_id 0x44050001`, FD830 needs Mesa 26) |
| zink (GL over Vulkan) | Qt dies in the GLX front end; zink only swaps the back end |

## 2. PulseAudio finds no usable sample format

### Symptom

Both the stock PulseAudio 13.99.1 and a freshly built 16.1 refuse to attach the
speaker:

```
E: [pulseaudio] alsa-sink.c: Failed to find any supported sample formats.
```

even though the hardware is fine:

```
aplay -D hw:0,0 --dump-hw-params /dev/zero
  ACCESS:  MMAP_INTERLEAVED RW_INTERLEAVED
  FORMAT:  S16_LE
  CHANNELS: [2 4]
  RATE: 48000
aplay -D hw:0,0 -c 4 -r 48000 -f S16_LE   -> plays
```

### Fix

```
module-alsa-sink device=hw:0,0 tsched=0 mmap=0 \
    channels=4 channel_map=front-left,rear-left,front-right,rear-right
```

`tsched=0 mmap=0` disables timer-based scheduling and the mmap transfer path;
only that combination makes the probe succeed on this codec.

### Speaker mapping

Measured with the existing `99-piano-stereo.conf` route table:

```
slot0 = top-left      slot1 = bottom-left
slot2 = top-right     slot3 = bottom-right
```

so the channel map is `front-left,rear-left,front-right,rear-right`. The
"natural" `FL,FR,RL,RR` order maps the left channel to the two top speakers and
leaves the bottom pair silent — this is the "only two speakers make noise"
symptom.

`device/piano-pa` starts PulseAudio 16.1 with these options and is invoked from
`/etc/X11/Xsession.d/95-piano-pa`.

## 3. Still open

**Bluetooth.** The QCA firmware loads (`QCA setup on UART is completed`) but
`hciconfig hci0 up` fails with `Operation not supported (95)`. `hci_uart` is
built in, so it cannot be reloaded, and `btattach` on the same tty produces
`command 0xfc00 tx timeout` because the kernel already owns the port. This needs
a kernel-side change to the `hci_uart` probe ordering or to the QCA power-on
sequence.
