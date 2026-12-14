// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Text;
using System.Text.Json;
using EpicGames.Core;
using EpicGames.UHT.Types;
using Microsoft.VisualStudio.TestTools.UnitTesting;

namespace EpicGames.UHT.Tests.Types;

/// <summary>
/// Tests for reading UHT manifests
/// </summary>
[TestClass]
public class UhtManifestFileTests
{
	/// <summary>
	/// UTF-8 JSON of a manifest with one module, as UnrealBuildTool writes it without a byte order mark
	/// </summary>
	private static readonly byte[] s_manifestJson = JsonSerializer.SerializeToUtf8Bytes(new UHTManifest
	{
		TargetName = "TestGameEditor",
		Modules = [new() { Name = "TestGameCore", OutputDirectory = "TestGame/Intermediate/Build/Win64/UnrealEditor/Inc/TestGameCore/UHT" }],
	});

	/// <summary>
	/// Checks that a manifest without a byte order mark is read
	/// </summary>
	[TestMethod]
	public void TestManifestIsRead()
	{
		UHTManifest? manifest = UhtManifestFile.Deserialize(s_manifestJson);

		Assert.AreEqual("TestGameEditor", manifest?.TargetName);
		Assert.AreEqual("TestGameCore", manifest?.Modules[0].Name);
	}

	/// <summary>
	/// Checks that a manifest starting with a UTF-8 byte order mark, as Rider writes them, is read
	/// </summary>
	[TestMethod]
	public void TestUtf8ByteOrderMarkIsSkipped()
	{
		UHTManifest? manifest = UhtManifestFile.Deserialize([.. Encoding.UTF8.Preamble, .. s_manifestJson]);

		Assert.AreEqual("TestGameEditor", manifest?.TargetName);
		Assert.AreEqual("TestGameCore", manifest?.Modules[0].Name);
	}

	/// <summary>
	/// Checks that a manifest starting with only part of a UTF-8 byte order mark is rejected
	/// </summary>
	[TestMethod]
	public void TestPartialByteOrderMarkIsRejected()
	{
		Assert.ThrowsExactly<JsonException>(() => UhtManifestFile.Deserialize([0xEF, 0xBB, .. s_manifestJson]));
	}
}
