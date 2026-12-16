// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Internationalization/Text.h"
#include "Math/Color.h"
#include "Misc/NotNull.h"
#include "PreviewMaterials/CharacterPreviewMaterialState.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "Tools/CharacterEditToolBase.h"
#include "Tools/MaterialEditing/CharacterMaterialEditWriteResolver.h"
#include "Tools/MaterialEditing/CharacterMaterialOverrideState.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditMapping.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/WeakObjectPtr.h"

#include "CharacterMaterialEditTool.generated.h"

#define UE_API CHARACTEREDITTOOLS_API

class UCharacterMaterialAppearance;
class UCharacterMaterialEditConfig;
class UCharacterMaterialEditConfigSet;
class UMaterialInstanceDynamic;
class UMaterialInterface;
class USkeletalMesh;
class UTexture2D;
struct FCharacterMaterialEditOverride;
struct FConstStructView;
struct FSkeletalMaterial;

/** A selectable appearance for the picker: its key plus display name. */
USTRUCT(BlueprintType)
struct FCharacterMaterialAppearanceEntry
{
	GENERATED_BODY()

	/** Key into the config set's Appearances. */
	UPROPERTY(BlueprintReadOnly, Category = "CharacterEdit|Material Edit")
	FName Key;

	/** Display name shown in the picker. */
	UPROPERTY(BlueprintReadOnly, Category = "CharacterEdit|Material Edit")
	FText DisplayName;
};

/** Init payload for UCharacterMaterialEditTool, supplied once via Initialize(). */
USTRUCT(BlueprintType)
struct FCharacterMaterialEditToolInitParams
{
	GENERATED_BODY()

	/** Reference meshes, appearances, overridable slots and parameter configs. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CharacterEdit|Material Edit")
	TObjectPtr<UCharacterMaterialEditConfigSet> ConfigSet = nullptr;

	/** Initial appearance selection; empty falls back to the config set's DefaultAppearance. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CharacterEdit|Material Edit")
	FCharacterPreviewMaterialState InitialAppearanceState;

	/** Initial material overrides. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CharacterEdit|Material Edit")
	FCharacterMaterialOverrideState InitialMaterialOverrideState;

	/** Initial parameter state per config name. Only configs listed here are edited and applied. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CharacterEdit|Material Edit")
	TMap<FName, FInstancedStruct> InitialParameterStates;

	/** Label for parameter undo transactions. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CharacterEdit|Material Edit")
	FText TransactionSessionName;

	/** Registry id used by tool builders. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CharacterEdit|Material Edit")
	FName ToolName;
};

/** The baked material shown on a bound slot while Preview Baked is on. */
USTRUCT()
struct FCharacterBakedSlotMaterial
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Baked", Transient)
	FCharacterMaterialMeshSlot Slot;

	UPROPERTY(VisibleAnywhere, Category = "Baked", Transient)
	TObjectPtr<UMaterialInterface> Material;

	/** The name the bake asset gives Material. Slots bound to the same bake entry share one material. */
	UPROPERTY(VisibleAnywhere, Category = "Baked", Transient)
	FName MaterialName;
};

/** A slot material the tool replaced on a target mesh, restored when the replacement is released. */
USTRUCT()
struct FCharacterMaterialSlotBackup
{
	GENERATED_BODY()

	UPROPERTY(Transient)
	TWeakObjectPtr<USkeletalMesh> Mesh;

	/** Actual slot name on Mesh. */
	UPROPERTY(Transient)
	FName SlotName;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> Material;
};

/**
 * Payload of UCharacterMaterialEditTool's OnChanged/OnCommitted when the change is known to touch one channel. Paths
 * that may touch several (re-applying everything, undo) send an empty payload instead.
 */
USTRUCT()
struct FCharacterMaterialEditChange
{
	GENERATED_BODY()

	/** The config whose parameters changed; None when no parameter state changed. */
	UPROPERTY()
	FName ConfigName;

	/** The appearance that was selected; None when the committed appearance did not change. */
	UPROPERTY()
	FName AppearanceName;
};

/** Fired with the slot materials the parameters were just written to; see UCharacterMaterialEditTool::OnParametersApplied. */
DECLARE_MULTICAST_DELEGATE_OneParam(FOnCharacterMaterialEditParametersApplied, TConstArrayView<FCharacterMaterialEditTarget> /*Targets*/);

/**
 * Data-driven material editing for one UCharacterMaterialEditConfigSet: owns the selected appearance, the material
 * overrides and the per-config parameter states (e.g. "Eyes", "Makeup", "Skin"), and applies them to the target
 * meshes in a fixed order: appearance materials, then overrides, then each config's mappings.
 *
 * Target-optional: Initialize() seeds state without applying; SetTargetMeshes() attaches meshes (empty detaches).
 * Logical slots (appearance sets, overrides, mapping targets) resolve to actual mesh slots through the config set's
 * ReferenceMeshes, so one config set can drive meshes with differing slot layouts.
 *
 * State (UCharacterEditToolBase contract): edits touch only the working copies; commits snapshot the committed
 * copies via Modify(). Every commit, and every undo/redo, fires OnCommitted; the host persists the appearance, the
 * overrides and each config's parameters, skipping those that already match. Parameter edits and appearance commits
 * carry an FCharacterMaterialEditChange payload; everything else sends an empty one.
 */
UCLASS(MinimalAPI, BlueprintType, Transient)
class UCharacterMaterialEditTool : public UCharacterEditToolBase
{
	GENERATED_BODY()

public:
	using FAppearanceEntry = FCharacterMaterialAppearanceEntry;
	using FInitParams = FCharacterMaterialEditToolInitParams;

	/** Fired after slot materials were reassigned on the targets, so hosts can refresh render state. Not fired for parameter-only edits. */
	FSimpleMulticastDelegate OnMaterialsApplied;

	/**
	 * Fired when the slot materials were rebuilt and every config's parameters written onto them, before a baked preview
	 * is baked from them. Listeners whose writes depend on the appearance (SetExternalWrites) update them here, so the bake
	 * sees them. Not fired for parameter-only edits, which keep the slot materials.
	 */
	FOnCharacterMaterialEditParametersApplied OnParametersApplied;

	/**
	 * Applies InState through InConfig's mappings onto InTargets' MIDs, for hosts that own their materials (e.g. assembly)
	 * and need no tool. InAppearanceName is the appearance the targets show, for mappings scoped to appearances. The
	 * config's written parameters that nothing writes get the parent's value back.
	 */
	UE_API static void ApplyMaterialEditMappings(
		TNotNull<const UCharacterMaterialEditConfig*> InConfig,
		FConstStructView InState,
		TConstArrayView<FCharacterMaterialEditTarget> InTargets,
		FName InAppearanceName = NAME_None);

	/** Seeds config set and state. Call once; applies nothing until targets are attached. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit")
	UE_API void Initialize(const FCharacterMaterialEditToolInitParams& InParams);

	/** The config set this tool applies from; may be null. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit")
	UE_API UCharacterMaterialEditConfigSet* GetConfigSet() const;

	/**
	 * Attaches (empty map detaches) the target meshes, keyed by the config set's reference-mesh names. Held weakly
	 * (host owns them). Rebind after the meshes are replaced. Applies everything immediately.
	 * The tool owns every slot material it writes, including the committed appearance: detaching a mesh, or replacing
	 * it, restores that mesh's original materials.
	 */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit")
	UE_API void SetTargetMeshes(const TMap<FName, USkeletalMesh*>& InMeshesByName);

	/** Whether every mesh passed to the last SetTargetMeshes() was attached; false when one was skipped (null mesh, unknown name or unresolvable slots). */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit")
	UE_API bool AreAllTargetMeshesAttached() const;

	/**
	 * The MIDs currently on InSlot's resolved target slot, skipping slots whose override does not accept edits or excludes
	 * a tattoo binding parameter. Empty when unbound. Hosts bind other tools' outputs onto them (e.g. tattoo maps) and rebind after OnMaterialsApplied.
	 */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit")
	UE_API TArray<UMaterialInstanceDynamic*> GetSlotMaterialInstances(const FCharacterMaterialMeshSlot& InSlot) const;

	/**
	 * Detaches the targets without notifying the host, restoring their original materials. The committed appearance
	 * does not stay on the meshes; it is reapplied the next time targets are attached.
	 */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit")
	UE_API virtual void Shutdown() override;

#if WITH_EDITOR
	//~Begin UObject interface
	/** Captures the committed states so ReconcileAfterUndo() only resets the channels the transaction restores. */
	UE_API virtual void PreEditUndo() override;
	//~End UObject interface
#endif

	/**
	 * Restores the materials it replaced, then applies appearance, overrides and parameters onto the targets. Fires
	 * OnChanged with an empty payload.
	 */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit")
	UE_API void ApplyToTargets();

	/**
	 * Selects an appearance by key, applies it and commits it as one undoable edit, even when it is already active.
	 * Appearances hidden from the picker are selectable by key. Raises a script error for a key the config set
	 * doesn't define, and refuses while another operation holds the character.
	 */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Appearance")
	UE_API void SetActiveAppearance(FName InAppearanceName);

	/** Applies an appearance without changing committed state, transactions, or OnCommitted. Parameters are not applied meanwhile. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Appearance")
	UE_API bool SetPreviewAppearance(FName InAppearanceName);

	/** Removes the temporary appearance and reapplies the committed one. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Appearance")
	UE_API void ClearPreviewAppearance();

	/** Temporary appearance, or NAME_None when the committed appearance is rendered. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Appearance")
	UE_API FName GetPreviewAppearance() const;

	/** Appearance currently rendered, including any temporary one. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Appearance")
	UE_API FName GetEffectiveAppearance() const;

	/** Whether an appearance exists, including appearances hidden from the picker. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Appearance")
	UE_API bool HasAppearance(FName InAppearanceName) const;

	/** Parameters applied only to the temporary appearance's material instances. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Appearance")
	UE_API void SetPreviewMaterialParameters(FName InAppearanceName, FLinearColor InColor, float InOpacity);

	/** Committed appearance: the persisted selection, else the config set's DefaultAppearance, else NAME_None. */
	UE_API FName GetActiveAppearance() const;

	/** For scripts: GetActiveAppearance(), raising a script error when the tool no longer edits a character. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Appearance", meta = (ScriptName = "GetActiveAppearance", DisplayName = "Get Active Appearance"))
	UE_API FName ScriptGetActiveAppearance() const;

	/** For scripts: the keys of the appearances the picker offers, in its order. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Appearance")
	UE_API TArray<FName> GetAppearanceNames() const;

	/** Display name of the active appearance, or empty. Gets " (Baked)" appended while the preview shows baked materials. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Appearance")
	UE_API FText GetActiveDisplayName() const;

	/** The appearances, for the picker; hidden ones (still selectable by key) only when bInIncludeHidden. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Appearance")
	UE_API TArray<FCharacterMaterialAppearanceEntry> GetAppearances(bool bInIncludeHidden = false) const;

	/** Committed appearance state; the host persists it on OnCommitted. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Appearance")
	UE_API FCharacterPreviewMaterialState GetAppearanceState() const;

	/** Restores a host-held appearance (restore-on-open); re-applies without firing OnCommitted. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Appearance")
	UE_API void SetAppearanceState(const FCharacterPreviewMaterialState& InState);

	/** Whether InAppearanceName has a bake configuration: baking allowed, a bake asset and at least one binding. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Baking")
	UE_API bool CanBakeAppearance(FName InAppearanceName) const;

	/**
	 * Bakes InAppearanceName's bound slots from the materials InMeshesByName currently show, and puts the baked materials
	 * on those slots. For assembly, after the appearance is applied. InMeshesByName is keyed by reference mesh name, like
	 * SetTargetMeshes. The baked materials and their textures are transient objects outered to InOuter.
	 * OutBakedTextures holds the baked textures, keyed by the name of the bake output that produced each.
	 *
	 * All or nothing: returns false, logging why and leaving the meshes unchanged, unless every bound slot baked.
	 */
	static UE_API bool BakeMeshMaterials(
		TNotNull<const UCharacterMaterialEditConfigSet*> InConfigSet,
		FName InAppearanceName,
		const TMap<FName, USkeletalMesh*>& InMeshesByName,
		TNotNull<UObject*> InOuter,
		TArray<FCharacterBakedSlotMaterial>& OutBakedSlots,
		TMap<FName, UTexture2D*>& OutBakedTextures);

	/** Whether the preview shows baked materials. Applies only while the active appearance supports baking (CanBakeAppearance). */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Baking")
	UE_API bool IsPreviewBaked() const;

	/**
	 * Sets whether the preview shows baked materials. A viewing option of this session: it isn't saved or undone, and is
	 * kept while the active appearance can't bake.
	 */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Baking")
	UE_API void SetPreviewBaked(bool bInPreviewBaked);

	/** Whether a committed edit rebakes the preview by itself while it is baked. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Baking")
	UE_API bool IsAutoBake() const;

	/** Sets whether committed edits rebake the preview. A viewing option of this session, like SetPreviewBaked. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Baking")
	UE_API void SetAutoBake(bool bInAutoBake);

	/**
	 * Bakes the active appearance again from the current parameters and shows the result. Baked materials otherwise stay
	 * as baked while parameters change. Does nothing unless the preview is baked. Called from an OnParametersApplied
	 * listener, it only requests the bake, which the application that is running then makes, and that application's
	 * notification covers it: a silent application (SetActiveAppearance, which then sends OnCommitted with the
	 * appearance) stays silent, so that bake sends no OnChanged of its own.
	 */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Baking")
	UE_API void RebakePreview();

	/** Slots the config set allows overriding, with labels, in authored order. Independent of the active appearance. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Overrides")
	UE_API TArray<FCharacterMaterialOverrideSlotInfo> GetMaterialOverrideSlots() const;

	/** Current working material-override state. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Overrides")
	UE_API FCharacterMaterialOverrideState GetMaterialOverrideState() const;

	/** The last committed material-override state, without any live preview. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Overrides")
	UE_API FCharacterMaterialOverrideState GetCommittedMaterialOverrideState() const;

	/** What parameter mappings may write to the slots holding an override, per the last application. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Overrides")
	UE_API TArray<FCharacterMaterialSlotRestriction> GetOverrideRestrictions() const;

	/** Whether applicable overrides loaded and created their instances during the last application. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Overrides")
	UE_API bool DidMaterialOverridesApplySuccessfully() const;

	/** Live edit of overrides; applies and broadcasts OnChanged only, opening no transaction. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Overrides")
	UE_API void PreviewMaterialOverrides(const FCharacterMaterialOverrideState& InState);

	/** Commits the working override state under a transaction and fires OnCommitted. No-op if unchanged. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Overrides")
	UE_API void CommitMaterialOverrides();

	/** Restores committed and working override state; applies without committing. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Overrides")
	UE_API void SetMaterialOverrideState(const FCharacterMaterialOverrideState& InState);

	/**
	 * Previews an override of InSlot (one of GetMaterialOverrideSlots()), adding or replacing its entry in the working
	 * state. Returns false when the config set does not allow overriding InSlot. Pair with CommitMaterialOverrides().
	 */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Overrides")
	UE_API bool SetMaterialOverride(const FCharacterMaterialMeshSlot& InSlot, TSoftObjectPtr<UMaterialInterface> InMaterial,
		bool bInInheritParameters = false, bool bInEnabled = true);

	/** Previews removing InSlot's override from the working state. Returns false when it has none. Pair with CommitMaterialOverrides(). */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Overrides")
	UE_API bool RemoveMaterialOverride(const FCharacterMaterialMeshSlot& InSlot);

	/**
	 * The slot materials the parameter mappings write, as they are now: one entry per resolved slot of the attached
	 * meshes, with the edit restrictions of any override on it. The materials are replaced on every OnParametersApplied,
	 * which carries them.
	 */
	UE_API TArray<FCharacterMaterialEditTarget> GetTargetMaterials() const;

	/**
	 * Sets what InWriter, a tool with content of its own (texture synthesis), writes on the slot materials while the active
	 * appearance is the one shown now, replacing its earlier writes, and applies the parameters. Its writes are resolved with
	 * the mappings' by priority; what it no longer writes gets the parent's value back unless a mapping writes it.
	 */
	UE_API void SetExternalWrites(FName InWriter, TArray<FCharacterMaterialEditWrite> InWrites);

	/** Removes InWriter's writes (SetExternalWrites) and applies the parameters. */
	UE_API void ClearExternalWrites(FName InWriter);

	/** What InWriter writes (SetExternalWrites); empty when it writes nothing. */
	UE_API TArray<FCharacterMaterialEditWrite> GetExternalWrites(FName InWriter) const;

	/** Names of the configs whose parameters this tool edits. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Parameters")
	UE_API TArray<FName> GetParameterConfigNames() const;

	/** Whether this tool edits InConfigName's parameters. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Parameters")
	UE_API bool HasParameterState(FName InConfigName) const;

	/** InConfigName's config in the config set, or null. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Parameters")
	UE_API UCharacterMaterialEditConfig* GetConfig(FName InConfigName) const;

	/** Live preview of InConfigName's parameters; applies them and broadcasts OnChanged. No transaction. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Parameters")
	UE_API void PreviewState(FName InConfigName, const FInstancedStruct& InState);

	/** Replaces InConfigName's committed and working parameters and applies them. For restore/cancel. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Parameters")
	UE_API void SetState(FName InConfigName, const FInstancedStruct& InState);

	/** InConfigName's working parameter state; empty for a config this tool does not edit. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Parameters")
	UE_API FInstancedStruct GetState(FName InConfigName) const;

	/** InConfigName's last committed parameter state, without any live preview; empty for a config this tool does not edit. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Material Edit|Parameters")
	UE_API FInstancedStruct GetCommittedState(FName InConfigName) const;

	/** Commits InConfigName's working parameters under a transaction and fires OnCommitted. No-op if unchanged. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Parameters")
	UE_API void Commit(FName InConfigName);

	/**
	 * For scripts: InConfigName's committed values, typed. From Python, values.get_property_value(name) gives a float,
	 * bool, LinearColor and so on, values.get_property_descs() gives every field's name and type, and
	 * values.get_property_metadata(name, key) gives what the config authored for it: ClampMin, ClampMax, UIMin, UIMax,
	 * Units, ToolTip and Category. Set changed values with set_property_value and pass the bag to SetValues(). Raises a
	 * script error for a config this tool does not edit.
	 */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Parameters")
	UE_API FInstancedPropertyBag GetValues(FName InConfigName) const;

	/** For scripts: InConfigName's default values, typed as GetValues() gives them. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Parameters")
	UE_API FInstancedPropertyBag GetDefaultValues(FName InConfigName) const;

	/**
	 * For scripts: sets the fields InValues holds, typed, and commits them, with any edit still being previewed, as one
	 * undoable edit. InValues may hold only the fields to set, or a whole bag from GetValues(): a field whose value equals
	 * the committed one is left as it is. Returns the committed values. Raises a script error and changes nothing when a
	 * field is unknown, has another type, or is outside its ClampMin and ClampMax.
	 */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Material Edit|Parameters")
	UE_API FInstancedPropertyBag SetValues(FName InConfigName, const FInstancedPropertyBag& InValues);

protected:
	//~Begin UCharacterEditToolBase interface
	/**
	 * Re-syncs the working copies whose committed state the undo restored and re-applies. Other states keep their
	 * uncommitted previews. The base fires OnCommitted afterwards.
	 */
	UE_API virtual void ReconcileAfterUndo() override;
	//~End UCharacterEditToolBase interface

private:
	/** The appearance currently rendered, or null. */
	const UCharacterMaterialAppearance* GetEffectiveAppearanceConfig() const;

	/** Drops any temporary appearance, then selects, applies and commits InAppearanceName. */
	void CommitAppearance(FName InAppearanceName);

	/** ApplyToTargets() without OnChanged, for callers that notify with their own payload. */
	void ApplyToTargetsSilently();

	/** Restores every backed-up slot material and forgets the temporary instances and restrictions. */
	bool RestoreMaterials();

	void ApplyPreviewParameters(UMaterialInstanceDynamic* InMaterial);

	/** Writes the effective appearance's materials onto the targets. */
	void ApplyAppearance();

	/** Writes the working overrides allowed in the effective appearance onto the targets and records their restrictions. */
	void ApplyMaterialOverrides();

	/**
	 * Resolves the writes of every config's working parameters and of the external writers onto the targets' slot MIDs. Only
	 * what changed since the last resolve is written. Skipped during a temporary appearance. Where configs write the same
	 * parameter at the same priority, the config edited last wins, so InEditedConfigName (an edit just made) becomes the last.
	 */
	void ApplyParameters(FName InEditedConfigName = NAME_None);

	/** Shows the baked materials of the active appearance on its bound slots, baking first when none are current. */
	void ApplyBakedMaterials();

	/** Bakes InAppearance's bound slots from their current materials and keeps the results in BakedSlotMaterials. */
	void BakeAppearance(TNotNull<const UCharacterMaterialAppearance*> InAppearance, FName InAppearanceName);

	/** Config entry for a logical slot, or null when the config set does not list it. */
	const FCharacterMaterialEditOverride* FindMaterialOverrideConfig(const FCharacterMaterialMeshSlot& InSlot) const;

	/** The live mesh and its actual slot for a logical slot, or null. */
	FSkeletalMaterial* FindTargetSlot(const FCharacterMaterialMeshSlot& InSlot, USkeletalMesh*& OutMesh) const;

	/** Replaces a slot's material, backing up the previous one so the next application or a detach restores it. */
	void ReplaceSlotMaterial(TNotNull<USkeletalMesh*> InMesh, FSkeletalMaterial& InOutSlot, UMaterialInterface* InMaterial);

	/**
	 * Wraps the slots that mappings write outside Apply() (UCharacterMaterialEditMapping::WritesSlotsOutsideApply) in MIDs,
	 * skipping slots whose override refuses those writes.
	 */
	void EnsureDirectWriteMaterialInstances();

	/** Committed appearance; transactional so undo/redo snapshots it. */
	UPROPERTY(VisibleAnywhere, Category = "State")
	FCharacterPreviewMaterialState AppearanceState;

	/** Committed material overrides; transactional so undo/redo snapshots them. */
	UPROPERTY(VisibleAnywhere, Category = "State")
	FCharacterMaterialOverrideState MaterialOverrideState;

	/** Live override state. NonTransactional; reconcile restores it from MaterialOverrideState. */
	UPROPERTY(VisibleAnywhere, Category = "State", Transient, NonTransactional)
	FCharacterMaterialOverrideState WorkingMaterialOverrideState;

	/** Committed parameters per config name; transactional so undo/redo snapshots them. */
	UPROPERTY(VisibleAnywhere, Category = "State")
	TMap<FName, FInstancedStruct> ParameterStates;

	/** Live parameters per config name. NonTransactional; reconcile restores them from ParameterStates. */
	UPROPERTY(VisibleAnywhere, Category = "State", Transient, NonTransactional)
	TMap<FName, FInstancedStruct> WorkingParameterStates;

	UPROPERTY(VisibleAnywhere, Category = "Preview", Transient, NonTransactional)
	FName PreviewAppearance;

	/** See SetPreviewBaked. */
	UPROPERTY(VisibleAnywhere, Category = "Preview", Transient, NonTransactional)
	bool bPreviewBaked = false;

	/** See SetAutoBake. */
	UPROPERTY(VisibleAnywhere, Category = "Preview", Transient, NonTransactional)
	bool bAutoBake = true;

	/** Baked materials of BakedAppearance's bound slots. Empty after a bake that failed. */
	UPROPERTY(VisibleAnywhere, Category = "Preview", Transient, NonTransactional)
	TArray<FCharacterBakedSlotMaterial> BakedSlotMaterials;

	/** The appearance BakedSlotMaterials was baked for. */
	UPROPERTY(VisibleAnywhere, Category = "Preview", Transient, NonTransactional)
	FName BakedAppearance;

	/** Set to bake at the next application, even when BakedSlotMaterials is current. */
	UPROPERTY(Transient, NonTransactional)
	bool bRebakeRequested = false;

	/** Set while OnParametersApplied is broadcast: the application that is running bakes next, so a rebake only requests it. */
	bool bBroadcastingParametersApplied = false;

	/** What one external writer writes, and the appearance it writes for. */
	struct FExternalWrites
	{
		FName AppearanceName;
		TArray<FCharacterMaterialEditWrite> Writes;
	};

	/** The writes of each external writer; see SetExternalWrites. */
	TMap<FName, FExternalWrites> ExternalWrites;

	/** The configs that were edited, oldest first: the order of their writes after those of the configs never edited. */
	TArray<FName> EditedConfigOrder;

	/** Decides what lands on the slot materials and remembers what it wrote there. */
	FCharacterMaterialEditWriteResolver WriteResolver;

	/** Slot materials replaced since the last restore, in replacement order. */
	UPROPERTY(VisibleAnywhere, Category = "Preview", Transient, NonTransactional)
	TArray<FCharacterMaterialSlotBackup> MaterialBackups;

	/** The temporary appearance's instances, which SetPreviewMaterialParameters edits in place. */
	UPROPERTY(VisibleAnywhere, Category = "Preview", Transient, NonTransactional)
	TArray<TWeakObjectPtr<UMaterialInstanceDynamic>> PreviewMaterialInstances;

	/** Restrictions for the overrides applied by the last ApplyToTargets(). */
	UPROPERTY(VisibleAnywhere, Category = "Preview", Transient, NonTransactional)
	TArray<FCharacterMaterialSlotRestriction> OverrideRestrictions;

	UPROPERTY(Transient, NonTransactional)
	bool bMaterialOverridesAppliedSuccessfully = true;

	UPROPERTY(Transient, NonTransactional)
	bool bAllTargetMeshesAttached = true;

	/** Committed states captured by PreEditUndo(), so ReconcileAfterUndo() can tell which channels the transaction restored. */
	UPROPERTY(Transient, NonTransactional)
	FCharacterMaterialOverrideState PreUndoMaterialOverrideState;

	UPROPERTY(Transient, NonTransactional)
	TMap<FName, FInstancedStruct> PreUndoParameterStates;

	FName ParameterAppearance;
	FLinearColor PreviewColor = FLinearColor::White;
	float PreviewOpacity = 1.0f;

	/** Host-supplied config set; held strongly to keep it alive. */
	UPROPERTY(VisibleAnywhere, Category = "Config", Transient, NonTransactional)
	TObjectPtr<UCharacterMaterialEditConfigSet> ConfigSet;

	/** Target meshes, keyed by reference-mesh name. Held weakly. */
	UPROPERTY(VisibleAnywhere, Category = "Targets", Transient, NonTransactional)
	TMap<FName, TWeakObjectPtr<USkeletalMesh>> TargetMeshesByName;

	/** Per target mesh: logical slot name -> actual slot name, resolved when the meshes are attached. */
	TMap<FName, TMap<FName, FName>> ResolvedSlotsByMesh;
};

#undef UE_API
