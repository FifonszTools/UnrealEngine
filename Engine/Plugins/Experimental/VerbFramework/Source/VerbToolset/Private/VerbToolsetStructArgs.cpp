// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerbToolsetStructArgs.h"

#include "UObject/UnrealType.h"
#include "VerbToolsetWorld.h"

namespace UE::VerbToolset
{
	bool ValidateStructArgument(const FInstancedStruct& Argument, const UScriptStruct* BaseStruct, const TCHAR* ArgumentName, const bool bAllowBase)
	{
		if (!Argument.IsValid())
		{
			RaiseToolError(FString::Printf(TEXT("%s is empty: pass an object with \"_structType\" set to the struct path (see DescribeVerbVocabulary)."), ArgumentName));
			return false;
		}

		const UScriptStruct* Struct = Argument.GetScriptStruct();
		if (!Struct->IsChildOf(BaseStruct))
		{
			RaiseToolError(FString::Printf(TEXT("%s is a %s, which is not a %s."),
				ArgumentName, *Struct->GetPathName(), *BaseStruct->GetName()));
			return false;
		}

		if (!bAllowBase && Struct == BaseStruct)
		{
			RaiseToolError(FString::Printf(TEXT("%s is the base %s; pass a concrete child struct."), ArgumentName, *BaseStruct->GetName()));
			return false;
		}
		return true;
	}

	void AblateFields(const FConstStructView Struct, const TCHAR* Owner, const bool bBaseline,
		TFunctionRef<bool(FConstStructView)> Evaluate, TArray<FVerbFieldInfluence>& OutInfluences)
	{
		if (!Struct.IsValid())
		{
			return;
		}

		const UScriptStruct* ScriptStruct = Struct.GetScriptStruct();
		FInstancedStruct Default;
		Default.InitializeAs(ScriptStruct);

		int32 NumVisited = 0;
		for (TFieldIterator<FProperty> It(ScriptStruct, EFieldIterationFlags::IncludeSuper); It && NumVisited < MaxAblatedFieldsPerStruct; ++It, ++NumVisited)
		{
			const FProperty* Property = *It;
			if (Property->Identical_InContainer(Struct.GetMemory(), Default.GetMemory()))
			{
				continue;
			}

			FVerbFieldInfluence& Influence = OutInfluences.AddDefaulted_GetRef();
			Influence.Owner = Owner;
			Influence.Field = Property->GetName();
			// Delta == Data forces the export: with a null delta, a value identical to zero (0, None, false) exports as "".
			Property->ExportText_InContainer(0, Influence.ValueText, Struct.GetMemory(), Struct.GetMemory(), nullptr, PPF_None);
			Property->ExportText_InContainer(0, Influence.DefaultText, Default.GetMemory(), Default.GetMemory(), nullptr, PPF_None);

			FInstancedStruct Copy;
			Copy.InitializeAs(ScriptStruct, Struct.GetMemory());
			Property->CopyCompleteValue_InContainer(Copy.GetMutableMemory(), Default.GetMemory());
			Influence.bFlipsVerdict = Evaluate(FConstStructView(Copy)) != bBaseline;
		}
	}
}
