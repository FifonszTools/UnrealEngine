// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "DataStorage/CommonTypes.h"
#include "DataStorage/Handles.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "TedsNavigationTargetProvider.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "VerseClassEditorNames.h"

#include "VerseClassEditorData.generated.h"

namespace UE::Editor::DataStorage
{
	class ICoreProvider;
}

/** Marks a navigation context as one of the Verse Class Editor's document tabs. */
USTRUCT()
struct FVerseClassEditorContextTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

namespace UE::VerseClassEditor
{
	/** The ToolMenus menu bar the editor's menus are generated as, which features add their menus to. */
	inline const FName MenuBarName("VerseClassEditor.MainMenu");


	/** Navigation targets for the Verse classes no other row already claims the Verse path of. */
	inline const FName ClassTargetTableName("VerseClassEditor.ClassTarget");

	/** The row navigation knows the Verse path by, made if there is none. */
	UE::Editor::DataStorage::RowHandle FindOrAddClassTarget(UE::Editor::DataStorage::ICoreProvider& DataStorage, const FString& ClassPath);

	/** The Verse path of a class target, or empty if the row isn't one. */
	FString GetClassPath(const UE::Editor::DataStorage::ICoreProvider& DataStorage, UE::Editor::DataStorage::RowHandle TargetRow);

	/** Whether the navigation context row is a Verse Class Editor document tab. */
	bool IsEditorContext(const UE::Editor::DataStorage::ICoreProvider& DataStorage, UE::Editor::DataStorage::RowHandle ContextRow);

	/**
	 * Resolves navigation paths the code model has a class, interface or struct at to their class targets
	 * (FindOrAddClassTarget), built or only in the model, whether or not a tab views them yet.
	 */
	class FClassTargetProvider final : public UE::Editor::DataStorage::NavigationContext::ITargetProvider
	{
	public:
		virtual UE::Editor::DataStorage::RowHandle ResolvePath(const UE::Editor::DataStorage::NavigationContext::FPathInfo& Info) override;
	};
}

/** Registers the table the editor's navigation targets live in. */
UCLASS()
class UVerseClassEditorDataFactory final : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	virtual void RegisterTables(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;
};

