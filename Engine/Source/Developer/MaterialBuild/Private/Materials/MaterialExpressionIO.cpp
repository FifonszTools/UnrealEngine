// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	MaterialExpressionIO.cpp: FExpressionInput implementations.
=============================================================================*/

#include "MaterialExpressionIO.h"

#include "Materials/IMaterialBuildHost.h"
#include "Materials/MaterialExpression.h"
#include "UObject/CoreObjectVersion.h"
#include "UObject/FortniteMainBranchObjectVersion.h"
#include "UObject/FrameworkObjectVersion.h"

#if WITH_EDITOR
#include "Materials/MaterialExpressionRerouteBase.h"
#endif

UE_IMPLEMENT_STRUCT("/Script/Engine", ExpressionInput);
UE_IMPLEMENT_STRUCT("/Script/Engine", ColorMaterialInput);
UE_IMPLEMENT_STRUCT("/Script/Engine", ScalarMaterialInput);
UE_IMPLEMENT_STRUCT("/Script/Engine", VectorMaterialInput);
UE_IMPLEMENT_STRUCT("/Script/Engine", Vector2MaterialInput);
UE_IMPLEMENT_STRUCT("/Script/Engine", MaterialAttributesInput);

#if WITH_EDITOR

int32 FExpressionInput::Compile(class FMaterialCompiler* Compiler)
{
	if (!Expression)
	{
		return INDEX_NONE;
	}

	return UE::Materials::GetMaterialBuildHost().ExpressionInput_Compile(*this, *Compiler);
}

void FExpressionInput::Connect(int32 InOutputIndex, class UMaterialExpression* InExpression)
{
	InExpression->ConnectExpression(this, InOutputIndex);
}

FExpressionInput FExpressionInput::GetTracedInput() const
{
	if (const UMaterialExpressionRerouteBase* Reroute = Cast<UMaterialExpressionRerouteBase>(Expression))
	{
		return Reroute->TraceInputsToRealInput();
	}
	return *this;
}

int32 FExpressionInput::GetConnectedOutputIndex() const
{
	if (!IsConnected())
	{
		return INDEX_NONE;
	}

	TArray<FExpressionOutput> const& Outputs = Expression->GetOutputs();
	if (Outputs.Num() == 0)
	{
		return INDEX_NONE;
	}

	if (Outputs.IsValidIndex(OutputIndex) && (OutputIndex != 0 || Mask == 0))
	{
		return OutputIndex;
	}

	// Legacy form of output mask.
	for (int32 Index = 0; Index < Outputs.Num(); ++Index)
	{
		FExpressionOutput const& Output = Outputs[Index];
		if (Output.Mask == Mask && Output.MaskR == MaskR && Output.MaskG == MaskG && Output.MaskB == MaskB && Output.MaskA == MaskA)
		{
			return Index;
		}
	}

	// A stale mask (e.g. kept after rewiring through a reroute) matches no output; fall back to the serialized index like legacy compilation does.
	return Outputs.IsValidIndex(OutputIndex) ? OutputIndex : INDEX_NONE;
}

FExpressionOutput* FExpressionInput::GetConnectedOutput() const
{
	const int32 Index = GetConnectedOutputIndex();
	return Index != INDEX_NONE ? Expression->GetOutput(Index) : nullptr;
}

#endif // WITH_EDITOR

/** Native serialize for FMaterialExpression struct */
static bool SerializeExpressionInput(FArchive& Ar, FExpressionInput& Input)
{
	Ar.UsingCustomVersion(FCoreObjectVersion::GUID);
	Ar.UsingCustomVersion(FFrameworkObjectVersion::GUID);

	if (Ar.CustomVer(FCoreObjectVersion::GUID) < FCoreObjectVersion::MaterialInputNativeSerialize)
	{
		return false;
	}

	Ar << Input.Expression;

	Ar << Input.OutputIndex;
	if (Ar.CustomVer(FFrameworkObjectVersion::GUID) >= FFrameworkObjectVersion::PinsStoreFName)
	{
		Ar << Input.InputName;
	}
	else
	{
		FString InputNameStr;
		Ar << InputNameStr;
		Input.InputName = *InputNameStr;
	}

	Ar << Input.Mask;
	Ar << Input.MaskR;
	Ar << Input.MaskG;
	Ar << Input.MaskB;
	Ar << Input.MaskA;

	return true;
}

template <typename InputType>
static bool SerializeMaterialInput(FArchive& Ar, FMaterialInput<InputType>& Input)
{
	if (SerializeExpressionInput(Ar, Input))
	{
		bool bUseConstantValue = Input.UseConstant;
		Ar << bUseConstantValue;
		Input.UseConstant = bUseConstantValue;
		Ar << Input.Constant;
		return true;
	}
	else
	{
		return false;
	}
}

bool FExpressionInput::Serialize(FArchive& Ar)
{
	return SerializeExpressionInput(Ar, *this);
}

bool FColorMaterialInput::Serialize(FArchive& Ar)
{
	if (Ar.IsLoading() && Ar.CustomVer(FFortniteMainBranchObjectVersion::GUID) < FFortniteMainBranchObjectVersion::MaterialInputUsesLinearColor)
	{
		FMaterialInput<FColor> OldValue;
		if (SerializeMaterialInput<FColor>(Ar, OldValue))
		{
			this->Expression = OldValue.Expression;
			this->OutputIndex = OldValue.OutputIndex;
			this->InputName = OldValue.InputName;
			this->Mask = OldValue.Mask;
			this->MaskR = OldValue.MaskR;
			this->MaskG = OldValue.MaskG;
			this->MaskB = OldValue.MaskB;
			this->MaskA = OldValue.MaskA;
			this->UseConstant = OldValue.UseConstant;
			this->Constant = OldValue.Constant.ReinterpretAsLinear();
			return true;
		}
		else
		{
			return false;
		}
	}
	else
	{
		return SerializeMaterialInput<FLinearColor>(Ar, *this);
	}
}

bool FScalarMaterialInput::Serialize(FArchive& Ar)
{
	return SerializeMaterialInput<float>(Ar, *this);
}

bool FShadingModelMaterialInput::Serialize(FArchive& Ar)
{
	return SerializeMaterialInput<uint32>(Ar, *this);
}

bool FSubstrateMaterialInput::Serialize(FArchive& Ar)
{
	return SerializeMaterialInput<uint32>(Ar, *this);
}

bool FVectorMaterialInput::Serialize(FArchive& Ar)
{
	return SerializeMaterialInput<FVector3f>(Ar, *this);
}

bool FVector2MaterialInput::Serialize(FArchive& Ar)
{
	return SerializeMaterialInput<FVector2f>(Ar, *this);
}

bool FMaterialAttributesInput::Serialize(FArchive& Ar)
{
	return SerializeExpressionInput(Ar, *this);
}

void FColorMaterialInput::DefaultValueChanged(const FString& DefaultValue)
{
#if WITH_EDITOR
	Constant.InitFromString(DefaultValue);
	UseConstant = true;
#endif
}

FString FColorMaterialInput::GetDefaultValue() const
{
	FString DefaultValue;
#if WITH_EDITOR
	DefaultValue = Constant.ToString();
#endif
	return DefaultValue;
}

void FScalarMaterialInput::DefaultValueChanged(const FString& DefaultValue)
{
#if WITH_EDITOR
	Constant = FCString::Atof(*DefaultValue);
	UseConstant = true;
#endif
}

FString FScalarMaterialInput::GetDefaultValue() const
{
	FString DefaultValue;
#if WITH_EDITOR
	DefaultValue = FString::SanitizeFloat(Constant);
#endif
	return DefaultValue;
}

void FVector2MaterialInput::DefaultValueChanged(const FString& DefaultValue)
{
#if WITH_EDITOR
	FVector2f Value;
	Value.InitFromString(DefaultValue);
	Constant = Value;
	UseConstant = true;
#endif
}

FString FVector2MaterialInput::GetDefaultValue() const
{
	FString DefaultValue;
#if WITH_EDITOR
	DefaultValue = FString("(X=") + FString::SanitizeFloat(Constant.X) + FString(",Y=") + FString::SanitizeFloat(Constant.Y) + FString(")");
#endif
	return DefaultValue;
}

void FVectorMaterialInput::DefaultValueChanged(const FString& DefaultValue)
{
#if WITH_EDITOR
	// Parse string to split its contents separated by ','
	TArray<FString> Elements;
	DefaultValue.ParseIntoArray(Elements, TEXT(","), true);
	check(Elements.Num() == 3);
	Constant.X = FCString::Atof(*Elements[0]);
	Constant.Y = FCString::Atof(*Elements[1]);
	Constant.Z = FCString::Atof(*Elements[2]);
	UseConstant = true;
#endif
}

FString FVectorMaterialInput::GetDefaultValue() const
{
	FString DefaultValue;
#if WITH_EDITOR
	DefaultValue = FString::SanitizeFloat(Constant.X) + FString(",") + FString::SanitizeFloat(Constant.Y) + FString(",") + FString::SanitizeFloat(Constant.Z);
#endif
	return DefaultValue;
}

#if WITH_EDITOR

int32 FMaterialAttributesInput::CompileWithDefault(class FMaterialCompiler* Compiler, const FGuid& AttributeID)
{
	return UE::Materials::GetMaterialBuildHost().MaterialInput_CompileWithDefault(*this, *Compiler, AttributeID);
}

#endif // WITH_EDITOR
