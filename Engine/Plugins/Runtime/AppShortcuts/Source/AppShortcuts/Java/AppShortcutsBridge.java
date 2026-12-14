// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

package com.epicgames.unreal.appshortcuts;

import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ShortcutInfo;
import android.content.pm.ShortcutManager;
import android.graphics.drawable.Icon;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.text.TextUtils;
import android.util.Log;

import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * Static entry points for native code (AndroidAppShortcuts.cpp). Calls arrive on the game thread; anything that
 * touches the pin tracker is posted to the main thread, and every outcome reaches C++ through the outbox
 * ({@link #peekResultsJson}), never as a return value, so there is one delivery path for live and post-restart results.
 *
 * <p>Engine-agnostic on purpose (Context only, no GameActivity), so the same file builds in a test app.
 */
public final class AppShortcutsBridge
{
	public static final String TAG = "AppShortcuts";
	static final String PLACEMENT_HOME = "HomeScreen";
	static final String PLACEMENT_LONG_PRESS = "LongPress";
	public static final int FLAG_HOME = 1;
	public static final int FLAG_LONG_PRESS = 2;

	static final String EXTRA_ID = "appshortcuts.id";
	static final String EXTRA_SOURCE = "appshortcuts.source";
	static final String EXTRA_TOKEN = "appshortcuts.token";
	static final String SOURCE_HOME = "home";
	static final String SOURCE_LONG_PRESS = "lp";

	private static volatile Context appContext;
	private static final Handler mainHandler = new Handler(Looper.getMainLooper());
	/**
	 * Main thread. Held only until the pin resolves, so a failed pin doesn't keep its icon bytes. A process death during
	 * the dialog or a late correction leaves the long-press copy as it was, until UpdateShortcut.
	 */
	private static final Map<String, Runnable> refreshOnPinned = new HashMap<>();

	private AppShortcutsBridge()
	{
	}

	/** From Application.onCreate (main thread), so it also runs in a process the receiver woke without the game. */
	public static void init(Context context)
	{
		appContext = context.getApplicationContext();
		PinOutcomeTracker.get(appContext);
	}

	public static void requestAdd(final String id, final String label, final String longLabel, final String link,
		final long iconVersion, final String resourceName, final byte[] image, final int placement)
	{
		final Context context = appContext;
		if (context == null)
		{
			Log.e(TAG, "requestAdd before init");
			return;
		}
		// Taken before the post so the reported latency includes the wait for the main thread.
		final long startMs = SystemClock.elapsedRealtime();
		mainHandler.post(() -> requestAddOnMain(context, id, label, longLabel, link, resourceName, image, placement, startMs));
	}

	static void requestAddOnMain(Context context, String id, String label, String longLabel, String link,
		String resourceName, byte[] image, int placement, long startMs)
	{
		PendingStore store = PendingStore.get(context);
		// C++ validated already; repeated here because this is the last stop before the OS.
		String invalid = !ShortcutIds.isValidId(id) ? "invalid_id"
			: TextUtils.isEmpty(label) ? "invalid_label"
			: !LinkPolicy.isAllowed(link, AppShortcutsConfig.get(context).allowedLinkPrefixes) ? "link_not_allowed"
			: null;
		refreshOnPinned.remove(id);
		Attempt longPress = (placement & FLAG_LONG_PRESS) != 0
			? addLongPress(context, invalid, id, label, longLabel, link, resourceName, image, startMs) : null;
		Attempt home = (placement & FLAG_HOME) != 0
			? addHome(context, invalid, id, label, longLabel, link, resourceName, image, startMs) : null;
		boolean longPressOk = longPress != null && longPress.succeeded();
		boolean homeOk = home != null && home.succeeded();
		boolean homePending = home != null && home.outcome == null;

		// One record per id, which takes this request's values once a placement succeeds, so the id's copy in a placement
		// that didn't take them (not requested, or its own add failed) is refreshed too. A pending pin has no home copy yet.
		if (longPressOk && !homeOk && !homePending)
		{
			refreshCopy(context, id, ShortcutIds.home(id), label, longLabel, link, resourceName, image);
		}
		if (!longPressOk && (homeOk || homePending))
		{
			Runnable refreshLongPress = () -> refreshCopy(context, id, ShortcutIds.longPress(id), label, longLabel, link, resourceName, image);
			if (homeOk)
			{
				refreshLongPress.run();
			}
			else
			{
				refreshOnPinned.put(id, refreshLongPress);
			}
		}

		// Reported after the refresh: once native applies a result it allows UpdateShortcut, which a later refresh would undo.
		if (longPress != null)
		{
			store.appendResult(PendingStore.resultJson(id, longPress.outcome, PLACEMENT_LONG_PRESS, longPress.latencyMs, false, false, longPress.detail));
		}
		if (home != null && !homePending)
		{
			store.appendResult(PendingStore.resultJson(id, home.outcome, PLACEMENT_HOME, home.latencyMs, false, false, home.detail));
		}
		notifyNative();
	}

	/** One placement's add, reported by requestAddOnMain. A null outcome means the pin dialog decides; the tracker reports it. */
	private static final class Attempt
	{
		final PinOutcome outcome;
		final String detail;
		final long latencyMs;

		Attempt(PinOutcome outcome, String detail, long startMs)
		{
			this.outcome = outcome;
			this.detail = detail;
			this.latencyMs = latencySince(startMs);
		}

		boolean succeeded()
		{
			return outcome != null && outcome.isSuccess();
		}
	}

	private static Attempt addLongPress(Context context, String invalid, String id, String label,
		String longLabel, String link, String resourceName, byte[] image, long startMs)
	{
		PinOutcome outcome;
		String detail = "";
		ShortcutManager manager = context.getSystemService(ShortcutManager.class);
		if (invalid != null)
		{
			outcome = PinOutcome.INVALID_REQUEST;
			detail = invalid;
		}
		else if (manager == null)
		{
			outcome = PinOutcome.UNSUPPORTED;
			detail = "no_shortcut_manager";
		}
		else
		{
			String osId = ShortcutIds.longPress(id);
			boolean reenabled = false;
			try
			{
				// From this request alone; requestAddOnMain then refreshes the id's home-screen copy.
				ShortcutInfo info = build(context, osId, id, SOURCE_LONG_PRESS, label, longLabel, link, resourceName, image);
				// Before the add, which may reject an id whose pinned copy is disabled; undone below if the add fails.
				reenabled = enableIfDisabled(manager, osId);
				boolean exists = containsId(manager.getDynamicShortcuts(), osId);
				if (exists)
				{
					outcome = manager.updateShortcuts(Collections.singletonList(info)) ? PinOutcome.ALREADY_PRESENT : PinOutcome.ERROR;
					detail = outcome == PinOutcome.ERROR ? "rate_limited" : "";
				}
				else if (manager.getDynamicShortcuts().size() >= manager.getMaxShortcutCountPerActivity())
				{
					outcome = PinOutcome.LIMIT_REACHED;
					detail = "os_limit";
				}
				else
				{
					outcome = manager.addDynamicShortcuts(Collections.singletonList(info)) ? PinOutcome.ADDED : PinOutcome.ERROR;
					detail = outcome == PinOutcome.ERROR ? "rate_limited" : "";
				}
			}
			catch (IllegalArgumentException e)
			{
				// Thrown for an id that is currently disabled (RemoveShortcut disables a still-pinned copy).
				outcome = PinOutcome.DISABLED;
				detail = String.valueOf(e.getMessage());
			}
			catch (Exception e)
			{
				outcome = PinOutcome.ERROR;
				detail = e.getClass().getSimpleName();
			}
			// A failed add must not resurrect a pinned copy RemoveShortcut disabled.
			if (reenabled && outcome != PinOutcome.ADDED && outcome != PinOutcome.ALREADY_PRESENT)
			{
				disableAgain(manager, osId);
			}
		}
		Log.i(TAG, "long-press " + id + " -> " + outcome.wireName + " " + detail);
		return new Attempt(outcome, detail, startMs);
	}

	private static Attempt addHome(Context context, String invalid, String id, String label,
		String longLabel, String link, String resourceName, byte[] image, long startMs)
	{
		// Outcomes known without the tracker; null once a pin request is handed to it.
		PinOutcome direct;
		String detail = "";
		ShortcutManager manager = context.getSystemService(ShortcutManager.class);
		// Refreshing a copy already pinned asks nothing of the launcher, so neither pin support nor the permission matters.
		boolean pinned = invalid == null && manager != null && isPinned(context, ShortcutIds.home(id));
		if (invalid != null)
		{
			direct = PinOutcome.INVALID_REQUEST;
			detail = invalid;
		}
		else if (manager == null || (!pinned && !manager.isRequestPinShortcutSupported()))
		{
			direct = PinOutcome.UNSUPPORTED;
			detail = manager == null ? "no_shortcut_manager" : "pin_not_supported";
		}
		else if (!pinned && ShortcutPermission.homeScreen(context) == ShortcutPermission.DENIED)
		{
			// Asking would show nothing and resolve Blocked after NO_DIALOG_MS anyway.
			direct = PinOutcome.BLOCKED;
			detail = "oem_permission_denied";
		}
		else
		{
			direct = null;
			String osId = ShortcutIds.home(id);
			boolean reenabled = false;
			try
			{
				ShortcutInfo info = build(context, osId, id, SOURCE_HOME, label, longLabel, link, resourceName, image);
				// The pin request rejects a disabled id; undone below if the request fails.
				reenabled = enableIfDisabled(manager, osId);
				if (pinned)
				{
					// Updating the pinned copy is the whole job: a pin request after it could only fail once the OS
					// copy already shows the new values, leaving native on the old record.
					boolean updated = manager.updateShortcuts(Collections.singletonList(info));
					direct = updated ? PinOutcome.ALREADY_PRESENT : PinOutcome.ERROR;
					detail = updated ? "" : "rate_limited";
				}
				else if (!manager.requestPinShortcut(info,
					pinCallback(context, manager.createShortcutResultIntent(info), id).getIntentSender()))
				{
					direct = PinOutcome.UNSUPPORTED;
					detail = "launcher_declined_request";
				}
				else
				{
					// Safe after the call: the broadcast and our pause both arrive on this thread, after we return.
					PinOutcomeTracker.get(context).begin(id, false, startMs);
				}
			}
			catch (IllegalStateException e)
			{
				// "Only apps with a foreground activity...": also when the device is locked.
				direct = PinOutcome.NOT_FOREGROUND;
				detail = String.valueOf(e.getMessage());
			}
			catch (IllegalArgumentException e)
			{
				direct = PinOutcome.DISABLED;
				detail = String.valueOf(e.getMessage());
			}
			catch (Exception e)
			{
				direct = PinOutcome.ERROR;
				detail = e.getClass().getSimpleName();
			}
			if (reenabled && direct != null && !direct.isSuccess())
			{
				disableAgain(manager, osId);
			}
		}
		if (direct != null)
		{
			Log.i(TAG, "pin " + id + " -> " + direct.wireName + " " + detail);
		}
		return new Attempt(direct, detail, startMs);
	}

	/** From the tracker whenever a pin request resolves. */
	static void onHomeResolved(String id, boolean pinned)
	{
		Runnable refresh = refreshOnPinned.remove(id);
		if (refresh != null && pinned)
		{
			refresh.run();
		}
	}

	/**
	 * PendingIntent identity ignores extras, so the id also goes in the data. Keyed by a request-code hash instead,
	 * ids whose hashes collide ("Aa"/"BB") would share one callback, and FLAG_UPDATE_CURRENT would hand the first
	 * pin's confirmation the second id. Keyed by id, not attempt: the receiver confirms the id is pinned, so Added is true
	 * for whichever attempt is pending.
	 */
	static PendingIntent pinCallback(Context context, Intent resultIntent, String id)
	{
		Intent callback = resultIntent != null ? resultIntent : new Intent();
		callback.setClass(context, PinResultReceiver.class);
		callback.setData(Uri.fromParts(PIN_CALLBACK_SCHEME, id, null));
		callback.putExtra(PinResultReceiver.EXTRA_ID, id);
		// FLAG_IMMUTABLE is mandatory from API 31 (the official sample's 0 throws there), and also stops the
		// launcher filling in extras of its own.
		return PendingIntent.getBroadcast(context, 0, callback, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
	}

	static final String PIN_CALLBACK_SCHEME = "appshortcuts-pin";

	/** Values match EAppShortcutAvailability in C++. */
	public static final int AVAILABLE = 0;
	public static final int BLOCKED = 1;
	public static final int UNSUPPORTED = 2;

	/** One placement flag. Synchronous, so the UI can decide whether to show an add button. */
	public static int getAvailability(int placement)
	{
		Context context = appContext;
		ShortcutManager manager = context == null ? null : context.getSystemService(ShortcutManager.class);
		if (manager == null)
		{
			return UNSUPPORTED;
		}
		if (placement == FLAG_LONG_PRESS)
		{
			return AVAILABLE;
		}
		if (placement != FLAG_HOME)
		{
			return UNSUPPORTED;
		}
		try
		{
			if (!manager.isRequestPinShortcutSupported())
			{
				return UNSUPPORTED;
			}
			return ShortcutPermission.homeScreen(context) == ShortcutPermission.DENIED ? BLOCKED : AVAILABLE;
		}
		catch (Exception e)
		{
			Log.w(TAG, "getAvailability failed", e);
			return UNSUPPORTED;
		}
	}

	/**
	 * Bit 1: on the home screen (either OS id pinned and enabled). Bit 2: in the long-press menu. -1 when the query
	 * failed or the service is unavailable.
	 */
	public static int getPresence(String id)
	{
		Context context = appContext;
		ShortcutManager manager = context == null ? null : context.getSystemService(ShortcutManager.class);
		if (manager == null)
		{
			return -1;
		}
		if (!ShortcutIds.isValidId(id))
		{
			return 0;
		}
		try
		{
			int presence = 0;
			String home = ShortcutIds.home(id);
			String lp = ShortcutIds.longPress(id);
			for (ShortcutInfo info : manager.getPinnedShortcuts())
			{
				if (info.isEnabled() && (home.equals(info.getId()) || lp.equals(info.getId())))
				{
					presence |= FLAG_HOME;
				}
			}
			if (containsId(manager.getDynamicShortcuts(), lp))
			{
				presence |= FLAG_LONG_PRESS;
			}
			return presence;
		}
		catch (Exception e)
		{
			Log.w(TAG, "getPresence failed", e);
			// 0 would read as confirmed absent.
			return -1;
		}
	}

	/** Refreshes every OS copy of id that still exists. True when there is nothing to update. */
	public static boolean update(String id, String label, String longLabel, String link, String resourceName, byte[] image)
	{
		Context context = appContext;
		ShortcutManager manager = context == null ? null : context.getSystemService(ShortcutManager.class);
		if (manager == null || !ShortcutIds.isValidId(id) || TextUtils.isEmpty(label)
			|| !LinkPolicy.isAllowed(link, AppShortcutsConfig.get(context).allowedLinkPrefixes))
		{
			return false;
		}
		try
		{
			List<String> existing = existingOsIds(manager, id);
			List<ShortcutInfo> infos = new ArrayList<>();
			for (String osId : existing)
			{
				String source = ShortcutIds.isLongPress(osId) ? SOURCE_LONG_PRESS : SOURCE_HOME;
				infos.add(build(context, osId, id, source, label, longLabel, link, resourceName, image));
			}
			return infos.isEmpty() || manager.updateShortcuts(infos);
		}
		catch (Exception e)
		{
			Log.w(TAG, "update failed", e);
			return false;
		}
	}

	/** LongPress: drops the dynamic entry. HomeScreen: disables pinned copies, since apps cannot unpin. */
	public static boolean remove(String id, int placement)
	{
		Context context = appContext;
		ShortcutManager manager = context == null ? null : context.getSystemService(ShortcutManager.class);
		if (manager == null || !ShortcutIds.isValidId(id))
		{
			return false;
		}
		try
		{
			String home = ShortcutIds.home(id);
			String lp = ShortcutIds.longPress(id);
			if ((placement & FLAG_LONG_PRESS) != 0)
			{
				manager.removeDynamicShortcuts(Collections.singletonList(lp));
			}
			if ((placement & FLAG_HOME) != 0)
			{
				List<String> pinned = new ArrayList<>();
				for (ShortcutInfo info : manager.getPinnedShortcuts())
				{
					if (home.equals(info.getId()) || lp.equals(info.getId()))
					{
						pinned.add(info.getId());
					}
				}
				if (!pinned.isEmpty())
				{
					manager.disableShortcuts(pinned);
				}
			}
			return true;
		}
		catch (Exception e)
		{
			Log.w(TAG, "remove failed", e);
			return false;
		}
	}

	/** See {@link PendingStore#peekResults}. */
	public static String peekResultsJson(long afterSeq)
	{
		Context context = appContext;
		return context == null ? "{}" : PendingStore.get(context).peekResults(afterSeq);
	}

	public static void ackResults(long throughSeq)
	{
		Context context = appContext;
		if (context != null)
		{
			PendingStore.get(context).ackResults(throughSeq);
		}
	}

	// ---------------------------------------------------------------- helpers

	/** False when the query fails too: callers use it to confirm success, and a missed success is corrected later, a false one never. */
	static boolean isPinned(Context context, String osId)
	{
		ShortcutManager manager = context.getSystemService(ShortcutManager.class);
		if (manager == null)
		{
			return false;
		}
		try
		{
			return containsId(manager.getPinnedShortcuts(), osId);
		}
		catch (Exception e)
		{
			return false;
		}
	}

	/**
	 * RemoveShortcut disables a pinned copy because apps cannot unpin it. Re-adding the same id re-enables that copy
	 * instead of failing with Disabled forever: the icon never left the home screen.
	 * @return true when a copy was re-enabled, so a failed add knows to disable it again.
	 */
	private static boolean enableIfDisabled(ShortcutManager manager, String osId)
	{
		for (ShortcutInfo info : manager.getPinnedShortcuts())
		{
			if (osId.equals(info.getId()) && !info.isEnabled())
			{
				manager.enableShortcuts(Collections.singletonList(osId));
				return true;
			}
		}
		return false;
	}

	/** Restores the state RemoveShortcut left. Never throws: the caller is already reporting a failure. */
	private static void disableAgain(ShortcutManager manager, String osId)
	{
		try
		{
			manager.disableShortcuts(Collections.singletonList(osId));
		}
		catch (Exception e)
		{
			Log.w(TAG, "re-disable of " + osId + " failed", e);
		}
	}

	/** Best effort: if it fails, that copy keeps its old values until UpdateShortcut, as it would have without this. */
	private static void refreshCopy(Context context, String id, String osId, String label, String longLabel, String link,
		String resourceName, byte[] image)
	{
		ShortcutManager manager = context.getSystemService(ShortcutManager.class);
		try
		{
			if (manager != null && existingOsIds(manager, id).contains(osId))
			{
				String source = ShortcutIds.isLongPress(osId) ? SOURCE_LONG_PRESS : SOURCE_HOME;
				ShortcutInfo info = build(context, osId, id, source, label, longLabel, link, resourceName, image);
				boolean updated = manager.updateShortcuts(Collections.singletonList(info));
				Log.i(TAG, "refreshed " + osId + (updated ? "" : " [rate limited]"));
			}
		}
		catch (Exception e)
		{
			Log.w(TAG, "refresh of " + osId + " failed", e);
		}
	}

	private static long latencySince(long startMs)
	{
		return Math.max(0L, SystemClock.elapsedRealtime() - startMs);
	}

	private static List<String> existingOsIds(ShortcutManager manager, String id)
	{
		String home = ShortcutIds.home(id);
		String lp = ShortcutIds.longPress(id);
		List<String> out = new ArrayList<>();
		List<ShortcutInfo> all = new ArrayList<>(manager.getPinnedShortcuts());
		all.addAll(manager.getDynamicShortcuts());
		for (ShortcutInfo info : all)
		{
			String osId = info.getId();
			if ((home.equals(osId) || lp.equals(osId)) && !out.contains(osId))
			{
				out.add(osId);
			}
		}
		return out;
	}

	private static boolean containsId(List<ShortcutInfo> infos, String osId)
	{
		for (ShortcutInfo info : infos)
		{
			if (osId.equals(info.getId()))
			{
				return true;
			}
		}
		return false;
	}

	static ShortcutInfo build(Context context, String osId, String id, String source, String label, String longLabel,
		String link, String resourceName, byte[] image)
	{
		Intent launch = context.getPackageManager().getLaunchIntentForPackage(context.getPackageName());
		Intent intent = new Intent(Intent.ACTION_VIEW, Uri.parse(link));
		if (launch != null && launch.getComponent() != null)
		{
			// Explicit component: the existing deep-link path (SplashActivity -> GameActivity) handles the data.
			intent.setComponent(launch.getComponent());
		}
		else
		{
			intent.setPackage(context.getPackageName());
		}
		intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
		intent.putExtra(EXTRA_ID, id);
		intent.putExtra(EXTRA_SOURCE, source);
		intent.putExtra(EXTRA_TOKEN, PendingStore.get(context).token());

		ShortcutInfo.Builder builder = new ShortcutInfo.Builder(context, osId)
			.setShortLabel(label)
			// Always set: omitting it lets updateShortcuts keep the old long label, and setLongLabel rejects empty.
			.setLongLabel(TextUtils.isEmpty(longLabel) ? label : longLabel)
			.setIntent(intent);
		Icon icon = IconFactory.create(context, resourceName, image);
		if (icon != null)
		{
			builder.setIcon(icon);
		}
		return builder.build();
	}

	/** Tells native code the outbox or launch queue changed. Harmless when the engine library isn't loaded. */
	static void notifyNative()
	{
		try
		{
			nativeOnEventsAvailable();
		}
		catch (UnsatisfiedLinkError e)
		{
			// No engine in this process (receiver-only process, or a test app); C++ drains on start instead.
		}
	}

	private static native void nativeOnEventsAvailable();
}
