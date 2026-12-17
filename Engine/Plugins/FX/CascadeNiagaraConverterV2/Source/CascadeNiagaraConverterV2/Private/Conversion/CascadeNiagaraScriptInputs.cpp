// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Conversion/CascadeNiagaraScriptInputs.h"

#include "Core/CascadeNiagaraConversionContexts.h"

#include "NiagaraClipboard.h"
#include "NiagaraDataInterfaceCurve.h"
#include "NiagaraDataInterfaceVector2DCurve.h"
#include "NiagaraDataInterfaceVectorCurve.h"
#include "NiagaraDataInterfaceVector4Curve.h"
#include "NiagaraTypes.h"
#include "Engine/UserDefinedEnum.h"

namespace CascadeConv
{
	FName GetNiagaraScriptInputTypeName(ECascadeConvScriptInputType InputType)
	{
		switch (InputType)
		{
		case ECascadeConvScriptInputType::Int:			return FNiagaraTypeDefinition::GetIntDef().GetFName();
		case ECascadeConvScriptInputType::Float:		return FNiagaraTypeDefinition::GetFloatDef().GetFName();
		case ECascadeConvScriptInputType::Vec2:			return FNiagaraTypeDefinition::GetVec2Def().GetFName();
		case ECascadeConvScriptInputType::Vec3:			return FNiagaraTypeDefinition::GetVec3Def().GetFName();
		case ECascadeConvScriptInputType::Vec4:			return FNiagaraTypeDefinition::GetVec4Def().GetFName();
		case ECascadeConvScriptInputType::LinearColor:	return FNiagaraTypeDefinition::GetColorDef().GetFName();
		case ECascadeConvScriptInputType::Matrix:		return FNiagaraTypeDefinition::GetMatrix4Def().GetFName();
		case ECascadeConvScriptInputType::Quaternion:	return FNiagaraTypeDefinition::GetQuatDef().GetFName();
		case ECascadeConvScriptInputType::Bool:			return FNiagaraTypeDefinition::GetBoolDef().GetFName();
		case ECascadeConvScriptInputType::Position:		return FNiagaraTypeDefinition::GetPositionDef().GetFName();
		default: break;
		}
		ensureMsgf(false, TEXT("Tried to get FName for unknown ECascadeConvScriptInputType!"));
		return FName();
	}

	FAssetData CreateAssetData(const FString& InPath)
	{
		FAssetData Out;
		FSoftObjectPath Path;
		Path.SetPath(InPath);
		if (UObject* Obj = Path.TryLoad())
		{
			Out = FAssetData(Obj);
		}
		else
		{
			UE_LOGF(LogScript, Error, "Failed to make path %ls", *InPath);
		}
		return Out;
	}

	UCascadeConvScriptInput* CreateScriptInputLinkedEnum(const FString& ParameterNameString, const FString& UserDefinedEnumAssetPath)
	{
		UUserDefinedEnum* UserDefinedEnum = LoadObject<UUserDefinedEnum>(nullptr, *UserDefinedEnumAssetPath);
		if (UserDefinedEnum == nullptr)
		{
			return nullptr;
		}

		UNiagaraClipboardFunctionInput* NewInput = UNiagaraClipboardEditorScriptingUtilities::CreateEnumLinkedValueInput(GetTransientPackage(), FName(), false, false, UserDefinedEnum, FName(ParameterNameString));
		if (NewInput != nullptr)
		{
			UCascadeConvScriptInput* Input = NewObject<UCascadeConvScriptInput>();
			Input->Init(NewInput, ECascadeConvScriptInputType::Enum, NewInput->GetTypeDef());
			return Input;
		}
		return nullptr;
	}

	UCascadeConvScriptInput* CreateScriptInputLinkedParameter(FString ParameterNameString, ECascadeConvScriptInputType InputType)
	{
		ensureMsgf(InputType != ECascadeConvScriptInputType::Enum, TEXT("Use CreateScriptInputLinkedEnum for Enum linked parameters"));

		const FName InputTypeName = GetNiagaraScriptInputTypeName(InputType);
		UNiagaraClipboardFunctionInput* NewInput = UNiagaraClipboardEditorScriptingUtilities::CreateLinkedValueInput(GetTransientPackage(), FName(), InputTypeName, false, false, FName(ParameterNameString));
		if (NewInput == nullptr)
		{
			return nullptr;
		}
		const FNiagaraTypeDefinition& TargetTypeDef = UNiagaraClipboardEditorScriptingUtilities::GetRegisteredTypeDefinitionByName(InputTypeName);
		UCascadeConvScriptInput* Input = NewObject<UCascadeConvScriptInput>();
		Input->Init(NewInput, InputType, TargetTypeDef);
		return Input;
	}

	UCascadeConvScriptInput* CreateScriptInputFloat(float Value)
	{
		UNiagaraClipboardFunctionInput* NewInput = UNiagaraClipboardEditorScriptingUtilities::CreateFloatLocalValueInput(GetTransientPackage(), FName(), false, false, Value);
		if (NewInput == nullptr)
		{
			return nullptr;
		}
		UCascadeConvScriptInput* Input = NewObject<UCascadeConvScriptInput>();
		Input->Init(NewInput, ECascadeConvScriptInputType::Float, FNiagaraTypeDefinition::GetFloatDef());
		return Input;
	}

	UCascadeConvScriptInput* CreateScriptInputLinearColor(FLinearColor Value)
	{
		UNiagaraClipboardFunctionInput* NewInput = UNiagaraClipboardEditorScriptingUtilities::CreateColorLocalValueInput(GetTransientPackage(), FName(), false, false, Value);
		if (NewInput == nullptr)
		{
			return nullptr;
		}
		UCascadeConvScriptInput* Input = NewObject<UCascadeConvScriptInput>();
		Input->Init(NewInput, ECascadeConvScriptInputType::LinearColor, FNiagaraTypeDefinition::GetColorDef());
		return Input;
	}

	UCascadeConvScriptInput* CreateScriptInputVec2(FVector2D Value)
	{
		UNiagaraClipboardFunctionInput* NewInput = UNiagaraClipboardEditorScriptingUtilities::CreateVec2LocalValueInput(GetTransientPackage(), FName(), false, false, Value);
		if (NewInput == nullptr)
		{
			return nullptr;
		}
		UCascadeConvScriptInput* Input = NewObject<UCascadeConvScriptInput>();
		Input->Init(NewInput, ECascadeConvScriptInputType::Vec2, FNiagaraTypeDefinition::GetVec2Def());
		return Input;
	}

	UCascadeConvScriptInput* CreateScriptInputVec4(FVector4f Value)
	{
		UNiagaraClipboardFunctionInput* NewInput = UNiagaraClipboardEditorScriptingUtilities::CreateVec4LocalValueInput(GetTransientPackage(), FName(), false, false, Value);
		if (NewInput == nullptr)
		{
			return nullptr;
		}
		UCascadeConvScriptInput* Input = NewObject<UCascadeConvScriptInput>();
		Input->Init(NewInput, ECascadeConvScriptInputType::Vec4, FNiagaraTypeDefinition::GetVec4Def());
		return Input;
	}

	UCascadeConvScriptInput* CreateScriptInputVector(FVector Value)
	{
		UNiagaraClipboardFunctionInput* NewInput = UNiagaraClipboardEditorScriptingUtilities::CreateVec3LocalValueInput(GetTransientPackage(), FName(), false, false, Value);
		if (NewInput == nullptr)
		{
			return nullptr;
		}
		UCascadeConvScriptInput* Input = NewObject<UCascadeConvScriptInput>();
		Input->Init(NewInput, ECascadeConvScriptInputType::Vec3, FNiagaraTypeDefinition::GetVec3Def());
		return Input;
	}

	UCascadeConvScriptInput* CreateScriptInputStruct(UUserDefinedStruct* Value)
	{
		UNiagaraClipboardFunctionInput* NewInput = UNiagaraClipboardEditorScriptingUtilities::CreateStructLocalValueInput(GetTransientPackage(), FName(), false, false, Value);
		if (NewInput != nullptr)
		{
			UCascadeConvScriptInput* Input = NewObject<UCascadeConvScriptInput>();
			Input->Init(NewInput, ECascadeConvScriptInputType::Struct, NewInput->GetTypeDef());
			return Input;
		}
		return nullptr;
	}

	static UNiagaraClipboardFunctionInput* CreateEnumLocalValueInput(UObject* InOuter, FName InInputName, bool bInHasEditCondition, bool bInEditConditionValue, UEnum* InEnumType, int32 InEnumValue)
	{
		FNiagaraTypeDefinition InputType = FNiagaraTypeDefinition(InEnumType);
		TArray<uint8> EnumValue;
		EnumValue.AddUninitialized(sizeof(int32));
		FMemory::Memcpy(EnumValue.GetData(), &InEnumValue, sizeof(int32));

		return const_cast<UNiagaraClipboardFunctionInput*>(UNiagaraClipboardFunctionInput::CreateLocalValue(
			InOuter != nullptr ? InOuter : GetTransientPackage(),
			InInputName,
			InputType,
			bInHasEditCondition ? TOptional<bool>(bInEditConditionValue) : TOptional<bool>(),
			EnumValue));
	}

	UCascadeConvScriptInput* CreateScriptInputEnum(const FString& UserDefinedEnumAssetPath, const FString& UserDefinedEnumValueNameString)
	{
		UUserDefinedEnum* UserDefinedEnum = LoadObject<UUserDefinedEnum>(nullptr, *UserDefinedEnumAssetPath, nullptr);
		if (UserDefinedEnum == nullptr)
		{
			return nullptr;
		}
		const int64 UserDefinedEnumValue = UserDefinedEnum->GetValueByNameString(UserDefinedEnumValueNameString, EGetByNameFlags::CheckAuthoredName);
		if (UserDefinedEnumValue == INDEX_NONE)
		{
			return nullptr;
		}
		if (UserDefinedEnumValue > INT32_MAX)
		{
			ensureMsgf(false, TEXT("Guarding against int64 enums, Niagara may not interact properly with this."));
			return nullptr;
		}

		const int32 Int32UserDefinedEnumValue = static_cast<int32>(UserDefinedEnumValue);
		UEnum* Enum = UserDefinedEnum;
		if (UserDefinedEnumAssetPath == TEXT("/Niagara/Enums/ENiagaraCoordinateSpace.ENiagaraCoordinateSpace"))
		{
			Enum = StaticEnum<ENiagaraCoordinateSpace>();
		}
		UNiagaraClipboardFunctionInput* NewInput = CreateEnumLocalValueInput(GetTransientPackage(), FName(), false, false, Enum, Int32UserDefinedEnumValue);
		if (NewInput != nullptr)
		{
			UCascadeConvScriptInput* Input = NewObject<UCascadeConvScriptInput>();
			Input->Init(NewInput, ECascadeConvScriptInputType::Enum, NewInput->GetTypeDef());
			return Input;
		}
		return nullptr;
	}

	UCascadeConvScriptInput* CreateScriptInputInt(int32 Value)
	{
		UNiagaraClipboardFunctionInput* NewInput = UNiagaraClipboardEditorScriptingUtilities::CreateIntLocalValueInput(GetTransientPackage(), FName(), false, false, Value);
		if (NewInput == nullptr)
		{
			return nullptr;
		}
		UCascadeConvScriptInput* Input = NewObject<UCascadeConvScriptInput>();
		Input->Init(NewInput, ECascadeConvScriptInputType::Int, FNiagaraTypeDefinition::GetIntDef());
		return Input;
	}

	UCascadeConvScriptInput* CreateScriptInputBool(bool Value)
	{
		UNiagaraClipboardFunctionInput* NewInput = UNiagaraClipboardEditorScriptingUtilities::CreateBoolLocalValueInput(GetTransientPackage(), FName(), false, false, Value);
		if (NewInput == nullptr)
		{
			return nullptr;
		}
		UCascadeConvScriptInput* Input = NewObject<UCascadeConvScriptInput>();
		Input->Init(NewInput, ECascadeConvScriptInputType::Bool, FNiagaraTypeDefinition::GetBoolDef());
		return Input;
	}

	UCascadeConvScriptInput* CreateScriptInputFromExisting(const UNiagaraClipboardFunctionInput* Existing, ECascadeConvScriptInputType InputType)
	{
		if (Existing == nullptr) { return nullptr; }
		UCascadeConvScriptInput* Input = NewObject<UCascadeConvScriptInput>();
		Input->Init(const_cast<UNiagaraClipboardFunctionInput*>(Existing), InputType, Existing->InputType);
		return Input;
	}

	UCascadeConvScriptInput* CreateScriptInputDynamic(UCascadeConvScriptContext* DynamicInputScriptContext, ECascadeConvScriptInputType InputType)
	{
		const FName InputTypeName = GetNiagaraScriptInputTypeName(InputType);
		UNiagaraClipboardFunctionInput* NewInput = UNiagaraClipboardEditorScriptingUtilities::CreateDynamicValueInput(
			GetTransientPackage(), FName(), InputTypeName, false, false, FString(), DynamicInputScriptContext->GetScript());

		if (NewInput)
		{
			// CreateDynamicValueInput hardcodes an invalid version (→ exposed version). Stamp the context's
			// resolved version (latest unless explicitly pinned) so the nested dynamic input pastes at the same
			// version its inputs were gathered from.
			NewInput->Dynamic->ScriptVersion = DynamicInputScriptContext->GetScriptVersionGuid();
			NewInput->Dynamic->Inputs = DynamicInputScriptContext->GetClipboardFunctionInputs();
			const FNiagaraTypeDefinition& TargetTypeDef = UNiagaraClipboardEditorScriptingUtilities::GetRegisteredTypeDefinitionByName(InputTypeName);
			UCascadeConvScriptInput* Input = NewObject<UCascadeConvScriptInput>();
			Input->Init(NewInput, InputType, TargetTypeDef);
			Input->StackMessages = DynamicInputScriptContext->GetStackMessages();
			return Input;
		}
		return nullptr;
	}

	UCascadeConvScriptInput* CreateScriptInputDI(UNiagaraDataInterface* Value)
	{
		UNiagaraClipboardFunctionInput* NewInput = UNiagaraClipboardEditorScriptingUtilities::CreateDataValueInput(GetTransientPackage(), FName(), false, false, Value);
		if (NewInput != nullptr)
		{
			UCascadeConvScriptInput* Input = NewObject<UCascadeConvScriptInput>();
			Input->Init(NewInput, ECascadeConvScriptInputType::DataInterface, NewInput->GetTypeDef());
			return Input;
		}
		return nullptr;
	}

	UNiagaraDataInterfaceCurve* CreateFloatCurveDI(const TArray<FCascadeConvRichCurveKey>& Keys)
	{
		UNiagaraDataInterfaceCurve* DI_Curve = NewObject<UNiagaraDataInterfaceCurve>();
		DI_Curve->Curve.SetKeys(FCascadeConvRichCurveKey::KeysToBase(Keys));
		DI_Curve->UpdateLUT();
		return DI_Curve;
	}

	UNiagaraDataInterfaceVector2DCurve* CreateVec2CurveDI(const TArray<FCascadeConvRichCurveKey>& X_Keys, const TArray<FCascadeConvRichCurveKey>& Y_Keys)
	{
		UNiagaraDataInterfaceVector2DCurve* DI_Curve = NewObject<UNiagaraDataInterfaceVector2DCurve>();
		DI_Curve->XCurve.SetKeys(FCascadeConvRichCurveKey::KeysToBase(X_Keys));
		DI_Curve->YCurve.SetKeys(FCascadeConvRichCurveKey::KeysToBase(Y_Keys));
		DI_Curve->UpdateLUT();
		return DI_Curve;
	}

	UNiagaraDataInterfaceVectorCurve* CreateVec3CurveDI(const TArray<FCascadeConvRichCurveKey>& X_Keys, const TArray<FCascadeConvRichCurveKey>& Y_Keys, const TArray<FCascadeConvRichCurveKey>& Z_Keys)
	{
		UNiagaraDataInterfaceVectorCurve* DI_Curve = NewObject<UNiagaraDataInterfaceVectorCurve>();
		DI_Curve->XCurve.SetKeys(FCascadeConvRichCurveKey::KeysToBase(X_Keys));
		DI_Curve->YCurve.SetKeys(FCascadeConvRichCurveKey::KeysToBase(Y_Keys));
		DI_Curve->ZCurve.SetKeys(FCascadeConvRichCurveKey::KeysToBase(Z_Keys));
		DI_Curve->UpdateLUT();
		return DI_Curve;
	}

	UNiagaraDataInterfaceVector4Curve* CreateVec4CurveDI(const TArray<FCascadeConvRichCurveKey>& X_Keys, const TArray<FCascadeConvRichCurveKey>& Y_Keys, const TArray<FCascadeConvRichCurveKey>& Z_Keys, const TArray<FCascadeConvRichCurveKey>& W_Keys)
	{
		UNiagaraDataInterfaceVector4Curve* DI_Curve = NewObject<UNiagaraDataInterfaceVector4Curve>();
		DI_Curve->XCurve.SetKeys(FCascadeConvRichCurveKey::KeysToBase(X_Keys));
		DI_Curve->YCurve.SetKeys(FCascadeConvRichCurveKey::KeysToBase(Y_Keys));
		DI_Curve->ZCurve.SetKeys(FCascadeConvRichCurveKey::KeysToBase(Z_Keys));
		DI_Curve->WCurve.SetKeys(FCascadeConvRichCurveKey::KeysToBase(W_Keys));
		DI_Curve->UpdateLUT();
		return DI_Curve;
	}
}
