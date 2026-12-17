// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AnimationGoldComparisonHelper.h"

#include "MetaHumanPerformanceLog.h"
#include "MetaHumanPerformanceExportUtils.h"
#include "MetaHumanEvaluateRig.h"
#include "MetaHumanCommonDataUtils.h"
#include "GuiToRawControlsUtils.h"

#include "DNA.h"
#include "DNAUtils.h"
#include "DNAReader.h"

#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
#include "Animation/AnimCurveTypes.h"
#include "Animation/AnimData/IAnimationDataModel.h"
#include "Animation/AnimData/IAnimationDataController.h"
#include "Animation/AnimData/CurveIdentifier.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "Misc/App.h"
#include "Misc/EngineVersion.h"
#include "RHIGlobals.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AnimationGoldComparisonHelper)

namespace UE::MetaHuman::AnimationGoldComparison::Private
{
	/** Prefix of raw control curves in animation sequences */
	static const FString RawControlCurvePrefix = TEXT("CTRL_expressions_");

	/** Prefix of raw controls in the DNA */
	static const FString RawControlDNAPrefix = TEXT("CTRL_expressions.");

	/** Prefix shared by raw (CTRL_expressions_*) and face board (CTRL_L_brow_down.ty, ...) control curves */
	static const FString ControlCurvePrefix = TEXT("CTRL_");

	/** Head pose curves written by MetaHumanPerformanceExportUtils, in the order yaw, pitch, roll, translation x, y, z */
	static const FString HeadPoseCurveNames[] =
	{
		TEXT("HeadYaw"),
		TEXT("HeadPitch"),
		TEXT("HeadRoll"),
		TEXT("HeadTranslationX"),
		TEXT("HeadTranslationY"),
		TEXT("HeadTranslationZ"),
	};

	static const FString HeadControlSwitchCurveName = TEXT("HeadControlSwitch");

	/** Bone the exported head pose is relative to (HeadBoneName in MetaHumanPerformanceExportUtils.cpp) */
	static const FName GoldComparisonHeadBoneName = TEXT("head");

	/** Curves that never describe the face shape */
	static const FString DefaultExcludedCurveNames[] =
	{
		TEXT("is_3L"),
		TEXT("MHFDSVersion"),
		TEXT("DisableFaceOverride"),
	};

	static const TCHAR* DefaultMeshShortNames[] =
	{
		TEXT("head"),
		TEXT("teeth"),
		TEXT("eyeLeft"),
		TEXT("eyeRight"),
	};

	/** All float curves of an animation sampled at common frame times */
	struct FSampledCurves
	{
		TArray<float> FrameTimes;
		TMap<FString, TArray<float>> Values;
		TMap<FString, const FFloatCurve*> Curves;
	};

	/** The rig and the meshes to evaluate */
	struct FRigSetup
	{
		UE::Wrappers::FMetaHumanEvaluateRig Rig;
		TStrongObjectPtr<UDNA> DNA;
		FString DNAName;
		TArray<int32> MeshIndices;
		TArray<FString> MeshNames;
		TArray<FString> MeshShortNames;
		/** Raw control names of the rig in animation curve convention (CTRL_expressions_*) */
		TArray<FString> RawControlCurveNames;
		/**
		 * Driver joint quaternion raw controls of the rig (<joint>.qx/qy/qz/qw, inputs of the RBF solvers, e.g. head and neck) with the
		 * value of the neutral joint rotation (identity quaternion). Face animations have no curves for them
		 */
		TMap<FString, float> NeutralDriverJointControls;
	};

	/** Value of a driver joint quaternion raw control (<joint>.qx/qy/qz/qw) at the neutral joint rotation, or false for other controls */
	static bool GetNeutralDriverJointControlValue(const FString& InDNAControlName, float& OutValue)
	{
		if (InDNAControlName.StartsWith(RawControlDNAPrefix, ESearchCase::IgnoreCase))
		{
			return false;
		}

		if (InDNAControlName.EndsWith(TEXT(".qw"), ESearchCase::IgnoreCase))
		{
			OutValue = 1.0f;
			return true;
		}

		if (InDNAControlName.EndsWith(TEXT(".qx"), ESearchCase::IgnoreCase) || InDNAControlName.EndsWith(TEXT(".qy"), ESearchCase::IgnoreCase) || InDNAControlName.EndsWith(TEXT(".qz"), ESearchCase::IgnoreCase))
		{
			OutValue = 0.0f;
			return true;
		}

		return false;
	}

	static bool IsHeadPoseCurve(const FString& InCurveName)
	{
		for (const FString& HeadPoseCurveName : HeadPoseCurveNames)
		{
			if (InCurveName.Equals(HeadPoseCurveName, ESearchCase::IgnoreCase))
			{
				return true;
			}
		}

		return false;
	}

	static bool IsRawControlCurve(const FString& InCurveName)
	{
		return InCurveName.StartsWith(RawControlCurvePrefix, ESearchCase::IgnoreCase);
	}

	static FString ToCurveControlName(const FString& InDNAControlName)
	{
		// The inverse of the rename in FMetaHumanEvaluateRig::EvaluateRawControls
		return InDNAControlName.Replace(*RawControlDNAPrefix, *RawControlCurvePrefix, ESearchCase::IgnoreCase);
	}

	/** Collect the float curves of an animation sequence by name */
	static bool GetFloatCurves(const UAnimSequence* InAnimSequence, TMap<FString, const FFloatCurve*>& OutCurves, FString& OutError)
	{
		if (!InAnimSequence)
		{
			OutError = TEXT("Invalid animation sequence");
			return false;
		}

		const IAnimationDataModel* DataModel = InAnimSequence->GetDataModel();
		if (!DataModel)
		{
			OutError = FString::Printf(TEXT("Animation sequence '%s' has no data model"), *InAnimSequence->GetPathName());
			return false;
		}

		for (const FFloatCurve& Curve : DataModel->GetCurveData().FloatCurves)
		{
			const FString CurveName = Curve.GetName().ToString();

			// FString map keys are case insensitive, curves that differ only by case would silently replace each other
			if (OutCurves.Contains(CurveName))
			{
				OutError = FString::Printf(TEXT("Animation sequence '%s' has curves whose names differ only by case: '%s'"), *InAnimSequence->GetPathName(), *CurveName);
				return false;
			}

			OutCurves.Add(CurveName, &Curve);
		}

		return true;
	}

	/**
	 * Frame times to sample at: the union of the key times of all control and head pose curves (or of all curves if there
	 * are none), so that frames keyed on only some curves (e.g. after key reduction) are still compared
	 */
	static TArray<float> GetReferenceFrameTimes(const TMap<FString, const FFloatCurve*>& InCurves, FString& OutReferenceCurveName)
	{
		bool bHasControlCurves = false;
		for (const TPair<FString, const FFloatCurve*>& Pair : InCurves)
		{
			bHasControlCurves |= Pair.Key.StartsWith(ControlCurvePrefix, ESearchCase::IgnoreCase) || IsHeadPoseCurve(Pair.Key);
		}

		TArray<float> AllTimes;
		int32 NumCurves = 0;
		for (const TPair<FString, const FFloatCurve*>& Pair : InCurves)
		{
			if (!bHasControlCurves || Pair.Key.StartsWith(ControlCurvePrefix, ESearchCase::IgnoreCase) || IsHeadPoseCurve(Pair.Key))
			{
				++NumCurves;
				for (const FRichCurveKey& Key : Pair.Value->FloatCurve.GetConstRefOfKeys())
				{
					AllTimes.Add(Key.Time);
				}
			}
		}

		AllTimes.Sort();

		// Keys of different curves on the same frame are merged
		constexpr float SameFrameTolerance = 1.0e-4f;
		TArray<float> FrameTimes;
		for (const float Time : AllTimes)
		{
			if (FrameTimes.IsEmpty() || Time - FrameTimes.Last() > SameFrameTolerance)
			{
				FrameTimes.Add(Time);
			}
		}

		OutReferenceCurveName = FString::Printf(TEXT("union of key times of %d %s curves"), NumCurves, bHasControlCurves ? TEXT("control and head pose") : TEXT("float"));
		return FrameTimes;
	}

	/** Sample every curve at the given frame times */
	static void SampleCurves(const TMap<FString, const FFloatCurve*>& InCurves, const TArray<float>& InFrameTimes, FSampledCurves& OutSampled)
	{
		OutSampled.FrameTimes = InFrameTimes;
		OutSampled.Curves = InCurves;

		for (const TPair<FString, const FFloatCurve*>& Pair : InCurves)
		{
			TArray<float>& Values = OutSampled.Values.Add(Pair.Key);
			Values.Reserve(InFrameTimes.Num());

			for (const float Time : InFrameTimes)
			{
				Values.Add(Pair.Value->Evaluate(Time));
			}
		}
	}

	/** Compare key counts and key times of a curve. The last key is skipped, as in compare_animation_data.key_times_for_curve_match */
	static void CompareKeyTimes(const FString& InCurveName, const FFloatCurve& InGold, const FFloatCurve& InNew, float InTolerance, TArray<FString>& OutErrors)
	{
		const TArray<FRichCurveKey>& GoldKeys = InGold.FloatCurve.GetConstRefOfKeys();
		const TArray<FRichCurveKey>& NewKeys = InNew.FloatCurve.GetConstRefOfKeys();

		if (GoldKeys.Num() != NewKeys.Num())
		{
			OutErrors.Add(FString::Printf(TEXT("Curve '%s' has %d keys in gold and %d keys in new animation"), *InCurveName, GoldKeys.Num(), NewKeys.Num()));
			return;
		}

		// TODO: sequencer does not export the last key, see compare_animation_data.key_times_for_curve_match
		for (int32 KeyIndex = 0; KeyIndex < GoldKeys.Num() - 1; ++KeyIndex)
		{
			if (!FMath::IsNearlyEqual(GoldKeys[KeyIndex].Time, NewKeys[KeyIndex].Time, InTolerance))
			{
				OutErrors.Add(FString::Printf(TEXT("Curve '%s' key %d time differs: gold=%f new=%f"), *InCurveName, KeyIndex, GoldKeys[KeyIndex].Time, NewKeys[KeyIndex].Time));
				return;
			}
		}
	}

	static bool HasNonFiniteKeys(const FFloatCurve& InCurve)
	{
		for (const FRichCurveKey& Key : InCurve.FloatCurve.GetConstRefOfKeys())
		{
			if (!FMath::IsFinite(Key.Value) || !FMath::IsFinite(Key.Time))
			{
				return true;
			}
		}

		return false;
	}

	static FString JoinNames(TArray<FString> InNames)
	{
		InNames.Sort();
		return FString::Join(InNames, TEXT(", "));
	}

	/** Set up the rig from the given DNA, or from the archetype face DNA if InDNA is null, and resolve the meshes to evaluate */
	static bool SetupRig(UDNA* InDNA, int32 InLOD, const TArray<FString>& InMeshNames, FRigSetup& OutSetup, TArray<FString>& OutErrors)
	{
		UDNA* DNA = InDNA;
		if (!DNA)
		{
			const FString ArchetypeDNAPath = FMetaHumanCommonDataUtils::GetFaceDNAFilesystemPath();
			DNA = ReadDNAAssetFromFile(ArchetypeDNAPath, GetTransientPackage());
			if (!DNA)
			{
				OutErrors.Add(FString::Printf(TEXT("Failed to load archetype face DNA from '%s'"), *ArchetypeDNAPath));
				return false;
			}
			OutSetup.DNAName = ArchetypeDNAPath;
		}
		else
		{
			OutSetup.DNAName = DNA->GetPathName();
		}

		// Keep the DNA alive while the rig is in use
		OutSetup.DNA.Reset(DNA);

		// FMetaHumanEvaluateRig::SetRigDNA dereferences the reader without checking it
		if (!DNA->GetDNAReader().IsValid())
		{
			OutErrors.Add(FString::Printf(TEXT("DNA '%s' has no DNA reader"), *OutSetup.DNAName));
			return false;
		}

		if (!OutSetup.Rig.SetRigDNA(DNA))
		{
			OutErrors.Add(FString::Printf(TEXT("Failed to set rig DNA '%s'"), *OutSetup.DNAName));
			return false;
		}

		int32 NumLODs = 0;
		if (!OutSetup.Rig.GetNumLODs(NumLODs) || InLOD < 0 || InLOD >= NumLODs)
		{
			OutErrors.Add(FString::Printf(TEXT("LOD %d is not valid for DNA '%s' which has %d LODs"), InLOD, *OutSetup.DNAName, NumLODs));
			return false;
		}

		TArray<FString> RigMeshNames;
		if (!OutSetup.Rig.GetMeshNames(RigMeshNames))
		{
			OutErrors.Add(FString::Printf(TEXT("Failed to get mesh names from DNA '%s'"), *OutSetup.DNAName));
			return false;
		}

		TArray<FString> RequestedMeshNames = InMeshNames;
		if (RequestedMeshNames.IsEmpty())
		{
			for (const TCHAR* ShortName : DefaultMeshShortNames)
			{
				RequestedMeshNames.Add(ShortName);
			}
		}

		for (const FString& RequestedMeshName : RequestedMeshNames)
		{
			FString ShortName;
			FString FullName;
			int32 LODSuffixIndex = RequestedMeshName.Find(TEXT("_lod"), ESearchCase::IgnoreCase);
			if (LODSuffixIndex != INDEX_NONE)
			{
				ShortName = RequestedMeshName.Left(LODSuffixIndex);
				FullName = RequestedMeshName;

				const FString ExpectedSuffix = FString::Printf(TEXT("_lod%d_"), InLOD);
				if (!RequestedMeshName.Contains(ExpectedSuffix, ESearchCase::IgnoreCase))
				{
					OutErrors.Add(FString::Printf(TEXT("Mesh '%s' does not belong to LOD %d"), *RequestedMeshName, InLOD));
					return false;
				}
			}
			else
			{
				ShortName = RequestedMeshName;
				FullName = FString::Printf(TEXT("%s_lod%d_mesh"), *RequestedMeshName, InLOD);
			}

			// Only query mesh names known to the rig, GetMeshIndex reports an error for unknown names
			const FString* RigMeshName = RigMeshNames.FindByPredicate([&FullName](const FString& InName)
			{
				return InName.Equals(FullName, ESearchCase::IgnoreCase);
			});

			int32 MeshIndex = INDEX_NONE;
			if (!RigMeshName || !OutSetup.Rig.GetMeshIndex(*RigMeshName, MeshIndex))
			{
				OutErrors.Add(FString::Printf(TEXT("Mesh '%s' not found in DNA '%s'. Available meshes: %s"), *FullName, *OutSetup.DNAName, *FString::Join(RigMeshNames, TEXT(", "))));
				return false;
			}

			OutSetup.MeshIndices.Add(MeshIndex);
			OutSetup.MeshNames.Add(*RigMeshName);
			OutSetup.MeshShortNames.Add(ShortName);
		}

		TArray<FString> DNAControlNames;
		if (!OutSetup.Rig.GetRawControlNames(DNAControlNames))
		{
			OutErrors.Add(FString::Printf(TEXT("Failed to get raw control names from DNA '%s'"), *OutSetup.DNAName));
			return false;
		}

		for (const FString& DNAControlName : DNAControlNames)
		{
			OutSetup.RawControlCurveNames.Add(ToCurveControlName(DNAControlName));

			float NeutralValue = 0.0f;
			if (GetNeutralDriverJointControlValue(DNAControlName, NeutralValue))
			{
				OutSetup.NeutralDriverJointControls.Add(DNAControlName, NeutralValue);
			}
		}

		return true;
	}

	/** Evaluate the rig and return the vertices of all meshes, or false if the evaluation failed */
	static bool EvaluateVertices(const FRigSetup& InSetup, const TMap<FString, float>& InControls, int32 InLOD, TArray<TArray<FVector>>& OutMeshVertices)
	{
		// The rig evaluates controls that are not given as 0, which is not a valid rotation for driver joint quaternions: use the neutral rotation
		TMap<FString, float> Controls = InControls;
		for (const TPair<FString, float>& Pair : InSetup.NeutralDriverJointControls)
		{
			if (!Controls.Contains(Pair.Key))
			{
				Controls.Add(Pair.Key, Pair.Value);
			}
		}

		if (!InSetup.Rig.EvaluateRawControls(Controls, InSetup.MeshIndices, InLOD, OutMeshVertices))
		{
			return false;
		}

		return OutMeshVertices.Num() == InSetup.MeshIndices.Num();
	}

	/**
	 * Which head pose curves an animation has. The exporter writes the rotation (yaw, pitch, roll) and translation (x, y, z)
	 * triples independently, depending on the curves of the target skeleton
	 */
	struct FHeadPoseCurves
	{
		bool bRotation = false;
		bool bTranslation = false;
		bool bIncomplete = false;

		bool HasAny() const
		{
			return bRotation || bTranslation;
		}

		bool operator==(const FHeadPoseCurves& InOther) const
		{
			return bRotation == InOther.bRotation && bTranslation == InOther.bTranslation;
		}
	};

	static FHeadPoseCurves FindHeadPoseCurves(const TMap<FString, const FFloatCurve*>& InCurves)
	{
		int32 NumRotation = 0;
		int32 NumTranslation = 0;
		for (int32 Index = 0; Index < 6; ++Index)
		{
			if (InCurves.Contains(HeadPoseCurveNames[Index]))
			{
				if (Index < 3)
				{
					++NumRotation;
				}
				else
				{
					++NumTranslation;
				}
			}
		}

		FHeadPoseCurves HeadPoseCurves;
		HeadPoseCurves.bRotation = NumRotation == 3;
		HeadPoseCurves.bTranslation = NumTranslation == 3;
		HeadPoseCurves.bIncomplete = (NumRotation != 0 && NumRotation != 3) || (NumTranslation != 0 && NumTranslation != 3);
		return HeadPoseCurves;
	}

	/** Head pose of a frame as exported by MetaHumanPerformanceExportUtils: rotation in degrees, translation in UE units. Missing triples are identity */
	static FTransform GetHeadPose(const FSampledCurves& InSampled, const FHeadPoseCurves& InHeadPoseCurves, int32 InFrameIndex)
	{
		FRotator Rotation = FRotator::ZeroRotator;
		if (InHeadPoseCurves.bRotation)
		{
			Rotation = FRotator(
				InSampled.Values[HeadPoseCurveNames[1]][InFrameIndex],
				InSampled.Values[HeadPoseCurveNames[0]][InFrameIndex],
				InSampled.Values[HeadPoseCurveNames[2]][InFrameIndex]);
		}

		FVector Translation = FVector::ZeroVector;
		if (InHeadPoseCurves.bTranslation)
		{
			Translation = FVector(
				InSampled.Values[HeadPoseCurveNames[3]][InFrameIndex],
				InSampled.Values[HeadPoseCurveNames[4]][InFrameIndex],
				InSampled.Values[HeadPoseCurveNames[5]][InFrameIndex]);
		}

		return FTransform(Rotation, Translation);
	}

	/**
	 * Rotation from the space of the vertices FMetaHumanEvaluateRig returns to the face mesh component space, the space of the skeleton.
	 * FMetaHumanEvaluateRig converts rig (DNA) vertices with (z, x, -y), which leaves the head upside down and looking down +X
	 * (the teeth are near (6, 0, -145)); in component space the head is upright and looks down +Y (the head bone is near (0, 0, 143)).
	 * MetaHuman Identity converts conformed rig vertices the same way and uses the same rotation to align them with the skeletal mesh
	 * (UMetaHumanTemplateMeshComponent::UEToRigSpaceTransform)
	 */
	static FTransform GetRigEvaluationToComponentTransform()
	{
		return FTransform(FRotator(180.0, -90.0, 0.0));
	}

	/**
	 * Reference transform of the head bone in component space, as the animation export computes it
	 * (UMetaHumanPerformanceExportUtils::GetBoneGlobalTransform on the skeleton of the animation sequence).
	 * A skeleton without a head bone gives identity, which is what the export uses in that case.
	 * Returns false if the animation sequence has no skeleton
	 */
	static bool GetGoldComparisonHeadBoneTransform(const UAnimSequence* InAnimSequence, FTransform& OutHeadBoneTransform, TArray<FString>& OutWarnings)
	{
		OutHeadBoneTransform = FTransform::Identity;

		const USkeleton* Skeleton = InAnimSequence->GetSkeleton();
		if (!Skeleton)
		{
			OutWarnings.Add(FString::Printf(TEXT("Animation sequence '%s' has no skeleton, so the head bone its head pose is relative to is not known"), *InAnimSequence->GetPathName()));
			return false;
		}

		FTransform HeadBoneTransform = FTransform::Identity;
		if (UMetaHumanPerformanceExportUtils::GetBoneGlobalTransform(Skeleton, GoldComparisonHeadBoneName, HeadBoneTransform))
		{
			HeadBoneTransform.NormalizeRotation();
			OutHeadBoneTransform = HeadBoneTransform;
		}
		else
		{
			OutWarnings.Add(FString::Printf(TEXT("Skeleton '%s' has no '%s' bone: the head pose is taken to be relative to the component origin, as the animation export does"),
				*Skeleton->GetPathName(), *GoldComparisonHeadBoneName.ToString()));
		}

		return true;
	}

	static bool HasNonFiniteValues(const TArray<float>& InValues)
	{
		for (const float Value : InValues)
		{
			if (!FMath::IsFinite(Value))
			{
				return true;
			}
		}

		return false;
	}

	/** Accumulates displacement statistics of a set of vertices */
	struct FDisplacementAccumulator
	{
		double Sum = 0.0;
		double SumSquared = 0.0;
		double Max = -1.0;
		int32 Count = 0;
		int32 MaxIndex = INDEX_NONE;

		void Add(double InDistance, int32 InIndex)
		{
			Sum += InDistance;
			SumSquared += InDistance * InDistance;
			++Count;

			if (InDistance > Max)
			{
				Max = InDistance;
				MaxIndex = InIndex;
			}
		}

		float GetMax() const
		{
			return Count > 0 ? static_cast<float>(Max) : 0.0f;
		}

		float GetMean() const
		{
			return Count > 0 ? static_cast<float>(Sum / Count) : 0.0f;
		}

		float GetRms() const
		{
			return Count > 0 ? static_cast<float>(FMath::Sqrt(SumSquared / Count)) : 0.0f;
		}
	};

	static void AppendJsonString(FString& OutJson, const FString& InValue)
	{
		OutJson += TEXT("\"");

		for (const TCHAR Character : InValue)
		{
			switch (Character)
			{
			case TEXT('"'):
				OutJson += TEXT("\\\"");
				break;
			case TEXT('\\'):
				OutJson += TEXT("\\\\");
				break;
			case TEXT('\n'):
				OutJson += TEXT("\\n");
				break;
			case TEXT('\r'):
				OutJson += TEXT("\\r");
				break;
			case TEXT('\t'):
				OutJson += TEXT("\\t");
				break;
			default:
				if (Character < 0x20)
				{
					OutJson += FString::Printf(TEXT("\\u%04x"), static_cast<uint32>(Character));
				}
				else
				{
					OutJson.AppendChar(Character);
				}
				break;
			}
		}

		OutJson += TEXT("\"");
	}

	/** JSON has no NaN or infinity, so non-finite values are written as null */
	static void AppendJsonNumber(FString& OutJson, double InValue)
	{
		if (FMath::IsFinite(InValue))
		{
			OutJson += FString::Printf(TEXT("%.9g"), InValue);
		}
		else
		{
			OutJson += TEXT("null");
		}
	}

	static bool SaveJson(const FString& InJson, const FString& InJsonPath)
	{
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(InJsonPath), true);

		// perceptual_compare.py reads the file as UTF-8
		if (!FFileHelper::SaveStringToFile(InJson, *InJsonPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			UE_LOGF(LogMetaHumanPerformance, Error, "Failed to write '%ls'", *InJsonPath);
			return false;
		}

		return true;
	}
}

FAnimationGoldComparisonResult UAnimationGoldComparisonHelper::ComputePerFrameDisplacementStats(const UAnimSequence* InGold, const UAnimSequence* InNew, const FAnimationGoldComparisonOptions& InOptions)
{
	using namespace UE::MetaHuman::AnimationGoldComparison::Private;

	FAnimationGoldComparisonResult Result;
	Result.LOD = InOptions.LOD;

	if (!InGold || !InNew)
	{
		Result.Errors.Add(TEXT("Invalid gold or new animation sequence"));
		return Result;
	}

	TMap<FString, const FFloatCurve*> GoldCurves;
	TMap<FString, const FFloatCurve*> NewCurves;
	FString Error;

	if (!GetFloatCurves(InGold, GoldCurves, Error) || !GetFloatCurves(InNew, NewCurves, Error))
	{
		Result.Errors.Add(Error);
		return Result;
	}

	// Remove curves that never describe the face shape
	for (const FString& ExcludedCurveName : DefaultExcludedCurveNames)
	{
		GoldCurves.Remove(ExcludedCurveName);
		NewCurves.Remove(ExcludedCurveName);
	}

	// User excluded control curves are still evaluated (the rig needs a value for every control), but with the gold value
	// in both animations so they do not contribute to the difference. Other user excluded curves are removed
	TSet<FString> ExcludedControlNames;
	for (const FString& ExcludedCurveName : InOptions.ExcludedCurves)
	{
		if (ExcludedCurveName.StartsWith(ControlCurvePrefix, ESearchCase::IgnoreCase))
		{
			ExcludedControlNames.Add(ExcludedCurveName);
		}
		else
		{
			GoldCurves.Remove(ExcludedCurveName);
		}

		NewCurves.Remove(ExcludedCurveName);
	}

	if (!ExcludedControlNames.IsEmpty())
	{
		Result.Warnings.Add(FString::Printf(TEXT("Excluded control curves, evaluated with the gold value: %s"), *JoinNames(ExcludedControlNames.Array())));
	}

	FRigSetup Setup;
	if (!SetupRig(InOptions.ReferenceDNA, InOptions.LOD, InOptions.MeshNames, Setup, Result.Errors))
	{
		return Result;
	}

	Result.ReferenceDNAName = Setup.DNAName;
	Result.MeshNames = Setup.MeshNames;

	// Find the control curves. Raw control curves are evaluated directly, face board (GUI) control curves are converted to raw controls first
	TArray<FString> GoldControlNames;
	bool bHasRawControls = false;
	for (const TPair<FString, const FFloatCurve*>& Pair : GoldCurves)
	{
		if (IsRawControlCurve(Pair.Key))
		{
			bHasRawControls = true;
		}
	}

	for (const TPair<FString, const FFloatCurve*>& Pair : GoldCurves)
	{
		const bool bIsControl = bHasRawControls ? IsRawControlCurve(Pair.Key) : Pair.Key.StartsWith(ControlCurvePrefix, ESearchCase::IgnoreCase);
		if (bIsControl)
		{
			GoldControlNames.Add(Pair.Key);
		}
	}

	GoldControlNames.Sort();

	if (GoldControlNames.IsEmpty())
	{
		Result.Errors.Add(FString::Printf(TEXT("Gold animation '%s' has no control curves"), *InGold->GetPathName()));
		return Result;
	}

	Result.bGuiControlsConverted = !bHasRawControls;
	if (Result.bGuiControlsConverted)
	{
		Result.Warnings.Add(TEXT("Animation curves are face board (GUI) controls and were converted to raw controls. Unknown GUI curve names cannot be detected and are ignored by the conversion"));
	}

	// Name coverage in both directions, so missing curves can not be silently evaluated as 0 by the rig
	{
		TArray<FString> MissingInNew;
		TArray<FString> MissingInGold;
		TArray<FString> UnimportantMissing;

		for (const TPair<FString, const FFloatCurve*>& Pair : GoldCurves)
		{
			if (!NewCurves.Contains(Pair.Key) && !ExcludedControlNames.Contains(Pair.Key))
			{
				const bool bImportant = Pair.Key.StartsWith(ControlCurvePrefix, ESearchCase::IgnoreCase) || IsHeadPoseCurve(Pair.Key) || Pair.Key == HeadControlSwitchCurveName;
				(bImportant ? MissingInNew : UnimportantMissing).Add(Pair.Key);
			}
		}

		for (const TPair<FString, const FFloatCurve*>& Pair : NewCurves)
		{
			if (!GoldCurves.Contains(Pair.Key))
			{
				const bool bImportant = Pair.Key.StartsWith(ControlCurvePrefix, ESearchCase::IgnoreCase) || IsHeadPoseCurve(Pair.Key) || Pair.Key == HeadControlSwitchCurveName;
				(bImportant ? MissingInGold : UnimportantMissing).Add(Pair.Key);
			}
		}

		if (!MissingInNew.IsEmpty())
		{
			Result.Errors.Add(FString::Printf(TEXT("Curves missing in new animation: %s"), *JoinNames(MissingInNew)));
		}

		if (!MissingInGold.IsEmpty())
		{
			Result.Errors.Add(FString::Printf(TEXT("Curves missing in gold animation: %s"), *JoinNames(MissingInGold)));
		}

		if (!UnimportantMissing.IsEmpty())
		{
			Result.Warnings.Add(FString::Printf(TEXT("Curves not present in both animations (not compared): %s"), *JoinNames(UnimportantMissing)));
		}
	}

	if (bHasRawControls)
	{
		TSet<FString> RigControls;
		for (const FString& RawControlCurveName : Setup.RawControlCurveNames)
		{
			RigControls.Add(RawControlCurveName.ToLower());
		}

		TSet<FString> CurveControls;
		TArray<FString> UnknownToRig;
		for (const FString& ControlName : GoldControlNames)
		{
			CurveControls.Add(ControlName.ToLower());
			if (!RigControls.Contains(ControlName.ToLower()))
			{
				UnknownToRig.Add(ControlName);
			}
		}

		if (!UnknownToRig.IsEmpty())
		{
			Result.Errors.Add(FString::Printf(TEXT("Control curves unknown to the rig '%s': %s"), *Setup.DNAName, *JoinNames(UnknownToRig)));
		}

		TArray<FString> MissingRigControls;
		TArray<FString> NeutralDriverJointControls;
		for (const FString& RawControlCurveName : Setup.RawControlCurveNames)
		{
			if (!CurveControls.Contains(RawControlCurveName.ToLower()))
			{
				(Setup.NeutralDriverJointControls.Contains(RawControlCurveName) ? NeutralDriverJointControls : MissingRigControls).Add(RawControlCurveName);
			}
		}

		if (!MissingRigControls.IsEmpty())
		{
			const FString Message = FString::Printf(TEXT("Rig controls without a curve in the gold animation (evaluated as 0): %s"), *JoinNames(MissingRigControls));
			(InOptions.bRequireAllRigControls ? Result.Errors : Result.Warnings).Add(Message);
		}

		if (!NeutralDriverJointControls.IsEmpty())
		{
			Result.Warnings.Add(FString::Printf(TEXT("Driver joint controls without a curve, evaluated at the neutral joint rotation: %s"), *JoinNames(NeutralDriverJointControls)));
		}
	}

	// Frame times, key layout and finite values
	FString ReferenceCurveName;
	const TArray<float> FrameTimes = GetReferenceFrameTimes(GoldCurves, ReferenceCurveName);
	if (FrameTimes.IsEmpty())
	{
		Result.Errors.Add(TEXT("Gold animation has no keys"));
	}

	TArray<FString> NonFiniteGold;
	TArray<FString> NonFiniteNew;
	for (const TPair<FString, const FFloatCurve*>& Pair : GoldCurves)
	{
		if (const FFloatCurve* const* NewCurve = NewCurves.Find(Pair.Key))
		{
			CompareKeyTimes(Pair.Key, *Pair.Value, **NewCurve, InOptions.KeyTimeTolerance, Result.Errors);

			if (HasNonFiniteKeys(**NewCurve))
			{
				NonFiniteNew.Add(Pair.Key);
			}
		}

		if (HasNonFiniteKeys(*Pair.Value))
		{
			NonFiniteGold.Add(Pair.Key);
		}
	}

	if (!NonFiniteGold.IsEmpty())
	{
		Result.Errors.Add(FString::Printf(TEXT("Non-finite values in gold curves: %s"), *JoinNames(NonFiniteGold)));
	}

	if (!NonFiniteNew.IsEmpty())
	{
		Result.Errors.Add(FString::Printf(TEXT("Non-finite values in new curves: %s"), *JoinNames(NonFiniteNew)));
	}

	const FHeadPoseCurves GoldHeadPoseCurves = FindHeadPoseCurves(GoldCurves);
	const FHeadPoseCurves NewHeadPoseCurves = FindHeadPoseCurves(NewCurves);
	if (GoldHeadPoseCurves.bIncomplete || NewHeadPoseCurves.bIncomplete)
	{
		Result.Errors.Add(TEXT("Incomplete head pose curves: HeadYaw/HeadPitch/HeadRoll and HeadTranslationX/Y/Z must each be all present or all absent (do not exclude single head pose curves)"));
	}
	else if (!(GoldHeadPoseCurves == NewHeadPoseCurves))
	{
		Result.Errors.Add(TEXT("Gold and new animation have different head pose curves"));
	}

	if (!Result.Errors.IsEmpty())
	{
		return Result;
	}

	FSampledCurves Gold;
	FSampledCurves New;
	SampleCurves(GoldCurves, FrameTimes, Gold);
	SampleCurves(NewCurves, FrameTimes, New);

	// Interpolation between keys (e.g. NaN tangents) can produce non-finite samples even if all keys are finite
	{
		TArray<FString> NonFiniteSamples;
		for (const TPair<FString, TArray<float>>& Pair : Gold.Values)
		{
			if (HasNonFiniteValues(Pair.Value))
			{
				NonFiniteSamples.Add(TEXT("gold:") + Pair.Key);
			}
		}

		for (const TPair<FString, TArray<float>>& Pair : New.Values)
		{
			if (HasNonFiniteValues(Pair.Value))
			{
				NonFiniteSamples.Add(TEXT("new:") + Pair.Key);
			}
		}

		if (!NonFiniteSamples.IsEmpty())
		{
			Result.Errors.Add(FString::Printf(TEXT("Non-finite sampled curve values: %s"), *JoinNames(NonFiniteSamples)));
			return Result;
		}
	}

	if (Result.bGuiControlsConverted)
	{
		// The conversion outputs a fixed set of raw controls, check it against the rig like the raw curves are checked
		TSet<FString> ConvertedControls;
		for (const TPair<FString, float>& Pair : GuiToRawControlsUtils::ConvertGuiToRawControls(TMap<FString, float>()))
		{
			ConvertedControls.Add(Pair.Key);
		}

		TSet<FString> RigControls;
		for (const FString& RawControlCurveName : Setup.RawControlCurveNames)
		{
			if (!Setup.NeutralDriverJointControls.Contains(RawControlCurveName))
			{
				RigControls.Add(RawControlCurveName);
			}
		}

		TArray<FString> UnknownToRig = ConvertedControls.Difference(RigControls).Array();
		TArray<FString> MissingRigControls = RigControls.Difference(ConvertedControls).Array();

		if (!UnknownToRig.IsEmpty())
		{
			Result.Errors.Add(FString::Printf(TEXT("Converted raw controls unknown to the rig '%s': %s"), *Setup.DNAName, *JoinNames(UnknownToRig)));
		}

		if (!MissingRigControls.IsEmpty())
		{
			const FString Message = FString::Printf(TEXT("Rig controls not produced by the GUI to raw conversion (evaluated as 0): %s"), *JoinNames(MissingRigControls));
			(InOptions.bRequireAllRigControls ? Result.Errors : Result.Warnings).Add(Message);
		}

		if (!Result.Errors.IsEmpty())
		{
			return Result;
		}
	}

	Result.ComparedCurveNames = GoldControlNames;
	Result.bHeadPoseCompared = GoldHeadPoseCurves.HasAny();
	Result.bHeadPoseApplied = Result.bHeadPoseCompared && InOptions.bApplyHeadPose;
	if (!Result.bHeadPoseCompared)
	{
		Result.Warnings.Add(TEXT("No head pose curves, head pose is not compared"));
	}

	// The exported head pose is a delta in head bone space (MetaHumanPerformanceExportUtils: HeadPose = HeadBoneInitialTransform *
	// RootTransform * HeadBoneInitialTransformInverse, with the head bone reference transform of the skeleton of the animation).
	// A vertex is therefore posed as RootTransform does it: rig evaluation space -> component space -> head bone space, the head pose,
	// and back to component space. Applying the head pose to the evaluated vertex as it is would rotate it about the origin of the rig
	// evaluation space, about 1.5 m from the face, and turn a head rotation difference of 0.05 degrees into more than 1 mm everywhere
	FTransform GoldRigToHeadBone = FTransform::Identity;
	FTransform NewRigToHeadBone = FTransform::Identity;
	FTransform GoldHeadBone = FTransform::Identity;
	FTransform NewHeadBone = FTransform::Identity;
	if (Result.bHeadPoseApplied)
	{
		if (GetGoldComparisonHeadBoneTransform(InGold, GoldHeadBone, Result.Warnings) && GetGoldComparisonHeadBoneTransform(InNew, NewHeadBone, Result.Warnings))
		{
			const FTransform RigEvaluationToComponent = GetRigEvaluationToComponentTransform();
			GoldRigToHeadBone = RigEvaluationToComponent * GoldHeadBone.Inverse();
			NewRigToHeadBone = RigEvaluationToComponent * NewHeadBone.Inverse();
			Result.HeadBoneTransform = GoldHeadBone;
		}
		else
		{
			Result.bHeadPoseApplied = false;
			Result.Warnings.Add(TEXT("The head pose is not applied to the vertices. It is still compared as head rotation and translation difference"));
		}
	}

	if (const TArray<float>* GoldSwitch = Gold.Values.Find(HeadControlSwitchCurveName))
	{
		const TArray<float>* NewSwitch = New.Values.Find(HeadControlSwitchCurveName);
		if (NewSwitch && *GoldSwitch != *NewSwitch)
		{
			Result.Errors.Add(TEXT("HeadControlSwitch differs between gold and new animation"));
			return Result;
		}
	}

	// Regions: one per mesh, then the user regions
	struct FRegion
	{
		int32 MeshArrayIndex = INDEX_NONE;
		TArray<int32> VertexIndices;
	};

	TArray<FRegion> UserRegions;
	for (const FAnimationGoldComparisonRegion& Region : InOptions.Regions)
	{
		int32 MeshArrayIndex = INDEX_NONE;
		for (int32 Index = 0; Index < Setup.MeshNames.Num(); ++Index)
		{
			if (Region.MeshName.Equals(Setup.MeshNames[Index], ESearchCase::IgnoreCase) || Region.MeshName.Equals(Setup.MeshShortNames[Index], ESearchCase::IgnoreCase))
			{
				MeshArrayIndex = Index;
				break;
			}
		}

		if (MeshArrayIndex == INDEX_NONE || Region.VertexIndices.IsEmpty())
		{
			Result.Errors.Add(FString::Printf(TEXT("Region '%s' refers to mesh '%s' which is not evaluated, or has no vertices"), *Region.Name, *Region.MeshName));
			return Result;
		}

		FRegion& UserRegion = UserRegions.AddDefaulted_GetRef();
		UserRegion.MeshArrayIndex = MeshArrayIndex;
		UserRegion.VertexIndices = Region.VertexIndices;
	}

	const int32 NumMeshes = Setup.MeshIndices.Num();
	const int32 NumRegions = NumMeshes + UserRegions.Num();
	Result.RegionNames = Setup.MeshShortNames;
	for (const FAnimationGoldComparisonRegion& Region : InOptions.Regions)
	{
		Result.RegionNames.Add(Region.Name);
	}

	TArray<TArray<FVector>> GoldVertices;
	TArray<TArray<FVector>> NewVertices;
	TMap<FString, float> GoldControls;
	TMap<FString, float> NewControls;
	GoldControls.Reserve(GoldControlNames.Num());
	NewControls.Reserve(GoldControlNames.Num());

	Result.Frames.Reserve(FrameTimes.Num());

	for (int32 FrameIndex = 0; FrameIndex < FrameTimes.Num(); ++FrameIndex)
	{
		FAnimationGoldComparisonFrameStats& Frame = Result.Frames.AddDefaulted_GetRef();
		Frame.Time = FrameTimes[FrameIndex];

		GoldControls.Reset();
		NewControls.Reset();
		for (const FString& ControlName : GoldControlNames)
		{
			const float GoldValue = Gold.Values[ControlName][FrameIndex];
			GoldControls.Add(ControlName, GoldValue);
			NewControls.Add(ControlName, ExcludedControlNames.Contains(ControlName) ? GoldValue : New.Values[ControlName][FrameIndex]);
		}

		if (Result.bGuiControlsConverted)
		{
			GoldControls = GuiToRawControlsUtils::ConvertGuiToRawControls(GoldControls);
			NewControls = GuiToRawControlsUtils::ConvertGuiToRawControls(NewControls);
		}

		if (!EvaluateVertices(Setup, GoldControls, InOptions.LOD, GoldVertices) || !EvaluateVertices(Setup, NewControls, InOptions.LOD, NewVertices))
		{
			Result.Errors.Add(FString::Printf(TEXT("Rig evaluation failed for frame %d"), FrameIndex));
			continue;
		}

		FTransform GoldHeadPose = FTransform::Identity;
		FTransform NewHeadPose = FTransform::Identity;
		if (Result.bHeadPoseCompared)
		{
			GoldHeadPose = GetHeadPose(Gold, GoldHeadPoseCurves, FrameIndex);
			NewHeadPose = GetHeadPose(New, NewHeadPoseCurves, FrameIndex);

			// AngularDistance uses acos, which gives about 1e-6 deg for identical rotations; identical must be exactly 0
			// (any difference warns on the environment the gold was made on)
			const FQuat GoldRotation = GoldHeadPose.GetRotation();
			const FQuat NewRotation = NewHeadPose.GetRotation();
			Frame.HeadRotationDeltaDeg = GoldRotation == NewRotation ? 0.0f : static_cast<float>(FMath::RadiansToDegrees(GoldRotation.AngularDistance(NewRotation)));
			Frame.HeadTranslationDeltaMm = static_cast<float>(FVector::Distance(GoldHeadPose.GetTranslation(), NewHeadPose.GetTranslation()) * InOptions.HeadTranslationUnitsToMillimetres);
		}

		// Evaluated vertex -> posed vertex in component space (A * B applies A first)
		FTransform GoldVertexTransform = FTransform::Identity;
		FTransform NewVertexTransform = FTransform::Identity;
		if (Result.bHeadPoseApplied)
		{
			GoldVertexTransform = GoldRigToHeadBone * GoldHeadPose * GoldHeadBone;
			NewVertexTransform = NewRigToHeadBone * NewHeadPose * NewHeadBone;
		}

		FDisplacementAccumulator Total;
		TArray<FDisplacementAccumulator> Regions;
		Regions.SetNum(NumRegions);
		TArray<TArray<double>> MeshDistances;
		MeshDistances.SetNum(NumMeshes);

		bool bFiniteFrame = true;
		int32 GlobalVertexOffset = 0;
		int32 MaxMeshArrayIndex = INDEX_NONE;

		for (int32 MeshArrayIndex = 0; MeshArrayIndex < NumMeshes && bFiniteFrame; ++MeshArrayIndex)
		{
			const TArray<FVector>& GoldMesh = GoldVertices[MeshArrayIndex];
			const TArray<FVector>& NewMesh = NewVertices[MeshArrayIndex];
			if (GoldMesh.Num() != NewMesh.Num())
			{
				Result.Errors.Add(FString::Printf(TEXT("Vertex count of mesh '%s' differs between evaluations"), *Setup.MeshNames[MeshArrayIndex]));
				return Result;
			}

			TArray<double>& Distances = MeshDistances[MeshArrayIndex];
			Distances.SetNumUninitialized(GoldMesh.Num());

			for (int32 VertexIndex = 0; VertexIndex < GoldMesh.Num(); ++VertexIndex)
			{
				FVector GoldPosition = GoldMesh[VertexIndex];
				FVector NewPosition = NewMesh[VertexIndex];

				if (Result.bHeadPoseApplied)
				{
					GoldPosition = GoldVertexTransform.TransformPosition(GoldPosition);
					NewPosition = NewVertexTransform.TransformPosition(NewPosition);
				}

				const double Distance = FVector::Distance(GoldPosition, NewPosition) * InOptions.RigUnitsToMillimetres;
				if (!FMath::IsFinite(Distance))
				{
					bFiniteFrame = false;
					break;
				}

				Distances[VertexIndex] = Distance;
				const double PreviousMax = Total.Max;
				Total.Add(Distance, GlobalVertexOffset + VertexIndex);
				if (Total.Max > PreviousMax)
				{
					MaxMeshArrayIndex = MeshArrayIndex;
					Frame.MaxVertexIndex = VertexIndex;
				}

				Regions[MeshArrayIndex].Add(Distance, VertexIndex);
			}

			GlobalVertexOffset += GoldMesh.Num();
		}

		if (!bFiniteFrame)
		{
			// Leave the frame invalid (perceptual_compare also fails on invalid frames) and report it so bSuccess is false
			Result.Errors.Add(FString::Printf(TEXT("Non-finite vertex displacement on frame %d"), FrameIndex));
			continue;
		}

		for (int32 UserRegionIndex = 0; UserRegionIndex < UserRegions.Num(); ++UserRegionIndex)
		{
			const FRegion& Region = UserRegions[UserRegionIndex];
			const TArray<double>& Distances = MeshDistances[Region.MeshArrayIndex];
			FDisplacementAccumulator& Accumulator = Regions[NumMeshes + UserRegionIndex];

			for (const int32 VertexIndex : Region.VertexIndices)
			{
				if (!Distances.IsValidIndex(VertexIndex))
				{
					Result.Errors.Add(FString::Printf(TEXT("Region '%s' vertex index %d is out of range for mesh '%s' with %d vertices"),
						*InOptions.Regions[UserRegionIndex].Name, VertexIndex, *Setup.MeshNames[Region.MeshArrayIndex], Distances.Num()));
					return Result;
				}

				Accumulator.Add(Distances[VertexIndex], VertexIndex);
			}
		}

		Result.NumVertices = GlobalVertexOffset;
		Frame.bValid = true;
		Frame.MaxMm = Total.GetMax();
		Frame.MeanMm = Total.GetMean();
		Frame.RmsMm = Total.GetRms();
		Frame.MaxGlobalVertexIndex = Total.MaxIndex;
		Frame.MaxMeshName = Setup.MeshNames.IsValidIndex(MaxMeshArrayIndex) ? Setup.MeshNames[MaxMeshArrayIndex] : FString();

		for (const FDisplacementAccumulator& Region : Regions)
		{
			Frame.RegionMaxMm.Add(Region.GetMax());
			Frame.RegionMeanMm.Add(Region.GetMean());
			Frame.RegionRmsMm.Add(Region.GetRms());
		}

		if (Result.RegionNumVertices.IsEmpty())
		{
			for (const FDisplacementAccumulator& Region : Regions)
			{
				Result.RegionNumVertices.Add(Region.Count);
			}
		}
	}

	Result.bSuccess = Result.Errors.IsEmpty();

	UE_LOGF(LogMetaHumanPerformance, Display, "Gold comparison of '%ls' and '%ls': %d frames, %d vertices, DNA '%ls', LOD %d, %d errors, %d warnings",
		*InGold->GetPathName(), *InNew->GetPathName(), Result.Frames.Num(), Result.NumVertices, *Result.ReferenceDNAName, Result.LOD, Result.Errors.Num(), Result.Warnings.Num());

	return Result;
}

bool UAnimationGoldComparisonHelper::ExportAnimSequenceToFixture(const UAnimSequence* InAnimSequence, const FString& InJsonPath, const TMap<FString, FString>& InMeta)
{
	using namespace UE::MetaHuman::AnimationGoldComparison::Private;

	TMap<FString, const FFloatCurve*> Curves;
	FString Error;
	if (!GetFloatCurves(InAnimSequence, Curves, Error))
	{
		UE_LOGF(LogMetaHumanPerformance, Error, "Failed to export fixture: %ls", *Error);
		return false;
	}

	FString ReferenceCurveName;
	const TArray<float> FrameTimes = GetReferenceFrameTimes(Curves, ReferenceCurveName);
	if (FrameTimes.IsEmpty())
	{
		UE_LOGF(LogMetaHumanPerformance, Error, "Failed to export fixture: '%ls' has no keys", *InAnimSequence->GetPathName());
		return false;
	}

	FSampledCurves Sampled;
	SampleCurves(Curves, FrameTimes, Sampled);

	const FHeadPoseCurves HeadPoseCurves = FindHeadPoseCurves(Curves);
	const bool bHasHeadPose = HeadPoseCurves.HasAny();
	if (HeadPoseCurves.bIncomplete)
	{
		UE_LOGF(LogMetaHumanPerformance, Error, "Failed to export fixture: '%ls' has incomplete head pose curves", *InAnimSequence->GetPathName());
		return false;
	}

	TArray<FString> CurveNames;
	for (const TPair<FString, TArray<float>>& Pair : Sampled.Values)
	{
		if (!IsHeadPoseCurve(Pair.Key))
		{
			CurveNames.Add(Pair.Key);
		}
	}

	CurveNames.Sort();

	FString Json;
	Json.Reserve(64 + FrameTimes.Num() * (CurveNames.Num() + 6) * 12);
	Json += TEXT("{\n\t\"format_version\": 1,\n\t\"curve_names\": [");

	for (int32 CurveIndex = 0; CurveIndex < CurveNames.Num(); ++CurveIndex)
	{
		Json += CurveIndex > 0 ? TEXT(", ") : TEXT("");
		AppendJsonString(Json, CurveNames[CurveIndex]);
	}

	Json += TEXT("],\n\t\"frame_times\": [");
	for (int32 FrameIndex = 0; FrameIndex < FrameTimes.Num(); ++FrameIndex)
	{
		Json += FrameIndex > 0 ? TEXT(", ") : TEXT("");
		AppendJsonNumber(Json, FrameTimes[FrameIndex]);
	}

	Json += TEXT("],\n\t\"values\": [");
	for (int32 FrameIndex = 0; FrameIndex < FrameTimes.Num(); ++FrameIndex)
	{
		Json += FrameIndex > 0 ? TEXT(",\n\t\t[") : TEXT("\n\t\t[");
		for (int32 CurveIndex = 0; CurveIndex < CurveNames.Num(); ++CurveIndex)
		{
			Json += CurveIndex > 0 ? TEXT(", ") : TEXT("");
			AppendJsonNumber(Json, Sampled.Values[CurveNames[CurveIndex]][FrameIndex]);
		}
		Json += TEXT("]");
	}

	Json += TEXT("\n\t],\n\t\"head_pose\": ");
	if (bHasHeadPose)
	{
		Json += TEXT("[");
		for (int32 FrameIndex = 0; FrameIndex < FrameTimes.Num(); ++FrameIndex)
		{
			Json += FrameIndex > 0 ? TEXT(",\n\t\t[") : TEXT("\n\t\t[");
			bool bFirstPoseValue = true;
			for (const FString& HeadPoseCurveName : HeadPoseCurveNames)
			{
				Json += bFirstPoseValue ? TEXT("") : TEXT(", ");
				// A missing rotation or translation triple is written as identity, see meta "head_pose_missing"
				const TArray<float>* Values = Sampled.Values.Find(HeadPoseCurveName);
				AppendJsonNumber(Json, Values ? (*Values)[FrameIndex] : 0.0);
				bFirstPoseValue = false;
			}
			Json += TEXT("]");
		}
		Json += TEXT("\n\t]");
	}
	else
	{
		Json += TEXT("null");
	}

	TMap<FString, FString> Meta = InMeta;
	Meta.Add(TEXT("source_asset"), InAnimSequence->GetPathName());
	Meta.Add(TEXT("frame_times"), ReferenceCurveName);
	if (bHasHeadPose && !(HeadPoseCurves.bRotation && HeadPoseCurves.bTranslation))
	{
		Meta.Add(TEXT("head_pose_missing"), HeadPoseCurves.bRotation ? TEXT("translation") : TEXT("rotation"));
	}

	Json += TEXT(",\n\t\"meta\": {");
	bool bFirst = true;
	for (const TPair<FString, FString>& Pair : Meta)
	{
		Json += bFirst ? TEXT("\n\t\t") : TEXT(",\n\t\t");
		AppendJsonString(Json, Pair.Key);
		Json += TEXT(": ");
		AppendJsonString(Json, Pair.Value);
		bFirst = false;
	}
	Json += TEXT("\n\t}\n}\n");

	if (!SaveJson(Json, InJsonPath))
	{
		return false;
	}

	UE_LOGF(LogMetaHumanPerformance, Display, "Exported '%ls' (%d frames, %d curves) to fixture '%ls'", *InAnimSequence->GetPathName(), FrameTimes.Num(), CurveNames.Num(), *InJsonPath);
	return true;
}

bool UAnimationGoldComparisonHelper::ComputeControlInfluenceTable(UDNA* InDNA, int32 InLOD, const TArray<FString>& InMeshNames, const UAnimSequence* InOperatingSequence,
																  int32 InNumOperatingFrames, float InDelta, float InRigUnitsToMillimetres, const FString& InJsonPath,
																  TMap<FString, float>& OutWeights)
{
	using namespace UE::MetaHuman::AnimationGoldComparison::Private;

	OutWeights.Reset();

	if (!(InDelta > 0.0f))
	{
		UE_LOGF(LogMetaHumanPerformance, Error, "Control influence delta must be positive, got %f", InDelta);
		return false;
	}

	FRigSetup Setup;
	TArray<FString> Errors;
	if (!SetupRig(InDNA, InLOD, InMeshNames, Setup, Errors))
	{
		UE_LOGF(LogMetaHumanPerformance, Error, "Failed to compute control influence table: %ls", *FString::Join(Errors, TEXT("; ")));
		return false;
	}

	// Operating points: the neutral pose (all controls 0) and optionally evenly spaced frames of an animation,
	// because combination correctives make the influence of a control pose dependent
	TArray<TMap<FString, float>> OperatingPoints;
	OperatingPoints.AddDefaulted();

	if (InOperatingSequence && InNumOperatingFrames > 0)
	{
		TMap<FString, const FFloatCurve*> Curves;
		FString Error;
		if (!GetFloatCurves(InOperatingSequence, Curves, Error))
		{
			UE_LOGF(LogMetaHumanPerformance, Error, "Failed to compute control influence table: %ls", *Error);
			return false;
		}

		FString ReferenceCurveName;
		const TArray<float> FrameTimes = GetReferenceFrameTimes(Curves, ReferenceCurveName);
		const int32 NumOperatingFrames = FMath::Min(InNumOperatingFrames, FrameTimes.Num());

		for (int32 OperatingIndex = 0; OperatingIndex < NumOperatingFrames; ++OperatingIndex)
		{
			const int32 FrameIndex = static_cast<int32>((static_cast<int64>(OperatingIndex) * FrameTimes.Num()) / NumOperatingFrames);
			TMap<FString, float>& Controls = OperatingPoints.AddDefaulted_GetRef();

			for (const TPair<FString, const FFloatCurve*>& Pair : Curves)
			{
				if (IsRawControlCurve(Pair.Key))
				{
					Controls.Add(Pair.Key, Pair.Value->Evaluate(FrameTimes[FrameIndex]));
				}
			}
		}
	}

	for (const FString& ControlName : Setup.RawControlCurveNames)
	{
		OutWeights.Add(ControlName, 0.0f);
	}

	TArray<TArray<FVector>> BaseVertices;
	TArray<TArray<FVector>> PerturbedVertices;

	for (const TMap<FString, float>& OperatingPoint : OperatingPoints)
	{
		if (!EvaluateVertices(Setup, OperatingPoint, InLOD, BaseVertices))
		{
			UE_LOGF(LogMetaHumanPerformance, Error, "Rig evaluation failed while computing control influence table");
			return false;
		}

		for (const FString& ControlName : Setup.RawControlCurveNames)
		{
			TMap<FString, float> Perturbed = OperatingPoint;
			const float* NeutralValue = Setup.NeutralDriverJointControls.Find(ControlName);
			float& Value = Perturbed.FindOrAdd(ControlName, NeutralValue ? *NeutralValue : 0.0f);

			// Raw controls are typically in [0, 1], step away from the upper bound
			const float Step = Value + InDelta <= 1.0f ? InDelta : -InDelta;
			Value += Step;

			if (!EvaluateVertices(Setup, Perturbed, InLOD, PerturbedVertices))
			{
				UE_LOGF(LogMetaHumanPerformance, Error, "Rig evaluation failed for control '%ls' while computing control influence table", *ControlName);
				return false;
			}

			double MaxDistance = 0.0;
			for (int32 MeshArrayIndex = 0; MeshArrayIndex < BaseVertices.Num(); ++MeshArrayIndex)
			{
				const TArray<FVector>& Base = BaseVertices[MeshArrayIndex];
				const TArray<FVector>& Moved = PerturbedVertices[MeshArrayIndex];
				for (int32 VertexIndex = 0; VertexIndex < FMath::Min(Base.Num(), Moved.Num()); ++VertexIndex)
				{
					MaxDistance = FMath::Max(MaxDistance, FVector::Distance(Base[VertexIndex], Moved[VertexIndex]));
				}
			}

			float& Weight = OutWeights.FindChecked(ControlName);
			Weight = FMath::Max(Weight, static_cast<float>(MaxDistance * InRigUnitsToMillimetres / FMath::Abs(Step)));
		}
	}

	if (!InJsonPath.IsEmpty())
	{
		FString Json = TEXT("{\n\t\"format_version\": 1,\n\t\"units\": \"mm_per_unit\",\n\t\"dna\": ");
		AppendJsonString(Json, Setup.DNAName);
		Json += FString::Printf(TEXT(",\n\t\"lod\": %d,\n\t\"num_operating_points\": %d,\n\t\"delta\": "), InLOD, OperatingPoints.Num());
		AppendJsonNumber(Json, InDelta);
		Json += TEXT(",\n\t\"meshes\": [");
		for (int32 MeshArrayIndex = 0; MeshArrayIndex < Setup.MeshNames.Num(); ++MeshArrayIndex)
		{
			Json += MeshArrayIndex > 0 ? TEXT(", ") : TEXT("");
			AppendJsonString(Json, Setup.MeshNames[MeshArrayIndex]);
		}
		Json += TEXT("],\n\t\"weights\": {");

		bool bFirst = true;
		for (const TPair<FString, float>& Pair : OutWeights)
		{
			Json += bFirst ? TEXT("\n\t\t") : TEXT(",\n\t\t");
			AppendJsonString(Json, Pair.Key);
			Json += TEXT(": ");
			AppendJsonNumber(Json, Pair.Value);
			bFirst = false;
		}
		Json += TEXT("\n\t}\n}\n");

		if (!SaveJson(Json, InJsonPath))
		{
			return false;
		}
	}

	return true;
}

bool UAnimationGoldComparisonHelper::SetFloatCurveKeys(UAnimSequence* InAnimSequence, const TArray<FString>& InCurveNames, const TArray<int32>& InNumKeys,
													   const TArray<float>& InTimes, const TArray<float>& InValues)
{
	using namespace UE::MetaHuman::AnimationGoldComparison::Private;

	TMap<FString, const FFloatCurve*> Curves;
	FString Error;
	if (!GetFloatCurves(InAnimSequence, Curves, Error))
	{
		UE_LOGF(LogMetaHumanPerformance, Error, "Failed to set float curve keys: %ls", *Error);
		return false;
	}

	int32 TotalNumKeys = 0;
	bool bValidCounts = InCurveNames.Num() == InNumKeys.Num() && InTimes.Num() == InValues.Num();
	for (const int32 NumKeys : InNumKeys)
	{
		bValidCounts &= NumKeys >= 0;
		TotalNumKeys += FMath::Max(NumKeys, 0);
	}

	if (!bValidCounts || TotalNumKeys != InTimes.Num())
	{
		UE_LOGF(LogMetaHumanPerformance, Error, "Failed to set float curve keys of '%ls': %d curve names, %d key counts with %d keys in total, %d times, %d values",
			*InAnimSequence->GetPathName(), InCurveNames.Num(), InNumKeys.Num(), TotalNumKeys, InTimes.Num(), InValues.Num());
		return false;
	}

	// Build the keys of every curve first, so that nothing is changed if one of the curves does not exist
	TArray<FAnimationCurveIdentifier> CurveIds;
	TArray<TArray<FRichCurveKey>> CurveKeys;
	int32 KeyOffset = 0;
	for (int32 CurveIndex = 0; CurveIndex < InCurveNames.Num(); ++CurveIndex)
	{
		const FFloatCurve* const* Curve = Curves.Find(InCurveNames[CurveIndex]);
		if (!Curve)
		{
			UE_LOGF(LogMetaHumanPerformance, Error, "Failed to set float curve keys: '%ls' has no float curve '%ls'", *InAnimSequence->GetPathName(), *InCurveNames[CurveIndex]);
			return false;
		}

		// Keep interpolation and tangents of the existing keys if the number of keys stays the same
		const int32 NumKeys = InNumKeys[CurveIndex];
		TArray<FRichCurveKey> Keys = (*Curve)->FloatCurve.GetConstRefOfKeys();
		if (Keys.Num() != NumKeys)
		{
			Keys.Reset();
			Keys.SetNum(NumKeys);
		}

		for (int32 KeyIndex = 0; KeyIndex < NumKeys; ++KeyIndex)
		{
			Keys[KeyIndex].Time = InTimes[KeyOffset + KeyIndex];
			Keys[KeyIndex].Value = InValues[KeyOffset + KeyIndex];
		}

		KeyOffset += NumKeys;
		CurveIds.Emplace((*Curve)->GetName(), ERawCurveTrackTypes::RCT_Float);
		CurveKeys.Add(MoveTemp(Keys));
	}

	constexpr bool bShouldTransact = false;
	IAnimationDataController& Controller = InAnimSequence->GetController();

	// Changes to an animation sequence must be inside a bracket, see UMetaHumanPerformanceExportUtils::RecordAnimationSequence
	Controller.OpenBracket(NSLOCTEXT("AnimationGoldComparisonHelper", "SetFloatCurveKeys_Bracket", "Setting Float Curve Keys"), bShouldTransact);

	bool bSuccess = true;
	for (int32 CurveIndex = 0; CurveIndex < CurveIds.Num(); ++CurveIndex)
	{
		if (!Controller.SetCurveKeys(CurveIds[CurveIndex], CurveKeys[CurveIndex], bShouldTransact))
		{
			UE_LOGF(LogMetaHumanPerformance, Error, "Failed to set the keys of float curve '%ls' of '%ls'", *InCurveNames[CurveIndex], *InAnimSequence->GetPathName());
			bSuccess = false;
		}
	}

	Controller.CloseBracket(bShouldTransact);

	return bSuccess;
}

UDNA* UAnimationGoldComparisonHelper::LoadDNAFromFile(const FString& InDNAFilePath)
{
	if (!FPaths::FileExists(InDNAFilePath))
	{
		UE_LOGF(LogMetaHumanPerformance, Error, "DNA file '%ls' does not exist", *InDNAFilePath);
		return nullptr;
	}

	UDNA* DNA = ReadDNAAssetFromFile(InDNAFilePath, GetTransientPackage());
	if (!DNA)
	{
		UE_LOGF(LogMetaHumanPerformance, Error, "Failed to read DNA file '%ls'", *InDNAFilePath);
	}

	return DNA;
}

TMap<FString, FString> UAnimationGoldComparisonHelper::GetTestEnvironment()
{
	TMap<FString, FString> Environment;
	Environment.Add(TEXT("gpu"), GRHIAdapterName);
	Environment.Add(TEXT("gpu_vendor_id"), FString::Printf(TEXT("%04x"), GRHIVendorId));
	Environment.Add(TEXT("gpu_device_id"), FString::Printf(TEXT("%04x"), GRHIDeviceId));
	Environment.Add(TEXT("driver"), GRHIAdapterUserDriverVersion);
	Environment.Add(TEXT("driver_internal"), GRHIAdapterInternalDriverVersion);
	Environment.Add(TEXT("rhi"), FApp::GetGraphicsRHI());
#if defined(__clang__)
	Environment.Add(TEXT("compiler"), FString::Printf(TEXT("Clang %hs"), __clang_version__));
#elif defined(_MSC_VER) && !defined(__INTELLISENSE__)
	{
		// Same format as the "Compiled with Visual C++" line of the log, e.g. 19.50.35740.00
		const FString Version = FString::Printf(TEXT("%d"), _MSC_FULL_VER);
		Environment.Add(TEXT("compiler"), FString::Printf(TEXT("Visual C++ %s.%s.%s.%02d"), *Version.Mid(0, 2), *Version.Mid(2, 2), *Version.Mid(4), _MSC_BUILD));
	}
#else
	Environment.Add(TEXT("compiler"), TEXT("unknown"));
#endif
	Environment.Add(TEXT("os"), FPlatformMisc::GetOSVersion());
	Environment.Add(TEXT("cpu"), FPlatformMisc::GetCPUBrand().TrimStartAndEnd());
	Environment.Add(TEXT("engine_version"), FEngineVersion::Current().ToString());
	return Environment;
}
