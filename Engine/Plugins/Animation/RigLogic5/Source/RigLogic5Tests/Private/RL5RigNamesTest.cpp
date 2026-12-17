// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "RL5MeshMapping.h"

#include "DNA3Image.h"
#include "DNA3ImageTestSeam.h"
#include "RL5AuthoredRig.h"

#include "CoreMinimal.h"
#include "Containers/StringConv.h"
#include "Misc/AutomationTest.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <n2io/PersistentId.h>
#include <pma/ScopedPtr.h>

#include <cstddef>
#include <utility>

namespace UE::RL5Module::RigNamesTests
{
	using namespace UE::RL5Module::Tests;

	// Bytes written into a name as they stand, a NUL or an invalid UTF-8 sequence included; the literal's own last NUL
	// is not written.
	template <typename BufferType, std::size_t NumBytes>
	void SetBytes(BufferType Text, const char (&Bytes)[NumBytes])
	{
		Text.resize(static_cast<n2io::LengthType>(NumBytes - 1u));
		for (std::size_t Index = 0; Index + 1u < NumBytes; ++Index)
		{
			Text[static_cast<n2io::LengthType>(Index)] = Bytes[Index];
		}
	}

	// The name the names' read of variant 109 forms of Bytes as a joint's: the bytes under NAME_SIZE decoded by
	// FUTF8ToTCHAR into an FString (RL5MeshMapping.cpp :81-85), None for an empty text or one of NAME_SIZE characters
	// or more, else the FName of the text to its first NUL (:108).
	FName NameAsRead(const char* Bytes, int32 NumBytes)
	{
		FString Text;
		if (NumBytes > 0 && NumBytes < NAME_SIZE)
		{
			const FUTF8ToTCHAR Converted(Bytes, NumBytes);
			Text = FString::ConstructFromPtrSize(Converted.Get(), Converted.Length());
		}
		return (Text.IsEmpty() || Text.Len() >= NAME_SIZE) ? FName() : FName(*Text);
	}

	// A name read against the one expected, the name read in the line.
	bool IsName(FAutomationTestBase& Test, const TCHAR* What, FName Read, FName Expected)
	{
		return Test.TestTrue(FString::Printf(TEXT("%s (read '%s')"), What, *Read.ToString()), Read == Expected);
	}

	// The authored fragments as one image behind the structural gates alone; null, with the error added, where they refuse it.
	template <typename FragmentPtrType>
	TSharedPtr<FDNA3Image> ToStructuralImage(FAutomationTestBase& Test, FragmentPtrType First, FragmentPtrType Second)
	{
		pma::MemoryResource* MemRes = FDNA3ImageTestSeam::GetMemoryResources()->Get(EDNA3MemoryCategory::Scratch);
		auto DNA = pma::makeScoped<dna3::DNA>(MemRes);
		auto Stream = pma::makeScoped<dna3::MemoryStream>(MemRes);
		if (!DNA->attach(std::move(First)) || !DNA->attach(std::move(Second)) || !DNA->save(Stream.get()))
		{
			Test.AddError(TEXT("the authored fragments do not attach and save"));
			return nullptr;
		}
		TArray<uint8> Bytes;
		Bytes.SetNumUninitialized(static_cast<int32>(Stream->size()));
		Stream->seek(0u);
		Stream->read(reinterpret_cast<char*>(Bytes.GetData()), static_cast<std::size_t>(Bytes.Num()));
		const FDNA3ImageTestSeam::FImageResult Loaded = FDNA3ImageTestSeam::Load(MoveTemp(Bytes));
		if (!Loaded.Image.IsValid())
		{
			Test.AddError(FString::Printf(TEXT("the authored fragments do not load: %hs"), dna3::statusName(Loaded.Result.status)));
			return nullptr;
		}
		const dna3::Result Validated = Loaded.Image->TryLock()->GetDNA().validate(dna3::ValidationTier::All);
		if (!Validated)
		{
			Test.AddError(FString::Printf(TEXT("the authored fragments fail the structural gates: %hs"), dna3::statusName(Validated.status)));
			return nullptr;
		}
		return Loaded.Image;
	}

	FRL5RigNames ReadNames(const FAuthoredRig& Rig)
	{
		return FRL5RigNames::Read(Rig.Image->TryLock(), 1u, n2io::PersistentId());
	}
}

// The rig's two fragments of one asset, the second's one mesh and its pairs given the first's mesh id: the ordinal
// directory of a table gates the ids of its own fragment alone, so the image loads and passes the structural gates
// (the semantic gate refuses it, DuplicateDefinition), the gates the names are read behind. The second fragment's pairs
// name the mesh by its first definition, the first fragment's (RL5MeshMapping.cpp :70 of variant 109, IndexOfByKey).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5RigNamesAnIdDefinedTwiceIsNamedByItsFirstDefinition,
	"RigLogic5.RL5.RigNames.AnIdTwoFragmentsDefineIsNamedByItsFirstDefinition",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5RigNamesAnIdDefinedTwiceIsNamedByItsFirstDefinition::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::RigNamesTests;

	FAuthoredRig First;
	FAuthoredRig Second;
	auto FirstFragment = AuthorRigFragment(First, 1u, 0u, 1u, 0u, TEXT(""));
	auto SecondFragment = AuthorRigFragment(Second, 1u, 1u, 1u, 0u, TEXT("second_"));
	{
		SecondFragment->meshes(0u).ids()[0] = First.MeshId;
		auto Pairs = SecondFragment->meshBlendShapeChannelMappings(0u).mappings();
		for (int32 Index = 0; Index < FAuthoredRig::NumControls; ++Index)
		{
			Pairs[static_cast<n2io::LengthType>(Index)] = dna3::MeshBlendShapeChannelMapping{First.MeshId, Second.ChannelIds[Index]};
		}
	}
	First.Image = ToStructuralImage(*this, std::move(FirstFragment), std::move(SecondFragment));
	if (!First.Image.IsValid())
	{
		return false;
	}
	const FRL5RigNames Names = ReadNames(First);
	if (!TestEqual(TEXT("the pairs of both fragments are read"), Names.MeshChannels.Num(), 2 * FAuthoredRig::NumControls))
	{
		return false;
	}
	IsName(*this, TEXT("the first fragment's first pair"), Names.MeshChannels[0].MorphTarget, FName(TEXT("head_lod0_mesh__jawOpen")));
	IsName(*this, TEXT("the first fragment's second pair"), Names.MeshChannels[1].MorphTarget, FName(TEXT("head_lod0_mesh__browUp")));
	IsName(*this, TEXT("the second fragment's first pair: the mesh's first definition"), Names.MeshChannels[2].MorphTarget, FName(TEXT("head_lod0_mesh__second_jawOpen")));
	IsName(*this, TEXT("the second fragment's second pair: the mesh's first definition"), Names.MeshChannels[3].MorphTarget, FName(TEXT("head_lod0_mesh__second_browUp")));
	return true;
}

// A name is read where it is shorter than NAME_SIZE in BYTES (RL5MeshMapping.cpp :81 of variant 109) and, decoded, in
// characters (:108): a name of NAME_SIZE characters of two bytes each is past the bytes' bound, one of NAME_SIZE / 2
// such characters too, one of NAME_SIZE / 2 - 1 is read.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5RigNamesANameOfNameSizeBytesIsNone,
	"RigLogic5.RL5.RigNames.ANameOfNameSizeBytesOrMoreIsNoneAndOneByteFewerIsRead",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5RigNamesANameOfNameSizeBytesIsNone::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::RigNamesTests;

	const FString AtTheBound = FString::ChrN(NAME_SIZE, TEXT('j'));
	const FString UnderIt = FString::ChrN(NAME_SIZE - 1, TEXT('k'));
	const FString OfNameSizeCharacters = FString::ChrN(NAME_SIZE, TEXT('\u00E9'));
	const FString OfNameSizeBytes = FString::ChrN(NAME_SIZE / 2, TEXT('\u00E9'));
	const FString UnderItInBytes = FString::ChrN(NAME_SIZE / 2 - 1, TEXT('\u00E9'));
	const FAuthoredRig Rig = AuthorRig(*this, 1u, [&](dna3::Fragment& Fragment)
	{
		auto Joints = Fragment.joints(0u);
		SetText(Joints.names()[0], *AtTheBound);
		SetText(Joints.names()[1], *UnderIt);
		SetText(Joints.names()[2], *OfNameSizeCharacters);
		SetText(Joints.names()[3], *OfNameSizeBytes);
		SetText(Joints.names()[4], *UnderItInBytes);
	});
	if (!Rig.Image.IsValid())
	{
		return false;
	}
	const FRL5RigNames Names = ReadNames(Rig);
	if (!TestEqual(TEXT("every joint is read"), Names.Joints.Names.Num(), FAuthoredRig::NumJoints))
	{
		return false;
	}
	TestTrue(TEXT("NAME_SIZE bytes: None"), Names.Joints.Names[0].IsNone());
	IsName(*this, TEXT("NAME_SIZE - 1 bytes: the name"), Names.Joints.Names[1], FName(*UnderIt));
	TestTrue(TEXT("NAME_SIZE characters of two bytes: None"), Names.Joints.Names[2].IsNone());
	TestTrue(TEXT("NAME_SIZE / 2 characters of two bytes, NAME_SIZE bytes: None"), Names.Joints.Names[3].IsNone());
	IsName(*this, TEXT("NAME_SIZE / 2 - 1 characters of two bytes: the name"), Names.Joints.Names[4], FName(*UnderItInBytes));
	return true;
}

// A mesh region's mask curve "CTRL_ML_<region>" is bound by NAME_SIZE in characters once joined (RL5MeshMapping.cpp
// :99 and :108 of variant 109): a region of NAME_SIZE - 8 characters is None, one fewer is read, and one of two-byte
// characters is bound by its characters.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5RigNamesAMaskCurveIsBoundInCharacters,
	"RigLogic5.RL5.RigNames.AMaskCurveIsBoundByNameSizeInCharactersOnceJoined",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5RigNamesAMaskCurveIsBoundInCharacters::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::RigNamesTests;

	const FString Prefix = TEXT("CTRL_ML_");
	const FString AtTheBound = FString::ChrN(NAME_SIZE - Prefix.Len(), TEXT('r'));
	const FString UnderIt = FString::ChrN(NAME_SIZE - Prefix.Len() - 1, TEXT('s'));
	const FString OfTwoByteCharacters = FString::ChrN((NAME_SIZE - Prefix.Len()) / 2, TEXT('\u00E9'));
	const FAuthoredRig Rig = AuthorRig(*this, 1u, [&](dna3::Fragment& Fragment)
	{
		auto Regions = Fragment.meshRegions(0u);
		Regions.ids().resize(3u);
		for (n2io::LengthType Region = 0; Region < 3u; ++Region)
		{
			Regions.meshIds()[Region] = Fragment.meshes(0u).ids()[0];
		}
		SetText(Regions.names()[0], *AtTheBound);
		SetText(Regions.names()[1], *UnderIt);
		SetText(Regions.names()[2], *OfTwoByteCharacters);
	});
	if (!Rig.Image.IsValid())
	{
		return false;
	}
	const FRL5RigNames Names = ReadNames(Rig);
	if (!TestEqual(TEXT("every mesh region is read"), Names.MeshRegions.Names.Num(), 3))
	{
		return false;
	}
	TestTrue(TEXT("joined to NAME_SIZE characters: None"), Names.MeshRegions.Names[0].IsNone());
	IsName(*this, TEXT("joined to NAME_SIZE - 1 characters: the curve"), Names.MeshRegions.Names[1], FName(*(Prefix + UnderIt)));
	IsName(*this, TEXT("two-byte characters, bound by their characters: the curve"), Names.MeshRegions.Names[2], FName(*(Prefix + OfTwoByteCharacters)));
	return true;
}

// A pair's morph target "<mesh>__<channel>" is bound by NAME_SIZE in characters once joined (RL5MeshMapping.cpp :108
// and :234 of variant 109); a mesh name of NAME_SIZE bytes is read as an empty text (:81), so its pairs are "__<channel>".
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5RigNamesAPairsJoinIsBoundInCharacters,
	"RigLogic5.RL5.RigNames.APairsMorphTargetIsBoundByNameSizeOnceJoinedAndAMeshPastItIsEmpty",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5RigNamesAPairsJoinIsBoundInCharacters::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::RigNamesTests;

	// "__jawOpen" is 9 characters: the mesh's NAME_SIZE - 9 joins it to NAME_SIZE, and "__browUp" to NAME_SIZE - 1.
	const FString Mesh = FString::ChrN(NAME_SIZE - 9, TEXT('m'));
	const FAuthoredRig Joined = AuthorRig(*this, 1u, [&Mesh](dna3::Fragment& Fragment) { SetText(Fragment.meshes(0u).names()[0], *Mesh); });
	const FString PastTheBound = FString::ChrN(NAME_SIZE, TEXT('m'));
	const FAuthoredRig Past = AuthorRig(*this, 1u, [&PastTheBound](dna3::Fragment& Fragment) { SetText(Fragment.meshes(0u).names()[0], *PastTheBound); });
	if (!Joined.Image.IsValid() || !Past.Image.IsValid())
	{
		return false;
	}
	const FRL5RigNames JoinedNames = ReadNames(Joined);
	const FRL5RigNames PastNames = ReadNames(Past);
	if (!TestTrue(TEXT("both pairs of each are read"), JoinedNames.MeshChannels.Num() == FAuthoredRig::NumControls && PastNames.MeshChannels.Num() == FAuthoredRig::NumControls))
	{
		return false;
	}
	TestTrue(TEXT("joined to NAME_SIZE characters: None"), JoinedNames.MeshChannels[0].MorphTarget.IsNone());
	IsName(*this, TEXT("joined to NAME_SIZE - 1 characters: the morph target"), JoinedNames.MeshChannels[1].MorphTarget, FName(*(Mesh + TEXT("__browUp"))));
	IsName(*this, TEXT("a mesh name of NAME_SIZE bytes: the first pair is __<channel>"), PastNames.MeshChannels[0].MorphTarget, FName(TEXT("__jawOpen")));
	IsName(*this, TEXT("a mesh name of NAME_SIZE bytes: the second pair is __<channel>"), PastNames.MeshChannels[1].MorphTarget, FName(TEXT("__browUp")));
	return true;
}

// A name with a NUL inside: the text keeps every byte and its FName reads it to the first NUL (RL5MeshMapping.cpp :85
// and :108 of variant 109, FName(*Text)); a mask curve's region is not empty for a leading NUL (:99). A curve's '.' is
// looked for past a NUL (:116, FString::Split; its value taken from the edge round on 109, g112e1: "a").
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5RigNamesANameIsReadToItsFirstNul,
	"RigLogic5.RL5.RigNames.ANameWithANulInsideIsReadToItsFirstNul",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5RigNamesANameIsReadToItsFirstNul::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::RigNamesTests;

	const FAuthoredRig Rig = AuthorRig(*this, 1u, [](dna3::Fragment& Fragment)
	{
		auto Joints = Fragment.joints(0u);
		SetBytes(Joints.names()[0], "ab\0cd");
		SetBytes(Joints.names()[1], "\0ab");
		SetBytes(Fragment.meshes(0u).names()[0], "m\0x");
		auto Regions = Fragment.meshRegions(0u);
		Regions.ids().resize(1u);
		Regions.meshIds()[0] = Fragment.meshes(0u).ids()[0];
		SetBytes(Regions.names()[0], "\0r");
		auto Controls = Fragment.rawControls(0u);
		SetBytes(Controls.names()[0], "a.b\0c");
		SetBytes(Controls.names()[1], "a\0b.c");
	});
	if (!Rig.Image.IsValid())
	{
		return false;
	}
	const FRL5RigNames Names = ReadNames(Rig);
	if (!TestTrue(TEXT("every object is read"), Names.Joints.Names.Num() == FAuthoredRig::NumJoints && Names.MeshChannels.Num() == FAuthoredRig::NumControls
		&& Names.MeshRegions.Names.Num() == 1 && Names.RawControls.Names.Num() == FAuthoredRig::NumControls))
	{
		return false;
	}
	IsName(*this, TEXT("a joint \"ab<NUL>cd\": ab"), Names.Joints.Names[0], FName(TEXT("ab")));
	TestTrue(TEXT("a joint \"<NUL>ab\": None"), Names.Joints.Names[1].IsNone());
	IsName(*this, TEXT("a mesh \"m<NUL>x\": its first pair m"), Names.MeshChannels[0].MorphTarget, FName(TEXT("m")));
	IsName(*this, TEXT("a mesh \"m<NUL>x\": its second pair m"), Names.MeshChannels[1].MorphTarget, FName(TEXT("m")));
	IsName(*this, TEXT("a mesh region \"<NUL>r\": CTRL_ML_"), Names.MeshRegions.Names[0], FName(TEXT("CTRL_ML_")));
	IsName(*this, TEXT("a raw control \"a.b<NUL>c\": a_b"), Names.RawControls.Names[0], FName(TEXT("a_b")));
	IsName(*this, TEXT("a raw control \"a<NUL>b.c\": a, its '.' found past the NUL"), Names.RawControls.Names[1], FName(TEXT("a")));
	return true;
}

// A name is decoded by the conversion of variant 109's read, FUTF8ToTCHAR (RL5MeshMapping.cpp :84): a multi-byte
// sequence as its character, an invalid byte and a sequence cut at the name's end as that conversion gives them.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5RigNamesANameIsDecodedAsBefore,
	"RigLogic5.RL5.RigNames.AMultiByteNameAndAnInvalidByteAreDecodedByTheUTF8Conversion",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5RigNamesANameIsDecodedAsBefore::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::RigNamesTests;

	const FAuthoredRig Rig = AuthorRig(*this, 1u, [](dna3::Fragment& Fragment)
	{
		auto Joints = Fragment.joints(0u);
		SetBytes(Joints.names()[0], "j\xC3\xB6" "int");
		SetBytes(Joints.names()[1], "a\xFF" "b");
		SetBytes(Joints.names()[2], "ab\xC3");
	});
	if (!Rig.Image.IsValid())
	{
		return false;
	}
	const FRL5RigNames Names = ReadNames(Rig);
	if (!TestEqual(TEXT("every joint is read"), Names.Joints.Names.Num(), FAuthoredRig::NumJoints))
	{
		return false;
	}
	IsName(*this, TEXT("a two-byte character: its character"), Names.Joints.Names[0], FName(TEXT("j\u00F6int")));
	IsName(*this, TEXT("an invalid byte: as the conversion gives it"), Names.Joints.Names[1], NameAsRead("a\xFF" "b", 3));
	IsName(*this, TEXT("a sequence cut at the end: as the conversion gives it"), Names.Joints.Names[2], NameAsRead("ab\xC3", 3));
	IsName(*this, TEXT("an invalid byte: a?b, as the edge round on 109 read it"), Names.Joints.Names[1], FName(TEXT("a?b")));
	IsName(*this, TEXT("a cut sequence: ab?, as the edge round on 109 read it"), Names.Joints.Names[2], FName(TEXT("ab?")));
	return true;
}

// A curve is its rig name split at the FIRST '.' (RL5MeshMapping.cpp :116, FString::Split from the start, of variant
// 109): a name with no '.' is None, one with two keeps the second.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5RigNamesACurveIsSplitAtTheFirstDot,
	"RigLogic5.RL5.RigNames.ACurveIsSplitAtTheFirstDotAndANameWithNoDotIsNone",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5RigNamesACurveIsSplitAtTheFirstDot::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::RigNamesTests;

	const FAuthoredRig Rig = AuthorRig(*this, 1u, [](dna3::Fragment& Fragment)
	{
		auto Controls = Fragment.rawControls(0u);
		SetText(Controls.names()[0], TEXT("CTRL_expressions"));
		SetText(Controls.names()[1], TEXT("CTRL.expressions.jawOpen"));
		SetText(Fragment.animatedMaps(0u).names()[0], TEXT(".jawOpen"));
	});
	if (!Rig.Image.IsValid())
	{
		return false;
	}
	const FRL5RigNames Names = ReadNames(Rig);
	if (!TestTrue(TEXT("every raw control and the animated map are read"), Names.RawControls.Names.Num() == FAuthoredRig::NumControls && Names.AnimatedMaps.Names.Num() == 1))
	{
		return false;
	}
	TestTrue(TEXT("no '.': None"), Names.RawControls.Names[0].IsNone());
	IsName(*this, TEXT("two: split at the first"), Names.RawControls.Names[1], FName(TEXT("CTRL_expressions.jawOpen")));
	IsName(*this, TEXT("a leading '.': an empty object"), Names.AnimatedMaps.Names[0], FName(TEXT("_jawOpen")));
	return true;
}

#endif
