// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Framework/Commands/Commands.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class FUICommandInfo;

/** Commands of the Gaussian splat editor mode */
class FGaussianSplatEditorCommands : public TCommands<FGaussianSplatEditorCommands>
{
public:
	/** Name of the mode's tool palette */
	static const FName SelectionPalette;

	FGaussianSplatEditorCommands();

	//~ Begin TCommands interface
	virtual void RegisterCommands() override;
	//~ End TCommands interface
	
	/** Returns the tool commands, keyed by palette name. */
	TMap<FName, TArray<TSharedPtr<FUICommandInfo>>> GetToolCommands() const;

	TSharedPtr<FUICommandInfo> ObjectSelection;
	TSharedPtr<FUICommandInfo> BoxSelection;
	TSharedPtr<FUICommandInfo> PolygonalSelection;
	TSharedPtr<FUICommandInfo> LassoSelection;
	TSharedPtr<FUICommandInfo> PaintSelection;
	TSharedPtr<FUICommandInfo> CancelSelection;
	TSharedPtr<FUICommandInfo> InvertSelection;
	TSharedPtr<FUICommandInfo> HideSelected;
};
