// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	EditorShaderStableInfo.h: Declaration of FEditorShaderStableInfo
=============================================================================*/

#pragma once

#include "ShaderCodeLibrary.h"

#if WITH_EDITOR

#define UE_API SHADERLIBRARYBUILD_API

/*
 * See also FEditorShaderCodeArchive.
 */
class FEditorShaderStableInfo
{
public:
	UE_API FEditorShaderStableInfo(FName InFormat);

	UE_API void OpenLibrary(FString const& Name);

	UE_API void CloseLibrary(FString const& Name);

	enum class EMergeRule
	{
		/** If the key already exists, do not modify it, keep the existing value. */
		KeepExisting,
		/**
		 * If the key already exists, compare whether the output hash is different. If different,
		 * log a warning and keep the existing value. If the same, overwrite the existing value
		 * with the new value.
		 */
		OverwriteUnmodifiedWarnModified,
	};

	UE_API void AddShader(FStableShaderKeyAndValue& StableKeyValue, EMergeRule MergeRule);

	UE_API void AddShaderCodeLibraryFromDirectory(const FString& BaseDir, EMergeRule MergeRule);

	FORCEINLINE void FinishPopulate(FString const& OutputDir)
	{
		AddExistingShaderCodeLibrary(OutputDir);
	}

	UE_API bool SaveToDisk(FString const& OutputDir, FString& OutSCLCSVPath);

	UE_API bool HasDataToCopy() const;

	UE_API void CopyToCompactBinary(FCbWriter& Writer);

	UE_API bool AppendFromCompactBinary(FCbFieldView Field);

private:
	UE_API void AddExistingShaderCodeLibrary(FString const& OutputDir);

private:
	FName FormatName;
	FString LibraryName;
	FStableShaderSet StableMap;
	/** Copies of elements in StableMap that have not yet been copied to the CookCoordinator. Used only by MultiprocessCookWorkers. */
	FStableShaderSet StableMapsToCopy;
	/** True if CopyToCompactBinary has been called, otherwise false. If false we avoid doing some tracking since it might never be used. */
	bool bHasCopied = false;

};

#undef UE_API

#endif // WITH_EDITOR
