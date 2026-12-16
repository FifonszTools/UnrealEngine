// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "BPVerseInteropBindingRules.h"
#include "Containers/Array.h"
#include "UObject/NameTypes.h"
#include "UObject/Script.h"

class FProperty;
class UFunction;

namespace Verse::BPVerseInterop
{
	struct FTypeConversion;

	/**
	 * Crossings between Verse and UE reflection, described as data. A plan is computed from UE reflection by the binding
	 * rules (BPVerseInteropBindingRules.h) and the conversion table (BPVerseInteropConversions.h), and says what a
	 * crossing does; a backend lowers it. Decisions that only make sense for one backend stay in that backend, for
	 * example which inputs the Blueprint VM backend evaluates into locals so arguments evaluate left to right.
	 */

	/** One UFunction parameter as a call sees it. */
	struct FReflectedParameter
	{
		FProperty* Property = nullptr;
		/** IsInputParameter and IsOutputParameter: `UPARAM(ref) T&` is both. */
		bool bIsInput = false;
		bool bIsOutput = false;
		/** How the call fills it when the binding declared no Verse parameter for it (GetHiddenParameter). */
		EHiddenParameter Hidden = EHiddenParameter::None;
		/** The conversion between the parameter's UE layout and the Verse layout of its argument or result; null when they agree. */
		const FTypeConversion* Conversion = nullptr;

		/** Whether the caller passes the parameter: a Verse parameter of the declaration. */
		bool IsArgument() const { return bIsInput && Hidden == EHiddenParameter::None; }

		/** Whether it is passed by reference (CPF_OutParm, const or not), as an addressable value. */
		BPVERSEINTEROP_API bool IsByReference() const;

		/** Whether it is a single-cast delegate, which Verse passes as a method to bind. */
		BPVERSEINTEROP_API bool IsDelegate() const;
	};

	/**
	 * A call of a reflected UFunction from Verse. A function's inputs are its Verse parameters, in declaration order,
	 * less the hidden ones. Its results are the return value followed by the outputs in declaration order: one result is
	 * returned as is, several as a tuple. A `<decides>` call (IsDecidesFunction) tests the bool return value and fails on
	 * false, and its results are the outputs alone. A DevelopmentOnly call outside development mode does nothing, and its
	 * results are the types' zeros. A latent function is called through a task that is its own callback target.
	 */
	struct FReflectedCallPlan
	{
		UFunction* Function = nullptr;
		/** Every parameter but the return value, in declaration order. */
		TArray<FReflectedParameter, TInlineAllocator<8>> Parameters;
		FProperty* ReturnProperty = nullptr;
		const FTypeConversion* ReturnConversion = nullptr;
		int32 NumArguments = 0;
		int32 NumOutputs = 0;
		bool bDecides = false;
		bool bStripped = false;
		bool bStatic = false;
		bool bLatent = false;

		/** The return value as a result: null when there is none, or when it is a `<decides>` call's success flag. */
		FProperty* GetReturnResult() const { return bDecides ? nullptr : ReturnProperty; }

		int32 GetNumResults() const { return (GetReturnResult() ? 1 : 0) + NumOutputs; }

		/** The results in order: the return result if any, then the outputs in declaration order. */
		BPVERSEINTEROP_API TArray<FProperty*, TInlineAllocator<4>> GetResults() const;

		/** The parameter the call fills with the active content scope's world context, if any. */
		BPVERSEINTEROP_API const FReflectedParameter* FindWorldContextParameter() const;

		BPVERSEINTEROP_API static FReflectedCallPlan Make(UFunction& Function);
	};

	/**
	 * A Verse override of a reflected UFunction, the call plan in reverse: the engine calls the override with the parent's
	 * parameters, by the parent's name, and the override calls the Verse function. The override UFunction is a copy of
	 * the parent's shape, as a Blueprint event override is: the parent's name, unmangled, which is what ProcessEvent's
	 * callers and the interfaces' Execute_ thunks look up (UObject::FindFunction); the parent's parameters, in order and
	 * with their flags, since the caller lays out the parameter buffer from the parent; and the parent's event, Blueprint
	 * and net flags (InheritedFunctionFlags), so an override of an RPC stays an RPC: AActor::GetFunctionCallspace decides
	 * on the flags of the override, and UClass::SetUpRuntimeReplicationData checks that they equal the parent's, as the
	 * Blueprint compiler copies them (FKismetCompilerContext::FinishCompilingClass).
	 *
	 * The Verse function's argument is the inputs that are not hidden, in declaration order: nothing, the one input, or a
	 * tuple of them. Its results fill the return value, then the outputs in declaration order: one result is the value
	 * itself, several are a tuple. A `<suspends>` override runs as a spawned task that nothing awaits, so only a parent
	 * without results can be overridden by one (CanBeSuspendsOverride).
	 */
	struct FReflectedOverridePlan
	{
		/** The parent's flags an override keeps: what ProcessEvent, Blueprint and the net driver decide on. */
		static constexpr EFunctionFlags InheritedFunctionFlags = FUNC_Event | FUNC_BlueprintEvent | FUNC_BlueprintCallable | FUNC_Const | FUNC_NetFuncFlags | FUNC_BlueprintAuthorityOnly | FUNC_BlueprintCosmetic;

		UFunction* Parent = nullptr;
		/** The override UFunction's name: the parent's own. */
		FName Name;
		/**
		 * Every parameter but the return value, in declaration order. The properties are the override UFunction's when
		 * the plan is made for one (its parameters copy the parent's one for one), else the parent's.
		 */
		TArray<FReflectedParameter, TInlineAllocator<8>> Parameters;
		/** The return value, an output; its Property is null when there is none. */
		FReflectedParameter ReturnValue;
		int32 NumArguments = 0;
		int32 NumOutputs = 0;
		/**
		 * The override UFunction's flags: FUNC_Public, the inherited ones, and FUNC_HasOutParms when a parameter is
		 * CPF_OutParm. That one comes from the parameters, as the Blueprint compiler sets it: it makes ProcessEvent set up
		 * the out-parameter records that writes to the outputs and the return value go through.
		 */
		EFunctionFlags FunctionFlags = FUNC_None;

		int32 GetNumResults() const { return (ReturnValue.Property ? 1 : 0) + NumOutputs; }

		/** Whether a `<suspends>` Verse function can override the parent: nothing could read a result of the spawned task. */
		bool CanBeSuspendsOverride() const { return GetNumResults() == 0; }

		/** The parameters the Verse function's argument is made of, in order. */
		BPVERSEINTEROP_API TArray<const FReflectedParameter*, TInlineAllocator<8>> GetArguments() const;

		/** The UE parameters the Verse function's results fill, in order: the return value if any, then the outputs. */
		BPVERSEINTEROP_API TArray<const FReflectedParameter*, TInlineAllocator<4>> GetResults() const;

		/** Override is the override UFunction once it exists, whose own parameters the plan then names. */
		BPVERSEINTEROP_API static FReflectedOverridePlan Make(UFunction& Parent, UFunction* Override = nullptr);
	};

	/**
	 * A read or write of a reflected FProperty from Verse, as Blueprint's Get and Set nodes do it
	 * (UK2Node_VariableGet/Set::ExpandNode, FKCHandler_VariableSet::Transform). A BlueprintGetter or BlueprintSetter
	 * property is read or written through the accessor only. Any other write is direct, and when the property is
	 * replicated it is bracketed: FlushNetDormancy before (actor owners), MarkPropertyDirty after (a no-op unless push
	 * model is on), then the OnRep of a Blueprint-declared variable. A native RepNotify is not called; Blueprint treats
	 * those as client-only (PropertyHasLocalRepNotify).
	 */
	struct FReflectedPropertyPlan
	{
		FProperty* Property = nullptr;
		/** The conversion between the property's UE layout and its Verse layout (FindPropertyConversion). */
		const FTypeConversion* Conversion = nullptr;
		UFunction* Getter = nullptr;
		UFunction* Setter = nullptr;
		/** The replication steps of a direct write; all null for a property that is not replicated. */
		UFunction* FlushNetDormancy = nullptr;
		UFunction* MarkPropertyDirty = nullptr;
		UFunction* RepNotify = nullptr;

		/** Whether the getter returns the property's type and takes nothing, the only getter a read can go through. */
		BPVERSEINTEROP_API bool IsGetterUsable() const;

		/** Whether the setter takes the property's type by value or const reference and returns nothing. */
		BPVERSEINTEROP_API bool IsSetterUsable() const;

		bool HasWriteReplication() const { return FlushNetDormancy || MarkPropertyDirty || RepNotify; }

		BPVERSEINTEROP_API static FReflectedPropertyPlan Make(FProperty& Property);
	};

	/**
	 * The conversion a reflected property's value takes between its storage and Verse: the conversion table's row for
	 * it, unless its owner is a Verse-generated or UHT-native Verse type, which stores Verse layouts already (a byte or
	 * int32 property there is a `char` or `char32`).
	 */
	BPVERSEINTEROP_API const FTypeConversion* FindPropertyConversion(const FProperty& Property);
}
