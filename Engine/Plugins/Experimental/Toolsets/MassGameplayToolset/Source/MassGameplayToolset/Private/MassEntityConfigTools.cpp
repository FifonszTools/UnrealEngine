// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityConfigTools.h"

#include "Algo/Find.h"
#include "Editor.h"
#include "Engine/World.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Mass/Debugger.h"
#include "MassAgentComponent.h"
#include "MassEntityConfigAsset.h"
#include "MassEntityTemplateRegistry.h"
#include "MassEntityTraitBase.h"
#include "MassTraitRepository.h"
#include "MassWorldUtils.h"
#include "Misc/OutputDevice.h"
#include "Misc/ScopeExit.h"
#include "ScopedTransaction.h"
#include "UObject/UnrealType.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MassEntityConfigTools)

#define LOCTEXT_NAMESPACE "MassGameplayToolset"

namespace UE::Mass::Toolset::Private
{
	// Whether a template build reports missing elements, ignored and overridden traits as debug events (see
	// FMassEntityTemplateBuildContext::ValidateBuildContext); otherwise they reach a script only through the log
	constexpr bool bBuildReportsDebugEvents = WITH_UNREAL_DEVELOPER_TOOLS && WITH_EDITORONLY_DATA && WITH_MASSENTITY_DEBUG;

	// The trait targets the Details panel lists for Valid Target Config; the other EProcessorExecutionFlags values are hidden combinations
	constexpr EProcessorExecutionFlags TraitTargets[] = { EProcessorExecutionFlags::Standalone, EProcessorExecutionFlags::Server,
		EProcessorExecutionFlags::Client, EProcessorExecutionFlags::Editor, EProcessorExecutionFlags::EditorWorld };

	const FStructProperty* GetAgentComponentEntityConfigProperty()
	{
		static const FStructProperty* Property = FindFProperty<FStructProperty>(UMassAgentComponent::StaticClass(), TEXT("EntityConfig"));
		check(Property);
		return Property;
	}

	// The entity config Config holds: a config asset's own, or the one a Mass agent component embeds. Raises and returns null for anything else.
	FMassEntityConfig* GetEntityConfigOrRaise(UObject* Config, const TCHAR* FunctionName)
	{
		if (Config == nullptr)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("%s: Config is null. Pass a Mass entity config asset or a Mass agent component."), FunctionName));
			return nullptr;
		}
		if (UMassEntityConfigAsset* Asset = Cast<UMassEntityConfigAsset>(Config))
		{
			return &Asset->GetMutableConfig();
		}
		if (UMassAgentComponent* Component = Cast<UMassAgentComponent>(Config))
		{
			return GetAgentComponentEntityConfigProperty()->ContainerPtrToValuePtr<FMassEntityConfig>(Component);
		}
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("%s: %s is not a Mass entity config asset or a Mass agent component."), FunctionName, *GetPathNameSafe(Config)));
		return nullptr;
	}

	bool ValidateTraitClassOrRaise(const UClass* TraitClass, const TCHAR* FunctionName)
	{
		if (TraitClass == nullptr)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("%s: TraitClass is null. Pass a concrete UMassEntityTraitBase subclass."), FunctionName));
			return false;
		}

		if (TraitClass->HasAnyClassFlags(CLASS_Abstract))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("%s: TraitClass '%s' is abstract. Pass a concrete UMassEntityTraitBase subclass."),
				FunctionName, *TraitClass->GetName()));
			return false;
		}

		return true;
	}

	bool ValidateNoPieSessionOrRaise(const TCHAR* FunctionName)
	{
		if (!GEditor || !GEditor->IsPlayingSessionInEditor())
		{
			return true;
		}

		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("%s: not supported while a PIE session is active."), FunctionName));
		return false;
	}

	/**
	 * Records an edit of an entity config for undo. When the scope ends, a Mass agent component's embedded config gets a
	 * new template identity, as UMassAgentComponent::PostEditChangeProperty gives it after a Details panel edit, so a
	 * template cached for the old composition isn't reused, and a registered component is re-registered so its Mass
	 * entity is created from the new composition. The component isn't sent the property change itself: that can rerun
	 * its actor's construction scripts and replace a component they created, along with the traits handed back.
	 * A config asset is only recorded, as its own trait functions and its Details panel do.
	 */
	class FScopedEntityConfigEdit
	{
	public:
		FScopedEntityConfigEdit(UObject& ConfigOwner, const FText& Description)
			: Transaction(Description)
			, AgentComponent(Cast<UMassAgentComponent>(&ConfigOwner))
		{
			ConfigOwner.Modify();
		}

		~FScopedEntityConfigEdit()
		{
			if (AgentComponent)
			{
				GetAgentComponentEntityConfigProperty()->ContainerPtrToValuePtr<FMassEntityConfig>(AgentComponent)->ForceRegenerateGUID();
				if (AgentComponent->IsRegistered())
				{
					AgentComponent->ReregisterComponent();
				}
			}
		}

	private:
		FScopedTransaction Transaction;
		UMassAgentComponent* AgentComponent = nullptr;
	};

	/** The text ValidateConfig and GetConfigValidationMessages give a missing required element. */
	FString DescribeMissingElement(const FMassMissingTraitMessage& Missing)
	{
		FString Line = FString::Printf(TEXT("%s: missing required element %s"),
			*GetNameSafe(Missing.RequestingTrait), *GetNameSafe(Missing.MissingType));
		if (Missing.RemovedByTrait != nullptr)
		{
			Line += FString::Printf(TEXT(" (removed by %s)"), *GetNameSafe(Missing.RemovedByTrait));
		}
		else if (Missing.MissingType != nullptr)
		{
			const TConstArrayView<FName> Providers = UE::Mass::Editor::GetTraitsNameAddingElements(Missing.MissingType->GetFName());
			if (Providers.Num() > 0)
			{
				TArray<FString> ProviderNames;
				ProviderNames.Reserve(Providers.Num());
				for (const FName Provider : Providers)
				{
					ProviderNames.Add(Provider.ToString());
				}
				Line += FString::Printf(TEXT(" - provided by: %s"), *FString::Join(ProviderNames, TEXT(", ")));
			}
		}
		return Line;
	}

	/** The text ValidateConfig and GetConfigValidationMessages give two traits adding different values of one shared fragment type. */
	FString DescribeConflictingSharedFragment(const FMassConflictingSharedFragmentMessage& Conflict)
	{
		return FString::Printf(TEXT("%s: shared fragment %s already added by %s with a different value"),
			*GetNameSafe(Conflict.ConflictingTrait), *GetNameSafe(Conflict.Element), *GetNameSafe(Conflict.OriginalTrait));
	}

	/** The execution targets of FMassEntityConfig::ValidateEntityTemplate's per-target builds a message occurred in. */
	using FValidationTargets = TArray<EProcessorExecutionFlags, TInlineAllocator<4>>;

	/** Adds Target to Targets unless it is None, which is the target of the unfiltered run and names no target. */
	void AddValidationTarget(FValidationTargets& Targets, const EProcessorExecutionFlags Target)
	{
		if (Target != EProcessorExecutionFlags::None)
		{
			Targets.AddUnique(Target);
		}
	}

	/** Returns "[Standalone, Client] Text", or Text alone when no target is named. */
	FString PrefixWithValidationTargets(const FValidationTargets& Targets, const FString& Text)
	{
		if (Targets.IsEmpty())
		{
			return Text;
		}
		TArray<FString> TargetNames;
		TargetNames.Reserve(Targets.Num());
		for (const EProcessorExecutionFlags Target : Targets)
		{
			TargetNames.Add(UE::Mass::Utils::GetExecutionTargetDisplayName(Target).ToString());
		}
		return FString::Printf(TEXT("[%s] %s"), *FString::Join(TargetNames, TEXT(", ")), *Text);
	}

	/** A GetConfigValidationMessages message with the targets it occurred in, which prefix its text once every build is done. */
	struct FTargetedValidationMessage
	{
		FMassConfigValidationMessage Message;
		FValidationTargets Targets;
	};

	/** Records a message for Target; a message identical to a recorded one (same severity, text and trait) only adds Target to its targets. */
	void AddTargetedMessage(TArray<FTargetedValidationMessage>& Entries, const EMassConfigValidationSeverity Severity, FString&& Text,
		const UMassEntityTraitBase* Trait, const EProcessorExecutionFlags Target)
	{
		FTargetedValidationMessage* Entry = Entries.FindByPredicate([Severity, &Text, Trait](const FTargetedValidationMessage& Existing)
		{
			return Existing.Message.Severity == Severity && Existing.Message.Trait == Trait && Existing.Message.Message == Text;
		});
		if (Entry == nullptr)
		{
			Entry = &Entries.AddDefaulted_GetRef();
			Entry->Message.Severity = Severity;
			Entry->Message.Message = MoveTemp(Text);
			Entry->Message.Trait = const_cast<UMassEntityTraitBase*>(Trait);
		}
		AddValidationTarget(Entry->Targets, Target);
	}

	EMassConfigValidationSeverity ToValidationSeverity(const EMassConfigValidationSeverity DefaultSeverity, const EMassDebugMessageSeverity SeverityOverride)
	{
		switch (SeverityOverride)
		{
		case EMassDebugMessageSeverity::Error:
			return EMassConfigValidationSeverity::Error;
		case EMassDebugMessageSeverity::Warning:
			return EMassConfigValidationSeverity::Warning;
		case EMassDebugMessageSeverity::Info:
			return EMassConfigValidationSeverity::Info;
		default:
			return DefaultSeverity;
		}
	}

	/**
	 * Collects the errors and warnings the Mass log categories receive during FMassEntityConfig::ValidateEntityTemplate, each
	 * attributed to the target build it was logged in. The build logs each missing element, ignored trait, overridden trait
	 * and shared fragment conflict as well as reporting it as a debug event, so those lines are left to the event handling.
	 */
	class FTemplateBuildLogCapture : public FOutputDevice
	{
	public:
		explicit FTemplateBuildLogCapture(TArray<FTargetedValidationMessage>& InEntries)
			: Entries(InEntries)
		{
		}

		struct FOverrideLine
		{
			FString Text;
			/** Where in the entries the line was logged */
			int32 EntryIndex = 0;
		};

		/** The override log lines, for keeping those whose override was not reported as an event once the build is done. */
		TArray<FOverrideLine> TakeOverrideLines()
		{
			return MoveTemp(OverrideLines);
		}

		/** The target of the build in progress; None before the first build and during an unfiltered one. */
		EProcessorExecutionFlags GetCurrentTarget() const
		{
			return CurrentTarget;
		}

		/** Attributes the lines logged from now on to Target's build. */
		void SetCurrentTarget(const EProcessorExecutionFlags Target)
		{
			CurrentTarget = Target;
		}

		// Receive each line on the thread that logs it, during the build, rather than later from the primary logging thread.
		// Serialize ignores every thread but the game thread, which runs the build.
		virtual bool CanBeUsedOnMultipleThreads() const override
		{
			return true;
		}

		virtual void Serialize(const TCHAR* Text, ELogVerbosity::Type Verbosity, const FName& Category) override
		{
			if (!IsInGameThread())
			{
				return;
			}

			FStringView Line(Text);

			// The Mass categories the trait builds log to (LogMass, LogMassSpawner, LogMassRepresentation,
			// LogMetaHumanMassRepresentation, ...). The MassEntity message log category only mirrors the debug events.
			static const FName MessageLogCategory(TEXT("MassEntity"));
			TCHAR CategoryName[NAME_SIZE];
			Category.GetPlainNameString(CategoryName);
			if ((Verbosity & ELogVerbosity::VerbosityMask) > ELogVerbosity::Warning
				|| Category == MessageLogCategory
				|| FCString::Strstr(CategoryName, TEXT("Mass")) == nullptr)
			{
				return;
			}

			if (bBuildReportsDebugEvents)
			{
				if (Line.Contains(TEXT("trait with another instance")))
				{
					// Only the config's own overrides are reported as events; a parent's are only logged
					OverrideLines.Add({ Text, Entries.Num() });
					return;
				}
				for (const TCHAR* ReportedAsEvent : { TEXT("Missing required element of type"),
					TEXT("while this trait instance has already been added."),
					TEXT("with a different value; keeping the first value") })
				{
					if (Line.Contains(ReportedAsEvent))
					{
						return;
					}
				}
			}

			// the template registry prefixes its lines with the target (FMassEntityTemplateBuildContext::GetTargetLogPrefix),
			// which the merged entry's own prefix replaces
			if (CurrentTarget != EProcessorExecutionFlags::None)
			{
				const FString TargetPrefix = FString::Printf(TEXT("[%s] "),
					*UE::Mass::Utils::GetExecutionTargetDisplayName(CurrentTarget).ToString());
				if (Line.StartsWith(TargetPrefix))
				{
					Line.RightChopInline(TargetPrefix.Len());
				}
			}

			const EMassConfigValidationSeverity Severity = (Verbosity & ELogVerbosity::VerbosityMask) <= ELogVerbosity::Error
				? EMassConfigValidationSeverity::Error
				: EMassConfigValidationSeverity::Warning;
			AddTargetedMessage(Entries, Severity, FString(Line), /*Trait=*/nullptr, CurrentTarget);
		}

	private:
		TArray<FTargetedValidationMessage>& Entries;
		EProcessorExecutionFlags CurrentTarget = EProcessorExecutionFlags::None;
		TArray<FOverrideLine> OverrideLines;
	};

	UWorld* GetEditorWorldOrRaise(const TCHAR* FunctionName)
	{
		UWorld* const EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
		if (EditorWorld == nullptr)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("%s: no editor world is available to build the template in."), FunctionName));
		}
		return EditorWorld;
	}
}

TArray<UMassEntityTraitBase*> UMassEntityConfigTools::GetTraits(UObject* Config)
{
	using namespace UE::Mass::Toolset::Private;

	TArray<UMassEntityTraitBase*> Result;
	if (const FMassEntityConfig* EntityConfig = GetEntityConfigOrRaise(Config, TEXT("GetTraits")))
	{
		Result.Append(EntityConfig->GetTraits());
	}
	return Result;
}

TArray<FMassConfigTraitRef> UMassEntityConfigTools::GetCombinedTraits(UObject* Config)
{
	using namespace UE::Mass::Toolset::Private;

	TArray<FMassConfigTraitRef> Result;
	const FMassEntityConfig* EntityConfig = GetEntityConfigOrRaise(Config, TEXT("GetCombinedTraits"));
	if (EntityConfig == nullptr)
	{
		return Result;
	}

	const TArray<FMassEditableTraitInstance> EditableTraits = EntityConfig->GetCombinedEditableTraits();
	Result.Reserve(EditableTraits.Num());
	for (const FMassEditableTraitInstance& Editable : EditableTraits)
	{
		FMassConfigTraitRef Ref;
		Ref.Trait = Editable.Trait;
		Ref.OwningConfig = Editable.OwningConfigAsset;
		Result.Add(Ref);
	}
	return Result;
}

UMassEntityTraitBase* UMassEntityConfigTools::AddTrait(UObject* Config, TSubclassOf<UMassEntityTraitBase> TraitClass)
{
	using namespace UE::Mass::Toolset::Private;

	FMassEntityConfig* EntityConfig = GetEntityConfigOrRaise(Config, TEXT("AddTrait"));
	if (EntityConfig == nullptr || Config == nullptr || !ValidateTraitClassOrRaise(TraitClass, TEXT("AddTrait")) || !ValidateNoPieSessionOrRaise(TEXT("AddTrait")))
	{
		return nullptr;
	}

	if (UMassEntityConfigAsset* Asset = Cast<UMassEntityConfigAsset>(Config))
	{
		return Asset->AddTrait(TraitClass);
	}

	// As UMassEntityConfigAsset::AddTrait does for an asset
	if (UMassEntityTraitBase* ExistingTrait = EntityConfig->FindMutableTrait(TraitClass, /*bExactMatch=*/true))
	{
		return ExistingTrait;
	}
	const FScopedEntityConfigEdit Edit(*Config, LOCTEXT("AddTrait", "Add Mass trait"));
	UMassEntityTraitBase* Trait = NewObject<UMassEntityTraitBase>(Config, TraitClass, NAME_None, RF_Transactional);
	EntityConfig->AddTrait(*Trait);
	return Trait;
}

bool UMassEntityConfigTools::RemoveTrait(UObject* Config, TSubclassOf<UMassEntityTraitBase> TraitClass)
{
	using namespace UE::Mass::Toolset::Private;

	FMassEntityConfig* EntityConfig = GetEntityConfigOrRaise(Config, TEXT("RemoveTrait"));
	if (EntityConfig == nullptr || Config == nullptr || !ValidateTraitClassOrRaise(TraitClass, TEXT("RemoveTrait")) || !ValidateNoPieSessionOrRaise(TEXT("RemoveTrait")))
	{
		return false;
	}

	if (UMassEntityConfigAsset* Asset = Cast<UMassEntityConfigAsset>(Config))
	{
		return Asset->RemoveTrait(TraitClass);
	}

	if (EntityConfig->FindOwnTraitIndex(TraitClass) == INDEX_NONE)
	{
		return false;
	}
	const FScopedEntityConfigEdit Edit(*Config, LOCTEXT("RemoveTrait", "Remove Mass trait"));
	return EntityConfig->RemoveTrait(TraitClass);
}

void UMassEntityConfigTools::SetParentConfig(UObject* Config, UMassEntityConfigAsset* Parent)
{
	using namespace UE::Mass::Toolset::Private;

	FMassEntityConfig* EntityConfig = GetEntityConfigOrRaise(Config, TEXT("SetParentConfig"));
	if (EntityConfig == nullptr || !ValidateNoPieSessionOrRaise(TEXT("SetParentConfig")))
	{
		return;
	}

	if (Parent == nullptr)
	{
		const FScopedEntityConfigEdit Edit(*Config, LOCTEXT("ClearParentConfig", "Clear Mass entity config parent"));
		EntityConfig->ClearParent();
		return;
	}

	// Reject a parent whose own ancestry already reaches Config (or is Config itself) - that cycles.
	for (const UMassEntityConfigAsset* Ancestor = Parent; Ancestor != nullptr; Ancestor = Ancestor->GetConfig().GetParent())
	{
		if (Ancestor == Config)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("SetParentConfig: assigning '%s' as parent of '%s' would form a cycle."),
				*Parent->GetName(), *Config->GetName()));
			return;
		}
	}

	const FScopedEntityConfigEdit Edit(*Config, LOCTEXT("SetParentConfig", "Set Mass entity config parent"));
	EntityConfig->SetParentAsset(*Parent);
}

TArray<FString> UMassEntityConfigTools::ValidateConfig(UObject* Config)
{
	using namespace UE::Mass::Toolset::Private;

	TArray<FString> Problems;
	FMassEntityConfig* EntityConfig = GetEntityConfigOrRaise(Config, TEXT("ValidateConfig"));
	if (EntityConfig == nullptr)
	{
		return Problems;
	}

	UWorld* const EditorWorld = GetEditorWorldOrRaise(TEXT("ValidateConfig"));
	if (EditorWorld == nullptr)
	{
		return Problems;
	}

#if WITH_MASSENTITY_DEBUG && WITH_EDITORONLY_DATA
	// Mass reports per-trait validation detail through FMassDebugger::OnDebugEvent - the same channel
	// the entity-config editor's message log consumes. Subscribing for the duration of the build lets
	// us return structured problems, including trait-specific ValidateTemplate failures that never
	// reach the text log. The events fire synchronously on this (game) thread during the build.
	//
	// Validation builds the template once per execution target (Mass Gameplay settings). A problem is reported once,
	// prefixed with every target it appeared for, e.g. "[Dedicated Server, Client] X: missing required element Y".
	struct FCollectedProblem
	{
		FString Message;
		FValidationTargets Targets;
	};
	TArray<FCollectedProblem> Collected;
	// records Message once and adds TargetFlags to its target list
	auto AddProblem = [&Collected](const EProcessorExecutionFlags TargetFlags, FString&& Message)
	{
		FCollectedProblem* Existing = Collected.FindByPredicate([&Message](const FCollectedProblem& Problem)
			{
				return Problem.Message == Message;
			});
		if (Existing == nullptr)
		{
			Existing = &Collected.Add_GetRef({MoveTemp(Message)});
		}
		AddValidationTarget(Existing->Targets, TargetFlags);
	};
	FDelegateHandle EventHandle = FMassDebugger::OnDebugEvent.AddLambda(
		[&AddProblem](const FName, FConstStructView Payload, EMassDebugMessageSeverity)
		{
			// OnDebugEvent is a thread-safe multicast point. Our build runs synchronously on the game
			// thread, so ignore any unrelated off-thread broadcast - that keeps the by-reference capture
			// of AddProblem, and through it Collected, single-threaded and race-free.
			if (!IsInGameThread())
			{
				return;
			}

			if (const FMassMissingTraitMessage* Missing = Payload.GetPtr<const FMassMissingTraitMessage>())
			{
				AddProblem(Missing->TargetFlags, DescribeMissingElement(*Missing));
			}
			else if (const FMassDuplicateElementsMessage* Duplicate = Payload.GetPtr<const FMassDuplicateElementsMessage>())
			{
				AddProblem(Duplicate->TargetFlags, FString::Printf(TEXT("%s: element %s already added by %s")
					, *GetNameSafe(Duplicate->DuplicatingTrait), *GetNameSafe(Duplicate->Element)
					, *GetNameSafe(Duplicate->OriginalTrait)));
			}
			else if (const FMassConflictingSharedFragmentMessage* Conflict = Payload.GetPtr<const FMassConflictingSharedFragmentMessage>())
			{
				AddProblem(Conflict->TargetFlags, DescribeConflictingSharedFragment(*Conflict));
			}
			else if (const FMassTraitValidationFailedMessage* Failed = Payload.GetPtr<const FMassTraitValidationFailedMessage>())
			{
				AddProblem(Failed->TargetFlags, FString::Printf(TEXT("%s: trait-specific validation failed")
					, *GetNameSafe(Failed->Context)));
			}
		});
	ON_SCOPE_EXIT { FMassDebugger::OnDebugEvent.Remove(EventHandle); };

	const bool bValid = EntityConfig->ValidateEntityTemplate(*EditorWorld);

	Problems.Reserve(Collected.Num());
	for (const FCollectedProblem& Problem : Collected)
	{
		Problems.Add(PrefixWithValidationTargets(Problem.Targets, Problem.Message));
	}
#else
	const bool bValid = EntityConfig->ValidateEntityTemplate(*EditorWorld);
#endif // WITH_MASSENTITY_DEBUG && WITH_EDITORONLY_DATA

	// bValid is authoritative. If the build failed but emitted no structured detail (e.g. the debug
	// channel is compiled out), fall back to a generic message rather than reporting a clean result.
	if (!bValid && Problems.IsEmpty())
	{
		Problems.Add(TEXT("Entity template validation failed; see the Mass log for details."));
	}
	return Problems;
}

UMassEntityTraitBase* UMassEntityConfigTools::OverrideTrait(UObject* Config, TSubclassOf<UMassEntityTraitBase> TraitClass)
{
	using namespace UE::Mass::Toolset::Private;

	FMassEntityConfig* EntityConfig = GetEntityConfigOrRaise(Config, TEXT("OverrideTrait"));
	if (EntityConfig == nullptr || !ValidateTraitClassOrRaise(TraitClass, TEXT("OverrideTrait")) || !ValidateNoPieSessionOrRaise(TEXT("OverrideTrait")))
	{
		return nullptr;
	}

	// A parent can hold several instances of the class for different targets. The resolved set holds the config's own
	// instance for a target it already overrides and an inherited one for any other, and each inherited one is overridden,
	// as it would have to be in the Details panel for every target to change.
	UMassEntityTraitBase* OwnTrait = nullptr;
	EProcessorExecutionFlags OwnTargets = EProcessorExecutionFlags::None;
	TArray<UMassEntityTraitBase*> InheritedTraits;
	for (const FMassEditableTraitInstance& Editable : EntityConfig->GetCombinedEditableTraits())
	{
		if (Editable.Trait && Editable.Trait->GetClass() == TraitClass)
		{
			if (EntityConfig->GetTraits().Contains(Editable.Trait))
			{
				OwnTrait = OwnTrait ? OwnTrait : Editable.Trait;
				OwnTargets |= Editable.Trait->ValidTargetConfig;
			}
			else
			{
				InheritedTraits.Add(Editable.Trait);
			}
		}
	}
	// GetCombinedTraits replaces an instance with a later one whose targets overlap it, so a copy overlapping one of the
	// config's own instances would replace that instead, and a copy built for no target would never replace anything
	InheritedTraits.RemoveAll([OwnTargets](const UMassEntityTraitBase* InheritedTrait)
	{
		return InheritedTrait->ValidTargetConfig == EProcessorExecutionFlags::None || EnumHasAnyFlags(InheritedTrait->ValidTargetConfig, OwnTargets);
	});
	if (InheritedTraits.IsEmpty())
	{
		if (OwnTrait == nullptr)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("OverrideTrait: %s does not inherit a %s trait built for any target; use AddTrait to add one."), *Config->GetName(), *TraitClass->GetName()));
		}
		return OwnTrait;
	}

	const FScopedEntityConfigEdit Edit(*Config, LOCTEXT("OverrideTrait", "Override inherited Mass trait"));
	UMassEntityTraitBase* FirstOverride = nullptr;
	for (const UMassEntityTraitBase* InheritedTrait : InheritedTraits)
	{
		UMassEntityTraitBase* Override = DuplicateObject<UMassEntityTraitBase>(InheritedTrait, Config);
		Override->SetFlags(RF_Transactional);
		EntityConfig->AddTrait(*Override);
		FirstOverride = FirstOverride ? FirstOverride : Override;
	}
	return FirstOverride;
}

TArray<FMassConfigValidationMessage> UMassEntityConfigTools::GetConfigValidationMessages(UObject* Config)
{
	using namespace UE::Mass::Toolset::Private;

	TArray<FMassConfigValidationMessage> Messages;
	FMassEntityConfig* EntityConfig = GetEntityConfigOrRaise(Config, TEXT("GetConfigValidationMessages"));
	if (EntityConfig == nullptr)
	{
		return Messages;
	}

	UWorld* const EditorWorld = GetEditorWorldOrRaise(TEXT("GetConfigValidationMessages"));
	if (EditorWorld == nullptr)
	{
		return Messages;
	}

	TArray<FTargetedValidationMessage> Entries;
	FTemplateBuildLogCapture LogCapture(Entries);

#if WITH_MASSENTITY_DEBUG && WITH_EDITORONLY_DATA
	// The same events, with the same default severities, as the entity config editor's message log (UMassTraitRepository::OnDebugEvent)
	FDelegateHandle EventHandle = FMassDebugger::OnDebugEvent.AddLambda(
		[&Entries, &LogCapture](const FName EventName, FConstStructView Payload, const EMassDebugMessageSeverity SeverityOverride)
		{
			if (!IsInGameThread())
			{
				return;
			}

			auto AddMessage = [&Entries, SeverityOverride](const EMassConfigValidationSeverity DefaultSeverity, FString&& Text,
				const UMassEntityTraitBase* Trait, const EProcessorExecutionFlags Target)
			{
				AddTargetedMessage(Entries, ToValidationSeverity(DefaultSeverity, SeverityOverride), MoveTemp(Text), Trait, Target);
			};

			if (const FMassMissingTraitMessage* Missing = Payload.GetPtr<const FMassMissingTraitMessage>())
			{
				AddMessage(EMassConfigValidationSeverity::Error, DescribeMissingElement(*Missing), Missing->RequestingTrait, Missing->TargetFlags);
			}
			else if (const FMassDuplicateElementsMessage* Duplicate = Payload.GetPtr<const FMassDuplicateElementsMessage>())
			{
				AddMessage(EMassConfigValidationSeverity::Warning, FString::Printf(TEXT("%s: element %s already added by %s"),
					*GetNameSafe(Duplicate->DuplicatingTrait), *GetNameSafe(Duplicate->Element), *GetNameSafe(Duplicate->OriginalTrait)),
					Duplicate->DuplicatingTrait, Duplicate->TargetFlags);
			}
			else if (const FMassConflictingSharedFragmentMessage* Conflict = Payload.GetPtr<const FMassConflictingSharedFragmentMessage>())
			{
				AddMessage(EMassConfigValidationSeverity::Error, DescribeConflictingSharedFragment(*Conflict), Conflict->ConflictingTrait,
					Conflict->TargetFlags);
			}
			else if (const FMassGenericDebugEvent* Generic = Payload.GetPtr<const FMassGenericDebugEvent>())
			{
				const UMassEntityTraitBase* Trait = Cast<const UMassEntityTraitBase>(Generic->Context);
				if (EventName == UE::Mass::Debug::TraitFailedValidation)
				{
					const FMassTraitValidationFailedMessage* Failed = Payload.GetPtr<const FMassTraitValidationFailedMessage>();
					AddMessage(EMassConfigValidationSeverity::Error,
						FString::Printf(TEXT("%s: trait-specific validation failed"), *GetNameSafe(Generic->Context)), Trait,
						Failed ? Failed->TargetFlags : LogCapture.GetCurrentTarget());
				}
				else if (EventName == UE::Mass::Debug::TraitIgnored)
				{
					AddMessage(EMassConfigValidationSeverity::Warning,
						FString::Printf(TEXT("%s: trait was ignored. Check if it's not a duplicate."), *GetNameSafe(Generic->Context)), Trait,
						LogCapture.GetCurrentTarget());
				}
				else if (EventName == UE::Mass::Debug::TraitOverridden)
				{
					// overrides belong to the config: ValidateEntityTemplate reports them once, after the last target's build
					AddMessage(EMassConfigValidationSeverity::Info,
						FString::Printf(TEXT("%s: trait was overridden by another instance. Make sure that's intended."),
							*GetNameSafe(Generic->Context)),
						Trait, EProcessorExecutionFlags::None);
				}
			}
		});
	ON_SCOPE_EXIT { FMassDebugger::OnDebugEvent.Remove(EventHandle); };
#endif // WITH_MASSENTITY_DEBUG && WITH_EDITORONLY_DATA

	GLog->AddOutputDevice(&LogCapture);
	const bool bValid = EntityConfig->ValidateEntityTemplate(*EditorWorld,
		[&LogCapture](const EProcessorExecutionFlags TargetFlags) { LogCapture.SetCurrentTarget(TargetFlags); });
	GLog->RemoveOutputDevice(&LogCapture);

	// Each override event accounts for one log line at most. The lines left were logged without an event (a parent
	// config's own overrides) and go back where they were logged, last first so the earlier indices stay valid.
	TArray<FTemplateBuildLogCapture::FOverrideLine> OverrideLines = LogCapture.TakeOverrideLines();
	TArray<bool> EventMatched;
	EventMatched.Init(false, Entries.Num());
	TArray<int32> UnreportedLines;
	for (int32 LineIndex = 0; LineIndex < OverrideLines.Num(); ++LineIndex)
	{
		const int32 EventIndex = Entries.IndexOfByPredicate(
			[&OverrideLines, LineIndex, &EventMatched, &Entries](const FTargetedValidationMessage& Entry)
		{
			// FMassEntityConfig::GetCombinedTraitsInternal logs "<config owner>: Overriding <trait> trait with another instance"
			const FMassConfigValidationMessage& Message = Entry.Message;
			const int32 Index = static_cast<int32>(&Entry - Entries.GetData());
			return !EventMatched[Index] && Message.Trait && Message.Message.Contains(TEXT("overridden by another instance"))
				&& OverrideLines[LineIndex].Text.Contains(FString::Printf(TEXT("%s: Overriding %s trait with another instance"),
					*GetNameSafe(Message.Trait->GetOuter()), *Message.Trait->GetName()));
		});
		if (EventIndex != INDEX_NONE)
		{
			EventMatched[EventIndex] = true;
		}
		else
		{
			UnreportedLines.Add(LineIndex);
		}
	}
	for (int32 Index = UnreportedLines.Num() - 1; Index >= 0; --Index)
	{
		FTemplateBuildLogCapture::FOverrideLine& Line = OverrideLines[UnreportedLines[Index]];
		FTargetedValidationMessage Entry;
		Entry.Message.Severity = EMassConfigValidationSeverity::Info;
		Entry.Message.Message = MoveTemp(Line.Text);
		Entries.Insert(MoveTemp(Entry), FMath::Min(Line.EntryIndex, Entries.Num()));
	}

	Messages.Reserve(Entries.Num() + 1);
	for (FTargetedValidationMessage& Entry : Entries)
	{
		Entry.Message.Message = PrefixWithValidationTargets(Entry.Targets, Entry.Message.Message);
		Messages.Add(MoveTemp(Entry.Message));
	}

	const bool bHasError = Messages.ContainsByPredicate([](const FMassConfigValidationMessage& Message)
	{
		return Message.Severity == EMassConfigValidationSeverity::Error;
	});
	// A trait can log an error without failing the build (e.g. Assorted Fragments skipping a struct that isn't a
	// fragment), so the success message also needs no error to have been reported
	if (bValid && !bHasError)
	{
		// The notification Validate Entity Config shows when the build succeeds
		FMassConfigValidationMessage& Message = Messages.AddDefaulted_GetRef();
		Message.Severity = EMassConfigValidationSeverity::Info;
		Message.Message = FString::Printf(TEXT("There were no errors detected during validation of %s"), *Config->GetName());
	}
	else if (!bHasError)
	{
		FMassConfigValidationMessage& Message = Messages.AddDefaulted_GetRef();
		Message.Severity = EMassConfigValidationSeverity::Error;
		Message.Message = TEXT("Entity template validation failed; see the Mass log for details.");
	}
	return Messages;
}

TArray<EProcessorExecutionFlags> UMassEntityConfigTools::GetTraitValidTargetConfig(UMassEntityTraitBase* Trait)
{
	using namespace UE::Mass::Toolset::Private;

	TArray<EProcessorExecutionFlags> Targets;
	if (Trait == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("GetTraitValidTargetConfig: Trait is null."));
		return Targets;
	}

	for (const EProcessorExecutionFlags Target : TraitTargets)
	{
		if (EnumHasAllFlags(Trait->ValidTargetConfig, Target))
		{
			Targets.Add(Target);
		}
	}
	return Targets;
}

void UMassEntityConfigTools::SetTraitValidTargetConfig(UMassEntityTraitBase* Trait, const TArray<EProcessorExecutionFlags>& Targets)
{
	using namespace UE::Mass::Toolset::Private;

	if (Trait == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("SetTraitValidTargetConfig: Trait is null."));
		return;
	}
	if (!ValidateNoPieSessionOrRaise(TEXT("SetTraitValidTargetConfig")))
	{
		return;
	}

	EProcessorExecutionFlags NewValidTargetConfig = EProcessorExecutionFlags::None;
	for (const EProcessorExecutionFlags Target : Targets)
	{
		if (!Algo::Find(TraitTargets, Target))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("SetTraitValidTargetConfig: %d is not a trait target; use Standalone, Server, Client, Editor or EditorWorld."),
				static_cast<int32>(Target)));
			return;
		}
		NewValidTargetConfig |= Target;
	}

	FProperty* ValidTargetConfigProperty = FindFProperty<FProperty>(UMassEntityTraitBase::StaticClass(),
		GET_MEMBER_NAME_CHECKED(UMassEntityTraitBase, ValidTargetConfig));
	// The targets decide which traits a template is built from, so a Mass agent component's config needs a new identity
	const FScopedEntityConfigEdit Edit(*Trait->GetOuter(), LOCTEXT("SetTraitValidTargetConfig", "Set Mass trait Valid Target Config"));
	Trait->Modify();
	Trait->PreEditChange(ValidTargetConfigProperty);
	Trait->ValidTargetConfig = NewValidTargetConfig;
	FPropertyChangedEvent ChangedEvent(ValidTargetConfigProperty, EPropertyChangeType::ValueSet);
	Trait->PostEditChangeProperty(ChangedEvent);
}

#undef LOCTEXT_NAMESPACE
