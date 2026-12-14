// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

package com.epicgames.unreal.appshortcuts;

/**
 * Maps plugin record ids to OS shortcut ids. One OS shortcut per placement, because a shortcut that is both
 * pinned and dynamic shares one intent and the tap source could not be told apart.
 *
 * <p>The "as." prefix keeps our ids clear of other shortcut publishers in the app. Id rules mirror
 * UE::AppShortcuts::IsValidId in C++.
 */
public final class ShortcutIds
{
	static final String PREFIX = "as.";
	static final String LONG_PRESS_SUFFIX = ".lp";
	static final int MAX_ID_LENGTH = 64;

	private ShortcutIds()
	{
	}

	public static boolean isValidId(String id)
	{
		if (id == null || id.isEmpty() || id.length() > MAX_ID_LENGTH)
		{
			return false;
		}
		for (int i = 0; i < id.length(); i++)
		{
			char c = id.charAt(i);
			// Lowercase only: OS ids are case-sensitive, and the native store matches ids ignoring case.
			boolean ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
			if (!ok)
			{
				return false;
			}
		}
		// Would collide with another id's long-press entry.
		return !id.endsWith(LONG_PRESS_SUFFIX);
	}

	public static String home(String id)
	{
		return PREFIX + id;
	}

	public static String longPress(String id)
	{
		return PREFIX + id + LONG_PRESS_SUFFIX;
	}

	/** @return the record id for one of our OS ids, or null for anything else. */
	public static String recordIdOf(String osId)
	{
		if (osId == null || !osId.startsWith(PREFIX))
		{
			return null;
		}
		String rest = osId.substring(PREFIX.length());
		if (hasLongPressSuffix(rest))
		{
			rest = rest.substring(0, rest.length() - LONG_PRESS_SUFFIX.length());
		}
		return isValidId(rest) ? rest : null;
	}

	public static boolean isLongPress(String osId)
	{
		return recordIdOf(osId) != null && hasLongPressSuffix(osId.substring(PREFIX.length()));
	}

	/** Checked after the prefix, and only with a record id before it: "as.lp" is the home id of record "lp". */
	private static boolean hasLongPressSuffix(String rest)
	{
		return rest.length() > LONG_PRESS_SUFFIX.length() && rest.endsWith(LONG_PRESS_SUFFIX);
	}
}
