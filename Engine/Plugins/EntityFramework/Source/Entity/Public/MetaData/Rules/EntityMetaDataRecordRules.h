// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Templates/Function.h"
#include "UObject/NameTypes.h"

class FProperty;
class UClass;
class UObject;

#if WITH_EDITORONLY_DATA

/**
 * Record rules: which properties each component type records (RegisterComponentRecordRules), the checks that the rules still fit the
 * component types (RegisterRecordValidation, in EntityMetaDataRecordValidations.h), and the lookups between a record key, a Verse name and a
 * property (GetVerseNameOfRecordKey, FindPropertyByVerseName).
 */
namespace UE::EntityMetaData::Rules
{

/**
 * Which properties an override record holds for the components of one class and the subobjects under them.
 *
 * When: registered by the component type (RegisterComponentRecordRules); the nearest registered ancestor class's rules apply
 * (FindComponentRecordRulesClass).
 *
 * Why: the record holds only what readers need; a property not recorded costs nothing to save and cannot go stale.
 *
 * Example, with the component classes mesh_component and transform_component:
 *   - a mesh_component: the component's material slot fields, the sources of the visualization mapping and the visibility; on a material
 *     wrapper subobject, the properties that reach the wrapper's material instance (what the mesh readers need);
 *   - a transform_component: the local transform only (the origin is not recorded).
 */
struct FComponentRecordRules
{
	/**
	 * Whether a property of Object (the component, or a subobject under it) is recorded. One that is not is neither written nor, when it
	 * references an instanced subobject, descended into.
	 */
	TFunction<bool(const UObject& Object, const FProperty& Property)> ShouldRecord;

	/**
	 * Optional: properties that are intentionally recorded despite lacking CPF_Edit (e.g. verse::mesh_component::Mesh, which producers
	 * write on plain mesh_component instances rather than users editing it directly in Details). Checked by ValidateGeneratedStruct.
	 */
	TFunction<bool(const UObject& Object, const FProperty& Property)> AllowNonEditable;
};

/**
 * Makes the record rules for components of a class: which properties of the component and its instanced subobjects the component's node in
 * the entity's record holds.
 *
 * When: called with a class default object, never a component instance.
 *
 * Why: the generated structs are made per class from the rules. So the rules cannot depend on an instance, and a rule reading the object it
 * is passed sees the class defaults.
 */
using FComponentRecordRulesFactory = TFunction<FComponentRecordRules(const UObject& Component)>;

/**
 * One registration of record rules (RegisterComponentRecordRules), to unregister them with (UnregisterComponentRecordRules). A
 * default-constructed handle names no registration.
 */
struct FComponentRecordRulesHandle
{
	/** The registration's number, never reused; 0: none. */
	uint32 Id = 0;

	bool IsValid() const
	{
		return Id != 0;
	}
};

/**
 * Declares what the entity record holds for components of a class and every class deriving from it; the nearest registered ancestor wins.
 *
 * Why: a component type registers its rules once, at startup, and writes no metadata code of its own; ContributeEntityMetaData records every
 * component of an entity with its class's rules.
 *
 * Edge cases:
 *   - a component whose class has no rules is still listed in its entity's record, with its class, so a reader always knows which
 *     components an entity has; only its overridden values are left out;
 *   - rules registered again for a class that already has rules are ignored, with a warning when generated structs exist;
 *   - rules registered while entity metadata is in use (IsMetaDataInUse) apply only once entity metadata is released: until then
 *     FindComponentRecordRulesClass does not find them, the revision (GetComponentRecordRulesRevision) stays, and the generated structs
 *     are kept, so a reader in progress sees one set of rules; the returned handle is valid at once;
 *   - the rules stay registered until UnregisterComponentRecordRules is called with the returned handle; a component type registering its
 *     rules for the whole session ignores the handle.
 *
 * What a rule must not record yet (the record does not handle it; each has a @todo_sg_metadata where the code meets it):
 *   - an array of subobjects whose field name and element name together reach the FName length limit (NAME_SIZE, 1024 characters for the
 *     segment "Field[Element]"): a generated struct names an element's field after its segment, so such a level reads not representable
 *     (CaptureSubObjects, in EntityMetaDataCaptureComponentLevel.cpp) and has no generated struct (GetGeneratedStruct). A path of several
 *     segments has no length limit (FEntityMetaDataRecordPath is never one name);
 *   - a Verse field whose own name ends in "__Internal" and that is not an accessor's backing property: its record key reads as the accessor
 *     of the shorter name (GetVerseNameOfRecordKey);
 *   - an array of subobjects: a null element in a list the level saves reads representable, though loading may put a new object there
 *     (DecideSubObject, in EntityMetaDataCaptureComponentLevel.cpp);
 *   - an array of subobjects with ExperimentalOverridableLogic (element by element operations): the level reads not representable whenever
 *     the list has an operation (CaptureSubObjects);
 *   - a single object field of a class with dynamic subobject instancing, with no instanced flag and a null class default: the level reads
 *     not representable when it holds a subobject there (CaptureSubObjects);
 *   - a single subobject field whose archetype field is empty, filled by code with a transient subobject: it reads as empty
 *     (DecideSubObject).
 *
 * @param InGetComponentClass  Resolved when used rather than at registration, because Verse classes are bound after static
 *                           initialization. Called on every lookup (FindComponentRecordRulesClass), so it must be cheap.
 */
ENTITY_API FComponentRecordRulesHandle RegisterComponentRecordRules(TFunction<const UClass*()> InGetComponentClass, FComponentRecordRulesFactory InMakeRules);

/**
 * Removes the rules one RegisterComponentRecordRules call registered (InHandle). Components of the class are then recorded with the rules
 * of the nearest registered ancestor left, or none.
 *
 * Why: temporary rules (a test) must not stay for the session. Every lookup (FindComponentRecordRulesClass) resolves the class of every
 * registered entry, so each entry left behind slows every later save.
 *
 * Edge cases:
 *   - an invalid or already unregistered handle: nothing happens;
 *   - unregistered while entity metadata is in use (IsMetaDataInUse): the rules stay registered, and FindComponentRecordRulesClass keeps
 *     finding them, until entity metadata is released. Then the rules are removed, the revision (GetComponentRecordRulesRevision) moves on
 *     and the generated structs are dropped, as for a registration. A reader in progress keeps the rules its types were made under.
 */
ENTITY_API void UnregisterComponentRecordRules(FComponentRecordRulesHandle InHandle);

/**
 * The class whose registered rules apply to InComponentClass: the nearest registered ancestor, itself included.
 *
 * Results:
 *   - null when no class's rules apply;
 *   - OutMakeRules, when not null, receives that class's rules factory.
 *
 * Edge cases: *OutMakeRules points into the registry:
 *   - it stays valid while other rules are registered or unregistered, until its own rules are removed;
 *   - its own rules are never removed while entity metadata is in use (UnregisterComponentRecordRules);
 *   - a caller outside a use scope calls it at once rather than keeping it.
 *
 * Example: capsule_mesh_component, deriving from mesh_component, with rules registered for mesh_component only: returns mesh_component
 * (the nearest registered ancestor).
 */
ENTITY_API const UClass* FindComponentRecordRulesClass(const UClass& InComponentClass, const FComponentRecordRulesFactory** OutMakeRules = nullptr);

/** Every class with registered record rules, as resolved now. */
ENTITY_API TArray<const UClass*> GetComponentRecordRulesClasses();

/**
 * The revision of the registered rules.
 *
 * When it moves on:
 *   - every RegisterComponentRecordRules;
 *   - every UnregisterComponentRecordRules that removes rules;
 *   - Tests::Hooks::NotifyComponentRecordRulesChanged.
 * Those three calls also drop the generated structs, when any exist, so a type already made for a class gets the fields of the class's new
 * rules.
 *
 * Why: what is derived from the rules, such as the properties a class records, is valid for one revision, and rules can be registered or
 * unregistered after the first records were read (a module loaded later, a test).
 *
 * Edge cases:
 *   - while entity metadata is in use, those calls wait until it is released: a reader in progress keeps the types it made under the
 *     previous rules.
 */
ENTITY_API uint32 GetComponentRecordRulesRevision();

/**
 * The Verse name a record key stands for: unmangled, and without the storage suffix of a Verse accessor's backing property.
 *
 * Example: the key of a Verse accessor's backing property, "<mangled public name>__Internal", stands for the accessor's Verse name (the
 * public name, unmangled, without "__Internal"); any other key for its own unmangled Verse name.
 *
 * The inverse of FindPropertyByVerseName: for a property P of a class C, FindPropertyByVerseName(C, GetVerseNameOfRecordKey(P's name)) is
 * P, for a plain property as for an accessor's backing property (checked for every recorded property by the record validations).
 *
 * Edge case: an accessor implementing an interface member keeps its interface-qualified name encoded here, where VerseMaterialReflection's
 * GetAccessorStoragePublicName decodes it and drops the qualifier.
 */
ENTITY_API FName GetVerseNameOfRecordKey(FName InKey);

/**
 * The property of InClass (or a super class) declared in Verse as InVerseName, or null; cached per class.
 *
 * Why: a Verse `var` is reflected under a mangled name, so FindPropertyByName on the declared name misses it. A property declared in C++
 * is found by its own name.
 *
 * Order: the property of that name declared in C++, then a Verse property of that name, then a Verse accessor's backing property of
 * that name (GetVerseNameOfRecordKey): a plain property wins over an accessor of the same Verse name.
 */
ENTITY_API FProperty* FindPropertyByVerseName(const UClass& InClass, FName InVerseName);

/**
 * Map key functions for Verse names held as FName, compared case-sensitively.
 *
 * Why: a Verse name is case sensitive (a class may declare both Color and color, reflected under two mangled names), while FName's == and
 * its map hash ignore case. The hash stays FName's, the same for every casing; Matches tells the casings apart, which works because the
 * editor keeps each name's case (this code is editor-only).
 *
 * @todo_sg_metadata a Verse name type whose == and hash are case-sensitive, used through the rules, the mappings and the readers.
 */
template <typename ValueType>
struct TVerseNameKeyFuncs : TDefaultMapKeyFuncs<FName, ValueType, /*bInAllowDuplicateKeys*/ false>
{
	static bool Matches(FName A, FName B)
	{
		return A.IsEqual(B, ENameCase::CaseSensitive);
	}
};

} // namespace UE::EntityMetaData::Rules

#endif // WITH_EDITORONLY_DATA
