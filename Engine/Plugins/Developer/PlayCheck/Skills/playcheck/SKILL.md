---
name: playcheck
description: "Use after changing gameplay, movement, animation, abilities, cameras, VFX, level layout or multiplayer, to see it work in the running game yourself before calling it done; or when asked to film, record or compare play, or to reproduce a bug on video. Drives the player through the project's own input, stages a camera, films PIE or -game, and reads back an mp4, a per-frame manifest, and stills and contact sheets cut from the mp4 on request."
---

# PlayCheck: check your own work in the running game

PlayCheck turns a live Play In Editor or -game world into evidence you read yourself: a per-frame
manifest.json and an mp4, with stills and contact sheets cut from the mp4 when you ask. Change the feature,
drive and film it, read the evidence, judge it, iterate -- without asking the user to go and look.
A successful capture only means files were written; only reading the evidence says the feature works.
Before you plan a check or report one passed, load the gameplay check hygiene skill
(skill://PlayCheck/playcheck-hygiene).

Tools: PlayCheckToolset.PlayCheckSessionToolset (start and lay out play sessions, list players),
PlayCheckToolset.PlayCheckCameraToolset (stage the shot), PlayCheckToolset.PlayCheckDriveToolset (play the
player), PlayCheckToolset.PlayCheckCaptureToolset (film, screenshot and read back). Staging, driving and filming need a live
play world: start one with StartSession (or PIE) first, after GetSessionStatus shows no one else's, with your owner name
(see The editor around it). PlayCheckSceneToolset.SceneQueryToolset answers where things are without
pixels: GetSceneSnapshot lists the actors around the player with distance, bearing and direction (ahead,
behind-left, ...). Use it to plan a shot and to check positions; use frames for what things look like.

## Film a shot in one script
Timing matters, so run the whole shot as one execute_python call
(editor_toolset.toolsets.python_scripting.PythonScriptingTools) rather than tool call by tool call. Inside it,
await call_tool(name, **arguments) calls a tool by its full name and returns the tool's value; reading a field the
tool doesn't declare raises a KeyError. Each call starts with a fresh namespace. The script's last expression is
what the call returns, and print goes to the Output Log under LogPython, not to the result:

    CAPTURE = "PlayCheckToolset.PlayCheckCaptureToolset."
    CAMERA = "PlayCheckToolset.PlayCheckCameraToolset."
    DRIVE = "PlayCheckToolset.PlayCheckDriveToolset."
    SESSION = "PlayCheckToolset.PlayCheckSessionToolset."

    async def run():
        roles = (await call_tool(DRIVE + "ListInputActions"))["roles"]
        player = (await call_tool(SESSION + "ListPlayers"))["defaultPlayer"]
        await call_tool(CAMERA + "StageCamera", actorClass="/Script/Engine.Pawn", subjectPlayer=player, offset={"x": -500.0, "y": 0.0, "z": 120.0}, seconds=60.0)
        await call_tool(CAMERA + "OrbitSubject", radius=520.0, arcDegrees=0.0, elevationDegrees=12.0)
        await call_tool(DRIVE + "WaitWorldSeconds", seconds=1.0)
        forward = (await call_tool(DRIVE + "DescribeViewTarget"))["controlForward"]
        clear = await call_tool(DRIVE + "MeasureClearRun", directionX=forward["x"], directionY=forward["y"], maxDistance=900.0)
        token = await call_tool(CAPTURE + "StartCapture", tag="my_feature", seconds=4.0, settings={"pacing": "WorldTime", "label": "after"})
        while (await call_tool(CAPTURE + "GetCaptureStatus"))["bWarmingUp"]:
            await call_tool(DRIVE + "WaitFrames", frames=1)
        hold = await call_tool(DRIVE + "HoldInput", action=roles["move"], value={"x": 0.0, "y": 1.0, "z": 0.0}, frames=75)
        await call_tool(DRIVE + "WaitFrames", frames=30)
        jump = await call_tool(DRIVE + "PressInput", action=roles["jump"])
        walked = await call_tool(DRIVE + "WaitForDrive", driveId=hold["driveId"])
        capture = await call_tool(CAPTURE + "WaitForCapture", runToken=token)
        await call_tool(CAMERA + "StopShot")
        return {"token": token, "clear": clear, "walked": walked, "jump": jump, "capture": capture}

    await run()

StageCamera returns one shot per player it films for; subjectPlayer frames that player's own pawn, which a class
alone cannot pick out once bots or other players share it. It places the lens but does not aim it: the lens looks
the way the subject faces, so the zero-arc OrbitSubject above is what turns it onto the subject. The offset is in
the actor's frame (x forward, y right, z up); with socketName it is in that socket's or bone's own frame instead
(a character's mesh is usually turned 90 degrees), so to film a socket, place the lens with OrbitSubject. Its
rotation turns the lens from the way the subject faces without moving it; give all three axes as named keys,
never a list: {"pitch": -10.0, "yaw": 0.0, "roll": 0.0} looks slightly down.

StartCapture returns the run token itself, a plain integer, not an object: keep it for WaitForCapture, whose
result (like Capture's) holds the run's files. If it is lost, WaitForCapture with no runToken waits on the run in
flight (else the last one delivered), and GetCaptureStatus gives ActiveRunToken and LastResult. A StartCapture made
before the previous run finishes (filming, or still writing its files) is refused. WaitForCapture waits at most
maxWaitSeconds (default 60, up to 240): a run still filming, composing or encoding then comes back with bStillRunning
true, StillRunningState and no files, which is not a failure -- check bStillRunning before reading the files, and
call WaitForCapture again with the same runToken (another agent's run may be the one in flight without it). A
WorldTime take films about 4 frames a second, so a long one outlasts a wait. A capture first discards warm-up
frames, so wait until GetCaptureStatus's bWarmingUp is false before driving the moment you film, as the script does.

Drives start on the next world tick and return at once; WaitForDrive, WaitFrames and WaitWorldSeconds
count frames or world time, never the wall clock (WaitWorldSeconds gives up on a world clock stopped for 10 s).
A budget of F frames covers exactly F ticks, and a drive's input frames are StartFrame+1..EndFrame
-- the same counter as a manifest row's engine_frame, so join on it. Input is released on its budget, by
ReleaseInputs, and when play ends. An action is held by one
drive per player at a time; to overlap inputs, start a long HoldInput and drive other actions inside it, or
name several in one DriveInputs call. To change a held input (steer, or hold it longer), drive it again: the
new drive takes it over with its own value and budget, without a release, and the old drive's result notes
the handover (it completes then, or once its other inputs end). When the old input was already queued for the
next tick, that tick still carries the old value, and the new drive's notes say so. A one-frame press or a jump
on a held input is still refused. In a multi-client session every drive and camera tool takes players
(ListPlayers lists the numbers), and DriveInputs' playerInputs drives each player with its own inputs on
the same frame.

To point the view at something (another player's pawn, a prop, a spot), use AimAt(actor="BP_Enemy_C_1") or
AimAt(location={"x": 0.0, "y": 0.0, "z": 100.0}) rather than guess look values, whose scale and sign differ
per project: it drives the look role (or a legacy look's mouse keys) each tick, measures how far the view
turned and adapts, never setting the control rotation, until within tolerance (1 degree by default) or out
of frames (120), which fails it. WaitForDrive's aimErrorDegrees is the angle left, and its notes give the
degrees per unit of look it measured, which is how far a HoldInput look turns. An actor is named in the
aiming player's own world and aimed at the middle of its root shape (a character's capsule), led as it moves;
pass action when the look role is ambiguous.

To walk a character somewhere, DriveAlongPath(points=[{"location": {"x": 1200.0, "y": 0.0, "z": 0.0}}, ...]) steers
the move role every tick; WaitForDrive completes on arrival, or fails with a stall report naming what stopped it (a
blocker taller than the step height and the height of its top, no progress, off the path, moved by something
else). It never jumps or assists, and it arrives once it will stop inside the last point. Points are WORLD coordinates
at FEET height (NavMeshToolset's FindPath gives such points); a level placed turned or moved needs its points
transformed first. Speed 1 runs and less walks; to sprint or crouch while it walks, HoldInput that action alongside
the route as a second drive. What the camera shows while it walks is the game's: its controller decides how the
view follows the pawn. Options look picks what the route does with the look input: Travel (the default) turns the
view toward where it walks, for following the walk from the player's own camera; Keep sends none, so the character
strafes or turns itself as the game makes it, for a fixed heading or a camera the game drives; Target holds the
view on lookTarget (an actor) or lookLocation, for staging a shot. GetRouteStatus(driveId) shows the points reached
and the report, UpdateRoute replaces the points left, and playerRoutes walks several players on the same frame.

To put a player at a spot before a test, PlacePlayer(location={...}, rotation={...}) moves the pawn on the server and
completes once it has landed and its owning client agrees. Its location is the pawn's root, a character's capsule
centre, so give it a capsule's half height above the floor (route points are at feet height). The pawn may be moved
a little to fit (fitDistance and landedLocation say where it went); a spot it cannot fit near, and a player with
drives running, are refused. A move of only a client's copy is undone by its server, and BugItGo turns collision
off, which PlacePlayer does not turn back on.

Input a project still binds through legacy mappings (ListInputActions' legacyMappings, e.g. a look on Turn/LookUp
axes) or straight to keys (boundKeys) has no action to inject: HoldKey(key="MouseX", value=2.0, frames=30), or
{"key": "MouseX", "value": {"x": 2.0, "y": 0.0, "z": 0.0}} in DriveInputs, presses or moves the key itself
at the player controller, from the next tick, as its device would. Only what reads the player input sees it: the
console, UI widgets, CommonUI actions and viewport input handlers never do, so a menu a widget or a CommonUI action
opens (Escape in Lyra) stays shut, though one bound to the key through the player input opens; and a trigger bound as
a button through its threshold is not pressed by driving its axis key.
- A mouse axis value is a device delta the engine scales by its sensitivity, field of view and smoothing before the
  game's own rate, and smoothing carries a little of it past the release. Measure the turn a value gives (read
  DescribeViewTarget's controlForward before and after) rather than compute it. A gamepad stick key (Gamepad_RightX)
  gives a steadier legacy look, with no smoothing, though its dead zone and response curve still apply, so a small
  value can read 0. A driven gamepad key does not switch CommonUI or the engine's input device tracking to
  gamepad: CommonUI takes the device from Slate input, and the engine's tracking from Slate input and device
  connections; PlayCheck's input passes through neither, so prompts, glyphs and device settings that follow them
  stay on mouse and keyboard. To film CommonUI's gamepad prompts, lock its type first with
  CommonUIDebugging.CommonUIDebuggerSubsystem SetInputTypeLock (inputType Gamepad, a reason of your own so no
  other caller's lock is replaced), whose LocalPlayerIndex counts the session's local players from 0 and is not a
  player number. The lock switches CommonUI only: anything that follows the engine's input device tracking stays on
  mouse and keyboard. GetInputRoutingState shows the current type, and RemoveInputTypeLock with the same reason and
  LocalPlayerIndex undoes the lock.
- A driven button runs its debug exec bindings as a real one would (debugBindings lists them; Semicolon toggles
  the debug camera, which takes the player from its controller and fails every drive of it). The drive's notes
  name every binding on the key; which one runs depends on the modifiers held.
- Leave a frame between two presses of the same input, or the game reads one long press: WaitFrames 1 after
  WaitForDrive, 2 right after ReleaseInputs. A key, or an action whose input was still queued when it was released,
  is refused until the game has read the release, and the refusal says how many frames to wait. Two taps of a
  button that close can also read as a double click.
- A drive fails if something other than PlayCheck stops, restarts or changes what it holds (another input tool, a
  script, a window losing focus under a held button). Holding an action something else is injecting is refused,
  and so is driving a button something else holds down; a one-frame tap beside another tool's injection is
  allowed, except a press of a Boolean action that tool already presses. PlayCheck cannot stop another tool's
  injection, and ReleaseInputs ends only PlayCheck's own drives.
- Enhanced Input's own Input.+action console forcing is a list PlayCheck cannot see: it combines with whatever a
  drive holds. A button forced with Input.+key reads as held down, so driving it is refused, and Input.-key flushes
  every held key, failing a held PlayCheck button.
- Every drive's start and its WaitForDrive result carry notes on what its input did that a real player's would
  not, or beyond what was asked: a UI-only input mode, a debug binding, a key mapped to an action the same drive
  injects, interference found as it ended. A drive that fails or is cancelled carries them in its error. Read them.
- WaitForDrive's playerBlockedFrames counts the ticks a drive's input reached the game while the player's input mode
  (UI only, or a CommonUI menu that holds the cursor) or game viewport kept a real player's out, and a capture
  manifest's drives rows record it. Above 0, whatever the game did with that input, no player could have given it.
- A drive drives the pawn its player possesses when it starts, and fails if the game replaces that pawn mid-drive
  (a respawn, a pawn swap). After a swap, start a new drive; the player a drive call returns names the pawn it drives.
- Drive ids restart at 1 when the editor restarts: wait only on ids returned since it started.
- A budget holds at most 120 world seconds or 7200 frames. For longer, drive the input again before the budget
  ends: the new drive takes it over with no release between.
A pawn with no actions, legacy mappings or bound keys needs DriveDirect, which bypasses the project's bindings.

PlayCheck shows the input it sends on three surfaces, each switchable. The live display and the manifest record
are on by default; the burn-in into captured pixels is off, so footage people review carries no PlayCheck overlay:
- Live, in each driven player's own window (capture.InputDisplay; SetInputDisplay toggles it), with every action
  the player can trigger. A capture with bInputBurnIn shows and films it in every filmed window PlayCheck drives
  even with capture.InputDisplay 0, and there it lists only the inputs the capture has used so far; without it, only
  footage filmed off the screen (bShowUI, -game) shows it, as the window does. Controls are labelled with the
  action's own name. A driven key lights the actions it reaches, captioned with the key (Move with W, Look
  Mouse with Mouse X); a key that reaches no action shows on its own.
- Burned into the frames of a Fixed or Dilation capture filmed with capture.GpuRecorder 0 (capture setting
  bInputBurnIn): only the inputs the capture used. Each client manifest's input_burn_in_status is ok, partial
  (some frames failed to stamp and lack it), skipped:off, skipped:realtime (the live display is in the footage
  instead), skipped:no_input (nobody drove that player), skipped:gpu_recorder (a capture.GpuRecorder 1 run, the
  default, which films the live display as Realtime does), skipped:no_renderer or skipped:aborted.
- In manifest.json (capture setting bInputData): each frame_timings[] row has input_held, input_events
  (between true = it happened on an unsaved engine frame and is shown on the next saved row) and
  input_unregistered (the game did not register an action PlayCheck sent; the drive still ran, and its result's
  UnregisteredFrames counts it -- keys and DriveDirect have no game reading, so they always count 0). The top-level
  input.events list jumps straight to the frames where inputs changed. Realtime rows carry null input fields,
  but with bInputData on, mp4_frames.jsonl carries the input state of each mp4 frame whose engine_frame is
  known; its input fields are null otherwise, which means no data, not no input.
  The top-level input.inputs lists what PlayCheck sent, and a key's reaches gives the actions it feeds ({input, path}).

## Pick the pacing
Set pacing ("WorldTime" or "Realtime") and fps (default 30). WorldTime is what this page calls Fixed, with
fps for FixedFps; Realtime is Realtime, with fps for RecordFps. The manifest's pacing is world_time or realtime;
timing_mode still names fixed, dilation or realtime. WorldTime is refused while a custom time step paces the
engine (a Movie Render Queue render, a project time step) or t.OverrideFPS is set. The timing setting is deprecated and read only
without pacing; for Dilation's Slomo, set pacing Realtime and slow the world with SetTimeDilation about 2 s
before the capture (a network client slows only once its server's value reaches it).
- Fixed: the sim advances exactly 1/FixedFps per frame, so Seconds=4 is exactly 120 frames at 30. Use it
  for anything animated or timed. It takes far longer than it films (about 0.25 s of wall clock a frame), so
  never sleep on the wall clock (asyncio.sleep, time.sleep) between a take's steps: they all land in its first
  frames. Wait with WaitWorldSeconds or WaitFrames, and start, drive and stop a take in one script, since the
  world keeps running between separate tool calls. UI animated on Slate's wall-clock delta rather than the world's
  (some UMG animations and springs) runs at wall-clock pace under Fixed and can jump or blow up: film it with
  Realtime.
- Dilation (default): screenshots at the world's own pace (slowed only by Slomo below 1) with an irregular
  cadence; never judge animation with it.
- Realtime: encoded live backbuffer (in hardware, or in software with mp4_codec_used vp9); the only
  mode that shows TAA/TSR, GPU particles, motion blur and auto-exposure. Players are filmed on the same engine
  frames, each at the wall clock it began at, so their mp4_frames.jsonl rows join by engine_frame; a frame one
  player's recorder lost has no row there.
  A Realtime player whose mp4 came out ok normally also has mp4_frames.jsonl in its folder; go by the manifest's
  mp4_frames_path (result Mp4FramesPath, in Clients[k] when several players were filmed), which is null when
  there is none. One JSON object per mp4 frame, line k from 0 (each line carries its mp4_frame): its time and
  duration in the mp4, engine_frame, wall_clock_time, clocks, camera and input state (with bInputData).
  Realtime films only as fast as the editor renders: the manifest's realtime_delivered_fps is what the mp4
  actually averaged, and a capture well below RecordFps logs a warning (other editors sharing the GPU, most
  often, or a limit listed in frame_limits_held). Then short events can fall between frames; use Fixed or
  Dilation, whose frames don't depend on it.
Lighting is settled for you (bSettleLighting, default true): StartSession settles before it returns, and a capture
  whose worlds took in new content since (a level streamed in) settles again in its warm-up, so frame 0 is
  converged. Frames filmed while lighting re-settled mid-capture (a level streamed in, a client left Headless)
  carry "lighting_unsettled" in frame_timings[]; judge lighting from the other frames. Warm-up: WarmupFrames 0
  starts filming at once on settled lighting; a capture at a Resolution other than the viewport's size discards 8
  frames while the resized view's history settles (film at the viewport's own size, or open the window at the
  capture's size, to avoid it), and one that settles lighting discards that settle's frames (Realtime starts recording
  once it ends instead). GetCaptureStatus shows bWarmingUp and the WarmupFrames used; manifest.json records
  warmup_frames_requested and warmup_frames. Add
  WarmupFrames (8-16) only for other temporal history (TSR after a camera cut). One capture at a time.
  bLightingRecipeSuppressed (manifest lighting_recipe_suppressed) true: the GPU ran out of video memory this play
  session, so settles no longer force convergence and early frames may look washed out; free video memory.

## One still: Screenshot
For a look at what a player sees right now, call Screenshot(tag, players, bShowUI) rather than SceneCaptureToolset:
it copies the frame the player's own window drew (the temporal history, post process and exposure the player saw)
at full size and never stalls the game, so use it freely mid-drive and while a capture films. Several players in
one call are each read at their own next draw, so their engine frames can differ. SceneCaptureToolset's
CaptureGameViewport flushes the renderer for every image, and its Capture renders a separate view with no history,
scaled down.
- bShowUI false: the viewport as rendered, no UMG or debug text. True: as its window showed it, UI included.
- During a capture, a screenshot's frame is the frame_timings[] row with its engineFrame; on Realtime, the first
  mp4_frames.jsonl line whose engine_frame is at or after it. A capture resizes the viewport it films, so a
  bShowUI false screenshot taken meanwhile has the capture's Resolution.
- ScreenshotRenderTarget(tag, renderTarget) reads a loaded UTextureRenderTarget2D the same way, at its own size.
Keep SceneCaptureToolset for what this does not do: renderer diagnostic views (view modes, GBuffer, Nanite and
virtual shadow map visualizations), annotations, and editor viewports.

## Stills from a finished run: ExtractStills, MakeContactSheet
A capture writes its mp4 and manifest.json (and mp4_frames.jsonl) and no picture; only a run that wrote a PNG a
frame (capture.GpuRecorder 0, or a machine without Media Foundation) and whose mp4 is not ok keeps its frame PNGs.
Ask for the pictures you need:
- ExtractStills(run, player, frames | times | every with fromSeconds..toSeconds) writes PNGs under <run>/stills;
  MakeContactSheet(run, player, columns, rows, fromSeconds, toSeconds) writes one labelled sheet of a time range.
  Both take a run folder, a client_<N> folder or an .mp4, one player a call, any timing mode, with no game running.
  Each still and tile carries its frame's row (mp4Frame, engineFrame, the clocks, the whole row as JSON).
  A time read off a sheet label, given back in times, names that label's frame.
- Both tools use Windows Media Foundation. For software recordings (mp4_codec_used vp9), the machine extracting
  stills needs a VP9 decoder available to Media Foundation. Recording itself uses libvpx.
- H.264 and VP9 are lossy with colour at half resolution (4:2:0). Judge what happened from them, never
  compare them pixel for pixel or read an exact colour. Exact pixels: Screenshot while the game runs.
- With an ok mp4 the manifest's frames[] is empty and frame_timings[] has a row per frame (its file names no file on disk, its
  mp4_frame the frame of the mp4; a Realtime run has no rows, read mp4_frames.jsonl).
- The console variable capture.GpuRecorder (default 1; manifest gpu_recorder) films a Fixed or Dilation capture
  through the recorder Realtime uses. With 0 it saves a PNG per frame, encodes the mp4 from them and deletes
  them once the mp4 is ok.

## Read the result cheapest first, and stop when answered
1. manifest.json (text, no image cost): frame_timings[] rows carry engine_frame, world_time_seconds,
   camera_location_uu and subject_distance_uu; a row of -1 sentinels is a frame the play viewport did not draw.
   On Realtime, read a time range of mp4_frames.jsonl with offset/limit before decoding the mp4. Lines come
   at most RecordFps a second, each on a frame the game drew, so line N sits at N / RecordFps seconds or later;
   go by mp4_time_seconds. An engine frame between two lines has none: a moment's line is the first whose
   engine_frame is at or after it, and joins a drive, an input event or a PlayCheckScene recording on it.
   The result's LogErrorCount, LogScriptErrorCount and LogTopMessages (manifest.json log_summary) say whether
   the game logged errors or threw Blueprint exceptions while filming, in every PIE client and the server alike
   (a script exception's top message carries its CallStack): check them before judging the footage.
   For every line the game logged, at the frame it was logged, run a scene recording around the capture
   (SceneQueryToolset StartSceneRecording before StartCapture, StopSceneRecording once WaitForCapture has returned the
   finished run, not bStillRunning) and read GetRecordedLogs or its JSON Lines file, rather than the editor log: its
   frames are engine_frame.
2. MakeContactSheet over the whole run, read with GetCaptureImage: one image for the whole shot. Most reviews
   end here.
3. Only if a tile looks wrong: a sheet of that stretch (fromSeconds..toSeconds).
4. Then single frames with ExtractStills. Keep a request to 20 images or fewer.

## Judge it
"It moved" is not "the shot is right". Check facing against travel against lens: a subject can walk
backwards into the camera, or run off the stage and fall, and both pass a displacement check. Check Z on
its own for falls, subject_distance_uu for a collapsed lens, and the tiles for pose, contact and timing.
Use Label to tell a before run from an after run, and compare a sheet of each.
When planning a check, and before calling one passed, load the gameplay check hygiene skill
(ToolsetRegistry.AgentSkillToolset GetSkills skill://PlayCheck/playcheck-hygiene): a check counts
only once it can fail.
Before reporting a result, check what the capture holds, not what you asked for (with several players, the fields
below are in each client's manifest):
- Sound: captures have no game audio (manifest.json audio_capture is not_implemented). Never hand one over as a
  demo with sound, and say a sound change was not heard.
- Pace: quote the manifest's timing_mode and, on Realtime, realtime_delivered_fps, not the settings you passed.
  frame_limits_held, when not empty, names each frame-rate limit the console held (t.MaxFPS typed in the console)
  with its value when first found; from then on the capture left it to the console, so a later console change to it
  is not recorded. Such a limit can explain a low realtime_delivered_fps.
- Angle: name a view (side, front, close) only after looking at a frame. A zero-arc orbit holds one bearing while
  the subject turns, so a side view can become front and back.
- Small text and timers: read them on a full frame, not a sheet tile, where digits blur (00:56 can read 00:00).
- Errors: log_summary counts what was logged from StartCapture until filming ended, not the whole session; say which.
- Player and world: manifest.json's filmed_player names the player and world filmed; check they are the ones tested.

## Stage deliberately
- Pick a clean map: on the third-person template use /Engine/Maps/Templates/Template_Default. When the question is
  how something looks in the real level, stage a camera in that level rather than film a test level.
- Look before filming: a short Fixed capture (seconds=0.2) shows the framing. StageCamera does not avoid walls, so an
  offset that puts the lens inside geometry films the wall; GetShotDiagnostics' in-frame test cannot see one in the
  way either. Pull the lens in, or check what is near first (GetSceneSnapshot).
- Frame against a clean background: move the lens rather than accept clutter behind an effect (a bright prop behind an
  additive glow hides it).
- Frames are clean by default, for the people who review the mp4: manifest.json holds every frame's clocks, camera
  and inputs. For a take you read yourself, pass {"bInputBurnIn": true} to film the inputs too; leave it off in
  footage meant for others.
- A first-person view is the player's own camera: film it with no StageCamera. A staged camera films the player
  as an observer: the player keeps its own view target, so its shots and throws still go where it aims, while the
  frame hides the pawn's owner-only meshes (a first-person weapon), draws its other first-person meshes without
  their field of view and scale, and shows the world-space body. StageCamera's hiddenOwnerOnly, firstPersonUnscaled
  and ownerNoSeeShown name them. An effect a game plays only on a first-person mesh shows where that mesh is; to
  see exactly what another player sees, film that player's view. UI pinned to the world (UMG markers, nameplates)
  stays placed for the player's own camera, so judge a staged shot without UI.
- FrameActor moves the view target itself, so the player's aim follows the framed actor.
- Move input is relative to the CONTROL rotation: choose the stick direction from where the lens is,
  never from a world axis. A look value is a per-frame delta, so its total turn is value x frames.
- Budget the path with MeasureClearRun before filming; a floor that ends is as bad as a wall.
- Keep an orbit an arc (60-90 degrees total), not a lap. A zero arc aims from a fixed bearing.
- Let exposure settle after staging (WaitWorldSeconds 1) before starting the capture.
- Hide on-screen debug text (SetScreenMessages false) unless you mean to film it.

## Pitfalls
- StartCapture is refused while the previous run is still finishing: WaitForCapture first (StopCapture ends one
  still filming).
- A capture cannot follow its player into another world. Map travel, servertravel, a match ending or Join/Leave
  replaces the filmed world, and the capture fails with world_teardown, keeping the mp4 of what it filmed until
  then (with capture.GpuRecorder 0, the frame PNGs). Film the new world with a new capture once the player has a pawn there again.
- Captures are 1920x1080 by default on every timing, whatever the window's size: the game renders at that size
  while it is filmed, and the frames hold the 3D view and HUD canvas but no UMG. Turn bShowUI on to see UMG and
  debug text; those frames are the viewport's on-screen size, which the monitor bounds (a window asked for larger
  is clamped to it, so UI at 3840x2160 needs a monitor that large). Pass Resolution only for another size or aspect,
  e.g. settings={"resolution": {"x": 2560, "y": 1440}}, or {"x": 0, "y": 0} for the viewport's own size.
  The result's FrameSize and FrameSource say what was filmed. A -game window is filmed at its own size.
- Drive and capture seconds differ: drive budgets are world seconds; Dilation and Realtime capture seconds
  are wall clock. Budget in frames under slow motion.
- Captures, drives and waits lift the editor's background throttle while they run; don't turn it off yourself.
- A staged shot's budget counts from StageCamera, not from the capture, and runs out between calls just as during
  one: stage just before capturing, with a budget covering what runs in between, or extend it with an amending
  call's frames or seconds. Once it has ended, SetLens, SetAspectConstraint, TrackSubject and OrbitSubject are
  refused until StageCamera arms another (GetShotStatus says whether one is armed).
- A staged shot still ends on its budget mid-capture, and the footage cuts away from it: budget the shot past the
  capture's end. The result's Clients[k].ShotsEnded and manifest.json's shots_ended name the first frame after it,
  empty when only a Realtime run's mp4 holds footage after it, the player saved no frame, or a pause held the camera.
  On Realtime, first_mp4_frame_after (FirstMp4FrameAfter) names the first mp4 frame after it: its line in
  mp4_frames.jsonl; null (-1) when the run wrote no index, no later mp4 frame has a known engine_frame (usually
  because the mp4 ended first), or a pause held the camera.
- Input still held after 7200 frames and 240 real seconds is released, and its WaitForDrive fails. A WaitWorldSeconds
  whose world clock stands still for 10 wall seconds (play paused, or the world stopped ticking) fails; wait in
  frames while paused. A modal dialog holds the editor, and every wait with it, until it closes.
- mp4_status failed fails the capture when it leaves a filmed player no footage, as it does on the recorder and
  in Realtime (no_frames_delivered; realtime_encoder_failed on a Realtime run of several players);
  manifest.json's mp4_error says why.
  A Realtime mp4 that skipped frames while the filmed window was another size, or before its first keyframe, stays ok;
  mp4_note says how many.
  Each Realtime manifest also counts realtime_encoder_dropped_frames (frames the encoder lost; the mp4 lacks them)
  and realtime_encoder_fence_timeouts (frames encoded before their copy was seen complete; each may show part of
  an earlier frame). A few rarely matter; judge from the footage around them. With no hardware encoder the mp4 is
  encoded in software (mp4_codec_used vp9) and frames it could not keep up with count as dropped.
  A Fixed or Dilation manifest counts capture_readback_waits (frames that waited for the GPU to hand back an earlier
  frame: the run only took longer), capture_readback_longest_wait_ms, and capture_readback_dropped (frames lost,
  listed in missing_frames: still no room after waiting, which counts as a wait too, or every slot held by frames a
  minimized or hidden show-UI window never presented). A run aborted mid-capture lists the frames still being read
  back in missing_frames.
- After a crash during live encoding, run `RealtimeRecorder.Recover "<path to tag.mp4.partial>"` in the editor
  console to keep complete fragments. Pass the recovered <tag>.mp4 directly to the tools if there is no manifest.
  A crash before the first complete fragment may leave no footage. With capture.GpuRecorder 0, Fixed and Dilation
  encode after filming, so a crash while filming leaves only frames.
- A frame an editor viewport drew instead of the game is dropped and listed in missing_frames. A run that ends with
  no frames (and, for Realtime, no mp4) fails with no_frames_delivered: start play first, and stop no sooner than the
  first frame.
- A failed run's FailureCause (manifest failure_cause, and each Clients[k]'s) says why in words: the frames lost by
  reason and the earliest one, a window that never presented and where it was, an RHI that draws nothing. Compare
  FailureReason, read FailureCause. Any run that lost requested frames, failed or not, counts them by reason
  in MissingFrameReasons (manifest missing_frame_reasons): not_drawn, readback_slot, readback_empty, readback_failed,
  unconverted_format, png_write_failed. A Realtime run requests no frames.
- People can do the same from the console: capture.start/stop/status and camera.stage/track/orbit/lens/stop.

## The editor around it
- Agents sharing one editor share its one play session, so always name yourself: call GetSessionStatus before
  StartSession, pass StartSession an owner (options {"owner": "<your task or session>"}) and StopSession the same
  owner. Another caller's StopSession is then refused, naming you and when you started, and their StartSession is
  refused while yours runs. GetSessionStatus says whose a session is (Owner, bOwnerNamed, StartedUtc,
  SecondsSinceStart) and where it is (None, Queued, Starting, Running, Stopping). Protection holds only for a named
  owner: StopSession ends an unowned session, or one the editor's Play button started, for anyone. Leave a session
  you did not start running unless asked; when another owner's session is in your way, wait for it, and pass bForce
  only when its owner has clearly left it or the user asked you to end it.
- Toolset names are exact: use the five named at the top, and look any other up with list_toolsets rather than
  guess one.
- execute_python runs a script with no top-level await inside one undo transaction, so give a script that changes
  the play world a top-level await (the shot script's await run() is one). The editor puts no time limit on a call,
  but your client may: split work between takes, or start a capture and its drives in one call and WaitForCapture
  in the next (set its maxWaitSeconds below your client's own limit; the default is 60), but never split a take's own
  steps.
- During play, unreal.EditorAssetLibrary and EditorAssetSubsystem calls such as does_asset_exist and save_asset
  return false and log "The Editor is currently in a play mode": check or save assets while nothing plays (stop
  only a session you started), and never read that false as missing.
- BugItGo turns ghost mode on as it moves the player (no collision, flying): run Walk after it when collision matters,
  or place the player with PlacePlayer instead.
- Before writing a probe of your own, see whether a read tool answers it: PlayCheckSceneToolset.SceneQueryToolset
  CompareWorlds (the server and every client in one frame), CommonUIDebugging.CommonUIDebuggerSubsystem (focus, input
  routing, action bindings), GASToolsets.AbilitySystemInspectorToolset (attributes, effects, abilities, tags), and the
  Unreal Insights MCP server for traces.
- For multi-client, late-join or map-travel tests that must repeat reliably, write a Modular Test Framework test
  rather than scripting play by hand: ModularTestToolset.ModularTestToolset CreateTest writes a stub to fill in and
  RefreshTests loads it, then AutomationTestToolset.AutomationTestToolset DiscoverTests (bForceRediscover true once
  the list is already loaded) and RunTestsByFilter run it;
  ModularTestToolset's GetRunState shows a run that looks stuck. The ModularTestFramework and
  ModularTestRunnerEditor plugins are off by default (a project may enable them; enabling needs an editor
  restart, so ask).

## Several players (multi-client PIE)
Call ListPlayers first. A player is the number in its PIE window title: Client 2 is 2, and 0 is the dedicated
server or the listen host. Numbers are names, not positions: they can skip (a session with several servers does),
so never count. Camera and drive tools take Players and a capture takes Settings.Players; an empty list means
the first client (the playing host, player 0, in a Listen Server session), and results name the player used and
the other live players. PlayCheck only ever acts on the players a call names, so a person playing client 1 or
game code driving client 4 is left alone.
- Bots: a project's bots are pawns its AI controllers possess, on the server. Drives play only the players
  ListPlayers lists, through their own input, so they never steer a bot (ResolveSubject reports a bot's pawn as
  no player's). Move bots with the project's own tools, and don't drive a player that bot code also steers: the
  drive fails once something else changes its input or its pawn. AimAt, FrameActor, StageCamera's nameFilter and
  the scene queries still take a bot's name. For a bot's history, run StartSceneRecording in the world its logic
  runs in (world server under multiplayer PIE) with classes set to its pawn class, properties such as
  Controller.<name> for its controller's state (clients never receive it), and logCategories for its logging.
- Same frame: to start drives on several players together, use one DriveInputs call with playerInputs, one entry
  per player with its own inputs. Separate calls in one script usually land on the same frame, but not always:
  compare their StartFrame.
- When ListInputActions says a role is ambiguous, pass the input action's path instead of the role.
- StageCamera with subjectPlayer frames that player's pawn as each filming client sees it and returns one shot per
  filming player. A class-only subject is ambiguous once several characters exist, and each client names its actors
  itself, so one name can be a different character in each view. ResolveSubject with the same players and subject
  reports each player's match and its pawnOfPlayer: check it before filming.
- Capture with players [2, 3] writes client_2/ and client_3/ under one run, with a multi_client manifest.json at the
  top and nothing else. MakeContactSheet on the run folder draws the clients side by side, each row one moment
  (it needs every client's mp4; with one missing, give it a client_<N> folder);
  then drill into the result's Clients[k] exactly like a single run. The run's own Mp4Path is empty and its
  Mp4Status is that of the first client whose mp4 is not ok; each one's own Mp4Status, Mp4Error or FailureCause says why.
- SetRenderMode Full, Light or Headless per player. Light turns Lumen and virtual-shadow-map caching off and caps
  the render width: still filmable and much cheaper. Headless keeps simulating, animating and taking input but
  draws no world, so it cannot be filmed: switch it to Light first. A game's loading screen may hold a Headless
  client until the loading screen's own timeout. Measured on a 10 GB GPU, Light saved about 800 MB of video memory
  per client and Headless about 1 GB. A smaller window cuts Light's resolution cost but is not guaranteed to cut
  scene-texture memory.
- Realtime films each player through its own encoder, capped by capture.RealtimeMaxEncoders, default 8:
  a run naming more players is refused. Fixed, and Dilation with Slomo below 1, slow every client, which also
  compresses network lag; the manifest records the network emulation profile.
- StartSession opens the whole session in one call, each client's render mode and window set before its first
  frame (a Headless client's window starts minimized). It fails, naming both modes, when the game forces a
  different net mode for the map. options.gameMode (a class path) replaces the map's game mode until the first
  travel. ArrangeWindows moves windows live; windows are never closed.
- AddClient joins one more client to the running session (not Standalone, and not while a capture films), with
  its own render mode and window; the result's addedPlayer is its number, the next one after every client so far.
  A capture cannot start until it completes.
- RemoveClient takes one client out as a player quitting does, while the server and the other clients play on. Its
  drives are cancelled, and a capture filming it ends with world_teardown, so film the departure from another player.
  Its window stays open: the client plays on its own in the game's default map under the same number (ListPlayers
  role Standalone), and a returning player joins through AddClient under the next number. There is no
  dropped-connection mode: in one process the engine reports a client's lost connection to every game mode, and
  AGameMode aborts the server's match on it. The listen host and the dedicated server cannot be removed; StopSession
  ends all.

Worked layout: one large window and a strip of small ones on the editor's monitor, in an execute_python script.
A rect's x and y are the window's corner; its width and height are the viewport's on-screen size, which a bShowUI
capture films (others film at their Resolution).

    SESSION = "PlayCheckToolset.PlayCheckSessionToolset."

    async def lay_out():
        desktop = await call_tool(SESSION + "DescribeDesktop")
        monitor = desktop["monitors"][max(desktop["editorMonitor"], 0)]
        left, top = monitor["workAreaPosition"]["x"], monitor["workAreaPosition"]["y"]
        width, height = monitor["workAreaSize"]["x"], monitor["workAreaSize"]["y"]
        chrome = 80  # title bar and borders around each viewport
        big_height = min(int(width * 0.6) * 9 // 16, height - chrome)
        clients = [{"player": 1, "renderMode": "Full", "window": {"x": left, "y": top, "width": big_height * 16 // 9, "height": big_height}}]
        slot = height // 4
        for index, player in enumerate([2, 3, 4, 5]):
            small = {"x": left + int(width * 0.6) + 16, "y": top + index * slot, "width": (slot - chrome) * 16 // 9, "height": slot - chrome}
            clients.append({"player": player, "renderMode": "Light", "window": small})
        clients += [{"player": player, "renderMode": "Headless"} for player in [6, 7, 8]]
        session = await call_tool(SESSION + "StartSession", options={"numClients": 8, "netMode": "PlayAsClient", "clients": clients, "owner": "layout check"})
        # ... stage, drive and film by player number here ...
        await call_tool(SESSION + "StopSession", owner="layout check")
        return session

    await lay_out()
