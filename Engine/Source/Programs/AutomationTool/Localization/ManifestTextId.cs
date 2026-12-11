// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Text.Json.Nodes;

namespace EpicGames.Localization;

/// <summary>
/// What identifies a text of a manifest, as the manifest finds a context (see FManifestEntry::FindContext and UE::GatherText::FManifestTextId):
/// its namespace and key, which compare case-sensitively, and its key metadata, which compares as FLocMetadataObject::operator== does.
/// </summary>
public sealed class ManifestTextId : IEquatable<ManifestTextId>
{
	/// <summary>The namespace of the text.</summary>
	public string Namespace { get; }

	/// <summary>The key of the text.</summary>
	public string Key { get; }

	/// <summary>The key metadata of the text, or null when it has none.</summary>
	public JsonObject KeyMetadata { get; }

	/// <summary>The key metadata in the form it's compared in (see LocMetadata.ToComparableString).</summary>
	private readonly string ComparableKeyMetadata;

	/// <summary>Makes the identifier of a text.</summary>
	/// <param name="Namespace">The namespace of the text.</param>
	/// <param name="Key">The key of the text.</param>
	/// <param name="KeyMetadata">The key metadata of the text, or null when it has none.</param>
	public ManifestTextId(string Namespace, string Key, JsonObject KeyMetadata)
	{
		this.Namespace = Namespace;
		this.Key = Key;
		this.KeyMetadata = KeyMetadata;
		ComparableKeyMetadata = LocMetadata.ToComparableString(KeyMetadata, bExactMatch: false);
	}

	/// <inheritdoc/>
	public bool Equals(ManifestTextId Other)
		=> Other != null
			&& String.Equals(Namespace, Other.Namespace, StringComparison.Ordinal)
			&& String.Equals(Key, Other.Key, StringComparison.Ordinal)
			&& String.Equals(ComparableKeyMetadata, Other.ComparableKeyMetadata, StringComparison.Ordinal);

	/// <inheritdoc/>
	public override bool Equals(object Other)
		=> Equals(Other as ManifestTextId);

	/// <inheritdoc/>
	public override int GetHashCode()
		=> HashCode.Combine(StringComparer.Ordinal.GetHashCode(Namespace), StringComparer.Ordinal.GetHashCode(Key));

	/// <inheritdoc/>
	public override string ToString()
		=> KeyMetadata == null ? $"{Namespace}, {Key}" : $"{Namespace}, {Key}, {KeyMetadata.ToJsonString()}";
}
