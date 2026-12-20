# The `main` branch

This branch is the [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) at its **nightly of 2026-12-07** (`1067d550`,
v0.13.1 and 49 fixes after it; first on v0.13.1, `0834472e`, rebased on 2026-12-07) with the
changes that Gustavo Garcia's recompilation projects need, one commit each. It replaces the `recomp` branch (upstream's
nightly of 2026-10-02, `bd833a2`, and 139 changes; its last commit for the games was `78169ba`, plus `ecaea82`), which the
games keep until each one moves.

The changes are brought over one by one in the old branch's order: dropped where upstream already does the same thing,
rewritten where the code moved, ported as they were otherwise. The table below keeps the old branch's numbers so that the
games' notes and NativeXRenderer's decisions still point at the right row. A change ported here becomes a commit of this
branch with the old commit's message brought up to date.

It was the `feat/sdk-0.13` branch until 2026-12-08, when it became this fork's `main` (upstream's v0.10.0, the old
`main`, is the tag `recomp-v0.10.0`'s history). The old line is `ghmetal` (`recomp` before it), kept for the games
that have not moved; no new work goes there.

The first game on it is The Beatles: Rock Band (TBRBRecomp).

## On the nightly of 2026-12-07

The branch moved from v0.13.1 to upstream's nightly of 2026-12-07 (`1067d550`): the SPIR-V translator's fixes (relative
indices bounded, the system constants aligned for the standard uniform layout, which NativeXRenderer's driver fills by
type), a released critical section handed to its queued waiter, a physical heap range released under one lock, STFS
asynchronous reads, every mount built from layers with VFS overlays, `hid.background_input`, tool actions. Where the
ported changes met it:

- **127** (game data overlays): `title.game_overlays` is now a list of upstream's VFS overlays (under
  `title.game_vfs_overlay`), its own `IFileSystem::MergeOverlay` gone with the host provider.
- **94**: `input_background` is an alias of upstream's `hid.background_input` (it was `hid.sdl.background_events`, now
  upstream's own alias of it); the SDL3 driver keeps `gamepad_ignore` and, from 110/114, `gamepad_gameinput`.
- **45, 139**: a device's presses count unless a UI block holds, its release is pending, or upstream's `neutral` (the
  keyboard without focus or capture, a pad without focus unless `hid.background_input`).
- **38/44**: TitleApp's actions run before upstream's `CreateGameSource`.

## What upstream changed that the games see

- **The app**: `rex::app::TitleApp` and `REX_TITLE_APP` replace `ReXApp`; the SDK is a set of modules (DLLs on Windows)
  that a project selects; the GPU, audio, input and UI drivers are chosen by settings (`gpu.driver = d3d12 | vulkan |
  null`).
- **The settings**: `REX_SETTING` in classes that own them, with scoped names (`gpu.xenos.readback_resolve`,
  `apu.max_queued_frames`) and layers (default, title, file, environment, command line, runtime, lock). The cvars and
  their flat names are gone; `REX_SETTINGS().AddAlias` keeps an old name working.
- **The build**: `rexglue_project(<name>)` in the game's CMakeLists.txt instead of `generated/rexglue.cmake`; the game's
  code in an OBJECT library set up with `rexglue_setup_host_library`.
- **Upstream already does**: the masked FP control word, `vpkd3d128`, the idle timers and repaints, the asynchronous
  pipelines without a frame wait, the type-0 register ranges, the GPU driver setting, `XGetLanguage` from
  `kernel.user_language`, the profile in UTF-8, controllers read on several threads, the active device and its pad type,
  the guest object's dereference, STFS under a lock, the Vision camera's exports, overlapped socket calls, the guest
  clock, config files in a folder whose name is not ASCII, the kernel's object references
  and APCs, the runtime DLLs and modules staged when only they changed (the host relinks on them).

## States

- **upstream**: v0.13.1 (or the nightly under it) does it; nothing here.
- **ported**: a commit of this branch.
- **pending**: not brought over yet.
- **pending: NativeXRenderer's driver**: a hook only NativeXRenderer uses. NativeXRenderer becomes a Xenos graphics
  driver of its own (`gpu.driver = native`), and that driver decides the form of each: brought over with it.
- **dropped**: left out on purpose (the reason in the row).

Rows from 138 on are new on this branch: what the old changes need from v0.13.1's code.

## The changes

| # | Old commit | State | Change |
|---|---|---|---|
| 1 | `a636b43b` | upstream | ppc: keep host FP exceptions masked when updating the FPSCR |
| 2 | `0026e6e2` | ported | memory: invalidate GPU copies of newly allocated physical memory |
| 3 | `27d2e5d8` | upstream | codegen: fix vpkd3d128 losing the sign when vD aliases vB |
| 4 | `572b2047` | ported | gpu: gpu_depth_clamp, clamp depth instead of clipping in Z |
| 6 | `bd200032` | upstream | ui: gpu_backend cvar to choose the GPU plugin backend |
| 7 | `452896a0` | upstream | xam: XGetLanguage honors user_language |
| 8 | `72df9ed9` | upstream | core, ui: stop burning CPU while there is no work |
| 9 | `b8917789` | upstream | gpu/d3d12: gpu_async_pipelines_no_frame_wait |
| 10 | `de3a453a` | upstream | gpu: only look up register info for writes when the debug log is on |
| 11 | `c2856d12` | ported | gpu/d3d12: copy runs of used float constants with one memcpy each |
| 12 | `ba271545` | ported | gpu: store side-effect-free type-0 register writes directly |
| 13 | `528d2545` | upstream | gpu: write type-0 shader constant ranges in bulk |
| 14 | `cd5e9b8e` | ported | memory: log guest context on unhandled guest access violations |
| 15 | `5c8a347a` | dropped: no project uses it | gpu: gpu_guest_fps_limit to cap the guest frame rate |
| 16 | `922c804c` | ported | xam: no overrun of the title's buffer in XamUserReadProfileSettings |
| 17 | `7024f9c1` | ported | gpu: skip ownership transfers into render targets a draw fully overwrites |
| 18 | `9f572feb` | ported | gpu: constant full-coverage draws as clears of the owning render targets |
| 19 | `21744e65` | dropped: no project uses it (its texture cache hook kept: see the next row) | gpu: d3d12: keep color resolves as host render target copies (lazy resolves) |
| 20 | `8a616de8` | ported | gpu: pair occlusion query ends with the active begin |
| 21 | `26a59569` | ported | gpu: sample cube maps at a LOD computed in the SPIR-V shader |
| 22 | `8443c9ea` | ported | codegen: keep the return address in the frame when eliding __savegprlr |
| 23 | `698f896a` | ported | gpu: poll WAIT_REG_MEM every 100 us, not every millisecond |
| 24 | `63082119` | upstream | cmake: stage the runtime DLLs and GPU plugins on every build |
| 25 | `bdafbcab` | ported | codegen: keep a share_registers function's registers across calls |
| 26 | `d542e5cf` | by design: NativeXRenderer's driver (its D195) | gpu: optional draw observer in the command processor |
| 27 | `ac4e8afa` | by design: NativeXRenderer's driver (its D195) | gpu: switch to turn host rendering off (sync-only command processor) |
| 28 | `8ff7a968` | by design: NativeXRenderer's driver (its D195) | gpu: a sync-only consumer answers occlusion queries |
| 29 | `acf3cf0b` | by design: NativeXRenderer's driver (its D195) | gpu: a renderer that presents itself reads the guest's gamma ramp |
| 30 | `49ee79b5` | ported | gpu: SPIR-V translator reverts a fractional resolution scale |
| 31 | `677ceef8` | ported: CommandProcessor::OnGuestSignal | gpu: a renderer on its own thread holds the command processor's signals |
| 32 | `886447c8` | ported | gpu: keep SharedMemory::RequestRanges' merged ranges between calls |
| 33 | `8eae8122` | by design: NativeXRenderer's driver (its D195) | gpu: count the guest's swaps, tell a renderer when one executes |
| 34 | `894cc861` | ported | ui: quit prompt offered on the title screen; input: a host input filter |
| 35 | `61ccef74` | ported | ui: quit prompt through a condition, language set by the game |
| 36 | `5a61aaf0` | ported | input: gamepad_remap, a controller's buttons moved to other Xbox 360 controls |
| 37 | `de85e581` | ported | ui: ImGui textures on request, Barlow and a common style for the SDK's dialogs |
| 38 | `7818452f` | ported | achievements: toast and list in the dialogs' style, icons on any drawer, cache for launchers |
| 39 | `8b911bd9` | ported | audio: audio_callback_min_interval_us |
| 40 | `0a3adc6b` | ported | xma: a packet's skip count carries into the next input buffer |
| 41 | `c9bcbd86` | ported | input: gamepad_subtype, a gamepad reported as a guitar or drum kit |
| 42 | `c7fe68ab` | ported | codegen: non_volatile_vectors_as_local |
| 43 | `6d68732f` | ported | xam: signin_ui_cancel |
| 44 | `6be9f6b5` | ported | ui: install_content, a content package installed as the title's DLC |
| 45 | `9e3bff50` | ported | mnk_tap_target: a control the keyboard pad presses as other keys are pressed |
| 46 | `03219c2f` | ported | a guitar's whammy bar at rest until the guitar reports a position |
| 47 | `57597ad0` | ported | profile_root and profile_name, a launcher's profiles |
| 48 | `d3acf886` | ported (with 46) | guitar_whammy_rest, 46's whammy rest only where a game asks |
| 49 | `704a9bd8` | upstream | profile_root in UTF-8, the achievement files through wide paths |
| 50 | `3e4ada31` | ported | the profile follows the controller that starts the game; the others are its guests |
| 51 | `19052996` | ported | guitar_subtype, the XInput subtype reported for a guitar |
| 52 | `c0f5645a` | ported (with 38) | the achievement cache also writes the title's own icon |
| 53 | `0706d3e9` | ported (with 40) | xma: an output buffer whose offsets meet is full only if the decoder wrote into it |
| 54 | `a7540642` | ported (with 40) | xma: a frame whose length straddles an XMA1 packet's end is decoded |
| 55 | `a2fa06a8` | ported | USB microphones answered with the host's recording devices |
| 56 | `d1eb73df` | ported | gamepad_device_subtypes, the XInput subtype of particular gamepads |
| 57 | `2b0e3196` | ported | a gamepad or the keyboard played as a guitar: frets strumming, whammy at rest |
| 58 | `0ba73268` | upstream | the controllers read on several threads at once |
| 59 | `78f84376` | ported | gamepad_device_remap, the layout of particular controllers |
| 60 | `95a42ba7` | ported | whammy bars that rest elsewhere: calibration, a guitar reporting itself as a gamepad |
| 61 | `c57fadb3` | ported | vblank_follows_display, the emulated vertical blank on the display's own |
| 62 | `29a81d06` | ported | audio_keep_time, the silence played for a late frame made up |
| 62b | `fa21e394` | ported (with 62) | audio_keep_time's log line outside the frames' lock |
| 63 | `b4091a55` | ported | audio_thread_priority, the audio threads in "Pro Audio" (MMCSS) |
| 64 | `29c06ff0` | ported | audio_wasapi_exclusive, sound through WASAPI in exclusive mode |
| 65 | `34e1f46d` | ported | NtCancelIoFile succeeds; NtCancelIoFileEx finds nothing to cancel |
| 66 | `6fd5386c` | ported | the device in use by changes; TakeDeviceKindChange for a game's hook |
| 67 | `04f9b256` | ported | Shift, Ctrl and Alt as keys of their own for the keyboard's controller |
| 68 | `4474b94d` | ported | debug_hotkeys, and a key the keyboard's controller plays fires no bind |
| 69 | `a8221050` | ported (with 62) | audio_keep_time never drops a frame the device is about to take |
| 70 | `df341f97` | ported (with 61) | a precise vblank timer; just under a VRR display's top rate |
| 71 | `71362845` | ported | guitar_ps3_protocol, a PS3 Guitar Hero guitar as an Xbox 360 guitar |
| 72 | `0a7c86cc` | ported | gamepad_tilt_calibration, the tilt from any axis or the accelerometer |
| 73 | `bb609c09` | ported | SPIR-V translator reads the resolution scale from the system constants |
| 74 | `4023cbf0` | by design: the app's actions, NativeXRenderer's tool modes (its D195) | ReXApp::OnToolMode, an app's own tool mode before any window or guest |
| 75 | `af2afc06` | upstream | critical_section_spin_us, a guest lock watched before its waiter sleeps |
| 76 | `8feed3a3` | by design: NativeXRenderer's driver (its D195) | sync_only_lean: no shader loads or presenter refresh when the CP only synchronizes |
| 77 | `49f58467` | upstream | GetActiveDevice and DeviceInfo::gamepad_type, for button prompts |
| 78 | `d2df38b0` | upstream | ObDereferenceObject releases by the guest object |
| 79 | `eb1d3eb5` | upstream | STFS under a lock, block lists on first read, runs merged |
| 80 | `b87347b5` | ported | DLC read in place from a list of package files |
| 81 | `20d6f96b` | upstream | exclusive output shared by every audio client, frames mixed |
| 82 | `b42c495d` | ported (with 39) | callback spacing counted from the previous call's start |
| 83 | `28cef617` | upstream | the Xbox Live Vision camera's exports built |
| 84 (its message says 82) | `9982a899` | ported | shared memory requests of valid pages without the global lock |
| 85 | `5fcc8462` | ported | the player's output settings: device, channels, volume, silence in the background |
| 86 | `1e394fc4` | ported | gpu_adapter, the GPU to draw with by PCI vendor and device IDs |
| 87 | `fd94ce3c` | ported (with 56) | gamepad_device_subtypes takes capability flags after the subtype |
| 88 | `899b78c1` | ported (with 31) | the signal gate told which submission each signal came in |
| 89 | `1ab42651` | ported | the profile signed in to Xbox Live with an online XUID |
| 90 | `52966c5c` | ported | the virtual network under XNet |
| 91 | `27f6394e` | ported | Xbox Live's sessions between friends |
| 92 | `e8fbca49` | ported | friends list, invites with a prompt, no ranked matches |
| 93 | `b04ee6de` | ported | online play through Steam: helper process, lobbies, friends, invites |
| 94 | `e2096a89` | ported | Input: two instances on one PC, a controller each |
| 95 | `132c8fd5` | ported | Online play: leaving reaches the friends; invites told when the game allows |
| 96 | `59c369a7` | ported | Online play: an invite is a card, START held to join |
| 97 | `6ffd5a15` | ported | Online play: a closed connection is renewed with an address of its own |
| 98 | `53a53240` | ported | Online play: an invite whose party is gone before the game is told is dropped |
| 99 | `951c8d45` | ported | Online play: the host's port opened on its router by UPnP |
| 100 | `1c5766b1` | ported (with 34) | Input: a host UI's filter sees the controller as held |
| 101 | `9da90892` | ported | Online play through Steam: a friend in this game is listed even when Steam hides its game |
| 102 | `53d80d6b` | ported | Online play: a friend is taken to its host's party once per join |
| 103 | `4348a344` | upstream | UI: the mouse cursor hidden over the game while it is not moved |
| 104 | `e0ac3390` | upstream | graphics: the SPIR-V translator's exponent bias from the fetch constant's word 3 |
| 105 | `5efa0d45` | upstream | graphics: the command processor sleeps when the ring is empty |
| 106 | `e0fb3202` | ported | Online play: XSessionCreate registers the session's key |
| 107 | `c91f26d3` | ported | Sockets: the game is given small positive socket numbers |
| 108 | `d8cf2730` | ported | Sockets: without online play a VDP socket has no network |
| 109 | `829fbd58` | ported | Online play: the game is told when its friends list changes |
| 110 | `6be0f082` | ported | Input: Xbox One guitars through GameInput's raw reports |
| 111 | `5ba98915` | ported | Online play: an accepted invite serves the current join |
| 112 | `51ac6045` | ported | Input: Guitar Hero III's controller layout, played by the game |
| 113 | `3b974bbc` | ported (with 112) | Input: a GH III-layout controller's own buttons in a song |
| 114 | `830bb99a` | ported (with 110) | Input: GameInput's raw reports only with an Xbox One instrument connected |
| 115 | `a3136681` | ported (with 112) | Input: each gamepad's own Guitar Hero III layout |
| 116 | `2f6ca38f` | ported | Graphics: PrimitiveProcessor can skip its next index request |
| 117 | `54c082db` | ported | audio: the volume up to 200 % (apu.volume; upstream stops at 100, so the launcher's values above it were refused) |
| 118 | `b7e00f72` | ported | Kernel: XeKeysSetKey and XeKeysAesCbc keep and use a title's AES keys |
| 119 | `26494135` | upstream | Sockets: overlapped WSARecvFrom and WSASendTo, and WSAGetOverlappedResult |
| 120 | `a125d46c` | upstream | Sockets: WSAWaitForMultipleEvents waits for its timeout and names the event |
| 121 | `8823c730` | upstream | Audio: the game told the speakers it plays on |
| 122 | `10a7a7cf` | ported (with 61) | Display: refresh rates up to 1000 Hz, the vblank spin a quarter of a tick |
| 123 | `cd2bb217` | upstream | Clock: the guest's clock no longer gains on the host's |
| 124 | `a764adcd` | ported (with 62) | Audio: a gap in the device's own output is made up |
| 125 | `a9a11b99` | ported (with 112) | Input: the keyboard's pad on Guitar Hero III's controller layout too |
| 126 | `9c636cf5` | ported (with 112) | Input: the keyboard on GH III's layout also when it is reported as a gamepad |
| 127 | `4e91e3a8` | ported | Filesystem: game data overlays |
| 128 | `ad3d1941` | ported | XAM: an on-screen keyboard for XamShowKeyboardUI |
| 129 | `cab9dfc7` | ported (with 80) | Content: downloadable content read in place also takes saved games |
| 130 | `da8ab544` | ported | XAM: XNetRandom returns random bytes |
| 131 | `411cbe3a` | ported (with 55) | Audio: a USB microphone's backlog kept at least 40 ms |
| 132 | `3d9fa372` | ported (with 55) | Audio: USB microphones recorded as a raw stream |
| 133 | `31d39939` | ported | Net: without online play, a socket bound to every network takes the loopback |
| 134 | `5aa58df0` | upstream | Graphics: the "invalid" texture fetch constant line is a debug line |
| 135 | `c84e35c7` | upstream | Core: config files and the log in a folder whose name is not ASCII |
| 136 | `78169ba3` | upstream | Kernel: object references and APCs as a game's completion routines need them |
| 137 | `ecaea82a` | ported (with 71) | input: leave out a D-pad left held since a controller connected (PS2 guitars) |
| 138 | new | ported | platform: SleepOnTimer, a sleep on the high resolution timer without SleepFor's spin |
| 139 | new | ported | input: ReleaseUIBlock without the input lock (the UI thread and a pad read waited for each other) |
| 140 | new | ported | graphics: a texture cache loads a texture from a host resolve copy (TryLoadTextureDataFromResolveCache; from change 19, for NativeXRenderer) |
| 141 | new | ported | settings: the games' old names of SDK 0.13's renames as aliases (vsync, gpu_backend, the resolution scale, anisotropic_override, ..., user_language); SettingsRegistry::SetAliasNotices |
| 142 | new | ported | ui: a title's own menu, a panel at the window's right edge opened by holding BACK for 2 seconds where the title allows (IUISystem::SetGameMenu, `ui.game_menu`); a shorter press handed back to the title on its release (IInputSystem::HostFilterResult: hide and add) |
| 143 | new | new | gpu: the command processor keeps the guest physical address of the type-3 packet it executes (packet_address(); change 26's address, for NativeXRenderer's observer, its D200) |
| 144 | new | new | codegen: a midasm hook may take r1 again: it gets r1 as it was before the hook call moves r1 under the red zone (a copy, in a block of the hook's own); upstream's check refused it (Guitar Hero: Warriors of Rock's 13 hooks that read the guest's stack frame) |
| 145 | new | new | settings: two more old names the games' launcher writes: d3d12_allow_variable_refresh_rate_and_tearing as gpu.d3d12.allow_tearing, resolution_scale ignored (both axes' scale before 0.13; the launcher writes 1 beside draw_resolution_scale_x/y) |
| 146 | new | new | codegen: a midasm hook that takes r1 writes it back: after the call r1 is the hook's copy (change 144 gave the hook a copy and added the red zone back, so a hook that moves r1 to a stack of its own, as Guitar Hero: Warriors of Rock's depth sort past 999 entries, was not heard and the sort overran its 8 KB frame) |
| next | new | new | hid: buttons for songs for every instrument (hid.song_binds_every_instrument, off by default): a gamepad or the keyboard playing guitar plays a song on its own buttons on Guitar Hero III's layout (gh3) or strummed as an Xbox 360 guitar (strum, gamepad_guitar_layout / keyboard_guitar_layout; hid.sdl.gamepad_strum_song_binds), one playing drums as an Xbox 360 drum kit (gamepad_drum_song_binds); the keyboard's song keys apart from the menus' (hid.keybind_song_*, keybind_drum_*, keybind_song_only); song actions strum_up, strum_down, tilt (a button, or a calibrated tilt), kick; a whammy bar on a button swings between 55 and 100 % while held (WhammyFromButton) so that a title counts it moving; a calibrated bar or tilt feeds the song's state, and only a bar found resting at -32768 (PadDevice::whammy_rests) keeps a gamepad off Guitar Hero III's layout. IInputDriver::GetDeviceSongState takes the SongMode. |
| next-2 | new | new | filesystem: a folder's children indexed by their name in ASCII lower case (Node::index_), so GetChild no longer searches them one by one; mounting a folder of n files was quadratic (Guitar Hero: Warriors of Rock's own songs, 4 files a song in one folder: 6.7 s at 10,000 songs, 1.2 s with it) |
| next-3 | new | new | hid: GetStateForUI never waits for the input lock (the last state given again while it is held): the on-screen keyboard's dialog read the pads on the UI thread while a title thread held the lock in GetState and waited for the UI thread to pump SDL's events, and both waited for good (Guitar Hero: Warriors of Rock froze with the keyboard open) |
| next-4 | new | new | ui: the SDK's dialogs in GXNova's look (the games' launcher): Manrope for the text, Unbounded for titles, JetBrains Mono for labels (resources/fonts, OFL; DialogFont kBold, kTitle, kMono added, Barlow Condensed kept for narrow keys), DialogStyle's colors its warm dark glass with the game's accent; the game menu (change 142) drawn as the launcher's Customize pages: group titles (GameMenuRow::kGroup), a dot and X for a value other than the default (default_index), chevrons, the value held by A in an accent pill, a main button (primary), a picture beside a choice (picture, PNG), a line above the title (GameMenuPage::eyebrow), how much the game is dimmed (GameMenuConfig::dim), the card's word (card_label), and hold_seconds = 0: the button's press opens the menu where the title has no use for it (GH Warriors of Rock's pause) |
| next-5 | new | new | online: a block of data of the app's own (up to 16 MiB) given whole to every peer of the title (IXAMOnline::SetTitleData, GetTitlePeers; src/xam/online/title_data.h): each title announces its block's hash and size on control channel 2 and the receiver asks for the pieces it lacks, so lost frames are asked for again; GetTitlePeers tells who is in a session with the title from who is only connected. Guitar Hero: Warriors of Rock's list of the player's own songs, told by their notes. IXAMOnline is at version 2. |
| next-6 | new | new | kernel: a guest thread asking for THREAD_PRIORITY_TIME_CRITICAL (XAPI passes it to KeSetBasePriorityThread as 16) gets the host's time-critical priority, also while ignore_thread_priorities is on (runtime.time_critical_threads, on): the scale before left 16 at normal. XAudio2 creates its processing thread time critical and the audio worker waits for its pass every 5.3 ms frame (Guitar Hero: Warriors of Rock mixes FMOD inside it); held to four efficiency cores at half their clock the worker waited a median 9.7 ms per 5.3 ms frame (max 20), time critical 3.3 (max 7.2), and no audio_keep_time drop came (6 in 75 s before). A thread set back below 16 returns to normal. |
| next-7 | new | new | hid: hid.sdl.gamepad_remap and gamepad_device_remap move the D-pad's directions too (controls dpup, dpdown, dpleft, dpright; their own directions by default): a Wii guitar through a raphnet adapter strums on buttons its mapping may not put on the D-pad, and the strum is the D-pad in the menus (GHWoRRecomp issue #19). Unit test `[sdl3]`. |
| next-8 | new | new | hid: a PS4 or PS5 Rock Band guitar SDL 3.4 reads through its PlayStation drivers (the Mad Catz Stratocaster and PDP Jaguar dongles, the PDP Riffmaster, CRKD's) plays as an Xbox 360 guitar: its tilt the accelerometer's X (the report's byte over 255 times g; by default 0 level to 0xD0 of 255 tilted, kPsGuitarTilt, a calibration wins), and its pickup selector (the right stick's Y, the tilt axis), right shoulder (SDL's tilt past 0xF0) and left trigger left out, as the Xbox One guitars read through GameInput (GHWoRRecomp issue #23). Not tried on the hardware. |

## Working on this branch

- **A change**: commit it on `main` with a message that explains it (author
  `Gustavo Garcia <44309076+ElGuslml@users.noreply.github.com>`), set its row here, push when Gustavo says so, then
  move each game's `thirdparty/rexglue-sdk` submodule to the new commit and test it there.
- **Debug instrumentation** never goes on this branch: keep it on a local branch on top of it.
