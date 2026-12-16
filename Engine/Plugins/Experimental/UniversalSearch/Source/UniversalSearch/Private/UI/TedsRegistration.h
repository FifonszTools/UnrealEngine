// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Elements/Interfaces/DecoratorWidgetConstructor.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "Elements/Interfaces/TypedElementQueryStorageInterfaces.h"
#include "UObject/ObjectMacros.h"

#include "TedsRegistration.generated.h"

UCLASS()
class UUniversalSearchTedsRegistrationFactory : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	virtual ~UUniversalSearchTedsRegistrationFactory() override = default;

	virtual void RegisterWidgetPurposes(UE::Editor::DataStorage::IUiProvider& DataStorageUi) const override;
	virtual void RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage,
		UE::Editor::DataStorage::IUiProvider& DataStorageUi) const override;
};

/** Decorator widget added to any rows shown in the universal search results for common functionality such as context menus or double click */
USTRUCT()
struct FUniversalSearchResultsDecorator : public FTedsDecoratorWidgetConstructor
{
	GENERATED_BODY()

public:

	FUniversalSearchResultsDecorator();

	virtual ~FUniversalSearchResultsDecorator() = default;

	virtual TSharedPtr<SWidget> CreateDecoratorWidget(
		TSharedPtr<SWidget> InChildWidget,
		UE::Editor::DataStorage::ICoreProvider* DataStorage,
		UE::Editor::DataStorage::IUiProvider* DataStorageUi,
		UE::Editor::DataStorage::RowHandle TargetRow,
		UE::Editor::DataStorage::RowHandle WidgetRow,
		const UE::Editor::DataStorage::FMetaDataView& Arguments) override;
	
};

namespace UE::UniversalSearch::UI
{
	using UTedsRegistrationFactory = UUniversalSearchTedsRegistrationFactory;
}
