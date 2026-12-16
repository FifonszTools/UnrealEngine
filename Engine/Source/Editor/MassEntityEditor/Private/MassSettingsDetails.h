// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Delegates/Delegate.h"
#include "Delegates/IDelegateInstance.h"
#include "Engine/DeveloperSettings.h"
#include "IDetailCustomNodeBuilder.h"
#include "IDetailCustomization.h"
#include "Internationalization/Text.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "MassSettingsDetails.generated.h"

class FDetailWidgetRow;
class FTransactionObjectEvent;
class IDetailChildrenBuilder;
class IDetailGroup;
class IDetailLayoutBuilder;
class IPropertyHandle;
class UMassProcessor;
struct FPropertyChangedEvent;

/** How the ProcessorCDOs list on the Mass settings page is grouped. */
UENUM()
enum class EMassProcessorGrouping : uint8
{
	FlatList,
	Module,
	ProcessingPhase,
};

/**
 * Per-user, per-project persistence for the view options of the processor list on the Mass settings page.
 * Deliberately absent from the settings UI (SupportsAutoRegistration returns false) - the grouping dropdown
 * on the list itself is the only way to change it. Stored by enum name, so reordering EMassProcessorGrouping
 * cannot reinterpret previously saved values.
 */
UCLASS(config = EditorPerProjectUserSettings)
class UMassProcessorListEditorSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
#if WITH_EDITOR
	virtual bool SupportsAutoRegistration() const override
	{
		return false;
	}
#endif // WITH_EDITOR

	/** Grouping mode last picked in the processor list's dropdown. */
	UPROPERTY(config)
	EMassProcessorGrouping Grouping = EMassProcessorGrouping::Module;
};

/**
 * Details customization for UMassSettings, the aggregated "Mass" project settings page. Hides the
 * ModuleSettings map and hands it to FMassModuleSettingsListBuilder, which rebuilds it as one collapsible
 * node per Mass module (FMassModuleSettingsBuilder), in turn replacing the flat, alphabetically-sorted
 * ProcessorCDOs list with FMassProcessorListBuilder. Should the map handle not resolve (ensured), the
 * page keeps its default presentation.
 */
class FMassSettingsDetails : public IDetailCustomization
{
public:
	static TSharedRef<IDetailCustomization> MakeInstance();

protected:
	virtual void CustomizeDetails(IDetailLayoutBuilder& DetailBuilder) override;
};

/**
 * Headerless node for UMassSettings' ModuleSettings map: renders one FMassModuleSettingsBuilder per map
 * entry and regenerates them when the map's element count changes without a details-panel edit (a module
 * registering or unloading its settings while the page is open), restoring the live rebuild the default map
 * presentation provided before the map was hidden. A same-key value replacement doesn't change the count and
 * is instead caught by the details panel's per-tick validation, which regenerates the whole layout. Leaving
 * the header row empty makes the details tree show only the children, so the module sections still sit
 * directly under the Mass category.
 */
class FMassModuleSettingsListBuilder : public IDetailCustomNodeBuilder, public TSharedFromThis<FMassModuleSettingsListBuilder>
{
public:
	explicit FMassModuleSettingsListBuilder(const TSharedRef<IPropertyHandle>& InModuleSettingsHandle);
	virtual ~FMassModuleSettingsListBuilder() override;

	virtual void SetOnRebuildChildren(FSimpleDelegate InOnRegenerateChildren) override;
	virtual void GenerateHeaderRowContent(FDetailWidgetRow& NodeRow) override;
	virtual void GenerateChildContent(IDetailChildrenBuilder& ChildrenBuilder) override;
	virtual FName GetName() const override;

	/** The default null implementation would leave the node without a property path; keep it tied to the map property. */
	virtual TSharedPtr<IPropertyHandle> GetPropertyHandle() const override { return ModuleSettingsHandle; }

protected:
	/** Regenerates the module sections when the map changes out-of-band, so they never drift from the map contents. */
	void OnNumModulesChanged();

	TSharedRef<IPropertyHandle> ModuleSettingsHandle;

	/** Regenerates this node's children; bound by the details layout via SetOnRebuildChildren. */
	FSimpleDelegate OnRegenerateChildren;

	/** Unregistered in the destructor; the map's property node outlives this builder across layout rebuilds. */
	FDelegateHandle OnNumModulesChangedHandle;
};

/**
 * Renders one entry of UMassSettings' ModuleSettings map: the module label as the header and the settings
 * object's properties as children, with metadata-opted-in processor arrays (e.g. UMassEntitySettings'
 * ProcessorCDOs) handed off to FMassProcessorListBuilder - top-level properties only, see that class's comment.
 */
class FMassModuleSettingsBuilder : public IDetailCustomNodeBuilder
{
public:
	FMassModuleSettingsBuilder(const TSharedRef<IPropertyHandle>& InSettingsObjectHandle, const FName InName, const FText& InLabel);

	virtual void GenerateHeaderRowContent(FDetailWidgetRow& NodeRow) override;
	virtual void GenerateChildContent(IDetailChildrenBuilder& ChildrenBuilder) override;
	virtual FName GetName() const override { return Name; }

	/** The default null implementation would leave the node without a property path, disabling focus navigation, copy/paste and reset-to-default. */
	virtual TSharedPtr<IPropertyHandle> GetPropertyHandle() const override { return SettingsObjectHandle; }

protected:
	/** Adds the properties found under InSettingsObjectHandle, recursing through object nodes and rebuilding category nodes as groups. */
	void AddSettingsObjectChildren(IDetailChildrenBuilder& ChildrenBuilder, const TSharedRef<IPropertyHandle>& InSettingsObjectHandle);

	/**
	 * Adds one category node's properties into Group, mirroring the category sub-headers of the default
	 * instanced-object view. InCategoryDepth is InCategoryHandle's nesting depth (1 for top-level categories),
	 * used to derive stable group keys for nested categories.
	 */
	void AddCategoryChildren(IDetailGroup& Group, const TSharedRef<IPropertyHandle>& InCategoryHandle, const int32 InCategoryDepth);

	TSharedRef<IPropertyHandle> SettingsObjectHandle;
	FName Name;
	FText Label;
};

/**
 * Presents UMassEntitySettings' ProcessorCDOs array as sub-groups keyed on the grouping mode picked in the
 * list's dropdown - owning code module (default), processing phase, or no grouping at all. Every mode keeps
 * the per-processor summary column. Each row carries a FilterString of the processor's name, module and
 * summary, so the details panel's built-in search filters the list. The grouping mode lives on the builder -
 * seeded from UMassProcessorListEditorSettings and written back on change - so concurrently open lists stay
 * self-consistent; changing it regenerates only the list's children, so the rest of the page keeps its
 * expansion and search state. Edits to a processor's properties, changes to the array itself and transactions
 * touching a listed processor (undo, redo, or a transacted edit made outside this panel) regenerate the children
 * too, keeping each row's group, summary and the group counts in agreement. A panel edit regenerates at once, so
 * the row has moved when the edit returns; the transaction and count-change paths regenerate on the node's tick,
 * after the transaction system has finished with every object involved.
 *
 * The opt-in only takes effect for arrays sitting directly under their settings object, which the
 * collapseCategories default inherited from UMassModuleSettings guarantees; on a dontCollapseCategories
 * settings class (e.g. UMassCrowdSettings) the array would land under a category node, where the hand-off
 * is unsupported and degrades to the default row with an ensure (see FMassModuleSettingsBuilder::AddCategoryChildren).
 */
class FMassProcessorListBuilder : public IDetailCustomNodeBuilder, public TSharedFromThis<FMassProcessorListBuilder>
{
public:
	explicit FMassProcessorListBuilder(const TSharedRef<IPropertyHandle>& InProcessorCDOsHandle);
	virtual ~FMassProcessorListBuilder() override;

	virtual void SetOnRebuildChildren(FSimpleDelegate InOnRegenerateChildren) override;
	virtual void GenerateHeaderRowContent(FDetailWidgetRow& NodeRow) override;
	virtual void GenerateChildContent(IDetailChildrenBuilder& ChildrenBuilder) override;
	virtual FName GetName() const override { return NodeName; }
	virtual void Tick(float DeltaTime) override;

	/** Unconditionally true: the details tree registers the node as tickable only if this holds when it creates the node, and re-checks it every frame before forwarding the tick, so the deferred regeneration needs a steady answer whether or not one is pending at that moment. */
	virtual bool RequiresTick() const override { return true; }

	/** The default null implementation would leave the node without a property path, disabling focus navigation, copy/paste and reset-to-default. */
	virtual TSharedPtr<IPropertyHandle> GetPropertyHandle() const override { return ProcessorCDOsHandle; }

protected:
	/** Regenerates the list at once so the changed processor's row reflects its new group/summary, revealing it in its new group. */
	void OnProcessorPropertyChanged(const FPropertyChangedEvent& PropertyChangedEvent);

	/** Queues a regeneration when the array changes without a details-panel edit (e.g. OnModulePackagesUnloaded pruning entries), keeping the rows in agreement with the polled header count. */
	void OnNumProcessorsChanged();

	/**
	 * Queues a regeneration for an undo, redo or finalized transaction that touched a listed processor (or a
	 * nested subobject of one) or the array property itself - the paths the property-node notifications never
	 * see, which otherwise leave the baked rows stale.
	 */
	void HandleObjectTransacted(UObject* Object, const FTransactionObjectEvent& TransactionEvent);

	/** Whether Processor is one of the array's current elements. */
	bool IsListedProcessor(const UMassProcessor& Processor) const;

	/** Marks the children stale; Tick performs the actual regeneration. */
	void RequestRegenerate();

	TSharedRef<IPropertyHandle> ProcessorCDOsHandle;

	/** Node name, doubling as the category-global persisted expansion key; qualified by the owning instance's class (or the declaring struct when the handle exposes no outer objects) so same-named opted-in lists on other module sections keep separate expansion state. */
	FName NodeName;

	/** This builder's grouping mode, seeded from UMassProcessorListEditorSettings; per builder so other live lists keep their own consistent view. */
	EMassProcessorGrouping Grouping;

	/** Regenerates this node's children; bound by the details layout via SetOnRebuildChildren. */
	FSimpleDelegate OnRegenerateChildren;

	/** The processor whose group should start expanded on the next child generation, so an edit that moves a row between groups never hides it. */
	TWeakObjectPtr<const UMassProcessor> ProcessorToReveal;

	/** Unregistered in the destructor; the array's property node outlives this builder across layout rebuilds. */
	FDelegateHandle OnNumProcessorsChangedHandle;

	/** Unregistered in the destructor; the global transaction multicast outlives every builder. */
	FDelegateHandle OnObjectTransactedHandle;

	/** Set by the transaction and count-change paths, consumed by Tick, so a frame's worth of notifications regenerates the children once. */
	bool bRegeneratePending = false;

	/** Whether the property-node multicasts are already bound; SetOnRebuildChildren runs again when the details tree wraps this reused builder in a fresh tree node, and the property node underneath is unchanged, so rebinding its add-only multicasts would accumulate duplicates. The transaction multicast is bound under the same guard because AddSP needs the shared reference the constructor cannot provide. */
	bool bPropertyNodeCallbacksBound = false;

	/** Backing storage for the grouping dropdown; SComboBox holds a raw pointer to its options array. */
	TArray<TSharedPtr<EMassProcessorGrouping>> GroupingOptions;
};
