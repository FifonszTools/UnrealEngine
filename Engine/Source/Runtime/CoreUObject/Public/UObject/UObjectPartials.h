// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/ObjectMacros.h"
#include "UObject/UObjectGlobals.h"

#define UE_API COREUOBJECT_API

struct FAppendToClassSchemaContext;
class FArchive;
class FAssetRegistryTagsContext;
class FDataValidationContext;
class FLifetimeProperty;
class FObjectPreSaveContext;
class ITargetPlatform;
struct FPropertyChangedEvent;
namespace UE::Cook { enum class ECookEvent : uint32; class FCookEventContext; }

namespace UE::CoreUObject::Private
{

////////////////////////////////////////////////////////////////////////////////////////////////////

// Function pointer types for partial lifecycle
using FPartialConstructorFunc = void(void* PartialMemory, const FObjectInitializer& ObjectInitializer);
using FPartialCreateDefaultSubobjectsFunc = void(void* PartialMemory, const FObjectInitializer& ObjectInitializer);
using FPartialPostInitPropertiesFunc = void(void* PartialMemory);
using FPartialPostLoadFunc = void(void* PartialMemory);
using FPartialDestructorFunc = void(void* PartialMemory);
using FPartialBeginDestroyFunc = void(void* PartialMemory);
using FPartialGetLifetimeReplicatedPropsFunc = void(void* PartialMemory, TArray<FLifetimeProperty>& OutLifetimeProps);

// Function pointer types for the hooks that the owner calls through UE::CoreUObject::Partials
using FPartialSerializeFunc = void(void* PartialMemory, FArchive& Ar);
using FPartialPreSaveFunc = void(void* PartialMemory, FObjectPreSaveContext SaveContext);
using FPartialGetAssetRegistryTagsFunc = void(void* PartialMemory, FAssetRegistryTagsContext Context);
using FPartialIsReadyFunc = bool(void* PartialMemory);
#if WITH_EDITOR
using FPartialTargetPlatformFunc = void(void* PartialMemory, const ITargetPlatform* TargetPlatform);
using FPartialIsCachedCookedPlatformDataLoadedFunc = bool(void* PartialMemory, const ITargetPlatform* TargetPlatform);
using FPartialNoArgumentsFunc = void(void* PartialMemory);
using FPartialOnCookEventFunc = void(void* PartialMemory, UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext);
using FPartialPostEditChangePropertyFunc = void(void* PartialMemory, FPropertyChangedEvent& PropertyChangedEvent);
using FPartialPreEditChangeFunc = void(void* PartialMemory, FProperty* PropertyAboutToChange);
using FPartialIsDataValidFunc = EDataValidationResult(void* PartialMemory, FDataValidationContext& Context);
#endif
#if WITH_EDITORONLY_DATA
using FPartialAppendToClassSchemaFunc = void(FAppendToClassSchemaContext& Context); // Static, called without an object
using FPartialDeclareConstructClassesFunc = void(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass); // Static, called without an object
#endif

////////////////////////////////////////////////////////////////////////////////////////////////////

// Partial registration node (intrusive linked list). This is on purpose not in namespace in order to keep codegen files small (less text)
struct FPartialClass
{
	const TCHAR* Name = nullptr;
	int32 Size = 0;
	int32 Alignment = 0;

#if UE_WITH_CONSTINIT_UOBJECT
	UE::CodeGen::ConstInit::TCompiledInObjectPtr<UClass> Class = nullptr; // Can be in another module, fixed up in non-monolithic builds
	FProperty* FirstProperty = nullptr;
	UField* FirstChild = nullptr;
	UField* EndChild = nullptr; // This is the first field _after_ the fields owned by this partial
#else
	UClass* (*Class)(ETypeConstructPhase) = nullptr;
	const UECodeGen_Private::FPropertyParamsBase* const* Properties = nullptr;
	int32 NumProperties = 0;

	UFunction* (**FunctionConstructors)(ETypeConstructPhase) = nullptr;  // Array of function construction function pointers (for UFunction creation)
	int32 NumFunctions = 0;
	const void* NativeFunctions = nullptr;  // Array of FClassNativeFunction (for native binding registration). Events without a native implementation have none
	int32 NumNativeFunctions = 0;
#endif

	// Interfaces implemented by the partial struct. Offsets are relative to the start of the partial
#if UE_WITH_CONSTINIT_UOBJECT
	UE::CodeGen::ConstInit::FClassImplementedInterface* Interfaces = nullptr; // Not const since the class pointers are fixed up in non-monolithic builds
#else
	const UECodeGen_Private::FImplementedInterfaceParams* Interfaces = nullptr;
#endif
	int32 NumInterfaces = 0;

	int32* PartialOffsetPtr = nullptr; // Pointer to the native partial struct's static PartialOffset member (for fast access when calling GetPartial<Type>())

	// Set instead of PartialOffsetPtr when the partial overrides a partial in another module, since the address of that member is not a constant
	// in non-monolithic builds. PartialOffsetPtr is then assigned from it when the class is constructed
	int32* (*GetPartialOffsetPtr)() = nullptr;

	// The partial derives from a partial of a base class and is constructed in its place in objects of the owner class.
	// It shares the base partial's memory and PartialOffset member, so it can't add data members of its own.
	bool bOverridesBasePartial = false;

	FPartialConstructorFunc* Constructor = nullptr;
	FPartialCreateDefaultSubobjectsFunc* CreateDefaultSubobjects = nullptr; // Null for partials that don't declare CreateDefaultSubobjects
	FPartialPostInitPropertiesFunc* PostInitProperties = nullptr; // Null for partials that don't declare PostInitProperties
	FPartialPostLoadFunc* PostLoad = nullptr; // Null for partials that don't declare PostLoad
	FPartialBeginDestroyFunc* BeginDestroy = nullptr;
	FPartialDestructorFunc* Destructor = nullptr; // Null for trivially destructible partials
	FPartialGetLifetimeReplicatedPropsFunc* GetLifetimeReplicatedProps = nullptr;

	// Called only when the owner forwards its virtual to its partials, see UE::CoreUObject::Partials. Null for partials that don't declare the function
	FPartialSerializeFunc* Serialize = nullptr;
	FPartialPreSaveFunc* PreSave = nullptr;
	FPartialGetAssetRegistryTagsFunc* GetAssetRegistryTags = nullptr;
	FPartialIsReadyFunc* IsReadyForFinishDestroy = nullptr;
#if WITH_EDITOR
	FPartialTargetPlatformFunc* BeginCacheForCookedPlatformData = nullptr;
	FPartialIsCachedCookedPlatformDataLoadedFunc* IsCachedCookedPlatformDataLoaded = nullptr;
	FPartialTargetPlatformFunc* ClearCachedCookedPlatformData = nullptr;
	FPartialNoArgumentsFunc* ClearAllCachedCookedPlatformData = nullptr;
	FPartialNoArgumentsFunc* WillNeverCacheCookedPlatformDataAgain = nullptr;
	FPartialOnCookEventFunc* OnCookEvent = nullptr;
	FPartialPostEditChangePropertyFunc* PostEditChangeProperty = nullptr;
	FPartialPreEditChangeFunc* PreEditChange = nullptr; // The overload taking the changing property
	FPartialNoArgumentsFunc* PostEditUndo = nullptr; // The overload without a transaction annotation
	FPartialIsDataValidFunc* IsDataValid = nullptr;
#endif
#if WITH_EDITORONLY_DATA
	FPartialAppendToClassSchemaFunc* AppendToClassSchema = nullptr;
	FPartialDeclareConstructClassesFunc* DeclareConstructClasses = nullptr;
#endif

	// Runtime-assigned offset from start of partial region (in bytes)
	// This is the offset from NativePropertiesSize to the start of this partial
	mutable int32 PartialOffset = MAX_int32;

	// Runtime-assigned base class partial that this partial is constructed in place of (when bOverridesBasePartial is set)
	FPartialClass* OverriddenPartial = nullptr;

	// Runtime-assigned when a partial of a subclass overrides this partial, so objects of that subclass construct the override instead
	mutable bool bIsOverridden = false;

	// Intrusive linked list - next partial for the same class
	FPartialClass* NextPartial = nullptr;

	// Runtime-assigned when the class is laid out: the partials of the class that don't override a base partial, in order of their names,
	// which is the order UE::CoreUObject::Partials calls them in. FirstPartialByName is the same on every partial of the class
	FPartialClass* FirstPartialByName = nullptr;
	FPartialClass* NextPartialByName = nullptr;

	// This call will link in the partial into the class (sorted by alignment/name)
	void LinkToClass(UClass& PartialClass);

	// A reload registers unchanged partials again for classes that are already constructed with them. Takes over the layout of the
	// partial linked to the class under the same name and returns true, or returns false if there's none
	bool RelinkUnchanged(const UClass& PartialClass);
};

////////////////////////////////////////////////////////////////////////////////////////////////////

// The partials of an object are constructed before the constructors of its class, like members of the class would be. The other lifecycle
// steps run as if the partials were a subclass of its class: right after the owner on the way up (PostInitProperties, PostLoad) and right
// before it on the way down (BeginDestroy, destruction). Partials of base classes are constructed first and torn down last.
// Callers check Class.HasPartials() first so that classes without partials don't pay for the call, the functions don't check it again.

// Runs the constructors of the partials from the UObject constructor, before the constructors of the classes derived from UObject.
// The owner is only constructed as far as UObject, so anything that reads the owner's own state belongs in the partial's PostInitProperties.
// Partials must not create default subobjects in their constructors (fatal outside shipping), they create them in CreateDefaultSubobjects
// Does not do anything with properties added by the partials as those are in the list owned by the extended class
void ConstructPartials(const UClass& Class, UObject* Obj, const FObjectInitializer& ObjectInitializer);
// Calls CreateDefaultSubobjects of the partials, base classes first, once the owner's constructors have run and before its properties are
// initialized from its archetype. The owner is fully constructed, so a subobject's PostInitProperties can read it, and the subobjects are
// initialized and instanced exactly like the ones the owner's constructors create. The owner's constructors don't see them yet
void CreateDefaultSubobjectsPartials(const UClass& Class, UObject* Obj, const FObjectInitializer& ObjectInitializer);
// Calls PostInitProperties of the partials after the owner's PostInitProperties
void PostInitPropertiesPartials(const UClass& Class, UObject* Obj);
// Calls PostLoad of the partials after the owner's PostLoad
void PostLoadPartials(const UClass& Class, UObject* Obj);
// Calls BeginDestroy of the partials before the owner's BeginDestroy
void BeginDestroyPartials(const UClass& Class, UObject* Obj);
// UNIMPLEMENTED: FinishDestroy. The owner forwards IsReadyForFinishDestroy, see UE::CoreUObject::Partials
void DestructPartials(const UClass& Class, UObject* Obj);
void CallPartialsGetLifetimeReplicatedProps(const UClass& Class, UObject* Obj, TArray<FLifetimeProperty>& OutLifetimeProps);

// Append the interfaces implemented by the class's own partials to Class.Interfaces, offset by the partial location.
// Must run after the partials have been laid out and before anything looks up functions on the class.
void AddPartialInterfaces(UClass& Class);

////////////////////////////////////////////////////////////////////////////////////////////////////

} // UE::CoreUObject::Private

// The runtime doesn't call the functions below on partials by itself, since only the owner knows where their part belongs,
// e.g. in the middle of its own serialized data. The owner overrides the virtual and calls the function of the same name here at that point,
// passing its own class: Partials::Serialize(*StaticClass(), *this, Ar). That calls the function on each partial of that class that declares it,
// without naming the partial types, so the owner can be in a module below its partials.
// Only the partials of the class passed in are called, not those of its subclasses, which forward from their own overrides. A partial of a
// subclass that overrides one of them is called in its place, so it takes part where the class of the partial it overrides forwards.
// The partials are called in order of their names, not of their layout, since alignments can differ between the editor that cooks and the
// game that loads. Serialize reads and writes in that order,
// so a partial whose module only some targets have must only serialize data that only those targets read, e.g. editor-only data.
// A class without partials, or whose partials don't declare the function, does nothing.
namespace UE::CoreUObject::Partials
{

UE_API void Serialize(const UClass& Class, UObject& Object, FArchive& Ar);
UE_API void PreSave(const UClass& Class, UObject& Object, FObjectPreSaveContext SaveContext);
UE_API void GetAssetRegistryTags(const UClass& Class, const UObject& Object, FAssetRegistryTagsContext Context);
// Calls every partial, and returns true when all of them returned true
UE_API bool IsReadyForFinishDestroy(const UClass& Class, UObject& Object);

#if WITH_EDITOR
UE_API void BeginCacheForCookedPlatformData(const UClass& Class, UObject& Object, const ITargetPlatform* TargetPlatform);
// Calls every partial, and returns true when all of them returned true
UE_API bool IsCachedCookedPlatformDataLoaded(const UClass& Class, UObject& Object, const ITargetPlatform* TargetPlatform);
UE_API void ClearCachedCookedPlatformData(const UClass& Class, UObject& Object, const ITargetPlatform* TargetPlatform);
UE_API void ClearAllCachedCookedPlatformData(const UClass& Class, UObject& Object);
UE_API void WillNeverCacheCookedPlatformDataAgain(const UClass& Class, UObject& Object);
UE_API void OnCookEvent(const UClass& Class, UObject& Object, UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext);
UE_API void PostEditChangeProperty(const UClass& Class, UObject& Object, FPropertyChangedEvent& PropertyChangedEvent);
// The overload of PreEditChange taking the changing property, which UObject's overload taking the property chain calls
UE_API void PreEditChange(const UClass& Class, UObject& Object, FProperty* PropertyAboutToChange);
// The overload of PostEditUndo without a transaction annotation. UObject's overload taking one calls UObject::PostEditUndo() directly, not the
// owner's override, so an owner that overrides the overload taking an annotation forwards from it too
UE_API void PostEditUndo(const UClass& Class, UObject& Object);
// Combines the results of the partials with CombineDataValidationResults. NotValidated when no partial declares IsDataValid
UE_API EDataValidationResult IsDataValid(const UClass& Class, const UObject& Object, FDataValidationContext& Context);
#endif

#if WITH_EDITORONLY_DATA
// The owner's static AppendToClassSchema forwards with its own class, there is no object. Calls the static AppendToClassSchema of the class's
// partials, then of the partials it declares to override partials of its base classes, each only if the partial declares it itself.
// The base classes' AppendToClassSchema, which the owner's calls through Super, calls the partials that are overridden
UE_API void AppendToClassSchema(const UClass& Class, FAppendToClassSchemaContext& Context);
// The owner's static DeclareConstructClasses forwards with its own class, like AppendToClassSchema. A partial that creates default subobjects
// in CreateDefaultSubobjects declares their classes here, since the owner's module may not be able to name them
UE_API void DeclareConstructClasses(const UClass& Class, TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass);
#endif

} // UE::CoreUObject::Partials

#undef UE_API