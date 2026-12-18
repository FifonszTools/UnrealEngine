// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Api/VerseCodeModelHeld.h"

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Misc/AssertionMacros.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"

TWeakPtr<FVerseCodeModelClass> FVerseCodeModelHeld::FindClass(const UE::Core::FVersePath& VersePath) const
{
	check(IsInGameThread());

	const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.FindClassInstance(VersePath);
	if (Instance == nullptr || (*Instance)->IsDeclarationRemoved())
	{
		return nullptr;
	}

	return *Instance;
}

EVersePathKind FVerseCodeModelHeld::GetVersePathKind(const UE::Core::FVersePath& VersePath) const
{
	check(IsInGameThread());

	if (CodeModel.ModuleInstances.Contains(VersePath))
	{
		return EVersePathKind::Module;
	}

	const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.FindClassInstance(VersePath);
	return Instance != nullptr ? UE::VerseCodeModel::Private::ToVersePathKind((*Instance)->GetClassKind()) : EVersePathKind::Unknown;
}

void FVerseCodeModelHeld::GatherModifiedVersePaths(TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	check(IsInGameThread());

	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Class : CodeModel.ClassInstances)
	{
		if (Class.Value->IsModified())
		{
			OutVersePaths.Add(Class.Key);
		}
	}

	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelVerseModule>>& Module : CodeModel.ModuleInstances)
	{
		if (Module.Value->IsModified())
		{
			OutVersePaths.Add(Module.Key);
		}
	}
}
