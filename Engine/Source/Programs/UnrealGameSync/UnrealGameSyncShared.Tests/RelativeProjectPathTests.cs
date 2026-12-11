// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


using System.IO;
using EpicGames.Core;
using Xunit;

namespace UnrealGameSync.Tests
{
	/// <summary>
	/// "Sync local projects" turns each folder holding a .uproject into a sync path relative to the workspace root.
	/// A workspace whose root is a drive root ("P:\", as a drive-letter mount of a virtual workspace has) once got
	/// "EngineTest/..." without its leading separator, and the sync failed on "//client" + "EngineTest/...".
	/// </summary>
	public class RelativeProjectPathTests
	{
		/// <summary>
		/// The filesystem root of the machine running the test: "D:\" on Windows, "/" on Mac and Linux, both of which
		/// keep their trailing separator in FullName.
		/// </summary>
		static readonly string s_filesystemRoot = Path.GetPathRoot(Directory.GetCurrentDirectory())!;

		static string Relative(string rootPath, params string[] fragments)
		{
			string projectPath = Path.Combine(rootPath, Path.Combine(fragments));
			return WorkspaceUpdate.GetRelativeProjectPath(new DirectoryReference(rootPath), new DirectoryInfo(projectPath));
		}

		[Fact]
		public void FolderRootGivesLeadingSlash()
		{
			string root = Path.Combine(s_filesystemRoot, "Branch");
			Assert.Equal("/EngineTest", Relative(root, "EngineTest"));
			Assert.Equal("/Sandbox/vkFrameworkTestbed/VVMTestbed", Relative(root, "Sandbox", "vkFrameworkTestbed", "VVMTestbed"));
		}

		[Fact]
		public void DriveRootGivesLeadingSlash()
		{
			Assert.Equal("/EngineTest", Relative(s_filesystemRoot, "EngineTest"));
			Assert.Equal("/Sandbox/vkFrameworkTestbed/VVMTestbed", Relative(s_filesystemRoot, "Sandbox", "vkFrameworkTestbed", "VVMTestbed"));
		}

		[Fact]
		public void TemplatesFolderIsRecognized()
		{
			// The caller collapses every template into "/Templates/...", which a drive root also missed
			Assert.True(WorkspaceUpdate.IsInTemplatesFolder(Relative(s_filesystemRoot, "Templates", "TP_Blank")));
			Assert.True(WorkspaceUpdate.IsInTemplatesFolder(Relative(Path.Combine(s_filesystemRoot, "Branch"), "Templates", "TP_Blank")));
		}

		[Fact]
		public void FolderNamedLikeTemplatesIsAProjectOfItsOwn()
		{
			Assert.False(WorkspaceUpdate.IsInTemplatesFolder(Relative(s_filesystemRoot, "TemplatesExtra", "Game")));
			Assert.False(WorkspaceUpdate.IsInTemplatesFolder(Relative(Path.Combine(s_filesystemRoot, "Branch"), "TemplatesExtra", "Game")));
			Assert.False(WorkspaceUpdate.IsInTemplatesFolder(Relative(s_filesystemRoot, "Samples", "Templates", "Game")));
		}

		[Fact]
		public void RootItselfIsEmpty()
		{
			Assert.Equal("", Relative(s_filesystemRoot));
			Assert.Equal("", Relative(Path.Combine(s_filesystemRoot, "Branch")));
		}
	}
}
