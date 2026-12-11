// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ViewModels/GaussianSplatEditorViewModel.h"

#include "Toolkit/GaussianSplatEditorToolkit.h"
#include "ViewModels/GaussianSplatEditorPreviewSettings.h"
#include "GaussianSplat.h"
#include "GaussianSplatComponent.h"
#include "UObject/UObjectGlobals.h"

#define LOCTEXT_NAMESPACE "GaussianSplatEditorViewModel"

FGaussianSplatEditorViewModel::~FGaussianSplatEditorViewModel()
{
	UGaussianSplat::GetOnDataChanged().Remove(OnDataChangedHandle);
	FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(OnObjectPropertyChangedHandle);
	if (PreviewSettings)
	{
		PreviewSettings->OnChanged.Unbind();
	}
}

void FGaussianSplatEditorViewModel::Initialize(FGaussianSplatEditorToolkit* EditorToolkit, UGaussianSplat* Asset)
{
	WeakEditorToolkit = StaticCastWeakPtr<FGaussianSplatEditorToolkit>(EditorToolkit->AsWeak());
	WeakAsset = Asset;

	SetupPreviewComponent();
	PreviewSettings = NewObject<UGaussianSplatEditorPreviewSettings>(GetTransientPackage(), NAME_None, RF_Transient);
	PreviewSettings->OnChanged.BindRaw(this, &FGaussianSplatEditorViewModel::OnPreviewSettingsChanged);
	PreviewMaxSHDegree = PreviewSettings->MaxSHDegree;
	OnDataChangedHandle = UGaussianSplat::GetOnDataChanged().AddRaw(this, &FGaussianSplatEditorViewModel::OnSplatDataChanged);
	OnObjectPropertyChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddRaw(this, &FGaussianSplatEditorViewModel::OnObjectPropertyChanged);
}

void FGaussianSplatEditorViewModel::SetupPreviewComponent()
{
	UGaussianSplat* Asset = WeakAsset.Get();
	if (Asset == nullptr)
	{
		return;
	}

	GaussianSplatComponent = NewObject<UGaussianSplatComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	GaussianSplatComponent->Asset = Asset;
	UpdatePreviewTransform();
}

void FGaussianSplatEditorViewModel::UpdatePreviewTransform()
{
	const UGaussianSplat* Asset = WeakAsset.Get();
	if (Asset == nullptr || GaussianSplatComponent == nullptr)
	{
		return;
	}

	GaussianSplatComponent->SetRelativeRotation(Asset->GetLocalRotation());
	GaussianSplatComponent->SetRelativeScale3D(Asset->GetLocalScale());
}

void FGaussianSplatEditorViewModel::UpdatePreviewAsset(bool bAssetChanged)
{
	UGaussianSplat* Asset = WeakAsset.Get();
	if (Asset == nullptr || GaussianSplatComponent == nullptr)
	{
		return;
	}

	PreviewSettings->MinLOD = FMath::Clamp(PreviewSettings->MinLOD, 0, FMath::Max(Asset->GetNumLODLevels() - 1, 0));
	PreviewSettings->MaxSHDegree = FMath::Clamp(PreviewSettings->MaxSHDegree, 0, GaussianSplatCommon::MaxSupportedSHDegree);
	const bool bShowingSourcePreview = SourcePreview != nullptr;
	if (!bAssetChanged && PreviewSettings->MinLOD == PreviewMinLOD && PreviewSettings->MaxSHDegree == PreviewMaxSHDegree && bShowingSourcePreview == bShowSourcePreview)
	{
		return;
	}

	PreviewMinLOD = PreviewSettings->MinLOD;
	PreviewMaxSHDegree = PreviewSettings->MaxSHDegree;
	const int32 PreviewSHDegree = GetPreviewSHDegree();

	UGaussianSplat* OldSourcePreview = SourcePreview;
	if (bShowSourcePreview)
	{
		// A hidden mask change leaves the source preview as it is, so only other data changes recreate it
		if (!SourcePreview || SourcePreviewDataRevision != Asset->GetSourceDataRevision() || SourcePreviewSHDegree != PreviewSHDegree)
		{
			SourcePreview = Asset->CreateSourcePreview(PreviewSHDegree);
			SourcePreviewDataRevision = Asset->GetSourceDataRevision();
			SourcePreviewSHDegree = PreviewSHDegree;
		}
		PreviewAsset = nullptr;
	}
	else
	{
		SourcePreview = nullptr;
		PreviewAsset = (PreviewMinLOD > 0 || PreviewSHDegree < Asset->GetSHDegree()) ? Asset->CreatePreview(PreviewMinLOD, PreviewSHDegree) : nullptr;
	}

	UGaussianSplat* ComponentAsset = SourcePreview ? SourcePreview.Get() : PreviewAsset ? PreviewAsset.Get() : Asset;
	if (GaussianSplatComponent->Asset != ComponentAsset || !bShowSourcePreview)
	{
		GaussianSplatComponent->Asset = ComponentAsset;
		GaussianSplatComponent->ReregisterComponent();
	}

	if (SourcePreview != OldSourcePreview)
	{
		SourcePreviewChanged.Broadcast();
	}
}

void FGaussianSplatEditorViewModel::SetShowSourcePreview(bool bInShowSourcePreview)
{
	if (bShowSourcePreview != bInShowSourcePreview)
	{
		bShowSourcePreview = bInShowSourcePreview;
		UpdatePreviewAsset(false);
	}
}

void FGaussianSplatEditorViewModel::OnSplatDataChanged(UGaussianSplat* ChangedAsset)
{
	if (ChangedAsset == WeakAsset.Get() && (PreviewAsset || SourcePreview || GetPreviewSHDegree() < ChangedAsset->GetSHDegree()))
	{
		UpdatePreviewAsset(true);
	}
}

void FGaussianSplatEditorViewModel::OnObjectPropertyChanged(UObject* Object, FPropertyChangedEvent& PropertyChangedEvent)
{
	if (Object != nullptr && Object == WeakAsset.Get())
	{
		UpdatePreviewTransform();
	}
}

void FGaussianSplatEditorViewModel::OnPreviewSettingsChanged(const FPropertyChangedEvent& PropertyChangedEvent)
{
	// Disables preview update when actively modifying values
	if (PropertyChangedEvent.ChangeType != EPropertyChangeType::Interactive)
	{
		UpdatePreviewAsset(false);
	}
}

uint64 FGaussianSplatEditorViewModel::GetAssetRawMemoryUsage() const
{
	UGaussianSplat* Asset = WeakAsset.Get();
	return Asset ? Asset->GetRawMemoryUsage() : 0;
}

int32 FGaussianSplatEditorViewModel::GetNumberOfSplats() const
{
	UGaussianSplat* Asset = WeakAsset.Get();
	return Asset ? Asset->GetNumSplats() : 0;
}

int32 FGaussianSplatEditorViewModel::GetSHDegree() const
{
	UGaussianSplat* Asset = WeakAsset.Get();
	return Asset ? Asset->GetSHDegree() : 0;
}

int32 FGaussianSplatEditorViewModel::GetPreviewSHDegree() const
{
	return FMath::Min(PreviewMaxSHDegree, GetSHDegree());
}

FBox3f FGaussianSplatEditorViewModel::GetBounds() const
{
	UGaussianSplat* Asset = WeakAsset.Get();
	return Asset ? Asset->GetBounds() : FBox3f(ForceInit);
}

FBox FGaussianSplatEditorViewModel::GetPreviewBounds() const
{
	const FBox3f Bounds = GetBounds();
	if (!Bounds.IsValid || !GaussianSplatComponent)
	{
		return FBox(ForceInit);
	}
	return FBox(Bounds).TransformBy(GaussianSplatComponent->GetComponentTransform());
}

void FGaussianSplatEditorViewModel::SetAssetLocalTransform(const FRotator& Rotation, const FVector& Scale, EPropertyChangeType::Type ChangeType)
{
	UGaussianSplat* Asset = WeakAsset.Get();
	if (Asset == nullptr)
	{
		return;
	}

	FProperty* RotationProperty = FindFProperty<FProperty>(UGaussianSplat::StaticClass(), "LocalRotation");
	FProperty* ScaleProperty = FindFProperty<FProperty>(UGaussianSplat::StaticClass(), "LocalScale");

	Asset->Modify();
	Asset->PreEditChange(RotationProperty);
	Asset->PreEditChange(ScaleProperty);
	Asset->SetLocalRotation(Rotation);
	Asset->SetLocalScale(Scale);

	FPropertyChangedEvent RotationEvent(RotationProperty, ChangeType);
	Asset->PostEditChangeProperty(RotationEvent);
	FPropertyChangedEvent ScaleEvent(ScaleProperty, ChangeType);
	Asset->PostEditChangeProperty(ScaleEvent);
}

void FGaussianSplatEditorViewModel::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(GaussianSplatComponent);
	Collector.AddReferencedObject(PreviewSettings);
	Collector.AddReferencedObject(PreviewAsset);
	Collector.AddReferencedObject(SourcePreview);
}

FString FGaussianSplatEditorViewModel::GetReferencerName() const
{
	return "FGaussianSplatEditorViewModel";
}

#undef LOCTEXT_NAMESPACE
