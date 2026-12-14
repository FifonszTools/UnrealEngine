// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

package com.epicgames.unreal.appshortcuts;

import android.content.Context;
import android.content.SharedPreferences;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.security.SecureRandom;

/**
 * State that must survive process death: the pin machine snapshot, the results outbox, and the per-install launch
 * token. commit() rather than apply(): the process may be killed right after a resolution, and a result that was only
 * queued for writing would be lost. commit() only fails on a full or read-only disk: a result lost then is settled by
 * the native stale sweep from OS state, and a lost token only affects attribution of launches from this session's shortcuts.
 *
 * <p>The outbox is the single source of truth for results: every resolution lands here before native code is told.
 * Each result is numbered, and stays until native code acknowledges it after saving its own store, so nothing is
 * lost if the engine isn't running, is paused, or dies mid hand-off.
 */
public final class PendingStore
{
	static final String PREFS = "com.epicgames.unreal.appshortcuts";
	static final String KEY_MACHINE = "machine";
	static final String KEY_OUTBOX = "outbox";
	static final String KEY_TOKEN = "token";
	static final String KEY_SEQ = "seq";
	/**
	 * Bounds growth if the engine never drains (e.g. the plugin is disabled in a later build). A running engine polls at
	 * least once a minute; a request whose result is dropped here is settled from OS state by the native stale sweep.
	 */
	static final int MAX_OUTBOX = 64;

	private static PendingStore instance;
	private final SharedPreferences prefs;

	public static synchronized PendingStore get(Context context)
	{
		if (instance == null)
		{
			instance = new PendingStore(context.getApplicationContext().getSharedPreferences(PREFS, Context.MODE_PRIVATE));
		}
		return instance;
	}

	private PendingStore(SharedPreferences prefs)
	{
		this.prefs = prefs;
	}

	public synchronized JSONObject loadMachine()
	{
		String text = prefs.getString(KEY_MACHINE, null);
		if (text == null)
		{
			return null;
		}
		try
		{
			return new JSONObject(text);
		}
		catch (JSONException e)
		{
			return null;
		}
	}

	public synchronized void saveMachine(JSONObject snapshot)
	{
		prefs.edit().putString(KEY_MACHINE, snapshot.toString()).commit();
	}

	public synchronized void appendResult(JSONObject result)
	{
		withResult(prefs.edit(), result).commit();
	}

	/** The machine state that produced a result is committed with it, so a restart can't resolve the request again. */
	public synchronized void appendResultAndSaveMachine(JSONObject result, JSONObject snapshot)
	{
		withResult(prefs.edit(), result).putString(KEY_MACHINE, snapshot.toString()).commit();
	}

	/**
	 * Leaves the outbox untouched. @return {"Seq": highest number queued (0 if none), "Results": those numbered above
	 * afterSeq, oldest first}.
	 */
	public synchronized String peekResults(long afterSeq)
	{
		JSONArray outbox = readOutbox();
		long last = prefs.getLong(KEY_SEQ, 0);
		// Behind what native code already applied means these preferences were reset without its store: all queued is new.
		boolean reset = last < afterSeq;
		last = Math.max(last, afterSeq);
		boolean renumbered = false;
		for (int i = 0; i < outbox.length(); i++)
		{
			JSONObject result = outbox.optJSONObject(i);
			// Unnumbered results were queued by a build before numbering; they haven't been delivered either.
			if (result != null && (reset || !result.has("Seq")))
			{
				putSeq(result, ++last);
				renumbered = true;
			}
		}
		if (reset || renumbered)
		{
			prefs.edit().putString(KEY_OUTBOX, outbox.toString()).putLong(KEY_SEQ, last).commit();
		}
		JSONArray fresh = new JSONArray();
		long highest = 0;
		for (int i = 0; i < outbox.length(); i++)
		{
			JSONObject result = outbox.optJSONObject(i);
			long seq = result == null ? 0 : result.optLong("Seq", 0);
			highest = Math.max(highest, seq);
			if (seq > afterSeq)
			{
				fresh.put(result);
			}
		}
		JSONObject peeked = new JSONObject();
		try
		{
			peeked.put("Seq", highest);
			peeked.put("Results", fresh);
		}
		catch (JSONException ignored)
		{
		}
		return peeked.toString();
	}

	/** Drops results numbered throughSeq or lower: native code has saved what they changed. */
	public synchronized void ackResults(long throughSeq)
	{
		JSONArray outbox = readOutbox();
		JSONArray kept = new JSONArray();
		for (int i = 0; i < outbox.length(); i++)
		{
			JSONObject result = outbox.optJSONObject(i);
			if (result != null && result.optLong("Seq", 0) > throughSeq)
			{
				kept.put(result);
			}
		}
		if (kept.length() != outbox.length())
		{
			prefs.edit().putString(KEY_OUTBOX, kept.toString()).commit();
		}
	}

	/** Random per install, so another app firing our exported launcher activity with forged extras isn't counted. */
	public synchronized String token()
	{
		String token = prefs.getString(KEY_TOKEN, null);
		if (token == null || token.length() != 32)
		{
			byte[] bytes = new byte[16];
			new SecureRandom().nextBytes(bytes);
			StringBuilder sb = new StringBuilder(32);
			for (byte b : bytes)
			{
				sb.append(String.format(java.util.Locale.ROOT, "%02x", b));
			}
			token = sb.toString();
			prefs.edit().putString(KEY_TOKEN, token).commit();
		}
		return token;
	}

	/** Numbers the result in the same commit that queues it, so a number is never reused. */
	private SharedPreferences.Editor withResult(SharedPreferences.Editor edit, JSONObject result)
	{
		long seq = prefs.getLong(KEY_SEQ, 0) + 1;
		putSeq(result, seq);
		return edit.putString(KEY_OUTBOX, outboxWith(result)).putLong(KEY_SEQ, seq);
	}

	private static void putSeq(JSONObject result, long seq)
	{
		if (result == null)
		{
			return;
		}
		try
		{
			result.put("Seq", seq);
		}
		catch (JSONException ignored)
		{
		}
	}

	private String outboxWith(JSONObject result)
	{
		JSONArray outbox = readOutbox();
		outbox.put(result);
		JSONArray bounded = outbox;
		if (outbox.length() > MAX_OUTBOX)
		{
			bounded = new JSONArray();
			for (int i = outbox.length() - MAX_OUTBOX; i < outbox.length(); i++)
			{
				bounded.put(outbox.opt(i));
			}
		}
		return bounded.toString();
	}

	private JSONArray readOutbox()
	{
		String text = prefs.getString(KEY_OUTBOX, null);
		if (text != null)
		{
			try
			{
				return new JSONArray(text);
			}
			catch (JSONException ignored)
			{
			}
		}
		return new JSONArray();
	}

	/** Field names match FAppShortcutResult; outcome and placement as C++ enum names. */
	public static JSONObject resultJson(String id, PinOutcome outcome, String placement, long latencyMs,
		boolean correction, boolean afterRestart, String detail)
	{
		JSONObject json = new JSONObject();
		try
		{
			json.put("Id", id);
			json.put("Outcome", outcome.wireName);
			json.put("Placement", placement);
			json.put("LatencyMs", latencyMs);
			json.put("bCorrection", correction);
			json.put("bAfterRestart", afterRestart);
			json.put("Detail", detail == null ? "" : detail);
		}
		catch (JSONException ignored)
		{
		}
		return json;
	}
}
