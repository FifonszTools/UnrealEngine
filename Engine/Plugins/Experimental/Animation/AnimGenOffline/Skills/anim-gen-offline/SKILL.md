---
name: anim-gen-offline
description: "Use when creating, generating, editing, verifying or exporting offline generated character animation in Sequencer with AnimGenOffline: characters with a Generated Animation track, pose generator properties and text, movement paths, target poses and end effector targets, variations, settings and export, for every pose generator."
---

Read OVERVIEW, then only the part you need. Each part names the guide section
with complete scripts and every JSON shape. animgenoffline_agent.guide("name")
takes a section, a part, a recipe id such as "pose_mid_walk" or a function
name. End a script with the call: a printed result is not returned. The tools
are named here, so the long toolsets listing is not needed.

OVERVIEW
A level sequence holds characters. Each character has a Generated Animation
section that owns one pose generator from a generator plugin. The section is
the handle of every function. Generating bakes an animation from the section
inputs: range, generator properties, text prompt, movement and targets. All of
it runs from editor Python or tool calls, without clicks or a viewport.
1. Once: the tool preflight of the toolset
   animgenoffline_toolset.workflows.AnimGenOfflineWorkflowToolset lists
   generators with their skill text, favorites, workers and blockers.
2. Create and generate in one call: CREATE.
3. Anything else: scripting = unreal.get_editor_subsystem(
   unreal.AnimGenOfflineScriptingSubsystem), see NATIVE API.
4. Prove the result with numbers, never with the prompt: VERIFY.
Parts: CREATE, NATIVE API, FIND A SECTION, MOVEMENT, TARGETS, VERIFY, LOOPS,
RESULT KEYS, SETTINGS, EDIT MODE AND UI BUTTONS, RULES, GENERATOR SPECIFICS.

CREATE (guide: Workflow tools)
    import animgenoffline_agent
    report = await animgenoffline_agent.create_animation(
        "/Game/Folder/LS_Name", duration_seconds=4.0, texts=["a person walks forward"])
    section = report["section"]
    {"section": section, "generation": report["generation"]["sections"][0],
     "motion": report["motion"], "notes": report["notes"], "warnings": report["warnings"]}
report["section"] is the section object every native function takes,
report["section_path"] its path. Read notes and warnings.
- Each call adds a NEW character, also on a rerun: a note says when the
  sequence had some. Remove an extra one with remove_character(section). The
  display rate without a character: describe_level_sequence(
  open_or_create_level_sequence(path)), which creates a missing sequence, or
  pass frames_per_second.
- A named character: favorite="name" (list_character_favorites()) or the
  recipe favorite_by_mesh_name, then check report["skeletal_mesh"]. Without
  favorite and skeletal_mesh the character is the generation mesh of the
  generator, character_source "generator_mesh", and a note says so. A
  favorite brings its own pose generator, pose_generator_class_path may only
  name that one. Another generator: skeletal_mesh (a mesh or its asset path)
  with pose_generator_class_path.
- Movement: GeneratedAnimation here, so the generator moves the character.
- Straight path: straight_speed in cm/s (1 km/h is 27.778) with
  duration_seconds, or straight_distance in cm. trajectory_properties_json adds
  Straight Trajectory properties: SpeedProfile holds and ramps for a stand
  first or a stop (recipes stand_then_walk, strafe_straight with stop_seconds).
  From 300 cm/s pass the fast path properties of the generator skill in
  generator_properties_json in the same call.
- Strafe or backward walk: a straight path with a direction, never a text
  alone: trajectory_properties_json='{"Direction": "Right"}' (Left, Backward),
  recipe strafe_straight.
- texts with text_frames, or text_seconds from the section start, keys the
  prompt. generate=False only sets up, also for a task that only reads values
  of a section and names none.

NATIVE API (guide: Quick start)
    import json
    scripting = unreal.get_editor_subsystem(unreal.AnimGenOfflineScriptingSubsystem)
    feature = unreal.AnimGenOfflineCharacterFeature
    sequence = scripting.open_or_create_level_sequence("/Game/Folder/LS_Name")
    section = scripting.add_character(
        sequence, skeletal_mesh=None, pose_generator_class=None,
        create_spline=feature.DISABLED, add_transform_track=feature.ENABLED,
        setup_control_rig=feature.DISABLED)
    report = json.loads(await scripting.generate_animations_async([section]))
    entry = report["sections"][0]
    {"status": entry["status"], "error": entry["error"], "motion": entry["motion_summary"]}
add_character leaves a new character in Sequencer movement, unless it makes
neither a spline nor a transform track. Before
generating: set_section_duration(section, seconds) (default five),
set_pose_generator_properties(section, json_text) with the names of
get_pose_generator_properties(section), set_anim_description(section, text)
or set_anim_description_keys(section, frames, texts). Edits return the
section warnings. describe_section(section) and every str result is JSON
text: json.loads it. set_pose_generator(section, None) clears the generator
and its targets but holds the text for the next generator,
a class path becomes a class with unreal.load_class(None, path). Also:
batch_import_anim_trajectories(sequence, anim_sequences) (guide: Batch import),
create_retargeter_assets(section, folder), which assigns the forward AND the
reverse retargeter, set_retargeters(section, forward, reverse) with None for
automatic (guide: Retargeters), export_animation(section, "/Game/Name")
(guide: Export). Each function is also the tool
AnimGenOffline.AnimGenOfflineScriptingSubsystem.<FunctionName> with camelCase
arguments. animgenoffline_agent.capabilities() lists every exact Python
signature and the helpers of animgenoffline_agent.

FIND A SECTION (guide: Sections and ranges)
get_generated_animation_sections(sequence) returns every section, with
"name" those of one character, by binding display name or guid: character of
describe_section and of each generation report entry. The sequence comes from
open_or_create_level_sequence(path). Pick through the character, never by
index. Carry a section between calls as its path and get it back with
unreal.find_object(None, path). generate_animations_async(sections, True)
forces only those sections. get_sequence_generation_status(sequence) gives
the state of every section.

MOVEMENT (guide: Movement)
Choose: Sequencer plus a path when the task fixes distance, speed, route,
circle, strafe or stop place (Sequencer without a path stands still).
A character that follows a spline is always Sequencer.
GeneratedAnimation when only the action is described or the character must
hit target transforms (they work only there); then check distance and speed.
Without a path a character in Sequencer movement stands still whatever the
prompt says. Paths: generate_trajectory(section,
unreal.AnimGenOfflineStraightTrajectoryGenerator, '{"Mode": "Distance",
"Distance": 500, "SpeedProfile": {"Speed": 140}}'), also Circular and Turn,
or set_character_path(section, world_points, speed) with turns at the
corners, add_section for a route in parts. GeneratedAnimation movement
(set_movement_source) lets the generator move it, steered by
add_target_location_keys(section, frames, locations, facing_yaws).
facing_yaw 0 faces +X, 90 faces +Y. Forward is (cos(yaw), sin(yaw)), right is
(-sin(yaw), cos(yaw)), a positive turn goes right. An unrotated character
faces facing_axis of describe_section.
- Target transform routes, recipe targets_relative_route: each entry turns
  first, then its offset goes in the turned frame, so travel follows facing.
  A body turn with the travel kept, ending in a backward walk, gives the
  offsets in the turned frame. spread_from_start puts the first target on
  start_frame and spreads the rest to last_frame. Turns are keyed densely.
- End the section at the last key. Check facing at the end AND facing
  against travel on the last leg with measure_facing.

TARGETS (guide: Target poses and end effector targets)
A full body target pose is the FullBody channel:
add_pose_target_channel_keys(section, ["FullBody"], frames, True) from the
generated pose, add_target_pose_keys(section, frames) from the shown pose.
End effector targets: add_effector_target_keys(section, effectors, frames,
True). Use the one a task names, is_full_body of
get_targets tells them apart. Shape a key with offset_target_pose_bones or
aim_target_pose_bones, whose directions are character space (+X forward, +Y
right), not world: its aimed lists each direction in world space, and
AnimGenOffline.DirectionLooksLikeWorldSpace in direction_warnings usually
means a world vector was passed. A key without the generated pose stores the shown pose,
often the reference pose, fine for keys only placed or removed (recipe
targets_add_remove). A pose partway through a walk: recipe pose_mid_walk,
full_body True or False, its key frame from key_frames(section,
fractions=[f]). Keys from the walk before the key hold its height. Measure
a hip drop with verify_pose_drop on the FINAL generation. Keys every N
seconds, spread over the section or at fractions of it: key_frames(section,
every_seconds, count or fractions) with add_keys_from_generated_pose, recipe
keys_every_seconds.

VERIFY (guide: Verifying motion numerically)
animgenoffline_agent.verify_animation(section) gives state, motion summary,
target and path errors. get_generated_motion_summary(section, start_frame,
end_frame) includes both frames. The end_frame_exclusive of the section works
as its last frame, a window inside it, such as a segment, ends at last_frame.
Also get_path_errors, get_target_errors, get_generated_bone_transforms
and get_generated_pose_difference. Checks that catch a wrong result:
- After a prompt switch, the travel of each part in a window of its own.
- Strafe, backward walk, turn: animgenoffline_agent.measure_facing(section)
  over the whole motion, not the end yaws. A turn: facing at the section end,
  and over the last leg share_forward or share_backward, mean_travel_yaw.
- A glide: step_count and motion_warnings of the motion summary (also notes
  of create_animation). AnimGenOffline.PossibleGlide means act: generate
  again as the generator skill says for fast paths, or with another seed.
- A hip drop: animgenoffline_agent.verify_pose_drop(section, key_frame).
- Report every value a task asks for, not a sample.
A miss: fix a wrong input first. Inputs right, the motion close and the miss
from the generated motion itself: one retry with another seed (seed_property
and seed of pose_generator in describe_section), a second only if it got
closer. Never batches of variations for this.
Watch a running generation in the same script: recipe generate_poll.

LOOPS (guide: Looping animations)
Recipe loop keys a captured pose inside the section and copies it to the
loop end. A loop of the whole section uses start_frame and last_frame.
get_generated_pose_difference gives two seam speeds per end: stride_speed_a,
stride_speed_b over one stride, and edge_speed_a, edge_speed_b of the pelvis
over about 0.1 s. Check both percents: a path at one speed keeps the stride
close, a loop start where the pelvis speed before and after the frame match
keeps the edges close (the recipe picks it). Do not key the frames next to
the loop ends. End a loop export before the last generated frame. get_animation_loop_seam(
anim_sequence) checks the asset: edge_speed_start, edge_speed_end and
last_key_repeats_previous.

RESULT KEYS that are easy to miss
- get_generated_animation_sections returns a list of section objects, not
  JSON. A section has no editor properties to read: use describe_section.
- describe_section: channels is a list of objects, anim_description is null
  without a pose generator and held_anim_description then shows the held
  text, export output names stay empty until the first export.
  describe_character: spline_actor, has_transform_track, control_rig_track,
  is_managed_rig, the retargeters. volatile_fields of both name fields that
  change without an edit, such as actor: leave them out when comparing.
- Anim description segments: every key starts one, a segment longer than
  the generator takes is split, auto_split true.
- Generated variations: num_variations of the generation report, of
  get_generation_status and of describe_section(section)["generation"]. The
  requested count is ["pose_generator"]["variation_count"] of describe_section.
- Export settings: describe_section(section)["export"]. Generator class:
  class_path (same as class) of pose_generator and trajectory_generator.
- Two transform tracks in GeneratedAnimation movement are by design:
  transform_tracks of describe_character gives their role.
- Bones of a stored pose: get_targets(section, True), key bones of each entry
  of pose_keyframes. Effector bones and limbs: effector_bones, effector_chains.
- Quality: a generator with supports_quality_levels usually has QualityMode
  (QualityLevel, or Override, the custom mode) and QualityLevel (Low, Medium,
  High). Check names and enum_values in get_pose_generator_properties.

SETTINGS (guide: Settings and Live Updates)
settings = json.loads(scripting.get_settings()) nests values by group:
settings["editor_settings"][name], ["user_state"][name],
["global_settings"][setting_id], and ["info"][name] describes each.
get_settings(False) leaves out the long info block.
scripting.set_settings(json.dumps({name: value})) takes only the names to
change. Saved at once, no undo: change only when asked. A task that reads or
lists settings: write out every name and value, before and after a change.
A generator plugin has its own settings, see its skill.

EDIT MODE AND UI BUTTONS (guide: UI buttons and their functions)
Edit mode needs a Control Rig: setup_control_rig(section), or add_character
with setup_control_rig ENABLED. set_character_editing(section, True) switches
to edit mode, False to view mode, is_character_editing(section) reads it. A
finished generation switches to view mode.
- View or edit mode button on the track: set_character_editing
- Capture button next to it: add_keys_from_generated_pose(section, frames)
- Generate: generate_all_animations_async or generate_animations_async
- Draw Spline: set_character_path. Generate Trajectory: generate_trajectory
The guide section lists every other button.

RULES that save a retry (guide: Conventions, Troubleshooting)
- str results are JSON text. Frames are display rate frames: start_frame,
  last_frame, end_frame_exclusive. Centimeters, degrees, world space.
- Invalid input raises and changes nothing. A section that cannot generate
  does not raise: read status and error. Test warning codes.
- Property JSON: a mode and the values it unlocks in one call. Out of range
  numbers are clamped and listed in clamped. The result has applied (every
  named property), changed (those whose value changed) and previous (values
  before): a task that names an old value reports previous with the new one.
  get_pose_generator_properties(section, False) leaves out info.
- A text wins over keys, set_anim_description_keys clears the text. A
  generator without anim descriptions refuses both, do not retry them.
- Turns on the spot: positive is clockwise, at most 360 degrees and 360
  degrees per second. A full turn ends up to 35 degrees off.
- A hand or foot its limb cannot reach raises an error. Do not pin a hand
  while the hips move.
- set_editor_property and other plain Python do not outdate a section.
- completed false: the job still runs, await again to join it. Keep
  max_wait_seconds below the client timeout.
- Python tool: fresh namespace, top level imports, the final expression is
  the result, print() returns nothing, no time.sleep. Arrays have no default,
  pass []. Tool calls need every struct argument. unreal.Rotator(pitch=,
  yaw=, roll=) by keyword.
- A new sequence takes the project rate, pass one to fix it. Use a content
  folder that exists. Nothing is saved unless saved.
- remove_character destroys an actor add_character made, for other actors
  use remove_generated_animation_track.
- create_retargeter_assets needs a character whose skeleton differs from the
  generator skeleton (needs_retargeting true), once per character.

GENERATOR SPECIFICS (guide: Generator properties and discovery)
Property names, texts, quality, limits and model settings belong to the
generator plugin. list_pose_generator_classes() gives class_path,
agent_skill and agent_guide per generator. Load a skill with the tool
ToolsetRegistry.AgentSkillToolset.GetSkills(skillPaths=[agent_skill]), read a
guide with animgenoffline_agent.guide("name", generator="name").
No generator named: the default, unless the task needs a supports flag it
lacks (target poses, end effectors, keyed prompts, movement source),
follows_path or can_strafe, or a longer stretch per text than
recommended_max_duration_seconds, unless its strengths say it splits long
segments on its own. strengths says in one line what each generator does
well.
animgenoffline_agent.guide("") lists the sections and recipe ids, the
read_guide tool too.
