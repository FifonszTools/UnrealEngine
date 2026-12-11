// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Collections.Generic;

namespace EpicGames.Localization;

/// <summary>A source text of a manifest and the texts gathered with it, in one namespace (see FManifestEntry).</summary>
public sealed class ManifestEntry
{
	/// <summary>The namespace, joined to the namespaces it's nested in (see InternationalizationManifest.NamespaceDelimiter).</summary>
	public string Namespace { get; init; } = "";

	/// <summary>The source text.</summary>
	public LocItem Source { get; init; } = new("", null);

	/// <summary>The texts gathered with this source.</summary>
	public List<ManifestContext> Contexts { get; } = [];
}
