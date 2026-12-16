// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using EpicGames.Serialization;
using System;
using System.Collections.Generic;

namespace AutomationScripts.Oplog
{
#nullable enable
	/// <summary>A logical Stage projection from a selected ShaderLibrary op, not a cooked file.</summary>
	public sealed class ShaderLibraryStageView
	{
		public string Name { get; init; } = string.Empty;
		public string Destination { get; init; } = string.Empty;
		public int ChunkId { get; init; }
	}

	/// <summary>Reads current ShaderLibrary op metadata through the existing oplog prefix reader.</summary>
	[OplogEntry("ShaderLibraryOplogEntry")]
	public sealed class ShaderLibraryOplogEntry : OplogEntry
	{
		// Same value as MetadataVersion in ZenShaderLibrary.cpp.
		private const int MetadataVersion = 2;
		private string _key = string.Empty;
		public string Library { get; private set; } = string.Empty;
		public string Format { get; private set; } = string.Empty;
		/// <summary>Why the op cannot be used; null when it can. Complete after ReadMetadata. An op that no index lists is not judged by it.</summary>
		public string? MetadataError { get; private set; }
		private EpicGames.Core.IoHash? _metadataHash;
		private string _baseOplogURL = string.Empty;
		public IReadOnlyList<ShaderLibraryStageView> StageViews => _stageViews;
		private readonly List<ShaderLibraryStageView> _stageViews = new();

		public override string StartsWithKey() => "ShaderLibrary-";
		public override string GetKey() => _key;

		public override bool ParseData(CbField entryField, string BaseOplogURL)
		{
			_key = entryField["key"].AsString();
			if (!_key.StartsWith(StartsWithKey(), StringComparison.Ordinal))
			{
				throw new AutomationTool.AutomationException($"Invalid ShaderLibrary op key {_key}.");
			}
			int FieldCount = 0;
			foreach (CbField _ in entryField.AsObject())
			{
				++FieldCount;
			}
			// Only a genuinely key-only record retires this library.
			if (FieldCount == 1)
			{
				return false;
			}
			Library = entryField["library"].AsString();
			Format = entryField["format"].AsString();
			// An op that staging does not use is not judged: the error of its envelope is kept for an op that is.
			if (!string.Equals(entryField["type"].AsString(), "ShaderLibrary", StringComparison.Ordinal)
				|| entryField["version"].AsInt32() != 1
				|| string.IsNullOrEmpty(Library)
				|| string.IsNullOrEmpty(Format)
				|| !entryField["header"].IsAttachment())
			{
				MetadataError = $"ShaderLibrary op {_key} has an incompatible live envelope.";
				return true;
			}
			CbField metadataField = entryField["metadata"];
			if (!metadataField.IsAttachment())
			{
				MetadataError = $"ShaderLibrary op {_key} has no metadata attachment.";
				return true;
			}
			_metadataHash = metadataField.AsAttachment();
			_baseOplogURL = BaseOplogURL;
			return true;
		}

		/// <summary>Reads the Stage views of an op that staging uses from its metadata attachment.</summary>
		public void ReadMetadata()
		{
			if (_metadataHash == null)
			{
				return;
			}
			CbObject metadata = DownloadAttachment(_baseOplogURL, _metadataHash.Value);
			_metadataHash = null;
			if (metadata == CbObject.Empty)
			{
				throw new AutomationTool.AutomationException($"ShaderLibrary op {_key} has missing metadata.");
			}
			if (metadata["version"].AsInt32() != MetadataVersion
				|| !metadata["stages"].IsArray()
				|| !string.Equals(metadata["library"].AsString(), Library, StringComparison.Ordinal)
				|| !string.Equals(metadata["format"].AsString(), Format, StringComparison.Ordinal))
			{
				MetadataError = $"ShaderLibrary op {_key} has incompatible metadata.";
				return;
			}
			foreach (CbField stageField in metadata["stages"].AsArray())
			{
				CbObject stage = stageField.AsObject();
				string name = stage["name"].AsString();
				string destination = stage["destination"].AsString();
				string format = stage["format"].AsString();
				if (string.IsNullOrEmpty(name) || string.IsNullOrEmpty(destination) || string.IsNullOrEmpty(format)
					|| !name.EndsWith(".ushaderbytecode", StringComparison.OrdinalIgnoreCase))
				{
					MetadataError = $"ShaderLibrary op {_key} has an invalid Stage view.";
					_stageViews.Clear();
					return;
				}
				_stageViews.Add(new ShaderLibraryStageView
				{
					Name = name,
					Destination = destination,
					ChunkId = stage["chunk"].AsInt32(),
				});
			}
		}
	}

	/// <summary>Reads the op that lists the package libraries a project's shaders are published as, for one shader format.</summary>
	[OplogEntry("ShaderLibraryIndexOplogEntry")]
	public sealed class ShaderLibraryIndexOplogEntry : OplogEntry
	{
		// Same values as ZenShaderLibraryIndexOpType and ZenShaderLibraryIndexOpVersion in ZenShaderLibrary.h.
		private const string IndexOpType = "ShaderLibraryIndex";
		private const int IndexOpVersion = 3;
		private string _key = string.Empty;
		public string Format { get; private set; } = string.Empty;
		/// <summary>The op keys of the listed libraries.</summary>
		public IReadOnlyList<string> LibraryKeys => _libraryKeys;
		private readonly List<string> _libraryKeys = new();
		/// <summary>False when the cook stopped before it had published every listed library.</summary>
		public bool IsComplete { get; private set; }

		public override string StartsWithKey() => "ShaderLibraryIndex-";
		public override string GetKey() => _key;

		public override bool ParseData(CbField entryField, string BaseOplogURL)
		{
			_key = entryField["key"].AsString();
			int FieldCount = 0;
			foreach (CbField _ in entryField.AsObject())
			{
				++FieldCount;
			}
			// Only a genuinely key-only record retires the index.
			if (FieldCount == 1)
			{
				return false;
			}
			Format = entryField["format"].AsString();
			if (!string.Equals(entryField["type"].AsString(), IndexOpType, StringComparison.Ordinal)
				|| entryField["version"].AsInt32() != IndexOpVersion
				|| !entryField["keys"].IsArray()
				|| string.IsNullOrEmpty(Format))
			{
				throw new AutomationTool.AutomationException($"ShaderLibraryIndex op {_key} has an incompatible live envelope.");
			}
			foreach (CbField keyField in entryField["keys"].AsArray())
			{
				_libraryKeys.Add(keyField.AsString());
			}
			IsComplete = entryField["build"]["inputs"].AsHash() != EpicGames.Core.IoHash.Zero;
			return true;
		}
	}
#nullable disable
}
