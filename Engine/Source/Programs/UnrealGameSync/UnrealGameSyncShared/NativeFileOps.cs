// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using EpicGames.Core;
using Microsoft.Win32.SafeHandles;

namespace UnrealGameSync
{
	/// <summary>
	/// Windows file operations that .NET doesn't expose, needed to work safely with NTFS hardlinked files. A file's
	/// attributes, read-only included, belong to the file rather than to any one of its names, so clearing read-only to
	/// delete or replace one name (as File.Delete callers and Windows p4 sync both do) makes every other name of that file
	/// writable too. Those other names are other workspaces' synced files, and the next sync there then stops at
	/// "Can't clobber writable file". The operations here act on one name without touching the attribute.
	///
	/// Everything here is best-effort and reports failure rather than throwing for "not supported": the ignore-read-only
	/// flags need Windows 10 1809 or later and an NTFS (or ReFS) volume, and callers fall back to the old behaviour, or skip
	/// the optimization, when they're unavailable.
	/// </summary>
	public static class NativeFileOps
	{
		const uint Delete = 0x00010000;
		const uint FileReadAttributes = 0x80;
		const uint FileShareAll = 0x7;
		const uint OpenExisting = 3;
		const uint FileFlagOpenReparsePoint = 0x00200000;
		const uint FileFlagBackupSemantics = 0x02000000;

		const int FileDispositionInfoEx = 21;
		const int FileRenameInfoEx = 22;

		const uint FileRenameFlagReplaceIfExists = 0x1;
		const uint FileRenameFlagPosixSemantics = 0x2;
		const uint FileRenameFlagIgnoreReadOnlyAttribute = 0x40;

		const uint FileDispositionFlagDelete = 0x1;
		const uint FileDispositionFlagPosixSemantics = 0x2;
		const uint FileDispositionFlagIgnoreReadOnlyAttribute = 0x10;

		// What older Windows, or a filesystem without the *Ex information classes, reports for them
		const int ErrorInvalidFunction = 1;
		const int ErrorNotSupported = 50;
		const int ErrorInvalidParameter = 87;

		// FILETIMEs are pairs of DWORDs, so 4-byte aligned
		[StructLayout(LayoutKind.Sequential, Pack = 4)]
		struct ByHandleFileInformation
		{
			public uint FileAttributes;
			public long CreationTime;
			public long LastAccessTime;
			public long LastWriteTime;
			public uint VolumeSerialNumber;
			public uint FileSizeHigh;
			public uint FileSizeLow;
			public uint NumberOfLinks;
			public uint FileIndexHigh;
			public uint FileIndexLow;
		}

		[DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode, EntryPoint = "CreateFileW")]
		static extern SafeFileHandle CreateFile(string fileName, uint desiredAccess, uint shareMode, IntPtr securityAttributes, uint creationDisposition, uint flagsAndAttributes, IntPtr templateFile);

		[DllImport("kernel32.dll", SetLastError = true)]
		static extern bool SetFileInformationByHandle(SafeFileHandle file, int fileInformationClass, byte[] fileInformation, int bufferSize);

		[DllImport("kernel32.dll", SetLastError = true)]
		static extern bool GetFileInformationByHandle(SafeFileHandle file, out ByHandleFileInformation fileInformation);

		/// <summary>
		/// The result of an operation that may be unavailable on this system
		/// </summary>
		public enum Result
		{
			/// <summary>
			/// The operation was done
			/// </summary>
			Succeeded,

			/// <summary>
			/// This Windows version or filesystem doesn't support it; nothing was changed
			/// </summary>
			Unsupported,

			/// <summary>
			/// It was attempted and failed (in use, access denied, missing); nothing was changed
			/// </summary>
			Failed,
		}

		/// <summary>
		/// Win32 paths for the native calls. The \\?\ prefix lifts MAX_PATH for paths past it, which .NET's own file APIs
		/// do for themselves.
		/// </summary>
		static string NativePath(FileReference file)
		{
			string path = file.FullName;
			if (path.Length >= 260 && !path.StartsWith(@"\\?\", StringComparison.Ordinal))
			{
				path = path.StartsWith(@"\\", StringComparison.Ordinal) ? @"\\?\UNC\" + path.Substring(2) : @"\\?\" + path;
			}
			return path;
		}

		static SafeFileHandle? Open(FileReference file, uint desiredAccess)
		{
			SafeFileHandle handle = CreateFile(NativePath(file), desiredAccess, FileShareAll, IntPtr.Zero, OpenExisting, FileFlagOpenReparsePoint | FileFlagBackupSemantics, IntPtr.Zero);
			if (handle.IsInvalid)
			{
				handle.Dispose();
				return null;
			}
			return handle;
		}

		static Result LastError()
		{
			int error = Marshal.GetLastWin32Error();
			return error is ErrorInvalidFunction or ErrorNotSupported or ErrorInvalidParameter ? Result.Unsupported : Result.Failed;
		}

		/// <summary>
		/// Moves <paramref name="source"/> over <paramref name="target"/> as one rename, replacing it even when it is read-only,
		/// without clearing read-only on the file the target named. Any other name that file has keeps its attributes. The
		/// moved file keeps its own attributes.
		/// </summary>
		public static Result TryReplaceIgnoringReadOnly(FileReference source, FileReference target)
		{
			if (!OperatingSystem.IsWindows())
			{
				return Result.Unsupported;
			}

			// FILE_RENAME_INFO: a ULONG of flags (in a union with the BOOLEAN ReplaceIfExists), the root directory handle,
			// the name's length in bytes, then the name itself. The handle field is pointer aligned.
			string targetPath = NativePath(target);
			int handleOffset = IntPtr.Size;
			int lengthOffset = handleOffset + IntPtr.Size;
			int nameOffset = lengthOffset + sizeof(uint);
			byte[] nameBytes = Encoding.Unicode.GetBytes(targetPath);
			byte[] info = new byte[nameOffset + nameBytes.Length + sizeof(char)];
			BitConverter.TryWriteBytes(info.AsSpan(0), FileRenameFlagReplaceIfExists | FileRenameFlagPosixSemantics | FileRenameFlagIgnoreReadOnlyAttribute);
			BitConverter.TryWriteBytes(info.AsSpan(lengthOffset), (uint)nameBytes.Length);
			nameBytes.CopyTo(info, nameOffset);

			using SafeFileHandle? handle = Open(source, Delete);
			if (handle == null)
			{
				return Result.Failed;
			}
			return SetFileInformationByHandle(handle, FileRenameInfoEx, info, info.Length) ? Result.Succeeded : LastError();
		}

		/// <summary>
		/// Deletes the name <paramref name="file"/>, even when it is read-only, without clearing read-only on the file. Any
		/// other name the file has keeps it.
		/// </summary>
		public static Result TryDeleteIgnoringReadOnly(FileReference file)
		{
			if (!OperatingSystem.IsWindows())
			{
				return Result.Unsupported;
			}

			byte[] info = BitConverter.GetBytes(FileDispositionFlagDelete | FileDispositionFlagPosixSemantics | FileDispositionFlagIgnoreReadOnlyAttribute);
			using SafeFileHandle? handle = Open(file, Delete);
			if (handle == null)
			{
				return Result.Failed;
			}
			return SetFileInformationByHandle(handle, FileDispositionInfoEx, info, info.Length) ? Result.Succeeded : LastError();
		}

		/// <summary>
		/// Replaces <paramref name="target"/> with <paramref name="source"/>, keeping every other name of the target's file
		/// read-only. Uses <see cref="TryReplaceIgnoringReadOnly"/> where it's supported; elsewhere it falls back to clearing
		/// read-only and moving, but only for a target with no other names, since that is the case where clearing it is
		/// harmless. Returns false, leaving both files as they were, if it can't do either.
		/// </summary>
		public static bool ReplaceKeepingPeersReadOnly(FileReference source, FileReference target)
		{
			if (!FileReference.Exists(target))
			{
				FileReference.Move(source, target, overwrite: false);
				return true;
			}

			Result result = TryReplaceIgnoringReadOnly(source, target);
			if (result == Result.Succeeded)
			{
				return true;
			}
			if (result == Result.Failed || GetLinkCount(target) != 1)
			{
				return false;
			}

			FileAttributes attributes = FileReference.GetAttributes(target);
			FileReference.SetAttributes(target, attributes & ~FileAttributes.ReadOnly);
			try
			{
				FileReference.Move(source, target, overwrite: true);
			}
			catch
			{
				if (FileReference.Exists(target))
				{
					try
					{
						FileReference.SetAttributes(target, attributes);
					}
					catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
					{
					}
				}
				throw;
			}
			return true;
		}

		/// <summary>
		/// Deletes <paramref name="file"/>, keeping every other name of its file read-only; the counterpart of
		/// <see cref="ReplaceKeepingPeersReadOnly"/>. Returns false, leaving the file in place, if it can't.
		/// </summary>
		public static bool DeleteKeepingPeersReadOnly(FileReference file)
		{
			Result result = TryDeleteIgnoringReadOnly(file);
			if (result == Result.Succeeded)
			{
				return true;
			}
			if (result == Result.Failed || GetLinkCount(file) != 1)
			{
				return false;
			}

			FileAttributes attributes = FileReference.GetAttributes(file);
			FileReference.SetAttributes(file, attributes & ~FileAttributes.ReadOnly);
			try
			{
				FileReference.Delete(file);
			}
			catch
			{
				// Still there: as it was, so that a later sync doesn't take it for a changed file
				if (FileReference.Exists(file))
				{
					try
					{
						FileReference.SetAttributes(file, attributes);
					}
					catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
					{
					}
				}
				throw;
			}
			return true;
		}

		/// <summary>
		/// How many names the file has: 1 for an ordinary file, more for a hardlinked one. Returns 1 where the platform
		/// can't say (non-Windows, where nothing here creates links), and 0 if the file can't be opened.
		/// </summary>
		public static int GetLinkCount(FileReference file)
		{
			if (!OperatingSystem.IsWindows())
			{
				return 1;
			}
			using SafeFileHandle? handle = Open(file, FileReadAttributes);
			if (handle == null || !GetFileInformationByHandle(handle, out ByHandleFileInformation info))
			{
				return 0;
			}
			return (int)info.NumberOfLinks;
		}
	}
}
