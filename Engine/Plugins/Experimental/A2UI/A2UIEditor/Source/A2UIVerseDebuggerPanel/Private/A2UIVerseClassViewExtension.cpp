// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIVerseClassViewExtension.h"

#include "A2UISurfaceProvider.h"
#include "A2UISurfaceWidget.h"
#include "A2UISurfaces.h"
#include "A2UIVerseLayout.h"
#include "A2UIVerseSurfaceProvider.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Internationalization/Text.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "A2UIVerseDebuggerPanel"

namespace UE::A2UI
{

const FName& GetVerseLayoutSurfaceId()
{
	static const FName SurfaceId("verse_layout");
	return SurfaceId;
}

const FName& GetVerseLayoutClassViewExtensionName()
{
	static const FName ExtensionName("A2UIVerseLayout");
	return ExtensionName;
}

FVerseClassViewExtension MakeVerseLayoutClassViewExtension()
{
	FVerseClassViewExtension Extension;
	Extension.Name = GetVerseLayoutClassViewExtensionName();
	Extension.DisplayName = LOCTEXT("ClassViewToggle", "Layout (A2UI)");
	Extension.Matches = FOnMatchVerseClassView::CreateLambda(
		[](const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath)
		{
			const TSharedPtr<IA2UISurfaceProvider> Provider = FindSurfaceProvider(GetVerseLayoutSurfaceId());
			const FVerseLayoutSurfaceProvider* LayoutProvider = Provider.IsValid() ? FVerseLayoutSurfaceProvider::FindInstance(*Provider) : nullptr;
			if (LayoutProvider == nullptr)
			{
				return false;
			}

			// A class without a layout file is not claimed: the surface would only draw a note saying it has none. A file
			// that does not read is claimed: the surface draws its problems.
			return LayoutProvider->GetStore()->Find(CodeModel, VersePath).IsValid();
		});
	Extension.MakeWidget = FOnMakeVerseClassViewExtension::CreateLambda(
		[](const FVerseClassViewExtensionArgs& Args) -> TSharedRef<SWidget>
		{
			FA2UISurfaceWidgetArgs WidgetArgs;
			WidgetArgs.SurfaceId = GetVerseLayoutSurfaceId();
			WidgetArgs.Key = Args.VersePath.ToString();
			WidgetArgs.OnKeyPicked = FOnA2UIKeyPicked::CreateLambda(
				[ShownVersePath = Args.VersePath, OnNavigateToClass = Args.OnNavigateToClass](const FString& Key)
				{
					const UE::Core::FVersePath PickedVersePath = MakeVersePath(Key);
					// Showing a class replaces the view, and this widget with it: the class already shown is left as it is.
					if (PickedVersePath != ShownVersePath)
					{
						OnNavigateToClass.ExecuteIfBound(PickedVersePath);
					}
				});

			const TSharedPtr<IA2UISurfaceWidget> SurfaceWidget = MakeSurfaceWidget(WidgetArgs);
			if (!SurfaceWidget.IsValid())
			{
				return SNew(STextBlock)
					.Text(FText::Format(
						LOCTEXT("NoSurface", "The A2UI surface '{0}' is not registered, so the class's layout is not drawn here."),
						FText::FromName(WidgetArgs.SurfaceId)))
					.AutoWrapText(true);
			}

			// A layout is as wide as its author's window; the class view gives a panel a fraction of one.
			return SNew(SScrollBox)
				.Orientation(Orient_Horizontal)

				+ SScrollBox::Slot()
				.FillContentSize(1.0f, 0.0f)
				[
					SurfaceWidget->AsWidget()
				];
		});

	return Extension;
}

} // namespace UE::A2UI

#undef LOCTEXT_NAMESPACE
