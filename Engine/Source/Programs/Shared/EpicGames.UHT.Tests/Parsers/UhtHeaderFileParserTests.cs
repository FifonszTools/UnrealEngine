// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using EpicGames.UHT.Parsers;
using EpicGames.UHT.Tokenizer;
using EpicGames.UHT.Utils;
using Microsoft.VisualStudio.TestTools.UnitTesting;

namespace EpicGames.UHT.Tests.Parsers;

/// <summary>
/// Tests for how the header parser reads #if conditions on a define
/// </summary>
[TestClass]
public class UhtHeaderFileParserTests
{
	/// <summary>
	/// Reads the rest of an #if line after its define and tests if the condition needs the define
	/// </summary>
	/// <param name="restOfLine">Text that follows the define on the #if line</param>
	/// <returns>True if the condition holds only where the define is set</returns>
	private static bool NeedsDefine(string restOfLine) =>
		UhtHeaderFileParser.ComparisonNeedsDefine(new UhtTokenBufferReader(new UhtEmptyMessageSite(), restOfLine.AsMemory()));

	/// <summary>
	/// Checks that a define on its own, or followed by another operator, needs the define
	/// </summary>
	[TestMethod]
	public void TestDefineWithoutComparisonNeedsIt()
	{
		Assert.IsTrue(NeedsDefine(""));
		Assert.IsTrue(NeedsDefine(" && WITH_EDITORONLY_DATA"));
	}

	/// <summary>
	/// Checks that comparisons which hold only for 1 need the define
	/// </summary>
	[TestMethod]
	public void TestComparisonsThatHoldOnlyWithTheDefine()
	{
		Assert.IsTrue(NeedsDefine(" == 1"));
		Assert.IsTrue(NeedsDefine(" != 0"));
		Assert.IsTrue(NeedsDefine(" > 0"));
		Assert.IsTrue(NeedsDefine(" >= 1"));
	}

	/// <summary>
	/// Checks that comparisons which hold without the define, or never, don't need it
	/// </summary>
	[TestMethod]
	public void TestComparisonsThatDontNeedTheDefine()
	{
		Assert.IsFalse(NeedsDefine(" == 0"));
		Assert.IsFalse(NeedsDefine(" != 1"));
		Assert.IsFalse(NeedsDefine(" < 1"));
		Assert.IsFalse(NeedsDefine(" <= 0"));
		Assert.IsFalse(NeedsDefine(" >= 0"));
		Assert.IsFalse(NeedsDefine(" == 2"));
	}

	/// <summary>
	/// Checks that a comparison with something other than a number doesn't count as needing the define
	/// </summary>
	[TestMethod]
	public void TestComparisonWithANonNumberDoesntNeedTheDefine() => Assert.IsFalse(NeedsDefine(" == OTHER_DEFINE"));
}
