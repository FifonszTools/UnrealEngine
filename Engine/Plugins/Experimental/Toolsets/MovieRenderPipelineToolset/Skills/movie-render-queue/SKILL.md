---
name: movie-render-queue
description: "Movie Render Queue (MRQ): manage queue assets, jobs, shots, presets, output settings, rendering, and Quick Render with Python."
---

## Python-first Movie Render Queue workflow

Use EDA's execute_python_in_editor tool for Movie Render Queue (MRQ), render
jobs, shots, presets, and Quick Render. Import unreal and call reflected Unreal
Python APIs directly. Do not use editor UI automation or expect dedicated
MovieRenderPipelineToolset wrappers for queue and render operations.

Get the editor subsystem and active queue:
  subsystem = unreal.get_editor_subsystem(unreal.MoviePipelineQueueSubsystem)
  queue = subsystem.get_queue()

The subsystem's active queue is transient. A loaded queue asset is its origin,
not the object being edited by the MRQ window.

## Queue assets, loading, and safe persistence

Create a persistent queue asset:
  tools = unreal.AssetToolsHelpers.get_asset_tools()
  queue_asset = tools.create_asset(
      'MyQueue', '/Game/Rendering', unreal.MoviePipelineQueue, None)

Load an existing queue:
  queue_asset = unreal.load_asset('/Game/Rendering/MyQueue')
  if subsystem.is_queue_dirty():
      raise RuntimeError('The active queue has unsaved changes')
  subsystem.load_queue(queue_asset, prompt_on_replacing_dirty_queue=False)
  queue = subsystem.get_queue()

Never replace a dirty active queue, delete queue contents, or overwrite an asset
without authorization. queue.get_queue_origin() returns the persistent source
asset, or None if the active queue was not loaded from an asset.

Save active queue changes back to the origin:
  origin = queue.get_queue_origin()
  if origin is None:
      raise RuntimeError('The active queue has no persistent origin asset')
  origin.copy_from(queue)
  origin.set_queue_origin(None)
  if not unreal.EditorAssetLibrary.save_loaded_asset(origin):
      raise RuntimeError('Unable to save the queue asset')
  queue.set_is_dirty(False)

copy_from() also copies the queue origin, so clear it on the asset to keep the
saved asset from referencing itself. Saving the asset does not reset the active
queue's dirty state; set_is_dirty(False) matches the MRQ window's Save.
EditorAssetLibrary.save_loaded_asset() handles source-control checkout through
the editor. Use unreal.ScopedEditorTransaction and object.modify() for
multi-step edits.

Duplicate an in-memory queue without changing the active queue:
  temporary_queue = unreal.MoviePipelineQueue()
  temporary_queue.copy_from(queue)

## Create and manage jobs

Prefer the editor helper when creating a job from a level sequence because it
sets the job's map, sequence, and name. It does not apply the user's default
configuration type (the job starts in Preset mode), so also call
apply_default_configuration_type_to_job() to match the MRQ window's Add:
  sequence = unreal.load_asset('/Game/Cinematics/MySequence')
  job = unreal.MoviePipelineEditorLibrary.create_job_from_sequence(
      queue, sequence)
  unreal.MoviePipelineEditorLibrary.apply_default_configuration_type_to_job(job)

Alternatively use:
  job = queue.allocate_new_job(unreal.MoviePipelineExecutorJob)
  job.set_editor_property('sequence', unreal.SoftObjectPath(sequence_path))
  job.set_editor_property('map', unreal.SoftObjectPath(map_path))

Inspect queue.get_jobs() and read each job's job_name, sequence, map, author,
comment, config mode, graph preset, and enabled state. Configure and reorder:
  job.set_editor_property('job_name', 'Beauty Render')
  job.set_editor_property('author', 'EDA')
  job.set_editor_property('comment', 'Configured from Python')
  job.set_is_enabled(False)
  duplicate = queue.duplicate_job(job)
  queue.set_job_index(duplicate, 0)
  queue.delete_job(job)

Call queue.delete_all_jobs() only when the user has explicitly requested a
clear operation. Index jobs using queue.get_jobs()[index].

## Configuration modes: graph, basic, and legacy preset

Inspect job.get_config_mode(), job.is_using_graph_configuration(), and
job.is_using_basic_configuration() before changing settings.

Assign a Movie Render Graph preset:
  graph = unreal.load_asset('/Game/Rendering/MyGraph')
  job.set_graph_preset(graph)

Modify graph assets through the Movie Render Graph skill. To change one job
without modifying the shared graph, use variable overrides:
  variable = graph.get_variable_by_name('CustomOutputRes')
  overrides = job.get_or_create_variable_overrides(graph)
  overrides.set_value_serialized_string(
      variable,
      unreal.MovieGraphLibrary.named_resolution_from_profile('1080p (FHD)')
      .export_text())
  overrides.set_variable_assignment_enable_state(variable, True)

Configure Basic mode with job.setup_basic_configuration() or
job.get_basic_config(). BasicConfig supports output directory, filename format,
named resolution, enabled output types, custom frame range, deferred and path
traced rendering, spatial/temporal samples, warm-up, and burn-in. More
properties may be added in the future. Enable each override flag before
writing its guarded value:
  basic = job.get_basic_config()
  basic.set_editor_property('override_output_resolution', True)
  basic.set_editor_property(
      'output_resolution',
      unreal.MovieGraphLibrary.named_resolution_from_profile('1080p (FHD)'))

For legacy preset configuration:
  configuration = job.get_configuration()
  output = configuration.find_or_add_setting_by_class(
      unreal.MoviePipelineOutputSetting)
  output.set_editor_property('output_resolution', unreal.IntPoint(1920, 1080))
  output.set_editor_property(
      'file_name_format', '{sequence_name}.{frame_number}')
  configuration.find_or_add_setting_by_class(
      unreal.MoviePipelineImageSequenceOutput_PNG)

Other legacy setting classes include MoviePipelineAntiAliasingSetting,
MoviePipelineHighResSetting, MoviePipelineCameraSetting,
MoviePipelineGameOverrideSetting, MoviePipelineImageSequenceOutput_EXR,
MoviePipelineImageSequenceOutput_JPG, and available deferred render pass, audio,
console-variable, burn-in, and encoder settings. Some legacy settings may be
included in non-loaded plugins; advise the user to load the plugin(s) if this
is the case.

## Shots and shot overrides

Read job.shot_info for camera-cut segments. If a newly created job has not
populated its shots, refresh them from its level sequence:
  sequence = unreal.load_asset(sequence_path)
  unreal.MoviePipelineLibrary.update_job_shot_list_from_sequence(sequence, job)

Each shot exposes outer_name, inner_name, and enabled:
  for shot in job.shot_info:
      shot.set_editor_property('enabled', False)

Use shot.set_graph_preset(), shot.get_graph_preset(),
shot.get_or_create_variable_overrides(), shot.get_shot_override_configuration(),
and shot.setup_basic_shot_overrides() where applicable. Disabling a shot affects
rendering only; it does not edit the level sequence.

## Render, monitor, and cancel a queue

Start a render only when the user explicitly requests one. Validate that jobs
exist and that another render is not already running:
  if not queue.get_jobs():
      raise RuntimeError('The Movie Render Queue is empty')
  if subsystem.is_rendering():
      raise RuntimeError('A render is already in progress')
  executor = subsystem.render_queue_with_executor(
      unreal.MoviePipelinePIEExecutor)

For callbacks, construct an executor, retain a persistent Python reference so
it is not garbage collected, register callbacks, and start it:
  global movie_pipeline_executor
  movie_pipeline_executor = unreal.MoviePipelinePIEExecutor(subsystem)
  movie_pipeline_executor.on_executor_finished_delegate.add_callable_unique(
      on_queue_finished)
  subsystem.render_queue_with_executor_instance(movie_pipeline_executor)

Use subsystem.get_active_executor(), executor.get_status_message(),
executor.get_status_progress(), executor.cancel_current_job(), and
executor.cancel_all_jobs() for monitoring or explicit cancellation. PIE
executors can also expose job-started, job-finished, and shot-finished
delegates. Only cancel when requested.

Keep every execute_python_in_editor call short. Never wait for rendering inside
one call with asyncio.sleep(), time.sleep(), a long polling loop, or another
blocking script; it can leave the tool running in the background without a
clear completion result. Instead, issue separate short calls that each capture
one current status snapshot and return immediately:
  subsystem = unreal.get_editor_subsystem(
      unreal.MoviePipelineQueueSubsystem)
  executor = subsystem.get_active_executor()
  print({
      'is_rendering': subsystem.is_rendering(),
      'status': executor.get_status_message() if executor else None,
      'progress': executor.get_status_progress() if executor else None,
  })

Executor status and progress are advisory. For ground truth, also inspect the
resolved output directory during each short status call and report the current
file count and newest modification timestamp:
  from pathlib import Path
  output_directory = (
      unreal.MoviePipelineEditorLibrary.resolve_output_directory_from_job(job))
  output_files = [path for path in Path(output_directory).glob('*')
                  if path.is_file()]
  newest_write = max((path.stat().st_mtime for path in output_files),
                     default=None)
  print({'file_count': len(output_files), 'newest_write': newest_write})

Scope filesystem checks to the expected render-output directory. Repeat the
snapshot in later tool calls rather than sleeping inside Python; use
is_rendering() together with output-file changes to determine whether frames
are still being produced or the render has actually finished.

Resolve output information using
unreal.MoviePipelineEditorLibrary.resolve_output_directory_from_job(job),
unreal.MoviePipelineLibrary.resolve_filename_format_arguments(), or graph
filename resolution helpers as appropriate to the configuration mode.

## Quick Render modes and settings

Quick Render is controlled by a different editor subsystem:
  quick_render = unreal.get_editor_subsystem(
      unreal.MovieGraphQuickRenderSubsystem)

Modes include CURRENT_SEQUENCE, USE_VIEWPORT_CAMERA_IN_SEQUENCE,
CURRENT_VIEWPORT, and SELECTED_CAMERAS. Unique settings are stored for each
Quick Render mode. Retrieve persisted settings like this:
  mode = unreal.MovieGraphQuickRenderMode.CURRENT_SEQUENCE
  settings = (
      unreal.MovieGraphQuickRenderSettings
      .get_saved_quick_render_mode_settings(mode))

Alternatively construct unreal.MovieGraphQuickRenderModeSettings() for isolated
one-off settings. Newly constructed settings default to BASIC configuration;
assigning graph_preset does not automatically switch the configuration mode.

For BASIC mode:
  settings.set_configuration_type(
      unreal.MovieGraphQuickRenderConfigurationType.BASIC)
  basic = settings.get_basic_config()

For GRAPH mode, explicitly select GRAPH before applying a graph preset:
  settings.set_configuration_type(
      unreal.MovieGraphQuickRenderConfigurationType.GRAPH)
  graph = unreal.load_asset('/Game/Rendering/MyGraph')
  settings.set_editor_property('graph_preset', graph)
  unreal.MovieGraphQuickRenderModeSettings.refresh_variable_assignments(
      settings)

After changing a graph variable, enable the exact same variable override:
  variable = graph.get_variable_by_name('NumWarmUpFrames')
  assignments = settings.get_variable_assignments_for_graph(graph)
  assignments.set_value_int32(variable, 2)
  assignments.set_variable_assignment_enable_state(variable, True)

Set common properties such as author, comment, post_render_behavior,
viewport_look_flags, and level_sequence_override as needed.

Custom frame bounds require separate override flags before their guarded values:
  settings.set_editor_property(
      'frame_range_type', unreal.MovieGraphQuickRenderFrameRangeType.CUSTOM)
  settings.set_editor_property('override_custom_start_frame', True)
  settings.set_editor_property('custom_start_frame', 100)
  settings.set_editor_property('override_custom_end_frame', True)
  settings.set_editor_property('custom_end_frame', 105)

Custom sequence ranges apply to CURRENT_SEQUENCE and
USE_VIEWPORT_CAMERA_IN_SEQUENCE modes. The start frame is inclusive and the end
frame is exclusive.

Only after the user explicitly requests rendering:
  quick_render.begin_quick_render(mode, settings)

Avoid deprecated Quick Render viewport-look override properties and stale enum
aliases. Use help(type(settings)), dir(settings), and get_editor_property() to
inspect current reflected names.
