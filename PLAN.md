# Burnout CRASH! (58410B5D) native Windows port: plan and log

Built on the Trials HD port (`H:\360\XBLA\Trials\recomp`): same approach
(XenonRecomp + a Windows runtime with D3D12, WASAPI, XInput). Keep the game
files, `work/*.bin` and the generated `ppc/` private.

## Phase 1: unpack and translate (done 2026-12-11)

- `game/`: unpacked from the LIVE package with Trials' `tools/stfs_extract.py`.
- Two code modules:
  - `DEFAULT.XEX`: base 0x82000000, image 0xA20000, .text 7.7 MB, 24001
    functions, 432 imports, 207 jump tables.
  - `DLL/CRASH.DLL.XEX`: base 0x8A000000, image 0xE50000, .text 10.3 MB, 20088
    functions, 33 imports, 141 jump tables. Loaded at runtime with
    `XexLoadImage`; has exports (.edata) that the exe resolves with
    `XexGetProcedureAddress`.
- Both are retail-AES encrypted with basic compression. Trials' XexInfo writes
  an empty image file for them (it reads them fine), so `tools/xex_image.py`
  writes `work/image.bin` and `work/dll_image.bin` instead. It matches XexInfo
  on Trials apart from the import thunks XexInfo rewrites.
- `XenonRecomp/` is a copy of Trials' patched XenonRecomp, plus 18 new
  instructions (recompiler.cpp, "Added for Burnout CRASH!"): mtcrf/mtocrf
  (17,600 CR-restore epilogues in the DLL), mcrf, bso, bns, mulhd, mulhdu,
  lhaux, lwaux, fnmadd, vmaxuh, vminuh, vadduhs, vcmpgtuw, vnor128,
  vpkuwum128, vpkuwus128. Build it with `tools\build_tools.bat`.
  **Not yet covered by instruction tests:** add them to Trials' tests/insn style.
- `bash regen.sh` writes `ppc/exe` (137 MB) and `ppc/dll` (239 MB):
  0 unrecognized instructions, 0 switch errors. The exe has 4 unresolved
  bctr sites (0x8220FEF4, 0x823A787C, 0x824CA940, 0x824CD2D0) to check.

## Phase 2: runtime (next)

1. Copy Trials' `runtime/` and CMake setup; strip Trials-specific overrides
   (xam.cpp sub_820F0568 etc., achievements/DLC paths, TRIALS_* names).
2. Two-module support: one function lookup covering 0x82000000 and
   0x8A000000; `XexLoadImage` maps `dll_image.bin`'s sections (from the XEX,
   applying relocations if the base differs: it should not), runs its entry
   point (DllMain-style); `XexGetProcedureAddress` reads .edata;
   `XexGetModuleHandle`/`XexGetModuleSection` for both modules.
3. Imports the Trials runtime lacks (251 of 432; list in
   `work/missing_imports.txt`). Most are online, Kinect (Nui*), voice and
   system-UI calls that can return "not present"/"cancelled". Real work:
   the low-level XMA context API (XMACreateContext, XMASetInputBuffer*,
   XMA*Valid, ...) feeding the existing FFmpeg XMA decoder; timers
   (NtCreateTimer/NtSetTimerEx/NtCancelTimer); DPCs; LDI (LZX) decompression;
   mutants; XamTask*; Xam content/cache file calls.
4. Build (the translated code is ~3.4x Trials; expect a long first build),
   then boot to the first frame.

## Phase 3+: graphics, audio, input, saves

Expect new Xenos shader/texture formats and render paths beyond what Trials
used. Kinect is optional for this game: stub it as absent.

## Phase 2 progress (2026-12-11)

Boots through the title screen, the EA profile/autosave and online-warning screens, the
main menu and the Road Trip map, and into the first Crash Junction event, which plays.

Fixes, in the order found:
- XenonRecomp: MFOCRF used cr6 for every field (CRASH.DLL uses cr7 a lot); switches now
  dispatch on CTR target addresses (the DLL's compiler reuses the index register for the
  loaded target); padding branch targets trap.
- NtQueryDirectoryFile read the mask/restart arguments one slot too far (the 360 version
  has no FileInformationClass). restart came from stack garbage, so FindNextFile returned
  the first file forever (effect files reloaded until memory ran out). The Trials runtime
  has the same bug.
- Predicated tiling (the game renders 1280x720 in 256/256/208-row tiles):
  - PA_SC_WINDOW_OFFSET applied to vertex positions (mode cntl bit 16) and to the scissor;
  - resolves copy the tile's rectangle at offset coordinates (the game advances
    RB_COPY_DEST_BASE per tile) and stitch into the target of the first tile;
  - SET_BIN_MASK/SELECT and packet predication (header bit 0); SET_BIN_* always run;
  - EVENT_WRITE_EXT reports full-screen extents (as Xenia). Reporting none made D3D give
    every draw a first-tile-only mask.
- Achievement enumerator honours the string flags (the game asks for none and enumerates
  into a small fixed buffer inside its game object; all strings overran it).
- XamUserGetName implemented; XLiveBase (app 0xFC) XMsg requests fail (no Live) instead
  of succeeding with an unfilled reply.

(Next steps: see the 2026-12-12 section.)

## Phase 2 progress (2026-12-12)

Lower tiles blurred, grey or stale (the "lower-tile blur"). Three causes, all fixed:
- The renderer's per-frame upload ring (64 MB) overflowed in busy scenes. Predicated
  tiling replays every draw once per tile, re-uploading the same vertices, indices and
  8 KB of constants each time, and every upload after the overflow was dropped. The last
  tiles' draws and resolves went first, leaving the clear colour or an older frame.
  Uploads are now reused within a frame by content (UploadCached), and the peak fell from
  >64 MB to 7-10 MB per frame (logged with the renderer stats). The ring is now 96 MB.
- The window thread presented the live front-buffer target, which the renderer could
  already be reusing for a later frame. Renderer::EndFrame now snapshots the front buffer
  into a ring of 4 copies at the swap, and ResolvedTexture hands the window the newest
  snapshot of that buffer (BURNOUT_PRESENT_LIVE=1 restores the old behaviour).
- EnclosingTarget (tiles 2/3 into tile 1's target) took the first covering target in
  unordered_map order. It now takes the target exactly -window offset y rows up, and
  without a window offset (shadow atlas), the most recently resolved covering target.
Also: the shader translator supports GET_WEIGHTS (fetch op 19). The city junctions' world
shaders use it for 4-tap shadow PCF; without it they failed to translate, so the world was
missing (flat grey).

City junctions' black areas and streaked geometry: primitive reset was not implemented.
With PA_SU_SC_MODE_CNTL bit 21 (multi_prim_ib_ena), an index equal to
VGT_MULTI_PRIM_IB_RESET_INDX (0x2103) starts a new strip; the city meshes are many strips
per draw, and joining them made huge stretched triangles. Strips and lists with resets are
now split into triangle lists on the CPU (counted as "strips with resets" in the stats).

Audio:
- The game decodes its own EALayer3 .SPS files on the CPU and mixes through the XAudio
  render client (already working). The soundtrack never started because
  XMPGetPlaybackController (XMsgInProcessCall app 0xFA, msg 0007001B) returned nothing.
  Reporting controller 0 (the title has control) starts the music
  (D:\Audio\Music\*.SPS). XMsgStartIORequest/Ex for app 0xFA are handled too
  (status idle, volume 1).
- Kernel XMA* context API implemented on top of the Trials XMA decoder (init, buffers,
  valid bits, offsets, enable/disable). Burnout only calls XMADisableContext today.

Next:
- The test key sequence depends on save progress (userdata/content): a vehicle-select
  screen appears once more junctions are unlocked.

Stubs and controls (2026-12-12): no UNIMPLEMENTED calls in a run through the menus and a junction.
- Network (kernel_misc.cpp): no connection. WSA events are kernel events with real waits (the
  network thread waits with an infinite timeout); socket() fails with WSAENETDOWN and every other
  socket call with WSAENOTSOCK; XNetGetTitleXnAddr reports XNET_GET_XNADDR_NONE.
- NtProtectVirtualMemory succeeds (old protection PAGE_READWRITE); XamNuiGetDeviceStatus reports
  no Kinect (zeroed status); XamXStudioRequest is accepted and dropped.
- keys.ini actions are Burnout's: accelerate (Up/W: RT + stick up), brake (Down/S: LT + stick
  down), steer_left/steer_right (Left/A, Right/D), a = Space (confirm, Crashbreaker), b =
  Backspace, Start = Enter, Back = Escape, bumpers Q/E, d-pad I/J/K/L. A Trials-style keys.ini is
  renamed keys.trials.ini and replaced with the defaults.

Frame rate (2026-12-12): the title presents every second vblank (30 fps cap; the GPU waits on
physical 0x18004 for the vblank count). City junctions used to drop to 20-24 fps; now 30.
- The idle command processor slept 200 us per poll, rounded up to the 15.6 ms timer tick: busy
  frames saw their commands late and missed the vblank. A hook on D3D's kick (sub_8220BF38,
  runtime/burnout_hooks.cpp) wakes it through WaitOnAddress; main() sets a 1 ms timer resolution.
- D3D's GPU-wait spin (sub_82203CB0, console db16cyc pause) now yields its core.
- UploadCached keys on 16 sampled words and confirms hits with memcmp against a CPU copy
  (full hashing cost a third of the GPU thread); texture change checks sample 128 words each
  frame and hash in full every 16th frame once a texture has been stable for 8 checks
  (HashLarge, a 4-lane hash).
- The gpu stats line counts swaps more than 40 ms apart ("N over 40 ms"); the remaining ones
  are loading hitches.
- 60 fps (tried 2026-12-12, removed): D3D's swap scheduler sub_8221EE10 takes the interval in
  r3 bits 8-11 (the game passes 2); forcing 1 gives 55-60 fps, but the game runs at double speed.
  The simulation uses a fixed 1/30 step per frame: a memory scan found ~950 floats advancing by
  exactly 1/30 per frame. Overwriting the static 1/30 fields at 8AE3F934/38/3C and 8AE42E14 (DLL
  data) each frame stopped most of them advancing by 1/30, but UI animations ("Ready?"/"GO!"
  banners) take the same number of frames either way, so a correct 60 fps would mean finding and
  halving every per-frame step. Not pursued.
- Frame capture for tests: BURNOUT_CAPTURE_EVERY=<seconds> saves the presented image to
  userdata/capture_<ms>_<swap>.bmp (the game's own output only, never the desktop).
  The capture is taken after the overlay is blended, so it shows toasts and the overlay screens.

Sound, online, achievements, keys, installer (2026-12-12):
- Audio (audio.cpp): logs the device it plays on, warns when the app's session (Windows volume
  mixer) or the endpoint is muted or at 0, follows a change of the Windows default device, and
  reopens the device when it goes away. The stats line includes the Windows peak meter for the
  game's session ("Windows meter x"), so a silent run can be told apart from silent output.
- Online: the game's C# side calls native functions registered by name (a table built in
  sub_82... ppc_recomp.3.cpp: {function, "_EASharp_expose___CSInterface__CSPS3Interface__Name__N"}
  pairs; tools in the scratchpad decoded it). IsOnlineAllowed (sub_8219F188) now returns 0, and
  the "ONLINE ACCOUNT" screen's start (sub_8A7AA36C: sign-in check, then "you must be signed in
  to Xbox LIVE and the EA servers... sign in now?" or connect) goes straight to its NO handler
  sub_8A7AA95C, which closes the screen. Startup shows "Connecting to Autolog servers..." for
  about a second, then the main menu. XamUserCheckPrivilege no longer grants online privileges
  (235-254). The menus' Autolog/Leaderboards entries are still there (they find no friends).
- Achievements (Trials' design): XMsgStartIORequest(Ex) / XMsgInProcessCall route app 0xFB
  msg 0x000B0008 (XUserWriteAchievements) to Achievements::Unlock, which records the unlock in
  userdata/achievements/58410B5D.txt and shows the pop-up with the achievement's picture; the
  game's Achievements menu and F9 open the list. CSPS3Interface.EarnAchievement (sub_8219EC78,
  game index; the XDBF id is index + 1) is logged. BURNOUT_EARN_TEST=<index> earns one when the
  main menu opens (verified: #3 -> "Maximum Carnage", #7 -> "Longshot").
- Controls screen (overlay.cpp, F10): every controller action and the window hotkeys, with
  their keys. Enter changes the selected action's key (the next key pressed; Esc cancels),
  Insert adds a second key, Delete clears, F5 restores the defaults; keys a game action shares
  with another are orange. Changes are written to keys.ini at once (Keymap::Set / ResetAll).
  While it is open the window passes every key to it (Overlay::OnKey) and the game sees no input.
- Build scripts no longer depend on this PC or the Trials folder: tools\env.bat finds Visual
  Studio (vswhere) and clang-cl; tools\build_tools.bat builds XenonRecomp and SwitchScan
  (tools/switchscan, from Trials) into build\recomp, which regen.sh uses; tools/stfs_extract.py
  is here too; xex_image.py reads the AES key from this project's XenonRecomp; CMake takes FFmpeg
  from thirdparty\ffmpeg (else Trials'). tools/recomp_patches/xenonrecomp.patch is this
  XenonRecomp against upstream ddd128b (Trials' patch plus the Burnout instructions).
- Installer: Install.bat opens tools\installer\Installer.ps1 (Trials' WPF installer, Burnout
  colours): requirements (VS C++, clang-cl, CMake/Ninja, Git Bash, Python 3 and its
  cryptography package), the package and DLC, then XenonRecomp (clone ddd128b + patch, or the
  copy that is here), FFmpeg, unpack, build tools, translate (skipped when work\translate.stamp
  matches the inputs; a tree without a stamp keeps its ppc\), compile (tools\build.bat), install
  (exe, DLLs, game, DLC, settings, shortcuts). Unattended:
  `Install.bat -Auto -Package <file> -Dest <folder> [-ExitWhenDone] [-NoShortcuts] [-SnapDir <dir>]`.
  tools\make_source.ps1 packs the project's own files (no game data) as a zip or a folder.
- F8 (keys.ini audio_device) plays the sound on the next output device: the Windows default, then
  each active output; saved as audio_device in settings.ini (Settings::Set rewrites the line) and
  shown in a pop-up. The audio reopen honours audio_device too (it used to fall back to the
  default). Diagnosis 2026-12-12: the game's session meter on FxSound Speakers (the Windows
  default) reads 0.35, so silence on this PC is routing past FxSound, not the port.
- Clean-install test 2026-12-12: make_source -Folder + Installer -Auto on the real package
  (XenonRecomp and FFmpeg seeded locally): regen output identical to ppc/, compile 5.5 min at
  half the cores, about 7 min in all; the installed copy boots and runs at 30 fps. No DLC was
  released for Burnout CRASH!, so the installer hides its DLC card.
- Main menu without the online entries (2026-12-12): sub_8A8351B4(menu, group, text id, icon,
  tooltip id) adds each entry; Autolog Recommends 448, Autolog Challenges 442 and Leaderboards
  446 are skipped, leaving Play 447, Achievements 441, Help & Options 445, Exit Game 444
  (selection follows the entry, checked for all four). Text ids index the sorted string table
  built by sub_8A60D344 (first entry is 1, not 0). The "Connect To Autolog" Y prompt (menu+84,
  made by sub_8A29D46C with text 78) is moved off screen with set_Position (sub_8A8B1F3C)
  after the menu constructor sub_8A84C8CC. Still there: the two "0" Autolog alert counters
  left of the menu (MainMenuAutologComponent at menu+120; moving it or its +52/+56 frames did
  nothing, skipping its OnAddToTree sub_8A8BD940 broke the menu layout), and Y still opens the
  "Connecting to Autolog servers..." screen for about a second before returning.

## Autolog leftovers removed (main menu counters, Y, event banner)
- Main menu: the Autolog alert badge, its backing and the two "0" counters (neon rings) are hidden by
  name when the game looks them up (sub_8A204FEC hook, list in HiddenUiPart; `name@caller` limits an
  entry to one call site). Hidden nodes are hidden again every frame (animations reset them).
- Y on the main menu: the screen manager (sub_8A4F1010; +8 current screen id, 7 = main menu,
  0x14 = InitialConnectScreen) makes the input layer drop the Y button while the main menu is up.
- Event intro banner ("Use Autolog Recommends to make new Friends..."): box = `{Frame02_Text}` looked
  up from 8A27FD78 (the frame is shared: hiding it everywhere blanks all text); the "A" badge is
  attached to that node (sub_8A204D40) and skipped in the draw hooks; the scrolling TickerText is held
  by EventIntro / EventVehicleSelect (per-frame methods sub_8A8D4C64 / sub_8A8D40D4) and skipped.
  Tickers draw in their update (interface hash 87313A94: sub_8A8E2CD0, AlertSymbol sub_8A8BC248),
  not in Render. Vehicle select's ScaffoldRecommends box is hidden too.
- All Autolog text (runtime/lang_patch.cpp): Vfs::Resolve hands the game a patched copy of each
  LANG\TEXT\*.LANG (userdata\lang\, rebuilt every run). 76 Autolog / Recommends / Challenges / Friends
  texts become a single space (an empty text shows "[en-us]"); 7 English texts lose only their Autolog
  or Friends part (CrashWall empty-panel line, intro subtitles, CrashWall result messages, sell screen).
  The file must keep exactly 1780 entries (the game counts on it). Achievements and credits untouched.
  The text lookup sub_8A1E58B4 is not the path these texts take, so hooking it does nothing.
- Orange Autolog "A" badge (AlertSymbol, type 8ABCB9C0, image Alert_small): kept out of the UI tree
  in sub_8A8BC248, an OnAddToTree shared with five other UI types, so the hook checks the type
  (skipping it for all types blanked the event signs). GuestReadable now also leaves room for the
  type word at p-8 (a pointer of exactly 40000000 crashed the ticker scan).
- Test tools: BURNOUT_SCRIPT="sec:VK,..." scripted keys (clock starts at first input poll),
  BURNOUT_UI_LOG=1 logs UI lookups, BURNOUT_UI_HIDE replaces the hide list.
