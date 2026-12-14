// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

package com.epicgames.unreal.appshortcuts;

import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;

/** Link allowlist matching. Mirrors UE::AppShortcuts::IsAllowedLink in C++; keep the rules identical. */
public final class LinkPolicy
{
	public static final int MAX_LINK_LENGTH = 2048;

	private LinkPolicy()
	{
	}

	/** Package-time config stores prefix lists space-separated: prefixes cannot contain whitespace. */
	public static List<String> parseList(String joined)
	{
		if (joined == null || joined.trim().isEmpty())
		{
			return Collections.emptyList();
		}
		List<String> out = new ArrayList<>();
		for (String part : joined.trim().split("\\s+"))
		{
			if (!part.isEmpty())
			{
				out.add(part);
			}
		}
		return Collections.unmodifiableList(out);
	}

	public static boolean isAllowed(String link, List<String> prefixes)
	{
		if (link == null || link.isEmpty() || link.length() > MAX_LINK_LENGTH || prefixes == null)
		{
			return false;
		}
		for (int i = 0; i < link.length(); i++)
		{
			char c = link.charAt(i);
			if (c <= 0x20 || c >= 0x7F)
			{
				return false;
			}
		}
		if (!hasScheme(link) || !isCanonical(link))
		{
			return false;
		}

		String lower = link.toLowerCase(Locale.ROOT);
		for (String prefix : prefixes)
		{
			if (prefix == null || prefix.isEmpty() || !lower.startsWith(prefix.toLowerCase(Locale.ROOT)))
			{
				continue;
			}
			// "https://host" with nothing after it must not match "https://host.evil.net".
			if (endsInBareHost(prefix) && link.length() > prefix.length())
			{
				char next = link.charAt(prefix.length());
				if (next != '/' && next != '?' && next != '#')
				{
					continue;
				}
			}
			return true;
		}
		return false;
	}

	/**
	 * Prefix matching is only sound on a canonical path: "/play/../account" would pass a "/play/" prefix and then be
	 * resolved elsewhere. Fails closed on a backslash anywhere, or a dot segment, encoded dot or encoded separator in
	 * the path, rather than normalizing.
	 */
	private static boolean isCanonical(String link)
	{
		if (link.indexOf('\\') >= 0)
		{
			return false;
		}
		int end = link.length();
		int query = link.indexOf('?');
		int fragment = link.indexOf('#');
		if (query >= 0)
		{
			end = query;
		}
		if (fragment >= 0 && fragment < end)
		{
			end = fragment;
		}
		String path = link.substring(0, end);
		// Path only: a query or fragment may legitimately carry an encoded URL ("?next=https%3A%2F%2F...").
		String lowerPath = path.toLowerCase(Locale.ROOT);
		if (lowerPath.contains("%2e") || lowerPath.contains("%2f") || lowerPath.contains("%5c"))
		{
			return false;
		}
		// Every segment after the scheme, so "game:../x" is caught as well as "game://a/../x".
		for (String segment : path.substring(path.indexOf(':') + 1).split("/", -1))
		{
			if (segment.equals(".") || segment.equals(".."))
			{
				return false;
			}
		}
		return true;
	}

	private static boolean hasScheme(String link)
	{
		int colon = link.indexOf(':');
		if (colon <= 0)
		{
			return false;
		}
		char first = link.charAt(0);
		if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z')))
		{
			return false;
		}
		for (int i = 1; i < colon; i++)
		{
			char c = link.charAt(i);
			boolean ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
				|| c == '+' || c == '.' || c == '-';
			if (!ok)
			{
				return false;
			}
		}
		return true;
	}

	private static boolean endsInBareHost(String prefix)
	{
		int schemeEnd = prefix.indexOf("://");
		// "game://" has no host at all, so there is nothing to confuse.
		if (schemeEnd < 0 || prefix.length() <= schemeEnd + 3)
		{
			return false;
		}
		for (int i = schemeEnd + 3; i < prefix.length(); i++)
		{
			// A path, query or fragment already ends the host, so whatever follows the prefix is free-form.
			char c = prefix.charAt(i);
			if (c == '/' || c == '?' || c == '#')
			{
				return false;
			}
		}
		return true;
	}
}
