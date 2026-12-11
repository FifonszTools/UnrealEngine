// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;

namespace EpicGames.Localization;

/// <summary>
/// The package or file that a gather step gathered a text from (see UE::GatherText::FTextSite). Its type and paths identify it, and the paths
/// compare case-insensitively, as packages and files are found; the object path isn't part of its identity, as the external package gives it.
/// </summary>
public sealed class TextSite : IEquatable<TextSite>
{
	/// <summary>What a Site is (see FTextSite::EType).</summary>
	public enum SiteType
	{
		/// <summary>An asset: Path is the long package name of its outermost package, and ExternalPath that of its external package, if it has one.</summary>
		Package,

		/// <summary>A source, ini or Verse file: Path is the file path as the gather step wrote it (relative to its GatheredSourceBasePath).</summary>
		File,

		/// <summary>A file path that couldn't be resolved, eg a string table imported from a file: Path is the path as written.</summary>
		UnresolvedFile,
	}

	/// <summary>What the Site is.</summary>
	public SiteType Type { get; init; }

	/// <summary>The path of the package or file.</summary>
	public string Path { get; init; } = "";

	/// <summary>For a package, the path of its external package, or empty when it has none.</summary>
	public string ExternalPath { get; init; } = "";

	/// <summary>For an external package, the path of its object, or empty when it isn't known. Not part of the Site's identity.</summary>
	public string ObjectPath { get; init; } = "";

	/// <inheritdoc/>
	public bool Equals(TextSite Other)
		=> Other != null
			&& Type == Other.Type
			&& String.Equals(Path, Other.Path, StringComparison.OrdinalIgnoreCase)
			&& String.Equals(ExternalPath, Other.ExternalPath, StringComparison.OrdinalIgnoreCase);

	/// <inheritdoc/>
	public override bool Equals(object Other)
		=> Equals(Other as TextSite);

	/// <inheritdoc/>
	public override int GetHashCode()
		=> HashCode.Combine(Type, StringComparer.OrdinalIgnoreCase.GetHashCode(Path), StringComparer.OrdinalIgnoreCase.GetHashCode(ExternalPath));

	/// <inheritdoc/>
	public override string ToString()
		=> ExternalPath.Length > 0 ? $"{Type} {Path} ({ExternalPath})" : $"{Type} {Path}";
}
