// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GaussianSplatComponent.h"
#include "GaussianSplatEditSession.h"
#include "Modules/ModuleManager.h"

#include "GaussianSplatRenderer.h"

#include "Engine/World.h"
#include "Misc/App.h"
#include "SceneInterface.h"

#define LOCTEXT_NAMESPACE "GaussianSplatsActor"

UGaussianSplatComponent::UGaussianSplatComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
	, PointScaleFactor(1.0f)
	, OpacityScale(1.0f)
	, bInvertToneCurve(false)
	, InverseToneCurveStrength(1.0f)
	, bInvertExpandGamut(true)
{
}

bool UGaussianSplatComponent::HasValidSplatData() const
{
	return IsValid(Asset) && (Asset->GetNumSplats() > 0);
}

void UGaussianSplatComponent::ApplyAssetLocalTransform()
{
	if (IsValid(Asset))
	{
		SetRelativeRotation(Asset->GetLocalRotation());
		SetRelativeScale3D(Asset->GetLocalScale());
	}
}

void UGaussianSplatComponent::OnRegister()
{
	Super::OnRegister();

	if (IsTemplate() || !FApp::CanEverRender())
	{
		return;
	}

	const UWorld* World = GetWorld();
	if (!World || !World->Scene)
	{
		return;
	}

	const EShaderPlatform Platform = World->Scene->GetShaderPlatform();
	ActiveRenderer = FGaussianSplatRendererRegistry::Get().SelectRenderer(Platform);
	if (ActiveRenderer)
	{
		ActiveRenderer->OnComponentRegistered(this);
	}
}

void UGaussianSplatComponent::OnUnregister()
{
	Super::OnUnregister();

	if (ActiveRenderer)
	{
		ActiveRenderer->OnComponentUnregistered(this);
		ActiveRenderer = nullptr;
	}
}

#if WITH_EDITOR
void UGaussianSplatComponent::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	// Applied before Super, which can rerun construction scripts and replace this component with one
	// that copies its current values
	const FName PropertyName = PropertyChangedEvent.Property ? PropertyChangedEvent.Property->GetFName() : NAME_None;
	if (PropertyName == GET_MEMBER_NAME_CHECKED(UGaussianSplatComponent, Asset))
	{
		ApplyAssetLocalTransform();
	}

	Super::PostEditChangeProperty(PropertyChangedEvent);
}
#endif

#if WITH_EDITORONLY_DATA
void UGaussianSplatComponent::SetEditSession(UGaussianSplatEditSession* InEditSession)
{
	EditSession = InEditSession;
	MarkEditPreviewChanged();
}
#endif

#undef LOCTEXT_NAMESPACE
