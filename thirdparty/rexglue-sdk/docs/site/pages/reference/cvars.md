# Settings Reference

This page lists every setting that the SDK registers, and the old setting names that the SDK accepts in their place.

A setting has a full name made of a scope and a name, such as `gpu.vsync`. Set it in the config file, in the environment or on the command line as `--gpu.vsync=false`, or from code. See [Settings](../app/settings.md) for how settings are declared and which source wins. The `title.*` settings use [title](../reference/glossary.md#title), the Xbox 360 term for a game.

## Columns

| Column | Meaning |
|---|---|
| Default | A path default can contain another setting in braces, such as `{app.root}`, which takes the current value of that setting. |
| Restriction | See [Restriction](#restriction). |
| Meaning | Includes the range or the allowed values. Values outside them are rejected. |

### Restriction

A setting with an empty Restriction can change at any time, and the new value applies when the code that uses it next reads it.

| Restriction | Meaning |
|---|---|
| requires restart | Writable at any time. The new value takes effect at the next start. |
| init only | Set in the config file, the environment, the command line or `App::OnConfigure`. Fixed once the systems have started, right before `App::OnInit`. |
| locked in game | Writable while no game runs. Fixed from the launch of the game until it unloads. |

See [When a Setting Can Change](../app/settings.md#when-a-setting-can-change) for the exact points.

### Availability

- A setting exists while its [settings class](../app/settings.md#declaring-settings) exists. Each table gives its settings class.
- A value can be given for a setting before its settings class is registered, for example for a driver setting. The SDK keeps the value and applies it when the class registers.
- A name that no class has declared by the end of startup logs a warning when it came from the config file or the command line.
- The SDK reads an environment variable only for a registered setting.

See [Unknown Names](../app/settings.md#unknown-names).

## Settings

### app

Every program has these settings. `App` declares `app.name`, `app.root`, `app.log_root` and `app.single_instance`, and `PathSettings` declares the other three. See [Folders and Storage](../filesystem/folders-and-storage.md) for how the defaults resolve.

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `app.name` | `string` | `""` | init only | Base name of the default config file and the log file. Passed to the `App` constructor and never written to the config file. |
| `app.root` | `path` | `""` | init only | Base folder that the other default paths start from. Empty means the executable folder. |
| `app.config_file` | `path` | `"{app.root}/{app.name}.toml"` | init only | Config file loaded at startup. |
| `app.log_root` | `path` | `"{app.root}/logs"` | init only | Log folder. |
| `app.user_root` | `path` | `"{app.root}/user"` | init only | Saves and per player data. |
| `app.cache_root` | `path` | `"{app.user_root}/cache"` | init only | Shader and pipeline caches. |
| `app.single_instance` | `string` | `""` | init only | A lock name. A second copy with the same name fails to start. Empty turns the check off. |

### clock

Every program has this setting. Declared by `ClockSettings` in `rexbase`.

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `clock.no_scaling` | `bool` | `false` |  | The guest clock follows host time and ignores the guest time scale. |

### log

Every program has these settings. Declared by [`Logger`](../app/logging.md). Each log category adds one more setting, such as [`log.categories.gpu`](#logcategories).

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `log.level` | `string` | `"info"` |  | Level for categories without their own. `trace`, `dev`, `debug`, `info`, `warn`, `error`, `critical` or `off`. |
| `log.flush_level` | `string` | `"warn"` | init only | Lowest level that flushes every sink immediately. Same values as `log.level`. |
| `log.flush_interval` | `i32` | `1` | init only | Seconds between flushes. 0 to 60. |
| `log.console` | `bool` | `true` | init only | Log to the terminal. |
| `log.debugger` | `bool` | `true` | init only | Log to an attached debugger, on Windows only. |
| `log.file` | `bool` | `true` | init only | Log to a file under `app.log_root`. |
| `log.file_name` | `string` | `""` | init only | Name of the log file. Empty uses the program name. See [Logging](../app/logging.md#settings). |
| `log.folder_budget` | `i64` | `0` | init only | Bytes of old log files to keep. 0 keeps all. 0 to 9007199254740992. |
| `log.pattern` | `string` | `"%^%Y-%m-%d %H:%M:%S.%e %Q %-10n %j %v%$"` | init only | Layout of each line, an spdlog pattern. `%Q` is the level letter and `%j` the thread. |
| `log.color` | `bool` | `false` | init only | Color the terminal output. |

### perf

Every program has these settings. Declared by `PerfSettings` in `rexbase`.

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `perf.profiler` | `bool` | `false` | init only | Start Tracy at startup. Needs a build with Tracy. |
| `perf.alloc_stack_depth` | `i32` | `0` |  | Stack frames Tracy captures per allocation. 0 to 32. |

### apu

Every program has these settings. Declared by [`AudioSettings`](../devices/audio.md).

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `apu.driver` | `string` | `"sdl3"` | init only | Audio driver, `sdl3` or `none`. The driver loads only for an app that requires audio. `none` plays no sound and fails in an app that requires audio, such as a `TitleApp`. |
| `apu.mute` | `bool` | `false` |  | Mute. |
| `apu.mute_unfocused` | `bool` | `false` |  | Mute while the window has no focus. |
| `apu.gain` | `f64` | `1.0` |  | Output gain. 0.0 to 4.0. |
| `apu.center` | `f64` | `1.0` |  | Center level on a surround device. 0.0 to 2.0. |
| `apu.surround` | `f64` | `1.0` |  | Surround level on a surround device. 0.0 to 2.0. |
| `apu.lfe` | `f64` | `1.0` |  | LFE level on a surround device. 0.0 to 2.0. |
| `apu.force_stereo` | `bool` | `false` | init only | Open the device with 2 channels and fold the mix to stereo, even when the device offers more. |
| `apu.peak_limit` | `f64` | `0.0` |  | Silences a stream whose peak stays above it. 0 is off. 0.0 to 8.0. |
| `apu.max_queued_frames` | `u32` | `8` | locked in game | Frames one stream may queue. 4 to 64. |
| `apu.output_device` | `string` | `""` | init only | Output device by the name the system lists (`Speakers (Realtek(R) Audio)`). Empty or `default` plays on the system's default output and follows it when it changes. A name not found plays on the default one. |
| `apu.channels` | `string` | `"auto"` | init only | `auto` plays a title's 5.1 on a device of more than two channels and folds it to stereo on the others. `stereo` always folds to stereo, as `apu.force_stereo`. `mono` folds, then plays the same sound on both sides. |
| `apu.volume` | `i32` | `100` |  | The player's volume in percent, a factor of `apu.gain`; above 100 the loudest moments can clip. 0 to 200. |
| `apu.wasapi_exclusive` | `bool` | `false` | init only | Windows: plays through WASAPI in exclusive mode on the output device, `apu.wasapi_exclusive_buffer_ms` ahead, past the system's audio engine. Much less delay on most devices; other programs cannot play on the device meanwhile. 48 kHz stereo. Falls back to the shared output when the device refuses. |
| `apu.wasapi_exclusive_buffer_ms` | `u32` | `10` | init only | With `apu.wasapi_exclusive`: milliseconds of sound kept in the device's buffer. Less is less delay; too little and a device that takes its sound in larger blocks plays gaps. 2 to 50. |
| `apu.wasapi_exclusive_queue` | `u32` | `0` | init only | With `apu.wasapi_exclusive`: the title's frames (5.3 ms each) a stream queues, in place of `apu.max_queued_frames`. 0 keeps that value. 2 is about 10 ms less delay than 4. 0 to 64. |
| `apu.callback_min_interval_us` | `u32` | `0` |  | Least time in microseconds from the start of a title's render callback to the start of its next call. 0 calls it as soon as a frame is free. The console calls it every 5333 us, while a host device frees frames in bursts. 0 to 5000. |
| `apu.keep_time` | `bool` | `false` |  | Keeps the sound in real time when a title's audio comes late: each frame of silence the device played for want of the title's is made up by dropping one of the title's next frames, a short skip instead of the sound staying behind. Off, the silence delays the rest of the sound. |
| `apu.keep_time_device_gaps` | `bool` | `true` |  | With `apu.keep_time`: a gap in the device's own output is made up too. The frames given to the device are compared with the time that passed, and when they stay 4 ms or more behind from one 1.5 s window to the next, as many of the title's next frames are dropped. |
| `apu.thread_priority` | `bool` | `false` | init only | Windows: the audio worker, which runs a title's sound callback, and the XMA decoder run in the multimedia class "Pro Audio", as the sound device's own thread, so a busy PC holds them up less. Off, normal priority. |
| `apu.usb_microphone_1` | `string` | `""` |  | Recording device that answers for the title's USB microphone 1: a device name as the system lists it, `default` for the system's default recording device, or empty for none. |
| `apu.usb_microphone_2` | `string` | `""` |  | Recording device that answers for the title's USB microphone 2, as `apu.usb_microphone_1`. |
| `apu.usb_microphone_1_channel` | `i32` | `0` |  | Channel of microphone 1's recording device that the title hears. 0 mixes all of them, 1 is the first (an interface's input 1), 2 the second. 0 to 8. |
| `apu.usb_microphone_2_channel` | `i32` | `0` |  | Channel of microphone 2's recording device that the title hears, as `apu.usb_microphone_1_channel`. 0 to 8. |
| `apu.usb_microphone_1_gain` | `f64` | `0.0` |  | Gain of microphone 1's recording in dB. Negative is quieter. -40.0 to 20.0. |
| `apu.usb_microphone_2_gain` | `f64` | `0.0` |  | Gain of microphone 2's recording in dB. Negative is quieter. -40.0 to 20.0. |
| `apu.usb_microphone_raw` | `bool` | `true` |  | Records the microphones without the system's voice processing (automatic gain, noise suppression, echo cancellation) where the driver offers a raw stream, as a title's pitch detector expects. |

### hid

Every program has these settings. Declared by [`InputSettings`](../devices/input.md).

- A keybind is a comma separated list of key chords such as `Shift+Up`, used while `hid.mnk_mode` is on.
- The settings overlay captures a keybind value from the keyboard.

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `hid.drivers` | `string` | `"sdl3"` | init only | The input drivers to start, as names separated by commas, such as `sdl3,xinput`. Every listed driver runs. When two drivers see the same pad, the driver listed first wins. |
| `hid.shared_pads` | `bool` | `false` | init only | Every input device goes to user 0. |
| `hid.vibration` | `bool` | `true` |  | Allow vibration. |
| `hid.guide_button` | `bool` | `false` |  | Pass the guide button to the game. |
| `hid.background_input` | `bool` | `false` |  | Gamepads deliver input while the window does not have focus. Off, every gamepad reads neutral without focus and its presses are discarded. The keyboard and mouse gamepad reads neutral without focus at either value. |
| `hid.left_stick_deadzone` | `f64` | `0.0` |  | Stick movement inside this fraction of full travel is ignored. 0.0 to 0.99. |
| `hid.right_stick_deadzone` | `f64` | `0.0` |  | Stick movement inside this fraction of full travel is ignored. 0.0 to 0.99. |
| `hid.mnk_mode` | `bool` | `false` |  | Keyboard and mouse act as a gamepad. |
| `hid.mnk_mouse` | `bool` | `false` |  | The mouse moves the right stick. |
| `hid.mnk_sensitivity` | `f64` | `1.0` |  | Mouse to stick scale. 0.01 to 100.0. |
| `hid.mnk_passthrough` | `bool` | `false` |  | Keys reach the game as keystrokes. |
| `hid.keybind_a` | `string` | `"Semicolon,Space"` |  | A button. |
| `hid.keybind_b` | `string` | `"Quote,Backspace"` |  | B button. |
| `hid.keybind_x` | `string` | `"L"` |  | X button. |
| `hid.keybind_y` | `string` | `"P"` |  | Y button. |
| `hid.keybind_left_trigger` | `string` | `"Q,I"` |  | Left trigger. |
| `hid.keybind_right_trigger` | `string` | `"E,O"` |  | Right trigger. |
| `hid.keybind_left_shoulder` | `string` | `"1"` |  | Left shoulder. |
| `hid.keybind_right_shoulder` | `string` | `"3"` |  | Right shoulder. |
| `hid.keybind_lstick_up` | `string` | `"W"` |  | Left stick up. |
| `hid.keybind_lstick_down` | `string` | `"S"` |  | Left stick down. |
| `hid.keybind_lstick_left` | `string` | `"A"` |  | Left stick left. |
| `hid.keybind_lstick_right` | `string` | `"D"` |  | Left stick right. |
| `hid.keybind_lstick_press` | `string` | `"F"` |  | Left stick press. |
| `hid.keybind_rstick_up` | `string` | `"Up"` |  | Right stick up. |
| `hid.keybind_rstick_down` | `string` | `"Down"` |  | Right stick down. |
| `hid.keybind_rstick_left` | `string` | `"Left"` |  | Right stick left. |
| `hid.keybind_rstick_right` | `string` | `"Right"` |  | Right stick right. |
| `hid.keybind_rstick_press` | `string` | `"K"` |  | Right stick press. |
| `hid.keybind_dpad_up` | `string` | `"Shift+Up"` |  | D pad up. |
| `hid.keybind_dpad_down` | `string` | `"Shift+Down"` |  | D pad down. |
| `hid.keybind_dpad_left` | `string` | `"Shift+Left"` |  | D pad left. |
| `hid.keybind_dpad_right` | `string` | `"Shift+Right"` |  | D pad right. |
| `hid.keybind_back` | `string` | `"Z,Tab"` |  | Back button. |
| `hid.keybind_start` | `string` | `"X,Return"` |  | Start button. |
| `hid.keybind_guide` | `string` | `""` |  | Guide button. |
| `hid.gamepad_subtype` | `i32` | `0` |  | Device subtype reported for a plain gamepad and the keyboard's pad: 0 gamepad, 6 guitar, 7 alternate guitar, 8 drum kit, 11 bass guitar. A device of another kind, such as a real guitar, keeps its own. 0 to 19. |
| `hid.guitar_subtype` | `i32` | `0` |  | Device subtype reported for a guitar. 0 keeps the driver's (SDL reports every guitar as 6). 7 is the alternate guitar that Guitar Hero III's engine requires. A gamepad changed by `hid.gamepad_subtype` is not changed again. 0 to 19. |
| `hid.gamepad_device_subtypes` | `string` | `""` |  | Device subtype for particular pads, in place of `hid.gamepad_subtype`: `pad=subtype` entries separated by commas, a pad named by its serial number or else its GUID as the log's GamepadAdded lines give them, or `keyboard` for the keyboard's pad. `subtype:flags` adds capability flags (`8:1` is a drum kit that Guitar Hero's engine plays as a four-lane kit). A launcher writes it. |
| `hid.mnk_tap_target` | `string` | `""` |  | A control that the keyboard's pad also presses, briefly, when one of `hid.mnk_tap_sources` is pressed, such as a music game's strum on each fret (`dpad_down`). One of `a`, `b`, `x`, `y`, `lb`, `rb`, `back`, `start`, `ls`, `rs`, `dpad_up`, `dpad_down`, `dpad_left`, `dpad_right`. Empty for none. |
| `hid.mnk_tap_sources` | `string` | `""` |  | The controls whose press presses `hid.mnk_tap_target`, separated by commas (`a,b,y,x,lb`). |
| `hid.mnk_tap_window_ms` | `i32` | `20` |  | Presses of the tap sources within this many milliseconds of the first are one press of the target (a chord, one strum), which comes when the window ends. 0 to 1000. |
| `hid.mnk_tap_hold_ms` | `i32` | `30` |  | How long a tap's target stays pressed, in milliseconds. It then stays released at least 20 ms, so that a title reading the pad once a frame sees each press. 1 to 1000. |
| `hid.gamepad_tap_target` | `string` | `""` |  | As `hid.mnk_tap_target`, for a gamepad that the title is told is a guitar (`hid.gamepad_subtype`, `hid.gamepad_device_subtypes`), pressed when one of `hid.gamepad_tap_sources` is pressed. Timed by `hid.mnk_tap_window_ms` and `hid.mnk_tap_hold_ms`. Empty for none. |
| `hid.gamepad_tap_sources` | `string` | `""` |  | The controls whose press presses `hid.gamepad_tap_target`, separated by commas (`a,b,y,x,lb`). |
| `hid.gamepad_whammy_rest` | `bool` | `false` |  | For a gamepad or the keyboard's pad that the title is told is a guitar: the right stick's X axis is a whammy bar, at rest (-32768) while the stick is centred and fully pressed at either side. Off, the stick's own value, which a guitar title reads as the bar held half way. |
| `hid.gamepad_guitar_layout` | `string` | `"guitar"` |  | How a gamepad that the title is told is a guitar plays. `guitar` is an Xbox 360 guitar's controls (frets A, B, Y, X and LB, strum on the D-pad, the whammy bar on the right stick's X). `gh3` is Guitar Hero III's controller layout, played by the title's own controller code where its hooks choose it (`PlaysGh3Layout`): frets on LT, LB, RB, RT and A, a fret pressed plays, Star Power on the D-pad, the whammy bar on either stick. Real guitars, drum kits, the keyboard's pad and a gamepad with a calibrated whammy bar keep theirs. |
| `hid.gamepad_device_guitar_layout` | `string` | `""` |  | `hid.gamepad_guitar_layout` for particular gamepads: `pad=gh3` or `pad=guitar` entries separated by commas, a pad named as in `hid.gamepad_device_subtypes`. A launcher writes it. |
| `hid.keyboard_guitar_layout` | `string` | `""` |  | `hid.gamepad_guitar_layout` for the keyboard's pad. `gh3` plays in a song with the frets on the keys of A, B, Y, X and LB, the open note on RB's, Star Power on Back's, the whammy bar on the right stick's, and the tap off. Empty or `guitar` is an Xbox 360 guitar's controls. A launcher writes it. |

### hid.sdl

These settings exist while the SDL3 input driver is selected. Declared by `SDL3InputDriver` in `rexhid-sdl3`.

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `hid.sdl.mappings_file` | `path` | `"{app.root}/gamecontrollerdb.txt"` | init only | SDL gamepad mappings file. |
| `hid.sdl.gamepad_gameinput` | `bool` | `true` | init only | Xbox One guitars and drum kits (GIP devices such as the PDP Riffmaster) read through GameInput's raw reports, on Windows with the Microsoft GameInput redistributable 3 or newer, and only while one is connected as the controllers start. A guitar's tilt is its report's byte. |
| `hid.sdl.gamepad_ignore` | `string` | `""` | | Controllers this program leaves alone, separated by commas: a serial number, an SDL GUID, or `xinputN` for the controller in XInput slot N. Two instances of a game on one PC can each take their own controllers. |
| `hid.sdl.gamepad_remap` | `string` | `""` |  | Controller buttons moved to other Xbox 360 controls: sections `type:control=input,...` joined by `;`. `type` is SDL's gamepad type (`xbox360`, `xboxone`, `ps3`, `ps4`, `ps5`, `switchpro`, `joyconpair`, `standard`, ...) or `*`; `control` is one of `a b x y lb rb lt rt ls rs start back guide dpup dpdown dpleft dpright`; `input` is the controller's `south east west north lb rb lt rt ls rs start back guide dpup dpdown dpleft dpright misc1-6 paddle1-4 touchpad`, alternatives joined by `|`, or `none`. Empty is the standard layout. Example: `ps5:a=east,b=south`. |
| `hid.sdl.gamepad_device_remap` | `string` | `""` |  | As `hid.sdl.gamepad_remap` for particular controllers, applied after it: sections `controller:control=input,...` joined by `;`, a controller named by its serial number or else its GUID as the log's GamepadAdded lines give them. A launcher writes it. |
| `hid.sdl.gamepad_whammy_calibration` | `string` | `""` |  | Whammy bars that a launcher calibrated: `controller=axis:rest:full` entries separated by commas, a controller named as in `hid.sdl.gamepad_device_remap`, `axis` one of `lx ly rx ry lt rt`, `rest` and `full` the axis's values with the bar at rest and pressed all the way. The right stick's X is then that axis, from -32768 at rest to 32767. |
| `hid.sdl.gamepad_tilt_calibration` | `string` | `""` |  | Tilts that a launcher calibrated: `controller=source:rest:full` entries separated by commas, a controller named as in `hid.sdl.gamepad_device_remap`, `source` one of `lx ly rx ry lt rt`, `ax ay az` (the accelerometer, in thousandths of m/s2) or `gip` (an Xbox One guitar's tilt through GameInput, 0-255). The right stick's Y, a guitar's tilt, is then that source, from 0 at rest to 32767 a fifth short of full. |
| `hid.sdl.gamepad_song_binds` | `string` | `""` |  | A gamepad's buttons in a song played on Guitar Hero III's layout, apart from the menus': sections `controller:action=input|input,...` joined by `;`, a controller named as in `hid.sdl.gamepad_device_remap`, `action` one of `green red yellow blue orange open star whammy`, `input` as in `hid.sdl.gamepad_remap` or `dpad`, `lstick`, `rstick`. An action left out keeps the layout's own. |
| `hid.sdl.guitar_whammy_rest` | `bool` | `false` |  | A guitar's whammy bar (the right stick's X) is at rest, -32768, until the guitar reports a position: an Xbox 360 guitar reads 0, half pressed, until the bar first moves. For a title that plays guitars. |
| `hid.sdl.guitar_ps3_protocol` | `bool` | `false` |  | A PS3 Guitar Hero guitar (USB 12BA:0100) plays as an Xbox 360 guitar: yellow and blue, swapped on that protocol, put right, and its whammy bar at rest at the middle of its axis. A launcher's calibration of the bar still wins. For a title that plays guitars. |

### gpu

Every program has these settings. Declared by [`GraphicsSettings`](../devices/graphics.md).

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `gpu.driver` | `string` | `"any"` | init only | `d3d12`, `vulkan`, `null`, `none` or `any`. `any` is `d3d12` on Windows and `vulkan` elsewhere. `null` runs the graphics commands of the game and shows no picture. `none` fails in an app that requires graphics, such as a `TitleApp`. |
| `gpu.vsync` | `bool` | `true` |  | Wait for vblank when presenting. Vulkan then presents with mailbox, else immediate, and uses FIFO only when both are disallowed. D3D12 waits for vblank. |
| `gpu.frame_limit` | `f64` | `0.0` |  | Most presents per second. 0 is no limit. 0.0 to 1000.0. |
| `gpu.vblank_rate` | `f64` | `0.0` |  | Guest vblank rate in Hz. 0 is the refresh rate of the video mode of the game. It does not change the refresh rate the game reads, so a game that presents on vblank is capped to this rate. Ignored when `gpu.vsync` is off. Values from 1.0 to 1000.0 apply. 0.0 to 1000.0. |
| `gpu.resolution_scale_x` | `i32` | `1` | requires restart | Horizontal draw resolution scale. 1 to 8. |
| `gpu.resolution_scale_y` | `i32` | `1` | requires restart | Vertical draw resolution scale. 1 to 8. |
| `gpu.anisotropic_override` | `i32` | `3` |  | -1 keeps the choice of the game, 0 is off, 1 to 5 select 1x to 16x. |
| `gpu.adapter` | `string` | `""` | init only | The GPU to draw with by its PCI vendor and device IDs, such as `10DE:2782` (the same in Direct3D 12 and Vulkan), before `gpu.d3d12.adapter` and `gpu.vulkan.device`. Not found, those choose, with a warning. Empty leaves the choice to them. |
| `gpu.vblank_follows_display` | `bool` | `false` |  | With vsync, the guest's vertical blank follows the display's (on Windows, the monitor the window is on) while its rate is within 2 % of the display's refresh rate or a whole fraction of it, so the title's frames stay in step with the display. The timer otherwise, and for a variable refresh rate display. |
| `gpu.vblank_timer_spin_us` | `i32` | `0` |  | With vsync and the vertical blank on its timer: how long before each tick the timer's thread stops sleeping and spins, in microseconds, at most a quarter of a tick. 0 uses the SDK's sleep. 0 to 2000. |

### gpu.xenos

These settings exist while a Xenos driver is initialized, with any host API. Declared by `XenosSettings`, a base class of `XenosGraphicsDriverBase`. Most of them are compatibility and debugging switches of the GPU emulation. Leave them at the default unless a game shows a rendering fault.

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `gpu.xenos.present_letterbox` | `bool` | `true` |  | Keep the aspect ratio of the game with bars. |
| `gpu.xenos.present_aspect` | `string` | `""` |  | The aspect ratio to present at as `W:H`, such as `16:9`, in place of the aspect ratio of the video mode. Each term is 1 to 4095, and the ratio is 16:1 to 1:16. With `gpu.xenos.present_letterbox` the bars keep this ratio; without it the image fills the window, and the ratio only changes how much `gpu.xenos.present_allow_overscan_cutoff` cuts off. Empty or invalid keeps the ratio of the video mode. A title that renders wider than 16:9 but shows 16:9 content, such as movies, can set it at run time while that content is on screen. Never written to the config file. |
| `gpu.xenos.present_safe_area_x` | `i32` | `90` |  | The horizontal safe area as a percent of the screen. 50 to 100. |
| `gpu.xenos.present_safe_area_y` | `i32` | `90` |  | The vertical safe area as a percent of the screen. 50 to 100. |
| `gpu.xenos.present_dither` | `bool` | `false` |  | Dither when presenting to an 8 bit swap chain. |
| `gpu.xenos.present_allow_overscan_cutoff` | `bool` | `false` |  | Allow the presented image to cut off the overscan area. |
| `gpu.xenos.readback_resolve` | `string` | `"none"` |  | Copies the result of each render to texture resolve back to guest memory, for games that read it. `none` is off. `fast` and `some` read the result one frame late without waiting for the GPU, and `some` copies less often. `full` waits for the GPU and copies every resolve, which is slow. A value set here, even `none`, overrides `gpu.d3d12.readback_resolve` and `gpu.vulkan.readback_resolve`. |
| `gpu.xenos.readback_memexport` | `bool` | `true` |  | Copies data that shaders write with memory export back to guest memory, which keeps guest memory coherent and costs GPU and CPU synchronization. `gpu.d3d12.readback_memexport` and `gpu.vulkan.readback_memexport` override it once any source sets them. |
| `gpu.xenos.query_occlusion_fake_sample_count` | `i32` | `1000` |  | The sample count that the game receives for an occlusion query that the host does not run, such as while `gpu.xenos.occlusion_query_enable` is off. 1 to 100000. |
| `gpu.xenos.allow_invalid_fetch_constants` | `bool` | `false` |  | Use a texture fetch constant of the invalid type. When off, the fetch is skipped with a warning. |
| `gpu.xenos.dump_shaders` | `string` | `""` |  | Shader dump folder. Empty dumps nothing. |
| `gpu.xenos.swap_post_effect` | `string` | `"none"` | requires restart | Antialiasing filter applied to the final image. `none`, `fxaa` or `fxaa_extreme`. |
| `gpu.xenos.store_shaders` | `bool` | `true` |  | Cache compiled shaders on disk. |
| `gpu.xenos.mrt_edram_used_range_clamp_to_min` | `bool` | `true` |  | Clamp the used EDRAM range of multiple render targets to the minimum. |
| `gpu.xenos.execute_unclipped_draw_vs_on_cpu_for_psi_render_backend` | `bool` | `true` |  | Run the vertex shader of an unclipped draw on the CPU when render targets use pixel shader interlock, which is the `rov` path on Direct3D 12 and the `fsi` path on Vulkan. |
| `gpu.xenos.texture_cache_memory_limit_render_to_texture` | `i32` | `24` | requires restart | The texture cache memory limit for render to texture, in MB. 1 to 256. |
| `gpu.xenos.texture_cache_memory_limit_soft` | `i32` | `384` | requires restart | The soft texture cache memory limit in MB. 64 to 4096. |
| `gpu.xenos.texture_cache_memory_limit_hard` | `i32` | `768` | requires restart | The hard texture cache memory limit in MB. 128 to 8192. |
| `gpu.xenos.texture_cache_memory_limit_soft_lifetime` | `i32` | `30` |  | How many seconds a texture may exceed the soft limit before it is removed. 1 to 3600. |
| `gpu.xenos.pre_mask_resolve_l2_block` | `bool` | `true` |  | Mask scaled resolve L2 blocks to the write range before iterating. |
| `gpu.xenos.force_convert_line_loops_to_strips` | `bool` | `false` |  | Convert line loops to line strips. |
| `gpu.xenos.force_convert_quad_lists_to_triangle_lists` | `bool` | `false` |  | Convert quad lists to triangle lists. |
| `gpu.xenos.force_convert_triangle_fans_to_lists` | `bool` | `false` |  | Convert triangle fans to triangle lists. |
| `gpu.xenos.primitive_processor_cache_min_indices` | `i32` | `0` |  | The smallest index count for which the primitive processor caches a result. 0 to 1000000. |
| `gpu.xenos.half_pixel_offset` | `bool` | `true` |  | Apply the half pixel offset. |
| `gpu.xenos.resolve_resolution_scale_fill_half_pixel_offset` | `bool` | `true` |  | Fill the half pixel offset during a resolve with resolution scaling. |
| `gpu.xenos.execute_unclipped_draw_vs_on_cpu` | `bool` | `true` |  | Run the vertex shader of an unclipped draw on the CPU. |
| `gpu.xenos.execute_unclipped_draw_vs_on_cpu_with_scissor` | `bool` | `false` |  | Run the vertex shader of an unclipped draw on the CPU, with the scissor applied. |
| `gpu.xenos.clear_memory_page_state` | `bool` | `true` |  | Refresh page valid state from GPU written memory each frame. Off can break coherency. |
| `gpu.xenos.occlusion_query_enable` | `bool` | `true` |  | Handle occlusion queries on the host. |
| `gpu.xenos.readback_resolve_half_pixel_offset` | `bool` | `false` |  | With draw resolution scaling active, sample from the center of each scaled block when a resolve readback scales down. |
| `gpu.xenos.readback_memexport_fast` | `bool` | `true` |  | Use the fast double buffered memexport readback when possible. It falls back to the full synchronous readback. |
| `gpu.xenos.async_shader_compilation` | `bool` | `true` |  | Compile shaders and pipelines on background threads. Brief artifacts can appear until compilation finishes. |
| `gpu.xenos.native_2x_msaa` | `bool` | `true` |  | Use native 2x MSAA. |
| `gpu.xenos.depth_float24_round` | `bool` | `false` |  | Round float24 depth values. |
| `gpu.xenos.depth_float24_convert_in_pixel_shader` | `bool` | `false` |  | Convert float24 depth in the pixel shader. |
| `gpu.xenos.depth_transfer_not_equal_test` | `bool` | `true` |  | Use the not equal test for depth transfer. |
| `gpu.xenos.gamma_render_target_as_unorm16` | `bool` | `true` |  | Use R16G16B16A16_UNORM for gamma render targets. |
| `gpu.xenos.snorm16_render_target_full_range` | `bool` | `true` |  | Use the full range for SNORM16 render targets. |
| `gpu.xenos.direct_host_resolve` | `bool` | `true` |  | Resolve from host render targets to shared memory when possible. |
| `gpu.xenos.texture_3d_to_2d` | `bool` | `true` |  | Sample 3D textures as 2D textures. |
| `gpu.xenos.depth_clamp` | `bool` | `false` |  | Never clip primitives against the near and far planes; clamp depth to the viewport range instead, as Xenos appears to do (Ghost Recon Advanced Warfighter draws its sky dome beyond its far plane). |
| `gpu.xenos.render_target_skip_transfers_on_overwrite` | `bool` | `true` |  | Skips copying the previous contents of an EDRAM range into a render target when the draw replaces every sample of it, such as a clear drawn with a full-screen triangle or rectangle. |
| `gpu.xenos.render_target_draw_clears` | `bool` | `false` |  | Performs a draw that writes constant values to every sample of a rectangle of its render targets (a clear drawn with a full-screen triangle, rectangle or quad) as a clear of the host render targets that hold that EDRAM, so nothing is copied into an alias render target and back. |

### gpu.vulkan

These settings exist while the Vulkan driver is initialized. Declared by `VulkanSettings`, a member of `VulkanXenosGraphicsDriver`. The two `require_` settings default to `false` on macOS and `true` elsewhere. Most of these settings are compatibility and debugging switches. Leave them at the default unless a game shows a rendering fault.

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `gpu.vulkan.device` | `i32` | `-1` | init only | Physical device index. -1 is automatic. -1 to 15. |
| `gpu.vulkan.readback_resolve` | `bool` | `false` |  | True copies render to texture results back to guest memory as `fast` does for `gpu.xenos.readback_resolve`. Used only while `gpu.xenos.readback_resolve` is `none` and no source set it. |
| `gpu.vulkan.readback_memexport` | `bool` | `false` |  | Copies data that shaders write with memory export back to guest memory. Overrides `gpu.xenos.readback_memexport` once any source sets it. |
| `gpu.vulkan.async_skip_incomplete_frames` | `bool` | `true` |  | With async shader compilation, skip frames that used placeholder pipelines. |
| `gpu.vulkan.submit_on_primary_buffer_end` | `bool` | `true` |  | Submit the command buffer when a PM4 primary buffer ends. |
| `gpu.vulkan.dynamic_rendering` | `bool` | `true` |  | Use VK_KHR_dynamic_rendering when supported. |
| `gpu.vulkan.pipeline_creation_threads` | `i32` | `-1` | requires restart | Pipeline creation threads. -1 is automatic. -1 to 32. |
| `gpu.vulkan.tessellation_wireframe` | `bool` | `false` |  | Render tessellation as wireframe. |
| `gpu.vulkan.force_expand_point_sprites_in_vs` | `bool` | `false` | init only | Expand point sprites in the vertex shader even when geometry shaders are available. |
| `gpu.vulkan.force_expand_rectangle_lists_in_vs` | `bool` | `false` | init only | Expand rectangle lists in the vertex shader even when geometry shaders are available. |
| `gpu.vulkan.force_convert_quad_lists_to_triangle_lists` | `bool` | `false` | init only | Convert quad lists to triangle lists in primitive processing even when geometry shaders are available. |
| `gpu.vulkan.render_target_path` | `string` | `""` | init only | How render targets are emulated, not a folder. `fsi` uses fragment shader interlock, and `fbo` or empty uses framebuffer objects. Any other value is refused. |
| `gpu.vulkan.sparse_shared_memory` | `bool` | `true` | requires restart | Use sparse shared memory. |
| `gpu.vulkan.cube_map_edge_filtering_off` | `bool` | `false` |  | Sample cube maps without filtering across the edges of faces. |
| `gpu.vulkan.require_geometry_shader` | `bool` | `true` | init only | Require geometryShader support. Turn it off to allow the fallback primitive emulation paths. |
| `gpu.vulkan.require_fill_mode_non_solid` | `bool` | `true` | init only | Require fillModeNonSolid support. Turn it off to fall back to solid fill for line and point polygon modes. |
| `gpu.vulkan.log_debug_messages` | `bool` | `true` |  | Log Vulkan debug messages. |
| `gpu.vulkan.render_pass_clear` | `bool` | `true` |  | Clear the render pass during presentation. |
| `gpu.vulkan.allow_present_mode_immediate` | `bool` | `true` |  | Allow the immediate present mode, which does not wait for vsync and may tear. With `gpu.vsync` it is used when mailbox is unavailable; disable it and mailbox to present with FIFO. |
| `gpu.vulkan.allow_present_mode_mailbox` | `bool` | `true` |  | Allow the mailbox present mode, which gives triple buffering. |
| `gpu.vulkan.allow_present_mode_fifo_relaxed` | `bool` | `true` |  | Allow the FIFO relaxed present mode. |
| `gpu.vulkan.validation` | `bool` | `false` | init only | Enable the Vulkan validation layers. |
| `gpu.vulkan.prefer_geometry_shader` | `bool` | `true` | init only | When selecting a device automatically, prefer devices that support geometryShader. |
| `gpu.vulkan.prefer_fragment_stores_and_atomics` | `bool` | `true` | init only | When selecting a device automatically, prefer devices that support fragmentStoresAndAtomics. |
| `gpu.vulkan.prefer_vertex_pipeline_stores_and_atomics` | `bool` | `true` | init only | When selecting a device automatically, prefer devices that support vertexPipelineStoresAndAtomics. |
| `gpu.vulkan.prefer_fill_mode_non_solid` | `bool` | `true` | init only | When selecting a device automatically, prefer devices that support fillModeNonSolid. |

### gpu.d3d12

These settings exist while the Direct3D 12 driver is initialized, on Windows only. Declared by `D3D12Settings`, a member of `D3D12XenosGraphicsDriver`. Most of these settings are compatibility and debugging switches. Leave them at the default unless a game shows a rendering fault.

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `gpu.d3d12.adapter` | `i32` | `-1` | init only | Adapter index. -1 is the first hardware adapter, -2 is WARP. -2 to 15. |
| `gpu.d3d12.debug_markers` | `bool` | `false` |  | Debug markers for PIX and RenderDoc. Turns on when RenderDoc is detected. |
| `gpu.d3d12.bindless` | `bool` | `true` | requires restart | Use bindless resources where available. |
| `gpu.d3d12.readback_memexport` | `bool` | `false` |  | Copies data that shaders write with memory export back to guest memory. Overrides `gpu.xenos.readback_memexport` once any source sets it. |
| `gpu.d3d12.readback_resolve` | `bool` | `false` |  | True copies render to texture results back to guest memory as `fast` does for `gpu.xenos.readback_resolve`. Used only while `gpu.xenos.readback_resolve` is `none` and no source set it. |
| `gpu.d3d12.submit_on_primary_buffer_end` | `bool` | `true` |  | Submit the command list when a PM4 primary buffer ends. |
| `gpu.d3d12.dxbc_disasm` | `bool` | `false` |  | Dump the DXBC disassembly of shaders. |
| `gpu.d3d12.dxbc_disasm_dxilconv` | `bool` | `false` |  | Dump the disassembly of the DXIL conversion. |
| `gpu.d3d12.pipeline_creation_threads` | `i32` | `-1` | requires restart | Pipeline creation threads. -1 is automatic. -1 to 32. |
| `gpu.d3d12.tessellation_wireframe` | `bool` | `false` |  | Render tessellation as wireframe. |
| `gpu.d3d12.native_stencil_value_output` | `bool` | `true` |  | Use native stencil value output. |
| `gpu.d3d12.use_fuzzy_alpha_epsilon` | `bool` | `false` |  | Compare alpha test values approximately, which prevents flickering on NVIDIA graphics cards. |
| `gpu.d3d12.dxbc_switch` | `bool` | `true` |  | Use switch statements in DXBC. |
| `gpu.d3d12.dxbc_source_map` | `bool` | `false` |  | Generate source maps for DXBC. |
| `gpu.d3d12.draw_resolution_scaled_texture_offsets` | `bool` | `true` |  | Scale texture offsets with the draw resolution. |
| `gpu.d3d12.native_stencil_value_output_intel` | `bool` | `false` |  | Use native stencil value output on Intel graphics. |
| `gpu.d3d12.render_target_path` | `string` | `""` | init only | How render targets are emulated, not a folder. `rtv` uses render target views and `rov` uses rasterizer ordered views. Empty uses rasterizer ordered views on an Intel adapter that supports them, and render target views on any other adapter. Any other value is refused. |
| `gpu.d3d12.tiled_shared_memory` | `bool` | `true` | requires restart | Use tiled shared memory. |
| `gpu.d3d12.allow_tearing` | `bool` | `true` |  | Allow variable refresh rate and tearing. |
| `gpu.d3d12.debug` | `bool` | `false` | init only | Enable the Direct3D 12 and DXGI debug layer. |
| `gpu.d3d12.break_on_error` | `bool` | `false` |  | Break into the debugger on a Direct3D 12 validation error. |
| `gpu.d3d12.break_on_warning` | `bool` | `false` |  | Break into the debugger on a Direct3D 12 validation warning. |
| `gpu.d3d12.queue_priority` | `i32` | `1` |  | Graphics queue priority. 0 normal, 1 high, 2 realtime. |

### runtime

These settings exist while the `rexkernel` module is connected. Declared by `RuntimeSettings`, which `rexkernel` adds to the registry in `Connect`.

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `runtime.heap_size_mb` | `u32` | `256` | locked in game | Size in MiB of the first segment of the heap that the [shims](../runtime/shims.md) allocate from. 4 to 2048. |
| `runtime.title_memory_mb` | `u32` | `480` | locked in game | Title memory cap in MiB. 0 removes the cap. 0 to 512. |
| `runtime.writable_code_segments` | `bool` | `false` | locked in game | Load code and read only data as writable memory. |
| `runtime.protect_zero` | `bool` | `true` | locked in game | Any access to the first 64 KiB of guest memory faults, which catches null pointers. |
| `runtime.protect_on_release` | `bool` | `false` | locked in game | Released memory faults on access. |
| `runtime.scribble_heap` | `bool` | `false` | locked in game | Fill new heap memory with a pattern. |
| `runtime.ignore_thread_priorities` | `bool` | `true` |  | Ignore the priorities that guest threads set. |
| `runtime.ignore_thread_affinities` | `bool` | `true` |  | Ignore the affinities that guest threads set. |
| `runtime.ffmpeg_verbose` | `bool` | `false` |  | Log FFmpeg messages during XMA decoding. |
| `runtime.terminate_timeout_ms` | `u32` | `2000` |  | How long `Unload` waits for guest threads, in ms. 0 to 60000. |
| `runtime.invalidate_physical_on_alloc` | `bool` | `true` | locked in game | Drops the GPU's copies of newly allocated physical memory, so a GPU write processed after the memory was released does not survive into its next use. |

### kernel

These settings exist while the `rexkernel` module is connected. Declared by `KernelSettings`, which `rexkernel` adds to the registry in `Connect`.

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `kernel.headless` | `bool` | `false` |  | System dialogs return immediately without showing. |
| `kernel.user_language` | `u32` | `1` | locked in game | Language that the game reads, as an XLanguage ID. 0 follows the host language. |
| `kernel.user_country` | `u32` | `103` | locked in game | Country code that the game reads from the console configuration. |
| `kernel.license_mask` | `u32` | `0` | locked in game | The license bits that `XamContentGetLicenseMask` returns to the game, combined with OR. |
| `kernel.command_line` | `string` | `""` | locked in game | Command line arguments that the game sees after `default.xex`. |
| `kernel.debug_text_encoding` | `string` | `"utf8"` |  | Encoding of the narrow [debug text of the title](../runtime/kernel.md#debug-text-of-the-title), `utf8` or `shift_jis`. |
| `kernel.online_play` | `bool` | `false` | locked in game | Online play between friends, experimental. The profile is signed in to Xbox Live with an online XUID of its own, kept in its folder in `online_xuid.txt`, or in the user data folder without a profile. It has the multiplayer privileges but voice chat and buying content, and the console reports a network cable. The offline XUID, and so the saves, stay the same. |
| `kernel.online_xuid` | `string` | `""` | locked in game | Online play: the online XUID to use instead of the profile's, as 16 hexadecimal digits beginning `0009`, for two instances of a game on one PC with copies of one profile. Empty uses the profile's. |
| `kernel.online_port` | `u32` | `3074` | locked in game | Online play: the UDP port that the game takes for its friends, one port for every player. A second instance on one PC needs another. 0 takes a free one. 0 to 65535. |
| `kernel.online_host` | `string` | `""` | locked in game | Online play: the friend whose game to join, as `address:port`, a direct connection. Empty makes this game the host that its friends join. |
| `kernel.online_steam` | `bool` | `false` | locked in game | Online play through Steam, with Steam running and signed in: the Steam friends running this game join its friends list, invites go through Steam, and frames go over Valve's relays, so no port is opened. Steam runs in the helper `rexsteam.exe` next to the game, as app 480 (Spacewar), which Steam shows to the friends. Without Steam or its `steam_api64.dll`, a warning and online play as before. |
| `kernel.online_upnp` | `bool` | `true` | locked in game | Online play, hosting: the router is asked by UPnP to forward the UDP port of `kernel.online_port` to this PC while the game runs, so friends over the internet can join, and the forwarding is removed when the game ends. Nothing is asked when the router's own internet address is private, behind the internet provider's carrier-grade NAT or a second router, which the log says. Off leaves the port to be forwarded by hand, or not at all. |
| `kernel.net_loopback_without_online` | `bool` | `true` | locked in game | Without online play, with the profile not signed in to Xbox Live, a socket that the game binds to every network (`0.0.0.0`) is bound to this PC's loopback (`127.0.0.1`) instead, and the log says so. The game's own network code still works on the PC, where the game's address is the loopback, nothing outside the PC can reach the socket, and Windows' firewall does not ask for access. Virtual sockets of online play are not touched. |
| `kernel.signin_guests` | `bool` | `false` |  | Users 1-3 with a controller are signed in as guests of the profile (user 0), as on the console: named after it (`Name (1)`), with default settings that are not saved and no saves of their own. |
| `kernel.signin_ui_cancel` | `bool` | `false` |  | `XamShowSigninUI` acts as the system's sign-in UI closed without signing anyone in (`XN_SYS_UI` on, then off), as when the player cancels it on the console, instead of reporting a sign-in change of user 0. |
| `kernel.profile_root` | `path` | `""` | locked in game | The signed-in profile's folder: its saves, its settings in each title and its achievement unlocks. Empty uses the user data folder. |
| `kernel.profile_name` | `string` | `""` | locked in game | The signed-in profile's name in UTF-8. The title gets it in ASCII, accents folded, at most 15 characters. Empty is `User`. |

### title

These settings exist while the `rexkernel` module is connected. Declared by `TitlePaths`, which `rexkernel` adds to the registry in `Connect`. The [command line options](#command-line-options) `--game_data_root`, `--update_data_root` and `--metadata_root` set the three folders too.

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `title.game_root` | `path` | `""` | locked in game | Game files as a folder, an STFS or SVOD package or a GDFX disc image, mounted as `game:`. A folder is read only unless `title.game_writable` is set. |
| `title.game_vfs_overlay` | `path` | `""` | locked in game | Host folder, package or disc image laid over `game:` as a VFS overlay. Its files win over the game source. Empty means none. |
| `title.game_vfs_write_overlay` | `path` | `""` | locked in game | Host folder that keeps the writes to a package or disc image `game:`. Empty sends them to a scratch folder that is emptied at exit. |
| `title.game_writable` | `bool` | `false` | locked in game | Let a folder `game:` take writes in place instead of being read only. |
| `title.game_overlays` | `string` | `""` | locked in game | Folders, packages or disc images whose files shadow the game files at the same path, separated by `\|`, under the other VFS overlays. A later one wins. A missing one is skipped. |
| `title.update_root` | `path` | `""` | locked in game | Title update files as a folder, a package or a disc image. Empty means none. |
| `title.metadata_root` | `path` | `""` | locked in game | Achievement icons and other metadata. Empty searches near `title.game_root`. |
| `title.entry` | `string` | `"default.xex"` | locked in game | Executable under `game:` that `TitleRuntime::Load` loads. Empty loads none. |
| `title.imports` | `string` | `""` | locked in game | Files under `game:` the executable may import from, separated by `\|`. |

### ui

Every program has these settings. Declared by [`UISettings`](../devices/ui.md).

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `ui.driver` | `string` | `"sdl3"` | init only | UI driver, `sdl3` or `none`. The driver loads only for an app that requires a UI. `none` runs headless and fails in an app that requires a UI, such as a `TitleApp`. |
| `ui.title` | `string` | `""` |  | Empty uses the program name and the build label. |
| `ui.window_width` | `i32` | `0` |  | 0 uses the video mode width. 0 to 16384. |
| `ui.window_height` | `i32` | `0` |  | 0 uses the video mode height. 0 to 16384. |
| `ui.fullscreen` | `bool` | `true` |  | Fullscreen. |
| `ui.fullscreen_exclusive` | `bool` | `false` |  | Exclusive instead of borderless fullscreen. |
| `ui.monitor` | `i32` | `0` |  | Display index. 0 to 16. |
| `ui.min_width` | `i32` | `0` |  | Smallest window width. 0 to 16384. |
| `ui.min_height` | `i32` | `0` |  | Smallest window height. 0 to 16384. |
| `ui.aspect_ratio` | `string` | `"stretch"` |  | Shape that the window keeps when resized. `stretch` keeps no fixed shape, and the other values are the ratios `4:3`, `5:4`, `3:2`, `16:10`, `16:9`, `21:9` or `32:9`. |
| `ui.resolution` | `string` | `""` |  | One value for both the window size and the video mode, which is the display mode that the console reports to the game. A preset such as `720p`, `1080p` or `4k`, or `WxH` such as `1920x1080`. Empty uses the `ui.window_*` and `ui.video_mode_*` settings. |
| `ui.video_mode_width` | `i32` | `1280` | requires restart | Width of the video mode that the console reports to the game. 640 to 4095. |
| `ui.video_mode_height` | `i32` | `720` | requires restart | Height of the video mode that the console reports to the game. 480 to 4095. |
| `ui.video_mode_refresh_rate` | `f64` | `60.0` | requires restart | Refresh rate of the video mode that the console reports to the game. 24.0 to 240.0. |
| `ui.cursor_timeout` | `f64` | `0.0` |  | Seconds before an idle cursor hides. 0 never. 0.0 to 3600.0. |
| `ui.quit_prompt` | `bool` | `true` |  | Asks before quitting where the title offers it: B on a screen such as its title screen opens a confirmation (A quits, B cancels). |
| `ui.debug_hotkeys` | `bool` | `true` |  | The developer keys: the debug overlay (F3), the settings overlay (F4) and the console (`` ` ``). Off, they do nothing; the achievements' key (F7) stays. |
| `ui.virtual_keyboard` | `bool` | `true` |  | The text a title asks for (`XamShowKeyboardUI`, such as a name) is typed on an on-screen keyboard with the controller, the keyboard or the mouse. Off, a text box for the keyboard only. |
| `ui.game_menu` | `bool` | `true` |  | The title's own menu, where it has one (`IUISystem::SetGameMenu`): holding BACK (or the button the title chooses) for 2 seconds opens a panel at the window's right edge, and a shorter press reaches the title when it is let go. Off, BACK reaches the title as it is pressed. |

### ui.sdl

This setting exists while the SDL3 UI driver is selected. Declared by `SDL3UIDriver` in `rexui-sdl3`.

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `ui.sdl.video_driver` | `string` | `""` | init only | Empty uses the SDL default. `dummy` runs with no display. |

### log.categories

Each log category adds a string setting named after it, such as `log.categories.gpu` for the `gpu` category, that sets the level of that category. Declared by `Logger`. See [Log Categories](../appendix/log-categories-and-macros.md#built-in-categories) for the categories of the SDK.

- The default is empty, which uses `log.level`.
- Allowed values are `trace`, `dev`, `debug`, `info`, `warn`, `error`, `critical` and `off`.
- The categories depend on the loaded modules.

### ui.bind

Each overlay with a default key gets a hotkey setting, which the UI registers while the window is open.

- Each value is a key chord such as `Ctrl+K`.
- An empty value unbinds the key.

These are the four standard overlays.

| Name | Type | Default | Restriction | Meaning |
|---|---|---|---|---|
| `ui.bind.debug` | `string` | `"F3"` |  | Toggles the debug overlay. |
| `ui.bind.console` | `string` | `"Backtick"` |  | Toggles the console overlay. |
| `ui.bind.settings` | `string` | `"F4"` |  | Toggles the settings overlay. |
| `ui.bind.achievements` | `string` | `"F7"` |  | Toggles the achievements overlay. |

### console

Console commands run from the console overlay. They have dotted names like settings, but hold no value. `help` and `clear` are built into the overlay and are not registered commands. Declared by `ConsoleCommandTable`, which the UI adds to the registry while the window is open.

| Name | Meaning |
|---|---|
| `console.echo` | Writes its arguments to the log. |
| `console.find` | Writes the setting and command names that contain a substring to the log. |

## Old Names

- Each old name sets its new setting from the config file, the command line and `SettingsRegistry::SetText`. The environment is read only under the new names.
- Each use of an old name logs a warning.

| Old name | Setting |
|---|---|
| `xenos.readback_resolve` | `gpu.xenos.readback_resolve` |
| `xenos.readback_memexport` | `gpu.xenos.readback_memexport` |
| `xenos.query_occlusion_fake_sample_count` | `gpu.xenos.query_occlusion_fake_sample_count` |
| `xenos.allow_invalid_fetch_constants` | `gpu.xenos.allow_invalid_fetch_constants` |
| `xenos.dump_shaders` | `gpu.xenos.dump_shaders` |
| `xenos.swap_post_effect` | `gpu.xenos.swap_post_effect` |
| `xenos.store_shaders` | `gpu.xenos.store_shaders` |
| `xenos.mrt_edram_used_range_clamp_to_min` | `gpu.xenos.mrt_edram_used_range_clamp_to_min` |
| `xenos.execute_unclipped_draw_vs_on_cpu_for_psi_render_backend` | `gpu.xenos.execute_unclipped_draw_vs_on_cpu_for_psi_render_backend` |
| `xenos.texture_cache_memory_limit_render_to_texture` | `gpu.xenos.texture_cache_memory_limit_render_to_texture` |
| `xenos.texture_cache_memory_limit_soft` | `gpu.xenos.texture_cache_memory_limit_soft` |
| `xenos.texture_cache_memory_limit_hard` | `gpu.xenos.texture_cache_memory_limit_hard` |
| `xenos.texture_cache_memory_limit_soft_lifetime` | `gpu.xenos.texture_cache_memory_limit_soft_lifetime` |
| `xenos.pre_mask_resolve_l2_block` | `gpu.xenos.pre_mask_resolve_l2_block` |
| `xenos.force_convert_line_loops_to_strips` | `gpu.xenos.force_convert_line_loops_to_strips` |
| `xenos.force_convert_quad_lists_to_triangle_lists` | `gpu.xenos.force_convert_quad_lists_to_triangle_lists` |
| `xenos.force_convert_triangle_fans_to_lists` | `gpu.xenos.force_convert_triangle_fans_to_lists` |
| `xenos.primitive_processor_cache_min_indices` | `gpu.xenos.primitive_processor_cache_min_indices` |
| `xenos.half_pixel_offset` | `gpu.xenos.half_pixel_offset` |
| `xenos.resolve_resolution_scale_fill_half_pixel_offset` | `gpu.xenos.resolve_resolution_scale_fill_half_pixel_offset` |
| `xenos.execute_unclipped_draw_vs_on_cpu` | `gpu.xenos.execute_unclipped_draw_vs_on_cpu` |
| `xenos.execute_unclipped_draw_vs_on_cpu_with_scissor` | `gpu.xenos.execute_unclipped_draw_vs_on_cpu_with_scissor` |
| `kXenosCvars.readback_resolve` | `gpu.xenos.readback_resolve` |
| `gpu.present_letterbox` | `gpu.xenos.present_letterbox` |
| `gpu.present_safe_area_x` | `gpu.xenos.present_safe_area_x` |
| `gpu.present_safe_area_y` | `gpu.xenos.present_safe_area_y` |
| `gpu.present_dither` | `gpu.xenos.present_dither` |
| `gpu.present_allow_overscan_cutoff` | `gpu.xenos.present_allow_overscan_cutoff` |
| `xenos.clear_memory_page_state` | `gpu.xenos.clear_memory_page_state` |
| `xenos.occlusion_query_enable` | `gpu.xenos.occlusion_query_enable` |
| `xenos.readback_resolve_half_pixel_offset` | `gpu.xenos.readback_resolve_half_pixel_offset` |
| `xenos.readback_memexport_fast` | `gpu.xenos.readback_memexport_fast` |
| `xenos.async_shader_compilation` | `gpu.xenos.async_shader_compilation` |
| `xenos.native_2x_msaa` | `gpu.xenos.native_2x_msaa` |
| `xenos.depth_float24_round` | `gpu.xenos.depth_float24_round` |
| `xenos.depth_float24_convert_in_pixel_shader` | `gpu.xenos.depth_float24_convert_in_pixel_shader` |
| `xenos.depth_transfer_not_equal_test` | `gpu.xenos.depth_transfer_not_equal_test` |
| `xenos.gamma_render_target_as_unorm16` | `gpu.xenos.gamma_render_target_as_unorm16` |
| `xenos.snorm16_render_target_full_range` | `gpu.xenos.snorm16_render_target_full_range` |
| `xenos.direct_host_resolve` | `gpu.xenos.direct_host_resolve` |
| `xenos.texture_3d_to_2d` | `gpu.xenos.texture_3d_to_2d` |
| `d3d12.allow_tearing` | `gpu.d3d12.allow_tearing` |
| `d3d12.debug` | `gpu.d3d12.debug` |
| `d3d12.break_on_error` | `gpu.d3d12.break_on_error` |
| `d3d12.break_on_warning` | `gpu.d3d12.break_on_warning` |
| `d3d12.queue_priority` | `gpu.d3d12.queue_priority` |
| `gpu.debug_markers` | `gpu.d3d12.debug_markers` |
| `gpu.d3d12_adapter` | `gpu.d3d12.adapter` |
| `gpu.vulkan_device` | `gpu.vulkan.device` |
| `bind.debug` | `ui.bind.debug` |
| `bind.console` | `ui.bind.console` |
| `bind.settings` | `ui.bind.settings` |
| `bind.achievements` | `ui.bind.achievements` |
| `xenos.d3d12_bindless` | `gpu.d3d12.bindless` |
| `xenos.d3d12_readback_memexport` | `gpu.d3d12.readback_memexport` |
| `xenos.d3d12_readback_resolve` | `gpu.d3d12.readback_resolve` |
| `xenos.d3d12_submit_on_primary_buffer_end` | `gpu.d3d12.submit_on_primary_buffer_end` |
| `xenos.d3d12_dxbc_disasm` | `gpu.d3d12.dxbc_disasm` |
| `xenos.d3d12_dxbc_disasm_dxilconv` | `gpu.d3d12.dxbc_disasm_dxilconv` |
| `xenos.d3d12_pipeline_creation_threads` | `gpu.d3d12.pipeline_creation_threads` |
| `xenos.d3d12_tessellation_wireframe` | `gpu.d3d12.tessellation_wireframe` |
| `xenos.d3d12_native_stencil_value_output_intel` | `gpu.d3d12.native_stencil_value_output_intel` |
| `xenos.d3d12_render_target_path` | `gpu.d3d12.render_target_path` |
| `xenos.d3d12_tiled_shared_memory` | `gpu.d3d12.tiled_shared_memory` |
| `xenos.native_stencil_value_output` | `gpu.d3d12.native_stencil_value_output` |
| `xenos.use_fuzzy_alpha_epsilon` | `gpu.d3d12.use_fuzzy_alpha_epsilon` |
| `xenos.dxbc_switch` | `gpu.d3d12.dxbc_switch` |
| `xenos.dxbc_source_map` | `gpu.d3d12.dxbc_source_map` |
| `xenos.draw_resolution_scaled_texture_offsets` | `gpu.d3d12.draw_resolution_scaled_texture_offsets` |
| `vulkan.require_geometry_shader` | `gpu.vulkan.require_geometry_shader` |
| `vulkan.require_fill_mode_non_solid` | `gpu.vulkan.require_fill_mode_non_solid` |
| `vulkan.log_debug_messages` | `gpu.vulkan.log_debug_messages` |
| `vulkan.render_pass_clear` | `gpu.vulkan.render_pass_clear` |
| `vulkan.allow_present_mode_immediate` | `gpu.vulkan.allow_present_mode_immediate` |
| `vulkan.allow_present_mode_mailbox` | `gpu.vulkan.allow_present_mode_mailbox` |
| `vulkan.allow_present_mode_fifo_relaxed` | `gpu.vulkan.allow_present_mode_fifo_relaxed` |
| `vulkan.validation` | `gpu.vulkan.validation` |
| `vulkan.prefer_geometry_shader` | `gpu.vulkan.prefer_geometry_shader` |
| `vulkan.prefer_fragment_stores_and_atomics` | `gpu.vulkan.prefer_fragment_stores_and_atomics` |
| `vulkan.prefer_vertex_pipeline_stores_and_atomics` | `gpu.vulkan.prefer_vertex_pipeline_stores_and_atomics` |
| `vulkan.prefer_fill_mode_non_solid` | `gpu.vulkan.prefer_fill_mode_non_solid` |
| `xenos.vulkan_readback_resolve` | `gpu.vulkan.readback_resolve` |
| `xenos.vulkan_readback_memexport` | `gpu.vulkan.readback_memexport` |
| `xenos.vulkan_async_skip_incomplete_frames` | `gpu.vulkan.async_skip_incomplete_frames` |
| `xenos.vulkan_submit_on_primary_buffer_end` | `gpu.vulkan.submit_on_primary_buffer_end` |
| `xenos.vulkan_dynamic_rendering` | `gpu.vulkan.dynamic_rendering` |
| `xenos.vulkan_pipeline_creation_threads` | `gpu.vulkan.pipeline_creation_threads` |
| `xenos.vulkan_tessellation_wireframe` | `gpu.vulkan.tessellation_wireframe` |
| `xenos.vulkan_force_expand_point_sprites_in_vs` | `gpu.vulkan.force_expand_point_sprites_in_vs` |
| `xenos.vulkan_force_expand_rectangle_lists_in_vs` | `gpu.vulkan.force_expand_rectangle_lists_in_vs` |
| `xenos.vulkan_force_convert_quad_lists_to_triangle_lists` | `gpu.vulkan.force_convert_quad_lists_to_triangle_lists` |
| `xenos.vulkan_render_target_path` | `gpu.vulkan.render_target_path` |
| `xenos.vulkan_sparse_shared_memory` | `gpu.vulkan.sparse_shared_memory` |
| `xenos.vulkan_cube_map_edge_filtering_off` | `gpu.vulkan.cube_map_edge_filtering_off` |
| `hid.mappings_file` | `hid.sdl.mappings_file` |
| `hid.sdl.background_events` | `hid.background_input` |
| `input_background` | `hid.background_input` |
| `ui.video_driver` | `ui.sdl.video_driver` |
| `paths.game_data_root` | `title.game_root` |
| `game_data_overlays` | `title.game_overlays` |
| `paths.user_data_root` | `app.user_root` |
| `paths.update_data_root` | `title.update_root` |
| `paths.cache_root` | `app.cache_root` |
| `paths.metadata_root` | `title.metadata_root` |
| `paths.config_file` | `app.config_file` |
| `runtime.terminate_timeout` | `runtime.terminate_timeout_ms` |
| `runtime.kernel.headless` | `kernel.headless` |
| `runtime.kernel.user_language` | `kernel.user_language` |
| `runtime.kernel.user_country` | `kernel.user_country` |
| `runtime.kernel.license_mask` | `kernel.license_mask` |
| `runtime.kernel.command_line` | `kernel.command_line` |
| `profiler` | `perf.profiler` |
| `single_instance` | `app.single_instance` |
| `audio_maxqframes` | `apu.max_queued_frames` |
| `audio_mute` | `apu.mute` |
| `ffmpeg_verbose` | `runtime.ffmpeg_verbose` |
| `clock_no_scaling` | `clock.no_scaling` |
| `log_level` | `log.level` |
| `log_file` | `log.file_name` |
| `log_flush_interval` | `log.flush_interval` |
| `guide_button` | `hid.guide_button` |
| `vibration` | `hid.vibration` |
| `left_stick_deadzone_percentage` | `hid.left_stick_deadzone` |
| `right_stick_deadzone_percentage` | `hid.right_stick_deadzone` |
| `mnk_mode` | `hid.mnk_mode` |
| `mnk_mouse` | `hid.mnk_mouse` |
| `mnk_sensitivity` | `hid.mnk_sensitivity` |
| `mnk_passthrough` | `hid.mnk_passthrough` |
| `keybind_a` | `hid.keybind_a` |
| `keybind_b` | `hid.keybind_b` |
| `keybind_x` | `hid.keybind_x` |
| `keybind_y` | `hid.keybind_y` |
| `keybind_left_trigger` | `hid.keybind_left_trigger` |
| `keybind_right_trigger` | `hid.keybind_right_trigger` |
| `keybind_left_shoulder` | `hid.keybind_left_shoulder` |
| `keybind_right_shoulder` | `hid.keybind_right_shoulder` |
| `keybind_lstick_up` | `hid.keybind_lstick_up` |
| `keybind_lstick_down` | `hid.keybind_lstick_down` |
| `keybind_lstick_left` | `hid.keybind_lstick_left` |
| `keybind_lstick_right` | `hid.keybind_lstick_right` |
| `keybind_lstick_press` | `hid.keybind_lstick_press` |
| `keybind_rstick_up` | `hid.keybind_rstick_up` |
| `keybind_rstick_down` | `hid.keybind_rstick_down` |
| `keybind_rstick_left` | `hid.keybind_rstick_left` |
| `keybind_rstick_right` | `hid.keybind_rstick_right` |
| `keybind_rstick_press` | `hid.keybind_rstick_press` |
| `keybind_dpad_up` | `hid.keybind_dpad_up` |
| `keybind_dpad_down` | `hid.keybind_dpad_down` |
| `keybind_dpad_left` | `hid.keybind_dpad_left` |
| `keybind_dpad_right` | `hid.keybind_dpad_right` |
| `keybind_back` | `hid.keybind_back` |
| `keybind_start` | `hid.keybind_start` |
| `keybind_guide` | `hid.keybind_guide` |
| `writable_code_segments` | `runtime.writable_code_segments` |
| `protect_zero` | `runtime.protect_zero` |
| `protect_on_release` | `runtime.protect_on_release` |
| `scribble_heap` | `runtime.scribble_heap` |
| `ignore_thread_priorities` | `runtime.ignore_thread_priorities` |
| `ignore_thread_affinities` | `runtime.ignore_thread_affinities` |
| `window_width` | `ui.window_width` |
| `window_height` | `ui.window_height` |
| `fullscreen` | `ui.fullscreen` |
| `fullscreen_exclusive` | `ui.fullscreen_exclusive` |
| `monitor` | `ui.monitor` |
| `video_mode_width` | `ui.video_mode_width` |
| `video_mode_height` | `ui.video_mode_height` |
| `resolution` | `ui.resolution` |
| `video_mode_refresh_rate` | `ui.video_mode_refresh_rate` |
| `online_play` | `kernel.online_play` |
| `online_xuid` | `kernel.online_xuid` |
| `online_port` | `kernel.online_port` |
| `online_host` | `kernel.online_host` |
| `online_steam` | `kernel.online_steam` |
| `online_upnp` | `kernel.online_upnp` |
| `net_loopback_without_online` | `kernel.net_loopback_without_online` |
| `audio_output_device` | `apu.output_device` |
| `audio_channels` | `apu.channels` |
| `audio_volume` | `apu.volume` |
| `audio_wasapi_exclusive` | `apu.wasapi_exclusive` |
| `audio_wasapi_exclusive_buffer_ms` | `apu.wasapi_exclusive_buffer_ms` |
| `audio_wasapi_exclusive_queue` | `apu.wasapi_exclusive_queue` |
| `audio_callback_min_interval_us` | `apu.callback_min_interval_us` |
| `audio_keep_time` | `apu.keep_time` |
| `audio_keep_time_device_gaps` | `apu.keep_time_device_gaps` |
| `audio_thread_priority` | `apu.thread_priority` |
| `usb_microphone_1` | `apu.usb_microphone_1` |
| `usb_microphone_2` | `apu.usb_microphone_2` |
| `usb_microphone_1_channel` | `apu.usb_microphone_1_channel` |
| `usb_microphone_2_channel` | `apu.usb_microphone_2_channel` |
| `usb_microphone_1_gain` | `apu.usb_microphone_1_gain` |
| `usb_microphone_2_gain` | `apu.usb_microphone_2_gain` |
| `usb_microphone_raw` | `apu.usb_microphone_raw` |
| `gamepad_subtype` | `hid.gamepad_subtype` |
| `guitar_subtype` | `hid.guitar_subtype` |
| `gamepad_device_subtypes` | `hid.gamepad_device_subtypes` |
| `mnk_tap_target` | `hid.mnk_tap_target` |
| `mnk_tap_sources` | `hid.mnk_tap_sources` |
| `mnk_tap_window_ms` | `hid.mnk_tap_window_ms` |
| `mnk_tap_hold_ms` | `hid.mnk_tap_hold_ms` |
| `gamepad_tap_target` | `hid.gamepad_tap_target` |
| `gamepad_tap_sources` | `hid.gamepad_tap_sources` |
| `gamepad_whammy_rest` | `hid.gamepad_whammy_rest` |
| `gamepad_guitar_layout` | `hid.gamepad_guitar_layout` |
| `gamepad_device_guitar_layout` | `hid.gamepad_device_guitar_layout` |
| `keyboard_guitar_layout` | `hid.keyboard_guitar_layout` |
| `gamepad_remap` | `hid.sdl.gamepad_remap` |
| `gamepad_device_remap` | `hid.sdl.gamepad_device_remap` |
| `gamepad_whammy_calibration` | `hid.sdl.gamepad_whammy_calibration` |
| `gamepad_tilt_calibration` | `hid.sdl.gamepad_tilt_calibration` |
| `gamepad_song_binds` | `hid.sdl.gamepad_song_binds` |
| `guitar_whammy_rest` | `hid.sdl.guitar_whammy_rest` |
| `guitar_ps3_protocol` | `hid.sdl.guitar_ps3_protocol` |
| `gpu_adapter` | `gpu.adapter` |
| `vblank_follows_display` | `gpu.vblank_follows_display` |
| `vblank_timer_spin_us` | `gpu.vblank_timer_spin_us` |
| `gpu_depth_clamp` | `gpu.xenos.depth_clamp` |
| `render_target_skip_transfers_on_overwrite` | `gpu.xenos.render_target_skip_transfers_on_overwrite` |
| `render_target_draw_clears` | `gpu.xenos.render_target_draw_clears` |
| `invalidate_physical_on_alloc` | `runtime.invalidate_physical_on_alloc` |
| `signin_guests` | `kernel.signin_guests` |
| `signin_ui_cancel` | `kernel.signin_ui_cancel` |
| `profile_root` | `kernel.profile_root` |
| `profile_name` | `kernel.profile_name` |
| `quit_prompt` | `ui.quit_prompt` |
| `debug_hotkeys` | `ui.debug_hotkeys` |
| `virtual_keyboard` | `ui.virtual_keyboard` |

### Removed Names

These names have no setting. The registry ignores a value set under one of them, and each use logs a warning.

| Old name | Effect |
|---|---|
| `xenos.present_from_non_ui_thread` | Ignored. Presentation no longer depends on a setting. |
| `max_file_size_bytes` | Removed. |
| `progress_log_frequency` | Removed. |
| `max_discovery_iterations` | Removed. |
| `max_vtable_iterations` | Removed. |
| `max_resolve_iterations` | Removed. |
| `max_eh_states` | Removed. |
| `max_eh_try_blocks` | Removed. |
| `max_eh_ip_map_entries` | Removed. |
| `max_seh_scope_entries` | Removed. |
| `backward_scan_limit` | Removed. |
| `max_jump_table_entries` | Removed. |
| `max_blocks_per_function` | Removed. |
| `clock_source_raw` | Removed. |
| `log_verbose` | Removed. |
| `log_noisy` | Removed. |
| `perf_log_csv` | Removed. |
| `dump_source` | Removed. |
| `dump_path` | Removed. |
| `allow_game_relative_writes` | Removed. |
| `input_backend` | Removed. |
| `hid_mappings_file` | Removed. |
| `rexcrt_heap_enable` | Removed. |
| `rexcrt_heap_size_mb` | Removed. |
| `license_mask` | Removed. |
| `user_country` | Removed. |
| `headless` | Removed. |
| `user_language` | Removed. |
| `kernel_pix` | Removed. |
| `log_high_frequency_kernel_calls` | Removed. |
| `cl` | Removed. |
| `kernel_debug_monitor` | Removed. |
| `kernel_cert_monitor` | Removed. |
| `game_data_root` | Removed. |
| `user_data_root` | Removed. |
| `update_data_root` | Removed. |
| `cache_root` | Removed. |
| `metadata_root` | Removed. |
| `video_driver` | Removed. |
| `log.timestamps` | Set `log.pattern` to change the line layout. |
| `log.show_category` | Set `log.pattern` to change the line layout. |
| `log.show_thread` | Set `log.pattern` to change the line layout. |
| `filesystem.game_mount_flags` | Set `title.game_writable` to make the game folder writable. |

### log.file

`log.file` is a flag. If an older config file sets `log.file` to a path, the registry:

- Sets `log.file` to `true` and `log.file_name` to the file name.
- Sets `app.log_root` to the folder of the path, when the path has one.
- Logs a warning.

An empty value changes nothing.

## Command Line Options

These older options have no scope. Each takes a value, as in `--game_data_root=path`, and sets the setting in the table.

| Option | Setting |
|---|---|
| `--game_data_root` | `title.game_root` |
| `--user_data_root` | `app.user_root` |
| `--game_vfs_overlay` | `title.game_vfs_overlay` |
| `--game_vfs_write_overlay` | `title.game_vfs_write_overlay` |
| `--update_data_root` | `title.update_root` |
| `--cache_root` | `app.cache_root` |
| `--metadata_root` | `title.metadata_root` |
| `--config_file` | `app.config_file` |
| `--modules` | None. Logs a warning, because the driver settings choose the drivers. |
