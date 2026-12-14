"""Analysis of data no capture has, from traces this script writes (trace_writer.py): a region's name, also in builds
without checks; the first counter, without samples, found by trace_counter_values; Counters and Stats counters with
ids of their own past 10,000 counters; a trace with more than 65,536 counters; Stats batches with a varint
longer than 10 bytes or an op the decoder does not know; Stats counter values from every op, in time order whatever
order their batches come in, and reset at each game frame; trace_timing_calltree's root scopes; trace_object_metrics
on a snapshot without objects; the inclusive sizes of a snapshot's objects, one whose outer is missing, and traced
totals compared with them (totals_check), in trace_object_overview and trace_object_instances; CSV frames, in
trace_csv_frames and the CLI's CsvFrames records: one per engine frame, at the earliest start of its breadcrumbs, also
of a Frame scope that ends before its metadata event or after a later copy, or is still open at the end of the trace,
and of a new CSV capture's frames, in a time window too (and the CLI's -timers ignored); the frame tools' thread
argument (the frame type's own thread by default, all, a name in any case, Thread_<id> for a thread without a name, an
unknown one) and timer ids, with two timers of one name in trace_timing_calltree; the timers a coroutine has open
when it suspends, begun again under their names when it resumes on another thread (CpuProfiler.EventBatchV5);
trace_net_huge_object_breakdown at depths 1, 2 and past the deepest level; trace_net_replication_breakdown's properties
and RPCs, and trace_net_waste's type and property poll stats; a GPU queue without GPU scopes, as a
-nullrhi run traces it, also with an end without its begin, and one with GPU work only in GPU frame 0 (which the
GPU tools leave out), before the first frame boundary and after one that ends the engine's frame 0, in trace_open
and the trace-gpu tools; GPU scopes before their queue's QueueSpec, on a queue without one (also next to work only in GPU frame 0) and in a
trace without any, in trace_open and the trace-gpu tools; GPU frames that start at their first GpuWork on
GPU0-Graphics0, else at their wait there, else when the frame before ends, whose GPU time counts the other queues of a
GPU only from that GPU's first Graphics work, on one GPU and on two, with frames that lost a scope, with Compute work
only and with waits only, in trace_open and the trace-gpu tools; the trace-verse tools on Verse sampling as the current
runtime traces it (functions that share a name, a native, native samples with and without a line, offsets and lines of
more than one byte, a declaration after its samples; sort orders and time windows; the call tree's file and
definition_line, ranking, tie-break, candidates and errors) and as an older runtime traced it (no definition file or
line, no RunningSince). No trace file needed. Any platform."""
import itertools
import os
import struct

from common import (EXE, Proxy, check, env_for, fresh_state, info, json_lines, need, report, require_exe, run_exe,
                    section, tool_json)
from trace_writer import (ANSI_STRING, BOOL, INT32, INT64, THREAD_TID, UINT16, UINT32, UINT32_ARRAY, UINT64, UINT8,
                          UINT8_ARRAY, WIDE_STRING, TraceWriter, varint, zigzag)

require_exe()

COUNTER_SPEC = [("Id", UINT16), ("Type", UINT8), ("DisplayHint", UINT8), ("Name", WIDE_STRING)]
COUNTER_SET_INT = [("Cycle", UINT64), ("Value", INT64), ("CounterId", UINT16)]
STATS_SPEC = [("Id", UINT32), ("Name", ANSI_STRING), ("Group", ANSI_STRING), ("IsFloatingPoint", BOOL)]
STATS_BATCH = [("Data", UINT8_ARRAY)]
STAT_SET_INTEGER, STAT_UNKNOWN_OP = 3, 6
STAT_INCREMENT, STAT_DECREMENT, STAT_ADD_INTEGER, STAT_ADD_FLOAT, STAT_SET_FLOAT = 0, 1, 2, 4, 5
STATS_SPEC_CLEARED = STATS_SPEC + [("ShouldClearEveryFrame", BOOL)]
BEGIN_FRAME = [("Cycle", UINT64), ("FrameType", UINT8)]
GAME_FRAME, RENDERING_FRAME = 0, 1
CPU_EVENT_SPEC = [("Id", UINT32), ("Name", WIDE_STRING)]
CPU_METADATA = [("Id", UINT32), ("SpecId", UINT32), ("Metadata", UINT8_ARRAY)]
CPU_BATCH = [("Data", UINT8_ARRAY)]
SESSION2 = [("ConfigurationType", UINT8), ("TargetType", UINT8), ("Changelist", UINT32), ("Platform", ANSI_STRING),
            ("AppName", ANSI_STRING), ("ProjectName", WIDE_STRING), ("Branch", WIDE_STRING),
            ("BuildVersion", WIDE_STRING), ("CommandLine", WIDE_STRING)]
GPU_QUEUE_SPEC = [("QueueId", UINT32), ("TypeString", WIDE_STRING)]
GPU_FRAME_BOUNDARY = [("QueueId", UINT32), ("FrameNumber", UINT32)]
GPU_BEGIN_WORK = [("QueueId", UINT32), ("GPUTimestampTOP", UINT64), ("CPUTimestamp", UINT64)]
GPU_END_WORK = [("QueueId", UINT32), ("GPUTimestampBOP", UINT64)]
GPU_WAIT = [("QueueId", UINT32), ("StartTime", UINT64), ("EndTime", UINT64)]
# The queues of write_gpu_frames_trace. The low byte of a queue id is the queue type (Graphics 0, Compute 1), the
# second byte the GPU: (id, TypeString, the name the GPU tools give it).
GPU0_GRAPHICS = (0, "Graphics", "GPU0-Graphics0")
GPU0_COMPUTE = (1, "Compute", "GPU0-Compute0")
GPU1_GRAPHICS = (1 << 8, "Graphics", "GPU1-Graphics0")
GPU1_COMPUTE = ((1 << 8) | 1, "Compute", "GPU1-Compute0")
GPU_FRAMES_CASES = ("mixed", "compute_only", "waits_only", "two_gpus", "past_removed")

# Frame boundaries (10 bytes each) that put a QueueSpec past the analysis engine's first read of a trace, 4 MiB: it
# passes the important events of each read before the others, so a QueueSpec in the same read as the work before it
# still reaches the analyzer first.
GPU_QUEUE_SPEC_PADDING = 500_000

# The threads of the synthetic traces besides the game thread (THREAD_TID).
WORKER_TID, RENDER_TID, RHI_TID, UNNAMED_TID = 4, 5, 6, 7

# The Id of a Counters.Spec event is 16-bit: a trace's Counters channel has ids 1-65535.
TRACE_COUNTER_IDS = 65536

# Verse sampling events as the runtime declares them (VVMSamplingProfiler.cpp); Callstack holds DeclareString ids,
# innermost first.
VERSE_DECLARE_STRING = [("Id", UINT32), ("Name", WIDE_STRING), ("FilePath", WIDE_STRING), ("Line", UINT32)]
VERSE_SAMPLE = [("Cycles", UINT64), ("BytecodeOffset", UINT32), ("Line", UINT32), ("RunningSince", UINT64),
                ("SleepGap", UINT32), ("Callstack", UINT32_ARRAY)]
VERSE_LEGACY_DECLARE_STRING = [("Id", UINT32), ("Name", WIDE_STRING)]
VERSE_LEGACY_SAMPLE = [("Cycles", UINT64), ("BytecodeOffset", UINT32), ("Line", UINT32), ("Callstack", UINT32_ARRAY)]
# The functions of the synthetic Verse trace, (name, file, definition line). OnBegin is a function, a closure in its file
# (same name, its own line), and a function in Sub/synth.verse, a file whose name contains synth.verse. NativeCall is a
# native: no file and line 0, as the runtime traces natives. WorkLoop's lines take two bytes in the samples' metadata.
ON_BEGIN_10, ON_BEGIN_12 = ("OnBegin", "synth.verse", 10), ("OnBegin", "synth.verse", 12)
ON_BEGIN_5 = ("OnBegin", "Sub/synth.verse", 5)
WORK, NATIVE, HELPER = ("Work", "synth.verse", 20), ("(/Verse.org/Synth:)NativeCall", "", 0), ("Helper", "other.verse", 3)
LATE, WORK_LOOP = ("LateDeclared", "synth.verse", 30), ("WorkLoop", "synth.verse", 299)
# The functions declared before the samples, in this order: timer ids follow the declarations, so OnBegin@12 comes
# before OnBegin@10 and only the call tree's lowest-line rule puts @10 first when the two have the same time.
VERSE_DECLARED = (ON_BEGIN_12, ON_BEGIN_10, ON_BEGIN_5, WORK, NATIVE, HELPER, WORK_LOOP)
VERSE_IDS = {function: index + 1 for index, function in enumerate(VERSE_DECLARED + (LATE,))}
# The most functions a call tree compares (MaxCallTreeCandidates).
MAX_CALL_TREE_CANDIDATES = 256
# A sample spans the time since the previous sample of its run; the time between runs counts for no function. A run's
# first sample starts at the earlier of RunningSince and its time minus SleepGap: shorter than the 1 ms from a
# RunningSince to its run's first sample, the gap starts every run here at its RunningSince.
VERSE_SLEEP_GAP_SECONDS = 0.0005
# The samples: (RunningSince, [(kind, time, stack outermost first, line, bytecode offset)]), with the span of each. A
# native sample's line is the line of its call; the one at 1.304 has none. Offsets of 300 and 70000 take two and four
# bytes in the metadata, before the line. The tools rank and sort by the unrounded times, so the times this script
# compares are 1 ms or more apart, or exactly 0.
VERSE_RUNS = ((1.000, [("B", 1.001, (ON_BEGIN_10,), 11, 0),                # 1.000-1.001
                       ("B", 1.003, (ON_BEGIN_10, WORK), 21, 300),         # 1.001-1.003
                       ("N", 1.006, (ON_BEGIN_10, WORK, NATIVE), 22, 300), # 1.003-1.006
                       ("B", 1.007, (ON_BEGIN_10, WORK), 23, 0)]),         # 1.006-1.007
              (1.100, [("B", 1.104, (ON_BEGIN_12,), 13, 0),                # 1.100-1.104
                       ("B", 1.110, (ON_BEGIN_12, HELPER), 4, 70000)]),    # 1.104-1.110
              (1.200, [("B", 1.206, (ON_BEGIN_5,), 6, 0),                  # 1.200-1.206
                       ("N", 1.208, (ON_BEGIN_5, NATIVE), 7, 0)]),         # 1.206-1.208
              (1.300, [("B", 1.303, (LATE,), 31, 0),                       # 1.300-1.303
                       ("N", 1.304, (LATE, NATIVE), 0, 0)]),               # 1.303-1.304
              (1.380, [("B", 1.381, (WORK_LOOP,), 300, 0)]))               # 1.380-1.381
VERSE_SAMPLES = [sample for _, samples in VERSE_RUNS for sample in samples]
VERSE_BYTECODE_SAMPLES = sum(kind == "B" for kind, *_ in VERSE_SAMPLES)
VERSE_NATIVE_SAMPLES_WITH_LINE = sum(kind == "N" and line != 0 for kind, _, _, line, _ in VERSE_SAMPLES)
# The older runtime's samples, at these times, with these lines: 1 ms either side of each, split at the midpoint with a
# neighbour less than 2 ms away, so 0.999-1.0005, 1.0005-1.002 and 1.0025-1.0045, with 0.5 ms of Legacy between the last
# two that no sample covers.
VERSE_LEGACY_SAMPLES = ((1.000, 2), (1.001, 3), (1.0035, 4))


def declare_counters(trace):
    trace.declare("Counters", "Spec", COUNTER_SPEC)
    trace.declare("Counters", "SetValueInt", COUNTER_SET_INT)


def counter_spec(trace, trace_id, name):
    trace.event("Counters", "Spec", Id=trace_id, Name=name)


def stat_op(stat_id, op, seconds, trace, value=None):
    """One op of a Stats batch: id and op, the cycle (absolute, as the first op of a batch), the value."""
    data = varint((stat_id << 3) | op) + varint(trace.cycle(seconds))
    return data + (zigzag(value) if value is not None else b"")


def float_op(stat_id, op, seconds, trace, value):
    """One float op of a Stats batch: its value is a double, as the runtime writes it."""
    return varint((stat_id << 3) | op) + varint(trace.cycle(seconds)) + struct.pack("<d", value)


def scope_begin(trace, seconds, spec_id, spec_offset=0):
    """The begin of a CpuProfiler.EventBatchV3 scope without metadata: its cycle, then its spec id shifted left by 1.
    An EventBatchV4 or V5 adds 5 to that (spec_offset)."""
    return varint((trace.cycle(seconds) << 2) | 1) + varint((spec_id << 1) + spec_offset)


def scope_end(trace, seconds):
    return varint(trace.cycle(seconds) << 2)


def write_ops_trace(path):
    """Stats counters changed by every op: one integer, one float, and one the runtime clears every game frame, with
    game and rendering frames; batches that come out of their ops' time order, as threads send them when their buffers
    fill: one after a later one, and one after game frames that started after its ops; an integer value past 2^53; a
    stat's first batch before its Stats.Spec, which says the runtime clears it every frame, with a game frame between
    them; and CPU scopes: SynthAlpha, the first timer (id 0), with its child SynthBeta, then SynthGamma, a root of its
    own. All events are on one thread, in the order written."""
    with TraceWriter(path) as trace:
        trace.declare("Misc", "BeginFrame", BEGIN_FRAME)
        trace.declare("Stats", "Spec", STATS_SPEC_CLEARED)
        trace.declare("Stats", "EventBatch2", STATS_BATCH)
        trace.declare("CpuProfiler", "EventSpec", CPU_EVENT_SPEC)
        trace.declare("CpuProfiler", "EventBatchV3", CPU_BATCH)
        trace.event("CpuProfiler", "EventSpec", Id=1, Name="SynthAlpha")
        trace.event("CpuProfiler", "EventSpec", Id=2, Name="SynthBeta")
        trace.event("CpuProfiler", "EventSpec", Id=3, Name="SynthGamma")
        trace.event("Stats", "Spec", Id=1, Name="SynthOpsInt", Group="Synth")
        trace.event("Stats", "Spec", Id=2, Name="SynthOpsFloat", Group="Synth", IsFloatingPoint=True)
        trace.event("Stats", "Spec", Id=3, Name="SynthOpsPerFrame", Group="Synth", ShouldClearEveryFrame=True)
        trace.event("Stats", "Spec", Id=4, Name="SynthOpsLate", Group="Synth", ShouldClearEveryFrame=True)
        trace.event("Stats", "Spec", Id=5, Name="SynthOpsOrder", Group="Synth")
        trace.event("Stats", "Spec", Id=6, Name="SynthOpsBig", Group="Synth")
        for seconds, op, value in ((1.0, STAT_SET_INTEGER, 10), (1.1, STAT_INCREMENT, None), (1.2, STAT_ADD_INTEGER, 5),
                                   (1.3, STAT_DECREMENT, None), (1.4, STAT_ADD_INTEGER, -20)):
            trace.event("Stats", "EventBatch2", Data=stat_op(1, op, seconds, trace, value))
        for seconds, op, value in ((1.0, STAT_SET_FLOAT, 1.5), (1.1, STAT_ADD_FLOAT, 2.25), (1.2, STAT_SET_FLOAT, 0.5)):
            trace.event("Stats", "EventBatch2", Data=float_op(2, op, seconds, trace, value))
        # The Add 5 of 1.1 comes before the Set 10 of 1.0 and the Add 1 of 1.2.
        trace.event("Stats", "EventBatch2", Data=stat_op(5, STAT_ADD_INTEGER, 1.1, trace, 5))
        trace.event("Stats", "EventBatch2", Data=stat_op(5, STAT_SET_INTEGER, 1.0, trace, 10)
                    + stat_op(5, STAT_ADD_INTEGER, 1.2, trace, 1))
        # 2^53 + 1, which a double rounds to 2^53, then -2^53: the value is 1.
        trace.event("Stats", "EventBatch2", Data=stat_op(6, STAT_SET_INTEGER, 1.0, trace, 2**53 + 1)
                    + stat_op(6, STAT_ADD_INTEGER, 1.1, trace, -2**53))
        trace.event("Misc", "BeginFrame", Cycle=trace.cycle(2.0), FrameType=GAME_FRAME)
        trace.event("Stats", "EventBatch2", Data=stat_op(3, STAT_INCREMENT, 2.1, trace))
        trace.event("Stats", "EventBatch2", Data=stat_op(3, STAT_ADD_INTEGER, 2.2, trace, 4))
        trace.event("Stats", "EventBatch2", Data=stat_op(7, STAT_INCREMENT, 2.1, trace))
        trace.event("Misc", "BeginFrame", Cycle=trace.cycle(2.5), FrameType=RENDERING_FRAME)
        trace.event("Stats", "EventBatch2", Data=stat_op(3, STAT_INCREMENT, 2.6, trace))
        trace.event("Misc", "BeginFrame", Cycle=trace.cycle(3.0), FrameType=GAME_FRAME)
        trace.event("Stats", "Spec", Id=7, Name="SynthOpsLateSpec", Group="Synth", ShouldClearEveryFrame=True)
        trace.event("Stats", "EventBatch2", Data=stat_op(3, STAT_INCREMENT, 3.1, trace))
        trace.event("Stats", "EventBatch2", Data=stat_op(7, STAT_INCREMENT, 3.1, trace))
        trace.event("Misc", "BeginFrame", Cycle=trace.cycle(4.0), FrameType=GAME_FRAME)
        # Ops of the frames that started at 2.0 and 3.0, after the frame of 4.0.
        trace.event("Stats", "EventBatch2", Data=stat_op(4, STAT_INCREMENT, 2.1, trace)
                    + stat_op(4, STAT_INCREMENT, 2.3, trace) + stat_op(4, STAT_ADD_INTEGER, 3.1, trace, 3))
        trace.event("CpuProfiler", "EventBatchV3", Data=scope_begin(trace, 5.0, 1) + scope_begin(trace, 5.2, 2)
                    + scope_end(trace, 5.5) + scope_end(trace, 6.0) + scope_begin(trace, 7.0, 3) + scope_end(trace, 7.5))


def write_main_trace(path):
    """A region; 10,001 Counters counters (the first and the others but the last without samples); Stats counters, one
    after the counters with one sample, and three for the malformed batches."""
    with TraceWriter(path) as trace:
        trace.declare("Misc", "RegionBegin", [("Cycle", UINT64), ("RegionName", WIDE_STRING)])
        trace.declare("Misc", "RegionEnd", [("Cycle", UINT64), ("RegionName", WIDE_STRING)])
        trace.event("Misc", "RegionBegin", Cycle=trace.cycle(0.5), RegionName="SynthRegion")
        trace.event("Misc", "RegionEnd", Cycle=trace.cycle(0.75), RegionName="SynthRegion")

        declare_counters(trace)
        counter_spec(trace, 1, "SynthFirstCounter")
        for trace_id in range(2, 10001):
            counter_spec(trace, trace_id, f"SynthCounter{trace_id:05}")
        counter_spec(trace, 10001, "SynthLastCounter")
        trace.event("Counters", "SetValueInt", Cycle=trace.cycle(1.0), Value=42, CounterId=10001)

        trace.declare("Stats", "Spec", STATS_SPEC)
        trace.declare("Stats", "EventBatch2", STATS_BATCH)
        for stat_id, name in ((1, "SynthStatAfterCounters"), (2, "SynthStatGood"), (3, "SynthStatOverlong"),
                              (4, "SynthStatUnknownOp")):
            trace.event("Stats", "Spec", Id=stat_id, Name=name, Group="Synth")
        trace.event("Stats", "EventBatch2", Data=stat_op(1, STAT_SET_INTEGER, 2.0, trace, 7))
        # The value of the second op is a varint of 11 bytes: the decoder must stop there, not shift by 70 bits.
        overlong = varint((3 << 3) | STAT_SET_INTEGER) + varint(trace.cycle(3.1)) + b"\x80" * 10 + b"\x01"
        trace.event("Stats", "EventBatch2", Data=stat_op(2, STAT_SET_INTEGER, 3.0, trace, 5) + overlong
                    + stat_op(2, STAT_SET_INTEGER, 3.2, trace, 6))
        # Op 6 is not defined: the rest of the batch cannot be read.
        trace.event("Stats", "EventBatch2", Data=stat_op(4, STAT_UNKNOWN_OP, 4.0, trace)
                    + stat_op(2, STAT_SET_INTEGER, 4.1, trace, 9))


def write_many_counters_trace(path):
    """All the counter ids a trace's Counters channel has (65,535), the first and the last with a sample, then two
    Stats counters with a sample: 65,537 counters, more than 16-bit ids hold."""
    with TraceWriter(path) as trace:
        declare_counters(trace)
        for trace_id in range(1, TRACE_COUNTER_IDS):
            counter_spec(trace, trace_id, f"SynthMany{trace_id:05}")
        trace.event("Counters", "SetValueInt", Cycle=trace.cycle(1.0), Value=1, CounterId=1)
        trace.event("Counters", "SetValueInt", Cycle=trace.cycle(1.5), Value=2, CounterId=TRACE_COUNTER_IDS - 1)
        trace.declare("Stats", "Spec", STATS_SPEC)
        trace.declare("Stats", "EventBatch2", STATS_BATCH)
        trace.event("Stats", "Spec", Id=1, Name="SynthManyStatA", Group="Synth")
        trace.event("Stats", "Spec", Id=2, Name="SynthManyStatB", Group="Synth")
        trace.event("Stats", "EventBatch2", Data=stat_op(1, STAT_SET_INTEGER, 2.0, trace, 3)
                    + stat_op(2, STAT_SET_INTEGER, 2.5, trace, 4))


def write_snapshot_trace(path):
    """An object snapshot without objects, and without a metrics collection."""
    with TraceWriter(path) as trace:
        trace.declare("CoreUObject", "BeginSnapshot", [("Cycle", UINT64), ("ObjectArrayNum", UINT32)])
        trace.declare("CoreUObject", "EndSnapshot", [("Cycle", UINT64), ("MetricsCollectionId", UINT32)])
        trace.event("CoreUObject", "BeginSnapshot", Cycle=trace.cycle(1.0))
        trace.event("CoreUObject", "EndSnapshot", Cycle=trace.cycle(1.5))


def write_object_snapshot_trace(path, traced_totals):
    """An object snapshot with objects, as a UEFN memory snapshot traces them: the classes and the package the analyzer
    validates (ids 0-5), the package /Game/Synth (20) with SynthAsset (8), its sub-object SynthSub (7, an id below its
    outer's) and SynthSub's own SynthLeaf (30), and SynthOrphan (10), whose outer (15) the walk skipped, with its inner
    SynthOrphanChild (11). With traced_totals, also the totals obj.TraceSnapshot totals traces: SynthAsset's holds 200 bytes
    of system memory of an inner the walk skipped, garbage."""
    object_spec = [("Id", UINT32), ("ClassId", UINT32), ("OuterId", UINT32), ("Flags", UINT32), ("NameAnsi", ANSI_STRING)]
    sizes = [("Id", UINT32), ("SystemMemoryBytes", UINT64), ("VideoMemoryBytes", UINT64)]
    no_outer = 0xFFFFFFFF
    with TraceWriter(path) as trace:
        trace.declare("CoreUObject", "BeginSnapshot", [("Cycle", UINT64), ("ObjectArrayNum", UINT32)])
        trace.declare("CoreUObject", "EndSnapshot", [("Cycle", UINT64), ("MetricsCollectionId", UINT32)])
        trace.declare("CoreUObject", "ObjectSpec", object_spec)
        trace.declare("CoreUObject", "ResourceSizeExtraSpec", sizes)
        trace.declare("CoreUObject", "TotalResourceSizeExtraSpec", sizes)
        trace.declare("CoreUObject", "FieldExtraSpec", [("Id", UINT32)])
        trace.declare("CoreUObject", "StructExtraSpec", [("Id", UINT32), ("SuperId", UINT32),
                                                          ("InheritanceSuperId", UINT32), ("StructureSize", INT32)])
        trace.declare("CoreUObject", "ClassExtraSpec", [("Id", UINT32)])
        trace.declare("CoreUObject", "PackageExtraSpec", [("Id", UINT32), ("PackageId", UINT64),
                                                           ("LocalFullPath", WIDE_STRING),
                                                           ("SourcePackageName", WIDE_STRING)])
        trace.event("CoreUObject", "BeginSnapshot", Cycle=trace.cycle(1.0), ObjectArrayNum=31)
        # (id, class id, outer id, name, system bytes, video bytes, traced system bytes, traced video bytes), in walk
        # order (ascending id), as each object's extra events follow its ObjectSpec.
        objects = [(class_id, 0, 5, name, 0, 0, None, None)
                   for class_id, name in enumerate(("Class", "Function", "Struct", "Field", "Package"))]
        objects += [(5, 4, no_outer, "/Script/CoreUObject", 0, 0, None, None),
                    (7, 3, 8, "SynthSub", 20, 0, 25, 7),
                    (8, 3, 20, "SynthAsset", 10, 100, 235, 107),
                    (10, 2, 15, "SynthOrphan", 50, 5, 57, 5),
                    (11, 2, 10, "SynthOrphanChild", 7, 0, 7, 0),
                    (20, 4, no_outer, "/Game/Synth", 1, 0, None, None),
                    (30, 1, 7, "SynthLeaf", 5, 7, 5, 7)]
        for object_id, class_id, outer_id, name, system, video, traced_system, traced_video in objects:
            trace.event("CoreUObject", "ObjectSpec", Id=object_id, ClassId=class_id, OuterId=outer_id, NameAnsi=name)
            if system or video:
                trace.event("CoreUObject", "ResourceSizeExtraSpec", Id=object_id, SystemMemoryBytes=system,
                            VideoMemoryBytes=video)
            if traced_totals and traced_system is not None:
                trace.event("CoreUObject", "TotalResourceSizeExtraSpec", Id=object_id,
                            SystemMemoryBytes=traced_system, VideoMemoryBytes=traced_video)
            if object_id < 5:
                trace.event("CoreUObject", "FieldExtraSpec", Id=object_id)
                trace.event("CoreUObject", "StructExtraSpec", Id=object_id, SuperId=no_outer,
                            InheritanceSuperId=no_outer)
                trace.event("CoreUObject", "ClassExtraSpec", Id=object_id)
            elif class_id == 4:
                trace.event("CoreUObject", "PackageExtraSpec", Id=object_id, LocalFullPath=name)
        trace.event("CoreUObject", "EndSnapshot", Cycle=trace.cycle(1.5))


def cbor_uint(value):
    """A CBOR unsigned integer below 65536."""
    if value < 24:
        return bytes([value])
    if value < 256:
        return bytes([24, value])
    return bytes([25]) + value.to_bytes(2, "big")


def metadata_scope_begin(trace, seconds, metadata_id, spec_offset=0):
    """The begin of a CpuProfiler.EventBatchV3 scope that carries metadata: the cycle, shifted left by 2, with bit 0 set;
    then the metadata id, shifted left by 1, with bit 0 set. An EventBatchV4 or V5 adds 5 to that (spec_offset)."""
    return varint((trace.cycle(seconds) << 2) | 1) + varint(((metadata_id << 1) | 1) + spec_offset)


def cpu_scope(trace, begin, end, metadata_id):
    """A CpuProfiler.EventBatchV3 payload with one scope that carries metadata: its begin and its end (the cycle shifted
    left by 2). The cycles are absolute, which a cycle not below the thread's last one is."""
    return metadata_scope_begin(trace, begin, metadata_id) + scope_end(trace, end)


def write_csv_frames_trace(path):
    """Frame scopes with the RHI's Frame breadcrumb (the engine's frame number and the CSV frame number, as two CBOR
    unsigned integers), which begins on the render thread and again on each thread that translates the frame: engine
    frame 100's scope ends before its CpuProfiler.Metadata event; 101's comes after its own, and again later on the RHI
    thread; 102's ends after a copy that started later, as a scope on another thread can (here nested, so that it is
    analyzed second); 200, of a new CSV capture, numbers its CSV frame 7 again; 201's is still open at the end of the
    trace, and its RHI thread copy, which starts later, ends."""
    with TraceWriter(path) as trace:
        trace.declare("CpuProfiler", "EventSpec", CPU_EVENT_SPEC)
        trace.declare("CpuProfiler", "Metadata", CPU_METADATA)
        trace.declare("CpuProfiler", "EventBatchV3", CPU_BATCH)
        trace.thread(RHI_TID, "RHIThread")
        trace.event("CpuProfiler", "EventSpec", Id=1, Name="Frame")
        trace.event("CpuProfiler", "EventBatchV3", Data=cpu_scope(trace, 1.0, 1.5, 1))
        trace.event("CpuProfiler", "Metadata", Id=1, SpecId=1, Metadata=cbor_uint(100) + cbor_uint(7))
        trace.event("CpuProfiler", "Metadata", Id=2, SpecId=1, Metadata=cbor_uint(101) + cbor_uint(8))
        trace.event("CpuProfiler", "EventBatchV3", Data=cpu_scope(trace, 2.0, 2.5, 2))
        trace.event("CpuProfiler", "EventBatchV3", Data=cpu_scope(trace, 2.2, 2.3, 2), on_thread=RHI_TID)
        trace.event("CpuProfiler", "Metadata", Id=3, SpecId=1, Metadata=cbor_uint(102) + cbor_uint(9))
        trace.event("CpuProfiler", "EventBatchV3", Data=metadata_scope_begin(trace, 3.0, 3)
                    + metadata_scope_begin(trace, 3.2, 3) + scope_end(trace, 3.3) + scope_end(trace, 3.5))
        trace.event("CpuProfiler", "Metadata", Id=4, SpecId=1, Metadata=cbor_uint(200) + cbor_uint(7))
        trace.event("CpuProfiler", "EventBatchV3", Data=cpu_scope(trace, 4.0, 4.5, 4))
        trace.event("CpuProfiler", "Metadata", Id=5, SpecId=1, Metadata=cbor_uint(201) + cbor_uint(8))
        trace.event("CpuProfiler", "EventBatchV3", Data=metadata_scope_begin(trace, 5.0, 5))
        trace.event("CpuProfiler", "EventBatchV3", Data=cpu_scope(trace, 5.2, 5.3, 5), on_thread=RHI_TID)


def coroutine_resume(trace, seconds, coroutine_id, timer_count, resume_number):
    """The resume of a coroutine in a CpuProfiler.EventBatchV5: the cycle, shifted left by 2, with bits 0 and 1 set;
    the coroutine's id; the number of timers it begins again; and the resume number plus 5, as a spec id is written,
    which an EventBatchV3 or V4 has not."""
    return (varint((trace.cycle(seconds) << 2) | 3) + varint(coroutine_id) + varint(timer_count)
            + varint(resume_number + 5))


def coroutine_suspend(trace, seconds, timer_count):
    """The suspension of the coroutine that resumed last: the cycle, shifted left by 2, with bit 1 set; then the number
    of timers it has open."""
    return varint((trace.cycle(seconds) << 2) | 2) + varint(timer_count)


def write_coroutine_trace(path):
    """Four coroutines that suspend on one thread with a timer open and resume on another, where the timer ends.
    Coroutines 7 and 13 have SynthCoroWork open, and 9 and 11 SynthCoroMeta, a timer with metadata. Coroutines 7 and 11
    go from the worker to the render thread, 9 and 13 the other way: whatever order the analysis reads the threads in,
    it reads a resume before the suspension it continues for each of the two timers. A timer that is begun again runs
    for 100 ms more if it is SynthCoroWork and 150 ms more if it is SynthCoroMeta, so the total time of each timer
    tells whether the slices got the names of their own coroutines."""
    with TraceWriter(path) as trace:
        trace.declare("CpuProfiler", "EventSpec", CPU_EVENT_SPEC)
        trace.declare("CpuProfiler", "Metadata", CPU_METADATA)
        trace.declare("CpuProfiler", "EventBatchV5", CPU_BATCH)
        trace.thread(WORKER_TID, "Foreground Worker #0")
        trace.thread(RENDER_TID, "RenderThread 0")
        trace.event("CpuProfiler", "EventSpec", Id=1, Name="SynthCoroWork")
        trace.event("CpuProfiler", "EventSpec", Id=2, Name="SynthCoroMeta")
        trace.event("CpuProfiler", "Metadata", Id=1, SpecId=2, Metadata=cbor_uint(42))
        # (coroutine, the thread of its first slice, the thread of its second, the start of each, with metadata)
        for coroutine_id, first_tid, second_tid, first, second, with_metadata in (
                (7, WORKER_TID, RENDER_TID, 1.0, 2.0, False), (9, RENDER_TID, WORKER_TID, 3.0, 4.0, True),
                (11, WORKER_TID, RENDER_TID, 5.0, 6.0, True), (13, RENDER_TID, WORKER_TID, 7.0, 8.0, False)):
            begin = (metadata_scope_begin if with_metadata else scope_begin)(trace, first + 0.1, 1, spec_offset=5)
            trace.event("CpuProfiler", "EventBatchV5", Data=coroutine_resume(trace, first, coroutine_id, 0, 1) + begin
                        + coroutine_suspend(trace, first + 0.2, 1), on_thread=first_tid)
            end = scope_end(trace, second + (0.15 if with_metadata else 0.1))
            trace.event("CpuProfiler", "EventBatchV5", Data=coroutine_resume(trace, second, coroutine_id, 1, 2) + end
                        + coroutine_suspend(trace, second + 0.2, 0), on_thread=second_tid)


def write_threads_trace(path):
    """CPU scopes on three threads, for the frame tools' thread argument. In each game frame, GameThread has Frame with
    SynthGameWork in it; Foreground Worker #0 waits (WaitForTasks) for longer; RenderThread 0 has a Frame timer of its
    own, with SynthRenderWork in it. A thread the trace does not name has SynthUnnamedWork, in game frame 0 only. Each
    thread's first scopes come before their EventSpec events, so that the analysis keeps the two Frame timers apart
    instead of merging them by name, as in a trace that starts late; whatever order it reads the threads in. Game frames
    start at 1, 2, 4 and 5 s, so frame 1 lasts 2 s, and render frames 0.1 s later."""
    with TraceWriter(path) as trace:
        trace.declare("Misc", "BeginFrame", BEGIN_FRAME)
        trace.declare("CpuProfiler", "EventSpec", CPU_EVENT_SPEC)
        trace.declare("CpuProfiler", "EventBatchV3", CPU_BATCH)
        trace.thread(WORKER_TID, "Foreground Worker #0")
        trace.thread(RENDER_TID, "RenderThread 0")
        starts = (1.0, 2.0, 4.0, 5.0)
        for start, end in zip(starts, starts[1:]):
            if start == starts[1]:
                for spec_id, name, tid in ((1, "Frame", THREAD_TID), (2, "SynthGameWork", THREAD_TID),
                                           (3, "WaitForTasks", THREAD_TID), (4, "Frame", RENDER_TID),
                                           (5, "SynthRenderWork", RENDER_TID), (6, "SynthUnnamedWork", UNNAMED_TID)):
                    trace.event("CpuProfiler", "EventSpec", Id=spec_id, Name=name, on_thread=tid)
            if start == starts[0]:
                trace.event("CpuProfiler", "EventBatchV3", Data=scope_begin(trace, start, 6) + scope_end(trace, start + 0.5),
                            on_thread=UNNAMED_TID)
            trace.event("Misc", "BeginFrame", Cycle=trace.cycle(start), FrameType=GAME_FRAME)
            trace.event("Misc", "BeginFrame", Cycle=trace.cycle(start + 0.1), FrameType=RENDERING_FRAME)
            trace.event("CpuProfiler", "EventBatchV3", Data=scope_begin(trace, start, 1) + scope_begin(trace, start + 0.1, 2)
                        + scope_end(trace, start + 0.5) + scope_end(trace, end - 0.1))
            trace.event("CpuProfiler", "EventBatchV3", Data=scope_begin(trace, start, 3) + scope_end(trace, end - 0.01),
                        on_thread=WORKER_TID)
            trace.event("CpuProfiler", "EventBatchV3", Data=scope_begin(trace, start + 0.1, 4)
                        + scope_begin(trace, start + 0.15, 5) + scope_end(trace, start + 0.25)
                        + scope_end(trace, start + 0.3), on_thread=RENDER_TID)
        trace.event("Misc", "BeginFrame", Cycle=trace.cycle(starts[-1]), FrameType=GAME_FRAME)
        trace.event("Misc", "BeginFrame", Cycle=trace.cycle(starts[-1] + 0.1), FrameType=RENDERING_FRAME)


def content_events(events):
    """A NetTrace.PacketContentEvent payload of (level, kind, id, start bit, end bit) events, in start order: per event
    its kind (0 an object id, 1 a name id), its nesting level, the id, the start as a delta from the previous start,
    and the length."""
    data, last_start = b"", 0
    for level, kind, ident, start, end in events:
        data += bytes([kind, level]) + varint(ident) + varint(start - last_start) + varint(end - start)
        last_start = start
    return data


def write_net_trace(path):
    """One outgoing packet of one connection that holds a reassembled huge object: HugeObjectState (level 0), the
    object (level 1), a component (level 2) and a property inside it (level 3)."""
    with TraceWriter(path) as trace:
        trace.declare("NetTrace", "InitEvent", [("Timestamp", UINT64), ("NetTraceVersion", UINT32),
                                                ("NetTraceReporterVersion", UINT32)])
        trace.declare("NetTrace", "NameEvent", [("NameId", UINT32), ("Name", ANSI_STRING)])
        trace.declare("NetTrace", "ConnectionCreatedEvent", [("GameInstanceId", UINT8), ("ConnectionId", UINT16)])
        trace.declare("NetTrace", "ObjectCreatedEvent", [("TypeId", UINT64), ("ObjectId", UINT64), ("NameId", UINT32),
                                                         ("GameInstanceId", UINT8)])
        trace.declare("NetTrace", "PacketContentEvent", [("ConnectionId", UINT16), ("GameInstanceId", UINT8),
                                                         ("PacketType", UINT8), ("Data", UINT8_ARRAY)])
        trace.declare("NetTrace", "PacketEvent", [("Timestamp", UINT64), ("PacketBits", UINT32),
                                                  ("SequenceNumber", UINT32), ("GameInstanceId", UINT8),
                                                  ("ConnectionId", UINT16), ("PacketType", UINT8)])
        trace.event("NetTrace", "InitEvent", Timestamp=trace.cycle(0.1), NetTraceVersion=6, NetTraceReporterVersion=1)
        for name_id, name in ((1, "HugeObjectState"), (2, "SynthVehicle"), (3, "SynthComponent"), (4, "SynthProperty")):
            trace.event("NetTrace", "NameEvent", NameId=name_id, Name=name)
        trace.event("NetTrace", "ConnectionCreatedEvent", GameInstanceId=1, ConnectionId=1)
        trace.event("NetTrace", "ObjectCreatedEvent", TypeId=1, ObjectId=7, NameId=2, GameInstanceId=1)
        trace.event("NetTrace", "PacketContentEvent", ConnectionId=1, GameInstanceId=1, PacketType=0,
                    Data=content_events([(0, 1, 1, 0, 1000), (1, 0, 7, 10, 900), (2, 1, 3, 20, 300),
                                         (3, 1, 4, 30, 100)]))
        trace.event("NetTrace", "PacketEvent", Timestamp=trace.cycle(1.0), PacketBits=1000, SequenceNumber=1,
                    GameInstanceId=1, ConnectionId=1, PacketType=0)


def write_net_replication_trace(path):
    """Two outgoing packets of one connection, in game frames 0 and 1. The first holds object SynthPawn (level 0) with
    properties Health (40 bits) and Ammo (80 bits) under SynthPawn_State, and RPC ServerFire (200 bits) with its
    RPCSize, FunctionLocator and FunctionParams. Frame 0 also has the Iris type stats of category SynthPawns and the
    poll count of Health; the second packet starts frame 1, which stores frame 0."""
    with TraceWriter(path) as trace:
        trace.declare("Misc", "BeginFrame", [("Cycle", UINT64), ("FrameType", UINT8)])
        trace.declare("Misc", "EndFrame", [("Cycle", UINT64), ("FrameType", UINT8)])
        trace.declare("NetTrace", "InitEvent", [("Timestamp", UINT64), ("NetTraceVersion", UINT32),
                                                ("NetTraceReporterVersion", UINT32)])
        trace.declare("NetTrace", "NameEvent", [("NameId", UINT32), ("Name", ANSI_STRING)])
        trace.declare("NetTrace", "ConnectionCreatedEvent", [("GameInstanceId", UINT8), ("ConnectionId", UINT16)])
        trace.declare("NetTrace", "ObjectCreatedEvent", [("TypeId", UINT64), ("ObjectId", UINT64), ("NameId", UINT32),
                                                         ("GameInstanceId", UINT8)])
        trace.declare("NetTrace", "PacketContentEvent", [("ConnectionId", UINT16), ("GameInstanceId", UINT8),
                                                         ("PacketType", UINT8), ("Data", UINT8_ARRAY)])
        trace.declare("NetTrace", "PacketEvent", [("Timestamp", UINT64), ("PacketBits", UINT32),
                                                  ("SequenceNumber", UINT32), ("GameInstanceId", UINT8),
                                                  ("ConnectionId", UINT16), ("PacketType", UINT8)])
        trace.declare("NetTrace", "NetTypeStatsEvent", [("EngineFrameNumber", UINT64), ("NameId", UINT32),
                                                        ("PollCount", UINT32), ("PollWasteCount", UINT32),
                                                        ("WriteCount", UINT32), ("WriteWasteCount", UINT32),
                                                        ("WriteBits", UINT32), ("WriteWasteBits", UINT32),
                                                        ("GameInstanceId", UINT8)])
        trace.declare("NetTrace", "NetPropertyStatsEvent", [("Timestamp", UINT64), ("TypeNameId", UINT32),
                                                            ("StateNameId", UINT32), ("PropertyNameId", UINT32),
                                                            ("PollCount", UINT64), ("GameInstanceId", UINT8)])
        trace.event("Misc", "BeginFrame", Cycle=trace.cycle(0.05), FrameType=0)
        trace.event("NetTrace", "InitEvent", Timestamp=trace.cycle(0.1), NetTraceVersion=6, NetTraceReporterVersion=1)
        names = ("SynthPawn", "SynthPawn_State", "Health", "Ammo", "ServerFire", "RPCSize", "FunctionLocator",
                 "FunctionParams", "SynthPawns")
        for name_id, name in enumerate(names, 1):
            trace.event("NetTrace", "NameEvent", NameId=name_id, Name=name)
        trace.event("NetTrace", "ConnectionCreatedEvent", GameInstanceId=1, ConnectionId=1)
        trace.event("NetTrace", "ObjectCreatedEvent", TypeId=1, ObjectId=7, NameId=1, GameInstanceId=1)
        trace.event("NetTrace", "PacketContentEvent", ConnectionId=1, GameInstanceId=1, PacketType=0,
                    Data=content_events([(0, 0, 7, 0, 500), (1, 1, 2, 10, 200), (2, 1, 3, 20, 60), (2, 1, 4, 60, 140),
                                         (1, 1, 5, 200, 400), (2, 1, 6, 202, 216), (2, 1, 7, 216, 230),
                                         (2, 1, 8, 230, 400)]))
        trace.event("NetTrace", "PacketEvent", Timestamp=trace.cycle(1.0), PacketBits=500, SequenceNumber=1,
                    GameInstanceId=1, ConnectionId=1, PacketType=0)
        trace.event("NetTrace", "NetTypeStatsEvent", EngineFrameNumber=0, NameId=9, PollCount=10, PollWasteCount=4,
                    WriteCount=6, WriteWasteCount=2, WriteBits=800, WriteWasteBits=200, GameInstanceId=1)
        trace.event("NetTrace", "NetPropertyStatsEvent", Timestamp=trace.cycle(1.2), TypeNameId=9, StateNameId=2,
                    PropertyNameId=3, PollCount=9, GameInstanceId=1)
        trace.event("Misc", "EndFrame", Cycle=trace.cycle(1.5), FrameType=0)
        trace.event("Misc", "BeginFrame", Cycle=trace.cycle(1.5), FrameType=0)
        trace.event("NetTrace", "PacketEvent", Timestamp=trace.cycle(2.0), PacketBits=8, SequenceNumber=2,
                    GameInstanceId=1, ConnectionId=1, PacketType=0)
        trace.event("Misc", "EndFrame", Cycle=trace.cycle(2.5), FrameType=0)


def write_gpu_queue_trace(path, command_line, orphan_end=False, frame_zero_work=False):
    """The GPU data of a -nullrhi run: the null RHI declares one graphics queue, GPU0-Graphics0, and sends only its frame
    boundaries, no GPU work, wait or breadcrumb. The session's command line is command_line. With orphan_end, the trace
    starts inside a GpuWork scope: an end without its begin, which TraceServices' analyzer drops. With frame_zero_work,
    the boundaries start at 0, the engine's first frame, as in a trace from the engine's start: a GpuWork interval
    before the first boundary, and a GpuWait and a GpuWork interval after it, all in GPU frame 0."""
    with TraceWriter(path) as trace:
        trace.declare("Diagnostics", "Session2", SESSION2, important=True)
        trace.event("Diagnostics", "Session2", ConfigurationType=3, TargetType=1, Platform="Win64", AppName="SynthGame",
                    ProjectName="Synth", CommandLine=command_line)
        trace.declare("GpuProfiler", "Init", [("Version", UINT8)], important=True)
        trace.declare("GpuProfiler", "QueueSpec", GPU_QUEUE_SPEC, important=True)
        trace.declare("GpuProfiler", "EventFrameBoundary", GPU_FRAME_BOUNDARY)
        trace.event("GpuProfiler", "Init", Version=2)
        # The queue id holds the type (Graphics is 0), the GPU and the index: 0 is GPU0-Graphics0.
        trace.event("GpuProfiler", "QueueSpec", QueueId=0, TypeString="Graphics")
        trace.declare("GpuProfiler", "EventBeginWork", GPU_BEGIN_WORK)
        trace.declare("GpuProfiler", "EventEndWork", GPU_END_WORK)
        trace.declare("GpuProfiler", "EventWait", GPU_WAIT)

        def work(start, end):
            trace.event("GpuProfiler", "EventBeginWork", QueueId=0, GPUTimestampTOP=trace.cycle(start),
                        CPUTimestamp=trace.cycle(start))
            trace.event("GpuProfiler", "EventEndWork", QueueId=0, GPUTimestampBOP=trace.cycle(end))

        if orphan_end:
            trace.event("GpuProfiler", "EventEndWork", QueueId=0, GPUTimestampBOP=trace.cycle(0.010))
        if frame_zero_work:
            work(0.010, 0.012)
            trace.event("GpuProfiler", "EventFrameBoundary", QueueId=0, FrameNumber=0)
            trace.event("GpuProfiler", "EventWait", QueueId=0, StartTime=trace.cycle(0.012),
                        EndTime=trace.cycle(0.013))
            work(0.013, 0.015)
        for frame in range(1, 11):
            trace.event("GpuProfiler", "EventFrameBoundary", QueueId=0, FrameNumber=frame)


def write_gpu_queue_spec_trace(path, spec):
    """A GpuWork interval with no QueueSpec before it. With spec "late", on queue 0, GPU0-Graphics0, whose QueueSpec
    comes after GPU_QUEUE_SPEC_PADDING frame boundaries; with "other", on queue 1, which the trace never declares, next
    to queue 0 without GPU scopes; with "frame_zero", the same next to a GpuWork interval of queue 0 in its GPU frame 0,
    before its first frame boundary; with "none", on queue 1 of a trace without any QueueSpec."""
    with TraceWriter(path) as trace:
        trace.declare("GpuProfiler", "Init", [("Version", UINT8)], important=True)
        trace.declare("GpuProfiler", "QueueSpec", GPU_QUEUE_SPEC, important=True)
        trace.declare("GpuProfiler", "EventFrameBoundary", GPU_FRAME_BOUNDARY)
        trace.declare("GpuProfiler", "EventBeginWork", GPU_BEGIN_WORK)
        trace.declare("GpuProfiler", "EventEndWork", GPU_END_WORK)
        trace.event("GpuProfiler", "Init", Version=2)
        if spec in ("other", "frame_zero"):
            trace.event("GpuProfiler", "QueueSpec", QueueId=0, TypeString="Graphics")
        if spec == "frame_zero":
            trace.event("GpuProfiler", "EventBeginWork", QueueId=0, GPUTimestampTOP=trace.cycle(0.005),
                        CPUTimestamp=trace.cycle(0.005))
            trace.event("GpuProfiler", "EventEndWork", QueueId=0, GPUTimestampBOP=trace.cycle(0.007))
        queue = 0 if spec == "late" else 1
        trace.event("GpuProfiler", "EventFrameBoundary", QueueId=queue, FrameNumber=1)
        trace.event("GpuProfiler", "EventBeginWork", QueueId=queue, GPUTimestampTOP=trace.cycle(0.010),
                    CPUTimestamp=trace.cycle(0.010))
        trace.event("GpuProfiler", "EventEndWork", QueueId=queue, GPUTimestampBOP=trace.cycle(0.012))
        if spec == "late":
            for _ in range(GPU_QUEUE_SPEC_PADDING):
                trace.event("GpuProfiler", "EventFrameBoundary", QueueId=0, FrameNumber=1)
            trace.event("GpuProfiler", "QueueSpec", QueueId=0, TypeString="Graphics")
        for frame in range(2, 5):
            trace.event("GpuProfiler", "EventFrameBoundary", QueueId=0, FrameNumber=frame)


def gpu_frame_time(frame):
    """The time t of GPU frame f in write_gpu_frames_trace, in seconds: 0.100 + 0.020 x f."""
    return round(0.100 + 0.020 * frame, 6)


def write_gpu_frames_trace(path, case):
    """GPU frames for the frame start (usually the first GpuWork on GPU0-Graphics0) and the GPU time. Frame f has the
    time t = gpu_frame_time(f), and its items come after its frame boundaries on every queue (Compute, then Graphics). With
    case "mixed", frames 1 to 10 on GPU0-Graphics0 and GPU0-Compute0, each with:
    - a Compute GpuWait from t - 0.005 to t - 0.0045, the frame's earliest item;
    - Compute GpuWork A from t - 0.004 to t - 0.003, which ends before t;
    - Compute GpuWork B from t - 0.002 to t + 0.001, which counts from t in the GPU time (in frame 1, to t + 0.012,
      after the end of the Graphics work);
    - Graphics GpuWork from t to t + 0.010, the frame start.
    Frame 3 has only the wait, and frame 6 no Graphics work. Frame 8 loses two scopes: a second Graphics begin at
    t + 0.003 drops the one that began at t, and a second begin of A drops the first one, at t - 0.004.
    With case "compute_only", frames 1 to 5 with the Compute items only; the Graphics queue has only its frame
    boundaries. With case "waits_only", frames 1 to 5 with only a GpuWait on each queue: from t - 0.005 to t - 0.0045
    on Compute, and from t - 0.004 to t - 0.0035 on Graphics.
    With case "two_gpus", frames 1 to 6 on four queues, GPU0-Graphics0, GPU0-Compute0, GPU1-Graphics0 and
    GPU1-Compute0: GPU0 Graphics work from t to t + 0.010 and Compute work from t - 0.002 to t + 0.002; GPU1 Graphics
    work from t - 0.006 to t - 0.004 (none in frame 4) and Compute work from t - 0.007 to t - 0.003, past the GPU1
    Graphics work.
    With case "past_removed", frames 1 to 4 with Graphics work from t to t + 0.010. Frame 1 also has Compute work from
    t + 0.005 to t + 0.045, past the start of frame 3, and frame 2 loses its first Graphics scope, as frame 8 of
    "mixed"."""
    with TraceWriter(path) as trace:
        trace.declare("GpuProfiler", "Init", [("Version", UINT8)], important=True)
        trace.declare("GpuProfiler", "QueueSpec", GPU_QUEUE_SPEC, important=True)
        trace.declare("GpuProfiler", "EventFrameBoundary", GPU_FRAME_BOUNDARY)
        trace.declare("GpuProfiler", "EventBeginWork", GPU_BEGIN_WORK)
        trace.declare("GpuProfiler", "EventEndWork", GPU_END_WORK)
        trace.declare("GpuProfiler", "EventWait", GPU_WAIT)
        trace.event("GpuProfiler", "Init", Version=2)
        queues = [GPU0_GRAPHICS, GPU0_COMPUTE] + ([GPU1_GRAPHICS, GPU1_COMPUTE] if case == "two_gpus" else [])
        for queue_id, type_string, _ in queues:
            trace.event("GpuProfiler", "QueueSpec", QueueId=queue_id, TypeString=type_string)

        def begin(queue, start):
            trace.event("GpuProfiler", "EventBeginWork", QueueId=queue[0], GPUTimestampTOP=trace.cycle(start),
                        CPUTimestamp=trace.cycle(start))

        def work(queue, start, end):
            begin(queue, start)
            trace.event("GpuProfiler", "EventEndWork", QueueId=queue[0], GPUTimestampBOP=trace.cycle(end))

        def wait(queue, start, end):
            trace.event("GpuProfiler", "EventWait", QueueId=queue[0], StartTime=trace.cycle(start),
                        EndTime=trace.cycle(end))

        last_frame = {"mixed": 10, "two_gpus": 6, "past_removed": 4}.get(case, 5)
        for frame in range(1, last_frame + 1):
            t = gpu_frame_time(frame)
            for queue in sorted(queues, key=lambda queue: queue[1] != "Compute"):
                trace.event("GpuProfiler", "EventFrameBoundary", QueueId=queue[0], FrameNumber=frame)
            if case == "two_gpus":
                work(GPU0_GRAPHICS, t, t + 0.010)
                work(GPU0_COMPUTE, t - 0.002, t + 0.002)
                if frame != 4:
                    work(GPU1_GRAPHICS, t - 0.006, t - 0.004)
                work(GPU1_COMPUTE, t - 0.007, t - 0.003)
                continue
            if case == "past_removed":
                if frame == 1:
                    work(GPU0_COMPUTE, t + 0.005, t + 0.045)
                if frame == 2:
                    begin(GPU0_GRAPHICS, t)
                    work(GPU0_GRAPHICS, t + 0.003, t + 0.010)
                else:
                    work(GPU0_GRAPHICS, t, t + 0.010)
                continue
            wait(GPU0_COMPUTE, t - 0.005, t - 0.0045)
            if case == "waits_only":
                wait(GPU0_GRAPHICS, t - 0.004, t - 0.0035)
                continue
            if case == "mixed" and frame == 3:
                continue
            if case == "mixed" and frame == 8:
                begin(GPU0_COMPUTE, t - 0.004)
            work(GPU0_COMPUTE, t - 0.004, t - 0.003)
            work(GPU0_COMPUTE, t - 0.002, t + (0.012 if case == "mixed" and frame == 1 else 0.001))
            if case == "compute_only" or (case == "mixed" and frame == 6):
                continue
            if case == "mixed" and frame == 8:
                begin(GPU0_GRAPHICS, t)
                work(GPU0_GRAPHICS, t + 0.003, t + 0.010)
            else:
                work(GPU0_GRAPHICS, t, t + 0.010)


def write_verse_trace(path):
    """Verse sampling as the current runtime traces it. LateDeclared is declared after its samples, as declarations
    re-sent on connection can be; the events are declared without important=True, like the runtime's, since the
    important events of a read reach the analyzer first and would declare it before its samples."""
    with TraceWriter(path) as trace:
        trace.declare("Verse", "DeclareString", VERSE_DECLARE_STRING)
        trace.declare("Verse", "BytecodeSample", VERSE_SAMPLE)
        trace.declare("Verse", "NativeSample", VERSE_SAMPLE)

        def declare(function):
            name, file, line = function
            trace.event("Verse", "DeclareString", Id=VERSE_IDS[function], Name=name, FilePath=file, Line=line)

        for function in VERSE_DECLARED:
            declare(function)
        # Their lines run opposite their declarations, so only the lowest-line rule shows the last one in many.verse.
        for index in range(MAX_CALL_TREE_CANDIDATES + 1):
            file = "many.verse" if index < MAX_CALL_TREE_CANDIDATES else "many_other.verse"
            trace.event("Verse", "DeclareString", Id=100 + index, Name=f"SynthMany{index:03}", FilePath=file,
                        Line=MAX_CALL_TREE_CANDIDATES + 1 - index)
        for running_since, samples in VERSE_RUNS:
            for kind, seconds, stack, line, offset in samples:
                trace.event("Verse", "BytecodeSample" if kind == "B" else "NativeSample", Cycles=trace.cycle(seconds),
                            BytecodeOffset=offset, Line=line, RunningSince=trace.cycle(running_since),
                            SleepGap=trace.cycle(VERSE_SLEEP_GAP_SECONDS),
                            Callstack=struct.pack(f"<{len(stack)}I", *(VERSE_IDS[f] for f in reversed(stack))))
        declare(LATE)


def write_legacy_verse_trace(path):
    """Verse sampling as a runtime before VI-57 and CL 60891051 traced it: Legacy, declared with only an id and a name,
    and the bytecode samples of VERSE_LEGACY_SAMPLES, without RunningSince or SleepGap."""
    with TraceWriter(path) as trace:
        trace.declare("Verse", "DeclareString", VERSE_LEGACY_DECLARE_STRING)
        trace.declare("Verse", "BytecodeSample", VERSE_LEGACY_SAMPLE)
        trace.event("Verse", "DeclareString", Id=1, Name="Legacy")
        for seconds, line in VERSE_LEGACY_SAMPLES:
            trace.event("Verse", "BytecodeSample", Cycles=trace.cycle(seconds), Line=line,
                        Callstack=struct.pack("<I", 1))


def open_trace(proxy, rid, path, **options):
    """trace_open path: its answer for a status ok, else None."""
    opened = proxy.tool_result(rid, "trace_open", {"file_path": path, **options}, timeout=300)
    ok = check(isinstance(opened, dict) and opened.get("status") == "ok",
               f"trace_open {os.path.basename(path)} ({str(opened)[:160]})")
    return opened if ok else None


def call(proxy, rid, toolset, tool, arguments):
    """A tool through call_tool: its JSON result, or {"error": ...}."""
    return tool_json(proxy.tool(rid, "call_tool", {"toolset_name": toolset, "tool_name": tool,
                                                    "arguments": arguments}, timeout=120))


def counter_values(proxy, rid, name):
    return call(proxy, rid, "trace-cpu", "trace_counter_values", {"counter_name": name})


def check_values(answer, name, values):
    """answer is the counter of that exact name with exactly those values."""
    check(isinstance(answer, dict) and answer.get("name") == name and answer.get("values") == values,
          f"{name}: values {values} ({str(answer)[:200]})")


def check_samples(answer, name, times, values):
    """answer is the counter of that exact name with exactly those values, at those times (to the nanosecond)."""
    got = answer.get("times") if isinstance(answer, dict) else None
    got_times = [round(t, 9) for t in got] if isinstance(got, list) else got
    check(isinstance(answer, dict) and answer.get("name") == name and answer.get("values") == values
          and got_times == times, f"{name}: values {values} at {times} ({str(answer)[:300]})")


def check_no_samples(answer, name):
    """answer is the no-samples error of the counter of that exact name."""
    error = answer.get("error", "") if isinstance(answer, dict) else ""
    check(isinstance(error, str) and f'Counter "{name}"' in error and "has no samples" in error,
          f"{name}: the no-samples error ({str(answer)[:200]})")


def near(value, expected, tolerance=1e-6):
    """value is a number within tolerance of expected. The tools round ms to 2 decimals and seconds to 3, and the
    trace's cycles are exact, so a rounded value is the written one to about 1e-9."""
    return (isinstance(value, (int, float)) and not isinstance(value, bool)
            and abs(value - expected) <= tolerance)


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
            and all(got[:2] == want[:2] and near(got[2], want[2]) and near(got[3], want[3])
                    for got, want in zip(found, expected)))


def worst_by_frame(summary):
    """The worst frames of a trace_gpu_frame_summary answer, by frame number. Empty when an entry is not an object or
    two entries have the same frame number, so the checks on it fail."""
    worst = summary.get("worst_frames") if isinstance(summary, dict) else None
    if not isinstance(worst, list) or not all(isinstance(entry, dict) for entry in worst):
        return {}
    by_frame = {entry.get("gpu_frame"): entry for entry in worst}
    return by_frame if len(by_frame) == len(worst) else {}


def queue_rows(queues):
    """The queues of a trace_gpu_queues answer, by name; empty when a row is not an object or a name repeats."""
    rows = queues.get("queues") if isinstance(queues, dict) else None
    if not isinstance(rows, list) or not all(isinstance(row, dict) for row in rows):
        return {}
    by_name = {row.get("name"): row for row in rows}
    return by_name if len(by_name) == len(rows) else {}


state = fresh_state("synthetic_traces")
os.makedirs(state, exist_ok=True)
main_trace = os.path.join(state, "synthetic_main.utrace")
many_trace = os.path.join(state, "synthetic_many_counters.utrace")
snapshot_trace = os.path.join(state, "synthetic_snapshot.utrace")
object_snapshot_trace = os.path.join(state, "synthetic_object_snapshot.utrace")
object_snapshot_quick_trace = os.path.join(state, "synthetic_object_snapshot_quick.utrace")
csv_frames_trace = os.path.join(state, "synthetic_csv_frames.utrace")
threads_trace = os.path.join(state, "synthetic_threads.utrace")
net_trace = os.path.join(state, "synthetic_net.utrace")
ops_trace = os.path.join(state, "synthetic_ops.utrace")
verse_trace = os.path.join(state, "synthetic_verse.utrace")
legacy_verse_trace = os.path.join(state, "synthetic_verse_legacy.utrace")
net_replication_trace = os.path.join(state, "synthetic_net_replication.utrace")
coroutine_trace = os.path.join(state, "synthetic_coroutine.utrace")
# The same GPU data, from a -nullrhi run, from a run without it, and with an end without its begin: (trace, its run,
# its command line, -nullrhi, an orphan end).
gpu_traces = ((os.path.join(state, "synthetic_gpu_nullrhi.utrace"), "a -nullrhi run",
               " -trace=default -nullrhi -unattended", True, False),
              (os.path.join(state, "synthetic_gpu_queue.utrace"), "a run without -nullrhi",
               " -trace=default -unattended", False, False),
              (os.path.join(state, "synthetic_gpu_orphan_end.utrace"), "a trace that starts inside a GpuWork scope",
               " -trace=default -unattended", False, True))
gpu_frame_zero_trace = os.path.join(state, "synthetic_gpu_frame_zero.utrace")
# GPU work the analyzer drops, as its queue has no QueueSpec yet: (trace, the case, the end of the warning, the
# QueueSpec: "late", "other", "frame_zero" or "none", as in write_gpu_queue_spec_trace).
gpu_queue_spec_traces = ((os.path.join(state, "synthetic_gpu_late_queue_spec.utrace"), "before their queue's QueueSpec",
                          "they came before their queue was declared (GPU0-Graphics0: 2)", "late"),
                         (os.path.join(state, "synthetic_gpu_undeclared_queue.utrace"), "on a queue without a QueueSpec",
                          "their queue is not declared in the trace (queue id 1: 2)", "other"),
                         (os.path.join(state, "synthetic_gpu_undeclared_queue_frame_zero.utrace"),
                          "on a queue without a QueueSpec, next to work only in GPU frame 0",
                          "their queue is not declared in the trace (queue id 1: 2)", "frame_zero"),
                         (os.path.join(state, "synthetic_gpu_no_queue_spec.utrace"), "in a trace without any QueueSpec",
                          "their queue is not declared in the trace (queue id 1: 2)", "none"))
gpu_frames_traces = {case: os.path.join(state, f"synthetic_gpu_frames_{case}.utrace") for case in GPU_FRAMES_CASES}
write_main_trace(main_trace)
write_many_counters_trace(many_trace)
write_snapshot_trace(snapshot_trace)
write_object_snapshot_trace(object_snapshot_trace, traced_totals=True)
write_object_snapshot_trace(object_snapshot_quick_trace, traced_totals=False)
write_csv_frames_trace(csv_frames_trace)
write_threads_trace(threads_trace)
write_net_trace(net_trace)
write_ops_trace(ops_trace)
write_verse_trace(verse_trace)
write_legacy_verse_trace(legacy_verse_trace)
write_net_replication_trace(net_replication_trace)
write_coroutine_trace(coroutine_trace)
for gpu_trace, _, command_line, _, orphan_end in gpu_traces:
    write_gpu_queue_trace(gpu_trace, command_line, orphan_end=orphan_end)
write_gpu_queue_trace(gpu_frame_zero_trace, " -trace=default -unattended", frame_zero_work=True)
for gpu_trace, _, _, spec in gpu_queue_spec_traces:
    write_gpu_queue_spec_trace(gpu_trace, spec)
for case, gpu_trace in gpu_frames_traces.items():
    write_gpu_frames_trace(gpu_trace, case)
info(f"traces written: {os.path.getsize(main_trace)}, {os.path.getsize(many_trace)}, "
     f"{os.path.getsize(snapshot_trace)}, {os.path.getsize(csv_frames_trace)}, {os.path.getsize(threads_trace)}, "
     f"{os.path.getsize(net_trace)}, "
     f"{os.path.getsize(ops_trace)}, {os.path.getsize(verse_trace)}, {os.path.getsize(legacy_verse_trace)}, "
     f"{', '.join(str(os.path.getsize(trace[0])) for trace in gpu_traces)}, {os.path.getsize(gpu_frame_zero_trace)}, "
     f"{', '.join(str(os.path.getsize(trace[0])) for trace in gpu_queue_spec_traces)}, "
     f"{', '.join(str(os.path.getsize(trace)) for trace in gpu_frames_traces.values())} bytes")

rids = itertools.count(1)
p = Proxy(env_for(state, "synthetic-traces"), mode_args=())
need(open_trace(p, next(rids), main_trace), "the main synthetic trace loads")

# A build without checks (Test, Shipping) does not evaluate the expression of a check(), so a name read inside one is
# lost there: the RegionBegin then opens no region of that name, and its RegionEnd makes one of no length.
section("regions: a region keeps the name of its RegionBegin event, also in builds without checks")
regions = call(p, next(rids), "trace-cpu", "trace_regions", {})
rows = regions.get("regions") if isinstance(regions, dict) else None
check(isinstance(rows, list) and [(r.get("name"), r.get("begin_s"), r.get("end_s")) for r in rows]
      == [("SynthRegion", 0.5, 0.75)],
      f"one region, SynthRegion from 0.5 to 0.75 s ({str(regions)[:200]})")

section("counter 0: trace_counter_values finds the first counter of a trace when it has no samples")
check_no_samples(counter_values(p, next(rids), "SynthFirstCounter"), "SynthFirstCounter")

section("counter ids: past 10,000 Counters counters, Stats counters still have ids of their own")
check_values(counter_values(p, next(rids), "SynthLastCounter"), "SynthLastCounter", [42.0])
check_values(counter_values(p, next(rids), "SynthStatAfterCounters"), "SynthStatAfterCounters", [7.0])

section("stats batches: a varint longer than 10 bytes, or an op the decoder does not know, ends the batch")
check_no_samples(counter_values(p, next(rids), "SynthStatOverlong"), "SynthStatOverlong")
check_no_samples(counter_values(p, next(rids), "SynthStatUnknownOp"), "SynthStatUnknownOp")
# 5 is before the overlong varint; 6 is after it, and 9 after the unknown op.
check_values(counter_values(p, next(rids), "SynthStatGood"), "SynthStatGood", [5.0])

# Counter ids are 32-bit: 16-bit ids would wrap at the second Stats counter, onto the first counter's id.
section("counter ids: a trace with more than 65,536 counters keeps them all")
opened = need(open_trace(p, next(rids), many_trace), "the trace with 65,537 counters loads")
check(opened.get("counter_count") == 65537, f"trace_open counts 65,537 counters ({opened.get('counter_count')})")
check_values(counter_values(p, next(rids), "SynthMany00001"), "SynthMany00001", [1.0])
check_no_samples(counter_values(p, next(rids), "SynthMany10001"), "SynthMany10001")
last = f"SynthMany{TRACE_COUNTER_IDS - 1:05}"
check_values(counter_values(p, next(rids), last), last, [2.0])
check_values(counter_values(p, next(rids), "SynthManyStatA"), "SynthManyStatA", [3.0])
check_values(counter_values(p, next(rids), "SynthManyStatB"), "SynthManyStatB", [4.0])

section("empty snapshot: trace_object_metrics answers for a snapshot without objects")
need(open_trace(p, next(rids), snapshot_trace, include_objects=True), "the snapshot trace loads with include_objects")
metrics = call(p, next(rids), "trace-objects", "trace_object_metrics", {})
snapshots = metrics.get("snapshots") if isinstance(metrics, dict) else None
check(isinstance(snapshots, list) and len(snapshots) == 1 and snapshots[0].get("snapshot_id") == 0
      and snapshots[0].get("collection_status") == "none",
      f"snapshot 0, with collection_status none ({str(metrics)[:200]})")

# Each object's inclusive size is its own plus its inners'. SynthOrphan's outer is missing, so it is a root. The traced
# totals match the inclusive sizes except SynthAsset's, which holds 200 bytes of an inner the walk skipped.
section("object snapshot: inclusive sizes, an object whose outer is missing, and traced totals compared with them")
need(open_trace(p, next(rids), object_snapshot_trace, include_objects=True),
     "the object snapshot trace loads with include_objects")
overview = call(p, next(rids), "trace-objects", "trace_object_overview", {})
overview = overview if isinstance(overview, dict) else {}
check(overview.get("has_total_memory_sizes") is True and overview.get("has_traced_total_memory_sizes") is True,
      f"inclusive sizes and traced totals ({str(overview)[:200]})")
check(overview.get("total_system_memory_bytes") == 93 and overview.get("total_video_memory_bytes") == 112,
      f"exclusive sums of 93 and 112 bytes ({overview.get('total_system_memory_bytes')}, "
      f"{overview.get('total_video_memory_bytes')})")
check(overview.get("outer_missing_object_count") == 1 and overview.get("outer_missing_system_bytes") == 57
      and overview.get("outer_missing_video_bytes") == 5,
      f"one object misses its outer: 57 and 5 bytes, its inner included ({str(overview)[:300]})")
checks = overview.get("totals_check")
first = checks[0] if isinstance(checks, list) and len(checks) == 1 and isinstance(checks[0], dict) else {}
check(first.get("snapshot_id") == 0 and first.get("compared_object_count") == 5
      and first.get("different_object_count") == 1 and first.get("traced_above_bytes") == 200
      and first.get("inclusive_above_bytes") == 0 and first.get("outer_missing_traced_bytes") == 62,
      f"totals_check: snapshot 0, 5 objects compared, one 200 bytes above, 62 outer-missing traced bytes "
      f"({str(checks)[:300]})")
classes = first.get("classes")
check(isinstance(classes, list) and len(classes) == 1 and classes[0].get("class_name") == "Field"
      and classes[0].get("compared_object_count") == 2 and classes[0].get("different_object_count") == 1
      and classes[0].get("traced_above_bytes") == 200 and classes[0].get("inclusive_above_bytes") == 0
      and classes[0].get("largest_differences")
      == [{"name": "SynthAsset", "system_difference_bytes": 200, "video_difference_bytes": 0}],
      f"totals_check: the difference is on SynthAsset, of class Field ({str(classes)[:300]})")
instances = call(p, next(rids), "trace-objects", "trace_object_instances", {"top_n": 0})
rows = {row.get("name"): row for row in instances.get("objects", [])} if isinstance(instances, dict) else {}
for name, system, video in (("SynthAsset", 35, 107), ("SynthSub", 25, 7), ("SynthLeaf", 5, 7),
                            ("SynthOrphan", 57, 5), ("/Game/Synth", 36, 107)):
    row = rows.get(name, {})
    check(row.get("inclusive_system_bytes") == system and row.get("inclusive_video_bytes") == video,
          f"trace_object_instances: {name} has inclusive sizes of {system} and {video} bytes ({str(row)[:200]})")

section("object snapshot without traced totals: inclusive sizes, and no totals_check")
need(open_trace(p, next(rids), object_snapshot_quick_trace, include_objects=True),
     "the object snapshot trace without traced totals loads with include_objects")
overview = call(p, next(rids), "trace-objects", "trace_object_overview", {})
overview = overview if isinstance(overview, dict) else {}
check(overview.get("has_total_memory_sizes") is True and overview.get("has_traced_total_memory_sizes") is False
      and "totals_check" not in overview,
      f"inclusive sizes, no traced totals and no totals_check ({str(overview)[:300]})")

# Until its metadata event arrives, the analyzer names the scope "<unknown>" and gives it no payload.
section("csv frames: one per engine frame, at its breadcrumb's earliest start, also when the scope ends before its "
        "metadata event")
need(open_trace(p, next(rids), csv_frames_trace, include_csv_frames=True),
     "the CSV frames trace loads with include_csv_frames")
frames = call(p, next(rids), "trace-cpu", "trace_csv_frames", {})
check(isinstance(frames, dict) and frames.get("times") == [1.0, 2.0, 3.0, 4.0, 5.0]
      and frames.get("csv_frames") == [7, 8, 9, 7, 8],
      "trace_csv_frames: CSV frames 7, 8, 9, 7 (a new capture) and 8 at 1, 2, 3, 4 and 5 s: not again for the RHI "
      "thread's copy, frame 9 at the start of the scope that ended last, and the last frame at the start of the scope "
      f"still open at the end of the trace ({str(frames)[:200]})")
frames = call(p, next(rids), "trace-cpu", "trace_csv_frames", {"start_time": 2.1})
check(isinstance(frames, dict) and frames.get("times") == [3.0, 4.0, 5.0] and frames.get("csv_frames") == [9, 7, 8],
      "trace_csv_frames from 2.1 s: the frames that start from there, not CSV frame 8 at its RHI thread copy's 2.2 s "
      f"({str(frames)[:200]})")

section("threads: the frame tools rank the frame type's own thread by default, all on request, a name in any case")
need(open_trace(p, next(rids), threads_trace), "the threads trace loads")


def timer_names(answer, key="timers"):
    rows = answer.get(key) if isinstance(answer, dict) else None
    return [row.get("name") for row in rows] if isinstance(rows, list) else None


details = call(p, next(rids), "trace-cpu", "trace_frame_details", {"frame_index": 1})
check(isinstance(details, dict) and details.get("thread") == "GameThread"
      and timer_names(details) == ["Frame", "SynthGameWork"],
      f"trace_frame_details, frame 1: GameThread's Frame and SynthGameWork, not the worker's wait ({str(details)[:300]})")
rows = details.get("timers") if isinstance(details, dict) else None
check(isinstance(rows, list) and all(isinstance(row.get("timer_id"), int) for row in rows),
      f"trace_frame_details: each timer row has its timer_id ({str(rows)[:200]})")
game_frame_id = rows[0].get("timer_id") if rows else None
every = call(p, next(rids), "trace-cpu", "trace_frame_details", {"frame_index": 1, "thread": "all"})
check(isinstance(every, dict) and every.get("thread") == "all" and (timer_names(every) or [None])[0] == "WaitForTasks"
      and sorted(timer_names(every)) == ["Frame", "Frame", "SynthGameWork", "SynthRenderWork", "WaitForTasks"],
      f"trace_frame_details, thread all: every thread's timers, the worker's wait first ({str(every)[:300]})")
worker = call(p, next(rids), "trace-cpu", "trace_frame_details", {"frame_index": 1, "thread": "foreground WORKER #0"})
check(isinstance(worker, dict) and worker.get("thread") == "Foreground Worker #0"
      and timer_names(worker) == ["WaitForTasks"],
      f"trace_frame_details, a thread named in another case: that thread only, as the trace names it ({str(worker)[:300]})")
render = call(p, next(rids), "trace-cpu", "trace_frame_details", {"frame_index": 1, "frame_type": "render"})
render_rows = render.get("timers") if isinstance(render, dict) else None
check(isinstance(render, dict) and render.get("thread") == "RenderThread 0"
      and timer_names(render) == ["Frame", "SynthRenderWork"] and render_rows[0].get("timer_id") != game_frame_id,
      f"trace_frame_details, render frames: RenderThread 0's timers, its Frame another timer than GameThread's "
      f"({str(render)[:300]})")
unknown = call(p, next(rids), "trace-cpu", "trace_frame_details", {"frame_index": 1, "thread": "NoSuchThread"})
check("error" in unknown and "GameThread, RenderThread 0, Foreground Worker #0, Thread_7." in unknown["error"],
      f"trace_frame_details, an unknown thread: an error that lists the trace's threads, the most scopes first, one "
      f"without a name as Thread_<id> ({str(unknown)[:300]})")
unnamed = call(p, next(rids), "trace-cpu", "trace_frame_details", {"frame_index": 0, "thread": "thread_7"})
check(isinstance(unnamed, dict) and unnamed.get("thread") == "Thread_7" and timer_names(unnamed) == ["SynthUnnamedWork"],
      f"trace_frame_details, Thread_7 as the error lists it: that thread without a name ({str(unnamed)[:300]})")
hitches = call(p, next(rids), "trace-cpu", "trace_hitch_analysis", {"hitch_threshold_ms": 1500})
check(isinstance(hitches, dict) and hitches.get("thread") == "GameThread" and hitches.get("hitch_count") == 1
      and timer_names(hitches, "top_timers") == ["Frame", "SynthGameWork"]
      and timer_names(hitches, "worst_frame_top_timers") == ["Frame", "SynthGameWork"],
      f"trace_hitch_analysis: frame 1, with GameThread's timers ({str(hitches)[:300]})")
hitches = call(p, next(rids), "trace-cpu", "trace_hitch_analysis", {"hitch_threshold_ms": 1500, "thread": "all"})
every_timer = ["Frame", "Frame", "SynthGameWork", "SynthRenderWork", "WaitForTasks"]
check(isinstance(hitches, dict) and hitches.get("thread") == "all"
      and all((timer_names(hitches, key) or [None])[0] == "WaitForTasks"
              and sorted(timer_names(hitches, key)) == every_timer for key in ("top_timers", "worst_frame_top_timers")),
      f"trace_hitch_analysis, thread all: every thread's timers, the worker's wait first ({str(hitches)[:300]})")
compared = call(p, next(rids), "trace-cpu", "trace_compare_frames",
                {"range_a_start": 0, "range_a_end": 0, "range_b_start": 1, "range_b_end": 1})
compared_rows = compared.get("timers") if isinstance(compared, dict) else None
game_ids = {row.get("name"): row.get("timer_id") for row in rows or []}
check(isinstance(compared, dict) and compared.get("thread") == "GameThread"
      and sorted(timer_names(compared) or []) == ["Frame", "SynthGameWork"]
      and all(isinstance(row.get("timer_id"), int) and row.get("timer_id") == game_ids.get(row.get("name"))
              for row in compared_rows),
      f"trace_compare_frames: GameThread's timers, each with its own timer_id, as trace_frame_details gives it "
      f"({game_ids}; {str(compared)[:300]})")
invalid = p.tool(next(rids), "call_tool", {"toolset_name": "trace-cpu", "tool_name": "trace_hitch_analysis",
                                           "arguments": {"thread": ""}}, timeout=60)
check(isinstance(invalid, dict) and invalid.get("error", {}).get("code") == -32602,
      f"trace_hitch_analysis, an empty thread: invalid params ({str(invalid)[:200]})")

section("timer ids: trace_timing_calltree picks the timer of a shared name with the most time, or the one of timer_id")
tree = call(p, next(rids), "trace-cpu", "trace_timing_calltree", {"timer_name": "Frame"})
candidates = tree.get("candidates") if isinstance(tree, dict) else None
render_frame_id = render_rows[0].get("timer_id") if render_rows else None
check(isinstance(tree, dict) and tree.get("timer_id") == game_frame_id and tree.get("candidate_count") == 2
      and [c.get("timer_id") for c in candidates or []] == [game_frame_id, render_frame_id]
      and timer_names(tree, "callees") == ["SynthGameWork"],
      f"trace_timing_calltree Frame: GameThread's Frame, with both timers as candidates ({str(tree)[:300]})")
tree = call(p, next(rids), "trace-cpu", "trace_timing_calltree", {"timer_id": render_frame_id})
check(isinstance(tree, dict) and tree.get("timer_id") == render_frame_id and "candidates" not in tree
      and timer_names(tree, "callees") == ["SynthRenderWork"],
      f"trace_timing_calltree, the render Frame's timer_id: its own callees ({str(tree)[:300]})")

# The levels of net content events are 8-bit: the object's level plus a depth of 257 would wrap to 2, its components.
section("net: trace_net_huge_object_breakdown reports the depth asked for, also past the deepest level")
need(open_trace(p, next(rids), net_trace, include_net=True), "the net trace loads with include_net")
for depth, expected in ((1, ["SynthComponent"]), (2, ["SynthProperty"]), (257, [])):
    breakdown = call(p, next(rids), "trace-net", "trace_net_huge_object_breakdown", {"depth": depth})
    types = breakdown.get("types") if isinstance(breakdown, dict) else None
    found = ([(t.get("name"), [c.get("name") for c in t.get("components", [])]) for t in types]
             if isinstance(types, list) else None)
    check(found == [("SynthVehicle", expected)],
          f"depth {depth}: SynthVehicle with components {expected} ({str(breakdown)[:200]})")

section("net: trace_net_replication_breakdown groups property bits by object type and RPC bits by their target")
need(open_trace(p, next(rids), net_replication_trace, include_net=True), "the net replication trace loads with include_net")
breakdown = call(p, next(rids), "trace-net", "trace_net_replication_breakdown", {})


def owners(group):
    return ([(o.get("name"), [(m.get("name"), m.get("total_bytes")) for m in o.get("members", [])])
             for o in breakdown.get(group, [])] if isinstance(breakdown, dict) else None)


check(owners("object_types") == [("SynthPawn", [("Ammo", 10.0), ("Health", 5.0)])],
      f"object_types: SynthPawn with Ammo (10 bytes) and Health (5 bytes) ({str(breakdown)[:300]})")
check(owners("rpcs") == [("SynthPawn", [("ServerFire", 25.0)])], "rpcs: SynthPawn with ServerFire (25 bytes)")
check(breakdown.get("property_bytes") == 15.0 and breakdown.get("rpc_bytes") == 25.0,
      f"property_bytes 15 and rpc_bytes 25 ({breakdown.get('property_bytes')}, {breakdown.get('rpc_bytes')})")
filtered = call(p, next(rids), "trace-net", "trace_net_replication_breakdown", {"filter": "nothing"})
check(filtered.get("object_types") == [] and filtered.get("rpc_bytes") == 25.0,
      "a filter that matches no type lists none, and keeps the totals")

section("net: trace_net_waste reports the Iris type stats of the frames, with percentages, and a type's property polls")
waste = call(p, next(rids), "trace-net", "trace_net_waste", {"type": "synthpawns"})
waste_types = waste.get("types") if isinstance(waste, dict) else None
expected_type = {"name": "SynthPawns", "poll_count": 10, "poll_waste_count": 4, "write_count": 6,
                 "write_waste_count": 2, "write_bytes": 100, "write_waste_bytes": 25, "poll_waste_pct": 40.0,
                 "send_waste_pct": 33.3, "bandwidth_waste_pct": 25.0}
check(isinstance(waste_types, list) and len(waste_types) == 1 and waste_types[0] == expected_type
      and waste.get("totals", {}).get("poll_count") == 10,
      f"one type, SynthPawns, with its counts and percentages ({str(waste)[:400]})")
check(waste.get("scope") == "all_connections" and waste.get("connection_count") == 1 and waste.get("packet_count") == 2,
      "scope all_connections, over 1 connection and 2 packets")
check(waste.get("properties") == [{"state": "SynthPawn_State", "property": "Health", "poll_count": 9}],
      f"type synthpawns (any case): Health polled 9 times ({waste.get('properties')})")
unknown = call(p, next(rids), "trace-net", "trace_net_waste", {"type": "NoSuchType"})
check(unknown.get("properties") == [] and "properties_note" in unknown, "an unknown type has no properties, and a note")

# The queue is GPU data (has_gpu_data), but with no GPU time in it: each answer says so, with the same text.
for gpu_trace, run, _, nullrhi, _ in gpu_traces:
    section(f"gpu queues without GPU scopes, from {run}: trace_open warns, trace_gpu_overview answers gpu_data empty, "
            f"trace_gpu_queues and trace_gpu_frame_summary give the warning too; it names -nullrhi only for a -nullrhi "
            f"run")
    opened = need(open_trace(p, next(rids), gpu_trace, include_gpu=True), f"the GPU queue trace of {run} loads")
    warnings = opened.get("warnings")
    warning = warnings[0] if isinstance(warnings, list) and len(warnings) == 1 else ""
    check(opened.get("has_gpu_data") is True and "GPU0-Graphics0" in warning
          and "no GPU work, wait or breadcrumb scope" in warning and ("-nullrhi" in warning) == nullrhi,
          f"trace_open: has_gpu_data true, one warning, naming the queue{' and -nullrhi' if nullrhi else ''} "
          f"(has_gpu_data {opened.get('has_gpu_data')}, warnings {warnings})")
    overview = call(p, next(rids), "trace-gpu", "trace_gpu_overview", {})
    capabilities = overview.get("capabilities") if isinstance(overview, dict) else None
    check(isinstance(capabilities, dict) and overview.get("gpu_data") == "empty"
          and [capabilities.get(key) for key in ("gpu_work", "gpu_wait", "breadcrumbs")] == [False, False, False]
          and bool(warning) and overview.get("warnings") == [warning],
          f"trace_gpu_overview: gpu_data empty, no work, wait or breadcrumbs, the trace_open warning "
          f"({str(overview)[:300]})")
    queues = call(p, next(rids), "trace-gpu", "trace_gpu_queues", {})
    rows = queues.get("queues") if isinstance(queues, dict) else None
    check(isinstance(rows, list) and [(row.get("name"), row.get("work_count"), row.get("wait_ms")) for row in rows]
          == [("GPU0-Graphics0", 0, 0)] and bool(warning) and queues.get("warnings") == [warning],
          f"trace_gpu_queues: GPU0-Graphics0 with no work or wait, and the trace_open warning ({str(queues)[:300]})")
    summary = call(p, next(rids), "trace-gpu", "trace_gpu_frame_summary", {"budget_ms": 16.7})
    check(bool(warning) and isinstance(summary, dict) and summary.get("error") == warning,
          f"trace_gpu_frame_summary: the trace_open warning as its error ({str(summary)[:300]})")

# Frame 0 is left out (it is not one whole frame), so work only there leaves no GPU time; but the queue has GPU scopes,
# so the answers must not say it has none.
section("gpu work only in GPU frame 0, before the first frame boundary and after one that ends the engine's frame 0: "
        "trace_open warns that the trace has no GPU times because of it, not that it has no GPU scopes; "
        "trace_gpu_overview answers gpu_data available, trace_gpu_queues and trace_gpu_frame_summary give the warning "
        "too")
opened = need(open_trace(p, next(rids), gpu_frame_zero_trace, include_gpu=True), "the frame-0 GPU trace loads")
warnings = opened.get("warnings")
warning = warnings[0] if isinstance(warnings, list) and len(warnings) == 1 else ""
check(opened.get("has_gpu_data") is True and "3 work and wait intervals are in GPU frame 0" in warning
      and "or before its second when the trace starts with the engine" in warning
      and "no GPU work, wait or breadcrumb" not in warning,
      f"trace_open: has_gpu_data true, one warning, about the 3 intervals in frame 0 (has_gpu_data "
      f"{opened.get('has_gpu_data')}, warnings {warnings})")
overview = call(p, next(rids), "trace-gpu", "trace_gpu_overview", {})
capabilities = overview.get("capabilities") if isinstance(overview, dict) else None
check(isinstance(capabilities, dict) and overview.get("gpu_data") == "available"
      and [capabilities.get(key) for key in ("gpu_work", "gpu_wait", "breadcrumbs")] == [False, False, False]
      and bool(warning) and overview.get("warnings") == [warning],
      f"trace_gpu_overview: gpu_data available, no work, wait or breadcrumbs kept, the trace_open warning "
      f"({str(overview)[:300]})")
queues = call(p, next(rids), "trace-gpu", "trace_gpu_queues", {})
rows = queues.get("queues") if isinstance(queues, dict) else None
check(isinstance(rows, list) and [(row.get("name"), row.get("work_count"), row.get("wait_ms")) for row in rows]
      == [("GPU0-Graphics0", 0, 0)] and bool(warning) and queues.get("warnings") == [warning],
      f"trace_gpu_queues: GPU0-Graphics0 with no work or wait, and the trace_open warning ({str(queues)[:300]})")
summary = call(p, next(rids), "trace-gpu", "trace_gpu_frame_summary", {"budget_ms": 16.7})
check(bool(warning) and isinstance(summary, dict) and summary.get("error") == warning,
      f"trace_gpu_frame_summary: the trace_open warning as its error ({str(summary)[:300]})")

# The analyzer drops the GPU scopes of a queue it has no QueueSpec for (it gets no timeline for them); they are GPU
# scopes all the same, so the answers must not say the trace has none. No interval is kept, so a second warning says
# the trace has no GPU times, and does not blame frame 0 alone when it holds some. With no QueueSpec at all, the trace
# has no GPU queue: the overview answers gpu_data none, and the warnings come after the no-GPU-data one.
for gpu_trace, case, expected, spec in gpu_queue_spec_traces:
    has_queues = spec != "none"
    gpu_data = "available" if has_queues else "none"
    section(f"gpu scopes {case}: trace_open warns that they were dropped and that no interval was kept, not that the "
            f"trace has no GPU scopes; trace_gpu_overview answers gpu_data {gpu_data}, with the warnings"
            f"{'; trace_gpu_queues gives them too, and trace_gpu_frame_summary as its error' if has_queues else ''}")
    opened = need(open_trace(p, next(rids), gpu_trace, include_gpu=True), f"the GPU trace with work {case} loads")
    warnings = opened.get("warnings")
    dropped, no_kept = warnings if isinstance(warnings, list) and len(warnings) == 2 else ("", "")
    hint = " (its QueueSpec must be past the first 4 MiB the analysis engine reads)" if spec == "late" else ""
    check(opened.get("has_gpu_data") is has_queues
          and f"2 work, wait and breadcrumb begin and end events were dropped: {expected}" in dropped,
          f"trace_open: has_gpu_data {str(has_queues).lower()}, two warnings, the first that the 2 events were dropped: "
          f"{expected}{hint} (has_gpu_data {opened.get('has_gpu_data')}, warnings {warnings})")
    frame_zero = "1 work and wait intervals are in GPU frame 0" if spec == "frame_zero" else ""
    check(no_kept.startswith("GPU: the trace has no GPU times: no GPU work or wait interval was kept")
          and "GPU events were dropped while loading, as the GPU warnings before this one say" in no_kept
          and "all its" not in no_kept and (frame_zero in no_kept if frame_zero else "frame 0" not in no_kept),
          f"trace_open: the second warning, that no interval was kept and events were dropped"
          f"{', with the 1 interval in frame 0' if frame_zero else ''}, not that all are in frame 0 ({no_kept})")
    overview = call(p, next(rids), "trace-gpu", "trace_gpu_overview", {})
    got = overview.get("warnings") if isinstance(overview, dict) else None
    leading = [] if has_queues else ["This trace contains no GPU data."]
    check(isinstance(got, list) and overview.get("gpu_data") == gpu_data and bool(no_kept)
          and (has_queues or set(overview) == {"gpu_data", "warnings"})
          and len(got) == len(leading) + 2 and all(str(text).startswith(start) for text, start in zip(got, leading))
          and got[len(leading):] == warnings,
          f"trace_gpu_overview: gpu_data {gpu_data}, "
          f"{'the trace_open warnings' if has_queues else 'only the no-GPU-data warning, then the trace_open ones'} "
          f"({str(overview)[:400]})")
    if has_queues:
        queues = call(p, next(rids), "trace-gpu", "trace_gpu_queues", {})
        check(isinstance(queues, dict) and bool(no_kept) and queues.get("warnings") == warnings,
              f"trace_gpu_queues: the trace_open warnings ({str(queues)[:400]})")
        summary = call(p, next(rids), "trace-gpu", "trace_gpu_frame_summary", {"budget_ms": 16.7})
        check(isinstance(summary, dict) and bool(no_kept) and summary.get("error") == " ".join(warnings),
              f"trace_gpu_frame_summary: the trace_open warnings, joined, as its error ({str(summary)[:400]})")

# A frame starts at its first GpuWork on GPU0-Graphics0. Its GPU time is the union of its work, where the other queues
# count only from its first Graphics work: Compute work A ends before it and is left out, B counts from it, inside the
# Graphics work. In frame 1, B runs 2 ms past the Graphics work, so the GPU time is 12 ms, and the Compute queue is the
# busiest. A frame with no item on GPU0-Graphics0 (frames 3 and 6) starts at the last work end of the frame before
# it, t - 0.010, and counts all its work. A span ends at the next frame's start, so frames 2 and 5 end at the start of
# frames 3 and 6, and a region runs from its first frame's start to its last frame's span end. Frame 8 lost a scope and
# frame 10 is the last frame: both are left out, so frame 9 is a region of its own. The frame before a left-out frame
# (7 and 9) ends its span at its own last work end, t + 0.010. Per kept frame: (start_s, gpu_time_ms, busy_ms of the
# Graphics queue, busy_ms of the Compute queue, span_ms, idle_ms).
GRAPHICS, COMPUTE = GPU0_GRAPHICS[2], GPU0_COMPUTE[2]
mixed_frames = {1: (gpu_frame_time(1), 12.0, 10.0, 15.0, 20.0, 5.0),
                4: (gpu_frame_time(4), 10.0, 10.0, 4.0, 20.0, 7.0)}
mixed_frames.update({frame: (gpu_frame_time(frame), 10.0, 10.0, 4.0, 10.0, 0.0) for frame in (2, 5, 7, 9)})
mixed_frames[3] = (0.150, 0.0, 0.0, 0.0, 30.0, 27.0)
mixed_frames[6] = (0.210, 4.0, 0.0, 4.0, 30.0, 23.0)
mixed_frames = dict(sorted(mixed_frames.items()))
section('gpu frames from GPU0-Graphics0 work ("mixed"): a frame starts at its first GpuWork on GPU0-Graphics0, and '
        'its GPU time counts the other queues only from its first Graphics work; a frame with no item on '
        'GPU0-Graphics0 is kept, starts at the last work end of the frame before it and counts all its work, with no '
        'warning; a span ends at the next frame\'s start, and a region runs from its first frame\'s start to its last '
        'frame\'s span end; the frame that lost a scope and the last frame are left out with their intervals, and the '
        'frame before each ends its span at its own last work end')
opened = need(open_trace(p, next(rids), gpu_frames_traces["mixed"], include_gpu=True),
              'the "mixed" GPU frames trace loads with include_gpu')
warnings = opened.get("warnings")
warnings = [str(warning) for warning in warnings] if isinstance(warnings, list) else []
info(f"trace_open warnings: {warnings}")
check(len(warnings) >= 2 and "2 regions" in warnings[0]
      and any("2 work intervals were dropped: the next work interval" in warning for warning in warnings)
      and not any("no Graphics" in warning for warning in warnings),
      f"trace_open: the first warning has \"2 regions\", one says the 2 work intervals were dropped as the next one "
      f"began, none has \"no Graphics\" ({len(warnings)} warnings)")
overview = call(p, next(rids), "trace-gpu", "trace_gpu_overview", {})
regions = gpu_regions(overview)
check(regions_are(regions, [(1, 7, 0.120, 0.250), (9, 1, 0.280, 0.290)]),
      f"trace_gpu_overview: regions of frames 1 to 7, from 0.120 to 0.250 s, and of frame 9, from 0.280 to 0.290 s: "
      f"each from its first frame's start to the last work end of its last frame ({regions})")
summary = call(p, next(rids), "trace-gpu", "trace_gpu_frame_summary", {"budget_ms": 16.7, "top_n": 100})
worst = worst_by_frame(summary)
check(summary.get("gpu_frame_count") == 8 and near(summary.get("first_frame_s"), 0.120)
      and near(summary.get("last_frame_s"), 0.280) and set(worst) == set(mixed_frames),
      f"trace_gpu_frame_summary: 8 frames, first_frame_s 0.120, last_frame_s 0.280, worst frames 1 to 7 and 9 "
      f"(gpu_frame_count {summary.get('gpu_frame_count')}, {summary.get('first_frame_s')}, "
      f"{summary.get('last_frame_s')}, frames {sorted(worst, key=str)})")
for frame, (start, gpu_ms, graphics_ms, compute_ms, _, _) in mixed_frames.items():
    entry = worst.get(frame, {})
    busy = entry.get("busy_ms") if isinstance(entry.get("busy_ms"), dict) else {}
    waited = entry.get("wait_ms") if isinstance(entry.get("wait_ms"), dict) else {}
    check(near(entry.get("start_s"), start) and near(entry.get("gpu_time_ms"), gpu_ms)
          and near(busy.get(GRAPHICS), graphics_ms) and near(busy.get(COMPUTE), compute_ms)
          and near(entry.get("max_queue_busy_ms"), max(graphics_ms, compute_ms))
          and near(waited.get(GRAPHICS), 0.0) and near(waited.get(COMPUTE), 0.5),
          f"frame {frame}: start_s {start:.3f}, gpu_time_ms {gpu_ms:.2f}, busy_ms {graphics_ms:.2f} Graphics and "
          f"{compute_ms:.2f} Compute, max_queue_busy_ms {max(graphics_ms, compute_ms):.2f}, wait_ms 0.50 Compute only "
          f"({entry})")
spans = {frame: worst.get(frame, {}).get("span_ms") for frame in mixed_frames}
check(all(near(spans[frame], values[4]) for frame, values in mixed_frames.items()),
      f"span_ms: {[values[4] for values in mixed_frames.values()]} for frames "
      f"{list(mixed_frames)}: to the next frame's start; frames 7 and 9, before a left-out frame, to their own last "
      f"work end ({spans})")
idle = summary.get("idle_ms") if isinstance(summary.get("idle_ms"), dict) else {}
check(near(idle.get("min"), 0.0) and near(idle.get("avg"), 7.75) and near(idle.get("p50"), 2.5),
      f"idle_ms: min 0.00, avg 7.75, p50 2.50 ({idle})")
# A window around a frame's start holds that frame only: its idle_ms is the frame's own.
frame_idle = {}
for frame, (start, _, _, _, _, _) in mixed_frames.items():
    one = call(p, next(rids), "trace-gpu", "trace_gpu_frame_summary",
               {"start_time": start - 0.001, "end_time": start + 0.001, "budget_ms": 16.7})
    frame_idle[frame] = ((one.get("idle_ms") or {}).get("min")
                         if isinstance(one, dict) and one.get("gpu_frame_count") == 1 else None)
check(all(near(frame_idle[frame], values[5]) for frame, values in mixed_frames.items()),
      f"each frame alone in a window: idle_ms {[values[5] for values in mixed_frames.values()]} for frames "
      f"{list(mixed_frames)}, so 27.00 the largest ({frame_idle})")
queues = queue_rows(call(p, next(rids), "trace-gpu", "trace_gpu_queues", {}))
graphics_row, compute_row = queues.get(GRAPHICS, {}), queues.get(COMPUTE, {})
check(graphics_row.get("work_count") == 6 and compute_row.get("work_count") == 14
      and near(compute_row.get("wait_ms"), 4.0) and near(graphics_row.get("wait_ms"), 0.0),
      f"trace_gpu_queues: {GRAPHICS} work_count 6, {COMPUTE} work_count 14 and wait_ms 4.00: the intervals of "
      f"frames 8 and 10 are gone, those of frames 3 and 6 stay ({graphics_row}, {compute_row})")
if regions and len(regions) == 2 and all(isinstance(value, (int, float)) for value in regions[1][2:]):
    window = {"start_time": regions[1][2], "end_time": regions[1][3], "budget_ms": 16.7, "top_n": 100}
    held = call(p, next(rids), "trace-gpu", "trace_gpu_frame_summary", window)
    check(isinstance(held, dict) and held.get("gpu_frame_count") == 1 and list(worst_by_frame(held)) == [9],
          f"trace_gpu_frame_summary with the second region as the window: 1 frame, frame 9 ({str(held)[:300]})")
else:
    check(False, f"trace_gpu_frame_summary with the second region as the window: no second region ({regions})")

section('gpu work, none on Graphics ("compute_only"): the first frame starts at its earliest item, each later frame at '
        'the last work end of the frame before it, and every frame counts all its work, with no warning')
opened = need(open_trace(p, next(rids), gpu_frames_traces["compute_only"], include_gpu=True),
              'the "compute_only" GPU frames trace loads with include_gpu')
warnings = opened.get("warnings")
warnings = [str(warning) for warning in warnings] if isinstance(warnings, list) else []
check(not any("no Graphics" in warning or "no GPU times" in warning for warning in warnings),
      f"trace_open: no warning has \"no Graphics\" or \"no GPU times\" ({warnings})")
summary = call(p, next(rids), "trace-gpu", "trace_gpu_frame_summary", {"budget_ms": 16.7, "top_n": 100})
worst = worst_by_frame(summary)
# Per frame: (start_s, span_ms). Frame 1 starts at its wait, t - 0.005, and its span ends at the last work end of
# frame 1, t + 0.001, where frame 2 starts. Each later frame starts at t - 0.019, the last work end of the frame before.
# Frame 5, the last, is left out: frame 4 ends at its own last work end.
compute_frames = {frame: (round(gpu_frame_time(frame) - (0.005 if frame == 1 else 0.019), 6),
                          6.0 if frame == 1 else 20.0) for frame in (1, 2, 3, 4)}
bad = [frame for frame, entry in worst.items()
       if frame in compute_frames
       and not (near(entry.get("start_s"), compute_frames[frame][0]) and near(entry.get("gpu_time_ms"), 4.0)
                and near((entry.get("busy_ms") or {}).get(GRAPHICS), 0.0)
                and near((entry.get("busy_ms") or {}).get(COMPUTE), 4.0)
                and near(entry.get("span_ms"), compute_frames[frame][1]))]
idle = summary.get("idle_ms") if isinstance(summary.get("idle_ms"), dict) else {}
check(summary.get("gpu_frame_count") == 4 and set(worst) == set(compute_frames) and not bad
      and near(idle.get("min"), 2.0) and near(idle.get("avg"), 12.5) and near(idle.get("p50"), 16.0),
      f"trace_gpu_frame_summary: 4 frames, 1 to 4; start_s t - 0.005 for frame 1, else t - 0.019; gpu_time_ms 4.00, "
      f"busy_ms 0.00 Graphics and 4.00 Compute; span_ms 6.00 for frame 1, else 20.00; idle_ms min 2.00, avg 12.50, "
      f"p50 16.00 (gpu_frame_count {summary.get('gpu_frame_count')}, frames {sorted(worst, key=str)}, not: {bad}, "
      f"idle_ms {idle})")
overview = call(p, next(rids), "trace-gpu", "trace_gpu_overview", {})
capabilities = overview.get("capabilities") if isinstance(overview, dict) else None
regions = gpu_regions(overview)
check(isinstance(capabilities, dict) and capabilities.get("gpu_work") is True
      and regions_are(regions, [(1, 4, 0.115, 0.181)]),
      f"trace_gpu_overview: gpu_work true, one region of frames 1 to 4, from 0.115 to 0.181 s, the last work end of "
      f"frame 4 "
      f"(capabilities {capabilities}, regions {regions})")

section('gpu waits only ("waits_only"): the frames are kept, as they were; a frame starts at its wait on '
        'GPU0-Graphics0; the trace has no GPU frame times')
need(open_trace(p, next(rids), gpu_frames_traces["waits_only"], include_gpu=True),
     'the "waits_only" GPU frames trace loads with include_gpu')
overview = call(p, next(rids), "trace-gpu", "trace_gpu_overview", {})
capabilities = overview.get("capabilities") if isinstance(overview, dict) else None
regions = gpu_regions(overview)
check(isinstance(capabilities, dict) and capabilities.get("gpu_work") is False and capabilities.get("gpu_wait") is True
      and regions_are(regions, [(1, 4, 0.116, 0.1765)]),
      f"trace_gpu_overview: gpu_work false, gpu_wait true, one region of frames 1 to 4, from 0.116 s, the wait of "
      f"frame 1 on GPU0-Graphics0, not its earlier Compute wait, to 0.1765 s, the last wait end of frame 4 "
      f"(capabilities {capabilities}, regions {regions})")
queues = queue_rows(call(p, next(rids), "trace-gpu", "trace_gpu_queues", {}))
check(set(queues) == {GRAPHICS, COMPUTE}
      and all(row.get("work_count") == 0 and near(row.get("wait_ms"), 2.0) for row in queues.values()),
      f"trace_gpu_queues: {GRAPHICS} and {COMPUTE}, each with work_count 0 and wait_ms 2.00 ({queues})")
summary = call(p, next(rids), "trace-gpu", "trace_gpu_frame_summary", {"budget_ms": 16.7})
error = summary.get("error") if isinstance(summary, dict) else None
check(isinstance(error, str) and "no GpuWork events" in error,
      f"trace_gpu_frame_summary: the error says the trace has no GpuWork events ({str(summary)[:200]})")

# Each GPU's other queues count from that GPU's own first Graphics work; a GPU with no Graphics work in the frame is
# not cut. GPU1's Compute work runs 1 ms past its Graphics work, so it adds to the GPU time only when it is cut at GPU1's
# own start: 3 ms of GPU1 work and 10 ms of GPU0 work, and 4 ms of GPU1 Compute work in frame 4. start_s is the first
# GpuWork on GPU0-Graphics0, t, also when GPU1 work comes before it. Frame 6, the last, is left out, so the span of
# frame 5 ends at its own last work end, t + 0.010. Per frame: (start_s, span_ms, gpu_time_ms, busy_ms of
# GPU0-Graphics0, GPU0-Compute0, GPU1-Graphics0, GPU1-Compute0).
two_gpu_queues = [queue[2] for queue in (GPU0_GRAPHICS, GPU0_COMPUTE, GPU1_GRAPHICS, GPU1_COMPUTE)]
two_gpu_frames = {frame: (gpu_frame_time(frame), 10.0 if frame == 5 else 20.0, 14.0 if frame == 4 else 13.0,
                          (10.0, 4.0, 0.0 if frame == 4 else 2.0, 4.0))
                  for frame in (1, 2, 3, 4, 5)}
section('gpu frames on two GPUs ("two_gpus"): start_s is the first GpuWork on GPU0-Graphics0; the GPU time counts '
        'the other queues of each GPU only from that GPU\'s first Graphics work, and all of them on a GPU with no '
        'Graphics work in the frame')
need(open_trace(p, next(rids), gpu_frames_traces["two_gpus"], include_gpu=True),
     'the "two_gpus" GPU frames trace loads with include_gpu')
answer = call(p, next(rids), "trace-gpu", "trace_gpu_queues", {})
queues = queue_rows(answer)
rows = answer.get("queues") if isinstance(answer, dict) else None
check(isinstance(rows, list) and len(rows) == len(two_gpu_queues) and set(queues) == set(two_gpu_queues),
      f"trace_gpu_queues: {len(two_gpu_queues)} rows, the queues {', '.join(two_gpu_queues)}, from the GPU and type in "
      f"the queue id ({len(rows) if isinstance(rows, list) else rows} rows, {sorted(queues, key=str)})")
summary = call(p, next(rids), "trace-gpu", "trace_gpu_frame_summary", {"budget_ms": 16.7, "top_n": 100})
worst = worst_by_frame(summary)
times = {frame: entry.get("gpu_time_ms") for frame, entry in worst.items()}
check(summary.get("gpu_frame_count") == 5 and set(worst) == set(two_gpu_frames)
      and all(near(times.get(frame), values[2]) for frame, values in two_gpu_frames.items()),
      f"trace_gpu_frame_summary: 5 frames, 1 to 5, gpu_time_ms 13.00 (frame 4: 14.00): one cut for both GPUs would "
      f"give 15.00 (frame 4: 10.00), and GPU1's Compute work cut at GPU0's start 12.00 (gpu_frame_count "
      f"{summary.get('gpu_frame_count')}, {times})")
for frame, (start, span, _, busy_values) in two_gpu_frames.items():
    entry = worst.get(frame, {})
    busy = entry.get("busy_ms") if isinstance(entry.get("busy_ms"), dict) else {}
    check(near(entry.get("start_s"), start) and near(entry.get("span_ms"), span)
          and all(near(busy.get(name), value) for name, value in zip(two_gpu_queues, busy_values)),
          f"frame {frame}: start_s {start:.3f}, span_ms {span:.2f}, busy_ms "
          f"{' / '.join(f'{value:.2f}' for value in busy_values)} ({entry})")
regions = gpu_regions(call(p, next(rids), "trace-gpu", "trace_gpu_overview", {}))
check(regions_are(regions, [(1, 5, 0.120, 0.210)]),
      f"trace_gpu_overview: one region of frames 1 to 5, from 0.120 s, the start of frame 1, not from the earlier GPU1 "
      f"work, to 0.210 s, the last work end of frame 5 ({regions})")

# Frame 2 lost a scope and frame 4 is the last frame: both are left out. Frame 1's Compute work runs to 0.165 s, past the
# start of frame 3 at 0.160 s, so the span and the region of frame 1 end at that start, not at its own last work end. Its
# GPU time, 45 ms, is then above its span, 40 ms. Per kept frame: (start_s, gpu_time_ms, span_ms).
past_frames = {1: (0.120, 45.0, 40.0), 3: (0.160, 10.0, 10.0)}
section('gpu work past a left-out frame ("past_removed"): the frame before a left-out frame ends its span at its own '
        'last work end, but not after the start of the next frame kept, so the regions do not overlap')
need(open_trace(p, next(rids), gpu_frames_traces["past_removed"], include_gpu=True),
     'the "past_removed" GPU frames trace loads with include_gpu')
regions = gpu_regions(call(p, next(rids), "trace-gpu", "trace_gpu_overview", {}))
check(regions_are(regions, [(1, 1, 0.120, 0.160), (3, 1, 0.160, 0.170)]),
      f"trace_gpu_overview: regions of frame 1, from 0.120 to 0.160 s, the start of frame 3, not to 0.165 s, its own "
      f"last work end, and of frame 3, from 0.160 to 0.170 s ({regions})")
summary = call(p, next(rids), "trace-gpu", "trace_gpu_frame_summary", {"budget_ms": 16.7, "top_n": 100})
worst = worst_by_frame(summary)
bad = [frame for frame, (start, gpu_ms, span) in past_frames.items()
       if not (near(worst.get(frame, {}).get("start_s"), start) and near(worst.get(frame, {}).get("gpu_time_ms"), gpu_ms)
               and near(worst.get(frame, {}).get("span_ms"), span))]
check(summary.get("gpu_frame_count") == 2 and set(worst) == set(past_frames) and not bad,
      f"trace_gpu_frame_summary: frames 1 and 3; frame 1 start_s 0.120, gpu_time_ms 45.00, span_ms 40.00; frame 3 "
      f"start_s 0.160, gpu_time_ms 10.00, span_ms 10.00 (gpu_frame_count {summary.get('gpu_frame_count')}, frames "
      f"{sorted(worst, key=str)}, not: {bad})")
if regions and len(regions) == 2 and all(isinstance(value, (int, float)) for value in regions[0][2:]):
    held = call(p, next(rids), "trace-gpu", "trace_gpu_frame_summary",
                {"start_time": regions[0][2], "end_time": regions[0][3], "budget_ms": 16.7, "top_n": 100})
    check(isinstance(held, dict) and held.get("gpu_frame_count") == 1 and list(worst_by_frame(held)) == [1],
          f"trace_gpu_frame_summary with the first region as the window: 1 frame, frame 1 ({str(held)[:300]})")
else:
    check(False, f"trace_gpu_frame_summary with the first region as the window: no 2 regions ({regions})")

section("stats ops: Increment, Decrement and Add change a Stats counter's value and Set replaces it, as Insights "
        "applies them: in time order, whatever order their batches come in, and an integer value as an int64")
need(open_trace(p, next(rids), ops_trace), "the synthetic ops trace loads")
check_values(counter_values(p, next(rids), "SynthOpsInt"), "SynthOpsInt", [10, 11, 16, 15, -5])
check_values(counter_values(p, next(rids), "SynthOpsFloat"), "SynthOpsFloat", [1.5, 3.75, 0.5])
check_samples(counter_values(p, next(rids), "SynthOpsOrder"), "SynthOpsOrder", [1.0, 1.1, 1.2], [10, 15, 16])
big = counter_values(p, next(rids), "SynthOpsBig")
big_values = big.get("values") if isinstance(big, dict) else None
check(isinstance(big_values, list) and len(big_values) == 2 and big_values[-1] == 1,
      f"SynthOpsBig: an integer stat keeps its value past 2^53: 2^53 + 1, then -2^53, gives 1 ({str(big)[:200]})")

section("stats reset every frame: a counter the runtime clears every frame starts each game frame at 0, not each rendering frame")
check_samples(counter_values(p, next(rids), "SynthOpsPerFrame"), "SynthOpsPerFrame", [2.1, 2.2, 2.6, 3.0, 3.1, 4.0],
              [1, 5, 6, 0, 1, 0])
check_samples(counter_values(p, next(rids), "SynthOpsLate"), "SynthOpsLate", [2.1, 2.3, 3.0, 3.1, 4.0], [1, 2, 0, 3, 0])
check_samples(counter_values(p, next(rids), "SynthOpsLateSpec"), "SynthOpsLateSpec", [2.1, 3.0, 3.1, 4.0], [1, 0, 1, 0])

section("calltree roots: the first timer (id 0) is no root, and a root scope is no callee of it")


def calltree(name):
    """trace_timing_calltree of a timer, both directions: (caller names, callee names), each sorted."""
    tree = call(p, next(rids), "trace-cpu", "trace_timing_calltree", {"timer_name": name, "direction": "both"})
    tree = tree if isinstance(tree, dict) else {}
    return (sorted(c.get("name") for c in tree.get("callers", [])),
            sorted(c.get("name") for c in tree.get("callees", [])), str(tree)[:300])


callers, callees, answer = calltree("SynthAlpha")
check(callers == ["<root>"] and callees == ["SynthBeta"],
      f"SynthAlpha, timer 0: called from the root, calls SynthBeta only, not itself or SynthGamma ({answer})")
callers, callees, answer = calltree("SynthBeta")
check(callers == ["SynthAlpha"] and callees == [], f"SynthBeta: called from SynthAlpha, not from the root ({answer})")
callers, callees, answer = calltree("SynthGamma")
check(callers == ["<root>"] and callees == [], f"SynthGamma: called from the root ({answer})")

section("coroutine timers: a timer open when a coroutine suspends is begun again under its name when the coroutine "
        "resumes on another thread, also a timer with metadata and a resume analyzed before its suspension")
need(open_trace(p, next(rids), coroutine_trace), "the synthetic coroutine trace loads")
tree = call(p, next(rids), "trace-cpu", "trace_timing_calltree", {"timer_name": "Coroutine", "direction": "both"})
rows = tree.get("callees") if isinstance(tree, dict) else None
expected_ms = {"SynthCoroMeta": 500, "SynthCoroWork": 400}
check(isinstance(rows, list) and sorted(row.get("name") for row in rows) == sorted(expected_ms)
      and all(row.get("count") == 4 and near(row.get("total_inclusive_ms"), expected_ms[row.get("name")])
              for row in rows),
      "Coroutine calls SynthCoroWork 4 times for 400 ms and SynthCoroMeta 4 times for 500 ms, and no <unknown> "
      f"({str(tree)[:400]})")


section("csv frames, CLI: -logger=CsvFrames writes one record per frame, also from -timeA, and ignores -timers")
for extra, expected, what in (
        ([], [(1.0, 7), (2.0, 8), (3.0, 9), (4.0, 7), (5.0, 8)], "the same five records, in time order"),
        (["-timeA=2.1"], [(3.0, 9), (4.0, 7), (5.0, 8)], "-timeA=2.1: the same three records as trace_csv_frames"),
        (["-timers=NoSuchTimer"], [(1.0, 7), (2.0, 8), (3.0, 9), (4.0, 7), (5.0, 8)],
         "-timers, which this mode ignores, as its warning says: the five records")):
    result = run_exe([EXE, csv_frames_trace, "-logger=CsvFrames", *extra], timeout=120)
    records = [(o.get("time_s"), o.get("csv_frame")) for o in json_lines(result.stdout)[0]
               if o.get("type") == "csv_frame_number"]
    check(result.returncode == 0 and records == expected,
          f"-logger=CsvFrames, {what} (exit {result.returncode}, {records})")


def verse(tool, arguments):
    return call(p, next(rids), "trace-verse", tool, arguments)


def shown(tree):
    """The function a trace_verse_calltree answer shows: (name, file, definition line)."""
    return (tree.get("function"), tree.get("file"), tree.get("definition_line")) if isinstance(tree, dict) else tree


def entries(rows):
    """Call-tree entries (callers, callees, candidates) as (name, file, definition line, inclusive ms)."""
    if not isinstance(rows, list):
        return rows
    return [(r.get("name"), r.get("file"), r.get("definition_line"), r.get("inclusive_ms")) for r in rows]


def check_order(keys, groups, what):
    """keys come in the order of groups, a list of sets of rows with the same value, in any order within a set."""
    got, start = [], 0
    for group in groups:
        got.append(set(keys[start:start + len(group)]))
        start += len(group)
    check(len(keys) == start and got == groups, f"{what} ({keys})")


def summary_rows(arguments):
    """trace_verse_summary: (the answer, its rows' keys in order, {(name, file, definition line): (count, inclusive,
    exclusive, max and average inclusive ms, bytecode samples, native samples)})."""
    answer = verse("trace_verse_summary", arguments)
    functions = answer.get("functions") if isinstance(answer, dict) else None
    if not isinstance(functions, list):
        return answer, [], {}
    keys = [(f.get("name"), f.get("file"), f.get("definition_line")) for f in functions]
    return answer, keys, {key: (f.get("count"), f.get("total_inclusive_ms"), f.get("total_exclusive_ms"),
                                f.get("max_inclusive_ms"), f.get("avg_inclusive_ms"), f.get("bytecode_samples"),
                                f.get("native_samples")) for key, f in zip(keys, functions)}


def line_rows(arguments):
    """trace_verse_lines: (the answer, its lines' keys in order, {(function, file, definition line, line): (samples,
    time ms)})."""
    answer = verse("trace_verse_lines", arguments)
    lines = answer.get("lines") if isinstance(answer, dict) else None
    if not isinstance(lines, list):
        return answer, [], {}
    keys = [(r.get("function"), r.get("file"), r.get("definition_line"), r.get("line")) for r in lines]
    return answer, keys, {key: (r.get("samples"), r.get("time_ms")) for key, r in zip(keys, lines)}


section("verse: trace_open without include_verse points out the Verse samples, which the trace-verse tools need "
        "include_verse for; a trace without Verse samples, opened with include_verse, has no Verse data")
opened = need(open_trace(p, next(rids), verse_trace), "the synthetic Verse trace loads")
check(opened.get("verse_samples_present") == len(VERSE_SAMPLES)
      and "include_verse=true" in str(opened.get("verse_hint")),
      f"trace_open: verse_samples_present {len(VERSE_SAMPLES)} and a verse_hint "
      f"({opened.get('verse_samples_present')}, {opened.get('verse_hint')})")
answer = verse("trace_verse_summary", {})
check("opened without Verse analysis" in str(answer.get("error")), f"trace_verse_summary: the error to open the trace "
      f"with include_verse ({str(answer)[:200]})")
opened = need(open_trace(p, next(rids), net_trace, include_verse=True), "the net trace loads with include_verse")
check(opened.get("include_verse") is True and opened.get("has_verse_data") is False
      and opened.get("verse_sample_count") == 0,
      f"trace_open: include_verse true, has_verse_data false, verse_sample_count 0 ({opened.get('has_verse_data')}, "
      f"{opened.get('verse_sample_count')})")
answer = verse("trace_verse_summary", {})
check("contains no Verse samples" in str(answer.get("error")),
      f"trace_verse_summary: the no-Verse-samples error ({str(answer)[:200]})")

section("verse summary: a row per name, file and definition line, so OnBegin has three; a native has no file and line "
        "0; a function declared after its samples has its name; times from the samples' spans; sort_by, top_n, filter "
        "and a time window")
opened = need(open_trace(p, next(rids), verse_trace, include_verse=True), "the synthetic Verse trace loads with include_verse")
check(opened.get("has_verse_data") is True and opened.get("verse_sample_count") == len(VERSE_SAMPLES),
      f"trace_open: has_verse_data true, verse_sample_count {len(VERSE_SAMPLES)} ({opened.get('has_verse_data')}, "
      f"{opened.get('verse_sample_count')})")
# The tools round times to 0.001 ms and seconds, and the synthetic times are whole steps of that: they compare exactly.
# (count, inclusive, exclusive, max inclusive and average inclusive ms, bytecode samples, native samples). NativeCall has
# three calls of 3, 2 and 1 ms. Each sort order's groups differ from the default order's: NativeCall ties Work and
# Helper on total (6 ms) but comes below LateDeclared on max (3 against 4 ms).
EXPECTED_SUMMARY = {ON_BEGIN_12: (1, 10, 4, 10, 10, 1, 0), ON_BEGIN_5: (1, 8, 6, 8, 8, 1, 0),
                    ON_BEGIN_10: (1, 7, 1, 7, 7, 1, 0), WORK: (1, 6, 3, 6, 6, 2, 0), NATIVE: (3, 6, 6, 3, 2, 0, 3),
                    HELPER: (1, 6, 6, 6, 6, 1, 0), LATE: (1, 4, 3, 4, 4, 1, 0), WORK_LOOP: (1, 1, 1, 1, 1, 1, 0)}
summary, keys, rows = summary_rows({"top_n": 100})
counts = [summary.get(k) for k in ("sample_count", "bytecode_samples", "native_samples", "function_count", "returned")]
check(counts == [len(VERSE_SAMPLES), VERSE_BYTECODE_SAMPLES, len(VERSE_SAMPLES) - VERSE_BYTECODE_SAMPLES,
                 len(VERSE_IDS), len(VERSE_IDS)],
      f"the samples, bytecode and native, and one row per function, the SynthMany ones without samples left out "
      f"({str(summary)[:300]})")
check(rows == EXPECTED_SUMMARY, f"every row's count, times and sample counts ({rows})")
check_order(keys, [{ON_BEGIN_12}, {ON_BEGIN_5}, {ON_BEGIN_10}, {WORK, NATIVE, HELPER}, {LATE}, {WORK_LOOP}],
            "by inclusive time, most first")
for sort_by, groups in (("count", [{NATIVE}, set(EXPECTED_SUMMARY) - {NATIVE}]),
                        ("max_inclusive", [{ON_BEGIN_12}, {ON_BEGIN_5}, {ON_BEGIN_10}, {WORK, HELPER}, {LATE}, {NATIVE},
                                           {WORK_LOOP}]),
                        ("total_exclusive", [{ON_BEGIN_5, NATIVE, HELPER}, {ON_BEGIN_12}, {WORK, LATE},
                                             {ON_BEGIN_10, WORK_LOOP}])):
    _, keys, _ = summary_rows({"top_n": 100, "sort_by": sort_by})
    check_order(keys, groups, f"sort_by {sort_by}")
_, keys, _ = summary_rows({"top_n": 3})
check(keys == [ON_BEGIN_12, ON_BEGIN_5, ON_BEGIN_10], f"top_n 3: the three OnBegin rows ({keys})")
_, keys, _ = summary_rows({"top_n": 6})
check(len(keys) == 6 and set(keys) == {ON_BEGIN_12, ON_BEGIN_5, ON_BEGIN_10, WORK, NATIVE, HELPER},
      f"top_n 6: the OnBegin rows, Work, NativeCall and Helper ({keys})")
_, keys, _ = summary_rows({"top_n": 100, "filter": "onbegin"})
check(keys == [ON_BEGIN_12, ON_BEGIN_5, ON_BEGIN_10], f"filter onbegin: the three OnBegin rows ({keys})")
# 1.002-1.005 cuts OnBegin@10 (1.000-1.007), Work (1.001-1.007) and NativeCall's first call (1.003-1.006). The answer's
# counts are of the samples taken in the window, only Work's at 1.003; the rows' are of the samples whose spans reach
# into it, so NativeCall's row has the native sample taken at 1.006.
summary, _, rows = summary_rows({"top_n": 100, "start_time": 1.002, "end_time": 1.005})
in_window = {key: (inclusive, exclusive, bytecode, native)
             for key, (_, inclusive, exclusive, _, _, bytecode, native) in rows.items()}
check(in_window == {ON_BEGIN_10: (3, 0, 0, 0), WORK: (3, 1, 1, 0), NATIVE: (2, 2, 0, 1)}
      and [summary.get(k) for k in ("sample_count", "bytecode_samples", "native_samples")] == [1, 1, 0],
      f"1.002-1.005 s: the times inside the window, the rows' samples whose spans reach into it, one sample taken in "
      f"it ({str(summary)[:200]}, {rows})")

section("verse call tree: file (an exact file, in any case, before files that contain it) and definition_line narrow "
        "the functions that share a name; the one with the most time is shown, the lowest line on a tie; candidates, "
        "callers and callees carry file and definition_line; top_n; the errors")
tree = verse("trace_verse_calltree", {"function_name": "OnBegin"})
check(shown(tree) == ON_BEGIN_12 and tree.get("candidate_count") == 3
      and entries(tree.get("candidates")) == [ON_BEGIN_12 + (10,), ON_BEGIN_5 + (8,), ON_BEGIN_10 + (7,)],
      f"OnBegin: 3 candidates by time (@12, @5, @10), @12 shown ({str(tree)[:400]})")
check(tree.get("inclusive_ms") == 10 and tree.get("exclusive_ms") == 4 and tree.get("count") == 1
      and tree.get("bytecode_samples") == 1 and tree.get("native_samples") == 0 and tree.get("callers") == []
      and entries(tree.get("callees")) == [HELPER + (6,)],
      f"OnBegin@12: 10 ms, 4 ms of its own, no caller, calls Helper (other.verse:3) ({str(tree)[:400]})")
tree = verse("trace_verse_calltree", {"function_name": "OnBegin", "definition_line": 10})
check(shown(tree) == ON_BEGIN_10 and tree.get("candidate_count") == 1 and tree.get("exclusive_ms") == 1
      and entries(tree.get("callees")) == [WORK + (6,)],
      f"definition_line 10: OnBegin@10 alone, 1 ms of its own, calls Work (synth.verse:20) ({str(tree)[:400]})")
tree = verse("trace_verse_calltree", {"function_name": "OnBegin", "file": "synth.verse"})
check(tree.get("candidate_count") == 2 and entries(tree.get("candidates")) == [ON_BEGIN_12 + (10,), ON_BEGIN_10 + (7,)],
      f"file synth.verse: the exact file, not Sub/synth.verse, which contains it ({str(tree)[:400]})")
tree = verse("trace_verse_calltree", {"function_name": "OnBegin", "file": "SYNTH.VERSE"})
check(tree.get("candidate_count") == 2 and entries(tree.get("candidates")) == [ON_BEGIN_12 + (10,), ON_BEGIN_10 + (7,)],
      f"file SYNTH.VERSE: the exact file in any case, not Sub/synth.verse ({str(tree)[:400]})")
tree = verse("trace_verse_calltree", {"function_name": "OnBegin", "file": "Sub/"})
check(tree.get("candidate_count") == 1 and entries(tree.get("candidates")) == [ON_BEGIN_5 + (8,)],
      f"file Sub/: no exact file, so the files that contain it ({str(tree)[:400]})")
tree = verse("trace_verse_calltree", {"function_name": "OnBegin", "top_n": 1})
check(tree.get("candidate_count") == 3 and entries(tree.get("candidates")) == [ON_BEGIN_12 + (10,)],
      f"top_n 1: one candidate, candidate_count still 3 ({str(tree)[:300]})")
# @10 and @12 have no time in the window, and @12's timer comes first: only the lowest-line rule puts @10 before it.
tree = verse("trace_verse_calltree", {"function_name": "OnBegin", "start_time": 1.15, "end_time": 1.31})
check(shown(tree) == ON_BEGIN_5
      and entries(tree.get("candidates")) == [ON_BEGIN_5 + (8,), ON_BEGIN_10 + (0,), ON_BEGIN_12 + (0,)],
      f"window 1.15-1.31 s: @5 shown, then the two without time, the lower line first ({str(tree)[:400]})")
tree = verse("trace_verse_calltree", {"function_name": "Work"})
check(shown(tree) == WORK and tree.get("candidate_count") == 1 and tree.get("exclusive_ms") == 3
      and tree.get("bytecode_samples") == 2 and entries(tree.get("callers")) == [ON_BEGIN_10 + (6,)]
      and entries(tree.get("callees")) == [NATIVE + (3,)],
      f"Work: the exact name, not WorkLoop; called from OnBegin@10, calls NativeCall ({str(tree)[:400]})")
tree = verse("trace_verse_calltree", {"function_name": "ORK"})
check(tree.get("candidate_count") == 2 and entries(tree.get("candidates")) == [WORK + (6,), WORK_LOOP + (1,)],
      f"ORK: no exact name, so Work and WorkLoop, which contain it in any case ({str(tree)[:300]})")
tree = verse("trace_verse_calltree", {"function_name": "NativeCall"})
check(shown(tree) == NATIVE and tree.get("count") == 3 and tree.get("exclusive_ms") == 6
      and tree.get("native_samples") == 3 and tree.get("callees") == []
      and entries(tree.get("callers")) == [WORK + (3,), ON_BEGIN_5 + (2,), LATE + (1,)],
      f"NativeCall: a native, no file and line 0, 3 calls, from Work, OnBegin@5 and LateDeclared ({str(tree)[:400]})")
tree = verse("trace_verse_calltree", {"function_name": "NativeCall", "top_n": 1})
check(tree.get("candidate_count") == 1 and entries(tree.get("callers")) == [WORK + (3,)],
      f"NativeCall, top_n 1: only the caller with the most time, Work ({str(tree)[:300]})")
tree = verse("trace_verse_calltree", {"function_name": "SynthMany", "file": "many.verse"})
check(tree.get("candidate_count") == MAX_CALL_TREE_CANDIDATES
      and shown(tree) == (f"SynthMany{MAX_CALL_TREE_CANDIDATES - 1:03}", "many.verse", 2),
      f"SynthMany in many.verse: {MAX_CALL_TREE_CANDIDATES} functions without samples, as many as a call tree compares; "
      f"the lowest line shown, the last declared ({str(tree)[:300]})")
for arguments, start in (({"function_name": "Nope"}, "No Verse function matches 'Nope'."),
                         ({"function_name": "OnBegin", "file": "nope.verse"},
                          "3 Verse functions match 'OnBegin', none with file 'nope.verse'."),
                         ({"function_name": "OnBegin", "definition_line": 99},
                          "3 Verse functions match 'OnBegin', none with definition line 99."),
                         ({"function_name": "OnBegin", "file": "synth.verse", "definition_line": 5},
                          "3 Verse functions match 'OnBegin', none with file 'synth.verse' and definition line 5."),
                         ({"function_name": "SynthMany"},
                          f"{MAX_CALL_TREE_CANDIDATES + 1} Verse functions match 'SynthMany', more than the "
                          f"{MAX_CALL_TREE_CANDIDATES} a call tree compares.")):
    error = str(verse("trace_verse_calltree", arguments).get("error"))
    check(error.startswith(start) and "trace_verse_summary" in error,
          f"{arguments}: the error {start!r}, pointing to trace_verse_summary ({error[:300]})")
for name in ("", "   "):
    error = verse("trace_verse_calltree", {"function_name": name}).get("error")
    check(isinstance(error, dict) and error.get("code") == -32602
          and error.get("message") == "Invalid params: missing function_name",
          f"function_name {name!r}: a protocol error, -32602 Invalid params: missing function_name ({str(error)[:200]})")

section("verse lines: time per function and line, most first, cut at top_n; a native sample's line, the line of its "
        "call, goes to the function that made the call, and one without a line is left out")
EXPECTED_LINES = {ON_BEGIN_10 + (11,): (1, 1), WORK + (21,): (1, 2), WORK + (22,): (1, 3), WORK + (23,): (1, 1),
                  ON_BEGIN_12 + (13,): (1, 4), HELPER + (4,): (1, 6), ON_BEGIN_5 + (6,): (1, 6),
                  ON_BEGIN_5 + (7,): (1, 2), LATE + (31,): (1, 3), WORK_LOOP + (300,): (1, 1)}
answer, keys, lines = line_rows({"top_n": 100})
check([answer.get(k) for k in ("bytecode_samples", "native_samples", "line_count")]
      == [VERSE_BYTECODE_SAMPLES, VERSE_NATIVE_SAMPLES_WITH_LINE, len(EXPECTED_LINES)],
      f"the bytecode samples, the native samples with a line, one row per line ({str(answer)[:200]})")
check(lines == EXPECTED_LINES, f"every line's samples and time ({lines})")
check_order(keys, [{HELPER + (4,), ON_BEGIN_5 + (6,)}, {ON_BEGIN_12 + (13,)}, {WORK + (22,), LATE + (31,)},
                   {WORK + (21,), ON_BEGIN_5 + (7,)}, {ON_BEGIN_10 + (11,), WORK + (23,), WORK_LOOP + (300,)}],
            "by time, most first")
answer, keys, _ = line_rows({"top_n": 2})
check(set(keys) == {HELPER + (4,), ON_BEGIN_5 + (6,)} and answer.get("returned") == 2
      and answer.get("line_count") == len(EXPECTED_LINES),
      f"top_n 2: the two 6 ms lines, line_count still {len(EXPECTED_LINES)} ({str(answer)[:300]})")
_, _, lines = line_rows({"top_n": 100, "function_name": "Work"})
check(set(lines) == {WORK + (21,), WORK + (22,), WORK + (23,), WORK_LOOP + (300,)},
      f"function_name Work: the lines of the functions whose names contain it ({sorted(lines)})")
_, _, lines = line_rows({"top_n": 100, "start_time": 1.002, "end_time": 1.005})
check(lines == {WORK + (21,): (1, 1), WORK + (22,): (1, 2)},
      f"1.002-1.005 s: the time of each line inside the window ({lines})")

section("verse timeline: sample counts per window, from the first sample or from start_time; a window without samples "
        "is an error")
# (samples, bytecode, native) per 0.1 s window.
BIN_COUNTS = [(4, 3, 1), (2, 2, 0), (2, 1, 1), (3, 2, 1)]
for arguments, starts in (({"bin_seconds": 0.1}, [1.001, 1.101, 1.201, 1.301]),
                          ({"bin_seconds": 0.1, "start_time": 1.0}, [1.0, 1.1, 1.2, 1.3])):
    timeline = verse("trace_verse_timeline", arguments)
    bins = timeline.get("bins")
    got = ([(b.get("start"), b.get("samples"), b.get("bytecode"), b.get("native")) for b in bins]
           if isinstance(bins, list) else bins)
    expected = [(start, *counts) for start, counts in zip(starts, BIN_COUNTS)]
    check(timeline.get("sample_count") == len(VERSE_SAMPLES) and timeline.get("start_time") == starts[0]
          and got == expected, f"{arguments}: 4 windows of 0.1 s from {starts[0]} s ({str(timeline)[:400]})")
# Windows that would number more than 2000 (MaxTimelineBins) are widened to the span over 2000. That makes 2001 windows,
# the last one holding the last sample, though MaxTimelineBins and the bin_seconds description say at most 2000.
first, last = VERSE_SAMPLES[0][1], VERSE_SAMPLES[-1][1]
timeline = verse("trace_verse_timeline", {"bin_seconds": 0.0001})
bins = timeline.get("bins") if isinstance(timeline.get("bins"), list) else []
check(abs(timeline.get("bin_seconds", 0) - (last - first) / 2000) < 1e-9 and timeline.get("end_time") == last
      and len(bins) == 2001 and sum(b.get("samples", 0) for b in bins) == len(VERSE_SAMPLES),
      f"bin_seconds 0.0001: 2001 windows of ({last} - {first}) / 2000 s, to the last sample, with every sample "
      f"({str({k: v for k, v in timeline.items() if k != 'bins'})[:200]}, {len(bins)} windows)")
timeline = verse("trace_verse_timeline", {"start_time": 5.0, "end_time": 6.0})
check(timeline.get("error") == "No Verse samples in the requested window.",
      f"5-6 s: no samples, an error ({str(timeline)[:200]})")

section("verse, older runtime: no file and line 0; samples without RunningSince span 1 ms either side, split at the "
        "midpoint, and time between two samples of the same stack that no sample covers is the function's own")
need(open_trace(p, next(rids), legacy_verse_trace, include_verse=True), "the older Verse trace loads with include_verse")
_, _, rows = summary_rows({"top_n": 100})
check(rows == {("Legacy", "", 0): (1, 5.5, 5.5, 5.5, 5.5, 3, 0)},
      f"Legacy: no file, line 0, one call of 5.5 ms, all its own: 5 ms of samples and the 0.5 ms between ({rows})")
_, _, lines = line_rows({"top_n": 100})
check(lines == {("Legacy", "", 0, 2): (1, 1.5), ("Legacy", "", 0, 3): (1, 1.5), ("Legacy", "", 0, 4): (1, 2)},
      f"lines 2 and 3 split at the midpoint, 1.5 ms each; line 4 the 1 ms either side of it after the gap ({lines})")
p.close()

report()
