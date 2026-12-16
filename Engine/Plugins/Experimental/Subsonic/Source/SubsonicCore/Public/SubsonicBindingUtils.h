// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Delegates/Delegate.h"
#include "Delegates/DelegateBase.h"
#include "Delegates/DelegateCombinations.h"
#include "SubsonicHandles.h"
#include "Templates/Casts.h"
#include "Templates/IsTObjectPtr.h"
#include "UObject/Class.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/UnrealType.h"

#include <type_traits>


#define UE_API SUBSONICCORE_API

struct FPropertyBagPropertyDesc;

namespace UE::Subsonic
{
	struct FSubsonicParameterStore;
} // namespace UE::Subsonic

namespace UE::Subsonic::Core
{
	struct FExecutorContext;
	struct FSubsonicEventActionBase;
} // namespace UE::Subsonic::Core

namespace UE::Subsonic::Core
{
	/**
	 * Utilities backing property binding: the wiring that lets a named parameter-store entry
	 * drive an action UPROPERTY in place of the value authored on the action.
	 *
	 * The bindings themselves live on the action, in FSubsonicEventActionBase::Bindings. This
	 * namespace supplies what every consumer of that map needs: a way to address a property, a way
	 * to decide whether a parameter may drive it, and a way to detect when the pairing has rotted.
	 *
	 * Addressing. A binding target is a dot- and bracket-qualified path anchored at the first
	 * segment owned by an action -- "Volume", "Context.Sound", "Modifiers[0].Sound". MakePathName
	 * joins the segments with '.' and nothing else, so a "[N]" index arrives already baked into the
	 * segment the caller passes. ResolvePropertyByPath is the only supported way to resolve a path.
	 *
	 * Type gate. ArePropertiesBindingCompatible decides which parameter may drive a property;
	 * CopyCompatibleValue performs the conversions it admits; CopyBoundParameter is the runtime
	 * read, which takes the first parameter of a binding's name the gate lets drive the property
	 * and converts it, for a top-level property and one nested in a UStruct alike. So the binding
	 * menu, seeding, stale detection and the runtime agree on every pair. IsPropertyCompatibleWithType
	 * only decides which DataType reads a property's own memory through a pointer. Each declaration
	 * states its own rules. int32 <-> int64 is admitted nowhere, so a parameter and a property
	 * differing only in integer width never bind, and a fixed-size array property (T Field[N]) takes
	 * no binding, since a parameter holds one value.
	 *
	 * Source. FindBindingSource decides which parameter of a binding's name the binding reads: the
	 * event's own first, whatever its access, then the collection's or an ancestor's as a cooked build
	 * reads them, an entry a cook keeps (a Public parameter or an audio handle) before any other. A
	 * parameter a cook strips is a constant seeding copies in. Seeding bound values (SeedBindings),
	 * staleness and the editor's binding menu all go through it, so none of them offers, keeps or seeds a
	 * binding the runtime would read differently. The editor's runtime read passes over the parameters
	 * of the collection's levels a cook strips, and stops at an event's own one, whose bindings a cook
	 * re-keys so that they read nothing (see GetConstantBindingName). A nested binding that reads nothing
	 * leaves its field the value seeding copied in, whatever holds it, so a constant inside a bound
	 * struct survives the struct's copy (see FSubsonicEventActionBase::ResolveParameter).
	 *
	 * Staleness. A parameter can be renamed, retyped, or deleted while bindings still reference
	 * the old name or type, so a binding is a claim to revalidate rather than a settled pairing.
	 * The editor-only section at the end of this namespace detects the breakage and prompts for a
	 * response; FSubsonicEventCollectionDefinition::RemoveStaleBindings applies it.
	 */
	namespace BindingUtils
	{
		// Returns true when a value typed as FromBag can be assigned into ToAction. Refuses a fixed-size array
		// (ArrayDim above 1) on either side, since a parameter holds one value. Accepts:
		//   * exact-type match (FProperty::SameType),
		//   * FObjectPropertyBase widening (BagObj->PropertyClass IsChildOf ActionObj->PropertyClass) between
		//     properties of the same kind, or from a hard object reference into a soft one, which stores the
		//     object's path; a soft reference never drives a hard one, which would need a load, and no other
		//     mix of kinds (weak, lazy, class) binds,
		//   * a hard object reference into an FInterfaceProperty whose interface the object property's class
		//     implements, such as Play Source's MetaSound,
		//   * FFloatProperty <-> FDoubleProperty in either direction (a real-valued conversion happens
		//     at copy time; see CopyCompatibleValue).
		// Does not currently handle inner-type variance for container properties (TArray, etc.).
		// Callers must use CopyCompatibleValue (not raw FProperty::CopyCompleteValue) when types may
		// differ, since CopyCompleteValue is a strict, size-based memcpy.
		UE_INTERNAL UE_API bool ArePropertiesBindingCompatible(const FProperty* FromBag, const FProperty* ToAction);

		// Copies the value at FromAddr (typed as FromProp) into ToAddr (typed as ToProp), applying
		// a narrowing/widening conversion when the types differ but binding compatibility allows it.
		// Supported pairs match ArePropertiesBindingCompatible:
		//   * exact-type match  -> ToProp->CopyCompleteValue(ToAddr, FromAddr),
		//   * FObjectPropertyBase widening of the same kind -> CopyCompleteValue (pointer copy is type-stable),
		//   * a hard object reference into a soft one -> the object read through the source and stored
		//     through the destination, which keeps its path,
		//   * a hard object reference into an interface -> the object stored with its interface address,
		//   * FFloatProperty <-> FDoubleProperty -> read via the source's typed getter, cast, write
		//     via the destination's typed setter.
		// Returns false if the property pair isn't supported, a fixed-size array on either side among them, since
		// CopyCompleteValue copies ArrayDim elements. Centralises the conversion semantics so
		// the runtime overlay and the editor's bind-time seed apply identical rules.
		UE_INTERNAL UE_API bool CopyCompatibleValue(const FProperty* FromProp, const void* FromAddr, const FProperty* ToProp, void* ToAddr);

		// Copies into ToAddr, typed as ToProp, the value of the parameter named ParamName in the first of Context's stores,
		// most specific first, that holds one ArePropertiesBindingCompatible lets drive ToProp, converted as
		// CopyCompatibleValue converts it. The runtime read of a binding, on a top-level property and on one nested in a
		// UStruct alike (see FSubsonicEventActionBase::ResolveParameter). Returns false, leaving ToAddr as it was, when no
		// store holds one.
		UE_INTERNAL UE_API bool CopyBoundParameter(const FExecutorContext& Context, FName ParamName, const FProperty& ToProp, void* ToAddr);

		// Whether DataType is a TSoftObjectPtr, which IsPropertyCompatibleWithType matches to a soft object property.
		template <typename DataType>
		struct TIsSoftObjectPtr
		{
			static constexpr bool Value = false;
		};

		template <typename ObjectType>
		struct TIsSoftObjectPtr<TSoftObjectPtr<ObjectType>>
		{
			static constexpr bool Value = true;
		};

		// Compile-time type compatibility check used by FSubsonicEventActionBase::GetParameter and
		// ResolveParameter to verify a runtime FProperty matches a requested template DataType. Mirrors
		// the SetValue dispatch in FSubsonicParameterStore plus the object-subclass fallback from
		// ArePropertiesBindingCompatible:
		//   * fundamental types (bool/uint8/int32/int64/float/double/FName/FString) match exactly,
		//     and bool additionally requires a native bool rather than a bitfield,
		//   * TObjectPtr<T> / T* match an FObjectProperty whose PropertyClass IsChildOf T,
		//   * TSoftObjectPtr<T> matches an FSoftObjectProperty, not a soft class one, whose PropertyClass
		//     IsChildOf T,
		//   * USTRUCT T matches an FStructProperty whose Struct == T::StaticStruct(),
		//   * a fixed-size array property (ArrayDim above 1) matches no DataType, since its memory holds
		//     several values,
		//   * unsupported DataTypes fail at compile time via static_assert.
		// This check is the gate for GetParameter's direct pointer return -- by contract a `const T*`
		// must point into actual T-typed memory, so cross-width matches (e.g. FFloatProperty against
		// DataType=double) are rejected here. ResolveParameter applies it to the property's own memory
		// only, and reads a bound parameter through CopyBoundParameter, which converts.
		template <typename DataType>
		bool IsPropertyCompatibleWithType(const FProperty* Property)
		{
			if (!Property || Property->ArrayDim != 1)
			{
				return false;
			}

			if constexpr (std::is_same_v<DataType, bool>)
			{
				// A bitfield FBoolProperty's value address is the byte holding the bit rather than a
				// bool object, so only a native bool can be read back through a `const bool*`.
				const FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property);
				return BoolProperty != nullptr && BoolProperty->IsNativeBool();
			}
			else if constexpr (std::is_same_v<DataType, uint8>)
			{
				return CastField<FByteProperty>(Property) != nullptr;
			}
			else if constexpr (std::is_same_v<DataType, int32>)
			{
				return CastField<FIntProperty>(Property) != nullptr;
			}
			else if constexpr (std::is_same_v<DataType, int64>)
			{
				return CastField<FInt64Property>(Property) != nullptr;
			}
			else if constexpr (std::is_same_v<DataType, float>)
			{
				return CastField<FFloatProperty>(Property) != nullptr;
			}
			else if constexpr (std::is_same_v<DataType, double>)
			{
				return CastField<FDoubleProperty>(Property) != nullptr;
			}
			else if constexpr (std::is_same_v<DataType, FName>)
			{
				return CastField<FNameProperty>(Property) != nullptr;
			}
			else if constexpr (std::is_same_v<DataType, FString>)
			{
				return CastField<FStrProperty>(Property) != nullptr;
			}
			else if constexpr (TIsTObjectPtr<DataType>::Value)
			{
				using ElementType = typename DataType::ElementType;
				const FObjectProperty* ObjectProp = CastField<FObjectProperty>(Property);
				return ObjectProp != nullptr
					&& ObjectProp->PropertyClass != nullptr
					&& ObjectProp->PropertyClass->IsChildOf(ElementType::StaticClass());
			}
			else if constexpr (std::is_pointer_v<DataType>
				&& std::is_base_of_v<UObject, std::remove_pointer_t<DataType>>)
			{
				using ElementType = std::remove_pointer_t<DataType>;
				const FObjectProperty* ObjectProp = CastField<FObjectProperty>(Property);
				return ObjectProp != nullptr
					&& ObjectProp->PropertyClass != nullptr
					&& ObjectProp->PropertyClass->IsChildOf(ElementType::StaticClass());
			}
			else if constexpr (TIsSoftObjectPtr<DataType>::Value)
			{
				using ElementType = typename DataType::ElementType;
				const FSoftObjectProperty* SoftObjectProp = CastField<FSoftObjectProperty>(Property);
				return SoftObjectProp != nullptr
					&& !SoftObjectProp->IsA<FSoftClassProperty>()
					&& SoftObjectProp->PropertyClass != nullptr
					&& SoftObjectProp->PropertyClass->IsChildOf(ElementType::StaticClass());
			}
			else if constexpr (requires { DataType::StaticStruct(); })
			{
				const FStructProperty* StructProp = CastField<FStructProperty>(Property);
				return StructProp != nullptr && StructProp->Struct == DataType::StaticStruct();
			}
			else
			{
				static_assert(sizeof(DataType) == 0,
					"IsPropertyCompatibleWithType: unsupported DataType. Supported: bool, uint8, int32, int64, "
					"float, double, FName, FString, TObjectPtr<T>, T* (T derived from UObject), TSoftObjectPtr<T>, and USTRUCT types.");
				return false;
			}
		}

		// Result of resolving a property name against a reflected container. Property is the
		// FProperty whose type determines compatibility; ValueAddress is the field's memory
		// (already at the value offset). Both fields are null when no match was found.
		struct FResolvedActionProperty
		{
			const FProperty* Property = nullptr;
			const void* ValueAddress = nullptr;
		};

		// Joins the given FName segments with '.' separators into a single FName suitable
		// for ResolvePropertyByPath / FSubsonicEventActionBase::GetParameter. Empty input
		// returns NAME_None; a single segment is returned unchanged.
		// Intended use: cache the result in a callsite-local static so the joined name is
		// interned once and subsequent lookups are direct.
		UE_INTERNAL UE_API FName MakePathName(TConstArrayView<FName> Segments);

		// Resolves a property by an explicit path against an arbitrary reflected container, and is the
		// only supported resolver for a binding path.
		//
		// Segments are separated by '.', and each names a UPROPERTY at the current container. A
		// non-final segment must be an FStructProperty, into which the walk descends. A "[N]" suffix
		// requires an FArrayProperty and a bounds-checked index, and the walk continues into that
		// element, unwrapping an FInstancedStruct element to its concrete struct. A non-final segment
		// landing on an FInstancedPropertyBag makes the next segment a bag entry lookup, which
		// continues into the entry's struct value memory when segments remain.
		//
		// A name carrying no '.' or "[N]" resolves only against the top-level owning struct -- no
		// depth-first search, no bag descent -- so every path reaches exactly one location.
		//
		// Examples:
		//   "Volume"                          -> direct UPROPERTY on the owning struct.
		//   "Context.Sound"                   -> Sound UPROPERTY on the FGeneratorSourceContext field.
		//   "Context.SourceParameters.Volume" -> Volume bag entry inside the SourceParameters bag.
		//   "Bag.Velocity.X"                  -> X field of the FVector bag entry "Velocity".
		//   "Modifiers[0].Sound"              -> Sound on that element alone, not all elements.
		//
		// Resolving a path any other way is not merely a shortcut. A resolver treating a whole path as
		// one literal name cannot see a '.' or "[N]", so every path-shaped binding reads as
		// unresolvable, and the staleness pass then prunes valid bindings -- silently, since load prunes
		// without a dialog.
		UE_INTERNAL UE_API FResolvedActionProperty ResolvePropertyByPath(const void* ContainerPtr, const UScriptStruct* OwningStruct, FName PropertyName);

		// The depth of a binding path, its count of '.' and '[', so a path is deeper than each that holds it: "A.B[2].C"
		// is 3, and "A.B[2]", "A.B" and "A" are 2, 1 and 0. Bindings apply outermost first, so the one nearest a value
		// sets it (see FSubsonicEventActionBase::ResolveParameter and SeedBindings).
		inline int32 GetPathDepth(FStringView Path)
		{
			int32 Depth = 0;
			for (const TCHAR Char : Path)
			{
				Depth += (Char == TEXT('.') || Char == TEXT('[')) ? 1 : 0;
			}
			return Depth;
		}

#if WITH_EDITOR
		// Response returned by OnStaleBindingsDetected to indicate whether to remove all stale
		// bindings (proceeding with the parameter structural change), revert the change, or rebind
		// stale bindings to a renamed parameter (where applicable).
		enum class EStaleBindingResponse : uint8
		{
			RemoveBindings,
			Revert,
			Rebind
		};

		// Represents minimal information required to locate a stale binding entry.
		struct FStalePropertyHandle
		{
			// Action containing stale binding.
			FActionHandle Action;

			// Name of property on action that is stale
			FName Property;
		};

		// Map of stale parameter name to action pointing to stale property
		using FStaleBindingsMap = TMap<FName, TArray<FStalePropertyHandle>>;

		// Whether PropertyPath on Action resolves to a member of a handle type (see SubsonicDataStoreHandle.h).
		UE_INTERNAL UE_API bool IsAudioHandleSlotPath(const FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, FName PropertyPath);

		// Fired when a structural parameter change (type or name change) creates stale editor bindings.
		DECLARE_MULTICAST_DELEGATE_TwoParams(FOnStaleBindingsDetected, const FStaleBindingsMap&, EStaleBindingResponse&);

		// The key a cook moves a binding to when the binding's parameter is a constant the cook strips, an
		// event's own Private parameter (see FSubsonicEvent::MakeCookedCopy): "<Constant>", which no
		// parameter can be named, as a property bag refuses '<' and '>'. A binding under it reads nothing at
		// runtime, so the value seeding copied in plays, a nested one included (see
		// FSubsonicEventActionBase::ResolveParameter), and its path still counts as bound, so a binding on
		// what holds it supplies everything but that value.
		UE_INTERNAL UE_API FName GetConstantBindingName();

		// Event's own parameter of ParamName that a binding on the property Target reads, whatever its access:
		// the event's parameter of the name if it can drive Target, else null, which leaves the binding to
		// the collection's levels (see FindBindingSource).
		UE_INTERNAL UE_API const FPropertyBagPropertyDesc* FindEventBindingSource(const FSubsonicEvent& Event, FName ParamName, const FProperty& Target);

		// The parameter a binding of ParamName on the property Target reads in an action of Event. The
		// event's own parameter of the name comes first, whatever its access, when it can drive Target (see
		// FindEventBindingSource); the runtime reads past one that cannot. One a cook keeps (see
		// FSubsonicParameterStore::IsKeptByCook) the runtime reads with each execution. One a cook strips is
		// a constant: seeding copies its value into Target, a cook re-keys the binding under
		// GetConstantBindingName, and the editor's read stops at it (see FExecutorContext::FindBoundParameter),
		// so no collection parameter of its name replaces it. The collection's levels follow, its own
		// parameters and then each ancestor's, leftmost first, read as a cooked build reads them, which has
		// only the entries a cook keeps, Public parameters and audio handles: the first of the name is the one
		// if it can drive Target. One that cannot ends the search, and no runtime read drives Target, as a
		// cooked build folds the levels into one bag that keeps only the first such entry of a name. With no
		// kept entry of the name a runtime read drives Target with, the nearest parameter of the levels that a
		// cook strips and that can drive Target, in the same order, is the source: seeding copies its value into
		// Target, and no runtime read replaces it, as a cooked build strips it and the editor's read passes over
		// it. Event may be null. Store and Desc are null when neither can drive Target, which leaves such a
		// binding stale.
		struct FBindingSource
		{
			const FSubsonicParameterStore* Store = nullptr;
			const FPropertyBagPropertyDesc* Desc = nullptr;
			bool bIsEventParameter = false;
		};
		UE_INTERNAL UE_API FBindingSource FindBindingSource(const FSubsonicEventCollectionDefinition& Definition, const FSubsonicEvent* Event, FName ParamName, const FProperty& Target);

		// Copies into each value Action, an ActionStruct of Event, binds the value of the parameter its
		// binding reads (see FindBindingSource), outermost first, as ResolveParameter overlays them, so a
		// value inside a bound struct ends with its own binding's value. Passes over a NoBinding value, a
		// path that no longer resolves and a binding no parameter can drive.
		UE_INTERNAL UE_API void SeedBindings(const FSubsonicEventCollectionDefinition& Definition, const FSubsonicEvent* Event, FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct);

		// For a stale parameter name, finds a likely rename candidate in the current bags: the
		// collection's, then the event's own while StaleEntries all belong to one event. The candidate
		// is the one parameter of its bag that no binding anywhere in the collection already
		// references and whose type can drive every action property StaleEntries names, and every
		// stale binding must read it under its name (see FindBindingSource): a collection parameter
		// that an event's own of its name comes before is none, and neither is an event's parameter
		// of a name the collection's bag also offers, as the two cannot be told apart. StaleEntries is what
		// FindStaleBindings collected for OldParamName, and supplies those properties, each path
		// resolved as ResolvePropertyByPath resolves it, nested and array-element paths included, so a
		// set whose entries resolve to no reflected property yields no candidate at all.
		// Returns NAME_None if no unique candidate is found.
		UE_INTERNAL UE_API FName FindRenameCandidate(const FSubsonicEventCollectionDefinition& Definition, FName OldParamName, const TArray<FStalePropertyHandle>& StaleEntries);

		// Returns a map of parameter name to the stale binding entries referencing that name. A binding
		// is stale when its path no longer resolves, or when no parameter of its name can drive it as a
		// cooked build reads them (see FindBindingSource), so a binding to an inherited parameter is not
		// flagged.
		UE_INTERNAL UE_API TMap<FName, TArray<FStalePropertyHandle>> FindStaleBindings(const FSubsonicEventCollectionDefinition& Definition, const FCollectionHandle& ParentHandle);

		// Prompts the user to handle stale bindings caused by a parameter rename or removal.
		// Detects rename candidates and shows either a 3-option (rename/remove/revert) or 2-option
		// (remove/revert) dialog. Sets OutResponse accordingly. Reserved for a collection's own
		// structural parameter edit. Undo, load, and any cross-collection cascade prune silently
		// instead, because no user gesture drives those.
		UE_INTERNAL UE_API void PromptForStaleBindings(const FSubsonicEventCollectionDefinition& Definition, const FStaleBindingsMap& StaleBindings, EStaleBindingResponse& OutResponse);
#endif // WITH_EDITOR
	} // namespace BindingUtils
} // namespace UE::Subsonic::Core

#undef UE_API // SUBSONICCORE_API
