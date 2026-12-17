// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/SharedPointer.h"
#include "Misc/Paths.h"
#include "SCFile.generated.h"

UENUM()
enum ESCFileState : int64
{
	Edit,
	Add,
	Delete,
	Integrate,
	Unknown
};

class FSCFile final : public TSharedFromThis<class FSCFile>
{
public:
	FSCFile(const FString& InFilename, const FString& InDepotPath, ESCFileState InState, const FString& InFileType = FString(), const FString& InMovedFile = FString(), const FString& InShelvedDigest = FString())
	: Filename(InFilename)
	, DepotPath(InDepotPath)
	, FileType(InFileType)
	, MovedFile(InMovedFile)
	, ShelvedDigest(InShelvedDigest)
	, State(InState)
	{
		FPaths::NormalizeFilename(Filename);
		FPaths::NormalizeFilename(DepotPath);
		FPaths::NormalizeFilename(MovedFile);
	}
	~FSCFile() {}

	const FString& GetFilename() const { return Filename; }
	const FString& GetDepotPath() const { return DepotPath; }
	const FString& GetFileType() const { return FileType; }
	ESCFileState GetState() const { return State; }

	// Depot path of the paired half of a move/rename. Empty for non-move files.
	// Orthogonal to State: a move/add is still Add, a move/delete still Delete.
	const FString& GetMovedFile() const { return MovedFile; }
	bool IsMove() const { return !MovedFile.IsEmpty(); }
	void UpdateState(ESCFileState NewState) { State = NewState; }
	void UpdateFilename(FString NewFilename) { FPaths::NormalizeFilename(NewFilename); Filename = MoveTemp(NewFilename); }
	void UpdateFileType(const FString& NewFileType) { FileType = NewFileType; }

	const FString& GetShelvedDigest() const { return ShelvedDigest; }
	void UpdateShelvedDigest(const FString& NewShelvedDigest) { ShelvedDigest = NewShelvedDigest; }

	// Whatever is stored describes the shelf as it was, so a reshelve drops it rather than carrying it forward.
	void ResetDigest() { ShelvedDigest.Reset(); }

	bool IsAdded() const { return State == ESCFileState::Add; };
	bool IsCheckedOut() const { return State == ESCFileState::Edit || State == ESCFileState::Unknown; }
	bool IsIntegrate() const { return State == ESCFileState::Integrate; }	
	bool IsDeleted() const { return State == ESCFileState::Delete; }

	// p4's stored digest only equals a raw local MD5 for binary without keyword expansion.
	bool CanCompareLocalMD5() const
	{
		int32 PlusIndex = INDEX_NONE;
		const bool bHasModifiers = FileType.FindChar(TCHAR('+'), PlusIndex);

		if (!(bHasModifiers ? FileType.Left(PlusIndex) : FileType).Equals(TEXT("binary"), ESearchCase::CaseSensitive))
		{
			return false;
		}

		return !bHasModifiers || !FileType.RightChop(PlusIndex + 1).Contains(TEXT("k"), ESearchCase::IgnoreCase);
	}

private:
	FString Filename;
	FString DepotPath;
	FString FileType;
	FString MovedFile;
	FString ShelvedDigest;
	ESCFileState State;
};

using FSCFileRef = TSharedRef<FSCFile>;
