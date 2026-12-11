// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Collections.Generic;
using System.IO;
using System.Text.Json.Nodes;
using EpicGames.Core;
using JsonObject = System.Text.Json.Nodes.JsonObject;

namespace EpicGames.Localization;

/// <summary>
/// The texts of a localization manifest (&lt;Target&gt;.manifest), as FInternationalizationManifest has them, read from the JSON manifest
/// as FJsonInternationalizationManifestSerializer reads it. Read-only: the manifest is written by the localization commandlets.
/// </summary>
public sealed class InternationalizationManifest
{
	/// <summary>The latest format version (see FInternationalizationManifest::EFormatVersion); a newer manifest isn't read.</summary>
	public const int LatestFormatVersion = 1;

	/// <summary>Joins a namespace to the namespace it's nested in (see FJsonInternationalizationManifestSerializer::NAMESPACE_DELIMITER).</summary>
	public const string NamespaceDelimiter = ".";

	/// <summary>The format version of the manifest.</summary>
	public int FormatVersion { get; private init; }

	/// <summary>The entries, in the order of the manifest.</summary>
	public IReadOnlyList<ManifestEntry> Entries { get; private init; } = [];

	/// <summary>Every text of the manifest with its entry, keyed by what identifies it (see FManifestEntry::FindContext).</summary>
	/// <returns>The texts by identifier. A duplicated identifier keeps its first text.</returns>
	public Dictionary<ManifestTextId, (ManifestEntry Entry, ManifestContext Context)> GetContextsById()
	{
		Dictionary<ManifestTextId, (ManifestEntry Entry, ManifestContext Context)> Contexts = [];
		foreach (ManifestEntry Entry in Entries)
		{
			foreach (ManifestContext Context in Entry.Contexts)
			{
				Contexts.TryAdd(new ManifestTextId(Entry.Namespace, Context.Key, Context.KeyMetadata), (Entry, Context));
			}
		}
		return Contexts;
	}

	/// <summary>Reads a manifest (see FJsonInternationalizationManifestSerializer::DeserializeManifest).</summary>
	/// <param name="ManifestFile">The manifest.</param>
	/// <returns>Its texts.</returns>
	/// <exception cref="InvalidDataException">The file isn't a manifest that the manifest serializer would load.</exception>
	public static InternationalizationManifest Load(FileReference ManifestFile)
	{
		if (JsonNode.Parse(FileReference.ReadAllText(ManifestFile)) is not JsonObject Root)
		{
			throw new InvalidDataException($"'{ManifestFile}' isn't a JSON object.");
		}

		int FormatVersion = Root["FormatVersion"] is JsonValue FormatVersionValue && FormatVersionValue.TryGetValue(out int Version) ? Version : 0;
		if (FormatVersion > LatestFormatVersion)
		{
			throw new InvalidDataException($"'{ManifestFile}' is format version {FormatVersion}, newer than {LatestFormatVersion}.");
		}

		List<ManifestEntry> Entries = [];
		ReadNamespace(Root, "", Entries, ManifestFile);
		return new InternationalizationManifest { FormatVersion = FormatVersion, Entries = Entries };
	}

	/// <summary>Reads a namespace object and the namespaces nested in it (see FJsonInternationalizationManifestSerializer::JsonObjToManifest).</summary>
	/// <param name="NamespaceObject">The namespace object.</param>
	/// <param name="ParentNamespace">The namespace it's nested in, empty for the root.</param>
	/// <param name="Entries">The entries to add its entries to.</param>
	/// <param name="ManifestFile">The manifest, for the errors.</param>
	/// <exception cref="InvalidDataException">The namespace isn't valid.</exception>
	private static void ReadNamespace(JsonObject NamespaceObject, string ParentNamespace, List<ManifestEntry> Entries, FileReference ManifestFile)
	{
		if (GetString(NamespaceObject, "Namespace") is not string Namespace)
		{
			throw new InvalidDataException($"'{ManifestFile}' has a namespace without a name.");
		}
		string AccumulatedNamespace = ParentNamespace.Length > 0 ? $"{ParentNamespace}{NamespaceDelimiter}{Namespace}" : Namespace;

		foreach (JsonNode ChildNode in NamespaceObject["Children"] as JsonArray ?? new JsonArray())
		{
			if (ChildNode is not JsonObject Child)
			{
				throw new InvalidDataException($"'{ManifestFile}' has an invalid entry in namespace '{AccumulatedNamespace}'.");
			}
			Entries.Add(ReadEntry(Child, AccumulatedNamespace, ManifestFile));
		}

		foreach (JsonNode SubnamespaceNode in NamespaceObject["Subnamespaces"] as JsonArray ?? new JsonArray())
		{
			if (SubnamespaceNode is not JsonObject Subnamespace)
			{
				throw new InvalidDataException($"'{ManifestFile}' has an invalid namespace in namespace '{AccumulatedNamespace}'.");
			}
			ReadNamespace(Subnamespace, AccumulatedNamespace, Entries, ManifestFile);
		}
	}

	/// <summary>Reads an entry: its source and its texts.</summary>
	/// <param name="EntryObject">The entry object.</param>
	/// <param name="Namespace">Its namespace.</param>
	/// <param name="ManifestFile">The manifest, for the errors.</param>
	/// <returns>The entry.</returns>
	/// <exception cref="InvalidDataException">The entry isn't valid.</exception>
	private static ManifestEntry ReadEntry(JsonObject EntryObject, string Namespace, FileReference ManifestFile)
	{
		LocItem Source;
		if (EntryObject["Source"] is JsonObject SourceObject)
		{
			if (GetString(SourceObject, "Text") is not string SourceText)
			{
				throw new InvalidDataException($"'{ManifestFile}' has an entry without a source text in namespace '{Namespace}'.");
			}
			// The source metadata is mixed in with the source text
			JsonObject SourceMetadata = null;
			if (SourceObject.Count > 1)
			{
				SourceMetadata = (JsonObject)SourceObject.DeepClone();
				SourceMetadata.Remove("Text");
			}
			Source = new LocItem(SourceText, SourceMetadata);
		}
		else if (GetString(EntryObject, "DefaultText") is string DefaultText)
		{
			Source = new LocItem(DefaultText, null);
		}
		else
		{
			throw new InvalidDataException($"'{ManifestFile}' has an entry without a source in namespace '{Namespace}'.");
		}

		if (EntryObject["Keys"] is not JsonArray Keys)
		{
			throw new InvalidDataException($"'{ManifestFile}' has an entry without keys in namespace '{Namespace}'.");
		}

		ManifestEntry Entry = new() { Namespace = Namespace, Source = Source };
		foreach (JsonNode KeyNode in Keys)
		{
			if (KeyNode is not JsonObject KeyObject || GetString(KeyObject, "Key") is not string Key)
			{
				throw new InvalidDataException($"'{ManifestFile}' has a text without a key in namespace '{Namespace}'.");
			}
			JsonObject Metadata = KeyObject["MetaData"] as JsonObject;
			Entry.Contexts.Add(new ManifestContext
			{
				Key = Key,
				SourceLocation = GetString(KeyObject, "Path") ?? "",
				DevNotes = GetString(KeyObject, "DevNotes") ?? "",
				IsOptional = KeyObject["Optional"] is JsonValue OptionalValue && OptionalValue.TryGetValue(out bool bIsOptional) && bIsOptional,
				InfoMetadata = Metadata?["Info"] as JsonObject,
				KeyMetadata = Metadata?["Key"] as JsonObject,
			});
		}
		return Entry;
	}

	/// <summary>A string property of an object.</summary>
	/// <param name="ParentObject">The object.</param>
	/// <param name="PropertyName">Name of the property.</param>
	/// <returns>Its value, or null if the object has no such string property.</returns>
	private static string GetString(JsonObject ParentObject, string PropertyName)
		=> ParentObject[PropertyName] is JsonValue Value && Value.TryGetValue(out string StringValue) ? StringValue : null;
}
