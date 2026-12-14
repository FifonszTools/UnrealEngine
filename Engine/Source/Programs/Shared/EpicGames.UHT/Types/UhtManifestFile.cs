// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using EpicGames.Core;
using EpicGames.UHT.Utils;

namespace EpicGames.UHT.Types
{
	/// <summary>
	/// Source-generated serializer metadata for the manifest.  The reflection-based path spends
	/// a noticeable amount of serial startup time building JsonTypeInfo for the manifest graph.
	/// </summary>
	[JsonSerializable(typeof(UHTManifest))]
	internal sealed partial class UhtManifestJsonContext : JsonSerializerContext
	{
	}

	/// <summary>
	/// Represents the UHT manifest file
	/// </summary>
	/// <remarks>
	/// Construct a new manifest file
	/// </remarks>
	/// <param name="session">Current session</param>
	/// <param name="filePath">Path of the file</param>
	public class UhtManifestFile(UhtSession session, string filePath) : UhtSourceFile(session, filePath)
	{
		/// <summary>
		/// Force the serializer metadata for the manifest to be configured.  Even source-generated
		/// contexts configure their JsonTypeInfo graph lazily on first use, which costs a
		/// noticeable amount of time on the critical path; hosts can call this on a background
		/// task during startup so the metadata is ready before the manifest is read.
		/// </summary>
		public static void WarmSerializerMetadata()
		{
			_ = UhtManifestJsonContext.Default.UHTManifest;
		}

		/// <summary>
		/// Reads a manifest from its UTF-8 JSON with the source-generated serializer metadata, which is faster than reflection
		/// </summary>
		/// <param name="json">Contents of a manifest file</param>
		/// <returns>The manifest, or null if the JSON is a null literal</returns>
		/// <exception cref="JsonException">Thrown if the JSON isn't a valid manifest</exception>
		/// <remarks>
		/// Skips a UTF-8 byte order mark, which the JSON reader rejects. Rider writes one at the start of the manifests it passes to
		/// UHT, and no JSON text can start with its first byte.
		/// </remarks>
		public static UHTManifest? Deserialize(ReadOnlySpan<byte> json) => JsonSerializer.Deserialize(
			json.StartsWith(Encoding.UTF8.Preamble) ? json[Encoding.UTF8.Preamble.Length..] : json,
			UhtManifestJsonContext.Default.UHTManifest);

		/// <summary>
		/// Loaded manifest from the json manifest file
		/// </summary>
		public UHTManifest? Manifest { get; set; } = null;

		/// <inheritdoc/>
		public override void Read()
		{
			base.Read();
			// Span overload also avoids materializing the multi-megabyte manifest as a string
			Manifest = JsonSerializer.Deserialize(Data.Span, UhtManifestJsonContext.Default.UHTManifest);
		}

		/// <inheritdoc/>
		public override void Resolve(UhtResolvePhase resolvePhase)
		{
		}
	}
}
