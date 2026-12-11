// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.IO;
using System.Text;
using System.Diagnostics;
using AutomationTool;
using UnrealBuildTool;

namespace Gauntlet
{
	/// <summary>
	/// Merges Apple PGO captures using Xcode's llvm-profdata.
	/// </summary>
	internal abstract class ApplePGOPlatform : IPGOPlatform
	{
		string LocalOutputDirectory;
		string LocalProfDataFile;

		public abstract UnrealTargetPlatform GetPlatform();

		public void GatherResults(string ArtifactPath)
		{
			var ProfRawFiles = Directory.GetFiles(ArtifactPath, "*.profraw");
			if (ProfRawFiles.Length == 0)
			{
				Horde.UpdateStepMessage(Horde.GauntletHordeStepMessage.MissingArtifacts);
				throw new AutomationException(string.Format("Process exited cleanly but no .profraw PGO files were found in the output directory \"{0}\".", ArtifactPath));
			}

			if (File.Exists(LocalProfDataFile))
			{
				new FileInfo(LocalProfDataFile).IsReadOnly = false;
			}

			StringBuilder MergeCommandBuilder = new StringBuilder();
			foreach (var ProfRawFile in ProfRawFiles)
			{
				MergeCommandBuilder.AppendFormat(" \"{0}\"", ProfRawFile);
			}

			int ReturnCode = UnrealBuildTool.Utils.RunLocalProcessAndLogOutput(new ProcessStartInfo("xcrun", string.Format("llvm-profdata merge{0} -o \"{1}\"", MergeCommandBuilder, LocalProfDataFile)), EpicGames.Core.Log.Logger);
			if (ReturnCode != 0)
			{
				throw new AutomationException(string.Format("llvm-profdata failed to merge profraw data. Error code {0}. ({1} {2})", ReturnCode, MergeCommandBuilder, LocalProfDataFile));
			}

			if (!File.Exists(LocalProfDataFile))
			{
				throw new AutomationException(string.Format("Profraw data merging completed, but the profdata output file (\"{0}\") was not found.", LocalProfDataFile));
			}
		}

		public void ApplyConfiguration(UnrealTestRole ClientRole, PGOSettings Settings)
		{
			LocalOutputDirectory = Settings.ProfileOutputDirectory;
			// Distinct prefixes keep sessions from overwriting each other's profiles.
			string ProfDataName = string.IsNullOrWhiteSpace(Settings.PgcFilenamePrefix) ? "profile" : Settings.PgcFilenamePrefix;
			LocalProfDataFile = Path.Combine(LocalOutputDirectory, ProfDataName + ".profdata");

		}

		public bool TakeScreenshot(ITargetDevice Device, string ScreenshotDirectory, out string ImageFilename)
		{
			ImageFilename = string.Empty;
			return false;
		}
	}
}
