// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

package com.epicgames.unreal.appshortcuts;

import android.content.Context;
import android.content.pm.ShortcutManager;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.drawable.AdaptiveIconDrawable;
import android.graphics.drawable.Icon;
import android.util.Log;

/**
 * Builds the shortcut icon from caller bytes (preferred) or an APK resource name.
 *
 * <p>Bytes are the full 108 dp adaptive canvas. Launchers cap a plain bitmap at getIconMaxWidth(), and AOSP
 * ShortcutService multiplies that cap by 1.5 for TYPE_ADAPTIVE_BITMAP before shrinking, so rendering at 1.5x
 * is the largest size that is not thrown away.
 */
public final class IconFactory
{
	public static final int MAX_BYTES = 20 * 1024 * 1024;
	public static final int MAX_SIDE_PX = 8192;
	public static final long MAX_PIXELS = 40_000_000L;
	static final int MIN_CANVAS_PX = 108;
	static final int MAX_CANVAS_PX = 512;

	private IconFactory()
	{
	}

	/**
	 * Never null when the app has an icon: a shortcut published without one crashed Pixel Launcher (Android 16) while
	 * drawing the pin preview from its own app-icon fallback ("Software rendering doesn't support hardware bitmaps").
	 */
	public static Icon create(Context context, String resourceName, byte[] image)
	{
		if (image != null && image.length > 0)
		{
			Bitmap bitmap = decodeCanvas(image, adaptiveCanvasPx(context));
			if (bitmap != null)
			{
				return Icon.createWithAdaptiveBitmap(bitmap);
			}
			Log.w(AppShortcutsBridge.TAG, "shortcut image rejected; falling back to the resource icon");
		}
		if (resourceName != null && !resourceName.isEmpty() && !resourceName.startsWith("sf:"))
		{
			int id = context.getResources().getIdentifier(resourceName, "drawable", context.getPackageName());
			if (id == 0)
			{
				id = context.getResources().getIdentifier(resourceName, "mipmap", context.getPackageName());
			}
			if (id != 0)
			{
				return Icon.createWithResource(context, id);
			}
		}
		int appIcon = context.getApplicationInfo().icon;
		return appIcon != 0 ? Icon.createWithResource(context, appIcon) : null;
	}

	public static int adaptiveCanvasPx(Context context)
	{
		int visible = MIN_CANVAS_PX;
		ShortcutManager manager = context.getSystemService(ShortcutManager.class);
		if (manager != null)
		{
			visible = Math.max(manager.getIconMaxWidth(), manager.getIconMaxHeight());
		}
		int side = Math.round(visible * (1f + 2f * AdaptiveIconDrawable.getExtraInsetFraction()));
		return Math.max(MIN_CANVAS_PX, Math.min(MAX_CANVAS_PX, side));
	}

	/** Pixel-flood guard, applied to the header-declared size before any pixels are decoded. */
	public static boolean dimensionsAllowed(int width, int height)
	{
		return width > 0 && height > 0 && width <= MAX_SIDE_PX && height <= MAX_SIDE_PX && (long) width * height <= MAX_PIXELS;
	}

	/** Largest power of two that keeps the short side at or above target. */
	public static int sampleSize(int width, int height, int target)
	{
		int shortSide = Math.min(width, height);
		int sample = 1;
		while (target > 0 && shortSide / (sample * 2) >= target)
		{
			sample *= 2;
		}
		return sample;
	}

	public static boolean isAllowedFormat(byte[] b)
	{
		if (b == null)
		{
			return false;
		}
		int n = b.length;
		if (n >= 8 && (b[0] & 0xFF) == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G'
			&& b[4] == '\r' && b[5] == '\n' && b[6] == 0x1A && b[7] == '\n')
		{
			return true;
		}
		if (n >= 3 && (b[0] & 0xFF) == 0xFF && (b[1] & 0xFF) == 0xD8 && (b[2] & 0xFF) == 0xFF)
		{
			return true;
		}
		return n >= 12 && b[0] == 'R' && b[1] == 'I' && b[2] == 'F' && b[3] == 'F'
			&& b[8] == 'W' && b[9] == 'E' && b[10] == 'B' && b[11] == 'P';
	}

	/** Decodes and scales to side x side (center-cropped to square). Null when the bytes fail any guard. */
	public static Bitmap decodeCanvas(byte[] bytes, int side)
	{
		if (bytes == null || bytes.length > MAX_BYTES || !isAllowedFormat(bytes))
		{
			return null;
		}
		BitmapFactory.Options bounds = new BitmapFactory.Options();
		bounds.inJustDecodeBounds = true;
		try
		{
			BitmapFactory.decodeByteArray(bytes, 0, bytes.length, bounds);
		}
		catch (OutOfMemoryError e)
		{
			// Allocates no pixels, but still buffers on a heap that may already be exhausted.
			return null;
		}
		if (!dimensionsAllowed(bounds.outWidth, bounds.outHeight))
		{
			return null;
		}
		BitmapFactory.Options opts = new BitmapFactory.Options();
		// No EXIF orientation: icons are game-rendered art, not camera photos. Decoded on the main thread with the
		// ShortcutManager call it feeds; validation bounds the input and sampling bounds the decode.
		opts.inSampleSize = sampleSize(bounds.outWidth, bounds.outHeight, side);
		opts.inPreferredConfig = Bitmap.Config.ARGB_8888;
		Bitmap decoded;
		Bitmap square;
		Bitmap out;
		// The guards bound the input, not the heap left: an allowed image can still exhaust a low-memory device.
		try
		{
			decoded = BitmapFactory.decodeByteArray(bytes, 0, bytes.length, opts);
			if (decoded == null)
			{
				return null;
			}
			int sq = Math.min(decoded.getWidth(), decoded.getHeight());
			square = Bitmap.createBitmap(decoded, (decoded.getWidth() - sq) / 2, (decoded.getHeight() - sq) / 2, sq, sq);
			out = Bitmap.createScaledBitmap(square, side, side, true);
		}
		catch (OutOfMemoryError e)
		{
			return null;
		}
		// createBitmap/createScaledBitmap may return their input unchanged; never recycle the bitmap being returned.
		if (square != decoded && square != out)
		{
			square.recycle();
		}
		if (out != decoded)
		{
			decoded.recycle();
		}
		return out;
	}
}
