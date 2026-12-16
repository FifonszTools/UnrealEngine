"""The GPU pass tools of the trace-gpu toolset. trace_gpu_pass_summary: the top GPU passes of each GPU queue over a
time range. A pass is a breadcrumb under the scene scope of its queue (MobileSceneRender or Scene, else the Frame
breadcrumb). trace_gpu_pass_breakdown: inside GPU scopes given by name, their time and their draw events, grouped by
material, mesh or both.
With no trace file: the parameters of both tools in describe_toolset, and the tools with no trace loaded.
On a captured trace, expected values come from the same run, not from one trace: the tool against itself,
trace_gpu_queues and trace_gpu_frame_summary. The keys of the answers, of a queue, a pass and an entry; the range, the
queues and the frame count; top_n and the order of the passes; the values of a pass and of an entry against each other
(the frames, the time per frame, the busy and wait time, which are at most the queue's in trace_gpu_queues); one entry
per name and queue; adjacent windows that add up (a pass counts in the GPU frame it begins in), and a window with no
frame; filter and queue; a name that is not in the trace; argument errors and argument names in any case; the errors
without include_gpu and with no GPU data. These sections need UIMCP_TEST_GPU_TRACE, a trace with GPU events
(-trace=gpu,frame,cpu) and GPU breadcrumbs, with or without draw events, and one needs UIMCP_TEST_TRACE, a trace
with no GPU events. On a trace with gaps in its GPU data, trace_gpu_queues and trace_gpu_frame_summary are asked for
the first region, the one the pass tools use. On a trace with no GPU breadcrumbs, only the no-breadcrumbs error of
both tools is checked, and the other sections on its passes are skipped.
Exact names, times and counts are checked on traces the script writes, which need no trace file: the name of a pass
from its timer name, its values and its format; breadcrumb metadata that cannot be decoded; a queue with no scene
scope, the scopes that are looked through and the draws of a pass; breadcrumbs with no end; a trace with a gap in its
GPU data, and the breadcrumbs after its first region; a pass whose scene scope began in the frame before, and one
that ends in the next frame; the breakdown of nested scopes and its draw groups; a pass with another time in each
frame, and passes and draw groups with equal times; draws with a LOD in their format; breadcrumbs with no GpuWork,
and GpuWork with no breadcrumbs. Any platform."""
import itertools
import os
import struct

from common import (GPU_TRACE, SMALL_TRACE, Proxy, check, env_for, fresh_state, have_trace, info, need, report,
                    require_exe, section, tool_json)
from trace_writer import UINT32, UINT64, UINT8, UINT8_ARRAY, WIDE_STRING, TraceWriter

require_exe()

# Rounding: ms have 2 decimals, so a value is off by up to half a hundredth, and a sum of rounded values by a few.
HALF_CENT = 0.005
ROUNDING = 0.02
# The keys of an answer, plus "warnings" when there is a warning; of its range (not rounded, with no range_ms); of a
# pass; and of the time per frame of a pass (no percentiles). Here and below, the order of the keys in an object is not
# checked: JSON clients read keys by name.
ANSWER_KEYS = ("range", "gpu_frame_count", "top_n", "queues")
RANGE_KEYS = ("start_s", "end_s")
PASS_KEYS = ("name", "frame_count", "total_ms", "ms_per_frame", "time_ms", "busy_ms", "wait_ms", "draw_count")
TIME_KEYS = ("min", "avg", "max")
# The scopes whose children are the passes of a queue: a scene scope, else the Frame breadcrumb.
PASS_PARENTS = ("MobileSceneRender", "Scene", "Frame")
DEFAULT_TOP_N = 20
MAX_TOP_N = 100
# The key phrase of the warning for no breadcrumb in the GPU frames of the range.
NO_BREADCRUMB_PHRASE = "No GPU breadcrumb"
# trace_gpu_pass_breakdown. The keys of an answer, which always has a warning; of an entry, plus group_count and groups
# when it has draws.
BREAKDOWN_KEYS = ("range", "gpu_frame_count", "group_by", "top_n", "passes", "warnings")
ENTRY_KEYS = ("pass", "queue", "frame_count", "total_ms", "ms_per_frame", "busy_ms", "wait_ms", "draw_count", "draw_ms")
DEFAULT_GROUP_TOP_N = 15
MAX_PASS_NAMES = 20
# Key phrases of its warnings: draw events in the trace; none in the trace, with the command that turns them on; none
# in the GPU frames of the range, in a trace that has them.
DRAW_EVENTS_ON_PHRASE = "can be inflated"
NO_DRAW_EVENTS_PHRASE = "r.RHISetGPUCaptureOptions 1"
NO_DRAWS_IN_RANGE_PHRASE = "other parts"


def response_is_error(msg):
    """isError of a call_tool response. False when the response or its result is not an object: tool_json then gives
    an {"error": ...} object, so the checks fail and the script goes on."""
    result = msg.get("result") if isinstance(msg, dict) else None
    return isinstance(result, dict) and bool(result.get("isError"))


def gpu_tool(proxy, rid, tool_name, arguments):
    """A trace-gpu tool through call_tool (the tool-search default): (the response, its JSON result or
    {"error": ...}, isError). A result that is not a JSON object is an error too, so the checks fail and the script
    goes on."""
    msg = proxy.tool(rid, "call_tool", {"toolset_name": "trace-gpu", "tool_name": tool_name, "arguments": arguments},
                     timeout=120)
    result = tool_json(msg)
    if not isinstance(result, dict):
        result = {"error": f"not an object: {str(result)[:80]}"}
    return msg, result, response_is_error(msg)


def pass_summary(proxy, rid, arguments):
    """trace_gpu_pass_summary through call_tool: as gpu_tool."""
    return gpu_tool(proxy, rid, "trace_gpu_pass_summary", arguments)


def pass_breakdown(proxy, rid, arguments):
    """trace_gpu_pass_breakdown through call_tool: as gpu_tool."""
    return gpu_tool(proxy, rid, "trace_gpu_pass_breakdown", arguments)


def protocol_error(msg):
    """The JSON-RPC error of a response, (its code, its message); (None, "") for a result or no response."""
    error = msg.get("error") if isinstance(msg, dict) else None
    return (error.get("code"), str(error.get("message", ""))) if isinstance(error, dict) else (None, "")


def open_trace(proxy, rid, path, include_gpu=True):
    """trace_open path, with include_gpu true or not given: its answer; a status that is not ok fails the test."""
    arguments = {"file_path": path, "include_gpu": True} if include_gpu else {"file_path": path}
    opened = proxy.tool_result(rid, "trace_open", arguments, timeout=300)
    need(isinstance(opened, dict) and opened.get("status") == "ok",
         f"trace_open {os.path.basename(path)} {'with' if include_gpu else 'without'} include_gpu ({str(opened)[:100]})")
    return opened


def is_number(value):
    """A JSON number. A boolean is an int in Python, so it is excluded by name."""
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def is_count(value):
    """A JSON integer of 0 or more."""
    return isinstance(value, int) and not isinstance(value, bool) and value >= 0


def near(a, b, tolerance=ROUNDING):
    return is_number(a) and is_number(b) and abs(a - b) <= tolerance + 1e-9


def queue_list(answer):
    """The queues of an answer that are objects, in their order."""
    queues = answer.get("queues")
    return [queue for queue in queues if isinstance(queue, dict)] if isinstance(queues, list) else []


def queue_names(answer):
    return [queue.get("name") for queue in queue_list(answer)]


def queue_named(answer, name):
    """The queue name of an answer; empty when it is not there."""
    return next((queue for queue in queue_list(answer) if queue.get("name") == name), {})


def passes_of(queue):
    """The passes of a queue of an answer that are objects, in their order; empty when it has no pass list."""
    passes = queue.get("passes") if isinstance(queue, dict) else None
    return [row for row in passes if isinstance(row, dict)] if isinstance(passes, list) else []


def pass_names(queue):
    return [row.get("name") for row in passes_of(queue)]


def is_pass(row):
    """row has exactly the keys of a pass, with a name, integer counts and number values, and exactly min, avg and max
    in time_ms."""
    time_ms = row.get("time_ms")
    return (set(row) == set(PASS_KEYS) and isinstance(row["name"], str) and bool(row["name"])
            and is_count(row["frame_count"]) and is_count(row["draw_count"])
            and all(is_number(row[key]) for key in ("total_ms", "ms_per_frame", "busy_ms", "wait_ms"))
            and isinstance(time_ms, dict) and set(time_ms) == set(TIME_KEYS)
            and all(is_number(value) for value in time_ms.values()))


def warnings_with(answer, phrase):
    """The warnings of an answer that hold phrase."""
    warnings = answer.get("warnings")
    return [warning for warning in warnings if phrase in str(warning)] if isinstance(warnings, list) else []


def entries_of(answer):
    """The entries of a trace_gpu_pass_breakdown answer that are objects, in their order."""
    entries = answer.get("passes")
    return [entry for entry in entries if isinstance(entry, dict)] if isinstance(entries, list) else []


def entry_ids(answer):
    """The (pass, queue) of each entry of a trace_gpu_pass_breakdown answer, in their order."""
    return [(entry.get("pass"), entry.get("queue")) for entry in entries_of(answer)]


def no_instance(name):
    """The entry of a name with no instance on the selected queues."""
    return {"pass": name, "queue": None, "frame_count": 0}


def is_entry(entry):
    """entry has exactly the keys of an entry with an instance: a pass and a queue name, integer counts, number values
    and 1 frame or more; group_count, 1 or more, and a groups list exactly when it has draws."""
    has_draws = is_count(entry.get("draw_count")) and entry["draw_count"] > 0
    return (set(entry) == set(ENTRY_KEYS) | ({"group_count", "groups"} if has_draws else set())
            and isinstance(entry["pass"], str) and isinstance(entry["queue"], str)
            and is_count(entry["frame_count"]) and entry["frame_count"] >= 1 and is_count(entry["draw_count"])
            and all(is_number(entry[key]) for key in ("total_ms", "ms_per_frame", "busy_ms", "wait_ms", "draw_ms"))
            and (not has_draws or (is_count(entry["group_count"]) and entry["group_count"] >= 1
                                   and isinstance(entry["groups"], list))))


def group_id(group):
    return (group.get("material"), group.get("mesh"))


def entries_on(answer, names, queues):
    """The entries a trace_gpu_pass_breakdown answer for names has on queues: for each name its entries there, else
    the entry of a name with no instance."""
    return [entry for name in names
            for entry in ([found for found in entries_of(answer)
                           if found.get("pass") == name and found.get("queue") in queues] or [no_instance(name)])]


# The written traces: GPU events as the engine declares them, for exact names, times and counts.
GPU_QUEUE_SPEC = [("QueueId", UINT32), ("TypeString", WIDE_STRING)]
GPU_FRAME_BOUNDARY = [("QueueId", UINT32), ("FrameNumber", UINT32)]
GPU_BEGIN_WORK = [("QueueId", UINT32), ("GPUTimestampTOP", UINT64), ("CPUTimestamp", UINT64)]
GPU_END_WORK = [("QueueId", UINT32), ("GPUTimestampBOP", UINT64)]
GPU_WAIT = [("QueueId", UINT32), ("StartTime", UINT64), ("EndTime", UINT64)]
GPU_BREADCRUMB_SPEC = [("SpecId", UINT32), ("StaticName", WIDE_STRING), ("NameFormat", WIDE_STRING),
                       ("FieldNames", UINT8_ARRAY)]
GPU_BEGIN_BREADCRUMB = [("SpecId", UINT32), ("QueueId", UINT32), ("GPUTimestampTOP", UINT64), ("Metadata", UINT8_ARRAY)]
GPU_END_BREADCRUMB = [("QueueId", UINT32), ("GPUTimestampBOP", UINT64)]
# The queues of the written traces. The low byte of a queue id is the queue type (Graphics 0, Compute 1), the second
# byte the GPU: (id, TypeString, the name the GPU tools give it).
GPU0_GRAPHICS = (0, "Graphics", "GPU0-Graphics0")
GPU0_COMPUTE = (1, "Compute", "GPU0-Compute0")
GRAPHICS, COMPUTE = GPU0_GRAPHICS[2], GPU0_COMPUTE[2]
GPU_PASS_CASES = ("names", "frame_fallback", "open_pass", "range_start", "no_work", "breakdown", "late_children",
                  "frame_times", "gap", "gap_parents", "outside", "outside_late", "no_breadcrumbs")
# Key phrases of the load warnings: breadcrumbs whose metadata cannot be decoded; the pass tools use only the first
# region. And of the pass tools' warning for a range cut to it.
GPU_UNDECODED_PHRASE = "could not be decoded"
GPU_FIRST_REGION_PHRASE = "only the first region"
GPU_RANGE_CUT_PHRASE = "cut to its first region"


def gpu_frame_time(frame):
    """The time t of GPU frame f in a written trace, in seconds: 0.100 + 0.020 x f."""
    return round(0.100 + 0.020 * frame, 6)


def cbor_head(major, value):
    """The head of a CBOR item: its major type (0 to 7) and a value below 2^32, which is the item for an unsigned
    integer and the length for a string."""
    if value < 24:
        return bytes([(major << 5) | value])
    if value < 256:
        return bytes([(major << 5) | 24, value])
    if value < 65536:
        return bytes([(major << 5) | 25]) + value.to_bytes(2, "big")
    return bytes([(major << 5) | 26]) + value.to_bytes(4, "big")


def cbor_uint(value):
    """A CBOR unsigned integer below 2^32."""
    return cbor_head(0, value)


def cbor_text(text):
    """A CBOR text string."""
    data = text.encode("utf-8")
    return cbor_head(3, len(data)) + data


def cbor_bytes(data):
    """A CBOR byte string."""
    return cbor_head(2, len(data)) + data


def cbor_negative(value):
    """A CBOR negative integer, for a value below 0."""
    return cbor_head(1, -1 - value)


def cbor_double(value):
    """A CBOR float of 8 bytes."""
    return bytes([0xFB]) + struct.pack(">d", value)


def cbor_bool(value):
    """A CBOR true or false."""
    return bytes([0xF5 if value else 0xF4])


# The pass scopes of write_gpu_passes_trace's case "names", for the name of a pass in the GPU pass tools: (the
# StaticName of the breadcrumb spec, its NameFormat, the metadata of each scope of a frame, the name in the tools). The
# metadata of a breadcrumb is a sequence of CBOR values. TraceServices' analyzer makes a timer of each spec: its name is
# StaticName, and its format is NameFormat less the characters it shares with StaticName at its start. The name in the
# tools is the timer name, " - ", the values joined by ", ", and the format in square brackets; with no value, the
# format in place of the values.
GPU_NAME_PASSES = (
    # One value of each type a breadcrumb has, with no format.
    ("ByteString", "", (cbor_bytes(b"Sky"),), "ByteString - Sky"),
    ("RDGEvent", "", (cbor_text("TAA"),), "RDGEvent - TAA"),
    ("LightingAndFog", "", (cbor_uint(1),), "LightingAndFog - 1"),
    ("Negative", "", (cbor_negative(-5),), "Negative - -5"),
    ("Double", "", (cbor_double(1.5),), "Double - 1.5"),
    ("Bool", "", (cbor_bool(True),), "Bool - true"),
    # A format and two values. The format is not filled in.
    ("UpdateGPUScene", "UpdateGPUScene Uploads %u Size %u", (cbor_uint(1) + cbor_uint(2),),
     "UpdateGPUScene - 1, 2 [Uploads %u Size %u]"),
    # A format that is only one specifier is left out.
    ("AsyncReallocate", "AsyncReallocate %s", (cbor_text("Tex"),), "AsyncReallocate - Tex"),
    # A format and no value: less the " - " at its start.
    ("ScreenSpace", "ScreenSpace - AO", (b"",), "ScreenSpace - AO"),
    # An array is no value of a breadcrumb: the timer name.
    ("ArrayValue", "", (bytes([0x81, 0x01]),), "ArrayValue"),
    # A timer name with a specifier: the text is the whole name, whether it fits the timer name or not.
    ("PostProcessMaterial %dx%d Material=%s", "", (cbor_text("PostProcessMaterial 1767x994 Material=PPM_Delilah"),),
     "PostProcessMaterial 1767x994 Material=PPM_Delilah"),
    ("Capture %d", "", (cbor_text("NoMatch"),), "NoMatch"),
    # A name of more than 1024 characters is cut to 1021 and "...".
    ("LongName", "", (cbor_text("x" * 1100),), "LongName - " + "x" * 1010 + "..."),
    ("TwoValues", "", (cbor_uint(3) + cbor_text("ab"),), "TwoValues - 3, ab"),
    # A map with a Frame key is the metadata of a GpuWork scope: no name.
    ("MapValue", "", (bytes([0xA1]) + cbor_text("Frame") + cbor_uint(7),), "(unknown)"),
    # A timer whose values change with every scope: the timer name alone, so one row for both scopes.
    ("BitonicSortGPU", "BitonicSortGPU Elements=%d", (cbor_uint(64), cbor_uint(128)), "BitonicSortGPU"),
    # An integer above 999,999,999 is written in hexadecimal.
    ("BigValue", "", (cbor_uint(999_999_999) + cbor_uint(1_000_000_000),), "BigValue - 999999999, 0x3B9ACA00"),
    # A string that is longer than the rest of the metadata is no value: the timer name.
    ("CutString", "", (cbor_head(3, 100) + b"abc",), "CutString"),
    # A break byte after a value is not CBOR: the timer name, without the value before it.
    ("StrayBreak", "", (cbor_text("abc") + bytes([0xFF]),), "StrayBreak"),
    # A string that gives a length of almost 2 GB, in 4 bytes, is no value: the timer name.
    ("HugeString", "", (cbor_head(3, 0x7FFFFFF0) + b"abc",), "HugeString"),
)
# The scopes of GPU_NAME_PASSES in a frame, one after the other: scope k (from 0) is 0.05 x (k + 1) ms long.
GPU_NAME_PASS_STEP = 0.00005


def gpu_name_pass_lengths():
    """The time of each pass of GPU_NAME_PASSES in one frame of write_gpu_passes_trace, in ms, by display name: the sum
    of its scopes, where scope k of the frame (from 0, in the order of GPU_NAME_PASSES) is 0.05 x (k + 1) ms long."""
    lengths = {}
    index = 0
    for _, _, payloads, display_name in GPU_NAME_PASSES:
        for _ in payloads:
            index += 1
            lengths[display_name] = round(lengths.get(display_name, 0) + GPU_NAME_PASS_STEP * 1000 * index, 2)
    return lengths


def write_gpu_passes_trace(path, case):
    """GPU passes, the breadcrumbs under a queue's scene scope, for the GPU pass tools. Frames 1 to 4 on
    GPU0-Graphics0, frame f with one GpuWork from t = gpu_frame_time(f) to t + 0.010 (t + 0.015 in case "names"), and
    its breadcrumbs inside it. The tools leave out frame 4, the last one.
    - case "names": a Frame breadcrumb, in it a MobileSceneRender one, and in that one the scopes of GPU_NAME_PASSES,
      one after the other from t + 0.0015, scope k of the frame 0.05 x (k + 1) ms long.
    - case "frame_fallback": no scene scope on the Graphics queue. Early (0.2 ms), under no other breadcrumb, then a
      Frame breadcrumb from t + 0.0005 to t + 0.0095 with: an RDGEvent "Split" (0.3 ms) with only a ParallelDraw
      scope, which holds a draw; PassA (1 ms); a ParallelDraw scope with PassB (1.5 ms); an RDGEvent "Outer" with
      PassC (2 ms, one draw in it) and a draw; an RDGEvent "Leaf" (2.3 ms) with two draws and nothing else; a draw.
      A draw is a MaterialDrawEvent scope. And a second queue, GPU0-Compute0, with GpuWork from t + 0.002 to
      t + 0.004 and a GpuWait from t + 0.004 to t + 0.0045: a MobileSceneRender breadcrumb with ComputePass, from
      t + 0.003 to t + 0.005.
    - case "open_pass": a Frame breadcrumb, in it a MobileSceneRender one, and in that one Pass, from t + 0.002 to
      t + 0.008. In frame 2 the pass is OpenPass, and the three breadcrumbs have no end (as when the gpu trace channel
      is turned off inside them), so the Frame breadcrumb of frame 3, at t + 0.0005, begins inside them.
    - case "range_start": a MobileSceneRender breadcrumb that begins in frame 1, at t + 0.001, and ends in frame 2, at
      t + 0.009, with LatePass in frame 2, from t + 0.002 to t + 0.008. Frame 3 has only Loose, from t + 0.002 to
      t + 0.004, under no other breadcrumb.
    - case "no_work": no GpuWork. Frame f has a GpuWait from t to t + 0.001, and a Frame breadcrumb with Pass.
    - case "breakdown": a Frame breadcrumb, in it a MobileSceneRender one, and in that one the pass A (2 ms). In
      frames 1, 2 and 4, A holds a second A (0.8 ms) with two draws of the material "M Two Words" (0.2 ms, mesh SM_One,
      3 instances; 0.3 ms, mesh SM_Two, 2 instances), and B (0.8 ms) with one draw (0.4 ms, M_Plain, SM_One, 1
      instance); after A comes the pass C (3 ms), which holds a third A (1 ms) with one draw (0.5 ms, M_Plain, SM_Two,
      4 instances), and a draw of its own (0.1 ms, M_Plain, SM_One, 1 instance). Frame 3 has only the pass A, with
      nothing in it.
    - case "late_children": a MobileSceneRender breadcrumb that begins in frame 1, at t + 0.001, and ends in frame 2,
      at t + 0.0045, and in it LongPass, from t + 0.002 of frame 1 to t + 0.004 of frame 2 (22 ms). LongPass holds a
      draw in frame 1 (0.5 ms, M_Early, SM_One, 2 instances), and in frame 2 a second LongPass, from t + 0.0008 to
      t + 0.0015, with a draw (0.3 ms, M_Late, SM_Two, 3 instances), and LateChild, from t + 0.002 to t + 0.003.
      Frame 2 then has a second MobileSceneRender breadcrumb,
      from t + 0.005 to t + 0.003 of frame 3, with NextPass, from t + 0.006 to t + 0.002 of frame 3 (16 ms), which
      holds a draw in frame 3 (0.2 ms, M_Next, SM_One, 1 instance). Frame 4 has no breadcrumb.
    - case "frame_times": a Frame breadcrumb, in it a MobileSceneRender one, and in that one: Vary, 1 ms long in frame
      1, 3 ms in frame 2, 2 ms in frame 3 and 1 ms in frame 4; ZeroB, then ZeroA, each with no length; Draws (1.5 ms),
      with four draws with no length, of M_B and SM_Two, M_A and SM_Two, M_A and SM_One, M_B and SM_One. The first
      draw has the LOD 2 and the second the LOD -1, in the format with a LOD. A fifth draw, of M_C and SM_Three, has
      one more value than its format.
    - case "gap": the frames are 1, 2, 3, 6, 7 and 8, as when the gpu trace channel is turned off inside frame 3 and
      on again inside frame 6. Each has the breadcrumbs of "open_pass", with Scene, the scene scope of the desktop
      renderer, in the place of MobileSceneRender; in frame 3 the pass is OpenPass and the three
      breadcrumbs have no end. Frame 6 starts with three breadcrumb ends, from t + 0.0001 to t + 0.0003: the ends of
      scopes whose begins are not in the trace. The tools leave out frames 3 and 8, so the GPU data has two regions.
    - case "gap_parents": the frames of "gap", with every breadcrumb of GPU0-Graphics0 ended. Frames 1 to 3 have a
      Frame breadcrumb with Pass, from t + 0.002 to t + 0.008; frames 6 to 8 have a Frame breadcrumb, in it a Scene
      one, and in that one OtherPass. And a second queue, GPU0-Compute0, with GpuWork from t + 0.002 to t + 0.004:
      frame 1 has a MobileSceneRender breadcrumb with ComputePass, from t + 0.003 to t + 0.005; frame 2 a
      MobileSceneRender breadcrumb with OpenPass, both with no end; frames 6 and 7 a draw each, which is then inside
      OpenPass.
    - case "outside": scopes outside the scene scope. Root (0.2 ms), under no other breadcrumb, in frame 2 only. Then
      a Frame breadcrumb from t + 0.0005 to t + 0.0095 with: Before (0.5 ms); in frames 1, 2 and 4, Holder, which
      holds InHolder (0.3 ms), then Holder2, which holds InHolder2 (0.25 ms) and a MobileSceneRender breadcrumb with
      Pass (2.5 ms), then an RDGEvent "Wrap" (0.9 ms) with Inner and a draw; then After (1 ms), which holds Deep and
      a draw; then a second Pass (0.15 ms), a ParallelDraw scope (0.2 ms) with a draw, and a draw. In frame 3 the
      Frame breadcrumb has only Before and Alone (3 ms).
    - case "outside_late": no Frame breadcrumb. Holder begins in frame 1, at t + 0.001, and ends in frame 2, at
      t + 0.0095. In frame 1 it holds a MobileSceneRender breadcrumb with EarlyPass (3 ms). In frame 2 it holds
      LateScope (1.5 ms), a second MobileSceneRender breadcrumb with LatePass (2 ms), and Tail (0.5 ms).
    - case "no_breadcrumbs": the GpuWork of each frame, and no breadcrumb."""
    with TraceWriter(path) as trace:
        trace.declare("GpuProfiler", "Init", [("Version", UINT8)], important=True)
        trace.declare("GpuProfiler", "QueueSpec", GPU_QUEUE_SPEC, important=True)
        trace.declare("GpuProfiler", "EventBreadcrumbSpec", GPU_BREADCRUMB_SPEC, important=True)
        trace.declare("GpuProfiler", "EventFrameBoundary", GPU_FRAME_BOUNDARY)
        trace.declare("GpuProfiler", "EventBeginWork", GPU_BEGIN_WORK)
        trace.declare("GpuProfiler", "EventEndWork", GPU_END_WORK)
        trace.declare("GpuProfiler", "EventWait", GPU_WAIT)
        trace.declare("GpuProfiler", "EventBeginBreadcrumb", GPU_BEGIN_BREADCRUMB)
        trace.declare("GpuProfiler", "EventEndBreadcrumb", GPU_END_BREADCRUMB)
        trace.event("GpuProfiler", "Init", Version=2)
        graphics, compute = GPU0_GRAPHICS, GPU0_COMPUTE
        queues = [graphics, compute] if case in ("frame_fallback", "gap_parents") else [graphics]
        for queue_id, type_string, _ in queues:
            trace.event("GpuProfiler", "QueueSpec", QueueId=queue_id, TypeString=type_string)
        spec_ids = {}

        def begin(queue, name, start, metadata=b"", name_format=""):
            # A breadcrumb spec per static name and format, sent before its first breadcrumb.
            spec = (name, name_format)
            if spec not in spec_ids:
                spec_ids[spec] = len(spec_ids) + 1
                trace.event("GpuProfiler", "EventBreadcrumbSpec", SpecId=spec_ids[spec], StaticName=name,
                            NameFormat=name_format)
            trace.event("GpuProfiler", "EventBeginBreadcrumb", SpecId=spec_ids[spec], QueueId=queue[0],
                        GPUTimestampTOP=trace.cycle(start), Metadata=metadata)

        def end(queue, time):
            trace.event("GpuProfiler", "EventEndBreadcrumb", QueueId=queue[0], GPUTimestampBOP=trace.cycle(time))

        def scope(queue, name, start, finish, metadata=b"", name_format=""):
            begin(queue, name, start, metadata, name_format)
            end(queue, finish)

        def draw(queue, start, finish, material="M_Synth", mesh="SM_Synth", instances=1, lod=None, extra=b""):
            # With a LOD, the format of newer engine versions: the LOD is between the mesh and the instances. extra:
            # bytes after the values of the format.
            if lod is None:
                scope(queue, "MaterialDrawEvent", start, finish,
                      cbor_text(material) + cbor_text(mesh) + cbor_uint(instances) + extra, "%s %s (%u instances)")
            else:
                scope(queue, "MaterialDrawEvent", start, finish,
                      cbor_text(material) + cbor_text(mesh) + (cbor_uint(lod) if lod >= 0 else cbor_negative(lod))
                      + cbor_uint(instances) + extra, "%s %s LOD%d (%u instances)")

        def wait(queue, start, finish):
            trace.event("GpuProfiler", "EventWait", QueueId=queue[0], StartTime=trace.cycle(start),
                        EndTime=trace.cycle(finish))

        for frame in (1, 2, 3, 6, 7, 8) if case in ("gap", "gap_parents") else range(1, 5):
            t = gpu_frame_time(frame)
            for queue in reversed(queues):
                trace.event("GpuProfiler", "EventFrameBoundary", QueueId=queue[0], FrameNumber=frame)
            if case == "no_work":
                wait(graphics, t, t + 0.001)
                begin(graphics, "Frame", t + 0.0002)
                scope(graphics, "Pass", t + 0.0003, t + 0.0007)
                end(graphics, t + 0.0008)
                continue
            trace.event("GpuProfiler", "EventBeginWork", QueueId=graphics[0], GPUTimestampTOP=trace.cycle(t),
                        CPUTimestamp=trace.cycle(t))
            if case == "names":
                begin(graphics, "Frame", t + 0.0005)
                begin(graphics, "MobileSceneRender", t + 0.001)
                index = 0
                for name, name_format, payloads, _ in GPU_NAME_PASSES:
                    for payload in payloads:
                        # Scope k starts after the k scopes before it: 0.05 ms x (1 + 2 + ... + k).
                        start = t + 0.0015 + GPU_NAME_PASS_STEP * (index * (index + 1) // 2)
                        index += 1
                        scope(graphics, name, start, start + GPU_NAME_PASS_STEP * index, payload, name_format)
                end(graphics, t + 0.014)
                end(graphics, t + 0.0145)
            elif case == "frame_fallback":
                scope(graphics, "Early", t + 0.0001, t + 0.0003)
                begin(graphics, "Frame", t + 0.0005)
                begin(graphics, "RDGEvent", t + 0.0006, cbor_text("Split"))
                begin(graphics, "ParallelDraw", t + 0.00065)
                draw(graphics, t + 0.0007, t + 0.0008)
                end(graphics, t + 0.00085)
                end(graphics, t + 0.0009)
                scope(graphics, "PassA", t + 0.001, t + 0.002)
                begin(graphics, "ParallelDraw", t + 0.002)
                scope(graphics, "PassB", t + 0.0022, t + 0.0037)
                end(graphics, t + 0.004)
                begin(graphics, "RDGEvent", t + 0.004, cbor_text("Outer"))
                begin(graphics, "PassC", t + 0.0045)
                draw(graphics, t + 0.005, t + 0.0055)
                end(graphics, t + 0.0065)
                draw(graphics, t + 0.0066, t + 0.0068)
                end(graphics, t + 0.007)
                begin(graphics, "RDGEvent", t + 0.007, cbor_text("Leaf"))
                draw(graphics, t + 0.0075, t + 0.008)
                draw(graphics, t + 0.008, t + 0.0085)
                end(graphics, t + 0.0093)
                draw(graphics, t + 0.0093, t + 0.0094)
                end(graphics, t + 0.0095)
            elif case == "open_pass":
                begin(graphics, "Frame", t + 0.0005)
                begin(graphics, "MobileSceneRender", t + 0.001)
                if frame == 2:
                    begin(graphics, "OpenPass", t + 0.002)
                else:
                    scope(graphics, "Pass", t + 0.002, t + 0.008)
                    end(graphics, t + 0.009)
                    end(graphics, t + 0.0095)
            elif case == "gap":
                if frame == 6:
                    for step in (1, 2, 3):
                        end(graphics, t + 0.0001 * step)
                begin(graphics, "Frame", t + 0.0005)
                begin(graphics, "Scene", t + 0.001)
                if frame == 3:
                    begin(graphics, "OpenPass", t + 0.002)
                else:
                    scope(graphics, "Pass", t + 0.002, t + 0.008)
                    end(graphics, t + 0.009)
                    end(graphics, t + 0.0095)
            elif case == "gap_parents":
                begin(graphics, "Frame", t + 0.0005)
                if frame <= 3:
                    scope(graphics, "Pass", t + 0.002, t + 0.008)
                else:
                    begin(graphics, "Scene", t + 0.001)
                    scope(graphics, "OtherPass", t + 0.002, t + 0.008)
                    end(graphics, t + 0.009)
                end(graphics, t + 0.0095)
            elif case == "outside":
                if frame == 2:
                    scope(graphics, "Root", t + 0.0001, t + 0.0003)
                begin(graphics, "Frame", t + 0.0005)
                scope(graphics, "Before", t + 0.0006, t + 0.0011)
                if frame == 3:
                    scope(graphics, "Alone", t + 0.002, t + 0.005)
                else:
                    begin(graphics, "Holder", t + 0.0012)
                    scope(graphics, "InHolder", t + 0.0013, t + 0.0016)
                    begin(graphics, "Holder2", t + 0.00165)
                    scope(graphics, "InHolder2", t + 0.0017, t + 0.00195)
                    begin(graphics, "MobileSceneRender", t + 0.002)
                    scope(graphics, "Pass", t + 0.0025, t + 0.005)
                    end(graphics, t + 0.006)
                    end(graphics, t + 0.0061)
                    begin(graphics, "RDGEvent", t + 0.0062, cbor_text("Wrap"))
                    scope(graphics, "Inner", t + 0.0064, t + 0.0068)
                    draw(graphics, t + 0.00685, t + 0.007)
                    end(graphics, t + 0.0071)
                    end(graphics, t + 0.0075)
                    begin(graphics, "After", t + 0.0078)
                    scope(graphics, "Deep", t + 0.008, t + 0.0082)
                    draw(graphics, t + 0.0083, t + 0.0085)
                    end(graphics, t + 0.0088)
                    scope(graphics, "Pass", t + 0.0089, t + 0.00905)
                    begin(graphics, "ParallelDraw", t + 0.0091)
                    draw(graphics, t + 0.00915, t + 0.00925)
                    end(graphics, t + 0.0093)
                    draw(graphics, t + 0.00935, t + 0.0094)
                end(graphics, t + 0.0095)
            elif case == "outside_late":
                if frame == 1:
                    begin(graphics, "Holder", t + 0.001)
                    begin(graphics, "MobileSceneRender", t + 0.002)
                    scope(graphics, "EarlyPass", t + 0.003, t + 0.006)
                    end(graphics, t + 0.007)
                elif frame == 2:
                    scope(graphics, "LateScope", t + 0.002, t + 0.0035)
                    begin(graphics, "MobileSceneRender", t + 0.005)
                    scope(graphics, "LatePass", t + 0.006, t + 0.008)
                    end(graphics, t + 0.0085)
                    scope(graphics, "Tail", t + 0.0087, t + 0.0092)
                    end(graphics, t + 0.0095)
            elif case == "range_start":
                if frame == 1:
                    begin(graphics, "MobileSceneRender", t + 0.001)
                elif frame == 2:
                    scope(graphics, "LatePass", t + 0.002, t + 0.008)
                    end(graphics, t + 0.009)
                elif frame == 3:
                    scope(graphics, "Loose", t + 0.002, t + 0.004)
            elif case == "breakdown":
                begin(graphics, "Frame", t + 0.0005)
                begin(graphics, "MobileSceneRender", t + 0.001)
                begin(graphics, "A", t + 0.0015)
                if frame != 3:
                    begin(graphics, "A", t + 0.0016)
                    draw(graphics, t + 0.0017, t + 0.0019, "M Two Words", "SM_One", 3)
                    draw(graphics, t + 0.0020, t + 0.0023, "M Two Words", "SM_Two", 2)
                    end(graphics, t + 0.0024)
                    begin(graphics, "B", t + 0.0025)
                    draw(graphics, t + 0.0026, t + 0.0030, "M_Plain", "SM_One", 1)
                    end(graphics, t + 0.0033)
                end(graphics, t + 0.0035)
                if frame != 3:
                    begin(graphics, "C", t + 0.004)
                    begin(graphics, "A", t + 0.0045)
                    draw(graphics, t + 0.0047, t + 0.0052, "M_Plain", "SM_Two", 4)
                    end(graphics, t + 0.0055)
                    draw(graphics, t + 0.006, t + 0.0061, "M_Plain", "SM_One", 1)
                    end(graphics, t + 0.007)
                end(graphics, t + 0.009)
                end(graphics, t + 0.0095)
            elif case == "late_children":
                if frame == 1:
                    begin(graphics, "MobileSceneRender", t + 0.001)
                    begin(graphics, "LongPass", t + 0.002)
                    draw(graphics, t + 0.003, t + 0.0035, "M_Early", "SM_One", 2)
                elif frame == 2:
                    begin(graphics, "LongPass", t + 0.0008)
                    draw(graphics, t + 0.001, t + 0.0013, "M_Late", "SM_Two", 3)
                    end(graphics, t + 0.0015)
                    scope(graphics, "LateChild", t + 0.002, t + 0.003)
                    end(graphics, t + 0.004)
                    end(graphics, t + 0.0045)
                    begin(graphics, "MobileSceneRender", t + 0.005)
                    begin(graphics, "NextPass", t + 0.006)
                elif frame == 3:
                    draw(graphics, t + 0.001, t + 0.0012, "M_Next", "SM_One", 1)
                    end(graphics, t + 0.002)
                    end(graphics, t + 0.003)
            elif case == "frame_times":
                begin(graphics, "Frame", t + 0.0005)
                begin(graphics, "MobileSceneRender", t + 0.001)
                scope(graphics, "Vary", t + 0.0015, t + 0.0015 + 0.001 * (1, 3, 2, 1)[frame - 1])
                scope(graphics, "ZeroB", t + 0.005, t + 0.005)
                scope(graphics, "ZeroA", t + 0.006, t + 0.006)
                begin(graphics, "Draws", t + 0.007)
                for material, mesh, lod in (("M_B", "SM_Two", 2), ("M_A", "SM_Two", -1), ("M_A", "SM_One", None),
                                            ("M_B", "SM_One", None)):
                    draw(graphics, t + 0.0075, t + 0.0075, material, mesh, lod=lod)
                draw(graphics, t + 0.0075, t + 0.0075, "M_C", "SM_Three", extra=cbor_uint(7))
                end(graphics, t + 0.0085)
                end(graphics, t + 0.009)
                end(graphics, t + 0.0095)
            trace.event("GpuProfiler", "EventEndWork", QueueId=graphics[0],
                        GPUTimestampBOP=trace.cycle(t + (0.015 if case == "names" else 0.010)))
            if case == "frame_fallback":
                trace.event("GpuProfiler", "EventBeginWork", QueueId=compute[0], GPUTimestampTOP=trace.cycle(t + 0.002),
                            CPUTimestamp=trace.cycle(t + 0.002))
                trace.event("GpuProfiler", "EventEndWork", QueueId=compute[0], GPUTimestampBOP=trace.cycle(t + 0.004))
                wait(compute, t + 0.004, t + 0.0045)
                begin(compute, "MobileSceneRender", t + 0.0025)
                scope(compute, "ComputePass", t + 0.003, t + 0.005)
                end(compute, t + 0.0055)
            if case == "gap_parents":
                trace.event("GpuProfiler", "EventBeginWork", QueueId=compute[0], GPUTimestampTOP=trace.cycle(t + 0.002),
                            CPUTimestamp=trace.cycle(t + 0.002))
                trace.event("GpuProfiler", "EventEndWork", QueueId=compute[0], GPUTimestampBOP=trace.cycle(t + 0.004))
                if frame == 1:
                    begin(compute, "MobileSceneRender", t + 0.0025)
                    scope(compute, "ComputePass", t + 0.003, t + 0.005)
                    end(compute, t + 0.0055)
                elif frame == 2:
                    begin(compute, "MobileSceneRender", t + 0.0025)
                    begin(compute, "OpenPass", t + 0.003)
                elif frame in (6, 7):
                    draw(compute, t + 0.003, t + 0.0035)


def summary_of(proxy, rid, arguments):
    """trace_gpu_pass_summary: its JSON result, or an {"error": ...} object."""
    return gpu_tool(proxy, rid, "trace_gpu_pass_summary", arguments)[1]


def breakdown_of(proxy, rid, arguments):
    """trace_gpu_pass_breakdown: its JSON result, or an {"error": ...} object."""
    return gpu_tool(proxy, rid, "trace_gpu_pass_breakdown", arguments)[1]


def exact(value, expected, tolerance=1e-6):
    """value is a number within tolerance of expected. The tools round ms to 2 decimals and seconds to 3, and the
    cycles of a written trace are exact, so a rounded value is the written one to about 1e-9."""
    return is_number(value) and abs(value - expected) <= tolerance


def gpu_regions(overview):
    """The regions of a trace_gpu_overview answer, as (start_frame, num_frames, start_time, end_time); None when it
    has none."""
    regions = overview.get("regions") if isinstance(overview, dict) else None
    if not isinstance(regions, list):
        return None
    return [tuple(region.get(key) if isinstance(region, dict) else None
                  for key in ("start_frame", "num_frames", "start_time", "end_time")) for region in regions]


def regions_are(found, expected):
    """found (gpu_regions) has the frames of expected exactly, and its times within 1e-6 s."""
    return (isinstance(found, list) and len(found) == len(expected)
            and all(got[:2] == want[:2] and exact(got[2], want[2]) and exact(got[3], want[3])
                    for got, want in zip(found, expected)))


def pass_queue(summary, name):
    """The queue name of a trace_gpu_pass_summary answer; empty when it is not there."""
    queues = summary.get("queues")
    queues = queues if isinstance(queues, list) else []
    return next((queue for queue in queues if isinstance(queue, dict) and queue.get("name") == name), {})


def names_of(queue, key="passes"):
    """The names of the passes of a trace_gpu_pass_summary queue, in their order; None when it has no pass list. key:
    "outside_scopes" for the scopes outside the scene scope."""
    passes = queue.get(key)
    if not isinstance(passes, list):
        return None
    return [row.get("name") if isinstance(row, dict) else None for row in passes]


def pass_row(queue, name, key="passes"):
    """The pass name of a trace_gpu_pass_summary queue; empty when it is not there. key: as for names_of."""
    passes = queue.get(key)
    passes = passes if isinstance(passes, list) else []
    return next((row for row in passes if isinstance(row, dict) and row.get("name") == name), {})


def pass_row_is(row, gpu_frames, frame_count, total_ms, low_ms, high_ms, busy_ms, wait_ms=0.0, draw_count=0):
    """row is a trace_gpu_pass_summary pass with exactly these values, where ms_per_frame is total_ms over the
    gpu_frames of the answer, and time_ms has only min, avg and max, with avg total_ms over frame_count."""
    time_ms = row.get("time_ms")
    return (row.get("frame_count") == frame_count and exact(row.get("total_ms"), total_ms)
            and exact(row.get("ms_per_frame"), round(total_ms / gpu_frames, 2))
            and isinstance(time_ms, dict) and set(time_ms) == {"min", "avg", "max"}
            and exact(time_ms["min"], low_ms) and exact(time_ms["avg"], round(total_ms / frame_count, 2))
            and exact(time_ms["max"], high_ms) and exact(row.get("busy_ms"), busy_ms)
            and exact(row.get("wait_ms"), wait_ms) and row.get("draw_count") == draw_count)


def breakdown_entries(breakdown):
    """The (pass, queue) of each entry of a trace_gpu_pass_breakdown answer, in their order; None when it has no entry
    list."""
    entries = breakdown.get("passes")
    if not isinstance(entries, list):
        return None
    return [(entry.get("pass"), entry.get("queue")) if isinstance(entry, dict) else None for entry in entries]


def breakdown_entry(breakdown, name):
    """The first entry of the pass name of a trace_gpu_pass_breakdown answer; empty when it is not there."""
    entries = breakdown.get("passes")
    entries = entries if isinstance(entries, list) else []
    return next((entry for entry in entries if isinstance(entry, dict) and entry.get("pass") == name), {})


def breakdown_entry_is(entry, queue, gpu_frames, frame_count, total_ms, busy_ms, wait_ms=0.0, draw_count=0, draw_ms=0.0,
                       groups=(), group_count=None):
    """entry is a trace_gpu_pass_breakdown entry on queue with exactly these keys and values, where ms_per_frame is
    total_ms over the gpu_frames of the answer. groups, in their order: (the material and mesh keys of the group, its
    draw_count, instance_count, total_ms and max_ms); its ms_per_frame is total_ms over gpu_frames, and its
    pct_of_pass is its share of the entry's total_ms. group_count is the number of groups when not given. With no
    draw, the entry has no group_count and no groups."""
    keys = {"pass", "queue", "frame_count", "total_ms", "ms_per_frame", "busy_ms", "wait_ms", "draw_count", "draw_ms"}
    listed = entry.get("groups", [])
    return (set(entry) == keys | ({"group_count", "groups"} if draw_count else set())
            and entry["queue"] == queue and entry["frame_count"] == frame_count and exact(entry["total_ms"], total_ms)
            and exact(entry["ms_per_frame"], round(total_ms / gpu_frames, 2)) and exact(entry["busy_ms"], busy_ms)
            and exact(entry["wait_ms"], wait_ms) and entry["draw_count"] == draw_count
            and exact(entry["draw_ms"], draw_ms)
            and (not draw_count or entry["group_count"] == (len(groups) if group_count is None else group_count))
            and isinstance(listed, list) and len(listed) == len(groups)
            and all(isinstance(group, dict)
                    and set(group) == set(names) | {"draw_count", "instance_count", "total_ms", "ms_per_frame",
                                                    "max_ms", "pct_of_pass"}
                    and all(group[key] == value for key, value in names.items())
                    and group["draw_count"] == draws and group["instance_count"] == instances
                    and exact(group["total_ms"], group_ms) and exact(group["max_ms"], max_ms)
                    and exact(group["ms_per_frame"], round(group_ms / gpu_frames, 2))
                    and exact(group["pct_of_pass"], round(group_ms / total_ms * 100, 2))
                    for group, (names, draws, instances, group_ms, max_ms) in zip(listed, groups)))


def check_gpu_trace(p, rids, has_draws, region_end):
    """The sections on a captured trace, loaded with include_gpu in p. has_draws: the trace has draw events.
    region_end: the end time of the first region of a trace with gaps in its GPU data, else None."""
    # With gaps the pass tools use only the first region, so the other tools are asked for it.
    limit = {} if region_end is None else {"end_time": region_end}
    # A range that goes past the first region has one more warning.
    cut = len(limit)
    section("the answer: the keys of the answer, of a queue and of a pass; the range and the queues of "
            "trace_gpu_queues, the frame count of trace_gpu_frame_summary; a queue with breadcrumbs has a pass parent, "
            "a pass list and a list of the scopes outside the scene scope, one without has only pass_count 0 and "
            "outside_scope_count 0; top_n passes at most in each list, 20 by default, the highest total_ms first")
    _, queues, is_error = gpu_tool(p, next(rids), "trace_gpu_queues", limit)
    need(not is_error and queue_list(queues), f"trace_gpu_queues {limit} answers ({str(queues)[:120]})")
    _, frames, is_error = gpu_tool(p, next(rids), "trace_gpu_frame_summary", dict(limit, top_n=1))
    need(not is_error and is_count(frames.get("gpu_frame_count")) and frames["gpu_frame_count"] > 0
         and is_number(frames.get("first_frame_s")) and is_number(frames.get("last_frame_s")),
         f"trace_gpu_frame_summary answers with frames ({str(frames)[:120]})")
    _, whole, is_error = pass_summary(p, next(rids), {"top_n": MAX_TOP_N})
    need(not is_error and queue_list(whole), f"trace_gpu_pass_summary top_n {MAX_TOP_N} answers with queues "
         f"({str(whole)[:160]}, isError {is_error})")
    _, default, is_error = pass_summary(p, next(rids), {})
    need(not is_error and queue_list(default), f"trace_gpu_pass_summary with no argument answers with queues "
         f"({str(default)[:160]}, isError {is_error})")
    count = whole.get("gpu_frame_count")
    for name, answer in (("top_n 100", whole), ("no argument", default)):
        expected = set(ANSWER_KEYS) | ({"warnings"} if "warnings" in answer else set())
        check(set(answer) == expected and answer.get("warnings", [""]) != [],
              f"{name}: exactly the keys, warnings only when not empty ({list(answer)})")
    # The range is the one of trace_gpu_queues, as it is: not rounded, so a caller can pass it back as a window.
    other = queues.get("range") if isinstance(queues.get("range"), dict) else {}
    check(whole.get("range") == {key: other.get(key) for key in RANGE_KEYS} and None not in whole["range"].values(),
          f"the range is start_s and end_s of trace_gpu_queues, with no other key ({whole.get('range')}, {other})")
    check(count == frames["gpu_frame_count"],
          f"gpu_frame_count {count} = the one of trace_gpu_frame_summary ({frames['gpu_frame_count']})")
    check(whole.get("top_n") == MAX_TOP_N and default.get("top_n") == DEFAULT_TOP_N,
          f"top_n: {MAX_TOP_N} as given, {DEFAULT_TOP_N} with no argument ({whole.get('top_n')}, "
          f"{default.get('top_n')})")
    trace_queues = queue_names(queues)
    check(queue_names(whole) == trace_queues and len(whole["queues"]) == len(trace_queues),
          f"the queues of trace_gpu_queues, in the same order ({queue_names(whole)})")
    with_passes = []
    for queue in queue_list(whole):
        name, rows, pass_count = queue.get("name"), queue.get("passes"), queue.get("pass_count")
        if "passes" not in queue:
            # No breadcrumb of the queue is in a GPU frame of the range.
            check(queue == {"name": name, "pass_count": 0, "outside_scope_count": 0},
                  f"{name}, with no pass list: only its name, pass_count 0 and outside_scope_count 0 ({queue})")
            continue
        info(f"{name}: pass_parent {queue.get('pass_parent')}, pass_count {pass_count}, first "
             f"{pass_names(queue)[:5]}")
        ok = check(set(queue) == {"name", "pass_parent", "pass_count", "passes", "outside_scope_count", "outside_scopes"}
                   and queue.get("pass_parent") in PASS_PARENTS and is_count(pass_count) and isinstance(rows, list)
                   and len(rows) == min(pass_count, MAX_TOP_N),
                   f"{name}: exactly name, pass_parent, pass_count, passes, outside_scope_count and outside_scopes; "
                   f"pass_parent one of {', '.join(PASS_PARENTS)}; min(pass_count, {MAX_TOP_N}) passes ({list(queue)}, "
                   f"{queue.get('pass_parent')}, {pass_count}, {len(rows) if isinstance(rows, list) else rows} passes)")
        outside, outside_count = queue.get("outside_scopes"), queue.get("outside_scope_count")
        outside = outside if isinstance(outside, list) else []
        info(f"{name}: outside_scope_count {outside_count}, first "
             f"{[row.get('name') for row in outside if isinstance(row, dict)][:5]}")
        totals = [row.get("total_ms") for row in outside if isinstance(row, dict)]
        listed = queue_named(default, name)
        ok = ok and check(is_count(outside_count) and isinstance(queue.get("outside_scopes"), list)
                          and len(outside) == min(outside_count, MAX_TOP_N)
                          and all(isinstance(row, dict) and is_pass(row) for row in outside)
                          and len({row["name"] for row in outside}) == len(outside)
                          and totals == sorted(totals, reverse=True)
                          and listed.get("outside_scopes") == outside[:DEFAULT_TOP_N]
                          and listed.get("outside_scope_count") == outside_count,
                          f"{name}: min(outside_scope_count, {MAX_TOP_N}) outside scopes, each with the keys of a pass, "
                          f"no name twice, the highest total_ms first; no argument lists the first {DEFAULT_TOP_N}, "
                          f"with the same outside_scope_count ({outside_count}, {len(outside)} listed, {totals[:5]})")
        not_passes = [str(row)[:80] for row in rows if not (isinstance(row, dict) and is_pass(row))] if ok else []
        ok = ok and check(not not_passes and len(set(pass_names(queue))) == len(rows),
                          f"{name}: each pass has exactly the keys {', '.join(PASS_KEYS)}, with time_ms exactly "
                          f"{', '.join(TIME_KEYS)}, and no name twice (not: {not_passes[:3]})")
        # The checks of the sections below use only the queues that passed, so a bad row fails here and stops nothing.
        if ok:
            with_passes.append(queue)
            totals = [row["total_ms"] for row in rows]
            check(totals == sorted(totals, reverse=True), f"{name}: the passes by total_ms, highest first "
                  f"({totals[:8]})")
            listed = queue_named(default, name)
            check(listed.get("passes") == rows[:DEFAULT_TOP_N] and listed.get("pass_count") == pass_count,
                  f"{name}, no argument: the first {DEFAULT_TOP_N} passes of top_n {MAX_TOP_N}, the same pass_count "
                  f"({len(passes_of(listed))} passes, pass_count {listed.get('pass_count')})")
    need(with_passes and any(queue["passes"] for queue in with_passes),
         f"a queue with passes ({[(queue.get('name'), queue.get('pass_count')) for queue in queue_list(whole)]})")

    section("the values of a pass and of an outside scope: 1 to gpu_frame_count frames; time_ms 0 <= min <= avg <= "
            "max <= total_ms, avg is total_ms over its frames, ms_per_frame is total_ms over the GPU frames of the "
            "range, so at most avg; busy_ms and wait_ms are 0 or more and together at most total_ms; the busy_ms of "
            "the passes and outside scopes of a queue add up to at most the queue's busy_ms in trace_gpu_queues, and "
            "so does wait_ms")
    queue_values = {queue.get("name"): queue for queue in queue_list(queues)}
    for queue in with_passes:
        name, rows = queue["name"], queue["passes"]
        # Rounding keeps the order of two values, so the order is checked as it is. A product of a rounded value is off
        # by half a hundredth for each time it is added.
        for what, listed in (("passes", rows), ("outside scopes", queue["outside_scopes"])):
            bad = [row["name"] for row in listed
                   if not (1 <= row["frame_count"] <= count
                           and 0 <= row["time_ms"]["min"] <= row["time_ms"]["avg"] <= row["time_ms"]["max"]
                           <= row["total_ms"]
                           and near(row["time_ms"]["avg"] * row["frame_count"], row["total_ms"],
                                    HALF_CENT * (row["frame_count"] + 1))
                           and near(row["ms_per_frame"] * count, row["total_ms"], HALF_CENT * (count + 1))
                           and row["ms_per_frame"] <= row["time_ms"]["avg"])]
            check(not bad, f"{name}: each of its {len(listed)} {what} has 1 to {count} frames, 0 <= min <= avg <= max "
                  "<= total_ms, avg x frame_count = total_ms and ms_per_frame x gpu_frame_count = total_ms within "
                  f"rounding, ms_per_frame <= avg (not: {bad[:5]})")
            bad = [row["name"] for row in listed
                   if not (row["busy_ms"] >= 0 and row["wait_ms"] >= 0
                           and row["busy_ms"] + row["wait_ms"] <= row["total_ms"] + ROUNDING)]
            check(not bad, f"{name}: each of its {what} has busy_ms >= 0, wait_ms >= 0 and busy_ms + wait_ms <= "
                  f"total_ms (not: {bad[:5]})")
        # Two passes of a queue never overlap, and no pass overlaps a scope outside the scene scope, so their work is at
        # most the queue's. With more passes than listed, the listed ones are a part of them.
        other = queue_values.get(name, {})
        every = rows + queue["outside_scopes"]
        for key in ("busy_ms", "wait_ms"):
            total = sum(row[key] for row in every)
            check(is_number(other.get(key)) and total <= other[key] + HALF_CENT * (len(every) + 1),
                  f"{name}: the {key} of its {len(rows)} passes and {len(queue['outside_scopes'])} outside scopes add "
                  f"up to {total:.2f}, at most the {key} of trace_gpu_queues, {other.get(key)}")

    section("windows: a pass counts in the GPU frame it begins in, so the frames, times and draws of two "
            "halves add up to the whole; gpu_frame_count is the one of trace_gpu_frame_summary for the same window; a "
            "window with no frame has gpu_frame_count 0, queues with only name, pass_count 0 and outside_scope_count "
            "0, and the no-breadcrumb warning")
    first, last = frames["first_frame_s"], frames["last_frame_s"]
    # The frame edges have 3 decimals: 1 ms more on each side holds every frame.
    a, c = first - 0.001, last + 0.001
    b = (a + c) / 2
    halves = {}
    for part, window in (("ac", (a, c)), ("ab", (a, b)), ("bc", (b, c))):
        arguments = {"start_time": window[0], "end_time": window[1]}
        _, answer, is_error = pass_summary(p, next(rids), dict(arguments, top_n=MAX_TOP_N))
        need(not is_error and queue_list(answer), f"[{window[0]:.3f}, {window[1]:.3f}) answers ({str(answer)[:100]})")
        _, other, is_error = gpu_tool(p, next(rids), "trace_gpu_frame_summary", arguments)
        check(not is_error and answer.get("gpu_frame_count") == other.get("gpu_frame_count"),
              f"[{window[0]:.3f}, {window[1]:.3f}): gpu_frame_count {answer.get('gpu_frame_count')} = the one of "
              f"trace_gpu_frame_summary ({other.get('gpu_frame_count')})")
        halves[part] = answer
    counts = {part: halves[part].get("gpu_frame_count") for part in halves}
    check(all(is_count(value) for value in counts.values()) and counts["ab"] + counts["bc"] == counts["ac"] == count,
          f"gpu_frame_count [a,b) {counts['ab']} + [b,c) {counts['bc']} = [a,c) {counts['ac']} = the whole trace "
          f"{count}")
    check(halves["ac"].get("queues") == whole.get("queues"), "[a,c), with every frame: the queues of the whole trace")
    for queue in with_passes:
        name = queue["name"]
        ab, bc = (queue_named(halves[part], name) for part in ("ab", "bc"))
        # A list with more rows than listed cannot be compared; the other list still is.
        for rows_key, count_key in (("passes", "pass_count"), ("outside_scopes", "outside_scope_count")):
            if max(queue[count_key], ab.get(count_key, 0), bc.get(count_key, 0)) > MAX_TOP_N:
                info(f"skipped: the halves of the {rows_key} of {name}, more than {MAX_TOP_N}")
                continue
            ab_rows, bc_rows = ({row.get("name"): row for row in (half.get(rows_key) or []) if isinstance(row, dict)}
                                for half in (ab, bc))
            bad = []
            for row in queue[rows_key]:
                parts = [rows[row["name"]] for rows in (ab_rows, bc_rows) if row["name"] in rows]
                # A row is in the half that its frames are in: in one of them at least, with its frames split over
                # them.
                if not (parts and all(is_pass(part) for part in parts)
                        and sum(part["frame_count"] for part in parts) == row["frame_count"]
                        and sum(part["draw_count"] for part in parts) == row["draw_count"]
                        and all(near(sum(part[key] for part in parts), row[key])
                                for key in ("total_ms", "busy_ms", "wait_ms"))):
                    bad.append(row["name"])
            check(not bad and set(ab_rows) | set(bc_rows) == {row["name"] for row in queue[rows_key]}
                  and all(len(rows) == half.get(count_key) for rows, half in ((ab_rows, ab), (bc_rows, bc))),
                  f"{name}: each of its {len(queue[rows_key])} {rows_key} is in [a,b) or [b,c), and its frame_count, "
                  f"total_ms, busy_ms, wait_ms and draw_count of [a,b) and [b,c) add up to the whole trace; each half "
                  f"has as many rows as its {count_key} (not: {bad[:5]}, [a,b) {len(ab_rows)} rows and "
                  f"{ab.get(count_key)}, [b,c) {len(bc_rows)} rows and {bc.get(count_key)})")
    _, empty, is_error = pass_summary(p, next(rids), {"start_time": last + 10})
    # After the GPU data, the range is 0 to 0, as in trace_gpu_queues.
    check(not is_error and empty.get("gpu_frame_count") == 0 and empty.get("range") == {"start_s": 0, "end_s": 0}
          and empty.get("queues") == [{"name": name, "pass_count": 0, "outside_scope_count": 0} for name in trace_queues]
          and len(warnings_with(empty, NO_BREADCRUMB_PHRASE)) == 1,
          "start_time last_frame_s + 10: gpu_frame_count 0, the range 0 to 0, every queue with only its name, "
          f"pass_count 0 and outside_scope_count 0, one warning with '{NO_BREADCRUMB_PHRASE}' ({str(empty)[:300]}, "
          f"isError {is_error})")
    by_name = {queue.get("name"): queue for queue in queue_list(default)}

    section("filter and top_n: filter keeps the passes whose name holds the text, in any case, with their values, and "
            "pass_count counts them; a filter that matches no pass leaves pass_parent, pass_count 0 and an empty pass "
            "list, with no warning for it; an empty filter is no filter; top_n 0 gives an empty pass list and the same "
            "pass_count, top_n 1 the first pass; the scopes outside the scene scope follow the same rules, in their "
            "own list")
    # A part of the name of the pass with the most time, from inside the name, so it is not its start.
    top_name = next(row["name"] for queue in with_passes for row in queue["passes"])
    text = top_name[len(top_name) // 4:len(top_name) // 4 + 4]
    info(f"the filter text: '{text}', from the pass {top_name}")
    value = text.upper()
    _, answer, is_error = pass_summary(p, next(rids), {"filter": value, "top_n": MAX_TOP_N})
    need(not is_error and queue_list(answer), f"filter '{value}' answers ({str(answer)[:120]})")
    filtered = answer
    for queue in with_passes:
        other = queue_named(answer, queue["name"])
        check(other.get("pass_parent") == queue["pass_parent"],
              f"filter '{value}', {queue['name']}: the same pass_parent ({other.get('pass_parent')})")
        # A list with more rows than listed cannot be compared; the other list still is.
        for key, count_key in (("passes", "pass_count"), ("outside_scopes", "outside_scope_count")):
            if queue[count_key] > MAX_TOP_N:
                info(f"skipped: filter '{value}' on the {key} of {queue['name']}, more than {MAX_TOP_N}")
                continue
            expected = [row for row in queue[key] if text.lower() in row["name"].lower()]
            check(other.get(key) == expected and other.get(count_key) == len(expected),
                  f"filter '{value}', {queue['name']}: the {len(expected)} {key} with the text in their name, in any "
                  f"case, as with no filter; {count_key} counts them ({(names_of(other, key) or [])[:5]}, {count_key} "
                  f"{other.get(count_key)})")
    check(any(queue.get("pass_count") for queue in queue_list(filtered)), f"filter '{value}': a queue has a pass")
    _, answer, is_error = pass_summary(p, next(rids), {"filter": "no pass has this name"})
    expected = [{"name": queue["name"], "pass_parent": queue["pass_parent"], "pass_count": 0, "passes": [],
                 "outside_scope_count": 0, "outside_scopes": []}
                if "passes" in queue else queue for queue in queue_list(whole)]
    check(not is_error and answer.get("queues") == expected and not warnings_with(answer, NO_BREADCRUMB_PHRASE)
          and answer.get("gpu_frame_count") == whole.get("gpu_frame_count"),
          "a filter that matches no pass: every queue with breadcrumbs keeps pass_parent, with pass_count 0, "
          "outside_scope_count 0 and two empty lists; the same gpu_frame_count; no warning with "
          f"'{NO_BREADCRUMB_PHRASE}' ({str(answer)[:300]})")
    _, answer, is_error = pass_summary(p, next(rids), {"filter": ""})
    check(not is_error and answer == default, f"an empty filter: the answer of no argument (isError {is_error})")
    _, answer, is_error = pass_summary(p, next(rids), {"top_n": 0})
    expected = [dict(queue, passes=[], outside_scopes=[]) if "passes" in queue else queue for queue in queue_list(whole)]
    check(not is_error and answer.get("top_n") == 0 and answer.get("queues") == expected,
          "top_n 0: top_n 0, every pass list and outside scope list empty, the pass_count and outside_scope_count of "
          f"the whole trace ({str(answer)[:300]})")
    _, answer, is_error = pass_summary(p, next(rids), {"top_n": 1})
    expected = [dict(queue, passes=queue["passes"][:1], outside_scopes=queue["outside_scopes"][:1])
                if "passes" in queue else queue for queue in queue_list(whole)]
    check(not is_error and answer.get("top_n") == 1 and answer.get("queues") == expected,
          f"top_n 1: top_n 1, the first pass and the first outside scope of each queue ({str(answer)[:300]})")

    section("queue: a queue type, in any case, lists the queues of that type, and a queue name that queue, each as "
            "with no argument; all, in any case, is every queue")
    kinds = {}
    for queue in queue_list(queues):
        kinds.setdefault(queue.get("type"), []).append(queue.get("name"))
    for kind, names in kinds.items():
        value = str(kind).upper()
        _, answer, is_error = pass_summary(p, next(rids), {"queue": value})
        check(not is_error and answer.get("queues") == [by_name.get(name) for name in names]
              and answer.get("range") == default.get("range")
              and answer.get("gpu_frame_count") == default.get("gpu_frame_count"),
              f"queue '{value}': only {', '.join(names)}, as with no argument; the same range and gpu_frame_count "
              f"({queue_names(answer)}, isError {is_error})")
    for name in by_name:
        _, answer, is_error = pass_summary(p, next(rids), {"queue": name})
        check(not is_error and answer.get("queues") == [by_name[name]],
              f"queue '{name}': only that queue, as with no argument ({queue_names(answer)}, isError {is_error})")
    value = "ALL"
    _, answer, is_error = pass_summary(p, next(rids), {"queue": value})
    check(not is_error and answer == default, f"queue '{value}': the answer of no argument (isError {is_error})")

    section("argument errors: -32602; queue is not empty, top_n is 0 or more, the times as for trace_gpu_queues, an "
            "argument of another tool is unknown; top_n above 100 is 100; start_time -1 is omitted")
    for arguments, what in (({"queue": ""}, "queue empty"), ({"top_n": -1}, "top_n negative"),
                            ({"start_time": 5, "end_time": 5}, "start_time = end_time"),
                            ({"start_time": 1e306}, "start_time out of range"),
                            ({"pass": "x"}, "pass, not a parameter")):
        msg, _, _ = pass_summary(p, next(rids), arguments)
        check(protocol_error(msg)[0] == -32602, f"{what} {arguments}: -32602 ({str(msg)[:120]})")
    _, answer, is_error = pass_summary(p, next(rids), {"top_n": 500})
    check(not is_error and answer.get("top_n") == MAX_TOP_N and answer.get("queues") == whole.get("queues"),
          f"top_n 500: top_n {MAX_TOP_N}, and its answer ({answer.get('top_n')}, isError {is_error})")
    _, answer, is_error = pass_summary(p, next(rids), {"start_time": -1})
    check(not is_error and answer == default, f"start_time -1: the answer of no argument (isError {is_error})")

    section("argument names in any case: QUEUE, Top_N, FILTER, START_TIME and End_Time give the answer of queue, "
            "top_n, filter, start_time and end_time")
    rng = whole.get("range", {})
    middle = (rng.get("start_s", 0) + rng.get("end_s", 0)) / 2
    arguments = {"queue": queue_names(default)[0], "top_n": 3, "filter": text, "start_time": rng.get("start_s", 0),
                 "end_time": middle}
    _, lower_keys, is_error = pass_summary(p, next(rids), arguments)
    need(not is_error and queue_list(lower_keys), f"{arguments} answers ({str(lower_keys)[:120]})")
    _, upper_keys, is_error = pass_summary(p, next(rids), {"QUEUE": arguments["queue"], "Top_N": 3, "FILTER": text,
                                                           "START_TIME": arguments["start_time"],
                                                           "End_Time": middle})
    check(not is_error and upper_keys == lower_keys and upper_keys.get("top_n") == 3
          and queue_names(upper_keys) == [arguments["queue"]],
          "QUEUE, Top_N, FILTER, START_TIME and End_Time: the same answer, with top_n 3 and one queue "
          f"(isError {is_error})")

    section("the breakdown answer: the keys of the answer and of an entry; the range and gpu_frame_count of "
            "trace_gpu_pass_summary; group_by material and top_n 15 by default; one entry per name and queue, in the "
            "order of the names, then of the queues; each pass of trace_gpu_pass_summary has an entry with at least "
            "its frames, time and draws; ms_per_frame is total_ms over the GPU frames; busy_ms + wait_ms <= total_ms; "
            "draw_ms <= total_ms; the draw-events-on warning with draw events, else the no-draw-events one; "
            "top_n above 100 is 100")
    # The names of the passes with the most time, each once.
    names = []
    for row in sorted((row for queue in with_passes for row in queue["passes"]), key=lambda row: -row["total_ms"]):
        if row["name"] not in names:
            names.append(row["name"])
    names = need(names[:6], "trace_gpu_pass_summary has pass names")
    info(f"the pass names: {names}")
    _, breakdown, is_error = pass_breakdown(p, next(rids), {"pass": names, "top_n": MAX_TOP_N})
    need(not is_error and entries_of(breakdown), f"trace_gpu_pass_breakdown of {len(names)} names with top_n "
         f"{MAX_TOP_N} answers with entries ({str(breakdown)[:160]}, isError {is_error})")
    _, breakdown_default, is_error = pass_breakdown(p, next(rids), {"pass": names})
    need(not is_error and entries_of(breakdown_default), f"trace_gpu_pass_breakdown with no top_n answers with "
         f"entries ({str(breakdown_default)[:160]}, isError {is_error})")
    for name, answer in ((f"top_n {MAX_TOP_N}", breakdown), ("no top_n", breakdown_default)):
        check(set(answer) == set(BREAKDOWN_KEYS) and isinstance(answer["warnings"], list) and answer["warnings"],
              f"{name}: exactly the keys {', '.join(BREAKDOWN_KEYS)}, with a warning ({list(answer)})")
    check(breakdown.get("range") == whole.get("range") and None not in whole["range"].values()
          and breakdown.get("gpu_frame_count") == count,
          f"the range and gpu_frame_count of trace_gpu_pass_summary ({breakdown.get('range')}, "
          f"{breakdown.get('gpu_frame_count')}; {whole.get('range')}, {count})")
    check((breakdown.get("group_by"), breakdown.get("top_n")) == ("material", MAX_TOP_N)
          and (breakdown_default.get("group_by"), breakdown_default.get("top_n")) == ("material", DEFAULT_GROUP_TOP_N),
          f"group_by material with no group_by; top_n {MAX_TOP_N} as given, {DEFAULT_GROUP_TOP_N} with no top_n "
          f"({breakdown.get('group_by')}, {breakdown.get('top_n')}; {breakdown_default.get('group_by')}, "
          f"{breakdown_default.get('top_n')})")
    # A name of the summary has an instance, so no entry here is the one of a name with no instance.
    not_entries = [str(entry)[:80] for entry in breakdown["passes"]
                   if not (isinstance(entry, dict) and is_entry(entry))]
    need(not not_entries, f"each of the {len(breakdown['passes'])} entries has exactly the keys "
         f"{', '.join(ENTRY_KEYS)}, with group_count and groups exactly when draw_count is above 0 (not: "
         f"{not_entries[:3]})")
    entries = breakdown["passes"]
    order = {name: index for index, name in enumerate(queue_names(queues))}
    ids = entry_ids(breakdown)
    by_id = dict(zip(ids, entries))
    check(len(by_id) == len(ids) and all(queue in order for _, queue in ids)
          and {name for name, _ in ids} == set(names)
          and ids == sorted(ids, key=lambda entry_id: (names.index(entry_id[0]), order[entry_id[1]])),
          "each name has an entry, as it was given; no name and queue twice; the entries in the order of the names, "
          f"then of the queues of trace_gpu_queues ({ids[:6]})")
    # The breakdown matches a name at any depth, the summary only at the pass level: its entry has the pass or more.
    rows = [(queue["name"], row) for queue in with_passes for row in queue["passes"]
            if row["name"] in names]
    bad = [(row["name"], name) for name, row in rows
           if not ((row["name"], name) in by_id and by_id[(row["name"], name)]["frame_count"] >= row["frame_count"]
                   and by_id[(row["name"], name)]["total_ms"] >= row["total_ms"] - ROUNDING
                   and by_id[(row["name"], name)]["draw_count"] >= row["draw_count"])]
    check(rows and not bad, f"each of the {len(rows)} passes of trace_gpu_pass_summary with one of the names has an "
          f"entry on its queue, with at least its frame_count, total_ms and draw_count (not: {bad[:5]})")
    bad = [entry_id for entry_id, entry in by_id.items()
           if not (entry["frame_count"] <= count
                   and near(entry["ms_per_frame"] * count, entry["total_ms"], HALF_CENT * (count + 1))
                   and entry["busy_ms"] >= 0 and entry["wait_ms"] >= 0
                   and entry["busy_ms"] + entry["wait_ms"] <= entry["total_ms"] + ROUNDING
                   and 0 <= entry["draw_ms"] <= entry["total_ms"] + HALF_CENT)]
    check(not bad, f"each of the {len(entries)} entries has 1 to {count} frames, ms_per_frame x gpu_frame_count = "
          "total_ms within rounding, busy_ms >= 0, wait_ms >= 0, busy_ms + wait_ms <= total_ms, and 0 <= draw_ms <= "
          f"total_ms (not: {bad[:5]})")
    phrase = DRAW_EVENTS_ON_PHRASE if has_draws else NO_DRAW_EVENTS_PHRASE
    # The draws of a trace with gaps can all be after the first region: the range then has none.
    no_draws = len(warnings_with(breakdown, NO_DRAWS_IN_RANGE_PHRASE))
    check(len(breakdown["warnings"]) == 1 + cut + no_draws and len(warnings_with(breakdown, phrase)) == 1
          and len(warnings_with(breakdown, GPU_RANGE_CUT_PHRASE)) == cut
          and (no_draws == 0 or (has_draws and cut and not any(entry["draw_count"] for entry in entries))),
          f"one warning with '{phrase}', the trace has {'' if has_draws else 'no '}draw events, and {cut} with "
          f"'{GPU_RANGE_CUT_PHRASE}'; no other warning, but one with '{NO_DRAWS_IN_RANGE_PHRASE}' when the range was "
          f"cut and no entry has a draw ({breakdown['warnings']})")
    _, answer, is_error = pass_breakdown(p, next(rids), {"pass": names, "top_n": 500})
    check(not is_error and answer == breakdown, f"top_n 500: the answer of top_n {MAX_TOP_N}, with top_n {MAX_TOP_N} "
          f"({answer.get('top_n')}, isError {is_error})")

    section("breakdown windows: an instance counts in the GPU frame it begins in, so the frames, times and "
            "draws of two halves add up to the whole, and so do the draws of each group; a window with no frame has "
            "gpu_frame_count 0, each name with queue null and frame_count 0, and the no-breadcrumb warning")
    halves = {}
    for part, window in (("ac", (a, c)), ("ab", (a, b)), ("bc", (b, c))):
        _, answer, is_error = pass_breakdown(p, next(rids), {"pass": names, "top_n": MAX_TOP_N,
                                                            "start_time": window[0], "end_time": window[1]})
        need(not is_error and len(entries_of(answer)) >= len(names),
             f"[{window[0]:.3f}, {window[1]:.3f}) answers with an entry or more per name ({str(answer)[:100]})")
        halves[part] = answer
    check(halves["ac"].get("passes") == entries and halves["ac"].get("gpu_frame_count") == count,
          "[a,c), with every frame: the entries and gpu_frame_count of the whole trace")
    counts = {part: halves[part].get("gpu_frame_count") for part in halves}
    check(all(is_count(value) and value > 0 for value in counts.values()) and counts["ab"] + counts["bc"] == count,
          f"gpu_frame_count [a,b) {counts['ab']} + [b,c) {counts['bc']} = the whole trace {count}, each above 0")
    ab_entries, bc_entries = (dict(zip(entry_ids(halves[part]), entries_of(halves[part]))) for part in ("ab", "bc"))
    bad, grouped = [], 0
    for entry_id, entry in by_id.items():
        parts = [found[entry_id] for found in (ab_entries, bc_entries) if entry_id in found]
        ok = (parts and all(is_entry(part) for part in parts)
              and all(sum(part[key] for part in parts) == entry[key] for key in ("frame_count", "draw_count"))
              and all(near(sum(part[key] for part in parts), entry[key])
                      for key in ("total_ms", "busy_ms", "wait_ms", "draw_ms")))
        if ok and "groups" in entry and entry["group_count"] <= MAX_TOP_N:
            # Every group is listed in the whole, so in the halves too.
            grouped += 1
            sums = {}
            for group in (group for part in parts for group in part.get("groups", [])):
                draws, instances = sums.get(group_id(group), (0, 0))
                sums[group_id(group)] = (draws + group["draw_count"], instances + group["instance_count"])
            ok = sums == {group_id(group): (group["draw_count"], group["instance_count"]) for group in entry["groups"]}
        if not ok:
            bad.append(entry_id)
    check(not bad,
          f"each of the {len(entries)} entries is in [a,b) or [b,c), and its frame_count, total_ms, busy_ms, wait_ms, "
          f"draw_count and draw_ms of [a,b) and [b,c) add up to the whole trace; for the {grouped} entries with all "
          f"groups listed, the draw_count and instance_count of each group add up too (not: {bad[:5]})")
    _, empty, is_error = pass_breakdown(p, next(rids), {"pass": names, "start_time": last + 10})
    check(not is_error and empty.get("gpu_frame_count") == 0 and empty.get("range") == {"start_s": 0, "end_s": 0}
          and empty.get("passes") == [no_instance(name) for name in names]
          and len(warnings_with(empty, NO_BREADCRUMB_PHRASE)) == 1
          and len(warnings_with(empty, NO_DRAWS_IN_RANGE_PHRASE)) == (1 if has_draws else 0)
          and len(warnings_with(empty, GPU_RANGE_CUT_PHRASE)) == cut
          and len(empty.get("warnings", [])) == (3 if has_draws else 2) + cut,
          f"start_time last_frame_s + 10: gpu_frame_count 0, the range 0 to 0, each name with only queue null and "
          f"frame_count 0, one warning with '{NO_BREADCRUMB_PHRASE}', one with '{NO_DRAWS_IN_RANGE_PHRASE}' exactly "
          f"when the trace has draw events, and {cut} with '{GPU_RANGE_CUT_PHRASE}' ({str(empty)[:400]}, isError "
          f"{is_error})")

    section("breakdown names: a name that is not in the trace, or is only a part of a name or longer than "
            "it, has one entry with queue null and frame_count 0; the entries follow the order of the names; Frame "
            "has entries only on queues with breadcrumbs, in their order, each with more than one frame; Frame - 1 "
            "finds nothing")
    name = names[0]
    unknown = "no scope has this name"
    need(len(names) >= 2, f"two pass names or more ({names})")
    # A name matches a whole name: not a part of it, and not a longer text.
    # The name less its last letter, when no scope of the trace has that name.
    part = name[:-1]
    if part:
        _, answer, is_error = pass_breakdown(p, next(rids), {"pass": [part], "top_n": 0})
        need(not is_error and entries_of(answer), f"pass '{part}' answers with an entry ({str(answer)[:160]})")
    if not part or entries_of(answer) != [no_instance(part)]:
        part = unknown + " 2"
    mixed = [names[-1], unknown, part, name + " x", names[0]]
    for order in (mixed, mixed[::-1]):
        _, answer, is_error = pass_breakdown(p, next(rids), {"pass": order, "top_n": MAX_TOP_N})
        expected = [entry for other in order
                    for entry in ([found for found in entries_of(breakdown) if found["pass"] == other]
                                  or [no_instance(other)])]
        check(not is_error and answer.get("passes") == expected,
              f"pass {order}: the entries of the first name, then of the next, as in the answer for all the names; "
              f"queue null and frame_count 0 for '{unknown}', '{part}' and '{name} x' ({entry_ids(answer)}, "
              f"isError {is_error})")
    with_breadcrumbs = [queue["name"] for queue in queue_list(whole) if "passes" in queue]
    _, answer, is_error = pass_breakdown(p, next(rids), {"pass": ["Frame"], "top_n": 0})
    found = entries_of(answer)
    # A queue with breadcrumbs can have no Frame scope: a compute queue with only a scene scope.
    on_queues = [queue for _, queue in entry_ids(answer)]
    check(not is_error and on_queues and on_queues == [queue for queue in with_breadcrumbs if queue in on_queues]
          and all(is_entry(entry) and entry["pass"] == "Frame" and entry["frame_count"] > 1 for entry in found),
          f"pass 'Frame': an entry or more, only on queues with breadcrumbs ({', '.join(with_breadcrumbs)}), in their "
          f"order and one per queue, each with frame_count above 1 "
          f"({[(entry.get('queue'), entry.get('frame_count')) for entry in found]}, isError {is_error})")
    _, answer, is_error = pass_breakdown(p, next(rids), {"pass": ["Frame - 1"]})
    check(not is_error and answer.get("passes") == [no_instance("Frame - 1")],
          "pass 'Frame - 1': queue null and frame_count 0, the Frame scope has the timer name alone "
          f"({str(answer.get('passes'))[:200]}, isError {is_error})")

    section("breakdown queue: a queue type, in any case, gives the entries on the queues of that type, and a queue "
            "name the ones on that queue, each as with no queue; a name with no instance there has queue null and "
            "frame_count 0; all, in any case, is every queue")
    _, base, is_error = pass_breakdown(p, next(rids), {"pass": names})
    need(not is_error and entries_of(base), f"trace_gpu_pass_breakdown of the names answers ({str(base)[:120]})")
    for kind, kind_names in kinds.items():
        value = str(kind).upper()
        _, answer, is_error = pass_breakdown(p, next(rids), {"pass": names, "queue": value})
        check(not is_error and answer.get("passes") == entries_on(base, names, kind_names)
              and answer.get("range") == base.get("range")
              and answer.get("gpu_frame_count") == base.get("gpu_frame_count"),
              f"queue '{value}': the entries on {', '.join(kind_names)}, as with no queue, and queue null for a "
              f"name with none there; the same range and gpu_frame_count ({entry_ids(answer)[:6]}, isError "
              f"{is_error})")
    for name in by_name:
        _, answer, is_error = pass_breakdown(p, next(rids), {"pass": names, "queue": name})
        check(not is_error and answer.get("passes") == entries_on(base, names, [name]),
              f"queue '{name}': the entries on that queue, as with no queue, and queue null for a name with none "
              f"there ({entry_ids(answer)[:6]}, isError {is_error})")
    value = "ALL"
    _, answer, is_error = pass_breakdown(p, next(rids), {"pass": names, "queue": value})
    check(not is_error and answer == base, f"queue '{value}': the answer of no queue (isError {is_error})")

    section("breakdown argument errors: -32602; pass is required, and is an array of 1 to 20 names that are not "
            "empty; group_by one of its three values; an argument of another tool is unknown; top_n is 0 or more; "
            "20 names are valid; a group_by value in any case; start_time -1 is omitted")
    name = names[0]
    for arguments, what in (({}, "no pass"), ({"pass": name}, "pass a string"), ({"pass": []}, "pass an empty array"),
                            ({"pass": [name, ""]}, "an empty name"),
                            ({"pass": [f"x{index}" for index in range(MAX_PASS_NAMES + 1)]}, "21 names"),
                            ({"pass": [name], "group_by": "name"}, "group_by unknown"),
                            ({"pass": [name], "filter": "x"}, "filter, not a parameter"),
                            ({"pass": [name], "top_n": -1}, "top_n negative")):
        msg, _, _ = pass_breakdown(p, next(rids), arguments)
        check(protocol_error(msg)[0] == -32602, f"{what} {str(arguments)[:100]}: -32602 ({str(msg)[:120]})")
    many = [f"x{index}" for index in range(MAX_PASS_NAMES)]
    _, answer, is_error = pass_breakdown(p, next(rids), {"pass": many})
    check(not is_error and answer.get("passes") == [no_instance(other) for other in many],
          f"{MAX_PASS_NAMES} names that are not in the trace: no error, {MAX_PASS_NAMES} entries with queue null and "
          f"frame_count 0, in their order ({str(answer)[:160]}, isError {is_error})")
    _, lower_value, is_error = pass_breakdown(p, next(rids), {"pass": names, "group_by": "material_mesh"})
    need(not is_error and entries_of(lower_value), f"group_by material_mesh answers ({str(lower_value)[:120]})")
    _, answer, is_error = pass_breakdown(p, next(rids), {"pass": names, "group_by": "Material_MESH"})
    check(not is_error and answer == lower_value and answer.get("group_by") == "material_mesh",
          "group_by 'Material_MESH': the answer of material_mesh, with group_by material_mesh "
          f"({answer.get('group_by')}, isError {is_error})")
    _, answer, is_error = pass_breakdown(p, next(rids), {"pass": names, "start_time": -1})
    check(not is_error and answer == base, f"start_time -1: the answer of no start_time (isError {is_error})")

    section("breakdown argument names in any case: PASS, Group_By, TOP_N, START_TIME, End_Time and QUEUE give the "
            "answer of pass, group_by, top_n, start_time, end_time and queue")
    arguments = {"pass": names[:2], "group_by": "mesh", "top_n": 3, "start_time": rng.get("start_s", 0),
                 "end_time": middle, "queue": queue_names(default)[0]}
    _, lower_keys, is_error = pass_breakdown(p, next(rids), arguments)
    need(not is_error and entries_of(lower_keys), f"{arguments} answers ({str(lower_keys)[:120]})")
    _, upper_keys, is_error = pass_breakdown(p, next(rids), {"PASS": names[:2], "Group_By": "mesh", "TOP_N": 3,
                                                            "START_TIME": arguments["start_time"],
                                                            "End_Time": middle, "QUEUE": arguments["queue"]})
    check(not is_error and upper_keys == lower_keys and upper_keys.get("top_n") == 3
          and upper_keys.get("group_by") == "mesh" and upper_keys.get("gpu_frame_count") != base["gpu_frame_count"]
          and all(queue in (None, arguments["queue"]) for _, queue in entry_ids(upper_keys)),
          "PASS, Group_By, TOP_N, START_TIME, End_Time and QUEUE: the same answer, with top_n 3, group_by mesh, "
          f"fewer GPU frames and one queue (isError {is_error})")


section("registry: describe_toolset trace-gpu has trace_gpu_pass_summary, with its parameters, top_n an integer; its "
        "description names include_gpu=true")
state = fresh_state("gpu_passes_registry")
p = Proxy(env_for(state, "gpu-passes-registry"), mode_args=())
described = p.tool_result(1, "describe_toolset", {"toolset_name": "trace-gpu"})
tool = described.get("trace_gpu_pass_summary") if isinstance(described, dict) else None
need(isinstance(tool, dict), f"the server starts and describe_toolset trace-gpu has trace_gpu_pass_summary "
     f"({str(described)[:100]})")
schema = tool.get("inputSchema", {}).get("properties", {})
# session_id is added by the registry to every tool that works on a trace.
check(set(schema) == {"start_time", "end_time", "queue", "top_n", "filter", "session_id"},
      "trace_gpu_pass_summary parameters: start_time, end_time, queue, top_n, filter and the registry's session_id "
      f"({sorted(schema)})")
types = {key: schema.get(key, {}).get("type") for key in ("start_time", "end_time", "queue", "top_n", "filter")}
check(types == {"start_time": "number", "end_time": "number", "queue": "string", "top_n": "integer",
                "filter": "string"},
      f"the times are numbers, queue and filter strings, top_n an integer ({types})")
# Only the name of the flag the caller must pass, not the description text.
check("include_gpu=true" in tool.get("description", ""), "the trace_gpu_pass_summary description names include_gpu=true")

section("no trace: before any trace_open, trace_gpu_pass_summary says that no trace is loaded, not that include_gpu is "
        "missing")
_, no_trace, is_error = pass_summary(p, 2, {})
check(is_error and "No trace loaded" in no_trace.get("error", "") and "include_gpu" not in no_trace.get("error", ""),
      f"no trace loaded, no include_gpu in the error ({str(no_trace)[:120]}, isError {is_error})")

section("breakdown registry and no trace: describe_toolset trace-gpu has trace_gpu_pass_breakdown, with its "
        "parameters; pass is an array of strings, and the only required one; group_by has its three "
        "values; its description names include_gpu=true; before any trace_open it says that no trace is loaded")
tool = described.get("trace_gpu_pass_breakdown")
need(isinstance(tool, dict), f"describe_toolset trace-gpu has trace_gpu_pass_breakdown ({sorted(described)})")
schema = tool.get("inputSchema", {})
properties = schema.get("properties", {})
check(set(properties) == {"pass", "group_by", "top_n", "start_time", "end_time", "queue", "session_id"},
      "trace_gpu_pass_breakdown parameters: pass, group_by, top_n, start_time, end_time, queue and the registry's "
      f"session_id ({sorted(properties)})")
types = {key: properties.get(key, {}).get("type")
         for key in ("pass", "group_by", "top_n", "start_time", "end_time", "queue")}
check(types == {"pass": "array", "group_by": "string", "top_n": "integer", "start_time": "number",
                "end_time": "number", "queue": "string"}
      and properties.get("pass", {}).get("items", {}).get("type") == "string",
      "pass is an array, with string items; group_by and queue strings, top_n an integer, the times "
      f"numbers ({types}, items {properties.get('pass', {}).get('items')})")
check(sorted(properties.get("group_by", {}).get("enum", [])) == ["material", "material_mesh", "mesh"],
      f"group_by has the values material, mesh and material_mesh ({properties.get('group_by', {}).get('enum')})")
check(schema.get("required") == ["pass"], f"only pass is required ({schema.get('required')})")
check("include_gpu=true" in tool.get("description", ""),
      "the trace_gpu_pass_breakdown description names include_gpu=true")
_, no_trace, is_error = pass_breakdown(p, 4, {"pass": ["Frame"]})
check(is_error and "No trace loaded" in no_trace.get("error", "") and "include_gpu" not in no_trace.get("error", ""),
      f"pass 'Frame': no trace loaded, no include_gpu in the error ({str(no_trace)[:120]}, isError {is_error})")
p.close()

if not have_trace(GPU_TRACE):
    info("skipped: the sections with GPU data (the answer, the values of a pass, windows, filter and queue, argument "
         "errors, argument names in any case, the breakdown sections, the GPU trace opened without include_gpu); set "
         "UIMCP_TEST_GPU_TRACE to a trace with GPU events and GPU breadcrumbs")
else:
    state = fresh_state("gpu_passes_gpu")
    rids = itertools.count(1)
    p = Proxy(env_for(state, "gpu-passes-gpu"), mode_args=())
    open_trace(p, next(rids), GPU_TRACE)
    _, view, is_error = gpu_tool(p, next(rids), "trace_gpu_overview", {})
    capabilities = view.get("capabilities")
    need(not is_error and gpu_regions(view) and isinstance(capabilities, dict)
         and is_count(capabilities.get("draw_scopes")),
         f"trace_gpu_overview answers with regions and capabilities ({str(view)[:120]})")
    regions = gpu_regions(view)
    if capabilities.get("breadcrumbs") is False:
        section("a captured trace with no GPU breadcrumbs: both pass tools give the no-breadcrumbs error, and the "
                "sections that need breadcrumbs are skipped")
        _, no_passes, is_error = pass_summary(p, next(rids), {})
        check(is_error and "no GPU breadcrumbs" in no_passes.get("error", ""),
              f"trace_gpu_pass_summary: the no-breadcrumbs error ({str(no_passes)[:160]}, isError {is_error})")
        _, no_passes, is_error = pass_breakdown(p, next(rids), {"pass": ["Frame"]})
        check(is_error and "no GPU breadcrumbs" in no_passes.get("error", ""),
              f"trace_gpu_pass_breakdown: the no-breadcrumbs error ({str(no_passes)[:160]}, isError {is_error})")
        info("skipped: the sections on the passes of the captured trace (the answer, the values of a pass, windows, "
             "filter and queue, argument errors, argument names in any case, the breakdown sections), "
             "UIMCP_TEST_GPU_TRACE has no GPU breadcrumbs")
    else:
        check_gpu_trace(p, rids, capabilities["draw_scopes"] > 0, regions[0][3] if len(regions) > 1 else None)
    p.close()

    section("without include_gpu: trace_gpu_pass_summary and trace_gpu_pass_breakdown are an error that asks for "
            "include_gpu=true, also for an unknown queue; the other arguments are still checked first")
    state = fresh_state("gpu_passes_opt_in")
    rids = itertools.count(1)
    p = Proxy(env_for(state, "gpu-passes-opt-in"), mode_args=())
    open_trace(p, next(rids), GPU_TRACE, False)
    _, not_analyzed, is_error = pass_summary(p, next(rids), {})
    check(is_error and "include_gpu=true" in not_analyzed.get("error", ""),
          f"an error that asks for include_gpu=true ({str(not_analyzed)[:120]}, isError {is_error})")
    # Whether a queue exists is known only with the GPU data, so it is checked after it.
    msg, not_analyzed, is_error = pass_summary(p, next(rids), {"queue": "no-such-queue"})
    check(is_error and "include_gpu=true" in not_analyzed.get("error", ""),
          f"queue unknown: the error that asks for include_gpu=true, not -32602 ({str(msg)[:160]})")
    msg, _, _ = pass_summary(p, next(rids), {"queue": ""})
    check(protocol_error(msg)[0] == -32602, f"queue empty: -32602 before the include_gpu check ({str(msg)[:120]})")
    for arguments, what in (({"pass": ["Frame"]}, "a pass"),
                            ({"pass": ["Frame"], "queue": "no-such-queue"}, "queue unknown")):
        msg, not_analyzed, is_error = pass_breakdown(p, next(rids), arguments)
        check(is_error and "include_gpu=true" in not_analyzed.get("error", ""),
              f"trace_gpu_pass_breakdown, {what}: the error that asks for include_gpu=true, not -32602 "
              f"({str(msg)[:160]})")
    msg, _, _ = pass_breakdown(p, next(rids), {"pass": ["Frame"], "queue": ""})
    check(protocol_error(msg)[0] == -32602,
          f"trace_gpu_pass_breakdown, queue empty: -32602 before the include_gpu check ({str(msg)[:120]})")
    p.close()

if not have_trace(SMALL_TRACE):
    info("skipped: the trace without GPU data; set UIMCP_TEST_TRACE to a trace with no GPU events")
else:
    section("no GPU data: a trace without GPU events, opened with include_gpu, gives the no-GPU-data error in both "
            "pass tools")
    state = fresh_state("gpu_passes_no_data")
    rids = itertools.count(1)
    p = Proxy(env_for(state, "gpu-passes-no-data"), mode_args=())
    no_gpu = open_trace(p, next(rids), SMALL_TRACE)
    if no_gpu.get("has_gpu_data") is True:
        info("skipped: the no-GPU-data checks, UIMCP_TEST_TRACE has GPU events; this section needs a trace without them")
    else:
        _, no_data, is_error = pass_summary(p, next(rids), {})
        check(is_error and "no GPU data" in no_data.get("error", ""),
              f"trace_gpu_pass_summary: the no-GPU-data error ({str(no_data)[:160]}, isError {is_error})")
        _, no_data, is_error = pass_breakdown(p, next(rids), {"pass": ["Frame"]})
        check(is_error and "no GPU data" in no_data.get("error", ""),
              f"trace_gpu_pass_breakdown: the no-GPU-data error ({str(no_data)[:160]}, isError {is_error})")
    p.close()

state = fresh_state("gpu_passes_written")
os.makedirs(state, exist_ok=True)
gpu_pass_traces = {case: os.path.join(state, f"gpu_passes_{case}.utrace") for case in GPU_PASS_CASES}
for case, path in gpu_pass_traces.items():
    write_gpu_passes_trace(path, case)
rids = itertools.count(1)
p = Proxy(env_for(state, "gpu-passes-written"), mode_args=())

# Frames 1 to 3 count, each with one scope of every pass, all inside the frame's GpuWork: a pass has 3 frames, the
# same time in each, and is busy all its time.
name_lengths = gpu_name_pass_lengths()
section('gpu pass names ("names"): trace_gpu_pass_summary names a pass by its timer name, then its values joined by a '
        'comma, then its format in square brackets, not filled in; a format of one specifier is left out, and a format '
        'with no value takes the place of the values; the text alone for a timer name with a specifier; an integer '
        'above 999,999,999 in hexadecimal; a long name is cut; the timer name alone for BitonicSortGPU, so one row for '
        'its two scopes, for a value that cannot be decoded, for a string that goes past the end of the metadata, and '
        'for bytes that are not CBOR; (unknown) for a map; trace_open warns about the five that cannot be decoded')
opened = open_trace(p, next(rids), gpu_pass_traces["names"])
undecoded = warnings_with(opened, GPU_UNDECODED_PHRASE)
check(len(undecoded) == 1 and f"{GRAPHICS}: 20" in undecoded[0],
      f"trace_open: one warning with '{GPU_UNDECODED_PHRASE}' and '{GRAPHICS}: 20', the ArrayValue, MapValue, "
      f"CutString, StrayBreak and HugeString breadcrumbs of 4 frames ({opened.get('warnings')})")
summary = summary_of(p, next(rids), {"top_n": 100})
queue = pass_queue(summary, GRAPHICS)
check(summary.get("gpu_frame_count") == 3 and queue.get("pass_parent") == "MobileSceneRender"
      and queue.get("pass_count") == len(name_lengths) and "warnings" not in summary,
      f"trace_gpu_pass_summary: 3 GPU frames, pass_parent MobileSceneRender, pass_count {len(name_lengths)}, no "
      f"warnings key (gpu_frame_count {summary.get('gpu_frame_count')}, pass_parent {queue.get('pass_parent')}, "
      f"pass_count {queue.get('pass_count')}, warnings {summary.get('warnings')})")
for name, length in name_lengths.items():
    row = pass_row(queue, name)
    check(pass_row_is(row, 3, 3, 3 * length, length, length, 3 * length),
          f"the pass {name[:60]}{'...' if len(name) > 60 else ''} ({len(name)} characters): 3 frames, {length:.2f} ms "
          f"in each, all busy ({str(row)[:200] if row else str(names_of(queue))[:300]})")
by_time = sorted(name_lengths, key=lambda name: name_lengths[name], reverse=True)
check(names_of(queue) == by_time, f"the passes are in the order of their total time, highest first "
      f"({[str(name)[:20] for name in names_of(queue) or []]})")
# The filter is a part of the name, so it finds a name by the text of its format too.
filtered = pass_queue(summary_of(p, next(rids), {"filter": "uploads %u"}), GRAPHICS)
check(filtered.get("pass_count") == 1 and names_of(filtered) == ["UpdateGPUScene - 1, 2 [Uploads %u Size %u]"],
      f"filter 'uploads %u': only the pass with that format in its name ({names_of(filtered)})")

# The Graphics queue has no scene scope, so its passes are the children of its Frame breadcrumbs.
# ParallelDraw and an RDGEvent with a pass inside are looked through: PassB and PassC are passes, and the
# draw next to PassC is in no pass. An RDGEvent with draws only is a pass, with its 2 draws. A draw is never a pass. The
# Compute queue has a scene scope of its own: the rule is per queue. ComputePass is 2 ms long: 1 ms inside the queue's
# GpuWork, 0.5 ms inside its GpuWait, and 0.5 ms idle.
section('gpu passes with no scene scope ("frame_fallback"): on a queue with no scene scope, '
        'pass_parent is Frame, the passes are the children of the Frame breadcrumbs, and a warning names the queue; '
        'ParallelDraw and an RDGEvent with a pass inside are looked through, an RDGEvent with draws only is a pass, '
        'also when its draws are in a ParallelDraw, and a draw is not; draw_count counts the draws under a pass; a '
        'queue with a scene scope keeps it, with no warning; busy_ms and wait_ms are the pass time inside GpuWork and '
        'GpuWait')
open_trace(p, next(rids), gpu_pass_traces["frame_fallback"])
summary = summary_of(p, next(rids), {})
no_scene = warnings_with(summary, "No scene scope")
check(len(no_scene) == 1 and GRAPHICS in no_scene[0] and COMPUTE not in no_scene[0]
      and len(warnings_with(summary, "Draw events")) == 1 and not warnings_with(summary, "No GPU breadcrumb"),
      f"trace_gpu_pass_summary warnings: one with 'No scene scope' that names {GRAPHICS} and not {COMPUTE}, one with "
      f"'Draw events', none with 'No GPU breadcrumb' ({summary.get('warnings')})")
queue = pass_queue(summary, GRAPHICS)
check(summary.get("gpu_frame_count") == 3 and queue.get("pass_parent") == "Frame" and queue.get("pass_count") == 5
      and names_of(queue) == ["RDGEvent - Leaf", "PassC", "PassB", "PassA", "RDGEvent - Split"],
      f"{GRAPHICS}: 3 GPU frames, pass_parent Frame, 5 passes: RDGEvent - Leaf, PassC, PassB, PassA, RDGEvent - "
      f"Split, whose only child is a ParallelDraw with a draw; no ParallelDraw, "
      f"RDGEvent - Outer or MaterialDrawEvent row (gpu_frame_count {summary.get('gpu_frame_count')}, pass_parent "
      f"{queue.get('pass_parent')}, pass_count {queue.get('pass_count')}, {names_of(queue)})")
for name, length, draws in (("RDGEvent - Leaf", 2.3, 6), ("PassC", 2.0, 3), ("PassB", 1.5, 0), ("PassA", 1.0, 0),
                            ("RDGEvent - Split", 0.3, 3)):
    row = pass_row(queue, name)
    check(pass_row_is(row, 3, 3, 3 * length, length, length, 3 * length, draw_count=draws),
          f"{GRAPHICS}, {name}: 3 frames, {length:.2f} ms in each, all busy, draw_count {draws} ({row})")
row = pass_row(queue, "Early", "outside_scopes")
check(queue.get("outside_scope_count") == 1 and names_of(queue, "outside_scopes") == ["Early"]
      and pass_row_is(row, 3, 3, 0.6, 0.2, 0.2, 0.6),
      f"{GRAPHICS}: one outside scope, Early, under no Frame breadcrumb: 3 frames, 0.20 ms in each, all busy "
      f"({queue.get('outside_scope_count')}, {names_of(queue, 'outside_scopes')}, {row})")
queue = pass_queue(summary, COMPUTE)
row = pass_row(queue, "ComputePass")
check(queue.get("pass_parent") == "MobileSceneRender" and names_of(queue) == ["ComputePass"]
      and pass_row_is(row, 3, 3, 6.0, 2.0, 2.0, 3.0, wait_ms=1.5)
      and queue.get("outside_scope_count") == 0 and queue.get("outside_scopes") == [],
      f"{COMPUTE}: pass_parent MobileSceneRender, one pass, ComputePass: 3 frames, 2.00 ms in each, busy_ms 3.00, "
      f"wait_ms 1.50; no outside scope (pass_parent {queue.get('pass_parent')}, {names_of(queue)}, {row}, "
      f"{queue.get('outside_scopes')})")
summary = summary_of(p, next(rids), {"queue": "compute"})
queues = summary.get("queues")
check(isinstance(queues, list) and [queue.get("name") for queue in queues] == [COMPUTE]
      and not warnings_with(summary, "No scene scope") and len(warnings_with(summary, "Draw events")) == 1,
      f"queue compute: only {COMPUTE}, no warning with 'No scene scope', the one with 'Draw events' stays "
      f"({str(summary)[:300]})")
# Only what a caller acts on: the names to choose from.
for tool, arguments in ((pass_summary, {"queue": "no-such-queue"}),
                        (pass_breakdown, {"pass": ["Frame"], "queue": "no-such-queue"})):
    msg, answer, is_error = tool(p, next(rids), arguments)
    error = str(answer.get("error", ""))
    check(is_error and protocol_error(msg)[0] is None and GRAPHICS in error and COMPUTE in error,
          f"queue unknown {arguments}: a tool error, not -32602, that names {GRAPHICS} and {COMPUTE} "
          f"({str(msg)[:200]})")

# In frame 2 the Frame, MobileSceneRender and OpenPass breadcrumbs have no end, so the Frame breadcrumb of frame 3
# begins inside them, and ends them: OpenPass is 18.5 ms long, from 2 ms in frame 2 to 0.5 ms in frame 3, with the last
# 8 ms of the GpuWork of frame 2 and the first 0.5 ms of the one of frame 3. Pass has frames 1 and 3.
section('gpu passes after breadcrumbs with no end ("open_pass"): when a Frame breadcrumb begins inside scopes left '
        'open, those scopes end at its begin; the open pass has a row, up to that time, and the passes of the later '
        'frames count')
opened = open_trace(p, next(rids), gpu_pass_traces["open_pass"])
summary = summary_of(p, next(rids), {})
queue = pass_queue(summary, GRAPHICS)
check("warnings" not in opened and "warnings" not in summary and summary.get("gpu_frame_count") == 3
      and queue.get("pass_parent") == "MobileSceneRender" and names_of(queue) == ["OpenPass", "Pass"],
      "trace_open and trace_gpu_pass_summary: no warnings key; 3 GPU frames, pass_parent MobileSceneRender, the "
      f"passes OpenPass, then Pass (trace_open {opened.get('warnings')}, {str(summary)[:300]})")
row = pass_row(queue, "OpenPass")
check(pass_row_is(row, 3, 1, 18.5, 18.5, 18.5, 8.5),
      f"OpenPass: 1 frame, frame 2, 18.50 ms, up to the Frame breadcrumb of frame 3, busy_ms 8.50 ({row})")
row = pass_row(queue, "Pass")
check(pass_row_is(row, 3, 2, 12.0, 6.0, 6.0, 12.0),
      f"Pass: 2 frames, 1 and 3, 6.00 ms in each, all busy ({row})")
window = {"start_time": gpu_frame_time(3) - 0.001, "end_time": gpu_frame_time(3) + 0.001}
summary = summary_of(p, next(rids), window)
queue = pass_queue(summary, GRAPHICS)
row = pass_row(queue, "Pass")
check(summary.get("gpu_frame_count") == 1 and "warnings" not in summary and names_of(queue) == ["Pass"]
      and pass_row_is(row, 1, 1, 6.0, 6.0, 6.0, 6.0),
      "trace_gpu_pass_summary, a window with frame 3 only: 1 GPU frame, no warnings key, one pass, Pass, 6.00 ms "
      f"({str(summary)[:300]})")
# The GPU frames 1, 2, 6 and 7 are kept, in two regions. Frame 6 starts with the ends of the three scopes left open in
# frame 3. The pass tools use only the first region: Pass has its 2 frames, and ms_per_frame is over those 2 frames.
section('gpu passes in a trace with a gap ("gap"): the pass tools use only the first region of the GPU data; '
        'trace_open has a warning for it, after the one for the regions; a window that goes past the first region is '
        'cut to it, with a warning, and gpu_frame_count and ms_per_frame are those of the cut window; a window inside '
        'the first region has no such warning; a window after the first region gives an empty answer; the breakdown '
        'has the same cut')
opened = open_trace(p, next(rids), gpu_pass_traces["gap"])
warnings = opened.get("warnings", [])
regions = gpu_regions(gpu_tool(p, next(rids), "trace_gpu_overview", {})[1])
check(len(warnings) == 2 and "2 regions" in warnings[0] and GPU_FIRST_REGION_PHRASE in warnings[1]
      and "0.150 s" in warnings[1] and regions_are(regions, [(1, 2, 0.120, 0.150), (6, 2, 0.220, 0.250)]),
      f"trace_open: two warnings, the first with '2 regions', the second with '{GPU_FIRST_REGION_PHRASE}' and "
      "'0.150 s'; trace_gpu_overview: regions of frames 1 and 2, from 0.120 to 0.150 s, and of frames 6 and 7, from "
      f"0.220 to 0.250 s ({warnings}, {regions})")
summary = summary_of(p, next(rids), {})
queue = pass_queue(summary, GRAPHICS)
row = pass_row(queue, "Pass")
answer_range = summary.get("range") if isinstance(summary.get("range"), dict) else {}
check(summary.get("gpu_frame_count") == 2 and exact(answer_range.get("start_s"), 0.120)
      and exact(answer_range.get("end_s"), 0.150) and len(summary.get("warnings", [])) == 1
      and len(warnings_with(summary, GPU_RANGE_CUT_PHRASE)) == 1 and queue.get("pass_parent") == "Scene"
      and names_of(queue) == ["Pass"] and pass_row_is(row, 2, 2, 12.0, 6.0, 6.0, 12.0),
      "trace_gpu_pass_summary, no argument: 2 GPU frames, the range from 0.120 to 0.150 s, one warning, with "
      f"'{GPU_RANGE_CUT_PHRASE}', parent Scene, Pass: 2 frames, 1 and 2, 6.00 ms in each, ms_per_frame 6.00; the Pass "
      f"of frames 6 and 7 does not count ({str(summary)[:500]})")
breakdown = breakdown_of(p, next(rids), {"pass": ["Pass"]})
entry = breakdown_entry(breakdown, "Pass")
check(breakdown.get("gpu_frame_count") == 2 and len(warnings_with(breakdown, GPU_RANGE_CUT_PHRASE)) == 1
      and entry.get("queue") == GRAPHICS and entry.get("frame_count") == 2 and exact(entry.get("total_ms"), 12.0)
      and exact(entry.get("ms_per_frame"), 6.0),
      f"trace_gpu_pass_breakdown of Pass, no argument: 2 GPU frames, one warning with '{GPU_RANGE_CUT_PHRASE}', the "
      f"entry on {GRAPHICS} with 2 frames, 12.00 ms, ms_per_frame 6.00 ({str(breakdown)[:400]})")
summary = summary_of(p, next(rids), {"start_time": gpu_frame_time(2) - 0.001, "end_time": gpu_frame_time(2) + 0.001})
check(summary.get("gpu_frame_count") == 1 and "warnings" not in summary
      and pass_row_is(pass_row(pass_queue(summary, GRAPHICS), "Pass"), 1, 1, 6.0, 6.0, 6.0, 6.0),
      "trace_gpu_pass_summary, a window with frame 2 only, inside the first region: 1 GPU frame, Pass with 1 frame, "
      f"6.00 ms, no warnings key ({str(summary)[:300]})")
summary = summary_of(p, next(rids), {"start_time": gpu_frame_time(2) - 0.001, "end_time": gpu_frame_time(6) + 0.001})
check(summary.get("gpu_frame_count") == 1 and len(warnings_with(summary, GPU_RANGE_CUT_PHRASE)) == 1
      and pass_row_is(pass_row(pass_queue(summary, GRAPHICS), "Pass"), 1, 1, 6.0, 6.0, 6.0, 6.0),
      "trace_gpu_pass_summary, a window with frames 2 and 6, across the gap: 1 GPU frame, frame 2, Pass with 1 "
      f"frame, 6.00 ms, one warning with '{GPU_RANGE_CUT_PHRASE}' ({str(summary)[:300]})")
window = {"start_time": gpu_frame_time(6) - 0.001, "end_time": gpu_frame_time(7) + 0.001}
summary = summary_of(p, next(rids), window)
check(summary.get("gpu_frame_count") == 0
      and summary.get("queues") == [{"name": GRAPHICS, "pass_count": 0, "outside_scope_count": 0}]
      and len(warnings_with(summary, GPU_RANGE_CUT_PHRASE)) == 1
      and len(warnings_with(summary, "No GPU breadcrumb")) == 1,
      "trace_gpu_pass_summary, a window with the second region: gpu_frame_count 0, the queue with only its name, "
      f"pass_count 0 and outside_scope_count 0, one warning with '{GPU_RANGE_CUT_PHRASE}' and one with "
      f"'No GPU breadcrumb' ({str(summary)[:400]})")
# The scene scope begins in frame 1 and ends in frame 2, and LatePass, under it, begins in frame 2. A pass counts in
# the frame it begins in. A window around a frame's start holds that frame only. Loose, in frame 3, is under no scene
# scope: it is no pass, but the queue has a breadcrumb in that frame, so the answer has pass_parent and an empty pass
# list, and no warning.
section('gpu passes and the range ("range_start"): a pass counts in the GPU frame it begins in, also when its scene '
        'scope began in the frame before; a range with a breadcrumb and no pass has pass_parent, pass_count 0 and an '
        'empty pass list; a breadcrumb under no other one is a scope outside the scene scope; a range with no GPU '
        'frame has no pass_parent and no pass list, and a warning')
open_trace(p, next(rids), gpu_pass_traces["range_start"])
summary = summary_of(p, next(rids), {})
queue = pass_queue(summary, GRAPHICS)
row = pass_row(queue, "LatePass")
check(summary.get("gpu_frame_count") == 3 and queue.get("pass_parent") == "MobileSceneRender"
      and queue.get("pass_count") == 1 and names_of(queue) == ["LatePass"]
      and pass_row_is(row, 3, 1, 6.0, 6.0, 6.0, 6.0)
      and queue.get("outside_scope_count") == 1 and names_of(queue, "outside_scopes") == ["Loose"]
      and pass_row_is(pass_row(queue, "Loose", "outside_scopes"), 3, 1, 2.0, 2.0, 2.0, 2.0),
      "no argument: 3 GPU frames, pass_parent MobileSceneRender, one pass, LatePass: 1 frame, 6.00 ms; Loose is no "
      f"pass, it is the one outside scope: 1 frame, 2.00 ms ({str(summary)[:400]})")
frame_windows = {frame: {"start_time": gpu_frame_time(frame) - 0.001, "end_time": gpu_frame_time(frame) + 0.001}
                 for frame in (1, 2, 3)}
summary = summary_of(p, next(rids), frame_windows[2])
queue = pass_queue(summary, GRAPHICS)
row = pass_row(queue, "LatePass")
check(summary.get("gpu_frame_count") == 1 and queue.get("pass_parent") == "MobileSceneRender"
      and names_of(queue) == ["LatePass"] and pass_row_is(row, 1, 1, 6.0, 6.0, 6.0, 6.0),
      "a window with frame 2 only: 1 GPU frame, pass_parent MobileSceneRender, LatePass: 1 frame, 6.00 ms, "
      f"ms_per_frame 6.00 ({str(summary)[:400]})")
for frame, what, outside in ((3, "a breadcrumb under no scene scope", ["Loose"]),
                             (1, "the scene scope, whose pass begins in frame 2", [])):
    summary = summary_of(p, next(rids), frame_windows[frame])
    queue = pass_queue(summary, GRAPHICS)
    check(summary.get("gpu_frame_count") == 1 and "warnings" not in summary
          and set(queue) == {"name", "pass_parent", "pass_count", "passes", "outside_scope_count", "outside_scopes"}
          and queue.get("pass_parent") == "MobileSceneRender" and queue.get("pass_count") == 0
          and queue.get("passes") == [] and queue.get("outside_scope_count") == len(outside)
          and names_of(queue, "outside_scopes") == outside,
          f"a window with frame {frame} only, {what}: 1 GPU frame, pass_parent MobileSceneRender, pass_count 0, an "
          f"empty pass list, the outside scopes {outside}, no warnings key ({str(summary)[:300]})")
summary = summary_of(p, next(rids), {"start_time": 1.0})
check(summary.get("gpu_frame_count") == 0
      and summary.get("queues") == [{"name": GRAPHICS, "pass_count": 0, "outside_scope_count": 0}]
      and len(warnings_with(summary, "No GPU breadcrumb")) == 1,
      "start_time 1.0, after the GPU data: gpu_frame_count 0, the queue with only its name, pass_count 0 and "
      f"outside_scope_count 0, one warning with 'No GPU breadcrumb' ({str(summary)[:300]})")

# Frames 1 to 3 count. Frames 1 and 2 have the scene scope, inside Holder2, which is inside Holder; frame 3 has no
# scene scope; Root is in frame 2. Each scope is inside the GpuWork of its frame, so it is all busy.
section('gpu scopes outside the scene scope ("outside"): outside_scopes lists the highest scopes that are not under '
        'the scene scope and do not hold it, with the values of a pass: a child of a Frame breadcrumb or of a scope '
        'that holds the scene scope, and a scope under no other one; a Frame breadcrumb is never one, also with no '
        'scene scope in it; an RDGEvent with a scope inside and a ParallelDraw are one, they are not looked through; '
        'a draw is not one, and the draws under one count; a name can be a pass and an outside scope, with a row in '
        'each list; filter, top_n and a window apply to the passes and to the outside scopes')
open_trace(p, next(rids), gpu_pass_traces["outside"])
summary = summary_of(p, next(rids), {})
queue = pass_queue(summary, GRAPHICS)
check(summary.get("gpu_frame_count") == 3 and queue.get("pass_parent") == "MobileSceneRender"
      and queue.get("pass_count") == 1 and names_of(queue) == ["Pass"]
      and pass_row_is(pass_row(queue, "Pass"), 3, 2, 5.0, 2.5, 2.5, 5.0),
      "no argument: 3 GPU frames, pass_parent MobileSceneRender, one pass, Pass: 2 frames, 2.50 ms in each "
      f"({str(summary)[:300]})")
outside = ["Alone", "After", "RDGEvent - Wrap", "Before", "InHolder", "InHolder2", "ParallelDraw", "Pass", "Root"]
check(queue.get("outside_scope_count") == 9 and names_of(queue, "outside_scopes") == outside,
      f"9 outside scopes, by time: {', '.join(outside)}; no Frame, Holder, Holder2, MobileSceneRender, Inner, "
      f"Deep or MaterialDrawEvent row ({queue.get('outside_scope_count')}, {names_of(queue, 'outside_scopes')})")
for name, frames, length, draws, what in (
        ("Before", 3, 0.5, 0, "a child of the Frame breadcrumb, also in frame 3, which has no scene scope"),
        ("InHolder", 2, 0.3, 0, "a child of Holder, which holds the scene scope two levels down"),
        ("InHolder2", 2, 0.25, 0, "a child of Holder2, which holds the scene scope"),
        ("RDGEvent - Wrap", 2, 0.9, 2, "an RDGEvent with a scope inside, not looked through, with the draw under it"),
        ("ParallelDraw", 2, 0.2, 2, "a ParallelDraw scope, not looked through, with the draw under it"),
        ("Pass", 2, 0.15, 0, "the name of the pass, outside the scene scope: its own row, with its own values"),
        ("After", 2, 1.0, 2, "with the draw under it in each frame")):
    row = pass_row(queue, name, "outside_scopes")
    check(pass_row_is(row, 3, frames, frames * length, length, length, frames * length, draw_count=draws),
          f"outside scope {name}, {what}: {frames} frames, {length:.2f} ms in each, all busy, draw_count {draws} "
          f"({row})")
for text, passes, outside in (("ALONE", [], ["Alone"]), ("pass", ["Pass"], ["Pass"])):
    queue = pass_queue(summary_of(p, next(rids), {"filter": text}), GRAPHICS)
    check(names_of(queue) == passes and queue.get("pass_count") == len(passes)
          and names_of(queue, "outside_scopes") == outside and queue.get("outside_scope_count") == len(outside),
          f"filter '{text}': the passes {passes} and the outside scopes {outside}, counted in pass_count and "
          f"outside_scope_count ({str(queue)[:300]})")
queue = pass_queue(summary_of(p, next(rids), {"top_n": 2}), GRAPHICS)
check(names_of(queue) == ["Pass"] and names_of(queue, "outside_scopes") == ["Alone", "After"]
      and queue.get("outside_scope_count") == 9,
      f"top_n 2: Pass, and the first 2 outside scopes, Alone and After; outside_scope_count 9 ({str(queue)[:300]})")
summary = summary_of(p, next(rids), {"start_time": gpu_frame_time(3) - 0.001, "end_time": gpu_frame_time(3) + 0.001})
queue = pass_queue(summary, GRAPHICS)
check(summary.get("gpu_frame_count") == 1 and queue.get("pass_count") == 0 and queue.get("passes") == []
      and names_of(queue, "outside_scopes") == ["Alone", "Before"]
      and pass_row_is(pass_row(queue, "Alone", "outside_scopes"), 1, 1, 3.0, 3.0, 3.0, 3.0)
      and pass_row_is(pass_row(queue, "Before", "outside_scopes"), 1, 1, 0.5, 0.5, 0.5, 0.5),
      "a window with frame 3 only: 1 GPU frame, no pass, the outside scopes Alone (3.00 ms) and Before (0.50 ms) "
      f"({str(summary)[:400]})")

# Holder begins in frame 1 and ends in frame 2, so a window with frame 2 only starts inside it, after its first scene
# scope.
section('gpu scopes outside the scene scope, in a later frame than their parent ("outside_late"): a scope that holds '
        'two scene scopes is no row, and its other children are outside scopes, also the ones after the first scene '
        'scope; the same in a window that starts inside it')
open_trace(p, next(rids), gpu_pass_traces["outside_late"])
summary = summary_of(p, next(rids), {})
queue = pass_queue(summary, GRAPHICS)
check(summary.get("gpu_frame_count") == 3 and names_of(queue) == ["EarlyPass", "LatePass"]
      and queue.get("outside_scope_count") == 2 and names_of(queue, "outside_scopes") == ["LateScope", "Tail"],
      "no argument: 3 GPU frames, the passes EarlyPass and LatePass, the outside scopes LateScope and Tail; no "
      f"Holder row ({str(summary)[:400]})")
summary = summary_of(p, next(rids), {"start_time": gpu_frame_time(2) - 0.001, "end_time": gpu_frame_time(2) + 0.001})
queue = pass_queue(summary, GRAPHICS)
check(summary.get("gpu_frame_count") == 1 and names_of(queue) == ["LatePass"]
      and pass_row_is(pass_row(queue, "LatePass"), 1, 1, 2.0, 2.0, 2.0, 2.0)
      and queue.get("outside_scope_count") == 2 and names_of(queue, "outside_scopes") == ["LateScope", "Tail"]
      and pass_row_is(pass_row(queue, "LateScope", "outside_scopes"), 1, 1, 1.5, 1.5, 1.5, 1.5)
      and pass_row_is(pass_row(queue, "Tail", "outside_scopes"), 1, 1, 0.5, 0.5, 0.5, 0.5),
      "a window with frame 2 only: 1 GPU frame, the pass LatePass (2.00 ms), the outside scopes LateScope (1.50 ms) "
      f"and Tail (0.50 ms) ({str(summary)[:400]})")

# Frames 1 to 3 count. The pass A is 2 ms in each. In frames 1 and 2 it holds a second A, which is not counted again,
# and B; and the pass C holds a third A (1 ms), which is counted: it is under no other A. So the entry of A has 3
# frames, 3 x 2 + 2 x 1 = 8 ms, and the 4 draws of each of the 2 frames. The draw under B is under A too: it counts in
# both entries. The summary row of A has only the pass: 3 x 2 ms, and its 3 draws of each of the 2 frames.
section('gpu pass breakdown ("breakdown"): of nested scopes with one name only the outer one counts; a name at the '
        'pass level and inside another pass counts in both places, and its summary row only at the pass level; a draw '
        'under two names counts in both; a material with a space is one group, with its full name; the groups by '
        'material, mesh and both, the highest total_ms first, with exact counts, times, max_ms, ms_per_frame and '
        'pct_of_pass; top_n cuts the groups, not group_count; a name in another case; a range with breadcrumbs and no '
        'draws has a warning for it, and an entry with no draws has no groups; a range with no GPU frame')
open_trace(p, next(rids), gpu_pass_traces["breakdown"])
summary = summary_of(p, next(rids), {})
queue = pass_queue(summary, GRAPHICS)
check(summary.get("gpu_frame_count") == 3 and names_of(queue) == ["A", "C"]
      and pass_row_is(pass_row(queue, "A"), 3, 3, 6.0, 2.0, 2.0, 6.0, draw_count=6)
      and pass_row_is(pass_row(queue, "C"), 3, 2, 6.0, 3.0, 3.0, 6.0, draw_count=4),
      "trace_gpu_pass_summary: 3 GPU frames, the passes A and C; A only at the pass level: 3 frames, 2.00 ms in "
      f"each, draw_count 6; C: 2 frames, 3.00 ms in each, draw_count 4 ({str(summary)[:500]})")
two_words = "M Two Words"
breakdown = breakdown_of(p, next(rids), {"pass": ["A", "B"]})
check(set(breakdown) == {"range", "gpu_frame_count", "group_by", "top_n", "passes", "warnings"}
      and breakdown.get("range") == summary.get("range") and breakdown.get("gpu_frame_count") == 3
      and breakdown.get("group_by") == "material" and breakdown.get("top_n") == 15
      and breakdown_entries(breakdown) == [("A", GRAPHICS), ("B", GRAPHICS)]
      and len(warnings_with(breakdown, "can be inflated")) == 1 and len(breakdown.get("warnings", [])) == 1,
      "trace_gpu_pass_breakdown pass ['A', 'B']: exactly the keys of an answer, the range of the summary, 3 GPU "
      f"frames, group_by material, top_n 15, one entry for A and one for B on {GRAPHICS}, and one warning, with 'can "
      f"be inflated' ({str(breakdown)[:300]})")
entry = breakdown_entry(breakdown, "A")
check(breakdown_entry_is(entry, GRAPHICS, 3, 3, 8.0, 8.0, draw_count=8, draw_ms=2.8,
                         groups=(({"material": "M_Plain"}, 4, 10, 1.8, 0.5),
                                 ({"material": two_words}, 4, 10, 1.0, 0.3))),
      "A: 3 frames, total_ms 8.00 (the A inside A is not counted again, the A inside C is), all busy, draw_count 8, "
      "draw_ms 2.80; 2 groups: M_Plain (4 draws, 10 instances, 1.80 ms, max_ms 0.50, 22.50% of the pass), then "
      f"'{two_words}' (4 draws, 10 instances, 1.00 ms, max_ms 0.30, 12.50%) ({entry})")
entry = breakdown_entry(breakdown, "B")
check(breakdown_entry_is(entry, GRAPHICS, 3, 2, 1.6, 1.6, draw_count=2, draw_ms=0.8,
                         groups=(({"material": "M_Plain"}, 2, 2, 0.8, 0.4),)),
      "B, inside A: 2 frames, total_ms 1.60, ms_per_frame 0.53, draw_count 2, draw_ms 0.80; its draws count in A "
      f"too; 1 group: M_Plain (2 draws, 2 instances, 0.80 ms, max_ms 0.40, 50.00%) ({entry})")
breakdown = breakdown_of(p, next(rids), {"pass": ["A", "a"], "group_by": "mesh"})
entry = breakdown_entry(breakdown, "A")
check(breakdown.get("group_by") == "mesh" and breakdown_entries(breakdown) == [("A", GRAPHICS), ("a", None)]
      and breakdown_entry_is(entry, GRAPHICS, 3, 3, 8.0, 8.0, draw_count=8, draw_ms=2.8,
                             groups=(({"mesh": "SM_Two"}, 4, 12, 1.6, 0.5), ({"mesh": "SM_One"}, 4, 8, 1.2, 0.4))),
      "pass 'A' and 'a', group_by mesh: an entry of A, and queue null for 'a'; 2 groups with mesh and no material: "
      "SM_Two (4 draws, 12 instances, 1.60 ms, max_ms 0.50, 20.00%), then SM_One (4 draws, 8 instances, 1.20 ms, "
      f"max_ms 0.40, 15.00%) ({str(breakdown)[:600]})")
pairs = (({"material": "M_Plain", "mesh": "SM_Two"}, 2, 8, 1.0, 0.5),
         ({"material": "M_Plain", "mesh": "SM_One"}, 2, 2, 0.8, 0.4),
         ({"material": two_words, "mesh": "SM_Two"}, 2, 4, 0.6, 0.3),
         ({"material": two_words, "mesh": "SM_One"}, 2, 6, 0.4, 0.2))
for top_n, listed in ((100, pairs), (1, pairs[:1]), (0, ())):
    breakdown = breakdown_of(p, next(rids), {"pass": ["A"], "group_by": "material_mesh", "top_n": top_n})
    entry = breakdown_entry(breakdown, "A")
    check(breakdown.get("group_by") == "material_mesh" and breakdown.get("top_n") == top_n
          and breakdown_entry_is(entry, GRAPHICS, 3, 3, 8.0, 8.0, draw_count=8, draw_ms=2.8, groups=listed,
                                 group_count=4),
          f"A, group_by material_mesh, top_n {top_n}: group_count 4, and the first {len(listed)} of the groups with "
          "material and mesh: M_Plain and SM_Two (2 draws, 8 instances, 1.00 ms), M_Plain and SM_One (2, 2, 0.80), "
          f"'{two_words}' and SM_Two (2, 4, 0.60), '{two_words}' and SM_One (2, 6, 0.40) ({str(entry)[:600]})")
_, one_name, one_is_error = pass_breakdown(p, next(rids), {"pass": ["A"]})
_, answer, is_error = pass_breakdown(p, next(rids), {"pass": ["A", "A"]})
check(not one_is_error and not is_error and breakdown_entries(one_name) == [("A", GRAPHICS)]
      and answer == one_name,
      f"pass ['A', 'A']: the answer of ['A'], with one entry, and no error ({str(answer)[:200]}, isError "
      f"{one_is_error} and {is_error})")
msg, _, _ = pass_breakdown(p, next(rids), {"pass": ["A"] * (MAX_PASS_NAMES + 1)})
check(protocol_error(msg)[0] == -32602,
      f"pass with 'A' {MAX_PASS_NAMES + 1} times: -32602, the names are counted before a name given twice is removed "
      f"({str(msg)[:120]})")
breakdown = breakdown_of(p, next(rids), {"pass": ["C", "A"]})
entry = breakdown_entry(breakdown, "C")
check(breakdown_entries(breakdown) == [("C", GRAPHICS), ("A", GRAPHICS)]
      and breakdown_entry_is(entry, GRAPHICS, 3, 2, 6.0, 6.0, draw_count=4, draw_ms=1.2,
                             groups=(({"material": "M_Plain"}, 4, 10, 1.2, 0.5),)),
      "pass ['C', 'A']: the entry of C, then of A; C: 2 frames, total_ms 6.00, draw_count 4, with the draw under "
      "the A inside it, draw_ms 1.20; 1 group: M_Plain (4 draws, 10 instances, 1.20 ms, max_ms 0.50, 20.00%) "
      f"({str(breakdown.get('passes'))[:500]})")
frame_windows = {frame: {"start_time": gpu_frame_time(frame) - 0.001, "end_time": gpu_frame_time(frame) + 0.001}
                 for frame in (1, 3)}
breakdown = breakdown_of(p, next(rids), dict(frame_windows[3], **{"pass": ["A", "B"]}))
entry = breakdown_entry(breakdown, "A")
check(breakdown.get("gpu_frame_count") == 1 and breakdown_entries(breakdown) == [("A", GRAPHICS), ("B", None)]
      and breakdown_entry_is(entry, GRAPHICS, 1, 1, 2.0, 2.0)
      and breakdown_entry(breakdown, "B") == {"pass": "B", "queue": None, "frame_count": 0}
      and len(warnings_with(breakdown, "can be inflated")) == 1 and len(warnings_with(breakdown, "other parts")) == 1
      and len(breakdown.get("warnings", [])) == 2,
      "a window with frame 3 only, which has no draw: 1 GPU frame; A: 1 frame, total_ms 2.00, ms_per_frame 2.00, "
      "draw_count 0, draw_ms 0, no group_count and no groups; B: only queue null and frame_count 0; two warnings, "
      f"with 'can be inflated' and with 'other parts', none with 'No GPU breadcrumb' ({str(breakdown)[:500]})")
breakdown = breakdown_of(p, next(rids), dict(frame_windows[1], **{"pass": ["A"]}))
entry = breakdown_entry(breakdown, "A")
check(breakdown.get("gpu_frame_count") == 1 and len(breakdown.get("warnings", [])) == 1
      and not warnings_with(breakdown, "other parts")
      and breakdown_entry_is(entry, GRAPHICS, 1, 1, 3.0, 3.0, draw_count=4, draw_ms=1.4,
                             groups=(({"material": "M_Plain"}, 2, 5, 0.9, 0.5),
                                     ({"material": two_words}, 2, 5, 0.5, 0.3))),
      "a window with frame 1 only: 1 GPU frame, no warning with 'other parts'; A: 1 frame, total_ms 3.00, "
      "ms_per_frame 3.00, draw_count 4, draw_ms 1.40; M_Plain (2 draws, 5 instances, 0.90 ms, 30.00%), then "
      f"'{two_words}' (2 draws, 5 instances, 0.50 ms, 16.67%) ({str(breakdown)[:500]})")
breakdown = breakdown_of(p, next(rids), {"pass": ["A", "B"], "start_time": 1.0})
check(breakdown.get("gpu_frame_count") == 0
      and breakdown.get("passes") == [{"pass": name, "queue": None, "frame_count": 0} for name in ("A", "B")]
      and all(len(warnings_with(breakdown, phrase)) == 1
              for phrase in ("can be inflated", "other parts", "No GPU breadcrumb"))
      and len(breakdown.get("warnings", [])) == 3,
      "start_time 1.0, after the GPU data: gpu_frame_count 0, A and B with only queue null and frame_count 0, three "
      f"warnings, with 'can be inflated', 'other parts' and 'No GPU breadcrumb' ({str(breakdown)[:400]})")

# The scopes of the Graphics queue in a frame: Frame (9 ms) holds every draw, 6 of 0.1, 0.5, 0.2, 0.5, 0.5 and 0.1 ms;
# RDGEvent - Outer (3 ms) holds PassC (2 ms) with a draw, and a draw of its own. On the Compute queue, the scene scope
# is 3 ms long: 1.5 ms inside the queue's GpuWork and 0.5 ms inside its GpuWait.
section('gpu pass breakdown of any scope ("frame_fallback"): a name finds a scope above the passes (Frame, the scene '
        'scope), a scope that the summary looks through (RDGEvent - Outer) and a pass; one entry per name on the '
        'queue that has it, in the order of the names; draws count at any depth, in every name above them; busy_ms '
        'and wait_ms are the scope time inside GpuWork and GpuWait; a name with no instance on the selected queue has '
        'queue null')
open_trace(p, next(rids), gpu_pass_traces["frame_fallback"])
scope_names = ["Frame", "RDGEvent - Outer", "PassC", "RDGEvent - Leaf", "ComputePass", "MobileSceneRender", "PassB",
               "PassZ"]
breakdown = breakdown_of(p, next(rids), {"pass": scope_names})
check(breakdown.get("gpu_frame_count") == 3
      and breakdown_entries(breakdown) == [("Frame", GRAPHICS), ("RDGEvent - Outer", GRAPHICS), ("PassC", GRAPHICS),
                                           ("RDGEvent - Leaf", GRAPHICS), ("ComputePass", COMPUTE),
                                           ("MobileSceneRender", COMPUTE), ("PassB", GRAPHICS), ("PassZ", None)]
      and breakdown_entry(breakdown, "PassZ") == {"pass": "PassZ", "queue": None, "frame_count": 0},
      f"pass {scope_names}: 3 GPU frames; one entry per name, in their order: ComputePass and MobileSceneRender on "
      f"{COMPUTE}, PassZ with only queue null and frame_count 0, the others on {GRAPHICS} "
      f"({breakdown_entries(breakdown)})")
for name, length, draws, draw_ms in (("Frame", 9.0, 18, 5.7), ("RDGEvent - Outer", 3.0, 6, 2.1), ("PassC", 2.0, 3, 1.5),
                                     ("RDGEvent - Leaf", 2.3, 6, 3.0), ("PassB", 1.5, 0, 0.0)):
    entry = breakdown_entry(breakdown, name)
    groups = (({"material": "M_Synth"}, draws, draws, draw_ms, 0.5),) if draws else ()
    check(breakdown_entry_is(entry, GRAPHICS, 3, 3, 3 * length, 3 * length, draw_count=draws, draw_ms=draw_ms,
                             groups=groups),
          f"{name}: 3 frames, {length:.2f} ms in each, all busy, draw_count {draws}, draw_ms {draw_ms:.2f}, "
          f"{'one group, M_Synth, with all of them and max_ms 0.50' if draws else 'no group_count and no groups'} "
          f"({entry})")
for name, total_ms, busy_ms in (("ComputePass", 6.0, 3.0), ("MobileSceneRender", 9.0, 4.5)):
    entry = breakdown_entry(breakdown, name)
    check(breakdown_entry_is(entry, COMPUTE, 3, 3, total_ms, busy_ms, wait_ms=1.5),
          f"{name}, on {COMPUTE}: 3 frames, total_ms {total_ms:.2f}, busy_ms {busy_ms:.2f}, wait_ms 1.50, no draws "
          f"({entry})")
breakdown = breakdown_of(p, next(rids), {"pass": ["Frame", "ComputePass"], "queue": "compute", "group_by": "mesh"})
check(breakdown_entries(breakdown) == [("Frame", None), ("ComputePass", COMPUTE)]
      and breakdown_entry_is(breakdown_entry(breakdown, "ComputePass"), COMPUTE, 3, 3, 6.0, 3.0, wait_ms=1.5),
      f"queue compute: Frame, which is only on {GRAPHICS}, has queue null and frame_count 0; ComputePass as with no "
      f"queue ({str(breakdown.get('passes'))[:300]})")
breakdown = breakdown_of(p, next(rids), {"pass": ["PassC"], "group_by": "mesh"})
entry = breakdown_entry(breakdown, "PassC")
check(breakdown_entry_is(entry, GRAPHICS, 3, 3, 6.0, 6.0, draw_count=3, draw_ms=1.5,
                         groups=(({"mesh": "SM_Synth"}, 3, 3, 1.5, 0.5),)),
      f"PassC, group_by mesh: one group, SM_Synth, with its 3 draws ({entry})")

# No draw in this trace. Each pass has one scope in a frame, BitonicSortGPU two, with one name. The scene scope is 13
# ms long.
section('gpu pass breakdown with no draw events ("names"): a warning says how to capture draw events; a name is the '
        'whole name in the tools, with its case: the timer name alone, the value alone, or the name in another case, '
        'finds nothing; scopes that '
        'share a name are one entry; no entry has draws or groups')
open_trace(p, next(rids), gpu_pass_traces["names"])
format_name = "UpdateGPUScene - 1, 2 [Uploads %u Size %u]"
not_found = ["RDGEvent", "TAA", "UpdateGPUScene", "rdgevent - taa"]
found = {"RDGEvent - TAA": name_lengths["RDGEvent - TAA"], "BitonicSortGPU": name_lengths["BitonicSortGPU"],
         format_name: name_lengths[format_name], "MobileSceneRender": 13.0}
breakdown = breakdown_of(p, next(rids), {"pass": list(found) + not_found})
check(breakdown.get("gpu_frame_count") == 3
      and breakdown_entries(breakdown) == ([(name, GRAPHICS) for name in found]
                                           + [(name, None) for name in not_found])
      and len(warnings_with(breakdown, "r.RHISetGPUCaptureOptions 1")) == 1
      and len(breakdown.get("warnings", [])) == 1,
      f"pass {list(found)} and {', '.join(not_found)}: 3 GPU frames; an entry on {GRAPHICS} for each of the "
      f"first {len(found)}, and queue null for the timer name alone, the value alone and a name in another case; one "
      f"warning, with "
      f"'r.RHISetGPUCaptureOptions 1' ({breakdown_entries(breakdown)}, {breakdown.get('warnings')})")
for name, length in found.items():
    entry = breakdown_entry(breakdown, name)
    check(breakdown_entry_is(entry, GRAPHICS, 3, 3, 3 * length, 3 * length),
          f"{name}: 3 frames, {length:.2f} ms in each, all busy, draw_count 0, draw_ms 0, no group_count and no "
          f"groups ({entry})")

# LongPass begins in frame 1 and ends in frame 2: 22 ms, 8 ms inside the GpuWork of frame 1 and 4 ms inside the one of
# frame 2. It counts whole in frame 1, with what it holds: the draw of frame 1, and the draw and LateChild that begin
# in frame 2. So frame 2 has only NextPass, under its own scene scope. LateChild is an instance of its own name in
# frame 2, the frame it begins in. NextPass begins in frame 2 and ends in frame 3: 16 ms, 4 ms inside the GpuWork of
# frame 2 and 2 ms inside the one of frame 3. It counts whole in frame 2, with its draw of frame 3, also in a window
# whose first breadcrumb is inside LongPass.
section('gpu passes with children in a later frame ("late_children"): a pass that begins in one GPU frame and ends in '
        'the next counts whole in the frame it begins in, with its full time and with the draws under it that begin '
        'in the next frame; the next frame has no row for it, and its draws are in no other row; the windows of the '
        'two frames add up to the whole trace; the breakdown counts the same draws, and finds a child scope by its '
        'name in the frame the child begins in; a window that begins inside a pass of the frame before still has the '
        'draws of the next frame under its own pass')
open_trace(p, next(rids), gpu_pass_traces["late_children"])
frame_windows = {frame: {"start_time": gpu_frame_time(frame) - 0.001, "end_time": gpu_frame_time(frame) + 0.001}
                 for frame in (1, 2)}
window_queues = {}
for frame in (1, 2):
    summary = summary_of(p, next(rids), frame_windows[frame])
    window_queues[frame] = pass_queue(summary, GRAPHICS)
    if frame == 1:
        row = pass_row(window_queues[1], "LongPass")
        check(summary.get("gpu_frame_count") == 1 and names_of(window_queues[1]) == ["LongPass"]
              and pass_row_is(row, 1, 1, 22.0, 22.0, 22.0, 12.0, draw_count=2),
              "a window with frame 1 only: 1 GPU frame, one pass, LongPass: 1 frame, 22.00 ms, its full time, busy_ms "
              f"12.00, draw_count 2, with the draw that begins in frame 2 ({str(summary)[:400]})")
    else:
        row = pass_row(window_queues[2], "NextPass")
        check(summary.get("gpu_frame_count") == 1 and names_of(window_queues[2]) == ["NextPass"]
              and pass_row_is(row, 1, 1, 16.0, 16.0, 16.0, 6.0, draw_count=1),
              "a window with frame 2 only: 1 GPU frame, one pass, NextPass: 1 frame, 16.00 ms, busy_ms 6.00, "
              "draw_count 1, the draw that begins in frame 3; no row for LongPass, which began in frame 1, and none "
              f"for LateChild ({str(summary)[:400]})")
summary = summary_of(p, next(rids), {})
queue = pass_queue(summary, GRAPHICS)
check(summary.get("gpu_frame_count") == 3 and names_of(queue) == ["LongPass", "NextPass"]
      and pass_row_is(pass_row(queue, "LongPass"), 3, 1, 22.0, 22.0, 22.0, 12.0, draw_count=2)
      and pass_row_is(pass_row(queue, "NextPass"), 3, 1, 16.0, 16.0, 16.0, 6.0, draw_count=1),
      "no argument: 3 GPU frames, the passes LongPass and NextPass; LongPass: 1 frame, 22.00 ms, busy_ms 12.00, "
      f"draw_count 2; NextPass: 1 frame, 16.00 ms, busy_ms 6.00, draw_count 1 ({str(summary)[:500]})")
for name in ("LongPass", "NextPass"):
    row = pass_row(queue, name)
    parts = [pass_row(window_queues[frame], name) for frame in (1, 2)]
    check(all(sum(part.get(key, 0) for part in parts) == row.get(key) for key in ("frame_count", "draw_count"))
          and exact(sum(part.get("total_ms", 0) for part in parts), row.get("total_ms", -1)),
          f"{name}: frame_count, total_ms and draw_count of the windows of frames 1 and 2 add up to the values with "
          f"no argument ({parts}, {row})")
scope_names = ["LongPass", "LateChild"]
breakdown = breakdown_of(p, next(rids), dict(frame_windows[1], **{"pass": scope_names}))
entry = breakdown_entry(breakdown, "LongPass")
check(breakdown.get("gpu_frame_count") == 1
      and breakdown_entry_is(entry, GRAPHICS, 1, 1, 22.0, 12.0, draw_count=2, draw_ms=0.8,
                             groups=(({"material": "M_Early"}, 1, 2, 0.5, 0.5),
                                     ({"material": "M_Late"}, 1, 3, 0.3, 0.3))),
      f"trace_gpu_pass_breakdown pass {scope_names}, a window with frame 1 only: 1 GPU frame; LongPass: 1 frame, "
      "total_ms 22.00, busy_ms 12.00, draw_count 2, draw_ms 0.80; 2 groups: M_Early (1 draw, 2 instances, 0.50 ms, "
      "2.27% of the pass), then M_Late, the draw that begins in frame 2 (1 draw, 3 instances, 0.30 ms, 1.36%) "
      f"({str(breakdown)[:600]})")
entry = breakdown_entry(breakdown, "LateChild")
check(breakdown_entries(breakdown) == [("LongPass", GRAPHICS), ("LateChild", None)]
      and entry == {"pass": "LateChild", "queue": None, "frame_count": 0},
      "the same answer: LateChild, which begins in frame 2, has only queue null and frame_count 0 "
      f"({breakdown_entries(breakdown)}, {entry})")
breakdown = breakdown_of(p, next(rids), dict(frame_windows[2], **{"pass": scope_names}))
entry = breakdown_entry(breakdown, "LongPass")
check(breakdown.get("gpu_frame_count") == 1 and entry == {"pass": "LongPass", "queue": None, "frame_count": 0},
      "a window with frame 2 only: 1 GPU frame; LongPass, which began in frame 1, has only queue null and "
      "frame_count 0: the LongPass of frame 2 is inside it, so it is no instance, and its draw is not counted again "
      f"({str(breakdown)[:400]})")
entry = breakdown_entry(breakdown, "LateChild")
check(breakdown_entries(breakdown) == [("LongPass", None), ("LateChild", GRAPHICS)]
      and breakdown_entry_is(entry, GRAPHICS, 1, 1, 1.0, 1.0),
      f"the same answer: LateChild on {GRAPHICS}: 1 frame, total_ms 1.00, all busy, no draws "
      f"({breakdown_entries(breakdown)}, {entry})")
breakdown = breakdown_of(p, next(rids), {"pass": ["LongPass"]})
entry = breakdown_entry(breakdown, "LongPass")
check(breakdown.get("gpu_frame_count") == 3
      and breakdown_entry_is(entry, GRAPHICS, 3, 1, 22.0, 12.0, draw_count=2, draw_ms=0.8,
                             groups=(({"material": "M_Early"}, 1, 2, 0.5, 0.5),
                                     ({"material": "M_Late"}, 1, 3, 0.3, 0.3))),
      "pass 'LongPass', no window: 3 GPU frames; 1 frame, total_ms 22.00, draw_count 2, draw_ms 0.80, the values of "
      f"the window of frame 1 alone, so the windows of frames 1 and 2 add up to it ({str(breakdown)[:500]})")
breakdown = breakdown_of(p, next(rids), dict(frame_windows[2], **{"pass": ["NextPass"]}))
entry = breakdown_entry(breakdown, "NextPass")
check(breakdown_entry_is(entry, GRAPHICS, 1, 1, 16.0, 6.0, draw_count=1, draw_ms=0.2,
                         groups=(({"material": "M_Next"}, 1, 1, 0.2, 0.2),)),
      "pass 'NextPass', a window with frame 2 only: 1 frame, total_ms 16.00, busy_ms 6.00, draw_count 1, draw_ms "
      f"0.20; one group, M_Next, the draw that begins in frame 3 ({str(breakdown)[:400]})")

# Vary is 1, 3 and 2 ms long in frames 1 to 3. ZeroA and ZeroB have the same time, 0, and so have the draw groups of
# Draws: their order is the one of their names, not the one of the trace. Two of the four draws of a frame have a LOD
# between the mesh and the instances, 2 and -1: they have their material, their mesh and 1 instance, as the other two.
# The fifth draw has one more value than its format, so it is not read: no material, no mesh and no instance.
section('gpu pass times per frame and equal times ("frame_times"): time_ms has the shortest and the longest frame of '
        'a pass, and avg is total_ms over its frames; passes with the same total_ms are in the order of their names; '
        'draw groups with the same total_ms are in the order of their material, then of their mesh; a draw with a LOD '
        'in its format has its material, mesh and instances; a draw with more values than its format is (unknown)')
opened = open_trace(p, next(rids), gpu_pass_traces["frame_times"])
undecoded = warnings_with(opened, GPU_UNDECODED_PHRASE)
check(len(undecoded) == 1 and f"{GRAPHICS}: 4" in undecoded[0],
      f"trace_open: one warning with '{GPU_UNDECODED_PHRASE}' and '{GRAPHICS}: 4', the draw with one more value "
      f"in 4 frames; the draws with a LOD are read ({opened.get('warnings')})")
summary = summary_of(p, next(rids), {})
queue = pass_queue(summary, GRAPHICS)
row = pass_row(queue, "Vary")
check(summary.get("gpu_frame_count") == 3 and pass_row_is(row, 3, 3, 6.0, 1.0, 3.0, 6.0),
      f"trace_gpu_pass_summary: 3 GPU frames; Vary: 3 frames, total_ms 6.00, min 1.00, avg 2.00, max 3.00 ({row})")
check(names_of(queue) == ["Vary", "Draws", "ZeroA", "ZeroB"]
      and all(pass_row_is(pass_row(queue, name), 3, 3, 0.0, 0.0, 0.0, 0.0) for name in ("ZeroA", "ZeroB")),
      "the passes Vary, Draws, ZeroA, ZeroB: ZeroA before ZeroB, which is first in the trace, each with 3 frames "
      f"and 0 ms ({str(queue)[:500]})")
unknown = "(unknown)"
for group_by, groups in (("material", (({"material": unknown}, 3), ({"material": "M_A"}, 6), ({"material": "M_B"}, 6))),
                         ("mesh", (({"mesh": unknown}, 3), ({"mesh": "SM_One"}, 6), ({"mesh": "SM_Two"}, 6))),
                         ("material_mesh", (({"material": unknown, "mesh": unknown}, 3),
                                            ({"material": "M_A", "mesh": "SM_One"}, 3),
                                            ({"material": "M_A", "mesh": "SM_Two"}, 3),
                                            ({"material": "M_B", "mesh": "SM_One"}, 3),
                                            ({"material": "M_B", "mesh": "SM_Two"}, 3)))):
    breakdown = breakdown_of(p, next(rids), {"pass": ["Draws"], "group_by": group_by})
    entry = breakdown_entry(breakdown, "Draws")
    # A draw that is not read has no instance.
    expected = tuple((names, draws, 0 if unknown in names.values() else draws, 0.0, 0.0) for names, draws in groups)
    check(breakdown_entry_is(entry, GRAPHICS, 3, 3, 4.5, 4.5, draw_count=15, groups=expected),
          f"pass 'Draws', group_by {group_by}: 15 draws, draw_ms 0; {len(groups)} groups with 0 ms, in the order "
          f"{', '.join(' '.join(names.values()) for names, _ in groups)}, not the one of the trace; one instance "
          f"per draw, also for the draws with a LOD, and none for the {unknown} draws ({str(entry)[:400]})")

# The GPU frames 1, 2, 6 and 7 are kept, in two regions, and the pass tools use frames 1 and 2. On the Graphics queue
# the scene scope comes only after the gap, so the passes of frames 1 and 2 are the children of Frame. On the Compute
# queue OpenPass has no end, so the draws of frames 6 and 7 begin inside it: they are after the first region. OpenPass
# begins 7 ms before the end of the first region, and ends there.
section('gpu breadcrumbs after the first region ("gap_parents"): with a gap in the GPU data, the pass parent of a '
        'queue comes from its breadcrumbs of the first region, not from a scene scope after the gap; a draw after the '
        'gap does not count in a pass of the first region that has no end, and that pass ends at the end of the first '
        'region')
open_trace(p, next(rids), gpu_pass_traces["gap_parents"])
summary = summary_of(p, next(rids), {})
queue = pass_queue(summary, GRAPHICS)
row = pass_row(queue, "Pass")
check(summary.get("gpu_frame_count") == 2 and queue.get("pass_parent") == "Frame" and names_of(queue) == ["Pass"]
      and pass_row_is(row, 2, 2, 12.0, 6.0, 6.0, 12.0),
      f"trace_gpu_pass_summary: 2 GPU frames; {GRAPHICS}: pass_parent Frame, one pass, Pass: 2 frames, 6.00 ms in "
      f"each, all busy; not pass_parent Scene with no pass ({str(queue)[:400]})")
queue = pass_queue(summary, COMPUTE)
row = pass_row(queue, "ComputePass")
check(queue.get("pass_parent") == "MobileSceneRender" and sorted(names_of(queue) or []) == ["ComputePass", "OpenPass"]
      and pass_row_is(row, 2, 1, 2.0, 2.0, 2.0, 1.0),
      f"{COMPUTE}: pass_parent MobileSceneRender, the passes ComputePass and OpenPass; ComputePass: 1 frame, 2.00 "
      f"ms, busy_ms 1.00 ({str(queue)[:400]})")
row = pass_row(queue, "OpenPass")
check(row.get("frame_count") == 1 and row.get("draw_count") == 0,
      f"{COMPUTE}, OpenPass: 1 frame, draw_count 0, without the draws after the gap ({row})")
check(abs(row.get("total_ms", -1) - 7.0) < 0.005,
      f"{COMPUTE}, OpenPass: total_ms 7.00, up to the end of the first region, not to the last breadcrumb ({row})")
breakdown = breakdown_of(p, next(rids), {"pass": ["OpenPass"]})
entry = breakdown_entry(breakdown, "OpenPass")
check(entry.get("queue") == COMPUTE and entry.get("frame_count") == 1 and entry.get("draw_count") == 0
      and "groups" not in entry and abs(entry.get("total_ms", -1) - 7.0) < 0.005,
      f"trace_gpu_pass_breakdown pass 'OpenPass': on {COMPUTE}, 1 frame, total_ms 7.00, draw_count 0 and no groups "
      f"({entry})")

section('gpu breadcrumbs with no GpuWork ("no_work"): trace_gpu_pass_summary and trace_gpu_pass_breakdown are an error '
        'that says the trace has no GpuWork events, as trace_gpu_frame_summary')
open_trace(p, next(rids), gpu_pass_traces["no_work"])
frames_error = gpu_tool(p, next(rids), "trace_gpu_frame_summary", {"budget_ms": 16.7})[1].get("error")
_, answer, is_error = pass_summary(p, next(rids), {})
error = answer.get("error")
check(is_error and isinstance(error, str) and "no GpuWork" in error and error == frames_error,
      f"trace_gpu_pass_summary: an error with 'no GpuWork', the error of trace_gpu_frame_summary ({str(error)[:200]}, "
      f"{str(frames_error)[:200]}, isError {is_error})")
_, answer, is_error = pass_breakdown(p, next(rids), {"pass": ["Pass"]})
error = answer.get("error")
check(is_error and isinstance(error, str) and "no GpuWork" in error and error == frames_error,
      "trace_gpu_pass_breakdown pass 'Pass': an error with 'no GpuWork', the error of trace_gpu_frame_summary "
      f"({str(error)[:200]}, isError {is_error})")

section('no GPU breadcrumbs ("no_breadcrumbs"): a trace with GPU work and no GPU breadcrumbs gives the no-breadcrumbs '
        'error in both pass tools')
open_trace(p, next(rids), gpu_pass_traces["no_breadcrumbs"])
_, no_passes, is_error = pass_summary(p, next(rids), {})
check(is_error and "no GPU breadcrumbs" in no_passes.get("error", ""),
      f"trace_gpu_pass_summary: the no-breadcrumbs error ({str(no_passes)[:160]}, isError {is_error})")
_, no_passes, is_error = pass_breakdown(p, next(rids), {"pass": ["Frame"]})
check(is_error and "no GPU breadcrumbs" in no_passes.get("error", ""),
      f"trace_gpu_pass_breakdown: the no-breadcrumbs error ({str(no_passes)[:160]}, isError {is_error})")
p.close()

report()
