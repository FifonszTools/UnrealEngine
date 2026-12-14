// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

package com.epicgames.unreal.appshortcuts;

import android.app.AppOpsManager;
import android.content.Context;
import android.os.Build;
import android.os.Process;

import java.lang.reflect.Method;

/**
 * Some phone makers gate home-screen shortcuts behind a per-app permission that is off by default, and a blocked
 * request shows no dialog. Only Xiaomi's can be read; every other maker reports UNKNOWN and is caught afterwards by
 * the no-dialog path in {@link PinOutcomeMachine}.
 */
final class ShortcutPermission
{
	static final int UNKNOWN = 0;
	static final int ALLOWED = 1;
	static final int DENIED = 2;

	/** MIUI / HyperOS AppOps op for "Home screen shortcuts" (OP_INSTALL_SHORTCUT); not in the public SDK. */
	static final int MIUI_OP_INSTALL_SHORTCUT = 10017;

	private ShortcutPermission()
	{
	}

	static int homeScreen(Context context)
	{
		if (!"xiaomi".equalsIgnoreCase(Build.MANUFACTURER))
		{
			return UNKNOWN;
		}
		try
		{
			AppOpsManager ops = context.getSystemService(AppOpsManager.class);
			Method check = AppOpsManager.class.getMethod("checkOpNoThrow", int.class, int.class, String.class);
			Object mode = check.invoke(ops, MIUI_OP_INSTALL_SHORTCUT, Process.myUid(), context.getPackageName());
			return mode instanceof Integer ? fromMode((Integer) mode) : UNKNOWN;
		}
		catch (Throwable t)
		{
			// Hidden API: a ROM or SDK level that refuses the reflection just loses the early answer.
			return UNKNOWN;
		}
	}

	/** Only an explicit refusal counts as DENIED; MIUI's "ask" and default modes may still show a dialog. */
	static int fromMode(int mode)
	{
		switch (mode)
		{
			case AppOpsManager.MODE_ALLOWED:
				return ALLOWED;
			case AppOpsManager.MODE_IGNORED:
			case AppOpsManager.MODE_ERRORED:
				return DENIED;
			default:
				return UNKNOWN;
		}
	}
}
