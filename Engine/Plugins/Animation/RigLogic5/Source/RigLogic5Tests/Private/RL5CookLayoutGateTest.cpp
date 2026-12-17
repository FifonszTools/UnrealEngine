// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "DNA3Asset.h"
#include "DNA3AssetTestSeam.h"
#include "DNA3Image.h"
#include "DNA3ImageExtension.h"
#include "DNA3Module.h"
#include "RL5AuthoredRig.h"
#include "RL5Configuration.h"
#include "RL5RigLogic.h"
#include "RL5StreamedImage.h"

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

#include <dna3/DNA.h>
#include <dna3/Filters.h>
#include <dna3/Fragment.h>
#include <dna3/Introspect.h>
#include <n2io/Filter.h>
#include <n2io/Introspect.h>
#include <n2io/Types.h>
#include <pma/ScopedPtr.h>
#include <riglogic5/riglogic/CompiledUnits.h>

namespace UE::RL5Module::CookLayoutGateTests
{
	using namespace UE::RL5Module::Tests;

	using FUnitKey = TPair<n2io::UnitType, n2io::VersionType>;

	// The offsets in its unit of every Array a unit's root holds, by (type, version), as a schema walk declares them.
	class FRootArrays final : public n2io::SchemaVisitor
	{
	public:
		virtual void onUnitBegin(const n2io::UnitMetadata& Metadata) override
		{
			Unit = FUnitKey(Metadata.type, Metadata.version);
			// A unit type walked once more, for a second fragment, adds nothing.
			bRecording = !Offsets.Contains(Unit);
			if (bRecording)
			{
				Offsets.Add(Unit);
			}
			Depth = 0;
		}

		virtual void onFieldBegin(const n2io::FieldMetadata& Metadata) override
		{
			++Depth;
			if (Depth == 1)
			{
				RootField = Metadata.offset;
				RootFieldSize = Metadata.size;
				bFirstLayer = true;
			}
		}

		virtual void onFieldEnd() override
		{
			--Depth;
		}

		virtual void onArrayBegin(n2io::LengthType DeclaredLength) override
		{
			if (Depth != 1)
			{
				return;
			}
			// A root field whose outermost layer is dynamically sized is an Array header.
			if (bRecording && bFirstLayer && DeclaredLength == 0u && RootFieldSize == sizeof(n2io::Array<uint8>))
			{
				Offsets[Unit].Add(RootField);
			}
			bFirstLayer = false;
		}

		virtual void onTargetBegin() override
		{
			bFirstLayer = Depth == 1 ? false : bFirstLayer;
		}

		TMap<FUnitKey, TArray<uint32>> Offsets;

	private:
		FUnitKey Unit;
		int32 Depth = 0;
		uint32 RootField = 0;
		uint32 RootFieldSize = 0;
		bool bFirstLayer = false;
		bool bRecording = false;
	};

	// The dump's configuration as this machine runs it.
	static FRL5Configuration OnThisMachine()
	{
		return FRL5Configuration(n2io::PersistentId(), nullptr).Resolved();
	}

	static FDNA3CookedImage Dump(TConstArrayView<uint8> Bytes)
	{
		return FRL5RigLogic::DumpCompiledUnits(Bytes, OnThisMachine(), FDNA3ImageTestSeam::GetMemoryResources()->Get(EDNA3MemoryCategory::Scratch));
	}

	// Dumped, an image a dump wrote, with one unit of a type only RigLogic 5's extension declares forged: its first
	// populated root Array, written through n2io's own header type, points its elements at the unit's end. Every other
	// byte stands as the dump wrote it. Empty where no such unit holds a populated root Array.
	static TArray<uint8> WithACompiledArrayPastItsUnit(TConstArrayView<uint8> Dumped)
	{
		pma::MemoryResource* const Scratch = FDNA3ImageTestSeam::GetMemoryResources()->Get(EDNA3MemoryCategory::Scratch);
		FRootArrays Base;
		FRootArrays Attached;
		dna3::introspect(&Base);
		{
			const pma::ScopedPtr<dna3::MemoryStream> Stream = pma::makeScoped<dna3::MemoryStream>(Scratch);
			const pma::ScopedPtr<dna3::DNA> DNA = pma::makeScoped<dna3::DNA>(Scratch);
			if (!Stream->write(reinterpret_cast<const char*>(Dumped.GetData()), static_cast<std::size_t>(Dumped.Num())) || !Stream->seek(0u) || !DNA->load(Stream.get()))
			{
				return TArray<uint8>();
			}
			TArray<rl5::CompiledUnits*, TInlineAllocator<4>> Extensions;
			for (dna3::Fragment* Fragment : DNA->fragments())
			{
				Extensions.Add(rl5::CompiledUnits::create(Fragment, Scratch));
			}
			for (const dna3::Fragment* Fragment : DNA->fragments())
			{
				dna3::introspect(*Fragment, &Attached);
			}
			for (const rl5::CompiledUnits* Each : Extensions)
			{
				rl5::CompiledUnits::destroy(Each);
			}
		}
		TArray<uint8> Forged(Dumped);
		for (const FUnitExtent& Extent : ExtentsOf(Dumped))
		{
			const FUnitKey Unit(Extent.Entry.type, Extent.Entry.version);
			const TArray<uint32>* Offsets = Base.Offsets.Contains(Unit) ? nullptr : Attached.Offsets.Find(Unit);
			for (int32 Index = 0; Offsets != nullptr && Index < Offsets->Num(); ++Index)
			{
				const uint64 Field = Extent.Offset + (*Offsets)[Index];
				n2io::Array<uint8>& Header = *reinterpret_cast<n2io::Array<uint8>*>(Forged.GetData() + Field);
				if (Header.length() > 0u)
				{
					Header.relOffset = static_cast<n2io::RelOffType>(Extent.Offset + static_cast<uint64>(Extent.Entry.size)) - static_cast<n2io::RelOffType>(Field);
					return Forged;
				}
			}
		}
		return TArray<uint8>();
	}

	// An image extension whose cook hands Carried, whatever the source image, to RigLogic 5's dump: the cook of an asset
	// whose own image passes every gate ahead of the dump meets the dump's gates over Carried. Its key is new to the
	// derived data cache at each construction, so no earlier run's value is a hit.
	class FCarriedImageExtension final : public IDNA3ImageExtension
	{
	public:
		explicit FCarriedImageExtension(TArray<uint8> InCarried)
			: Carried(MoveTemp(InCarried))
		{
		}

		virtual const n2io::ImageFilter* GetInlineUnits() const override
		{
			return &InlineUnits;
		}

		// Carried's compiled units are a rig's: every type DNA3 does not declare.
		virtual bool HoldsUnitType(n2io::UnitType Type) const override
		{
			return !DNA3Types.holdsType(Type);
		}

		virtual FDNA3CookedImage CookImage(const FDNA3Image&, n2io::PersistentId, const ITargetPlatform*) const override
		{
			return Dump(Carried);
		}

		virtual FString GetCookKey(const ITargetPlatform*) const override
		{
			return Key;
		}

		const TArray<uint8> Carried;
		const n2io::UnitTypeFilter InlineUnits = dna3::filters::presets::required();
		const n2io::UnitTypeFilter DNA3Types = dna3::filters::presets::dna();
		const FString Key = FGuid::NewGuid().ToString();
	};

	// Asset cooked for the running platform with Extension the registered image extension, the one registered before
	// registered again behind it: whether the save succeeds, and the bytes the cooked layout it made reads back as, empty
	// where it made none.
	static bool CookUnder(UDNA3Asset& Asset, const IDNA3ImageExtension* Extension, TArray<uint8>& OutLayoutBytes)
	{
		FDNA3Module& Module = FDNA3Module::Get();
		const IDNA3ImageExtension* const Standing = Module.GetImageExtension();
		const ITargetPlatform* const Running = GetRunningTargetPlatform();
		Module.UnregisterImageExtension(Standing);
		Module.RegisterImageExtension(Extension);
		TArray<uint8> Saved;
		const bool bSaved = CookSave(Asset, Saved, Running);
		Module.UnregisterImageExtension(Extension);
		Module.RegisterImageExtension(Standing);
		const TSharedPtr<const FDNA3ImageBulkData> Layout = FDNA3AssetTestSeam::GetCookedLayout(Asset, Running);
		TOptional<TArray<uint8>> Read = Layout.IsValid() ? FDNA3AssetTestSeam::ReadWhole(Layout.ToSharedRef()) : TOptional<TArray<uint8>>();
		OutLayoutBytes = Read.IsSet() ? MoveTemp(*Read) : TArray<uint8>();
		return bSaved;
	}
}

// An image carrying a compiled unit whose root Array points past the unit passes the load gates and the structural gates
// with no extension attached; the dump bounds it under the declarations it attaches, ahead of the create, and refuses
// the image, writing nothing. Its twin, the same image unforged, is dumped as before.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5CompiledUnitsTheDumpRefusesACompiledUnitPastItsUnit,
	"RigLogic5.RL5.CompiledUnits.TheDumpRefusesAnImageWhoseCompiledUnitFailsTheLayoutGateUnderItsDeclarations",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5CompiledUnitsTheDumpRefusesACompiledUnitPastItsUnit::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::CookLayoutGateTests;

	const FAuthoredRig Rig = AuthorRig(*this, 2u);
	const FDNA3CookedImage Dumped = Rig.Image.IsValid() ? Dump(Rig.Image->GetBytes()) : FDNA3CookedImage();
	const TArray<uint8> Forged = WithACompiledArrayPastItsUnit(Dumped.Bytes);
	if (!TestTrue(TEXT("the dump writes compiled units, one of which holds a populated root Array"), Dumped.Status == EDNA3CookStatus::Cooked && !Forged.IsEmpty()))
	{
		return false;
	}
	const TSharedPtr<FDNA3Image> Loaded = FDNA3ImageTestSeam::Load(TArray<uint8>(Forged)).Image;
	const dna3::Result Structural = Loaded.IsValid() ? Loaded->TryLock()->GetDNA().validate(dna3::ValidationTier::Structural) : dna3::Result(dna3::Status::LoadFailed, 0);
	TestTrue(*FString::Printf(TEXT("the forged image passes the load gates and the structural gates with no extension attached: %hs"), dna3::statusName(Structural.status)), static_cast<bool>(Structural));
	const FDNA3CookedImage Refused = Dump(Forged);
	TestTrue(*FString::Printf(TEXT("the dump refuses the image itself, writing nothing, in the words of the unit layout gate: %s"), *Refused.Message),
		Refused.Status == EDNA3CookStatus::ImageRefused && Refused.Bytes.IsEmpty()
		&& Refused.Message == FString::Printf(TEXT("it fails the unit layout gate under the compiled units' declarations: %hs"), dna3::statusName(dna3::Status::CorruptUnit)));
	const FDNA3CookedImage Twin = Dump(Dumped.Bytes);
	TestTrue(TEXT("the twin unforged is dumped: Cooked, its bytes, no message"), Twin.Status == EDNA3CookStatus::Cooked && Twin.Bytes.Num() > 0 && Twin.Message.IsEmpty());
	return true;
}

// The dump's refusal of the image fails the cook's save of the asset as the cook's other refusals of an image do: one
// error in LogDNA3 naming the gate, the archive in error, no cooked layout made. The twin carrying the unforged image
// cooks, its cooked layout the dump's bytes of that image.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDNA3CookADumpsRefusalOfTheImageFailsTheSave,
	"RigLogic5.DNA3.Cook.ADumpsRefusalOfTheImageFailsTheSaveAndMakesNoCookedLayout",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDNA3CookADumpsRefusalOfTheImageFailsTheSave::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::CookLayoutGateTests;

	const FAuthoredRig Rig = AuthorRig(*this, 2u);
	const FDNA3CookedImage Dumped = Rig.Image.IsValid() ? Dump(Rig.Image->GetBytes()) : FDNA3CookedImage();
	TArray<uint8> Forged = WithACompiledArrayPastItsUnit(Dumped.Bytes);
	UDNA3Asset* Asset = NewObject<UDNA3Asset>(GetTransientPackage(), NAME_None, RF_Transient);
	if (!TestTrue(TEXT("an asset takes the authored image and the dump's image is forged"), Rig.Image.IsValid() && !Forged.IsEmpty() && Asset->Import(Rig.Image.ToSharedRef())))
	{
		Asset->MarkAsGarbage();
		return false;
	}
	AddExpectedErrorPlain(TEXT("the image is not cooked: it fails the unit layout gate under the compiled units' declarations"), EAutomationExpectedErrorFlags::Contains, 1);
	const FCarriedImageExtension Refusing(MoveTemp(Forged));
	TArray<uint8> RefusedLayout;
	const bool bRefusedSaved = CookUnder(*Asset, &Refusing, RefusedLayout);
	TestTrue(TEXT("the save of the asset whose dump refuses the image fails and makes no cooked layout"), !bRefusedSaved && RefusedLayout.IsEmpty());
	const FCarriedImageExtension Carrying(Dumped.Bytes);
	TArray<uint8> TwinLayout;
	const bool bTwinSaved = CookUnder(*Asset, &Carrying, TwinLayout);
	const FDNA3CookedImage Direct = Dump(Dumped.Bytes);
	TestTrue(TEXT("the twin's save succeeds, its cooked layout the dump's bytes of the unforged image"), bTwinSaved && Direct.Bytes.Num() > 0 && HoldSameBytes(TwinLayout, Direct.Bytes));
	Asset->MarkAsGarbage();
	return true;
}

#endif
