// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Linq;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace EpicGames.Localization;

/// <summary>Compares localization metadata, as FLocMetadataObject does.</summary>
public static class LocMetadata
{
	/// <summary>
	/// A value whose name starts with this is compared by name only, unless the comparison is exact (see FLocMetadataObject::COMPARISON_MODIFIER_PREFIX).
	/// </summary>
	public const string ComparisonModifierPrefix = "*";

	/// <summary>
	/// A string that two metadata objects have the same of when they're equal: as FLocMetadataObject::operator== compares them, or with
	/// <paramref name="bExactMatch"/>, as FLocMetadataObject::IsExactMatch does. Like FString, names and string values compare
	/// case-insensitively, and like FLocMetadataValueArray, arrays compare whatever the order of their values.
	/// </summary>
	/// <param name="Metadata">The metadata, or null for none.</param>
	/// <param name="bExactMatch">Whether the values whose names start with the comparison modifier are compared too.</param>
	/// <returns>The metadata as JSON in a canonical form, or "null" for none.</returns>
	public static string ToComparableString(JsonObject Metadata, bool bExactMatch)
		=> ToComparableString((JsonNode)Metadata, bExactMatch);

	/// <summary>A metadata value as JSON in a canonical form (see the public overload).</summary>
	/// <param name="Node">The value, or null for none.</param>
	/// <param name="bExactMatch">Whether the values whose names start with the comparison modifier are compared too.</param>
	/// <returns>The value as JSON, or "null" for none.</returns>
	private static string ToComparableString(JsonNode Node, bool bExactMatch)
	{
		switch (Node)
		{
			case null:
				return "null";
			case JsonObject ObjectNode:
				return $"{{{String.Join(",", ObjectNode
					.Select(Property => $"{JsonSerializer.Serialize(Property.Key.ToUpperInvariant())}:{ToComparableValue(Property.Key, Property.Value, bExactMatch)}")
					.Order(StringComparer.Ordinal))}}}";
			case JsonArray ArrayNode:
				return $"[{String.Join(",", ArrayNode.Select(Element => ToComparableString(Element, bExactMatch)).Order(StringComparer.Ordinal))}]";
			case JsonValue ValueNode when ValueNode.TryGetValue(out string StringValue):
				return JsonSerializer.Serialize(StringValue.ToUpperInvariant());
			default:
				return Node.ToJsonString();
		}
	}

	/// <summary>A property's value as JSON, or a placeholder when only its name is compared.</summary>
	/// <param name="Name">Name of the property.</param>
	/// <param name="Value">Its value.</param>
	/// <param name="bExactMatch">Whether the values whose names start with the comparison modifier are compared too.</param>
	/// <returns>The value as JSON, or "*" when its name starts with the comparison modifier and the comparison isn't exact.</returns>
	private static string ToComparableValue(string Name, JsonNode Value, bool bExactMatch)
		=> !bExactMatch && Name.StartsWith(ComparisonModifierPrefix, StringComparison.Ordinal) ? "*" : ToComparableString(Value, bExactMatch);
}
