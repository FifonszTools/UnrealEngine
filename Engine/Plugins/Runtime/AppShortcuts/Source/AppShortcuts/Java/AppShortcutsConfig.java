// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

package com.epicgames.unreal.appshortcuts;

import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.util.Log;

import java.util.List;

/**
 * UAppShortcutsSettings values baked into the manifest by AppShortcuts_UPL.xml. Read from meta-data because this code
 * also runs before the engine (launch-entry classification) and in a receiver-only process.
 */
public final class AppShortcutsConfig
{
	static final String KEY_PREFIX = "com.epicgames.unreal.appshortcuts.";
	public static final long DEFAULT_BACKGROUND_CAP_MS = 60000L;
	static final long MIN_BACKGROUND_CAP_MS = 5000L;

	public final List<String> allowedLinkPrefixes;
	public final List<String> deepLinkPrefixes;
	public final List<String> notificationLinkPrefixes;
	public final List<String> notificationIntentExtras;
	public final long backgroundCapMs;

	private static AppShortcutsConfig instance;

	public AppShortcutsConfig(String allowed, String deepLink, String notificationLinks, String notificationExtras, long backgroundCapMs)
	{
		this.allowedLinkPrefixes = LinkPolicy.parseList(allowed);
		List<String> deep = LinkPolicy.parseList(deepLink);
		this.deepLinkPrefixes = deep.isEmpty() ? this.allowedLinkPrefixes : deep;
		this.notificationLinkPrefixes = LinkPolicy.parseList(notificationLinks);
		this.notificationIntentExtras = LinkPolicy.parseList(notificationExtras);
		this.backgroundCapMs = Math.max(MIN_BACKGROUND_CAP_MS, backgroundCapMs);
	}

	public static synchronized AppShortcutsConfig get(Context context)
	{
		if (instance == null)
		{
			Bundle meta = null;
			try
			{
				ApplicationInfo info = context.getPackageManager().getApplicationInfo(context.getPackageName(), PackageManager.GET_META_DATA);
				meta = info.metaData;
			}
			catch (Exception e)
			{
				Log.w(AppShortcutsBridge.TAG, "Could not read AppShortcuts meta-data; links will be rejected", e);
			}
			if (meta == null)
			{
				meta = new Bundle();
			}
			// meta-data values that look numeric are stored as Integer, so read the cap without assuming a type.
			Object cap = meta.get(KEY_PREFIX + "BackgroundCapMs");
			long capMs = DEFAULT_BACKGROUND_CAP_MS;
			if (cap instanceof Number)
			{
				capMs = ((Number) cap).longValue();
			}
			else if (cap instanceof String)
			{
				try
				{
					capMs = Long.parseLong((String) cap);
				}
				catch (NumberFormatException ignored)
				{
				}
			}
			instance = new AppShortcutsConfig(
				metaString(meta, KEY_PREFIX + "AllowedLinkPrefixes"),
				metaString(meta, KEY_PREFIX + "DeepLinkPrefixes"),
				metaString(meta, KEY_PREFIX + "NotificationLinkPrefixes"),
				metaString(meta, KEY_PREFIX + "NotificationIntentExtras"),
				capMs);
		}
		return instance;
	}

	/** aapt stores a value that looks numeric or boolean (an extra named "1") as Integer/Boolean; getString reads null. */
	static String metaString(Bundle meta, String key)
	{
		Object value = meta.get(key);
		return value == null ? null : String.valueOf(value);
	}
}
