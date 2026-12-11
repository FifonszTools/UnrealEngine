// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Text.Json.Nodes;

namespace EpicGames.Localization;

/// <summary>A source text and its metadata (see FLocItem).</summary>
/// <param name="Text">The text.</param>
/// <param name="Metadata">Its metadata, or null when it has none.</param>
public sealed record LocItem(string Text, JsonObject Metadata)
{
	/// <summary>Whether both have the same text and the same metadata, every value included (see FLocItem::IsExactMatch).</summary>
	/// <param name="Other">The other item.</param>
	/// <returns>True if they match exactly.</returns>
	public bool IsExactMatch(LocItem Other)
		=> String.Equals(Text, Other.Text, StringComparison.Ordinal)
			&& LocMetadata.ToComparableString(Metadata, bExactMatch: true) == LocMetadata.ToComparableString(Other.Metadata, bExactMatch: true);
}
