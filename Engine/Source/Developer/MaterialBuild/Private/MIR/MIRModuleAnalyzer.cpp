// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MIR/MIRModuleAnalyzer.h"

#if WITH_EDITOR

#include "Algo/Reverse.h"
#include "Algo/StableSort.h"
#include "Engine/Texture.h"
#include "MIR/MIRModule.h"
#include "MIR/MIRDebug.h"
#include "MIR/MIRValues.h"
#include "MIR/MIRTypes.h"
#include "MIR/MIRPreshader.h"
#include "MIR/MIRUniformAllocator.h"
#include "MIR/MIRValueMap.h"

static TAutoConsoleVariable<int32> CVarMaterialPrecisionBackwardProp(
	TEXT("r.Material.Translator.PrecisionBackwardProp"),
	1,
	TEXT("Selects how the new material translator runs the backward precision propagation pass.\n")
	TEXT("  0: Off.  Only the forward pass runs.\n")
	TEXT("  1: Full (Default).  Full consumers promote their inputs; Half consumers have no effect.\n")
	TEXT("     Assumption is most math defaults to half, and full precision is rare, but where\n")
	TEXT("     chosen, we want to broadly favor correctness for the entire tree feeding it.\n")
	TEXT("  2: Full and Half.  Same as 1 plus half consumers demote their inputs.  More aggressive\n")
	TEXT("     cost reduction, but may require explicit markup in many places to counteract it."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarMaterialPrecisionTexCoordFull(
	TEXT("r.Material.Translator.PrecisionTexCoordFull"),
	1,
	TEXT("Whether the new material translator attempts to force texture coordinate math to full precision.\n")
	TEXT("  0: Off.  Texture coordinates resolve like any other math.\n")
	TEXT("  1: On (Default).  Texture coordinates propagate full precision backwards through the expression tree.\n")
	TEXT("     In practice, TexCoord and World Position (used for spatially derived texture coordinates) are already\n")
	TEXT("     full precision, making this often have no effect on the generated HLSL, as these leaf values will have\n")
	TEXT("     propagated full precision forward.  However, more exotic TexCoord math (for example, based on normals)\n")
	TEXT("     can end up half, and this more conservative setting forces cases like those to full precision as well.\n"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarMaterialPrecisionFmodMaxHalfConstant(
	TEXT("r.Material.Translator.PrecisionFmodMaxHalfConstant"),
	256.0f,
	TEXT("Largest constant fmod/modulo divisor for which the new material translator may demote the result of an\n")
	TEXT("unbounded (e.g. Time or world position dependent) input to half precision.  Default 256.  A non-constant\n")
	TEXT("divisor has no statically known range, and is treated as unbounded, regardless of this CVar."),
	ECVF_RenderThreadSafe);


namespace MIR {
//////////////////////////////////////////////////////////////////////////////////////////
// Stateless helpers
//////////////////////////////////////////////////////////////////////////////////////////

//////////////////////////////////////////////////////////////////////////////////////////
// Preshader marking
//////////////////////////////////////////////////////////////////////////////////////////

// Returns whether Value is a preshader candidate: uniform and non-constant. Pure constants are
// emitted as HLSL literals directly and do not need preshader bytecode; non-uniform values are
// evaluated per-invocation on the GPU and thus are not preshaders either.
// Texture uniforms are excluded because they are bound through texture parameter slots, not the preshader scalar buffer.
static bool IsPreshaderCandidate(const MIR::FValue* Value)
{
	return Value
		&& Value->HasFlags(MIR::EValueFlags::Uniform)
		&& !Value->IsConstant()
		&& !Value->IsA(MIR::VK_TextureUniformRef)
		&& !Value->IsA(MIR::VK_TextureCollectionUniformRef);
}

// Returns the uniform table the analysis allocated a uniform ref in.
static MIR::FUniformTableId GetUniformRefTable(const MIR::FValue* Uniform)
{
	if (const MIR::FPrimitiveUniformRef* PrimitiveUniform = Uniform->As<MIR::FPrimitiveUniformRef>())
	{
		return PrimitiveUniform->Analysis_Uniform.Table;
	}
	if (const MIR::FTextureUniformRef* TextureUniform = Uniform->As<MIR::FTextureUniformRef>())
	{
		return TextureUniform->Analysis_Uniform.Table;
	}
	return Uniform->As<MIR::FTextureCollectionUniformRef>()->Analysis_Uniform.Table;
}

// Returns the preshader evaluating a preshader candidate: the one of its uniform table.
static FPreshaderEmitter* GetPreshader(TArrayView<FPreshaderEmitter> Preshaders, const MIR::FValue* Value)
{
	return &Preshaders[Value->Analysis_UniformTable().Index];
}

// Marks the given value as PreshaderOut: it is a uniform value directly consumed by at least one
// non-uniform value, so its result must be visible to the GPU through a uniform buffer slot.
// PreshaderOut is additive with Preshader (it does not clear it): every PreshaderOut is also a
// Preshader since it is evaluated on the CPU-side preshader. Called for uniform uses of a non-uniform
// value, i.e. on the fringe of the uniform subgraph.
static void MarkPreshaderOut(TArrayView<FPreshaderEmitter> Preshaders, MIR::FValue* Value)
{
	if (!IsPreshaderCandidate(Value) || Value->HasFlags(MIR::EValueFlags::PreshaderOut))
	{
		return;
	}

	FPreshaderEmitter* Preshader = GetPreshader(Preshaders, Value);
	Value->SetFlags(MIR::EValueFlags::PreshaderOut);

	// If this is an alias, mark the underlying value as PreshaderOut as well.  This may waste some space in the output buffer
	// if there is a mix of used and unused components, but this is assumed to be rare, and we want to err on the side of avoiding
	// the need to generate extra move opcodes, to save CPU perf.
	if (Value->Analysis_PreshaderOffset)
	{
		if (MIR::FValue* Alias = Preshader->ValueInfos[Value->Analysis_PreshaderOffset].Alias)
		{
			Alias->SetFlags(MIR::EValueFlags::PreshaderOut);
		}
	}

	// Composite is emitted here, as their emission is deferred, assuming composites will often be folded into operators or
	// dead stripped by the trivial tail swizzle optimization, unless there is a case where the final result actually needs
	// to be available on the GPU (the case we are encountering here).
	if (!Value->Analysis_PreshaderOffset)
	{
		// All other preshader compatible child expressions should already have been processed.
		MIR::FComposite* Composite = Value->As<MIR::FComposite>();
		check(Composite);
		Preshader->EmitComposite(Composite);
	}

	// Computed bools are evaluated as predicates, so the GPU needs them packed into bits.
	Preshader->EmitPackedBoolOutput(Value);
}

// Trivial Tail Swizzle optimization -- if this use is a swizzle (Composite of Subscripts all pointing to the same
// vector input value, or all identical values), we want to mark that underlying value as "PreshaderOut" rather than
// this one.  This prevents trivial tail swizzles from generating extra CPU preshader opcodes, given that swizzle on
// load is free.  For example, this is a common pattern that occurs when 3 components of a vector param are fetched:
//
//     _0 = Composite( Subscript(Param,0), Subscript(Param,1), Subscript(Param,2) );
//
// We're trying to avoid this generating an ".xyz" swizzle on the CPU.  For this example, the swizzle has the same
// order of components, but this optimization also applies if the components are reordered.  We want to apply this
// optimization here, to simplify downstream logic, which may involve multiple passes over the tree.  We can also
// accept constants as any of the parameters, as swizzling in a constant is also free.
static bool ApplyTrivialTailSwizzle(TArrayView<FPreshaderEmitter> Preshaders, MIR::FValue* Value)
{
	if (Value->HasFlags(MIR::EValueFlags::TrivialTailSwizzle))
	{
		return true;
	}

	MIR::FComposite* Composite{};
	if (!Value->Type.IsVector() || Value->GetUses().IsEmpty() || !(Composite = Value->As<MIR::FComposite>()))
	{
		return false;
	}

	// A Subscript aliases its underlying Arg, anything else aliases itself. Constants are free to swizzle in.
	// The composite is a trivial tail swizzle if every non-constant component aliases the same source.
	// Null component slots are produced by the Branch composite-stripping optimization to mark "this attribute is
	// shared between the two arms and lives on the parent result instead", so they don't constrain the source either.
	MIR::FValue* SourceAlias = nullptr;
	for (MIR::FValue* Component : Composite->GetComponents())
	{
		if (!Component || Component->As<MIR::FConstant>())
		{
			continue;
		}

		// A Subscript aliases its underlying Arg, anything else aliases itself.
		MIR::FSubscript* ComponentAsSubscript = Component->As<MIR::FSubscript>();
		MIR::FValue* ComponentAlias = ComponentAsSubscript ? ComponentAsSubscript->Arg : Component;

		// Anchor the expected source on the first non-constant component.
		if (!SourceAlias)
		{
			SourceAlias = ComponentAlias;
		}
		// Any disagreeing alias means this composite is not a pure swizzle of a single source.
		else if (SourceAlias != ComponentAlias)
		{
			return false;
		}
	}

	// Skip a dead SourceAlias, which was never analyzed.
	if (SourceAlias && !SourceAlias->IsAnalyzedInAnyStage())
	{
		return false;
	}

	// Push GPU materialization onto the source so this composite degenerates to a free swizzle.
	if (SourceAlias)
	{
		MarkPreshaderOut(Preshaders, SourceAlias);
	}

	// Tag the composite so downstream codegen knows to emit it as a swizzle on its source rather than a real value.
	Composite->SetFlags(MIR::EValueFlags::TrivialTailSwizzle);
	return true;
}

// Walks Value's operands and, for each uniform operand on the fringe of the uniform subgraph (a uniform consumed
// by a non-uniform Value), materializes it for the GPU as PreshaderOut.  Also keeps each uniform operand's used
// component mask up to date.  May re-run when an aggregate composite acquires new live operands, but this function
// only re-ORs masks and re-marks already-marked operands, both no-ops if previously done.
static void MarkPreshaderOutFringe(TArrayView<FPreshaderEmitter> Preshaders, MIR::FValue* Value)
{
	MIR::FSubscript* ValueAsSubscript = Value->As<MIR::FSubscript>();
	for (MIR::FValue* Use : Value->GetUses())
	{
		if (!Use)
		{
			continue;
		}

		// Update used component mask of uniform values.  Can't be done in UniformParameter_Analyze, because it needs
		// access to the parent Value to fetch its subscript index.
		if (MIR::FPrimitiveUniformRef* UseAsPrimitiveUniform = Use->As<MIR::FPrimitiveUniformRef>())
		{
			UseAsPrimitiveUniform->Analysis_ComponentMask |=
				Use->Type.IsScalar() ? 1 << 0
				: ValueAsSubscript   ? 1 << FMath::Clamp(ValueAsSubscript->Index, 0, 3)
				: (1 << Use->Type.GetPrimitive().NumComponents()) - 1;
		}

		// Live uses are analyzed before their consumer, so a use not analyzed yet is a dead slot (e.g. an unused
		// MaterialAttributes component) pruned upstream. Materializing it would read its unanalyzed components.
		// This skip runs after the mask update above so a uniform reached only through a pruned slot still records its
		// used components.
		// NOTE: for HasPerComponentUses values (aggregate and tuple composites) this continue can be transiently hit for
		// a seemingly pruned operand that becomes live on a later iteration.
		if (!Use->IsAnalyzedInAnyStage())
		{
			continue;
		}

		// If this value is not Uniform, each of its uniform uses is on the fringe of the uniform subgraph
		// and must be materialized for the GPU as PreshaderOut. Skip if the trivial tail swizzle
		// optimization applied.
		if (!Value->HasFlags(MIR::EValueFlags::Uniform) && IsPreshaderCandidate(Use))
		{
			if (!ApplyTrivialTailSwizzle(Preshaders, Use))
			{
				MarkPreshaderOut(Preshaders, Use);
			}
		}
	}
}

static void AnalyzeForPreshader(TArrayView<FPreshaderEmitter> Preshaders, MIR::FValue* Value)
{
	MarkPreshaderOutFringe(Preshaders, Value);

	// Every preshader candidate (uniform non-constant value) is evaluated on the CPU-side preshader and
	// receives the Preshader flag. Values on the fringe also get PreshaderOut additively (set earlier
	// via MarkPreshaderOut). Pure constants are emitted as HLSL literals and need no preshader.
	if (IsPreshaderCandidate(Value))
	{
		Value->SetFlags(MIR::EValueFlags::Preshader);
		GetPreshader(Preshaders, Value)->EmitValue(Value);
	}
}

//////////////////////////////////////////////////////////////////////////////////////////
// Precision resolution
//////////////////////////////////////////////////////////////////////////////////////////

// How an operator constrains the output range of an otherwise unbounded (e.g. Time-dependent) subexpression.
enum class EBoundedOutputKind : uint8
{
	// The output magnitude still grows with the input, so Unbounded keeps propagating through this value.
	Unbounded,

	// The output range is statically known and narrow enough to hold in half: the value absorbs Unbounded and
	// is demoted to half.
	BoundedHalf,

	// The output range is statically known but too wide to hold in half at useful resolution: the value still
	// absorbs Unbounded (a finite range means downstream math no longer needs the unbounded treatment) but stays
	// at full precision itself.
	BoundedFull,
};

// Returns the largest absolute component value of a constant, or max float if not a constant, with the assumption
// that dynamic values could have arbitrary range.
static float GetConstantMaxMagnitude(const MIR::FValue* Value)
{
	if (const MIR::FComposite* Composite = Value->As<MIR::FComposite>())
	{
		float MaxMagnitude = 0.0f;
		for (const MIR::FValue* Component : Composite->GetComponents())
		{
			MaxMagnitude = FMath::Max(MaxMagnitude, GetConstantMaxMagnitude(Component));
		}
		return MaxMagnitude;
	}

	if (const MIR::FConstant* Constant = Value->As<MIR::FConstant>(); Constant && Constant->Type.IsPrimitive())
	{
		switch (Constant->Type.GetPrimitive().ScalarKind)
		{
			case MIR::EScalarKind::Integer:	return FMath::Abs(static_cast<float>(Constant->Integer));
			case MIR::EScalarKind::Float:	return FMath::Abs(Constant->Float);
			case MIR::EScalarKind::Double:	return FMath::Abs(static_cast<float>(Constant->Double));
			default: break;
		}
	}

	return TNumericLimits<float>::Max();
}

// Classifies the output range of fmod / modulo, whose bound is the divisor rather than a fixed range like sin/cos/frac/step.
static EBoundedOutputKind GetFmodOutputKind(const MIR::FValue* Divisor)
{
	if (!Divisor || !Divisor->IsConstant())
	{
		return EBoundedOutputKind::Unbounded;
	}

	const float MaxHalfConstant = CVarMaterialPrecisionFmodMaxHalfConstant.GetValueOnAnyThread();
	return GetConstantMaxMagnitude(Divisor) <= MaxHalfConstant ? EBoundedOutputKind::BoundedHalf : EBoundedOutputKind::BoundedFull;
}

// Returns how an operator bounds its output, for operators whose mathematical output range is constrained regardless of
// input magnitude, and therefore able to absorb an input that came from a Time-dependent (unbounded) subexpression.
// Everything but fmod / modulo has a fixed range that always fits half; those two are bounded by their divisor and so
// are classified from it.
static EBoundedOutputKind GetBoundedOutputKind(const MIR::FValue* Value)
{
	if (const MIR::FOperator* Operator = Value->As<MIR::FOperator>())
	{
		switch (Operator->Op)
		{
			case MIR::UO_Cos:
			case MIR::UO_Frac:
			case MIR::UO_Saturate:
			case MIR::UO_Sin:
			case MIR::BO_Step:
			case MIR::TO_Smoothstep:
				return EBoundedOutputKind::BoundedHalf;
			case MIR::BO_Fmod:
			case MIR::BO_Modulo:
				return GetFmodOutputKind(Operator->BArg);
			default:
				return EBoundedOutputKind::Unbounded;
		}
	}
	return EBoundedOutputKind::Unbounded;
}

// Whether the operand at OperandIndex on Value should suppress precision propagation.  TO_Select's first operand
// is a boolean (or bool vector) condition.  While the bool-type filter for precision propagation also normally
// suppresses precision propagation, Time-dependence propagation iterates every operand regardless of type, so this
// solves that case, and is a spot to add similar logic in the future if necessary.  The integer selector of a switch
// only picks an arm, like the condition of a select.
static bool IsPrecisionIrrelevantOperand(const MIR::FValue* Value, int32 OperandIndex)
{
	if (const MIR::FOperator* Operator = Value->As<MIR::FOperator>())
	{
		if (Operator->Op == MIR::TO_Select && OperandIndex == 0)
		{
			return true;
		}
	}
	if (Value->IsA(MIR::VK_Switch) && OperandIndex == MIR::FSwitch::SelectorUseIndex)
	{
		return true;
	}
	return false;
}

// Returns the aggregate attribute a value reads, when that value is a subscript into an aggregate with precision markup.
// Aggregates are non-primitive types, so ResolveAnalysisPrecision exits early on them and they never carry Analysis_Half.
// That leaves reads out of an aggregate struct with no operand precision to inherit, so they need to fall back to the
// attribute's declared precision instead.
static const MIR::FAggregateAttribute* GetAggregateSubscriptWithPrecisionMarkup(const MIR::FValue* Value)
{
	const MIR::FSubscript* Subscript = Value->As<MIR::FSubscript>();
	if (!Subscript || !Subscript->Arg)
	{
		return nullptr;
	}

	const MIR::FAggregate* Aggregate = Subscript->Arg->Type.AsAggregate();
	return
		(Aggregate &&
		 Aggregate->Attributes.IsValidIndex(Subscript->Index) &&
		 EnumHasAnyFlags(Aggregate->Attributes[Subscript->Index].Flags, MIR::EAggregateAttributeFlags::HalfPrecision | MIR::EAggregateAttributeFlags::FullPrecision)) ? &Aggregate->Attributes[Subscript->Index] : nullptr;
}

// Whether Value reads an element out of a tuple. Tuple elements are stored in full precision locals.
static bool IsTupleElementRead(const MIR::FValue* Value)
{
	const MIR::FSubscript* Subscript = Value->As<MIR::FSubscript>();
	return Subscript && Subscript->Arg && Subscript->Arg->Type.AsTuple();
}

// Resolve EValueFlags::Analysis_Half for a single value, given that all of its inputs have already been resolved
// by earlier Analyze() calls in dependency order.  Also handles propagation of EPrecisionFlags::Unbounded and
// EValueFlags::Analysis_BoundedOutput.  bReadsUnboundedTupleElement is whether the value reads an element of a tuple
// that comes from an Unbounded value, as tuples have no precision of their own (see FLeafComponentState).
static void ResolveAnalysisPrecision(MIR::FValue* Value, bool bDefaultUniformsHalf, bool bReadsUnboundedTupleElement)
{
	// Bools, integers, textures, aggregates and the like carry neither a magnitude that can overflow half nor a half
	// representation of their own, so they terminate both the Unbounded propagation and the precision inheritance below.
	if (!Value->Type.IsAnyFloat())
	{
		return;
	}

	const MIR::FExtern* Extern = Value->As<MIR::FExtern>();
	const MIR::EExternOutputPrecision ExternOutputPrecision = Extern
		? Extern->GetInfo().OutputPrecision
		: MIR::EExternOutputPrecision::Inherit;

	// Unbounded flag propagation. The flag is OR'd from any Unbounded operand onto this value, then cleared
	// (and Analysis_BoundedOutput set instead) when this value is a bounded-output op like sin/cos/frac/fmod.
	// Leaf sources (time, world position) set Unbounded directly on their emitted FExtern in
	// the material emitter, which is why we also include this value's own pre-existing Unbounded
	// flag in the initial state.  Note this runs for LWC (double) values too, and not just floats, to support
	// world position getting demoted in precision by an LWC bounded output op (WSCos, WSSaturateDemote, etc).
	// All bounded output LWC functions implicitly demote to float, so further demotion to half precision will
	// only be applied to the float output for that case, never to the LWC input.
	bool bIsUnbounded = EnumHasAnyFlags(Value->PrecisionFlags, MIR::EPrecisionFlags::Unbounded) || bReadsUnboundedTupleElement;

	if (!bIsUnbounded)
	{
		// Texture reads and externs with an explicit output policy own their precision independently of operands.
		if (!Value->IsA(MIR::VK_TextureRead) && ExternOutputPrecision == MIR::EExternOutputPrecision::Inherit)
		{
			TConstArrayView<MIR::FValue*> Uses = Value->GetUses();
			for (int32 UseIndex = 0; UseIndex < Uses.Num(); ++UseIndex)
			{
				const MIR::FValue* Use = Uses[UseIndex];
				if (!Use)
				{
					continue;
				}
				if (IsPrecisionIrrelevantOperand(Value, UseIndex))
				{
					continue;
				}
				if (EnumHasAnyFlags(Use->PrecisionFlags, MIR::EPrecisionFlags::Unbounded))
				{
					bIsUnbounded = true;
					break;
				}
			}
		}
	}

	// Whether this value absorbed Time-dependence into a range that fits half precision.  Only meaningful once
	// Analysis_BoundedOutput has been set below.
	bool bBoundedOutputFitsHalf = false;

	if (bIsUnbounded)
	{
		// Bounded ops absorb Time-dependence, and set the the Analysis_BoundedOutput flag to suppress precision
		// narrowing casts that would otherwise be emitted for operands.  Note that absorbing the flag and being
		// demoted to half are separate decisions: an fmod by a large constant bounds the range (so it absorbs)
		// without that range being representable in half (so it stays full, see BoundedFull below).
		const EBoundedOutputKind BoundedOutputKind = GetBoundedOutputKind(Value);
		if (BoundedOutputKind != EBoundedOutputKind::Unbounded)
		{
			Value->Flags |= MIR::EValueFlags::Analysis_BoundedOutput;
			bIsUnbounded = false;
			bBoundedOutputFitsHalf = (BoundedOutputKind == EBoundedOutputKind::BoundedHalf);
		}
	}

	if (bIsUnbounded)
	{
		// Publish unboundedness so downstream consumers see it.
		Value->PrecisionFlags |= MIR::EPrecisionFlags::Unbounded;
	}

	// Half precision only applies to 32-bit float values. Doubles (LWC) stay full, and are only processed above so they
	// can relay the Unbounded flag.
	if (!Value->Type.IsFloat())
	{
		return;
	}

	// Tuple elements are stored in full precision locals, so a read out of one stays Full even if marked Half. The
	// backward pass relays the markup to the values the element comes from instead.
	if (IsTupleElementRead(Value))
	{
		return;
	}

	// Explicitly marked as full precision, no further action needed.
	if (EnumHasAnyFlags(Value->PrecisionFlags, MIR::EPrecisionFlags::FullRequested))
	{
		return;
	}

	// Explicitly marked as half precision, set Analysis_Half and no further action needed.
	// Also clear time dependence on explicit half requests.
	if (EnumHasAnyFlags(Value->PrecisionFlags, MIR::EPrecisionFlags::HalfRequested))
	{
		Value->Flags |= MIR::EValueFlags::Analysis_Half;
		Value->PrecisionFlags &= ~MIR::EPrecisionFlags::Unbounded;
		return;
	}

	// Time-dependent values don't need to run further precision inheritance logic, they are implicitly full precision.
	if (bIsUnbounded)
	{
		return;
	}

	// Values that just absorbed Time-dependence are automatically demoted to half, unless the range they absorbed into
	// is too wide for half to represent usefully (an fmod / modulo by a large constant divisor), in which case the value
	// keeps the flag but stays full.  If the user wants a bounded op to stay full regardless, they can explicitly mark it
	// as Full, exiting the function before this point.  Either way operand precision inheritance is skipped: the range
	// the op imposes on its output, not its inputs, is what decides the result precision.
	if (Value->HasFlags(MIR::EValueFlags::Analysis_BoundedOutput))
	{
		if (bBoundedOutputFitsHalf)
		{
			Value->Flags |= MIR::EValueFlags::Analysis_Half;
		}
		return;
	}

	switch (ExternOutputPrecision)
	{
		case MIR::EExternOutputPrecision::Half:
			Value->Flags |= MIR::EValueFlags::Analysis_Half;
			return;
		case MIR::EExternOutputPrecision::Full:
			return;
		case MIR::EExternOutputPrecision::Inherit:
			break;
	}

	// Inherit precision from operands' resolved state.
	bool bAnyOperandFull = false;
	bool bAnyOperandHalf = false;

	if (const MIR::FTextureRead* TextureRead = Value->As<MIR::FTextureRead>())
	{
		// Texture read instructions only inherit precision from their texture object operand.  Other inputs
		// (especially TexCoord) should not propagate their precision.
		const MIR::EPrecisionFlags TexFlags = TextureRead->TextureUniform->GetUnderlyingValue()->PrecisionFlags;
		bAnyOperandFull = EnumHasAnyFlags(TexFlags, MIR::EPrecisionFlags::FullRequested);
		bAnyOperandHalf = EnumHasAnyFlags(TexFlags, MIR::EPrecisionFlags::HalfRequested);
	}
	else
	{
		TConstArrayView<MIR::FValue*> Uses = Value->GetUses();
		for (int32 UseIndex = 0; UseIndex < Uses.Num(); ++UseIndex)
		{
			const MIR::FValue* Use = Uses[UseIndex];

			// Non-float operands (bools, ints, doubles, textures, samplers, shading models, etc.)
			// carry no precision signal.  This also filters out texture resource operands -- texture
			// resource precision propagation is handled above exclusively for FTextureRead.
			if (!Use || !Use->Type.IsFloat())
			{
				continue;
			}

			if (IsPrecisionIrrelevantOperand(Value, UseIndex))
			{
				// Operand is a structural input (e.g. TO_Select's boolean condition) whose precision
				// is unrelated to the math.  While the IsFloat filter above already catches TO_Select's
				// bool first arg, this may be extended to other operands in the future.
				continue;
			}

			if (!Use->IsAnalyzedInAnyStage())
			{
				// Operand hasn't been analyzed in any stage yet, so its Analysis_Half will not have been
				// initialized.  This case shows up for FStageSwitch, where the current analyzer pass only
				// processes active stages, but GetUses() returns all of the stage inputs.
				continue;
			}

			// Constants adopt precision from the types they are used with, and don't have implicit precision.
			if (Use->IsConstant())
			{
				continue;
			}

			if (Use->HasFlags(MIR::EValueFlags::Analysis_Half))
			{
				bAnyOperandHalf = true;
			}
			else
			{
				// A resolved float operand without Analysis_Half is implicitly Full.
				bAnyOperandFull = true;
			}
		}
	}

	bool bResolvedHalf;
	if (bAnyOperandFull)
	{
		bResolvedHalf = false;
	}
	else if (bAnyOperandHalf)
	{
		bResolvedHalf = true;
	}
	else if (const MIR::FTextureRead* TextureRead = Value->As<MIR::FTextureRead>())
	{
		bResolvedHalf = IsLDRSamplerType(TextureRead->SamplerType);

		// HDR/float textures (incl. float render targets) stay full precision even when LDR-classified.
		if (bResolvedHalf)
		{
			const UTexture* Texture = Cast<UTexture>(TextureRead->TextureUniform->GetTextureObject());
			bResolvedHalf = !(Texture && Texture->IsHDRFormat());
		}
	}
	else if (const MIR::FAggregateAttribute* SubscriptedAttribute = GetAggregateSubscriptWithPrecisionMarkup(Value))
	{
		// Reads out of an aggregate adopt the attribute's declared precision.
		bResolvedHalf = EnumHasAnyFlags(SubscriptedAttribute->Flags, MIR::EAggregateAttributeFlags::HalfPrecision);
	}
	else
	{
		// Primitive uniforms default to half if bDefaultUniformsHalf is set.
		// Other leaves (Builtins, GetVertexInterpolator) stay full unless explicitly marked.
		bResolvedHalf = (bDefaultUniformsHalf && Value->Kind == MIR::VK_PrimitiveUniformRef);
	}

	if (bResolvedHalf)
	{
		Value->Flags |= MIR::EValueFlags::Analysis_Half;
	}
}

//////////////////////////////////////////////////////////////////////////////////////////
// Backward precision propagation pass
//////////////////////////////////////////////////////////////////////////////////////////

// Whether the backward pass is allowed to overwrite this value's Analysis_Half.  Explicit precision markup represents
// a barrier to precision propagation, as does Unbounded (implicit full precision) and an aggregate attribute read whose
// precision is fixed by the aggregate's field declaration.
static bool BackwardPass_CanAdjust(const MIR::FValue* Value)
{
	if (!Value->Type.IsFloat())
	{
		// No Analysis_Half to change.
		return false;
	}

	if (EnumHasAnyFlags(Value->PrecisionFlags, MIR::EPrecisionFlags::HalfRequested | MIR::EPrecisionFlags::FullRequested))
	{
		// Explicit author markup is a barrier; treat it as the source of truth for this value.
		return false;
	}

	if (EnumHasAnyFlags(Value->PrecisionFlags, MIR::EPrecisionFlags::Unbounded))
	{
		// Unbounded subtrees can't be safely demoted, and promotion is moot since they're already Full.
		return false;
	}

	if (Value->HasFlags(MIR::EValueFlags::Analysis_BoundedOutput) && !Value->HasFlags(MIR::EValueFlags::Analysis_Half))
	{
		// A bounded-output op the forward pass deliberately left Full: either the author marked it Full, or the range it
		// bounded an unbounded input into is too wide for half (fmod by a large constant divisor).  Both are decisions
		// about what this value can represent, so they're a barrier like other explicit markup.
		return false;
	}

	if (GetAggregateSubscriptWithPrecisionMarkup(Value))
	{
		// A read out of an aggregate attribute that declares a precision is pinned by that declaration, and so is a
		// barrier just like explicit author markup above.  The type implicitly comes from the struct member's declaration,
		// and can't be adjusted.
		return false;
	}

	if (IsTupleElementRead(Value))
	{
		// Tuple elements are stored in full precision locals, so a read out of one is pinned Full.
		return false;
	}

	if (Value->Analysis_PreshaderOffset != 0)
	{
		// By design, any preshader-evaluated value is excluded from backward precision adjustment.  The reason
		// for this choice is that preshaders themselves always evaluate at full precision, and so there's no
		// GPU performance or correctness advantage to propagating math into them -- the precision level only
		// matters on the preshader output, which affects uniform buffer fetch bandwidth.  Allowing backward
		// precision would add complexity when dealing with aliases, as an alias could end up with different precision
		// than its underlying value, so if we change this behavior, that needs to be taken into account.
		return false;
	}

	switch (Value->Kind)
	{
		case MIR::VK_Extern:
		case MIR::VK_Call:
		case MIR::VK_PartialDerivative:
		case MIR::VK_TextureRead:
		case MIR::VK_ApplyAddressMode:
			// GPU-side leaves with implicit precision, or kinds where precision propagation isn't supported.
			// VK_PrimitiveUniformRef always has Analysis_PreshaderOffset set, and will be handled by the condition above.
			return false;
		default:
			return true;
	}
}

// Whether this value's resolved Analysis_Half should be cast as a vote onto its operands.  Most float
// typed consumers vote; non-float ones (FRootOutput is void) carry no precision signal, and kinds
// that own their own precision channel (FTextureRead, FExtern, FCall, FPartialDerivative) don't drag their
// non-precision operands like TexCoord / function args alongside their resolved result precision.
static bool BackwardPass_VotesOnOperands(const MIR::FValue* Value)
{
	if (!Value->Type.IsFloat())
	{
		return false;
	}
	switch (Value->Kind)
	{
		case MIR::VK_TextureRead:
		case MIR::VK_Extern:
		case MIR::VK_Call:
		case MIR::VK_PartialDerivative:
			return false;
		default:
			return true;
	}
}

// Stamps a Full vote onto the texture coordinate operands of a texture fetch, so the whole subexpression feeding
// the coordinate is promoted to full precision by default (unless user markup overrides it).
static void BackwardPass_SeedTexCoordFull(MIR::FValue* Value)
{
	auto SeedFull = [](MIR::FValue* Coord)
	{
		// Constants adopt their consumer's precision; non-float coordinates have no half form.
		if (Coord && Coord->Type.IsFloat() && !Coord->IsConstant())
		{
			Coord->PrecisionFlags |= MIR::EPrecisionFlags::BackwardVotedFull;
		}
	};

	if (const MIR::FTextureRead* TextureRead = Value->As<MIR::FTextureRead>())
	{
		SeedFull(TextureRead->TexCoord);
		SeedFull(TextureRead->TexCoordDdx);
		SeedFull(TextureRead->TexCoordDdy);
	}
	else if (const MIR::FExtern* Extern = Value->As<MIR::FExtern>())
	{
		uint32 ArgumentMask = Extern->GetInfo().TextureCoordinateArgumentMask;
		for (MIR::FValue* Argument : Extern->GetArguments())
		{
			if (ArgumentMask == 0)
			{
				break;
			}
			if (ArgumentMask & 1u)
			{
				SeedFull(Argument);
			}
			ArgumentMask >>= 1;
		}
	}
}

//////////////////////////////////////////////////////////////////////////////////////////
// FModuleAnalyzer
//////////////////////////////////////////////////////////////////////////////////////////

// It analyzes a value or instruction, performing semantic validation and side-effects execution.
//
// These analyze functions allow a value or instruction to perform non-trivial custom operations
// and validation. These operations may have side effects, such as writing frontend data,
// allocating resources, etc. The reason these are done here (rather than at
// FValue emission time) is that only values which are *actually* used (not pruned as unused or
// optimized out) are analyzed. In other words, while implementing a value's analyze function, you
// are guaranteed that the value is needed in the final material.
//
// Only values that require this kind of post-emission validation or that generate sidecar
// resources should define Analyze functions. Otherwise, they can omit them.

// There are three types of analyze functions: PreAnalyze(), Analyze(), and AnalyzeInStage().
// - PreAnalyze() is invoked once before the value's dependencies are traversed and may replace them.
// - Analyze() is invoked once, regardless of which stage (vertex, pixel, or both) the value is
//   scheduled for. It runs before any per-stage logic.
// - Some values require all or part of their analysis logic to run per stage. These should
//   implement AnalyzeInStage() with that stage-specific logic.
//
// IMPORTANT: Only give a value AnalyzeInStage() if it needs per-stage analysis. If the logic is
// stage-agnostic, it belongs in Analyze(). A value can implement both Analyze() and
// AnalyzeInStage() if it needs general logic once and other logic per stage.
//
// # GraphProperties
// Analyze functions can set and read GraphProperty flags. These are per-(value, entry-point) bitflags that are
// automatically propagated as the IR graph is analyzed. When a value receives its Analyze() call,
// all its dependencies have already been analyzed, so it can freely inspect their GraphProperties
// for the current entry point. For example, it can verify that no other value sets a specific graph
// property upstream.
struct MIR::Internal::FModuleAnalyzer
{
	FModuleAnalysisParams Params;

	// The module being analyzed.
	MIR::FModule* Module{};

	explicit FModuleAnalyzer(const FModuleAnalysisParams& InParams)
		: Params(InParams)
		, Module(InParams.Module)
	{
		const int32 NumUniformTables = Module->GetNumUniformTables();
		UniformAllocators.SetNum(NumUniformTables);
		Preshaders.SetNum(NumUniformTables);
		for (int32 TableIndex = 0; TableIndex < NumUniformTables; ++TableIndex)
		{
			MIR::FUniformAllocator& UniformAllocator = UniformAllocators[TableIndex];
			UniformAllocator.TableId = { TableIndex };
			UniformAllocator.Table.Settings = Module->GetUniformTable(UniformAllocator.TableId).Settings;
		}
	}

	// The allocator filling each uniform table of the module, by table index.
	TArray<MIR::FUniformAllocator> UniformAllocators;

	struct FExternUniformRead
	{
		const MIR::FExtern* Extern;
		bool bTexture;
		MIR::FUniformTableId Table;
		int32 Index;
	};
	TArray<FExternUniformRead> ExternUniformReads;

	// Values in the order they were analyzed.
	TArray<FValue*> AnalyzedValues;

	// Information produced for the frontend.
	FModuleAnalysisResult Result;

	// Vertex interpolator pages externs reserved, see FExternAnalysisContext::ReserveVertexInterpolatorPage().
	uint32 ReservedVertexInterpolatorPagesMask = 0;

	// Current position in the vertex interpolator allocation.
	int32 CurrentVertexInterpolatorPageIndex = INDEX_NONE;
	int32 CurrentVertexInterpolatorSlotIndex = 0;

	// Preshader intermediate representation of each uniform table of the module, by table index.
	TArray<FPreshaderEmitter> Preshaders;

	// The state the analyzer keeps for a tuple value, one bit per leaf component (see
	// MIR::FType::GetNumLeafComponents). It is relayed between the value and the values it is made of the way live components
	// are (see MIR::FValue::MapComponentsToUse).
	//
	// Tuples have no precision of their own, so this holds that of their elements for the precision passes.
	struct FLeafComponentState
	{
		// The elements of a tuple coming from an Unbounded value. Set by the forward pass.
		MIR::FComponentMask Unbounded = 0;

		// The elements of a tuple the backward pass voted Full on, and those it voted Half on.
		MIR::FComponentMask VotedFull = 0;
		MIR::FComponentMask VotedHalf = 0;
	};

	// The state of the leaf components of the aggregate and tuple values that have any, which refer to it by index (see
	// MIR::FValueAnalysisData::Analysis_LeafComponentStateIndex).
	TArray<FLeafComponentState> LeafComponentStates;

	// Entry point currently driving Analyze / AnalyzeInStage. INDEX_NONE outside an analyzer call.
	// Hooks read this to address per-entry-point linkage (graph properties, num users, blocks, ...).
	int32 CurrentEntryPointIndex{ INDEX_NONE };

	// One bit per entry point whose analysis has started and not ended. More than one when the analysis of a call
	// analyzes the body of the function it calls, see AnalyzeCalledFunctionGraph().
	uint64 EntryPointsInAnalysisMask = 0;

	// The owner of the block-scoped value given each bit of FInstructionLinkage::ScopeMask in the entry point being
	// analyzed, by bit index. A block-scoped value takes the next bit once its owner's priority uses are analyzed, before
	// the values in the owner's blocks (see FInstruction::GetNumPriorityUses).
	TArray<const MIR::FInstruction*, TInlineAllocator<MIR::MaxNumBlockScopedValues>> ScopeBitOwners;

	// The bits of the block-scoped values whose owner is analyzed, in the entry point being analyzed. In a valid graph
	// nothing analyzed after an owner depends on the values it scopes, until the owner is visited again for new components.
	uint32 ClosedScopeBits{ 0 };

	bool bFailed = false;

	// Reports each error once per value.
	TSet<TTuple<const FValue*, FString>> ReportedErrors;

	// Fails the analysis and hands the error to the frontend. Value may be null.
	void ReportError(const FValue* Value, FString Message, uint32 ReportIndex = MAX_uint32)
	{
		bFailed = true;

		// A value analyzed again for new components may find the same error again.
		bool bAlreadyReported = false;
		ReportedErrors.Add({ Value, Message }, &bAlreadyReported);
		if (bAlreadyReported)
		{
			return;
		}
		Params.Frontend->ReportError(Message, Value, ReportIndex);
	}

	void AnalysisError_Analyze(MIR::FAnalysisError* AnalysisError)
	{
		ReportError(AnalysisError, FString(AnalysisError->Message.ToView()), AnalysisError->ReportIndex);
	}

	// Adds an output to the given entry point, which must not be analyzed yet.
	void AddEntryPointOutput(int32 EntryPointIndex, MIR::FInstruction* Output)
	{
		checkf(!Module->IsEntryPointAnalyzed(EntryPointIndex), TEXT("Cannot add an output to an entry point already analyzed."));
		Module->GetEntryPoint(EntryPointIndex).Outputs.AddUnique(Output);
	}

	void MarkLive(MIR::FRootOutput* Output)
	{
		AddEntryPointOutput(Output->EntryPointIndex, Output);
	}

	void GetVertexInterpolator_Analyze(MIR::FGetVertexInterpolator* GetVertexInterpolator)
	{
		Result.bUsesVertexInterpolator = true;

		// The interpolator is read by a live value, so enable its paired set instruction in its vertex stage entry point,
		// where it gets analyzed too.
		AddEntryPointOutput(GetVertexInterpolator->SetInstr->EntryPointIndex, GetVertexInterpolator->SetInstr);
	}

	void SetVertexInterpolator_Analyze(MIR::FSetVertexInterpolator* SetVertexInterpolator)
	{
		const int32 NumComponents = SetVertexInterpolator->Arg->Type.GetPrimitive().NumComponents();
		check(NumComponents <= MIR::FSetVertexInterpolator::MaxNumComponents);
		Result.NumUsedVertexInterpolatorScalars += NumComponents;

		// Allocate one component at a time because a value can cross page boundaries.
		for (int32 ComponentIndex = 0; ComponentIndex < NumComponents; ++ComponentIndex)
		{
			if (CurrentVertexInterpolatorPageIndex != INDEX_NONE && CurrentVertexInterpolatorSlotIndex < Params.NumVertexInterpolatorSlotsPerPage)
			{
				SetVertexInterpolator->Analysis_ComponentAllocations[ComponentIndex] = { IntCastChecked<uint8>(CurrentVertexInterpolatorPageIndex), IntCastChecked<uint8>(CurrentVertexInterpolatorSlotIndex++) };
				continue;
			}

			++CurrentVertexInterpolatorPageIndex;

			// Skip the pages externs reserved.
			while (CurrentVertexInterpolatorPageIndex < Params.MaxNumVertexInterpolatorPages
				&& (ReservedVertexInterpolatorPagesMask & (1u << CurrentVertexInterpolatorPageIndex)) != 0)
			{
				++CurrentVertexInterpolatorPageIndex;
			}

			if (CurrentVertexInterpolatorPageIndex >= Params.MaxNumVertexInterpolatorPages)
			{
				ReportError(SetVertexInterpolator, FString::Printf(TEXT("Maximum number of vertex interpolator pages exceeded (%d / %d pages)."), CurrentVertexInterpolatorPageIndex + 1, Params.MaxNumVertexInterpolatorPages));
				return;
			}

			CurrentVertexInterpolatorSlotIndex = 0;
			SetVertexInterpolator->Analysis_ComponentAllocations[ComponentIndex] = { IntCastChecked<uint8>(CurrentVertexInterpolatorPageIndex), IntCastChecked<uint8>(CurrentVertexInterpolatorSlotIndex++) };
		}
	}

	// Returns the allocator of the uniform table of the entry point being analyzed, the one its uniforms are allocated in.
	MIR::FUniformAllocator& GetCurrentUniformAllocator()
	{
		const MIR::FModule::FEntryPoint& EntryPoint = Module->GetEntryPoint(CurrentEntryPointIndex);
		checkf(UniformAllocators.IsValidIndex(EntryPoint.UniformTable.Index), TEXT("Entry point '%.*s' reads uniforms but its uniform table %d is not one of the module."),
			EntryPoint.Name.Len(), EntryPoint.Name.GetData(), EntryPoint.UniformTable.Index);
		return UniformAllocators[EntryPoint.UniformTable.Index];
	}

	// Reports a uniform, or an extern reading uniforms, read by the entry point being analyzed while its uniforms are in
	// the table of another entry point. The error names the uniform of a uniform ref.
	void ReportUniformTableLeak(const MIR::FValue* Value)
	{
		const FString Name = Value->IsUniformRef() ? Params.Frontend->GetUniformName(Value) : FString();
		const FString Uniform = Name.IsEmpty() ? FString(TEXT("A uniform")) : FString::Printf(TEXT("Uniform '%s'"), *Name);
		ReportError(Value, FString::Printf(TEXT("%s is read by the code of two uniform tables. The code of an entry point only reads the uniforms of its own table, pass other values as function arguments."), *Uniform));
	}

	// Checks a use of a value live in the entry point being analyzed. Uniform refs and externs reading uniforms are the
	// only values naming a table of their own, everything else uniform is computed from them in the same entry point.
	// The first entry point analyzing them gave them its table, a use from an entry point of another table is a leak.
	void CheckUniformTable(const MIR::FValue* Use)
	{
		const MIR::FUniformTableId Table = Use->Analysis_UniformTable();
		if (!Table.IsValid() || Table == Module->GetEntryPoint(CurrentEntryPointIndex).UniformTable)
		{
			return;
		}
		if (Use->IsUniformRef() || Use->IsA(MIR::VK_Extern))
		{
			ReportUniformTableLeak(Use);
		}
	}

	// Records a uniform an extern reads. The extern takes the table of the entry point analyzing it, the one of the
	// uniforms it reads.
	void ReadExternUniform(MIR::FExtern* Extern, bool bTexture, MIR::FUniformTableId Table, int32 Index)
	{
		const MIR::FUniformTableId CurrentTable = Module->GetEntryPoint(CurrentEntryPointIndex).UniformTable;
		if (Table != CurrentTable)
		{
			ReportUniformTableLeak(Extern);
		}
		Extern->Analysis_UniformTableIndex = IntCastChecked<uint16>(CurrentTable.Index + 1);
		ExternUniformReads.Add({ Extern, bTexture, Table, Index });
	}

	void PrimitiveUniformRef_Analyze(MIR::FPrimitiveUniformRef* PrimitiveUniform)
	{
		MIR::FUniformAllocator& UniformAllocator = GetCurrentUniformAllocator();

		// Allocate the space for the uniform on the preshader buffer.  Bool uniforms load as packed bits.
		FPreshaderEmitter& Preshader = Preshaders[UniformAllocator.TableId.Index];
		const int32 PreshaderIndex = Preshader.AddValueInfo(PrimitiveUniform);
		Preshader.ValueInfos[PreshaderIndex].bPackedBool = PrimitiveUniform->Type.IsBoolean();

		PrimitiveUniform->Analysis_Uniform = UniformAllocator.AddPrimitiveUniform(PrimitiveUniform->Type, PrimitiveUniform);
	}

	void TextureUniformRef_Analyze(MIR::FTextureUniformRef* TextureUniform)
	{
		TextureUniform->Analysis_Uniform = GetCurrentUniformAllocator().AddTextureUniform(TextureUniform->Type, TextureUniform);
	}

	void TextureCollectionUniformRef_Analyze(MIR::FTextureCollectionUniformRef* TextureCollectionUniform)
	{
		TextureCollectionUniform->Analysis_Uniform = GetCurrentUniformAllocator().AddTextureUniform(TextureCollectionUniform->Type, TextureCollectionUniform);
	}

	// Gives a uniform value the uniform table of the uniforms it is computed from.
	// They are all of one table: the entry point analyzing the value reads only the uniforms of its own table, CheckUniformTable reports the others.
	void ResolveUniformTable(MIR::FValue* Value)
	{
		if (!Value->HasFlags(MIR::EValueFlags::Uniform) || Value->IsConstant())
		{
			return;
		}

		if (Value->IsUniformRef())
		{
			Value->Analysis_UniformTableIndex = IntCastChecked<uint16>(GetUniformRefTable(Value).Index + 1);
			return;
		}

		// Stays zero when the value is computed from no uniform, or from a value that has no table.
		uint16 TableIndex = 0;
		for (const MIR::FValue* Use : Value->GetUses())
		{
			if (!Use || Use->IsConstant() || !Use->IsAnalyzedInAnyStage())
			{
				continue;
			}

			if (!Use->HasFlags(MIR::EValueFlags::Uniform))
			{
				TableIndex = 0;
				break;
			}

			// Uniforms of different tables only meet in a value through a leak CheckUniformTable reported, the shader
			// computes the value then, as no preshader reads both tables.
			if (TableIndex != 0 && TableIndex != Use->Analysis_UniformTableIndex)
			{
				TableIndex = 0;
				break;
			}
			TableIndex = Use->Analysis_UniformTableIndex;
		}

		// No preshader evaluates a value that has no table: it stops being uniform, and the shader computes it.
		Value->Analysis_UniformTableIndex = TableIndex;
		if (TableIndex == 0)
		{
			Value->ClearFlags(MIR::EValueFlags::Uniform | MIR::EValueFlags::NonLegacyUniform);
		}
	}

	void Extern_Analyze(MIR::FExtern* Extern)
	{
		MIR::FExternAnalysisContext Context = {
			.Module = Module,
			.BuildUserData = Params.BuildUserData,
			.Extern_Internal = Extern,
			.Analyzer_Internal = this,
		};
		Extern->SetGraphProperties(Extern->GetInfo().GraphProperties);
		Extern->Analyze(Context);
	}

	void Extern_PreAnalyze(MIR::FExtern* Extern)
	{
		MIR::FExternPreAnalysisContext Context;
		Context.Module = Module;
		Context.BuildUserData = Params.BuildUserData;
		Context.Extern_Internal = Extern;
		Context.Analyzer_Internal = this;
		Extern->PreAnalyze(Context);
	}

	void Call_Analyze(MIR::FCall* Call)
	{
		// Graph functions register themselves and take their id when declared, see FEmitter::BeginFunctionGraph.
		if (Call->Function->Kind == MIR::FFunctionKind::HLSL && Call->Function->UniqueId == 0)
		{
			const MIR::FFunctionHLSL* FunctionHLSL = static_cast<const MIR::FFunctionHLSL*>(Call->Function);
			Module->AddFunctionHLSL(FunctionHLSL);
			Call->Function->UniqueId = Module->AllocateFunctionUniqueId();
		}
	}

	void Extern_AnalyzeInStage(MIR::FExtern* Extern, MIR::EStage Stage)
	{
		MIR::FExternAnalysisContext Context = {
			.Module = Module,
			.BuildUserData = Params.BuildUserData,
			.Extern_Internal = Extern,
			.Analyzer_Internal = this,
		};
		Extern->AnalyzeInStage(Context, Stage);
	}

	void PartialDerivative_AnalyzeInStage(MIR::FPartialDerivative* PartialDerivative, MIR::EStage Stage)
	{
		if (Stage == MIR::Stage_Vertex)
		{
			ReportError(PartialDerivative, FString::Printf(TEXT("Screen-space partial derivative DD%c cannot be computed in the vertex stage."), 'X' + (int32)PartialDerivative->Axis));
		}
	}

	void Call_AnalyzeInStage(MIR::FCall* Call, MIR::EStage Stage)
	{
		Call->Function->Analysis_CallStageMask |= MIR::StageToMask(Stage);
	}

	// Analyzes the body of the graph function InCall calls when it is not analyzed yet, before the call itself, and adds
	// the graph properties of the body to OutProperties, so the call carries what the body does.
	void AnalyzeCalledFunctionGraph(MIR::FCall* InCall, MIR::EStage InStage, MIR::EGraphProperties& OutProperties)
	{
		MIR::FFunctionGraph* FunctionGraph = static_cast<MIR::FFunctionGraph*>(InCall->Function);
		const int32 BodyIndex = FunctionGraph->EntryPointIndex;
		MIR::FModule::FEntryPoint const& Body = Module->GetEntryPoint(BodyIndex);

		// EndFunctionGraph gives the body entry point its return output. Without it there is no body to lower.
		if (Body.Outputs.IsEmpty())
		{
			ReportError(InCall, FString::Printf(TEXT("Graph function '%.*s' is called but its body was never ended with EndFunctionGraph."), FunctionGraph->Name.Len(), FunctionGraph->Name.GetData()));
			return;
		}

		// A body is analyzed and printed for the stage it is built for only, so only that stage can call it.
		if (InStage != Body.Stage)
		{
			ReportError(InCall, FString::Printf(TEXT("Graph function '%.*s' is built for the %s stage and cannot be called from the %s stage."),
				FunctionGraph->Name.Len(), FunctionGraph->Name.GetData(), MIR::LexToString(Body.Stage), MIR::LexToString(InStage)));
			return;
		}

		// A body still being analyzed holds this call, directly or through the bodies of other graph functions.
		if ((EntryPointsInAnalysisMask & (1ull << BodyIndex)) != 0)
		{
			ReportError(InCall, FString::Printf(TEXT("Graph function '%.*s' calls itself, directly or through other graph functions. HLSL does not allow recursion."),
				FunctionGraph->Name.Len(), FunctionGraph->Name.GetData()));
			return;
		}

		FunctionGraph->Analysis_bCalled = true;

		if (!Module->IsEntryPointAnalyzed(BodyIndex))
		{
			// The body is analyzed as an entry point of its own, so keep the state of the entry point the call is in.
			const int32 CallerEntryPointIndex = CurrentEntryPointIndex;
			decltype(ScopeBitOwners) CallerScopeBitOwners = ScopeBitOwners;
			const uint32 CallerClosedScopeBits = ClosedScopeBits;

			AnalyzeEntryPoint(BodyIndex);

			CurrentEntryPointIndex = CallerEntryPointIndex;
			ScopeBitOwners = MoveTemp(CallerScopeBitOwners);
			ClosedScopeBits = CallerClosedScopeBits;
		}

		// The body is not analyzed when an earlier error stopped the analysis.
		if (Module->IsEntryPointAnalyzed(BodyIndex))
		{
			OutProperties |= Body.Outputs[0]->GetAccumulatedGraphProperties(BodyIndex);
		}
	}

	// Performs pre-analysis on the given value before its arguments are traversed.
	void PreAnalyze(MIR::FValue* Value)
	{
		check(!Value->HasFlags(MIR::EValueFlags::Analysis_PreAnalyzed));
		Value->SetFlags(MIR::EValueFlags::Analysis_PreAnalyzed);

		// The emitter rejects the aggregates and tuples it makes with more leaf components than a component mask addresses.
		// This catches the values of such types made any other way (e.g. the iteration value of a loop).
		if (const int32 NumLeafComponents = Value->Type.GetNumLeafComponents(); NumLeafComponents > MIR::MaxLeafComponentsPerValue)
		{
			ReportError(Value, FString::Printf(TEXT("A value of type '%s' has %d components, counting those of the aggregates and tuples it holds, which exceeds maximum allowed (%d)."), *Value->Type.GetSpelling(), NumLeafComponents, MIR::MaxLeafComponentsPerValue));
		}

		#define EXPAND_CASE(ValueType) \
			case MIR::VK_##ValueType: \
			{ \
				ValueType##_PreAnalyze(static_cast<MIR::F##ValueType*>(Value)); \
				break; \
			}

		switch (Value->Kind)
		{
			EXPAND_CASE(Extern);
			default: break;
		}

		#undef EXPAND_CASE
	}

	// Returns the state of the leaf components of an aggregate or tuple value, or null if it has none yet.
	const FLeafComponentState* FindLeafComponentState(const MIR::FValue* Value) const
	{
		const int32 Index = int32(Value->Analysis_LeafComponentStateIndex) - 1;
		return LeafComponentStates.IsValidIndex(Index) ? &LeafComponentStates[Index] : nullptr;
	}

	// Returns the state of the leaf components of an aggregate or tuple value, adding it if it has none yet, which
	// invalidates the ones returned before.
	FLeafComponentState& FindOrAddLeafComponentState(MIR::FValue* Value)
	{
		if (!FindLeafComponentState(Value))
		{
			// The module is invalid past the error, so the state of another value will do.
			if (LeafComponentStates.Num() == MAX_uint16)
			{
				ReportError(Value, TEXT("Too many aggregate and tuple values."));
				return LeafComponentStates.Last();
			}
			LeafComponentStates.AddDefaulted();
			Value->Analysis_LeafComponentStateIndex = uint16(LeafComponentStates.Num());
		}
		return LeafComponentStates[Value->Analysis_LeafComponentStateIndex - 1];
	}

	// Resolves which elements of a tuple value come from an Unbounded value, from the values the tuple is made of, which are
	// analyzed first. Called again as more components of the tuple become live, and more of those values analyzed with them.
	void ResolveTupleUnboundedElements(MIR::FValue* Value)
	{
		// An element carried by a loop may come from an unbounded one in an earlier iteration, as the back edge from the loop
		// to its iteration value isn't followed. Like the iteration value of a primitive loop, it is never narrowed. Neither
		// are the elements of a kind that isn't known to be made of its uses.
		const bool bIsMadeOfItsUses = Value->HasPerComponentUses() || Value->IsA(MIR::VK_AnalysisError);
		ensureMsgf(bIsMadeOfItsUses || Value->IsA(MIR::VK_LoopIterationValue), TEXT("Unhandled kind of tuple value '%s' in precision analysis."), MIR::LexToString(Value->Kind));

		MIR::FComponentMask Unbounded = bIsMadeOfItsUses ? 0 : MIR::AllComponentsMask;
		if (bIsMadeOfItsUses)
		{
			TConstArrayView<MIR::FValue*> Uses = Value->GetUses();
			for (int32 UseIndex = 0; UseIndex < Uses.Num(); ++UseIndex)
			{
				const MIR::FValue* Use = Uses[UseIndex];
				if (!Use)
				{
					continue;
				}

				// A tuple brings the state of its elements, any other value its own.
				const FLeafComponentState* UseState = FindLeafComponentState(Use);
				const MIR::FComponentMask UseUnbounded = Use->Type.AsTuple()
					? (UseState ? UseState->Unbounded : 0)
					: (EnumHasAnyFlags(Use->PrecisionFlags, MIR::EPrecisionFlags::Unbounded) ? MIR::AllComponentsMask : 0);
				Unbounded |= Value->MapComponentsFromUse(UseIndex, UseUnbounded);
			}
		}

		Unbounded &= MIR::MakeComponentRangeMask(0, Value->Type.GetNumLeafComponents());
		if (Unbounded != 0)
		{
			FindOrAddLeafComponentState(Value).Unbounded |= Unbounded;
		}
	}

	// Whether Value reads an element of a tuple that comes from an Unbounded value. The tuple is analyzed before the read.
	bool ReadsUnboundedTupleElement(const MIR::FValue* Value) const
	{
		if (!IsTupleElementRead(Value))
		{
			return false;
		}
		const MIR::FValue* Tuple = static_cast<const MIR::FSubscript*>(Value)->Arg;
		const FLeafComponentState* State = FindLeafComponentState(Tuple);
		return State && Value->MapComponentsFromUse(0, State->Unbounded) != 0;
	}

	void Analyze(MIR::FValue* Value)
	{
		#define EXPAND_CASE(ValueType) \
			case MIR::VK_##ValueType: \
			{ \
				ValueType##_Analyze(static_cast<MIR::F##ValueType*>(Value)); \
				break; \
			}

		AnalyzedValues.Add(Value);

		// IMPORTANT: Before adding a case here, read the FModuleAnalyzer documentation.
		switch (Value->Kind)
		{
			EXPAND_CASE(AnalysisError);
			EXPAND_CASE(GetVertexInterpolator);
			EXPAND_CASE(SetVertexInterpolator);
			EXPAND_CASE(PrimitiveUniformRef);
			EXPAND_CASE(TextureUniformRef);
			EXPAND_CASE(TextureCollectionUniformRef);
			EXPAND_CASE(Extern);
			EXPAND_CASE(Call);
			default: break;
		}

		#undef EXPAND_CASE

		// Precision resolution must run before AnalyzeForPreshader so that the preshader fixup pass downstream
		// (FPreshaderEmitter::PreshaderFixup) can see Analysis_Half on PreshaderOut values to split the buffer
		// into full and half regions.
		if (Value->Type.AsTuple())
		{
			ResolveTupleUnboundedElements(Value);
		}
		const MIR::FPrimitiveUniformRef* PrimitiveUniform = Value->As<MIR::FPrimitiveUniformRef>();
		const bool bDefaultUniformsHalf = PrimitiveUniform && UniformAllocators[PrimitiveUniform->Analysis_Uniform.Table.Index].Table.Settings.bDefaultUniformsHalf;
		ResolveAnalysisPrecision(Value, bDefaultUniformsHalf, ReadsUnboundedTupleElement(Value));

		ResolveUniformTable(Value);

		// A uniform table without half precision regions holds every value at full precision, explicit half markup
		// included, so a uniform value of the table is read at full precision. Resolved here, before the values that
		// read it resolve their own precision from it.
		if (Value->HasFlags(MIR::EValueFlags::Uniform) && Value->Analysis_UniformTableIndex != 0
			&& !UniformAllocators[Value->Analysis_UniformTableIndex - 1].Table.Settings.bAllowHalfUniforms)
		{
			Value->ClearFlags(MIR::EValueFlags::Analysis_Half);
		}

		AnalyzeForPreshader(Preshaders, Value);
	}

		// Performs stage-specific analysis on the given value, if the value kind requires some.
	void AnalyzeInStage(MIR::FValue* Value, MIR::EStage Stage)
	{
		#define EXPAND_CASE(ValueType) \
		case MIR::VK_##ValueType: \
		{ \
			ValueType##_AnalyzeInStage(static_cast<MIR::F##ValueType*>(Value), Stage); \
			break; \
		}

		// IMPORTANT: Before adding a case here, read the FModuleAnalyzer documentation.
		switch (Value->Kind)
		{
			EXPAND_CASE(Extern);
			EXPAND_CASE(PartialDerivative);
			EXPAND_CASE(Call);
			default: break;
		}

		#undef EXPAND_CASE
	}

		// Re-runs the preshader "fringe" marking (the operand walk in AnalyzeForPreshader that materializes uniform
		// operands of non-uniform values as PreshaderOut).  The graph crawl calls this on each iteration that adds
		// new live components to an aggregate or other value types with HasPerComponentUses.  Idempotent (harmless to
		// call multiple times on the same Value).
	void MarkLivePreshaderFringe(MIR::FValue* Value)
	{
		MarkPreshaderOutFringe(Preshaders, Value);
	}

	// Returns the owner of the block-scoped value with the given bit.
	const MIR::FInstruction* GetScopeOwner(uint32 ScopeBit) const
	{
		return ScopeBitOwners[FMath::CountTrailingZeros(ScopeBit)];
	}

	// Called when Owner visits the value it scopes to one of its blocks, before the values in that block. Gives the scoped
	// value its bit on the first visit, and opens it again if Owner is visited again for new components. Returns false if
	// there are too many block scopes.
	bool OpenScope(const MIR::FInstruction* Owner, MIR::FInstructionLinkage& ScopedLinkage)
	{
		if (ScopedLinkage.ScopeMask == 0)
		{
			if (ScopeBitOwners.Num() == MIR::MaxNumBlockScopedValues)
			{
				ReportError(Owner, FString::Printf(TEXT("Too many block scopes, e.g. more than %d loops in a material output."), MIR::MaxNumBlockScopedValues));
				return false;
			}
			ScopedLinkage.ScopeMask = 1u << ScopeBitOwners.Add(Owner);
		}
		if (GetScopeOwner(ScopedLinkage.ScopeMask) == Owner)
		{
			ClosedScopeBits &= ~ScopedLinkage.ScopeMask;
		}
		return true;
	}

	// Called when the new components of Instr are committed. Propagates the block-scoped values they depend on from its uses,
	// checks those values are used inside their blocks, and closes the blocks of the values Instr scopes.
	void CommitScopes(MIR::FInstruction* Instr, TConstArrayView<MIR::FValue*> Uses, MIR::FComponentMask NewComponents, int32 EntryPointIndex)
	{
		uint32 ScopeMask = 0;
		uint32 OwnedScopeMask = 0;

		// The block-scoped values available to this value: those whose owner is being analyzed.
		const uint32 OpenScopeBits = uint32((uint64(1) << ScopeBitOwners.Num()) - 1) & ~ClosedScopeBits;
		for (int32 UseIndex = 0; UseIndex < Uses.Num(); ++UseIndex)
		{
			// A block-scoped use is depended on through its scope even when none of its components are read (e.g. by a loop
			// iteration index).
			MIR::FInstruction* UseInstr = MIR::AsInstruction(Uses[UseIndex]);
			if (!UseInstr || (!UseInstr->IsBlockScoped() && Instr->MapComponentsToUse(UseIndex, NewComponents) == 0))
			{
				continue;
			}

			// Depending on a use means depending on the block-scoped values it depends on. The use can't come to depend on the
			// block-scoped values unavailable here.
			uint32 UseScopeMask = 0;
			if (!UseInstr->Linkage.IsEmpty())
			{
				MIR::FInstructionLinkage& UseLinkage = UseInstr->Linkage[EntryPointIndex];
				UseScopeMask = UseLinkage.ScopeMask;
				UseLinkage.UnavailableScopeMask |= ~OpenScopeBits;
			}
			if (UseInstr->IsBlockScoped() && UseScopeMask == 0)
			{
				ReportError(Instr, TEXT("A value is used outside of the block defining it, e.g. a loop iteration value or index is used outside of the loop, or by the initial value or count of its own loop, or the loop is never closed."));
			}
			ScopeMask |= UseScopeMask;

			// Through a scoping use, those are the values this instruction scopes to its own blocks (e.g. a loop's iteration value).
			if (!Instr->IsScopingUse(UseIndex))
			{
				continue;
			}
			if (UseScopeMask && GetScopeOwner(UseScopeMask) != Instr)
			{
				ReportError(Instr, TEXT("A value is scoped to more than one block, e.g. a loop is closed more than once."));
				continue;
			}
			OwnedScopeMask |= UseScopeMask;
		}

		// The values an instruction scopes to its blocks are only available inside those blocks, so the instruction itself
		// doesn't depend on them.
		ScopeMask &= ~OwnedScopeMask;

		// A value depending on a block-scoped value whose owner is analyzed, or newly depending on one that was unavailable to
		// some of its users, is used outside of the owner's block. Its users don't report it again.
		MIR::FInstructionLinkage& Linkage = Instr->Linkage[EntryPointIndex];
		if (ScopeMask & (ClosedScopeBits | (Linkage.UnavailableScopeMask & ~Linkage.ScopeMask)))
		{
			ReportError(Instr, TEXT("A value is used outside of the block defining it, e.g. a value depending on a loop iteration is used outside of the loop, rather than through the loop result."));
		}
		Linkage.ScopeMask |= ScopeMask & ~ClosedScopeBits;
		ClosedScopeBits |= OwnedScopeMask;
	}

	// Returns the innermost aggregate attribute holding a leaf component of the given type, or null if no aggregate holds it.
	static const MIR::FAggregateAttribute* FindAttributeAtLeafComponent(MIR::FType Type, int32 LeafComponent)
	{
		const MIR::FAggregateAttribute* Attribute = nullptr;

		// An empty aggregate has a leaf component but no attribute to hold it.
		while (Type.IsCompound() && Type.GetNumComponents() > 0)
		{
			// The component holding the leaf component: the last one starting at or before it.
			int32 ComponentIndex = Type.GetNumComponents() - 1;
			while (ComponentIndex > 0 && Type.GetFirstLeafComponentIn(ComponentIndex) > LeafComponent)
			{
				--ComponentIndex;
			}
			if (const MIR::FAggregate* Aggregate = Type.AsAggregate())
			{
				Attribute = &Aggregate->Attributes[ComponentIndex];
			}
			LeafComponent -= Type.GetFirstLeafComponentIn(ComponentIndex);
			Type = Type.GetComponentType(ComponentIndex);
		}
		return Attribute;
	}

	// Returns whether the analyzer resolves which leaf components of the value have no value (see
	// MIR::FInstructionLinkage::UnsetComponentMask): it does for the values an aggregate or a tuple flows through, and for
	// the components read out of one. The iteration value of a loop is one of them, but stays unresolved.
	static bool TracksUnsetLeafComponents(const MIR::FValue* Value)
	{
		// The analyzer reports the values with more leaf components than a mask addresses.
		if (Value->Type.GetNumLeafComponents() > MIR::MaxLeafComponentsPerValue)
		{
			return false;
		}
		if (Value->HasPerComponentUses())
		{
			return true;
		}
		if (Value->IsA(MIR::VK_LoopIterationValue))
		{
			return Value->Type.IsCompound();
		}
		const MIR::FSubscript* Subscript = Value->As<MIR::FSubscript>();
		return Subscript && Subscript->Arg && Subscript->Arg->Type.IsCompound() && Subscript->Arg->Type.GetNumLeafComponents() <= MIR::MaxLeafComponentsPerValue;
	}

	// Resolves which leaf components of an instruction have a value and which have none, in an entry point, from those of
	// its uses as they stand: those not analyzed there leave theirs unresolved. Called each time the instruction is
	// analyzed for new components. Reports the Optional attributes that only one arm of a branch, or only some arms of a
	// switch, set, as the other arms leave them uninitialized.
	void ResolveUnsetLeafComponents(MIR::FInstruction* Instr, TConstArrayView<MIR::FValue*> Uses, int32 EntryPointIndex)
	{
		if (!TracksUnsetLeafComponents(Instr))
		{
			return;
		}

		auto GetResolved = [EntryPointIndex](const MIR::FValue* Use)
		{
			// Any other value has all of its leaf components, by definition.
			if (!TracksUnsetLeafComponents(Use))
			{
				return MIR::AllComponentsMask;
			}
			const MIR::FInstruction* UseInstr = MIR::AsInstruction(Use);
			return UseInstr->Linkage.IsEmpty() ? MIR::FComponentMask(0) : UseInstr->Linkage[EntryPointIndex].ResolvedComponentMask;
		};
		auto GetUnset = [EntryPointIndex](const MIR::FValue* Use)
		{
			const MIR::FInstruction* UseInstr = MIR::AsInstruction(Use);
			return UseInstr && !UseInstr->Linkage.IsEmpty() ? UseInstr->Linkage[EntryPointIndex].UnsetComponentMask : MIR::FComponentMask(0);
		};

		const MIR::FType Type = Instr->Type;
		const MIR::FComponentMask AllLeafComponents = Type.IsCompound() ? MIR::MakeComponentRangeMask(0, Type.GetNumLeafComponents()) : 1;
		MIR::FComponentMask Resolved = 0;
		MIR::FComponentMask Unset = 0;
		for (int32 UseIndex = 0; UseIndex < Uses.Num(); ++UseIndex)
		{
			const MIR::FValue* Use = Uses[UseIndex];
			if (Use)
			{
				Resolved |= Instr->MapComponentsFromUse(UseIndex, GetResolved(Use));
				Unset |= Instr->MapComponentsFromUse(UseIndex, GetUnset(Use));
			}
			else if (Instr->IsA(MIR::VK_Composite))
			{
				// A null component is unset.
				const MIR::FComponentMask ComponentMask = MIR::MakeComponentRangeMask(Type.GetFirstLeafComponentIn(UseIndex), Type.GetNumLeafComponentsIn(UseIndex));
				Resolved |= ComponentMask;
				Unset |= ComponentMask;
			}
		}

		MIR::FInstructionLinkage& Linkage = Instr->Linkage[EntryPointIndex];
		Linkage.ResolvedComponentMask |= Resolved & AllLeafComponents;
		Linkage.UnsetComponentMask |= Unset & AllLeafComponents;

		if (MIR::FSwitch const* Switch = Instr->As<MIR::FSwitch>())
		{
			const TConstArrayView<MIR::FValue*> SwitchUses = Switch->GetUses();
			MIR::FComponentMask ResolvedInAll = AllLeafComponents;
			MIR::FComponentMask UnsetInAll = AllLeafComponents;
			MIR::FComponentMask UnsetInAny = 0;
			for (int32 UseIndex = MIR::FSwitch::DefaultUseIndex; UseIndex < SwitchUses.Num(); ++UseIndex)
			{
				MIR::FValue const* Arm = SwitchUses[UseIndex];
				if (!Arm || Arm->Type != Type)
				{
					return;
				}
				ResolvedInAll &= GetResolved(Arm);
				UnsetInAll &= GetUnset(Arm);
				UnsetInAny |= GetUnset(Arm);
			}

			const MIR::FComponentMask SetInSomeOnly = UnsetInAny & ~UnsetInAll & ResolvedInAll;
			if (SetInSomeOnly != 0)
			{
				MIR::FAggregateAttribute const* Attribute = FindAttributeAtLeafComponent(Type, (int32)FMath::CountTrailingZeros64(SetInSomeOnly));
				ReportError(Instr, FString::Printf(TEXT("Attribute '%s' is set in only some cases of a Switch -- must be set in all or none."), Attribute ? *Attribute->Name.ToString() : TEXT("?")));
			}
			return;
		}

		const MIR::FBranch* Branch = Instr->As<MIR::FBranch>();
		if (!Branch || !Branch->TrueArg || !Branch->FalseArg || Branch->TrueArg->Type != Type || Branch->FalseArg->Type != Type)
		{
			return;
		}

		const MIR::FComponentMask ResolvedInBothArms = GetResolved(Branch->TrueArg) & GetResolved(Branch->FalseArg) & AllLeafComponents;
		const MIR::FComponentMask SetInOneArmOnly = (GetUnset(Branch->TrueArg) ^ GetUnset(Branch->FalseArg)) & ResolvedInBothArms;
		if (SetInOneArmOnly != 0)
		{
			const MIR::FAggregateAttribute* Attribute = FindAttributeAtLeafComponent(Type, (int32)FMath::CountTrailingZeros64(SetInOneArmOnly));
			ReportError(Instr, FString::Printf(TEXT("Attribute '%s' is set on only one branch of an If -- must be set on both or neither."), Attribute ? *Attribute->Name.ToString() : TEXT("?")));
		}
	}

	// Starting from the output instructions of each entry point, crawl the IR graph backwards in order
	// to let each value analyze itself. A value is analyzed only after all its dependencies (its uses)
	// have been analyzed first, so that when a value is analyzed it is guaranteed to have all the information
	// to properly analyze itself.
	// In this step is performed semantic analysis, where a value can potentially throw new errors depending
	// on the semantic context it is placed in (for instance, an instruction can be executed only in
	// specific stages will throw an error if it finds itself being executed in an incorrect stage.
	//
	// Single iteration of the analysis pass driven by Step_AnalyzeLiveGraphValues: process the (value, requested-component-mask)
	// pair currently on top of DependencyStack and either defer it (if it has uncovered deps) or finalize it.
	//
	// Defer path: any use whose requested components aren't yet live in this entry point gets pushed onto the stack
	// with the missing component mask, and we leave the original entry on the stack to be re-processed later.
	// Per-entry-point storage is allocated lazily for those uses.
	//
	// Commit path (all deps resolved): pops the entry, then for the components newly added in this iteration:
	//   - propagates dependency graph properties into the consumer's Linkage[EntryPoint].GraphProperties.
//   - runs PreAnalyze() and Analyze() once per value and AnalyzeInStage() once per (value, stage).
	//   - folds the visited components into this value's live mask in this entry point.
	//
	// Per-iteration accounting: aggregate Composite (and other HasPerComponentUses kinds) re-contributes uses on
	// every iteration that adds new components, while fixed-arity kinds contribute exactly once on their first
	// iteration.
	void AnalyzeTopDependency(TArray<TPair<MIR::FValue*, MIR::FComponentMask>>& DependencyStack, int32 EntryPointIndex)
	{
		// Returns the components of Value that the analysis pass has already covered, accounting for non-instructions
		// that don't have per-entry-point linkage. Instructions report their accumulated LiveComponentMask; non-instructions are
		// atomic and use IsAnalyzed(Stage) as the marker (per-stage so a value reached from multiple entry points is
		// popped in each one).
		auto GetVisitedComponents = +[](const MIR::FValue* Value, int32 EntryPointIndex, MIR::EStage Stage) -> MIR::FComponentMask
		{
			return MIR::AsInstruction(Value)
				? Value->GetLiveComponents(EntryPointIndex)
				: Value->IsAnalyzed(Stage) ? MIR::AllComponentsMask : 0;
		};

		MIR::FModule::FEntryPoint& EntryPoint = Module->GetEntryPoint(EntryPointIndex);
		const MIR::EStage Stage = EntryPoint.Stage;
		const MIR::EValueFlags StageFlag = MIR::EValueFlags(1 << (int32)Stage);

		// Refer to the stack top value/component mask.
		const int32 TopStackIndex = DependencyStack.Num() - 1;
		MIR::FValue* TopValue = DependencyStack.Last().Key;
		MIR::FComponentMask TopMask = DependencyStack.Last().Value;

		if (TopValue->IsInvalid())
		{
			ReportError(nullptr, TEXT("Internal translator error: FInvalid reached IR-graph analysis. The material could not be translated."));
			DependencyStack.Reset();
			return;
		}

		// Retrieve the mask of components currently visited for current value in this stage.
		// Note: these were made live in previous iterations on this value.
		const MIR::FComponentMask AllComponentsVisited = GetVisitedComponents(TopValue, EntryPointIndex, Stage);

		// Compute the mask of components to analyze in this iteration.
		const MIR::FComponentMask NewComponentsToVisit = TopMask & ~AllComponentsVisited;

		// If mask is empty, components have already been processed due to this value having multiple users.
		if (NewComponentsToVisit == 0)
		{
			DependencyStack.Pop();
			return;
		}

		if (!TopValue->HasFlags(MIR::EValueFlags::Analysis_PreAnalyzed))
		{
			PreAnalyze(TopValue);
		}

		MIR::FInstruction* TopInstr = MIR::AsInstruction(TopValue);
		const int32 NumPriorityUses = TopInstr ? TopInstr->GetNumPriorityUses() : 0;

		// The components live in the values this instruction scopes but not yet in this instruction.
		MIR::FComponentMask FedBackComponents = 0;

		// For each use this value has in current stage, make sure the use components we're interested in
		// have been analyzed, otherwise push the dependency on the stack and bail out.
		TConstArrayView<MIR::FValue*> Uses = TopValue->GetUsesInStage(Stage);
		for (int32 UseIndex = 0; UseIndex < Uses.Num(); ++UseIndex)
		{
			// The priority uses are fully analyzed before the others are visited.
			if (UseIndex == NumPriorityUses && DependencyStack.Last().Key != TopValue)
			{
				break;
			}

			// Some uses may be null. Ignore them.
			MIR::FValue* UseValue = Uses[UseIndex];
			if (!UseValue)
			{
				continue;
			}

			// Get the mask of the new components we need from this use, early out if no components are needed.
			const MIR::FComponentMask UseComponentsNeeded = TopValue->MapComponentsToUse(UseIndex, NewComponentsToVisit);
			if (UseComponentsNeeded == 0)
			{
				continue;
			}

			// Strings only exist while the module is built, so a live use would reach generated code. A poison value only
			// keeps its operands for the errors they carry, and a nop for their analysis: neither is generated. The string
			// itself has nothing to analyze, so the other uses still are.
			if (UseValue->Type.IsString())
			{
				if (!TopValue->Type.IsPoison() && TopValue->Kind != MIR::EValueKind::VK_Nop)
				{
					ReportError(TopValue, TEXT("A string has no value in generated code: it can only be read while the module is built."));
				}
				continue;
			}

			// A parameter only has a value in the body of its function.
			MIR::FFunctionParameterValue const* Parameter = UseValue->As<MIR::FFunctionParameterValue>();
			if (Parameter && Parameter->Function != EntryPoint.Function)
			{
				ReportError(UseValue, FString::Printf(TEXT("Parameter %d of graph function '%.*s' is read outside the body of the function."),
					Parameter->ParameterIndex, Parameter->Function->Name.Len(), Parameter->Function->Name.GetData()));
				continue;
			}

			// Make sure the use, if it's an instruction, has a chance to allocate its per-entry-point linkage data.
			MIR::FInstruction* UseInstr = MIR::AsInstruction(UseValue);
			if (UseInstr)
			{
				UseInstr->AllocatePerEntryPointStorage(Module->GetNumEntryPoints(), Module->GetAllocator());
			}

			if (UseInstr && TopInstr && TopInstr->IsScopingUse(UseIndex))
			{
				if (!OpenScope(TopInstr, UseInstr->Linkage[EntryPointIndex]))
				{
					DependencyStack.Reset();
					return;
				}

				// A scoped value is defined by this instruction, so its live components must be live in it too.
				FedBackComponents |= GetVisitedComponents(UseValue, EntryPointIndex, Stage) & ~(AllComponentsVisited | NewComponentsToVisit);
			}

			// A use analyzed in an earlier entry point may read uniforms of another table.
			CheckUniformTable(UseValue);

			// Compute the components that we need from this use but haven't been analyzed yet.
			const MIR::FComponentMask UseComponentsNeededAndMissing = UseComponentsNeeded & ~GetVisitedComponents(UseValue, EntryPointIndex, Stage);
			if (UseComponentsNeededAndMissing != 0)
			{
				// Some component needs analysis. Push the dependency.
				DependencyStack.Push({ UseValue, UseComponentsNeededAndMissing });
			}
		}

		// Visit this value again with the components fed back to it.
		if (FedBackComponents != 0)
		{
			DependencyStack[TopStackIndex].Value |= FedBackComponents;
			return;
		}

		// If some new dependency were pushed, defer this entry until they all return.
		if (DependencyStack.Last().Key != TopValue)
		{
			return;
		}

		// All dependencies are resolved; we're ready to process the requested components for this value.
		DependencyStack.Pop();

		// In some cases (e.g. Aggregate composites) the set of uses the value has depends on its component mask, which
		// in turn depends on its uses. This is so that we can accurately identify what components of the composites are
		// truly needed and dead code the rest. For example, an aggregate branch will tell its true/false values to not
		// compile the attributes that aren't really requested downstream. This is done for performance, but more importantly
		// to accurately propagate the graph properties through the graph and avoid cases where the translator rejects
		// a graph that would have otherwise been valid with more granular analysis.
		if (AllComponentsVisited == 0 || TopValue->HasPerComponentUses())
		{
			// Propagate the graph properties from the use components we haven't seen yet.
			MIR::EGraphProperties Properties = MIR::EGraphProperties::None;
			for (int32 UseIndex = 0; UseIndex < Uses.Num(); ++UseIndex)
			{
				// Some uses may be null. Ignore them.
				MIR::FValue* UseValue = Uses[UseIndex];
				if (!UseValue)
				{
					continue;
				}

				// Get the mask of the new components we need from this use, early out if no components are needed.
				const MIR::FComponentMask UseComponentsNeeded = TopValue->MapComponentsToUse(UseIndex, NewComponentsToVisit);
				if (UseComponentsNeeded == 0)
				{
					continue;
				}

				// Propagate the graph properties from the use.
				Properties |= UseValue->GetAccumulatedGraphProperties(EntryPointIndex);
			}

			// A call to a graph function also depends on the body of the function.
			MIR::FCall* Call = TopValue->As<MIR::FCall>();
			if (Call && Call->Function->Kind == MIR::FFunctionKind::Graph)
			{
				AnalyzeCalledFunctionGraph(Call, Stage, Properties);
			}
			if (TopInstr)
			{
				// An impure instruction, and the values depending on it, are evaluated where their users are (see Step_LinkInstructions).
				if (!TopInstr->IsPure())
				{
					Properties |= MIR::EGraphProperties::Impure;
				}
				TopInstr->Linkage[EntryPointIndex].GraphProperties |= Properties;
				CommitScopes(TopInstr, Uses, NewComponentsToVisit, EntryPointIndex);
			}
		}

		// If value hasn't been analyzed in any stage yet, do so.
		if (!TopValue->IsAnalyzedInAnyStage())
		{
			Analyze(TopValue);
		}
		else if (TopValue->HasPerComponentUses() || TopValue->IsA(MIR::VK_StageSwitch))
		{
			// Need to re-run preshader fringe analysis logic when a value accrues new live operands, as the Analyze call
			// only runs the first time the value is encountered, and PreshaderOut markup will have been skipped for operands
			// that appeared to have been pruned at the time of the initial Analyze call. Two kinds accrue operands that way:
			// an aggregate (or any value with HasPerComponentUses), as new components become live, and a StageSwitch, whose
			// dep set is per-stage (see GetUsesInStage) so the arms of the stages not yet walked had not been analyzed yet.
			MarkLivePreshaderFringe(TopValue);

			// The same goes for the precision state of the elements of a tuple, resolved from the values it is made of.
			if (TopValue->Type.AsTuple())
			{
				ResolveTupleUnboundedElements(TopValue);
			}
		}

		// So are the leaf components that have no value.
		if (TopInstr)
		{
			ResolveUnsetLeafComponents(TopInstr, Uses, EntryPointIndex);
		}

		// If value hasn't been analyzed in this stage yet, do so.
		if (!TopValue->HasFlags(StageFlag))
		{
			AnalyzeInStage(TopValue, Stage);
		}

		// Mark the value as being analyzed in this stage.
		TopValue->SetFlags(StageFlag);

		// New components visited. Update the live component mask on this value (if an instruction).
		if (TopInstr)
		{
			TopInstr->Linkage[EntryPointIndex].LiveComponentMask |= NewComponentsToVisit;
		}
	}

	// Semantic analysis pass over the live IR graph.
	//
	// Per entry point, walks back from the entry-point outputs through use edges at component-mask granularity:
	// mask-aware kinds (aggregate Composite, Subscript, Branch) drag in only the components their consumers
	// actually read, so dead lanes never reach the analyzer or the codegen.
	//
	// Entry points are processed in reverse execution order (vertex last) because some vertex-stage values
	// depend on what pixel/compute analysis decided (e.g. a CustomizedUV becomes dead in vertex if it's not
	// interpolated to any pixel-stage consumer).
	//
	// Per (instruction, entry point) it records:
	//   - LiveComponentMask  : the union of the leaf components any consumer demanded.
	//   - GraphProperties    : OR-merge of dependency-side graph properties (PixelStageOnly, ReadsPixelNormal, ...).
	//
	// It also runs the per-kind analyzer hooks: PreAnalyze() and Analyze() once per value (across all entry points) and
	// AnalyzeInStage() once per (value, stage). Hooks are responsible for any sidecar state needed by later
	// phases: uniform parameter registration, preshader emission, and feature-owned side effects.
	//
	// Returns whether the module is still valid (no fatal errors were raised by the analysis).
	// Analyzes the live values the outputs of the given entry point depend on.
	bool AnalyzeEntryPoint(int32 EntryPointIndex)
	{
		if (bFailed)
		{
			return false;
		}

		MIR::FModule::FEntryPoint& EntryPoint = Module->GetEntryPoint(EntryPointIndex);

		FMemMark MemMark { FMemStack::Get() };
		TArray<TPair<MIR::FValue*, MIR::FComponentMask>> DependencyStack{};

		// Some final-stage outputs must be ordered (e.g. Normal before properties that may read it back); a stable
		// sort by output priority then name preserves authored order otherwise.
		Algo::StableSort(EntryPoint.Outputs, [](const MIR::FInstruction* A, const MIR::FInstruction* B)
		{
			int32 PriorityA = A->GetOutputPriority();
			int32 PriorityB = B->GetOutputPriority();
			return PriorityA != PriorityB ? PriorityA < PriorityB : A->GetName() < B->GetName();
		});

		// Push the entry point outputs as the roots from which to start the IR graph crawling.
		for (MIR::FInstruction* Output : EntryPoint.Outputs)
		{
			Output->AllocatePerEntryPointStorage(Module->GetNumEntryPoints(), Module->GetAllocator());
			DependencyStack.Push({ Output, MIR::AllComponentsMask });
		}

		// Crawl and analyze each live value in the IR graph by draining the dependency stack. When a value is considered
		// for analysis, first all its uses must have been processed. If not, they're pushed onto the dependency stack
		// and the cycle repets.
		Module->MarkEntryPointAnalyzed(EntryPointIndex);
		EntryPointsInAnalysisMask |= 1ull << EntryPointIndex;
		ScopeBitOwners.Reset();
		ClosedScopeBits = 0;
		CurrentEntryPointIndex = EntryPointIndex;
		while (!DependencyStack.IsEmpty())
		{
			AnalyzeTopDependency(DependencyStack, EntryPointIndex);
		}
		CurrentEntryPointIndex = INDEX_NONE;
		EntryPointsInAnalysisMask &= ~(1ull << EntryPointIndex);

		// Values only available in the pixel stage cannot be output by a vertex stage entry point.
		if (EntryPoint.Stage == MIR::Stage_Vertex)
		{
			for (MIR::FInstruction* Output : EntryPoint.Outputs)
			{
				const MIR::FRootOutput* RootOutput = MIR::As<MIR::FRootOutput>(Output);
				if (RootOutput && RootOutput->Arg && RootOutput->Arg->HasAccumulatedGraphProperties(MIR::EGraphProperties::PixelStageOnly, EntryPointIndex))
				{
					ReportError(RootOutput->Arg, FString::Printf(TEXT("Input to output '%s' is not available during the vertex stage."), *RootOutput->Name));
				}
			}
		}

		return !bFailed;
	}

	// Estimates the number of texture samples each stage consumes from the analyzed texture reads and externs.
	void EstimateTextureSamples()
	{
		for (const MIR::FValue* Value : AnalyzedValues)
		{
			int32 NumSamples = 0;
			if (Value->Kind == MIR::VK_TextureRead)
			{
				NumSamples = 1;
			}
			else if (const MIR::FExtern* Extern = MIR::As<MIR::FExtern>(Value))
			{
				NumSamples = Extern->GetInfo().EstimatedTextureSamples;
			}

			if (NumSamples > 0)
			{
				if (Value->HasFlags(MIR::EValueFlags::AnalyzedForStageVertex))
				{
					Result.EstimatedTextureSamples[MIR::Stage_Vertex] += NumSamples;
				}
				if (Value->HasFlags(MIR::EValueFlags::AnalyzedForStagePixel))
				{
					Result.EstimatedTextureSamples[MIR::Stage_Pixel] += NumSamples;
				}
			}
		}
	}

	// Collects every value reachable from the entry-point outputs in forward dependency order (operands before
	// the values that use them). The result is shared by the backward precision pass (which walks it in reverse)
	// and the texture-read reconcile pass (which walks it forward). This way the traversal is only built once
	// TODO:  Could potentially build this array in the original analysis pass, to save a bit of perf.
	void CollectForwardDependencies(TArray<MIR::FValue*>& OutOrder) const
	{
		OutOrder.Reset();

		if (!Module)
		{
			return;
		}

		MIR::FValueSet Visited;
		Visited.Reserve(*Module);

		struct FStackFrame
		{
			MIR::FValue* Value;
			int32 NextChildIndex;
		};
		TArray<FStackFrame> Stack;

		auto VisitRoot = [&](MIR::FValue* Root)
		{
			if (!Root || Visited.Add(Root))
			{
				return;
			}
			Stack.Push({ Root, 0 });
			while (!Stack.IsEmpty())
			{
				FStackFrame& Top = Stack.Last();
				const TConstArrayView<MIR::FValue*> Uses = Top.Value->GetUses();
				if (Top.NextChildIndex < Uses.Num())
				{
					MIR::FValue* Child = Uses[Top.NextChildIndex++];
					if (Child && !Visited.Add(Child))
					{
						Stack.Push({ Child, 0 });
					}
				}
				else
				{
					OutOrder.Add(Top.Value);
					Stack.Pop();
				}
			}
		};

		for (const int32 EntryPointIndex : Module->GetAnalyzedEntryPoints())
		{
			const MIR::FModule::FEntryPoint& EntryPoint = Module->GetEntryPoint(EntryPointIndex);
			for (MIR::FInstruction* Output : EntryPoint.Outputs)
			{
				VisitRoot(Output);
			}
		}
	}

	// Relays the votes of the backward precision pass on the elements of a tuple value to the values the tuple is made of,
	// the way live components are: to the elements themselves, or to the tuples holding them, which relay them in turn
	// when the pass reaches them.
	void RelayTupleVotes(const MIR::FValue* Value, bool bLoopVotesFull)
	{
		// Copied, as relaying votes to other tuples can add their state.
		const FLeafComponentState* State = FindLeafComponentState(Value);
		FLeafComponentState Votes = State ? *State : FLeafComponentState{};

		// A loop and its iteration value are kept at full precision, as the back edge between them isn't followed (see
		// FEmitter::Loop). A tuple loop has no precision of its own to vote on its operands with, so it votes Full on
		// every element of its initial value and of the next one instead.
		if (Value->IsA(MIR::VK_Loop) && bLoopVotesFull)
		{
			Votes.VotedFull = MIR::AllComponentsMask;
		}

		const MIR::FComponentMask AllElements = MIR::MakeComponentRangeMask(0, Value->Type.GetNumLeafComponents());
		Votes.VotedFull &= AllElements;
		Votes.VotedHalf &= AllElements;
		if ((Votes.VotedFull | Votes.VotedHalf) == 0)
		{
			return;
		}

		auto Vote = [](MIR::FValue* Operand, bool bFull, bool bHalf)
		{
			if (Operand && Operand->Type.IsFloat() && !Operand->IsConstant())
			{
				Operand->PrecisionFlags |= bFull ? MIR::EPrecisionFlags::BackwardVotedFull : MIR::EPrecisionFlags::None;
				Operand->PrecisionFlags |= bHalf ? MIR::EPrecisionFlags::BackwardVotedHalf : MIR::EPrecisionFlags::None;
			}
		};

		TConstArrayView<MIR::FValue*> Uses = Value->GetUses();
		if (!Value->HasPerComponentUses())
		{
			// How this kind makes up its elements isn't known, so everything it is made of is kept at full precision.
			if (!ensureMsgf(Value->IsA(MIR::VK_LoopIterationValue) || Value->IsA(MIR::VK_AnalysisError), TEXT("Unhandled kind of tuple value '%s' in precision analysis."), MIR::LexToString(Value->Kind)))
			{
				for (MIR::FValue* Use : Uses)
				{
					Vote(Use, true, false);
				}
			}
			return;
		}

		for (int32 UseIndex = 0; UseIndex < Uses.Num(); ++UseIndex)
		{
			MIR::FValue* Use = Uses[UseIndex];
			if (!Use)
			{
				continue;
			}

			// The votes on the leaf components this value reads from the use.
			const MIR::FComponentMask VotedFull = Value->MapComponentsToUse(UseIndex, Votes.VotedFull);
			const MIR::FComponentMask VotedHalf = Value->MapComponentsToUse(UseIndex, Votes.VotedHalf);
			if (Use->Type.AsTuple())
			{
				if ((VotedFull | VotedHalf) != 0)
				{
					FLeafComponentState& UseVotes = FindOrAddLeafComponentState(Use);
					UseVotes.VotedFull |= VotedFull;
					UseVotes.VotedHalf |= VotedHalf;
				}
			}
			else if (Value->IsA(MIR::VK_Composite))
			{
				// An element of the tuple.
				Vote(Use, VotedFull != 0, VotedHalf != 0);
			}
		}
	}

	// Module-wide backward precision propagation pass. Walks the IR in reverse order from entry-point outputs
	// (and potentially texture coordinate sinks if r.Material.Translator.PrecisionTexCoordFull is set)
	// and lets each consumer's resolved precision pull its operands' precision in the same direction: a Half
	// consumer demotes still-unconstrained operands to Half, a Full consumer promotes them.  Acts as a no-op
	// on values with explicit user precision markup, Time-dependent values (forced Full), "leaf" kinds whose
	// precision is implicitly determined, and uniform expressions.  Currently gated by CVar
	// r.Material.Translator.PrecisionBackwardProp for tech art evaluation purposes, with three modes -- disabled,
	// full only, and full plus half propagation.  TODO:  finalize on one mode, for consistency!
	// OrderedValues is the forward dependency ordering from CollectForwardDependencies, walked in reverse here
	void PerformBackwardPrecisionPropagation(const TArray<MIR::FValue*>& OrderedValues)
	{
		const int32 Mode = CVarMaterialPrecisionBackwardProp.GetValueOnAnyThread();
		const bool bTexCoordFull = CVarMaterialPrecisionTexCoordFull.GetValueOnAnyThread() != 0;
		if (!Module || (Mode <= 0 && !bTexCoordFull))
		{
			return;
		}

		// Mode 0: consumer-driven propagation off entirely.  The walk still runs when the texture coordinate seed
		//         is enabled, in which case texture fetches are the only vote sources in the module.
		// Mode 1: Full consumers promote their operands, Half consumers leave operands alone.
		// Mode 2: Full promotes AND Half demotes (full bidirectional propagation).
		const bool bConsumerPropagation = (Mode > 0);
		const bool bAllowHalfDemotion = (Mode >= 2);

		// Walk sinks-first, leaves-last. OrderedValues is in forward dependency order, so iterate it in reverse
		// Each step has three phases:
		//    (a) If this value is adjustable, look at the vote flags stamped onto its PrecisionFlags
		//        by already-processed consumers and update Analysis_Half.  Full wins on conflict,
		//        matching the forward pass's bias.
		//    (b) If this value is a texture fetch, stamp BackwardVotedFull on its coordinate operands.
		//    (c) Stamp a BackwardVotedHalf / BackwardVotedFull bit (based on this value's current/just-
		//        updated Analysis_Half) onto each of its float operands. Operands already processed
		//        won't re-decide; only operands further down the dependency order will read the bit.
		//
		// Propagation only originates at nodes carrying user intent (explicit precision markup or material
		// outputs) or at a texture fetch's coordinate operands, and cascades from there.
		constexpr MIR::EPrecisionFlags VotedHalf = MIR::EPrecisionFlags::BackwardVotedHalf;
		constexpr MIR::EPrecisionFlags VotedFull = MIR::EPrecisionFlags::BackwardVotedFull;

		// Precision seed mask consulted by the seed gate inside the loop. A value participates as a vote source
		// only if any of these bits is set on its PrecisionFlags:
		//   - FullRequested: explicit Full markup (and the Full half of mixed Half+Full markup).
		//   - HalfRequested: explicit Half markup, only honored in Mode 2 (Half demotion enabled).
		//   - MaterialOutput: this value is the Arg of an FRootOutput, stamped at emit time.
		//   - BackwardVotedFull / BackwardVotedHalf (the latter only honored in Mode 2): an upstream
		//     seed touched this value during this pass, so it cascades the propagation one more level.
		// The first three are consumer-driven and drop out in Mode 0.  BackwardVotedFull handles texture coordinates.
		const MIR::EPrecisionFlags SeedOrVoteMask =
			VotedFull
			| (bConsumerPropagation ? (MIR::EPrecisionFlags::FullRequested | MIR::EPrecisionFlags::RootOutput) : MIR::EPrecisionFlags::None)
			| (bAllowHalfDemotion ? (MIR::EPrecisionFlags::HalfRequested | VotedHalf) : MIR::EPrecisionFlags::None);

		for (int32 OrderIndex = OrderedValues.Num() - 1; OrderIndex >= 0; --OrderIndex)
		{
			MIR::FValue* Value = OrderedValues[OrderIndex];

			if (BackwardPass_CanAdjust(Value))
			{
				if (EnumHasAnyFlags(Value->PrecisionFlags, VotedFull))
				{
					Value->Flags &= ~MIR::EValueFlags::Analysis_Half;
				}
				else if (bAllowHalfDemotion && EnumHasAnyFlags(Value->PrecisionFlags, VotedHalf))
				{
					Value->Flags |= MIR::EValueFlags::Analysis_Half;
				}
				// If neither bit is set (or VotedHalf is set but Mode 1 ignores it), Value had no live
				// float consumer asking for a different precision -- leave the forward decision in place.
			}

			if (bTexCoordFull)
			{
				// Texture fetches seed a Full vote onto their coordinate operands when r.Material.Translator.PrecisionTexCoordFull=1,
				// not gated by BackwardPass_VotesOnOperands.  The operands are further down the dependency order, so they're visited
				// later in this same reverse walk and will both consume the vote and cascade it.
				BackwardPass_SeedTexCoordFull(Value);
			}

			// Tuples have no precision of their own: they relay the votes on their elements to the values they are made of.
			if (Value->Type.AsTuple())
			{
				RelayTupleVotes(Value, bConsumerPropagation);
				continue;
			}

			// A read out of a tuple relays the votes it received to the element it reads, through the tuple.
			const bool bRelaysVotes = IsTupleElementRead(Value);
			if (!bRelaysVotes && !BackwardPass_VotesOnOperands(Value))
			{
				continue;
			}

			// In Full-only mode, Half consumers don't stamp votes (no one would ever read them).
			const bool bThisIsHalf = Value->HasFlags(MIR::EValueFlags::Analysis_Half);
			if (!bRelaysVotes && bThisIsHalf && !bAllowHalfDemotion)
			{
				continue;
			}

			// Precision seed gate.
			if (!EnumHasAnyFlags(Value->PrecisionFlags, SeedOrVoteMask))
			{
				continue;
			}

			if (bRelaysVotes)
			{
				// Full wins as elsewhere: explicit Full markup, a root output not marked Half, and Unbounded (which is
				// never narrowed) all relay Full.
				const bool bRelaysFull = EnumHasAnyFlags(Value->PrecisionFlags, VotedFull | MIR::EPrecisionFlags::FullRequested | MIR::EPrecisionFlags::Unbounded)
					|| (EnumHasAnyFlags(Value->PrecisionFlags, MIR::EPrecisionFlags::RootOutput) && !EnumHasAnyFlags(Value->PrecisionFlags, MIR::EPrecisionFlags::HalfRequested));
				MIR::FValue* Tuple = static_cast<const MIR::FSubscript*>(Value)->Arg;
				FLeafComponentState& TupleVotes = FindOrAddLeafComponentState(Tuple);
				(bRelaysFull ? TupleVotes.VotedFull : TupleVotes.VotedHalf) |= Value->MapComponentsToUse(0, MIR::AllComponentsMask);
				continue;
			}

			const MIR::EPrecisionFlags VoteBit = bThisIsHalf ? VotedHalf : VotedFull;
			TConstArrayView<MIR::FValue*> Operands = Value->GetUses();
			for (int32 OperandIndex = 0; OperandIndex < Operands.Num(); ++OperandIndex)
			{
				MIR::FValue* Operand = Operands[OperandIndex];
				if (!Operand || !Operand->Type.IsFloat())
				{
					continue;
				}

				if (IsPrecisionIrrelevantOperand(Value, OperandIndex))
				{
					// Operand is a structural input (e.g. TO_Select's boolean condition) whose precision
					// is unrelated to the math.  While the IsFloat filter above already catches TO_Select's
					// bool first arg, this may be extended to other operands in the future.
					continue;
				}

				// Constants adopt precision from the types they are used with, and don't have implicit precision.
				if (Operand->IsConstant())
				{
					continue;
				}

				// Texture-resource operands are handled only by FTextureRead, during forward propagation.
				if (Operand->Type.IsTexture() || Operand->Type.IsSparseVolumeTexture())
				{
					continue;
				}

				Operand->PrecisionFlags |= VoteBit;
			}
		}
	}

	// Stamps EValueFlags::Analysis_HalfOperand on every value whose operand list carries half precision, and sums the
	// resolved precision of the material's math into the compilation output, for the editor's stats grid.
	//
	// The counts are in scalar components (a float3 multiply counts three, a scalar add one) rather than in instructions,
	// so the ratio approximates the share of the material's ALU width that runs at half precision instead of just how
	// many nodes did.  Only counts operators on float or double, and ignores preshaders that run on the CPU.  This is a
	// very rough estimate, as it doesn't count math outside what MIR generates, such as framework, custom HLSL, or
	// utility functions called by expressions.  However, most of that is stuff the user can't influence, so it could
	// be seen as a "feature" that it only measures generated code the user can affect.
	void CountPrecisionUsage(const TArray<MIR::FValue*>& OrderedValues)
	{
		uint32 NumHalfComponents = 0;
		uint32 NumFullComponents = 0;

		for (MIR::FValue* Value : OrderedValues)
		{
			// Resolve whether any operand already carries half precision.  Done for every value, not just the operators
			// counted below, because the flag's consumers query it on any kind of instruction they emit.
			for (const MIR::FValue* Use : Value->GetUses())
			{
				// Non-float operands (bools, ints, doubles, textures, samplers, ...) carry no half precision, and
				// constants adopt the precision of the expression they land in rather than contributing one of their own.
				if (!Use || !Use->Type.IsFloat() || Use->IsConstant())
				{
					continue;
				}

				if (Use->HasFlags(MIR::EValueFlags::Analysis_Half))
				{
					Value->SetFlags(MIR::EValueFlags::Analysis_HalfOperand);
					break;
				}
			}

			if (!Value->IsA(MIR::VK_Operator) || !Value->Type.IsAnyFloat() || Value->HasFlags(MIR::EValueFlags::Preshader))
			{
				continue;
			}

			// An operator runs at half only when Analysis_Half is set AND one of its operands already resolved half.
			const bool bRunsAtHalfPrecision = Value->HasFlags(MIR::EValueFlags::Analysis_Half | MIR::EValueFlags::Analysis_HalfOperand);

			const uint32 NumComponents = (uint32)Value->Type.GetPrimitive().NumComponents();
			if (bRunsAtHalfPrecision)
			{
				NumHalfComponents += NumComponents;
			}
			else
			{
				NumFullComponents += NumComponents;
			}
		}

		Result.NumHalfPrecisionMathComponents = NumHalfComponents;
		Result.NumFullPrecisionMathComponents = NumFullComponents;
	}

		// Reconciles each LDR-classified texture binding's declared element-type precision (Texture2D<min16float4> vs Texture2D)
		// with the resolved precision of its sample sites, after the forward and backward precision passes.
		// A binding is declared mediump iff every one of its reads resolved half; if ANY read is full precision the binding
		// is declared full and all of its reads are promoted to full. This guarantees the generated _Prec/non-_Prec sample
		// call always matches the binding's declared element type. OrderedValues is the forward dependency ordering from CollectForwardDependencies
	void ReconcileTextureReadPrecision(const TArray<MIR::FValue*>& OrderedValues)
	{
		// Returns the texture uniform behind Texture, when its declared element type has a precision.
		auto GetStandardUniform = [](MIR::FValue* Texture) -> MIR::FTextureUniformRef*
		{
			MIR::FTextureUniformRef* Uniform = Texture ? Texture->GetTextureUniform() : nullptr;
			if (!Uniform)
			{
				return nullptr;
			}

			switch (Uniform->Type.GetKind())
			{
				case MIR::ETypeKind::Texture2D:
				case MIR::ETypeKind::TextureCube:
				case MIR::ETypeKind::Texture2DArray:
				case MIR::ETypeKind::TextureCubeArray:
				case MIR::ETypeKind::Texture3D:
					return Uniform;
				default:
					return nullptr;
			}
		};

		auto GetReadUniform = [&GetStandardUniform](MIR::FTextureRead* Read) -> MIR::FTextureUniformRef*
		{
			if (!Read || !Read->IsAnalyzedInAnyStage() || !Read->Type.IsFloat())
			{
				return nullptr;
			}
			return GetStandardUniform(Read->TextureUniform);
		};

		// Phase 1: a binding stays half only if every one of its reachable reads resolved half (conservative approach to minimise potential precision issues)
		// Important: any full read makes the binding full precision
		TMap<const MIR::FTextureUniformRef*, bool> Bindings;
		for (MIR::FValue* Value : OrderedValues)
		{
			const MIR::FTextureUniformRef* Uniform = GetReadUniform(Value->As<MIR::FTextureRead>());
			if (!Uniform)
			{
				continue;
			}

			const bool bReadHalf = Value->HasFlags(MIR::EValueFlags::Analysis_Half);
			Bindings.FindOrAdd(Uniform, true) &= bReadHalf;
		}

		// MIR_TODO: replace these whole-graph passes with a keyed reduction accumulated in the per-value Analyze callbacks, resolved once per group.
		// Force every texture passed in custom HLSL nodes to a user-function call to full precision so its uniform-buffer member matches the authored plain-Texture2D type-check.
		// Conservative override: for a texture shared with a regular sample, full precision wins here (runs after read-derived Phase 1)
		for (MIR::FValue* Value : OrderedValues)
		{
			const MIR::FCall* Call = Value->As<MIR::FCall>();
			if (!Call)
			{
				continue;
			}

			for (int32 ArgIndex = 0; ArgIndex < Call->NumArguments; ++ArgIndex)
			{
				MIR::FTextureUniformRef* Uniform = GetStandardUniform(Call->Arguments[ArgIndex]);
				if (!Uniform)
				{
					continue;
				}

				Bindings.Add(Uniform, false); // false = full precision
				Uniform->Analysis_ReadPrecision = MIR::ETextureUniformPrecision::Full;
			}
		}

		if (Bindings.IsEmpty())
		{
			return;
		}

		// Phase 2: force each read to its binding's resolved precision so the local declaration and the _Prec/non-_Prec selection match the declared element type
		// This only ever promotes a half read to full (a binding is full iff some read was already full), never the reverse (conservative approach)
		for (MIR::FValue* Value : OrderedValues)
		{
			MIR::FTextureUniformRef* Uniform = GetReadUniform(Value->As<MIR::FTextureRead>());
			if (!Uniform)
			{
				continue;
			}
			// Phase 1 inserted an entry for every read passing this same GetReadUniform gate, so the key always exists
			const bool bAllHalf = Bindings.FindChecked(Uniform);
			Uniform->Analysis_ReadPrecision = bAllHalf ? MIR::ETextureUniformPrecision::Half : MIR::ETextureUniformPrecision::Full;
			if (!bAllHalf)
			{
				Value->Flags &= ~MIR::EValueFlags::Analysis_Half;
			}
		}
	}

	// Catches environment defines that conflict with the material's blend mode or feature set.
	// Runs the analysis passes over every value analyzed so far.
	bool AnalyzeModuleWide()
	{
		TArray<MIR::FValue*> OrderedValues;
		CollectForwardDependencies(OrderedValues);

		// Pass-2 backward precision propagation, gated by r.Material.Translator.PrecisionBackwardProp.
		// Runs before PreshaderFixup so any Analysis_Half changes are visible to the half/full preshader
		// buffer split. The pass is currently a no-op on preshader values themselves (backward propagation
		// doesn't run on uniforms), but this might change in the future.
		PerformBackwardPrecisionPropagation(OrderedValues);

		// Reconcile each LDR texture binding's declared element-type precision with the resolved precision of its sample sites, so the emitted _Prec/non-_Prec call always agrees with the Texture2D<...> element type
		ReconcileTextureReadPrecision(OrderedValues);

		// Precision is final here (forward pass, backward propagation and texture read reconciliation are all done), so
		// the per-value Analysis_HalfOperand flag can be resolved and the half/full math mix summed.  Must stay after
		// every pass that can move Analysis_Half, and before the flag's consumers (e.g. the HLSL translator).
		CountPrecisionUsage(OrderedValues);

		return !bFailed;
	}

	// Calls InFunc(UseIndex, UseInstr) for every use of InInstr that linking places: used in the entry point stage and read by the
	// instruction's live components. NOP instructions uses are only analyzed but not evaluated, so they have none.
	template <typename TFunc>
	static void ForEachLinkedUse(MIR::FInstruction* InInstr, int32 InEntryPointIndex, MIR::EStage InStage, TFunc&& InFunc)
	{
		if (InInstr->As<MIR::FNop>())
		{
			return;
		}

		const MIR::FComponentMask LiveMask = InInstr->Linkage[InEntryPointIndex].LiveComponentMask;
		TConstArrayView<MIR::FValue*> Uses = InInstr->GetUsesInStage(InStage);
		for (int32 UseIndex = 0; UseIndex < Uses.Num(); ++UseIndex)
		{
			MIR::FInstruction* UseInstr = MIR::AsInstruction(Uses[UseIndex]);
			if (UseInstr && InInstr->MapComponentsToUse(UseIndex, LiveMask) != 0)
			{
				InFunc(UseIndex, UseInstr);
			}
		}
	}

	// Collects every instruction reachable from the entry point outputs through linked uses in depth-first post-order, and counts
	// Linkage[EntryPoint].NumUsers over those same uses.
	void CollectLiveInstructionsInPostOrder(int32 InEntryPointIndex, TArray<MIR::FInstruction*>& OutPostOrder)
	{
		MIR::FModule::FEntryPoint& EntryPoint = Module->GetEntryPoint(InEntryPointIndex);

		struct FPendingInstruction
		{
			MIR::FInstruction* Instr;
			bool bUsesPushed;
		};
		TArray<FPendingInstruction> InstructionStack;

		OutPostOrder.Reset();
		for (MIR::FValue* Output : EntryPoint.Outputs)
		{
			if (MIR::FInstruction* OutputInstr = Output->Kind != MIR::EValueKind::VK_Nop ? MIR::AsInstruction(Output) : nullptr)
			{
				InstructionStack.Push({ OutputInstr, false });
			}

			while (!InstructionStack.IsEmpty())
			{
				FPendingInstruction Pending = InstructionStack.Pop();
				MIR::FInstructionLinkage& Linkage = Pending.Instr->Linkage[InEntryPointIndex];
				if (Pending.bUsesPushed)
				{
					OutPostOrder.Add(Pending.Instr);
					continue;
				}
				if (Linkage.bLinkVisited)
				{
					continue;
				}
				Linkage.bLinkVisited = true;

				// Uses are pushed in reverse so they are walked in use order, matching a recursive walk.
				InstructionStack.Push({ Pending.Instr, true });
				const int32 FirstUseSlot = InstructionStack.Num();
				ForEachLinkedUse(Pending.Instr, InEntryPointIndex, EntryPoint.Stage, [&InstructionStack, InEntryPointIndex](int32 UseIndex, MIR::FInstruction* UseInstr)
				{
					++UseInstr->Linkage[InEntryPointIndex].NumUsers;
					if (!UseInstr->Linkage[InEntryPointIndex].bLinkVisited)
					{
						InstructionStack.Push({ UseInstr, false });
					}
				});
				Algo::Reverse(MakeArrayView(InstructionStack).RightChop(FirstUseSlot));
			}
		}
	}

	// Returns whether the block is one of the divergent blocks, or nested in one.
	static bool IsInDivergentBlock(const MIR::FBlock* Block, TConstArrayView<const MIR::FBlock*> DivergentBlocks)
	{
		for (; Block && !DivergentBlocks.IsEmpty(); Block = Block->Parent)
		{
			if (DivergentBlocks.Contains(Block))
			{
				return true;
			}
		}
		return false;
	}

	// The IR graph has now been been fully produced and is valid. Proceed to link instructions together,
	// placing each instruction into its own parent block. This is done in a way to put instructions in the
	// narrowest possible scope that still puts them in an execution order that will occur after its dependencies
	// have occurred, unless the block prefers them outside (e.g. a loop body) and they don't depend on its scoped values.
	//
	// Linearizes the IR graph into ordered instruction lists, one per entry point. Also bounds the cost of the loops: each entry
	// point can run at most Params.MaxLoopIterations iterations in total, an iteration of a nested loop counting once per
	// iteration of the loops around it. Counted here, as a loop not depending on the iteration of a loop around it is placed
	// outside of it and doesn't multiply. Also checks that screen-space derivatives aren't placed in divergent blocks. Returns
	// false if either check fails.
	bool Step_LinkInstructions()
	{
		TArray<MIR::FInstruction*> PostOrder{};
		const uint64 MaxLoopIterations = (uint64)Params.MaxLoopIterations;

		// The blocks of the entry point that may run a different number of times in neighboring pixels (see
		// FInstruction::HasDivergentScopes). The blocks nested in them are divergent too.
		TArray<const MIR::FBlock*, TInlineAllocator<MIR::MaxNumBlockScopedValues>> DivergentBlocks;

		bool bValid = true;
		for (const int32 EntryPointIndex : Module->GetAnalyzedEntryPoints())
		{
			FMemMark MemMark { FMemStack::Get() };

			CollectLiveInstructionsInPostOrder(EntryPointIndex, PostOrder);

			MIR::FModule::FEntryPoint& EntryPoint = Module->GetEntryPoint(EntryPointIndex);

			EntryPoint.RootBlock.NumRuns = 1;
			uint64 NumLoopIterations = 0;
			DivergentBlocks.Reset();

			for (MIR::FValue* Output : EntryPoint.Outputs)
			{
				if (Output->Kind != MIR::EValueKind::VK_Nop)
				{
					if (MIR::FInstruction* Instr = MIR::AsInstruction(Output))
					{
						Instr->Linkage[EntryPointIndex].Block = &EntryPoint.RootBlock;
					}
				}
			}

			// Reverse post-order reaches every user of an instruction before the instruction itself, so its block is final by then.
			// Linking in depth-first post-order evaluates the dependencies of each value together right before it, keeping fewer
			// values live at once than evaluating each value right before its first user. Push front in reverse to keep the order.
			for (int32 Index = PostOrder.Num() - 1; Index >= 0; --Index)
			{
				MIR::FInstruction* Instr = PostOrder[Index];
				MIR::FInstructionLinkage& Linkage = Instr->Linkage[EntryPointIndex];

				// Leave the blocks preferring instructions outside of them, up to the innermost one whose scoped values the
				// instruction depends on. Only walks while inside a block whose scoped values it doesn't depend on. Impure
				// instructions, and the ones depending on them, stay where their users are, as moving the latter would move the
				// former with them.
				const bool bImpure = Instr->HasAccumulatedGraphProperties(MIR::EGraphProperties::Impure, EntryPointIndex);
				for (const MIR::FBlock* Block = Linkage.Block; !bImpure && (Block->ScopeMask & ~Linkage.ScopeMask); Block = Block->Parent)
				{
					if (Linkage.ScopeMask & ~Block->Parent->ScopeMask)
					{
						break;
					}
					if (Block->Placement == MIR::EBlockPlacement::Outside)
					{
						Linkage.Block = Block->Parent;
					}
				}
				MIR::FBlock* InstrBlock = Linkage.Block;

				// Neighboring pixels may stop running a divergent block at different times, or not all run it, leaving the
				// derivatives inside it undefined. Checked where the instruction is placed, as an instruction not depending on
				// the iteration of a loop may still be placed in its body (e.g. an impure one).
				if (EntryPoint.Stage != MIR::Stage_Vertex && Instr->UsesScreenSpaceDerivatives() && IsInDivergentBlock(InstrBlock, DivergentBlocks))
				{
					ReportError(Instr, TEXT("Screen-space derivatives (e.g. DDX/DDY, or a texture sample with automatic mip selection) cannot be used in a loop with an exit condition or in a case of a switch, as neighboring pixels may exit the loop at different iterations or select different cases."));
					bValid = false;
				}

				Linkage.Next = InstrBlock->Instructions;
				InstrBlock->Instructions = Instr;

				ForEachLinkedUse(Instr, EntryPointIndex, EntryPoint.Stage, [Instr, InstrBlock, EntryPointIndex, &DivergentBlocks](int32 UseIndex, MIR::FInstruction* UseInstr)
				{
					MIR::FBlock* TargetBlock = Instr->GetTargetBlockForUse(EntryPointIndex, UseIndex);

					// Update dependency's block to be a child of current instruction's block.
					if (TargetBlock != InstrBlock)
					{
						TargetBlock->Parent = InstrBlock;
						TargetBlock->Level = IntCastChecked<uint16>(InstrBlock->Level + 1);
						TargetBlock->ScopeMask |= InstrBlock->ScopeMask;

						// Both arms of a branch and every case of a switch count, as invocations that diverge run all of them.
						// A loop body is counted below.
						TargetBlock->NumRuns = InstrBlock->NumRuns;

						if (Instr->HasDivergentScopes())
						{
							DivergentBlocks.AddUnique(TargetBlock);
						}
					}

					// Set the dependency's block to the common block between its current block and this one.
					MIR::FInstructionLinkage& UseLinkage = UseInstr->Linkage[EntryPointIndex];
					UseLinkage.Block = UseLinkage.Block
						? UseLinkage.Block->FindCommonParentWith(TargetBlock)
						: TargetBlock;

					// The block a value is scoped to (e.g. a loop body) gains its bit, so the instructions placed in that block stay there
					// only if they depend on the value, and leave it otherwise (see above).
					if (Instr->IsScopingUse(UseIndex))
					{
						TargetBlock->ScopeMask |= UseLinkage.ScopeMask;
					}
				});

				// The body of a loop runs once per iteration of the loop, each time the loop's block runs. Its instructions are
				// placed after this one, so they see its count. Reports the loop bringing the entry point above the maximum.
				const MIR::FLoop* Loop = Instr->As<MIR::FLoop>();
				if (!Loop)
				{
					continue;
				}
				const uint32 NumBodyRuns = (uint32)FMath::Min((uint64)InstrBlock->NumRuns * (uint64)Loop->CountArg->As<MIR::FConstant>()->Integer, MaxLoopIterations + 1);
				Loop->BodyBlock[EntryPointIndex].NumRuns = NumBodyRuns;
				if (NumLoopIterations <= MaxLoopIterations && NumLoopIterations + NumBodyRuns > MaxLoopIterations)
				{
					ReportError(Loop, FString::Printf(TEXT("The loops run more than %d iterations in total, the MaxMaterialLoopIterations setting of the shader platform config. An iteration of a nested loop counts once per iteration of the loops around it."), Params.MaxLoopIterations));
					bValid = false;
				}
				NumLoopIterations += NumBodyRuns;
			}
		}
		return bValid;
	}

	// Returns the stages Value was analyzed in: its analyzed flags have the bits of the stage mask.
	static MIR::EStageMask GetAnalyzedStages(const MIR::FValue* Value)
	{
		return (MIR::EStageMask)(Value->Flags & MIR::EValueFlags::AnalyzedInAllStagesMask);
	}

	// Runs after LinkInstructions because GPU-visible slots are allocated in shader body first use order.
	bool AllocateUniforms()
	{
		// The stages reading a uniform: the ones its value was analyzed in, and the ones the externs reading it were.
		for (MIR::FUniformAllocator& UniformAllocator : UniformAllocators)
		{
			for (FPrimitiveUniform& Uniform : UniformAllocator.Table.Primitives)
			{
				Uniform.Stages = Uniform.Ref ? GetAnalyzedStages(Uniform.Ref) : MIR::EStageMask::None;
			}
			for (FTextureUniform& Uniform : UniformAllocator.Table.Textures)
			{
				Uniform.Stages = Uniform.Ref ? GetAnalyzedStages(Uniform.Ref) : MIR::EStageMask::None;
			}
		}
		for (const FExternUniformRead& Read : ExternUniformReads)
		{
			FUniformTable& UniformTable = UniformAllocators[Read.Table.Index].Table;
			FUniform& Uniform = Read.bTexture ? static_cast<FUniform&>(UniformTable.Textures[Read.Index]) : UniformTable.Primitives[Read.Index];
			Uniform.Stages |= GetAnalyzedStages(Read.Extern);
		}

		Result.UniformTables.SetNum(UniformAllocators.Num());
		for (int32 TableIndex = 0; TableIndex < UniformAllocators.Num(); ++TableIndex)
		{
			MIR::FUniformAllocator& UniformAllocator = UniformAllocators[TableIndex];
			FPreshaderEmitter& Preshader = Preshaders[TableIndex];
			FUniformTableAnalysisResult& TableResult = Result.UniformTables[TableIndex];
			if (!Preshader.PreshaderFixup(TableResult.Preshader, Module, UniformAllocator.TableId, UniformAllocator.Table, Params.Frontend))
			{
				bFailed = true;
				return false;
			}
			TableResult.NumPreshaderOutputs = Preshader.OutputCount;

			Module->SetUniformTable(UniformAllocator.TableId, MoveTemp(UniformAllocator.Table));
		}
		return !bFailed;
	}

	bool Run()
	{
		if (Params.NumVertexInterpolatorSlotsPerPage <= 0 || Params.MaxNumVertexInterpolatorPages <= 0 || Params.MaxNumVertexInterpolatorPages > 32)
		{
			ReportError(nullptr, TEXT("Invalid vertex interpolator layout: slot and page counts must be positive, and the page count must fit the TexCoord occupancy mask."));
			return false;
		}

		// Entry points are tracked in 64 bit masks.
		if (Module->GetNumEntryPoints() > MaxEntryPoints)
		{
			ReportError(nullptr, FString::Printf(TEXT("The module has %d entry points, more than the %d supported."), Module->GetNumEntryPoints(), MaxEntryPoints));
			return false;
		}

		// Values of later stages enable the vertex interpolators and root outputs they read in the vertex stage, so analyze
		// the entry points in reverse stage order (vertex last). The body of a graph function is not one of them, it is
		// analyzed when the first call to it is, see AnalyzeCalledFunctionGraph().
		TArray<int32, TInlineAllocator<8>> SortedEntryPointIndices;
		for (int32 EntryPointIndex = 0; EntryPointIndex < Module->GetNumEntryPoints(); ++EntryPointIndex)
		{
			if (!Module->GetEntryPoint(EntryPointIndex).Function)
			{
				SortedEntryPointIndices.Add(EntryPointIndex);
			}
		}
		Algo::StableSort(SortedEntryPointIndices, [this](int32 A, int32 B)
		{
			return Module->GetEntryPoint(A).Stage > Module->GetEntryPoint(B).Stage;
		});

		for (int32 EntryPointIndex : SortedEntryPointIndices)
		{
			if (!AnalyzeEntryPoint(EntryPointIndex))
			{
				return false;
			}
		}

		EstimateTextureSamples();

		if (!AnalyzeModuleWide())
		{
			return false;
		}

		if (!Step_LinkInstructions())
		{
			return false;
		}

		return AllocateUniforms();
	}
};

void FExternAnalysisContext::Error(FString Message)
{
	Analyzer_Internal->ReportError(Extern_Internal, MoveTemp(Message));
}

FUniformTableId FExternAnalysisContext::GetUniformTable() const
{
	return Module->GetEntryPoint(Analyzer_Internal->CurrentEntryPointIndex).UniformTable;
}

FPrimitiveUniformId FExternAnalysisContext::PrimitiveUniform(FType Type)
{
	const FPrimitiveUniformId Uniform = Analyzer_Internal->GetCurrentUniformAllocator().AddPrimitiveUniform(Type);
	ReadUniform(Uniform);
	return Uniform;
}

FTextureUniformId FExternAnalysisContext::TextureUniform(FType Type)
{
	const FTextureUniformId Uniform = Analyzer_Internal->GetCurrentUniformAllocator().AddTextureUniform(Type);
	ReadUniform(Uniform);
	return Uniform;
}

void FExternAnalysisContext::ReadUniform(FPrimitiveUniformId Uniform)
{
	Analyzer_Internal->ReadExternUniform(Extern_Internal, false, Uniform.Table, Uniform.Index);
}

void FExternAnalysisContext::ReadUniform(FTextureUniformId Uniform)
{
	Analyzer_Internal->ReadExternUniform(Extern_Internal, true, Uniform.Table, Uniform.Index);
}

void FExternAnalysisContext::MarkLive(FRootOutput* Output)
{
	Analyzer_Internal->MarkLive(Output);
}

void FExternAnalysisContext::ReserveVertexInterpolatorPage(int32 PageIndex)
{
	check(PageIndex >= 0 && PageIndex < 32);
	Analyzer_Internal->ReservedVertexInterpolatorPagesMask |= 1u << PageIndex;
}

bool AnalyzeModule(const FModuleAnalysisParams& Params, FModuleAnalysisResult& OutResult)
{
	check(Params.Module && Params.Frontend);
	Internal::FModuleAnalyzer Analyzer{ Params };
	const bool bValid = Analyzer.Run();
	OutResult = MoveTemp(Analyzer.Result);
	return bValid;
}

} // namespace MIR

#endif // #if WITH_EDITOR
