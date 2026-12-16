// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AssetRegistry/AssetData.h"
#include "Tools/AnimationPreview/ICharacterAnimationPreviewTarget.h"
#include "Tools/CharacterEditToolBase.h"
#include "Templates/SubclassOf.h"
#include "UObject/ObjectPtr.h"
#include "UObject/ScriptInterface.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "CharacterAnimationPreviewTool.generated.h"

#define UE_API CHARACTEREDITTOOLS_API

class ACharacterAnimationPreviewDrivingActor;
class UAnimSequenceBase;
class UCharacterAnimationPreviewAnimInstance;
class UCharacterAnimationPreviewConfig;
class UIKRetargeter;
class URigMapperDefinition;
class UWorld;

USTRUCT(BlueprintType)
struct FCharacterAnimationPreviewToolInitParams
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CharacterEdit|Animation Preview")
	TObjectPtr<UCharacterAnimationPreviewConfig> Config = nullptr;

	/** Animation Blueprint evaluated by the invisible driving actor. Supplied by the host, not the config. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CharacterEdit|Animation Preview")
	TSubclassOf<UCharacterAnimationPreviewAnimInstance> PreviewAnimInstanceClass;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CharacterEdit|Animation Preview")
	FName ToolName = TEXT("AnimationPreview");
};

UENUM(BlueprintType)
enum class ECharacterAnimationPreviewPlayState : uint8
{
	Stopped,
	Paused,
	PlayingForward,
	PlayingReverse,
	Scrubbing
};

/**
 * Session-only preview state: selection and transport do not open transactions or commit to an asset.
 * Like the camera tool, this does not opt into RF_Transactional. A host may enable transactions for
 * the debug details property only; session resources and live transport are never restored by undo.
 */
UCLASS(BlueprintType, Transient, MinimalAPI)
class UCharacterAnimationPreviewTool : public UCharacterEditToolBase
{
	GENERATED_BODY()

public:
	using FInitParams = FCharacterAnimationPreviewToolInitParams;

	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Animation Preview")
	UE_API bool Initialize(const FCharacterAnimationPreviewToolInitParams& InParams);

	/** Null detaches. The host must detach or Shutdown before tearing down the preview world. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Animation Preview")
	UE_API bool SetPreviewWorld(UWorld* InWorld);

	/** Empty detaches. The host must clear this before destroying its adapter or character. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Animation Preview")
	UE_API void SetPreviewTarget(TScriptInterface<ICharacterAnimationPreviewTarget> InTarget);

	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Animation Preview")
	UE_API virtual void Shutdown() override;

	/** Debug display only; changing this never changes collision or animation ticking. */
	UPROPERTY(EditAnywhere, Category = "Debug")
	bool bShowDrivingMesh = false;

	/** Translation of the driving actor, so a visible driving mesh can be placed beside the previewed character. */
	UPROPERTY(EditAnywhere, Category = "Debug")
	FVector DrivingMeshOffset = FVector(100.0, 0.0, 0.0);

	/** Null assets clear the selection; the primary animation defines the timeline. */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Animation Preview")
	UE_API void SetAnimation(UAnimSequenceBase* InPrimaryAnimation, UAnimSequenceBase* InSecondaryAnimation);

	/** Overrides the RigMapper definition applied to the target's face post-process AnimBP (null = passthrough). */
	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Animation Preview")
	UE_API void SetFaceRigMapperDefinition(URigMapperDefinition* InDefinition);

	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Animation Preview")
	UE_API void PlayAnimation();

	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Animation Preview")
	UE_API void PlayReverseAnimation();

	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Animation Preview")
	UE_API void PauseAnimation();

	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Animation Preview")
	UE_API void StopAnimation();

	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Animation Preview")
	UE_API void BeginScrubbingAnimation();

	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Animation Preview")
	UE_API void ScrubAnimation(float InTimeSeconds);

	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Animation Preview")
	UE_API void EndScrubbingAnimation();

	UFUNCTION(BlueprintCallable, Category = "CharacterEdit|Animation Preview")
	UE_API void SetAnimationPlayRate(float InNewPlayRate);

	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Animation Preview")
	UE_API float GetAnimationLength() const;

	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Animation Preview")
	UE_API float GetCurrentPlayTime() const;

	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Animation Preview")
	UE_API int32 GetNumberOfKeys() const;

	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Animation Preview")
	UE_API ECharacterAnimationPreviewPlayState GetAnimationPlayState() const;

	/** True when a driving actor exists and a primary animation is selected, so transport commands have an effect. */
	UFUNCTION(BlueprintPure, Category = "CharacterEdit|Animation Preview")
	UE_API bool IsPreviewAvailable() const;

#if WITH_EDITOR
	UE_API virtual void PostEditUndo() override;
	UE_API virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

protected:
	UE_API virtual void ReconcileAfterUndo() override;

private:
	bool CreateDrivingActor();
	void ReleaseDrivingActor();
	void BindPreviewTarget();
	void UnbindPreviewTarget();
	void ApplyVisibility();
	void ApplyDrivingMeshOffset();
	void ApplyFaceRigMapperDefinition();

	/** Logs a transport command with the resulting play state, or warns that it only updated cached state. */
	void LogTransportCommand(const TCHAR* InCommand) const;
	void CaptureTransport();
	void ApplyTransport();
	UCharacterAnimationPreviewAnimInstance* GetPreviewAnimInstance() const;

#if WITH_EDITOR
	/** Asset picker filter for the animation properties: hides animations the driving skeleton cannot play. */
	UFUNCTION()
	bool ShouldFilterAnimation(const FAssetData& InAssetData) const;
#endif

	UPROPERTY(Transient, NonTransactional)
	TObjectPtr<UCharacterAnimationPreviewConfig> Config;

	UPROPERTY(Transient, NonTransactional)
	TSubclassOf<UCharacterAnimationPreviewAnimInstance> PreviewAnimInstanceClass;

	UPROPERTY(Transient, NonTransactional)
	TObjectPtr<ACharacterAnimationPreviewDrivingActor> DrivingActor;

	UPROPERTY(Transient, NonTransactional)
	TObjectPtr<UIKRetargeter> Retargeter;

	/** Defines the timeline. Editing a selection restarts it from the beginning in the playback direction without changing the transport. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Transient, NonTransactional, Category = "Animation", meta = (AllowPrivateAccess = "true", GetAssetFilter = "ShouldFilterAnimation"))
	TObjectPtr<UAnimSequenceBase> PrimaryAnimation;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Transient, NonTransactional, Category = "Animation", meta = (AllowPrivateAccess = "true", GetAssetFilter = "ShouldFilterAnimation"))
	TObjectPtr<UAnimSequenceBase> SecondaryAnimation;

	/** Optional RigMapper definition applied before RigLogic on the face post-process AnimBP (null = passthrough). */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Transient, NonTransactional, Category = "Animation", meta = (AllowPrivateAccess = "true"))
	TObjectPtr<URigMapperDefinition> FaceRigMapperDefinition;

	/** Unsigned speed; playback direction is owned by the transport. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Transient, NonTransactional, Category = "Animation", meta = (AllowPrivateAccess = "true", ClampMin = "0.05", ClampMax = "10.0"))
	float PlaybackSpeed = 1.0f;

	UPROPERTY(Transient, NonTransactional)
	TWeakObjectPtr<UWorld> PreviewWorld;

	/** May be a C++ or Blueprint implementer; called through Execute_. */
	UPROPERTY(Transient, NonTransactional)
	TScriptInterface<ICharacterAnimationPreviewTarget> PreviewTarget;

	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Debug")
	bool bInitialized = false;

	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Debug")
	bool bIsPreviewTargetBound = false;

	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Debug")
	bool bIsPlaying = false;

	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Debug")
	bool bIsPaused = true;

	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Debug")
	bool bIsScrubbing = false;

	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Debug")
	float PlayRate = 1.0f;

	UPROPERTY(VisibleAnywhere, Transient, NonTransactional, Category = "Debug")
	float CurrentPlayTime = 0.0f;
};

#undef UE_API
