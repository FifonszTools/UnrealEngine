// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MIR/MIRValues.h"

#include "Algo/AllOf.h"
#include "MIR/MIRExtern.h"
#include "MIR/MIRTypes.h"
#include "Misc/MemStack.h"
#include "Misc/LargeWorldRenderPosition.h"
#include "Shader/Preshader2.h"

#if WITH_EDITOR

namespace MIR
{

const TCHAR* LexToString(EValueKind Kind)
{
	#define CASE(Name) case VK_##Name: return TEXT(#Name);
	switch (Kind)
	{
		case VK_Invalid: return TEXT("Invalid");
		case VK_AnalysisError: return TEXT("AnalysisError");
		case VK_Constant: return TEXT("Constant");
		case VK_PrimitiveUniformRef: return TEXT("PrimitiveUniform");
		case VK_TextureUniformRef: return TEXT("TextureUniform");
		case VK_TextureCollectionUniformRef: return TEXT("TextureCollectionUniform");
		case VK_GetVertexInterpolator: return TEXT("GetVertexInterpolator");
		case VK_FunctionParameter: return TEXT("FunctionParameter");
		case VK_Nop: return TEXT("Nop");
		case VK_SideEffect: return TEXT("SideEffect");
		case VK_Composite: return TEXT("Composite");
		case VK_RootOutput: return TEXT("RootOutput");
		case VK_Operator: return TEXT("Operator");
		case VK_Branch: return TEXT("Branch");
		case VK_Switch: return TEXT("Switch");
		case VK_Subscript: return TEXT("Subscript");
		case VK_Scalar: return TEXT("Scalar");
		case VK_PrecisionCast: return TEXT("PrecisionCast");
		case VK_ApplyAddressMode: return TEXT("ApplyAddressMode");
		case VK_TextureRead: return TEXT("TextureRead");
		case VK_TextureFromCollection: return TEXT("TextureFromCollection");
		case VK_TextureCollectionCount: return TEXT("TextureCollectionCount");
		case VK_Extern: return TEXT("Extern");
		case VK_StageSwitch: return TEXT("StageSwitch");
		case VK_PartialDerivative: return TEXT("HardwarePartialDerivative");
		case VK_SetVertexInterpolator: return TEXT("SetVertexInterpolator");
		case VK_Call: return TEXT("Call");
		case VK_CallParameterOutput: return TEXT("CallParameterOutput");
		case VK_LoopIterationValue: return TEXT("LoopIterationValue");
		case VK_LoopIterationIndex: return TEXT("LoopIterationIndex");
		case VK_Loop: return TEXT("Loop");
		case VK_Return: return TEXT("Return");
		/* invalid entries */
		case VK_InstructionBegin:
		case VK_InstructionEnd:
			UE_MIR_UNREACHABLE();
	}
	return nullptr;
	#undef CASE
}

bool FValue::IsAnalyzed(EStage Stage) const
{
	return (Flags & EValueFlags(1 << Stage)) != EValueFlags::None;
}

bool FValue::HasFlags(EValueFlags InFlags) const
{
	return (Flags & InFlags) == InFlags;
}

void FValue::SetFlags(EValueFlags InFlags)
{
	Flags |= InFlags;
}

void FValue::ClearFlags(EValueFlags InFlags)
{
	Flags &= ~InFlags;
}

EGraphProperties FValue::GetGraphProperties() const
{
	return GraphProperties;
}

bool FValue::HasGraphProperties(EGraphProperties Properties) const
{
	return (GetGraphProperties() & Properties) == Properties;
}

EGraphProperties FValue::GetAccumulatedGraphProperties(int32 EntryPointIndex) const
{
	const FInstruction* Instr = MIR::AsInstruction(this);
	const EGraphProperties Propagated = Instr && !Instr->Linkage.IsEmpty()
		? Instr->Linkage[EntryPointIndex].GraphProperties
		: EGraphProperties::None;
	return GraphProperties | Propagated;
}

bool FValue::HasAccumulatedGraphProperties(EGraphProperties Properties, int32 EntryPointIndex) const
{
	return (GetAccumulatedGraphProperties(EntryPointIndex) & Properties) == Properties;
}

void FValue::SetGraphProperties(EGraphProperties Properties)
{
	GraphProperties |= Properties;
}

uint32 FValue::GetSizeInBytes() const
{
	switch (Kind)
	{
		case VK_Invalid: return sizeof(FInvalid);
		case VK_AnalysisError: return sizeof(FAnalysisError);
		case VK_Constant: return sizeof(FConstant);
		case VK_PrimitiveUniformRef: return sizeof(FPrimitiveUniformRef);
		case VK_TextureUniformRef: return sizeof(FTextureUniformRef);
		case VK_TextureCollectionUniformRef: return sizeof(FTextureCollectionUniformRef);
		case VK_GetVertexInterpolator: return sizeof(FGetVertexInterpolator);
		case VK_FunctionParameter: return sizeof(FFunctionParameterValue);
		case VK_Nop: return sizeof(FNop) + sizeof(FValue*) * static_cast<const FNop*>(this)->NumArguments;
		case VK_SideEffect: return sizeof(FSideEffect);
		case VK_Composite: return sizeof(FComposite) + sizeof(FValue*) * static_cast<const FComposite*>(this)->GetComponents().Num();
		case VK_RootOutput: return sizeof(FRootOutput);
		case VK_Operator: return sizeof(FOperator);
		case VK_Branch: return sizeof(FBranch);
		case VK_Switch:
		{
			// The selector and the arms, then the arm of each case.
			auto This = static_cast<FSwitch const*>(this);
			return sizeof(FSwitch) + sizeof(FValue*) * (FSwitch::DefaultUseIndex + This->NumArms) + sizeof(uint8) * This->NumCases;
		}
		case VK_Subscript: return sizeof(FSubscript);
		case VK_Scalar: return sizeof(FScalar);
		case VK_PrecisionCast: return sizeof(FPrecisionCast);
		case VK_ApplyAddressMode: return sizeof(FApplyAddressMode);
		case VK_TextureRead: return sizeof(FTextureRead);
		case VK_TextureFromCollection: return sizeof(FTextureFromCollection);
		case VK_TextureCollectionCount: return sizeof(FTextureCollectionCount);
		case VK_StageSwitch: return sizeof(FStageSwitch);
		case VK_PartialDerivative: return sizeof(FPartialDerivative);
		case VK_SetVertexInterpolator: return sizeof(FSetVertexInterpolator);
		case VK_Call: return sizeof(FCall);
		case VK_CallParameterOutput: return sizeof(FCallParameterOutput);
		case VK_LoopIterationValue: return sizeof(FLoopIterationValue);
		case VK_LoopIterationIndex: return sizeof(FLoopIterationIndex);
		case VK_Loop: return sizeof(FLoop);
		case VK_Return: return sizeof(FReturn);
		case VK_Extern: return static_cast<const FExtern*>(this)->Impl->ByteSize;

			/* invalid entries */
		case VK_InstructionBegin:
		case VK_InstructionEnd:
			UE_MIR_UNREACHABLE();
	}
	return 0;
}

TConstArrayView<FValue*> FValue::GetUses() const
{
	// Values have no uses by definition.
	if (Kind < VK_InstructionBegin)
	{
		return {};
	}

	switch (Kind)
	{
		case VK_Nop:
		{
			auto This = static_cast<const FNop*>(this);
			return This->GetArguments();
		}

		case VK_SideEffect:
		{
			auto This = static_cast<const FSideEffect*>(this);
			return { &This->PassthroughValue, FSideEffect::NumStaticUses };
		}

		case VK_Composite:
		{
			auto This = static_cast<const FComposite*>(this);
			return This->GetComponents();
		}

		case VK_RootOutput:
		{
			auto This = static_cast<const FRootOutput*>(this);
			return { &This->Arg, FRootOutput::NumStaticUses };
		}

		case VK_Operator:
		{
			auto This = static_cast<const FOperator*>(this);
			return { &This->AArg, FOperator::NumStaticUses };
		}

		case VK_Branch:
		{
			auto This = static_cast<const FBranch*>(this);
			return { &This->ConditionArg, FBranch::NumStaticUses };
		}

		case VK_Switch:
		{
			auto This = static_cast<FSwitch const*>(this);
			return { reinterpret_cast<FValue* const*>(This + 1), FSwitch::DefaultUseIndex + This->NumArms };
		}

		case VK_Subscript:
		{
			auto This = static_cast<const FSubscript*>(this);
			return { &This->Arg, FSubscript::NumStaticUses };
		}

		case VK_Scalar:
		{
			auto This = static_cast<const FScalar*>(this);
			return { &This->Arg, FScalar::NumStaticUses };
		}

		case VK_PrecisionCast:
		{
			auto This = static_cast<const FPrecisionCast*>(this);
			return { &This->Arg, FPrecisionCast::NumStaticUses };
		}

		case VK_ApplyAddressMode:
		{
			auto This = static_cast<const FApplyAddressMode*>(this);
			return { &This->Arg, FApplyAddressMode::NumStaticUses };
		}
			
		case VK_TextureRead:
		{
			auto This = static_cast<const FTextureRead*>(this);
			return { &This->TextureUniform, FTextureRead::NumStaticUses };
		}

		case VK_TextureFromCollection:
		{
			auto This = static_cast<const FTextureFromCollection*>(this);
			return { &This->Collection, FTextureFromCollection::NumStaticUses };
		}

		case VK_TextureCollectionCount:
		{
			auto This = static_cast<const FTextureCollectionCount*>(this);
			return { &This->Collection, FTextureCollectionCount::NumStaticUses };
		}

		case VK_Extern:
		{
			auto This = static_cast<const FExtern*>(this);
			return This->GetArguments();
		}

		case VK_StageSwitch:
		{
			auto This = static_cast<const FStageSwitch*>(this);
			return { This->Args, FStageSwitch::NumStaticUses * NumStages };
		}

		case VK_PartialDerivative:
		{
			auto This = static_cast<const FPartialDerivative*>(this);
			return { &This->Arg, FPartialDerivative::NumStaticUses };
		}

		case VK_SetVertexInterpolator:
		{
			auto This = static_cast<const FSetVertexInterpolator*>(this);
			return { &This->Arg, FSetVertexInterpolator::NumStaticUses };
		}

		case VK_Call:
		{
			auto This = static_cast<const FCall*>(this);
			return { This->Arguments, This->NumArguments };
		}

		case VK_CallParameterOutput:
		{
			auto This = static_cast<const FCallParameterOutput*>(this);
			return { &This->Call, FCallParameterOutput::NumStaticUses };
		}

		case VK_LoopIterationValue:
			return {};

		case VK_LoopIterationIndex:
		{
			auto This = static_cast<const FLoopIterationIndex*>(this);
			return { &This->IterationValueArg, FLoopIterationIndex::NumStaticUses };
		}

		case VK_Loop:
		{
			auto This = static_cast<const FLoop*>(this);
			return { &This->InitArg, FLoop::NumStaticUses };
		}

		case VK_Return:
		{
			auto This = static_cast<const FReturn*>(this);
			return { &This->Value, FReturn::NumStaticUses };
		}

		default: UE_MIR_UNREACHABLE();
	}
}

TConstArrayView<FValue*> FValue::GetUsesInStage(MIR::EStage Stage) const
{
	if (const FStageSwitch* This = As<FStageSwitch>())
	{
		return { &This->Args[int32(Stage)], FStageSwitch::NumStaticUses };
	}
	return GetUses();
}

// Returns the type of the use of a value with specified index, in GetUses or GetUsesInStage. A stage switch holds
// values of its own type (see FEmitter::StageSwitch), whichever of the two the index is in.
static FType GetUseType(const FValue& Value, int32 UseIndex)
{
	if (Value.IsA(VK_StageSwitch))
	{
		return Value.Type;
	}
	const FValue* Use = Value.GetUses()[UseIndex];
	check(Use);
	return Use->Type;
}

FComponentMask FValue::MapComponentsToUse(int32 UseIndex, FComponentMask ConsumerMask) const
{
	// Most values read each use whole: return before looking up the use type.
	switch (Kind)
	{
		case VK_Composite:
			// Primitive Composite needs every component whole.
			if (!Type.IsCompound())
			{
				return AllComponentsMask;
			}
			break;

		case VK_Subscript:
		case VK_Branch:
		case VK_Switch:
		case VK_Loop:
		case VK_LoopIterationIndex:
		case VK_SideEffect:
		case VK_StageSwitch:
			break;

		default:
			// Opaque kinds read each use as a whole.
			return AllComponentsMask;
	}

	const FType UseType = GetUseType(*this, UseIndex);

	// A value with more leaf components than a mask addresses is an error the analyzer reports. Its uses are read whole.
	if (Type.GetNumLeafComponents() > MaxLeafComponentsPerValue || UseType.GetNumLeafComponents() > MaxLeafComponentsPerValue)
	{
		return AllComponentsMask;
	}

	// Reads the leaf components in Mask from a use expected to have ExpectedType, so that Mask addresses its leaf
	// components. A use of another type (e.g. a poison value holding a deferred error) is read whole instead.
	auto ReadLeafComponents = [UseType](FType ExpectedType, FComponentMask Mask)
	{
		return UseType == ExpectedType || Mask == 0 ? Mask : AllComponentsMask;
	};

	switch (Kind)
	{
		case VK_Composite:
		{
			// Aggregate and tuple Composite: a component holding an aggregate or a tuple is read with the leaf
			// components the consumer reads from it. Any other component is a single leaf component, which gates
			// whether it is read at all.
			const int32 FirstLeafComponent = Type.GetFirstLeafComponentIn(UseIndex);
			const FComponentMask ReadFromComponent = ConsumerMask & MakeComponentRangeMask(FirstLeafComponent, Type.GetNumLeafComponentsIn(UseIndex));
			const FType ComponentType = Type.GetComponentType(UseIndex);
			if (ComponentType.IsCompound())
			{
				return ReadLeafComponents(ComponentType, ReadFromComponent >> FirstLeafComponent);
			}
			return ReadFromComponent != 0 ? AllComponentsMask : 0;
		}

		case VK_Subscript:
		{
			const int32 Index = static_cast<const FSubscript*>(this)->Index;
			if (!UseType.IsCompound())
			{
				// Project a single lane: which lane is read is fixed by Index, regardless of ConsumerMask.
				return FComponentMask(1) << Index;
			}

			// Out of a component holding an aggregate or a tuple, only the leaf components the consumer reads are read.
			// Any other component is a single leaf component.
			const int32 FirstLeafComponent = UseType.GetFirstLeafComponentIn(Index);
			const FComponentMask ComponentMask = MakeComponentRangeMask(FirstLeafComponent, UseType.GetNumLeafComponentsIn(Index));
			const FType ComponentType = UseType.GetComponentType(Index);
			if (ComponentType.IsCompound() && Type == ComponentType)
			{
				return (ConsumerMask << FirstLeafComponent) & ComponentMask;
			}
			return ComponentMask;
		}

		case VK_Branch:
			// Use 0 is the condition (read whole); uses 1 and 2 are the arms, read with the consumer's mask.
			return UseIndex == 0 ? AllComponentsMask : ReadLeafComponents(Type, ConsumerMask);

		case VK_Switch:
			// Use 0 is the selector (read whole), the others are the default and the cases, read with the consumer's mask.
			return UseIndex == FSwitch::SelectorUseIndex ? AllComponentsMask : ReadLeafComponents(Type, ConsumerMask);

		case VK_Loop:
			// An aggregate or tuple loop reads the components of its initial, iteration and next values its consumer reads.
			// The count and condition are read whole.
			return Type.IsCompound() && UseIndex != 1 && UseIndex != 4 ? ReadLeafComponents(Type, ConsumerMask) : AllComponentsMask;

		case VK_LoopIterationIndex:
			// The index only depends on the scope of its iteration value, not on its components.
			return 0;

		case VK_SideEffect:
			// Use 0 is the passthrough value, whose aggregate or tuple components are read with the consumer's mask; use 1 is
			// the side effect itself, read whole.
			return UseIndex == 0 && Type.IsCompound() ? ReadLeafComponents(Type, ConsumerMask) : AllComponentsMask;

		case VK_StageSwitch:
			// Each use is the value in one stage, whose aggregate or tuple components are read with the consumer's mask.
			return Type.IsCompound() ? ConsumerMask : AllComponentsMask;

		default:
			UE_MIR_UNREACHABLE();
	}
}

FComponentMask FValue::MapComponentsFromUse(int32 UseIndex, FComponentMask UseMask) const
{
	const FType UseType = GetUseType(*this, UseIndex);
	if (Type.GetNumLeafComponents() > MaxLeafComponentsPerValue || UseType.GetNumLeafComponents() > MaxLeafComponentsPerValue)
	{
		return 0;
	}

	switch (Kind)
	{
		case VK_Composite:
		{
			if (!Type.IsCompound())
			{
				return 0;
			}

			// A component holding an aggregate or a tuple brings its leaf components. Any other component is a single one.
			const int32 FirstLeafComponent = Type.GetFirstLeafComponentIn(UseIndex);
			const FComponentMask ComponentMask = MakeComponentRangeMask(FirstLeafComponent, Type.GetNumLeafComponentsIn(UseIndex));
			if (ComponentMask == 0 || UseMask == 0)
			{
				return 0;
			}
			if (!Type.GetComponentType(UseIndex).IsCompound())
			{
				return ComponentMask;
			}
			return UseType.IsCompound() ? (UseMask << FirstLeafComponent) & ComponentMask : 0;
		}

		case VK_Subscript:
		{
			if (!UseType.IsCompound())
			{
				return 0;
			}

			// The leaf components of the component read out of the use.
			const int32 Index = static_cast<const FSubscript*>(this)->Index;
			const int32 FirstLeafComponent = UseType.GetFirstLeafComponentIn(Index);
			const FComponentMask ReadFromUse = UseMask & MakeComponentRangeMask(FirstLeafComponent, UseType.GetNumLeafComponentsIn(Index));
			return ReadFromUse != 0 ? ReadFromUse >> FirstLeafComponent : 0;
		}

		case VK_Branch:
			// The arms.
			return UseIndex != 0 && UseType == Type ? UseMask : 0;

		case VK_Switch:
			// The default and the cases.
			return UseIndex != FSwitch::SelectorUseIndex && UseType == Type ? UseMask : 0;

		case VK_Loop:
			// The initial and next values. The iteration value is the loop itself.
			return (UseIndex == 0 || UseIndex == 3) && UseType == Type ? UseMask : 0;

		case VK_SideEffect:
			// The passthrough value.
			return UseIndex == 0 && UseType == Type ? UseMask : 0;

		case VK_StageSwitch:
			// The value in one stage.
			return UseMask;

		default:
			return 0;
	}
}

bool FValue::HasPerComponentUses() const
{
	// Aggregate and tuple composites, branches, switches, loops, side effects and stage switches read their uses per component,
	// as do subscripts yielding a nested aggregate or tuple, which read the leaf components of their argument their
	// consumers read out of it. Everything else reads the same use components regardless of which output bits are live.
	return (Kind == VK_Composite || Kind == VK_Subscript || Kind == VK_Branch || Kind == VK_Switch || Kind == VK_Loop || Kind == VK_SideEffect || Kind == VK_StageSwitch) && Type.IsCompound();
}

FComponentMask FValue::GetLiveComponents(int32 EntryPointIndex) const
{
	if (const FInstruction* Instr = MIR::AsInstruction(this))
	{
		// Empty Linkage means the instruction was never touched by the analysis pass in any entry point (e.g. a
		// statically-referenced dep that was pruned as dead): no components are live.
		return Instr->Linkage.IsEmpty() ? 0 : Instr->Linkage[EntryPointIndex].LiveComponentMask;
	}
	// Non-instructions are atomic; once analysis has run, every output is considered live.
	return AllComponentsMask;
}

bool FValue::IsComponentLive(int32 ComponentIndex, int32 EntryPointIndex) const
{
	return IsAnyLeafComponentLive(Type.GetFirstLeafComponentIn(ComponentIndex), Type.GetNumLeafComponentsIn(ComponentIndex), EntryPointIndex);
}

bool FValue::IsAnyLeafComponentLive(int32 FirstLeafComponent, int32 NumLeafComponents, int32 EntryPointIndex) const
{
	return (GetLiveComponents(EntryPointIndex) & MakeComponentRangeMask(FirstLeafComponent, NumLeafComponents)) != 0;
}

bool FValue::IsTrue() const
{
	const MIR::FConstant* Constant = As<MIR::FConstant>();
	return Constant && Constant->Type.IsBoolean() && Constant->Boolean == true;
}

bool FValue::IsFalse() const
{
	const MIR::FConstant* Constant = As<MIR::FConstant>();
	return Constant && Constant->Type.IsBoolean() && Constant->Boolean == false;
}

FValue* FValue::GetStageValue(MIR::EStage Stage)
{
	FValue* Current = this;
	while (MIR::FStageSwitch* AsStageSwitch = Current->As<MIR::FStageSwitch>())
	{
		Current = AsStageSwitch->Args[Stage];
	}
	return Current;
}

bool FValue::AreAllTrue() const
{
	if (const MIR::FComposite* Composite = As<MIR::FComposite>())
	{
		for (const MIR::FValue* Component : Composite->GetComponents())
		{
			if (!Component->IsTrue())
			{
				return false;
			}
		}
		return true;
	}
	else
	{
		return IsTrue();
	}
}

bool FValue::AreAllFalse() const
{
	if (const MIR::FComposite* Composite = As<MIR::FComposite>())
	{
		for (const MIR::FValue* Component : Composite->GetComponents())
		{
			if (!Component->IsFalse())
			{
				return false;
			}
		}
		return true;
	}
	else
	{
		return IsFalse();
	}
}

bool FValue::AreAllExactlyZero() const
{
	if (const MIR::FComposite* Composite = As<MIR::FComposite>())
	{
		for (const MIR::FValue* Component : Composite->GetComponents())
		{
			if (!Component->AreAllExactlyZero())
			{
				return false;
			}
		}
		return true;
	}
	else if (const MIR::FConstant* Constant = As<MIR::FConstant>())
	{
		return (Constant->Type.IsInteger() && Constant->Integer == 0)
			|| (Constant->Type.IsFloat() && Constant->Float == 0.0f)
			|| (Constant->Type.IsDouble() && Constant->Double == 0.0);
	}
	return false;
}

bool FValue::AreAllNearlyZero() const
{
	if (const MIR::FComposite* Composite = As<MIR::FComposite>())
	{
		for (const MIR::FValue* Component : Composite->GetComponents())
		{
			if (!Component->AreAllNearlyZero())
			{
				return false;
			}
		}
		return true;
	}
	else if (const MIR::FConstant* Constant = As<MIR::FConstant>())
	{
		return (Constant->Type.IsInteger() && Constant->Integer == 0)
			|| (Constant->Type.IsFloat() && FMath::IsNearlyZero(Constant->Float))
			|| (Constant->Type.IsDouble() && FMath::IsNearlyZero(Constant->Double));
	}
	return false;
}

bool FValue::AreAllExactlyOne() const
{
	if (const MIR::FComposite* Composite = As<MIR::FComposite>())
	{
		for (const MIR::FValue* Component : Composite->GetComponents())
		{
			if (!Component->AreAllExactlyOne())
			{
				return false;
			}
		}
		return true;
	}
	else if (const MIR::FConstant* Constant = As<MIR::FConstant>())
	{
		return (Constant->Type.IsInteger() && Constant->Integer == 1)
			|| (Constant->Type.IsFloat() && Constant->Float == 1.0f)
			|| (Constant->Type.IsDouble() && Constant->Double == 1.0);
	}
	return false;
}

bool FValue::AreAllNearlyOne() const
{
	if (const MIR::FComposite* Composite = As<MIR::FComposite>())
	{
		for (const MIR::FValue* Component : Composite->GetComponents())
		{
			if (!Component->AreAllNearlyOne())
			{
				return false;
			}
		}
		return true;
	}
	else if (const MIR::FConstant* Constant = As<MIR::FConstant>())
	{
		return (Constant->Type.IsInteger() && Constant->Integer == 1)
			|| (Constant->Type.IsFloat() && FMath::IsNearlyEqual(Constant->Float, 1.0f))
			|| (Constant->Type.IsDouble() && FMath::IsNearlyEqual(Constant->Double, 1.0));
	}
	return false;
}

bool FValue::AreAllNonNegative() const
{
	if (const MIR::FComposite* Composite = As<MIR::FComposite>())
	{
		for (const MIR::FValue* Component : Composite->GetComponents())
		{
			if (!Component->AreAllNonNegative())
			{
				return false;
			}
		}
		return true;
	}
	else if (const MIR::FConstant* Constant = As<MIR::FConstant>())
	{
		switch (Constant->Type.GetPrimitive().ScalarKind)
		{
			case MIR::EScalarKind::Boolean:	return true;
			case MIR::EScalarKind::Integer:	return Constant->Integer >= 0;
			case MIR::EScalarKind::Float:	return Constant->Float >= 0.0f;
			case MIR::EScalarKind::Double:	return Constant->Double >= 0.0;
			default: UE_MIR_UNREACHABLE();
		}
	}
	return false;
}

bool FValue::AreAllNegative() const
{
	if (const MIR::FComposite* Composite = As<MIR::FComposite>())
	{
		for (const MIR::FValue* Component : Composite->GetComponents())
		{
			if (!Component->AreAllNegative())
			{
				return false;
			}
		}
		return true;
	}
	else if (const MIR::FConstant* Constant = As<MIR::FConstant>())
	{
		switch (Constant->Type.GetPrimitive().ScalarKind)
		{
			case MIR::EScalarKind::Boolean:	return false;
			case MIR::EScalarKind::Integer:	return Constant->Integer < 0;
			case MIR::EScalarKind::Float:	return Constant->Float < 0.0f;
			case MIR::EScalarKind::Double:	return Constant->Double < 0.0;
			default: UE_MIR_UNREACHABLE();
		}
	}
	return false;
}

bool FValue::IsConstant() const
{
	if (As<FConstant>())
	{
		return true;
	}
	if (const FComposite* AsComposite = As<FComposite>())
	{
		return Algo::AllOf(AsComposite->GetComponents(), [](const FValue* Component) { return !Component || Component->IsConstant(); });
	}
	return false;
}

TOptional<bool> FValue::TryGetConstantBool() const
{
	const FConstant* Constant = As<FConstant>();
	return Constant && Type.IsBoolScalar() ? Constant->Boolean : TOptional<bool>{};
}

TOptional<TInteger> FValue::TryGetConstantInteger() const
{
	const FConstant* Constant = As<FConstant>();
	return Constant && Type.IsInteger() && Type.IsScalar() ? Constant->Integer : TOptional<TInteger>{};
}

TOptional<TFloat> FValue::TryGetConstantFloat() const
{
	const FConstant* Constant = As<FConstant>();
	return Constant && Type.IsFloat() && Type.IsScalar() ? Constant->Float : TOptional<TFloat>{};
}

TOptional<FStringView> FValue::TryGetConstantString() const
{
	const FConstant* Constant = As<FConstant>();
	return Constant && Type.IsString() ? Constant->String.ToView() : TOptional<FStringView>{};
}

bool FValue::IsIntegralConstant() const
{
	if (const FConstant* Constant = As<FConstant>())
	{
		return
			Constant->Type.IsInteger() ||
			(Constant->Type.IsFloat() && FMath::RoundToFloat(Constant->Float) == Constant->Float) ||
			(Constant->Type.IsDouble() && FMath::RoundToFloat(Constant->Double) == Constant->Double);
	}
	if (const FComposite* Composite = As<FComposite>())
	{
		for (FValue const* Component : Composite->GetComponents())
		{
			if (!Component->IsIntegralConstant())
			{
				return false;
			}
		}

		// All components of the composite were integral constants
		return true;
	}
	return false;
}

bool FValue::IsSplat() const
{
	if (const FComposite* Composite = this->As<FComposite>())
	{
		TConstArrayView<FValue*> Components = Composite->GetComponents();

		for (int32 ComponentIndex = 1; ComponentIndex < Components.Num(); ++ComponentIndex)
		{
			if (Components[ComponentIndex] != Components[0])
			{
				return false;
			}
		}
		return true;
	}
	return false;
}

bool FValue::Equals(const FValue* Other) const
{
	if (this == Other)
	{
		return true;
	}

	// A block-scoped value (e.g. a loop iteration value) is only equal to itself, as the values of distinct blocks have the same bytes.
	// So is an impure one, as identical impure values are distinct emissions that each run.
	if (const FInstruction* Instr = AsInstruction(this); Instr && (Instr->IsBlockScoped() || !Instr->IsPure()))
	{
		return false;
	}

	// So is a uniform ref, as each one is another uniform.
	if (IsUniformRef())
	{
		return false;
	}

	// Get the size of this value in bytes. It should match that of Other, since the value kinds are the same.
	uint32 SizeInBytes = GetSizeInBytes();
	if (SizeInBytes != Other->GetSizeInBytes())
	{
		return false;
	}

	// Values are PODs by design, therefore simply comparing bytes is sufficient.  Ignore the analysis data
	// at the front of the structure, assuming it is unimportant for comparisons.
	const uint32 IgnoreSize = sizeof(MIR::FValueAnalysisData);

	// Each module has its own implementation table for an extern definition type, so externs emitted from different
	// modules compare the token of their definition type instead of the table pointer. A definition holding a pointer,
	// e.g. to a string literal, still only matches the same pointer, which can differ between modules too.
	if (const FExtern* Extern = As<FExtern>())
	{
		const FExtern* OtherExtern = Other->As<FExtern>();
		if (!OtherExtern || Extern->Impl->DefinitionTypeTag != OtherExtern->Impl->DefinitionTypeTag)
		{
			return false;
		}
		const uint8* Bytes = (const uint8*)this;
		const uint8* OtherBytes = (const uint8*)Other;
		const uint32 ImplOffset = uint32((const uint8*)&Extern->Impl - Bytes);
		const uint32 AfterImpl = ImplOffset + uint32(sizeof(decltype(FExtern::Impl)));
		return FMemory::Memcmp(Bytes + IgnoreSize, OtherBytes + IgnoreSize, ImplOffset - IgnoreSize) == 0
			&& FMemory::Memcmp(Bytes + AfterImpl, OtherBytes + AfterImpl, SizeInBytes - AfterImpl) == 0;
	}

	return FMemory::Memcmp((const uint8*)this + IgnoreSize, (const uint8*)Other + IgnoreSize, SizeInBytes - IgnoreSize) == 0;
}

bool FValue::EqualsConstant(float TestValue) const
{
	const MIR::FConstant* ValueConstant = this->As<MIR::FConstant>();

	if (ValueConstant)
	{
		switch (ValueConstant->Type.GetPrimitive().ScalarKind)
		{
			case MIR::EScalarKind::Boolean:	return ValueConstant->Boolean == !!TestValue;
			case MIR::EScalarKind::Integer:	return ValueConstant->Integer == (TInteger)TestValue;
			case MIR::EScalarKind::Float:	return ValueConstant->Float == TestValue;
			case MIR::EScalarKind::Double:	return ValueConstant->Double == TestValue;
			default: UE_MIR_UNREACHABLE();
		}
	}
	return false;
}

bool FValue::EqualsConstant(FVector4f TestValue) const
{
	if (this->Kind == MIR::VK_Constant)
	{
		return EqualsConstant(TestValue.X);
	}
	else if (this->Kind == MIR::VK_Composite)
	{
		TConstArrayView<FValue*> Components = static_cast<const FComposite*>(this)->GetComponents();
		int32 NumComponents = FMath::Min(Components.Num(), 4);

		for (int32 ComponentIndex = 0; ComponentIndex < NumComponents; ++ComponentIndex)
		{
			if (!Components[ComponentIndex]->EqualsConstant(TestValue[ComponentIndex]))
			{
				return false;
			}
		}
		return true;
	}
	else
	{
		return false;
	}
}

FValue* FValue::GetUnderlyingValue()
{
	FValue* Value = this;
	while (FSideEffect* SideEffect = Value->As<FSideEffect>())
	{
		Value = SideEffect->PassthroughValue;
	}
	return Value;
}

const FValue* FValue::GetUnderlyingValue() const
{
	const FValue* Value = this;
	while (const FSideEffect* SideEffect = Value->As<FSideEffect>())
	{
		Value = SideEffect->PassthroughValue;
	}
	return Value;
}

UObject* FValue::GetTextureObject() const
{
	if (const FTextureUniformRef* Uniform = GetUnderlyingValue()->As<FTextureUniformRef>())
	{
		return Uniform->Texture;
	}
	return nullptr;
}

FTextureUniformRef* FValue::GetTextureUniform()
{
	return GetUnderlyingValue()->As<FTextureUniformRef>();
}

const FTextureUniformRef* FValue::GetTextureUniform() const
{
	return GetUnderlyingValue()->As<FTextureUniformRef>();
}

FInstruction* AsInstruction(FValue* Value)
{
	return Value && (Value->Kind > VK_InstructionBegin && Value->Kind < VK_InstructionEnd) ? static_cast<FInstruction*>(Value) : nullptr;
}

const FInstruction* AsInstruction(const FValue* Value)
{
	return AsInstruction(const_cast<FValue*>(Value));
}

bool ConsumerImposesPrecisionOnOperands(const FValue* Consumer)
{
	if (!Consumer)
	{
		return false;
	}

	switch (Consumer->Kind)
	{
		case VK_TextureRead:
			return false;
		case VK_Extern:
			return static_cast<const FExtern*>(Consumer)->GetInfo().OutputPrecision == EExternOutputPrecision::Inherit;
		default:
			return true;
	}
}

TConstArrayView<FValue*> FNop::GetArguments() const
{
	return { reinterpret_cast<FValue* const*>(this + 1), NumArguments };
}

TConstArrayView<uint8> FSwitch::GetCaseArms() const
{
	return { reinterpret_cast<uint8 const*>(reinterpret_cast<FValue* const*>(this + 1) + DefaultUseIndex + NumArms), NumCases };
}

FBlock* FBlock::FindCommonParentWith(MIR::FBlock* Other)
{
	FBlock* A = this;
	FBlock* B = Other;

	if (A == B)
	{
		return A;
	}

	while (A->Level > B->Level)
	{
		A = A->Parent;
	}

	while (B->Level > A->Level)
	{
		B = B->Parent;
	}

	while (A != B)
	{
		A = A->Parent;
		B = B->Parent;
	}

	return A;
}

// This global is needed to allow the Visual Studio debugger (and subsequently Natvis) to have access to the "TComposite<1>" type identifer, as used in the function below.
TComposite<1> GCompositeNatvisPrototype;

TConstArrayView<FValue*> FComposite::GetComponents() const
{
	check(Type.IsPrimitive() || Type.IsCompound());
	const int32 NumComponents = Type.GetNumComponents();

	auto Ptr = static_cast<const TComposite<1>*>(this)->Components;
	return { Ptr, NumComponents };
}

TArrayView<FValue*> FComposite::GetMutableComponents()
{
	// const_cast is okay here as it's used only to get the array of components
	TConstArrayView<FValue*> Components = static_cast<const FComposite*>(this)->GetComponents();
	return { const_cast<FValue**>(Components.GetData()), Components.Num() };
}

bool FComposite::AreComponentsConstant() const
{
	for (FValue const* Component : GetComponents())
	{
		if (Component && !Component->As<FConstant>())
		{
			return false;
		}
	}
	return true;
}

void FInstruction::AllocatePerEntryPointStorage(int32 NumEntryPoints, FMemStackBase& Allocator)
{
	if (Linkage.IsEmpty())
	{
		FInstructionLinkage* Data = (FInstructionLinkage*)Allocator.Alloc(sizeof(FInstructionLinkage) * NumEntryPoints, alignof(FInstructionLinkage));
		Linkage = { Data, NumEntryPoints };
		ZeroArray(Linkage);
	}

	if (FBranch* Branch = As<FBranch>())
	{
		if (Branch->TrueBlock.IsEmpty())
		{
			FBlock* Data = (FBlock*)Allocator.Alloc(sizeof(FBlock) * NumEntryPoints, alignof(FBlock));
			Branch->TrueBlock = { Data, NumEntryPoints };
			ZeroArray(Branch->TrueBlock);
		}
		if (Branch->FalseBlock.IsEmpty())
		{
			FBlock* Data = (FBlock*)Allocator.Alloc(sizeof(FBlock) * NumEntryPoints, alignof(FBlock));
			Branch->FalseBlock = { Data, NumEntryPoints };
			ZeroArray(Branch->FalseBlock);
		}
	}
	else if (FSwitch* Switch = As<FSwitch>())
	{
		if (Switch->ArmBlocks.IsEmpty())
		{
			// One block per arm, in each entry point.
			const int32 NumBlocks = NumEntryPoints * Switch->NumArms;
			FBlock* Data = (FBlock*)Allocator.Alloc(sizeof(FBlock) * NumBlocks, alignof(FBlock));
			Switch->ArmBlocks = { Data, NumBlocks };
			ZeroArray(Switch->ArmBlocks);
		}
	}
	else if (FLoop* Loop = As<FLoop>())
	{
		if (Loop->BodyBlock.IsEmpty())
		{
			FBlock* Data = (FBlock*)Allocator.Alloc(sizeof(FBlock) * NumEntryPoints, alignof(FBlock));
			Loop->BodyBlock = { Data, NumEntryPoints };
			ZeroArray(Loop->BodyBlock);
			for (FBlock& Block : Loop->BodyBlock)
			{
				Block.Placement = EBlockPlacement::Outside;
			}
		}
	}
}

FBlock* FInstruction::GetTargetBlockForUse(int32 EntryPointIndex, int32 UseIndex)
{
	if (auto Branch = As<FBranch>())
	{
		switch (UseIndex)
		{
			case 0: return Linkage[EntryPointIndex].Block; 		// ConditionArg goes into the same block as this instruction's
			case 1: return &Branch->TrueBlock[EntryPointIndex]; 	// TrueArg
			case 2: return &Branch->FalseBlock[EntryPointIndex]; // FalseArg
			default: UE_MIR_UNREACHABLE();
		}
	}

	// The selector is evaluated before the switch, each arm in its own block.
	if (FSwitch* Switch = As<FSwitch>())
	{
		return UseIndex == FSwitch::SelectorUseIndex ? Linkage[EntryPointIndex].Block : &Switch->GetArmBlock(EntryPointIndex, UseIndex);
	}

	// The initial value and the count are evaluated before the loop, everything else in its body.
	if (FLoop* Loop = As<FLoop>())
	{
		const bool bEvaluatedBeforeLoop = UseIndex < 2;
		return bEvaluatedBeforeLoop ? Linkage[EntryPointIndex].Block : &Loop->BodyBlock[EntryPointIndex];
	}

	// By default, dependencies can go in the same block as this instruction
	return Linkage[EntryPointIndex].Block;
}

bool FInstruction::IsBlockScoped() const
{
	return Kind == VK_LoopIterationValue;
}

bool FInstruction::IsScopingUse(int32 UseIndex) const
{
	// A loop scopes its iteration value to its body.
	return Kind == VK_Loop && UseIndex == 2;
}

int32 FInstruction::GetNumPriorityUses() const
{
	// A loop's initial value and count are evaluated before its body, so they are analyzed before its iteration value is
	// scoped to the body and can't depend on it.
	return Kind == VK_Loop ? 2 : 0;
}

bool FInstruction::HasDivergentScopes() const
{
	// A loop with an exit condition may stop at a different iteration in each pixel.
	if (const FLoop* Loop = As<FLoop>())
	{
		return Loop->ConditionArg != nullptr;
	}

	// Neighboring pixels may select different arms of a switch, whatever its control hint, unless its selector is
	// uniform. The flag is conservative, so a selector without it may still be the same in every pixel.
	if (FSwitch const* Switch = As<FSwitch>())
	{
		return !Switch->GetSelector()->HasFlags(EValueFlags::Uniform);
	}
	return false;
}

bool FValue::IsPure() const
{
	if (const FExtern* Extern = As<FExtern>())
	{
		return EnumHasAnyFlags(Extern->GetInfo().Flags, EExternFlags::Pure);
	}
	if (const FCall* Call = As<FCall>())
	{
		return Call->Function->bPure;
	}
	return true;
}

bool FValue::IsUniformRef() const
{
	return Kind == VK_PrimitiveUniformRef || Kind == VK_TextureUniformRef || Kind == VK_TextureCollectionUniformRef;
}

bool FInstruction::UsesScreenSpaceDerivatives() const
{
	if (const FPartialDerivative* PartialDerivative = As<FPartialDerivative>())
	{
		return PartialDerivative->bHardwareDerivative;
	}
	if (const FTextureRead* TextureRead = As<FTextureRead>())
	{
		return TextureRead->Mode == ETextureReadMode::MipAuto || TextureRead->Mode == ETextureReadMode::MipBias;
	}
	if (const FExtern* Extern = As<FExtern>())
	{
		return EnumHasAnyFlags(Extern->GetInfo().Flags, EExternFlags::UsesScreenSpaceDerivatives);
	}
	return false;
}

FStringView FInstruction::GetName() const
{
	if (const FRootOutput* RootOutput = MIR::As<FRootOutput>(this))
	{
		return RootOutput->Name;
	}
	return {};
}

int32 FInstruction::GetOutputPriority() const
{
	if (const FRootOutput* RootOutput = MIR::As<FRootOutput>(this))
	{
		return RootOutput->Priority;
	}
	if (Kind == VK_Return)
	{
		return 0;
	}
	// Otherwise use a large priority based on this instruction kind
	return 1024 + Kind;
}

bool IsUnaryOperator(EOperator Op)
{
	return Op >= UO_FirstUnaryOperator && Op < BO_FirstBinaryOperator;
}

bool IsBinaryOperator(EOperator Op)
{
	return Op >= BO_FirstBinaryOperator && Op < TO_FirstTernaryOperator;
}

bool IsTernaryOperator(EOperator Op)
{
	return Op >= TO_FirstTernaryOperator;
}

int GetOperatorArity(EOperator Op)
{
	return IsUnaryOperator(Op) ? 1
		: IsBinaryOperator(Op) ? 2
		: 3;
}

const TCHAR* LexToString(EOperator Op)
{
	// Note: sorted alphabetically
	switch (Op)
	{
		/* Unary operators */
		case UO_Abs: return TEXT("Abs");
		case UO_ACos: return TEXT("ACos");
		case UO_ACosFast: return TEXT("ACosFast");
		case UO_ACosh: return TEXT("ACosh");
		case UO_ASin: return TEXT("ASin");
		case UO_ASinFast: return TEXT("ASinFast");
		case UO_ASinh: return TEXT("ASinh");
		case UO_ATan: return TEXT("ATan");
		case UO_ATanFast: return TEXT("ATanFast");
		case UO_ATanh: return TEXT("ATanh");
		case UO_BitwiseNot: return TEXT("BitwiseNot");
		case UO_Ceil: return TEXT("Ceil");
		case UO_Cos: return TEXT("Cos");
		case UO_Cosh: return TEXT("Cosh");
		case UO_Exponential: return TEXT("Exponential");
		case UO_Exponential2: return TEXT("Exponential2");
		case UO_Floor: return TEXT("Floor");
		case UO_Frac: return TEXT("Frac");
		case UO_IsFinite: return TEXT("IsFinite");
		case UO_IsInf: return TEXT("IsInf");
		case UO_IsNan: return TEXT("IsNan");
		case UO_Length: return TEXT("Length");
		case UO_Logarithm: return TEXT("Logarithm");
		case UO_Logarithm10: return TEXT("Logarithm10");
		case UO_Logarithm2: return TEXT("Logarithm2");
		case UO_LWCTile: return TEXT("LWCTile");
		case UO_Negate: return TEXT("Negate");
		case UO_Normalize: return TEXT("Normalize");
		case UO_Not: return TEXT("Not");
		case UO_Reciprocal: return TEXT("Reciprocal");
		case UO_Round: return TEXT("Round");
		case UO_Rsqrt: return TEXT("Rsqrt");
		case UO_Saturate: return TEXT("Saturate");
		case UO_Sign: return TEXT("Sign");
		case UO_Sin: return TEXT("Sin");
		case UO_Sinh: return TEXT("Sinh");
		case UO_Sqrt: return TEXT("Sqrt");
		case UO_Tan: return TEXT("Tan");
		case UO_Tanh: return TEXT("Tanh");
		case UO_Transpose: return TEXT("Transpose");
		case UO_Truncate: return TEXT("Truncate");

		/* Binary operators */
		case BO_Add: return TEXT("Add");
		case BO_And: return TEXT("And");
		case BO_ATan2: return TEXT("ATan2");
		case BO_ATan2Fast: return TEXT("ATan2Fast");
		case BO_BitShiftLeft: return TEXT("BitShiftLeft");
		case BO_BitShiftRight: return TEXT("BitShiftRight");
		case BO_BitwiseAnd: return TEXT("BitwiseAnd");
		case BO_BitwiseOr: return TEXT("BitwiseOr");
		case BO_BitwiseXor: return TEXT("BitwiseXor");
		case BO_Cross: return TEXT("Cross");
		case BO_Distance: return TEXT("Distance");
		case BO_Divide: return TEXT("Divide");
		case BO_DivideFast: return TEXT("DivideFast");
		case BO_Dot: return TEXT("Dot");
		case BO_Equals: return TEXT("Equals");
		case BO_Fmod: return TEXT("Fmod");
		case BO_GreaterThan: return TEXT("GreaterThan");
		case BO_GreaterThanOrEquals: return TEXT("GreaterThanOrEquals");
		case BO_LessThan: return TEXT("LessThan");
		case BO_LessThanOrEquals: return TEXT("LessThanOrEquals");
		case BO_Max: return TEXT("Max");
		case BO_Min: return TEXT("Min");
		case BO_Modulo: return TEXT("Modulo");
		case BO_Multiply: return TEXT("Multiply");
		case BO_MatrixMultiply: return TEXT("MatrixMultiply");
		case BO_NotEquals: return TEXT("NotEquals");
		case BO_Or: return TEXT("Or");
		case BO_Pow: return TEXT("Pow");
		case BO_Step: return TEXT("Step");
		case BO_Subtract: return TEXT("Subtract");

		/* Ternary operators */
		case TO_Clamp: return TEXT("Clamp");
		case TO_Lerp: return TEXT("Lerp");
		case TO_Select: return TEXT("Select");
		case TO_Smoothstep: return TEXT("Smoothstep");
		
		case O_Invalid: return TEXT("Invalid");
		case OperatorCount: UE_MIR_UNREACHABLE();
	}

	return TEXT("???");
}

EPreshader2Opcode ToPreshader2Opcode(EOperator Op)
{
	switch (Op)
	{
	case UO_Abs: return EPreshader2Opcode::Abs;
	case UO_ACos: return EPreshader2Opcode::ACos;
	case UO_ACosFast: return EPreshader2Opcode::ACos;
	case UO_ASin: return EPreshader2Opcode::ASin;
	case UO_ASinFast: return EPreshader2Opcode::ASin;
	case UO_ATan: return EPreshader2Opcode::ATan;
	case UO_ATanFast: return EPreshader2Opcode::ATan;
	case UO_Ceil: return EPreshader2Opcode::Ceil;
	case UO_Cos: return EPreshader2Opcode::Cos;
	case UO_Exponential: return EPreshader2Opcode::Exponential;
	case UO_Exponential2: return EPreshader2Opcode::Exponential2;
	case UO_Floor: return EPreshader2Opcode::Floor;
	case UO_Frac: return EPreshader2Opcode::Frac;
	case UO_Length: return EPreshader2Opcode::Length;
	case UO_Logarithm: return EPreshader2Opcode::Logarithm;
	case UO_Logarithm10: return EPreshader2Opcode::Logarithm10;
	case UO_Logarithm2: return EPreshader2Opcode::Logarithm2;
	case UO_Negate: return EPreshader2Opcode::Negate;
	case UO_Normalize: return EPreshader2Opcode::Normalize;
	case UO_Reciprocal: return EPreshader2Opcode::Reciprocal;
	case UO_Round: return EPreshader2Opcode::Round;
	case UO_Saturate: return EPreshader2Opcode::Saturate;
	case UO_Sign: return EPreshader2Opcode::Sign;
	case UO_Sin: return EPreshader2Opcode::Sin;
	case UO_Sqrt: return EPreshader2Opcode::Sqrt;
	case UO_Tan: return EPreshader2Opcode::Tan;
	case UO_Truncate: return EPreshader2Opcode::Truncate;

	case BO_Add: return EPreshader2Opcode::Add;
	case BO_ATan2: return EPreshader2Opcode::ATan2;
	case BO_ATan2Fast: return EPreshader2Opcode::ATan2;
	case BO_Cross: return EPreshader2Opcode::Cross;
	case BO_Divide: return EPreshader2Opcode::Divide;
	case BO_Dot: return EPreshader2Opcode::Dot;
	case BO_Fmod: return EPreshader2Opcode::Fmod;
	case BO_Max: return EPreshader2Opcode::Max;
	case BO_Min: return EPreshader2Opcode::Min;
	case BO_Modulo: return EPreshader2Opcode::Fmod;
	case BO_Multiply: return EPreshader2Opcode::Multiply;
	case BO_Subtract: return EPreshader2Opcode::Subtract;

	case UO_Not: return EPreshader2Opcode::Not;
	case BO_And: return EPreshader2Opcode::And;
	case BO_Or: return EPreshader2Opcode::Or;
	case BO_Equals: return EPreshader2Opcode::Equal;
	// Greater than comparisons map to less than, with arguments swapped by the emitter.
	case BO_GreaterThan: return EPreshader2Opcode::LessThan;
	case BO_GreaterThanOrEquals: return EPreshader2Opcode::LessThanOrEqual;
	case BO_LessThan: return EPreshader2Opcode::LessThan;
	case BO_LessThanOrEquals: return EPreshader2Opcode::LessThanOrEqual;
	case BO_NotEquals: return EPreshader2Opcode::NotEqual;

	case TO_Select: return EPreshader2Opcode::Select;
	}

	return EPreshader2Opcode::Invalid;
}

const TCHAR* LexToString(ETextureReadMode Mode)
{
	switch (Mode)
	{
		case ETextureReadMode::GatherRed: return TEXT("GatherRed");
		case ETextureReadMode::GatherGreen: return TEXT("GatherGreen");
		case ETextureReadMode::GatherBlue: return TEXT("GatherBlue");
		case ETextureReadMode::GatherAlpha: return TEXT("GatherAlpha");
		case ETextureReadMode::MipAuto: return TEXT("MipAuto");
		case ETextureReadMode::MipLevel: return TEXT("MipLevel");
		case ETextureReadMode::MipBias: return TEXT("MipBias");
		case ETextureReadMode::Derivatives: return TEXT("Derivatives");
		default: UE_MIR_UNREACHABLE();
	}
}

void FStageSwitch::SetArgs(FValue* PixelStageArg, FValue* OtherStagesArg)
{
	for (uint32 i = 0; i < NumStages; ++i)
	{
		Args[i]= (i == Stage_Pixel) ? PixelStageArg : OtherStagesArg;
	}
}

uint32 GetTypeHash(const FFunctionParameter& F)
{
	return HashCombine(GetTypeHash(F.Name), GetTypeHash(F.Type));
}

bool FFunction::Equals(const FFunction* Other) const
{
	return Kind == Other->Kind
		&& Name == Other->Name
		&& ReturnType == Other->ReturnType
		&& NumInputOnlyParams == Other->NumInputOnlyParams
		&& NumInputAndOutputParams == Other->NumInputAndOutputParams
		&& NumParameters == Other->NumParameters
		&& bPure == Other->bPure
		&& CompareItems(Parameters, Other->Parameters, NumParameters);
}

uint32 GetTypeHash(const FFunction& F)
{
	uint32 Hash = GetTypeHash(F.Name);
	Hash = HashCombine(Hash, ::GetTypeHash((uint8)F.Kind));
	Hash = HashCombine(Hash, ::GetTypeHash(F.NumInputOnlyParams));
	Hash = HashCombine(Hash, ::GetTypeHash(F.NumInputAndOutputParams));
	Hash = HashCombine(Hash, ::GetTypeHash(F.NumParameters));
	Hash = HashCombine(Hash, GetTypeHash(F.ReturnType));
	Hash = HashCombine(Hash, ::GetTypeHash(F.bPure));
	Hash = HashCombine(Hash, ArrayViewHash(TConstArrayView<FFunctionParameter>{ F.Parameters, F.NumParameters }));
	return Hash;
}

bool FFunctionHLSL::Equals(const FFunctionHLSL* Other) const
{
	return FFunction::Equals(Other)
		&& Code == Other->Code
		&& Preamble == Other->Preamble
		&& MIR::ArrayViewEquals(Defines, Other->Defines)
		&& MIR::ArrayViewEquals(Includes, Other->Includes);
}

uint32 GetTypeHash(const FFunctionHLSL& F)
{
	uint32 Hash = GetTypeHash(static_cast<const FFunction&>(F));
	Hash = HashCombine(Hash, GetTypeHash(F.Code));
	Hash = HashCombine(Hash, GetTypeHash(F.Preamble));
	Hash = HashCombine(Hash, ArrayViewHash(F.Defines));
	Hash = HashCombine(Hash, ArrayViewHash(F.Includes));
	return Hash;
}

int32 FPrimitiveUniformRef::Analysis_NumComponents() const
{
	// Mask of zero means that no parent AnalyzeForPreshader pass ever marked a component used.
	if (!Analysis_ComponentMask)
	{
		return 0;
	}

	return 32 - FMath::CountLeadingZeros(Analysis_ComponentMask);
}

int32 FPrimitiveUniformRef::Analysis_NumAllocatedComponents() const
{
	if (!Type.IsVector())
	{
		return 1;
	}
	const int32 NumUsedComponents = Analysis_NumComponents();
	return NumUsedComponents ? NumUsedComponents : Type.GetPrimitive().NumComponents();
}

} // namespace MIR

#endif // #if WITH_EDITOR
