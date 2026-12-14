// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

package com.epicgames.unreal.appshortcuts;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.util.ArrayList;
import java.util.Iterator;
import java.util.List;

/**
 * Decides the outcome of one home-screen pin request from the events Android does give us: a success broadcast
 * (only on success), our own pause/resume, and the pinned list. Ported from the device-validated ShortcutTester v1.2.
 *
 * <p>Pure logic: time is passed in (elapsedRealtime, which survives process death) and the pinned check is injected,
 * so self-tests drive every path. {@link PinOutcomeTracker} wires it to the real lifecycle.
 *
 * <pre>
 *   AWAITING_DIALOG --paused--> IN_DIALOG --resumed--> RETURNED --grace--> pinned check (NotAdded if not)
 *        |                          |
 *        | no pause in NO_DIALOG_MS | paused for backgroundCapMs --> pinned check (TimedOut if not)
 *        +--> pinned check (Blocked if not: the launcher refused without asking the player)
 *   RESTORED (process died while pending) --until requestedAt + cap--> pinned check (NotAdded, afterRestart)
 * </pre>
 * A matching broadcast resolves from any phase. A broadcast for a request that already resolved NotAdded/TimedOut
 * produces a second, Added result marked as a correction; the first is never rewritten. A broadcast for a request
 * already resolved Added/AlreadyPresent, by any route, produces nothing: the pin was reported once.
 */
public final class PinOutcomeMachine
{
	/** Long enough for the broadcast to land after "Add" returns us to the foreground. */
	public static final long GRACE_MS = 1500L;
	/** A launcher that refuses without showing a dialog never pauses us. */
	public static final long NO_DIALOG_MS = 4000L;
	/** Resolved requests kept to match a late confirmation; one older than this is reported untracked. */
	static final int MAX_RECENT_FAILURES = 8;
	static final long RECENT_FAILURE_MAX_AGE_MS = 24L * 60L * 60L * 1000L;

	public interface PinnedCheck
	{
		boolean isPinned(String id);
	}

	public static final class Resolution
	{
		public final String id;
		public final PinOutcome outcome;
		public final long latencyMs;
		/** False when a broadcast matched nothing we knew about. */
		public final boolean tracked;
		public final boolean correction;
		public final boolean afterRestart;

		Resolution(String id, PinOutcome outcome, long latencyMs, boolean tracked, boolean correction, boolean afterRestart)
		{
			this.id = id;
			this.outcome = outcome;
			this.latencyMs = Math.max(0L, latencyMs);
			this.tracked = tracked;
			this.correction = correction;
			this.afterRestart = afterRestart;
		}
	}

	enum Phase
	{
		IDLE, AWAITING_DIALOG, IN_DIALOG, RETURNED, RESTORED
	}

	private static final class Record
	{
		final String id;
		final long requestedAt;
		final long resolvedAt;
		final boolean fromEarlierProcess;

		Record(String id, long requestedAt, long resolvedAt, boolean fromEarlierProcess)
		{
			this.id = id;
			this.requestedAt = requestedAt;
			this.resolvedAt = resolvedAt;
			this.fromEarlierProcess = fromEarlierProcess;
		}
	}

	private final PinnedCheck pinnedCheck;
	private final long backgroundCapMs;
	private final int bootCount;
	private Phase phase = Phase.IDLE;
	private String pendingId;
	private boolean wasPinned;
	private long requestedAt;
	private long deadline = -1L;
	private final List<Record> recentFailures = new ArrayList<>();
	/** Kept until pruned, not consumed: a repeated broadcast for the same pin must not count as a second one. */
	private final List<Record> recentSuccesses = new ArrayList<>();

	/** @param bootCount Settings.Global.BOOT_COUNT, or -1 if unknown; elapsedRealtime is only comparable within one boot. */
	public PinOutcomeMachine(PinnedCheck pinnedCheck, long backgroundCapMs, int bootCount)
	{
		this.pinnedCheck = pinnedCheck;
		this.backgroundCapMs = backgroundCapMs;
		this.bootCount = bootCount;
	}

	public Resolution begin(String id, boolean alreadyPinned, long now)
	{
		return begin(id, alreadyPinned, now, now);
	}

	/**
	 * @param requestedAt when the caller took the request, so latency includes its wait for this thread; the
	 *        no-dialog deadline still runs from now, when the OS was actually asked.
	 * @return the earlier request, resolved, if one was still pending; else null.
	 */
	public Resolution begin(String id, boolean alreadyPinned, long requestedAt, long now)
	{
		Resolution superseded = null;
		if (isPending())
		{
			// Replacing its dialog doesn't make a shortcut that is pinned anyway a refusal.
			superseded = wasPinned || pinnedCheck.isPinned(pendingId) ? succeed(now) : fail(PinOutcome.NOT_ADDED, now);
		}
		phase = Phase.AWAITING_DIALOG;
		pendingId = id;
		wasPinned = alreadyPinned;
		this.requestedAt = Math.min(requestedAt, now);
		deadline = now + NO_DIALOG_MS;
		return superseded;
	}

	/**
	 * The receiver has already validated the id and confirmed it against the pinned list.
	 * @return null when the pin was already reported from the pinned list.
	 */
	public Resolution onBroadcast(String id, long now)
	{
		// By id, not attempt: the id is pinned, whichever attempt the launcher confirmed.
		if (isPending() && pendingId.equals(id))
		{
			return succeed(now);
		}
		prune(now);
		if (find(recentSuccesses, id) != null)
		{
			return null;
		}
		Record f = take(recentFailures, id);
		if (f != null)
		{
			recentSuccesses.add(new Record(id, f.requestedAt, now, f.fromEarlierProcess));
			return new Resolution(id, PinOutcome.ADDED, now - f.requestedAt, true, true, f.fromEarlierProcess);
		}
		// Pinned, but we know nothing about the request: still worth reporting, the user did pin it.
		return new Resolution(id, PinOutcome.ADDED, 0L, false, false, false);
	}

	/**
	 * Any pause counts, as Android has no dialog-shown callback. Leaving the app during a refusal without a dialog then
	 * reads NotAdded instead of Blocked; both are failures, and a pin that did happen still corrects to Added.
	 */
	public void onAppPaused(long now)
	{
		if (phase == Phase.AWAITING_DIALOG || phase == Phase.RETURNED)
		{
			phase = Phase.IN_DIALOG;
			// Without a cap, a drag dropped on the home screen and abandoned would never resolve.
			deadline = now + backgroundCapMs;
		}
	}

	public void onAppResumed(long now)
	{
		// Past the cap, leave it for tick(): the uptime-based timer misses deadlines that pass in deep sleep.
		if (phase == Phase.IN_DIALOG && now < deadline)
		{
			phase = Phase.RETURNED;
			deadline = now + GRACE_MS;
		}
	}

	/** @return the resolution if a deadline has passed, else null. */
	public Resolution tick(long now)
	{
		if (!isPending() || deadline < 0L || now < deadline)
		{
			return null;
		}
		// AOSP pins before it sends the broadcast, so a broadcast that is merely slow still reads as pinned here. A failed
		// query reads as not pinned: the failure this reports is corrected by a later broadcast, a false Added never is.
		if (pinnedCheck.isPinned(pendingId))
		{
			return succeed(now);
		}
		PinOutcome failure = phase == Phase.IN_DIALOG ? PinOutcome.TIMED_OUT
			: phase == Phase.AWAITING_DIALOG ? PinOutcome.BLOCKED
			: PinOutcome.NOT_ADDED;
		return fail(failure, now);
	}

	public boolean isPending()
	{
		return phase != Phase.IDLE;
	}

	/** Absolute time of the next decision, or -1 when waiting on the user. */
	public long deadline()
	{
		return deadline;
	}

	String pendingId()
	{
		return pendingId;
	}

	// ------------------------------------------------------------ persistence

	/** Everything needed to carry on in a new process. */
	public JSONObject snapshot()
	{
		JSONObject json = new JSONObject();
		try
		{
			if (isPending())
			{
				json.put("id", pendingId);
				json.put("wasPinned", wasPinned);
				json.put("requestedAt", requestedAt);
			}
			json.put("bootCount", bootCount);
			json.put("failures", toJson(recentFailures));
			json.put("successes", toJson(recentSuccesses));
		}
		catch (JSONException e)
		{
			// Only thrown for non-finite doubles; we put none.
		}
		return json;
	}

	/**
	 * Loads a snapshot from an earlier process. A pending request becomes RESTORED: lifecycle events from the new
	 * process say nothing about the old dialog, so it waits for the broadcast until requestedAt + cap.
	 */
	public void restore(JSONObject snapshot, long now)
	{
		if (snapshot == null)
		{
			return;
		}
		// elapsedRealtime restarts at boot, so after a reboot every saved timestamp means nothing.
		int savedBoot = snapshot.optInt("bootCount", -1);
		boolean rebooted = savedBoot >= 0 && bootCount >= 0 && savedBoot != bootCount;
		String id = snapshot.optString("id", null);
		if (ShortcutIds.isValidId(id) && !isPending())
		{
			phase = Phase.RESTORED;
			pendingId = id;
			wasPinned = snapshot.optBoolean("wasPinned", false);
			requestedAt = snapshot.optLong("requestedAt", now);
			// Decide now. Without a boot count (older snapshot) a "future" start time is the only sign of a reboot.
			if (rebooted || requestedAt > now)
			{
				requestedAt = now;
				deadline = now;
			}
			else
			{
				deadline = Math.max(now, requestedAt + backgroundCapMs);
			}
		}
		if (!rebooted)
		{
			fromJson(snapshot.optJSONArray("failures"), recentFailures, now);
			fromJson(snapshot.optJSONArray("successes"), recentSuccesses, now);
		}
		prune(now);
	}

	// ---------------------------------------------------------------- private

	private Resolution succeed(long now)
	{
		return remember(recentSuccesses, recentFailures, wasPinned ? PinOutcome.ALREADY_PRESENT : PinOutcome.ADDED, now);
	}

	private Resolution fail(PinOutcome outcome, long now)
	{
		return remember(recentFailures, recentSuccesses, outcome, now);
	}

	/** Records the pending request in {@code into}; the newest outcome for an id is the one a late broadcast matches. */
	private Resolution remember(List<Record> into, List<Record> other, PinOutcome outcome, long now)
	{
		boolean restored = phase == Phase.RESTORED;
		final String id = pendingId;
		into.removeIf(rec -> rec.id.equals(id));
		other.removeIf(rec -> rec.id.equals(id));
		into.add(new Record(id, requestedAt, now, restored));
		Resolution r = resolve(new Resolution(id, outcome, now - requestedAt, true, false, restored));
		prune(now);
		return r;
	}

	private Resolution resolve(Resolution r)
	{
		phase = Phase.IDLE;
		pendingId = null;
		deadline = -1L;
		return r;
	}

	private void prune(long now)
	{
		prune(recentFailures, now);
		prune(recentSuccesses, now);
	}

	private static void prune(List<Record> records, long now)
	{
		for (Iterator<Record> it = records.iterator(); it.hasNext(); )
		{
			if (now - it.next().resolvedAt > RECENT_FAILURE_MAX_AGE_MS)
			{
				it.remove();
			}
		}
		while (records.size() > MAX_RECENT_FAILURES)
		{
			records.remove(0);
		}
	}

	private static Record find(List<Record> records, String id)
	{
		for (Record r : records)
		{
			if (r.id.equals(id))
			{
				return r;
			}
		}
		return null;
	}

	private static Record take(List<Record> records, String id)
	{
		for (Iterator<Record> it = records.iterator(); it.hasNext(); )
		{
			Record r = it.next();
			if (r.id.equals(id))
			{
				it.remove();
				return r;
			}
		}
		return null;
	}

	private static JSONArray toJson(List<Record> records) throws JSONException
	{
		JSONArray array = new JSONArray();
		for (Record r : records)
		{
			array.put(new JSONObject().put("id", r.id).put("requestedAt", r.requestedAt).put("resolvedAt", r.resolvedAt));
		}
		return array;
	}

	private static void fromJson(JSONArray array, List<Record> into, long now)
	{
		for (int i = 0; array != null && i < array.length(); i++)
		{
			JSONObject r = array.optJSONObject(i);
			String id = r == null ? null : r.optString("id", null);
			long resolvedAt = r == null ? 0L : r.optLong("resolvedAt", 0L);
			if (ShortcutIds.isValidId(id) && resolvedAt <= now)
			{
				into.add(new Record(id, r.optLong("requestedAt", resolvedAt), resolvedAt, true));
			}
		}
	}
}
