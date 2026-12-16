"""GPU data of trace_open with include_gpu: the GPU queues as trace_gpu_queues gives them (work or wait); the GPU
counters in trace_counter_values; the warnings of the trace_open answer (problems in the GPU data found at load; when
the GPU data is in more than one region, which trace_gpu_overview lists in regions, the first warning gives the region
count and says to use time windows inside one region; none for breadcrumb metadata that cannot be decoded);
include_gpu and has_gpu_data true in the trace_open answer. Expected values come from the same run, not from one trace.
Needs UIMCP_TEST_GPU_TRACE, a trace with GPU events (-trace=gpu,frame,cpu) from a real RHI: a -nullrhi run has a GPU
queue but no GPU work, and fails the queues section. Any platform."""
import itertools
import os
import re

from common import (GPU_TRACE, Proxy, check, env_for, fresh_state, have_trace, info, need, report,
                    require_exe, section, skip, tool_json)

require_exe()

# The load warning for gaps in the GPU data is found by its region count ("3 regions") and its hint.
REGION_COUNT = re.compile(r"\b(\d+) regions\b")
REGION_HINT = "inside one region"
# The key phrase of the load warning for breadcrumbs whose metadata cannot be decoded.
UNDECODED_PHRASE = "could not be decoded"

if not have_trace(GPU_TRACE):
    skip("needs UIMCP_TEST_GPU_TRACE (a trace with GPU events)")


def response_is_error(msg):
    """isError of a call_tool response. False when the response or its result is not an object: tool_json then gives
    an {"error": ...} object, so the checks fail and the script goes on."""
    result = msg.get("result") if isinstance(msg, dict) else None
    return isinstance(result, dict) and bool(result.get("isError"))


def gpu_tool(proxy, rid, tool_name):
    """A trace-gpu tool with no argument, through call_tool: (its JSON result or {"error": ...}, isError). A result that
    is not a JSON object (null, a list, a number) is an error too, so the checks fail and the script goes on."""
    msg = proxy.tool(rid, "call_tool", {"toolset_name": "trace-gpu", "tool_name": tool_name, "arguments": {}},
                     timeout=120)
    result = tool_json(msg)
    if not isinstance(result, dict):
        result = {"error": f"not an object: {str(result)[:80]}"}
    return result, response_is_error(msg)


def gpu_queues(proxy, rid):
    """trace_gpu_queues with no argument: as gpu_tool."""
    return gpu_tool(proxy, rid, "trace_gpu_queues")


def open_trace(proxy, rid, path):
    """trace_open path with GPU analysis: its answer, or {} if it is not a status ok."""
    opened = proxy.tool_result(rid, "trace_open", {"file_path": path, "include_gpu": True}, timeout=300)
    ok = check(isinstance(opened, dict) and opened.get("status") == "ok",
               f"trace_open {os.path.basename(path)} ({str(opened)[:100]})")
    return opened if ok else {}


def draws_counter(queue):
    """The NumDraws counter of a queue: NumDraws_GPU0_Graphics_0 for GPU0-Graphics0. The analyzer writes its
    NumPrimitives counter in the same place, with the same samples."""
    return f"NumDraws_GPU{queue['gpu']}_{queue['type']}_{queue['index']}"


def gpu_counters(proxy, rids, queues):
    """{counter name: its sample count} for the NumDraws counters of queues, through trace_counter_values (in
    trace-cpu); for any other answer (an error, no response, another counter), the reply as a string, which no check
    accepts."""
    counts = {}
    for name in (draws_counter(queue) for queue in queues):
        arguments = {"toolset_name": "trace-cpu", "tool_name": "trace_counter_values", "arguments": {"counter_name": name}}
        result = proxy.tool_result(next(rids), "call_tool", arguments, timeout=120)
        # The name is a substring to search for: only the counter of that exact name counts.
        if isinstance(result, dict) and result.get("name") == name and isinstance(result.get("total_samples"), int):
            counts[name] = result["total_samples"]
        elif isinstance(result, dict) and "error" in result:
            counts[name] = f"error: {result['error']}"
        else:
            counts[name] = f"unexpected reply: {str(result)[:200]}"
    return counts


# The queue names and values are checked in test_gpu_tools.py.
section("queues: trace_gpu_queues lists the queues of the trace, with some work or wait")
state = fresh_state("gpu_data_single")
rids = itertools.count(1)
p = Proxy(env_for(state, "gpu-data-single"), mode_args=())
answer = open_trace(p, next(rids), GPU_TRACE)
gpu_answer, is_error = gpu_queues(p, next(rids))
need(not is_error and gpu_answer.get("queues"),
     f"trace_gpu_queues with no argument lists at least one queue ({str(gpu_answer)[:120]})")
queues = gpu_answer["queues"]
for queue in queues:
    info(str(queue))
# Catches GPU data that loads empty: test_gpu_tools.py passes on all-zero queues. A -nullrhi run has no GPU work
# either: the null RHI declares one graphics queue and sends only frame boundaries.
has_activity = any(queue.get("work_count", 0) > 0 or queue.get("wait_ms", 0) > 0 for queue in queues)
hint = ""
if not has_activity:
    session_info = tool_json(p.tool(next(rids), "call_tool", {"toolset_name": "trace-cpu", "tool_name": "trace_session_info",
                                                              "arguments": {}}, timeout=60))
    # FParse::Param takes a switch with - or /.
    if {"-nullrhi", "/nullrhi"} & set(str(session_info.get("command_line", "")).lower().split()):
        hint = ("; the trace is from a -nullrhi run, which has no GPU work: set UIMCP_TEST_GPU_TRACE to a capture "
                "with a real RHI")
check(has_activity, f"the queues have work or wait (work_count {[q.get('work_count') for q in queues]}, wait_ms "
                    f"{[q.get('wait_ms') for q in queues]}){hint}")

section("counters: the analyzer's per-queue counters reach trace_counter_values")
working = [queue for queue in queues if queue["work_count"] > 0]
counts = gpu_counters(p, rids, working)
if not working:
    info("skipped: the counter checks, no queue has work")
for queue in working:
    # The analyzer writes one sample per frame with GPU events on the queue, at its next frame boundary. No tool
    # gives that frame count yet, so the test checks only that the counter has samples, not how many.
    samples = counts[draws_counter(queue)]
    found = f"{samples} samples" if isinstance(samples, int) else samples
    check(isinstance(samples, int) and samples > 0,
          f"{draws_counter(queue)}: {found}, for a queue with {queue['work_count']} work intervals")

section("warnings: the trace_open answer has no warning with a region count when trace_gpu_overview lists one region "
        "or none; with more than one region, the first warning gives the region count and says to use time windows "
        "inside one region")
for warning in answer.get("warnings", []):
    info(warning)
view, is_error = gpu_tool(p, next(rids), "trace_gpu_overview")
regions = view.get("regions")
# A check, not a need: the has_gpu_data section below does not depend on the overview. Every overview answer has
# gpu_data; a call with no answer does not. GPU data with scopes ("available") has frames, so it has regions; "empty"
# (queues with no GPU scope) and "none" have none. Queues with work or wait have GPU scopes, so they need "available".
available = view.get("gpu_data") == "available"
if check(not is_error and "gpu_data" in view and (available or not has_activity)
         and (isinstance(regions, list) and len(regions) > 0 if available else regions is None),
         f"trace_gpu_overview answers: gpu_data {view.get('gpu_data')}"
         f"{' (available: the queues have work or wait)' if has_activity else ''}, regions "
         f"{'a list that is not empty' if available else 'not there'} ({str(regions)[:80]}, isError {is_error})"):
    regions = regions or []
    warnings = answer.get("warnings", [])
    # Not a list of strings (e.g. one string): no warning can be read, so the checks below fail.
    is_list = isinstance(warnings, list) and all(isinstance(warning, str) for warning in warnings)
    shape = "" if is_list else f"; not a list of strings: {str(warnings)[:80]}"
    warnings = warnings if is_list else []
    if len(regions) <= 1:
        # Other load warnings do not depend on the regions (e.g. a scope still open at the end of the trace).
        counted = [warning for warning in warnings if REGION_COUNT.search(warning)]
        check(is_list and not counted and answer.get("warnings") != [],
              f"{len(regions)} regions (one or none): warnings a list of strings when there, no warning with a region "
              f"count, and no empty warnings array ({len(warnings)} warnings: {counted[:1]}{shape})")
    else:
        first = warnings[0] if warnings else ""
        found = REGION_COUNT.search(first)
        check(found is not None and int(found.group(1)) == len(regions) and REGION_HINT in first,
              f"{len(regions)} regions: the first warning has '{len(regions)} regions' and '{REGION_HINT}' "
              f"({first[:120]}{shape})")

section("warnings: the trace_open answer has no warning for breadcrumb metadata that cannot be decoded")
undecoded = [warning for warning in answer.get("warnings", []) if isinstance(warning, str) and UNDECODED_PHRASE in warning]
check(not undecoded, f"no warning with '{UNDECODED_PHRASE}' ({undecoded[:1]})")

section("has_gpu_data: include_gpu and has_gpu_data true in the trace_open answer of a trace with GPU events")
check(answer.get("include_gpu") is True, f"include_gpu true ({answer.get('include_gpu')})")
check(answer.get("has_gpu_data") is True, f"has_gpu_data true ({answer.get('has_gpu_data')})")
p.close()

report()
