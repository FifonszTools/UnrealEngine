// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Mass/ProcessingTypes.h"
#include "Templates/SubclassOf.h"
#include "ToolsetRegistry/ToolsetDefinition.h"

#include "MassEntityConfigTools.generated.h"

class UMassEntityConfigAsset;
class UMassEntityTraitBase;

/**
 * A trait resolved across a config's parent chain, paired with the config asset that owns the
 * winning instance. For an inherited trait, the owner is the parent config, not the one queried.
 */
USTRUCT(BlueprintType)
struct FMassConfigTraitRef
{
	GENERATED_BODY()

	/** The resolved trait instance. */
	UPROPERTY(BlueprintReadOnly, Category = "MassEntityConfig")
	TObjectPtr<UMassEntityTraitBase> Trait = nullptr;

	/** The config asset that owns Trait. Null if the owner isn't itself a UMassEntityConfigAsset
	 *  (e.g. Trait is embedded directly on a spawner actor). */
	UPROPERTY(BlueprintReadOnly, Category = "MassEntityConfig")
	TObjectPtr<UMassEntityConfigAsset> OwningConfig = nullptr;
};

/** How serious a Mass entity config validation message is, as the Validate Entity Config message log shows it. */
UENUM(BlueprintType)
enum class EMassConfigValidationSeverity : uint8
{
	Info,
	Warning,
	Error
};

/** One message from validating a Mass entity config. */
USTRUCT(BlueprintType)
struct FMassConfigValidationMessage
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "MassEntityConfig")
	EMassConfigValidationSeverity Severity = EMassConfigValidationSeverity::Info;

	UPROPERTY(BlueprintReadOnly, Category = "MassEntityConfig")
	FString Message;

	/** The trait the message is about, if any. */
	UPROPERTY(BlueprintReadOnly, Category = "MassEntityConfig")
	TObjectPtr<UMassEntityTraitBase> Trait = nullptr;
};

/**
 * Builds and inspects the trait composition of Mass entity configs, so an agent can author a
 * config and iterate on it: add, override and remove traits, set the parent config, inspect the
 * own and resolved trait sets, and validate the result before a Play-In-Editor run.
 *
 * Every Config parameter takes a Mass entity config asset or a Mass agent component, whose
 * embedded entity config is edited as the Details panel edits it.
 */
UCLASS(BlueprintType, Hidden)
class UMassEntityConfigTools : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	/**
	 * Returns the traits declared directly on a Mass entity config, in declaration order.
	 * Traits inherited from a parent config are not included - use GetCombinedTraits for the
	 * resolved set the entity template is built from.
	 *
	 * @param Config The Mass entity config asset or Mass agent component to read.
	 * @return The config's own traits, in declaration order, or an empty array if it has none.
	 */
	UFUNCTION(meta = (AICallable), Category = "MassEntityConfig")
	static TArray<UMassEntityTraitBase*> GetTraits(UObject* Config);

	/**
	 * Returns the traits resolved across the config's parent chain - the unique set the entity
	 * template is actually built from - flattened and de-duplicated. Parent traits come first;
	 * a child trait of the same class and overlapping ValidTargetConfig overrides the parent's.
	 *
	 * @param Config The Mass entity config asset or Mass agent component to resolve.
	 * @return The flattened, de-duplicated trait set, in resolution order, each paired with its
	 *   owning config asset; empty if the chain resolves no traits.
	 */
	UFUNCTION(meta = (AICallable), Category = "MassEntityConfig")
	static TArray<FMassConfigTraitRef> GetCombinedTraits(UObject* Config);

	/**
	 * Adds a trait of TraitClass to the config and returns the instance. Find-or-create: if the
	 * config already resolves a trait of that class (its own or inherited) that instance is
	 * returned and nothing is added, so calling this twice with the same class is idempotent.
	 * Adding a new trait is transacted and dirties the package; the find-and-return path changes
	 * nothing.
	 *
	 * When the resolved instance is inherited, it is owned by the parent config, not by Config;
	 * use OverrideTrait to give Config its own instance with different settings.
	 *
	 * @param Config The Mass entity config asset or Mass agent component to add to.
	 * @param TraitClass The concrete trait class to add.
	 * @return The added or existing trait instance.
	 */
	UFUNCTION(meta = (AICallable), Category = "MassEntityConfig")
	static UMassEntityTraitBase* AddTrait(UObject* Config, TSubclassOf<UMassEntityTraitBase> TraitClass);

	/**
	 * Removes the config's own trait of the exact given class. Returns true if one was removed,
	 * false if none was present (so a remove-if-present call is cheap and does not raise for an
	 * absent trait). Inherited traits are not affected - remove those from the parent config that
	 * declares them. A removal is transacted.
	 *
	 * @param Config The Mass entity config asset or Mass agent component to remove from.
	 * @param TraitClass The exact trait class to remove.
	 * @return True if a trait was removed, false if none matched.
	 */
	UFUNCTION(meta = (AICallable), Category = "MassEntityConfig")
	static bool RemoveTrait(UObject* Config, TSubclassOf<UMassEntityTraitBase> TraitClass);

	/**
	 * Sets the config's parent, from which traits are inherited and overridden, or clears it.
	 * Transacted and dirties the package.
	 *
	 * @param Config The Mass entity config asset or Mass agent component whose parent to set.
	 * @param Parent The config to inherit from, or None to inherit nothing.
	 */
	UFUNCTION(meta = (AICallable), Category = "MassEntityConfig")
	static void SetParentConfig(UObject* Config, UMassEntityConfigAsset* Parent = nullptr);

	/**
	 * Builds the entity template in the editor world once per execution target selected in Mass Gameplay
	 * settings (Project Settings > Mass) and reports validation problems - a cheap pre-PIE check on the
	 * config's trait composition. Each entry starts with the targets it appeared for, "[Standalone, Client] ",
	 * then names the trait and the issue, captured from the Mass debugger event channel (the same source
	 * the entity-config editor's message log uses):
	 *   - "<Trait>: missing required element <Type> - provided by: <traits>" (with the traits that
	 *     could supply it, when known),
	 *   - "<Trait>: trait-specific validation failed" (e.g. a visualization trait with no mesh),
	 *   - "<Trait>: shared fragment <Type> already added by <OtherTrait> with a different value"
	 *     (two traits configure one parameter type differently in one build, e.g. a server-only and a
	 *     client-only instance on a listen server; the first value is kept),
	 *   - "<Trait>: element <Type> already added by <OtherTrait>" (a non-fatal duplicate note; a warning
	 *     only with the mass.template.DuplicateElementsAsWarnings CVar on).
	 * With no target selected the entries carry no prefix.
	 *
	 * An empty result means nothing was flagged. Note that duplicate-element entries are notes,
	 * not hard failures, so a non-empty result does not always mean the template fails to build.
	 * Play-In-Editor remains the way to confirm the config behaves as intended.
	 *
	 * @param Config The Mass entity config asset or Mass agent component to validate.
	 * @return The validation problems, one per trait/issue, or an empty array when none were flagged.
	 */
	UFUNCTION(meta = (AICallable), Category = "MassEntityConfig")
	static TArray<FString> ValidateConfig(UObject* Config);

	/**
	 * Gives the config its own instance of a trait it inherits, with the inherited values, as
	 * adding the trait to a child config in the Details panel does; editing the returned instance
	 * then changes only this config. When the parent holds one instance per target, each one the
	 * config doesn't override yet gets its own copy. Transacted and dirties the package.
	 *
	 * @param Config The Mass entity config asset or Mass agent component to override the trait in.
	 * @param TraitClass The exact class of the inherited trait.
	 * @return The config's own instance: the first new copy, or the instance it already had.
	 */
	UFUNCTION(meta = (AICallable), Category = "MassEntityConfig")
	static UMassEntityTraitBase* OverrideTrait(UObject* Config, TSubclassOf<UMassEntityTraitBase> TraitClass);

	/**
	 * Builds the entity template in the editor world once per execution target selected in Mass Gameplay
	 * settings, as ValidateConfig does, and returns every message the Validate Entity Config button reports,
	 * with its severity: missing required elements, failed trait-specific validation, shared fragments two
	 * traits give different values, duplicate elements, ignored and overridden traits, errors and warnings
	 * the trait builds log, and the success message when nothing is wrong.
	 * A message reported several times identically (same severity, text and trait) is returned once,
	 * its text prefixed with the targets whose builds reported it as ValidateConfig prefixes it, e.g. "[Standalone, Client] ".
	 * A logged line is attributed to the target whose build logged it. Messages about the config rather than
	 * a target (overridden traits), and every message of the unfiltered run made when no target is selected,
	 * carry no prefix.
	 *
	 * @param Config The Mass entity config asset or Mass agent component to validate.
	 * @return The validation messages, in the order they were first reported, the success message last.
	 */
	UFUNCTION(meta = (AICallable), Category = "MassEntityConfig")
	static TArray<FMassConfigValidationMessage> GetConfigValidationMessages(UObject* Config);

	/**
	 * Returns the targets a trait is built for (its Valid Target Config): Standalone, Server,
	 * Client, Editor and EditorWorld, each listed when set.
	 *
	 * @param Trait The trait to read.
	 * @return The targets the trait is built for.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "MassEntityConfig")
	static TArray<EProcessorExecutionFlags> GetTraitValidTargetConfig(UMassEntityTraitBase* Trait);

	/**
	 * Sets the targets a trait is built for (its Valid Target Config), as the Details panel's flag
	 * list does. Use it to give a trait different settings on the server and on clients, with one
	 * instance per target. Transacted and dirties the package.
	 *
	 * @param Trait The trait to change.
	 * @param Targets The targets to build the trait for: any of Standalone, Server, Client, Editor and EditorWorld.
	 */
	UFUNCTION(meta = (AICallable), Category = "MassEntityConfig")
	static void SetTraitValidTargetConfig(UMassEntityTraitBase* Trait, const TArray<EProcessorExecutionFlags>& Targets);
};
