// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Components/BillboardComponent.h"
#include "ShowFlags/EditorShowFlags.h"
#include "ShowFlags/PrimitiveShowFlags.h"
#include "MeshElementCollector.h"
#include "SceneView.h"
#include "UObject/ConstructorHelpers.h"
#include "PrimitiveViewRelevance.h"
#include "PrimitiveSceneProxy.h"
#include "Components/LightComponent.h"
#include "Engine/CollisionProfile.h"
#include "UObject/UObjectIterator.h"
#include "Engine/Texture2D.h"
#include "PrimitiveDrawingUtils.h"
#include "Engine/Light.h"
#include "Engine/Engine.h"
#include "GameFramework/ActorPrimitiveColorHandler.h"
#include "GameFramework/PrimitiveComponentUtilities.h"
#include "StateStream/Annotation/AnnotationComponents.h"
#include "StateStream/StateStreamSceneProxyUtils.h"
#include "TextureResource.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(BillboardComponent)

namespace BillboardConstants
{
	constexpr float DefaultScreenSize = 0.0025f;
}

#if WITH_EDITORONLY_DATA
float UBillboardComponent::EditorScale = 1.0f;
#endif

/** Represents a billboard sprite to the scene manager. */
class FSpriteSceneProxy final : public FPrimitiveSceneProxy
{
public:
	SIZE_T GetTypeHash() const override
	{
		static size_t UniquePointer;
		return reinterpret_cast<size_t>(&UniquePointer);
	}

	/** Initialization constructor. */
	FSpriteSceneProxy(const UBillboardComponent* InComponent, float SpriteScale)
		: FPrimitiveSceneProxy(InComponent)
		, ScreenSize(InComponent->ScreenSize)
		, U(InComponent->U)
		, V(InComponent->V)
		, Color(FLinearColor::White)
		, bIsScreenSizeScaled(InComponent->bIsScreenSizeScaled)
		, bIsActorLocked(false)
#if WITH_EDITORONLY_DATA
		, bUseInEditorScaling(InComponent->bUseInEditorScaling)
		, EditorScale(InComponent->EditorScale)
#endif
	{
#if WITH_EDITOR
		// Extract the sprite category from the component if in the editor
		if (GIsEditor && GEngine)
		{
			SpriteCategoryIndex = GEngine->GetSpriteCategoryIndex(InComponent->SpriteInfo.Category);
		}
#endif // WITH_EDITOR

		bWillEverBeLit = false;

		// Calculate the scale factor for the sprite.
		Scale = InComponent->GetComponentTransform().GetMaximumAxisScale() * SpriteScale * 0.25f;

		OpacityMaskRefVal = InComponent->OpacityMaskRefVal;

		if (InComponent->Sprite)
		{
			Texture = InComponent->Sprite;

			// Set UL and VL to the size of the texture if they are set to 0.0, otherwise use the given value
			ComponentUL = InComponent->UL;
			ComponentVL = InComponent->VL;
		}
		else
		{
			Texture = nullptr;
			ComponentUL = ComponentVL = 0.0f;
		}

		if (const AActor* Owner = InComponent->GetOwner())
		{
			// If the owner of this sprite component is an ALight, tint the sprite
			// to match the lights color.
			if (const ALight* Light = Cast<ALight>(Owner))
			{
				if (Light->GetLightComponent())
				{
					Color = Light->GetLightComponent()->LightColor.ReinterpretAsLinear();
					Color.A = 1.0f;
				}
			}

			// Save off override states
#if WITH_EDITORONLY_DATA
			bIsActorLocked = InComponent->bShowLockedLocation && Owner->IsLockLocation();
#endif // WITH_EDITORONLY_DATA
		}
	}

	// FPrimitiveSceneProxy interface.
	
	virtual void GetDynamicMeshElements(const TArray<const FSceneView*>& Views, const FSceneViewFamily& ViewFamily, uint32 VisibilityMap, FMeshElementCollector& Collector) const override
	{
		QUICK_SCOPE_CYCLE_COUNTER( STAT_SpriteSceneProxy_GetDynamicMeshElements );

		const FTexture* TextureResource = Texture ? Texture->GetResource() : nullptr;
		if (TextureResource)
		{
			const float UL = ComponentUL == 0.0f ? TextureResource->GetSizeX() : ComponentUL;
			const float VL = ComponentVL == 0.0f ? TextureResource->GetSizeY() : ComponentVL;

			for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ViewIndex++)
			{
				if (VisibilityMap & (1 << ViewIndex))
				{
					const FSceneView* View = Views[ViewIndex];

					// Calculate the view-dependent scaling factor.
					float ViewedSizeX = Scale * UL;
					float ViewedSizeY = Scale * VL;

					if (bIsScreenSizeScaled && (View->ViewMatrices.GetViewToClip().M[3][3] != 1.0f))
					{
						const float ZoomFactor	= FMath::Min<float>(View->ViewMatrices.GetViewToClip().M[0][0], View->ViewMatrices.GetViewToClip().M[1][1]);

						if(ZoomFactor != 0.0f)
						{
							const float Radius = View->WorldToScreen(Origin).W * (ScreenSize / ZoomFactor);

							if (Radius < 1.0f)
							{
								ViewedSizeX *= Radius;
								ViewedSizeY *= Radius;
							}					
						}
					}

#if WITH_EDITORONLY_DATA
					ViewedSizeX *= EditorScale;
					ViewedSizeY *= EditorScale;
#endif

					FLinearColor ColorToUse = Color;

					// Set the selection/hover color from the current engine setting.
					// The color is multiplied by 10 because this value is normally expected to be blended
					// additively, this is not how the sprites work and therefore need an extra boost
					// to appear the same color as previously
#if WITH_EDITOR
					if( View->bHasSelectedComponents && !IsIndividuallySelected() )
					{
						ColorToUse = FLinearColor::White + (GEngine->GetSubduedSelectionOutlineColor() * GEngine->SelectionHighlightIntensityBillboards * 10);
					}
					else 
#endif
					if (IsSelected())
					{
						ColorToUse = FLinearColor::White + (GEngine->GetSelectedMaterialColor() * GEngine->SelectionHighlightIntensityBillboards * 10);
					}
					else if (IsHovered())
					{
						ColorToUse = FLinearColor::White + (GEngine->GetHoveredMaterialColor() * GEngine->SelectionHighlightIntensityBillboards * 10);
					}

					// Sprites of locked actors draw in red.
					if (bIsActorLocked)
					{
						ColorToUse = FColor::Red;
					}
					FLinearColor PrimitiveColorToUse = IsSelected() ? ColorToUse : (FLinearColor)GetPrimitiveColor();

					ColorToUse.A = 1.0f;

					const FLinearColor& SpriteColor = View->Family->EngineShowFlags.As<FEditorShowFlags>().ActorColoration ? PrimitiveColorToUse : ColorToUse;

					Collector.GetPDI(ViewIndex)->DrawSprite(
						Origin,
						ViewedSizeX,
						ViewedSizeY,
						TextureResource,
						SpriteColor,
						GetDepthPriorityGroup(View),
						U,UL,V,VL,
						SE_BLEND_Masked,
						OpacityMaskRefVal
						);
				}
			}

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
			for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ViewIndex++)
			{
				if (VisibilityMap & (1 << ViewIndex))
				{
					const FSceneView* View = Views[ViewIndex];
					RenderBounds(Collector.GetPDI(ViewIndex), View->Family->EngineShowFlags, GetBounds(), IsSelected());
				}
			}
#endif
		}
	}

	virtual FPrimitiveViewRelevance GetViewRelevance(const FSceneView* View) const override
	{
		bool bVisible = View->Family->EngineShowFlags.As<FPrimitiveShowFlags>().BillboardSprites;
#if WITH_EDITOR
		if ( GIsEditor && bVisible && SpriteCategoryIndex != INDEX_NONE && SpriteCategoryIndex < View->SpriteCategoryVisibility.Num() )
		{
			bVisible = View->SpriteCategoryVisibility[ SpriteCategoryIndex ];
		}
#endif
		FPrimitiveViewRelevance Result;
		Result.bDrawRelevance = IsShown(View) && bVisible;
		Result.bOpaque = true;
		Result.bDynamicRelevance = true;
		Result.bShadowRelevance = IsShadowCast(View);
		Result.bEditorPrimitiveRelevance = UseEditorCompositing(View);
		return Result;
	}
	virtual void OnTransformChanged(FRHICommandListBase& RHICmdList) override
	{
		Origin = GetLocalToWorld().GetOrigin();
	}
	virtual uint32 GetMemoryFootprint(void) const override { return(sizeof(*this) + GetAllocatedSize()); }
	
	uint32 GetAllocatedSize(void) const { return( FPrimitiveSceneProxy::GetAllocatedSize() ); }

private:
	FVector Origin;
	const float ScreenSize;
	const UTexture2D* Texture;
	float Scale;
	const float U;
	float ComponentUL;
	const float V;
	float ComponentVL;
	float OpacityMaskRefVal;
	FLinearColor Color;
	const uint32 bIsScreenSizeScaled : 1;
	uint32 bIsActorLocked : 1;
#if WITH_EDITORONLY_DATA
	// GetViewRelevance reads SpriteCategoryIndex even when GIsEditor never set it, so it defaults to INDEX_NONE.
	int32 SpriteCategoryIndex = INDEX_NONE;
	bool bUseInEditorScaling;
	float EditorScale;
#endif // #if WITH_EDITORONLY_DATA
};

UBillboardComponent::UBillboardComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
#if WITH_EDITORONLY_DATA
	// Structure to hold one-time initialization
	struct FConstructorStatics
	{
		ConstructorHelpers::FObjectFinder<UTexture2D> SpriteTexture;
		FName ID_Misc;
		FText NAME_Misc;
		FConstructorStatics()
			: SpriteTexture(TEXT("/Engine/EditorResources/S_Actor"))
			, ID_Misc(TEXT("Misc"))
			, NAME_Misc(NSLOCTEXT( "SpriteCategory", "Misc", "Misc" ))
		{
		}
	};

	static FConstructorStatics ConstructorStatics;
	Sprite = ConstructorStatics.SpriteTexture.Object;
#endif

	SetCollisionProfileName(UCollisionProfile::NoCollision_ProfileName);
	SetUsingAbsoluteScale(true);

	bIsScreenSizeScaled = false;
	ScreenSize = BillboardConstants::DefaultScreenSize;
	U = 0;
	V = 0;
	UL = 0;
	VL = 0;
	OpacityMaskRefVal = .5f;
	bHiddenInGame = true;
	SetGenerateOverlapEvents(false);
	bUseEditorCompositing = true;
	bExcludeFromLightAttachmentGroup = true;

#if WITH_EDITORONLY_DATA
	SpriteInfo.Category = ConstructorStatics.ID_Misc;
	SpriteInfo.DisplayName = ConstructorStatics.NAME_Misc;
	bUseInEditorScaling = true;
#endif // WITH_EDITORONLY_DATA
}

namespace UE::BillboardAnnotation
{
	using namespace UE::StateStream::Annotation;

	/**
	 * Whether the billboard renders as an annotation. Gated on the cvar alone, not on the handle: while annotations are the enabled
	 * path, a billboard whose entity could not be created draws nothing instead of falling back to its proxy. Changing the cvar
	 * recreates all render state, so this always agrees with the choice made when the render state was created.
	 */
	static bool UsesAnnotation()
	{
		return IsEnabled();
	}

	/** A quarter world unit per texel at unit scale, as the legacy sprite proxy draws, times the owner's and the editor's scales. */
	static float GetBillboardSpriteScale(const UBillboardComponent& Billboard)
	{
		float Scale = 0.25f;
#if WITH_EDITOR
		const AActor* OwnerActor = Billboard.GetOwner();
		if (OwnerActor)
		{
			Scale *= OwnerActor->SpriteScale;
		}
#endif
#if WITH_EDITORONLY_DATA
		Scale *= UBillboardComponent::EditorScale;
#endif
		return Scale;
	}

	static FSpriteComponent MakeBillboardSprite(const UBillboardComponent& Billboard)
	{
		const AActor* OwnerActor = Billboard.GetOwner();

		FSpriteComponent SpriteComponent;
		SpriteComponent.Texture = Billboard.Sprite;
		SpriteComponent.UV = FVector2f(Billboard.U, Billboard.V);
		SpriteComponent.UVSize = FVector2f(Billboard.UL, Billboard.VL);
		SpriteComponent.ScreenSize = Billboard.ScreenSize;
		SpriteComponent.OpacityMaskRefVal = Billboard.OpacityMaskRefVal;
		SpriteComponent.bScreenSizeScaled = Billboard.bIsScreenSizeScaled != 0;

		// A light's icon takes the light's color.
		const ALight* OwnerLight = Cast<ALight>(OwnerActor);
		if (OwnerLight && OwnerLight->GetLightComponent())
		{
			SpriteComponent.Color = OwnerLight->GetLightComponent()->LightColor.ReinterpretAsLinear();
		}

		SpriteComponent.Scale = GetBillboardSpriteScale(Billboard);
#if WITH_EDITOR
		if (GIsEditor && GEngine)
		{
			SpriteComponent.SpriteCategoryIndex = GEngine->GetSpriteCategoryIndex(Billboard.SpriteInfo.Category);
		}
#endif
		return SpriteComponent;
	}

	static FVisibilityComponent MakeBillboardVisibility(const UBillboardComponent& Billboard)
	{
		const AActor* OwnerActor = Billboard.GetOwner();

		FVisibilityComponent Visibility;
		Visibility.MinDrawDistance = Billboard.MinDrawDistance;
		Visibility.MaxDrawDistance = Billboard.CachedMaxDrawDistance;
		Visibility.bVisibleInGame = Billboard.IsVisible() && !(OwnerActor && OwnerActor->IsHidden());
		Visibility.bVisibleInEditor = Billboard.GetVisibleFlag();
		Visibility.bOnlyOwnerSee = Billboard.bOnlyOwnerSee;
		Visibility.bOwnerNoSee = Billboard.bOwnerNoSee;
		Visibility.bHiddenInSceneCapture = Billboard.bHiddenInSceneCapture;
		Visibility.bVisibleInSceneCaptureOnly = Billboard.bVisibleInSceneCaptureOnly;
		Visibility.bCollisionEnabled = Billboard.IsCollisionEnabled();
		Visibility.bOwnerEditorOnly = OwnerActor && OwnerActor->IsEditorOnly();
		Visibility.bDepthTest = Billboard.GetStaticDepthPriorityGroup() == SDPG_World;
#if WITH_EDITOR
		Visibility.HiddenEditorViews = Billboard.GetHiddenEditorViews();
		Visibility.bVisibleInEditor = Visibility.bVisibleInEditor && !(OwnerActor && OwnerActor->IsHiddenEd());
#endif
		return Visibility;
	}

	static FEditorStateComponent MakeBillboardEditorState(const UBillboardComponent& Billboard)
	{
		FEditorStateComponent EditorState;
		EditorState.bIndividuallySelected = Billboard.IsComponentIndividuallySelected();
		EditorState.bSelected = Billboard.ShouldRenderSelected() || EditorState.bIndividuallySelected;
		EditorState.bLevelInstanceEditing = Billboard.GetLevelInstanceEditingState();
#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
		EditorState.PrimitiveColor = FActorPrimitiveColorHandler::Get().GetPrimitiveColor(&Billboard);
#endif
#if WITH_EDITORONLY_DATA
		const AActor* OwnerActor = Billboard.GetOwner();
		EditorState.bLocked = Billboard.bShowLockedLocation && OwnerActor && OwnerActor->IsLockLocation();
#endif
		return EditorState;
	}

	/**
	 * Rebuilds the annotation's sprite from the billboard while the billboard renders as an annotation, and returns whether it does. False
	 * means the proxy path, which the caller updates. A missing entity still counts as the annotation path, see UsesAnnotation.
	 */
	static bool UpdateBillboardSprite(const FAnnotationHandle& Handle, const UBillboardComponent& Billboard)
	{
		if (!UsesAnnotation())
		{
			return false;
		}
		if (Handle.IsHandleValid())
		{
			Handle.SetComponentData(MakeBillboardSprite(Billboard));
		}
		return true;
	}

	static FOwnerComponent MakeBillboardOwner(const UBillboardComponent& Billboard, const FHitProxyId HitProxyId)
	{
		FOwnerComponent OwnerComponent;
		OwnerComponent.OwnerPrimitiveId = Billboard.GetPrimitiveSceneId();
		OwnerComponent.HitProxyId = HitProxyId;

		if (Billboard.bOnlyOwnerSee || Billboard.bOwnerNoSee)
		{
			for (const AActor* CurrentOwner = Billboard.GetOwner(); CurrentOwner; CurrentOwner = CurrentOwner->GetOwner())
			{
				OwnerComponent.ActorOwners.Add(CurrentOwner->GetUniqueID());
			}
			UPrimitiveComponentUtilities::ForEachVisibilityOwner(&Billboard, [&OwnerComponent](TObjectPtr<const AActor> VisibilityOwner)
			{
				OwnerComponent.ActorOwners.Add(VisibilityOwner->GetUniqueID());
			});
		}
		return OwnerComponent;
	}
}

FPrimitiveSceneProxy* UBillboardComponent::CreateSceneProxy()
{
	using namespace UE::StateStream::Annotation;

	if (!UE::BillboardAnnotation::UsesAnnotation())
	{
		float SpriteScale = 1.0f;
#if WITH_EDITOR
		if (const AActor* Owner = GetOwner())
		{
			SpriteScale = Owner->SpriteScale;
		}
#endif // WITH_EDITOR
		return new FSpriteSceneProxy(this, SpriteScale);
	}

	if (AnnotationHandle.IsHandleValid())
	{
		return nullptr;
	}

	if (UE::StateStream::FStateStreamProducer* GameProducer = UE::StateStream::GetGameProducer(GetWorld()))
	{
		GameProducer->CreateEntityData(AnnotationHandle, FAnnotationEntity(), UE::StateStream::GetClassTypeId(GetClass()),
			UE::StateStream::GetEntityMobility(Mobility));
	}
	if (!AnnotationHandle.IsHandleValid())
	{
		return nullptr;
	}

	FHitProxyId HitProxyId;
#if WITH_EDITOR
	if (GIsEditor)
	{
		TArray<TRefCountPtr<HHitProxy>> HitProxies;
		AnnotationHitProxy = GetPrimitiveComponentInterface()->CreatePrimitiveHitProxies(HitProxies);
		if (AnnotationHitProxy)
		{
			HitProxyId = AnnotationHitProxy->Id;
		}
	}
#endif

	AnnotationHandle.SetComponentData(FTransformComponent{ GetComponentTransform() });
	AnnotationHandle.SetComponentData(UE::BillboardAnnotation::MakeBillboardVisibility(*this));
	AnnotationHandle.SetComponentData(UE::BillboardAnnotation::MakeBillboardEditorState(*this));
	AnnotationHandle.SetComponentData(UE::BillboardAnnotation::MakeBillboardOwner(*this, HitProxyId));
	AnnotationHandle.SetComponentData(UE::BillboardAnnotation::MakeBillboardSprite(*this));
	return nullptr;
}

void UBillboardComponent::SendRenderTransform_Concurrent()
{
	if (!UE::BillboardAnnotation::UsesAnnotation())
	{
		Super::SendRenderTransform_Concurrent();
		return;
	}

	// Skips UPrimitiveComponent, whose scene update would try to re-add a primitive that has no proxy on purpose.
	// Its bounds update is kept: game-thread code still reads the component's bounds, the annotation does not.
	UpdateBounds();
	AnnotationHandle.SetComponentData(UE::StateStream::Annotation::FTransformComponent{ GetComponentTransform() });
	USceneComponent::SendRenderTransform_Concurrent();
}

void UBillboardComponent::DestroyRenderState_Concurrent()
{
	if (AnnotationHandle.IsHandleValid())
	{
		AnnotationHandle.ReleaseEntityData();
	}
#if WITH_EDITOR
	AnnotationHitProxy.SafeRelease();
#endif
	Super::DestroyRenderState_Concurrent();
}

void UBillboardComponent::PushSelectionToProxy()
{
	if (AnnotationHandle.IsHandleValid())
	{
		AnnotationHandle.SetComponentData(UE::BillboardAnnotation::MakeBillboardEditorState(*this));
	}
	Super::PushSelectionToProxy();
}

void UBillboardComponent::PushHoveredToProxy(const bool bInHovered)
{
	AnnotationHandle.SetComponentData(UE::StateStream::Annotation::FHoverStateComponent{ .bHovered = bInHovered });
	Super::PushHoveredToProxy(bInHovered);
}

void UBillboardComponent::PushEditorVisibilityToProxy(const uint64 InVisibility)
{
	if (AnnotationHandle.IsHandleValid())
	{
		UE::StateStream::Annotation::FVisibilityComponent Visibility = UE::BillboardAnnotation::MakeBillboardVisibility(*this);
		Visibility.HiddenEditorViews = InVisibility;
		AnnotationHandle.SetComponentData(MoveTemp(Visibility));
	}
	Super::PushEditorVisibilityToProxy(InVisibility);
}

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
void UBillboardComponent::PushPrimitiveColorToProxy(const FLinearColor& InPrimitiveColor)
{
	if (AnnotationHandle.IsHandleValid())
	{
		UE::StateStream::Annotation::FEditorStateComponent EditorState = UE::BillboardAnnotation::MakeBillboardEditorState(*this);
		EditorState.PrimitiveColor = InPrimitiveColor;
		AnnotationHandle.SetComponentData(MoveTemp(EditorState));
	}
	Super::PushPrimitiveColorToProxy(InPrimitiveColor);
}
#endif

FBoxSphereBounds UBillboardComponent::CalcBounds(const FTransform& LocalToWorld) const
{
	const float NewScale = LocalToWorld.GetScale3D().GetMax() * (Sprite ? (float)FMath::Max(Sprite->GetSizeX(),Sprite->GetSizeY()) : 1.0f);
	return FBoxSphereBounds(LocalToWorld.GetLocation(),FVector(NewScale,NewScale,NewScale),FMath::Sqrt(3.0f * FMath::Square(NewScale)));
}

bool UBillboardComponent::IsShown(const FEngineShowFlags& ShowFlags) const
{
	return ShowFlags.As<FPrimitiveShowFlags>().BillboardSprites;
}

#if WITH_EDITOR
bool UBillboardComponent::ComponentIsTouchingSelectionBox(const FBox& InSelBBox, const bool bConsiderOnlyBSP, const bool bMustEncompassEntireComponent) const
{
	AActor* Actor = GetOwner();

	if (!bConsiderOnlyBSP && Sprite != nullptr && Actor != nullptr)
	{
		const float Scale = GetComponentTransform().GetMaximumAxisScale();

		// Construct a box representing the sprite
		const FBox SpriteBox(
			Actor->GetActorLocation() - Scale * FMath::Max(Sprite->GetSizeX(), Sprite->GetSizeY()) * FVector(0.5f, 0.5f, 0.5f),
			Actor->GetActorLocation() + Scale * FMath::Max(Sprite->GetSizeX(), Sprite->GetSizeY()) * FVector(0.5f, 0.5f, 0.5f));

		// If the selection box doesn't have to encompass the entire component and it intersects with the box constructed for the sprite, then it is valid.
		// Additionally, if the selection box does have to encompass the entire component and both the min and max vectors of the sprite box are inside the selection box,
		// then it is valid.
		if ((!bMustEncompassEntireComponent && InSelBBox.Intersect(SpriteBox))
			|| (bMustEncompassEntireComponent && InSelBBox.IsInside(SpriteBox)))
		{
			return true;
		}
	}

	return false;
}

bool UBillboardComponent::ComponentIsTouchingSelectionFrustum(const FConvexVolume& InFrustum, const bool bConsiderOnlyBSP, const bool bMustEncompassEntireComponent) const
{
	AActor* Actor = GetOwner();

	if (!bConsiderOnlyBSP && Sprite != nullptr && Actor != nullptr)
	{
		const float Scale = GetComponentTransform().GetMaximumAxisScale();
		const float MaxExtent = FMath::Max(Sprite->GetSizeX(), Sprite->GetSizeY());
		const FVector Extent = Scale * MaxExtent * FVector(0.5f, 0.5f, 0.0f);

		bool bIsFullyContained;
		if (InFrustum.IntersectBox(Actor->GetActorLocation(), Extent, bIsFullyContained))
		{
			return !bMustEncompassEntireComponent || bIsFullyContained;
		}
	}

	return false;
}
#endif

void UBillboardComponent::SetSprite(UTexture2D* NewSprite)
{
	Sprite = NewSprite;
	if (UE::BillboardAnnotation::UpdateBillboardSprite(AnnotationHandle, *this))
	{
		// Keeps the component's bounds, read by game-thread code, in step with the texture size; the proxy path gets this from the render state recreate.
		UpdateBounds();
	}
	else
	{
		MarkRenderStateDirty();
	}
}

void UBillboardComponent::SetUV(int32 NewU, int32 NewUL, int32 NewV, int32 NewVL)
{
	U = NewU;
	UL = NewUL;
	V = NewV;
	VL = NewVL;
	if (!UE::BillboardAnnotation::UpdateBillboardSprite(AnnotationHandle, *this))
	{
		MarkRenderStateDirty();
	}
}

void UBillboardComponent::SetSpriteAndUV(UTexture2D* NewSprite, int32 NewU, int32 NewUL, int32 NewV, int32 NewVL)
{
	U = NewU;
	UL = NewUL;
	V = NewV;
	VL = NewVL;
	SetSprite(NewSprite);
}

void UBillboardComponent::SetOpacityMaskRefVal(float RefVal)
{
	OpacityMaskRefVal = RefVal;
	if (!UE::BillboardAnnotation::UpdateBillboardSprite(AnnotationHandle, *this))
	{
		MarkRenderStateDirty();
	}
}

#if WITH_EDITORONLY_DATA
void UBillboardComponent::SetEditorScale(float InEditorScale)
{
	EditorScale = InEditorScale;
	for(TObjectIterator<UBillboardComponent> It; It; ++It)
	{
		if (!UE::BillboardAnnotation::UpdateBillboardSprite(It->AnnotationHandle, **It))
		{
			It->MarkRenderStateDirty();
		}
	}
}
#endif

