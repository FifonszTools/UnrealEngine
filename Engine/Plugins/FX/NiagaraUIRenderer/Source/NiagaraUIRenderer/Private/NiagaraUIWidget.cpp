// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NiagaraUIWidget.h"
#include "SNiagaraUIWidget.h"
#include "NiagaraUIComponent.h"

#include "NiagaraSystem.h"

#include "Engine/World.h"

UNiagaraUIWidget::UNiagaraUIWidget(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

TSharedRef<SWidget> UNiagaraUIWidget::RebuildWidget()
{
	NiagaraWidget = SNew(SNiagaraUIWidget);

	RecreateOrInitialize();

	return NiagaraWidget.ToSharedRef();
}

void UNiagaraUIWidget::SynchronizeProperties()
{
	Super::SynchronizeProperties();

	if (!NiagaraWidget.IsValid())
	{
		return;
	}

	RecreateOrInitialize();
}

void UNiagaraUIWidget::ReleaseSlateResources(bool bReleaseChildren)
{
	Super::ReleaseSlateResources(bReleaseChildren);

	NiagaraWidget.Reset();
	if (NiagaraComponent)
	{
		NiagaraComponent->DestroyComponent();
		NiagaraComponent = nullptr;
	}
}

#if WITH_EDITOR
const FText UNiagaraUIWidget::GetPaletteCategory()
{
	return FText::FromString(TEXT("Niagara"));
}
#endif

UNiagaraComponent* UNiagaraUIWidget::GetNiagaraComponent() const
{
	return NiagaraComponent;
}

void UNiagaraUIWidget::SetDesiredWidgetSize(FVector2D InSize)
{
	DesiredWidgetSize = InSize;
	if (NiagaraWidget.IsValid())
	{
		NiagaraWidget->SetDesiredSize(InSize);
	}
}

void UNiagaraUIWidget::SetHorizontalAlignment(EHorizontalAlignment InHorizontalAlignment)
{
	HorizontalAlignment = InHorizontalAlignment;
	if (NiagaraWidget.IsValid())
	{
		NiagaraWidget->SetHorizontalAlignment(InHorizontalAlignment);
	}
}

void UNiagaraUIWidget::SetNiagaraSystem(UNiagaraSystem* InNiagaraSystem)
{
	NiagaraSystem = InNiagaraSystem;
	if (NiagaraWidget.IsValid())
	{
		RecreateOrInitialize();
	}
}

void UNiagaraUIWidget::SetScaleMode(ENiagaraUIScaleMode InScaleMode)
{
	ScaleMode = InScaleMode;
	if (NiagaraWidget.IsValid())
	{
		NiagaraWidget->SetScaleMode(InScaleMode);
	}
}

void UNiagaraUIWidget::SetVerticalAlignment(EVerticalAlignment InVerticalAlignment)
{
	VerticalAlignment = InVerticalAlignment;
	if (NiagaraWidget.IsValid())
	{
		NiagaraWidget->SetVerticalAlignment(InVerticalAlignment);
	}
}

void UNiagaraUIWidget::SetWorldToScreenPlane(ENiagaraUIScreenPlane InWorldToScreenPlane)
{
	WorldToScreenPlane = InWorldToScreenPlane;
	if (NiagaraWidget.IsValid())
	{
		NiagaraWidget->SetWorldToScreenPlane(InWorldToScreenPlane);
	}
}

void UNiagaraUIWidget::SetWorldToScreenScale(float InWorldToScreenScale)
{
	WorldToScreenScale = InWorldToScreenScale;
	if (NiagaraWidget.IsValid())
	{
		NiagaraWidget->SetWorldToScreenScale(InWorldToScreenScale);
	}
}

void UNiagaraUIWidget::RecreateOrInitialize()
{
	UWorld* World = GetWorld();
	if (!World || !World->PersistentLevel || World->bIsTearingDown || !NiagaraSystem)
	{
		if (NiagaraComponent != nullptr)
		{
			NiagaraComponent->DestroyComponent();
			NiagaraComponent = nullptr;
		}

		return;
	}

	if (NiagaraComponent == nullptr)
	{
		NiagaraComponent = NewObject<UNiagaraUIComponent>(this);
	}
	NiagaraComponent->SetAsset(NiagaraSystem);

	if (NiagaraWidget)
	{
		if (!NiagaraComponent->IsRegistered())
		{
			NiagaraComponent->RegisterComponentWithWorld(World);
		}
		NiagaraWidget->SetNiagaraComponent(NiagaraComponent);
		NiagaraWidget->SetDesiredSize(DesiredWidgetSize);
		NiagaraWidget->SetWorldToScreenScale(WorldToScreenScale);
		NiagaraWidget->SetScaleMode(ScaleMode);
		NiagaraWidget->SetWorldToScreenPlane(WorldToScreenPlane);
		NiagaraWidget->SetHorizontalAlignment(HorizontalAlignment);
		NiagaraWidget->SetVerticalAlignment(VerticalAlignment);
	}
}
