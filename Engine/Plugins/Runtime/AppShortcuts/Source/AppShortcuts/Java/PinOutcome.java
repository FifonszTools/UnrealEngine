// Copyright Epic Games, Inc. All Rights Reserved.

package com.epicgames.unreal.appshortcuts;

/** Wire names match EAppShortcutOutcome in C++ exactly; C++ maps them by name. */
public enum PinOutcome
{
	ADDED("Added"),
	ALREADY_PRESENT("AlreadyPresent"),
	NOT_ADDED("NotAdded"),
	TIMED_OUT("TimedOut"),
	UNSUPPORTED("Unsupported"),
	INVALID_REQUEST("InvalidRequest"),
	LIMIT_REACHED("LimitReached"),
	NOT_FOREGROUND("NotForeground"),
	DISABLED("Disabled"),
	BLOCKED("Blocked"),
	ERROR("Error");

	public final String wireName;

	PinOutcome(String wireName)
	{
		this.wireName = wireName;
	}

	public boolean isSuccess()
	{
		return this == ADDED || this == ALREADY_PRESENT;
	}
}
