// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/Handles.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "Elements/Interfaces/TypedElementDataStorageUiInterface.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Widgets/SToolTip.h"

#include "SRowToolTip.generated.h"

#define UE_API TEDSTABLEVIEWER_API

class UScriptStruct;

namespace UE::Editor::DataStorage
{
	class ICoreProvider;
	class IUiProvider;

	/**
	 * Row tooltip that auto-discovers columns on the given data row and builds a single widget from the
	 * longest-matching factory registered against the row tooltip purpose RowToolTipPurposeID.
	 *
	 * Content is rebuilt on every OnOpening so each display reflects the current state of DataRowHandle's columns.
	 * Widget rows allocated during the previous build are released before the new build.
	 */
	class SRowToolTip : public SToolTip
	{
	public:
		SLATE_BEGIN_ARGS(SRowToolTip)
			: _DataRowHandle(InvalidRowHandle)
			, _ParentWidgetRowHandle(InvalidRowHandle)
		{}
			/** The data row whose columns drive the tooltip content. */
			SLATE_ARGUMENT(RowHandle, DataRowHandle)

			/** Widget row this tooltip hangs off. */
			SLATE_ARGUMENT(RowHandle, ParentWidgetRowHandle)

		SLATE_END_ARGS()

		UE_API void Construct(const FArguments& InArgs);

		UE_API virtual ~SRowToolTip() override;

		/** IToolTip interface */
		UE_API virtual bool IsEmpty() const override;
		UE_API virtual void OnOpening() override;
		UE_API virtual void OnClosed() override;
		UE_API virtual bool IsInteractive() const override;
		/** end IToolTip interface */

		/** Namespace component of the row tooltip widget purpose. */
		static inline const FName PurposeNamespace = FName("General");

		/** Name component of the row tooltip widget purpose. */
		static inline const FName PurposeName = FName("RowToolTip");

		/** Fixed purpose ID under which row tooltip widget factories register. */
		static inline const IUiProvider::FPurposeID RowToolTipPurposeID =
			IUiProvider::FPurposeInfo(PurposeNamespace, PurposeName, NAME_None).GeneratePurposeID();

	private:
		void BuildContent();

		void ReleaseWidgetRows();

		/** True unless TableViewerRowHandle carries FCollapsedRowToolTipsTag; an unavailable row reads as expanded. */
		bool AreToolTipsExpanded() const;

		RowHandle DataRowHandle = InvalidRowHandle;

		RowHandle ParentWidgetRowHandle = InvalidRowHandle;

		/** UI row of the owning table viewer, resolved at the last content build; holds the tooltip expansion state. */
		RowHandle TableViewerRowHandle = InvalidRowHandle;

		ICoreProvider* DataStorage = nullptr;
		IUiProvider* DataStorageUi = nullptr;

		/** UI rows allocated in the widget table during BuildContent; released when the tooltip closes, before the next build, and on dtor. */
		TArray<RowHandle> CreatedWidgetRows;

		/** Whether a tooltip factory matches the data row, as IsEmpty last found for the columns of MatchedColumnsHash. */
		mutable TOptional<bool> bHasMatchingWidget;
		mutable uint32 MatchedColumnsHash = 0;
	};
} // namespace UE::Editor::DataStorage

/**
 * Registers the row tooltip widget purpose (General/RowToolTip). Tooltip cell widget factories register
 * against this purpose via UE::Editor::DataStorage::SRowToolTip::RowToolTipPurposeID.
 */
UCLASS(MinimalAPI)
class URowToolTipWidgetFactory : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	virtual ~URowToolTipWidgetFactory() override = default;

	UE_API virtual void RegisterWidgetPurposes(UE::Editor::DataStorage::IUiProvider& DataStorageUi) const override;
};

#undef UE_API
