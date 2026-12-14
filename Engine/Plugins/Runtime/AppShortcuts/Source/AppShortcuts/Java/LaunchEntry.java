// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

package com.epicgames.unreal.appshortcuts;

import android.app.Activity;
import android.content.Intent;

/**
 * entry_type / entry_data for launch analytics (AndroidInit). A link that matches no configured prefix reports
 * "normal" with empty data, so junk or hostile URLs never reach analytics verbatim.
 */
public final class LaunchEntry
{
	public static final String NORMAL = "normal";
	public static final String SHORTCUT = "shortcut";
	public static final String LONG_PRESS = "longpress";
	public static final String NOTIFICATION = "notification";
	public static final String DEEP_LINK = "deeplink";

	/** The engine's LocalNotificationReceiver extra. */
	static final String EXTRA_LOCAL_NOTIFICATION = "localNotificationAppLaunched";
	static final String EXTRA_LOCAL_NOTIFICATION_EVENT = "localNotificationLaunchActivationEvent";
	/** The engine Firebase plugin's tap marker (EpicFirebaseMessagingService.KEY_PUSH_NOTIFICATION). */
	static final String EXTRA_FIREBASE_PUSH = "ue4_fb.push";

	public final String type;
	public final String data;

	LaunchEntry(String type, String data)
	{
		this.type = type;
		this.data = data == null ? "" : data;
	}

	private static LaunchEntry latest;

	/** Main thread, from AppShortcutsLaunch.onActivityCreated, with the launch it parsed from this activity's intent. */
	static void capture(Activity activity, boolean restored, AppShortcutsLaunch.Launch launch)
	{
		record(restored ? null : compute(activity, launch));
	}

	/**
	 * @param fresh null for a restored activity. That must not replace this process's entry, which AndroidInit may not
	 *        have read yet; with none, it is a return from recents, so normal whatever its old intent says.
	 */
	static void record(LaunchEntry fresh)
	{
		synchronized (LaunchEntry.class)
		{
			if (fresh != null)
			{
				latest = fresh;
			}
			else if (latest == null)
			{
				latest = new LaunchEntry(NORMAL, "");
			}
		}
	}

	/**
	 * The entry for the most recent activity creation; safe from any thread (AndroidInit calls it from a background
	 * thread). Normal if the plugin's onCreate hook hasn't run: reading the intent here would race the main thread.
	 */
	public static LaunchEntry classify(Activity activity)
	{
		synchronized (LaunchEntry.class)
		{
			return latest != null ? latest : new LaunchEntry(NORMAL, "");
		}
	}

	private static LaunchEntry compute(Activity activity, AppShortcutsLaunch.Launch launch)
	{
		AppShortcutsConfig config = AppShortcutsConfig.get(activity);
		Intent intent = activity.getIntent();
		boolean notificationExtra = false;
		String activationEvent = null;
		if (intent != null)
		{
			try
			{
				notificationExtra = intent.getBooleanExtra(EXTRA_LOCAL_NOTIFICATION, false)
					|| intent.getBooleanExtra(EXTRA_FIREBASE_PUSH, false);
				// A local notification carries its link here, not as intent data; classify still checks it against the prefixes.
				activationEvent = intent.getStringExtra(EXTRA_LOCAL_NOTIFICATION_EVENT);
				for (String key : config.notificationIntentExtras)
				{
					notificationExtra |= intent.getBooleanExtra(key, false);
				}
			}
			catch (RuntimeException | LinkageError e)
			{
				// A forged intent's unreadable extra is not a notification tap, and must not crash the launch.
				notificationExtra = false;
				activationEvent = null;
			}
		}
		String data = intent == null ? null : intent.getDataString();
		return classify(launch == null ? null : launch.source, launch == null ? null : launch.link,
			data != null ? data : activationEvent, notificationExtra, config);
	}

	/** Pure; order matters: shortcut, then notification, then deeplink. */
	static LaunchEntry classify(String shortcutSource, String shortcutLink, String link, boolean notificationExtra, AppShortcutsConfig config)
	{
		if (shortcutSource != null)
		{
			// Ambiguous (a long-press entry dragged out) lives on the home screen, so it counts as a shortcut.
			String type = AppShortcutsLaunch.SOURCE_LONG_PRESS.equals(shortcutSource) ? LONG_PRESS : SHORTCUT;
			return new LaunchEntry(type, LinkPolicy.isAllowed(shortcutLink, config.allowedLinkPrefixes) ? shortcutLink : "");
		}
		boolean notificationLink = LinkPolicy.isAllowed(link, config.notificationLinkPrefixes);
		boolean deepLink = LinkPolicy.isAllowed(link, config.deepLinkPrefixes);
		if (notificationExtra || notificationLink)
		{
			return new LaunchEntry(NOTIFICATION, notificationLink || deepLink ? link : "");
		}
		if (deepLink)
		{
			return new LaunchEntry(DEEP_LINK, link);
		}
		return new LaunchEntry(NORMAL, "");
	}
}
