// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "DNA.h"
#include "DNA3Asset.h"
#include "DNA3AssetFactory.h"
#include "DNA3AssetUserData.h"
#include "DNA3ConversionTestFixture.h"
#include "DNA3EditorTestSupport.h"
#include "DNA3LegacyConversionSubsystem.h"
#include "DNA3LegacyDNAConverter.h"
#include "DNA3ProjectConversion.h"
#include "DNA3ScriptResult.h"
#include "DNAAssetUserData.h"

#include "CoreMinimal.h"
#include "Async/Async.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "IAssetTools.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/NamePermissionList.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"

#include <limits>

namespace UE::DNA3Converter::ScriptTests
{
	using namespace UE::DNA3Editor::Tests;
	using namespace UE::DNA3Editor::TestSupport;

	static UDNA3LegacyConversionSubsystem* Subsystem()
	{
		return GEditor != nullptr ? GEditor->GetEditorSubsystem<UDNA3LegacyConversionSubsystem>() : nullptr;
	}

	// Revision control is a test by hand, as the fixture's project conversion runs it.
	static FDNA3LegacyConversionConfig ConfigWithoutSourceControl()
	{
		FDNA3LegacyConversionConfig Config;
		Config.bUseSourceControl = false;
		return Config;
	}

	// Every edited property but the object references (the import data each asset instances) equal.
	static bool SameEditedProperties(const UDNA3Asset& A, const UDNA3Asset& B)
	{
		for (TFieldIterator<FProperty> It(UDNA3Asset::StaticClass()); It; ++It)
		{
			if (It->HasAnyPropertyFlags(CPF_Edit) && CastField<FObjectPropertyBase>(*It) == nullptr && !It->Identical_InContainer(&A, &B))
			{
				return false;
			}
		}
		return true;
	}

	// The conversion a subject's file names as its user data's asset; null where none.
	static UDNA3Asset* AttachedTo(USkeletalMesh* Mesh)
	{
		const UDNA3AssetUserData* UserData = Mesh != nullptr ? Mesh->GetAssetUserData<UDNA3AssetUserData>() : nullptr;
		return UserData != nullptr ? UserData->DNA3Asset.Get() : nullptr;
	}

	// The report's lines with the fixture's root named alike, for twin fixtures' reports to compare.
	static TArray<FString> LinesOf(const FDNA3ProjectConversionReport& Report, const FConvertProjectFixture& Fixture)
	{
		TArray<FString> Lines;
		for (const TArray<FString>* Section : {&Report.Converted, &Report.Skipped, &Report.Refused, &Report.ToEditByHand, &Report.Warnings})
		{
			Lines.Add(TEXT("--"));
			for (const FString& Line : *Section)
			{
				Lines.Add(Line.Replace(*Fixture.Root, TEXT("/Root/")).Replace(*Fixture.Directory, TEXT("<Directory>/")));
			}
		}
		return Lines;
	}
}

// A script's conversion of a mesh makes what the Content Browser entry makes of its twin: the same image and edited
// properties, saved beside the legacy asset, attached to the mesh alone in place of its legacy user data; the result
// is complete with no error and names the asset, then the mesh.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ScriptConvertLegacyDNAMakesWhatTheContentBrowserEntryMakes,
	"RigLogic5.DNA3.Convert.Script.ConvertLegacyDNAOfAMeshMakesWhatTheContentBrowserEntryMakesOfItsTwin",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ScriptConvertLegacyDNAMakesWhatTheContentBrowserEntryMakes::RunTest(const FString& Parameters)
{
	using namespace UE::DNA3Converter::ScriptTests;

	FString LegacyPath;
	FString TwinPath;
	if (!FirstSuiteLegacyPair(*this, LegacyPath, TwinPath) || !TestNotNull(TEXT("the subsystem"), Subsystem()))
	{
		return true;
	}
	FConvertProjectFixture Scripted(*this, TEXT("ScriptMesh"));
	FConvertProjectFixture Entered(*this, TEXT("EntryMesh"));
	if (!Scripted.AddLegacyMesh(LegacyPath) || !Entered.AddLegacyMesh(LegacyPath))
	{
		return false;
	}
	UDNA3AsyncResult* Converted = Subsystem()->ConvertLegacyDNA(Scripted.Mesh, ConfigWithoutSourceControl());

	FDNA3LegacyDNAConverter Converter;
	Converter.ConversionConfig.bUseSourceControl = false;
	const TStrongObjectPtr<UDNA3AssetFactory> Factory(NewObject<UDNA3AssetFactory>(GetTransientPackage()));
	const FDNA3LegacyConversion Entry = Converter.ConvertAndAttach(Converter.Preflight(Entered.Mesh), *Factory);

	if (!TestNotNull(TEXT("the conversion returns its result"), Converted) || !TestNotNull(TEXT("the entry converts its twin"), Entry.Imported.Asset))
	{
		return false;
	}
	TestTrue(TEXT("complete inside the call"), Converted->bIsComplete);
	TestTrue(TEXT("with no error"), Converted->Error.IsEmpty());
	TestTrue(TEXT("Ok"), Converted->Value.Status == EDNA3ScriptStatus::Ok);
	UDNA3Asset* Made = AttachedTo(Scripted.Mesh);
	TestTrue(TEXT("the assets: the conversion, then the mesh"), Converted->Value.Assets.Num() == 2 && Made != nullptr && Converted->Value.Assets[0] == Made && Converted->Value.Assets[1] == Scripted.Mesh);
	TestTrue(TEXT("saved beside the legacy asset"), IFileManager::Get().FileExists(*Scripted.Filename(TEXT("Legacy_DNA3"))) && IFileManager::Get().FileExists(*Entered.Filename(TEXT("Legacy_DNA3"))));
	TestTrue(TEXT("the entry attached its twin"), AttachedTo(Entered.Mesh) == Entry.Imported.Asset && Entry.Attached.Num() == 1);
	const TArray<uint8> Bytes = ImageBytes(Made);
	TestTrue(TEXT("the same image bytes"), Made != nullptr && Bytes.Num() > 0 && SameBytes(Bytes, ImageBytes(Entry.Imported.Asset)));
	TestTrue(TEXT("the same edited properties, the carried LOD limit among them"), Made != nullptr && SameEditedProperties(*Made, *Entry.Imported.Asset));
	TestTrue(TEXT("the legacy user data removed from both meshes"), Scripted.Mesh->GetAssetUserData<UDNAAssetUserData>() == nullptr && Entered.Mesh->GetAssetUserData<UDNAAssetUserData>() == nullptr);
	TestEqual(TEXT("the report is the conversion's validation"), Converted->Value.Report.NumErrors, 0);
	return true;
}

// Under the default config a legacy asset converts and attaches to no mesh, as the Content Browser entry's selected
// asset does; bAttachEveryMesh attaches it to every mesh naming the legacy asset, as the commandlet does.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ScriptALegacyAssetAttachesToEveryMeshOnlyWhereAsked,
	"RigLogic5.DNA3.Convert.Script.ALegacyAssetConvertsAttachedToNoMeshUnlessEveryMeshIsAsked",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ScriptALegacyAssetAttachesToEveryMeshOnlyWhereAsked::RunTest(const FString& Parameters)
{
	using namespace UE::DNA3Converter::ScriptTests;

	FString LegacyPath;
	FString TwinPath;
	if (!FirstSuiteLegacyPair(*this, LegacyPath, TwinPath) || !TestNotNull(TEXT("the subsystem"), Subsystem()))
	{
		return true;
	}
	{
		FConvertProjectFixture Fixture(*this, TEXT("ScriptAsset"));
		if (Fixture.AddLegacyMesh(LegacyPath))
		{
			// Scanned, so the registry would hand out the mesh were every mesh asked.
			Fixture.DependenciesOf(TEXT("Mesh"));
			const FString MeshFile = Fixture.Filename(TEXT("Mesh"));
			const FMD5Hash MeshBefore = FMD5Hash::HashFile(*MeshFile);
			UDNA3AsyncResult* Converted = Subsystem()->ConvertLegacyDNA(Fixture.Legacy, ConfigWithoutSourceControl());
			TestTrue(TEXT("default: Ok, the conversion alone"), Converted != nullptr && Converted->Value.Status == EDNA3ScriptStatus::Ok && Converted->Value.Assets.Num() == 1);
			TestTrue(TEXT("default: the mesh's file unchanged and no DNA3 user data on it"), FMD5Hash::HashFile(*MeshFile) == MeshBefore && AttachedTo(Fixture.Mesh) == nullptr);
		}
	}
	{
		FConvertProjectFixture Fixture(*this, TEXT("ScriptEvery"));
		if (Fixture.AddLegacyMesh(LegacyPath))
		{
			// The meshes naming the legacy asset are the registry's referencers: the mesh saved a moment ago is scanned first.
			Fixture.DependenciesOf(TEXT("Mesh"));
			FDNA3LegacyConversionConfig Config = ConfigWithoutSourceControl();
			Config.bAttachEveryMesh = true;
			UDNA3AsyncResult* Converted = Subsystem()->ConvertLegacyDNA(Fixture.Legacy, Config);
			TestTrue(TEXT("every mesh: Ok, the conversion, then the mesh naming the legacy asset"), Converted != nullptr && Converted->Value.Status == EDNA3ScriptStatus::Ok &&
				Converted->Value.Assets.Num() == 2 && Converted->Value.Assets[1] == Fixture.Mesh && AttachedTo(Fixture.Mesh) == Converted->Value.Assets[0]);
		}
	}
	return true;
}

// A preflight changes no file and makes no package, and names the package the conversion then makes and the legacy
// LOD limit it carries; its report is the conversion's.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ScriptPreflightChangesNothingAndNamesWhatTheConversionMakes,
	"RigLogic5.DNA3.Convert.Script.APreflightChangesNoFileAndNamesWhatTheConversionMakes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ScriptPreflightChangesNothingAndNamesWhatTheConversionMakes::RunTest(const FString& Parameters)
{
	using namespace UE::DNA3Converter::ScriptTests;

	FString LegacyPath;
	FString TwinPath;
	if (!FirstSuiteLegacyPair(*this, LegacyPath, TwinPath) || !TestNotNull(TEXT("the subsystem"), Subsystem()))
	{
		return true;
	}
	FConvertProjectFixture Fixture(*this, TEXT("ScriptPreflight"));
	if (!Fixture.AddLegacyMesh(LegacyPath))
	{
		return false;
	}
	const TArray<FString> Before = Fixture.Hashes();
	const FDNA3ScriptResult Preflight = Subsystem()->PreflightLegacyDNA(Fixture.Mesh);
	TestTrue(TEXT("Ok"), Preflight.Status == EDNA3ScriptStatus::Ok);
	TestTrue(TEXT("no file changed"), Before.Num() > 0 && Fixture.Hashes() == Before);
	TestNull(TEXT("no package of the conversion made"), FindPackage(nullptr, *Fixture.PackageName(TEXT("Legacy_DNA3"))));
	TestTrue(TEXT("nothing listed as made or changed"), Preflight.Assets.IsEmpty());
	TestTrue(TEXT("the message names the package the conversion makes"), Preflight.Message.Contains(Fixture.PackageName(TEXT("Legacy_DNA3"))));
	const FString Carried = UE::DNA3Converter::DescribeCarried(UE::DNA3Converter::LODLimitOf(Fixture.Legacy->DNAConfig));
	TestTrue(TEXT("and the legacy LOD limit it carries, by the commandlet's words"), Carried.IsEmpty() || Preflight.Message.Contains(Carried));

	UDNA3AsyncResult* Converted = Subsystem()->ConvertLegacyDNA(Fixture.Mesh, ConfigWithoutSourceControl());
	const UObject* Made = Converted != nullptr && Converted->Value.Assets.Num() > 0 ? Converted->Value.Assets[0].Get() : nullptr;
	TestTrue(TEXT("the conversion makes that package"), Made != nullptr && Made->GetOutermost()->GetName() == Fixture.PackageName(TEXT("Legacy_DNA3")));
	TestTrue(TEXT("the preflight's report passed the load and structural gates, with no finding of the semantic validation, which judges the conversion's import"),
		Preflight.Report.Refusal == EDNA3ImportRefusal::None && Preflight.Report.IssueStats.IsEmpty() && Converted != nullptr && Converted->Value.Report.Refusal == EDNA3ImportRefusal::None);
	return true;
}

// A refused subject: the preflight returns ConversionRefused with the converter's line and raises nothing; the
// conversion completes with "ConversionRefused: <the line>", its value still readable, and no file changes.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ScriptARefusedConversionCompletesWithItsStatusFirst,
	"RigLogic5.DNA3.Convert.Script.ARefusedConversionCompletesWithItsStatusFirstAndChangesNoFile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ScriptARefusedConversionCompletesWithItsStatusFirst::RunTest(const FString& Parameters)
{
	using namespace UE::DNA3Converter::ScriptTests;

	FString LegacyPath;
	FString TwinPath;
	if (!FirstSuiteLegacyPair(*this, LegacyPath, TwinPath) || !TestNotNull(TEXT("the subsystem"), Subsystem()))
	{
		return true;
	}
	FConvertProjectFixture Fixture(*this, TEXT("ScriptRefused"));
	if (!Fixture.AddLegacyMesh(LegacyPath) || !TestTrue(TEXT("the mesh's file is made read-only"), FPlatformFileManager::Get().GetPlatformFile().SetReadOnly(*Fixture.Filename(TEXT("Mesh")), true)))
	{
		return false;
	}
	const TArray<FString> Before = Fixture.Hashes();
	AddExpectedErrorPlain(TEXT("is read-only; nothing is converted"), EAutomationExpectedErrorFlags::Contains, 2);
	const FDNA3ScriptResult Preflight = Subsystem()->PreflightLegacyDNA(Fixture.Mesh);
	TestTrue(TEXT("the preflight returns ConversionRefused"), Preflight.Status == EDNA3ScriptStatus::ConversionRefused);
	TestTrue(TEXT("with the converter's line"), Preflight.Message.Contains(TEXT("is read-only; nothing is converted")));
	UDNA3AsyncResult* Converted = Subsystem()->ConvertLegacyDNA(Fixture.Mesh, ConfigWithoutSourceControl());
	if (TestNotNull(TEXT("the conversion returns its result"), Converted))
	{
		TestTrue(TEXT("complete"), Converted->bIsComplete);
		TestTrue(TEXT("its error leads with the status name"), Converted->Error.StartsWith(TEXT("ConversionRefused: ")));
		TestTrue(TEXT("its value still says the status"), Converted->Value.Status == EDNA3ScriptStatus::ConversionRefused);
		TestEqual(TEXT("its error is the value described"), Converted->Error, UE::DNA3Module::DescribeScriptResult(Converted->Value));
		TestTrue(TEXT("nothing made"), Converted->Value.Assets.IsEmpty());
	}
	TestTrue(TEXT("no file changed"), Before.Num() > 0 && Fixture.Hashes() == Before);
	TestNull(TEXT("no package of the conversion made"), FindPackage(nullptr, *Fixture.PackageName(TEXT("Legacy_DNA3"))));
	return true;
}

// A conversion whose save fails completes with SaveRefused and attaches no mesh: the mesh's file and its user data in
// memory are as they were.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ScriptAFailedSaveIsSaveRefusedAndAttachesNoMesh,
	"RigLogic5.DNA3.Convert.Script.AFailedSaveCompletesWithSaveRefusedAndAttachesNoMesh",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ScriptAFailedSaveIsSaveRefusedAndAttachesNoMesh::RunTest(const FString& Parameters)
{
	using namespace UE::DNA3Converter::ScriptTests;

	FString LegacyPath;
	FString TwinPath;
	if (!FirstSuiteLegacyPair(*this, LegacyPath, TwinPath) || !TestNotNull(TEXT("the subsystem"), Subsystem()))
	{
		return true;
	}
	FConvertProjectFixture Fixture(*this, TEXT("ScriptSaveFails"));
	if (!Fixture.AddLegacyMesh(LegacyPath))
	{
		return false;
	}
	const FString Blocking = Fixture.Filename(TEXT("Legacy_DNA3"));
	if (!TestTrue(TEXT("a read-only directory stands at the conversion's file name"), IFileManager::Get().MakeDirectory(*Blocking, true) && FPlatformFileManager::Get().GetPlatformFile().SetReadOnly(*Blocking, true)))
	{
		return false;
	}
	const TArray<FString> Before = Fixture.Hashes();
	// The converter's line, and the engine's two of the save it refuses (SavePackageUtilities.cpp, SavePackage2.cpp).
	AddExpectedErrorPlain(TEXT("the save to"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedErrorPlain(TEXT("as it is read only"), EAutomationExpectedErrorFlags::Contains, 0);
	AddExpectedErrorPlain(TEXT("Error saving"), EAutomationExpectedErrorFlags::Contains, 0);
	UDNA3AsyncResult* Converted = Subsystem()->ConvertLegacyDNA(Fixture.Mesh, ConfigWithoutSourceControl());
	if (TestNotNull(TEXT("the conversion returns its result"), Converted))
	{
		TestTrue(TEXT("its error leads with SaveRefused"), Converted->Error.StartsWith(TEXT("SaveRefused: ")));
		TestTrue(TEXT("its message is the converter's line"), Converted->Value.Message.Contains(TEXT("the save to")));
		TestTrue(TEXT("the asset made in memory alone is listed, no mesh"), Converted->Value.Assets.Num() == 1 && Cast<UDNA3Asset>(Converted->Value.Assets[0].Get()) != nullptr);
	}
	TestTrue(TEXT("no file changed, the mesh's included"), Before.Num() > 0 && Fixture.Hashes() == Before);
	TestTrue(TEXT("the mesh in memory carries its legacy user data and no DNA3 user data"), Fixture.Mesh->GetAssetUserData<UDNAAssetUserData>() != nullptr && AttachedTo(Fixture.Mesh) == nullptr);
	return true;
}

// Misuse is refused ahead of any change: no object, a negative or not-finite tolerance, a path that is no content
// path; each status leads its error, and no file and no package of the conversion is made.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ScriptMisuseIsRefusedAndChangesNothing,
	"RigLogic5.DNA3.Convert.Script.MisuseIsInvalidArgumentAndChangesNoFile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ScriptMisuseIsRefusedAndChangesNothing::RunTest(const FString& Parameters)
{
	using namespace UE::DNA3Converter::ScriptTests;

	if (!TestNotNull(TEXT("the subsystem"), Subsystem()))
	{
		return true;
	}
	TestTrue(TEXT("a preflight of nothing"), Subsystem()->PreflightLegacyDNA(nullptr).Status == EDNA3ScriptStatus::InvalidArgument);
	const UDNA3AsyncResult* OfNothing = Subsystem()->ConvertLegacyDNA(nullptr, ConfigWithoutSourceControl());
	TestTrue(TEXT("a conversion of nothing"), OfNothing != nullptr && OfNothing->bIsComplete && OfNothing->Error.StartsWith(TEXT("InvalidArgument: ")));
	FDNA3ProjectConversionConfig NoPath;
	NoPath.Paths.Add(TEXT("not a content path"));
	const UDNA3ProjectConversionResult* OfNoPath = Subsystem()->ConvertProject(NoPath);
	TestTrue(TEXT("a project conversion of a path that is none"), OfNoPath != nullptr && OfNoPath->bIsComplete && OfNoPath->Error.StartsWith(TEXT("InvalidArgument: ")));

	FString LegacyPath;
	FString TwinPath;
	if (!FirstSuiteLegacyPair(*this, LegacyPath, TwinPath))
	{
		return true;
	}
	FConvertProjectFixture Fixture(*this, TEXT("ScriptMisuse"));
	if (!Fixture.AddLegacyMesh(LegacyPath))
	{
		return false;
	}
	const TArray<FString> Before = Fixture.Hashes();
	for (const float Tolerance : {-1.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()})
	{
		FDNA3LegacyConversionConfig Config = ConfigWithoutSourceControl();
		Config.HalfRotationTolerance = Tolerance;
		const UDNA3AsyncResult* Refused = Subsystem()->ConvertLegacyDNA(Fixture.Mesh, Config);
		TestTrue(*FString::Printf(TEXT("tolerance %f is InvalidArgument"), Tolerance), Refused != nullptr && Refused->Error.StartsWith(TEXT("InvalidArgument: ")));
	}
	TestTrue(TEXT("no file changed"), Before.Num() > 0 && Fixture.Hashes() == Before);
	TestNull(TEXT("no package of the conversion made"), FindPackage(nullptr, *Fixture.PackageName(TEXT("Legacy_DNA3"))));
	TestTrue(TEXT("the mesh keeps its legacy user data"), Fixture.Mesh->GetAssetUserData<UDNAAssetUserData>() != nullptr);
	return true;
}

// A script's project conversion returns the report the commandlet's body returns for a twin fixture, line for line
// with the root named alike; a dry run of it changes no file and makes the run's lines.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ScriptConvertProjectReturnsTheCommandletsReport,
	"RigLogic5.DNA3.Convert.Script.ConvertProjectReturnsTheReportTheCommandletsBodyReturnsAndItsDryRunChangesNoFile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ScriptConvertProjectReturnsTheCommandletsReport::RunTest(const FString& Parameters)
{
	using namespace UE::DNA3Converter::ScriptTests;

	FString LegacyPath;
	FString TwinPath;
	if (!FirstSuiteLegacyPair(*this, LegacyPath, TwinPath) || !TestNotNull(TEXT("the subsystem"), Subsystem()))
	{
		return true;
	}
	FConvertProjectFixture Scripted(*this, TEXT("ScriptProject"));
	FConvertProjectFixture Body(*this, TEXT("BodyProject"));
	if (!Scripted.AddLegacyMesh(LegacyPath) || !Body.AddLegacyMesh(LegacyPath))
	{
		return false;
	}
	FDNA3ProjectConversionConfig DryRun = Scripted.Config();
	DryRun.bDryRun = true;
	const TArray<FString> Before = Scripted.Hashes();
	const UDNA3ProjectConversionResult* Dry = Subsystem()->ConvertProject(DryRun);
	TestTrue(TEXT("the dry run: complete, no error"), Dry != nullptr && Dry->bIsComplete && Dry->Error.IsEmpty());
	TestTrue(TEXT("the dry run changes no file"), Before.Num() > 0 && Scripted.Hashes() == Before);

	const UDNA3ProjectConversionResult* Converted = Subsystem()->ConvertProject(Scripted.Config());
	const FDNA3ProjectConversionReport Expected = UE::DNA3Converter::ConvertProject(Body.Config());
	if (!TestNotNull(TEXT("the run returns its result"), Converted))
	{
		return false;
	}
	TestTrue(TEXT("complete, no error"), Converted->bIsComplete && Converted->Error.IsEmpty());
	TestEqual(TEXT("one legacy asset converted"), Converted->Value.Converted.Num(), 1);
	TestTrue(TEXT("the body's report, line for line"), LinesOf(Converted->Value, Scripted) == LinesOf(Expected, Body));
	if (Dry != nullptr)
	{
		TArray<FString> DryLines = LinesOf(Dry->Value, Scripted);
		TestEqual(TEXT("the dry run made as many lines as the run"), DryLines.Num(), LinesOf(Converted->Value, Scripted).Num());
	}
	return true;
}

// A project conversion that refuses an object completes with "ConversionRefused: 1 refused", the report in its value,
// and changes no file.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ScriptARefusingProjectConversionCompletesWithConversionRefused,
	"RigLogic5.DNA3.Convert.Script.AProjectConversionRefusingAnObjectCompletesWithConversionRefusedAndItsReport",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ScriptARefusingProjectConversionCompletesWithConversionRefused::RunTest(const FString& Parameters)
{
	using namespace UE::DNA3Converter::ScriptTests;

	FString LegacyPath;
	FString TwinPath;
	if (!FirstSuiteLegacyPair(*this, LegacyPath, TwinPath) || !TestNotNull(TEXT("the subsystem"), Subsystem()))
	{
		return true;
	}
	FConvertProjectFixture Fixture(*this, TEXT("ScriptProjectRefused"));
	if (!Fixture.AddLegacyMesh(LegacyPath) || !TestTrue(TEXT("the mesh's file is made read-only"), FPlatformFileManager::Get().GetPlatformFile().SetReadOnly(*Fixture.Filename(TEXT("Mesh")), true)))
	{
		return false;
	}
	const TArray<FString> Before = Fixture.Hashes();
	AddExpectedErrorPlain(TEXT("is read-only; nothing is converted"), EAutomationExpectedErrorFlags::Contains, 1);
	const UDNA3ProjectConversionResult* Converted = Subsystem()->ConvertProject(Fixture.Config());
	if (TestNotNull(TEXT("the run returns its result"), Converted))
	{
		TestEqual(TEXT("its error"), Converted->Error, FString(TEXT("ConversionRefused: 1 refused")));
		TestTrue(TEXT("its report holds the refusal"), Converted->Value.Refused.Num() == 1 && Converted->Value.Refused[0].Contains(TEXT("is read-only; nothing is converted")));
	}
	TestTrue(TEXT("no file changed"), Before.Num() > 0 && Fixture.Hashes() == Before);
	return true;
}

// A conversion that would write outside the writable folders: the preflight returns NotPermitted, the conversion
// completes with it, and no file changes.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ScriptAWriteOutsideTheWritableFoldersIsNotPermitted,
	"RigLogic5.DNA3.Convert.Script.AConversionWritingOutsideTheWritableFoldersIsNotPermittedAndChangesNoFile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ScriptAWriteOutsideTheWritableFoldersIsNotPermitted::RunTest(const FString& Parameters)
{
	using namespace UE::DNA3Converter::ScriptTests;

	FString LegacyPath;
	FString TwinPath;
	if (!FirstSuiteLegacyPair(*this, LegacyPath, TwinPath) || !TestNotNull(TEXT("the subsystem"), Subsystem()))
	{
		return true;
	}
	FConvertProjectFixture Fixture(*this, TEXT("ScriptNotPermitted"));
	if (!Fixture.AddLegacyMesh(LegacyPath))
	{
		return false;
	}
	const TArray<FString> Before = Fixture.Hashes();
	const FName Owner(TEXT("RigLogic5Tests.NotPermitted"));
	const TSharedRef<FPathPermissionList>& Writable = IAssetTools::Get().GetWritableFolderPermissionList();
	Writable->AddDenyListItem(Owner, FStringView(Fixture.Root.LeftChop(1)));
	const FDNA3ScriptResult Preflight = Subsystem()->PreflightLegacyDNA(Fixture.Mesh);
	const UDNA3AsyncResult* Converted = Subsystem()->ConvertLegacyDNA(Fixture.Mesh, ConfigWithoutSourceControl());
	Writable->UnregisterOwner(Owner);
	TestTrue(TEXT("the preflight returns NotPermitted"), Preflight.Status == EDNA3ScriptStatus::NotPermitted);
	TestTrue(TEXT("the conversion completes with it"), Converted != nullptr && Converted->Error.StartsWith(TEXT("NotPermitted: ")) && Converted->Value.Assets.IsEmpty());
	TestTrue(TEXT("no file changed"), Before.Num() > 0 && Fixture.Hashes() == Before);
	TestNull(TEXT("no package of the conversion made"), FindPackage(nullptr, *Fixture.PackageName(TEXT("Legacy_DNA3"))));
	return true;
}

// Off the game thread a call does nothing: the preflight says NotOnGameThread, the two conversions return null.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ScriptOffTheGameThreadNothingIsDone,
	"RigLogic5.DNA3.Convert.Script.OffTheGameThreadAPreflightIsNotOnGameThreadAndAConversionIsNull",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ScriptOffTheGameThreadNothingIsDone::RunTest(const FString& Parameters)
{
	using namespace UE::DNA3Converter::ScriptTests;

	UDNA3LegacyConversionSubsystem* Conversions = Subsystem();
	if (!TestNotNull(TEXT("the subsystem"), Conversions))
	{
		return true;
	}
	const EDNA3ScriptStatus Preflight = Async(EAsyncExecution::Thread, [Conversions]() { return Conversions->PreflightLegacyDNA(nullptr).Status; }).Get();
	TestTrue(TEXT("a preflight"), Preflight == EDNA3ScriptStatus::NotOnGameThread);
	const bool bConverted = Async(EAsyncExecution::Thread, [Conversions]() { return Conversions->ConvertLegacyDNA(nullptr, FDNA3LegacyConversionConfig()) != nullptr; }).Get();
	TestFalse(TEXT("a conversion"), bConverted);
	const bool bProject = Async(EAsyncExecution::Thread, [Conversions]()
	{
		FDNA3ProjectConversionConfig DryRun;
		DryRun.bDryRun = true;
		return Conversions->ConvertProject(DryRun) != nullptr;
	}).Get();
	TestFalse(TEXT("a project conversion"), bProject);
	return true;
}

// Each of the subsystem's functions is a script's alone: PythonCallable, not BlueprintCallable; the two configs a
// script fills are reflected member for member a script writes.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ScriptTheConversionFunctionsArePythonCallableAlone,
	"RigLogic5.DNA3.Convert.Script.TheFunctionsArePythonCallableAndNotBlueprintCallable",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ScriptTheConversionFunctionsArePythonCallableAlone::RunTest(const FString& Parameters)
{
	int32 NumFunctions = 0;
	for (TFieldIterator<UFunction> It(UDNA3LegacyConversionSubsystem::StaticClass(), EFieldIteratorFlags::ExcludeSuper); It; ++It)
	{
		++NumFunctions;
		TestTrue(*FString::Printf(TEXT("%s is PythonCallable"), *It->GetName()), It->HasMetaData(TEXT("PythonCallable")));
		TestFalse(*FString::Printf(TEXT("%s is not BlueprintCallable"), *It->GetName()), It->HasAnyFunctionFlags(FUNC_BlueprintCallable | FUNC_BlueprintPure));
	}
	TestEqual(TEXT("three functions"), NumFunctions, 3);
	const auto ScriptWritable = [this](const UScriptStruct* Struct, int32 NumExpected)
	{
		int32 NumWritable = 0;
		for (TFieldIterator<FProperty> It(Struct); It; ++It)
		{
			NumWritable += It->HasAllPropertyFlags(CPF_BlueprintVisible) && !It->HasAnyPropertyFlags(CPF_BlueprintReadOnly) ? 1 : 0;
		}
		TestEqual(*FString::Printf(TEXT("%s: the members a script writes"), *Struct->GetName()), NumWritable, NumExpected);
	};
	ScriptWritable(FDNA3LegacyConversionConfig::StaticStruct(), 5);
	ScriptWritable(FDNA3ProjectConversionConfig::StaticStruct(), 6);
	return true;
}

#endif
