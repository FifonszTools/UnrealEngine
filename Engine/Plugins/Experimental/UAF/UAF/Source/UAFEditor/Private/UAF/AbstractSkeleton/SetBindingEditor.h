// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "EditorUndoClient.h"
#include "Templates/NonNullPointer.h"
#include "WorkflowOrientedApp/WorkflowCentricApplication.h"

class FAnimationViewportClient;
class IPersonaToolkit;
class IPersonaViewport;
class UAbstractSkeletonLabelBinding;
class UAbstractSkeletonSetBinding;

namespace UE::UAF::Editor
{
	class SSetsSkeletonTree;
	class SSetsAttributesList;
	class SSetBinding;

	class FSetBindingEditor : public FWorkflowCentricApplication, public FEditorUndoClient
	{
	public:
		virtual ~FSetBindingEditor();
		
		void InitEditor(TNonNullPtr<UAbstractSkeletonSetBinding> InSetBinding, const TSharedPtr<IToolkitHost> InToolkitHost);
		
		// Begin FWorkflowCentricApplication
		virtual void RegisterTabSpawners(const TSharedRef<class FTabManager>& TabManager) override;
		virtual void UnregisterTabSpawners(const TSharedRef<class FTabManager>& TabManager) override;
		virtual void CreateEditorModeManager() override;
		virtual FText GetToolkitToolTipText() const override;
		virtual FName GetToolkitFName() const override;
		virtual FText GetBaseToolkitName() const override;
		virtual FString GetWorldCentricTabPrefix() const override;
		virtual FLinearColor GetWorldCentricTabColorScale() const override { return {}; }
		// End FWorkflowCentricApplication

		// Begin FEditorUndoClient
		virtual void PostUndo(bool bSuccess) override;
		virtual void PostRedo(bool bSuccess) override;
		// End FEditorUndoClient

		// Returns the Persona toolkit that holds the preview scene of the asset's skeleton.
		TSharedRef<IPersonaToolkit> GetPersonaToolkit() const;

	private:
		void ExtendToolbar();
		void OnViewportCreated(const TSharedRef<IPersonaViewport>& InPersonaViewport);
		void UpdateBoneColourOverrides() const;

		// Reopens the editor when the asset's skeleton is no longer the one the Persona toolkit was built for.
		// Call it only when no transaction is open, because the new editor would be recorded in it.
		void ReopenIfSkeletonReplaced();

		TObjectPtr<UAbstractSkeletonSetBinding> SetBinding;

		TSharedPtr<IPersonaToolkit> PersonaToolkit;

		TSharedPtr<SSetsSkeletonTree> SkeletonTreeWidget;

		TSharedPtr<SSetsAttributesList> AttributesListWidget;

		TSharedPtr<SSetBinding> SetBindingWidget;

		FDelegateHandle BindingsChangedHandle;
		TWeakPtr<FAnimationViewportClient> WeakViewportClient;
	};

	inline TSharedRef<IPersonaToolkit> FSetBindingEditor::GetPersonaToolkit() const
	{
		return PersonaToolkit.ToSharedRef();
	}
}
