# Firmware notes

Measured behaviour of the Panorama's own firmware -- what it does, what it
ignores, and what had to be worked around. Payload shapes live in
[vendor-protocol.md](vendor-protocol.md); this file is about how the device
behaves once those payloads arrive.

Everything here was measured on a **Panorama 360 ARGB, firmware V1.0.11,
hardware V1.1** (`productId cm01`). Treat the numbers as model-specific.

---

## Smart Mode stops the fan at the second-to-last curve point

The last segment of a fan curve is never evaluated. From the second-to-last
point's temperature upward the firmware commands 0% and the LCD fan **stops**.
Every curve KANALI ships ends `[90,100] [100,100]`, so the vendor's own curves
stop the fan at 90 °C.

Found by koconnorgit (koconnorgit/tryx-panorama#1), who also moved each of the
last two points in turn: the stop follows the second-to-last and ignores the
last. Confirmed on our unit, 2026-12-15, by pushing made-up CPU temperatures
and reading the RPM back, 16 s per step:

| | 0 °C | 85 °C | 89 °C | 95 °C |
|---|---|---|---|---|
| Vendor `low` curve | | 3750 | 4110 | **0** |
| Last two points at 130/140 °C | 510 | 3780 | | 4170 |
| Fixed Mode, 40%, vendor curve | | | | 2220 |

- **Fixed Mode ignores the curve**, so a pinned duty was never at risk.
- The 0 °C column is what any push without a CPU temperature meant in Smart
  Mode: the bottom of the curve, however hot the CPU was. The temperature is
  now in every push, displayed or not.
- With *no* curve stored, koconnorgit measured the stop at 80 °C. Not retested.

## One fraction in the telemetry discards all of it

Most PcInfo fields are parsed as ints, and a fraction in any of them makes the
firmware drop the whole blob: the overlay freezes, and so does the temperature
Smart Mode follows. The device still answers with its status as if nothing had
happened.

koconnorgit found it for the three `load` fields. Measured here with the fan as
the indicator -- settled at 30 °C (1770 RPM), then told 95 °C:

| Pushed with 95 °C | RPM | |
|---|---|---|
| `cpu.load` 2.6 | 1740 | dropped |
| `cpu.power` 45.7, `cpu.voltage` 1.234 | 1770 | dropped |
| whole numbers only | 4170 | accepted |

The middle row varied two fields at once; the captures say which is at fault.
In all 420 telemetry frames across the 20 KANALI 1.2.1 captures, **`cpu.voltage`
and `gpu.voltage` are the only fields that ever carry a fraction**. Everything
else, power included, is a whole number, and that is now the rule here too.

---

## Startup race

The device accepts a serial connection before its UI app is ready -- adbd and
the CDC-ACM link come up around 12s before HomeUI does. Anything pushed into
that window is lost: the media never appears (black panel) and the fan is left
in Smart Mode with a null curve, which the firmware evaluates as **0 RPM** and
re-evaluates as 0 on every telemetry push.

The daemon therefore waits for the UI app before applying anything, polling
`pidof` over adb for up to 45s after each connect. Where adb is unavailable
there is nothing to poll, and it falls back to re-applying once, 20s after
connecting.

If you script around a device restart, wait for the app rather than the
transport -- `adb wait-for-device` returns when adbd is up, which is about 12s
too early:

```bash
until adb shell pidof com.baiyi.homeui.tkcfanhomeui >/dev/null 2>&1; do sleep 2; done
```

### If you script your own boot or shutdown sequence

Playing a clip of your own around boot or shutdown means taking the serial port
from the daemon, since it holds the port exclusively. Two consequences are easy
to miss:

- **Settle the fan yourself.** A cold boot leaves the controller on its
  firmware default, which runs full speed. The daemon normally fixes that on
  connect -- but if you have stopped it to take the port, nothing else will for
  the length of your clip. Send `reed-tpse fan <tier>` at the start.
- **Hold the connection for the whole clip.** The device falls back to its own
  standby animation about 60s after the last handshake, so a one-shot
  `display` will be replaced part-way through.

Hand the port back when you are done, and remember that a system-scope daemon
reads root's config, not yours.

## What persists

Every device-side setting is volatile -- the controller forgets it whenever USB
power drops, which happens at S5 -- so persistence means "stored on the host and
re-applied by the daemon on every connect". Nothing sticks without the daemon
running.

| Setting | Stored in | Re-applied |
|---|---|---|
| media / ratio / screen mode / play mode | `display.json` | yes |
| brightness | `display.json` | yes |
| `sleep-display` | `display.json` | yes |
| `preset` | `display.json` | yes |
| `fan` tier or duty | `display.json` | yes |
| HUD metrics, layout, badges, unit | `display.json` | yes |
| `filter` + `filter_opacity` | `display.json` | yes |
| panel power (`screen on/off`) | `display.json` | yes |
| `port`, `keepalive_interval` | `config.json` | n/a |
| `report_ac_power` / `report_lock` / `report_shutdown` | `config.json` | yes |
| `lock_media`, `lock_brightness` (set by `lock-display`) | `config.json` | yes |

⚠ There is only ONE `brightness`, in `display.json`. This table used to list a
`config.json` → `brightness` as well, and describe it as the default for
`display --brightness` when the flag was omitted. That key was removed: nothing
honoured it -- it seeded a CLI default that was then gated away by whether
`--brightness` was given, so the value reaching the device was always either the
flag or the stored state. A config file with one in it is ignored, and the next
command that writes the file drops it. See the warning in the README's
Configuration section.

`display` without `--brightness` leaves the stored brightness alone. It used to
overwrite it with the config default, so any `brightness N` was quietly undone
the next time the media changed.

⚠ `power_auto` is gone too, split into the three `report_*` keys above. It was
one flag covering three unrelated behaviours, and bundling them caused a real
bug: with `lock_media` configured, the branch that would have sent the unlock
event was skipped along with the lock event, so the panel stayed on the sticky
standby across a daemon restart. An existing `power_auto` is still honoured as
the default for all three, so an old config that switched the behaviour off
keeps it off.

Not persisted, by design: `raw`, and one-shot `power` events -- those describe a
moment, not a state.

The daemon re-reads `config.json` and `display.json` when either changes, so
edits apply without a restart. It also *writes* a third file, `status.json`,
which it never reads back -- see the README's Configuration section.


## How it works

The Tryx Panorama exposes:
1. **USB CDC ACM** (`/dev/ttyACM0`): Serial interface for display commands
2. **ADB**: Android Debug Bridge for file transfer to `/sdcard/pcMedia/`

The device needs a handshake every ~60s or it reverts to firmware-drawn
content; the daemon exists to supply that, at about 1MB RAM and negligible CPU.

The wire format is essentially HTTP-over-serial carrying JSON, at 115200 8N1:

```
0x5A │ escape( LEN_HI LEN_LO
                "<METHOD> <ENDPOINT> <VERSION>\r\n"
                "ContentType=json\r\n"
                "ContentLength=<n>\r\n"
                "AckNumber=<seq>\r\n"
                "\r\n" <json body>
                CRC ) │ 0x5A

LEN    = len(message) + 5   (uint16, big-endian)
CRC    = sum(LEN bytes + message bytes) & 0xFF
escape = 0x5A -> 0x5B 0x01 ,  0x5B -> 0x5B 0x02
```

Opening the port asserts DTR and the device replies with an unprompted info
frame, so the first read after connecting has to be drained or it is mistaken
for the answer to the first command.

Incoming frames are validated: the first complete `0x5A..0x5A` frame is taken
(a single read can return two, and slicing to the end of the buffer parses them
as one), then the declared length and the checksum are both checked and a
failing frame is discarded with a message rather than parsed as if valid. That
is what two daemons sharing the tty used to produce.

```bash
cmake .. -DREED_BUILD_TESTS=ON && make && ./reed-protocol-test
```

runs the hardware-free checks: `reed-protocol-test` covers framing (real
captured frames, plus corrupted-CRC, wrong-length, unterminated and
two-frames-in-one-buffer cases), and `reed-config-test` covers the config/state
round-trip -- every field, optionals staying unset, `false` being
distinguishable from unset, and a load/mutate/save cycle preserving the
settings that share the state file.

### What the firmware can actually act on

The device's dispatcher reaches its UI through exactly one interface,
`IOnPcControlCallBack`. Its methods are the complete set of things an incoming
command can cause:

```
onConnected  onDisConnect  onReConnect   onRefreshUI    refreshShowData
onBlockScreen              screenConfigChange           presetConfigChange
onDoBrightness             onDoPower     onWaterfallModeChange
onFileUpload               nameTitleChange
```

That list looked like a useful predictor: an endpoint with no corresponding
callback should not be able to do anything however well-formed the payload is.
**`rotate` breaks it** -- there is no rotation callback, yet the endpoint
stores a value that turns the panel at the next start. A live check cannot see
a deferred setting, so treat the list as a hint about the live path, not as
evidence that an endpoint is inert.

**`rotate` is "Mirror Mode", and it works.** Captured from KANALI 1.2.1 on
this firmware:

```
POST rotate {"degree":90}   -> 200. Nothing happens yet; the value is
                               stored and applies at the next restart.
```

Only two values are ever used, and they are 180° apart: **270 is this unit's
baseline and 90 is the mirrored state**, which fits the vendor's own wording --
*"a mirror image of PANORAMA screen for users with a left-mounted chassis"*.
The value is also a field inside the `config` blob
(`waterBlockScreen.rotate`), re-asserted on every connect.

**It does not restart the device.** Sending it changes nothing visible; the
panel turns at the cooler's next start. Verified by sending `90`, seeing
`rotate--90` dispatched with no change, then rebooting and finding the panel
180° over. KANALI appears to restart on confirm only because it bundles
`adb.exe` -- no `reboot` frame exists in any capture. `reed-tpse rotate` does
the `adb reboot` for you, or the command would look inert.

⚠ **This corrects an earlier conclusion here that `rotate` was unimplemented on
V1.0.11.** That was measured by watching Android's `mRotation` for a live
transform across `degree` values and after several plausible "latches". The
setting is stored and applied at the next restart, so nothing was ever going to
show up in the window being measured. Deferred settings are the blind spot of
every live measurement in this document.

⚠ Because the baseline is 270, sending a neutral-looking `degree: 0` or `180`
leaves the panel **90° out**, which is indistinguishable at a glance from
waterfall mode.

⚠ `rotate` needs the serial port for itself and cannot hand over to the daemon.
It is an event with nothing to store, so there is nothing for the daemon to
re-apply on its behalf. Stop the daemon, rotate, start it again:

```bash
sudo systemctl stop reed-tpse.service
reed-tpse rotate mirror
# ~20s for the cooler to come back
sudo systemctl start reed-tpse.service
```

Verified end to end: the daemon reconnects and restores the media, brightness
and everything else by itself once it is started again -- nothing needs
re-applying by hand.

`screenFlip` is not a device endpoint at all; the vendor app implements it by
mapping a boolean onto `rotate`'s `degree`, so it is inert here for the same
reason.

Nor does the app rotate media host-side before upload: there is no `sharp`
rotate, no ffmpeg transpose and no EXIF handling anywhere in its main process.

`waterfallMode` and `power` are different -- both have callbacks *and* device
implementations.

**`waterfallMode`** is a 90° re-layout of the **parameter display**, for people
who mount the cooler rotated: *"a more reasonable parameter display for users
who rotate the watercooler by 90 degrees"*. It moves the sysinfo overlay, not
the media. The firmware carries the implementation
(`MainActivity.onWaterfallModeChange`, `doWaterfallMode`,
`changeWaterModelPosition`, `getWaterfallInsets`, `waterfallModePosition`).

**Whether it does anything is unverified.** Across seven payload shapes the
layout was pixel-identical before and after, and `MainActivity`'s own
`--onWaterfallModeChange--` never fired.

That result was once read as a measurement artefact, on the strength of a panel
that came back rotated 90° clockwise after the cooler lost power. That evidence
does not hold: `rotate` is now known to store a value and apply it at the next
start, it was sent during the same testing, and 0 or 180 leaves this panel 90°
off upright. Waterfall mode moves the sysinfo overlay, not the media -- a whole
rotated picture is `rotate`'s signature, not this one's.

So what is known is only what the firmware contains, and the payload key
remains unknown. `{"enable":false}` alone changed nothing; `enable`, `value`,
`mode`, `waterfallMode` and `open` sent together as `false` and `0`, followed
by a reboot, left the panel upright -- but so would a `rotate` correction sent
in the same batch. This handler does not validate its input, so it never names
its field in an exception, and the setting cannot be read back: `screencap`
shows normal orientation, Android's `mRotation` stays `0`, nothing is logged at
boot, and the value lives in the app's own `/data`, which needs root to read.

KANALI 1.2.1 has no UI control for it, so no capture of the vendor sending it
exists either. Settling this needed a build of the app that exposes the toggle.

### What KANALI 2.4.0 says it is

2.4.0 has it, and it is **not a device flag at all**. The host derives two
rotations from two booleans and sends those:

```js
displayConfig = { backlightBrightness, backlightEnable,
                  mirror: false, uiRotation: 0, mediaRotation: 0 }

mirrorMode && waterfallMode  ->  uiRotation = 90,  mediaRotation = 180
mirrorMode                   ->  uiRotation = 0,   mediaRotation = 180
waterfallMode                ->  uiRotation = 90,  mediaRotation = 0
```

So waterfall rotates the **UI layer** 90° and leaves the media alone, while
mirror rotates the media 180°. That is exactly the reading above -- it moves
the sysinfo overlay, not the media -- and it is now the vendor's own code
saying so rather than an inference from firmware symbols.

⚠ **This does not give us a payload.** `displayConfig`/`uiRotation` belong to
the **v2** schema (`rkConfig`, Buildroot firmware), not to V1.0.11's
`waterBlockScreen` family. The concept is settled; how to ask *our* firmware
for it is still unknown, and 2.4.0's v1 command set has no `waterfallMode`
endpoint. See [firmware-v2-dissection.md](firmware-v2-dissection.md) §6.

`adb reboot` restarts the AIO alone -- no PC shutdown needed, and this hardware
records `reboot,shell` in `persist.sys.boot.reason.history` from previous ones.
It is an ordinary Android reboot, not the `adb root` that is known to drop the
USB link.

⚠⚠ **Do not sweep payload variants at this device.** Several settings here are
stored and applied only at the next restart, so a sweep that appears to do
nothing can leave a change armed, to surface whenever the cooler is next
power-cycled -- and with no way to read any of them back, the armed value is
invisible until it takes effect. The rule the vendor's own UI states for Mirror
Mode ("the cooler will restart upon confirming")
applies more widely than to Mirror Mode.

**`power` is a host power-event notification, not a screen switch.** The field
is `event`, and sending anything else throws `---Exception---No value for event`
on the device -- which is how the field was found, after seven payload shapes
built around `enable` had quietly failed. The vocabulary comes from the vendor
app's own strings:

```
ac-power  on-battery  shutdown  lock-screen  unlock-screen
```

KANALI uses it to tell the cooler what the host is doing. Verified on firmware
V1.0.11 (`--onDoPower--<event>` then `--showStandby--` / `hindStandby` in the
device log):

| Event | Effect |
|---|---|
| `lock-screen` | panel leaves the media for standby |
| `shutdown` | same |
| `suspend` | same |
| `unlock-screen` / `resume` | hides standby, restores the media **from the start** |

⚠ **What "standby" looks like depends on `displayInSleep`.** Measured
2026-09-26 with `display_in_sleep: false` and the daemon still connected and
handshaking: `lock-screen` turned the panel **black**, and `unlock-screen`
brought the media back. Not the standby animation -- black.

That refines what the section below says. `displayInSleep: false` was documented
as giving black *after the ~60s disconnect timeout expires*; it also governs
what a `lock-screen` event shows while the host is very much still connected.
So `--showStandby--` in the log means "entered the standby state", and the
`displayInSleep` value decides whether that state renders the animation or
nothing at all.

Method: `busctl call org.freedesktop.login1 /org/freedesktop/login1/session/_3<id> org.freedesktop.login1.Session SetLockedHint b true`
sets logind's hint without locking the screen, so the daemon's lock branch
fires on its next poll with nothing else changing. `b false` reverses it.

⚠ **`shutdown` does not blank the panel.** This table used to claim it did,
"with `sleep-display on`", and that a black screen was what distinguished it
from `lock-screen`. Retested end to end -- `displayInSleep` applied fresh and
confirmed on the wire, then `shutdown` sent -- and the panel ran the standby
clip, exactly like `lock-screen`. All three events log `--showStandby--` and
all three do the same thing.

Two ways to actually get a black panel:

- `waterBlockScreen {"enable":false}` (`reed-tpse screen off`) blanks it
  immediately and unconditionally.
- `displayInSleep` set to **false**, then let the ~60s disconnect timeout
  expire. See below -- the field reads backwards.

### Media is cached by filename, and a miss costs a black frame

Measured on V1.0.11 by driving the panel directly and watching it.

The device keeps decoded media keyed by **filename**. Showing a name it already
holds is instant. Showing one it does not costs a visible black frame while it
loads. Overwriting a file under a name the device already knows changes
nothing on screen -- it keeps serving the cached copy.

| what was done | what the panel did |
|---|---|
| two filenames alternating, `Loop`, device advancing on its own | no visible flicker |
| six filenames, `Loop`, device advancing on its own | black frame at every change |
| one filename, overwritten and re-applied repeatedly | never changed |
| a fresh filename each time, same rate | changed correctly, with a flicker |

Two frames stay resident and swap cleanly; six do not, so every advance is a
cold load. The flicker belongs to the load, not to the command -- a `Loop`
playlist the host never touches flickers just the same once it outgrows what
the device holds.

⚠ Do not push over a file the running playlist is using. The device is left
holding something it cannot decode and the panel goes black until the media is
re-applied.

**The overlay is the exception.** `POST preset` carries styling and metrics with
no media in the frame, and updates without disturbing the clip or flickering --
which is how the vendor's own HUD refreshes. The values it draws are the ones
the host pushes with `STATE all`, so live data on the panel costs nothing. The
limit is the firmware's: three metrics, a fixed label vocabulary, mid-height,
`align` the only placement control.

The practical consequence is that anything richer than that -- more metrics,
graphs, arbitrary placement -- has to change the media, and changing the media
to something new always costs the black frame. Below the vendor protocol there
is no way around it either: `/dev/graphics/fb0` is `root:graphics` and adb's
shell user is not in that group, and while `/dev/dri/card0` is world-writable
SurfaceFlinger holds DRM master with SELinux enforcing.

### `displayInSleep` reads backwards

It is the device's own "display something while the host is asleep", not
"blank the display":

| `displayInSleep` | after the host stops handshaking |
|---|---|
| `true` | the firmware's standby animation |
| `false` | black |

Measured both ways through a full disconnect timeout. It was documented as the
inverse for months, which is why a tool setting it to `true` in order to get a
black panel produced the animation instead. `reed-tpse sleep-display` passes
the value straight through, matching the vendor's own toggle: `on` gives the
animation, `off` gives black.

Either way the switch takes about 60s -- the device waits out its own
disconnect timeout (`--onDisConnect--`) before changing what it shows.

⚠ **Standby is sticky.** Once `shutdown`, `lock-screen` or `suspend` has put
the panel there, only `unlock-screen` or `resume` takes it off. Re-sending
media does not: the device accepts the new path, logs `setLayout1Path`, and
carries on showing standby over it -- so the media looks applied in every log
while the panel says otherwise. That makes
`power {"event":"shutdown"}` plus `sleep-display on` the deterministic way to
darken the panel at host shutdown, rather than waiting out the ~60s keepalive
timeout.

⚠ Measuring this needs the serial port held **open**. Every one-shot CLI
invocation closes the port on exit, and the device treats the following
reconnect as a wake -- `--onReConnect--` then `hindStandby` -- so the panel
comes straight back and the command looks inert. Several rounds of "power does
nothing" were this artefact.

The stats overlays never needed host-side image generation: the device renders
them itself. The screen config object carries a `sysinfoDisplay` array and a
`settings{position,color,align,badges}` block, and the host only pushes values.
