// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "A2UISurfaceProvider.h"
#include "A2UIVerseBindings.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Delegates/IDelegateInstance.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

#define UE_API A2UIVERSE_API

class FVerseCodeModel;
class FVerseCodeModelTransactionContext;

namespace UE::A2UI
{

class FVerseLayoutStore;
struct FVerseResolvedLayout;

/**
 * A surface over a Verse class drawn from the class's layout file (FVerseLayoutStore), with no Python: the data model
 * is the layout's bindings resolved in C++ (FVerseLayoutBindings::Build) plus `/classPath`, `/className`, `/layout
 * {file, className, inherited}`, `/layoutErrors` (the file's problems and its binding checks) and `/dependsOn` (the
 * class and its supertypes). The key is the class's Verse path. A class with no layout file anywhere up its supertypes
 * gets the provider's default layout, which says so.
 */
class FVerseLayoutSurfaceProvider : public IA2UISurfaceProvider
{
public:
	using FGetTransactions = TFunction<TSharedPtr<FVerseCodeModelTransactionContext>()>;

	/** @param InResourcesDirectory	Holds NoLayout.json, the default layout, and Guide.txt, the authoring guide. */
	UE_API FVerseLayoutSurfaceProvider(FName InSurfaceId, FGetTransactions InGetTransactions, const TSharedRef<FVerseLayoutStore>& InStore, const FString& InResourcesDirectory);

	UE_API virtual ~FVerseLayoutSurfaceProvider() override;

	/** The live Verse layout provider that is Provider, if it is one: how a stock action finds the layout its bindings name. */
	UE_API static FVerseLayoutSurfaceProvider* FindInstance(const IA2UISurfaceProvider& Provider);

	UE_API const TSharedRef<FVerseLayoutStore>& GetStore() const;

	/** Runs a stock action (FVerseLayoutBindings) on the class Key, keeping its refusal for the surface's error slots. */
	UE_API FString RunStockAction(const FString& Key, const FString& ActionName, const FJsonObject& Context);

	/** The refusals the surface of Key shows now. */
	UE_API const FVerseLayoutErrors& GetErrors(const FString& Key) const;

	UE_API virtual FName GetSurfaceId() const override;
	UE_API virtual FString GetKeyField() const override;
	UE_API virtual FText GetDisplayName() const override;
	UE_API virtual FSlateIcon GetIcon() const override;
	UE_API virtual FName GetMenuName() const override;
	UE_API virtual FName GetMenuSection() const override;
	UE_API virtual FString GetDefaultLayoutFilename() const override;
	UE_API virtual FString GetActionsDirectory() const override;
	UE_API virtual FString GetAuthoringGuideText() const override;
	UE_API virtual TValueOrError<TSharedRef<FJsonObject>, FString> BuildDataModel(const FString& Key, const TArray<FString>& ValuePaths) const override;
	UE_API virtual void ApplyNewFieldName(FJsonObject& DataModel, const FString& NewFieldName) const override;
	UE_API virtual FString DescribeActionError(const FString& ErrorText) const override;
	UE_API virtual FString GetTextSummary(const FString& Key, const FJsonObject& DataModel) const override;
	UE_API virtual void RegisterComponents(FA2UICatalog& Catalog) const override;
	UE_API virtual void RunInActionScope(const FString& Key, const FText& Description, TFunctionRef<bool()> Action) const override;
	UE_API virtual bool FindKeyLayout(const FString& Key, FA2UIKeyLayout& OutLayout) const override;

private:
	FVerseResolvedLayout FindLayout(const FString& Key) const;

	FName SurfaceId;

	FGetTransactions GetTransactions;

	TSharedRef<FVerseLayoutStore> Store;

	FString ResourcesDirectory;

	TMap<FString, FVerseLayoutErrors> ErrorsByKey;
};

/**
 * Relays a code model's events to the A2UI surfaces per class, in place of a global refresh: an edit, save or rename
 * of a class stales only the data models built for or depending on it (NotifyKeysChanged); a new program stales all.
 * A class rename also moves its layout file in Store, when given one.
 */
class FVerseSurfaceRelay
{
public:
	UE_API explicit FVerseSurfaceRelay(FVerseCodeModel& InCodeModel, TSharedPtr<FVerseLayoutStore> InStore = nullptr);

	UE_API ~FVerseSurfaceRelay();

	UE_NONCOPYABLE(FVerseSurfaceRelay);

private:
	FVerseCodeModel& CodeModel;

	TSharedPtr<FVerseLayoutStore> Store;

	FDelegateHandle ModelChangedHandle;

	FDelegateHandle ClassEditedHandle;

	FDelegateHandle ClassSavedHandle;

	FDelegateHandle ClassRenamedHandle;
};

} // namespace UE::A2UI

#undef UE_API
