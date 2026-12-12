// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Async/MappedFileHandle.h"
#include "GenericPlatform/GenericPlatformFile.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "MP4Utilities.h"
#include "RecorderOutputReservation.h"
#include "RecorderSink.h"
#include "Templates/UniquePtr.h"

namespace UE::RealtimeRecorder
{
	namespace Private
	{
		uint32 ReadBE32(const uint8* Data)
		{
			return (static_cast<uint32>(Data[0]) << 24) | (static_cast<uint32>(Data[1]) << 16)
				| (static_cast<uint32>(Data[2]) << 8) | static_cast<uint32>(Data[3]);
		}

		uint64 ReadBE64(const uint8* Data)
		{
			return (static_cast<uint64>(ReadBE32(Data)) << 32) | static_cast<uint64>(ReadBE32(Data + 4));
		}

		/**
		 * Verifies that every `traf`/`tfhd` in the `moof` box that carries a `base_data_offset` has been patched to point
		 * inside the following `mdat` box (FMP4RawMuxer writes 0 initially and patches after `mdat` finishes).
		 */
		bool AreMoofOffsetsPatched(IFileHandle& Handle, int64 MoofOffset, int64 MoofSize, int64 MdatDataStart, int64 MdatEnd, bool& bOutReadError)
		{
			bOutReadError = false;
			constexpr int64 MaxMoofBytes = 16 * 1024 * 1024;
			if (MoofSize < 16 || MoofSize > MaxMoofBytes)
			{
				return false;
			}
			TArray<uint8> Buffer;
			Buffer.SetNumUninitialized(static_cast<int32>(MoofSize));
			if (!Handle.Seek(MoofOffset) || !Handle.Read(Buffer.GetData(), MoofSize))
			{
				bOutReadError = true;
				return false;
			}
			const uint32 RootHeaderSize = ReadBE32(Buffer.GetData()) == 1 ? 16u : 8u;
			int64 Pos = RootHeaderSize;
			constexpr uint32 TrafType = MP4Utilities::MakeBoxAtom('t', 'r', 'a', 'f');
			constexpr uint32 TfhdType = MP4Utilities::MakeBoxAtom('t', 'f', 'h', 'd');
			while (Pos + 8 <= MoofSize)
			{
				uint64 BoxSize = ReadBE32(Buffer.GetData() + Pos);
				const uint32 BoxType = ReadBE32(Buffer.GetData() + Pos + 4);
				uint32 HeaderSize = 8;
				if (BoxSize == 1)
				{
					if (Pos + 16 > MoofSize)
					{
						return false;
					}
					BoxSize = ReadBE64(Buffer.GetData() + Pos + 8);
					HeaderSize = 16;
				}
				if (BoxSize < HeaderSize || BoxSize > static_cast<uint64>(MoofSize - Pos))
				{
					return false;
				}
				if (BoxType == TrafType)
				{
					int64 ChildPos = Pos + HeaderSize;
					const int64 TrafEnd = Pos + static_cast<int64>(BoxSize);
					while (ChildPos + 8 <= TrafEnd)
					{
						uint64 ChildSize = ReadBE32(Buffer.GetData() + ChildPos);
						const uint32 ChildType = ReadBE32(Buffer.GetData() + ChildPos + 4);
						uint32 ChildHeader = 8;
						if (ChildSize == 1)
						{
							if (ChildPos + 16 > TrafEnd)
							{
								return false;
							}
							ChildSize = ReadBE64(Buffer.GetData() + ChildPos + 8);
							ChildHeader = 16;
						}
						if (ChildSize < ChildHeader || ChildSize > static_cast<uint64>(TrafEnd - ChildPos))
						{
							return false;
						}
						if (ChildType == TfhdType)
						{
							const int64 Payload = ChildPos + ChildHeader;
							const int64 PayloadLen = static_cast<int64>(ChildSize) - ChildHeader;
							if (PayloadLen < 8)
							{
								return false;
							}
							const uint32 Flags = ReadBE32(Buffer.GetData() + Payload) & 0x00FFFFFFu;
							if ((Flags & 0x000001u) != 0)
							{
								if (PayloadLen < 16)
								{
									return false;
								}
								const uint64 BaseDataOffset = ReadBE64(Buffer.GetData() + Payload + 8);
								if (BaseDataOffset < static_cast<uint64>(MdatDataStart) || BaseDataOffset >= static_cast<uint64>(MdatEnd))
								{
									return false;
								}
							}
						}
						ChildPos += static_cast<int64>(ChildSize);
					}
				}
				Pos += static_cast<int64>(BoxSize);
			}
			return true;
		}
	}

	bool RecoverPartialMp4(const FString& PartialPath, FMp4RecoveryResult& OutResult, FString& OutError)
	{
		OutResult = FMp4RecoveryResult();
		const FString Destination = PartialPath.EndsWith(TEXT(".partial")) ? PartialPath.LeftChop(8) : PartialPath;
		Private::FOutputReservation Reservation;
		if (!Reservation.TryReserve(PartialPath, Destination, OutError))
		{
			return false;
		}
		IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
#if PLATFORM_UNIX
		// Unix OpenRead retries with other casings. OpenMappedEx2 opens the literal path
		// without creating a file or mapping any data, matching the spelling OpenWrite uses.
		if (PlatformFile.OpenMappedEx2(*PartialPath).HasError())
		{
			OutError = FString::Printf(TEXT("no partial recording with the exact spelling '%s'"), *PartialPath);
			return false;
		}
#endif
		int64 KeepBytes = 0;
		int64 FileSize = 0;
		{
			TUniquePtr<IFileHandle> Handle(PlatformFile.OpenRead(*PartialPath));
			if (!Handle.IsValid())
			{
				OutError = FString::Printf(TEXT("could not open \"%s\""), *PartialPath);
				return false;
			}
			FileSize = Handle->Size();

			// Walk the top-level boxes; a fragment counts once its `moof` and the `mdat` after it are both complete.
			int64 Offset = 0;
			bool bSawMoov = false;
			bool bPendingMoof = false;
			int64 PendingMoofOffset = 0;
			int64 PendingMoofSize = 0;
			while (Offset + 8 <= FileSize)
			{
				uint8 Header[16];
				if (!Handle->Seek(Offset) || !Handle->Read(Header, 8))
				{
					OutError = FString::Printf(TEXT("could not read \"%s\" at offset %lld"), *PartialPath, Offset);
					return false;
				}
				uint64 BoxSize = Private::ReadBE32(Header);
				const uint32 Type = Private::ReadBE32(Header + 4);
				uint32 HeaderSize = 8;
				if (BoxSize == 1)
				{
					if (Offset + 16 > FileSize)
					{
						break;
					}
					if (!Handle->Read(Header + 8, 8))
					{
						OutError = FString::Printf(TEXT("could not read extended box header in \"%s\" at offset %lld"), *PartialPath, Offset);
						return false;
					}
					BoxSize = Private::ReadBE64(Header + 8);
					HeaderSize = 16;
				}
				if (BoxSize < HeaderSize || BoxSize > static_cast<uint64>(FileSize - Offset))
				{
					break;
				}
				const int64 BoxStart = Offset;
				const int64 SignedSize = static_cast<int64>(BoxSize);
				constexpr uint32 Moov = MP4Utilities::MakeBoxAtom('m', 'o', 'o', 'v');
				constexpr uint32 Moof = MP4Utilities::MakeBoxAtom('m', 'o', 'o', 'f');
				constexpr uint32 Mdat = MP4Utilities::MakeBoxAtom('m', 'd', 'a', 't');
				Offset += SignedSize;
				if (Type == Moov)
				{
					bSawMoov = true;
					KeepBytes = Offset;
				}
				else if (Type == Moof)
				{
					bPendingMoof = true;
					PendingMoofOffset = BoxStart;
					PendingMoofSize = SignedSize;
				}
				else if (Type == Mdat && bPendingMoof)
				{
					bool bMoofReadError = false;
					if (!Private::AreMoofOffsetsPatched(*Handle, PendingMoofOffset, PendingMoofSize, BoxStart + HeaderSize, Offset, bMoofReadError))
					{
						if (bMoofReadError)
						{
							OutError = FString::Printf(TEXT("could not read moof box in \"%s\" at offset %lld"), *PartialPath, PendingMoofOffset);
							return false;
						}
						break;
					}
					bPendingMoof = false;
					++OutResult.CompleteFragments;
					KeepBytes = Offset;
				}
				else if (!bPendingMoof && Type != Mdat)
				{
					KeepBytes = Offset;
				}
			}
			if (!bSawMoov || OutResult.CompleteFragments == 0)
			{
				OutError = FString::Printf(TEXT("\"%s\" has no complete fragment to recover"), *PartialPath);
				return false;
			}
		}

		OutResult.BytesKept = KeepBytes;
		OutResult.BytesTrimmed = FileSize - KeepBytes;
		OutResult.RecoveredPath = Destination;
		if (OutResult.RecoveredPath != PartialPath && IFileManager::Get().FileExists(*OutResult.RecoveredPath))
		{
			OutError = FString::Printf(TEXT("\"%s\" already exists; refusing to overwrite it with \"%s\""), *OutResult.RecoveredPath, *PartialPath);
			return false;
		}
		if (KeepBytes < FileSize)
		{
			TUniquePtr<IFileHandle> Handle(PlatformFile.OpenWrite(*PartialPath, true, false));
			if (!Handle.IsValid() || Handle->Size() != FileSize || !Handle->Truncate(KeepBytes))
			{
				OutError = FString::Printf(TEXT("could not trim \"%s\""), *PartialPath);
				return false;
			}
		}
		// Recovered files keep ISO/IEC 14496-12 fragmented MP4 semantics (mvhd.duration == 0 without mehd);
		// duration is carried by the preserved moof/mdat fragments rather than rewriting movie timing boxes.
		if (OutResult.RecoveredPath != PartialPath && !IFileManager::Get().Move(*OutResult.RecoveredPath, *PartialPath, false, true))
		{
			OutError = FString::Printf(TEXT("trimmed \"%s\" but could not rename it to \"%s\""), *PartialPath, *OutResult.RecoveredPath);
			return false;
		}
		Reservation.ForgetPreviousOwners();
		return true;
	}
}
