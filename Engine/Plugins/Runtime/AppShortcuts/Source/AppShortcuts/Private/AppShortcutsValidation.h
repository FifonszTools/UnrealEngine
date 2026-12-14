// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AppShortcutsTypes.h"

// Mirrored by LinkPolicy.java / ShortcutIds.java; keep the rules identical.
namespace UE::AppShortcuts
{
	inline constexpr int32 MaxIdLength = 64;
	inline constexpr int32 MaxLinkLength = 2048;
	inline constexpr int32 MaxLabelLength = 64;
	inline constexpr int32 MaxResourceNameLength = 128;
	inline constexpr int64 MaxImageBytes = 20 * 1024 * 1024;

	/**
	 * 1-64 chars of [a-z0-9._-], not ending in ".lp". Safe as a file name, an OS shortcut id suffix and a JSON key.
	 * Lowercase only: OS ids are case-sensitive but FString comparison isn't, so two casings must never both exist.
	 */
	bool IsValidId(FStringView Id);

	/** The canonical form callers' ids are matched in; any casing a caller passes refers to the same shortcut. */
	FString NormalizeId(const FString& Id);

	/**
	 * <= 2048 chars, no whitespace or control chars, has a URI scheme, and starts (case-insensitively) with one of Prefixes.
	 * A prefix ending in a bare host ("https://a.com") only matches when the link continues with '/', '?', '#' or ends,
	 * so "https://a.com.evil.net" can't ride on it. Links a URI parser would rewrite are refused: dot segments or
	 * "%2e", "%2f", "%5c" in the path, or '\' anywhere, so a prefix can't be escaped with "/play/../". Empty Prefixes rejects everything.
	 */
	bool IsAllowedLink(FStringView Link, TConstArrayView<FString> Prefixes);

	/** Empty, an Android resource name ([A-Za-z0-9_]), an iOS asset name ([A-Za-z0-9_.-]) or "sf:<symbol>". */
	bool IsValidResourceName(FStringView Name);

	/** Empty, or <= 20 MB starting with PNG/JPEG/WebP magic. Pixel-count limits are enforced by the decoder (Java). */
	bool IsAllowedImage(TConstArrayView<uint8> Bytes);

	/** Non-empty after trimming, <= 64 chars, no control characters. Empty LongLabel is allowed by the caller. */
	bool IsValidLabel(const FString& Label);

	/** @return empty when valid, else a short machine-friendly reason for FAppShortcutResult::Detail. */
	FString ValidateRequest(const FAppShortcutRequest& Request, TConstArrayView<FString> AllowedPrefixes);

	FString GenerateId();
}
