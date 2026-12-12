// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Shader/Preshader.h"

#include "Engine/Texture.h"
#include "ExternalTexture.h"
#include "Materials/MaterialRenderProxy.h"
#include "Shader/PreshaderPrivate.h"
#include "SparseVolumeTexture/SparseVolumeTexture.h"
#include "Textures/TextureResource.h"
#include "VT/RuntimeVirtualTexture.h"

namespace UE
{
namespace Shader
{

static void EvaluatePushValue(FPreshaderStack& Stack, FPreshaderDataContext& RESTRICT Data)
{
	const int32 StackOffset = ReadPreshaderValue<uint16>(Data);
	const FPreshaderValue Value = Stack.PeekValue(StackOffset);
	// Make a local copy of the component array, as it will be invalidated when pushing the copy
	const TArray<FValueComponent, TInlineAllocator<64>> LocalComponent(Value.Component);
	Stack.PushValue(Value.Type, LocalComponent);
}

static void EvaluateAssign(FPreshaderStack& Stack)
{
	const FPreshaderValue Value = Stack.PopValue();
	// Make a local copy of the component array, as it will be invalidated when pushing the copy
	const TArray<FValueComponent, TInlineAllocator<64>> LocalComponent(Value.Component);

	// Remove the old value
	Stack.PopValue();
	// Replace with the new value
	Stack.PushValue(Value.Type, LocalComponent);
}

static void EvaluateParameter(FPreshaderStack& Stack, const FUniformExpressionSet* UniformExpressionSet, uint32 ParameterIndex, const FMaterialRenderContext& Context)
{
	if (!UniformExpressionSet)
	{
		// return 0 for parameters if we don't have UniformExpressionSet
		Stack.PushEmptyValue(EValueType::Float1);
		return;
	}

	const FMaterialNumericParameterInfo& Parameter = UniformExpressionSet->GetNumericParameter(ParameterIndex);
	bool bFoundParameter = false;

	// First allow proxy the chance to override parameter
	if (Context.MaterialRenderProxy)
	{
		UE::Shader::FValue ParameterShaderValue;
		if (Context.MaterialRenderProxy->GetParameterShaderValue(Parameter.ParameterType, Parameter.ParameterInfo, ParameterShaderValue, Context))
		{
			Stack.PushValue(ParameterShaderValue);
			bFoundParameter = true;
		}
	}

	// Editor overrides
#if WITH_EDITOR
	if (!bFoundParameter)
	{
		FValue OverrideValue;
		if (Context.Material.TransientOverrides.GetNumericOverride(Parameter.ParameterType, Parameter.ParameterInfo, OverrideValue))
		{
			Stack.PushValue(OverrideValue);
			bFoundParameter = true;
		}
	}
#endif // WITH_EDITOR

	// Default value
	if (!bFoundParameter)
	{
		// Fast path for numeric parameters (common case).  Writes data in place to FPreshaderStack, and has a single
		// lookup table to fetch type and component information.
		if (Parameter.ParameterType <= EMaterialParameterType::DoubleVector)
		{
			// Validate that it's OK to do the comparison above, and that our table is correct
			static_assert((int32)EMaterialParameterType::Scalar == 0);
			static_assert((int32)EMaterialParameterType::Vector == 1);
			static_assert((int32)EMaterialParameterType::DoubleVector == 2);
			static_assert(sizeof(FValueComponent) == sizeof(double));

			// Lookup includes type, number of components, and size to copy per component.
			static const int8 GParameterCopyLookup[3][3] =
			{
				{ (int8)EValueType::Float1, 1, sizeof(float) },		// EMaterialParameterType::Scalar
				{ (int8)EValueType::Float4, 4, sizeof(float) },		// EMaterialParameterType::Vector
				{ (int8)EValueType::Double4, 4, sizeof(double) },	// EMaterialParameterType::DoubleVector
			};
			const int8* ParameterLookup = GParameterCopyLookup[(int32)Parameter.ParameterType];
			int32 NumComponents = ParameterLookup[1];
			int32 ComponentSizeInBytes = ParameterLookup[2];

			FValueComponent* Components = Stack.PushEmptyValue((EValueType)ParameterLookup[0], NumComponents);
			const uint8* ParameterData = UniformExpressionSet->GetDefaultParameterData(Parameter.DefaultValueOffset);

			// Would be nice to be able to do hard coded copies instead of memcpy per component, but it's possible
			// the source data may not be aligned.
			for (int32 ComponentIndex = 0; ComponentIndex < NumComponents; ComponentIndex++)
			{
				FMemory::Memcpy(&Components[ComponentIndex].Packed, ParameterData, ComponentSizeInBytes);
				ParameterData += ComponentSizeInBytes;
			}
		}
		else
		{
			Stack.PushValue(UniformExpressionSet->GetDefaultParameterValue(Parameter.ParameterType, Parameter.DefaultValueOffset));
		}
	}
}

// Utility function to normalize a vector in place, for use with EvaluateUnaryOpInPlace
EValueType NormalizeInPlace(EValueType Type, TArrayView<FValueComponent> Component)
{
	const FValueTypeDescription& TypeDesc = GetValueTypeDescription(Type);
	if (TypeDesc.ComponentType == EValueComponentType::Double)
	{
		// Compute magnitude squared (via dot product)
		double MagnitudeSquared = 0.0;
		for (int32 ComponentIndex = 0; ComponentIndex < TypeDesc.NumComponents; ComponentIndex++)
		{
			double Value = Component[ComponentIndex].Double;
			MagnitudeSquared += Value * Value;
		}

		// Make the magnitude safe to invert.  Similar to logic in GetSafeDivisor, which clamps a value
		// to UE_DELTA, but in this case we are using the delta squared to produce the same result we
		// would get if we did a square root before dividing.
		MagnitudeSquared = FMath::Max(MagnitudeSquared, UE_DOUBLE_DELTA * UE_DOUBLE_DELTA);

		double InverseMagnitude = FMath::InvSqrt(MagnitudeSquared);

		// And apply that back to the components
		for (int32 ComponentIndex = 0; ComponentIndex < TypeDesc.NumComponents; ComponentIndex++)
		{
			Component[ComponentIndex].Double *= InverseMagnitude;
		}

		// Type didn't change, started as Double, still Double
		return Type;
	}
	else
	{
		// Convert the type to float, if it's not already.
		if (TypeDesc.ComponentType != EValueComponentType::Float)
		{
			if (TypeDesc.ComponentType == EValueComponentType::Int)
			{
				for (int32 ComponentIndex = 0; ComponentIndex < TypeDesc.NumComponents; ComponentIndex++)
				{
					Component[ComponentIndex].Float = (float)Component[ComponentIndex].Int;
				}

				// Translate type.  Note that int doesn't support matrices, so we know it should be [Int1..Int4].
				check(Type >= EValueType::Int1 && Type <= EValueType::Int4);
				Type = (EValueType)((int32)Type - (int32)EValueType::Int1 + (int32)EValueType::Float1);
			}
			else if (TypeDesc.ComponentType == EValueComponentType::Bool)
			{
				for (int32 ComponentIndex = 0; ComponentIndex < TypeDesc.NumComponents; ComponentIndex++)
				{
					Component[ComponentIndex].Float = (float)Component[ComponentIndex].Bool;
				}

				// Translate type.  Note that bool doesn't support matrices, so we know it should be [Bool1..Bool4].
				check(Type >= EValueType::Bool1 && Type <= EValueType::Bool4);
				Type = (EValueType)((int32)Type - (int32)EValueType::Bool1 + (int32)EValueType::Float1);
			}
			else
			{
				// Anything else, we'll just bail and not modify the input.  It's probably a bug for the bytecode to
				// generate a normalize operation on a non numeric type.
				return Type;
			}
		}

		// Compute magnitude squared (via dot product)
		float MagnitudeSquared = 0.0;
		for (int32 ComponentIndex = 0; ComponentIndex < TypeDesc.NumComponents; ComponentIndex++)
		{
			float Value = Component[ComponentIndex].Float;
			MagnitudeSquared += Value * Value;
		}

		// Make the magnitude safe to invert.  Similar to logic in GetSafeDivisor, which clamps a value
		// to UE_DELTA, but in this case we are using the delta squared to produce the same result we
		// would get if we did a square root before dividing.
		MagnitudeSquared = FMath::Max(MagnitudeSquared, UE_DELTA * UE_DELTA);

		float InverseMagnitude = FMath::InvSqrt(MagnitudeSquared);

		// And apply that back to the components
		for (int32 ComponentIndex = 0; ComponentIndex < TypeDesc.NumComponents; ComponentIndex++)
		{
			Component[ComponentIndex].Float *= InverseMagnitude;
		}

		// We updated the type to a Float variation above, if it wasn't already Float, so return that
		return Type;
	}
}

template<typename Operation>
static inline void EvaluateUnaryOp(FPreshaderStack& Stack, const Operation& Op)
{
	const FValue Value = Stack.PopValue().AsShaderValue();
	Stack.PushValue(Op(Value));
}

template<typename Operation>
static inline void EvaluateUnaryOpInPlace(FPreshaderStack& Stack, const Operation& Op)
{
	// The original EvaluateUnaryOp pops a value from the top of the stack, applies an operation to it, then pushes a new value back
	// on the stack.  This involves moving a lot of memory around, as well as costly bookkeeping.  What we do here instead is keep
	// the top value on the stack, and modify it in place.  We use different variations of shader operations which can be applied
	// to a loose EValueType and array of FValueComponent, as opposed to requiring those two things to be copied into an FValue first.
	// It's possible for any given operation to modify the type, so we override the type of the top item based on the return value.
	FPreshaderValue Top = Stack.PeekValue();
	Stack.OverrideTopType(Op(Top.Type.ValueType, Top.Component));
}

template<typename Operation>
static inline void EvaluateBinaryOp(FPreshaderStack& Stack, const Operation& Op)
{
	const FValue Value1 = Stack.PopValue().AsShaderValue();
	const FValue Value0 = Stack.PopValue().AsShaderValue();
	Stack.PushValue(Op(Value0, Value1));
}

template<typename Operation, typename OperationFallback>
static inline void EvaluateBinaryOpInPlace(FPreshaderStack& Stack, const Operation& Op, const OperationFallback& FallbackOp)
{
	// Lhs is one below top of stack, Rhs is top
	FPreshaderValue Lhs = Stack.PeekValue(1);
	FPreshaderValue Rhs = Stack.PeekValue(0);

	// Initialize to avoid static analysis warning -- all code paths do fill in ComponentsConsumed
	int32 ComponentsConsumed = 0;
	EValueType ResultType = Op(Lhs.Type.ValueType, Rhs.Type.ValueType, TArrayView<FValueComponent>(Lhs.Component.GetData(), Lhs.Component.Num() + Rhs.Component.Num()), ComponentsConsumed);
	Stack.MergeTopTwoValues(ResultType, ComponentsConsumed);
}

template<typename Operation>
static inline void EvaluateTernaryOp(FPreshaderStack& Stack, const Operation& Op)
{
	const FValue Value2 = Stack.PopValue().AsShaderValue();
	const FValue Value1 = Stack.PopValue().AsShaderValue();
	const FValue Value0 = Stack.PopValue().AsShaderValue();
	Stack.PushValue(Op(Value0, Value1, Value2));
}

// Runs the swizzle in place on the top item on the stack
static void EvaluateComponentSwizzle(FPreshaderStack& Stack, FPreshaderDataContext& RESTRICT Data)
{
	// Get original type and adjust the count and type to the new type.  Adjusting the count doesn't destroy
	// the elements, so we can still access them, but saves time over having to re-fetch the component pointer
	// in case the component array gets resized between the read and write.
	const FPreshaderType& OriginalType = Stack.PeekType();

	const int32 OriginalNumComponents = GetValueTypeDescription(OriginalType.ValueType).NumComponents;
	const int32 NumElements = (int32)ReadPreshaderValue<uint8>(Data);
	
	auto ReadNextSourceComponentIndex = [&Data, OriginalNumComponents]()
	{
		uint8 SourceComponentIndex = ReadPreshaderValue<uint8>(Data);
		if (OriginalNumComponents == 1 && SourceComponentIndex != uint8(INDEX_NONE))
		{
			// Replicate scalar
			SourceComponentIndex = 0;
		}
		return (int32)SourceComponentIndex;
	};
	const int32 IndexR = ReadNextSourceComponentIndex();
	const int32 IndexG = ReadNextSourceComponentIndex();
	const int32 IndexB = ReadNextSourceComponentIndex();
	const int32 IndexA = ReadNextSourceComponentIndex();

	Stack.AdjustComponentCount(NumElements - OriginalNumComponents);
	Stack.OverrideTopType(UE::Shader::MakeValueType(OriginalType.ValueType, NumElements));

	// We've already adjusted the component count for the stack top to the new count, so that's the offset we
	// need to use to get the Component pointer.
	FValueComponent* Components = Stack.PeekComponents(NumElements);

	switch (NumElements)
	{
	case 4:
		{
			uint64 PackedR = IndexR < OriginalNumComponents ? Components[IndexR].Packed : 0;
			uint64 PackedG = IndexG < OriginalNumComponents ? Components[IndexG].Packed : 0;
			uint64 PackedB = IndexB < OriginalNumComponents ? Components[IndexB].Packed : 0;
			uint64 PackedA = IndexA < OriginalNumComponents ? Components[IndexA].Packed : 0;
			Components[0].Packed = PackedR;
			Components[1].Packed = PackedG;
			Components[2].Packed = PackedB;
			Components[3].Packed = PackedA;
		}
		break;
	case 3:
		{
			uint64 PackedR = IndexR < OriginalNumComponents ? Components[IndexR].Packed : 0;
			uint64 PackedG = IndexG < OriginalNumComponents ? Components[IndexG].Packed : 0;
			uint64 PackedB = IndexB < OriginalNumComponents ? Components[IndexB].Packed : 0;
			Components[0].Packed = PackedR;
			Components[1].Packed = PackedG;
			Components[2].Packed = PackedB;
		}
		break;
	case 2:
		{
			uint64 PackedR = IndexR < OriginalNumComponents ? Components[IndexR].Packed : 0;
			uint64 PackedG = IndexG < OriginalNumComponents ? Components[IndexG].Packed : 0;
			Components[0].Packed = PackedR;
			Components[1].Packed = PackedG;
		}
		break;
	case 1:
		{
			uint64 PackedR = IndexR < OriginalNumComponents ? Components[IndexR].Packed : 0;
			Components[0].Packed = PackedR;
		}
		break;
	default:
		UE_LOGF(LogMaterial, Fatal, "Invalid number of swizzle elements: %d", NumElements);
		break;
	}
}

static void GetTextureParameter(const FMaterialRenderContext& Context, FPreshaderDataContext& RESTRICT Data, const UTexture*& OutTexture, const USparseVolumeTexture*& OutSparseVolumeTexture)
{
	const FHashedMaterialParameterInfo ParameterInfo = ReadPreshaderValue<FHashedMaterialParameterInfo>(Data);
	const int32 TextureIndex = ReadPreshaderValue<int32>(Data);

	OutTexture = nullptr;
	OutSparseVolumeTexture = nullptr;

	Context.GetTextureParameterValue(ParameterInfo, TextureIndex, OutTexture);
	if (!OutTexture)
	{
		Context.GetTextureParameterValue(ParameterInfo, TextureIndex, OutSparseVolumeTexture);
	}
}

static void EvaluateTextureSize(const FMaterialRenderContext& Context, FPreshaderStack& Stack, FPreshaderDataContext& RESTRICT Data)
{
	const UTexture* Texture = nullptr;
	const USparseVolumeTexture* SparseVolumeTexture = nullptr;
	GetTextureParameter(Context, Data, Texture, SparseVolumeTexture);
	if (Texture && Texture->GetResource())
	{
		const uint32 SizeX = Texture->GetResource()->GetSizeX();
		const uint32 SizeY = Texture->GetResource()->GetSizeY();
		const uint32 SizeZ = Texture->GetResource()->GetSizeZ();
		Stack.PushValue(FValue((float)SizeX, (float)SizeY, (float)SizeZ));
	}
	else if (SparseVolumeTexture)
	{
		Stack.PushValue(FValue((float)SparseVolumeTexture->GetSizeX(), (float)SparseVolumeTexture->GetSizeY(), (float)SparseVolumeTexture->GetSizeZ()));
	}
	else
	{
		Stack.PushValue(FValue(0.0f, 0.0f, 0.0f));
	}
}

static void EvaluateTexelSize(const FMaterialRenderContext& Context, FPreshaderStack& Stack, FPreshaderDataContext& RESTRICT Data)
{
	const UTexture* Texture = nullptr;
	const USparseVolumeTexture* SparseVolumeTexture = nullptr;
	GetTextureParameter(Context, Data, Texture, SparseVolumeTexture);
	if (Texture && Texture->GetResource())
	{
		const uint32 SizeX = Texture->GetResource()->GetSizeX();
		const uint32 SizeY = Texture->GetResource()->GetSizeY();
		const uint32 SizeZ = Texture->GetResource()->GetSizeZ();
		Stack.PushValue(FValue(1.0f / (float)SizeX, 1.0f / (float)SizeY, (SizeZ > 0 ? 1.0f / (float)SizeZ : 0.0f)));
	}
	else if (SparseVolumeTexture)
	{
		Stack.PushValue(FValue(1.0f / (float)SparseVolumeTexture->GetSizeX(), 1.0f / (float)SparseVolumeTexture->GetSizeY(), 1.0f / (float)SparseVolumeTexture->GetSizeZ()));
	}
	else
	{
		Stack.PushValue(FValue(0.0f, 0.0f, 0.0f));
	}
}

static FGuid GetExternalTextureGuid(const FMaterialRenderContext& Context, FPreshaderDataContext& RESTRICT Data)
{
	const FScriptName ParameterName = ReadPreshaderValue<FScriptName>(Data);
	const FGuid ExternalTextureGuid = ReadPreshaderValue<FGuid>(Data);
	const int32 TextureIndex = ReadPreshaderValue<int32>(Data);
	return Context.GetExternalTextureGuid(ExternalTextureGuid, ScriptNameToName(ParameterName), TextureIndex);
}

static void EvaluateExternalTextureCoordinateScaleRotation(const FMaterialRenderContext& Context, FPreshaderStack& Stack, FPreshaderDataContext& RESTRICT Data)
{
	const FGuid GuidToLookup = GetExternalTextureGuid(Context, Data);
	FLinearColor Result(1.f, 0.f, 0.f, 1.f);
	if (GuidToLookup.IsValid())
	{
		FExternalTextureRegistry::Get().GetExternalTextureCoordinateScaleRotation(GuidToLookup, Result);
	}
	Stack.PushValue(Result);
}

static void EvaluateExternalTextureCoordinateOffset(const FMaterialRenderContext& Context, FPreshaderStack& Stack, FPreshaderDataContext& RESTRICT Data)
{
	const FGuid GuidToLookup = GetExternalTextureGuid(Context, Data);
	FLinearColor Result(0.f, 0.f, 0.f, 0.f);
	if (GuidToLookup.IsValid())
	{
		FExternalTextureRegistry::Get().GetExternalTextureCoordinateOffset(GuidToLookup, Result);
	}
	Stack.PushValue(Result);
}

static void EvaluateRuntimeVirtualTextureUniform(const FMaterialRenderContext& Context, FPreshaderStack& Stack, FPreshaderDataContext& RESTRICT Data)
{
	const FHashedMaterialParameterInfo ParameterInfo = ReadPreshaderValue<FHashedMaterialParameterInfo>(Data);
	const int32 TextureIndex = ReadPreshaderValue<int32>(Data);
	const int32 VectorIndex = ReadPreshaderValue<int32>(Data);

	const URuntimeVirtualTexture* Texture = nullptr;
	if (ParameterInfo.Name.IsNone() || !Context.MaterialRenderProxy || !Context.MaterialRenderProxy->GetTextureValue(ParameterInfo, &Texture, Context))
	{
		Texture = Cast<URuntimeVirtualTexture>(Context.Material.GetMatDefaultTextureAtIdx(TextureIndex));
	}
	if (Texture != nullptr && VectorIndex != INDEX_NONE)
	{
		Stack.PushValue(FValue(Texture->GetUniformParameter(VectorIndex)));
	}
	else
	{
		Stack.PushValue(FValue(0.f, 0.f, 0.f, 0.f));
	}
}

static void EvaluateSparseTextureUniform(const FMaterialRenderContext& Context, FPreshaderStack& Stack, FPreshaderDataContext& RESTRICT Data)
{
	const FHashedMaterialParameterInfo ParameterInfo = ReadPreshaderValue<FHashedMaterialParameterInfo>(Data);
	const int32 TextureIndex = ReadPreshaderValue<int32>(Data);
	const int32 VectorIndex = ReadPreshaderValue<int32>(Data);

	const USparseVolumeTexture* Texture = nullptr;
	if (ParameterInfo.Name.IsNone() || !Context.MaterialRenderProxy || !Context.MaterialRenderProxy->GetTextureValue(ParameterInfo, &Texture, Context))
	{
		Texture = Cast<USparseVolumeTexture>(Context.Material.GetMatDefaultTextureAtIdx(TextureIndex));
	}
	if (Texture != nullptr && VectorIndex != INDEX_NONE)
	{
		Stack.PushValue(FValue(Texture->GetUniformParameter(VectorIndex)));
	}
	else
	{
		Stack.PushValue(FValue(0.f, 0.f, 0.f, 0.f));
	}
}

FPreshaderValue EvaluatePreshader(const FUniformExpressionSet* UniformExpressionSet, const FMaterialRenderContext& Context, FPreshaderStack& Stack, FPreshaderDataContext& RESTRICT Data)
{
	uint8 const* const DataEnd = Data.EndPtr;

	Stack.Reset();
	while (Data.Ptr < DataEnd)
	{
		const EPreshaderOpcode Opcode = (EPreshaderOpcode)ReadPreshaderValue<uint8>(Data);
		switch (Opcode)
		{
		case EPreshaderOpcode::ConstantZero: EvaluateConstantZero(Stack, Data); break;
		case EPreshaderOpcode::Constant: EvaluateConstant(Stack, Data); break;
		case EPreshaderOpcode::Parameter:
			EvaluateParameter(Stack, UniformExpressionSet, ReadPreshaderValue<uint16>(Data), Context);
			break;
		case EPreshaderOpcode::PushValue: EvaluatePushValue(Stack, Data); break;
		case EPreshaderOpcode::Assign: EvaluateAssign(Stack); break;
		case EPreshaderOpcode::Add: EvaluateBinaryOpInPlace(Stack, AddInPlace, Add); break;
		case EPreshaderOpcode::Sub: EvaluateBinaryOpInPlace(Stack, SubInPlace, Sub); break;
		case EPreshaderOpcode::Mul: EvaluateBinaryOpInPlace(Stack, MulInPlace, Mul); break;
		case EPreshaderOpcode::Div: EvaluateBinaryOpInPlace(Stack, DivInPlace, Div); break;
		case EPreshaderOpcode::Less: EvaluateBinaryOp(Stack, Less); break;
		case EPreshaderOpcode::Greater: EvaluateBinaryOp(Stack, Greater); break;
		case EPreshaderOpcode::LessEqual: EvaluateBinaryOp(Stack, LessEqual); break;
		case EPreshaderOpcode::GreaterEqual: EvaluateBinaryOp(Stack, GreaterEqual); break;
		case EPreshaderOpcode::Fmod: EvaluateBinaryOpInPlace(Stack, FmodInPlace, Fmod); break;
		case EPreshaderOpcode::Modulo: EvaluateBinaryOpInPlace(Stack, ModuloInPlace, Modulo); break;
		case EPreshaderOpcode::Min: EvaluateBinaryOpInPlace(Stack, MinInPlace, Min); break;
		case EPreshaderOpcode::Max: EvaluateBinaryOpInPlace(Stack, MaxInPlace, Max); break;
		case EPreshaderOpcode::Clamp: EvaluateTernaryOp(Stack, Clamp); break;
		case EPreshaderOpcode::Dot: EvaluateBinaryOp(Stack, Dot); break;
		case EPreshaderOpcode::Cross: EvaluateBinaryOp(Stack, Cross); break;
		case EPreshaderOpcode::Neg: EvaluateUnaryOpInPlace(Stack, NegInPlace); break;
		case EPreshaderOpcode::Sqrt: EvaluateUnaryOpInPlace(Stack, SqrtInPlace); break;
		case EPreshaderOpcode::Rcp: EvaluateUnaryOpInPlace(Stack, RcpInPlace); break;
		case EPreshaderOpcode::Length: EvaluateUnaryOp(Stack, [](const FValue& Value) { return Sqrt(Dot(Value, Value)); }); break;
		case EPreshaderOpcode::Normalize: EvaluateUnaryOpInPlace(Stack, NormalizeInPlace); break;
		case EPreshaderOpcode::Sin: EvaluateUnaryOpInPlace(Stack, SinInPlace); break;
		case EPreshaderOpcode::Cos: EvaluateUnaryOpInPlace(Stack, CosInPlace); break;
		case EPreshaderOpcode::Tan: EvaluateUnaryOpInPlace(Stack, TanInPlace); break;
		case EPreshaderOpcode::Asin: EvaluateUnaryOpInPlace(Stack, AsinInPlace); break;;
		case EPreshaderOpcode::Acos: EvaluateUnaryOpInPlace(Stack, AcosInPlace); break;
		case EPreshaderOpcode::Atan: EvaluateUnaryOpInPlace(Stack, AtanInPlace); break;
		case EPreshaderOpcode::Atan2: EvaluateBinaryOpInPlace(Stack, Atan2InPlace, Atan2); break;
		case EPreshaderOpcode::Abs: EvaluateUnaryOpInPlace(Stack, AbsInPlace); break;
		case EPreshaderOpcode::Saturate: EvaluateUnaryOpInPlace(Stack, SaturateInPlace); break;
		case EPreshaderOpcode::Floor: EvaluateUnaryOpInPlace(Stack, FloorInPlace); break;
		case EPreshaderOpcode::Ceil: EvaluateUnaryOpInPlace(Stack, CeilInPlace); break;
		case EPreshaderOpcode::Round: EvaluateUnaryOpInPlace(Stack, RoundInPlace); break;
		case EPreshaderOpcode::Trunc: EvaluateUnaryOpInPlace(Stack, TruncInPlace); break;
		case EPreshaderOpcode::Sign: EvaluateUnaryOpInPlace(Stack, SignInPlace); break;
		case EPreshaderOpcode::Frac: EvaluateUnaryOpInPlace(Stack, FracInPlace); break;
		case EPreshaderOpcode::Fractional: EvaluateUnaryOpInPlace(Stack, FractionalInPlace); break;
		case EPreshaderOpcode::Exp: EvaluateUnaryOpInPlace(Stack, ExpInPlace); break;
		case EPreshaderOpcode::Exp2: EvaluateUnaryOpInPlace(Stack, Exp2InPlace); break;
		case EPreshaderOpcode::Log: EvaluateUnaryOpInPlace(Stack, LogInPlace); break;
		case EPreshaderOpcode::Log2: EvaluateUnaryOpInPlace(Stack, Log2InPlace); break;
		case EPreshaderOpcode::Log10: EvaluateUnaryOpInPlace(Stack, Log10InPlace); break;
		case EPreshaderOpcode::ComponentSwizzle: EvaluateComponentSwizzle(Stack, Data); break;
		case EPreshaderOpcode::AppendVector: EvaluateBinaryOpInPlace(Stack, AppendInPlace, Append); break;
		case EPreshaderOpcode::TextureSize: EvaluateTextureSize(Context, Stack, Data); break;
		case EPreshaderOpcode::TexelSize: EvaluateTexelSize(Context, Stack, Data); break;
		case EPreshaderOpcode::ExternalTextureCoordinateScaleRotation: EvaluateExternalTextureCoordinateScaleRotation(Context, Stack, Data); break;
		case EPreshaderOpcode::ExternalTextureCoordinateOffset: EvaluateExternalTextureCoordinateOffset(Context, Stack, Data); break;
		case EPreshaderOpcode::RuntimeVirtualTextureUniform: EvaluateRuntimeVirtualTextureUniform(Context, Stack, Data); break;
		case EPreshaderOpcode::SparseVolumeTextureUniform: EvaluateSparseTextureUniform(Context, Stack, Data); break;
		default:
			UE_LOGF(LogMaterial, Fatal, "Unknown preshader opcode %d", (uint8)Opcode);
			break;
		}
	}
	check(Data.Ptr == DataEnd);

	FPreshaderValue Result;
	Stack.PopResult(Result);
	return Result;
}

FPreshaderValue EvaluatePreshader(const FPreshaderData& PreshaderData, const FUniformExpressionSet* UniformExpressionSet, const FMaterialRenderContext& Context, FPreshaderStack& Stack)
{
	FPreshaderDataContext PreshaderContext(PreshaderData);
	return EvaluatePreshader(UniformExpressionSet, Context, Stack, PreshaderContext);
}

} // namespace Shader
} // namespace UE
