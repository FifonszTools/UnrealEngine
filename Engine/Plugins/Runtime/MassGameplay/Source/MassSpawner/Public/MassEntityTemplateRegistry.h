// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/Object.h"
#include "Mass/Debugger.h"
#include "Mass/ProcessingTypes.h"
#include "Mass/ModuleUnloadTypes.h"
#include "MassEntityTemplate.h"
#include "MassTranslator.h"
#include "MassEntityTemplateRegistry.generated.h"

#define ENSURE_SUPPORTED_TRAIT_OPERATION() ensureMsgf(bBuildInProgress == false, TEXT("This method is not expected to be called as "\
	"part of trait's BuildTemplate call. Traits are not supposed to add elements based on other traits due to arbitrary trait ordering."));

class UWorld;
class UMassEntityTraitBase;
enum ENetMode : int;

USTRUCT()
struct FMassMissingTraitMessage
{
	GENERATED_BODY()

#if WITH_EDITORONLY_DATA
	explicit FMassMissingTraitMessage(const UMassEntityTraitBase* InRequestingTrait = nullptr, const UStruct* InMissingType = nullptr
		, const UMassEntityTraitBase* InRemovedByTrait = nullptr
		, EProcessorExecutionFlags InTargetFlags = EProcessorExecutionFlags::None)
		: RequestingTrait(InRequestingTrait), MissingType(InMissingType), RemovedByTrait(InRemovedByTrait), TargetFlags(InTargetFlags)
	{}

	const UMassEntityTraitBase* RequestingTrait = nullptr;
	const UStruct* MissingType = nullptr;
	// if set indicates that the missing type has been explicitly removed by given trait.
	const UMassEntityTraitBase* RemovedByTrait = nullptr;
	/** Execution target the reporting build was validating; None outside per-target validation. */
	EProcessorExecutionFlags TargetFlags = EProcessorExecutionFlags::None;
#endif // WITH_EDITORONLY_DATA
};

USTRUCT()
struct FMassDuplicateElementsMessage
{
	GENERATED_BODY()
#if WITH_EDITORONLY_DATA
	const UMassEntityTraitBase* DuplicatingTrait = nullptr;
	const UMassEntityTraitBase* OriginalTrait = nullptr;
	const UStruct* Element = nullptr;
	/** Execution target the reporting build was validating; None outside per-target validation. */
	EProcessorExecutionFlags TargetFlags = EProcessorExecutionFlags::None;
#endif // WITH_EDITORONLY_DATA
};

/** Two traits added differing values of one const or mutable shared fragment type to a single template build. The first value is kept. */
USTRUCT()
struct FMassConflictingSharedFragmentMessage
{
	GENERATED_BODY()
#if WITH_EDITORONLY_DATA
	const UMassEntityTraitBase* OriginalTrait = nullptr;
	const UMassEntityTraitBase* ConflictingTrait = nullptr;
	const UStruct* Element = nullptr;
	/** Execution target the reporting build was validating; None outside per-target validation. */
	EProcessorExecutionFlags TargetFlags = EProcessorExecutionFlags::None;
#endif // WITH_EDITORONLY_DATA
};

/**
 * A trait's ValidateTemplate returned false. Broadcast under UE::Mass::Debug::TraitFailedValidation; Context is the trait,
 * so a listener reading the event as FMassGenericDebugEvent keeps working.
 */
USTRUCT()
struct FMassTraitValidationFailedMessage : public FMassGenericDebugEvent
{
	GENERATED_BODY()
	explicit FMassTraitValidationFailedMessage(const UObject* InTrait = nullptr
		, EProcessorExecutionFlags InTargetFlags = EProcessorExecutionFlags::None)
		: FMassGenericDebugEvent(InTrait)
#if WITH_EDITORONLY_DATA
		, TargetFlags(InTargetFlags)
#endif // WITH_EDITORONLY_DATA
	{
	}

#if WITH_EDITORONLY_DATA
	/** Execution target the reporting build was validating; None outside per-target validation. */
	EProcessorExecutionFlags TargetFlags = EProcessorExecutionFlags::None;
#endif // WITH_EDITORONLY_DATA
};

/** What a template build is for. Decides whether traits may mutate world state and which world answers they get. Default is Runtime. */
enum class EMassTemplateBuildPurpose : uint8
{
	/** The template will spawn entities: traits register with subsystems and read the real world. */
	Runtime,
	/**
	 * Authoring-time validation of a config: same composition as Runtime, no subsystem registration
	 * (shared fragment values are still created in the build world's entity manager).
	 * Built once per execution target (BuildFromTraits' ExecutionFlagsOverride),
	 * or once with the build world's own answers when no target is selected.
	 */
	Validation,
	/** Trait-repository element listing: no usable world, every conditional element is added. */
	Inspection,

	Default = Runtime,
};

#if WITH_EDITORONLY_DATA
namespace UE::Mass::Debug
{
	extern MASSSPAWNER_API const FName TraitFailedValidation;
	extern MASSSPAWNER_API const FName TraitIgnored;
	extern MASSSPAWNER_API const FName TraitOverridden;
}
#endif // WITH_EDITORONLY_DATA

enum class EFragmentInitialization : uint8
{
	DefaultInitializer,
	NoInitializer
};

struct FMassEntityTemplateBuildContext
{
	MASSSPAWNER_API explicit FMassEntityTemplateBuildContext(FMassEntityTemplateData& InTemplate
		, FMassEntityTemplateID InTemplateID = FMassEntityTemplateID());

	void SetTemplateName(const FString& Name)
	{
		TemplateData.SetTemplateName(Name);
	}

	//----------------------------------------------------------------------//
	// Fragments 
	//----------------------------------------------------------------------//
	template<typename T>
	T& AddFragment_GetRef()
	{
		TypeAdded(T::StaticStruct());
		return TemplateData.AddFragment_GetRef<T>();
	}

	template<typename T>
	void AddFragment()
	{
		TypeAdded(T::StaticStruct());
		TemplateData.AddFragment<T>();
	}

	void AddFragment(FConstStructView InFragment)
	{ 
		checkf(InFragment.GetScriptStruct(), TEXT("Expecting a valid fragment type"));
		TypeAdded(InFragment.GetScriptStruct());
		TemplateData.AddFragment(InFragment);
	}

	template<typename T>
	void AddTag()
	{
		// Tags can be added by multiple traits, so they do not follow the same rules as fragments
		TemplateData.AddTag<T>();
		TypeAdded(T::StaticStruct());
	}

	void AddTag(TNotNull<const UScriptStruct*> TagType)
	{
		// Tags can be added by multiple traits, so they do not follow the same rules as fragments
		TemplateData.AddTag(TagType);
		TypeAdded(TagType);
	}

	UE_DEPRECATED(5.8, "Use overload taking TNotNull")
	void AddTag(const UScriptStruct& TagType)
	{
		AddTag(&TagType);
	}

	template<typename T>
	void AddChunkFragment()
	{
		TypeAdded(T::StaticStruct());
		TemplateData.AddChunkFragment<T>();
	}

	/**
	 * Adds a const shared fragment value. A second value of an already added type is a configuration conflict: the first
	 * value is kept, the conflict is logged and reported by ValidateBuildContext as an error. A value whose contents compare
	 * equal (UScriptStruct::CompareScriptStruct) is kept once; the second trait is still reported as adding a duplicate element.
	 */
	MASSSPAWNER_API void AddConstSharedFragment(const FConstSharedStruct& InSharedFragment);

	/**
	 * Adds a shared fragment instance. A second instance of an already added type is a configuration conflict, compared by
	 * instance rather than by contents since mutable shared fragments can hold unreflected state: the first instance is kept,
	 * the conflict is logged and reported by ValidateBuildContext as an error. The same instance again is kept once.
	 */
	MASSSPAWNER_API void AddSharedFragment(const FSharedStruct& InSharedFragment);

	/**
	 * Replaces an existing const shared fragment with a new value of the same type.
	 * The fragment type must already have been added by a previous trait via AddConstSharedFragment.
	 * Intended for "last trait" manipulation patterns where a trait needs to override
	 * const shared fragment values set by earlier traits.
	 * @see FMassArchetypeSharedFragmentValues::ReplaceSharedFragments
	 */
	void ReplaceConstSharedFragment(const FConstSharedStruct& InSharedFragment)
	{
		checkf(InSharedFragment.GetScriptStruct(), TEXT("Expecting a valid shared fragment type"));
		TArray<FConstSharedStruct, TInlineAllocator<1>> Replacements;
		Replacements.Add(InSharedFragment);
		TemplateData.ReplaceConstSharedFragment(MakeArrayView(Replacements));
	}

	/** Read an existing const shared fragment value from the template.
	 *  Returns nullptr if the type hasn't been added yet. */
	template<UE::Mass::CConstSharedFragment T>
	const T* GetConstSharedFragment() const
	{
		const FConstSharedStruct* Found = TemplateData.GetSharedFragmentValues().GetConstSharedFragments()
			.FindByPredicate(FStructTypeEqualOperator(T::StaticStruct()));
		return (Found && Found->IsValid()) ? &Found->Get<const T>() : nullptr;
	}

	/**
	 * Removes given tag from collected data. More precisely: it will store the information and apply upon template creation (an optimization). 
	 * WARNING: use with caution and only in cases where you know for certain what the given tag does and which processors rely on it.
	 *		Using this functionality makes most sense for removing tags that specifically mean that entities having it are to be
	 *		processed by a given processor.
	 */
	void RemoveTag(TNotNull<const UScriptStruct*> TagType)
	{
		checkf(UE::Mass::IsA<FMassTag>(TagType), TEXT("Given struct doesn't represent a valid mass tag type. Make sure to inherit from FMassTag or one of its child-types."));
		RemovedTypes.Add({TagType
#if WITH_EDITORONLY_DATA
			, TraitsData.Last().Trait
#endif // WITH_EDITORONLY_DATA
		});
	}

	UE_DEPRECATED(5.8, "Use overload taking TNotNull")
	void RemoveTag(const UScriptStruct& TagType)
	{
		RemoveTag(&TagType);
	}

	template<typename T>
	void RemoveTag()
	{
		RemoveTag(T::StaticStruct());
	}

	template<typename T>
	T* GetFragment()
	{
		return TemplateData.GetMutableFragment<T>();
	}

	template<typename T>
	bool HasFragment() const
	{
		ENSURE_SUPPORTED_TRAIT_OPERATION();
		return TemplateData.HasFragment<T>();
	}
	
	bool HasFragment(TNotNull<const UScriptStruct*> ScriptStruct) const
	{
		ENSURE_SUPPORTED_TRAIT_OPERATION();
		return TemplateData.HasFragment(ScriptStruct);
	}

	UE_DEPRECATED(5.8, "Use overload taking TNotNull")
	void HasFragment(const UScriptStruct& ScriptStruct)
	{
		HasFragment(&ScriptStruct);
	}

	template<typename T>
	bool HasTag() const
	{
		return TemplateData.HasTag<T>();
	}

	template<typename T>
	bool HasChunkFragment() const
	{
		ENSURE_SUPPORTED_TRAIT_OPERATION();
		return TemplateData.HasChunkFragment<T>();
	}

	template<typename T>
	bool HasSharedFragment() const
	{
		ENSURE_SUPPORTED_TRAIT_OPERATION();
		return TemplateData.HasSharedFragment<T>();
	}

	bool HasSharedFragment(TNotNull<const UScriptStruct*> ScriptStruct) const
	{
		ENSURE_SUPPORTED_TRAIT_OPERATION();
		return TemplateData.HasSharedFragment(ScriptStruct);
	}

	UE_DEPRECATED(5.8, "Use overload taking TNotNull")
	void HasSharedFragment(const UScriptStruct& ScriptStruct)
	{
		HasSharedFragment(&ScriptStruct);
	}

	template<typename T>
	bool HasConstSharedFragment() const
	{
		ENSURE_SUPPORTED_TRAIT_OPERATION();
		return TemplateData.HasConstSharedFragment<T>();
	}

	bool HasConstSharedFragment(TNotNull<const UScriptStruct*> ScriptStruct) const
	{
		ENSURE_SUPPORTED_TRAIT_OPERATION();
		return TemplateData.HasConstSharedFragment(ScriptStruct);
	}

	UE_DEPRECATED(5.8, "Use overload taking TNotNull")
	void HasConstSharedFragment(const UScriptStruct& ScriptStruct)
	{
		HasConstSharedFragment(&ScriptStruct);
	}

	//----------------------------------------------------------------------//
	// Translators
	//----------------------------------------------------------------------//
	template<typename T>
	void AddTranslator()
	{
		TypeAdded(T::StaticClass());
		TemplateData.GetMutableTags() += GetDefault<T>()->GetRequiredTags();
	}

	//----------------------------------------------------------------------//
	// Dependencies
	//----------------------------------------------------------------------//
	template<typename T>
	void RequireFragment()
	{
		static_assert(UE::Mass::CTag<T> == false, "Given struct type is a valid fragment type.");
		AddDependency(T::StaticStruct());
	}

	template<typename T>
	void RequireTag()
	{
		static_assert(UE::Mass::CTag<T>, "Given struct type is not a valid tag type.");
		AddDependency(T::StaticStruct());
	}

	void AddDependency(const UStruct* Dependency)
	{
		TraitsData.Last().TypesRequired.Add(Dependency);
	}

	//----------------------------------------------------------------------//
	// Template access
	//----------------------------------------------------------------------//
	FMassEntityTemplateID GetTemplateID() const { return TemplateID; }
	/** @see FMassEntityTemplateData::GetMutableObjectFragmentInitializers for what an initializer may capture. */
	TArray<FMassEntityTemplateData::FObjectFragmentInitializerFunction>& GetMutableObjectFragmentInitializers() { return TemplateData.GetMutableObjectFragmentInitializers(); }

	//----------------------------------------------------------------------//
	// Build methods
	//----------------------------------------------------------------------//

	/** Error, warning and note counts of one build's validation. */
	struct FValidationCounts
	{
		int32 Errors = 0;
		int32 Warnings = 0;
		int32 Infos = 0;

		FValidationCounts& operator+=(const FValidationCounts& Other)
		{
			Errors += Other.Errors;
			Warnings += Other.Warnings;
			Infos += Other.Infos;
			return *this;
		}
	};

	/**
	 * Builds context from a list of traits
	 * @param Traits is the list of all the traits to build an entity
	 * @param World owning the MassEntitySubsystem for which the entity template is built
	 * @param ExecutionFlagsOverride when not None, the execution target the template is built for instead of the one derived
	 *		from World. Only the single-world targets are accepted: Standalone, Server, Client and Client | Server.
	 * @param OutValidationCounts when given, receives the build's validation counts
	 * @return true if there were no validation errors
	 */
	MASSSPAWNER_API bool BuildFromTraits(TConstArrayView<UMassEntityTraitBase*> Traits, const UWorld& World
		, EProcessorExecutionFlags ExecutionFlagsOverride = EProcessorExecutionFlags::None, FValidationCounts* OutValidationCounts = nullptr);

	/** @return what the template built through this context is for. */
	EMassTemplateBuildPurpose GetBuildPurpose() const
	{
		return BuildPurpose;
	}

	/**
	 * Whether the built template will spawn entities. Gate every subsystem registration on this: a Validation or Inspection
	 * build must register nothing with any subsystem. Shared fragment values are the exception, created in the build world's
	 * entity manager by every build.
	 */
	bool IsBuildingForRuntime() const
	{
		return BuildPurpose == EMassTemplateBuildPurpose::Runtime;
	}

	/**
	 * Net mode the template is built for. With an ExecutionFlagsOverride given to BuildFromTraits: the net mode those flags
	 * describe. Without one: the build world's net mode. Use instead of UWorld::IsNetMode in BuildTemplate and
	 * ValidateTemplate so validation can target modes the build world is not in.
	 */
	ENetMode GetTargetNetMode() const
	{
		return TargetNetMode;
	}

	/** Whether GetTargetNetMode() is Mode. */
	bool IsTargetNetMode(const ENetMode Mode) const
	{
		return TargetNetMode == Mode;
	}

	/**
	 * Execution flags the template is built for. With an ExecutionFlagsOverride given to BuildFromTraits: that override.
	 * Without one: UE::Mass::Utils::DetermineProcessorExecutionFlags for the build world (EditorWorld for a non-game editor world).
	 */
	EProcessorExecutionFlags GetTargetExecutionFlags() const
	{
		return TargetExecutionFlags;
	}

	/** Only supported before the context is first used, like EnableDataInvestigationMode. */
	void SetBuildPurpose(const EMassTemplateBuildPurpose InPurpose)
	{
		checkf(TemplateData.IsEmpty()
			, TEXT("Setting FMassEntityTemplateBuildContext's build purpose is only supported before the context is first used."));
		BuildPurpose = InPurpose;
#if WITH_EDITORONLY_DATA
		bIsInspectingData = (InPurpose == EMassTemplateBuildPurpose::Inspection);
#endif // WITH_EDITORONLY_DATA
	}

	/** 
	 * The method that allows to distinguish between regular context use (using traits to build templates) and 
	 * the "data investigation" mode (used for debugging and authoring purposes). Utilize this function to 
	 * avoid UWorld-specific operations (like getting subsystems). This method should also be used when a trait 
	 * contains conditional logic - in that case it's required for the trait to add all the types that are potentially
	 * added at runtime (even if seemingly conflicting information will be added). 
	 * 
	 * @return whether this context is in data inspection mode.
	 */
#if WITH_EDITORONLY_DATA
	bool IsInspectingData() const
	{
		return bIsInspectingData;
	}
#else
	constexpr bool IsInspectingData() const
	{
		return false;
	}
#endif

#if WITH_EDITORONLY_DATA
	void EnableDataInvestigationMode()
	{
		SetBuildPurpose(EMassTemplateBuildPurpose::Inspection);
	}
#endif // WITH_EDITORONLY_DATA

	void RegisterOverriddenTrait(TNotNull<UMassEntityTraitBase*> Trait)
	{
		OverriddenTraits.Add(Trait);
	}

protected:

	/**
	 * Validate the build context for fragment trait ownership and trait fragment missing dependency
	 * @param World owning the MassEntitySubsystem for which the entity template is validated against
	 * @param OutCounts receives the error, warning and note counts
	 * @return true if there were no validation errors
	 */
	bool ValidateBuildContext(const UWorld& World, FValidationCounts& OutCounts);

	void TypeAdded(TNotNull<const UStruct*> Type)
	{
		checkf(TraitsData.Num(), TEXT("Adding elements to the build context before BuildFromTraits or SetTraitBeingProcessed was called is unsupported"));
		TraitsData.Last().TypesAdded.Add(Type);
	}

	UE_DEPRECATED(5.8, "Use overload taking TNotNull")
	void TypeAdded(const UScriptStruct& Type)
	{
		TypeAdded(&Type);
	}

	/** Logs a differing value of the already added FragmentType from the trait being processed and records it for ValidateBuildContext. */
	void ReportConflictingSharedFragment(const UScriptStruct* FragmentType, const TCHAR* FragmentKind);

	/**
	 * Return true if the given trait can be used. The function fails, and the trait is reported as ignored, when the very same
	 * trait instance has already been processed by this build. Instances of one trait class are resolved before the build by
	 * FMassEntityConfig::GetCombinedTraits: a later instance overrides an earlier one, and instances with disjoint
	 * ValidTargetConfig are both kept.
	 * Note that it's ok for Trait to be nullptr to indicate the subsequent additions to the build context are procedural
	 * in nature and are not associated with any traits. In that case it's ok to have multiple SetTraitBeingProcessed(nullptr)
	 * calls.
	 */
	MASSSPAWNER_API bool SetTraitBeingProcessed(const UMassEntityTraitBase* Trait);

	void ResetBuildTimeData()
	{
		TraitsData.Reset();
		TraitsProcessed.Reset();
		IgnoredTraits.Reset();
		RemovedTypes.Reset();
		ConflictingSharedFragments.Reset();
		bBuildInProgress = false;
	}

	/** Name of the execution target for log lines, empty when not building for a validation target. */
	FString GetTargetLogPrefix() const;

	struct FTraitData
	{
		const UMassEntityTraitBase* Trait = nullptr;
		TArray<const UStruct*> TypesAdded;
		TArray<const UStruct*> TypesRequired;
	};
	TArray<FTraitData> TraitsData;
	TSet<const UMassEntityTraitBase*> TraitsProcessed;
	TSet<const UMassEntityTraitBase*> IgnoredTraits;
	TSet<const UMassEntityTraitBase*> OverriddenTraits;

	/** Build-scoped raw pointers, like FTraitData's: cleared at the end of BuildFromTraits, otherwise kept until the context is destroyed. */
	struct FConflictingSharedFragment
	{
		const UStruct* Type = nullptr;
		const UMassEntityTraitBase* OriginalTrait = nullptr;
		const UMassEntityTraitBase* ConflictingTrait = nullptr;
	};
	/** Differing values of an already added const or mutable shared fragment type, in the order the Add*SharedFragment calls saw them. */
	TArray<FConflictingSharedFragment> ConflictingSharedFragments;

	EMassTemplateBuildPurpose BuildPurpose = EMassTemplateBuildPurpose::Default;
	/**
	 * A build that does not go through BuildFromTraits (the trait repository's inspection build) sees NM_Standalone, set by the
	 * constructor, and Standalone.
	 */
	ENetMode TargetNetMode;
	EProcessorExecutionFlags TargetExecutionFlags = EProcessorExecutionFlags::Standalone;
	/**
	 * The target a Validation build was given through ExecutionFlagsOverride; None for every other build, including an unfiltered validation run.
	 * Stamped on diagnostics.
	 */
	EProcessorExecutionFlags ValidationTargetFlags = EProcessorExecutionFlags::None;

	struct FRemovedType
	{
		const UStruct* TypeRemoved = nullptr;
#if WITH_EDITOR
		const UMassEntityTraitBase* Remover = nullptr;
#endif // WITH_EDITOR
		bool operator==(const FRemovedType& Other) const
		{
			return TypeRemoved == Other.TypeRemoved;
		}
	};
	/**
	 * These tags will be removed from the resulting entity template
	 * @see RemoveTag for more details
	 */
	TArray<FRemovedType> RemovedTypes;

	bool bBuildInProgress = false;

	FMassEntityTemplateData& TemplateData;
	FMassEntityTemplateID TemplateID;

#if WITH_EDITORONLY_DATA
private:
	/**
	 * This being set to `true` indicates that the context is being used to gather information, not to create actual
	 * entity templates.
	 */
	bool bIsInspectingData = false;
#endif // WITH_EDITORONLY_DATA
};

/** 
 * Represents a repository storing all the FMassEntityTemplate that have been created and registered as part of FMassEntityConfig
 * processing or via custom code (like we do in InstancedActors plugin).
 * Takes part in module-unload sweeps as a manifest participant, dropping templates of unloading element types (see
 * DropTemplatesOfUnloadingTypes); the participant is registered by Initialize and released by ShutDown or destruction.
 */
struct FMassEntityTemplateRegistry
{
	// @todo consider TFunction instead
	DECLARE_DELEGATE_ThreeParams(FStructToTemplateBuilderDelegate, const UWorld* /*World*/, const FConstStructView /*InStructInstance*/, FMassEntityTemplateBuildContext& /*BuildContext*/);

	MASSSPAWNER_API explicit FMassEntityTemplateRegistry(UObject* InOwner = nullptr);

	MASSSPAWNER_API ~FMassEntityTemplateRegistry();

	/** The unload participant's callback binds this instance, so a copy's destructor would unregister the original's participant. */
	UE_NONCOPYABLE(FMassEntityTemplateRegistry);

	/** Initializes and stores the EntityManager the templates will be associated with.
	 *  Needs to be called before any template operations.
	 *  Note that the function will only let users set the EntityManager once.
	 *  Once it's set the subsequent calls will have no effect.
	 *  If attempting to set a different EntityManager an ensure will trigger.
	 *  Game thread only. */
	MASSSPAWNER_API void Initialize(const TSharedPtr<FMassEntityManager>& InEntityManager);

	MASSSPAWNER_API void ShutDown();

	MASSSPAWNER_API UWorld* GetWorld() const;

	static MASSSPAWNER_API FStructToTemplateBuilderDelegate& FindOrAdd(const UScriptStruct& DataType);

	/** Removes all the cached template instances */
	MASSSPAWNER_API void DebugReset();

	MASSSPAWNER_API const TSharedRef<FMassEntityTemplate>* FindTemplateFromTemplateID(FMassEntityTemplateID TemplateID) const;

	/**
	 * Adds a template based on TemplateData.
	 * Game thread only.
	 */
	MASSSPAWNER_API const TSharedRef<FMassEntityTemplate>& FindOrAddTemplate(FMassEntityTemplateID TemplateID, FMassEntityTemplateData&& TemplateData);

	MASSSPAWNER_API void DestroyTemplate(FMassEntityTemplateID TemplateID);

	FMassEntityManager& GetEntityManagerChecked() { check(EntityManager); return *EntityManager; }

protected:
	/**
	 * Registers this registry as a manifest unload participant (DropTemplatesOfUnloadingTypes) unless
	 * UnloadParticipantHandle is already current; Initialize and FindOrAddTemplate's add path re-attempt through this call.
	 * Game thread only, like every entry point that reaches it.
	 */
	MASSSPAWNER_API void RegisterUnloadParticipant();

	/**
	 * Drops every hosted template whose composition carries an element type of an unloading package, so an ID-keyed
	 * lookup misses instead of handing out a template built on invalidated types.
	 * Template copies held outside the registry are the holders' problem and are not reached.
	 * Not detected: a template whose ObjectInitializers came from a dying module while its composition holds only
	 * surviving types - the initializer closures carry no provenance to match against.
	 */
	void DropTemplatesOfUnloadingTypes(const UE::Mass::FModuleUnloadContext& Context);

	static MASSSPAWNER_API TMap<const UScriptStruct*, FStructToTemplateBuilderDelegate> StructBasedBuilders;

	TMap<FMassEntityTemplateID, TSharedRef<FMassEntityTemplate>> TemplateIDToTemplateMap;

	UE::Mass::FModuleUnloadParticipantHandle UnloadParticipantHandle;

	/** 
	 * EntityManager the hosted templates are associated with. Storing instead of fetching at runtime to ensure all 
	 *	templates are tied to the same EntityManager
	 */
	TSharedPtr<FMassEntityManager> EntityManager;

	TWeakObjectPtr<UObject> Owner;
};

#undef ENSURE_SUPPORTED_TRAIT_OPERATION
