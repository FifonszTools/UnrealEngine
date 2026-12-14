---
name: kimodo
description: "Use when an AnimGenOffline character generates with the Kimodo pose generator: writing prompts that work with Kimodo, Kimodo quality and generator properties, Kimodo warning codes and limits, Kimodo settings and devices, and the Kimodo model state (loaded or not, on which device, unload, text encoder cache). Everything else is in the AnimGenOffline skill."
---

Read OVERVIEW, then only the part you need. Complete scripts and JSON shapes:
animgenoffline_agent.guide("section name", "Kimodo").

OVERVIEW
Kimodo is the default pose generator of AnimGenOffline, class
/Script/Kimodo.KimodoPoseGenerator: a motion diffusion model that turns text
prompts plus optional constraints (the path in Sequencer, target transforms,
full body and end effector targets) into motion at 30 frames per second. It
runs in a Python worker process that loads the model and a text encoder.
- A character added without favorite or mesh is the SOMA mesh soma_neutral
  that Kimodo generates on, not a character of the project. For a named
  character pass its favorite (list_character_favorites) and check
  skeletal_mesh of describe_character.
- kimodo.get_settings() nests the values: json.loads(...)["settings"][name].
- A strafe or glide in the motion numbers is real, see PROMPTS. A strafe or
  backward walk needs a straight path with a Direction, not a prompt alone.
- A close miss with the right inputs: one retry with another RandomSeed.
- Strengths: strong text to animation, full body target poses at given
  frames, end effector goals, target transforms as waypoints, paths (routes,
  turns, strafes) and prompts that switch over time. Prompt segments over
  10 s are split automatically. Limits: more than 20 keys per prompt
  segment in the full body channel or in one end effector channel degrade
  the quality and warn, counted per channel, target transforms unlimited.
  Fast paths can glide with default quality.
Parts: TWO SUBSYSTEMS, SHORTEST PATH, PROMPTS, LIMITS AND WARNING CODES,
QUALITY, FACING AND BONES, SETTINGS AND DEVICES, MODEL STATE, PROVE A DEVICE,
TIMINGS, GUIDE.

TWO SUBSYSTEMS, know which call lives where
    scripting = unreal.get_editor_subsystem(unreal.AnimGenOfflineScriptingSubsystem)
    kimodo = unreal.get_editor_subsystem(unreal.KimodoScriptingSubsystem)
- scripting: everything on a section. Characters, the prompt (its anim
  description), generator properties, targets, generating, warnings,
  verifying and exporting. See the AnimGenOffline skill (skill://AnimGenOffline/anim-gen-offline).
- kimodo: only the Kimodo settings and model, six functions without a
  section: get_settings, set_settings, get_model_status, load_model,
  unload_model, clear_text_encoder_cache.
Results are JSON text, so json.loads them. Invalid input raises and changes
nothing. Tools: AnimGenOffline.AnimGenOfflineScriptingSubsystem.<FunctionName>
and Kimodo.KimodoScriptingSubsystem.<FunctionName>.

SHORTEST PATH: one call creates the character, sets the prompt and generates
    import animgenoffline_agent
    report = await animgenoffline_agent.create_animation(
        "/Game/Folder/LS_Example", duration_seconds=5.0,
        pose_generator_class_path="/Script/Kimodo.KimodoPoseGenerator",
        texts=["A person walks forward."])
    {"section": report["section"], "warnings": report["warnings"],
     "generation": report["generation"]["sections"][0],
     "motion": report["motion"]}
create_animation sets Movement Source to GeneratedAnimation, so the prompt
moves the character. With Sequencer, a character without a path stays in
place whatever the prompt says. straight_speed adds a straight path. From
300 cm/s add generator_properties_json='{"QualityMode": "Override",
"CfgConstraintWeight": 1.0}' in the same call, the defaults can glide.

PROMPTS, on scripting
- scripting.set_anim_description(section, text): one prompt for the whole
  section. It wins over keys while set, an empty text clears it. texts of
  create_animation calls it, texts with text_frames calls the keyed one.
- scripting.set_anim_description_keys(section, frames, texts): the prompt
  switches at display rate frames inside the section, one text per frame, no
  empty text. It replaces all keys and clears a text that would hide them.
- Both return what scripting.get_anim_description(section) returns: source
  (text, keys or default), segments [{start_frame, end_frame_exclusive,
  text, num_model_frames, seconds}] exactly as the model gets them, keys,
  keys_ignored and warnings. Check source and segments after every change.
- Without text and keys Kimodo generates "Neutral Locomotion".
- Write plain English about ONE person, one short sentence and one action
  per segment: "A person walks forward.", "An old person shuffles forward.",
  "A person jumps on the spot.". Name the action, its direction and style.
  Case, extra spaces and the final period do not matter.
- A prompt describes its whole segment. Order actions in time with keys, not
  with "then" in one sentence. Every key starts a segment, also one with
  the same text. A segment over 10 s is split into equal parts (auto_split
  true, source_segment, source_key_index in segments): a long walk needs no
  extra keys, keys only choose where an action starts. Segments blend over
  the property TransitionFrames (default 5).
- Switch the prompt as rarely as possible. Prefer one text per section and
  key a new text only where the action really changes, after the previous
  one played out for a while: as a rule of thumb 3 s or more per segment,
  never under 1 s. Each segment is its own pass and the next one takes over
  its last 5 model frames plus 10 percent, so short segments give jerky
  transitions, and one shorter than that can fail the generation. Never
  key the prompt to hold a short pose, use a target. Kimodo guide, Prompt
  writing advice.
- Prompts are weak for exact poses and places. Where, when and how fast come
  from the movement functions, exact poses from the target functions.
- Fewer keys are often better: every key takes freedom from the model and
  too many give stiff, less natural motion, even below the key limit. Set
  the global direction (prompt, path or a few target transforms), key only
  what really matters. A hand or foot at a spot at a time with the rest of
  the pose less important: an end effector key, not a full body key. Other
  bones such as spine, head or arms that must hit targets too: a full body
  key. Kimodo guide, Skeleton and bone names.
- The verb must fit the path speed (walk, jog, run). A fast path can still
  glide: at 333 cm/s the defaults glided for 2 of 4 seeds. Read step_count
  and motion_warnings. On AnimGenOffline.PossibleGlide generate again with
  '{"QualityMode": "Override", "CfgConstraintWeight": 1.0}' (a real run for
  3 of 3 seeds), else another RandomSeed. Prompt wording did not help.
- A segment after a jump can move much slower than asked: check the travel
  of each segment, steer it with a path or target location keys.
- A path facing away from its travel makes Kimodo strafe, which the summary
  shows as right_distance and path_warnings as
  AnimGenOffline.PathFacingOffTravel. Fix the facing, do not explain it away.
- A strafe or a backward walk asked for: a prompt alone barely moved or
  turned toward its travel. Use create_animation with straight_speed and
  trajectory_properties_json='{"Direction": "Left"}' (Right, Backward) and
  check animgenoffline_agent.measure_facing(section) over the whole motion.
- Turns from target transforms: one key per corner overshot and spun. Key
  the turn about every half second with the yaw ramped, end the section at
  the last key, check facing against travel on the last leg (AnimGenOffline
  recipe targets_relative_route, which turns first, then walks the offset).
- A changed prompt marks the section outdated, so no force is needed.
- A miss: fix a wrong input first (path, targets, prompt, length). Inputs
  right and the motion close: set another RandomSeed once and generate again,
  a second retry only if the first got closer. Not NumVariations batches.

LIMITS AND WARNING CODES
The model samples at 30 fps whatever the display rate, frames you pass are
display rate frames. Every edit of a section (anim description, properties,
range, duration, targets) returns the section warnings, as do
get_generation_status and create_animation, each with code, message,
blocks_generation, channel and num_keys. Nothing raises: a blocking warning
makes the generation report say blocked.
- Kimodo.SectionTooShort, blocks: fewer than 2 model frames.
- Kimodo.SectionTooLong, blocks: more than 4096 model frames, about 136 s.
- Kimodo.VariationsReduced: NumVariations times the section frames exceed
  4096, so fewer variations are generated. Read num_variations in the report.
- Kimodo.AnimationTooLong: only if a prompt segment escapes the automatic
  split at 10 seconds.
- Kimodo.TooManyTargetPoses and Kimodo.TooManyEffectorTargets: more than 20
  keys of the full body target channel, or of any single end effector
  channel, in one prompt segment degrade the quality. Counted per channel
  and segment, never added up, never for the target transform channel.
  channel names the channel, num_keys its keys, the message the segment.
  Remove keys or move them into another segment.
- Kimodo.TargetsWithoutPostProcessing: target poses are only approximated
  while post processing is off, which quality Low does.

QUALITY and generator properties, on scripting
scripting.set_pose_generator_properties(section, json_text), or the same
JSON as generator_properties_json of create_animation, a mode and the values
it unlocks in ONE call. QualityMode is QualityLevel (default, the preset
drives the values) or Override, the custom mode. QualityLevel is Low (20
steps, no post processing, a fast preview), Medium (default) or High.
QualityMode Override unlocks DiffusionSteps (20 to 100), bPostProcessing,
RootMargin (METERS), bEnableCfg, CfgTextWeight and CfgConstraintWeight (0 to
5). Always editable: RandomSeed, NumVariations (1 to 8), TransitionFrames.

FACING AND BONES
An unrotated character faces world +Y (facing_yaw 90), so "walks forward"
travels along +Y: measure with forward_distance of the motion summary.
Effector bones are named like the effector (LeftHand, RightHand, LeftFoot,
RightFoot, Hips). Other bone names: the guide, or bone_names of
scripting.get_targets(section) for the character at hand.

SETTINGS AND DEVICES, on kimodo
kimodo.get_settings() returns settings (by property name), configured, info
and hugging_face_token_set. kimodo.set_settings(json_text) takes only the
names to change: ModelPlacement (Gpu, Cpu), TextEncoderPlacement (Gpu,
SystemRam, Cpu, needs ModelPlacement Gpu), TextEncoderPrecision (Nf4,
Full), bUnloadModelWhenIdle, IdleUnloadMinutes (refused while
bUnloadModelWhenIdle is false: send both in one call).
They are the per user editor preferences of the user and are saved at once:
change them only when the task asks for it, leave them in effect, and
report what you changed. Clamped numbers come back in clamped. A changed
idle setting reaches an idle running worker at once
(idle_settings_sent_to_worker).
- A placement or precision change stops EVERY inference worker, also those
  of other pose generators, and cancels EVERY queued and running generation.
  So do kimodo.unload_model, kimodo.clear_text_encoder_cache (unless the
  cache folder is missing or empty, then it stops nothing), and the same
  actions in the UI. A refused call changes and stops nothing.
- The Hugging Face token cannot be read or set by script, and set_settings
  refuses it. Never ask for it, print it or pass it. The user enters it in
  Editor Preferences, Plugins, Kimodo.

MODEL STATE, on kimodo
    status = json.loads(kimodo.get_model_status())
Every value is reported by the worker itself. Nothing is inferred from memory
numbers or timing, so never decide from vram_bytes. The call starts nothing.
After a generation the same facts are in generator_facts of each report
entry, so do not call it after generating.
- model_state: not_loaded (no worker, or a worker without a model),
  loading, loaded, or not_reported for the first moments of a starting
  worker.
- loaded, only in state loaded: the real model_device (cuda or cpu),
  text_encoder_device, text_encoder_storage (vram or system_ram) and
  text_encoder_precision (nf4 or full). configured is what the settings ask
  for. settings_match false with differences means the worker fell back.
- last_request, after a generation has completed: text_encoder_ran,
  text_encoder_ran_on (cuda or cpu) and prompts_from_encoding_cache.
- worker_exit_pending true: the worker was stopped and its process has not
  ended yet. worker_running is then already false.
- kimodo.load_model(timeout_seconds=120.0) loads on the configured devices
  without a generation and returns the status plus load_finished. It blocks
  the editor. load_finished false: the load goes on, generations wait for it.
- kimodo.unload_model() frees the model. kimodo.clear_text_encoder_cache()
  deletes several GB that take minutes to rebuild, only when asked.

PROVE A DEVICE after switching it, with the reported state
1. kimodo.set_settings, then read changed and workers_stopped.
2. kimodo.load_model(): model_state loaded, loaded shows the real devices,
   settings_match is true. No section is needed.
3. Where the text encoder encodes needs an encode. The encoding cache keeps
   every prompt ever encoded, also from earlier sessions, so common prompts
   are cached. Make each prompt unique with a number:
   f"A person walks forward, take {int(time.time())}." (import time).
   generator_facts.last_request must show text_encoder_ran true and
   text_encoder_ran_on naming the device. A prompt in
   prompts_from_encoding_cache proves nothing: use another new text.
4. Settings do not mark sections outdated: force a section that exists.

TIMINGS
A cold generation (first of a session, or after an unload or a placement
change) takes about 14 to 24 s, load_model alone about 10 s, a new prompt
text about 18 to 23 s because the text encoder runs, a prompt that was used
before 4 to 9 s, and an unchanged section answers up_to_date at once.

GUIDE
animgenoffline_agent.guide("section name", "Kimodo") reads a section, an
empty name lists them, so does the read_guide tool with generator "Kimodo".
Relative to unreal.Paths.engine_plugins_dir(), the file is
Experimental/Animation/Kimodo/Content/Python/kimodo_toolset/KimodoPythonGuide.md
Everything not Kimodo specific: the AnimGenOffline skill and
animgenoffline_agent.guide("name").
