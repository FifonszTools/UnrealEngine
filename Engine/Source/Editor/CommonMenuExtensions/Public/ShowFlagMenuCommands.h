// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "IEditorViewportVisualizationClient.h"
#include "Framework/Commands/Commands.h"
#include "Framework/Commands/UICommandInfo.h"
#include "HAL/Platform.h"
#include "Internationalization/Text.h"
#include "ShowFlagFilter.h"
#include "ShowFlags.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Textures/SlateIcon.h"
#include "UObject/NameTypes.h"

#define UE_API COMMONMENUEXTENSIONS_API

class IEditorViewportVisualizationClient;
class FShowFlagData;
class FUICommandInfo;
class FUICommandList;
class UToolMenu;
struct FToolMenuSection;

UE_DECLARE_TCOMMANDS(class FShowFlagMenuCommands, UE_API)

class FShowFlagMenuCommands : public TCommands<FShowFlagMenuCommands>
{
public:
	struct FShowFlagCommand
	{
		FEngineShowFlags::EShowFlag FlagIndex;
		TSharedPtr<FUICommandInfo> ShowMenuItem;
		FText LabelOverride;

		FShowFlagCommand(FEngineShowFlags::EShowFlag InFlagIndex, const TSharedPtr<FUICommandInfo>& InShowMenuItem, const FText& InLabelOverride)
			: FlagIndex(InFlagIndex),
			  ShowMenuItem(InShowMenuItem),
			  LabelOverride(InLabelOverride)
		{
		}

		FShowFlagCommand(FEngineShowFlags::EShowFlag InFlagIndex, const TSharedPtr<FUICommandInfo>& InShowMenuItem)
			: FlagIndex(InFlagIndex),
			  ShowMenuItem(InShowMenuItem),
			  LabelOverride()
		{
		}
	};

	/** Builds the entry for a show flag in the common show flags section instead of the plain checkbox. Return true if it added one. */
	DECLARE_DELEGATE_RetVal_ThreeParams(bool, FAddCommonShowFlagEntry, FToolMenuSection& /*Section*/, FName /*EntryName*/, const FShowFlagCommand& /*Command*/);
	static UE_API FAddCommonShowFlagEntry AddCommonShowFlagEntryOverride;

	UE_API FShowFlagMenuCommands();

	UE_API virtual void RegisterCommands() override;

	UE_API void BindCommands(FUICommandList& CommandList, const TSharedPtr<IEditorViewportVisualizationClient>& Client) const;
	UE_API void BuildShowFlagsMenu(UToolMenu* Menu, const FShowFlagFilter& Filter = FShowFlagFilter(FShowFlagFilter::IncludeAllFlagsByDefault)) const;

	UE_API void PopulateCommonShowFlagsSection(
		FToolMenuSection& Section, const FShowFlagFilter& Filter = FShowFlagFilter(FShowFlagFilter::IncludeAllFlagsByDefault)
	) const;
	UE_API void PopulateAllShowFlagsSection(
		FToolMenuSection& Section, const FShowFlagFilter& Filter = FShowFlagFilter(FShowFlagFilter::IncludeAllFlagsByDefault)
	) const;
	
	UE_API const TArray<FShowFlagCommand>& GetCommands() const;
	UE_API TSharedPtr<const FUICommandInfo> FindCommandForFlag(FEngineShowFlags::EShowFlag FlagIndex) const;

	// Fires with the commands of show flags that registered after the commands were created. BindCommands maps them
	// into the command lists it bound. Code that maps GetCommands() into its own command list should also map these
	DECLARE_EVENT_OneParam(FShowFlagMenuCommands, FOnShowFlagCommandsAdded, TConstArrayView<FShowFlagCommand>);
	static UE_API FOnShowFlagCommandsAdded OnShowFlagCommandsAdded;

private:
	static void StaticCreateShowFlagsSubMenu(UToolMenu* Menu, TArray<uint32> FlagIndices, int32 EntryOffset);
	static void ToggleShowFlag(TWeakPtr<IEditorViewportVisualizationClient> WeakClient, FEngineShowFlags::EShowFlag EngineShowFlagIndex);
	static bool IsShowFlagEnabled(TWeakPtr<IEditorViewportVisualizationClient> WeakClient, FEngineShowFlags::EShowFlag EngineShowFlagIndex);
	static void MapCommands(FUICommandList& CommandList, const TWeakPtr<IEditorViewportVisualizationClient>& Client, TConstArrayView<FShowFlagCommand> Commands);

	FSlateIcon GetShowFlagIcon(const FShowFlagData& Flag) const;

	void CreateShowFlagCommands();
	void UpdateCustomShowFlags() const;
	void CreateSubMenuIfRequired(FToolMenuSection& Section, const FShowFlagFilter& Filter, EShowFlagGroup Group, const FName SubMenuName, const FText& MenuLabel, const FText& ToolTip, const FName IconName) const;
	void CreateShowFlagsSubMenu(UToolMenu* Menu, TArray<uint32> MenuCommands, int32 EntryOffset) const;

	TArray<FShowFlagCommand> ShowFlagCommands;
	bool bCommandsInitialised;
};

#undef UE_API
