// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Threading;
using System.Threading.Tasks;
using EpicGames.Perforce;
using Microsoft.Extensions.Logging;
using UnrealGameSync;

namespace UnrealGameSyncCmd.Commands
{
	internal class CrossBranchCacheCommand : Command
	{
		public override async Task ExecuteAsync(CommandContext context)
		{
			ILogger logger = context.Logger!;
			IPerforceConnection perforce = context.PerforceClient!;
			ProjectInfo project = context.ProjectInfo!;

			int minFileSize = context.GlobalSettings?.CrossBranchCacheMinFileSize ?? UserSettings.DefaultCrossBranchCacheMinFileSize;

			logger.LogInformation("Scanning {Path} for files already synced to this workspace...", project.ClientRootPath);
			bool includeText = context.GlobalSettings?.CrossBranchCacheIncludeText ?? false;
			int count = await CrossBranchFileCache.BackfillAsync(perforce, project, minFileSize, includeText, logger, null, CancellationToken.None);
			logger.LogInformation("Recorded {Count:N0} files in the cross-branch file cache for this workspace.", count);
		}
	}
}
