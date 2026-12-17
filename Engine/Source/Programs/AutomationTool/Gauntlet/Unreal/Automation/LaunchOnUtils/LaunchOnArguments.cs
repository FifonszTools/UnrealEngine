// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.Linq;
using UnrealBuildTool;

namespace Gauntlet
{
	/// <summary>
	/// Selection shared by the per-platform parts of a Launch On test, each found by reflection in the Gauntlet assembly (the engine's
	/// and the platform folders')
	/// </summary>
	internal static class LaunchOnPlatformComponents
	{
		/// <summary>
		/// The one candidate that supports the platform, or Fallback when none does. Raises <see cref="LaunchOnException"/>, naming
		/// every supporting type, when more than one does.
		/// </summary>
		internal static T Select<T>(IEnumerable<T> Candidates, UnrealTargetPlatform Platform, Func<T, UnrealTargetPlatform, bool> Supports, T Fallback, string ComponentName)
			where T : class
		{
			List<T> Supporting = (Candidates ?? Enumerable.Empty<T>())
				.Where(Candidate => Candidate != null && Supports(Candidate, Platform))
				.ToList();

			if (Supporting.Count > 1)
			{
				string Types = string.Join(", ", Supporting.Select(Candidate => Candidate.GetType().FullName).OrderBy(Name => Name, StringComparer.Ordinal));
				throw new LaunchOnException($"More than one {ComponentName} supports {Platform} ({Types})");
			}

			return Supporting.Count == 1 ? Supporting[0] : Fallback;
		}
	}

	/// <summary>
	/// Raised by the Launch On helpers when they can't do their part (no source can be chosen, a file can't be read or holds
	/// something unexpected). The test decides whether it is a failure or an interrupt.
	/// </summary>
	public class LaunchOnException : TestException
	{
		/// <summary>Creates the exception with its message</summary>
		public LaunchOnException(string Message)
			: base(Message)
		{
		}

		/// <summary>Creates the exception with its message and the exception that caused it</summary>
		public LaunchOnException(string Message, Exception InnerException)
			: base(Message, InnerException)
		{
		}
	}
}
