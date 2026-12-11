// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using EpicGames.Core;

namespace EpicGames.Localization;

/// <summary>
/// A localization target that a Localize run tried to gather: its name, its manifest file (in a dry run, the run writes its _dryrun
/// file beside it instead, see LocalizationDryRun), and whether its gather succeeded.
/// </summary>
/// <param name="TargetName">Name of the localization target (its config files are Config/Localization/&lt;TargetName&gt;_*.ini).</param>
/// <param name="ManifestFile">The target's manifest file. Its .locrecord and .locinfo files are beside it.</param>
/// <param name="Succeeded">Whether the target's commandlets succeeded. When they didn't, the manifest file may be missing or left from an earlier run.</param>
public sealed record GatheredTarget(string TargetName, FileReference ManifestFile, bool Succeeded);
