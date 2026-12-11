// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Collections.Generic;
using System.IO;
using System.Text.Json.Nodes;
using EpicGames.Core;
using JsonObject = System.Text.Json.Nodes.JsonObject;

namespace EpicGames.Localization;

/// <summary>
/// The Sites of the texts of a manifest, read from the Sites section of its localization record file (&lt;Target&gt;.locrecord) as
/// UE::GatherText::FTextSites::Load reads it (see GatherTextLocRecord.h for the format). Read-only: the file is written by the localization commandlets.
/// </summary>
public sealed class TextSites
{
	/// <summary>The only format version read: any other may mean something this reader can't know.</summary>
	public const int FormatVersion = 1;

	/// <summary>The texts of each Site.</summary>
	public IReadOnlyDictionary<TextSite, HashSet<ManifestTextId>> Sites { get; private init; } = new Dictionary<TextSite, HashSet<ManifestTextId>>();

	/// <summary>Reads the Sites of a localization record file. A file without a Sites section has none.</summary>
	/// <param name="LocRecordFile">The localization record file.</param>
	/// <returns>Its Sites.</returns>
	/// <exception cref="InvalidDataException">The file isn't one that FTextSites::Load would read.</exception>
	public static TextSites Load(FileReference LocRecordFile)
	{
		if (JsonNode.Parse(FileReference.ReadAllText(LocRecordFile)) is not JsonObject Root)
		{
			throw new InvalidDataException($"'{LocRecordFile}' isn't a JSON object.");
		}
		if (Root["FormatVersion"] is not JsonValue FormatVersionValue || !FormatVersionValue.TryGetValue(out int FileFormatVersion) || FileFormatVersion != FormatVersion)
		{
			throw new InvalidDataException($"'{LocRecordFile}' isn't format version {FormatVersion}.");
		}

		Dictionary<TextSite, HashSet<ManifestTextId>> Sites = [];
		if (Root["Sites"] is JsonObject SitesObject)
		{
			ReadSites(SitesObject["Packages"], bIsPackage: true, Sites, LocRecordFile);
			ReadSites(SitesObject["Files"], bIsPackage: false, Sites, LocRecordFile);
		}
		return new TextSites { Sites = Sites };
	}

	/// <summary>Reads the Sites of one type, adding their texts to the Sites read so far.</summary>
	/// <param name="SitesNode">The array of Sites, or null when there are none of this type.</param>
	/// <param name="bIsPackage">Whether they're packages, rather than files.</param>
	/// <param name="Sites">The Sites read so far.</param>
	/// <param name="LocRecordFile">The localization record file, for the errors.</param>
	/// <exception cref="InvalidDataException">A Site isn't valid.</exception>
	private static void ReadSites(JsonNode SitesNode, bool bIsPackage, Dictionary<TextSite, HashSet<ManifestTextId>> Sites, FileReference LocRecordFile)
	{
		if (SitesNode == null)
		{
			return;
		}
		if (SitesNode is not JsonArray SitesArray)
		{
			throw new InvalidDataException($"'{LocRecordFile}' has an invalid Site.");
		}

		foreach (JsonNode SiteNode in SitesArray)
		{
			if (SiteNode is not JsonObject SiteObject || GetString(SiteObject, "Path") is not string Path || Path.Length == 0 || SiteObject["TextIds"] is not JsonArray TextIdsArray)
			{
				throw new InvalidDataException($"'{LocRecordFile}' has an invalid Site.");
			}

			TextSite Site = bIsPackage
				? new TextSite { Type = TextSite.SiteType.Package, Path = Path, ExternalPath = GetString(SiteObject, "ExternalPath") ?? "", ObjectPath = GetString(SiteObject, "ObjectPath") ?? "" }
				: new TextSite { Type = SiteObject["Unresolved"] is JsonValue UnresolvedValue && UnresolvedValue.TryGetValue(out bool bIsUnresolved) && bIsUnresolved ? TextSite.SiteType.UnresolvedFile : TextSite.SiteType.File, Path = Path };

			if (!Sites.TryGetValue(Site, out HashSet<ManifestTextId> TextIds))
			{
				TextIds = [];
				Sites.Add(Site, TextIds);
			}
			foreach (JsonNode TextIdNode in TextIdsArray)
			{
				if (TextIdNode is not JsonObject TextIdObject || GetString(TextIdObject, "Namespace") is not string Namespace || GetString(TextIdObject, "Key") is not string Key)
				{
					throw new InvalidDataException($"'{LocRecordFile}' has an invalid Site.");
				}
				TextIds.Add(new ManifestTextId(Namespace, Key, TextIdObject["KeyMetadata"] as JsonObject));
			}
		}
	}

	/// <summary>A string property of an object.</summary>
	/// <param name="ParentObject">The object.</param>
	/// <param name="PropertyName">Name of the property.</param>
	/// <returns>Its value, or null if the object has no such string property.</returns>
	private static string GetString(JsonObject ParentObject, string PropertyName)
		=> ParentObject[PropertyName] is JsonValue Value && Value.TryGetValue(out string StringValue) ? StringValue : null;
}
