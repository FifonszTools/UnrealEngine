// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

package com.epicgames.unreal.appshortcuts;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ShortcutManager;
import android.os.Bundle;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.util.ArrayList;
import java.util.List;

/**
 * Launch attribution: did a shortcut start or resume the game, which one, and from where.
 *
 * <p>Parsed on the main thread when the activity is created or receives a new intent. Extras are stripped from the
 * intent after parsing so a later resume doesn't count the same tap twice. AndroidInit reads the result through
 * LaunchEntry's snapshot rather than the intent, because it runs on a background thread.
 */
public final class AppShortcutsLaunch
{
	public static final String SOURCE_HOME_SCREEN = "HomeScreen";
	public static final String SOURCE_LONG_PRESS = "LongPress";
	/** A long-press entry the user dragged onto the home screen: its intent still says long-press. */
	public static final String SOURCE_AMBIGUOUS = "Ambiguous";

	public static final class Launch
	{
		public final String id;
		public final String link;
		public final String source;
		public final boolean coldStart;

		Launch(String id, String link, String source, boolean coldStart)
		{
			this.id = id;
			this.link = link;
			this.source = source;
			this.coldStart = coldStart;
		}

		/** For analytics events: ShortcutId / ShortcutSource. */
		public JSONObject toJson()
		{
			JSONObject json = new JSONObject();
			try
			{
				json.put("ShortcutId", id);
				json.put("ShortcutSource", source);
			}
			catch (JSONException ignored)
			{
			}
			return json;
		}

		JSONObject toNativeJson() throws JSONException
		{
			return new JSONObject().put("Id", id).put("Link", link == null ? "" : link).put("Source", source).put("bColdStart", coldStart);
		}
	}

	private static boolean processStarted;
	private static final List<Launch> pending = new ArrayList<>();

	private AppShortcutsLaunch()
	{
	}

	/**
	 * gameActivityOnCreateBeforeProcessSystemInfoAdditions: runs before GameActivity starts the thread that sends
	 * AndroidInit, so that thread never touches the intent (its extras Bundle isn't thread-safe and parse() edits it).
	 */
	public static void onActivityCreated(Activity activity, Bundle savedInstanceState)
	{
		// Per activity, not process: a process the pin receiver woke has no UI, so a tap into it still waits for the game to start.
		boolean coldStart;
		synchronized (AppShortcutsLaunch.class)
		{
			coldStart = !processStarted;
			processStarted = true;
		}
		// A recreated activity replays the intent of a tap from an earlier activity or process: not a new launch.
		boolean restored = savedInstanceState != null;
		Launch launch = null;
		if (restored)
		{
			discardReplayedTap(activity.getIntent());
		}
		else
		{
			launch = parse(activity, activity.getIntent(), coldStart);
		}
		LaunchEntry.capture(activity, restored, launch);
		queue(launch);
	}

	/** gameActivityOnNewIntentAdditions: a tap that resumed the running game. */
	public static void onNewIntent(Activity activity, Intent intent)
	{
		queue(parse(activity, intent, false));
	}

	private static void queue(Launch launch)
	{
		if (launch == null)
		{
			return;
		}
		synchronized (AppShortcutsLaunch.class)
		{
			pending.add(launch);
		}
		AppShortcutsBridge.notifyNative();
	}

	/** Atomic take-and-clear for native code, as a JSON array of FAppShortcutLaunch fields. */
	public static synchronized String drainLaunchesJson()
	{
		JSONArray out = new JSONArray();
		for (Launch launch : pending)
		{
			try
			{
				out.put(launch.toNativeJson());
			}
			catch (JSONException ignored)
			{
			}
		}
		pending.clear();
		return out.toString();
	}

	static Launch parse(Context context, Intent intent, boolean coldStart)
	{
		if (intent == null)
		{
			return null;
		}
		String id;
		String source;
		String token;
		try
		{
			if (!intent.hasExtra(AppShortcutsBridge.EXTRA_ID))
			{
				return null;
			}
			id = intent.getStringExtra(AppShortcutsBridge.EXTRA_ID);
			source = intent.getStringExtra(AppShortcutsBridge.EXTRA_SOURCE);
			token = intent.getStringExtra(AppShortcutsBridge.EXTRA_TOKEN);
		}
		catch (RuntimeException | LinkageError e)
		{
			// Any app can start the exported activity with extras we can't unparcel (a class we lack, a CREATOR
			// that throws); that must not crash the game.
			Log.w(TAG_LAUNCH, "unreadable launch extras ignored: " + e);
			stripExtras(intent);
			return null;
		}
		String link = intent.getDataString();
		// Rechecked: the prefixes may have narrowed since the shortcut was published. The tap still counts, without its link.
		if (!LinkPolicy.isAllowed(link, AppShortcutsConfig.get(context).allowedLinkPrefixes))
		{
			link = "";
		}
		stripExtras(intent);

		String expectedToken = PendingStore.get(context).token();
		// A failed pinned query classifies as LongPress, the likelier source; Ambiguous needs a copy known to be on the home screen.
		// Queried only for a genuine long-press tap, the one case that reads it: it is a binder call on the launch path.
		boolean longPressIsPinned = AppShortcutsBridge.SOURCE_LONG_PRESS.equals(source) && ShortcutIds.isValidId(id)
			&& token != null && expectedToken != null && constantTimeEquals(token, expectedToken)
			&& isPinned(context, ShortcutIds.longPress(id));
		Launch launch = classify(id, source, token, expectedToken, link, coldStart, longPressIsPinned);
		if (launch == null)
		{
			Log.w(TAG_LAUNCH, "shortcut extras rejected (bad id, source or token)");
			return null;
		}
		reportUsed(context, AppShortcutsBridge.SOURCE_LONG_PRESS.equals(source) ? ShortcutIds.longPress(id) : ShortcutIds.home(id));
		Log.i(TAG_LAUNCH, "launch from " + launch.id + " " + launch.source + (coldStart ? " cold" : " warm"));
		return launch;
	}

	/** Pure: validates extras against the install token. Null for anything forged or malformed. */
	static Launch classify(String id, String source, String token, String expectedToken, String link, boolean coldStart, boolean longPressIsPinned)
	{
		if (!ShortcutIds.isValidId(id) || token == null || expectedToken == null || !constantTimeEquals(token, expectedToken))
		{
			return null;
		}
		String resolved;
		if (AppShortcutsBridge.SOURCE_HOME.equals(source))
		{
			resolved = SOURCE_HOME_SCREEN;
		}
		else if (AppShortcutsBridge.SOURCE_LONG_PRESS.equals(source))
		{
			resolved = longPressIsPinned ? SOURCE_AMBIGUOUS : SOURCE_LONG_PRESS;
		}
		else
		{
			return null;
		}
		return new Launch(id, link, resolved, coldStart);
	}

	private static final String TAG_LAUNCH = AppShortcutsBridge.TAG;

	private static void stripExtras(Intent intent)
	{
		try
		{
			intent.removeExtra(AppShortcutsBridge.EXTRA_ID);
			intent.removeExtra(AppShortcutsBridge.EXTRA_SOURCE);
			intent.removeExtra(AppShortcutsBridge.EXTRA_TOKEN);
		}
		catch (RuntimeException | LinkageError e)
		{
			// Before API 33 one bad value makes the whole Bundle unreadable; drop it so later reads can't trip on it.
			intent.replaceExtras((Bundle) null);
		}
	}

	/**
	 * A restored activity's intent still carries the old tap, and the engine would re-broadcast its data through
	 * OnActivatedByProtocol as if it had just been tapped. Only our own shortcut intents are cleared.
	 */
	static void discardReplayedTap(Intent intent)
	{
		if (intent == null)
		{
			return;
		}
		boolean ours;
		try
		{
			ours = intent.hasExtra(AppShortcutsBridge.EXTRA_ID);
		}
		catch (RuntimeException | LinkageError e)
		{
			// As in parse: unreadable extras are not ours, but must not stay behind to trip a later read.
			stripExtras(intent);
			return;
		}
		if (ours)
		{
			stripExtras(intent);
			intent.setData(null);
		}
	}

	private static boolean isPinned(Context context, String osId)
	{
		return AppShortcutsBridge.isPinned(context, osId);
	}

	/** Keeps the launcher's ranking of our shortcuts honest. */
	private static void reportUsed(Context context, String osId)
	{
		try
		{
			ShortcutManager manager = context.getSystemService(ShortcutManager.class);
			if (manager != null)
			{
				manager.reportShortcutUsed(osId);
			}
		}
		catch (Exception ignored)
		{
		}
	}

	private static boolean constantTimeEquals(String a, String b)
	{
		if (a.length() != b.length())
		{
			return false;
		}
		int diff = 0;
		for (int i = 0; i < a.length(); i++)
		{
			diff |= a.charAt(i) ^ b.charAt(i);
		}
		return diff == 0;
	}
}
