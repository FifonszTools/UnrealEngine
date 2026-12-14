// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

package com.epicgames.unreal.appshortcuts;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.util.Log;

/**
 * The launcher's pin confirmation. Manifest-registered and unexported, so it also runs in a fresh process without the
 * engine; the tracker restores the persisted request and resolves it there.
 *
 * <p>Not taken at face value: the id is validated and confirmed against the system's pinned list first. Declines
 * never reach this receiver at all; the tracker infers those.
 */
public class PinResultReceiver extends BroadcastReceiver
{
	static final String EXTRA_ID = "com.epicgames.unreal.appshortcuts.ID";

	@Override
	public void onReceive(Context context, Intent intent)
	{
		try
		{
			String id = intent.getStringExtra(EXTRA_ID);
			if (!ShortcutIds.isValidId(id))
			{
				Log.w(AppShortcutsBridge.TAG, "pin confirmation with invalid id ignored");
				return;
			}
			if (!AppShortcutsBridge.isPinned(context, ShortcutIds.home(id)))
			{
				Log.w(AppShortcutsBridge.TAG, "pin confirmation for " + id + " not confirmed by the pinned list");
				return;
			}
			PinOutcomeTracker.get(context).onBroadcast(id);
		}
		catch (Throwable t)
		{
			Log.e(AppShortcutsBridge.TAG, "pin confirmation failed", t);
		}
	}
}
