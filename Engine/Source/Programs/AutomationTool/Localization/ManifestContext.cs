// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Text.Json.Nodes;

namespace EpicGames.Localization;

/// <summary>A text of a manifest entry: its key, where it was gathered, and its metadata (see FManifestContext).</summary>
public sealed class ManifestContext
{
	/// <summary>The key of the text in its namespace.</summary>
	public string Key { get; init; } = "";

	/// <summary>The one source location the manifest keeps for the text (the first one gathered).</summary>
	public string SourceLocation { get; init; } = "";

	/// <summary>Notes for the translators.</summary>
	public string DevNotes { get; init; } = "";

	/// <summary>Whether the text is optional.</summary>
	public bool IsOptional { get; init; }

	/// <summary>Metadata that describes the text, or null when it has none.</summary>
	public JsonObject InfoMetadata { get; init; }

	/// <summary>Metadata that identifies the text with its namespace and key (see ManifestTextId), or null when it has none.</summary>
	public JsonObject KeyMetadata { get; init; }
}
