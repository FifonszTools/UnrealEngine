// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/Paths.h"

/**
 * The source files whose classes the model last read from another model's program, as FVerseCodeModelSource::AdoptFileFrom
 * does, rather than from its own, and where their texts declared classes. Only paths: nothing of the other model is kept.
 */
class FVerseCodeModelAdoptedFiles
{
public:
	FVerseCodeModelAdoptedFiles() = default;

	UE_NONCOPYABLE(FVerseCodeModelAdoptedFiles);

	/** Whether two paths name the same file, as this class keys files: full, as the file system compares them. */
	static bool IsSameFile(const FString& FilePath, const FString& OtherFilePath)
	{
		return FPaths::IsSamePath(ToKey(FilePath), ToKey(OtherFilePath));
	}

	bool IsEmpty() const
	{
		return FilePaths.IsEmpty();
	}

	/** FilePath as GetClassSourceFilePath gives it, compared as a full path. */
	bool Contains(const FString& FilePath) const
	{
		return !FilePath.IsEmpty() && FilePaths.Contains(ToKey(FilePath));
	}

	void Add(const FString& FilePath)
	{
		FilePaths.Add(ToKey(FilePath));
	}

	void Remove(const FString& FilePath)
	{
		FilePaths.Remove(ToKey(FilePath));
	}

	void Empty()
	{
		FilePaths.Empty();
		DeclaringFilePaths.Empty();
	}

	/**
	 * Records that the adopted text of FilePath declares a class at ClassVersePath, the path the class is compiled at.
	 * Kept until Empty, through Remove and a later adoption of the file: the undo of an adoption puts back classes an
	 * earlier text declared, which have to find their file again.
	 */
	void AddDeclaredClass(const FString& FilePath, const UE::Core::FVersePath& ClassVersePath)
	{
		DeclaringFilePaths.Add(ClassVersePath, FilePath);
	}

	/** The file whose adopted text declared a class at ClassVersePath, whether or not the file is still adopted; empty when none did. */
	FString FindDeclaringFilePath(const UE::Core::FVersePath& ClassVersePath) const
	{
		const FString* FilePath = DeclaringFilePaths.Find(ClassVersePath);
		return FilePath != nullptr ? *FilePath : FString();
	}

private:
	static FString ToKey(const FString& FilePath)
	{
		FString Key = FPaths::ConvertRelativePathToFull(FilePath);
		FPaths::NormalizeFilename(Key);
		return Key;
	}

	/** Full paths. */
	TSet<FString> FilePaths;

	/** As given to AddDeclaredClass, by the compiled path of the class. */
	TMap<UE::Core::FVersePath, FString> DeclaringFilePaths;
};
