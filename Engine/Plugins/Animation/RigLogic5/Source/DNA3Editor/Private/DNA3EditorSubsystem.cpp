// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DNA3EditorSubsystem.h"

#include "DNA3Asset.h"
#include "DNA3AssetFactory.h"
#include "DNA3AssetImportData.h"
#include "DNA3AssetUserData.h"
#include "DNA3CoordinateConvention.h"
#include "DNA3Image.h"
#include "DNA3ImportDialogModel.h"
#include "DNA3ImportOptions.h"
#include "DNA3ImportSteps.h"
#include "DNA3ObjectCensus.h"
#include "DNA3RigLODs.h"
#include "DNA3ScriptCalls.h"
#include "RL5Configuration.h"
#include "RL5SharedRig.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "ContentBrowserDataSubsystem.h"
#include "Engine/Engine.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/FileManager.h"
#include "IAssetTools.h"
#include "IContentBrowserDataModule.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Misc/FileHelper.h"
#include "Misc/NamePermissionList.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "UObject/Class.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Types.h>

#include UE_INLINE_GENERATED_CPP_BY_NAME(DNA3EditorSubsystem)

namespace UE::DNA3Editor::Private
{
	static_assert(static_cast<uint32>(EDNA3ValidationTier::None) == static_cast<uint32>(dna3::ValidationTier::None));
	static_assert(static_cast<uint32>(EDNA3ValidationTier::Header) == static_cast<uint32>(dna3::ValidationTier::Header));
	static_assert(static_cast<uint32>(EDNA3ValidationTier::IndexTable) == static_cast<uint32>(dna3::ValidationTier::IndexTable));
	static_assert(static_cast<uint32>(EDNA3ValidationTier::UnitLayout) == static_cast<uint32>(dna3::ValidationTier::UnitLayout));
	static_assert(static_cast<uint32>(EDNA3ValidationTier::Hash) == static_cast<uint32>(dna3::ValidationTier::Hash));
	static_assert(static_cast<uint32>(EDNA3ValidationTier::OrdinalCounters) == static_cast<uint32>(dna3::ValidationTier::OrdinalCounters));
	static_assert(static_cast<uint32>(EDNA3ValidationTier::Padding) == static_cast<uint32>(dna3::ValidationTier::Padding));
	static_assert(static_cast<uint32>(EDNA3ValidationTier::Structural) == static_cast<uint32>(dna3::ValidationTier::Structural));
	static_assert(static_cast<uint32>(EDNA3ValidationTier::All) == static_cast<uint32>(dna3::ValidationTier::All));
	static_assert((static_cast<uint32>(EDNA3ValidationTier::Semantic) & static_cast<uint32>(dna3::ValidationTier::All)) == 0, "Semantic is no tier of the library");

	constexpr int32 MaxMaxNumIssues = 100000;

	// The library's mask, whether the semantic walk runs, and the issues kept, from a script's arguments.
	struct FAskedValidation
	{
		dna3::ValidationTier Tiers = dna3::ValidationTier::None;
		bool bSemantic = false;
		int32 MaxNumIssues = 0;
	};

	FDNA3ScriptResult Refuse(EDNA3ScriptStatus Status, const FString& Message, bool bRaise)
	{
		FDNA3ScriptResult Result;
		Result.Status = Status;
		Result.Message = Message;
		// RaiseScriptError is game thread only; NotOnGameThread is returned alone.
		if (bRaise && IsInGameThread())
		{
			UKismetSystemLibrary::RaiseScriptError(UE::DNA3Module::DescribeScriptResult(Result));
		}
		return Result;
	}

	FDNA3ScriptResult OffTheGameThread()
	{
		return Refuse(EDNA3ScriptStatus::NotOnGameThread, TEXT("the call runs on the game thread alone"), false);
	}

	// Unset, with the refusal raised, for an unknown tier, None or a MaxNumIssues below 1; Note says what was added or held.
	static TOptional<FAskedValidation> AskedOf(const TArray<EDNA3ValidationTier>& Tiers, int32 MaxNumIssues, FString& Note)
	{
		if (MaxNumIssues < 1)
		{
			Refuse(EDNA3ScriptStatus::InvalidArgument, FString::Printf(TEXT("max_num_issues is %d; 1 or more passes"), MaxNumIssues), true);
			return {};
		}
		const bool bHeldToTheCeiling = MaxNumIssues > MaxMaxNumIssues;
		FAskedValidation Asked;
		Asked.MaxNumIssues = bHeldToTheCeiling ? MaxMaxNumIssues : MaxNumIssues;
		if (bHeldToTheCeiling)
		{
			Note = FString::Printf(TEXT("max_num_issues held to %d."), MaxMaxNumIssues);
		}
		if (Tiers.IsEmpty())
		{
			Asked.Tiers = dna3::ValidationTier::All;
			Asked.bSemantic = true;
			return Asked;
		}
		const UEnum* Enum = StaticEnum<EDNA3ValidationTier>();
		for (const EDNA3ValidationTier Tier : Tiers)
		{
			if (!Enum->IsValidEnumValue(static_cast<int64>(Tier)))
			{
				Refuse(EDNA3ScriptStatus::InvalidArgument, FString::Printf(TEXT("tier %d is no DNA3ValidationTier"), static_cast<int32>(Tier)), true);
				return {};
			}
			if (Tier == EDNA3ValidationTier::None)
			{
				Refuse(EDNA3ScriptStatus::InvalidArgument, TEXT("tier None selects no tier: name the tiers to run, or none for an import's"), true);
				return {};
			}
			if (Tier == EDNA3ValidationTier::Semantic)
			{
				Asked.bSemantic = true;
				continue;
			}
			Asked.Tiers = Asked.Tiers | static_cast<dna3::ValidationTier>(static_cast<uint32>(Tier));
		}
		if (Asked.bSemantic && (Asked.Tiers & dna3::ValidationTier::Structural) != dna3::ValidationTier::Structural)
		{
			Note += FString(Note.IsEmpty() ? TEXT("") : TEXT(" ")) + TEXT("Semantic runs behind the Structural tiers, added.");
		}
		return Asked;
	}

	// Ok, ImageStreamed for a unit not resident, else ValidationRefused, over the report.
	static FDNA3ScriptResult ResultOf(FDNA3ImportReport&& Report, const FString& Note)
	{
		FDNA3ScriptResult Result;
		Result.Message = Note;
		if (Report.Refusal != EDNA3ImportRefusal::None)
		{
			const bool bStreamed = Report.Verdict == UTF8_TO_TCHAR(dna3::statusName(dna3::Status::UnitNotResident));
			Result.Status = bStreamed ? EDNA3ScriptStatus::ImageStreamed : EDNA3ScriptStatus::ValidationRefused;
			Result.Message = FString::Printf(TEXT("the image failed the %s gates: %s%s%s"), *StaticEnum<EDNA3ImportRefusal>()->GetNameStringByValue(static_cast<int64>(Report.Refusal)),
				*Report.Verdict, Note.IsEmpty() ? TEXT("") : TEXT(". "), *Note);
		}
		Result.Report = MoveTemp(Report);
		return Result;
	}

	bool IsReadable(const UObject& Asset)
	{
		return IAssetTools::Get().IsAssetVisible(FAssetData(&Asset));
	}

	bool IsWritable(const UObject& Object)
	{
		return IAssetTools::Get().GetWritableFolderPermissionList()->PassesStartsWithFilter(FStringView(Object.GetPackage()->GetName()));
	}

	FString VirtualPathOf(const FString& InternalPath)
	{
		UContentBrowserDataSubsystem* ContentBrowserData = IContentBrowserDataModule::Get().GetSubsystem();
		if (ContentBrowserData == nullptr)
		{
			return InternalPath;
		}
		TStringBuilder<256> Virtual;
		ContentBrowserData->ConvertInternalPathToVirtual(InternalPath, Virtual);
		return FString(Virtual.ToView());
	}

	FDNA3ScriptResult PermittedOf(const UObject* Object)
	{
		if (Object == nullptr)
		{
			return Refuse(EDNA3ScriptStatus::InvalidArgument, TEXT("no asset was given"), true);
		}
		if (!IsReadable(*Object))
		{
			return Refuse(EDNA3ScriptStatus::NotPermitted, FString::Printf(TEXT("%s is outside the permitted folders"), *VirtualPathOf(Object->GetPathName())), true);
		}
		return FDNA3ScriptResult();
	}

	FDNA3ScriptResult ReadinessOf(const UDNA3Asset* Asset, bool bRaise)
	{
		FDNA3ScriptResult Permitted = PermittedOf(Asset);
		if (Permitted.Status != EDNA3ScriptStatus::Ok)
		{
			return Permitted;
		}
		if (Asset->HasAnyFlags(RF_NeedLoad | RF_NeedPostLoad))
		{
			return Refuse(EDNA3ScriptStatus::AssetNotLoaded, FString::Printf(TEXT("%s still needs its load"), *Asset->GetPathName()), bRaise);
		}
		if (!Asset->GetImage().IsValid())
		{
			return Refuse(EDNA3ScriptStatus::NoImage, FString::Printf(TEXT("%s holds no image: import one"), *Asset->GetPathName()), bRaise);
		}
		return FDNA3ScriptResult();
	}
}

FDNA3ScriptResult UDNA3EditorSubsystem::ValidateFile(const FString& Filename, const TArray<EDNA3ValidationTier>& Tiers, int32 MaxNumIssues)
{
	using namespace UE::DNA3Editor::Private;

	if (!IsInGameThread())
	{
		return OffTheGameThread();
	}
	FString Note;
	const TOptional<FAskedValidation> Asked = AskedOf(Tiers, MaxNumIssues, Note);
	if (!Asked.IsSet())
	{
		return Refuse(EDNA3ScriptStatus::InvalidArgument, TEXT("the tiers or max_num_issues"), false);
	}
	TArray<uint8> Bytes;
	if (Filename.IsEmpty() || !FFileHelper::LoadFileToArray(Bytes, *Filename) || Bytes.IsEmpty())
	{
		return Refuse(EDNA3ScriptStatus::FileNotRead, FString::Printf(TEXT("%s could not be read, or is empty"), *Filename), false);
	}
	// The image made under fewer tiers than an import's ends here unread.
	FDNA3ImportedImage Imported = FDNA3Image::Import(MoveTemp(Bytes), Asked->Tiers, Asked->bSemantic, Asked->MaxNumIssues);
	return ResultOf(MoveTemp(Imported.Report), Note);
}

FDNA3ScriptResult UDNA3EditorSubsystem::ValidateAsset(const UDNA3Asset* Asset, const TArray<EDNA3ValidationTier>& Tiers, int32 MaxNumIssues)
{
	using namespace UE::DNA3Editor::Private;

	if (!IsInGameThread())
	{
		return OffTheGameThread();
	}
	FString Note;
	const TOptional<FAskedValidation> Asked = AskedOf(Tiers, MaxNumIssues, Note);
	if (!Asked.IsSet())
	{
		return Refuse(EDNA3ScriptStatus::InvalidArgument, TEXT("the tiers or max_num_issues"), false);
	}
	FDNA3ScriptResult Ready = ReadinessOf(Asset, false);
	if (Ready.Status != EDNA3ScriptStatus::Ok)
	{
		return Ready;
	}
	const FDNA3ImageLock<UE::DNA3Module::FFixedResidency> Locked = Asset->GetImage()->TryLock();
	if (!Locked.IsValid())
	{
		return Refuse(EDNA3ScriptStatus::ImageLocked, TEXT("a fetch or another holder has the image locked: call again"), false);
	}
	return ResultOf(UE::DNA3Module::ValidateForImport(Locked, Asked->Tiers, Asked->bSemantic, Asked->MaxNumIssues), Note);
}

UDNA3AsyncResult* UDNA3EditorSubsystem::ImportFile(const FString& Filename, const FString& DestinationPath, const FString& AssetName, const UDNA3ImportOptions* Options)
{
	using namespace UE::DNA3Editor::Private;

	if (!IsInGameThread())
	{
		return nullptr;
	}
	UDNA3AsyncResult* Pending = NewObject<UDNA3AsyncResult>();
	const UDNA3ImportOptions& Asked = Options != nullptr ? *Options : *GetDefault<UDNA3ImportOptions>();
	const FString PackageName = DestinationPath / AssetName;
	FText Reason;
	// A read-only root (/Temp/, /Memory/) holds no package a save writes: refused, the engine's reason said.
	if (Filename.IsEmpty() || AssetName.IsEmpty() || !FName::IsValidXName(AssetName, INVALID_OBJECTNAME_CHARACTERS INVALID_LONGPACKAGE_CHARACTERS, &Reason)
		|| !FPackageName::IsValidLongPackageName(PackageName, false, &Reason))
	{
		Pending->Complete(Refuse(EDNA3ScriptStatus::InvalidArgument, FString::Printf(TEXT("%s names no asset a package can hold%s%s"), *PackageName, Reason.IsEmpty() ? TEXT("") : TEXT(": "), *Reason.ToString()), true));
		return Pending;
	}
	if (!IAssetTools::Get().GetWritableFolderPermissionList()->PassesStartsWithFilter(DestinationPath))
	{
		Pending->Complete(Refuse(EDNA3ScriptStatus::NotPermitted, FString::Printf(TEXT("%s is outside the writable folders"), *DestinationPath), true));
		return Pending;
	}
	UPackage* Existing = FindPackage(nullptr, *PackageName);
	const UObject* Held = Existing != nullptr ? StaticFindObjectFast(UObject::StaticClass(), Existing, FName(*AssetName)) : nullptr;
	if (Held != nullptr && !Held->IsA<UDNA3Asset>())
	{
		Pending->Complete(Refuse(EDNA3ScriptStatus::DestinationHeldByAnother, FString::Printf(TEXT("%s holds a %s"), *Held->GetPathName(), *Held->GetClass()->GetName()), false));
		return Pending;
	}
	const UDNA3Asset* HeldAsset = Cast<UDNA3Asset>(Held);
	if (HeldAsset != nullptr && HeldAsset->GetImage().IsValid() && HeldAsset->GetImage()->IsLocked())
	{
		Pending->Complete(Refuse(EDNA3ScriptStatus::ImageLocked, FString::Printf(TEXT("%s has its image locked: call again"), *HeldAsset->GetPathName()), false));
		return Pending;
	}

	FCapturedLines Captured;
	const FDNA3ImportSource Source = UDNA3AssetFactory::ReadSource(Filename, &Captured);
	FDNA3ScriptResult Result = VerdictOf(Source, FDNA3ImportDialogModel(Source, Asked));
	if (Result.Status == EDNA3ScriptStatus::Ok)
	{
		UDNA3AssetFactory* Factory = NewObject<UDNA3AssetFactory>(GetTransientPackage());
		const FDNA3ImportResult Imported = Factory->ImportTicked(Source, {}, Asked, UDNA3Asset::StaticClass(), [&PackageName]()
		{
			UPackage* Package = CreatePackage(*PackageName);
			Package->FullyLoad();
			return Package;
		}, FName(*AssetName), RF_Public | RF_Standalone | RF_Transactional, nullptr, &Captured);
		Result.Report = Imported.Report;
		if (Imported.Asset != nullptr)
		{
			if (Imported.bCreated)
			{
				FAssetRegistryModule::AssetCreated(Imported.Asset);
			}
			Imported.Asset->MarkPackageDirty();
			Result.Assets.Add(Imported.Asset);
		}
		else
		{
			Result.Status = Imported.Report.Refusal == EDNA3ImportRefusal::CoordinateSystem ? EDNA3ScriptStatus::CoordinateSystemRefused : EDNA3ScriptStatus::ValidationRefused;
			Result.Message = Captured.Lines;
			// A package this call made for an asset it did not make is left as no package.
			UPackage* Made = Existing == nullptr ? FindPackage(nullptr, *PackageName) : nullptr;
			if (Made != nullptr)
			{
				Made->MarkAsGarbage();
			}
		}
	}
	// A refused subject is the completed error alone: an await raises it, and the report stays on the result.
	Pending->Complete(MoveTemp(Result));
	return Pending;
}

FDNA3AssetMetadata UDNA3EditorSubsystem::GetMetadata(const UDNA3Asset* Asset)
{
	using namespace UE::DNA3Editor::Private;

	FDNA3AssetMetadata Metadata;
	if (!IsInGameThread())
	{
		Metadata.Result = OffTheGameThread();
		return Metadata;
	}
	Metadata.Result = PermittedOf(Asset);
	if (Metadata.Result.Status != EDNA3ScriptStatus::Ok)
	{
		return Metadata;
	}
	if (const UDNA3AssetImportData* Recorded = Asset->AssetImportData)
	{
		Metadata.DatabaseId = Recorded->DatabaseId;
		Metadata.AssetId = Recorded->AssetId;
		Metadata.DatabaseName = Recorded->DatabaseName;
		Metadata.AssetName = Recorded->AssetName;
		Metadata.NumLODs = static_cast<int32>(Recorded->NumLODs);
		Metadata.NumFragments = static_cast<int32>(Recorded->NumFragments);
		for (const uint32 FragmentId : Recorded->FragmentIds)
		{
			Metadata.FragmentIds.Add(FragmentId);
		}
		Metadata.CoordinateSystem = Recorded->CoordinateSystem;
		Metadata.DNA3Revision = Recorded->DNA3Revision;
		Metadata.DNA3ToolsRevision = Recorded->DNA3ToolsRevision;
		Metadata.ConvertedFrom = Recorded->ConvertedFrom;
		Metadata.SourceFilename = Recorded->GetFirstFilename();
	}
	Metadata.Composition = FDNA3PersistentId(Asset->GetComposition());
	const TOptional<uint64> Fingerprint = Asset->GetSchemaFingerprint();
	Metadata.bHasSchemaFingerprint = Fingerprint.IsSet();
	Metadata.SchemaFingerprint = Fingerprint.IsSet() ? FString::Printf(TEXT("%016llx"), static_cast<unsigned long long>(*Fingerprint)) : FString();
	Metadata.bLoadedFromCookedPackage = Asset->IsLoadedFromCookedPackage();
	const TOptional<FRL5Configuration> Configuration = FRL5Configuration::OfAsset(*Asset, nullptr);
	const ERL5FloatingPointType FloatingPointType = Configuration.IsSet() ? Configuration->FloatingPointType : FRL5Configuration(Asset->GetComposition(), nullptr).FloatingPointType;
	Metadata.FloatingPointType = StaticEnum<ERL5FloatingPointType>()->GetNameStringByValue(static_cast<int64>(FloatingPointType));

	Metadata.Result = ReadinessOf(Asset, false);
	if (Metadata.Result.Status != EDNA3ScriptStatus::Ok)
	{
		return Metadata;
	}
	const TSharedPtr<const FDNA3Image> Image = Asset->GetImage();
	const FDNA3ImageLock<UE::DNA3Module::FFixedResidency> Locked = Image->TryLock();
	if (!Locked.IsValid())
	{
		Metadata.Result = Refuse(EDNA3ScriptStatus::ImageLocked, TEXT("a fetch or another holder has the image locked: call again"), false);
		return Metadata;
	}
	Metadata.bStreamed = Locked->IsStreamed();
	Metadata.NumRigLODs = static_cast<int32>(UE::DNA3Module::NumRigLODsOf(Locked->GetDNA(), Asset->GetComposition()));
	for (const dna3::Fragment* Fragment : FragmentsOf(Locked->GetDNA()))
	{
		const UE::DNA3Editor::FUnitCensus Census = UE::DNA3Editor::CountResidentUnits(*Fragment);
		Metadata.NumResidentUnits += Census.Num;
		Metadata.NumResidentBytes += Census.Size;
	}
	const TConstArrayView<uint8> Bytes = Image->GetBytes();
	Metadata.NumImageBytes = Bytes.Num();
	if (!Metadata.bStreamed)
	{
		Metadata.ImageHash = FSHA1::HashBuffer(Bytes.GetData(), static_cast<uint64>(Bytes.Num())).ToString();
	}
	return Metadata;
}

FDNA3ScriptResult UDNA3EditorSubsystem::ExportImage(const UDNA3Asset* Asset, const FString& Filename)
{
	using namespace UE::DNA3Editor::Private;

	if (!IsInGameThread())
	{
		return OffTheGameThread();
	}
	FText Reason;
	if (Filename.IsEmpty() || !FPaths::ValidatePath(Filename, &Reason))
	{
		return Refuse(EDNA3ScriptStatus::InvalidArgument, FString::Printf(TEXT("%s names no file: %s"), *Filename, *Reason.ToString()), true);
	}
	FDNA3ScriptResult Ready = ReadinessOf(Asset, true);
	if (Ready.Status != EDNA3ScriptStatus::Ok)
	{
		return Ready;
	}
	if (!IAssetTools::Get().CanExportAssets({FAssetData(Asset)}))
	{
		return Refuse(EDNA3ScriptStatus::NotPermitted, FString::Printf(TEXT("%s is not exported: the editor's export permission refuses its class or package"), *Asset->GetPathName()), true);
	}
	if (IFileManager::Get().FileExists(*Filename) && IFileManager::Get().IsReadOnly(*Filename))
	{
		return Refuse(EDNA3ScriptStatus::NotPermitted, FString::Printf(TEXT("%s is read-only"), *Filename), true);
	}
	const TSharedPtr<const FDNA3Image> Image = Asset->GetImage();
	const FDNA3ImageLock<UE::DNA3Module::FFixedResidency> Locked = Image->TryLock();
	if (!Locked.IsValid())
	{
		return Refuse(EDNA3ScriptStatus::ImageLocked, TEXT("a fetch or another holder has the image locked: call again"), true);
	}
	if (Locked->IsStreamed())
	{
		return Refuse(EDNA3ScriptStatus::ImageStreamed, FString::Printf(TEXT("%s holds a streamed image: an export writes a whole image alone"),*Asset->GetPathName()), true);
	}
	const TConstArrayView<uint8> Bytes = Image->GetBytes();
	if (!FFileHelper::SaveArrayToFile(TArrayView64<const uint8>(Bytes.GetData(), Bytes.Num()), *Filename))
	{
		return Refuse(EDNA3ScriptStatus::SaveRefused, FString::Printf(TEXT("%s could not be written"), *Filename), true);
	}
	return FDNA3ScriptResult();
}

FRL5ResidencyStatsResult UDNA3EditorSubsystem::GetResidencyStats(const UDNA3Asset* Asset)
{
	using namespace UE::DNA3Editor::Private;

	FRL5ResidencyStatsResult Read;
	if (!IsInGameThread())
	{
		Read.Result = OffTheGameThread();
		return Read;
	}
	Read.Result = PermittedOf(Asset);
	if (Read.Result.Status != EDNA3ScriptStatus::Ok)
	{
		return Read;
	}
	TOptional<FRL5ResidencyStats> Stats = UE::RL5Module::GetResidencyStats(*Asset);
	if (!Stats.IsSet())
	{
		Read.Result = Refuse(EDNA3ScriptStatus::NoResidency, FString::Printf(TEXT("no residency of %s stands: a node bound to it or evaluate_once makes one"), *VirtualPathOf(Asset->GetPathName())), false);
		return Read;
	}
	Read.Stats = MoveTemp(Stats.GetValue());
	Read.Stats.AssetPath = VirtualPathOf(Read.Stats.AssetPath);
	return Read;
}

FRL5ResidencyListResult UDNA3EditorSubsystem::ListResidencyStats()
{
	using namespace UE::DNA3Editor::Private;

	FRL5ResidencyListResult Listed;
	if (!IsInGameThread())
	{
		Listed.Result = OffTheGameThread();
		return Listed;
	}
	// No shared rigs subsystem: no residency stands, Ok.
	const URL5SharedRigs* Rigs = GEngine != nullptr ? GEngine->GetEngineSubsystem<URL5SharedRigs>() : nullptr;
	if (Rigs == nullptr)
	{
		return Listed;
	}
	Listed.Residencies = Rigs->ListResidencies();
	const TSharedRef<FPathPermissionList>& Folders = IAssetTools::Get().GetFolderPermissionList();
	Listed.Residencies.RemoveAll([&Folders](const FRL5ResidencyStats& Stats)
	{
		return !Folders->PassesStartsWithFilter(FStringView(Stats.AssetPath));
	});
	for (FRL5ResidencyStats& Stats : Listed.Residencies)
	{
		Stats.AssetPath = VirtualPathOf(Stats.AssetPath);
	}
	return Listed;
}

void UE::DNA3Editor::Private::AttachUserData(UDNA3Asset& Asset, USkeletalMesh& Mesh)
{
	Mesh.Modify();
	UDNA3AssetUserData* UserData = NewObject<UDNA3AssetUserData>(&Mesh);
	UserData->DNA3Asset = &Asset;
	// AddAssetUserData replaces the user data of the class the mesh carries: one entry, re-pointed.
	Mesh.AddAssetUserData(UserData);
}

FDNA3ScriptResult UDNA3EditorSubsystem::AttachToSkeletalMesh(UDNA3Asset* Asset, USkeletalMesh* Mesh)
{
	using namespace UE::DNA3Editor::Private;

	if (!IsInGameThread())
	{
		return OffTheGameThread();
	}
	if (Asset == nullptr || Mesh == nullptr)
	{
		return Refuse(EDNA3ScriptStatus::InvalidArgument, TEXT("an asset and a mesh are both required"), true);
	}
	if (!IsReadable(*Asset))
	{
		return Refuse(EDNA3ScriptStatus::NotPermitted, FString::Printf(TEXT("%s is outside the permitted folders"), *Asset->GetPathName()), true);
	}
	if (!IsWritable(*Mesh))
	{
		return Refuse(EDNA3ScriptStatus::NotPermitted, FString::Printf(TEXT("%s is outside the writable folders"), *Mesh->GetPathName()), true);
	}
	AttachUserData(*Asset, *Mesh);
	FDNA3ScriptResult Result;
	Result.Assets.Add(Mesh);
	return Result;
}

FDNA3ScriptResult UDNA3EditorSubsystem::DetachFromSkeletalMesh(USkeletalMesh* Mesh)
{
	using namespace UE::DNA3Editor::Private;

	if (!IsInGameThread())
	{
		return OffTheGameThread();
	}
	if (Mesh == nullptr)
	{
		return Refuse(EDNA3ScriptStatus::InvalidArgument, TEXT("no mesh was given"), true);
	}
	if (!IsWritable(*Mesh))
	{
		return Refuse(EDNA3ScriptStatus::NotPermitted, FString::Printf(TEXT("%s is outside the writable folders"), *Mesh->GetPathName()), true);
	}
	FDNA3ScriptResult Result;
	if (Mesh->GetAssetUserData<UDNA3AssetUserData>() != nullptr)
	{
		Mesh->Modify();
		Mesh->RemoveUserDataOfClass(UDNA3AssetUserData::StaticClass());
		Result.Assets.Add(Mesh);
	}
	return Result;
}

FDNA3AttachedAssetResult UDNA3EditorSubsystem::GetAttachedAsset(USkeletalMesh* Mesh)
{
	using namespace UE::DNA3Editor::Private;

	FDNA3AttachedAssetResult Attached;
	if (!IsInGameThread())
	{
		Attached.Result = OffTheGameThread();
		return Attached;
	}
	if (Mesh == nullptr)
	{
		Attached.Result = Refuse(EDNA3ScriptStatus::InvalidArgument, TEXT("no mesh was given"), true);
		return Attached;
	}
	if (!IsReadable(*Mesh))
	{
		Attached.Result = Refuse(EDNA3ScriptStatus::NotPermitted, FString::Printf(TEXT("%s is outside the permitted folders"), *Mesh->GetPathName()), true);
		return Attached;
	}
	const UDNA3AssetUserData* UserData = Mesh->GetAssetUserData<UDNA3AssetUserData>();
	Attached.Asset = UserData != nullptr ? UserData->DNA3Asset.Get() : nullptr;
	return Attached;
}
