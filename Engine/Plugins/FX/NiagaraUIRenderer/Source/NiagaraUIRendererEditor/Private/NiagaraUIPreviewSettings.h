// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Math/Color.h"
#include "Math/Vector2D.h"
#include "NiagaraUITypes.h"
#include "Types/SlateEnums.h"
#include "UObject/Object.h"
#include "UObject/SoftObjectPath.h"
#include "NiagaraUIPreviewSettings.generated.h"

/** How the UI Preview tab maps and frames a system; mirrors the Niagara UI Widget's properties. */
USTRUCT()
struct FNiagaraUIPreviewSettings
{
	GENERATED_BODY()

	/** Size of the preview widget in pixels. */
	UPROPERTY(EditAnywhere, Category = "Widget", meta = (ClampMin = "1.0"))
	FVector2D PreviewSize = FVector2D(512.0, 512.0);

	/** Scale to translate Niagara units to UI units. */
	UPROPERTY(EditAnywhere, Category = "Widget")
	float WorldToScreenScale = 1.0f;

	/** Axis to translate Niagara to UI. */
	UPROPERTY(EditAnywhere, Category = "Widget", meta = (SegmentedDisplay))
	ENiagaraUIScreenPlane WorldToScreenPlane = ENiagaraUIScreenPlane::XY;

	/** Horizontal alignment that represents the world origin. */
	UPROPERTY(EditAnywhere, Category = "Widget")
	TEnumAsByte<EHorizontalAlignment> HorizontalAlignment = HAlign_Center;

	/** Vertical alignment that represents the world origin. */
	UPROPERTY(EditAnywhere, Category = "Widget")
	TEnumAsByte<EVerticalAlignment> VerticalAlignment = VAlign_Center;

	UPROPERTY(EditAnywhere, Category = "Preview")
	FLinearColor BackgroundColor = FLinearColor(0.02f, 0.02f, 0.02f, 1.0f);

	/** Clip particles to the preview widget, as a parent widget set to Clip to Bounds would. */
	UPROPERTY(EditAnywhere, Category = "Preview")
	bool bClipToBounds = true;

	/** Restart the system when it completes. */
	UPROPERTY(EditAnywhere, Category = "Preview")
	bool bLoop = true;
};

/** Per-user UI Preview settings, keyed by system so the asset is never dirtied. */
UCLASS(config = EditorPerProjectUserSettings)
class UNiagaraUIPreviewUserSettings : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(config)
	TMap<FSoftObjectPath, FNiagaraUIPreviewSettings> PerSystemSettings;
};
