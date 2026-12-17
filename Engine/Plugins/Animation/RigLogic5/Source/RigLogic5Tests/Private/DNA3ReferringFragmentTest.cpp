// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "DNA3Asset.h"
#include "DNA3AssetFactory.h"
#include "DNA3AssetImportData.h"
#include "DNA3AssetTestSeam.h"
#include "DNA3EditorTestSupport.h"
#include "DNA3Image.h"
#include "DNA3ImportOptions.h"
#include "RL5AnimInstance.h"
#include "RL5AnimNodeFixture.h"
#include "RL5AuthoredRig.h"
#include "RL5Configuration.h"
#include "RL5RigInstance.h"
#include "RL5RigLogic.h"
#include "RL5SharedRig.h"
#include "RL5StoredAsset.h"

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"
#include "Engine/Engine.h"
#include "Engine/SkeletalMesh.h"
#include "Logging/LogVerbosity.h"
#include "Misc/AutomationTest.h"
#include "ReferenceSkeleton.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/Views.h>
#include <n2io/PersistentId.h>
#include <pma/ScopedPtr.h>
#include <riglogic5/riglogic/RigLogic.h>
#include <riglogic5/types/Status.h>

#include <utility>

namespace UE::DNA3Editor::ReferringFragmentTests
{
	using namespace UE::DNA3Editor::TestSupport;
	using namespace UE::RL5Module::Tests;

	// Two fragments of DNA3 asset 1, of one LOD, with one reference between them. Fragment 0, the one
	// referred to, is AuthorRig's rig: nothing of it names an object outside it. Fragment 1, the referring
	// one, is the same rig named behind "b_" but for the joint its twist reads: fragment 0's driver joint,
	// where its own driver joint is read by nothing.
	struct FReferringRig
	{
		enum EFragments : uint32
		{
			ReferredTo = 1u << 0,
			Referring = 1u << 1,
			Both = ReferredTo | Referring,
		};

		static constexpr const TCHAR* Prefixes[2] = {TEXT(""), TEXT("b_")};

		// Fragment 0's, fragment 1's: the same ids whichever fragments an image holds.
		FAuthoredRig Rigs[2];
	};

	// The canonical image of the fragments asked for; empty, with an error, where a step refuses.
	static TArray<uint8> AuthorBytes(FAutomationTestBase& Test, uint32 Fragments, FReferringRig& OutRig)
	{
		auto ReferredTo = AuthorRigFragment(OutRig.Rigs[0], 1u, 0u, 1u, 0u, FReferringRig::Prefixes[0]);
		auto Referring = AuthorRigFragment(OutRig.Rigs[1], 1u, 1u, 1u, 0u, FReferringRig::Prefixes[1]);
		Referring->twists(0u).inputJointIds()[0][0] = OutRig.Rigs[0].JointIds[FAuthoredRig::DriverJoint];

		auto DNA = pma::makeScoped<dna3::DNA>(FDNA3ImageTestSeam::GetMemoryResources()->Get(EDNA3MemoryCategory::Scratch));
		if (((Fragments & FReferringRig::ReferredTo) != 0 && !DNA->attach(std::move(ReferredTo))) || ((Fragments & FReferringRig::Referring) != 0 && !DNA->attach(std::move(Referring))))
		{
			Test.AddError(TEXT("an authored fragment does not attach"));
			return TArray<uint8>();
		}
		return CanonicalBytes(Test, *DNA);
	}

	// The issue stats as "Error <code> x<n>" and "Warning <code> x<n>", in their order; empty for none.
	static FString Listed(TConstArrayView<FDNA3IssueStats> IssueStats)
	{
		FString Text;
		for (const FDNA3IssueStats& Stats : IssueStats)
		{
			Text += FString::Printf(TEXT("%s%s %s x%d"), Text.IsEmpty() ? TEXT("") : TEXT(", "), Stats.Severity == EDNA3IssueSeverity::Error ? TEXT("Error") : TEXT("Warning"),
				*Stats.Code.ToString(), Stats.NumIssues);
		}
		return Text;
	}

	// The file of the fragments asked for as the factory reads and validates it.
	static FDNA3ImportSource ReadFileOf(FAutomationTestBase& Test, uint32 Fragments)
	{
		FReferringRig Rig;
		const FScopedFile File(Test, TEXT("ReferringFragmentsRead.dna3"), AuthorBytes(Test, Fragments, Rig));
		return File.Path.IsEmpty() ? FDNA3ImportSource() : UDNA3AssetFactory::ReadSource(File.Path);
	}

	struct FImport
	{
		TStrongObjectPtr<UDNA3Asset> Asset;
		bool bTaken = false;
		TArray<FImportLog::FLine> Lines;
	};

	// The file of both fragments imported into Into, or into an asset made here, under options naming
	// asset 1 and FragmentIds - none for the asset whole - in the authored system.
	static FImport ImportOfBoth(FAutomationTestBase& Test, FReferringRig& OutRig, TConstArrayView<uint32> FragmentIds, UDNA3Asset* Into = nullptr)
	{
		FImport Made;
		Made.Asset.Reset(Into != nullptr ? Into : NewObject<UDNA3Asset>(GetTransientPackage(), NAME_None, RF_Transient));
		const FScopedFile File(Test, TEXT("ReferringFragments.dna3"), AuthorBytes(Test, FReferringRig::Both, OutRig));
		if (File.Path.IsEmpty())
		{
			return Made;
		}
		UDNA3ImportOptions* Options = NewObject<UDNA3ImportOptions>(GetTransientPackage());
		Options->AssetId = 1;
		Options->FragmentIds = TArray<uint32>(FragmentIds);
		Options->CoordinateSystem = AuthoredSystem();
		FImportLog Log(ELogVerbosity::Log);
		Made.bTaken = UDNA3AssetFactory::ImportFile(File.Path, *Options, Made.Asset.Get());
		Made.Lines = Log.Lines;
		return Made;
	}

	// Whether Lines are an import's one line, at Log, stating Holds and no warning.
	static bool IsTheLineOfAnImport(const TArray<FImportLog::FLine>& Lines, const TCHAR* Holds)
	{
		return Lines.Num() == 1 && Lines[0].Verbosity == ELogVerbosity::Log && Lines[0].Text.Contains(TEXT(": imported into "), ESearchCase::CaseSensitive) &&
			Lines[0].Text.Contains(Holds, ESearchCase::CaseSensitive) && Lines[0].Text.Contains(TEXT(" bytes; no warnings; "), ESearchCase::CaseSensitive);
	}

	// The asset holding the referring fragment alone, which no import makes and UDNA3Asset::Import refuses: handed out as
	// a package saved before that gate would hand it out.
	static TStrongObjectPtr<UDNA3Asset> HoldTheReferringFragmentAlone(FAutomationTestBase& Test, FReferringRig& OutRig)
	{
		TStrongObjectPtr<UDNA3Asset> Asset(NewObject<UDNA3Asset>(GetTransientPackage(), NAME_None, RF_Transient));
		const TSharedPtr<FDNA3Image> Image = FDNA3ImageTestSeam::Load(AuthorBytes(Test, FReferringRig::Referring, OutRig)).Image;
		if (!Test.TestTrue(TEXT("UDNA3Asset::Import refuses the image of the referring fragment alone"), Image.IsValid() && !Asset->Import(Image.ToSharedRef())))
		{
			Asset.Reset();
			return Asset;
		}
		FDNA3AssetTestSeam::HandOut(*Asset, Image.ToSharedRef());
		return Asset;
	}

	// A component of the native host on a mesh of the joints and morph targets of the rigs named behind
	// Prefixes, carrying Asset. Every driver bone is a quarter turn about X from its joint's neutral, but
	// on a mesh of both fragments the referring fragment's own: it stands at the neutral there, so a twist
	// that read it would not be turned.
	static void BuildOn(FAutomationTestBase& Test, FAnimNodeFixture& Fixture, TConstArrayView<const TCHAR*> Prefixes, UDNA3Asset* Asset)
	{
		Fixture.BuildSkeletalMesh(Prefixes);
		for (int32 Index = 0; Prefixes.Num() > 1 && Index < Prefixes.Num(); ++Index)
		{
			if (FCString::Strcmp(Prefixes[Index], FReferringRig::Prefixes[1]) == 0)
			{
				const int32 Bone = Index * FAuthoredRig::NumJoints + FAuthoredRig::DriverJoint;
				FTransform Pose = Fixture.Skeleton->GetReferenceSkeleton().GetRefBonePose()[Bone];
				Pose.SetRotation(FQuat::Identity);
				{
					FReferenceSkeletonModifier Modifier(Fixture.Skeleton.Get());
					Modifier.UpdateRefPoseTransform(Bone, Pose);
				}
				Fixture.Mesh->SetRefSkeleton(Fixture.Skeleton->GetReferenceSkeleton());
			}
		}
		Fixture.Asset.Reset(Asset);
		Fixture.AttachAsset(Test, Asset);
		Fixture.BuildComponent(URL5AnimInstance::StaticClass());
	}

	// The asset's shared rig against the library's own rig over the asset's image, bit for bit at every LOD
	// with every raw control at 1; then one frame of Fixture under ControlValues: the node evaluates an
	// instance of that rig, and every bone and curve of Rigs, the rigs the mesh was built of, is the
	// library's.
	static bool TestEvaluatesAsTheLibrary(FAutomationTestBase& Test, const TCHAR* What, FAnimNodeFixture& Fixture, TConstArrayView<FAuthoredRig> Rigs, TConstArrayView<float> ControlValues)
	{
		URL5SharedRigs* SharedRigs = GEngine != nullptr ? GEngine->GetEngineSubsystem<URL5SharedRigs>() : nullptr;
		const TSharedPtr<const FDNA3Image> Image = Fixture.Asset->GetImage();
		const TSharedPtr<FRL5SharedRig> Shared = SharedRigs != nullptr ? FRL5SharedRigsTestSeam::TakeRig(*SharedRigs, *Fixture.Asset).Rig : nullptr;
		if (!Test.TestTrue(FString::Printf(TEXT("%s: the asset's shared rig is created"), What), Image.IsValid() && Shared.IsValid()))
		{
			return false;
		}
		const pma::ScopedPtr<rl5::RigLogic> Library = CreateLibraryRig(Image->TryLock(), n2io::PersistentId(), Shared->GetRigLogic());
		if (!Test.TestTrue(FString::Printf(TEXT("%s: the library's own rig is created"), What), static_cast<bool>(Library)))
		{
			return false;
		}
		Test.TestTrue(FString::Printf(TEXT("%s: the shared rig evaluates, bit for bit, as the library's own rig"), What),
			AreTheSameAtEachLOD(EvaluatedAtEachLOD(Shared->GetRigLogic()), EvaluatedAtEachLOD(*Library, Shared->GetRigLogic().GetLibraryRig().controls(rl5::ControlType::Raw))));

		Fixture.SetControls(ControlValues);
		Fixture.Tick();
		const FRL5RigInstance* Evaluated = Fixture.Native()->GetRigInstance();
		Test.TestTrue(FString::Printf(TEXT("%s: the node evaluates one instance, of the asset's shared rig"), What), Evaluated != nullptr && &Evaluated->GetRigLogic() == &Shared->GetRigLogic());
		FAnimNodeFixture::FExpected Expected;
		if (!Fixture.Expect(Test, *Library, 0u, Rigs, ControlValues, Expected))
		{
			return false;
		}
		Fixture.TestIsExpected(Test, What, Expected);
		return true;
	}

	// One frame of Fixture, whose node holds no rig: every bone is the reference pose's and no curve of the
	// rigs the mesh was built of is written.
	static void TestPassesTheSourcePoseThrough(FAutomationTestBase& Test, const TCHAR* What, FAnimNodeFixture& Fixture, TConstArrayView<float> ControlValues)
	{
		Fixture.SetControls(ControlValues);
		Fixture.Tick();
		Test.TestTrue(FString::Printf(TEXT("%s: the node holds no rig instance"), What), Fixture.Native()->GetRigInstance() == nullptr);
		FAnimNodeFixture::FExpected Expected;
		Expected.Rigs.SetNum(Fixture.Prefixes.Num());
		for (FAnimNodeFixture::FExpected::FRig& Rig : Expected.Rigs)
		{
			Rig.bEvaluated = false;
			Rig.bMeshActive = false;
		}
		Fixture.TestIsExpected(Test, What, Expected);
	}

	// The rotation Fixture holds of bone Joint of the rig at Index of those its mesh was built of.
	static FQuat RotationOf(const FAnimNodeFixture& Fixture, int32 Index, int32 Joint)
	{
		return Fixture.BoneSpace[Index * FAuthoredRig::NumJoints + Joint].GetRotation();
	}

	static bool IsTheTurn(const FQuat& Rotation, const FQuat& Turn)
	{
		return FMath::Abs(Rotation.X - Turn.X) <= 1.0e-6 && FMath::Abs(Rotation.Y - Turn.Y) <= 1.0e-6 && FMath::Abs(Rotation.Z - Turn.Z) <= 1.0e-6 && FMath::Abs(Rotation.W - Turn.W) <= 1.0e-6;
	}

	// About X: the turn a driver bone stands at from its joint's neutral, and half of it, what a twist that
	// reads that bone turns its joint by.
	static const FQuat QuarterTurn(0.70710678, 0.0, 0.0, 0.70710678);
	static const FQuat EighthTurn(0.38268343, 0.0, 0.0, 0.92387953);

	static const float ControlValuesOfOne[] = {1.0f, 0.5f};
	static const float ControlValuesOfBoth[] = {1.0f, 0.5f, 0.75f, 0.25f};
}

// The fragment another refers into, imported alone out of the file of both: the import takes it and stores,
// byte for byte, the image of that fragment authored alone, which passes the validation with no finding; its
// rig is created and evaluates as the library's own, and a node on a mesh of its joints carrying the asset
// writes the library's pose and curves, its twist joint turned by half of its driver bone's turn.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImportAFragmentAnotherRefersIntoStandsAlone,
	"RigLogic5.DNA3.Import.AFragmentAnotherRefersIntoStandsAlone",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImportAFragmentAnotherRefersIntoStandsAlone::RunTest(const FString& Parameters)
{
	using namespace UE::DNA3Editor::ReferringFragmentTests;

	FReferringRig Rig;
	const uint32 ReferredTo[] = {0u};
	const FImport Made = ImportOfBoth(*this, Rig, ReferredTo);
	if (!TestTrue(TEXT("the import takes the referred-to fragment alone"), Made.bTaken))
	{
		return false;
	}
	TestTrue(TEXT("and logs its one line: one fragment, its five joints and two raw controls, no warning"), IsTheLineOfAnImport(Made.Lines, TEXT(": asset 1 of database 0, 1 fragment, 1 LOD, 5 joints, 2 raw controls, ")));
	const TSharedPtr<const FDNA3Image> Held = Made.Asset->GetImage();
	const FDNA3ImageLock<UE::DNA3Module::FFixedResidency> LockedHeld = Held.IsValid() ? Held->TryLock() : FDNA3ImageLock<UE::DNA3Module::FFixedResidency>();
	TestTrue(TEXT("the asset holds that fragment and no other"), Held.IsValid() && LockedHeld->GetDNA().fragments().size() == 1 && static_cast<uint32>(LockedHeld->GetDNA().fragments()[0]->fragmentId()) == 0u && Made.Asset->AssetImportData != nullptr && Made.Asset->AssetImportData->FragmentIds == TArray<uint32>({0u}));
	const TArray<uint8> Alone = AuthorBytes(*this, FReferringRig::ReferredTo, Rig);
	TestTrue(TEXT("and stores, byte for byte, the image of that fragment authored alone"), Alone.Num() > 0 && SameBytes(ImageBytes(Made.Asset.Get()), Alone));
	const FDNA3ImportSource AsAFile = ReadFileOf(*this, FReferringRig::ReferredTo);
	TestTrue(TEXT("which, as a file of its own, passes the validation as read with no finding"), AsAFile.Image.IsValid() && AsAFile.Report.IssueStats.IsEmpty());
	TestTrue(TEXT("the asset hands out its image, the unit layout gate passed"), Made.Asset->GetImage().IsValid());

	FAnimNodeFixture Fixture;
	const TCHAR* const Prefixes[] = {FReferringRig::Prefixes[0]};
	BuildOn(*this, Fixture, Prefixes, Made.Asset.Get());
	if (!TestEvaluatesAsTheLibrary(*this, TEXT("the referred-to fragment's mesh"), Fixture, TConstArrayView<FAuthoredRig>(&Rig.Rigs[0], 1), ControlValuesOfOne))
	{
		return false;
	}
	TestTrue(TEXT("the twist joint is turned by half of its driver bone's quarter turn"),
		IsTheTurn(RotationOf(Fixture, 0, FAuthoredRig::DriverJoint), QuarterTurn) && IsTheTurn(RotationOf(Fixture, 0, FAuthoredRig::TwistJoint), EighthTurn));
	return true;
}

// The fragment that refers into another, alone. Out of the file of both the import refuses it, the asset it
// was to go into left as it stood: the image as stored fails the semantic validation, one DanglingReference
// of fragment 1 whose reference is a joint of the ordinal its twist reads; a file of that fragment alone
// passes as read and its import is refused for the same finding as stored; UDNA3Asset::Import refuses the image. Handed out by an asset
// as a package saved before that gate would hand it out. The library, whose
// contract covers no image the semantic validation refuses, answers this one with the refusal it documents
// for a port that names no object: no rig, UnknownObject of the twists' unit, the asset's rig from then on.
// A node on a mesh of the fragment's joints carrying that asset holds no rig instance: every bone is the
// source pose's, which is the reference pose, and no curve of the rig is written.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImportAFragmentReferringIntoAnotherDoesNotStandAlone,
	"RigLogic5.DNA3.Import.AFragmentReferringIntoAnotherDoesNotStandAlone",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImportAFragmentReferringIntoAnotherDoesNotStandAlone::RunTest(const FString& Parameters)
{
	using namespace UE::DNA3Editor::ReferringFragmentTests;

	AddExpectedError(TEXT("the image as stored"), EAutomationExpectedErrorFlags::Contains, 4);
	// The rig's refusal, and the node's line at its evaluation.
	AddExpectedError(TEXT("the rig was refused"), EAutomationExpectedErrorFlags::Contains, 2);

	FReferringRig Rig;
	const uint32 ReferredTo[] = {0u};
	const uint32 Referring[] = {1u};
	const FImport Held = ImportOfBoth(*this, Rig, ReferredTo);
	if (!TestTrue(TEXT("the import takes the referred-to fragment alone"), Held.bTaken))
	{
		return false;
	}
	const TArray<uint8> Before = SerializedState(*Held.Asset);
	const FImport Refused = ImportOfBoth(*this, Rig, Referring, Held.Asset.Get());
	TestFalse(TEXT("the import refuses the referring fragment alone"), Refused.bTaken);
	TestTrue(TEXT("and leaves the asset as it stood: its state as a save writes it, byte for byte"), Before.Num() > 0 && SerializedState(*Held.Asset) == Before);
	const n2io::PersistentId Read = Rig.Rigs[0].JointIds[FAuthoredRig::DriverJoint];
	const FString Named = FString::Printf(TEXT("reference=(type=%u ordinal=%u)"), static_cast<uint32>(Read.objectType().value), Read.ordinal());
	if (TestEqual(TEXT("the refusal logs two lines"), Refused.Lines.Num(), 2))
	{
		TestTrue(TEXT("the first is the stored image's verdict, its one Error counted by code"),
			Refused.Lines[0].Text.Contains(TEXT(": the image as stored failed the semantic validation: "), ESearchCase::CaseSensitive) && Refused.Lines[0].Text.EndsWith(TEXT(", 1 error (DanglingReference x1), no warnings"), ESearchCase::CaseSensitive));
		TestTrue(TEXT("the second is that Error: of fragment 1, its reference a joint of the ordinal its twist reads"),
			Refused.Lines[1].Text.Contains(TEXT(": the image as stored: the first error: [Error] DanglingReference fragment=1 "), ESearchCase::CaseSensitive) && Refused.Lines[1].Text.Contains(Named, ESearchCase::CaseSensitive));
	}

	const FDNA3ImportSource AsAFile = ReadFileOf(*this, FReferringRig::Referring);
	TestTrue(TEXT("a file of the referring fragment alone passes as read"), AsAFile.Image.IsValid() && AsAFile.Report.Refusal == EDNA3ImportRefusal::None);
	const TStrongObjectPtr<UDNA3Asset> Empty(NewObject<UDNA3Asset>(GetTransientPackage(), NAME_None, RF_Transient));
	const TArray<uint8> EmptyState = SerializedState(*Empty);
	FDNA3ImportReport AsStored;
	TestTrue(TEXT("its import is refused and leaves the asset it was aimed at as it was"), !UDNA3AssetFactory::ImportSource(AsAFile, *GetDefault<UDNA3ImportOptions>(), Empty.Get(), nullptr, &AsStored) && SerializedState(*Empty) == EmptyState);
	TestTrue(TEXT("for the same one finding, as stored"), AsStored.Refusal == EDNA3ImportRefusal::Semantic && Listed(AsStored.IssueStats) == TEXT("Error DanglingReference x1"));

	const TStrongObjectPtr<UDNA3Asset> Alone = HoldTheReferringFragmentAlone(*this, Rig);
	URL5SharedRigs* SharedRigs = GEngine != nullptr ? GEngine->GetEngineSubsystem<URL5SharedRigs>() : nullptr;
	if (!Alone.IsValid() || !TestNotNull(TEXT("the shared rigs are there"), SharedRigs))
	{
		return false;
	}
	const TSharedPtr<const FDNA3Image> Image = Alone->GetImage();
	if (!TestTrue(TEXT("the asset hands out the image: nothing a load validates names the reference"), Image.IsValid()))
	{
		return false;
	}
	const FDNA3ImageLock<UE::DNA3Module::FFixedResidency> LockedImage = Image->TryLock();
	TestTrue(TEXT("the asset holds the referring fragment and no other"), LockedImage->GetDNA().fragments().size() == 1 && static_cast<uint32>(LockedImage->GetDNA().fragments()[0]->fragmentId()) == 1u);

	const rl5::Result Refusal = FRL5RigLogic::Validate(LockedImage, FRL5Configuration());
	TestTrue(TEXT("the library refuses the rig: a port of the twists' unit names an object no fragment of the image holds"), Refusal.status == rl5::Status::UnknownObject && Refusal.data == static_cast<std::size_t>(dna3::units::twistIdTable));
	const FRL5RigResult Taken = FRL5SharedRigsTestSeam::TakeRig(*SharedRigs, *Alone);
	TestTrue(TEXT("the asset has no shared rig, the library's refusal the rig's verdict"),
		!Taken.Rig.IsValid() && Taken.Result == Refusal);

	FAnimNodeFixture Fixture;
	const TCHAR* const Prefixes[] = {FReferringRig::Prefixes[1]};
	BuildOn(*this, Fixture, Prefixes, Alone.Get());
	TestPassesTheSourcePoseThrough(*this, TEXT("the referring fragment's mesh"), Fixture, ControlValuesOfOne);
	TestTrue(TEXT("the twist joint stands at its reference rotation beside a driver bone a quarter turn from its neutral"),
		IsTheTurn(RotationOf(Fixture, 0, FAuthoredRig::DriverJoint), QuarterTurn) && IsTheTurn(RotationOf(Fixture, 0, FAuthoredRig::TwistJoint), FQuat::Identity));
	return true;
}

// An import refused ahead of its validation empties the report it is handed: no earlier import's refusal or finding
// stays in it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImportARefusalAheadOfTheValidationEmptiesTheReport,
	"RigLogic5.DNA3.Import.ARefusalAheadOfTheValidationEmptiesTheReportItIsHanded",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImportARefusalAheadOfTheValidationEmptiesTheReport::RunTest(const FString& Parameters)
{
	using namespace UE::DNA3Editor::ReferringFragmentTests;

	AddExpectedError(TEXT("the image holds no asset 99"), EAutomationExpectedErrorFlags::Contains, 1);
	const FDNA3ImportSource AsAFile = ReadFileOf(*this, FReferringRig::ReferredTo);
	if (!TestTrue(TEXT("the file passes as read"), AsAFile.Image.IsValid()))
	{
		return false;
	}
	const TStrongObjectPtr<UDNA3Asset> Empty(NewObject<UDNA3Asset>(GetTransientPackage(), NAME_None, RF_Transient));
	const TStrongObjectPtr<UDNA3ImportOptions> Options(NewObject<UDNA3ImportOptions>(GetTransientPackage(), NAME_None, RF_Transient));
	Options->AssetId = 99;
	FDNA3ImportReport Report;
	Report.Refusal = EDNA3ImportRefusal::Semantic;
	Report.NumErrors = 1;
	TestFalse(TEXT("an asset id the image does not hold is refused"), UDNA3AssetFactory::ImportSource(AsAFile, *Options, Empty.Get(), nullptr, &Report));
	TestTrue(TEXT("and the report it is handed holds no refusal and no error"), Report.Refusal == EDNA3ImportRefusal::None && Report.NumErrors == 0);
	return true;
}

// Both fragments ticked into one asset: the import takes the file as read, byte for byte, with no finding;
// the rig is created over both and evaluates as the library's own; a node on a mesh of both fragments'
// joints writes the library's pose and curves, and the referring fragment's twist joint follows the
// referred-to fragment's driver bone, not its own, which stands at its neutral.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImportAFragmentAndTheOneItRefersIntoStandInOneAsset,
	"RigLogic5.DNA3.Import.AFragmentAndTheOneItRefersIntoStandInOneAsset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImportAFragmentAndTheOneItRefersIntoStandInOneAsset::RunTest(const FString& Parameters)
{
	using namespace UE::DNA3Editor::ReferringFragmentTests;

	FReferringRig Rig;
	const FImport Made = ImportOfBoth(*this, Rig, TConstArrayView<uint32>());
	if (!TestTrue(TEXT("the import takes both fragments"), Made.bTaken))
	{
		return false;
	}
	TestTrue(TEXT("and logs its one line: two fragments, their ten joints and four raw controls, no warning"), IsTheLineOfAnImport(Made.Lines, TEXT(": asset 1 of database 0, 2 fragments, 1 LOD, 10 joints, 4 raw controls, ")));
	const TSharedPtr<const FDNA3Image> Held = Made.Asset->GetImage();
	const FDNA3ImageLock<UE::DNA3Module::FFixedResidency> LockedHeld = Held.IsValid() ? Held->TryLock() : FDNA3ImageLock<UE::DNA3Module::FFixedResidency>();
	TestTrue(TEXT("the asset holds both fragments"), Held.IsValid() && LockedHeld->GetDNA().fragments().size() == 2 && static_cast<uint32>(LockedHeld->GetDNA().fragments()[0]->fragmentId()) == 0u && static_cast<uint32>(LockedHeld->GetDNA().fragments()[1]->fragmentId()) == 1u && Made.Asset->AssetImportData != nullptr && Made.Asset->AssetImportData->FragmentIds.IsEmpty());
	const TArray<uint8> Whole = AuthorBytes(*this, FReferringRig::Both, Rig);
	TestTrue(TEXT("and stores the file as read, byte for byte"), Whole.Num() > 0 && SameBytes(ImageBytes(Made.Asset.Get()), Whole));
	const FDNA3ImportSource AsAFile = ReadFileOf(*this, FReferringRig::Both);
	TestTrue(TEXT("which passes the validation as read with no finding"), AsAFile.Image.IsValid() && AsAFile.Report.IssueStats.IsEmpty());

	FAnimNodeFixture Fixture;
	BuildOn(*this, Fixture, FReferringRig::Prefixes, Made.Asset.Get());
	if (!TestEvaluatesAsTheLibrary(*this, TEXT("the mesh of both fragments"), Fixture, Rig.Rigs, ControlValuesOfBoth))
	{
		return false;
	}
	TestTrue(TEXT("the referred-to fragment's twist joint is turned by half of its driver bone's quarter turn"),
		IsTheTurn(RotationOf(Fixture, 0, FAuthoredRig::DriverJoint), QuarterTurn) && IsTheTurn(RotationOf(Fixture, 0, FAuthoredRig::TwistJoint), EighthTurn));
	TestTrue(TEXT("and so is the referring fragment's, whose own driver bone stands at its neutral: it reads the other fragment's"),
		IsTheTurn(RotationOf(Fixture, 1, FAuthoredRig::DriverJoint), FQuat::Identity) && IsTheTurn(RotationOf(Fixture, 1, FAuthoredRig::TwistJoint), EighthTurn));
	return true;
}

// Two meshes, each of one fragment's joints, side by side. The mesh of the referred-to fragment carries the
// asset that fragment was imported into alone: its node writes, bone for bone and curve for curve, what the
// node of a mesh of both fragments under the asset of both writes for that fragment. The mesh of the
// referring fragment has no asset an import made; carrying an asset handed that fragment alone as a package,
// its node holds no rig instance and its bones are the source pose's. Carrying the asset of both instead,
// its node evaluates the rig of both as the library's own does, and its twist joint is not turned though
// its own driver bone is a quarter turn from its neutral: the joint its twist reads is the other
// fragment's, which this mesh has no bone for.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3ImportTwoMeshesEachCarryOneFragmentOfAnAssetReferringAcrossThem,
	"RigLogic5.DNA3.Import.TwoMeshesEachCarryOneFragmentOfAnAssetReferringAcrossThem",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3ImportTwoMeshesEachCarryOneFragmentOfAnAssetReferringAcrossThem::RunTest(const FString& Parameters)
{
	using namespace UE::DNA3Editor::ReferringFragmentTests;

	// The rig's refusal, and the node's line at its evaluation.
	AddExpectedError(TEXT("the rig was refused"), EAutomationExpectedErrorFlags::Contains, 2);

	FReferringRig Rig;
	const uint32 ReferredTo[] = {0u};
	const FImport OfTheReferredTo = ImportOfBoth(*this, Rig, ReferredTo);
	const FImport OfBoth = ImportOfBoth(*this, Rig, TConstArrayView<uint32>());
	const TStrongObjectPtr<UDNA3Asset> OfTheReferring = HoldTheReferringFragmentAlone(*this, Rig);
	if (!TestTrue(TEXT("the referred-to fragment imports alone, and both into one asset"), OfTheReferredTo.bTaken && OfBoth.bTaken) || !OfTheReferring.IsValid())
	{
		return false;
	}

	const TCHAR* const ReferredToPrefix[] = {FReferringRig::Prefixes[0]};
	const TCHAR* const ReferringPrefix[] = {FReferringRig::Prefixes[1]};
	FAnimNodeFixture Both;
	BuildOn(*this, Both, FReferringRig::Prefixes, OfBoth.Asset.Get());
	FAnimNodeFixture First;
	BuildOn(*this, First, ReferredToPrefix, OfTheReferredTo.Asset.Get());
	FAnimNodeFixture Second;
	BuildOn(*this, Second, ReferringPrefix, OfTheReferring.Get());

	if (!TestEvaluatesAsTheLibrary(*this, TEXT("the mesh of both fragments"), Both, Rig.Rigs, ControlValuesOfBoth) ||
		!TestEvaluatesAsTheLibrary(*this, TEXT("the referred-to fragment's mesh"), First, TConstArrayView<FAuthoredRig>(&Rig.Rigs[0], 1), ControlValuesOfOne))
	{
		return false;
	}
	TestPassesTheSourcePoseThrough(*this, TEXT("the referring fragment's mesh under the asset of that fragment alone"), Second, MakeArrayView(ControlValuesOfBoth).RightChop(FAuthoredRig::NumControls));

	bool bTheSame = true;
	for (int32 Joint = 0; Joint < FAuthoredRig::NumJoints; ++Joint)
	{
		bTheSame = bTheSame && First.BoneSpace[Joint].GetTranslation() == Both.BoneSpace[Joint].GetTranslation() && First.BoneSpace[Joint].GetRotation() == Both.BoneSpace[Joint].GetRotation() &&
			First.BoneSpace[Joint].GetScale3D() == Both.BoneSpace[Joint].GetScale3D();
	}
	for (int32 Channel = 0; Channel < FAuthoredRig::NumControls; ++Channel)
	{
		const UE::Anim::FCurveElement* Alone = First.FindCurve(FAuthoredRig::MorphTargetCurve(FReferringRig::Prefixes[0], Channel));
		const UE::Anim::FCurveElement* Within = Both.FindCurve(FAuthoredRig::MorphTargetCurve(FReferringRig::Prefixes[0], Channel));
		bTheSame = bTheSame && Alone != nullptr && Within != nullptr && Alone->Value == Within->Value;
	}
	const UE::Anim::FCurveElement* MapAlone = First.FindCurve(FAuthoredRig::AnimatedMapCurve(FReferringRig::Prefixes[0]));
	const UE::Anim::FCurveElement* MapWithin = Both.FindCurve(FAuthoredRig::AnimatedMapCurve(FReferringRig::Prefixes[0]));
	TestTrue(TEXT("the referred-to fragment's mesh under its own asset is driven, bit for bit, as that fragment is within the asset of both"),
		bTheSame && MapAlone != nullptr && MapWithin != nullptr && MapAlone->Value == MapWithin->Value);
	TestTrue(TEXT("its twist joint turned by half of its driver bone's quarter turn"), IsTheTurn(RotationOf(First, 0, FAuthoredRig::DriverJoint), QuarterTurn) && IsTheTurn(RotationOf(First, 0, FAuthoredRig::TwistJoint), EighthTurn));
	TestTrue(TEXT("the referring fragment's twist joint is turned so on the mesh of both, its own driver bone at its neutral"),
		IsTheTurn(RotationOf(Both, 1, FAuthoredRig::DriverJoint), FQuat::Identity) && IsTheTurn(RotationOf(Both, 1, FAuthoredRig::TwistJoint), EighthTurn));
	TestTrue(TEXT("and stands at its reference rotation on its own mesh under the asset of that fragment alone"), IsTheTurn(RotationOf(Second, 0, FAuthoredRig::TwistJoint), FQuat::Identity));

	FAnimNodeFixture SecondUnderBoth;
	BuildOn(*this, SecondUnderBoth, ReferringPrefix, OfBoth.Asset.Get());
	if (!TestEvaluatesAsTheLibrary(*this, TEXT("the referring fragment's mesh under the asset of both"), SecondUnderBoth, TConstArrayView<FAuthoredRig>(&Rig.Rigs[1], 1), MakeArrayView(ControlValuesOfBoth).RightChop(FAuthoredRig::NumControls)))
	{
		return false;
	}
	TestTrue(TEXT("there its twist joint is not turned beside its own driver bone's quarter turn: the joint it reads has no bone on this mesh"),
		IsTheTurn(RotationOf(SecondUnderBoth, 0, FAuthoredRig::DriverJoint), QuarterTurn) && IsTheTurn(RotationOf(SecondUnderBoth, 0, FAuthoredRig::TwistJoint), FQuat::Identity));
	return true;
}

#endif
