// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BPVerseInteropBindingRules.h"

#include "HAL/IConsoleManager.h"
#include "Misc/ConfigCacheIni.h"
#include "UObject/Class.h"
#include "UObject/EnumProperty.h"
#include "UObject/StrProperty.h"
#include "UObject/TextProperty.h"
#include "UObject/UnrealType.h"

#include "SolarisCoreDelegates.h"

namespace Verse::BPVerseInterop
{

bool IsInputParameter(const FProperty* Parameter)
{
	return !Parameter->HasAnyPropertyFlags(CPF_ReturnParm)
		&& (!Parameter->HasAnyPropertyFlags(CPF_OutParm) || Parameter->HasAnyPropertyFlags(CPF_ReferenceParm));
}

bool IsOutputParameter(const FProperty* Parameter)
{
	return !Parameter->HasAnyPropertyFlags(CPF_ReturnParm | CPF_ConstParm) && Parameter->HasAnyPropertyFlags(CPF_OutParm);
}

#if WITH_EDITORONLY_DATA
namespace
{
	int32 CVar_Verse_Reflection_DevelopmentMode = -1;
	FAutoConsoleVariableRef CVarDevelopmentMode(
		TEXT("verse.reflection.DevelopmentMode"),
		CVar_Verse_Reflection_DevelopmentMode,
		TEXT("Whether reflected calls to DevelopmentOnly functions are compiled. -1: Blueprint's rule (compiled outside the cook commandlet, ")
		TEXT("and under it when the cooker setting bCompileBlueprintsInDevelopmentMode is on). 0: compiled to nothing. 1: compiled."));

	bool IsNamedBy(const UFunction& Function, const TCHAR* Key, const FString& Name)
	{
		const FString* Value = Function.FindMetaData(Key);
		return Value != nullptr && *Value == Name;
	}

	bool IsListedBy(const UFunction& Function, const TCHAR* Key, const FString& Name)
	{
		const FString* Value = Function.FindMetaData(Key);
		if (Value == nullptr)
		{
			return false;
		}
		TArray<FString> Names;
		Value->ParseIntoArray(Names, TEXT(","));
		for (FString& Listed : Names)
		{
			Listed.TrimStartAndEndInline();
			if (Listed == Name)
			{
				return true;
			}
		}
		return false;
	}

	// Whether Blueprint's pin default for the parameter (UEdGraphSchema_K2::FindFunctionParameterDefaultValue: the
	// `meta=(<Name>=...)` value, else the C++ default UHT records as `CPP_Default_<Name>`) is absent or the type's zero in
	// UHT's spelling: "false", a zero number, "None" for an object or a name, an empty string or text. An enumerator is
	// never taken for zero.
	bool HasZeroDefault(const UFunction& Function, const FProperty& Parameter)
	{
		const FString* Default = Function.FindMetaData(*Parameter.GetName());
		if (Default == nullptr)
		{
			Default = Function.FindMetaData(*(TEXT("CPP_Default_") + Parameter.GetName()));
		}
		if (Default == nullptr)
		{
			return true;
		}
		const FString Text = Default->TrimStartAndEnd();
		if (Parameter.IsA<FBoolProperty>())
		{
			return Text == TEXT("false");
		}
		if (Parameter.IsA<FEnumProperty>() || (Parameter.IsA<FByteProperty>() && CastFieldChecked<FByteProperty>(&Parameter)->Enum))
		{
			return false;
		}
		if (Parameter.IsA<FNumericProperty>())
		{
			return Text.IsNumeric() && FCString::Atod(*Text) == 0.0;
		}
		if (Parameter.IsA<FNameProperty>() || Parameter.IsA<FObjectPropertyBase>() || Parameter.IsA<FInterfaceProperty>())
		{
			return Text == TEXT("None");
		}
		if (Parameter.IsA<FStrProperty>() || Parameter.IsA<FTextProperty>())
		{
			return Text.IsEmpty();
		}
		return false;
	}
}
#endif

EHiddenParameter GetHiddenParameter(const UFunction& Function, const FProperty& Parameter)
{
	if (!IsInputParameter(&Parameter) || IsOutputParameter(&Parameter))
	{
		return EHiddenParameter::None;
	}
	if (IsLatentInfoParameter(Function, Parameter))
	{
		return EHiddenParameter::LatentInfo;
	}
#if WITH_EDITORONLY_DATA
	const FString Name = Parameter.GetName();
	if (IsNamedBy(Function, TEXT("WorldContext"), Name))
	{
		return EHiddenParameter::WorldContext;
	}
	const bool bHidden = IsListedBy(Function, TEXT("HidePin"), Name) || IsListedBy(Function, TEXT("InternalUseParam"), Name);
	if (!bHidden || IsNamedBy(Function, TEXT("DefaultToSelf"), Name))
	{
		return EHiddenParameter::None;
	}
	return HasZeroDefault(Function, Parameter) ? EHiddenParameter::Default : EHiddenParameter::None;
#else
	return EHiddenParameter::None;
#endif
}

bool CanImplementInterface(const UClass& Interface)
{
#if WITH_EDITORONLY_DATA
	if (Interface.HasMetaData(TEXT("CannotImplementInterfaceInBlueprint")))
	{
		return false;
	}
	static const FName IsBlueprintBase(TEXT("IsBlueprintBase"));
	return !Interface.HasMetaDataHierarchical(IsBlueprintBase) || Interface.GetBoolMetaDataHierarchical(IsBlueprintBase);
#else
	return true;
#endif
}

bool IsDevelopmentOnlyStripped(const UFunction& Function)
{
#if WITH_EDITORONLY_DATA
	if (!Function.HasMetaData(TEXT("DevelopmentOnly")))
	{
		return false;
	}
	if (CVar_Verse_Reflection_DevelopmentMode >= 0)
	{
		return CVar_Verse_Reflection_DevelopmentMode == 0;
	}
	bool bCookInDevelopmentMode = true;
	GConfig->GetBool(TEXT("/Script/UnrealEd.CookerSettings"), TEXT("bCompileBlueprintsInDevelopmentMode"), bCookInDevelopmentMode, GEngineIni);
	return IsRunningCookCommandlet() && !bCookInDevelopmentMode;
#else
	return false;
#endif
}

bool IsDecidesFunction(const UFunction& Function)
{
	if (!Function.HasAnyFunctionFlags(FUNC_BlueprintPure))
	{
		return false;
	}
	const FProperty* ReturnProperty = Function.GetReturnProperty();
	if (ReturnProperty == nullptr || !ReturnProperty->IsA<FBoolProperty>())
	{
		return false;
	}
	for (TFieldIterator<FProperty> ParamIt(&Function, EFieldIterationFlags::None); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
	{
		if (IsOutputParameter(*ParamIt))
		{
			return true;
		}
	}
	return false;
}

UFunction* FindBlueprintAccessor(const FProperty& Property, bool bSetter)
{
#if WITH_EDITORONLY_DATA
	const FString* AccessorName = Property.FindMetaData(bSetter ? TEXT("BlueprintSetter") : TEXT("BlueprintGetter"));
	const UClass* OwnerClass = Property.GetOwnerClass();
	if (AccessorName != nullptr && !AccessorName->IsEmpty() && OwnerClass != nullptr)
	{
		return OwnerClass->FindFunctionByName(FName(**AccessorName));
	}
#endif
	return nullptr;
}

FProperty* FindReflectedProperty(const UStruct& Owner, const TCHAR* VerseName)
{
	// The by-name search, with the one spelling difference folded in: a reflected field's Verse name is its authored name
	// (UStruct::GetAuthoredNameForField), which is the property's own name for every type but a struct asset.
	for (TFieldIterator<FProperty> It(&Owner); It; ++It)
	{
		if (Owner.GetAuthoredNameForField(*It).Equals(VerseName, ESearchCase::CaseSensitive))
		{
			return *It;
		}
	}
	return nullptr;
}

bool IsDelegateOperationAllowed(const FMulticastDelegateProperty& Property, EDelegateOperation Operation)
{
	return Property.HasAnyPropertyFlags(Operation == EDelegateOperation::Call ? CPF_BlueprintCallable : CPF_BlueprintAssignable);
}

const FStructProperty* FindLatentInfoParameter(const UFunction& Function)
{
#if WITH_ENGINE
	const UScriptStruct* LatentInfoStruct = Verse::FBPVerseRuntimeDelegates::GetLatentActionInfoStruct.IsBound() ? Verse::FBPVerseRuntimeDelegates::GetLatentActionInfoStruct.Execute() : nullptr;
	if (ensureMsgf(LatentInfoStruct, TEXT("FBPVerseRuntimeDelegates::GetLatentActionInfoStruct is not bound, so `%s` is treated as not latent."), *Function.GetPathName()))
	{
		for (TFieldIterator<FStructProperty> ParamIt(&Function, EFieldIterationFlags::None); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
		{
			if (!ParamIt->HasAnyPropertyFlags(CPF_ReturnParm) && ParamIt->Struct == LatentInfoStruct)
			{
				return *ParamIt;
			}
		}
	}
#endif
	return nullptr;
}

bool IsLatentFunction(const UFunction& Function)
{
	if (FindLatentInfoParameter(Function) == nullptr)
	{
		return false;
	}
#if WITH_EDITORONLY_DATA
	return Function.HasMetaData(TEXT("Latent"));
#else
	return true;
#endif
}

bool IsLatentInfoParameter(const UFunction& Function, const FProperty& Parameter)
{
	return IsLatentFunction(Function) && FindLatentInfoParameter(Function) == &Parameter;
}

} // namespace Verse::BPVerseInterop
