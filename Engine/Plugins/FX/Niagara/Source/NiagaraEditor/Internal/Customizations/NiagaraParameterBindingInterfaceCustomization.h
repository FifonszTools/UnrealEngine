// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "EdGraph/EdGraphSchema.h"
#include "IPropertyTypeCustomization.h"
#include "Layout/Visibility.h"
#include "StructUtils/InstancedStruct.h"

#define UE_API NIAGARAEDITOR_API

struct FAssetData;
class FAssetThumbnailPool;
class FDetailWidgetRow;
class IDetailChildrenBuilder;
class IPropertyTypeCustomizationUtils;
class SComboButton;
class SGraphActionMenu;
class SNiagaraParameterEditor;
class SWidget;
struct FGraphActionListBuilderBase;
struct FNiagaraParameterBindingInterface;

/** Details customization for any binding deriving FNiagaraParameterBindingInterface. Reads through the interface and edits through the parameter binding asset operations. */
class FNiagaraParameterBindingInterfaceCustomization : public IPropertyTypeCustomization
{
public:
	static UE_API TSharedRef<IPropertyTypeCustomization> MakeInstance();

	virtual void CustomizeHeader(TSharedRef<IPropertyHandle> InPropertyHandle, FDetailWidgetRow& HeaderRow, IPropertyTypeCustomizationUtils& CustomizationUtils) override;
	virtual void CustomizeChildren(TSharedRef<IPropertyHandle> InPropertyHandle, IDetailChildrenBuilder& ChildBuilder, IPropertyTypeCustomizationUtils& CustomizationUtils) override {}

protected:
	/** Fills the header row around the binding widgets, by default the property name and the binding widgets as the value. */
	virtual void BuildHeaderRow(FDetailWidgetRow& HeaderRow, const TSharedRef<SWidget>& ValueContent);

	/** Called after the binding property changes, by an edit here or elsewhere. */
	virtual void OnBindingValueChanged();

	FNiagaraParameterBindingInterface* GetBinding() const;

	TSharedPtr<IPropertyHandle> PropertyHandle;
	TWeakObjectPtr<UObject> WeakOwner;

private:

	bool IsSetToConstant() const;
	bool IsBindingEnabled() const;
	bool IsConstantEnabled() const;
	EVisibility GetBindingVisibility() const;
	EVisibility GetConstantVisibility() const;

	FName GetBoundParameterName() const;
	FText GetConstantValueText() const;
	FText GetTooltipText() const;

	void OnConstantValueChanged();
	void UpdateConstantEditor() const;
	FString GetConstantObjectPath() const;
	void OnConstantObjectChanged(const FAssetData& AssetData);
	void CommitEdit(const FText& TransactionText, bool bWillChange, TFunctionRef<bool(UObject& Owner, FNiagaraParameterBindingInterface& Binding)> Edit);

	TSharedRef<SWidget> OnGetMenuContent();
	void CollectAllActions(FGraphActionListBuilderBase& OutAllActions);
	TSharedRef<SWidget> OnCreateWidgetForAction(struct FCreateWidgetForActionData* const InCreateData);
	void OnActionSelected(const TArray<TSharedPtr<FEdGraphSchemaAction>>& SelectedActions, ESelectInfo::Type InSelectionType);

	EVisibility GetResetToDefaultVisibility() const;
	FReply OnResetToDefaultClicked();

	TSharedPtr<SNiagaraParameterEditor> ConstantValueParameterEditor;
	TSharedPtr<FAssetThumbnailPool> ThumbnailPool;
	TSharedPtr<SComboButton> ConstantComboButton;
	TSharedPtr<SComboButton> BindingComboButton;
	TSharedPtr<SGraphActionMenu> ActionMenu;

	/** The value the constant editor shows, compared with the binding each frame so an undo or scripted edit refreshes it. */
	mutable FInstancedStruct ConstantValueData;

	/** The owner's default for bindings that use one, resolved once: building it constructs a transient owner. */
	FInstancedStruct DefaultBinding;
	bool bIsRevertingIncompatibleBinding = false;

	/** A constant value or object editor was built, so an unbound binding shows it. */
	bool bHasConstantEditor = false;
};

#undef UE_API
