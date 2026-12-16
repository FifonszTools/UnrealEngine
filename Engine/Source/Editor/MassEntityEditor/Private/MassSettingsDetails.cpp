// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassSettingsDetails.h"

#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "IDetailChildrenBuilder.h"
#include "IDetailGroup.h"
#include "IDetailPropertyRow.h"
#include "Internationalization/Text.h"
#include "MassEntitySettings.h"
#include "Mass/ProcessingTypes.h"
#include "Mass/Processor.h"
#include "MassSettings.h"
#include "Misc/Optional.h"
#include "Misc/TransactionObjectEvent.h"
#include "PropertyHandle.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "Mass"

namespace UE::Mass::Editor::Private
{
	FString GetOwningModuleName(const UMassProcessor& Processor)
	{
		// native processors live in script packages ("/Script/MassMovement"); blueprint-derived ones
		// fall back to their asset name, which is just as recognizable a bucket for grouping
		const FString PackageName = Processor.GetClass()->GetOutermost()->GetName();
		FString ModuleName;
		return PackageName.Split(TEXT("/"), nullptr, &ModuleName, ESearchCase::IgnoreCase, ESearchDir::FromEnd)
			? ModuleName
			: PackageName;
	}

	/** Single source for the phase -> text mapping shared by the description, grouping and search strings. */
	FText GetProcessingPhaseLabel(const EMassProcessingPhase Phase)
	{
		return Phase == EMassProcessingPhase::MAX
			? LOCTEXT("ProcessorPhaseUnspecified", "Unspecified Phase")
			: StaticEnum<EMassProcessingPhase>()->GetDisplayNameTextByValue(static_cast<int64>(Phase));
	}

	/**
	 * The phase text for a processor with the name-overrides-enum rule applied: the well-known phase's display
	 * name when the membership resolves to one, the declared name verbatim for a name-registered phase.
	 */
	FText GetProcessorPhaseLabel(const TNotNull<const UMassProcessor*> Processor)
	{
		const EMassProcessingPhase ResolvedPhase = Processor->GetResolvedProcessingPhase();
		if (ResolvedPhase == EMassProcessingPhase::MAX && Processor->GetProcessingPhaseName().IsNone() == false)
		{
			return FText::FromName(Processor->GetProcessingPhaseName());
		}
		return GetProcessingPhaseLabel(ResolvedPhase);
	}

	FText GetProcessorDescription(const UMassProcessor& Processor)
	{
		TArray<FText> Parts;
		if (Processor.GetResolvedProcessingPhase() != EMassProcessingPhase::MAX || Processor.GetProcessingPhaseName().IsNone() == false)
		{
			Parts.Add(GetProcessorPhaseLabel(&Processor));
		}
		if (!Processor.GetExecutionOrder().ExecuteInGroup.IsNone())
		{
			Parts.Add(FText::FromName(Processor.GetExecutionOrder().ExecuteInGroup));
		}
		if (!Processor.ShouldAutoAddToGlobalList())
		{
			Parts.Add(LOCTEXT("ProcessorNotAutoRegistered", "not auto-registered"));
		}
		return FText::Join(FText::FromString(TEXT(" \u2022 ")), Parts);
	}

	FText GetProcessorGroupingLabel(const EMassProcessorGrouping Grouping)
	{
		return StaticEnum<EMassProcessorGrouping>()->GetDisplayNameTextByValue(static_cast<int64>(Grouping));
	}

	/**
	 * Key identifying a processor's sub-group. It becomes the group's FName - which persists expansion
	 * state - so it is derived from stable, culture-invariant sources rather than the localized label.
	 */
	FString GetProcessorGroupKey(const UMassProcessor& Processor, const FString& ModuleName, const EMassProcessorGrouping Grouping)
	{
		if (Grouping == EMassProcessorGrouping::ProcessingPhase)
		{
			const EMassProcessingPhase ResolvedPhase = Processor.GetResolvedProcessingPhase();
			if (ResolvedPhase == EMassProcessingPhase::MAX && Processor.GetProcessingPhaseName().IsNone() == false)
			{
				return Processor.GetProcessingPhaseName().ToString();
			}
			return StaticEnum<EMassProcessingPhase>()->GetNameStringByValue(static_cast<int64>(ResolvedPhase));
		}
		return ModuleName;
	}

	FText GetProcessorGroupLabel(const UMassProcessor& Processor, const FString& ModuleName, const EMassProcessorGrouping Grouping)
	{
		if (Grouping == EMassProcessorGrouping::ProcessingPhase)
		{
			return GetProcessorPhaseLabel(&Processor);
		}
		return FText::FromString(ModuleName);
	}

	FName FindFirstDescendantCategoryPath(const TSharedRef<IPropertyHandle>& InCategoryHandle)
	{
		uint32 NumChildren = 0;
		InCategoryHandle->GetNumChildren(NumChildren);

		for (uint32 ChildIndex = 0; ChildIndex < NumChildren; ++ChildIndex)
		{
			const TSharedPtr<IPropertyHandle> ChildHandle = InCategoryHandle->GetChildHandle(ChildIndex);
			if (ChildHandle.IsValid() == false)
			{
				continue;
			}
			if (ChildHandle->GetProperty() != nullptr)
			{
				return ChildHandle->GetDefaultCategoryName();
			}
			if (ChildHandle->IsCategoryHandle())
			{
				const FName NestedPath = FindFirstDescendantCategoryPath(ChildHandle.ToSharedRef());
				if (NestedPath.IsNone() == false)
				{
					return NestedPath;
				}
			}
		}
		return NAME_None;
	}

	/**
	 * Stable identifier for a category node, used for group FNames whose persisted expansion state must
	 * survive editor language switches (the display name is localized) and distinguish a nested category
	 * from a same-named top-level one (the display name is truncated to the path leaf). Category handles
	 * don't expose their raw name, so it is recovered from the Category metadata of the first property
	 * underneath - always the full path, e.g. "Mass|LOD" - and cut to the node's depth. Categories with
	 * no property descendants fall back to the display name's source string - stable across language
	 * switches, though not depth-qualified like the recovered path.
	 */
	FString GetCategoryGroupKey(const TSharedRef<IPropertyHandle>& InCategoryHandle, const int32 InCategoryDepth)
	{
		// NAME_None stringifies to "None" rather than an empty string, which would survive the parse below
		// and collapse every path-less category onto one shared "None" key
		const FName DescendantCategoryPath = FindFirstDescendantCategoryPath(InCategoryHandle);

		TArray<FString> PathSegments;
		if (DescendantCategoryPath.IsNone() == false)
		{
			DescendantCategoryPath.ToString().ParseIntoArray(PathSegments, TEXT("|"));
			if (PathSegments.Num() > InCategoryDepth)
			{
				PathSegments.SetNum(InCategoryDepth);
			}
		}

		if (PathSegments.Num() > 0)
		{
			return FString::Join(PathSegments, TEXT("|"));
		}

		// no category path to recover - fall back to the display name's source string, which unlike the
		// localized text doesn't change with the editor language
		return FTextInspector::GetSourceStringRef(InCategoryHandle->GetPropertyDisplayName());
	}

	/** Walks up the handle chain to the property directly owned by a UClass, whose flags decide config-ness for the whole subtree. */
	const FProperty* FindClassOwnedMemberProperty(const TSharedPtr<IPropertyHandle>& InHandle)
	{
		for (TSharedPtr<IPropertyHandle> Handle = InHandle; Handle.IsValid(); Handle = Handle->GetParentHandle())
		{
			const FProperty* Property = Handle->GetProperty();
			if (Property != nullptr && Property->GetOwner<UClass>() != nullptr)
			{
				return Property;
			}
		}
		return nullptr;
	}

	/**
	 * Config-default string for a (possibly nested) property of a processor CDO; mirrors FSettingsEditorCustomization.
	 * A throwaway object built like a CDO holds the on-disk config values, untouched by unsaved edits sitting on the real CDO.
	 * Cached per class and property path, so the baseline is deliberately session-relative: the config state at first evaluation, unmoved by later saves.
	 * An unset cache entry means the default object has no matching value.
	 * Restricted to UMassProcessor owners: the recipe runs PostInitProperties, and a UMassModuleSettings temp would hijack the live UMassSettings::ModuleSettings entry.
	 */
	bool GetProcessorConfigDefaultString(const TSharedPtr<IPropertyHandle>& InHandle, FString& OutDefaultValue)
	{
		TArray<UObject*> OuterObjects;
		InHandle->GetOuterObjects(OuterObjects);
		// multi-object editing has no single default to diff against
		if (OuterObjects.Num() != 1 || OuterObjects[0] == nullptr)
		{
			return false;
		}

		UClass& OwnerClass = *OuterObjects[0]->GetClass();
		if (OuterObjects[0]->IsA<UMassProcessor>() == false
			|| OwnerClass.HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists))
		{
			return false;
		}

		static TMap<FString, TMap<FString, TOptional<FString>>> DefaultValuesPerClass;
		TMap<FString, TOptional<FString>>& ClassDefaults = DefaultValuesPerClass.FindOrAdd(OwnerClass.GetPathName());

		const FString PropertyPath = InHandle->GeneratePathToProperty();
		if (const TOptional<FString>* CachedDefault = ClassDefaults.Find(PropertyPath))
		{
			if (CachedDefault->IsSet())
			{
				OutDefaultValue = CachedDefault->GetValue();
				return true;
			}
			return false;
		}

		TOptional<FString>& DefaultValue = ClassDefaults.Add(PropertyPath);

		// RF_ClassDefaultObject makes FObjectInitializer::PostConstructInit run LoadConfig on top of the constructor defaults
		UObject* ConfigDefaultObject = StaticAllocateObject(&OwnerClass, GetTransientPackage(), NAME_None, EObjectFlags(RF_ClassDefaultObject | RF_Transient));

		EObjectInitializerOptions InitOptions = EObjectInitializerOptions::None;
		if (!OwnerClass.HasAnyClassFlags(CLASS_Native | CLASS_Intrinsic))
		{
			// Blueprint CDOs have their properties always initialized.
			InitOptions |= EObjectInitializerOptions::InitializeProperties;
		}
		(*OwnerClass.ClassConstructor)(FObjectInitializer(ConfigDefaultObject, /*InObjectArchetype=*/nullptr, InitOptions));

		// the property node chain resolves addresses relative to the nearest object node, so a standalone processor object works at any depth
		// null when the shapes differ, e.g. a dynamic-array element the default array is too short for
		if (const uint8* DefaultAddress = InHandle->GetValueBaseAddress(reinterpret_cast<uint8*>(ConfigDefaultObject)))
		{
			FString Value;
			InHandle->GetProperty()->ExportTextItem_Direct(Value, DefaultAddress, /*DefaultValue=*/nullptr, /*Parent=*/nullptr, PPF_None);
			DefaultValue = MoveTemp(Value);
		}

		ConfigDefaultObject->MarkAsGarbage();

		if (DefaultValue.IsSet())
		{
			OutDefaultValue = DefaultValue.GetValue();
			return true;
		}
		return false;
	}

	bool IsProcessorResetToDefaultVisible(TSharedPtr<IPropertyHandle> InHandle)
	{
		if (InHandle.IsValid() == false || InHandle->IsValidHandle() == false || InHandle->GetProperty() == nullptr)
		{
			return false;
		}

		const FProperty* MemberProperty = FindClassOwnedMemberProperty(InHandle);
		if (MemberProperty == nullptr || MemberProperty->HasAnyPropertyFlags(CPF_Config | CPF_GlobalConfig) == false)
		{
			// non-config rows keep the stock behavior the override would otherwise mask
			return InHandle->CanResetToDefault();
		}

		if (InHandle->IsEditConst())
		{
			return false;
		}

		// static-array header rows aggregate their elements; the per-element child rows carry the arrow
		if (InHandle->GetProperty()->ArrayDim > 1 && InHandle->GetArrayIndex() == INDEX_NONE)
		{
			return false;
		}

		FString DefaultValue;
		if (GetProcessorConfigDefaultString(InHandle, DefaultValue) == false)
		{
			return false;
		}

		FString CurrentValue;
		constexpr EPropertyPortFlags PortFlags = PPF_None;
		if (InHandle->GetValueAsFormattedString(CurrentValue, PortFlags) != FPropertyAccess::Success)
		{
			return false;
		}

		return CurrentValue.Equals(DefaultValue, ESearchCase::CaseSensitive) == false;
	}

	void OnProcessorResetToDefault(TSharedPtr<IPropertyHandle> InHandle)
	{
		if (InHandle.IsValid() == false || InHandle->IsValidHandle() == false || InHandle->GetProperty() == nullptr)
		{
			return;
		}

		const FProperty* MemberProperty = FindClassOwnedMemberProperty(InHandle);
		if (MemberProperty == nullptr || MemberProperty->HasAnyPropertyFlags(CPF_Config | CPF_GlobalConfig) == false)
		{
			InHandle->ResetToDefault();
			return;
		}

		FString DefaultValue;
		if (GetProcessorConfigDefaultString(InHandle, DefaultValue))
		{
			// runs the full edit path (transaction, Pre/PostEditChange), matching a manual edit to the same value
			InHandle->SetValueFromFormattedString(DefaultValue);
		}
	}

	/**
	 * Reset-to-default override giving processor properties the "differs from default" arrow.
	 * The stock arrow cannot appear here: FPropertyHandleBase::CanResetToDefault vetoes CPF_Config properties, and a CDO's archetype is not a meaningful default anyway.
	 * FSettingsEditorCustomization only covers the section object's own top-level properties, so this list installs the equivalent override itself.
	 * Propagates to children so the auto-generated rows under each element row pick it up.
	 */
	FResetToDefaultOverride CreateProcessorResetToDefaultOverride()
	{
		return FResetToDefaultOverride::Create(
			FIsResetToDefaultVisible::CreateStatic(&IsProcessorResetToDefaultVisible),
			FResetToDefaultHandler::CreateStatic(&OnProcessorResetToDefault),
			/*InPropagateToChildren=*/true);
	}

	/** The processor an edit or transaction belongs to: the object itself, or the owner of a nested instanced subobject. */
	const UMassProcessor* FindOwningProcessor(const UObject* Object)
	{
		const UMassProcessor* Processor = Cast<const UMassProcessor>(Object);
		if (Processor == nullptr && Object != nullptr)
		{
			Processor = Object->GetTypedOuter<UMassProcessor>();
		}
		return Processor;
	}
} // namespace UE::Mass::Editor::Private

TSharedRef<IDetailCustomization> FMassSettingsDetails::MakeInstance()
{
	return MakeShareable(new FMassSettingsDetails);
}

void FMassSettingsDetails::CustomizeDetails(IDetailLayoutBuilder& DetailBuilder)
{
	const TSharedRef<IPropertyHandle> ModuleSettingsHandle = DetailBuilder.GetProperty(GET_MEMBER_NAME_CHECKED(UMassSettings, ModuleSettings));
	if (ensureMsgf(ModuleSettingsHandle->AsMap().IsValid()
		, TEXT("UMassSettings.ModuleSettings did not resolve to a map handle; leaving the default presentation.")) == false)
	{
		return;
	}

	DetailBuilder.HideProperty(ModuleSettingsHandle);

	IDetailCategoryBuilder& MassCategory = DetailBuilder.EditCategory(TEXT("Mass"));

	MassCategory.AddCustomBuilder(MakeShared<FMassModuleSettingsListBuilder>(ModuleSettingsHandle));
}

FMassModuleSettingsListBuilder::FMassModuleSettingsListBuilder(const TSharedRef<IPropertyHandle>& InModuleSettingsHandle)
	: ModuleSettingsHandle(InModuleSettingsHandle)
{
}

FMassModuleSettingsListBuilder::~FMassModuleSettingsListBuilder()
{
	// the map's property node outlives this builder across layout rebuilds, so the binding must not be left behind
	if (const TSharedPtr<IPropertyHandleMap> ModuleSettingsMap = ModuleSettingsHandle->AsMap())
	{
		ModuleSettingsMap->UnregisterOnNumElementsChanged(OnNumModulesChangedHandle);
	}
}

void FMassModuleSettingsListBuilder::SetOnRebuildChildren(FSimpleDelegate InOnRegenerateChildren)
{
	OnRegenerateChildren = InOnRegenerateChildren;

	// a module registering or unloading its settings changes the map without a details-panel edit; hiding
	// the map discarded the default row's rebuild hook, so without this the baked sections drift from the
	// map until the page is reopened (new modules never appear, unloaded ones linger with dead objects).
	// The delegate is the map node's add-only rebuild multicast - bind once here, not per generation
	if (const TSharedPtr<IPropertyHandleMap> ModuleSettingsMap = ModuleSettingsHandle->AsMap())
	{
		// tree-node rebuilds wrap this reused builder in a fresh details tree node while the property node
		// underneath is unchanged, so drop the previous binding first - duplicates would otherwise accumulate
		// on the add-only multicast
		ModuleSettingsMap->UnregisterOnNumElementsChanged(OnNumModulesChangedHandle);
		OnNumModulesChangedHandle = ModuleSettingsMap->SetOnNumElementsChanged(FSimpleDelegate::CreateSP(this, &FMassModuleSettingsListBuilder::OnNumModulesChanged));
	}
}

void FMassModuleSettingsListBuilder::GenerateHeaderRowContent(FDetailWidgetRow& NodeRow)
{
	// deliberately empty: a header row without content makes the details tree show only the children,
	// keeping the module sections directly under the Mass category with no extra row or nesting level
}

FName FMassModuleSettingsListBuilder::GetName() const
{
	const FProperty* Property = ModuleSettingsHandle->GetProperty();
	return Property ? Property->GetFName() : FName("ModuleSettings");
}

void FMassModuleSettingsListBuilder::GenerateChildContent(IDetailChildrenBuilder& ChildrenBuilder)
{
	uint32 NumModules = 0;
	ModuleSettingsHandle->GetNumChildren(NumModules);

	for (uint32 ModuleIndex = 0; ModuleIndex < NumModules; ++ModuleIndex)
	{
		const TSharedPtr<IPropertyHandle> ValueHandle = ModuleSettingsHandle->GetChildHandle(ModuleIndex);
		if (ValueHandle.IsValid() == false)
		{
			continue;
		}

		UObject* ModuleObject = nullptr;
		if (ValueHandle->GetValue(ModuleObject) != FPropertyAccess::Success || ModuleObject == nullptr)
		{
			continue;
		}

		FName ModuleKey;
		if (const TSharedPtr<IPropertyHandle> KeyHandle = ValueHandle->GetKeyHandle())
		{
			KeyHandle->GetValue(ModuleKey);
		}
		const FText ModuleLabel = ModuleKey.IsNone() ? FText::FromString(ModuleObject->GetClass()->GetName()) : FText::FromName(ModuleKey);

		ChildrenBuilder.AddCustomBuilder(MakeShared<FMassModuleSettingsBuilder>(ValueHandle.ToSharedRef(), ModuleObject->GetClass()->GetFName(), ModuleLabel));
	}
}

void FMassModuleSettingsListBuilder::OnNumModulesChanged()
{
	OnRegenerateChildren.ExecuteIfBound();
}

FMassModuleSettingsBuilder::FMassModuleSettingsBuilder(const TSharedRef<IPropertyHandle>& InSettingsObjectHandle, const FName InName, const FText& InLabel)
	: SettingsObjectHandle(InSettingsObjectHandle)
	, Name(InName)
	, Label(InLabel)
{
}

void FMassModuleSettingsBuilder::GenerateHeaderRowContent(FDetailWidgetRow& NodeRow)
{
	NodeRow.FilterString(Label);
	NodeRow.NameContent()
	[
		SNew(STextBlock)
		.Text(Label)
		.Font(IDetailLayoutBuilder::GetDetailFontBold())
	];
}

void FMassModuleSettingsBuilder::GenerateChildContent(IDetailChildrenBuilder& ChildrenBuilder)
{
	AddSettingsObjectChildren(ChildrenBuilder, SettingsObjectHandle);
}

void FMassModuleSettingsBuilder::AddSettingsObjectChildren(IDetailChildrenBuilder& ChildrenBuilder, const TSharedRef<IPropertyHandle>& InSettingsObjectHandle)
{
	using namespace UE::Mass::Editor::Private;

	uint32 NumChildren = 0;
	InSettingsObjectHandle->GetNumChildren(NumChildren);

	for (uint32 ChildIndex = 0; ChildIndex < NumChildren; ++ChildIndex)
	{
		const TSharedPtr<IPropertyHandle> ChildHandle = InSettingsObjectHandle->GetChildHandle(ChildIndex);
		if (ChildHandle.IsValid() == false)
		{
			continue;
		}

		// rebuild the category sub-headers the default instanced-object view gives a dontCollapseCategories
		// settings class; the settings-class-name prefix keeps same-named categories on different module sections
		// from colliding in the persisted expansion state, whose keys are category-global (the class name rather
		// than the map key, which is derived from mutable DisplayName metadata)
		if (ChildHandle->IsCategoryHandle())
		{
			const FString CategoryKey = Name.ToString() + TEXT(".") + GetCategoryGroupKey(ChildHandle.ToSharedRef(), /*InCategoryDepth=*/1);
			IDetailGroup& CategoryGroup = ChildrenBuilder.AddGroup(FName(*CategoryKey), ChildHandle->GetPropertyDisplayName());
			AddCategoryChildren(CategoryGroup, ChildHandle.ToSharedRef(), /*InCategoryDepth=*/1);
		}
		// object nodes don't carry a property themselves - recurse to reach the actual properties
		else if (ChildHandle->GetProperty() == nullptr)
		{
			AddSettingsObjectChildren(ChildrenBuilder, ChildHandle.ToSharedRef());
		}
		// opt-in via property metadata (see UMassEntitySettings::ProcessorCDOs) rather than a property name,
		// so unrelated same-named arrays on other module settings keep their default presentation
		else if (ChildHandle->HasMetaData(UE::Mass::ProcessorListMetadataKey) && ChildHandle->AsArray().IsValid())
		{
			ChildrenBuilder.AddCustomBuilder(MakeShared<FMassProcessorListBuilder>(ChildHandle.ToSharedRef()));
		}
		else
		{
			ChildrenBuilder.AddProperty(ChildHandle.ToSharedRef());
		}
	}
}

void FMassModuleSettingsBuilder::AddCategoryChildren(IDetailGroup& Group, const TSharedRef<IPropertyHandle>& InCategoryHandle, const int32 InCategoryDepth)
{
	using namespace UE::Mass::Editor::Private;

	uint32 NumChildren = 0;
	InCategoryHandle->GetNumChildren(NumChildren);

	for (uint32 ChildIndex = 0; ChildIndex < NumChildren; ++ChildIndex)
	{
		const TSharedPtr<IPropertyHandle> ChildHandle = InCategoryHandle->GetChildHandle(ChildIndex);
		if (ChildHandle.IsValid() == false)
		{
			continue;
		}

		if (ChildHandle->IsCategoryHandle())
		{
			const FString CategoryKey = Name.ToString() + TEXT(".") + GetCategoryGroupKey(ChildHandle.ToSharedRef(), InCategoryDepth + 1);
			AddCategoryChildren(Group.AddGroup(FName(*CategoryKey), ChildHandle->GetPropertyDisplayName()), ChildHandle.ToSharedRef(), InCategoryDepth + 1);
		}
		else if (ChildHandle->GetProperty() == nullptr)
		{
			AddCategoryChildren(Group, ChildHandle.ToSharedRef(), InCategoryDepth);
		}
		else
		{
			// groups can't host custom node builders, so an opted-in processor list nested under a category
			// cannot get the grouped presentation - degrade loudly rather than quietly falling back to the
			// default array row
			ensureMsgf(ChildHandle->HasMetaData(UE::Mass::ProcessorListMetadataKey) == false
				, TEXT("%s is tagged %s but sits under a category; the grouped processor presentation only supports top-level properties.")
				, *ChildHandle->GetProperty()->GetName(), *UE::Mass::ProcessorListMetadataKey.ToString());
			Group.AddPropertyRow(ChildHandle.ToSharedRef());
		}
	}
}

FMassProcessorListBuilder::FMassProcessorListBuilder(const TSharedRef<IPropertyHandle>& InProcessorCDOsHandle)
	: ProcessorCDOsHandle(InProcessorCDOsHandle)
	, Grouping(GetDefault<UMassProcessorListEditorSettings>()->Grouping)
{
	// the node name doubles as the persisted expansion key, which is category-global
	// (FDetailCategoryImpl::SaveExpansionState keys on category path + node name alone), so a bare property
	// name would make two same-named metadata-opted-in lists share expansion state; qualify it with the
	// owning settings object's class, mirroring the class-prefixed category keys
	const FProperty* Property = ProcessorCDOsHandle->GetProperty();
	const FString PropertyName = Property != nullptr ? Property->GetName() : FString(TEXT("ProcessorCDOs"));

	TArray<UObject*> OuterObjects;
	ProcessorCDOsHandle->GetOuterObjects(OuterObjects);
	const UObject* OwnerObject = OuterObjects.Num() > 0 ? OuterObjects[0] : nullptr;
	// prefer the instance's class - the property's owner struct could be a shared base declaring the array
	// for several settings classes - but let the declaring struct qualify a handle without outer objects
	const UStruct* OwnerStruct = Property != nullptr ? Property->GetOwnerStruct() : nullptr;
	const FString OwnerName = OwnerObject != nullptr
		? OwnerObject->GetClass()->GetName()
		: (OwnerStruct != nullptr ? OwnerStruct->GetName() : FString());
	NodeName = OwnerName.IsEmpty() ? FName(*PropertyName) : FName(*(OwnerName + TEXT(".") + PropertyName));
}

FMassProcessorListBuilder::~FMassProcessorListBuilder()
{
	// the array's property node outlives this builder across layout rebuilds, so the binding must not be left
	// behind; the changed-with-data multicast has no unregister API and relies on the node compacting the
	// stale binding instead
	if (const TSharedPtr<IPropertyHandleArray> ProcessorsArrayHandle = ProcessorCDOsHandle->AsArray())
	{
		ProcessorsArrayHandle->UnregisterOnNumElementsChanged(OnNumProcessorsChangedHandle);
	}
	FCoreUObjectDelegates::OnObjectTransacted.Remove(OnObjectTransactedHandle);
}

void FMassProcessorListBuilder::SetOnRebuildChildren(FSimpleDelegate InOnRegenerateChildren)
{
	// tree-node rebuilds wrap this reused builder in a fresh details tree node; the rebuild delegate has to
	// track that new tree node, but the property node underneath is unchanged and its multicasts below are
	// add-only (the changed-with-data one has no unregister API at all), so they are bound on the first call
	// only - both route through the current OnRegenerateChildren, so nothing else needs rebinding
	OnRegenerateChildren = InOnRegenerateChildren;

	if (bPropertyNodeCallbacksBound)
	{
		return;
	}
	bPropertyNodeCallbacksBound = true;

	// covers edits made through the expanded rows (phase, execution order, ...), which can change a row's
	// group, summary and the group counts - all baked at generation time, so the list has to regenerate to
	// stay truthful. Bound once here rather than per element in GenerateChildContent: these are add-only
	// multicasts on property nodes that outlive a child regeneration, so per-generation bindings accumulate.
	// The changed-with-data broadcast walks up the parent chain, so the array node sees every element edit.
	ProcessorCDOsHandle->SetOnChildPropertyValueChangedWithData(TDelegate<void(const FPropertyChangedEvent&)>::CreateSP(
		this, &FMassProcessorListBuilder::OnProcessorPropertyChanged));

	// the header count polls the array while the rows are baked; without this the two drift apart when the
	// array changes without a details-panel edit (e.g. OnModulePackagesUnloaded pruning the entries of an
	// unloaded module)
	if (const TSharedPtr<IPropertyHandleArray> ProcessorsArrayHandle = ProcessorCDOsHandle->AsArray())
	{
		OnNumProcessorsChangedHandle = ProcessorsArrayHandle->SetOnNumElementsChanged(FSimpleDelegate::CreateSP(this, &FMassProcessorListBuilder::OnNumProcessorsChanged));
	}

	// undo and redo restore the processors' properties without any property-node notification (the details
	// view only invalidates its cached values), and the owning settings object sees a property-less
	// PostEditChange it ignores. The editor's post-undo delegates would cover undo and redo, but only the
	// per-object transaction multicast also reports finalized transactions made outside this panel, and it
	// lets each builder filter down to the processors it lists
	OnObjectTransactedHandle = FCoreUObjectDelegates::OnObjectTransacted.AddSP(this, &FMassProcessorListBuilder::HandleObjectTransacted);
}

void FMassProcessorListBuilder::GenerateHeaderRowContent(FDetailWidgetRow& NodeRow)
{
	using namespace UE::Mass::Editor::Private;

	// the header row survives child regenerations (only a fresh details tree node rebuilds it, reusing this
	// builder), so the count polls the array instead of baking a value that would go stale when the list changes
	const TWeakPtr<FMassProcessorListBuilder> WeakThis = AsWeak();
	const auto ProcessorsGroupLabel = TAttribute<FText>::CreateLambda([WeakThis]()
	{
		const TSharedPtr<FMassProcessorListBuilder> PinnedThis = WeakThis.Pin();
		if (PinnedThis.IsValid() == false)
		{
			return FText::GetEmpty();
		}

		uint32 NumElements = 0;
		if (const TSharedPtr<IPropertyHandleArray> ProcessorsArrayHandle = PinnedThis->ProcessorCDOsHandle->AsArray())
		{
			ProcessorsArrayHandle->GetNumElements(NumElements);
		}
		return FText::Format(LOCTEXT("ProcessorListHeaderFmt", "{0} ({1})")
			, PinnedThis->ProcessorCDOsHandle->GetPropertyDisplayName(), FText::AsNumber(NumElements));
	});

	const UEnum& GroupingEnum = *StaticEnum<EMassProcessorGrouping>();
	GroupingOptions.Reset();
	// NumEnums() - 1 skips the UHT-generated _MAX entry
	for (int32 EnumIndex = 0; EnumIndex < GroupingEnum.NumEnums() - 1; ++EnumIndex)
	{
		GroupingOptions.Add(MakeShared<EMassProcessorGrouping>(static_cast<EMassProcessorGrouping>(GroupingEnum.GetValueByIndex(EnumIndex))));
	}

	const TSharedPtr<EMassProcessorGrouping>* SelectedGroupingOption = GroupingOptions.FindByPredicate(
		[CurrentGrouping = Grouping](const TSharedPtr<EMassProcessorGrouping>& Option) { return *Option == CurrentGrouping; });

	// count-less so a search can't come to depend on a number that changes as processors register
	NodeRow.FilterString(ProcessorCDOsHandle->GetPropertyDisplayName());
	NodeRow.WholeRowContent()
	[
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text(ProcessorsGroupLabel)
			.Font(IDetailLayoutBuilder::GetDetailFont())
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(8.f, 0.f, 0.f, 0.f)
		[
			SNew(SComboBox<TSharedPtr<EMassProcessorGrouping>>)
			.OptionsSource(&GroupingOptions)
			.InitiallySelectedItem(SelectedGroupingOption ? *SelectedGroupingOption : nullptr)
			.ToolTipText(LOCTEXT("ProcessorGroupingTooltip", "Group the processor list by owning code module or processing phase, or show it as a single name-sorted list."))
			.OnGenerateWidget_Lambda([](const TSharedPtr<EMassProcessorGrouping> InOption)
			{
				return SNew(STextBlock)
					.Text(InOption.IsValid() ? GetProcessorGroupingLabel(*InOption) : FText::GetEmpty())
					.Font(IDetailLayoutBuilder::GetDetailFont());
			})
			.OnSelectionChanged_Lambda([WeakThis](const TSharedPtr<EMassProcessorGrouping> InOption, ESelectInfo::Type)
			{
				const TSharedPtr<FMassProcessorListBuilder> PinnedThis = WeakThis.Pin();
				if (PinnedThis.IsValid() && InOption.IsValid())
				{
					// the mode is per builder so other live lists keep their own consistent view;
					// the saved value only seeds the next builder
					PinnedThis->Grouping = *InOption;
					UMassProcessorListEditorSettings* ViewSettings = GetMutableDefault<UMassProcessorListEditorSettings>();
					ViewSettings->Grouping = *InOption;
					ViewSettings->SaveConfig();
					// regenerates only this node's children - the rest of the page keeps its expansion and search state
					PinnedThis->OnRegenerateChildren.ExecuteIfBound();
				}
			})
			[
				// the header row survives child rebuilds, so the label polls the current mode
				SNew(STextBlock)
				.Text_Lambda([WeakThis]()
				{
					const TSharedPtr<FMassProcessorListBuilder> PinnedThis = WeakThis.Pin();
					return PinnedThis.IsValid() ? GetProcessorGroupingLabel(PinnedThis->Grouping) : FText::GetEmpty();
				})
				.Font(IDetailLayoutBuilder::GetDetailFont())
			]
		]
	];
}

void FMassProcessorListBuilder::GenerateChildContent(IDetailChildrenBuilder& ChildrenBuilder)
{
	using namespace UE::Mass::Editor::Private;

	// the call site only constructs this builder for valid arrays (see AddSettingsObjectChildren)
	const TSharedPtr<IPropertyHandleArray> ProcessorsArrayHandle = ProcessorCDOsHandle->AsArray();
	if (ensure(ProcessorsArrayHandle.IsValid()) == false)
	{
		return;
	}

	struct FProcessorEntry
	{
		TSharedRef<IPropertyHandle> ElementHandle;
		const UMassProcessor* Processor;
		FString ModuleName;
		FString GroupKey;
		FText GroupLabel;
		FText DisplayName;
	};

	const EMassProcessorGrouping CurrentGrouping = Grouping;

	uint32 NumElements = 0;
	ProcessorsArrayHandle->GetNumElements(NumElements);

	TArray<FProcessorEntry> Entries;
	Entries.Reserve(NumElements);

	// elements that don't resolve to a processor (e.g. a stale entry around a module unload) get a plain
	// row below the grouped ones, so the list never quietly gets shorter than the count in the header
	TArray<TSharedRef<IPropertyHandle>> UnrecognizedElements;

	for (uint32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
	{
		const TSharedRef<IPropertyHandle> ElementHandle = ProcessorsArrayHandle->GetElement(static_cast<int32>(ElementIndex));

		UObject* ElementObject = nullptr;
		const UMassProcessor* Processor = ElementHandle->GetValue(ElementObject) == FPropertyAccess::Success ? Cast<UMassProcessor>(ElementObject) : nullptr;
		if (Processor == nullptr)
		{
			UnrecognizedElements.Add(ElementHandle);
			continue;
		}

		const FString ModuleName = GetOwningModuleName(*Processor);
		Entries.Add({ElementHandle, Processor, ModuleName
			, GetProcessorGroupKey(*Processor, ModuleName, CurrentGrouping)
			, GetProcessorGroupLabel(*Processor, ModuleName, CurrentGrouping)
			, Processor->GetClass()->GetDisplayNameText()});
	}

	Entries.Sort([CurrentGrouping](const FProcessorEntry& LHS, const FProcessorEntry& RHS)
	{
		switch (CurrentGrouping)
		{
		case EMassProcessorGrouping::Module:
		{
			const int32 ModuleCompare = LHS.ModuleName.Compare(RHS.ModuleName);
			if (ModuleCompare != 0)
			{
				return ModuleCompare < 0;
			}
			break;
		}
		case EMassProcessorGrouping::ProcessingPhase:
			// enum order rather than alphabetical, so groups follow frame execution order; name-registered
			// phases all resolve to MAX and land last, ordered among themselves by declared name
			if (LHS.Processor->GetResolvedProcessingPhase() != RHS.Processor->GetResolvedProcessingPhase())
			{
				return LHS.Processor->GetResolvedProcessingPhase() < RHS.Processor->GetResolvedProcessingPhase();
			}
			if (LHS.Processor->GetProcessingPhaseName() != RHS.Processor->GetProcessingPhaseName())
			{
				return LHS.Processor->GetProcessingPhaseName().LexicalLess(RHS.Processor->GetProcessingPhaseName());
			}
			break;
		default:
			break;
		}
		return LHS.DisplayName.CompareTo(RHS.DisplayName) < 0;
	});

	TMap<FString, int32> GroupCounts;
	for (const FProcessorEntry& Entry : Entries)
	{
		++GroupCounts.FindOrAdd(Entry.GroupKey);
	}

	// an edit can move a row into a collapsed group, where it would seem to vanish; that group starts
	// expanded instead (the row itself keeps its expansion per array element, so it arrives open too)
	FString GroupKeyToReveal;
	if (const UMassProcessor* RevealTarget = ProcessorToReveal.Get())
	{
		if (const FProcessorEntry* RevealEntry = Entries.FindByPredicate(
			[RevealTarget](const FProcessorEntry& Entry) { return Entry.Processor == RevealTarget; }))
		{
			GroupKeyToReveal = RevealEntry->GroupKey;
		}
	}
	ProcessorToReveal.Reset();

	TMap<FString, IDetailGroup*> SubGroups;

	// group FNames are persisted expansion keys and just as category-global as the node name, so they get
	// the same class-qualified prefix to keep two opted-in lists' sub-groups from sharing expansion state
	const FString GroupKeyPrefix = NodeName.ToString() + TEXT(".");

	for (const FProcessorEntry& Entry : Entries)
	{
		IDetailPropertyRow* Row = nullptr;
		if (CurrentGrouping == EMassProcessorGrouping::FlatList)
		{
			Row = &ChildrenBuilder.AddProperty(Entry.ElementHandle);
		}
		else
		{
			IDetailGroup*& Group = SubGroups.FindOrAdd(Entry.GroupKey);
			if (Group == nullptr)
			{
				const FText GroupLabel = FText::Format(LOCTEXT("ProcessorSubGroupFmt", "{0} ({1})")
					, Entry.GroupLabel, FText::AsNumber(GroupCounts[Entry.GroupKey]));
				// the group FName doubles as the persisted expansion key, hence the stable key rather than the label
				Group = &ChildrenBuilder.AddGroup(FName(*(GroupKeyPrefix + Entry.GroupKey)), GroupLabel, /*bStartExpanded=*/Entry.GroupKey == GroupKeyToReveal);
			}
			Row = &Group->AddPropertyRow(Entry.ElementHandle);
		}

		Row->ShowPropertyButtons(false);
		Row->OverrideResetToDefault(CreateProcessorResetToDefaultOverride());

		// a baked snapshot is safe here because edits and transactions on the processors queue a regeneration,
		// and it keeps the description consistent with the row's group and the group counts
		const FText Description = GetProcessorDescription(*Entry.Processor);

		Row->CustomWidget(/*bShowChildren=*/true)
			.FilterString(FText::Format(LOCTEXT("ProcessorFilterFmt", "{0} {1} {2}")
				, Entry.DisplayName, FText::FromString(Entry.ModuleName), Description))
			.NameContent()
			[
				SNew(STextBlock)
				.Text(Entry.DisplayName)
				.ToolTipText(Entry.Processor->GetClass()->GetToolTipText())
				.Font(IDetailLayoutBuilder::GetDetailFontBold())
			]
			.ValueContent()
			[
				SNew(STextBlock)
				.Text(Description)
				.Font(IDetailLayoutBuilder::GetDetailFont())
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			];
	}

	for (const TSharedRef<IPropertyHandle>& ElementHandle : UnrecognizedElements)
	{
		IDetailPropertyRow& Row = ChildrenBuilder.AddProperty(ElementHandle);
		Row.ShowPropertyButtons(false);

		TSharedPtr<SWidget> NameWidget;
		TSharedPtr<SWidget> ValueWidget;
		Row.GetDefaultWidgets(NameWidget, ValueWidget);

		// no default widget to preserve - fall back to a plain label (or an empty value) so the row still
		// reaches the FilterString below and can't vanish under search while the header count includes it
		if (NameWidget.IsValid() == false)
		{
			NameWidget = SNew(STextBlock)
				.Text(ElementHandle->GetPropertyDisplayName())
				.Font(IDetailLayoutBuilder::GetDetailFont());
		}
		if (ValueWidget.IsValid() == false)
		{
			ValueWidget = SNullWidget::NullWidget;
		}

		// the custom row keeps the default widgets and exists only to carry a FilterString - plain property
		// rows expose none, so these would vanish under any active panel search
		Row.CustomWidget(/*bShowChildren=*/true)
			.FilterString(FText::Format(LOCTEXT("UnrecognizedProcessorFilterFmt", "{0} {1}")
				, ProcessorCDOsHandle->GetPropertyDisplayName(), ElementHandle->GetPropertyDisplayName()))
			.NameContent()
			[
				NameWidget.ToSharedRef()
			]
			.ValueContent()
			[
				ValueWidget.ToSharedRef()
			];
	}
}

void FMassProcessorListBuilder::OnProcessorPropertyChanged(const FPropertyChangedEvent& PropertyChangedEvent)
{
	// interactive changes (e.g. slider drags) end with a final ValueSet; regenerating mid-gesture would
	// destroy the widget being dragged
	if ((PropertyChangedEvent.ChangeType & EPropertyChangeType::Interactive) != 0)
	{
		return;
	}

	for (int32 ObjectIndex = 0; ObjectIndex < PropertyChangedEvent.GetNumObjectsBeingEdited(); ++ObjectIndex)
	{
		if (const UMassProcessor* EditedProcessor = UE::Mass::Editor::Private::FindOwningProcessor(PropertyChangedEvent.GetObjectBeingEdited(ObjectIndex)))
		{
			ProcessorToReveal = EditedProcessor;
			break;
		}
	}

	// synchronous, so the row has moved by the time the edit returns to the panel. The transaction this edit
	// finalizes a moment later queues one more rebuild of the same state; that costs one list regeneration per
	// edit and keeps the two paths independent of each other
	OnRegenerateChildren.ExecuteIfBound();
}

void FMassProcessorListBuilder::OnNumProcessorsChanged()
{
	RequestRegenerate();
}

void FMassProcessorListBuilder::HandleObjectTransacted(UObject* Object, const FTransactionObjectEvent& TransactionEvent)
{
	// snapshots are the mid-gesture states of an interactive change; the finalized event that ends the gesture
	// is the one worth a rebuild. Finalized events also cover transacted edits made outside this panel, which
	// never reach OnProcessorPropertyChanged - for the panel's own edits the pending flag folds both into one rebuild
	const ETransactionObjectEventType EventType = TransactionEvent.GetEventType();
	if (EventType != ETransactionObjectEventType::UndoRedo && EventType != ETransactionObjectEventType::Finalized)
	{
		return;
	}

	// every transacted object in the editor passes through here while a list is open, so the class test and the
	// property-name test run before anything that touches the property handles
	if (const UMassProcessor* TransactedProcessor = UE::Mass::Editor::Private::FindOwningProcessor(Object))
	{
		if (IsListedProcessor(*TransactedProcessor))
		{
			// a row whose processor was just killed must not be revealed; the reverse case never arises for CDOs
			if (TransactionEvent.HasPendingKillChange() == false)
			{
				ProcessorToReveal = TransactedProcessor;
			}
			RequestRegenerate();
		}
		return;
	}

	// the owner transacting the array property itself means elements were reassigned without a count change
	// (count changes already arrive through OnNumProcessorsChanged, and the panel cannot add to or remove from an
	// EditFixedSize array); the rows and the group counts are stale just as after a processor edit
	const FProperty* ArrayProperty = ProcessorCDOsHandle->GetProperty();
	if (ArrayProperty != nullptr && TransactionEvent.GetChangedProperties().Contains(ArrayProperty->GetFName()))
	{
		TArray<UObject*> OuterObjects;
		ProcessorCDOsHandle->GetOuterObjects(OuterObjects);
		if (OuterObjects.Contains(Object))
		{
			RequestRegenerate();
		}
	}
}

bool FMassProcessorListBuilder::IsListedProcessor(const UMassProcessor& Processor) const
{
	const TSharedPtr<IPropertyHandleArray> ProcessorsArrayHandle = ProcessorCDOsHandle->AsArray();
	if (ProcessorsArrayHandle.IsValid() == false)
	{
		return false;
	}

	uint32 NumElements = 0;
	ProcessorsArrayHandle->GetNumElements(NumElements);
	for (uint32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
	{
		UObject* ElementObject = nullptr;
		if (ProcessorsArrayHandle->GetElement(static_cast<int32>(ElementIndex))->GetValue(ElementObject) == FPropertyAccess::Success && ElementObject == &Processor)
		{
			return true;
		}
	}
	return false;
}

void FMassProcessorListBuilder::RequestRegenerate()
{
	bRegeneratePending = true;
}

void FMassProcessorListBuilder::Tick(float /*DeltaTime*/)
{
	// deferred past the notification that queued it: a transaction's per-object broadcasts arrive while the
	// transactor is still applying the transaction
	if (bRegeneratePending)
	{
		bRegeneratePending = false;
		OnRegenerateChildren.ExecuteIfBound();
	}
}

#undef LOCTEXT_NAMESPACE
