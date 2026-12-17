// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using UnrealBuildTool;

namespace Gauntlet
{
	/// <summary>The client verdict the node hands to the editor test</summary>
	public enum LaunchOnClientVerdict
	{
		/// <summary>The client booted and passed every check</summary>
		Pass,

		/// <summary>The client failed a check; the file carries the reason</summary>
		Fail,
	}

	/// <summary>
	/// The done file through which the node hands the client verdict to the editor test, which keeps the editor (and the Zen server it
	/// owns) up until the client is judged. Format: PASS or FAIL alone on the first line, then the reason after a FAIL, so the editor
	/// test can report why.
	/// </summary>
	public static class LaunchOnDoneFile
	{
		// Keep in sync with ReadVerdict in LaunchOnTests.cpp
		private const string PassLine = "PASS";
		private const string FailLine = "FAIL";

		/// <summary>
		/// The done file of one session, under TempDir/LaunchOn/SessionId, so nodes sharing an agent don't share a file. Raises
		/// <see cref="ArgumentException"/> when SessionId is not one folder name.
		/// </summary>
		public static string GetPath(string TempDir, string SessionId)
		{
			return Path.Combine(GetSessionDir(TempDir, SessionId), "client.done");
		}

		/// <summary>
		/// The folder of one session's hand-off files, TempDir/LaunchOn/SessionId. Raises <see cref="ArgumentException"/> when SessionId
		/// is not one folder name.
		/// </summary>
		internal static string GetSessionDir(string TempDir, string SessionId)
		{
			if (string.IsNullOrWhiteSpace(SessionId) || SessionId == "." || SessionId == ".."
				|| SessionId.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0 || SessionId.IndexOfAny(new[] { '/', '\\' }) >= 0)
			{
				throw new ArgumentException($"Session id '{SessionId}' is not a folder name", nameof(SessionId));
			}
			return Path.Combine(TempDir, "LaunchOn", SessionId);
		}

		/// <summary>Deletes the done file; a missing file is fine</summary>
		public static void Delete(string FilePath)
		{
			if (File.Exists(FilePath))
			{
				File.Delete(FilePath);
			}
		}

		/// <summary>
		/// Writes the verdict, replacing any earlier one. The file appears whole: it is written next to its final name and moved
		/// into place, so the editor never reads half a verdict. A FAIL needs a reason (<see cref="ArgumentException"/> otherwise).
		/// </summary>
		public static void Write(string FilePath, LaunchOnClientVerdict Verdict, string Reason)
		{
			if (Verdict == LaunchOnClientVerdict.Fail && string.IsNullOrWhiteSpace(Reason))
			{
				throw new ArgumentException("A FAIL verdict needs the reason the editor test reports", nameof(Reason));
			}

			string Content = Verdict == LaunchOnClientVerdict.Pass ? PassLine : FailLine;
			if (!string.IsNullOrWhiteSpace(Reason))
			{
				Content += "\n" + Reason;
			}

			Directory.CreateDirectory(Path.GetDirectoryName(FilePath));
			string TempPath = FilePath + ".tmp";
			File.WriteAllText(TempPath, Content);
			File.Move(TempPath, FilePath, true);
		}

		/// <summary>
		/// <see cref="Write"/>, with a file system error returned in Error instead of raised, so the test can report it and still tear
		/// down. A FAIL without a reason still raises <see cref="ArgumentException"/>.
		/// </summary>
		public static bool TryWrite(string FilePath, LaunchOnClientVerdict Verdict, string Reason, out string Error)
		{
			try
			{
				Write(FilePath, Verdict, Reason);
				Error = "";
				return true;
			}
			catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
			{
				Error = $"Done file {FilePath} could not be written: {Ex.Message}";
				return false;
			}
		}

		/// <summary>
		/// Reads the verdict and its reason. False when there is no file. Raises <see cref="LaunchOnException"/> when the first line
		/// is not PASS or FAIL.
		/// </summary>
		public static bool TryRead(string FilePath, out LaunchOnClientVerdict Verdict, out string Reason)
		{
			Verdict = LaunchOnClientVerdict.Fail;
			Reason = "";
			if (!File.Exists(FilePath))
			{
				return false;
			}

			string Content = File.ReadAllText(FilePath).Replace("\r\n", "\n");
			int LineEnd = Content.IndexOf('\n');
			string FirstLine = LineEnd < 0 ? Content : Content.Substring(0, LineEnd);
			if (FirstLine == PassLine)
			{
				Verdict = LaunchOnClientVerdict.Pass;
			}
			else if (FirstLine != FailLine)
			{
				throw new LaunchOnException($"Done file {FilePath} starts with '{FirstLine}', expected {PassLine} or {FailLine}");
			}

			Reason = LineEnd < 0 ? "" : Content.Substring(LineEnd + 1);
			return true;
		}
	}

	/// <summary>
	/// The hand-off file through which the node gives the editor test the id of the device reserved for the client. The editor's command
	/// line is built before the reservation, so it carries only the path (<see cref="EditorSwitch"/>); the node writes the id once the
	/// session has reserved the device. Format: the raw device id alone, as the platform's id source returns it. The id can carry a
	/// serial or an address, so the test does not log it and its report copy of UAT's output is redacted; the editor's own log may
	/// still show it.
	/// </summary>
	public static class LaunchOnDeviceHandOff
	{
		/// <summary>Editor switch whose value is the hand-off file's path. Keep in sync with ReservedDeviceFileSwitch in LaunchOnTests.cpp.</summary>
		public const string EditorSwitch = "LaunchOnReservedDeviceFile";

		/// <summary>
		/// The hand-off file of one session, next to its done file. Raises <see cref="ArgumentException"/> when SessionId is not one
		/// folder name.
		/// </summary>
		public static string GetPath(string TempDir, string SessionId)
		{
			return Path.Combine(LaunchOnDoneFile.GetSessionDir(TempDir, SessionId), "reserved-device.id");
		}

		/// <summary>Deletes the hand-off file; a missing file is fine</summary>
		public static void Delete(string FilePath)
		{
			if (File.Exists(FilePath))
			{
				File.Delete(FilePath);
			}
		}

		/// <summary>
		/// Writes the device id, replacing any earlier one. The file appears whole: it is written next to its final name and moved into
		/// place, so the editor never reads half an id. A file system error is returned in Error, without the id. An empty id raises
		/// <see cref="ArgumentException"/>.
		/// </summary>
		public static bool TryWrite(string FilePath, string DeviceId, out string Error)
		{
			if (string.IsNullOrWhiteSpace(DeviceId))
			{
				throw new ArgumentException("The hand-off needs the reserved device's id", nameof(DeviceId));
			}

			try
			{
				Directory.CreateDirectory(Path.GetDirectoryName(FilePath));
				string TempPath = FilePath + ".tmp";
				File.WriteAllText(TempPath, DeviceId);
				File.Move(TempPath, FilePath, true);
				Error = "";
				return true;
			}
			catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
			{
				// The exception's message names paths only; the id is not in it
				Error = $"Device hand-off file {FilePath} could not be written: {Ex.Message}";
				return false;
			}
		}
	}

	/// <summary>
	/// Reads the raw id of a reserved device, as the editor knows the device (on Android, the adb serial, not the device's display
	/// name). One implementation per platform, in that platform's Gauntlet folder, found by reflection and chosen with
	/// <see cref="LaunchOnDeviceIdSources.Select"/>. Implementations need a public parameterless constructor, otherwise discovery skips
	/// them. They raise <see cref="LaunchOnException"/> when they can't read, never put the id in an exception or a log line, and never
	/// report a failure themselves.
	/// </summary>
	public interface ILaunchOnDeviceIdSource
	{
		/// <summary>True if this source reads ids of devices of the given platform</summary>
		bool CanSupportPlatform(UnrealTargetPlatform Platform);

		/// <summary>The device's raw id, verbatim</summary>
		string ReadDeviceId(ITargetDevice Device);
	}

	/// <summary>
	/// The default for a platform with no id source of its own. It fails closed: the read raises, so the editor is never handed a guessed
	/// id (such as the device's name, which a platform may sanitize).
	/// </summary>
	public sealed class NoLaunchOnDeviceId : ILaunchOnDeviceIdSource
	{
		/// <summary>The one instance; it holds no state</summary>
		public static readonly NoLaunchOnDeviceId Instance = new NoLaunchOnDeviceId();

		private NoLaunchOnDeviceId()
		{
		}

		/// <summary>Supports every platform, as the fallback</summary>
		public bool CanSupportPlatform(UnrealTargetPlatform Platform) => true;

		/// <summary>Raises <see cref="LaunchOnException"/>: nothing reads device ids on this platform</summary>
		public string ReadDeviceId(ITargetDevice Device)
		{
			string Platform = Device?.Platform?.ToString() ?? "this platform";
			throw new LaunchOnException($"There is no device id source for {Platform}, so the reserved device can't be handed to the editor");
		}
	}

	/// <summary>
	/// Discovery and selection of device id sources
	/// </summary>
	public static class LaunchOnDeviceIdSources
	{
		/// <summary>
		/// A new instance of every source compiled into the Gauntlet assembly (the engine's and the platform folders'). The default has
		/// no public constructor, so it is never among them.
		/// </summary>
		public static IReadOnlyList<ILaunchOnDeviceIdSource> FindAll()
		{
			return Utils.InterfaceHelpers.FindImplementations<ILaunchOnDeviceIdSource>().ToList();
		}

		/// <summary>
		/// The source for a platform: the one candidate that supports it, or <see cref="NoLaunchOnDeviceId"/> when none does. Raises
		/// <see cref="LaunchOnException"/> when more than one does.
		/// </summary>
		public static ILaunchOnDeviceIdSource Select(IEnumerable<ILaunchOnDeviceIdSource> Candidates, UnrealTargetPlatform Platform)
		{
			return LaunchOnPlatformComponents.Select(Candidates, Platform, (Source, InPlatform) => Source.CanSupportPlatform(InPlatform), NoLaunchOnDeviceId.Instance, "device id source");
		}
	}
}
