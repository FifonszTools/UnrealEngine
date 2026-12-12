// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"
#include "Containers/Set.h"
#include "HAL/CriticalSection.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "RealtimeRecorderTypes.h"

namespace UE::RealtimeRecorder::Private
{
	/** Reserve both MP4 names within this process during writing or recovery. */
	class FOutputReservation
	{
	public:
		FOutputReservation() = default;
		FOutputReservation(const FOutputReservation&) = delete;
		FOutputReservation& operator=(const FOutputReservation&) = delete;
		~FOutputReservation() { Release(); }

		bool TryReserve(const FString& Path, const FString& OtherPath, FString& OutError)
		{
			if (ContainsLink(Path) || (OtherPath != Path && ContainsLink(OtherPath)))
			{
				OutError = FString::Printf(TEXT("recording output cannot target a linked path: '%s'"), *Path);
				return false;
			}
			FScopeLock Lock(&Mutex);
			const FString First = Canonicalize(Path);
			const FString Second = Canonicalize(OtherPath);
			if (!Keys.IsEmpty() || Active.Contains(First) || Active.Contains(Second))
			{
				OutError = FString::Printf(TEXT("another recording is already active for '%s'"), *Path);
				return false;
			}
			Keys = { First, Second };
			Active.Append(Keys);
			return true;
		}

		// A recovered file no longer belongs to either previous recording.
		void ForgetPreviousOwners() const
		{
			FScopeLock Lock(&Mutex);
			for (const FString& Key : Keys)
			{
				Owners.Remove(Key);
			}
		}

		void Release()
		{
			FScopeLock Lock(&Mutex);
			for (const FString& Key : Keys)
			{
				Active.Remove(Key);
			}
			Keys.Reset();
		}

		static bool ContainsLink(const FString& Path)
		{
			FString Current = FPaths::ConvertRelativePathToFull(Path);
			FPaths::NormalizeDirectoryName(Current);
			while (!Current.IsEmpty())
			{
				if (IFileManager::Get().IsSymlink(*Current))
				{
					return true;
				}
				FString Parent = FPaths::GetPath(Current);
				if (Parent == Current)
				{
					break;
				}
				Current = MoveTemp(Parent);
			}
			return false;
		}

	private:
		static FString Canonicalize(const FString& Path)
		{
			FString Key = FPaths::ConvertRelativePathToFull(Path);
			FPaths::RemoveDuplicateSlashes(Key);
			FPaths::NormalizeDirectoryName(Key);
#if PLATFORM_WINDOWS || PLATFORM_MAC
			Key.ToLowerInline();
#endif
			return Key;
		}

		// Canonicalize already folds case on Windows and Mac. FString equality would fold it everywhere.
		struct FOwnerKeyFuncs : TDefaultMapHashableKeyFuncs<FString, const FRecordedFile*, false>
		{
			static bool Matches(const FString& A, const FString& B) { return A.Equals(B, ESearchCase::CaseSensitive); }
		};

		inline static FCriticalSection Mutex;
		inline static TSet<FString> Active;
		friend class UE::RealtimeRecorder::FRecordedFile;
		// Identity only. The last reference removes its own entry under Mutex.
		inline static TMap<FString, const FRecordedFile*, FDefaultSetAllocator, FOwnerKeyFuncs> Owners;
		TArray<FString> Keys;
	};
}
