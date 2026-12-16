// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Input/Reply.h"
#include "SSceneOutliner.h"
#include "Templates/SharedPointer.h"

class SHorizontalBox;
struct FSceneOutlinerInitializationOptions;

/** The Streaming Filters outliner: a scene outliner with the add / remove selected entities buttons in its toolbar. */
class SStreamingFiltersOutliner : public SSceneOutliner
{
public:
	void Construct(const FArguments& InArgs, const FSceneOutlinerInitializationOptions& InitOptions)
	{
		SSceneOutliner::Construct(InArgs, InitOptions);
	}

	virtual void CustomAddToToolbar(TSharedPtr<SHorizontalBox> Toolbar) override;

	/** The filter classes of the selected filter rows. */
	TArray<UClass*> GetSelectedFilterClasses() const;

private:
	bool CanEditSelectedEntitiesInSelectedFilters() const;
	FReply OnAddSelectedEntitiesClicked();
	FReply OnRemoveSelectedEntitiesClicked();
};
