// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MetaHumanSkeletalMeshEditTool.h"

#include "SkeletalMeshTool/SkeletalMeshToolInternal.h"
#include "MetaHumanSkeletalMeshEditToolConfig.h"
#include "MetaHumanTechEditToolsLog.h"
#include "MetaHumanSkeletalMeshUtils.h"
#include "MetaHumanCommonDataUtils.h"
#include "MetaHumanResourceArchive.h"
#include "MetaHumanResourceArchiveData.h"

#include "Animation/Skeleton.h"
#include "AsyncFunctionResult/AsyncFunctionResultUtils.h"
#include "AsyncFunctionResult/AsyncFunctionResultVoid.h"
#include "DNA.h"
#include "SkelMeshDNAUtils.h"
#include "DNAReader.h"
#include "DNAUtils.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "HAL/IConsoleManager.h"
#include "Kismet/KismetSystemLibrary.h"
#include "ScopedTransaction.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/Package.h"

#define LOCTEXT_NAMESPACE "MetaHumanSkeletalMeshEditTool"

namespace UE::MetaHuman::SkeletalMeshEditTool::Private
{
	// Parity with the reference Move tool's gizmo boundary constraint: how much the per-region gizmo position box is
	// shrunk before clamping, whether it is expanded to include the current position, and the elasticity of the soft
	// bound beyond the box.
	constexpr float GizmoBBoxReduction = 0.2f;
	constexpr bool bGizmoExpandBoundsToCurrent = true;
	constexpr float GizmoBBoxSoftBound = 0.2f;

	/**
	 * Constrains a gizmo translation to the region's press-time position bounds with a soft (sigmoid) allowance
	 * beyond the box: inside the bounds the handle moves freely, past them it eases to a near-stop rather than
	 * being hard-clamped. Returns the constrained delta relative to InBeginPosition.
	 */
	FVector3f ConstrainGizmoTranslation(
		const FVector3f& InBeginPosition,
		const FVector3f& InMinPosition,
		const FVector3f& InMaxPosition,
		const FVector3f& InDelta)
	{
		FVector3f NewPosition = InBeginPosition + InDelta;
		const FVector3f BoundedPosition = NewPosition.BoundToBox(InMinPosition, InMaxPosition);
		const FVector3f BoundDelta = NewPosition - BoundedPosition;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			// Inside the box BoundDelta is 0 and this leaves the position untouched; outside, the sigmoid saturates
			// so the handle can only ease a little past the model bounds.
			NewPosition[Axis] = BoundedPosition[Axis] + 2.0f / (1.0f + FMath::Exp(-2.0f * BoundDelta[Axis] * GizmoBBoxSoftBound)) - 1.0f;
		}
		return NewPosition - InBeginPosition;
	}

	// The largest coordinate a script may give for a point or delta, in centimeters. The character stands about 2 m tall at
	// the origin and a face region eases to a stop within a few centimeters, so 100 m is far past any use. It also keeps
	// the value well inside the float range the face model works in, so squared distances cannot overflow.
	constexpr double MaxScriptCoordinate = 10000.0;

	/** For scripts: raises a script error naming InWhat and returns false when InValue is not finite or is out of range. */
	bool CheckScriptVector(const FString& InOperationName, const TCHAR* InWhat, const FVector& InValue)
	{
		const bool bIsInRange = FMath::Abs(InValue.X) <= MaxScriptCoordinate && FMath::Abs(InValue.Y) <= MaxScriptCoordinate
			&& FMath::Abs(InValue.Z) <= MaxScriptCoordinate;
		if (!bIsInRange)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: the %s (%s) is not finite or is out of range; give each of X, Y and Z as a number of centimeters from %.0f to %.0f."),
				*InOperationName, InWhat, *InValue.ToString(), -MaxScriptCoordinate, MaxScriptCoordinate));
			return false;
		}
		return true;
	}
}

namespace UE::MetaHuman
{
	// Selects whether interactive face edits reproduce only LOD 0 or every LOD.
	static TAutoConsoleVariable<bool> CVarMetaHumanTechToolsUpdateAllLODsOnFaceEdit
	{
		TEXT("mh.TechTools.UpdateAllLODsOnFaceEdit"),
		false,
		TEXT("If true, every LOD updates during interactive face edits; otherwise only LOD 0. Defaults to false."),
		ECVF_Default
	};

	static USkeletalMesh* DuplicatePrebuiltBodyMesh(TNotNull<USkeletalMesh*> InPrebuiltBodyMesh, TNotNull<UObject*> InOuter, FName InDNAName)
	{
		// DuplicateObject is templated on the source-object type; template argument deduction does not
		// consider TNotNull's implicit conversion, so convert to plain pointers first.
		USkeletalMesh* PrebuiltMesh = InPrebuiltBodyMesh;
		UObject* Outer = InOuter;
		USkeletalMesh* BodyMesh = DuplicateObject(PrebuiltMesh, Outer);
		if (BodyMesh)
		{
			FMetaHumanSkeletalMeshUtils::DuplicateDNAIntoMesh(BodyMesh, InDNAName);
		}
		return BodyMesh;
	}
}

UMetaHumanSkeletalMeshEditTool::UMetaHumanSkeletalMeshEditTool()
	// Initialize fills these empty states.
	: FaceState(MakeShared<FFaceState>())
	, BodyState(MakeShared<FBodyState>())
{
}

// ============================================================================
// Construction & lifecycle
// ============================================================================

bool UMetaHumanSkeletalMeshEditTool::Initialize(const FInitParams& InParams)
{
	check(!HasAnyFlags(RF_ClassDefaultObject));

	// Params other than the config and the edit state.
	ToolName = InParams.ToolName;
	SetTransactionLabel(InParams.TransactionSessionName);
	OuterForGeneratedAssets = InParams.OuterForGeneratedAssets;
	GeneratedAssetNamePrefix = InParams.GeneratedAssetNamePrefix;
	Extensions = InParams.Extensions;

	// Everything derived from the config and edit state except the identity states and DNA.
	FEditState EditState = InParams.InitialState;
	if (!InitFromConfig(InParams, EditState))
	{
		return false;
	}

	// Restore face/body states, apply extensions, and adapt only default or migrated faces.
	if (!InitIdentityStates(EditState, InParams.Extensions))
	{
		return false;
	}
	FaceEvaluationSettings = EditState.FaceEvaluationSettings;

	CommittedEditState = EditState;
	LastMaterializedFixedBodyName = CommittedEditState.bFixedBodyType ? CommittedEditState.BodyMeshName : NAME_None;
	bFaceDirtySinceCommit = false;
	bBodyDirtySinceCommit = false;
	FaceTarget = FMetaHumanSkelMeshEditTarget();
	BodyTarget = FMetaHumanSkelMeshEditTarget();
	return true;
}

bool UMetaHumanSkeletalMeshEditTool::InitFromConfig(const FInitParams& InParams, FEditState& InOutEditState)
{
	Config = InParams.Config;
	MissingAutorigDataFiles.Reset();
	if (!ensure(Config))
	{
		return false;
	}
	CacheMissingAutorigDataFiles(InParams.ToolName);

	// Keep the config so later fixed-body selections can resolve and validate catalog entries.

	// The config owns and caches the solver models, sharing them across every character that references it.
	const TSharedPtr<FIdentityModels> ConfigIdentityModels = Config->GetOrBuildIdentityModels();
	if (!ConfigIdentityModels.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"Initialize: identity config '%ls' failed to build its identity models", *Config->GetName());
		return false;
	}

	const bool bFixedBodyType = Config->BodyMode == EMetaHumanIdentityBodyMode::FixedMeshSet;
	InOutEditState.bFixedBodyType = bFixedBodyType;
	if (bFixedBodyType)
	{
		// Resolve the character's selection, then the config default. Check each entry because catalog data can be stale.
		const FMetaHumanIdentityBodyMesh* ResolvedBodyMesh = InOutEditState.BodyMeshName.IsNone()
			? nullptr
			: Config->FindBodyMesh(InOutEditState.BodyMeshName);

		if (!ResolvedBodyMesh && !InOutEditState.BodyMeshName.IsNone())
		{
			// The catalog may change after the character is saved. Fall back when the selection is stale.
			UE_LOGF(LogMetaHumanTechEditTools, Warning,
				"Initialize: body selection '%ls' matches no entry in identity config '%ls'; using the default",
				*InOutEditState.BodyMeshName.ToString(), *Config->GetName());
		}

		if (!ResolvedBodyMesh)
		{
			ResolvedBodyMesh = Config->FindDefaultBodyMesh();
		}

		if (!ResolvedBodyMesh)
		{
			UE_LOGF(LogMetaHumanTechEditTools, Error,
				"Initialize: identity config '%ls' is in fixed body mode but its DefaultBodyMesh '%ls' matches no "
				"entry in its BodyMeshSet",
				*Config->GetName(), *Config->DefaultBodyMesh.ToString());
			return false;
		}

		// Record the resolved entry so a stale selection is fixed instead of reported on every load.
		InOutEditState.BodyMeshName = ResolvedBodyMesh->Name;

		FSoftObjectPath BodyArchetypeMeshAsset = ResolvedBodyMesh->Mesh.ToSoftObjectPath();
		if (BodyArchetypeMeshAsset.IsNull())
		{
			UE_LOGF(LogMetaHumanTechEditTools, Error,
				"Initialize: body '%ls' in identity config '%ls' has no Mesh set",
				*ResolvedBodyMesh->Name.ToString(), *Config->GetName());
			return false;
		}

		// Fixed bodies use the prebuilt mesh. Face-from-body adapts to its combined head/body mesh.
		USkeletalMesh* CombinedBodyMesh = ResolvedBodyMesh->CombinedMesh.LoadSynchronous();
		const TSharedPtr<IDNAReader> CombinedBodyDnaReader = Config->LoadCombinedBodyDnaReader();
		if (!CombinedBodyMesh || !CombinedBodyDnaReader.IsValid())
		{
			UE_LOGF(LogMetaHumanTechEditTools, Error,
				"Initialize: fixed body mode requires body '%ls' to have a CombinedMesh (%ls) and identity config "
				"'%ls' to have a loadable CombinedBodyDna (%ls)",
				*ResolvedBodyMesh->Name.ToString(),
				CombinedBodyMesh ? TEXT("set") : TEXT("missing"),
				*Config->GetName(),
				CombinedBodyDnaReader.IsValid() ? TEXT("loaded") : TEXT("missing"));
			return false;
		}

		FMetaHumanSkelMeshToolNeckAdaptParams FixedBodyNeckAdaptParams;
		FixedBodyNeckAdaptParams.CombinedArchetypeDna = CombinedBodyDnaReader;
		FixedBodyCombinedMesh = CombinedBodyMesh;
		FixedBodyMesh = ResolvedBodyMesh->Mesh.LoadSynchronous();
		FixedBodyNeckAdaptParams.GetCombinedBodyMesh = [this](EMetaHumanBodyType) -> USkeletalMesh*
			{
				return FixedBodyCombinedMesh;
			};
		NeckAdaptParams = MoveTemp(FixedBodyNeckAdaptParams);
	}
	else if (ConfigIdentityModels->Body.IsValid() && !ConfigIdentityModels->BodyArchetypeDna.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning,
			"Initialize: identity config '%ls' is in parametric body mode but has no BodyArchetypeDna; body mesh "
			"generation and the face bind-pose sync are disabled (state editing only)",
			*Config->GetName());
	}

	IdentityModels = ConfigIdentityModels;
	
	return true;
}

bool UMetaHumanSkeletalMeshEditTool::MaterializeStatesFromEditState(
	const FEditState& InEditState, 
	const FInitExtensionParams& InExtensions, 
	TSharedPtr<FFaceState>& OutFaceState, 
	TSharedPtr<FBodyState>& OutBodyState) const
{
	if (!IdentityModels.IsValid() || !IdentityModels->Face.IsValid())
	{
		return false;
	}

	// Set evaluation settings before Deserialize, then apply the texture index and head scale.
	TSharedPtr<FFaceState> Face = IdentityModels->Face->CreateState();
	if (!Face.IsValid())
	{
		return false;
	}

	FMetaHumanCharacterIdentity::FSettings Settings = Face->GetSettings();
	Settings.SetGlobalVertexDeltaScale(InEditState.FaceEvaluationSettings.GlobalDelta);
	Settings.SetGlobalHighFrequencyScale(InEditState.FaceEvaluationSettings.HighFrequencyDelta);
	Face->SetSettings(Settings);

	const bool bFaceWasDefault = InEditState.FaceStateData.GetSize() == 0;
	if (!bFaceWasDefault && !Face->Deserialize(InEditState.FaceStateData))
	{
		return false;
	}
	Face->SetHighFrequencyVariant(InEditState.FaceTextureIndex);
	Face->SetFaceScale(InEditState.FaceEvaluationSettings.HeadScale);

	// ---- Body: solver-backed only; a fixed body keeps the inert placeholder. ----
	TSharedPtr<FBodyState> Body = IsBodyModelValid() ? IdentityModels->Body->CreateState() : MakeShared<FBodyState>();
	if (IsBodyModelValid() && !Body.IsValid())
	{
		return false;
	}
	if (IsBodyModelValid() && InEditState.BodyStateData.GetSize() > 0 && !Body->Deserialize(InEditState.BodyStateData))
	{
		return false;
	}

	// Restored face parameters omit derived body context; do not fit the neck again.
	if (!bFaceWasDefault && !RestoreFaceBodyContext(*Face, *Body, InEditState))
	{
		return false;
	}

	// Reapply variants and expression activations after restore; serialization omits them and the setters replace their
	// values.
	if (InExtensions.EyelashesVariantIndex.IsSet())
	{
		UE::MetaHuman::StateOps::SetEyelashesVariant(*Face, InExtensions.EyelashesVariantIndex.GetValue());
	}
	if (InExtensions.Teeth.IsSet())
	{
		UE::MetaHuman::StateOps::SetTeethExpressionActivations(*Face, InExtensions.Teeth.GetValue());
		UE::MetaHuman::StateOps::SetTeethVariant(*Face, InExtensions.Teeth.GetValue());
	}

	OutFaceState = MoveTemp(Face);
	OutBodyState = MoveTemp(Body);
	return true;
}

bool UMetaHumanSkeletalMeshEditTool::InitIdentityStates(FEditState& InOutEditState, const FInitExtensionParams& InExtensions)
{
	TSharedPtr<FFaceState> NewFace;
	TSharedPtr<FBodyState> NewBody;
	const bool bIsNormalized = NormalizeIdentityStates(InOutEditState, InExtensions, NewFace, NewBody);
	if (!bIsNormalized)
	{
		return false;
	}
	FaceState = NewFace.ToSharedRef();
	BodyState = NewBody.ToSharedRef();
	return true;
}

bool UMetaHumanSkeletalMeshEditTool::NormalizeIdentityStates(
	FEditState& InOutEditState,
	const FInitExtensionParams& InExtensions,
	TSharedPtr<FFaceState>& OutFaceState,
	TSharedPtr<FBodyState>& OutBodyState) const
{
	TSharedPtr<FFaceState> NewFace;
	TSharedPtr<FBodyState> NewBody;
	const bool bFaceWasDefault = InOutEditState.FaceStateData.GetSize() == 0;
	const bool bBodyWasDefault = InOutEditState.BodyStateData.GetSize() == 0;
	if (!MaterializeStatesFromEditState(InOutEditState, InExtensions, NewFace, NewBody))
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"Initialize: identity config '%ls' failed to create states from the supplied edit state", *Config->GetName());
		return false;
	}

	// Migrate restored v1 face states; new archetype states already use the current version.
	const bool bIsV1Face = !bFaceWasDefault && NewFace->GetInternalSerializationVersion() == 1;
	if (bIsV1Face)
	{
		if (!IsBodyModelValid())
		{
			UE_LOGF(LogMetaHumanTechEditTools, Error,
				"Initialize: cannot migrate a legacy version-1 face state without a body model");
			return false;
		}
		if (!UE::MetaHuman::StateOps::MigrateLegacyV1States(*IdentityModels, *NewFace, *NewBody))
		{
			UE_LOGF(LogMetaHumanTechEditTools, Error, "Initialize: failed to migrate legacy version-1 identity states");
			return false;
		}
	}

	TSharedRef<FFaceState> Face = NewFace.ToSharedRef();
	const TSharedRef<FBodyState> Body = NewBody.ToSharedRef();

	// Adapt only what is not already adapted: a default state (fresh archetype) or a just-migrated v1 state.
	if (bFaceWasDefault || bIsV1Face)
	{
		if (NeckAdaptParams.IsSet())
		{
			const TOptional<UE::MetaHuman::MeshOps::FNeckAdaptInputs> Inputs = MakeNeckAdaptInputs(FixedBodyCombinedMesh, *Face);
			if (!Inputs.IsSet())
			{
				return false;
			}

			Face = UE::MetaHuman::MeshOps::AdaptNeckState(*Face, *Inputs);
		}
		else
		{
			Face = AdaptFaceStateToBody(Face, *Body);
		}

		// Save the adapted face state as the initial committed state.
		FSharedBuffer FaceBuffer;
		Face->Serialize(FaceBuffer);
		InOutEditState.FaceStateData = FaceBuffer;
	}

	// Seed the default solver body's restore point and retain migrated state.
	if (IsBodyModelValid() && (bBodyWasDefault || bIsV1Face))
	{
		FSharedBuffer BodyBuffer;
		if (!Body->Serialize(BodyBuffer))
		{
			UE_LOGF(LogMetaHumanTechEditTools, Error, "Initialize: failed to serialize the initial body state");
			return false;
		}
		InOutEditState.BodyStateData = MoveTemp(BodyBuffer);
	}

	OutFaceState = Face;
	OutBodyState = Body;
	return true;
}

TSharedRef<UMetaHumanSkeletalMeshEditTool::FFaceState> UMetaHumanSkeletalMeshEditTool::AdaptFaceStateToBody(const TSharedRef<FFaceState>& InFaceState, const FBodyState& InBodyState) const
{
	if (NeckAdaptParams.IsSet())
	{
		// Fixed mode: neck-adapt against the fixed-body combined-mesh
		const TOptional<UE::MetaHuman::MeshOps::FNeckAdaptInputs> Inputs = MakeNeckAdaptInputs(FixedBodyCombinedMesh, *InFaceState);
		return Inputs.IsSet() ? UE::MetaHuman::MeshOps::AdaptNeckState(*InFaceState, *Inputs) : InFaceState;
	}
	if (IsBodyModelValid())
	{
		// Parametric mode: the supplied body state drives the face's body-dependent region.
		return UE::MetaHuman::StateOps::FaceFromBodyCore(*InFaceState, InBodyState);
	}
	// Neither a fixed body nor a body model: there is nothing to adapt against.
	return InFaceState;
}

bool UMetaHumanSkeletalMeshEditTool::RestoreFaceBodyContext(FFaceState& InOutFace, const FBodyState& InBody, const FEditState& InEditState) const
{
	if (InEditState.bHasFaceDNA)
	{
		return true;
	}

	if (InEditState.bFixedBodyType)
	{
		// Resolve the restored selection, never an attached output or the previous selection's cache.
		const FMetaHumanIdentityBodyMesh* Definition = Config ? Config->FindBodyMesh(InEditState.BodyMeshName) : nullptr;
		USkeletalMesh* CombinedMesh = Definition ? Definition->CombinedMesh.LoadSynchronous() : nullptr;
		if (!CombinedMesh || !CombinedMesh->GetMeshDescription(0) || !NeckAdaptParams.IsSet())
		{
			return false;
		}

		const TOptional<UE::MetaHuman::MeshOps::FNeckAdaptInputs> Inputs = MakeNeckAdaptInputs(CombinedMesh, InOutFace);
		if (!Inputs.IsSet())
		{
			return false;
		}

		FMetaHumanCharacterIdentity::FSettings Settings = InOutFace.GetSettings();
		Settings.SetCompatibilityEvaluation(true);
		Settings.LockBodyFaceState(false);
		InOutFace.SetSettings(Settings);
		// The snapshot already converts coordinates. Retain the deserialized fixed-body normals.
		InOutFace.SetBodyJointsAndBodyFaceVertices(Inputs->BodyJoints, Inputs->CombinedVertices);
	}
	else if (IsBodyModelValid())
	{
		const FMetaHumanRigEvaluatedState BodyEvaluation = InBody.GetVerticesAndVertexNormals();
		InOutFace.SetBodyJointsAndBodyFaceVertices(InBody.CopyComponentPose(), BodyEvaluation.Vertices);
		InOutFace.SetBodyVertexNormals(BodyEvaluation.VertexNormals, InBody.GetNumVerticesPerLOD());
	}

	return true;
}

USkeletalMesh* UMetaHumanSkeletalMeshEditTool::GetFaceMeshTarget() const
{
	return FaceTarget.Mesh.Get();
}

USkeletalMesh* UMetaHumanSkeletalMeshEditTool::GetBodyMeshTarget() const
{
	return BodyTarget.Mesh.Get();
}

TSharedPtr<FDNAToSkelMeshMap> UMetaHumanSkeletalMeshEditTool::GetFaceDnaMap() const
{
	return FaceTarget.DnaMap.Pin();
}

TSharedPtr<FDNAToSkelMeshMap> UMetaHumanSkeletalMeshEditTool::GetBodyDnaMap() const
{
	return BodyTarget.DnaMap.Pin();
}

void UMetaHumanSkeletalMeshEditTool::SetFaceMeshTarget(USkeletalMesh* InFaceMesh, TSharedPtr<FDNAToSkelMeshMap> InFaceDnaMap)
{
	FaceTarget.Mesh = InFaceMesh;
	FaceTarget.DnaMap = InFaceDnaMap;

	// DNA-driven targets are not solver-synced, even after a successful build; detached targets are pending.
	FaceTarget.bSyncedToActiveState = !CommittedEditState.bHasFaceDNA && InFaceMesh != nullptr && InFaceDnaMap.IsValid();
}

void UMetaHumanSkeletalMeshEditTool::SetBodyMeshTarget(
	USkeletalMesh* InBodyMesh,
	TSharedPtr<FDNAToSkelMeshMap> InBodyDnaMap)
{
	BodyTarget.Mesh = InBodyMesh;
	BodyTarget.DnaMap = InBodyDnaMap;

	// DNA-driven targets are not solver-synced, even after a successful build; detached targets are pending.
	BodyTarget.bSyncedToActiveState = !CommittedEditState.bHasBodyDNA && InBodyMesh != nullptr && InBodyDnaMap.IsValid();
}

UMetaHumanSkeletalMeshEditTool::FIdentityModels UMetaHumanSkeletalMeshEditTool::CreateIdentityModels(const FIdentityModelInitParams& InParams)
{
	return UE::MetaHuman::Construction::CreateIdentityModels(InParams);
}

USkeletalMesh* UMetaHumanSkeletalMeshEditTool::CreateFaceMeshFromDna(USkeleton* InSkeleton, TNotNull<UObject*> InOuter, const TSharedPtr<IDNAReader>& InDNAReader)
{
	// InOuter supplies the asset package; the caller must keep the returned mesh alive.
	return UE::MetaHuman::Construction::CreateFaceMeshFromDna(InSkeleton, InOuter, InDNAReader);
}

USkeletalMesh* UMetaHumanSkeletalMeshEditTool::CreateBodyMeshFromDna(USkeleton* InSkeleton, TNotNull<UObject*> InOuter, const TSharedPtr<IDNAReader>& InDNAReader)
{
	return UE::MetaHuman::Construction::CreateBodyMeshFromDna(InSkeleton, InOuter, InDNAReader);
}

UPhysicsAsset* UMetaHumanSkeletalMeshEditTool::CreatePhysicsAssetForCharacter(UPhysicsAsset* InArchetype, const FString& InCharacterName, TNotNull<UObject*> InOuter, const FBodyState& InBodyState) const
{
	return UE::MetaHuman::Construction::CreatePhysicsAssetForCharacter(InArchetype, InCharacterName, InOuter, InBodyState);
}

// ============================================================================
// State access & queries
// ============================================================================

FMetaHumanSkelMeshToolMeshTargets UMetaHumanSkeletalMeshEditTool::GetAttachedTargets() const
{
	FMetaHumanSkelMeshToolMeshTargets Targets;
	Targets.FaceMesh = FaceTarget.Mesh.Get();
	Targets.BodyMesh = BodyTarget.Mesh.Get();
	Targets.FaceDnaMap = FaceTarget.DnaMap.Pin();
	Targets.BodyDnaMap = BodyTarget.DnaMap.Pin();
	return Targets;
}

void UMetaHumanSkeletalMeshEditTool::SetMeshTargets(const FMetaHumanSkelMeshToolMeshTargets& InTargets)
{
	SetFaceMeshTarget(InTargets.FaceMesh, InTargets.FaceDnaMap);
	SetBodyMeshTarget(InTargets.BodyMesh, InTargets.BodyDnaMap);
}

UMetaHumanSkeletalMeshEditTool::FGeneratedTarget UMetaHumanSkeletalMeshEditTool::GenerateBodyTarget(const TSharedPtr<const FBodyState>& InCommittedBody) const
{
	FGeneratedTarget Result;

	if (!IdentityModels.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"GenerateBodyTarget: tool '%ls' has no identity models; call Initialize first", *ToolName.ToString());
		return Result;
	}

	const bool bRequiresBodyArchetypeDna = !CommittedEditState.bFixedBodyType
		&& !CommittedEditState.bHasBodyDNA && IsBodyModelValid();
	if (bRequiresBodyArchetypeDna && !IdentityModels->BodyArchetypeDna.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"GenerateBodyTarget: tool '%ls' requires body archetype DNA to generate a state-driven body mesh",
			*ToolName.ToString());
		return Result;
	}

	TSharedPtr<FDNAToSkelMeshMap> BodyDnaMap{};
	USkeletalMesh* BodyMesh = nullptr;
	if (CommittedEditState.bFixedBodyType)
	{
		// Fixed mode: duplicate the selected catalog body
		const FMetaHumanIdentityBodyMesh* BodyDefinition = Config ? Config->FindBodyMesh(CommittedEditState.BodyMeshName) : nullptr;
		USkeletalMesh* CatalogBodyMesh = BodyDefinition ? BodyDefinition->Mesh.LoadSynchronous() : nullptr;
		if (CatalogBodyMesh && OuterForGeneratedAssets)
		{
			BodyMesh = UE::MetaHuman::DuplicatePrebuiltBodyMesh(CatalogBodyMesh, OuterForGeneratedAssets,
				UE::MetaHuman::Construction::MakeGeneratedDNAName(GeneratedAssetNamePrefix, TEXT("Body")));
		}

		if (!BodyMesh)
		{
			UE_LOGF(LogMetaHumanTechEditTools, Error,
				"GenerateBodyTarget: failed to resolve selected fixed body '%ls' from identity config '%ls'",
				*CommittedEditState.BodyMeshName.ToString(), Config ? *Config->GetName() : TEXT("<null>"));
			return Result;
		}

		// Fixed bodies carry no DNA and are never reproduced into; attach an empty map 
		BodyDnaMap = MakeShared<FDNAToSkelMeshMap>();
	}
	else
	{
		FCreationParams CreationParams;
		CreationParams.OuterForGeneratedAssets = OuterForGeneratedAssets;
		CreationParams.GeneratedAssetNamePrefix = GeneratedAssetNamePrefix;
		CreationParams.FaceArchetypeMeshAsset = Config ? Config->FaceArchetypeMesh.ToSoftObjectPath() : FSoftObjectPath();
		CreationParams.BodyArchetypeMeshAsset = Config ? Config->BodyArchetypeMesh.ToSoftObjectPath() : FSoftObjectPath();
		// Only DNA builds need the archetype skeleton; otherwise Interchange creates an unshared skeleton.
		// Skip loading the archetype for state-driven builds.
		if (CommittedEditState.bHasBodyDNA)
		{
			CreationParams.BodySkeleton = Config ? Config->GetBodyArchetypeSkeleton() : nullptr;
			if (!CreationParams.BodySkeleton)
			{
				UE_LOGF(LogMetaHumanTechEditTools, Error,
					"GenerateBodyTarget: tool '%ls' cannot build the body from DNA without the body archetype skeleton", *ToolName.ToString());
				return Result;
			}
		}
		CreationParams.IdentityModels = IdentityModels;
		CreationParams.bCreateMeshFromDNA = false;
		CreationParams.bBuildArchetypeMeshesFromDna = false;
		CreationParams.NeckAdaptParams = NeckAdaptParams;
		BodyMesh = UE::MetaHuman::Construction::GenerateBodySKMFromStateDNAOrArchetype(CommittedEditState, CreationParams);
		if (!BodyMesh)
		{
			UE_LOGF(LogMetaHumanTechEditTools, Error,
				"GenerateBodyTarget: archetype body construction failed for tool '%ls'", *ToolName.ToString());
			return Result;
		}

		BodyDnaMap = MakeShareable(USkelMeshDNAUtils::CreateMapForUpdatingNeutralMesh(BodyMesh));
		if (!BodyDnaMap.IsValid() || BodyDnaMap->ImportDNAVtxToUEVtxIndex.IsEmpty())
		{
			UE_LOGF(LogMetaHumanTechEditTools, Error,
				"GenerateBodyTarget: failed to create a DNA map for the generated body mesh of tool '%ls'", *ToolName.ToString());
			return Result;
		}

		if (CommittedEditState.bHasBodyDNA)
		{
			// TODO: Does the MH character class need state-derived normals after loading body DNA?

			// Body-DNA-driven build.
			TArray<uint8> DNABuffer = CommittedEditState.BodyDNABuffer;
			TSharedPtr<IDNAReader> BodyDnaReader = ReadDNAFromBuffer(&DNABuffer, EDNADataLayer::All);
			if (BodyDnaReader.IsValid())
			{
				check(InCommittedBody.IsValid());
				UE::MetaHuman::MeshOps::UpdateBodyMeshFromDnaForBuild(BodyMesh, BodyDnaMap, BodyDnaReader.ToSharedRef(), *InCommittedBody);
			}
			else
			{
				UE_LOGF(LogMetaHumanTechEditTools, Error,
					"GenerateBodyTarget: tool '%ls' - failed to parse body DNA buffer; body mesh left at its archetype build",
					*ToolName.ToString());
			}
		}
		else if (IsBodyModelValid())
		{
			// Update the new archetype copy from committed body state.
			check(InCommittedBody.IsValid());
			UE::MetaHuman::MeshOps::ReproduceBodyMesh(
				BodyMesh,
				BodyDnaMap.ToSharedRef(),
				*InCommittedBody,
				InCommittedBody->GetVerticesAndVertexNormals(),
				ELodUpdateOption::All,
				/*bInUpdateDnaState*/ true,
				nullptr,
				nullptr,
				IdentityModels->BodyArchetypeDna.ToSharedRef());
		}
	}

	Result.Mesh = TStrongObjectPtr<USkeletalMesh>(BodyMesh);
	Result.DnaMap = BodyDnaMap;
	return Result;
}

UMetaHumanSkeletalMeshEditTool::FGeneratedTarget UMetaHumanSkeletalMeshEditTool::GenerateFaceTarget(
	const TSharedPtr<const FFaceState>& InCommittedFace, 
	const TSharedPtr<const FBodyState>& InCommittedBody) const
{
	FGeneratedTarget Result;

	if (!Config)
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"GenerateFaceTarget: tool '%ls' has no config; call Initialize first", *ToolName.ToString());
		return Result;
	}

	if (!IdentityModels.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"GenerateFaceTarget: tool '%ls' has no identity models; call Initialize first", *ToolName.ToString());
		return Result;
	}

	if (!OuterForGeneratedAssets)
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"GenerateFaceTarget: tool '%ls' has no valid outer for generated assets", *ToolName.ToString());
		return Result;
	}

	USkeletalMesh* FaceMesh = nullptr;
	TSharedPtr<FDNAToSkelMeshMap> FaceDnaMap;
	TSharedPtr<IDNAReader> CommittedFaceDna;
	if (CommittedEditState.bHasFaceDNA)
	{
		TArray<uint8> FaceDnaBuffer = CommittedEditState.FaceDNABuffer;
		CommittedFaceDna = ReadDNAFromBuffer(&FaceDnaBuffer, EDNADataLayer::All);
		if (!CommittedFaceDna.IsValid())
		{
			UE_LOGF(LogMetaHumanTechEditTools, Error,
				"GenerateFaceTarget: tool '%ls' failed to parse the committed face DNA buffer", *ToolName.ToString());
			return Result;
		}
	}

	const bool bFaceIsDnaDriven = CommittedFaceDna.IsValid();
	const bool bUseBlendShapeDna = bFaceIsDnaDriven && CommittedFaceDna->GetBlendShapeChannelCount() > 0;

	if (bUseBlendShapeDna)
	{
		// DNA with blend shapes based path
		
		FaceMesh = UE::MetaHuman::Construction::CreateFaceMeshFromDna(
			Config->GetFaceArchetypeSkeleton(), OuterForGeneratedAssets, CommittedFaceDna);
		if (!FaceMesh)
		{
			UE_LOGF(LogMetaHumanTechEditTools, Error,
				"GenerateFaceTarget: blendshape face DNA construction failed for tool '%ls'", *ToolName.ToString());
			return Result;
		}
	}
	else
	{
		// Without blend shapes, copy the archetype and apply committed face state or stored DNA.

		const FName FaceMeshName = MakeUniqueObjectName(
			OuterForGeneratedAssets, USkeletalMesh::StaticClass(), TEXT("FaceMesh"), EUniqueObjectNameOptions::GloballyUnique);
		if (USkeletalMesh* FaceArchetypeMesh = Cast<USkeletalMesh>(Config->FaceArchetypeMesh.LoadSynchronous()))
		{
			FaceMesh = DuplicateObject(FaceArchetypeMesh, OuterForGeneratedAssets, FaceMeshName);
		}

		if (!FaceMesh)
		{
			UE_LOGF(LogMetaHumanTechEditTools, Error,
				"GenerateFaceTarget: archetype face construction failed for tool '%ls'", *ToolName.ToString());
			return Result;
		}

		// The DNA update below writes through the mesh's DNA, which must not be the archetype's.
		if (!FMetaHumanSkeletalMeshUtils::DuplicateDNAIntoMesh(FaceMesh,
			UE::MetaHuman::Construction::MakeGeneratedDNAName(GeneratedAssetNamePrefix, TEXT("Face"))))
		{
			return Result;
		}
	}

	// In this editor path, CreateMapForUpdatingNeutralMesh allocates even if initialization fails.
	// Check for an empty vertex mapping, not just a null map.
	FaceDnaMap = MakeShareable(USkelMeshDNAUtils::CreateMapForUpdatingNeutralMesh(FaceMesh));
	if (!FaceDnaMap.IsValid() || FaceDnaMap->ImportDNAVtxToUEVtxIndex.IsEmpty())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"GenerateFaceTarget: face DNA map construction failed for tool '%ls' (mesh has no usable DNA user data)", *ToolName.ToString());
		return Result;
	}

	if (!bUseBlendShapeDna)
	{
		if (bFaceIsDnaDriven)
		{
			const FMetaHumanSkeletalMeshUtils::EUpdateFlags Flags = FMetaHumanSkeletalMeshUtils::EUpdateFlags::All;
			TSharedRef<FDNAToSkelMeshMap> FaceDnaMapRef = FaceDnaMap.ToSharedRef();

			// The mesh-side half of the same UE<->DNA round trip the solver was initialized with.
			const EMetaHumanCharacterOrientation FaceDnaOrientation = Config
				? Config->GetCharacterOrientation()
				: EMetaHumanCharacterOrientation::Y_UP;
			FMetaHumanSkeletalMeshUtils::UpdateSkelMeshFromDNA(CommittedFaceDna.ToSharedRef(), Flags, FaceDnaMapRef, FaceDnaOrientation, FaceMesh);
			*FaceDnaMap = *FaceDnaMapRef;

			// The DNA skin-weight update above skips vertices whose vertex color has no blue and drops bones a section did not
			// use. A fixed-body face DNA carries the body's neck weights on such bones, so rewrite the head weights in full.
			if (CommittedEditState.bFixedBodyType)
			{
				FaceDnaMap->MapJoints(CommittedFaceDna.Get());
				if (UE::MetaHuman::MeshOps::TryWriteHeadSkinWeightsFromDnaForAllLODs(FaceMesh, *FaceDnaMap, *CommittedFaceDna,
					IdentityModels->Face->GetHeadMeshIndicesForSkinWeightUpdate(CommittedFaceDna->Unwrap())))
				{
					TSharedRef<FDNAToSkelMeshMap> WeightsDnaMapRef = FaceDnaMap.ToSharedRef();
					FMetaHumanSkeletalMeshUtils::UpdateSkelMeshFromDNA(CommittedFaceDna.ToSharedRef(), FMetaHumanSkeletalMeshUtils::EUpdateFlags::None,
						WeightsDnaMapRef, FaceDnaOrientation, FaceMesh);
					*FaceDnaMap = *WeightsDnaMapRef;
				}
			}
		}
		else
		{
			// TODO: fixed body does not quite use the InCommittedBody state, this is only needed for getting 
			// the face bind pose source of the same function
			check(InCommittedFace.IsValid() && InCommittedBody.IsValid());

			const FFaceState& MaterializedFace = *InCommittedFace;
			const FMetaHumanRigEvaluatedState FaceEval = MaterializedFace.Evaluate();

			UE::MetaHuman::MeshOps::ReproduceFaceAfterBody(
				FaceMesh,
				MakeFaceBindPoseSource(*InCommittedBody),
				FaceDnaMap,
				MaterializedFace,
				FaceEval,
				ELodUpdateOption::All,
				/*bInUpdateNeutral*/ true,
				nullptr,
				nullptr);
			BindFaceJointsToState(FaceMesh, FaceDnaMap, MaterializedFace);

			FMetaHumanSkeletalMeshUtils::UpdateMeshDescriptionFromLODModelVerticesNormalsAndTangents(FaceMesh);
			USkelMeshDNAUtils::RebuildRenderData(FaceMesh);
			FMetaHumanSkeletalMeshUtils::UpdateMeshDescriptionFromLODModel(FaceMesh);

			// The archetype copy retains archetype weights; fixed bodies have no face-DNA merge to replace them.
			if (CommittedEditState.bFixedBodyType && NeckAdaptParams.IsSet()
				&& NeckAdaptParams->CombinedArchetypeDna.IsValid() && FixedBodyCombinedMesh && IdentityModels.IsValid())
			{
				if (!UE::MetaHuman::MeshOps::TransferCombinedBodySkinWeightsToFace(
					*IdentityModels,
					FixedBodyCombinedMesh,
					NeckAdaptParams->CombinedArchetypeDna.ToSharedRef(),
					MaterializedFace,
					FaceMesh,
					FaceDnaMap.ToSharedRef()))
				{
					UE_LOGF(LogMetaHumanTechEditTools, Warning, "GenerateFaceTarget: fixed-body neck skin weight transfer failed for '%ls'.", *ToolName.ToString());
				}
			}
		}
	}

	// As for a face built from its state, the joints shared with the body take the body's bind pose. A face DNA does not name
	// the joints above its top joint, which would otherwise keep the archetype's.
	if (bFaceIsDnaDriven && CommittedEditState.bFixedBodyType)
	{
		UE::MetaHuman::MeshOps::UpdateBindPose(MakeFaceBindPoseSource(*BodyState), FaceMesh);
		// The mesh description was synced above and stores the bone poses too.
		FMetaHumanSkeletalMeshUtils::UpdateMeshDescriptionFromLODModel(FaceMesh);
	}

	Result.Mesh = TStrongObjectPtr<USkeletalMesh>(FaceMesh);
	Result.DnaMap = FaceDnaMap;

	return Result;
}

UE::MetaHuman::MeshOps::FFaceBindPoseSource UMetaHumanSkeletalMeshEditTool::MakeFaceBindPoseSource(const FBodyState& InBodyState) const
{
	UE::MetaHuman::MeshOps::FFaceBindPoseSource Source;
	if (CommittedEditState.bFixedBodyType || NeckAdaptParams.IsSet())
	{
		// The selected catalog body is what the body target is a copy of, and it is known before that target is built or
		// rebuilt for a new selection. An unresolved selection makes UpdateBindPose a no-op.
		Source.CombinedOrBodyMesh = FixedBodyMesh;
		// Fixed mode uses combined-archetype joint names to filter bind-pose sync, matching neck adaptation's joint set.
		Source.ArchetypeBodyDna = NeckAdaptParams.IsSet()
			? NeckAdaptParams->CombinedArchetypeDna
			: (IdentityModels.IsValid() ? IdentityModels->CombinedArchetypeDna : nullptr);
	}
	else if (IsBodyModelValid())
	{
		// Use neutral joint transforms from the supplied body state.
		Source.bUseJointTransforms = true;
		InBodyState.GetNeutralJointTransforms(InBodyState.CopyComponentPose(), Source.JointTranslations, Source.JointRotations);
		Source.ArchetypeBodyDna = IdentityModels.IsValid() ? IdentityModels->BodyArchetypeDna : nullptr;
	}
	// else: neither a fixed body nor a body model - an empty source; the bind-pose sync is a uniform no-op.

	return Source;
}

void UMetaHumanSkeletalMeshEditTool::BindFaceJointsToState(USkeletalMesh* InFaceMesh, const TSharedPtr<FDNAToSkelMeshMap>& InOutFaceDnaMap, const FFaceState& InFaceState) const
{
	if (!CommittedEditState.bFixedBodyType || CommittedEditState.bHasFaceDNA || !InFaceMesh || !InOutFaceDnaMap.IsValid())
	{
		return;
	}

	// The joints shared with the body are left to the body alignment, as the bind pose sync of the other modes does.
	const UE::MetaHuman::MeshOps::FFaceBindPoseSource BindPoseSource = MakeFaceBindPoseSource(*BodyState);
	const TSharedPtr<IDNAReader> MeshDna = USkelMeshDNAUtils::GetDNAReader(InFaceMesh);
	const TSharedPtr<IDNAReader> StateDna = UE::MetaHuman::StateOps::FaceStateToDna(InFaceState, MeshDna);
	if (!BindPoseSource.ArchetypeBodyDna.IsValid() || !StateDna.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning,
			"Tool '%ls': the face of '%ls' keeps the archetype eye and face joints, because %ls.", *ToolName.ToString(), *InFaceMesh->GetName(),
			BindPoseSource.ArchetypeBodyDna.IsValid() ? TEXT("no DNA could be built from the face state") : TEXT("the body's joint names are unknown"));
		return;
	}

	TSharedRef<FDNAToSkelMeshMap> FaceDnaMap = InOutFaceDnaMap.ToSharedRef();
	UE::MetaHuman::MeshOps::BindFaceJointsToStateDna(InFaceMesh, FaceDnaMap, StateDna.ToSharedRef(), *BindPoseSource.ArchetypeBodyDna,
		Config ? Config->GetCharacterOrientation() : EMetaHumanCharacterOrientation::Y_UP);
	*InOutFaceDnaMap = *FaceDnaMap;
}

FMetaHumanSkelMeshToolMeshTargets UMetaHumanSkeletalMeshEditTool::RebuildTargets(EMetaHumanSkelMeshRebuildScope InScope) const
{
	FMetaHumanSkelMeshToolMeshTargets Targets;

	bool bBuildFace = 
		InScope == EMetaHumanSkelMeshRebuildScope::All 
		|| InScope == EMetaHumanSkelMeshRebuildScope::Face
		|| (InScope == EMetaHumanSkelMeshRebuildScope::Invalidated && !FaceTarget.bSyncedToActiveState);
	bool bBuildBody = 
		InScope == EMetaHumanSkelMeshRebuildScope::All 
		|| InScope == EMetaHumanSkelMeshRebuildScope::Body
		|| (InScope == EMetaHumanSkelMeshRebuildScope::Invalidated && !BodyTarget.bSyncedToActiveState);

	const bool bFaceNeedsStates = bBuildFace && !CommittedEditState.bHasFaceDNA;
	const bool bBodyNeedsStates = bBuildBody;

	// Restore committed states once if needed; DNA-driven face generation does not use them.
	
	TSharedPtr<FFaceState> CommittedFace;
	TSharedPtr<FBodyState> CommittedBody;
	if (bFaceNeedsStates || bBodyNeedsStates)
	{
		// If the face state is required, it should not be the default when rebuilding 
		ensure(!bFaceNeedsStates || CommittedEditState.FaceStateData.GetSize() > 0);
		
		if (!MaterializeStatesFromEditState(CommittedEditState, Extensions, CommittedFace, CommittedBody))
		{
			UE_LOGF(LogMetaHumanTechEditTools, Error,
				"RebuildTargets: tool '%ls' failed to materialize the committed states; no halves regenerated", *ToolName.ToString());
			// Failed targets stay empty. Keep existing targets only outside the requested scope.
			FMetaHumanSkelMeshToolMeshTargets FailedTargets{};
			if (!bBuildFace)
			{
				FailedTargets.FaceMesh = FaceTarget.Mesh.Get();
				FailedTargets.FaceDnaMap = FaceTarget.DnaMap.Pin();
			}
			if (!bBuildBody)
			{
				FailedTargets.BodyMesh = BodyTarget.Mesh.Get();
				FailedTargets.BodyDnaMap = BodyTarget.DnaMap.Pin();
			}
			return FailedTargets;
		}
	}

	// Follow the body-then-face update order; neither target depends on the other.
	
	FGeneratedTarget Body;
	FGeneratedTarget Face;
	if (bBuildBody)
	{
		Body = GenerateBodyTarget(CommittedBody);
		Targets.BodyMesh = Body.Mesh.Get();
		Targets.BodyDnaMap = Body.DnaMap;
	}
	else
	{
		// Keep the existing body target, including any live edits.
		Targets.BodyMesh = BodyTarget.Mesh.Get();
		Targets.BodyDnaMap = BodyTarget.DnaMap.Pin();
	}

	if (bBuildFace)
	{
		Face = GenerateFaceTarget(CommittedFace, CommittedBody);
		Targets.FaceMesh = Face.Mesh.Get();
		Targets.FaceDnaMap = Face.DnaMap;
	}
	else
	{
		// Keep the existing face target, including any live edits.
		Targets.FaceMesh = FaceTarget.Mesh.Get();
		Targets.FaceDnaMap = FaceTarget.DnaMap.Pin();
	}

	return Targets;
}

FMetaHumanSkelMeshToolMeshTargets UMetaHumanSkeletalMeshEditTool::RebuildTargetsAndAttach(EMetaHumanSkelMeshRebuildScope InScope)
{
	// Record the requested targets before rebuilding.
	const bool bFaceWasInScope = 
		InScope == EMetaHumanSkelMeshRebuildScope::All 
		|| InScope == EMetaHumanSkelMeshRebuildScope::Face
		|| (InScope == EMetaHumanSkelMeshRebuildScope::Invalidated && !FaceTarget.bSyncedToActiveState);
	const bool bBodyWasInScope = 
		InScope == EMetaHumanSkelMeshRebuildScope::All 
		|| InScope == EMetaHumanSkelMeshRebuildScope::Body
		|| (InScope == EMetaHumanSkelMeshRebuildScope::Invalidated && !BodyTarget.bSyncedToActiveState);

	const FMetaHumanSkelMeshToolMeshTargets Targets = RebuildTargets(InScope);

	// Leave attachments and sync flags unchanged for targets outside the scope.
	if (bFaceWasInScope)
	{
		if (Targets.FaceMesh)
		{
			SetFaceMeshTarget(Targets.FaceMesh, Targets.FaceDnaMap);
		}
		else
		{
			// Face generation failed: detach.
			FaceTarget = FMetaHumanSkelMeshEditTarget();
		}
	}
	if (bBodyWasInScope)
	{
		if (Targets.BodyMesh)
		{
			SetBodyMeshTarget(Targets.BodyMesh, Targets.BodyDnaMap);
		}
		else
		{
			// Output failure must not change the committed selection or its resolved context.
			BodyTarget = FMetaHumanSkelMeshEditTarget();
		}
	}

	return Targets;
}

TConstArrayView<FMetaHumanIdentityBodyMesh> UMetaHumanSkeletalMeshEditTool::GetAvailableBodyMeshes() const
{
	return Config && Config->BodyMode == EMetaHumanIdentityBodyMode::FixedMeshSet
		? TConstArrayView<FMetaHumanIdentityBodyMesh>(Config->BodyMeshSet)
		: TConstArrayView<FMetaHumanIdentityBodyMesh>();
}

FName UMetaHumanSkeletalMeshEditTool::GetSelectedBodyMesh() const
{
	return CommittedEditState.BodyMeshName;
}

FName UMetaHumanSkeletalMeshEditTool::ScriptGetSelectedBodyMesh() const
{
	const bool bIsAttached = CheckScriptAttached(TEXT("GetSelectedBodyMesh"));
	return bIsAttached ? GetSelectedBodyMesh() : NAME_None;
}

TArray<FName> UMetaHumanSkeletalMeshEditTool::GetBodyMeshNames() const
{
	TArray<FName> Names;
	const bool bIsAttached = CheckScriptAttached(TEXT("GetBodyMeshNames"));
	if (bIsAttached)
	{
		for (const FMetaHumanIdentityBodyMesh& Body : GetAvailableBodyMeshes())
		{
			Names.Add(Body.Name);
		}
	}
	return Names;
}

UAsyncFunctionResultVoid* UMetaHumanSkeletalMeshEditTool::SelectBodyMesh(const FName BodyMeshName)
{
	const bool bIsAttached = CheckScriptAttached(TEXT("SelectBodyMesh"));
	if (!bIsAttached)
	{
		return nullptr;
	}

	const TArray<FName> Names = GetBodyMeshNames();
	if (!Names.Contains(BodyMeshName))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("SelectBodyMesh: no body named '%s'; valid bodies: %s."),
			*BodyMeshName.ToString(), *FString::JoinBy(Names, TEXT(", "), [](const FName Name) { return Name.ToString(); })));
		return nullptr;
	}
	if (IsInteracting())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("SelectBodyMesh: the character is being sculpted in its editor; try again when the drag ends."));
		return nullptr;
	}

	FCharacterEditOperation Operation = BeginScriptOperation(TEXT("SelectBodyMesh"));
	if (!Operation.IsAcquired())
	{
		return nullptr;
	}

	return RunScriptEditOnNextTick(MoveTemp(Operation), TEXT("SelectBodyMesh"), [this, BodyMeshName]() -> FString
	{
		const bool bIsSelected = SetFixedBodyMesh(BodyMeshName);
		return bIsSelected ? FString() : FString::Printf(TEXT("could not fit the face to body '%s'; see the output log."), *BodyMeshName.ToString());
	});
}

UAsyncFunctionResultVoid* UMetaHumanSkeletalMeshEditTool::RunScriptEditOnNextTick(
	FCharacterEditOperation&& InOperation,
	const FString& InOperationName,
	TFunction<FString()>&& InEdit)
{
	// Held until the edit lands, so other script edits on the character wait for it rather than interleaving.
	PendingScriptEditOperation = MoveTemp(InOperation);
	PendingScriptEditName = InOperationName;
	PendingScriptEdit = MoveTemp(InEdit);

	UAsyncFunctionResultVoid* Result = UE::AsyncFunctionResult::RunOnNextTick<UAsyncFunctionResultVoid>(
		[WeakThis = TWeakObjectPtr<ThisClass>(this), OperationName = InOperationName](const TStrongObjectPtr<UAsyncFunctionResultVoid>& InResult)
		{
			ThisClass* This = WeakThis.Get();
			// Canceling has already failed the result; only a tool that went away without canceling leaves it pending.
			if (!This || This->PendingScriptEditResult.Get() != InResult.Get())
			{
				if (!InResult->bIsComplete)
				{
					InResult->SetError(FString::Printf(TEXT("%s: %s"), *OperationName, *UE::AsyncFunctionResult::CancelError));
				}
				return;
			}
			This->RunPendingScriptEdit(InResult.Get());
		});
	PendingScriptEditResult = Result;
	return Result;
}

void UMetaHumanSkeletalMeshEditTool::RunPendingScriptEdit(TNotNull<UAsyncFunctionResultVoid*> InResult)
{
	FString Error;
	if (!GetEditedAsset())
	{
		Error = TEXT("the tool stopped editing the character before the edit ran.");
	}
	else if (IsInteracting())
	{
		Error = TEXT("a sculpt drag started before the edit ran; try again when it ends.");
	}
	else
	{
		Error = PendingScriptEdit();
	}

	// Freed before completing, so a script continuing from the result can edit the character at once.
	const FString OperationName = MoveTemp(PendingScriptEditName);
	PendingScriptEdit.Reset();
	PendingScriptEditOperation.Release();
	PendingScriptEditResult.Reset();
	if (Error.IsEmpty())
	{
		InResult->SetCompleted();
	}
	else
	{
		InResult->SetError(FString::Printf(TEXT("%s: %s"), *OperationName, *Error));
	}
}

void UMetaHumanSkeletalMeshEditTool::CancelPendingScriptEdit()
{
	if (UAsyncFunctionResultVoid* Result = PendingScriptEditResult.Get())
	{
		Result->SetError(FString::Printf(TEXT("%s: %s"), *PendingScriptEditName, *UE::AsyncFunctionResult::CancelError));
	}
	PendingScriptEditResult.Reset();
	PendingScriptEdit.Reset();
	PendingScriptEditName.Reset();
	PendingScriptEditOperation.Release();
}

FCharacterEditOperation UMetaHumanSkeletalMeshEditTool::BeginScriptFaceEdit(const FString& InOperationName) const
{
	if (IsInteracting())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: the character is being sculpted in its editor; try again when the drag ends."), *InOperationName));
		return FCharacterEditOperation();
	}
	return BeginScriptOperation(InOperationName);
}

TArray<TPair<FName, int32>> UMetaHumanSkeletalMeshEditTool::GetFaceRegionGizmos() const
{
	TArray<TPair<FName, int32>> Regions;
	if (IdentityModels.IsValid() && IdentityModels->Face.IsValid())
	{
		const TArray<FString> RegionNames = IdentityModels->Face->GetRegionNames();
		for (int32 GizmoIndex = 0; GizmoIndex < RegionNames.Num(); ++GizmoIndex)
		{
			if (FaceState->HasGizmo(GizmoIndex))
			{
				Regions.Emplace(FName(RegionNames[GizmoIndex]), GizmoIndex);
			}
		}
	}
	return Regions;
}

int32 UMetaHumanSkeletalMeshEditTool::FindScriptFaceRegion(const FString& InOperationName, const FName InRegion) const
{
	const TArray<TPair<FName, int32>> Regions = GetFaceRegionGizmos();
	const TPair<FName, int32>* Found = Regions.FindByPredicate([InRegion](const TPair<FName, int32>& Region) { return Region.Key == InRegion; });
	if (!Found)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: no face region named '%s'; valid regions: %s."),
			*InOperationName, *InRegion.ToString(), *FString::JoinBy(Regions, TEXT(", "), [](const TPair<FName, int32>& Region) { return Region.Key.ToString(); })));
		return INDEX_NONE;
	}
	return Found->Value;
}

int32 UMetaHumanSkeletalMeshEditTool::FindScriptFaceLandmark(const FString& InOperationName, const int32 InVertexId) const
{
	const int32 LandmarkIndex = FaceState->GetLandmarkVertexIndices().IndexOfByKey(InVertexId);
	if (LandmarkIndex == INDEX_NONE)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: head vertex %d has no landmark; use a vertex ID from get_face_landmarks."),
			*InOperationName, InVertexId));
	}
	return LandmarkIndex;
}

TSharedPtr<UMetaHumanSkeletalMeshEditTool::FFaceState> UMetaHumanSkeletalMeshEditTool::MakeBlendSourceFaceState(const FEditState& InSource) const
{
	TSharedPtr<FFaceState> Face = IdentityModels.IsValid() && IdentityModels->Face.IsValid() ? IdentityModels->Face->CreateState() : nullptr;
	if (!Face.IsValid() || !Face->Deserialize(InSource.FaceStateData))
	{
		return nullptr;
	}
	return Face;
}

TMap<FName, FVector> UMetaHumanSkeletalMeshEditTool::MakeScriptFaceRegions() const
{
	const TArray<FVector3f> Positions = GetFaceGizmos();
	TMap<FName, FVector> Regions;
	for (const TPair<FName, int32>& Region : GetFaceRegionGizmos())
	{
		if (Positions.IsValidIndex(Region.Value))
		{
			Regions.Add(Region.Key, FVector(Positions[Region.Value]));
		}
	}
	return Regions;
}

TMap<int32, FVector> UMetaHumanSkeletalMeshEditTool::MakeScriptFaceLandmarks() const
{
	const TArray<int32> VertexIds = FaceState->GetLandmarkVertexIndices();
	const TArray<FVector3f> Positions = GetFaceLandmarks();
	TMap<int32, FVector> Landmarks;
	for (int32 LandmarkIndex = 0; LandmarkIndex < FMath::Min(VertexIds.Num(), Positions.Num()); ++LandmarkIndex)
	{
		Landmarks.Add(VertexIds[LandmarkIndex], FVector(Positions[LandmarkIndex]));
	}
	return Landmarks;
}

TMap<FName, FVector> UMetaHumanSkeletalMeshEditTool::GetFaceRegions() const
{
	const bool bIsAttached = CheckScriptAttached(TEXT("GetFaceRegions"));
	return bIsAttached ? MakeScriptFaceRegions() : TMap<FName, FVector>();
}

TMap<FName, FVector> UMetaHumanSkeletalMeshEditTool::MoveFaceRegion(const FName Region, const FVector& Delta, const bool bSymmetric)
{
	using namespace UE::MetaHuman::SkeletalMeshEditTool::Private;

	const FString OperationName = TEXT("MoveFaceRegion");
	const bool bIsAttached = CheckScriptAttached(OperationName);
	if (!bIsAttached)
	{
		return {};
	}
	const int32 GizmoIndex = FindScriptFaceRegion(OperationName, Region);
	if (GizmoIndex == INDEX_NONE || !CheckScriptVector(OperationName, TEXT("delta"), Delta))
	{
		return {};
	}
	const FCharacterEditOperation Operation = BeginScriptFaceEdit(OperationName);
	if (!Operation.IsAcquired())
	{
		return {};
	}

	const TSharedRef<const FFaceState> StartState = GetFaceState();
	BeginInteraction();
	TranslateFaceGizmo(StartState, GizmoIndex, FVector3f(Delta), bSymmetric);
	EndInteraction();
	return MakeScriptFaceRegions();
}

TMap<int32, FVector> UMetaHumanSkeletalMeshEditTool::ScriptGetFaceLandmarks() const
{
	const bool bIsAttached = CheckScriptAttached(TEXT("GetFaceLandmarks"));
	return bIsAttached ? MakeScriptFaceLandmarks() : TMap<int32, FVector>();
}

TMap<int32, FVector> UMetaHumanSkeletalMeshEditTool::GetFaceVerticesNear(const FVector& Point, const int32 Count) const
{
	using namespace UE::MetaHuman::SkeletalMeshEditTool::Private;

	const FString OperationName = TEXT("GetFaceVerticesNear");
	const bool bIsAttached = CheckScriptAttached(OperationName);
	if (!bIsAttached || !CheckScriptVector(OperationName, TEXT("point"), Point))
	{
		return {};
	}
	if (Count < 1)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: a count of %d lists no vertices; ask for 1 or more."), *OperationName, Count));
		return {};
	}

	TArray<FVector3f> Positions;
	const TArray<int32> VertexIds = FaceState->FindNearestFaceVertices(FVector3f(Point), Count, Positions);
	TMap<int32, FVector> Vertices;
	for (int32 Index = 0; Index < VertexIds.Num(); ++Index)
	{
		Vertices.Add(VertexIds[Index], FVector(Positions[Index]));
	}
	return Vertices;
}

TMap<int32, FVector> UMetaHumanSkeletalMeshEditTool::MoveFaceLandmark(const int32 VertexId, const FVector& Delta, const bool bSymmetric)
{
	using namespace UE::MetaHuman::SkeletalMeshEditTool::Private;

	const FString OperationName = TEXT("MoveFaceLandmark");
	const bool bIsAttached = CheckScriptAttached(OperationName);
	if (!bIsAttached)
	{
		return {};
	}
	const int32 LandmarkIndex = FindScriptFaceLandmark(OperationName, VertexId);
	if (LandmarkIndex == INDEX_NONE || !CheckScriptVector(OperationName, TEXT("delta"), Delta))
	{
		return {};
	}
	const FCharacterEditOperation Operation = BeginScriptFaceEdit(OperationName);
	if (!Operation.IsAcquired())
	{
		return {};
	}

	const TSharedRef<const FFaceState> StartState = GetFaceState();
	BeginInteraction();
	TranslateFaceLandmark(StartState, LandmarkIndex, FVector3f(Delta), bSymmetric);
	EndInteraction();
	return MakeScriptFaceLandmarks();
}

TArray<int32> UMetaHumanSkeletalMeshEditTool::ScriptAddFaceLandmark(const FVector& Point)
{
	using namespace UE::MetaHuman::SkeletalMeshEditTool::Private;

	const FString OperationName = TEXT("AddFaceLandmark");
	const bool bIsAttached = CheckScriptAttached(OperationName);
	if (!bIsAttached || !CheckScriptVector(OperationName, TEXT("point"), Point))
	{
		return {};
	}
	TArray<FVector3f> Positions;
	const TArray<int32> Nearest = FaceState->FindNearestFaceVertices(FVector3f(Point), 1, Positions);
	if (Nearest.IsEmpty())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: the face model has no head-mesh vertices to add a landmark on; its content may not have loaded, so get the tools again."), *OperationName));
		return {};
	}
	if (FaceState->HasLandmark(Nearest[0]))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: head vertex %d, the nearest to the point, already has a landmark; move that one with move_face_landmark, or add at another point."),
			*OperationName, Nearest[0]));
		return {};
	}
	const FCharacterEditOperation Operation = BeginScriptFaceEdit(OperationName);
	if (!Operation.IsAcquired())
	{
		return {};
	}

	const TArray<int32> VertexIdsBefore = FaceState->GetLandmarkVertexIndices();
	BeginInteraction();
	AddFaceLandmark(Nearest[0]);
	EndInteraction();

	TArray<int32> Added = { Nearest[0] };
	for (const int32 VertexId : FaceState->GetLandmarkVertexIndices())
	{
		if (VertexId != Nearest[0] && !VertexIdsBefore.Contains(VertexId))
		{
			Added.Add(VertexId);
		}
	}
	return Added;
}

TMap<int32, FVector> UMetaHumanSkeletalMeshEditTool::ScriptRemoveFaceLandmark(const int32 VertexId)
{
	const FString OperationName = TEXT("RemoveFaceLandmark");
	const bool bIsAttached = CheckScriptAttached(OperationName);
	if (!bIsAttached)
	{
		return {};
	}
	const int32 LandmarkIndex = FindScriptFaceLandmark(OperationName, VertexId);
	if (LandmarkIndex == INDEX_NONE)
	{
		return {};
	}
	const FCharacterEditOperation Operation = BeginScriptFaceEdit(OperationName);
	if (!Operation.IsAcquired())
	{
		return {};
	}

	BeginInteraction();
	RemoveFaceLandmark(LandmarkIndex);
	EndInteraction();
	return MakeScriptFaceLandmarks();
}

TMap<FName, FVector> UMetaHumanSkeletalMeshEditTool::ScriptResetFace()
{
	const FString OperationName = TEXT("ResetFace");
	const bool bIsAttached = CheckScriptAttached(OperationName);
	if (!bIsAttached)
	{
		return {};
	}
	const FCharacterEditOperation Operation = BeginScriptFaceEdit(OperationName);
	if (!Operation.IsAcquired())
	{
		return {};
	}

	// A new character's face is fitted to its body, so the reset face is fitted again.
	BeginInteraction();
	ResetFace();
	UpdateFaceFromBody(ELodUpdateOption::All, /*bInUpdateNeutral*/ true);
	OnFaceStateChanged.Broadcast();
	EndInteraction();
	return MakeScriptFaceRegions();
}

TMap<FName, FVector> UMetaHumanSkeletalMeshEditTool::BlendFace(
	const TArray<FMetaHumanSkelMeshToolEditState>& Sources,
	const TArray<float>& Ratios,
	const float Strength,
	const FName Region,
	const bool bSymmetric)
{
	const FString OperationName = TEXT("BlendFace");
	const bool bIsAttached = CheckScriptAttached(OperationName);
	if (!bIsAttached)
	{
		return {};
	}
	if (Sources.IsEmpty() || Sources.Num() != Ratios.Num())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: sources has %d entries and ratios has %d; give one or more sources, with one ratio for each."),
			*OperationName, Sources.Num(), Ratios.Num()));
		return {};
	}
	if (!(Strength >= 0.0f && Strength <= 1.0f))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: the strength is %g; give a strength from 0 to 1."), *OperationName, Strength));
		return {};
	}
	double RatioSum = 0.0;
	for (int32 Index = 0; Index < Ratios.Num(); ++Index)
	{
		if (!(Ratios[Index] >= 0.0f && FMath::IsFinite(Ratios[Index])))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: ratios[%d] is %g; each ratio must be a finite number, 0 or more."), *OperationName, Index, Ratios[Index]));
			return {};
		}
		RatioSum += Ratios[Index];
	}
	if (RatioSum == 0.0)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: every ratio is 0, so no source can be blended in; give at least one source a ratio above 0."), *OperationName));
		return {};
	}
	// The face model's Blend takes a negative region as every region but the neck.
	const int32 AllRegions = INDEX_NONE;
	const int32 RegionIndex = Region.IsNone() ? AllRegions : FindScriptFaceRegion(OperationName, Region);
	if (!Region.IsNone() && RegionIndex == INDEX_NONE)
	{
		return {};
	}

	TArray<TSharedPtr<const FFaceState>> SourceStates;
	for (int32 Index = 0; Index < Sources.Num(); ++Index)
	{
		if (Sources[Index].FaceStateData.GetSize() == 0)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: sources[%d] has no stored face; a character whose face was never edited has the face a new character has, which reset_face gives."),
				*OperationName, Index));
			return {};
		}
		TSharedPtr<FFaceState> SourceFace = MakeBlendSourceFaceState(Sources[Index]);
		if (!SourceFace.IsValid())
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: sources[%d] is not a face this character's face model can read; give the edit state of a character made with the same face model."),
				*OperationName, Index));
			return {};
		}
		// A version-1 face is migrated against its own body when its character is opened; blending cannot do that.
		if (SourceFace->GetInternalSerializationVersion() == 1)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: sources[%d] stores its face in the older version-1 format, which blending does not convert; use a character whose face is stored in the current format."),
				*OperationName, Index));
			return {};
		}
		SourceStates.Add(MoveTemp(SourceFace));
	}
	const FCharacterEditOperation Operation = BeginScriptFaceEdit(OperationName);
	if (!Operation.IsAcquired())
	{
		return {};
	}

	// A strength of 0 blends nothing in, so there is no edit to record.
	if (Strength == 0.0f)
	{
		return MakeScriptFaceRegions();
	}

	// As in the editor's blend tool, the weights share out the strength, so they add up to it.
	TArray<float> Weights;
	Weights.Reserve(Ratios.Num());
	for (const float Ratio : Ratios)
	{
		Weights.Add(static_cast<float>(static_cast<double>(Strength) * Ratio / RatioSum));
	}

	const TSharedRef<const FFaceState> StartState = GetFaceState();
	BeginInteraction();
	BlendFaceRegion(RegionIndex, StartState, SourceStates, Weights, EBlendOptions::Both, bSymmetric);
	EndInteraction();
	return MakeScriptFaceRegions();
}

// Changing the body does not re-align previously committed face DNA; callers own DNA freshness.
bool UMetaHumanSkeletalMeshEditTool::SetFixedBodyMesh(FName InBodyMeshName)
{
	if (!Config || Config->BodyMode != EMetaHumanIdentityBodyMode::FixedMeshSet)
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning, "SetFixedBodyMesh rejected: tool is not in FixedMeshSet mode");
		return false;
	}

	if (CommittedEditState.BodyMeshName == InBodyMeshName)
	{
		return true;
	}

	const FMetaHumanIdentityBodyMesh* BodyDefinition = Config->FindBodyMesh(InBodyMeshName);
	if (!BodyDefinition)
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning, "SetFixedBodyMesh rejected: body '%ls' was not found", *InBodyMeshName.ToString());
		return false;
	}

	USkeletalMesh* NewCombinedMesh = BodyDefinition->CombinedMesh.LoadSynchronous();
	if (!NewCombinedMesh || !OuterForGeneratedAssets)
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning, 
			"SetFixedBodyMesh rejected: body '%ls' has no loadable CombinedMesh, or the tool has no outer for generated assets", *InBodyMeshName.ToString());
		return false;
	}

	// A committed face DNA (e.g. an autorig) was fitted and neck-weighted for the previous body, so it is dropped with the
	// body change and the face follows the adapted face state again. Undoing the body change restores it.
	const bool bDropFaceDna = CommittedEditState.bHasFaceDNA;
	if (bDropFaceDna)
	{
		UE_LOGF(LogMetaHumanTechEditTools, Display,
			"SetFixedBodyMesh: removing the committed face DNA because it was made for body '%ls'; autorig again for body '%ls'",
			*CommittedEditState.BodyMeshName.ToString(), *InBodyMeshName.ToString());
	}

	// Without neck adaptation data, change only the selected body.
	const bool bIsFaceAdapted = NeckAdaptParams.IsSet();
	bool bFaceReproduced = false;
	if (bIsFaceAdapted)
	{
		// Adapt the face against the newly selected combined mesh and serialize it
		const TOptional<UE::MetaHuman::MeshOps::FNeckAdaptInputs> Inputs = MakeNeckAdaptInputs(NewCombinedMesh, *FaceState);
		if (!Inputs.IsSet())
		{
			UE_LOGF(LogMetaHumanTechEditTools, Warning,
				"SetFixedBodyMesh rejected: body '%ls' has no body joints or combined vertices for neck adaptation",
				*InBodyMeshName.ToString());
			return false;
		}

		TSharedRef<FFaceState> AdaptedFace = UE::MetaHuman::MeshOps::AdaptNeckState(*FaceState, *Inputs);
		FSharedBuffer AdaptedFaceBuffer;
		AdaptedFace->Serialize(AdaptedFaceBuffer);
		
		// Set the selection's meshes before reproduction because MakeNeckAdaptInputs and MakeFaceBindPoseSource read them.
		// They are NonTransactional; reconciliation restores them from the committed body name.
		FixedBodyCombinedMesh = NewCombinedMesh;
		FixedBodyMesh = BodyDefinition->Mesh.LoadSynchronous();

		// Update the attached face mesh; do nothing when detached. A face built from the dropped DNA is replaced by the rebuild
		// below instead, as writing state positions into it would not match its DNA-built vertices.
		bFaceReproduced = !bDropFaceDna && ReproduceAdaptedFaceIntoTarget(*AdaptedFace);

		// Scoped transaction with neck adapt
		{
			const FText TransactionLabel = LOCTEXT("SetFixedBodyMesh", "Select MetaHuman Body");
			FScopedTransaction Transaction(TransactionLabel);
			Modify();

			CommittedEditState.BodyMeshName = BodyDefinition->Name;
			LastMaterializedFixedBodyName = CommittedEditState.BodyMeshName;
			CommittedEditState.FaceStateData = AdaptedFaceBuffer;
			CommittedEditState.FaceEvaluationSettings = FaceEvaluationSettings;
			FaceState = AdaptedFace;
			bFaceDirtySinceCommit = false;
			BodyTarget.bSyncedToActiveState = false;
			if (bDropFaceDna)
			{
				CommittedEditState.FaceDNABuffer.Empty();
				CommittedEditState.bHasFaceDNA = false;
				FaceTarget.bSyncedToActiveState = false;
			}
		}
	}
	else
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning,
			"SetFixedBodyMesh: body '%ls' cannot be adapted because the neck adaptation data is unavailable",
			*InBodyMeshName.ToString());

		// Scoped transaction with body only set
		{
			const FText TransactionLabel = LOCTEXT("SetFixedBodyMesh", "Select MetaHuman Body");
			FScopedTransaction Transaction(TransactionLabel);
			Modify();

			FixedBodyCombinedMesh = NewCombinedMesh;
			FixedBodyMesh = BodyDefinition->Mesh.LoadSynchronous();
			CommittedEditState.BodyMeshName = BodyDefinition->Name;
			LastMaterializedFixedBodyName = CommittedEditState.BodyMeshName;
			CommittedEditState.FaceEvaluationSettings = FaceEvaluationSettings;
			BodyTarget.bSyncedToActiveState = false;
			if (bDropFaceDna)
			{
				CommittedEditState.FaceDNABuffer.Empty();
				CommittedEditState.bHasFaceDNA = false;
				FaceTarget.bSyncedToActiveState = false;
			}
		}
	}

	OnTargetsInvalidated.Broadcast();

	if (bFaceReproduced)
	{
		OnFaceMeshUpdated.Broadcast(/*bNeedsUpdateComponent*/ false);
	}
	if (bIsFaceAdapted)
	{
		OnFaceStateChanged.Broadcast();
	}
	
	NotifyCommitted();
	
	return true;
}

TSharedRef<const UMetaHumanSkeletalMeshEditTool::FFaceState> UMetaHumanSkeletalMeshEditTool::GetFaceState() const
{
	return FaceState;
}

TSharedRef<const UMetaHumanSkeletalMeshEditTool::FBodyState> UMetaHumanSkeletalMeshEditTool::GetBodyState() const
{
	return BodyState;
}

bool UMetaHumanSkeletalMeshEditTool::IsBodyModelValid() const
{
	return IdentityModels.IsValid() && IdentityModels->Body.IsValid();
}

TArray<FName> UMetaHumanSkeletalMeshEditTool::GetOptionalHeadFitPartNames() const
{
	if (!IdentityModels.IsValid())
	{
		return {};
	}

	// Sorted by DNA mesh index: TMap iteration order is unspecified.
	TArray<TPair<int32, FName>> PartsByMeshIndex;
	PartsByMeshIndex.Reserve(IdentityModels->HeadFitPartMeshIndices.Num());
	for (const TPair<FName, int32>& Part : IdentityModels->HeadFitPartMeshIndices)
	{
		if (Part.Key != UE::MetaHuman::Private::HeadFitPartNames::Head)
		{
			PartsByMeshIndex.Emplace(Part.Value, Part.Key);
		}
	}
	PartsByMeshIndex.Sort([](const TPair<int32, FName>& InLhs, const TPair<int32, FName>& InRhs)
	{
		return InLhs.Key < InRhs.Key;
	});

	TArray<FName> PartNames;
	PartNames.Reserve(PartsByMeshIndex.Num());
	for (const TPair<int32, FName>& Part : PartsByMeshIndex)
	{
		PartNames.Add(Part.Value);
	}

	return PartNames;
}

bool UMetaHumanSkeletalMeshEditTool::HasHeadFitPart(FName InPartName) const
{
	return IdentityModels.IsValid() && IdentityModels->HeadFitPartMeshIndices.Contains(InPartName);
}

TSharedRef<UMetaHumanSkeletalMeshEditTool::FFaceState> UMetaHumanSkeletalMeshEditTool::CopyFaceState() const
{
	return MakeShared<FFaceState>(*FaceState);
}

TSharedRef<UMetaHumanSkeletalMeshEditTool::FBodyState> UMetaHumanSkeletalMeshEditTool::CopyBodyState() const
{
	return MakeShared<FBodyState>(*BodyState);
}

UMetaHumanSkeletalMeshEditTool::FStateSnapshot UMetaHumanSkeletalMeshEditTool::SnapshotStates() const
{
	return FStateSnapshot{ FaceState, BodyState };
}

const FMetaHumanSkelMeshToolFaceEvaluationSettings& UMetaHumanSkeletalMeshEditTool::GetFaceEvaluationSettings() const
{
	return FaceEvaluationSettings;
}

TArray<FVector3f> UMetaHumanSkeletalMeshEditTool::GetFaceGizmos() const
{
	return UE::MetaHuman::StateOps::EvaluateFaceGizmos(*FaceState);
}

void UMetaHumanSkeletalMeshEditTool::GetFaceGizmoPositionBounds(int32 InGizmoIndex, FVector3f& OutMinPosition, FVector3f& OutMaxPosition, float InBBoxReduction, bool bInExpandToCurrent) const
{
	FaceState->GetGizmoPositionBounds(InGizmoIndex, OutMinPosition, OutMaxPosition, InBBoxReduction, bInExpandToCurrent);
}

void UMetaHumanSkeletalMeshEditTool::GetFaceGizmoRotationBounds(int32 InGizmoIndex, FVector3f& OutMinRotation, FVector3f& OutMaxRotation, bool bInExpandToCurrent) const
{
	FaceState->GetGizmoRotationBounds(InGizmoIndex, OutMinRotation, OutMaxRotation, bInExpandToCurrent);
}

void UMetaHumanSkeletalMeshEditTool::GetFaceGizmoScaleBounds(int32 InGizmoIndex, float& OutMinScale, float& OutMaxScale, bool bInExpandToCurrent) const
{
	FaceState->GetGizmoScaleBounds(InGizmoIndex, OutMinScale, OutMaxScale, bInExpandToCurrent);
}

bool UMetaHumanSkeletalMeshEditTool::HasFaceLandmark(int32 InMeshVertexIndex) const
{
	return FaceState->HasLandmark(InMeshVertexIndex);
}

TArray<FVector3f> UMetaHumanSkeletalMeshEditTool::GetFaceLandmarks() const
{
	return UE::MetaHuman::StateOps::EvaluateFaceLandmarks(*FaceState);
}

TArray<FVector3f> UMetaHumanSkeletalMeshEditTool::GetBodyGizmos() const
{
	// Fixed-body queries return empty/default values; check IsBodyModelValid before offering body editing.
	
	if (!IsBodyModelValid())
	{
		return {};
	}

	return UE::MetaHuman::StateOps::GetBodyGizmos(*BodyState);
}

TArray<FMetaHumanCharacterBodyConstraint> UMetaHumanSkeletalMeshEditTool::GetBodyConstraints(bool bInScaleWithHeight) const
{
	if (!IsBodyModelValid())
	{
		return {};
	}

	return UE::MetaHuman::StateOps::GetBodyConstraints(*BodyState, bInScaleWithHeight);
}

void UMetaHumanSkeletalMeshEditTool::GetFaceModelCoefficients(TArray<float>& OutCoefficients) const
{
	UE::MetaHuman::StateOps::GetFaceModelCoefficients(*FaceState, OutCoefficients);
}

float UMetaHumanSkeletalMeshEditTool::GetBodyGlobalDeltaScale() const
{
	if (!IsBodyModelValid())
	{
		return 0.0f;
	}

	return UE::MetaHuman::StateOps::GetBodyGlobalDeltaScale(*BodyState);
}

int32 UMetaHumanSkeletalMeshEditTool::SelectFaceVertex(const FRay& InRay, FVector& OutHitLocation, FVector& OutHitNormal) const
{
	return UE::MetaHuman::StateOps::SelectFaceVertex(*FaceState, InRay, OutHitLocation, OutHitNormal);
}

int32 UMetaHumanSkeletalMeshEditTool::SelectBodyVertex(const FRay& InRay, FVector& OutHitLocation, FVector& OutHitNormal) const
{
	if (!IsBodyModelValid())
	{
		OutHitLocation = FVector::ZeroVector;
		OutHitNormal = FVector::ZeroVector;
		return INDEX_NONE;
	}

	return UE::MetaHuman::StateOps::SelectBodyVertex(*BodyState, InRay, OutHitLocation, OutHitNormal);
}

TMap<FString, float> UMetaHumanSkeletalMeshEditTool::GetFaceAndBodyMeasurements() const
{
	// Checked first: IsBodyModelValid also fails for an uninitialized tool.
	if (!IdentityModels.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"GetFaceAndBodyMeasurements: the tool has no identity models; it is uninitialized or has been shut down");
		return {};
	}

	// Measurements are body-solver derived; a fixed body mesh has no measurable state.
	if (!IsBodyModelValid())
	{
		return {};
	}

	return UE::MetaHuman::StateOps::GetFaceAndBodyMeasurements(*IdentityModels, *FaceState, *BodyState);
}

void UMetaHumanSkeletalMeshEditTool::WriteDebugAutoriggingData(const FString& InOutputPath) const
{
	FaceState->WriteDebugAutoriggingData(InOutputPath);
}

// ============================================================================
// Landmark helpers mutate the live face state and broadcast StateChanged only: landmarks do not affect
// geometry, so neither reproduces a mesh nor fires MeshUpdated (unlike the caller-supplied-state helpers
// below, which never broadcast at all).
// ============================================================================

TArray<FVector3f> UMetaHumanSkeletalMeshEditTool::AddFaceLandmark(int32 InMeshVertexIndex)
{
	// Returns the full set of evaluated landmark positions (including the one just added), for the caller to
	// redraw without a separate query.
	FaceState->AddLandmark(InMeshVertexIndex);
	bFaceDirtySinceCommit = true;

	OnFaceStateChanged.Broadcast();
	return UE::MetaHuman::StateOps::EvaluateFaceLandmarks(*FaceState);
}

TArray<FVector3f> UMetaHumanSkeletalMeshEditTool::RemoveFaceLandmark(int32 InLandmarkIndex)
{
	// Returns the remaining evaluated landmark positions after the removal.
	FaceState->RemoveLandmark(InLandmarkIndex);
	bFaceDirtySinceCommit = true;

	OnFaceStateChanged.Broadcast();
	return UE::MetaHuman::StateOps::EvaluateFaceLandmarks(*FaceState);
}

void UMetaHumanSkeletalMeshEditTool::SetEyelashesVariant(TSharedRef<FFaceState> InOutFaceState, int32 InVariantIndex) const
{
	UE::MetaHuman::StateOps::SetEyelashesVariant(*InOutFaceState, InVariantIndex);
}

void UMetaHumanSkeletalMeshEditTool::SetTeethVariant(TSharedRef<FFaceState> InOutFaceState, const FTeethVariantParams& InTeethParams) const
{
	UE::MetaHuman::StateOps::SetTeethVariant(*InOutFaceState, InTeethParams);
}

void UMetaHumanSkeletalMeshEditTool::SetHighFrequencyVariantFromTextureIndex(TSharedRef<FFaceState> InOutFaceState, int32 InFaceTextureIndex) const
{
	UE::MetaHuman::StateOps::SetHighFrequencyVariantFromTextureIndex(*InOutFaceState, InFaceTextureIndex);
}

// ============================================================================
// Reproduction helpers broadcast MeshUpdated, except ReproduceAdaptedFaceIntoTarget, whose caller broadcasts on success.
// Public callers order StateChanged events.
// ============================================================================

bool UMetaHumanSkeletalMeshEditTool::ReproduceAdaptedFaceIntoTarget(const FFaceState& InAdaptedFaceState)
{
	USkeletalMesh* FaceMesh = GetFaceMeshTarget();
	const TSharedPtr<FDNAToSkelMeshMap> FaceDnaMap = GetFaceDnaMap();
	if (!FaceMesh || !FaceDnaMap.IsValid())
	{
		return false;
	}

	const FMetaHumanRigEvaluatedState FaceEval = InAdaptedFaceState.Evaluate();

	UE::MetaHuman::MeshOps::ReproduceFaceMesh(
		FaceMesh,
		FaceDnaMap,
		InAdaptedFaceState,
		FaceEval,
		ELodUpdateOption::All,
		PreviewMergedHeadAndBodyMesh,
		&PreviewMergedMeshMapping);

	UE::MetaHuman::MeshOps::UpdateBindPose(MakeFaceBindPoseSource(*BodyState), FaceMesh);
	BindFaceJointsToState(FaceMesh, FaceDnaMap, InAdaptedFaceState);

	// A body switch reuses the face target, so its neck weights must follow the new combined mesh.
	if (CommittedEditState.bFixedBodyType && !CommittedEditState.bHasFaceDNA && NeckAdaptParams.IsSet()
		&& NeckAdaptParams->CombinedArchetypeDna.IsValid() && FixedBodyCombinedMesh && IdentityModels.IsValid())
	{
		if (!UE::MetaHuman::MeshOps::TransferCombinedBodySkinWeightsToFace(
			*IdentityModels,
			FixedBodyCombinedMesh,
			NeckAdaptParams->CombinedArchetypeDna.ToSharedRef(),
			InAdaptedFaceState,
			FaceMesh,
			FaceDnaMap.ToSharedRef()))
		{
			UE_LOGF(LogMetaHumanTechEditTools, Warning, "ReproduceAdaptedFaceIntoTarget: fixed-body neck skin weight transfer failed for '%ls'.", *ToolName.ToString());
		}
	}

	return true;
}

void UMetaHumanSkeletalMeshEditTool::ReproduceFace(const FMetaHumanRigEvaluatedState& InFaceEval, ELodUpdateOption InLodUpdateOption)
{
	if (USkeletalMesh* FaceMesh = GetFaceMeshTarget())
	{
		const TSharedPtr<FDNAToSkelMeshMap> FaceDnaMap = GetFaceDnaMap();
		if (!FaceDnaMap.IsValid())
		{
			return;
		}

		UE::MetaHuman::MeshOps::ReproduceFaceMesh(FaceMesh, FaceDnaMap, *FaceState, InFaceEval, InLodUpdateOption, PreviewMergedHeadAndBodyMesh, &PreviewMergedMeshMapping);
		OnFaceMeshUpdated.Broadcast(/*bNeedsUpdateComponent*/ false);   // MeshUpdated follows successful face reproduction.
	}
}

void UMetaHumanSkeletalMeshEditTool::ReproduceBody(const FMetaHumanRigEvaluatedState& InBodyEval, ELodUpdateOption InLodUpdateOption, bool bInUpdateDnaState)
{
	if (!IsBodyModelValid() || !IdentityModels->BodyArchetypeDna.IsValid())
	{
		// No body solver or archetype DNA: the body cannot be reproduced safely.
		return;
	}

	if (USkeletalMesh* BodyMesh = GetBodyMeshTarget())
	{
		const TSharedPtr<FDNAToSkelMeshMap> BodyDnaMap = GetBodyDnaMap();
		if (!BodyDnaMap.IsValid())
		{
			UE_LOGF(LogMetaHumanTechEditTools, Warning, "ReproduceBody: body DNA map is no longer valid; body mesh cannot be reproduced");
			return;
		}

		UE::MetaHuman::MeshOps::ReproduceBodyMesh(
			BodyMesh, 
			BodyDnaMap.ToSharedRef(), 
			*BodyState, 
			InBodyEval, 
			InLodUpdateOption, 
			bInUpdateDnaState, 
			PreviewMergedHeadAndBodyMesh, 
			&PreviewMergedMeshMapping, 
			IdentityModels->BodyArchetypeDna.ToSharedRef());

		// Body reproduction emits MeshUpdated only after the mesh operation succeeds; the face path follows the same contract.
		OnBodyMeshUpdated.Broadcast(/*bNeedsUpdateComponent*/ false);
	}
}

USkeletalMesh* UMetaHumanSkeletalMeshEditTool::ResolveNeckAdaptCombinedMesh() const
{
	USkeletalMesh* CombinedMesh = NeckAdaptParams->GetCombinedBodyMesh(BodyState->GetMetaHumanBodyType());
	if (!CombinedMesh)
	{
		// Reported rather than asserted: GetCombinedBodyMesh is a caller-supplied TFunction, so a missing catalog
		// entry is an authoring error, not an engine invariant - and a check() would be compiled out in
		// Test/Shipping, letting the null reach SnapshotNeckAdaptInputs.
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"Tool '%ls': NeckAdaptParams::GetCombinedBodyMesh returned null for the current body type; "
			"neck adaptation cannot run", *ToolName.ToString());
	}
	return CombinedMesh;
}

TOptional<UE::MetaHuman::MeshOps::FNeckAdaptInputs> UMetaHumanSkeletalMeshEditTool::MakeNeckAdaptInputs(USkeletalMesh* InCombinedMesh, const FFaceState& InFaceState) const
{
	check(NeckAdaptParams.IsSet());
	if (!InCombinedMesh || !NeckAdaptParams->CombinedArchetypeDna.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error, "Tool '%ls': neck adaptation needs a combined mesh and the combined archetype DNA", *ToolName.ToString());
		return {};
	}

	// The snapshot logs why it is empty.
	UE::MetaHuman::MeshOps::FNeckAdaptInputs Inputs = UE::MetaHuman::MeshOps::SnapshotNeckAdaptInputs(InCombinedMesh,
		NeckAdaptParams->CombinedArchetypeDna.ToSharedRef(), InFaceState.GetModelOrientation(),
		IdentityModels.IsValid() ? IdentityModels->FaceArchetypeDna.Get() : nullptr);
	if (Inputs.BodyJoints.IsEmpty() || Inputs.CombinedVertices.IsEmpty())
	{
		return {};
	}
	return Inputs;
}

void UMetaHumanSkeletalMeshEditTool::UpdateFaceFromBody(ELodUpdateOption InLodUpdateOption, bool bInUpdateNeutral)
{
	TSharedRef<FFaceState> NewFace = FaceState;
	ELodUpdateOption FaceUpdateOption = InLodUpdateOption;
	if (NeckAdaptParams.IsSet())
	{
		USkeletalMesh* CombinedMesh = ResolveNeckAdaptCombinedMesh();
		if (!CombinedMesh)
		{
			// Bail before FaceState is replaced: leaving the face untouched is recoverable, whereas adapting it
			// against no body is not.
			return;
		}
		const TOptional<UE::MetaHuman::MeshOps::FNeckAdaptInputs> Inputs = MakeNeckAdaptInputs(CombinedMesh, *FaceState);
		if (!Inputs.IsSet())
		{
			return;
		}
		NewFace = UE::MetaHuman::MeshOps::AdaptNeckState(*FaceState, *Inputs);
		// Neck adaptation updates all LODs, regardless of the requested scope.
		FaceUpdateOption = ELodUpdateOption::All;
	}
	else
	{
		NewFace = UE::MetaHuman::StateOps::FaceFromBodyCore(*FaceState, *BodyState);
	}

	FaceState = NewFace;
	bFaceDirtySinceCommit = true;

	if (USkeletalMesh* FaceMesh = GetFaceMeshTarget())
	{
		const TSharedPtr<FDNAToSkelMeshMap> FaceDnaMap = GetFaceDnaMap();
		if (!FaceDnaMap.IsValid())
		{
			return;
		}

		const FMetaHumanRigEvaluatedState FaceEval = NewFace->Evaluate();
		UE::MetaHuman::MeshOps::ReproduceFaceAfterBody(
			FaceMesh, 
			MakeFaceBindPoseSource(*BodyState), 
			FaceDnaMap, 
			*NewFace, 
			FaceEval, 
			FaceUpdateOption, 
			bInUpdateNeutral, 
			PreviewMergedHeadAndBodyMesh, 
			&PreviewMergedMeshMapping);
		if (bInUpdateNeutral)
		{
			BindFaceJointsToState(FaceMesh, FaceDnaMap, *NewFace);
		}
		OnFaceMeshUpdated.Broadcast(/*bNeedsUpdateComponent*/ false);
	}
}

// ============================================================================
// Interactive edit
//
// Edits to live face state may diverge from committed face DNA; state commits preserve that DNA,
// and target generation still uses it.
// ============================================================================

TArray<FVector3f> UMetaHumanSkeletalMeshEditTool::SetFaceGizmoPosition(TSharedRef<const FFaceState> InStartState, int32 InGizmoIndex, const FVector3f& InPosition, bool bInSymmetric, bool bInEnforceBounds)
{
	// StateOps computes the new state; this method owns reproduction and the final state broadcast.
	FaceState = UE::MetaHuman::StateOps::SetGizmoPositionCore(*InStartState, InGizmoIndex, InPosition, bInSymmetric, bInEnforceBounds);
	bFaceDirtySinceCommit = true;

	const FMetaHumanRigEvaluatedState FaceEval = FaceState->Evaluate();
	ReproduceFace(FaceEval, GetUpdateOptionForEditing());
	OnFaceStateChanged.Broadcast();

	return UE::MetaHuman::StateOps::EvaluateFaceGizmosFromVertices(*FaceState, FaceEval.Vertices);
}

TArray<FVector3f> UMetaHumanSkeletalMeshEditTool::TranslateFaceGizmo(
	TSharedRef<const FFaceState> InStartState,
	int32 InGizmoIndex,
	const FVector3f& InDelta,
	bool bInSymmetric)
{
	using namespace UE::MetaHuman::SkeletalMeshEditTool::Private;

	if (!InStartState->HasGizmo(InGizmoIndex))
	{
		return GetFaceGizmos();
	}

	// The bounds come from the start state, not the live one, so a drag's limit stays put instead of recentering on each
	// frame's result. The solver's own hard clamp on top of the soft limit would pin the handle near its start.
	FVector3f BeginPosition;
	InStartState->GetGizmoPosition(InGizmoIndex, BeginPosition);
	FVector3f MinBounds;
	FVector3f MaxBounds;
	InStartState->GetGizmoPositionBounds(InGizmoIndex, MinBounds, MaxBounds, GizmoBBoxReduction, bGizmoExpandBoundsToCurrent);
	const FVector3f ConstrainedDelta = ConstrainGizmoTranslation(BeginPosition, MinBounds, MaxBounds, InDelta);
	const bool bEnforceBounds = false;
	return SetFaceGizmoPosition(InStartState, InGizmoIndex, BeginPosition + ConstrainedDelta, bInSymmetric, bEnforceBounds);
}

TArray<FVector3f> UMetaHumanSkeletalMeshEditTool::SetFaceGizmoRotation(TSharedRef<const FFaceState> InStartState, int32 InGizmoIndex, const FVector3f& InRotation, bool bInSymmetric, bool bInEnforceBounds)
{
	FaceState = UE::MetaHuman::StateOps::SetGizmoRotationCore(*InStartState, InGizmoIndex, InRotation, bInSymmetric, bInEnforceBounds);
	bFaceDirtySinceCommit = true;

	const FMetaHumanRigEvaluatedState FaceEval = FaceState->Evaluate();
	ReproduceFace(FaceEval, GetUpdateOptionForEditing());
	OnFaceStateChanged.Broadcast();

	return UE::MetaHuman::StateOps::EvaluateFaceGizmosFromVertices(*FaceState, FaceEval.Vertices);
}

TArray<FVector3f> UMetaHumanSkeletalMeshEditTool::SetFaceGizmoScale(TSharedRef<const FFaceState> InStartState, int32 InGizmoIndex, float InScale, bool bInSymmetric, bool bInEnforceBounds)
{
	FaceState = UE::MetaHuman::StateOps::SetGizmoScaleCore(*InStartState, InGizmoIndex, InScale, bInSymmetric, bInEnforceBounds);
	bFaceDirtySinceCommit = true;

	const FMetaHumanRigEvaluatedState FaceEval = FaceState->Evaluate();
	ReproduceFace(FaceEval, GetUpdateOptionForEditing());
	OnFaceStateChanged.Broadcast();

	return UE::MetaHuman::StateOps::EvaluateFaceGizmosFromVertices(*FaceState, FaceEval.Vertices);
}

TArray<FVector3f> UMetaHumanSkeletalMeshEditTool::TranslateFaceLandmark(TSharedRef<const FFaceState> InStartState, int32 InLandmarkIndex, const FVector3f& InDelta, bool bInSymmetric)
{
	FaceState = UE::MetaHuman::StateOps::TranslateLandmarkCore(*InStartState, InLandmarkIndex, InDelta, bInSymmetric);
	bFaceDirtySinceCommit = true;

	const FMetaHumanRigEvaluatedState FaceEval = FaceState->Evaluate();
	ReproduceFace(FaceEval, GetUpdateOptionForEditing());
	OnFaceStateChanged.Broadcast();

	return UE::MetaHuman::StateOps::EvaluateFaceLandmarksFromVertices(*FaceState, FaceEval.Vertices);
}

void UMetaHumanSkeletalMeshEditTool::TranslateFaceLandmarks(const TArray<int32>& InLandmarkIndices, const TArray<FVector3f>& InDeltas)
{
	// The arrays are consumed in lockstep by index below; a mismatched pair would read InDeltas out of bounds.
	if (InLandmarkIndices.Num() != InDeltas.Num())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"TranslateFaceLandmarks: %d landmark indices but %d deltas; rejecting mismatched arrays",
			InLandmarkIndices.Num(), InDeltas.Num());
		return;
	}

	// Apply all landmark deltas before one reproduction and one state broadcast.
	for (int32 Index = 0; Index < InLandmarkIndices.Num(); ++Index)
	{
		const bool bSymmetric = false;
		FaceState->TranslateLandmark(InLandmarkIndices[Index], InDeltas[Index], bSymmetric);
	}
	bFaceDirtySinceCommit = true;

	const FMetaHumanRigEvaluatedState FaceEval = FaceState->Evaluate();
	ReproduceFace(FaceEval, GetUpdateOptionForEditing());
	OnFaceStateChanged.Broadcast();
}

void UMetaHumanSkeletalMeshEditTool::SetFaceModelCoefficients(const TArray<float>& InCoefficients)
{
	// Update coefficients, reproduce once, then notify listeners of the state change.
	FaceState->SetFaceModelCoefficients(InCoefficients);
	bFaceDirtySinceCommit = true;

	const FMetaHumanRigEvaluatedState FaceEval = FaceState->Evaluate();
	ReproduceFace(FaceEval, GetUpdateOptionForEditing());
	OnFaceStateChanged.Broadcast();
}

TArray<FVector3f> UMetaHumanSkeletalMeshEditTool::BlendFaceRegion(int32 InRegionIndex, const TSharedPtr<const FFaceState>& InStartState, const TArray<TSharedPtr<const FFaceState>>& InPresetStates, TConstArrayView<float> InPresetWeights, EBlendOptions InBlendOptions, bool bInBlendSymmetrically)
{
	// A failed blend returns the current positions without installing state or broadcasting.
	if (TSharedPtr<FFaceState> Blended = UE::MetaHuman::StateOps::BlendFaceRegionCore(*InStartState, InRegionIndex, InPresetStates, InPresetWeights, InBlendOptions, bInBlendSymmetrically))
	{
		FaceState = Blended.ToSharedRef();
		bFaceDirtySinceCommit = true;

		const FMetaHumanRigEvaluatedState FaceEval = FaceState->Evaluate();
		ReproduceFace(FaceEval, GetUpdateOptionForEditing());
		OnFaceStateChanged.Broadcast();   // StateChanged is emitted after reproduction.

		return UE::MetaHuman::StateOps::EvaluateFaceGizmosFromVertices(*FaceState, FaceEval.Vertices);
	}

	return UE::MetaHuman::StateOps::EvaluateFaceGizmos(*FaceState);
}

TArray<FVector3f> UMetaHumanSkeletalMeshEditTool::BlendBodyRegion(int32 InRegionIndex, EBodyBlendOptions InBodyBlendOptions, const TSharedPtr<const FBodyState>& InStartState, const TArray<TSharedPtr<const FBodyState>>& InPresetStates, TConstArrayView<float> InPresetWeights)
{
	if (!ensureMsgf(IsBodyModelValid(), TEXT("BlendBodyRegion requires a body model; this character has a fixed body mesh")))
	{
		return {};
	}

	// Install a successful body blend, reproduce body and dependent face, then notify body before face.
	if (TSharedPtr<FBodyState> Blended = UE::MetaHuman::StateOps::BlendBodyRegionCore(*InStartState, InRegionIndex, InBodyBlendOptions, InPresetStates, InPresetWeights))
	{
		BodyState = Blended.ToSharedRef();
		bBodyDirtySinceCommit = true;

		const FMetaHumanRigEvaluatedState BodyEval = BodyState->GetVerticesAndVertexNormals();
		ReproduceBody(BodyEval, ELodUpdateOption::LOD0Only, /*bInUpdateDnaState*/ false);
		UpdateFaceFromBody(ELodUpdateOption::LOD0Only, /*bInUpdateNeutral*/ false);
		OnBodyStateChanged.Broadcast();   // Body state is reported before the dependent face state.
		OnFaceStateChanged.Broadcast();
	}

	return UE::MetaHuman::StateOps::GetBodyGizmos(*BodyState);
}

void UMetaHumanSkeletalMeshEditTool::SetBodyConstraints(const TArray<FMetaHumanCharacterBodyConstraint>& InConstraints)
{
	if (!ensureMsgf(IsBodyModelValid(), TEXT("SetBodyConstraints requires a body model; this character has a fixed body mesh")))
	{
		return;
	}

	// Replace constraints and reproduce both body and dependent face before broadcasting.
	BodyState->EvaluateBodyConstraints(InConstraints);
	bBodyDirtySinceCommit = true;

	const FMetaHumanRigEvaluatedState BodyEval = BodyState->GetVerticesAndVertexNormals();
	ReproduceBody(BodyEval, ELodUpdateOption::All, /*bInUpdateDnaState*/ false);
	UpdateFaceFromBody(ELodUpdateOption::All, /*bInUpdateNeutral*/ false);
	OnBodyStateChanged.Broadcast();
	OnFaceStateChanged.Broadcast();
}

void UMetaHumanSkeletalMeshEditTool::SetBodyGlobalDeltaScale(float InGlobalDeltaScale)
{
	if (!ensureMsgf(IsBodyModelValid(), TEXT("SetBodyGlobalDeltaScale requires a body model; this character has a fixed body mesh")))
	{
		return;
	}

	// Change the body scale, reproduce both meshes, then broadcast body and face state changes.
	BodyState->SetGlobalDeltaScale(InGlobalDeltaScale);
	bBodyDirtySinceCommit = true;

	const FMetaHumanRigEvaluatedState BodyEval = BodyState->GetVerticesAndVertexNormals();
	ReproduceBody(BodyEval, ELodUpdateOption::All, /*bInUpdateDnaState*/ false);
	UpdateFaceFromBody(ELodUpdateOption::All, /*bInUpdateNeutral*/ false);
	OnBodyStateChanged.Broadcast();
	OnFaceStateChanged.Broadcast();
}

void UMetaHumanSkeletalMeshEditTool::ApplyFaceEvaluationSettings(const FMetaHumanSkelMeshToolFaceEvaluationSettings& InFaceEvaluationSettings)
{
	// Apply settings to state and stored evaluation parameters before the final state broadcast.
	UE::MetaHuman::StateOps::ApplyFaceEvaluationSettings(*FaceState, InFaceEvaluationSettings);
	bFaceDirtySinceCommit = true;

	const FMetaHumanRigEvaluatedState FaceEval = FaceState->Evaluate();
	ReproduceFace(FaceEval, GetUpdateOptionForEditing());

	FaceEvaluationSettings = InFaceEvaluationSettings;
	OnFaceStateChanged.Broadcast();   
}

void UMetaHumanSkeletalMeshEditTool::ApplyEyelashesAndTeethProperties(int32 InEyelashesVariantIndex, const FTeethVariantParams& InTeethParams, bool bInApplyEyelashes, bool bInApplyTeeth, ELodUpdateOption InLodUpdateOption)
{
	// Apply requested variants, reproduce the face once, and broadcast the resulting state.
	if (bInApplyEyelashes)
	{
		UE::MetaHuman::StateOps::SetEyelashesVariant(*FaceState, InEyelashesVariantIndex);
	}
	if (bInApplyTeeth)
	{
		UE::MetaHuman::StateOps::SetTeethExpressionActivations(*FaceState, InTeethParams);
		UE::MetaHuman::StateOps::SetTeethVariant(*FaceState, InTeethParams);
	}
	bFaceDirtySinceCommit = true;

	const FMetaHumanRigEvaluatedState FaceEval = FaceState->Evaluate();
	ReproduceFace(FaceEval, InLodUpdateOption);
	OnFaceStateChanged.Broadcast();   
}

void UMetaHumanSkeletalMeshEditTool::ResetFaceNeckRegion()
{
	// Same recipe as the FitToFaceDna neck path: reset the region on a copy, install it through
	// ApplyFaceState, then re-fit the neck against the body (face-from-body with a neutral update).
	TSharedRef<FFaceState> NewState = CopyFaceState();
	NewState->ResetNeckRegion();
	ApplyFaceState(NewState);

	UpdateFaceFromBody(ELodUpdateOption::All, /*bInUpdateNeutral*/ true);
	OnFaceStateChanged.Broadcast();   // second face mutation of this composition (neck refit)
}

void UMetaHumanSkeletalMeshEditTool::ResetFace()
{
	// Reset face state, reproduce the mesh, then broadcast the state change.
	FaceState->Reset();
	bFaceDirtySinceCommit = true;

	const FMetaHumanRigEvaluatedState FaceEval = FaceState->Evaluate();
	ReproduceFace(FaceEval, GetUpdateOptionForEditing());
	OnFaceStateChanged.Broadcast();   
}

void UMetaHumanSkeletalMeshEditTool::ResetParametricBody()
{
	if (!ensureMsgf(IsBodyModelValid(), TEXT("ResetParametricBody requires a body model; this character has a fixed body mesh")))
	{
		return;
	}

	// Reset body state, reproduce the body and dependent face, then broadcast both changes.
	BodyState->Reset();
	bBodyDirtySinceCommit = true;

	const FMetaHumanRigEvaluatedState BodyEval = BodyState->GetVerticesAndVertexNormals();
	ReproduceBody(BodyEval, ELodUpdateOption::All, /*bInUpdateDnaState*/ false);
	UpdateFaceFromBody(ELodUpdateOption::All, /*bInUpdateNeutral*/ false);
	OnBodyStateChanged.Broadcast();
	OnFaceStateChanged.Broadcast();
}

bool UMetaHumanSkeletalMeshEditTool::ParametricFitToCompatibilityBody()
{
	if (!ensureMsgf(IsBodyModelValid(), TEXT("ParametricFitToCompatibilityBody requires a body model; this character has a fixed body mesh")))
	{
		return false;
	}

	// Only non-blendable bodies are converted; the successful path reproduces and broadcasts once.
	if (BodyState->GetMetaHumanBodyType() != EMetaHumanBodyType::BlendableBody)
	{
		const bool bFitFromCompatibilityBody = true;
		BodyState->SetMetaHumanBodyType(EMetaHumanBodyType::BlendableBody, bFitFromCompatibilityBody);
		bBodyDirtySinceCommit = true;

		const FMetaHumanRigEvaluatedState BodyEval = BodyState->GetVerticesAndVertexNormals();
		ReproduceBody(BodyEval, ELodUpdateOption::All, /*bInUpdateDnaState*/ false);
		UpdateFaceFromBody(ELodUpdateOption::All, /*bInUpdateNeutral*/ false);
		OnBodyStateChanged.Broadcast();
		OnFaceStateChanged.Broadcast();
		return true;
	}

	return false;
}

// ============================================================================
// State installation and commit boundaries.
// ============================================================================

void UMetaHumanSkeletalMeshEditTool::ApplyFaceState(TSharedRef<const FFaceState> InFaceState)
{
	// Install a copy so the caller's const state remains unchanged and unretained.
	FaceState = MakeShared<FFaceState>(*InFaceState);
	bFaceDirtySinceCommit = true;

	// Keep stored evaluation settings consistent with the copied state.
	FaceEvaluationSettings.GlobalDelta = FaceState->GetSettings().GlobalVertexDeltaScale();
	FaceEvaluationSettings.HighFrequencyDelta = FaceState->GetSettings().GlobalHighFrequencyScale();
	FaceEvaluationSettings.HeadScale = FaceState->GetFaceScale();

	const FMetaHumanRigEvaluatedState FaceEval = FaceState->Evaluate();
	ReproduceFace(FaceEval, ELodUpdateOption::All);
	if (USkeletalMesh* FaceMesh = GetFaceMeshTarget())
	{
		FMetaHumanSkeletalMeshUtils::UpdateMeshDescriptionFromLODModelVerticesNormalsAndTangents(FaceMesh);
	}

	OnFaceStateChanged.Broadcast();
}

void UMetaHumanSkeletalMeshEditTool::ApplyBodyState(const FBodyState& InBodyState, EBodyMeshUpdateMode InUpdateMode, bool bInEvaluateBodyPose, TArray<FTransform>& OutDebugBoneTransforms)
{
	if (!ensureMsgf(IsBodyModelValid(), TEXT("ApplyBodyState requires a body model; this character has a fixed body mesh")))
	{
		OutDebugBoneTransforms.Empty();
		return;
	}

	// Install a body-state copy, set its temporary pose flag, then reproduce using the requested update mode.
	TSharedRef<FBodyState> NewBody = MakeShared<FBodyState>(InBodyState);
	NewBody->SetEvaluatePose(bInEvaluateBodyPose);
	BodyState = NewBody;
	bBodyDirtySinceCommit = true;

	const FMetaHumanRigEvaluatedState BodyEval = BodyState->GetVerticesAndVertexNormals();
	if (InUpdateMode == EBodyMeshUpdateMode::Minimal)
	{
		ReproduceBody(BodyEval, ELodUpdateOption::LOD0Only, /*bInUpdateDnaState*/ false);
		UpdateFaceFromBody(ELodUpdateOption::LOD0AndLOD1Only, /*bInUpdateNeutral*/ false);
	}
	else
	{
		check(InUpdateMode == EBodyMeshUpdateMode::Full);
		ReproduceBody(BodyEval, ELodUpdateOption::All, /*bInUpdateDnaState*/ true);
		UpdateFaceFromBody(ELodUpdateOption::All, /*bInUpdateNeutral*/ true);
		if (USkeletalMesh* FaceMesh = GetFaceMeshTarget())
		{
			FMetaHumanSkeletalMeshUtils::UpdateMeshDescriptionFromLODModelVerticesNormalsAndTangents(FaceMesh);
		}
	}

	if (bInEvaluateBodyPose)
	{
		GetDebugBoneTransforms(OutDebugBoneTransforms);
	}
	else
	{
		OutDebugBoneTransforms.Empty();
	}

	OnBodyStateChanged.Broadcast();
	OnFaceStateChanged.Broadcast();   
}

void UMetaHumanSkeletalMeshEditTool::ApplyBodyStateIfMeshDriven(const FBodyState& InBodyState, EBodyMeshUpdateMode InUpdateMode)
{
	// Prebuilt (fixed-type) body meshes are not driven by body state, so skip installation and reproduction.
	if (CommittedEditState.bFixedBodyType)
	{
		return;
	}

	TArray<FTransform> Unused;
	ApplyBodyState(InBodyState, InUpdateMode, /*bInEvaluateBodyPose*/ false, Unused);
}

// ============================================================================
// Commit functions below open transactions and call Modify(); consumers never open transactions themselves.
// Other transaction sites: SetFixedBodyMesh, CommitFaceDna and CommitBodyDna.
// ============================================================================

const UMetaHumanSkeletalMeshEditTool::FEditState& UMetaHumanSkeletalMeshEditTool::GetCommittedState() const
{
	return CommittedEditState;
}

void UMetaHumanSkeletalMeshEditTool::SetTransactionLabel(const FText& InLabel)
{
	TransactionSessionName = InLabel;
}

const FText& UMetaHumanSkeletalMeshEditTool::GetTransactionLabel() const
{
	return TransactionSessionName;
}

void UMetaHumanSkeletalMeshEditTool::CommitBodyStateAndAdaptFaceState()
{
	if (bSuppressCommit || (!bFaceDirtySinceCommit && !bBodyDirtySinceCommit))
	{
		return;
	}

	// Adapt the face using UpdateFaceFromBody's mode selection before committing the pair; do not update meshes here.
	if (NeckAdaptParams.IsSet())
	{
		if (USkeletalMesh* CombinedMesh = ResolveNeckAdaptCombinedMesh())
		{
			const TOptional<UE::MetaHuman::MeshOps::FNeckAdaptInputs> Inputs = MakeNeckAdaptInputs(CombinedMesh, *FaceState);
			if (!Inputs.IsSet())
			{
				return;
			}
			FaceState = UE::MetaHuman::MeshOps::AdaptNeckState(*FaceState, *Inputs);
		}
		else
		{
			UE_LOGF(LogMetaHumanTechEditTools, Error,
				"CommitBodyStateAndAdaptFaceState: failed to resolve combined body mesh; the committed state is unchanged.");
			return;
		}
	}
	else if (IsBodyModelValid())
	{
		FaceState = UE::MetaHuman::StateOps::FaceFromBodyCore(*FaceState, *BodyState);
	}

	FSharedBuffer BodyBuffer;
	const bool bDoBody = IsBodyModelValid();
	if (bDoBody && !BodyState->Serialize(BodyBuffer))
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning,
			"CommitBodyStateAndAdaptFaceState: the body state failed to serialize; the committed state is unchanged.");
		return;
	}

	// Serialize before opening the transaction; reject reported body failures before writing committed state.
	// FFaceState::Serialize returns no status.
	FSharedBuffer FaceBuffer;
	FaceState->Serialize(FaceBuffer);

	const FText Label = TransactionSessionName.IsEmptyOrWhitespace() ? LOCTEXT("CommitBodyAndFace", "Edit MetaHuman Body and Adapt Face") : TransactionSessionName;
	FScopedTransaction Transaction(Label);
	Modify();

	CommittedEditState.FaceStateData = FaceBuffer;
	CommittedEditState.FaceEvaluationSettings = FaceEvaluationSettings;
	if (bDoBody)
	{
		CommittedEditState.BodyStateData = BodyBuffer;
	}
	bFaceDirtySinceCommit = false;
	bBodyDirtySinceCommit = false;

	NotifyCommitted();
}

void UMetaHumanSkeletalMeshEditTool::Commit()
{
	Commit(GetTransactionLabel());
}

void UMetaHumanSkeletalMeshEditTool::Commit(const FText& InLabel)
{
	if (bSuppressCommit || (!bFaceDirtySinceCommit && !bBodyDirtySinceCommit))
	{
		return;
	}

	// Serialize outside the transaction so a failure never leaves a half-written undo record.
	const bool bDoFace = bFaceDirtySinceCommit;
	FSharedBuffer FaceBuffer;
	if (bDoFace)
	{
		FaceState->Serialize(FaceBuffer);
	}

	// Fixed bodies have no solver state; leave BodyStateData unchanged on commit.
	bool bDoBody = bBodyDirtySinceCommit && IsBodyModelValid();
	FSharedBuffer BodyBuffer;
	if (bDoBody && !BodyState->Serialize(BodyBuffer))
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning, "Commit: the body state failed to serialize; only the face half will be committed.");
		bDoBody = false;
	}

	if (!bDoFace && !bDoBody)
	{
		return;
	}

	const FText Label = InLabel.IsEmptyOrWhitespace() ? LOCTEXT("CommitState", "Edit MetaHuman Skeletal Mesh") : InLabel;
	FScopedTransaction Transaction(Label);
	Modify();

	if (bDoFace)
	{
		CommittedEditState.FaceStateData = FaceBuffer;
		CommittedEditState.FaceEvaluationSettings = FaceEvaluationSettings;
		bFaceDirtySinceCommit = false;
	}
	if (bDoBody)
	{
		CommittedEditState.BodyStateData = BodyBuffer;
		bBodyDirtySinceCommit = false;
	}

	NotifyCommitted();
}

void UMetaHumanSkeletalMeshEditTool::BeginInteraction()
{
	// The snapshots are both the mutation cores' begin-drag baseline and the Cancel restore point.
	InteractionFaceSnapshot = MakeShared<FFaceState>(*FaceState);
	InteractionBodySnapshot = MakeShared<FBodyState>(*BodyState);
}

void UMetaHumanSkeletalMeshEditTool::EndInteraction()
{
	InteractionFaceSnapshot.Reset();
	InteractionBodySnapshot.Reset();

	// The per-half dirty flags scope the persisted halves to what the interaction actually touched.
	Commit();
}

void UMetaHumanSkeletalMeshEditTool::CancelInteraction()
{
	if (!InteractionFaceSnapshot.IsValid() || !InteractionBodySnapshot.IsValid())
	{
		return;
	}

	// Restore pre-drag states and update targets before state events; do not re-adapt, change committed state, or open a
	// transaction.
	// Keep dirty flags set, even if a later commit writes identical state.
	
	FaceState = MakeShared<FFaceState>(*InteractionFaceSnapshot);
	BodyState = MakeShared<FBodyState>(*InteractionBodySnapshot);
	InteractionFaceSnapshot.Reset();
	InteractionBodySnapshot.Reset();

	// Evaluating the body requires a solver (GetVerticesAndVertexNormals check()s it), so a fixed body mesh
	// restores the placeholder state and reproduces the face only.
	if (IsBodyModelValid())
	{
		ReproduceBody(BodyState->GetVerticesAndVertexNormals(), ELodUpdateOption::All, /*bInUpdateDnaState*/ false);
	}
	ReproduceFace(FaceState->Evaluate(), ELodUpdateOption::All);
	OnBodyStateChanged.Broadcast();
	OnFaceStateChanged.Broadcast();
}

void UMetaHumanSkeletalMeshEditTool::RevertToCommitted()
{
	// Revert and PostEditUndo share reconciliation; OnTargetsInvalidated asks the host to rebuild targets.
	ReconcileToCommittedState();
}

bool UMetaHumanSkeletalMeshEditTool::SetCommittedState(const FEditState& InState)
{
	FEditState NewState = InState;

	// As Initialize does: the config decides the body mode, and a fixed-body config always selects a body, falling back
	// to its default for a selection the config no longer has.
	const bool bFixedBodyType = Config && Config->BodyMode == EMetaHumanIdentityBodyMode::FixedMeshSet;
	NewState.bFixedBodyType = bFixedBodyType;
	if (bFixedBodyType)
	{
		if (NewState.BodyMeshName.IsNone() || !Config->FindBodyMesh(NewState.BodyMeshName))
		{
			if (const FMetaHumanIdentityBodyMesh* DefaultBody = Config->FindDefaultBodyMesh())
			{
				NewState.BodyMeshName = DefaultBody->Name;
			}
		}
	}

	// As Initialize does: a version-1 face is migrated and a missing body is filled in with the default, since
	// reconciling restores only current, complete states. An undo of the asset can bring back such data. The states
	// built here are discarded; reconciling builds the tool's own. A state with no face at all is left alone: its
	// default face would be adapted to the body the tool shows now rather than the state's, which reconciling installs.
	if (IdentityModels.IsValid() && NewState.FaceStateData.GetSize() > 0)
	{
		TSharedPtr<FFaceState> NormalizedFace;
		TSharedPtr<FBodyState> NormalizedBody;
		if (!NormalizeIdentityStates(NewState, Extensions, NormalizedFace, NormalizedBody))
		{
			UE_LOGF(LogMetaHumanTechEditTools, Warning,
				"SetCommittedState: the identity state could not be brought up to date; the committed state is kept");
			return false;
		}
	}

	CommittedEditState = MoveTemp(NewState);
	ReconcileToCommittedState();
	return true;
}

bool UMetaHumanSkeletalMeshEditTool::IsInteracting() const
{
	return InteractionFaceSnapshot.IsValid();
}

void UMetaHumanSkeletalMeshEditTool::Shutdown()
{
	// A fit still waiting for its tick would run on the meshes released below.
	CancelPendingScriptEdit();

	// Drop weak targets and identity models so later undo cannot update released meshes; the host retains ownership.

	FaceTarget = FMetaHumanSkelMeshEditTarget();
	BodyTarget = FMetaHumanSkelMeshEditTarget();

	IdentityModels.Reset();
	NeckAdaptParams.Reset();
	LastMaterializedFixedBodyName = NAME_None;
	InteractionFaceSnapshot.Reset();
	InteractionBodySnapshot.Reset();

	Super::Shutdown();
}

void UMetaHumanSkeletalMeshEditTool::ReconcileAfterUndo()
{
	ReconcileToCommittedState();
}

void UMetaHumanSkeletalMeshEditTool::ReconcileToCommittedState()
{
	if (!IdentityModels.IsValid())
	{
		// Post-Shutdown no-op: undo transactions outlive the editing session.
		return;
	}

	// Body first: restoring the face's derived body context requires the committed body state.
	if (IsBodyModelValid())
	{
		if (!ensure(CommittedEditState.BodyStateData.GetSize() > 0))
		{
			UE_LOGF(LogMetaHumanTechEditTools, Warning,
				"ReconcileToCommittedState: the committed body state is empty; reconciliation stopped before face restoration.");
			return;
		}
		if (!BodyState->Deserialize(CommittedEditState.BodyStateData))
		{
			UE_LOGF(LogMetaHumanTechEditTools, Warning,
				"ReconcileToCommittedState: the committed body state failed to deserialize; reconciliation stopped before face restoration.");
			return;
		}
	}

	// Restore the face state
	if (CommittedEditState.FaceStateData.GetSize() > 0)
	{
		// Use the same restore order as MaterializeStatesFromEditState.
		FMetaHumanCharacterIdentity::FSettings FaceSettings = FaceState->GetSettings();
		FaceSettings.SetGlobalVertexDeltaScale(CommittedEditState.FaceEvaluationSettings.GlobalDelta);
		FaceSettings.SetGlobalHighFrequencyScale(CommittedEditState.FaceEvaluationSettings.HighFrequencyDelta);
		FaceState->SetSettings(FaceSettings);
		if (!FaceState->Deserialize(CommittedEditState.FaceStateData))
		{
			UE_LOGF(LogMetaHumanTechEditTools, Warning,
				"ReconcileToCommittedState: the committed face state failed to deserialize; reconciliation stopped before context restoration and reproduction.");
			return;
		}
		FaceState->SetHighFrequencyVariant(CommittedEditState.FaceTextureIndex);
		FaceState->SetFaceScale(CommittedEditState.FaceEvaluationSettings.HeadScale);
	}

	// Serialized face parameters omit derived body context; restore it without fitting the neck again.
	if (!RestoreFaceBodyContext(*FaceState, *BodyState, CommittedEditState))
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning,
			"ReconcileToCommittedState: failed to restore the committed face's body context; reconciliation stopped before reproduction.");
		return;
	}

	// Restore evaluation settings
	FaceEvaluationSettings = CommittedEditState.FaceEvaluationSettings;

	// Reset internal editing flags
	bFaceDirtySinceCommit = false;
	bBodyDirtySinceCommit = false;
	InteractionFaceSnapshot.Reset();
	InteractionBodySnapshot.Reset();

	// Update the target meshes as needed
	if (CommittedEditState.bFixedBodyType)
	{
		const FMetaHumanIdentityBodyMesh* BodyDefinition = Config ? Config->FindBodyMesh(CommittedEditState.BodyMeshName) : nullptr;
		USkeletalMesh* NewCombinedMesh = BodyDefinition ? BodyDefinition->CombinedMesh.LoadSynchronous() : nullptr;
		// Different catalog bodies can share a combined mesh, so compare the selection name too.
		const bool bFixedBodyContextChanged = LastMaterializedFixedBodyName != CommittedEditState.BodyMeshName
			|| FixedBodyCombinedMesh != NewCombinedMesh;
		FixedBodyCombinedMesh = NewCombinedMesh;
		FixedBodyMesh = BodyDefinition ? BodyDefinition->Mesh.LoadSynchronous() : nullptr;
		if (!FixedBodyCombinedMesh)
		{
			UE_LOGF(LogMetaHumanTechEditTools, Error,
				"ReconcileToCommittedState: committed fixed body '%ls' could not be resolved from identity config '%ls'; "
				"the body target is marked out of sync; the committed selection is retained.",
				*CommittedEditState.BodyMeshName.ToString(), Config ? *Config->GetName() : TEXT("<null>"));
		}
		if (bFixedBodyContextChanged || !FixedBodyCombinedMesh)
		{
			BodyTarget.bSyncedToActiveState = false;
		}
		if (FixedBodyCombinedMesh)
		{
			LastMaterializedFixedBodyName = CommittedEditState.BodyMeshName;
		}
	}

	// Restored DNA always needs host replacement, including A to B; retained unsynced flags also cover DNA to state.
	// Decide both targets before reproduction callbacks can request a rebuild.
	const bool bReplaceFace = CommittedEditState.bHasFaceDNA || !FaceTarget.bSyncedToActiveState
		|| !FaceTarget.Mesh.IsValid() || !FaceTarget.DnaMap.IsValid();
	const bool bReplaceBody = CommittedEditState.bHasBodyDNA || !BodyTarget.bSyncedToActiveState
		|| !BodyTarget.Mesh.IsValid() || !BodyTarget.DnaMap.IsValid();
	FaceTarget.bSyncedToActiveState = !bReplaceFace;
	BodyTarget.bSyncedToActiveState = !bReplaceBody;

	// The face uses restored body state or catalog context, not the attached body target.
	if (!bReplaceBody && IsBodyModelValid())
	{
		ReproduceBody(BodyState->GetVerticesAndVertexNormals(), ELodUpdateOption::All, /*bInUpdateDnaState*/ false);
	}
	if (!bReplaceFace && ReproduceAdaptedFaceIntoTarget(*FaceState))
	{
		OnFaceMeshUpdated.Broadcast(/*bNeedsUpdateComponent*/ false);
	}

	// Notify once if replacement is needed; generation/attachment does not invalidate again.
	// DNA attachments stay unsynced, so do not loop until flags clear.
	if (bReplaceFace || bReplaceBody)
	{
		OnTargetsInvalidated.Broadcast();
	}

	OnBodyStateChanged.Broadcast();
	OnFaceStateChanged.Broadcast();
}

// ============================================================================
// Import, fit, and conform operations.
// ============================================================================

FText UMetaHumanSkeletalMeshEditTool::GetImportErrorText(EImportErrorCode InErrorCode)
{
	// NSLOCTEXT keeps the namespace and keys these strings had in the Conform From Template tool, so existing translations stay valid.
	switch (InErrorCode)
	{
	case EImportErrorCode::Success:
		return FText::GetEmpty();
	case EImportErrorCode::FittingError:
		return NSLOCTEXT("MetaHumanConformFromTemplateInteractiveTool", "ConformFailedFitting", "Failed to conform: the solver could not fit to the template mesh.");
	case EImportErrorCode::InvalidInputData:
		return NSLOCTEXT("MetaHumanConformFromTemplateInteractiveTool", "ConformFailedInvalidInputData", "Failed to conform: the template mesh is not consistent with MetaHuman topology.");
	case EImportErrorCode::InvalidInputBones:
		return NSLOCTEXT("MetaHumanConformFromTemplateInteractiveTool", "ConformFailedInvalidInputBones", "Failed to conform: the template mesh's bones are not consistent with MetaHuman topology.");
	case EImportErrorCode::InvalidHeadMesh:
		return NSLOCTEXT("MetaHumanConformFromTemplateInteractiveTool", "ConformFailedInvalidHeadMesh", "Failed to conform the head: the head template is not consistent with MetaHuman topology.");
	case EImportErrorCode::InvalidPartMesh:
		return NSLOCTEXT("MetaHumanConformFromTemplateInteractiveTool", "ConformFailedInvalidPartMesh", "Failed to conform the head: a part template is not consistent with this character's topology. See the log for which part.");
	case EImportErrorCode::NoHeadMeshPresent:
		return NSLOCTEXT("MetaHumanConformFromTemplateInteractiveTool", "ConformFailedNoHeadMesh", "Failed to conform the head: no usable head geometry was found in the template.");
	case EImportErrorCode::IdentityNotConformed:
		return NSLOCTEXT("MetaHumanConformFromTemplateInteractiveTool", "ConformFailedIdentityNotConformed", "Failed to conform: the source identity has not been conformed.");
	case EImportErrorCode::CombinedBodyCannotBeImportedAsWholeRig:
		return NSLOCTEXT("MetaHumanConformFromTemplateInteractiveTool", "ConformFailedCombinedBody", "Failed to conform: a combined head and body template cannot be imported as a whole rig.");
	default:
		return NSLOCTEXT("MetaHumanConformFromTemplateInteractiveTool", "ConformFailedGeneral", "Failed to conform to the template mesh. See the Output Log for details.");
	}
}

UMetaHumanSkeletalMeshEditTool::EImportErrorCode UMetaHumanSkeletalMeshEditTool::ConformHeadFromTemplate(const FConformTemplateMeshes& InTemplateMeshes, const FImportFromTemplateParams& InImportParams)
{
	// Validate the template before requesting conforming data; failures leave live face state unchanged.
	if (!IsValid(InTemplateMeshes.TemplateMesh))
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error, "ConformHeadFromTemplate called with an invalid template mesh");
		return EImportErrorCode::InvalidHeadMesh;
	}

	TMap<FName, TArray<FVector3f>> ConformalVertices;
	const EImportErrorCode ErrorCode = GetDataForConforming(InTemplateMeshes, InImportParams, ConformalVertices);
	if (ErrorCode != EImportErrorCode::Success)
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error, "Selected asset must be a SkelMesh or Static Mesh consistent with MetaHuman topology to be imported");
		return ErrorCode;
	}

	const FFitToTargetOptions FitToTargetOptions{ InImportParams.AlignmentOptions, /*bDisableHighFrequencyDelta*/ true };
	if (!ConformHead(ConformalVertices, FitToTargetOptions))
	{
		return EImportErrorCode::FittingError;
	}

	return EImportErrorCode::Success;
}

bool UMetaHumanSkeletalMeshEditTool::ConformHead(const TMap<FName, TArray<FVector3f>>& InTargetVertices, const FFitToTargetOptions& InFitToTargetOptions)
{
	if (!IdentityModels.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"ConformHead: the tool has no identity models; it is uninitialized or has been shut down");
		return false;
	}

	// The head carries the shape every other part is fit relative to.
	if (!InTargetVertices.Contains(UE::MetaHuman::Private::HeadFitPartNames::Head))
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error, "ConformHead: the target vertices must contain a head mesh entry");
		return false;
	}

	// Applied only on success; the caller commits.
	TSharedPtr<FFaceState> Conformed = UE::MetaHuman::StateOps::FitFaceToTargetVertices(*FaceState, *IdentityModels, InTargetVertices, InFitToTargetOptions);
	if (!Conformed)
	{
		return false;
	}

	// Same two-step as FitToFaceDna: ResetNeckRegion clears the neck the fit solved, which AdaptNeck cannot
	// reach, then the face-from-body pass refits it to this character's body.
	const bool bAdaptNeck = NeckAdaptParams.IsSet();
	if (bAdaptNeck)
	{
		Conformed->ResetNeckRegion();
	}

	ApplyFaceState(Conformed.ToSharedRef());

	if (bAdaptNeck)
	{
		UpdateFaceFromBody(ELodUpdateOption::All, /*bInUpdateNeutral*/ true);
		OnFaceStateChanged.Broadcast();   // second face mutation of this composition (neck refit)
	}

	return true;
}

bool UMetaHumanSkeletalMeshEditTool::FitToFaceDna(TSharedRef<IDNAReader> InFaceDna, const FFitToTargetOptions& InFitToTargetOptions)
{
	// Neck adaptation resets the fitted neck region; a subsequent face-from-body pass refits it.
	const bool bAdaptNeck = NeckAdaptParams.IsSet();

	TSharedPtr<FFaceState> Fitted = UE::MetaHuman::StateOps::FitFaceToDna(*FaceState, InFaceDna, InFitToTargetOptions, /*bInResetNeckRegion*/ bAdaptNeck);
	if (!Fitted)
	{
		return false;
	}

	ApplyFaceState(Fitted.ToSharedRef());

	if (bAdaptNeck)
	{
		UpdateFaceFromBody(ELodUpdateOption::All, /*bInUpdateNeutral*/ true);
		OnFaceStateChanged.Broadcast();   // second face mutation of this composition (neck refit)
	}

	return true;
}

bool UMetaHumanSkeletalMeshEditTool::ConformBody(const TArray<FVector3f>& InVertices, const TArray<FVector3f>& InJointRotations, bool bInRepose, bool bInEstimateJointsFromMesh)
{
	// This drives the solver directly on a state that is a check()-on-evaluate placeholder when there is none.
	if (!ensureMsgf(IsBodyModelValid(), TEXT("ConformBody requires a body model; this character has a fixed body mesh")))
	{
		return false;
	}

	// Applied only on success; the caller commits.
	TSharedPtr<FBodyState> Conformed = UE::MetaHuman::StateOps::ConformBodyState(*BodyState, InVertices, InJointRotations, bInRepose, bInEstimateJointsFromMesh);
	if (!Conformed)
	{
		return false;
	}

	// Unposed before applying, and applied only when the body mesh is state-driven.
	Conformed->SetEvaluatePose(false);
	ApplyBodyStateIfMeshDriven(*Conformed, EBodyMeshUpdateMode::Full);
	return true;
}

bool UMetaHumanSkeletalMeshEditTool::SetBodyJoints(const TArray<FVector3f>& InTranslations, const TArray<FVector3f>& InRotations, bool bInImportHelperJoints)
{
	if (!ensureMsgf(IsBodyModelValid(), TEXT("SetBodyJoints requires a body model; this character has a fixed body mesh")))
	{
		return false;
	}

	// Built from the live body, so a prior conform in the same action is carried forward.
	TSharedPtr<FBodyState> WithJoints = UE::MetaHuman::StateOps::SetBodyJointsState(*BodyState, InTranslations, InRotations, bInImportHelperJoints);
	if (!WithJoints)
	{
		return false;
	}

	WithJoints->SetEvaluatePose(false);
	ApplyBodyStateIfMeshDriven(*WithJoints, EBodyMeshUpdateMode::Full);
	return true;
}

bool UMetaHumanSkeletalMeshEditTool::SetBodyMesh(const TArray<FVector3f>& InVertices, bool bInRepositionHelperJoints)
{
	if (!ensureMsgf(IsBodyModelValid(), TEXT("SetBodyMesh requires a body model; this character has a fixed body mesh")))
	{
		return false;
	}

	// Applied only on success; the caller commits.
	TSharedPtr<FBodyState> WithMesh = UE::MetaHuman::StateOps::SetBodyMeshState(*BodyState, InVertices, bInRepositionHelperJoints);
	if (!WithMesh)
	{
		return false;
	}

	WithMesh->SetEvaluatePose(false);
	ApplyBodyStateIfMeshDriven(*WithMesh, EBodyMeshUpdateMode::Full);
	return true;
}

// ============================================================================
// Template conform facade.
//
// Wraps the operations above for callers that hold no identity models. Body steps are gated on
// IsBodyModelValid() here, and none of these commit.
// ============================================================================

UMetaHumanSkeletalMeshEditTool::EImportErrorCode UMetaHumanSkeletalMeshEditTool::GatherBodyVerticesForConforming(const FConformFromTemplateParams& InParams, TArray<FVector3f>& OutVertices)
{
	UDNA* BodyDna = Cast<UDNA>(InParams.BodyMesh);
	UDNA* HeadDna = Cast<UDNA>(InParams.HeadMesh);
	TSharedPtr<IDNAReader> BodyDnaReader = BodyDna ? BodyDna->GetDNAReader() : nullptr;
	TSharedPtr<IDNAReader> HeadDnaReader = HeadDna ? HeadDna->GetDNAReader() : nullptr;

	if (BodyDna)
	{
		if (!BodyDnaReader.IsValid())
		{
			return EImportErrorCode::InvalidInputData;
		}

		if (HeadDna && !HeadDnaReader.IsValid())
		{
			return EImportErrorCode::InvalidHeadMesh;
		}

		// A DNA head scatters through the DNA reader path; anything else is combined afterwards.
		const EImportErrorCode BodyExtractStatus = GetMeshForBodyConforming(
			BodyDnaReader.ToSharedRef(),
			HeadDna ? HeadDnaReader : nullptr,
			OutVertices);

		if (BodyExtractStatus == EImportErrorCode::Success && !HeadDna && InParams.HeadMesh)
		{
			// Mesh head on a DNA body: the body-conform head slice (archetype mesh 0 / UV-matched),
			// not GetDataForConforming, which is the face-fit part map.
			TArray<FVector3f> HeadVertices;
			const EImportErrorCode HeadExtractStatus = UE::MetaHuman::MeshOps::GetHeadVerticesForBodyConformingFromMesh(
				*IdentityModels, InParams.HeadMesh, InParams.bMatchVerticesByUVs, HeadVertices);
			if (HeadExtractStatus != EImportErrorCode::Success)
			{
				return HeadExtractStatus;
			}

			return UE::MetaHuman::StateOps::CombineHeadAndBodyVerticesForConforming(*IdentityModels, HeadVertices, OutVertices);
		}

		return BodyExtractStatus;
	}

	// Mesh body. A DNA head is scattered from its reader; a mesh head stays on the mesh pair path.
	UObject* HeadForBodyPass = HeadDna ? nullptr : InParams.HeadMesh;
	const EImportErrorCode MeshExtractStatus = GetMeshForBodyConforming(InParams.BodyMesh, HeadForBodyPass, InParams.bMatchVerticesByUVs, OutVertices);

	if (MeshExtractStatus == EImportErrorCode::Success && HeadDna)
	{
		if (!HeadDnaReader.IsValid())
		{
			return EImportErrorCode::InvalidHeadMesh;
		}

		// DNA head on a mesh body: scatter the body-conform head slice (archetype mesh 0), not the face-fit part map.
		TArray<FVector3f> HeadVertices;
		const EImportErrorCode HeadExtractStatus = UE::MetaHuman::StateOps::GetHeadVerticesForBodyConformingFromDna(
			*IdentityModels, HeadDnaReader.ToSharedRef(), HeadVertices);
		if (HeadExtractStatus != EImportErrorCode::Success)
		{
			return HeadExtractStatus;
		}

		return UE::MetaHuman::StateOps::CombineHeadAndBodyVerticesForConforming(*IdentityModels, HeadVertices, OutVertices);
	}

	return MeshExtractStatus;
}

UMetaHumanSkeletalMeshEditTool::FConformFromTemplateResult UMetaHumanSkeletalMeshEditTool::ConformFromTemplate(const FConformFromTemplateParams& InParams)
{
	FConformFromTemplateResult Result;

	// Nothing selected is nothing to do, not an error: reporting it is the caller's call.
	if (!InParams.HeadMesh && !InParams.BodyMesh)
	{
		return Result;
	}

	if (!IdentityModels.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error, "ConformFromTemplate: the tool has no identity models; it is uninitialized or has been shut down");
		Result.HeadStatus = EImportErrorCode::GeneralError;
		Result.BodyStatus = EImportErrorCode::GeneralError;
		Result.bHeadAttempted = InParams.HeadMesh != nullptr;
		Result.bBodyAttempted = InParams.BodyMesh != nullptr;
		return Result;
	}

	// A fixed-body character is skipped rather than failed: there is no body state to conform.
	const bool bRunBodyPass = InParams.BodyMesh && !InParams.bIsolateHeadFromBody && IsBodyModelValid();

	UDNA* BodyDna = Cast<UDNA>(InParams.BodyMesh);
	UDNA* HeadDna = Cast<UDNA>(InParams.HeadMesh);
	TSharedPtr<IDNAReader> BodyDnaReader = BodyDna ? BodyDna->GetDNAReader() : nullptr;
	TSharedPtr<IDNAReader> HeadDnaReader = HeadDna ? HeadDna->GetDNAReader() : nullptr;

	if (bRunBodyPass)
	{
		Result.bBodyAttempted = true;

		TArray<FVector3f> BodyVertices;
		Result.BodyStatus = GatherBodyVerticesForConforming(InParams, BodyVertices);

		// Left empty for a static-mesh body: the conform solves the skeleton from the vertices alone.
		TArray<FVector3f> JointRotations;
		if (Result.BodyStatus == EImportErrorCode::Success)
		{
			if (BodyDna)
			{
				TArray<FVector3f> JointTranslations;
				Result.BodyStatus = GetJointsForBodyConforming(BodyDnaReader.ToSharedRef(), JointTranslations, JointRotations);
			}
			else if (USkeletalMesh* BodySkeletalMesh = Cast<USkeletalMesh>(InParams.BodyMesh))
			{
				TArray<FVector3f> JointTranslations;
				Result.BodyStatus = GetJointsForBodyConforming(BodySkeletalMesh, JointTranslations, JointRotations);
			}
		}

		if (Result.BodyStatus == EImportErrorCode::Success)
		{
			if (ConformBody(BodyVertices, JointRotations, InParams.bTargetIsInMetaHumanAPose, InParams.bEstimateJointsFromMesh))
			{
				Result.bAnyChangeApplied = true;
			}
			else
			{
				Result.BodyStatus = EImportErrorCode::FittingError;
			}
		}
	}

	if (InParams.HeadMesh)
	{
		Result.bHeadAttempted = true;

		if (HeadDna)
		{
			if (!HeadDnaReader.IsValid())
			{
				Result.HeadStatus = EImportErrorCode::InvalidHeadMesh;
			}
			else
			{
				// DNA heads follow the same vertex path as meshes; DNA has no UV matching to apply.
				TMap<FName, TArray<FVector3f>> HeadPartVertices;
				Result.HeadStatus = GetMeshForHeadConformingFromDna(HeadDnaReader.ToSharedRef(), InParams.PartsToFit, HeadPartVertices);
				if (Result.HeadStatus == EImportErrorCode::Success)
				{
					const FFitToTargetOptions FitToTargetOptions{ InParams.AlignmentOptions, /*bDisableHighFrequencyDelta*/ true };
					if (!ConformHead(HeadPartVertices, FitToTargetOptions))
					{
						Result.HeadStatus = EImportErrorCode::FittingError;
					}
					else
					{
						Result.bAnyChangeApplied = true;
					}
				}
			}
		}
		else
		{
			FImportFromTemplateParams ImportParams;
			ImportParams.bMatchVerticesByUVs = InParams.bMatchVerticesByUVs;
			ImportParams.PartsToFit = InParams.PartsToFit;
			ImportParams.AlignmentOptions = InParams.AlignmentOptions;

			// A skeletal head carries its own part sections, so separate templates are dropped.
			const bool bHeadIsStaticMesh = Cast<UStaticMesh>(InParams.HeadMesh) != nullptr;

			FConformTemplateMeshes TemplateMeshes{ InParams.HeadMesh };
			if (bHeadIsStaticMesh)
			{
				TemplateMeshes.PartMeshes = InParams.PartMeshes;
			}

			Result.HeadStatus = ConformHeadFromTemplate(TemplateMeshes, ImportParams);
			if (Result.HeadStatus == EImportErrorCode::Success)
			{
				Result.bAnyChangeApplied = true;
			}
		}
	}

	return Result;
}

UMetaHumanSkeletalMeshEditTool::EImportErrorCode UMetaHumanSkeletalMeshEditTool::ImportBodyMeshFromTemplate(const FConformFromTemplateParams& InParams)
{
	// Caller inputs before tool state, so a bad selection is not masked by a general failure.
	// A DNA body with no readable reader is the same problem.
	if (!InParams.BodyMesh)
	{
		return EImportErrorCode::InvalidInputData;
	}

	if (UDNA* BodyDna = Cast<UDNA>(InParams.BodyMesh))
	{
		if (!BodyDna->GetDNAReader().IsValid())
		{
			return EImportErrorCode::InvalidInputData;
		}
	}

	// Checked first: IsBodyModelValid also fails for an uninitialized tool.
	if (!IdentityModels.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error, "ImportBodyMeshFromTemplate: the tool has no identity models; it is uninitialized or has been shut down");
		return EImportErrorCode::GeneralError;
	}

	// Refused rather than skipped, unlike ConformFromTemplate's body pass: this action is body-only.
	if (!IsBodyModelValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error, "ImportBodyMeshFromTemplate: this character has a fixed body mesh, so there is no body state to import into");
		return EImportErrorCode::GeneralError;
	}

	// The head template shapes the neck region of the gathered body vertices. Null is supported.
	TArray<FVector3f> BodyVertices;
	const EImportErrorCode ErrorCode = GatherBodyVerticesForConforming(InParams, BodyVertices);
	if (ErrorCode != EImportErrorCode::Success)
	{
		return ErrorCode;
	}

	if (!SetBodyMesh(BodyVertices, InParams.bAutoRigHelperJoints))
	{
		return EImportErrorCode::FittingError;
	}

	return EImportErrorCode::Success;
}

UMetaHumanSkeletalMeshEditTool::EImportErrorCode UMetaHumanSkeletalMeshEditTool::ImportBodyJointsFromTemplate(const FConformFromTemplateParams& InParams)
{
	// A static-mesh template has no skeleton to read joints from, so this is an input problem.
	USkeletalMesh* BodySkeletalMesh = Cast<USkeletalMesh>(InParams.BodyMesh);
	UDNA* BodyDna = Cast<UDNA>(InParams.BodyMesh);
	TSharedPtr<IDNAReader> BodyDnaReader = BodyDna ? BodyDna->GetDNAReader() : nullptr;
	if (!BodySkeletalMesh && !BodyDnaReader.IsValid())
	{
		return EImportErrorCode::InvalidInputData;
	}

	// Checked first: IsBodyModelValid also fails for an uninitialized tool.
	if (!IdentityModels.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error, "ImportBodyJointsFromTemplate: the tool has no identity models; it is uninitialized or has been shut down");
		return EImportErrorCode::GeneralError;
	}

	if (!IsBodyModelValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error, "ImportBodyJointsFromTemplate: this character has a fixed body mesh, so there are no body joints to import into");
		return EImportErrorCode::GeneralError;
	}

	TArray<FVector3f> JointTranslations;
	TArray<FVector3f> JointRotations;
	const EImportErrorCode ErrorCode = BodyDna
		? GetJointsForBodyConforming(BodyDnaReader.ToSharedRef(), JointTranslations, JointRotations)
		: GetJointsForBodyConforming(BodySkeletalMesh, JointTranslations, JointRotations);
	if (ErrorCode != EImportErrorCode::Success)
	{
		return ErrorCode;
	}

	if (!SetBodyJoints(JointTranslations, JointRotations, InParams.bImportHelperJoints))
	{
		return EImportErrorCode::InvalidInputBones;
	}

	return EImportErrorCode::Success;
}

bool UMetaHumanSkeletalMeshEditTool::ParametricFitToDnaBody(const FEditState& InEditState)
{
	if (!ensureMsgf(IsBodyModelValid(), TEXT("ParametricFitToDnaBody requires a body model; this character has a fixed body mesh")))
	{
		return false;
	}

	if (!InEditState.bHasBodyDNA)
	{
		return false;
	}

	TArray<uint8> DNABuffer = InEditState.BodyDNABuffer;
	TSharedPtr<IDNAReader> BodyDnaReader = ReadDNAFromBuffer(&DNABuffer, EDNADataLayer::All);
	if (!BodyDnaReader.IsValid())
	{
		return false;
	}

	TSharedPtr<IDNAReader> HeadDna;
	if (InEditState.bHasFaceDNA)
	{
		TArray<uint8> DNAFaceBuffer = InEditState.FaceDNABuffer;
		HeadDna = ReadDNAFromBuffer(&DNAFaceBuffer, EDNADataLayer::All);
	}

	TArray<FVector3f> Vertices;
	if (GetMeshForBodyConforming(BodyDnaReader.ToSharedRef(), HeadDna, Vertices) != EImportErrorCode::Success)
	{
		return false;
	}

	TArray<FVector3f> JointTranslations;
	TArray<FVector3f> JointRotations;
	if (GetJointsForBodyConforming(BodyDnaReader.ToSharedRef(), JointTranslations, JointRotations) != EImportErrorCode::Success)
	{
		return false;
	}

	TSharedPtr<FBodyState> Conformed = UE::MetaHuman::StateOps::ConformBodyState(*BodyState, Vertices, JointRotations, /*bInRepose*/ true, /*bInEstimateJointsFromMesh*/ false);
	if (!Conformed)
	{
		return false;
	}

	// Preserve the conform result while applying the imported helper joints.
	TSharedPtr<FBodyState> WithJoints = UE::MetaHuman::StateOps::SetBodyJointsState(*Conformed, JointTranslations, JointRotations, /*bInImportHelperJoints*/ true);
	TSharedPtr<FBodyState> Result = WithJoints ? WithJoints : Conformed;

	Result->SetMetaHumanBodyType(EMetaHumanBodyType::BlendableBody);
	Result->SetEvaluatePose(false);
	ApplyBodyStateIfMeshDriven(*Result, EBodyMeshUpdateMode::Full);
	return true;
}

bool UMetaHumanSkeletalMeshEditTool::FitToBodyDna(TSharedRef<IDNAReader> InBodyDna, EMetaHumanCharacterBodyFitOptions InBodyFitOptions)
{
	if (!ensureMsgf(IsBodyModelValid(), TEXT("FitToBodyDna requires a body model; this character has a fixed body mesh")))
	{
		return false;
	}

	// Fit a candidate body state, then install its copy through the normal reproduction path.
	TSharedPtr<FBodyState> Fitted = UE::MetaHuman::StateOps::FitBodyToDna(*BodyState, InBodyDna, InBodyFitOptions);
	if (!Fitted)
	{
		return false;
	}

	TArray<FTransform> Unused;
	ApplyBodyState(*Fitted, EBodyMeshUpdateMode::Full, /*bInEvaluateBodyPose*/ false, Unused);
	return true;
}

bool UMetaHumanSkeletalMeshEditTool::SetToTargetPosedState(const FSharedBuffer& InPosedBodyStateBuffer)
{
	if (!ensureMsgf(IsBodyModelValid(), TEXT("SetToTargetPosedState requires a body model; this character has a fixed body mesh")))
	{
		return false;
	}

	// Deserialize the posed input, fit the face from its vertices, then install an unposed body copy.
	TSharedPtr<FBodyState> Posed = UE::MetaHuman::StateOps::DeserializePosedBodyState(*BodyState, InPosedBodyStateBuffer);
	if (!Posed)
	{
		return false;
	}

	const FMetaHumanRigEvaluatedState PosedEval = Posed->GetVerticesAndVertexNormals();

	if (TSharedPtr<FFaceState> FittedFace = UE::MetaHuman::StateOps::FitFaceFromBodyVertices(*FaceState, PosedEval.Vertices))
	{
		ApplyFaceState(FittedFace.ToSharedRef());
	}

	TArray<FTransform> Unused;
	ApplyBodyState(*Posed, EBodyMeshUpdateMode::Minimal, /*bInEvaluateBodyPose*/ false, Unused);
	return true;
}

UMetaHumanSkeletalMeshEditTool::EImportErrorCode UMetaHumanSkeletalMeshEditTool::GetDataForConforming(const FConformTemplateMeshes& InTemplateMeshes, const FImportFromTemplateParams& InImportParams, TMap<FName, TArray<FVector3f>>& OutVertices) const
{
	if (!IdentityModels.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"GetDataForConforming: the tool has no identity models; it is uninitialized or has been shut down");
		return EImportErrorCode::GeneralError;
	}

	return UE::MetaHuman::MeshOps::GetDataForConforming(*IdentityModels, InTemplateMeshes, InImportParams, OutVertices);
}

UMetaHumanSkeletalMeshEditTool::EImportErrorCode UMetaHumanSkeletalMeshEditTool::GetMeshForBodyConforming(TSharedRef<IDNAReader> InBodyDna, TSharedPtr<IDNAReader> InHeadDna, TArray<FVector3f>& OutVertices) const
{
	if (!IdentityModels.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"GetMeshForBodyConforming(DNA): the tool has no identity models; it is uninitialized or has been shut down");
		return EImportErrorCode::GeneralError;
	}

	return UE::MetaHuman::StateOps::GetMeshForBodyConformingFromDna(*IdentityModels, InBodyDna, InHeadDna, OutVertices);
}

UMetaHumanSkeletalMeshEditTool::EImportErrorCode UMetaHumanSkeletalMeshEditTool::GetMeshForHeadConformingFromDna(TSharedRef<IDNAReader> InHeadDna, const TSet<FName>& InPartsToFit, TMap<FName, TArray<FVector3f>>& OutVertices) const
{
	if (!IdentityModels.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"GetMeshForHeadConformingFromDna: the tool has no identity models; it is uninitialized or has been shut down");
		return EImportErrorCode::GeneralError;
	}

	return UE::MetaHuman::StateOps::GetMeshForHeadConformingFromDna(*IdentityModels, InHeadDna, InPartsToFit, OutVertices);
}

UMetaHumanSkeletalMeshEditTool::EImportErrorCode UMetaHumanSkeletalMeshEditTool::GetMeshForBodyConforming(UObject* InBodyTemplateMesh, UObject* InHeadTemplateMesh, bool bInMatchVerticesByUVs, TArray<FVector3f>& OutVertices) const
{
	if (!IdentityModels.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"GetMeshForBodyConforming(meshes): the tool has no identity models; it is uninitialized or has been shut down");
		return EImportErrorCode::GeneralError;
	}

	return UE::MetaHuman::MeshOps::GetMeshForBodyConformingFromMeshes(*IdentityModels, InBodyTemplateMesh, InHeadTemplateMesh, bInMatchVerticesByUVs, OutVertices);
}

UMetaHumanSkeletalMeshEditTool::EImportErrorCode UMetaHumanSkeletalMeshEditTool::GetMeshForBodyConforming(UObject* InBodyTemplateMesh, UObject* InHeadTemplateMesh, bool bInMatchVerticesByUVs, TArray<FVector>& OutVertices) const
{
	TArray<FVector3f> Vertices;
	const EImportErrorCode ErrorCode = GetMeshForBodyConforming(InBodyTemplateMesh, InHeadTemplateMesh, bInMatchVerticesByUVs, Vertices);
	OutVertices.Reset();
	OutVertices.Reserve(Vertices.Num());
	for (const FVector3f& V : Vertices)
	{
		OutVertices.Add(FVector(V));
	}
	return ErrorCode;
}

UMetaHumanSkeletalMeshEditTool::EImportErrorCode UMetaHumanSkeletalMeshEditTool::GetJointsForBodyConforming(TSharedRef<IDNAReader> InBodyDna, TArray<FVector3f>& OutJointWorldTranslations, TArray<FVector3f>& OutJointRotations) const
{
	if (!IdentityModels.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"GetJointsForBodyConforming(DNA): the tool has no identity models; it is uninitialized or has been shut down");
		return EImportErrorCode::GeneralError;
	}

	return UE::MetaHuman::StateOps::GetJointsForBodyConformingFromDna(*IdentityModels, InBodyDna, OutJointWorldTranslations, OutJointRotations);
}

UMetaHumanSkeletalMeshEditTool::EImportErrorCode UMetaHumanSkeletalMeshEditTool::GetJointsForBodyConforming(USkeletalMesh* InSkelMesh, TArray<FVector3f>& OutJointWorldTranslations, TArray<FVector3f>& OutJointRotations) const
{
	if (!IdentityModels.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"GetJointsForBodyConforming(mesh): the tool has no identity models; it is uninitialized or has been shut down");
		return EImportErrorCode::GeneralError;
	}

	return UE::MetaHuman::MeshOps::GetJointsForBodyConformingFromMesh(*IdentityModels, InSkelMesh, OutJointWorldTranslations, OutJointRotations);
}

UMetaHumanSkeletalMeshEditTool::EImportErrorCode UMetaHumanSkeletalMeshEditTool::GetJointsForBodyConforming(USkeletalMesh* InSkelMesh, TArray<FVector>& OutJointWorldTranslations, TArray<FVector>& OutJointRotations) const
{
	TArray<FVector3f> JointTranslations, JointRotations;
	const EImportErrorCode ErrorCode = GetJointsForBodyConforming(InSkelMesh, JointTranslations, JointRotations);
	OutJointWorldTranslations.Reset();
	OutJointWorldTranslations.Reserve(JointTranslations.Num());
	for (const FVector3f& V : JointTranslations)
	{
		OutJointWorldTranslations.Add(FVector(V));
	}
	OutJointRotations.Reset();
	OutJointRotations.Reserve(JointRotations.Num());
	for (const FVector3f& V : JointRotations) { OutJointRotations.Add(FVector(V)); }
	return ErrorCode;
}

// ============================================================================
// DNA
// ============================================================================

TSharedPtr<IDNAReader> UMetaHumanSkeletalMeshEditTool::AlignFaceDnaWithBody(const FIdentityModels& InIdentityModels, TSharedPtr<IDNAReader> InFaceDna, TSharedPtr<IDNAReader> InBodyDna, TSharedPtr<IDNAReader> InFaceMeshReferenceDna, bool bInUpdateDescendantFaceJoints) const
{
	return UE::MetaHuman::StateOps::AlignFaceDnaWithBody(InIdentityModels, InFaceMeshReferenceDna, *BodyState, *FaceState, InFaceDna, InBodyDna, bInUpdateDescendantFaceJoints);
}

TSharedPtr<IDNAReader> UMetaHumanSkeletalMeshEditTool::GetFaceDNAFromState(TSharedPtr<IDNAReader> InBaseDna) const
{
	return UE::MetaHuman::StateOps::FaceStateToDna(*FaceState, InBaseDna);
}

TSharedPtr<IDNAReader> UMetaHumanSkeletalMeshEditTool::GetBodyDnaFromCurrentState(TSharedPtr<IDNAReader> InBaseDna) const
{
	if (!ensureMsgf(IsBodyModelValid(), TEXT("GetBodyDnaFromCurrentState requires a body model; this character has a fixed body mesh")))
	{
		return nullptr;
	}

	return UE::MetaHuman::StateOps::BodyStateToDna(*BodyState, InBaseDna);
}

TSharedPtr<IDNAReader> UMetaHumanSkeletalMeshEditTool::GetFaceDna() const
{
	// Parsed on demand: DNA lives only in the committed buffers; the tool holds no live readers.
	if (!CommittedEditState.bHasFaceDNA)
	{
		return nullptr;
	}
	TArray<uint8> FaceDnaBuffer = CommittedEditState.FaceDNABuffer;
	return ReadDNAFromBuffer(&FaceDnaBuffer, EDNADataLayer::All);
}

TSharedPtr<IDNAReader> UMetaHumanSkeletalMeshEditTool::GetBodyDna() const
{
	// Parsed on demand: DNA lives only in the committed buffers; the tool holds no live readers.
	if (!CommittedEditState.bHasBodyDNA)
	{
		return nullptr;
	}
	TArray<uint8> BodyDnaBuffer = CommittedEditState.BodyDNABuffer;
	return ReadDNAFromBuffer(&BodyDnaBuffer, EDNADataLayer::All);
}

bool UMetaHumanSkeletalMeshEditTool::CommitFaceDna(TSharedRef<IDNAReader> InFaceDna, bool bInUpdateDescendentFaceJoints)
{
	if (bSuppressCommit)
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning, "CommitFaceDna called when commits are suppressed.");
		return false;
	}

	// Face DNA alignment requires a valid parametric body model.
	if (CommittedEditState.bFixedBodyType || !IsBodyModelValid())
	{
		return false;
	}

	// Reject archetype incompatibility here; AlignFaceDnaWithBody returns incompatible input unchanged instead of failing.
	if (!IdentityModels.IsValid() || !IdentityModels->FaceArchetypeDna.IsValid()
		|| !FMetaHumanSkeletalMeshUtils::CheckDNACompatibility(IdentityModels->FaceArchetypeDna.Get(), &InFaceDna.Get()))
	{
		return false;
	}

	// Merge against parsed committed body DNA, or live body state over the archetype when no DNA is committed.
	// Reject unreadable committed DNA rather than use a body that generation would override.
	TSharedPtr<IDNAReader> BodyDnaForMerge;
	if (CommittedEditState.bHasBodyDNA)
	{
		TArray<uint8> CommittedBodyDnaBuffer = CommittedEditState.BodyDNABuffer;
		BodyDnaForMerge = ReadDNAFromBuffer(&CommittedBodyDnaBuffer, EDNADataLayer::All);
	}
	else if (IdentityModels->BodyArchetypeDna.IsValid())
	{
		BodyDnaForMerge = UE::MetaHuman::StateOps::BodyStateToDna(*BodyState, IdentityModels->BodyArchetypeDna);
	}

	// Align newly committed face DNA here; later body edits do not refresh it, so callers own DNA freshness.
	// Reject null or unchanged results: unchanged input means incompatible face/reference DNA or invalid body DNA.
	TSharedPtr<IDNAReader> MergedFaceDna = UE::MetaHuman::StateOps::AlignFaceDnaWithBody(
		*IdentityModels, IdentityModels->FaceArchetypeDna, *BodyState, *FaceState,
		InFaceDna.ToSharedPtr(), BodyDnaForMerge, bInUpdateDescendentFaceJoints);
	if (!MergedFaceDna.IsValid() || MergedFaceDna == InFaceDna.ToSharedPtr())
	{
		return false;
	}

	TArray<uint8> FaceDnaBuffer;
	SaveDNAToBuffer(MergedFaceDna.Get(), EDNADataLayer::All, FaceDnaBuffer);
	const FText Label = TransactionSessionName.IsEmptyOrWhitespace() ? LOCTEXT("CommitFaceDna", "Import MetaHuman Face DNA") : TransactionSessionName;
	FScopedTransaction Transaction(Label);
	Modify();
	CommittedEditState.FaceDNABuffer = MoveTemp(FaceDnaBuffer);
	CommittedEditState.bHasFaceDNA = true;
	// Neither a DNA build nor a joints-only patch is synchronized to the solver state.
	FaceTarget.bSyncedToActiveState = false;
	NotifyCommitted();

	return true;
}

TSharedPtr<IDNAReader> UMetaHumanSkeletalMeshEditTool::MakeFixedBodyFaceDna(TSharedRef<IDNAReader> InFaceDna) const
{
	// The neck weights come from the selected body's combined mesh, which only fixed bodies have.
	if (!CommittedEditState.bFixedBodyType || !NeckAdaptParams.IsSet() || !NeckAdaptParams->CombinedArchetypeDna.IsValid() || !FixedBodyCombinedMesh)
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning, "MakeFixedBodyFaceDna: tool '%ls' has no fixed body with a combined mesh", *ToolName.ToString());
		return nullptr;
	}

	if (!IdentityModels.IsValid() || !IdentityModels->FaceArchetypeDna.IsValid()
		|| !FMetaHumanSkeletalMeshUtils::CheckDNACompatibility(IdentityModels->FaceArchetypeDna.Get(), &InFaceDna.Get()))
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning, "MakeFixedBodyFaceDna: the face DNA is not compatible with the face archetype of tool '%ls'", *ToolName.ToString());
		return nullptr;
	}

	// Joints are not copied from the body: a fixed-body face DNA is expected to carry the body-aligned bind pose already
	// (an autorig with bKeepBodyJoints), and moving joints here would leave its expressions out of line.
	return UE::MetaHuman::MeshOps::UpdateFaceDnaSkinWeightsFromCombinedMesh(
		*IdentityModels, FixedBodyCombinedMesh, NeckAdaptParams->CombinedArchetypeDna.ToSharedRef(), *FaceState, InFaceDna);
}

bool UMetaHumanSkeletalMeshEditTool::IsAutoriggingAvailable()
{
	return FMetaHumanCharacterIdentity::IsAutoriggingAvailable();
}

void UMetaHumanSkeletalMeshEditTool::CacheMissingAutorigDataFiles(FName InToolName)
{
	// Logged once here because these causes do not change while the tool lives; CanAutorig stays silent.
	if (!IsAutoriggingAvailable())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Display, "Tool '%ls': this build does not include autorigging; Autorig is unavailable.", *InToolName.ToString());
		return;
	}

	// The files MetaHumanCreatorAPI::LoadAutorigging requires; hf_database_description.json is optional.
	static const TCHAR* const RequiredFiles[] = {
		TEXT("uemhc_rig_calibration_data.json"),
		TEXT("autorigging_configuration.json"),
		TEXT("refinement_template.json"),
	};

	if (Config->FaceIdentityModel)
	{
		const TSharedRef<IMetaHumanResourceArchive> Archive = Config->FaceIdentityModel->CreateArchive();
		for (const TCHAR* File : RequiredFiles)
		{
			if (Archive->GetFileSize(File) < 0)
			{
				MissingAutorigDataFiles.Add(File);
			}
		}
	}
	else
	{
		MissingAutorigDataFiles.Append(RequiredFiles);
	}

	if (!MissingAutorigDataFiles.IsEmpty())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning, "Tool '%ls': the face identity model of config '%ls' is missing autorig data (%ls); Autorig is unavailable.",
			*InToolName.ToString(), *Config->GetName(), *FString::Join(MissingAutorigDataFiles, TEXT(", ")));
	}
}

bool UMetaHumanSkeletalMeshEditTool::CanAutorig(FText& OutReason) const
{
	auto Fail = [&OutReason](const FText& InReason)
	{
		OutReason = InReason;
		return false;
	};

	if (!IsAutoriggingAvailable())
	{
		return Fail(LOCTEXT("AutorigNotInBuild", "This build does not include autorigging."));
	}

	if (!IdentityModels.IsValid() || !IdentityModels->Face.IsValid())
	{
		return Fail(LOCTEXT("AutorigNoFaceModel", "The face identity model is not loaded."));
	}

	if (CommittedEditState.bHasFaceDNA)
	{
		return Fail(LOCTEXT("AutorigAlreadyRigged", "The face is already rigged. Remove the rig first."));
	}

	if (IsInteracting())
	{
		return Fail(LOCTEXT("AutorigWhileSculpting", "The face is being sculpted; try again when the drag ends."));
	}

	// The rig's neck weights come from the selected body's combined mesh, which only fixed bodies have.
	if (!CommittedEditState.bFixedBodyType || !NeckAdaptParams.IsSet() || !NeckAdaptParams->CombinedArchetypeDna.IsValid() || !FixedBodyCombinedMesh)
	{
		return Fail(LOCTEXT("AutorigNoFixedBody", "Autorig needs a fixed body with a combined mesh."));
	}

	if (!MissingAutorigDataFiles.IsEmpty())
	{
		return Fail(FText::Format(LOCTEXT("AutorigMissingData", "The face identity model is missing autorig data: {0}."), FText::FromString(FString::Join(MissingAutorigDataFiles, TEXT(", ")))));
	}

	return true;
}

bool UMetaHumanSkeletalMeshEditTool::Autorig(const FMetaHumanRigOptions& InOptions, FText* OutError)
{
	auto Fail = [OutError](const FText& InError)
	{
		if (OutError)
		{
			*OutError = InError;
		}
		return false;
	};

	FText Reason;
	if (!CanAutorig(Reason))
	{
		return Fail(Reason);
	}

	if (bSuppressCommit)
	{
		return Fail(LOCTEXT("AutorigCommitsSuppressed", "Autorig cannot commit while commits are suppressed."));
	}

	// Generation only reads the live face state, so a failure here leaves the character untouched.
	const TSharedPtr<IDNAReader> RigDna = GenerateFullRigFaceDna(InOptions);
	if (!RigDna.IsValid())
	{
		return Fail(LOCTEXT("AutorigGenerateFailed", "Generating the face rig failed. See the Output Log for details."));
	}

	// Weight the rig before committing anything, so a failure here also leaves the character untouched.
	const TSharedPtr<IDNAReader> WeightedRigDna = MakeFixedBodyFaceDna(RigDna.ToSharedRef());
	if (!WeightedRigDna.IsValid())
	{
		return Fail(LOCTEXT("AutorigWeightFailed", "The face rig was generated but the body's neck skin weights could not be applied. See the Output Log for details."));
	}

	TArray<uint8> FaceDnaBuffer;
	SaveDNAToBuffer(WeightedRigDna.Get(), EDNADataLayer::All, FaceDnaBuffer);

	const FText Label = LOCTEXT("AutorigTransaction", "Autorig Face");
	FScopedTransaction Transaction(Label);

	// The rig was generated from the live face state, so pending edits are committed with it to keep the committed state matching the DNA.
	Commit(Label);

	Modify();
	CommittedEditState.FaceDNABuffer = MoveTemp(FaceDnaBuffer);
	CommittedEditState.bHasFaceDNA = true;
	FaceTarget.bSyncedToActiveState = false;
	NotifyCommitted();

	// The committed DNA replaces the solver-driven face, so the host rebuilds the face target from it.
	OnTargetsInvalidated.Broadcast();
	return true;
}

UAsyncFunctionResultVoid* UMetaHumanSkeletalMeshEditTool::ScriptAutorig(const FMetaHumanRigOptions& Options)
{
	const FString OperationName = TEXT("Autorig");
	const bool bIsAttached = CheckScriptAttached(OperationName);
	if (!bIsAttached)
	{
		return nullptr;
	}

	FText Reason;
	if (!CanAutorig(Reason))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: %s"), *OperationName, *Reason.ToString()));
		return nullptr;
	}

	FCharacterEditOperation Operation = BeginScriptFaceEdit(OperationName);
	if (!Operation.IsAcquired())
	{
		return nullptr;
	}

	return RunScriptEditOnNextTick(MoveTemp(Operation), OperationName, [this, Options]() -> FString
	{
		FText Error;
		const bool bIsRigged = Autorig(Options, &Error);
		return bIsRigged ? FString() : Error.ToString();
	});
}

bool UMetaHumanSkeletalMeshEditTool::IsFaceRigged() const
{
	return CommittedEditState.bHasFaceDNA;
}

bool UMetaHumanSkeletalMeshEditTool::RemoveFaceRig(FText& OutError)
{
	// As in Autorig, the script error is what carries the reason to scripts.
	auto Fail = [&OutError](const FText& InError)
	{
		OutError = InError;
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("RemoveFaceRig: %s"), *InError.ToString()));
		return false;
	};

	if (!CommittedEditState.bHasFaceDNA)
	{
		return Fail(LOCTEXT("RemoveFaceRigNotRigged", "The face is not rigged."));
	}

	if (IsInteracting())
	{
		return Fail(LOCTEXT("RemoveFaceRigWhileSculpting", "The face is being sculpted; try again when the drag ends."));
	}

	if (bSuppressCommit)
	{
		return Fail(LOCTEXT("RemoveFaceRigCommitsSuppressed", "The face rig cannot be removed while commits are suppressed."));
	}

	// As in Autorig, a hosted tool holds its character so the removal cannot interleave with another operation on it.
	FCharacterEditOperation Operation;
	if (GetEditedAsset())
	{
		Operation = BeginScriptOperation(TEXT("RemoveFaceRig"));
		if (!Operation.IsAcquired())
		{
			// BeginScriptOperation has already raised the script error naming the operation in flight.
			OutError = LOCTEXT("RemoveFaceRigBusy", "Another operation on the character is in flight; try again when it completes.");
			return false;
		}
	}

	// A rigged face skips its body context when the tool is initialized; the state-driven face needs it again. Restore it first,
	// so the rig is kept when that fails; the restore changes nothing on failure.
	FEditState UnriggedEditState = CommittedEditState;
	UnriggedEditState.bHasFaceDNA = false;
	if (!RestoreFaceBodyContext(*FaceState, *BodyState, UnriggedEditState))
	{
		return Fail(LOCTEXT("RemoveFaceRigRestoreFailed", "Restoring the face's body context failed, so the rig is kept."));
	}
	OnFaceStateChanged.Broadcast();

	const FText Label = LOCTEXT("RemoveFaceRigTransaction", "Remove Face Rig");
	FScopedTransaction Transaction(Label);

	// The face is rebuilt from the live face state, so pending edits are committed with the removal to keep the committed state matching it.
	Commit(Label);

	Modify();
	CommittedEditState.FaceDNABuffer.Empty();
	CommittedEditState.bHasFaceDNA = false;
	FaceTarget.bSyncedToActiveState = false;
	NotifyCommitted();

	OnTargetsInvalidated.Broadcast();
	return true;
}

USkeletalMesh* UMetaHumanSkeletalMeshEditTool::GetFaceMesh() const
{
	const bool bIsAttached = CheckScriptAttached(TEXT("GetFaceMesh"));
	return bIsAttached ? FaceTarget.Mesh.Get() : nullptr;
}

USkeletalMesh* UMetaHumanSkeletalMeshEditTool::GetBodyMesh() const
{
	const bool bIsAttached = CheckScriptAttached(TEXT("GetBodyMesh"));
	return bIsAttached ? BodyTarget.Mesh.Get() : nullptr;
}

TSharedPtr<IDNAReader> UMetaHumanSkeletalMeshEditTool::GenerateFullRigFaceDna(const FMetaHumanRigOptions& InOptions)
{
	if (!IdentityModels.IsValid() || !IdentityModels->Face.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error, "GenerateFullRigFaceDna: tool '%ls' has no face model; call Initialize first", *ToolName.ToString());
		return nullptr;
	}

	// The database is shared by every character using this config's face model, so it is loaded once and kept.
	if (!IdentityModels->Face->IsAutoriggingLoaded())
	{
		// Initialize mounted the face model, so its directory resolves through the resource loader.
		const FString AutorigDataDirectory = Config ? Config->GetMountedFaceIdentityModelDir() : FString();
		UE_LOGF(LogMetaHumanTechEditTools, Display, "Loading autorigging data from '%ls'", *AutorigDataDirectory);
		if (AutorigDataDirectory.IsEmpty() || !IdentityModels->Face->LoadAutorigging(AutorigDataDirectory))
		{
			return nullptr;
		}
	}

	return FaceState->StateToFullRigDna(InOptions);
}

bool UMetaHumanSkeletalMeshEditTool::CommitBodyDna(TSharedRef<IDNAReader> InBodyDna)
{
	if (bSuppressCommit)
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning, "CommitBodyDna called when commits are suppressed.");
		return false;
	}

	if (!IsBodyModelValid() || !IdentityModels->BodyArchetypeDna.IsValid()
		|| !FMetaHumanSkeletalMeshUtils::CheckDNACompatibility(IdentityModels->BodyArchetypeDna.Get(), &InBodyDna.Get()))
	{
		return false;
	}

	TArray<uint8> BodyDnaBuffer;
	SaveDNAToBuffer(&InBodyDna.Get(), EDNADataLayer::All, BodyDnaBuffer);
	const FText Label = TransactionSessionName.IsEmptyOrWhitespace() ? LOCTEXT("CommitBodyDna", "Import MetaHuman Body DNA") : TransactionSessionName;
	FScopedTransaction Transaction(Label);
	Modify();
	CommittedEditState.BodyDNABuffer = MoveTemp(BodyDnaBuffer);
	CommittedEditState.bHasBodyDNA = true;
	BodyTarget.bSyncedToActiveState = false;
	NotifyCommitted();
	return true;
}

bool UMetaHumanSkeletalMeshEditTool::ApplyFaceDna(TSharedRef<IDNAReader> InFaceDna, ELodUpdateOption InLodUpdateOption, bool bInUpdateDescendentFaceJoints)
{
	if (!CommitFaceDna(InFaceDna, bInUpdateDescendentFaceJoints))
	{
		return false;
	}

	// Joints only DNA can update the target, otherwise need to invalidate the face target
	if (InFaceDna->GetBlendShapeChannelCount() == 0 && GetFaceMeshTarget())
	{
		// OnFaceMeshUpdated fires exactly once, from the reproduction inside the target patch.
		ApplyFaceDnaToTarget(InLodUpdateOption);
	}
	else
	{
		FaceTarget.bSyncedToActiveState = false;
		OnTargetsInvalidated.Broadcast();
	}

	return true;
}

// Committing new body DNA does not re-align previously committed face DNA; callers own DNA freshness.
bool UMetaHumanSkeletalMeshEditTool::ApplyBodyDna(TSharedRef<IDNAReader> InBodyDna)
{
	if (!CommitBodyDna(InBodyDna))
	{
		return false;
	}

	BodyTarget.bSyncedToActiveState = false;
	OnTargetsInvalidated.Broadcast();
	return true;
}

void UMetaHumanSkeletalMeshEditTool::ApplyFaceDnaToTarget(ELodUpdateOption InLodUpdateOption)
{
	USkeletalMesh* FaceMesh = GetFaceMeshTarget();
	if (!FaceMesh || !CommittedEditState.bHasFaceDNA)
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning, "ApplyFaceDnaToTarget skipped: no attached face target or no committed face DNA.");
		return;
	}

	const TSharedPtr<FDNAToSkelMeshMap> FaceDnaMap = GetFaceDnaMap();
	if (!FaceDnaMap.IsValid())
	{
		return;
	}

	// Parsed on demand: DNA lives only in the committed buffer; the tool holds no live readers.
	TArray<uint8> FaceDnaBuffer = CommittedEditState.FaceDNABuffer;
	const TSharedPtr<IDNAReader> CommittedFaceDna = ReadDNAFromBuffer(&FaceDnaBuffer, EDNADataLayer::All);
	if (!CommittedFaceDna.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning, "ApplyFaceDnaToTarget skipped: the committed face DNA buffer failed to parse.");
		return;
	}

	if (CommittedFaceDna->GetBlendShapeChannelCount() > 0)
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning, "ApplyFaceDnaToTarget skipped: the committed face DNA has contains blend shapes.");
		return;
	}

	FaceTarget.bSyncedToActiveState = false;
	UE::MetaHuman::MeshOps::ApplyDnaToFaceMeshJointsOnly(FaceMesh, FaceDnaMap, CommittedFaceDna.ToSharedRef());
	// ReproduceFace broadcasts the single OnFaceMeshUpdated for this application.
	ReproduceFace(FaceState->Evaluate(), InLodUpdateOption);
}

bool UMetaHumanSkeletalMeshEditTool::ApplyBodyDnaToTarget(TSharedRef<IDNAReader> InBodyDna)
{
	USkeletalMesh* BodyMesh = GetBodyMeshTarget();
	const TSharedPtr<FDNAToSkelMeshMap> BodyDnaMap = GetBodyDnaMap();
	if (!BodyMesh || !BodyDnaMap.IsValid())
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning, "Cannot update body mesh from DNA: no body mesh target or DNA map is attached.");
		return false;
	}

	// Check compatibility against readable committed body DNA; otherwise use the archetype.
	TSharedPtr<IDNAReader> CommittedBodyDna;
	if (CommittedEditState.bHasBodyDNA)
	{
		TArray<uint8> CommittedBodyDnaBuffer = CommittedEditState.BodyDNABuffer;
		CommittedBodyDna = ReadDNAFromBuffer(&CommittedBodyDnaBuffer, EDNADataLayer::All);
	}
	IDNAReader* CompatBase = CommittedBodyDna.IsValid()
		? CommittedBodyDna.Get()
		: (IdentityModels.IsValid() ? IdentityModels->BodyArchetypeDna.Get() : nullptr);
	if (!CompatBase || !FMetaHumanSkeletalMeshUtils::CheckDNACompatibility(CompatBase, &InBodyDna.Get()))
	{
		UE_LOGF(LogMetaHumanTechEditTools, Warning, "ApplyBodyDnaToTarget rejected: incompatible body DNA.");
		return false;
	}

	const bool bUpdated = UE::MetaHuman::MeshOps::UpdateBodyMeshFromDnaInPlace(BodyMesh, BodyDnaMap, InBodyDna);
	if (bUpdated)
	{
		BodyTarget.bSyncedToActiveState = false;
		// Deliberate symmetry with the face patch path: a successful in-place body patch announces itself.
		OnBodyMeshUpdated.Broadcast(/*bNeedsUpdateComponent*/ false);
	}
	return bUpdated;
}

// ============================================================================
// Reconfiguration / outputs
// ============================================================================

void UMetaHumanSkeletalMeshEditTool::SetMetaHumanBodyType(EMetaHumanBodyType InBodyType, EBodyMeshUpdateMode InUpdateMode)
{
	if (!ensureMsgf(IsBodyModelValid(), TEXT("SetMetaHumanBodyType requires a body model; use SetFixedBodyMesh to select a fixed body mesh")))
	{
		return;
	}

	
	BodyState->SetMetaHumanBodyType(InBodyType);
	bBodyDirtySinceCommit = true;

	const FMetaHumanRigEvaluatedState BodyEval = BodyState->GetVerticesAndVertexNormals();
	if (InUpdateMode == EBodyMeshUpdateMode::Minimal)
	{
		ReproduceBody(BodyEval, ELodUpdateOption::LOD0Only, /*bInUpdateDnaState*/ false);
		UpdateFaceFromBody(ELodUpdateOption::LOD0Only, /*bInUpdateNeutral*/ false);
	}
	else
	{
		ReproduceBody(BodyEval, ELodUpdateOption::All, /*bInUpdateDnaState*/ true);
		UpdateFaceFromBody(ELodUpdateOption::All, /*bInUpdateNeutral*/ true);
	}

	OnBodyStateChanged.Broadcast();
	OnFaceStateChanged.Broadcast();   
}

bool UMetaHumanSkeletalMeshEditTool::UpdateMeshesFromConformIteration(const FMetaHumanRigEvaluatedState& InBodyVerticesAndNormals, const FMetaHumanRigEvaluatedState& InFaceVerticesAndNormals, const TArray<FVector3f>& InJointTranslations, const TArray<FRotator3f>& InJointRotations, TArray<FTransform>& OutDebugBoneTransforms)
{
	USkeletalMesh* FaceMesh = GetFaceMeshTarget();
	USkeletalMesh* BodyMesh = GetBodyMeshTarget();
	const TSharedPtr<FDNAToSkelMeshMap> FaceDnaMap = GetFaceDnaMap();
	const TSharedPtr<FDNAToSkelMeshMap> BodyDnaMap = GetBodyDnaMap();
	if (!FaceMesh || !BodyMesh || !FaceDnaMap.IsValid() || !BodyDnaMap.IsValid() || !IdentityModels.IsValid() || !IdentityModels->BodyArchetypeDna.IsValid())
	{
		OutDebugBoneTransforms.Reset();
		return false;
	}
	return UE::MetaHuman::MeshOps::UpdateMeshesFromConformIteration(
		FaceMesh, BodyMesh, FaceDnaMap, BodyDnaMap,
		*FaceState, *BodyState,
		InBodyVerticesAndNormals, InFaceVerticesAndNormals, InJointTranslations, InJointRotations,
		IdentityModels->BodyArchetypeDna.ToSharedRef(), OutDebugBoneTransforms);
}

void UMetaHumanSkeletalMeshEditTool::GetDebugBoneTransforms(TArray<FTransform>& OutDebugBoneTransforms) const
{
	USkeletalMesh* BodyMesh = GetBodyMeshTarget();
	const TSharedPtr<FDNAToSkelMeshMap> BodyDnaMap = GetBodyDnaMap();
	if (!BodyMesh || !IsBodyModelValid() || !IdentityModels->BodyArchetypeDna.IsValid() || !BodyDnaMap.IsValid())
	{
		OutDebugBoneTransforms.Reset();
		return;
	}
	UE::MetaHuman::MeshOps::GetDebugBoneTransforms(BodyMesh, BodyDnaMap, *BodyState, IdentityModels->BodyArchetypeDna.ToSharedRef(), OutDebugBoneTransforms);
}

void UMetaHumanSkeletalMeshEditTool::UpdatePhysicsAssetFromBodyState(TNotNull<UPhysicsAsset*> InOutPhysicsAsset) const
{
	// A fixed body mesh ships its own physics asset; there is no solved body state to derive one from.
	if (!IsBodyModelValid())
	{
		return;
	}

	UE::MetaHuman::MeshOps::UpdatePhysicsAssetFromBodyState(InOutPhysicsAsset, *BodyState);
}

void UMetaHumanSkeletalMeshEditTool::EnableSkeletalPostProcessing(USkeletalMesh* InFaceMesh, USkeletalMesh* InBodyMesh, const FSoftObjectPath& InFaceABP, const FSoftObjectPath& InBodyABP)
{
	if (InFaceMesh)
	{
		FMetaHumanCommonDataUtils::SetPostProcessAnimBP(InFaceMesh, InFaceABP.GetLongPackageName());
	}
	if (InBodyMesh)
	{
		FMetaHumanCommonDataUtils::SetPostProcessAnimBP(InBodyMesh, InBodyABP.GetLongPackageName());
	}
}

void UMetaHumanSkeletalMeshEditTool::DisableSkeletalPostProcessing(USkeletalMesh* InFaceMesh, USkeletalMesh* InBodyMesh)
{
	if (InFaceMesh)
	{
		FMetaHumanCommonDataUtils::SetPostProcessAnimBP(InFaceMesh, {});
	}
	if (InBodyMesh)
	{
		FMetaHumanCommonDataUtils::SetPostProcessAnimBP(InBodyMesh, {});
	}
}

ELodUpdateOption UMetaHumanSkeletalMeshEditTool::GetUpdateOptionForEditing()
{
	return UE::MetaHuman::CVarMetaHumanTechToolsUpdateAllLODsOnFaceEdit.GetValueOnGameThread() ? ELodUpdateOption::All : ELodUpdateOption::LOD0Only;
}

#undef LOCTEXT_NAMESPACE
