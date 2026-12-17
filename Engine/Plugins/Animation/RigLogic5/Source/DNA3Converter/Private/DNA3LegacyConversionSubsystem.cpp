// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DNA3LegacyConversionSubsystem.h"

#include "DNA3Asset.h"
#include "DNA3AssetFactory.h"
#include "DNA3ImportSteps.h"
#include "DNA3ScriptCalls.h"
#include "DNA.h"

#include "Engine/SkeletalMesh.h"
#include "IAssetTools.h"
#include "Misc/NamePermissionList.h"
#include "Misc/PackageName.h"
#include "Templates/Casts.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(DNA3LegacyConversionSubsystem)

namespace UE::DNA3Converter::Private
{
	using UE::DNA3Editor::Private::OffTheGameThread;
	using UE::DNA3Editor::Private::PermittedOf;
	using UE::DNA3Editor::Private::Refuse;
	using UE::DNA3Editor::Private::VirtualPathOf;

	static FString ListedPathsOf(const TArray<USkeletalMesh*>& Meshes)
	{
		TArray<FString> Paths;
		for (const USkeletalMesh* Mesh : Meshes)
		{
			Paths.Add(VirtualPathOf(Mesh->GetPathName()));
		}
		return Paths.IsEmpty() ? FString(TEXT("no mesh")) : FString::Join(Paths, TEXT(", "));
	}

	// What a conversion of the preflight would make, or the first check that refused it: ValidationRefused where
	// the converted image failed its load or structural gates, ConversionRefused for any other refusal, NotPermitted where a
	// package it would write is outside the writable folders. Never raised.
	static FDNA3ScriptResult VerdictOf(const FDNA3LegacyPreflight& Checked)
	{
		FDNA3ScriptResult Result;
		Result.Report = Checked.Source.Report;
		if (!Checked.Refusal.IsEmpty() || Checked.ConvertedFrom == nullptr)
		{
			Result.Status = Checked.Source.Report.Refusal != EDNA3ImportRefusal::None ? EDNA3ScriptStatus::ValidationRefused : EDNA3ScriptStatus::ConversionRefused;
			Result.Message = Checked.Refusal;
			return Result;
		}
		TArray<FString> Written = {Checked.PackageName};
		for (const USkeletalMesh* Mesh : Checked.Meshes)
		{
			Written.Add(Mesh->GetOutermost()->GetName());
		}
		const TSharedRef<FPathPermissionList>& Writable = IAssetTools::Get().GetWritableFolderPermissionList();
		for (const FString& Package : Written)
		{
			if (!Writable->PassesStartsWithFilter(FStringView(Package)))
			{
				Result.Status = EDNA3ScriptStatus::NotPermitted;
				Result.Message = FString::Printf(TEXT("%s is outside the writable folders; nothing is converted"), *VirtualPathOf(Package));
				return Result;
			}
		}
		Result.Message = FString::Printf(TEXT("%s converts into %s%s, attached to %s"), *VirtualPathOf(Checked.ConvertedFrom->GetPathName()),
			*VirtualPathOf(Checked.PackageName), Checked.Earlier != nullptr ? TEXT(" over its earlier conversion") : TEXT(""), *ListedPathsOf(Checked.Meshes));
		if (const UDNA* Legacy = Cast<UDNA>(Checked.ConvertedFrom))
		{
			const FString Carried = UE::DNA3Converter::DescribeCarried(UE::DNA3Converter::LODLimitOf(Legacy->DNAConfig));
			if (!Carried.IsEmpty())
			{
				Result.Message += FString::Printf(TEXT("; its legacy LOD limit carried: %s"), *Carried);
			}
		}
		return Result;
	}
}

FDNA3ScriptResult UDNA3LegacyConversionSubsystem::PreflightLegacyDNA(UObject* LegacyObject)
{
	using namespace UE::DNA3Converter::Private;

	if (!IsInGameThread())
	{
		return OffTheGameThread();
	}
	FDNA3ScriptResult Ready = PermittedOf(LegacyObject);
	if (Ready.Status != EDNA3ScriptStatus::Ok)
	{
		return Ready;
	}
	const FDNA3LegacyDNAConverter Converter;
	return VerdictOf(Converter.Preflight(LegacyObject));
}

UDNA3AsyncResult* UDNA3LegacyConversionSubsystem::ConvertLegacyDNA(UObject* LegacyObject, const FDNA3LegacyConversionConfig& Config)
{
	using namespace UE::DNA3Converter::Private;

	// NewObject and the completion are the game thread's.
	if (!IsInGameThread())
	{
		return nullptr;
	}
	UDNA3AsyncResult* Pending = NewObject<UDNA3AsyncResult>();
	FDNA3ScriptResult Ready = PermittedOf(LegacyObject);
	if (Ready.Status == EDNA3ScriptStatus::Ok && (!FMath::IsFinite(Config.HalfRotationTolerance) || Config.HalfRotationTolerance < 0.0f))
	{
		Ready = Refuse(EDNA3ScriptStatus::InvalidArgument, FString::Printf(TEXT("half_rotation_tolerance is %f; 0 or more passes"), Config.HalfRotationTolerance), true);
	}
	if (Ready.Status != EDNA3ScriptStatus::Ok)
	{
		Pending->Complete(MoveTemp(Ready));
		return Pending;
	}

	FDNA3LegacyDNAConverter Converter;
	Converter.ConversionConfig = Config;
	UE::DNA3Editor::Private::FCapturedLines Captured;
	const FDNA3LegacyPreflight Checked = Converter.Preflight(LegacyObject, &Captured);
	FDNA3ScriptResult Result = VerdictOf(Checked);
	if (Result.Status != EDNA3ScriptStatus::Ok)
	{
		Pending->Complete(MoveTemp(Result));
		return Pending;
	}
	const TStrongObjectPtr<UDNA3AssetFactory> Factory(UE::DNA3Converter::MakeFactoryAskingNobody());
	const FDNA3LegacyConversion Conversion = Converter.ConvertAndAttach(Checked, *Factory, &Captured);
	Result.Report = Conversion.Imported.Report;
	if (Conversion.Imported.Asset == nullptr)
	{
		// The coordinate system conversion is a step of the legacy conversion.
		const EDNA3ImportRefusal Refusal = Conversion.Imported.Report.Refusal;
		Result.Status = Refusal == EDNA3ImportRefusal::None || Refusal == EDNA3ImportRefusal::CoordinateSystem ? EDNA3ScriptStatus::ConversionRefused : EDNA3ScriptStatus::ValidationRefused;
		Result.Message = Captured.Lines.IsEmpty() ? FString::Printf(TEXT("%s was not imported"), *VirtualPathOf(Checked.PackageName)) : Captured.Lines;
		Pending->Complete(MoveTemp(Result));
		return Pending;
	}
	Result.Assets.Add(Conversion.Imported.Asset);
	for (USkeletalMesh* Mesh : Conversion.Attached)
	{
		Result.Assets.Add(Mesh);
	}
	if (!Conversion.bSaved || Conversion.Attached.Num() < Checked.Meshes.Num())
	{
		Result.Status = EDNA3ScriptStatus::SaveRefused;
		Result.Message = Captured.Lines;
		Pending->Complete(MoveTemp(Result));
		return Pending;
	}
	Result.Message = FString::Printf(TEXT("%s converted into %s, saved, attached to %s"), *VirtualPathOf(Checked.ConvertedFrom->GetPathName()),
		*VirtualPathOf(Conversion.Imported.Asset->GetPathName()), *ListedPathsOf(Conversion.Attached));
	Pending->Complete(MoveTemp(Result));
	return Pending;
}

UDNA3ProjectConversionResult* UDNA3LegacyConversionSubsystem::ConvertProject(const FDNA3ProjectConversionConfig& Config)
{
	using namespace UE::DNA3Converter::Private;

	if (!IsInGameThread())
	{
		return nullptr;
	}
	UDNA3ProjectConversionResult* Pending = NewObject<UDNA3ProjectConversionResult>();
	const TSharedRef<FPathPermissionList>& Readable = IAssetTools::Get().GetFolderPermissionList();
	const TSharedRef<FPathPermissionList>& Writable = IAssetTools::Get().GetWritableFolderPermissionList();
	const TArray<FString> Searched = Config.Paths.IsEmpty() ? TArray<FString>{TEXT("/Game")} : Config.Paths;
	for (const FString& Path : Searched)
	{
		if (!FPackageName::IsValidPath(Path))
		{
			Pending->SetError(UE::DNA3Module::DescribeScriptResult(Refuse(EDNA3ScriptStatus::InvalidArgument, FString::Printf(TEXT("%s is no content path"), *Path), true)));
			return Pending;
		}
		// A dry run writes nothing: the folders a script reads pass it.
		if (!(Config.bDryRun ? Readable : Writable)->PassesStartsWithFilter(FStringView(Path)))
		{
			Pending->SetError(UE::DNA3Module::DescribeScriptResult(Refuse(EDNA3ScriptStatus::NotPermitted, FString::Printf(TEXT("%s is outside the %s folders"), *VirtualPathOf(Path), Config.bDryRun ? TEXT("permitted") : TEXT("writable")), true)));
			return Pending;
		}
	}
	Pending->Complete(UE::DNA3Converter::ConvertProject(Config));
	return Pending;
}
