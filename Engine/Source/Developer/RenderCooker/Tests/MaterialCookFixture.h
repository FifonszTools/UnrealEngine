// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_LOW_LEVEL_TESTS && WITH_EDITOR

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Templates/Casts.h"
#include "Templates/Function.h"
#include "UObject/WeakObjectPtrTemplates.h"

class UClass;
class UObject;
class UPackage;

namespace UE::Cook::Tests
{

// Assets for the material cook scenario, made in memory in the process without Engine. Their packages live under a mount
// point of the fixture's own, which it removes with its files, and a reload comes from the saved file.
class FMaterialCookFixture
{
public:
	FMaterialCookFixture();
	~FMaterialCookFixture();

	FMaterialCookFixture(const FMaterialCookFixture&) = delete;
	FMaterialCookFixture& operator=(const FMaterialCookFixture&) = delete;

	// A new package, /MaterialCookTests/<Name>.
	UPackage* NewPackage(const TCHAR* Name);

	// A new asset in Package, flagged as a saved asset is.
	template <typename T>
	T* NewAsset(UPackage& Package, const TCHAR* Name)
	{
		return CastChecked<T>(NewAsset(T::StaticClass(), Package, Name));
	}

	// Saves Package, takes it and its objects out of memory, and loads the object ObjectName back from the file. Pointers
	// into the saved package are invalid afterwards. Null if the save or the load fails.
	template <typename T>
	T* SaveAndReload(UPackage& Package, const TCHAR* ObjectName)
	{
		return Cast<T>(SaveAndReload(Package, ObjectName));
	}

	// As SaveAndReload, but EditSavedFile gets the file name of the saved package before the load, to change the file as an
	// older version of the asset would have it.
	template <typename T>
	T* SaveEditAndReload(UPackage& Package, const TCHAR* ObjectName, TFunctionRef<void(const FString& Filename)> EditSavedFile)
	{
		return Cast<T>(SaveAndReload(Package, ObjectName, &EditSavedFile));
	}

private:
	UObject* NewAsset(UClass* Class, UPackage& Package, const TCHAR* Name);
	UObject* SaveAndReload(UPackage& Package, const TCHAR* ObjectName, TFunctionRef<void(const FString&)>* EditSavedFile = nullptr);

	FString RootDir;
	FString ContentDir;
	TArray<TWeakObjectPtr<UPackage>> Packages;
};

} // namespace UE::Cook::Tests

#endif // WITH_LOW_LEVEL_TESTS && WITH_EDITOR
