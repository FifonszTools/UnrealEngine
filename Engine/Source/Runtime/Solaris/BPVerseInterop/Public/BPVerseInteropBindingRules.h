// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"

class FMulticastDelegateProperty;
class FProperty;
class FStructProperty;
class UClass;
class UFunction;
class UStruct;

/**
 * Blueprint's rules for reading UE reflection data, as the BPVerse binding applies them. They depend on nothing of the
 * compiler: the binding (Verse::ScriptReflection) declares Verse definitions by them, every backend lowers a crossing by
 * them, and the latent call runtime applies them in builds without a compiler.
 */
namespace Verse::BPVerseInterop
{
	/**
	 * The role of a UFunction parameter, by Blueprint's rule (UK2Node_CallFunction): a by-reference parameter is an
	 * input unless it is a plain non-const reference, and every non-const by-reference parameter is an output. Hence
	 * `T` and `const T&` are inputs, `T&` is an output and `UPARAM(ref) T&` is both. The return parameter is neither.
	 * The declaration generator and the code generator agree on this split through these two functions.
	 */
	BPVERSEINTEROP_API bool IsInputParameter(const FProperty* Parameter);
	BPVERSEINTEROP_API bool IsOutputParameter(const FProperty* Parameter);

	/**
	 * How a parameter whose pin Blueprint hides is filled. Blueprint hides the pins `meta=(HidePin=...)` and
	 * `meta=(InternalUseParam=...)` list, the `WorldContext` one and the `LatentInfo` one, and fills an unconnected pin
	 * with the calling object when it is the WorldContext or DefaultToSelf pin (FKCHandler_CallFunction::RegisterNets),
	 * with the latent action info when it is the LatentInfo pin, otherwise with the pin's default: the C++ default UHT
	 * records as `CPP_Default_<Name>`, or the type's zero (UK2Node_CallFunction::CreatePinsForFunctionInputs). The binding
	 * declares no Verse parameter for a hidden one when the call can supply what Blueprint would: the active content
	 * scope's world context, an untouched local of the parameter's type for the zero
	 * (FCodeGenerator::EmitReflectedInvocationImpl), or the latent call task itself (Verse::LatentTask). Verse has no
	 * default arguments, so a hidden parameter whose default is any other value, and a hidden DefaultToSelf one, stay
	 * parameters the caller passes. The metadata is editor-only data, which is where Verse is compiled; the LatentInfo
	 * parameter is known by its type in any build.
	 */
	enum class EHiddenParameter : uint8
	{
		None,         // A Verse parameter.
		WorldContext, // The active content scope's world context.
		Default,      // The type's zero.
		LatentInfo,   // The latent call task, as the action's callback target.
	};
	BPVERSEINTEROP_API EHiddenParameter GetHiddenParameter(const UFunction& Function, const FProperty& Parameter);

	/**
	 * Whether a call to the function compiles to nothing. Blueprint drops a node calling a `meta=(DevelopmentOnly)`
	 * function when it is not compiling in development mode (UEdGraphNode::IsNodeEnabled,
	 * FEdGraphUtilities::CloneAndMergeGraphIn): execution passes through, the node's inputs are not evaluated, and
	 * whatever read its outputs reads a default. Development mode is on outside the cook commandlet, and under it when
	 * the cooker setting bCompileBlueprintsInDevelopmentMode is (UEdGraphNode::IsInDevelopmentMode);
	 * `verse.reflection.DevelopmentMode` overrides that.
	 */
	BPVERSEINTEROP_API bool IsDevelopmentOnlyStripped(const UFunction& Function);

	/**
	 * Whether a call to the function is `<decides>`: a pure function whose bool return value guards its outputs, with
	 * Blueprint's success pin as Verse failure. Its results are then the outputs alone. A pure function returning bool
	 * with no outputs returns the bool as its result.
	 */
	BPVERSEINTEROP_API bool IsDecidesFunction(const UFunction& Function);

	/**
	 * Whether a Verse class may implement the UInterface, by Blueprint's rule for a Blueprint
	 * (FKismetEditorUtilities::IsClassABlueprintImplementableInterface): not with `meta=(CannotImplementInterfaceInBlueprint)`,
	 * and not when `NotBlueprintable` (IsBlueprintBase=false) applies to it or a parent. Editor-only metadata; true without it.
	 */
	BPVERSEINTEROP_API bool CanImplementInterface(const UClass& Interface);

	/**
	 * The function `meta=(BlueprintGetter=...)` or `meta=(BlueprintSetter=...)` names on the property's class, or null.
	 * Blueprint reads and writes such a property only through these (UK2Node_VariableGet/Set::ExpandNode), the owning
	 * class included, and a setter-backed write gets none of the replication steps of a direct one. Editor-only metadata.
	 */
	BPVERSEINTEROP_API UFunction* FindBlueprintAccessor(const FProperty& Property, bool bSetter);

	/**
	 * The UE property behind a reflected type's data member, by the member's Verse name: the property of Owner, or of a
	 * super, whose authored name is VerseName. A struct asset's properties are named `Name_N_<guid>` and its Verse names
	 * are the authored ones, so the two differ there; everywhere else they agree and this is the by-name search. A pure
	 * function of the UE type, so it answers with or without a build in progress. Null when no property is so named.
	 */
	BPVERSEINTEROP_API FProperty* FindReflectedProperty(const UStruct& Owner, const TCHAR* VerseName);

	/**
	 * A dynamic delegate type is a Verse struct named after it (`FOnHit` -> `on_hit`), laid out as the multicast delegate
	 * storage, so a `BlueprintAssignable` property is a field of that type. What Blueprint offers on such a property are
	 * the type's extension methods: `OnHit.Bind(Callback)`, `OnHit.Unbind(Callback)`, `OnHit.UnbindAll()`, and
	 * `OnHit.Call(...)` on a property that is also `BlueprintCallable`. A callback takes the delegate's parameters as one
	 * value of `on_hit_params`, a struct with the signature's own layout, so the bound Verse method is the delegate's
	 * target as it is: the delegate holds the Verse object and the method's name, as it would a Blueprint custom event.
	 * The binding (Verse::ScriptReflection::FindDelegateOperation) says which of these a reflected function stands for.
	 */
	enum class EDelegateOperation : uint8
	{
		Bind,
		Unbind,
		UnbindAll,
		Call,
	};

	/**
	 * Whether Blueprint offers the operation on the delegate property: Call on a `BlueprintCallable` one, Bind, Unbind and
	 * UnbindAll on a `BlueprintAssignable` one. The type's extension methods exist for every property of the type, so a
	 * backend checks this per property.
	 */
	BPVERSEINTEROP_API bool IsDelegateOperationAllowed(const FMulticastDelegateProperty& Property, EDelegateOperation Operation);

	/**
	 * Whether Function is a Blueprint latent function (a UFUNCTION with `Latent`/`LatentInfo` metadata and an
	 * FLatentActionInfo parameter), which Verse sees as `<suspends>`. Keyed on the type of its parameters (one of struct
	 * type FLatentActionInfo), which cooked builds keep, with the `Latent` metadata as confirmation where editor data exists.
	 */
	BPVERSEINTEROP_API bool IsLatentFunction(const UFunction& Function);

	/** Whether Parameter is Function's FLatentActionInfo parameter. Never true for a non-latent function. */
	BPVERSEINTEROP_API bool IsLatentInfoParameter(const UFunction& Function, const FProperty& Parameter);

	/** Function's FLatentActionInfo parameter, by its struct type; null if it has none. Not confirmed by metadata (IsLatentFunction is). */
	BPVERSEINTEROP_API const FStructProperty* FindLatentInfoParameter(const UFunction& Function);
}
