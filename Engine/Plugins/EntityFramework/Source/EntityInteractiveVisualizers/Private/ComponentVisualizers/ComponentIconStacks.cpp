// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ComponentVisualizers/ComponentIconStacks.h"
#include "ComponentVisualizers/IconStackRegistry.h"

#include "EditorViewportClient.h"
#include "Elements/Framework/TypedElementSelectionSet.h"
#include "HAL/IConsoleManager.h"
#include "InputState.h"
#include "SceneView.h"
#include "SceneViewStateReference.h"
#include "ScopedTransaction.h"
#include "ToolContextInterfaces.h"
#include "UnrealClient.h"
#include "VisualizerInterfaces.h"

namespace UE::InteractiveVisualizers::Entity::IconStacks
{
	namespace ComponentIconStacksLocals
	{
		bool GStackingEnabled = false;
		FAutoConsoleVariableRef CVarStackingEnabled(TEXT("EntityIcons.Stack.Enabled"), GStackingEnabled,
			TEXT("Draws the icons at one position as one icon with a count, opened on hover. 0: every icon on its own."),
			FConsoleVariableDelegate::CreateLambda([](IConsoleVariable*)
			{
				IconStackPrivate::GetRegistry().CloseAllStacks();
			}));

		double GetWorldPerPixel(const FSceneView& View, const FVector& Position)
		{
			const FVector4 Clip = View.WorldToScreen(Position);
			const double ProjectionX = View.ViewMatrices.GetViewToClip().M[0][0];
			const double Width = View.UnscaledViewRect.Width();
			if (Clip.W <= 0.0 || ProjectionX == 0.0 || Width <= 0.0)
			{
				return 0.0;
			}
			return 2.0 * Clip.W / (ProjectionX * Width);
		}
	}

	bool SelectElementDirectly(UTypedElementSelectionSet& SelectionSet, const FTypedElementHandle& Handle, const FPointerEvent& MouseEvent, const FText& TransactionLabel)
	{
		const FTypedElementSelectionOptions Options = FTypedElementSelectionOptions().SetAllowHidden(true)
			.SetNameForTEDSIntegration(SelectionSet.GetNameForTedsIntegration());
		if (!Handle || !SelectionSet.CanSelectElement(Handle, Options))
		{
			return false;
		}

		const FScopedTransaction Transaction(TransactionLabel);
		const bool bAllowModifiers = SelectionSet.AllowSelectionModifiers(Handle);
		if (bAllowModifiers && MouseEvent.IsControlDown() && SelectionSet.IsElementSelected(Handle,
			FTypedElementIsSelectedOptions().SetAllowIndirect(true).SetNameForTEDSIntegration(SelectionSet.GetNameForTedsIntegration())))
		{
			SelectionSet.DeselectElement(Handle, Options);
		}
		else if (bAllowModifiers && (MouseEvent.IsControlDown() || MouseEvent.IsShiftDown()))
		{
			SelectionSet.SelectElement(Handle, Options);
		}
		else
		{
			SelectionSet.SetSelection(MakeArrayView(&Handle, 1), Options);
		}
		return true;
	}

	bool IsEnabled()
	{
		return ComponentIconStacksLocals::GStackingEnabled;
	}

	void Shutdown()
	{
		IconStackPrivate::GetRegistry().Shutdown();
	}

	void InvalidateHierarchy()
	{
		IconStackPrivate::GetRegistry().InvalidateHierarchy();
	}

	void Register(IIconStackMember& Member)
	{
		IconStackPrivate::GetRegistry().Register(Member);
	}

	void Unregister(IIconStackMember& Member)
	{
		IconStackPrivate::GetRegistry().Unregister(Member);
	}

	EIconStackRole GetRole(const IIconStackMember& Member, const FSceneView& View, uint32 ViewKey)
	{
		return IconStackPrivate::GetRegistry().GetRole(Member, View, ViewKey);
	}

	const verse::entity* GetClickEntity(const IIconStackMember& Member, EIconStackRole Role)
	{
		return IconStackPrivate::GetRegistry().GetClickEntity(Member, Role);
	}

	FBox2D GetFaceHoverRect(const IIconStackMember& Member, const FBox2D& FaceRect, float TextScale)
	{
		return IconStackPrivate::GetRegistry().GetFaceHoverRect(Member, FaceRect, TextScale);
	}

	void DrawHUD(const IIconStackMember& Member, EIconStackRole Role, const FBox2D& FaceRect, FCanvas& Canvas, IToolsContextRenderAPI& RenderAPI)
	{
		IconStackPrivate::GetRegistry().DrawHUD(Member, Role, FaceRect, Canvas, RenderAPI);
	}

	uint32 GetHoveredViewKey(const IToolsContextQueriesAPI& QueriesAPI)
	{
		const FViewport* Viewport = QueriesAPI.GetHoveredViewport();
		FEditorViewportClient* Client = Viewport ? static_cast<FEditorViewportClient*>(Viewport->GetClient()) : nullptr;
		const FSceneViewStateInterface* ViewState = Client ? Client->ViewState.GetForWorld(Client->GetWorld()) : nullptr;
		if (ViewState != nullptr)
		{
			return ViewState->GetViewKey();
		}

		FViewCameraState CameraState;
		QueriesAPI.GetCurrentViewState(CameraState);
		return CameraState.ViewKey.Get(0);
	}

	TOptional<FBox2D> GetPixelRect(const FSceneView& View, const FVector& Position, const FVector2f& HalfExtents)
	{
		FVector2D Pixel;
		const double WorldPerPixel = ComponentIconStacksLocals::GetWorldPerPixel(View, Position);
		if (WorldPerPixel <= 0.0 || !View.WorldToPixel(Position, Pixel))
		{
			return TOptional<FBox2D>();
		}

		const FVector2D HalfPixels(HalfExtents.X / WorldPerPixel, HalfExtents.Y / WorldPerPixel);
		return FBox2D(Pixel - HalfPixels, Pixel + HalfPixels);
	}

	FInputRayHit OpenHoverHitTest(const IIconStackMember& Member, const FInputDeviceRay& Ray, uint32 ViewKey)
	{
		return IconStackPrivate::GetRegistry().OpenHoverHitTest(Member, Ray, ViewKey);
	}

	ESelectorHoverClaim GetOpenStackClaim(const IIconStackMember& Member, const FInputDeviceRay& Ray, uint32 ViewKey)
	{
		return IconStackPrivate::GetRegistry().GetOpenStackClaim(Member, Ray, ViewKey);
	}

	void OnHoverUpdate(const IIconStackMember& Member, const FInputDeviceRay& Ray, uint32 ViewKey)
	{
		IconStackPrivate::GetRegistry().OnHoverUpdate(Member, Ray, ViewKey);
	}

	void OnHoverExit(const IIconStackMember& Member)
	{
		IconStackPrivate::GetRegistry().OnHoverExit(Member);
	}
}
