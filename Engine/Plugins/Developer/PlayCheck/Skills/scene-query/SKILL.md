---
name: scene-query
description: "Use to list actors near or around the player in the running game, and to find out where things are and how they moved: what is near, ahead, behind or above, how far away something is, which actors match a class, tag or name, game values such as health next to positions, what is moving and when something happened. Also traces: what a line hits, line of sight and cover, what is under an actor (grounded, height, slope) and who is inside a radius, such as a blast. Under multiplayer PIE, compares the host and every client: the same actor's values (material colours included) on each machine, and the effects each one played. Reads the live PIE, -game or server world, without screenshots or hand-written world queries or traces."
---

# Scene query: read the world as data

PlayCheckSceneToolset.SceneQueryToolset.GetSceneSnapshot lists the actors around a subject. It changes nothing,
so call it as often as you like. Every actor carries an Actor reference you can pass to tools that take an actor.

## Ask small, then narrow
1. Summary first (the default): counts by kind, class, direction and distance band, and the 10 nearest actors
   with Distance, Bearing, Direction and HeightDelta. Most "what is near the player" questions end here.
2. Standard for rotation, size, velocity, tags, owner, attachment, pawn and network facts, narrowed with Radius,
   Classes, Tags or NamePattern so the list stays short.
3. Full only for the one or two actors you need components, physics and collision for.
Stats.bTruncated says when MaxActors cut the list.

## Read it right
- Whole centimetres and degrees; times in milliseconds.
- Bearing is from the subject's facing, positive to the right; Direction is the same as a sector (Ahead,
  AheadRight, Right, BehindRight, Behind, BehindLeft, Left, AheadLeft). The pawn's body facing is the default;
  BearingFromView uses where the player is looking instead.
- Distance is pivot to pivot. Standard.BoundsDistance is to the nearest point of the actor's bounds, and is what
  Radius filters and the list is sorted by, so the floor under the player and a wall beside them come first.
- HeightDelta is the actor's pivot Z minus the subject's; positive is above.
- Name is the actor's label; Id is its object name when that differs. PlayCheck's camera and drive tools match
  object names: pass Id to StageCamera's NameFilter or FrameActor.
- Lights, volumes, sky, fog and system actors are left out unless IncludeEnvironment is true.
- NamePattern is a case-insensitive substring, or a regular expression between slashes (/^Crate_/).

## Subjects and worlds
- Subject: player (default), player:N (the Nth player controller in that world), camera, point:X,Y,Z[,Yaw],
  none, or an actor's label or name.
- World: empty picks the play world with a local player (a client under multiplayer PIE). Use server, client or
  pie:N (ListSceneWorlds shows them) to read one process; CompareWorlds reads them all at once (see Per machine).
- Cooked clients and servers have the same snapshot through the console command scene.snapshot, which writes a
  file under Saved/PlayCheck/Scene/ and logs its path after '[PlayCheckScene] snapshot_file='.

## Game state: Properties
Pass Properties to read game values next to each actor's position, by name or path: Health, a Blueprint
variable such as TotalDamage, HealthComponent.Health, Ammo[0]. Values come back as text in each actor's
Properties, in Unreal's own text form: 100.000000, True, an enum's name, an object's path (None when empty).
An actor without one leaves it out, and PropertiesNotFound lists names no actor has (check spelling); it is empty
when every name was found. The subject is never in the actor list: its own values are in Subject.Properties, so
the default Subject (player) with Properties reads the player's pawn.
Material values: Materials[N] on a mesh component is the material its slot N renders with (its path tells a
dynamic instance from the asset), and a name after it is that material's parameter as it renders:
Mesh.Materials[0].Paint Tint reads a colour as (R=,G=,B=,A=), a scalar as a number, a texture as its path; the
instance's own value, else its parent's, else the material's default. Spaces in parameter names are fine. Only
the material's own parameters: not ones inside a material layer or blend. A widget component renders with its own
dynamic instance, which Materials[N] does not reach.
IncludeEffects adds the effects (Niagara and Cascade systems) playing now, with a count per asset, including the
ones spawned at a location, which belong to no actor and are in no actor list.

## Per machine: compare worlds
Under multiplayer PIE the host and each client are worlds of one process (with Run Under One Process on, the
default; a client in a process of its own is not there to read). CompareWorlds reads them all in one call
(Worlds to pick some) and matches each actor's copies by network id when replicated and by level path when placed
in the level, never by name: names differ between worlds. Per actor: each world's name, location, role and the
Properties you ask for, DifferingProperties, and MissingFrom for worlds that lack it (not replicated yet, not
relevant there, or never spawned there; a level instance loaded at run time without a set name can be named
differently in each world). An actor only one world spawned for itself is listed with that world
alone (key local:); two of one class on a client where the server has one is a local copy beside the replicated
one, and ClassCountsDiffer shows it. Differing actors come first; OnlyDifferences lists just them.
- A colour wrong on one machine: CompareWorlds with Classes set to the pawn class and
  Properties=[Mesh.Materials[0].Paint Tint, ...]; every pawn's value on every machine, the host's own view too.
- An effect played twice: Counts[].EffectsByAsset and EffectCountsDiffer compare the effects playing now. A
  one-shot effect is often over by the time you ask, so for a shot or explosion record every world first
  (StartSceneRecording with World=server and World=pie:N; effects are recorded by default), make it happen, then
  GetRecordedEffects on each world over its frames: CountsByAsset is how many each machine played. Effects are
  checked every tick whatever EveryNFrames is, so one that played for a single frame counts too; one that starts
  and finishes inside one tick is never seen playing, so is not counted. A dedicated
  server never plays effects; a listen-server host does.
- Material parameter collections are per world too: Collections on CompareWorlds, or GetMaterialCollection.
Cooked builds: scene.compare and scene.collection on the console.

## Traces: what is hit, seen, underneath and inside
Four queries answer collision questions in one call each; use them instead of writing line traces in Python. They
change nothing, take the same subjects and World as snapshots, and leave From's or Center's own actor out.
- TraceScene: what a line, or a sphere with Radius, hits, nearest first: actor, component, point, normal, distance,
  slope (0 floor, 90 wall) and physical material. No To traces along where From faces (player: from its eyes, along
  its aim; camera: the view), so From=player answers 'what is the player aiming at'. To an actor answers 'is
  anything in between': bReachedTarget, and the first hit with bBlocking says what. bAllHits lists everything
  along the path, through walls.
- CheckLineOfSight: from a point to every actor matching Classes, Tags or NamePattern, five rays each (bounds centre,
  top, bottom, both sides): bVisible, VisibleFraction (1 open, 0 fully covered, between partly covered),
  BlockedByName and BlockedAtDistance. For cover and 'who can see whom'. Other targets block too (a dummy in
  front of another hides it); pass bIgnoreOtherTargets when only walls and props count as cover.
- ProbeGround: under the player, a point, or every matching actor: HeightAboveGround from the actor's bottom (0
  resting, positive airborne, negative sunk in; a physics prop's own collision is dropped as it is turned, so a
  rolled ball is exact), bGrounded, SlopeDegrees, bWalkable and the ground's actor. For
  characters it adds MovementMode and bMovementOnGround, so 'says Walking but is 30 cm up' shows.
- OverlapScene: actors whose collision is inside a Sphere (Radius), Box (Extent) or Capsule, nearest bounds first.
  With bCheckLineOfSight each gets a Sight check from the centre, so a blast's reach is one call: Center at the
  explosion, Radius its damage radius, then compare each actor's Sight and BoundsDistance with the damage it took
  (with bIgnoreOtherTargets when the game's own cover check ignores characters).
Channel picks what blocks: Visibility by default; Pawn for what characters collide with, WorldStatic for level
geometry. Results describe the current frame (Time.Frame); for a moment in motion, such as a grenade mid-flight,
call them from the Python step that waits for that moment.

## Record, like video but data
StartSceneRecording samples every tracked actor's location, rotation and velocity after every world tick (about
0.1 ms a frame for 1000 moving actors), so it can stay on while you drive, play or capture. Add Properties to
record game values such as Health too; they are written when they change and appear in every frame read back.
GetRecordedFrames reads a window of frames with distance, bearing and direction from the subject; use
FromFrame/ToFrame, Every and NamePattern to find when something happened. Frame numbers are the same engine
frames as a PlayCheck capture manifest's engine_frame. Narrow what is tracked with Classes, Tags or NamePattern
on a busy level.

## Whole runs as files
Every recording also writes a JSON Lines file by default. StopSceneRecording returns its path in
Files.JsonLinesPath. Line 1 is the recording header; then each line is either {"event":"actorAdded"} /
{"event":"actorRemoved"}, {"event":"log","log":{...}}, {"event":"effectStarted"|"effectEnded",
"frame":N,"effect":{...}}, or a frame with frame, worldTimeMs,
serverWorldTimeMs and actors (id, name, location, rotation, velocity and speed (zero when still), properties,
distance, bearing, direction).
To check many frames, such as every frame of a throw or a fall, read this file with a short script rather than
paging through GetRecordedFrames.

## Logs on the timeline
A recording also captures the game's log lines (UE_LOG, Blueprint Print String; Log verbosity and above unless
LogVerbosity says otherwise) while it runs, with nothing to add to the game: each line carries the engine frame it
was logged in and that frame's world and server time (with EveryNFrames above 1, the next recorded frame's). So a
Blueprint's own prints, such as 'took 40 damage', join the recorded frame, and the PlayCheck capture frame, of the
same number. A Blueprint script exception is one entry (Kind BlueprintException) naming its Site, such as
BP_Door_C.Open, its ExceptionType and CallStack, in place of the LogScript and PIE lines the engine writes for it,
in PIE and -game alike: CategoryPattern=BlueprintException finds every one. GetRecordedLogs filters them by frame
range, category, message text and verbosity; the JSON Lines file holds them too. GetSceneTimeline merges several
recordings' lines (a server's and its clients') by server time. Filming with PlayCheck? Start a recording before
StartCapture and stop it after WaitForCapture: its frames and log lines use the capture manifest's engine_frame,
so each filmed frame has what the game logged and where everything was, without reading the editor log.
Print String and UE_LOG name an actor by its object name ([BP_Grenade_C_0]); the recording's actor table
(actorAdded events, Actors) gives each actor's ObjectName next to its Name, and NamePattern matches either.
On a very chatty game, pass StartSceneRecording bCaptureLogs false to turn it off, or narrow it with LogVerbosity
and LogCategories.

## CSV profiler rows on the timeline
A CSV profiler capture (csvprofile start; read with PerfToolset) counts its rows from 0, not by engine frame. To
put its rows on recorded frames, mark it: in one Python call, read the engine frame with
unreal.SystemLibrary.get_frame_count() and run a console command naming it, such as
unreal.SystemLibrary.execute_console_command(world, 'MARK_F%d' % frame). Every console command becomes a
'Cmd: MARK_F...' event in the CSV row current at that moment, so engine frame = row + (marked frame - its row).
Mark at the start and the end of the capture; both give the same offset unless rows were dropped.
Which row holds what: GameThreadTime and scoped stats (Exclusive/GameThread/TimerManager, where timer-driven
Blueprint events run) for a frame's world tick are in that frame's own row. Work done in your Python call, the
marker call included, runs after the frame is drawn and shows in the next row's GameThreadTime, so keep the marker
call light. FrameTime: Windows sets csv.MeasureFrameTimeAtEndFrame=0 (BaseWindowsEngine.ini), which puts frame N's
FrameTime in row N+1; set it to 1 while measuring to put it in row N, and restore it after.
Reading the file: columns are added as stats first appear, so early rows are shorter; the full header is the last
line starting with EVENTS. Each marker can appear twice in its row; that is the same command.

## Limits
Traces test collision, not pixels: something that blocks the Visibility channel can still be see-through on screen,
and a mesh with no collision is invisible to them. Use a capture frame or the camera toolset for what the player
actually sees, and NavMeshToolset for reachability.
