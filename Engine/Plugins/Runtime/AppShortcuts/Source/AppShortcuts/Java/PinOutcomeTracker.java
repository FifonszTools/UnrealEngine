// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

package com.epicgames.unreal.appshortcuts;

import android.app.Activity;
import android.app.Application;
import android.content.Context;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.provider.Settings;
import android.util.Log;

/**
 * Drives {@link PinOutcomeMachine} from the real lifecycle and turns each resolution into exactly one outbox entry.
 *
 * <p>Main thread only. The main looper keeps running while the app is in the background, so deadlines still fire
 * there. The machine snapshot is persisted after every input, so a fresh process (woken by the receiver, or a later
 * launch) carries on where the dead one stopped.
 */
public final class PinOutcomeTracker implements Application.ActivityLifecycleCallbacks
{
	private static PinOutcomeTracker instance;

	private final Context appContext;
	private final PinOutcomeMachine machine;
	private final PendingStore store;
	private final Handler handler = new Handler(Looper.getMainLooper());
	private final Runnable tickTask = this::onDeadline;

	/** Main thread. Restores any request left pending by an earlier process. */
	public static PinOutcomeTracker get(Context context)
	{
		if (instance == null)
		{
			instance = new PinOutcomeTracker(context.getApplicationContext());
		}
		return instance;
	}

	private PinOutcomeTracker(Context appContext)
	{
		this.appContext = appContext;
		this.store = PendingStore.get(appContext);
		this.machine = new PinOutcomeMachine(
			id -> AppShortcutsBridge.isPinned(appContext, ShortcutIds.home(id)),
			AppShortcutsConfig.get(appContext).backgroundCapMs,
			Settings.Global.getInt(appContext.getContentResolver(), Settings.Global.BOOT_COUNT, -1));
		machine.restore(store.loadMachine(), now());
		if (appContext instanceof Application)
		{
			((Application) appContext).registerActivityLifecycleCallbacks(this);
		}
		afterInput();
	}

	/** @param requestedAt elapsedRealtime when the request was taken, like now(). */
	void begin(String id, boolean alreadyPinned, long requestedAt)
	{
		deliver(machine.begin(id, alreadyPinned, requestedAt, now()));
		afterInput();
	}

	void onBroadcast(String id)
	{
		deliver(machine.onBroadcast(id, now()));
		afterInput();
	}

	@Override
	public void onActivityPaused(Activity activity)
	{
		machine.onAppPaused(now());
		afterInput();
	}

	@Override
	public void onActivityResumed(Activity activity)
	{
		machine.onAppResumed(now());
		afterInput();
	}

	private void onDeadline()
	{
		deliver(machine.tick(now()));
		afterInput();
	}

	private void deliver(PinOutcomeMachine.Resolution r)
	{
		if (r == null)
		{
			return;
		}
		Log.i(AppShortcutsBridge.TAG, "pin " + r.id + " -> " + r.outcome.wireName + (r.correction ? " [correction]" : "")
			+ (r.afterRestart ? " [after restart]" : "") + (r.tracked ? "" : " [untracked]") + " " + r.latencyMs + "ms");
		// Before the result, as in requestAddOnMain: native allows UpdateShortcut once it has applied it.
		AppShortcutsBridge.onHomeResolved(r.id, r.outcome.isSuccess());
		// One commit: dying between the result and the snapshot would restore the request and resolve it twice.
		store.appendResultAndSaveMachine(PendingStore.resultJson(r.id, r.outcome, AppShortcutsBridge.PLACEMENT_HOME, r.latencyMs,
			r.correction, r.afterRestart, !r.tracked ? "untracked_broadcast" : r.outcome == PinOutcome.BLOCKED ? "no_dialog" : ""),
			machine.snapshot());
		AppShortcutsBridge.notifyNative();
	}

	private void afterInput()
	{
		store.saveMachine(machine.snapshot());
		handler.removeCallbacks(tickTask);
		long deadline = machine.deadline();
		if (deadline >= 0L)
		{
			handler.postDelayed(tickTask, Math.max(0L, deadline - now()));
		}
	}

	private static long now()
	{
		return SystemClock.elapsedRealtime();
	}

	// Unused lifecycle events.
	@Override
	public void onActivityCreated(Activity activity, Bundle savedInstanceState)
	{
	}

	@Override
	public void onActivityStarted(Activity activity)
	{
	}

	@Override
	public void onActivityStopped(Activity activity)
	{
	}

	@Override
	public void onActivitySaveInstanceState(Activity activity, Bundle outState)
	{
	}

	@Override
	public void onActivityDestroyed(Activity activity)
	{
	}
}
