// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using UnrealBuildTool;

namespace Gauntlet
{
	/// <summary>
	/// Session lookups of a Launch On test
	/// </summary>
	public static class LaunchOnSession
	{
		/// <summary>
		/// The deferred client role and the install the session made for it on its reserved device. False, with the reason, when the
		/// session has no deferred client. The deferred roles are checked first: UnrealSessionInstance.FindInstallForDeferredRole logs an
		/// error when it finds nothing, and the test, not the lookup, decides what a missing client means.
		/// </summary>
		public static bool TryFindDeferredClient(UnrealSessionInstance Instance, out UnrealSessionRole Role, out IAppInstall Install, out string Reason)
		{
			Role = null;
			Install = null;

			if (Instance == null)
			{
				Reason = "The session is not running, so it has no deferred client";
				return false;
			}

			UnrealSessionInstance.RoleInstance Deferred = Instance.DeferredRoles?.FirstOrDefault(R => R.Role.RoleType.IsClient());
			if (Deferred == null)
			{
				Reason = "The session has no deferred client: was the client role launched with the session?";
				return false;
			}

			Install = Instance.FindInstallForDeferredRole(Deferred.Role);
			if (Install == null)
			{
				Reason = $"The session has no install for its deferred client {Deferred.Role}";
				return false;
			}

			Role = Deferred.Role;
			Reason = "";
			return true;
		}

		/// <summary>
		/// The configuration the session installed the role with; the session launches the role with its command line, so a change made
		/// before the launch is what the device runs. Raises <see cref="LaunchOnException"/> when the session holds none for the role.
		/// </summary>
		public static UnrealAppConfig GetInstallConfig(UnrealSession Session, UnrealSessionRole Role)
		{
			if (Session?.RolesToConfigs == null || Role == null || !Session.RolesToConfigs.TryGetValue(Role, out UnrealAppConfig AppConfig) || AppConfig == null)
			{
				throw new LaunchOnException($"The session has no install configuration for {Role}");
			}
			return AppConfig;
		}

		/// <summary>
		/// Why a Launch On test can't run with this build and client configuration; empty when it can. Cook on the fly adds a cook server
		/// role and its own arguments to the deferred client. The editor test launches with the Development configuration and no build
		/// step (LaunchOnTests.cpp, AddStartLaunch), so any other client would make Launch On look for binaries nobody built. An editor
		/// test list (-build=editor) runs every role as an editor process on the host (UnrealTestRunner), so the client would never be
		/// the build Launch On deploys.
		/// </summary>
		public static string GetUnsupportedSetup(bool bCookOnTheFly, UnrealTargetRole ClientType, UnrealTargetConfiguration ClientConfiguration)
		{
			if (bCookOnTheFly)
			{
				return "A Launch On test needs a packaged build; cook on the fly is not supported";
			}
			if (ClientType == UnrealTargetRole.EditorGame)
			{
				return "A Launch On test needs a packaged client on the target device, but the client is an editor process on the host: -build=editor (an editor test list) runs every role in the editor. Run UE.LaunchOn from the target platform's test list.";
			}
			if (ClientConfiguration != UnrealTargetConfiguration.Development)
			{
				return $"A Launch On test needs a Development client: the editor's Launch On deploys Development binaries without building them; {ClientConfiguration} clients are not supported";
			}
			return "";
		}

		/// <summary>
		/// Why the chosen platform parts can't run a Launch On test; empty when they can. A No... fallback means the platform has no part
		/// of its own, and it fails closed only after the install and the editor start, so the test interrupts up front instead.
		/// </summary>
		public static string GetMissingPlatformParts(ILaunchOnPackageUpdateTime UpdateTime, ILaunchOnDeviceIdSource DeviceId, ILaunchOnCommandLineSource CommandLine, UnrealTargetPlatform Platform)
		{
			List<string> Missing = new List<string>();
			if (UpdateTime == null || UpdateTime is NoLaunchOnPackageUpdateTime)
			{
				Missing.Add("package update time reader (ILaunchOnPackageUpdateTime)");
			}
			if (DeviceId == null || DeviceId is NoLaunchOnDeviceId)
			{
				Missing.Add("device id source (ILaunchOnDeviceIdSource)");
			}
			if (CommandLine == null || CommandLine is NoLaunchOnCommandLine)
			{
				Missing.Add("command line source (ILaunchOnCommandLineSource)");
			}
			if (Missing.Count == 0)
			{
				return "";
			}
			return $"UE.LaunchOn does not support {Platform}: it has no Launch On {string.Join(", ", Missing)}. Each platform adds them in its Gauntlet folder (Android: Gauntlet.AndroidLaunchOn.cs).";
		}

		/// <summary>
		/// Kills the client a launch starts once the launch ends, for a launch the test stopped waiting for. A failed or cancelled launch,
		/// or a client that already exited, is left alone. The returned task never faults.
		/// </summary>
		public static Task KillOnceLaunched(Task<IAppInstance> Launch)
		{
			return Launch.ContinueWith(Ended =>
			{
				if (Ended.Status != TaskStatus.RanToCompletion || Ended.Result == null || Ended.Result.HasExited)
				{
					return;
				}

				try
				{
					Log.Info("Killing the deferred client launched after the test stopped waiting for it");
					Ended.Result.Kill();
				}
				catch (Exception Ex)
				{
					Log.Info("The deferred client launched after the test stopped waiting for it could not be killed: {Message}", Ex.Message);
				}
			}, TaskScheduler.Default);
		}
	}

	/// <summary>
	/// Opens the route a client needs back to the host before the node launches it, and closes it at teardown. A client Launch On
	/// cooked with -zenstore reads its content from the editor host's Zen server, at the addresses ue.projectstore lists. On Android
	/// the editor forwards that port only for devices it sees arrive, and UAT never does, so a reserved lab device can be left
	/// without the route and the client exits before engine init. One implementation per platform, in that platform's Gauntlet
	/// folder, found by reflection and chosen with <see cref="LaunchOnHostConnections.Select"/>. Optional: a platform without one
	/// launches its client as is. Implementations need a public parameterless constructor, otherwise discovery skips them.
	/// </summary>
	public interface ILaunchOnHostConnection
	{
		/// <summary>True if this connection serves clients on the given platform</summary>
		bool CanSupportPlatform(UnrealTargetPlatform Platform);

		/// <summary>Opens the route for the client on ClientInstall's device. Raises <see cref="LaunchOnException"/> when it can't.</summary>
		void Open(IAppInstall ClientInstall);

		/// <summary>Closes what Open made on ClientInstall's device. Never raises: it runs during teardown.</summary>
		void Close(IAppInstall ClientInstall);
	}

	/// <summary>
	/// The default for a platform whose client needs no route opened: both calls do nothing
	/// </summary>
	public sealed class NoLaunchOnHostConnection : ILaunchOnHostConnection
	{
		/// <summary>The one instance; it holds no state</summary>
		public static readonly NoLaunchOnHostConnection Instance = new NoLaunchOnHostConnection();

		private NoLaunchOnHostConnection()
		{
		}

		/// <summary>Supports every platform, as the fallback</summary>
		public bool CanSupportPlatform(UnrealTargetPlatform Platform) => true;

		/// <summary>Does nothing</summary>
		public void Open(IAppInstall ClientInstall)
		{
		}

		/// <summary>Does nothing</summary>
		public void Close(IAppInstall ClientInstall)
		{
		}
	}

	/// <summary>
	/// Discovery and selection of host connections
	/// </summary>
	public static class LaunchOnHostConnections
	{
		/// <summary>A new instance of every host connection compiled into the Gauntlet assembly; the default is never among them</summary>
		public static IReadOnlyList<ILaunchOnHostConnection> FindAll()
		{
			return Utils.InterfaceHelpers.FindImplementations<ILaunchOnHostConnection>().ToList();
		}

		/// <summary>
		/// The connection for a platform: the one candidate that supports it, or <see cref="NoLaunchOnHostConnection"/> when none does.
		/// Raises <see cref="LaunchOnException"/> when more than one does.
		/// </summary>
		public static ILaunchOnHostConnection Select(IEnumerable<ILaunchOnHostConnection> Candidates, UnrealTargetPlatform Platform)
		{
			return LaunchOnPlatformComponents.Select(Candidates, Platform, (Connection, InPlatform) => Connection.CanSupportPlatform(InPlatform), NoLaunchOnHostConnection.Instance, "host connection");
		}
	}
}
