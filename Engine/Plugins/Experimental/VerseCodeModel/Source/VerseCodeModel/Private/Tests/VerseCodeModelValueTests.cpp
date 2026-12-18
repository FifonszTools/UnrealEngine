// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// -----------------------------------------------------------------------------------------------------
// Reading each value kind out of source.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelReadLiteralsTest, "System.VerseCodeModel.Value.ReadLiterals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelReadLiteralsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		read_literals<public> := class:
		    Flag<public>:logic = true
		    Count<public>:int = 7
		    Negative<public>:int = -7
		    Ratio<public>:float = 1.5
		    Words<public>:string = "hi"
		    NoInit<public>:int
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("read_literals"))).Pin();
	if (!TestNotNull(TEXT("Class resolved"), Class.Get()))
	{
		return false;
	}

	if (const TSharedPtr<const FVerseCodeModelField> Flag = Class->GetField(TEXT("Flag")).Pin())
	{
		const TSharedPtr<const FVerseCodeModelLogicValue> Logic = CastNode<FVerseCodeModelLogicValue>(Flag->GetValue().Pin());
		if (TestNotNull(TEXT("Flag is a logic value"), Logic.Get()))
		{
			TestTrue(TEXT("Flag is true"), Logic->GetValue());
		}
	}

	if (const TSharedPtr<const FVerseCodeModelField> Count = Class->GetField(TEXT("Count")).Pin())
	{
		const TSharedPtr<const FVerseCodeModelIntValue> Int = CastNode<FVerseCodeModelIntValue>(Count->GetValue().Pin());
		if (TestNotNull(TEXT("Count is an int value"), Int.Get()))
		{
			TestEqual(TEXT("Count is 7"), Int->GetValue(), static_cast<int64>(7));
		}
	}

	if (const TSharedPtr<const FVerseCodeModelField> Negative = Class->GetField(TEXT("Negative")).Pin())
	{
		const TSharedPtr<const FVerseCodeModelIntValue> Int = CastNode<FVerseCodeModelIntValue>(Negative->GetValue().Pin());
		if (TestNotNull(TEXT("Negative is an int value"), Int.Get()))
		{
			// The sign folds into the literal rather than surviving as a separate expression.
			TestEqual(TEXT("Negative is -7"), Int->GetValue(), static_cast<int64>(-7));
		}
	}

	if (const TSharedPtr<const FVerseCodeModelField> Ratio = Class->GetField(TEXT("Ratio")).Pin())
	{
		const TSharedPtr<const FVerseCodeModelFloatValue> Float = CastNode<FVerseCodeModelFloatValue>(Ratio->GetValue().Pin());
		if (TestNotNull(TEXT("Ratio is a float value"), Float.Get()))
		{
			TestEqual(TEXT("Ratio is 1.5"), Float->GetValue(), 1.5);
		}
	}

	if (const TSharedPtr<const FVerseCodeModelField> Words = Class->GetField(TEXT("Words")).Pin())
	{
		const TSharedPtr<const FVerseCodeModelStringValue> String = CastNode<FVerseCodeModelStringValue>(Words->GetValue().Pin());
		if (TestNotNull(TEXT("Words is a string value"), String.Get()))
		{
			TestEqual(TEXT("Words is hi"), String->GetValue(), FString(TEXT("hi")));
		}
	}

	if (const TSharedPtr<const FVerseCodeModelField> NoInit = Class->GetField(TEXT("NoInit")).Pin())
	{
		const TSharedPtr<const FVerseCodeModelIntValue> Int = CastNode<FVerseCodeModelIntValue>(NoInit->GetValue().Pin());
		if (TestNotNull(TEXT("NoInit is a Int value"), Int.Get()))
		{
			TestEqual(TEXT("NoInit is 0"), Int->GetValue(), static_cast<int64>(0));
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// CastNode only answers for the exact class, and IsA agrees with it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAssetReadTest, "System.VerseCodeModel.Value.AssetRead", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAssetReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		using { /Verse.org/Assets }

		read_asset<public> := class:
		    M<public>:mesh = MakeAsset(mesh, "/Game/Meshes/Cube.Cube")
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class =
		Scope.GetCodeModel().FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("read_asset"))).Pin();
	if (!TestNotNull(TEXT("Class resolved"), Class.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> Field = Class->GetField(TEXT("M")).Pin();
	const TSharedPtr<const FVerseCodeModelAssetValue> Asset =
		Field.IsValid() ? CastNode<FVerseCodeModelAssetValue>(Field->GetValue().Pin()) : nullptr;
	if (TestNotNull(TEXT("M is an asset value"), Asset.Get()))
	{
		TestTrue(TEXT("Asset type"), Asset->GetTypeVersePath() == MakeVersePath(TEXT("/Verse.org/Assets/mesh")));
		TestEqual(TEXT("Object path"), Asset->GetObjectPath(), FString(TEXT("/Game/Meshes/Cube.Cube")));
		TestEqual(TEXT("Declared type"), Asset->GetDeclaredType().ToDisplayText(), FString(TEXT("mesh")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelCastTest, "System.VerseCodeModel.Value.Cast", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelCastTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		cast_subject<public> := class:
		    Count<public>:int = 1
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("cast_subject"))).Pin();
	if (!TestNotNull(TEXT("Class resolved"), Class.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> Field = Class->GetField(TEXT("Count")).Pin();
	if (!TestNotNull(TEXT("Field resolved"), Field.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelValue> Value = Field->GetValue().Pin();
	if (!TestNotNull(TEXT("Value resolved"), Value.Get()))
	{
		return false;
	}

	TestTrue(TEXT("IsA its own class"), Value->IsA<FVerseCodeModelIntValue>());
	TestFalse(TEXT("IsA another class"), Value->IsA<FVerseCodeModelFloatValue>());

	TestNotNull(TEXT("Cast to its own class"), CastNode<FVerseCodeModelIntValue>(Value.Get()));
	TestNull(TEXT("Cast to another class"), CastNode<FVerseCodeModelFloatValue>(Value.Get()));
	TestNull(TEXT("Cast of null"), CastNode<FVerseCodeModelIntValue>(static_cast<FVerseCodeModelValue*>(nullptr)));

	TestTrue(TEXT("Shared cast to its own class"), CastNode<FVerseCodeModelIntValue>(Value).IsValid());
	TestFalse(TEXT("Shared cast to another class"), CastNode<FVerseCodeModelFloatValue>(Value).IsValid());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Equality compares payloads, not spellings, and never matches across kinds.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEqualityTest, "System.VerseCodeModel.Value.Equality", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEqualityTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		equality_subject<public> := class:
		    Decimal<public>:int = 31
		    Hex<public>:int = 0x1F
		    Other<public>:int = 32
		    Ratio<public>:float = 31.0
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("equality_subject"))).Pin();
	if (!TestNotNull(TEXT("Class resolved"), Class.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> DecimalField = Class->GetField(TEXT("Decimal")).Pin();
	if (!TestNotNull(TEXT("DecimalField resolved"), DecimalField.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> HexField = Class->GetField(TEXT("Hex")).Pin();
	if (!TestNotNull(TEXT("HexField resolved"), HexField.Get()))
	{
		return false;
	}
	
	const TSharedPtr<const FVerseCodeModelField> OtherField = Class->GetField(TEXT("Other")).Pin();
	if (!TestNotNull(TEXT("OtherField resolved"), OtherField.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> RatioField = Class->GetField(TEXT("Ratio")).Pin();
	if (!TestNotNull(TEXT("RatioField resolved"), RatioField.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelValue> Decimal = DecimalField->GetValue().Pin();
	if (!TestNotNull(TEXT("Decimal Value resolved"), Decimal.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelValue> Hex = HexField->GetValue().Pin();
	if (!TestNotNull(TEXT("Hex Value resolved"), Hex.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelValue> Other = OtherField->GetValue().Pin();
	if (!TestNotNull(TEXT("Other Value resolved"), Other.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelValue> Ratio = RatioField->GetValue().Pin();
	if (!TestNotNull(TEXT("Ratio Value resolved"), Ratio.Get()))
	{
		return false;
	}

	TestTrue(TEXT("31 equals 0x1F"), Decimal->Equals(*Hex));
	TestFalse(TEXT("31 does not equal 32"), Decimal->Equals(*Other));
	TestFalse(TEXT("int 31 does not equal float 31.0"), Decimal->Equals(*Ratio));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A member whose declared type this model has no value for reads as unsupported, even when its default
// expression would read as something on its own. The value answers for the declared type rather than
// for whatever the default happens to spell, so a panel cannot offer to edit it as that other kind.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelUnsupportedTypeDefaultTest, "System.VerseCodeModel.Value.UnsupportedTypeDefault", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelUnsupportedTypeDefaultTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	// `Thing` has to be read from its declaration rather than from the source, which is why the holder
	// omits it. `any` is a type this model has no value for, unlike an interface, which reads as an
	// archetype.
	const FVerseCodeModelTestScope Scope(TEXT(R"(
		unsupported_default_circle<public> := class<concrete>:
		    Radius<public>:float = 1.0

		unsupported_default_holder<public> := class<concrete>:
		    Thing<public>:any = unsupported_default_circle{}

		unsupported_default_subject<public> := class:
		    Holder<public>:unsupported_default_holder = unsupported_default_holder{}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("unsupported_default_subject"))).Pin();
	if (!TestNotNull(TEXT("Class resolved"), Class.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> HolderField = Class->GetField(TEXT("Holder")).Pin();
	if (!TestNotNull(TEXT("Holder field"), HolderField.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelArchetypeValue> Holder =
		CastNode<FVerseCodeModelArchetypeValue>(HolderField->GetValue().Pin());
	if (!TestNotNull(TEXT("Holder is an archetype"), Holder.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelValue> Thing = Holder->GetElementValueByName(TEXT("Thing")).Pin();
	if (!TestNotNull(TEXT("Holder carries the omitted member"), Thing.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Thing reads as unsupported"), Thing->IsA<FVerseCodeModelUnsupportedValue>());

	// The default spells an archetype, and an archetype is exactly what this must not be taken for.
	TestNull(TEXT("Thing does not read as its default's archetype"), CastNode<FVerseCodeModelArchetypeValue>(Thing.Get()));

	// What cannot be shown is named by the declared type, not by the default that was rejected.
	TestTrue(TEXT("Thing names the type it could not read"), Thing->ToDisplayString().Contains(TEXT("any")));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Setting an archetype member, both in place and into a slot the source leaves out.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSetChildValueTest, "System.VerseCodeModel.Value.SetChildValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSetChildValueTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		using {/Verse.org/Colors}

		set_child_subject<public> := class:
		    Tint<public>:color = color {R := 1.0, G := 0.5, B := 0.25}
		    Partial<public>:color = color {R := 1.0}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = 	CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("set_child_subject"))).Pin();
	if (!TestNotNull(TEXT("Class resolved"), Class.Get()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> TintField = Class->GetMutableField(TEXT("Tint")).Pin();
	if (!TestNotNull(TEXT("Tint field"), TintField.Get()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> PartialField = Class->GetMutableField(TEXT("Partial")).Pin();
	if (!TestNotNull(TEXT("Partial field"), PartialField.Get()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Tint = 	CastNode<FVerseCodeModelArchetypeValue>(TintField->GetMutableValue().Pin());
	if (!TestNotNull(TEXT("Tint is an archetype"), Tint.Get()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Partial = CastNode<FVerseCodeModelArchetypeValue>(PartialField->GetMutableValue().Pin());
	if (!TestNotNull(TEXT("Partial is an archetype"), Partial.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Sets a member the source writes"), Tint->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("G")), 0.75).bOk);

	if (const TSharedPtr<const FVerseCodeModelValue> G = Tint->GetElementValueByName(TEXT("G")).Pin())
	{
		const TSharedPtr<const FVerseCodeModelFloatValue> Float = CastNode<FVerseCodeModelFloatValue>(G);
		if (TestNotNull(TEXT("G is still a float"), Float.Get()))
		{
			TestEqual(TEXT("G is 0.75"), Float->GetValue(), 0.75);
		}
	}

	TestTrue(TEXT("Sets a member the source omits"), Partial->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("G")), 0.25).bOk);

	TestFalse(TEXT("Refuses a class the member's type cannot hold"), Partial->TrySetElementValueByName<FVerseCodeModelStringValue>(FName(TEXT("B")), FString(TEXT("nope"))).bOk);

	TestFalse(TEXT("Refuses a member that does not exist"), Partial->TrySetElementValueByName<FVerseCodeModelFloatValue>(FName(TEXT("Nonexistent")), 1.0).bOk);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Regenerating source: edits land, and everything else survives untouched.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateSourceTest, "System.VerseCodeModel.Value.RegenerateSource", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVerseCodeModelRegenerateSourceTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_subject<public> := class:
			    Count<public>:int = 7
			    Hex<public>:int = 0x1F
			    Words<public>:string = "hi"
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regenerate_subject"))).Pin();
		if (!TestNotNull(TEXT("Class resolved"), Class.Get()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> CountField = Class->GetMutableField(TEXT("Count")).Pin();
		if (!TestNotNull(TEXT("Count field"), CountField.Get()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelIntValue> Count = CastNode<FVerseCodeModelIntValue>(CountField->GetMutableValue().Pin());
		if (!TestNotNull(TEXT("Count resolved"), Count.Get()))
		{
			return false;
		}

		Count->SetValue(9);

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regenerate_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	{
		const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
		if (!Reparsed.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Reparsed.GetMutableCodeModel();
		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regenerate_subject"))).Pin();
		if (!TestNotNull(TEXT("Class resolved after the round trip"), Class.Get()))
		{
			return false;
		}

		if (const TSharedPtr<const FVerseCodeModelField> CountField = Class->GetField(TEXT("Count")).Pin())
		{
			const TSharedPtr<const FVerseCodeModelIntValue> Count = CastNode<FVerseCodeModelIntValue>(CountField->GetValue().Pin());
			if (TestNotNull(TEXT("Count is still an int"), Count.Get()))
			{
				TestEqual(TEXT("The edit survives"), Count->GetValue(), static_cast<int64>(9));
			}
		}

		if (const TSharedPtr<const FVerseCodeModelField> HexField = Class->GetField(TEXT("Hex")).Pin())
		{
			const TSharedPtr<const FVerseCodeModelIntValue> Hex = CastNode<FVerseCodeModelIntValue>(HexField->GetValue().Pin());
			if (TestNotNull(TEXT("Hex is still an int"), Hex.Get()))
			{
				TestEqual(TEXT("Hex keeps its value"), Hex->GetValue(), static_cast<int64>(31));
			}
		}

		if (const TSharedPtr<const FVerseCodeModelField> WordsField = Class->GetField(TEXT("Words")).Pin())
		{
			const TSharedPtr<const FVerseCodeModelStringValue> Words = CastNode<FVerseCodeModelStringValue>(WordsField->GetValue().Pin());
			if (TestNotNull(TEXT("Words is still a string"), Words.Get()))
			{
				TestEqual(TEXT("The string survives"), Words->GetValue(), FString(TEXT("hi")));
			}
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A member declared without a value: editing it has to write the value into the declaration, which is
// the one place the writer has nothing to patch. Nothing about this is specific to the member's kind -
// an int reaches the same gap as a class-typed member does.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateUnsetMemberTest, "System.VerseCodeModel.Value.RegenerateUnsetMember", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateUnsetMemberTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			regenerate_unset_subject<public> := class:
			    Count<public>:int = 7
			    NoInit<public>:int
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regenerate_unset_subject"))).Pin();
		if (!TestNotNull(TEXT("Class resolved"), Class.Get()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> NoInitField = Class->GetMutableField(TEXT("NoInit")).Pin();
		if (!TestNotNull(TEXT("NoInit field"), NoInitField.Get()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelIntValue> NoInit = CastNode<FVerseCodeModelIntValue>(NoInitField->GetMutableValue().Pin());
		if (!TestNotNull(TEXT("NoInit is an int"), NoInit.Get()))
		{
			return false;
		}

		NoInit->SetValue(5);
		TestTrue(TEXT("The unset member reports the edit"), NoInitField->IsModified());

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(
				FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regenerate_unset_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	{
		// The declaration is reprinted rather than patched, so its qualifiers have to come through it.
		if (!TestTrue(TEXT("The value went into the declaration"), UpdatedSourceText.Contains(TEXT("NoInit<public>:int = 5"))))
		{
			AddError(FString::Printf(TEXT("Regenerated source reads:\n%s"), *UpdatedSourceText));
		}

		const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
		if (!Reparsed.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Reparsed.GetMutableCodeModel();
		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("regenerate_unset_subject"))).Pin();
		if (!TestNotNull(TEXT("Class resolved after the round trip"), Class.Get()))
		{
			return false;
		}

		if (const TSharedPtr<const FVerseCodeModelField> NoInitField = Class->GetField(TEXT("NoInit")).Pin())
		{
			const TSharedPtr<const FVerseCodeModelIntValue> NoInit = CastNode<FVerseCodeModelIntValue>(NoInitField->GetValue().Pin());
			if (TestNotNull(TEXT("NoInit is still an int"), NoInit.Get()))
			{
				TestEqual(TEXT("The value written into the declaration survives"), NoInit->GetValue(), static_cast<int64>(5));
			}
		}

		if (const TSharedPtr<const FVerseCodeModelField> CountField = Class->GetField(TEXT("Count")).Pin())
		{
			const TSharedPtr<const FVerseCodeModelIntValue> Count = CastNode<FVerseCodeModelIntValue>(CountField->GetValue().Pin());
			if (TestNotNull(TEXT("Count is still an int"), Count.Get()))
			{
				TestEqual(TEXT("Count keeps its value"), Count->GetValue(), static_cast<int64>(7));
			}
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The declared type every value carries. The point of the three in the middle: their values are
// Unsupported, so the type can only have come from the declaration.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelDeclaredTypeTest, "System.VerseCodeModel.Value.DeclaredType", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelDeclaredTypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		declared_type_tint<public> := struct<concrete>:
		    R<public>:float = 0.0

		declared_type_subject<public> := class:
		    Count<public>:int = 5
		    Computed<public>:int = 1 + 2
		    Maybe<public>:?int = option{4}
		    Tint<public>:declared_type_tint = declared_type_tint{R := 1.0}
		    Counts<public>:[]int = array{1}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class =
		CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("declared_type_subject"))).Pin();
	if (!TestNotNull(TEXT("Class resolved"), Class.Get()))
	{
		return false;
	}

	const auto TestDeclaredType = [this, &Class](FName FieldName, const TCHAR* Expected)
	{
		const TSharedPtr<const FVerseCodeModelField> Field = Class->GetField(FieldName).Pin();
		if (!TestNotNull(*FString::Printf(TEXT("%s field"), *FieldName.ToString()), Field.Get()))
		{
			return;
		}

		const TSharedPtr<const FVerseCodeModelValue> Value = Field->GetValue().Pin();
		if (TestNotNull(*FString::Printf(TEXT("%s value"), *FieldName.ToString()), Value.Get()))
		{
			TestEqual(
				*FString::Printf(TEXT("%s declared type"), *FieldName.ToString()),
				Value->GetDeclaredType().ToDisplayText(),
				FString(Expected));
		}
	};

	TestDeclaredType(TEXT("Count"), TEXT("int"));
	TestDeclaredType(TEXT("Computed"), TEXT("int"));
	TestDeclaredType(TEXT("Maybe"), TEXT("?int"));
	TestDeclaredType(TEXT("Tint"), TEXT("declared_type_tint"));
	TestDeclaredType(TEXT("Counts"), TEXT("[]int"));

	// A slot inside a value is declared too, so it carries the type of the member or element it stands for.
	if (const TSharedPtr<const FVerseCodeModelField> Counts = Class->GetField(TEXT("Counts")).Pin())
	{
		const TSharedPtr<const FVerseCodeModelArrayValue> Array =
			CastNode<FVerseCodeModelArrayValue>(Counts->GetValue().Pin());
		if (TestNotNull(TEXT("Counts is an array"), Array.Get()))
		{
			const TSharedPtr<const FVerseCodeModelValue> Element = Array->GetElementValue(0).Pin();
			if (TestNotNull(TEXT("Counts element"), Element.Get()))
			{
				TestEqual(TEXT("Element declared type"), Element->GetDeclaredType().ToDisplayText(), FString(TEXT("int")));
			}
		}
	}

	if (const TSharedPtr<const FVerseCodeModelField> Tint = Class->GetField(TEXT("Tint")).Pin())
	{
		const TSharedPtr<const FVerseCodeModelArchetypeValue> Archetype =
			CastNode<FVerseCodeModelArchetypeValue>(Tint->GetValue().Pin());
		if (TestNotNull(TEXT("Tint is an archetype"), Archetype.Get()))
		{
			const TSharedPtr<const FVerseCodeModelValue> Red = Archetype->GetElementValueByName(TEXT("R")).Pin();
			if (TestNotNull(TEXT("Tint.R"), Red.Get()))
			{
				TestEqual(TEXT("Tint.R declared type"), Red->GetDeclaredType().ToDisplayText(), FString(TEXT("float")));
			}
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A string holding the characters Verse escapes reads back unescaped, and a new one with the same
// characters is written so that the reparse reads it back unescaped too.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelStringEscapesRoundTripTest, "System.VerseCodeModel.Value.StringEscapesRoundTrip", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelStringEscapesRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FString Expected = TEXT("new \"quote\" \\ {y}");

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			escape_subject<public> := class:
			    Words<public>:string = "say \"hi\" \\ \{x\}"
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("escape_subject"))).Pin();
		if (!TestNotNull(TEXT("Class resolved"), Class.Get()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelStringValue> Words =
			ResolveMutableValueAs<FVerseCodeModelStringValue>(Class->GetMutableField(TEXT("Words")));
		if (!TestNotNull(TEXT("Words value"), Words.Get()))
		{
			return false;
		}

		TestEqual(TEXT("Reads unescaped"), Words->GetValue(), FString(TEXT("say \"hi\" \\ {x}")));

		Words->SetValue(Expected);

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("escape_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.GetCodeModel().FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("escape_subject"))).Pin();
	if (!TestNotNull(TEXT("Class resolved after the round trip"), Class.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelStringValue> Words =
		CastNode<FVerseCodeModelStringValue>(Class->GetField(TEXT("Words")).Pin()->GetValue().Pin());
	if (TestNotNull(TEXT("Words is still a string"), Words.Get()))
	{
		TestEqual(TEXT("The new string reads back unescaped"), Words->GetValue(), Expected);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Comments on and above a patched declaration are not the writer's to lose.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelCommentSurvivesPatchTest, "System.VerseCodeModel.Value.CommentSurvivesPatch", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelCommentSurvivesPatchTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			comment_subject<public> := class:
			    # Above the count
			    Count<public>:int = 1 # beside it
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("comment_subject"))).Pin();
		if (!TestNotNull(TEXT("Class resolved"), Class.Get()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelIntValue> Count =
			ResolveMutableValueAs<FVerseCodeModelIntValue>(Class->GetMutableField(TEXT("Count")));
		if (!TestNotNull(TEXT("Count value"), Count.Get()))
		{
			return false;
		}

		Count->SetValue(2);

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("comment_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	TestTrue(TEXT("The comment above survives"), UpdatedSourceText.Contains(TEXT("# Above the count")));
	TestTrue(TEXT("The comment beside survives"), UpdatedSourceText.Contains(TEXT("# beside it")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.GetCodeModel().FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("comment_subject"))).Pin();
	if (!TestNotNull(TEXT("Class resolved after the round trip"), Class.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelIntValue> Count =
		CastNode<FVerseCodeModelIntValue>(Class->GetField(TEXT("Count")).Pin()->GetValue().Pin());
	if (TestNotNull(TEXT("Count is still an int"), Count.Get()))
	{
		TestEqual(TEXT("The edit survives"), Count->GetValue(), static_cast<int64>(2));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A float patched across zero in each direction: the negation node has to be added to one declaration
// and taken off the other in the same regeneration.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFloatSignFlipsTest, "System.VerseCodeModel.Value.FloatSignFlips", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFloatSignFlipsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			sign_subject<public> := class:
			    Up<public>:float = 1.5
			    Down<public>:float = -2.5
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("sign_subject"))).Pin();
		if (!TestNotNull(TEXT("Class resolved"), Class.Get()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelFloatValue> Up = ResolveMutableValueAs<FVerseCodeModelFloatValue>(Class->GetMutableField(TEXT("Up")));
		const TSharedPtr<FVerseCodeModelFloatValue> Down = ResolveMutableValueAs<FVerseCodeModelFloatValue>(Class->GetMutableField(TEXT("Down")));
		if (!TestNotNull(TEXT("Up value"), Up.Get()) || !TestNotNull(TEXT("Down value"), Down.Get()))
		{
			return false;
		}

		Up->SetValue(-1.5);
		Down->SetValue(2.5);

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("sign_subject")), UpdatedSourceText)))
		{
			return false;
		}
	}

	const FString Compacted = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("Up is negated"), Compacted.Contains(TEXT("Up<public>:float=-1.5")));
	TestTrue(TEXT("Down is no longer negated"), Compacted.Contains(TEXT("Down<public>:float=2.5")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.GetCodeModel().FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("sign_subject"))).Pin();
	if (!TestNotNull(TEXT("Class resolved after the round trip"), Class.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelFloatValue> Up = CastNode<FVerseCodeModelFloatValue>(Class->GetField(TEXT("Up")).Pin()->GetValue().Pin());
	const TSharedPtr<const FVerseCodeModelFloatValue> Down = CastNode<FVerseCodeModelFloatValue>(Class->GetField(TEXT("Down")).Pin()->GetValue().Pin());
	if (TestNotNull(TEXT("Up is still a float"), Up.Get()) && TestNotNull(TEXT("Down is still a float"), Down.Get()))
	{
		TestEqual(TEXT("Up reads back"), Up->GetValue(), -1.5);
		TestEqual(TEXT("Down reads back"), Down->GetValue(), 2.5);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An asset value's path change is an edit like any other: modified while it differs, equal and
// unmodified once it is put back. Built by hand, so no snippet is needed.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAssetPathChangeTest, "System.VerseCodeModel.Value.AssetPathChange", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAssetPathChangeTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FVerseCodeModelAssetValue> Asset = FVerseCodeModelValue::Make<FVerseCodeModelAssetValue>(
		MakeVersePath(TEXT("/Verse.org/Assets/material")), FString(TEXT("/Game/Materials/A.A")));
	const TSharedRef<FVerseCodeModelValue> Original = FVerseCodeModelDefaultValue(Asset).MakeInstance();

	TestFalse(TEXT("Starts unmodified"), Asset->IsModified());
	TestTrue(TEXT("Equals its copy"), Asset->Equals(*Original));
	TestEqual(TEXT("Spells its type"), Asset->GetDeclaredType().ToDisplayText(), FString(TEXT("material")));

	Asset->SetObjectPath(TEXT("/Game/Materials/B.B"));
	TestTrue(TEXT("A new path modifies it"), Asset->IsModified());
	TestFalse(TEXT("And it no longer equals the copy"), Asset->Equals(*Original));
	TestEqual(TEXT("Displays the new path"), Asset->ToDisplayString(), FString(TEXT("MakeAsset(material, \"/Game/Materials/B.B\")")));

	Asset->SetObjectPath(TEXT("/Game/Materials/A.A"));
	TestFalse(TEXT("The original path is unmodified again"), Asset->IsModified());
	TestTrue(TEXT("And equals the copy again"), Asset->Equals(*Original));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The path helpers on a nested path, a one-step path and no path at all.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelPathHelpersTest, "System.VerseCodeModel.Value.PathHelpers", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelPathHelpersTest::RunTest(const FString& Parameters)
{
	const UE::Core::FVersePath Nested = MakeVersePath(TEXT("/vcm_tests/some_module/leaf"));
	TestEqual(TEXT("Leaf of a nested path"), GetVersePathLeaf(Nested), FString(TEXT("leaf")));
	TestEqual(TEXT("Parent of a nested path"), GetVersePathParent(Nested).ToString(), FString(TEXT("/vcm_tests/some_module")));

	const UE::Core::FVersePath Domain = MakeVersePath(TEXT("/vcm_tests"));
	TestEqual(TEXT("Leaf of a one-step path"), GetVersePathLeaf(Domain), FString(TEXT("vcm_tests")));
	TestFalse(TEXT("A one-step path has no parent"), GetVersePathParent(Domain).IsValid());

	const UE::Core::FVersePath None;
	TestTrue(TEXT("No path has no leaf"), GetVersePathLeaf(None).IsEmpty());
	TestFalse(TEXT("No path has no parent"), GetVersePathParent(None).IsValid());

	TestEqual(TEXT("A child of a nested path"), MakeChildVersePath(Nested, TEXT("Member")).ToString(), FString(TEXT("/vcm_tests/some_module/leaf/Member")));
	TestFalse(TEXT("A child of no path is no path"), MakeChildVersePath(None, TEXT("Member")).IsValid());
	TestFalse(TEXT("A child that is not an identifier is no path"), MakeChildVersePath(Nested, TEXT("1bad")).IsValid());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A default value answers what it holds, hands out its prototype to read, and makes fresh instances.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelDefaultValueTest, "System.VerseCodeModel.Value.DefaultValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelDefaultValueTest::RunTest(const FString& Parameters)
{
	const FVerseCodeModelDefaultValue Default(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3));

	TestTrue(TEXT("Holds an int"), Default.Holds<FVerseCodeModelIntValue>());
	TestFalse(TEXT("Does not hold a float"), Default.Holds<FVerseCodeModelFloatValue>());

	const FVerseCodeModelIntValue* Prototype = CastNode<FVerseCodeModelIntValue>(&Default.GetValue());
	if (TestNotNull(TEXT("The prototype is readable"), Prototype))
	{
		TestEqual(TEXT("The prototype's value"), Prototype->GetValue(), static_cast<int64>(3));
	}

	const TSharedPtr<FVerseCodeModelIntValue> Instance = CastNode<FVerseCodeModelIntValue>(Default.MakeInstance().ToSharedPtr());
	if (TestNotNull(TEXT("An instance is an int"), Instance.Get()))
	{
		TestEqual(TEXT("An instance starts from the prototype"), Instance->GetValue(), static_cast<int64>(3));
		TestFalse(TEXT("An instance starts unmodified"), Instance->IsModified());

		Instance->SetValue(4);
		TestEqual(TEXT("Editing an instance leaves the prototype alone"), Prototype->GetValue(), static_cast<int64>(3));
	}

	return true;
}

namespace UE::VerseCodeModel::Tests::UnauthoredValue
{
	static const TCHAR* Snippet = TEXT(
		"mu_shape<public> := class:\n"
		"    Width<public>:int = 4\n"
		"mu_interface<public> := interface {}\n"
		"mu_color<public> := enum:\n"
		"    red\n"
		"    green\n"
		"mu_box<public>(t:type) := class:\n"
		"    Held<public>:?t = false\n");
}

// What an instance holds for a declaration of each type that gives it none.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMakeUnauthoredValueTest, "System.VerseCodeModel.Value.MakeUnauthoredValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMakeUnauthoredValueTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(UnauthoredValue::Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ShapePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("mu_shape"));
	const FVerseCodeModelType Shape = FVerseCodeModelType::Named(ShapePath);

	TestNull(TEXT("An invalid type has no value"), CodeModel.MakeUnauthoredValue(FVerseCodeModelType()).Get());

	const auto TestKind = [this, &CodeModel](const TCHAR* What, const FVerseCodeModelType& Type, EVerseCodeModelNodeKind ExpectedKind) -> TSharedPtr<FVerseCodeModelValue>
	{
		const TSharedPtr<FVerseCodeModelValue> Value = CodeModel.MakeUnauthoredValue(Type);
		if (TestNotNull(*FString::Printf(TEXT("%s: a value"), What), Value.Get()))
		{
			TestEqual(*FString::Printf(TEXT("%s: its kind"), What), FString(LexToString(Value->GetNodeKind())), FString(LexToString(ExpectedKind)));
			TestEqual(*FString::Printf(TEXT("%s: declared as the type"), What), Value->GetDeclaredType().ToDisplayText(), Type.ToDisplayText());
		}
		return Value;
	};

	const TSharedPtr<FVerseCodeModelValue> Logic = TestKind(TEXT("logic"), FVerseCodeModelType::Logic(), EVerseCodeModelNodeKind::Logic);
	TestTrue(TEXT("logic is false"), CastNode<FVerseCodeModelLogicValue>(Logic.Get()) != nullptr && !CastNode<FVerseCodeModelLogicValue>(Logic.Get())->GetValue());
	const TSharedPtr<FVerseCodeModelValue> Int = TestKind(TEXT("int"), FVerseCodeModelType::Int(), EVerseCodeModelNodeKind::Int);
	TestTrue(TEXT("int is 0"), CastNode<FVerseCodeModelIntValue>(Int.Get()) != nullptr && CastNode<FVerseCodeModelIntValue>(Int.Get())->GetValue() == 0);
	const TSharedPtr<FVerseCodeModelValue> Float = TestKind(TEXT("float"), FVerseCodeModelType::Float(), EVerseCodeModelNodeKind::Float);
	TestTrue(TEXT("float is 0.0"), CastNode<FVerseCodeModelFloatValue>(Float.Get()) != nullptr && CastNode<FVerseCodeModelFloatValue>(Float.Get())->GetValue() == 0.0);
	const TSharedPtr<FVerseCodeModelValue> String = TestKind(TEXT("string"), FVerseCodeModelType::String(), EVerseCodeModelNodeKind::String);
	TestTrue(TEXT("string is empty"), CastNode<FVerseCodeModelStringValue>(String.Get()) != nullptr && CastNode<FVerseCodeModelStringValue>(String.Get())->GetValue().IsEmpty());

	// A class's own defaults, though nothing is constructed.
	const TSharedPtr<FVerseCodeModelValue> Archetype = TestKind(TEXT("class"), Shape, EVerseCodeModelNodeKind::Archetype);
	if (const FVerseCodeModelArchetypeValue* ShapeArchetype = CastNode<FVerseCodeModelArchetypeValue>(Archetype.Get()))
	{
		const FVerseCodeModelIntValue* Width = CastNode<FVerseCodeModelIntValue>(ShapeArchetype->GetElementValue(ShapeArchetype->GetElementIndex(TEXT("Width"))).Pin().Get());
		TestTrue(TEXT("The class's declared default"), Width != nullptr && Width->GetValue() == 4);
		TestFalse(TEXT("Nothing authored is modified"), Archetype->IsModified());
	}

	const TSharedPtr<FVerseCodeModelValue> Array = TestKind(TEXT("array"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Int()), EVerseCodeModelNodeKind::Array);
	TestTrue(TEXT("An empty array"), CastNode<FVerseCodeModelArrayValue>(Array.Get()) != nullptr && CastNode<FVerseCodeModelArrayValue>(Array.Get())->GetElementNum() == 0);

	const TSharedPtr<FVerseCodeModelValue> Subtype = TestKind(TEXT("subtype"), FVerseCodeModelType::SubtypeOf(Shape), EVerseCodeModelNodeKind::Reference);
	TestTrue(TEXT("A subtype names no class yet"), CastNode<FVerseCodeModelReferenceValue>(Subtype.Get()) != nullptr && !CastNode<FVerseCodeModelReferenceValue>(Subtype.Get())->GetReferencedVersePath().IsValid());

	const TSharedPtr<FVerseCodeModelValue> Enumeration = TestKind(TEXT("enumeration"), FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("mu_color"))), EVerseCodeModelNodeKind::Reference);
	TestTrue(TEXT("An enumeration names no enumerator yet"), CastNode<FVerseCodeModelReferenceValue>(Enumeration.Get()) != nullptr && !CastNode<FVerseCodeModelReferenceValue>(Enumeration.Get())->GetReferencedVersePath().IsValid());

	const TSharedPtr<FVerseCodeModelValue> Option = TestKind(TEXT("option"), FVerseCodeModelType::OptionOf(FVerseCodeModelType::Int()), EVerseCodeModelNodeKind::Option);
	TestTrue(TEXT("An unset option"), CastNode<FVerseCodeModelOptionValue>(Option.Get()) != nullptr && !CastNode<FVerseCodeModelOptionValue>(Option.Get())->IsSet());

	const FVerseCodeModelType IntBox = FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("mu_box")), { FVerseCodeModelType::Int() });
	const TSharedPtr<FVerseCodeModelValue> Box = TestKind(TEXT("parametric class given arguments"), IntBox, EVerseCodeModelNodeKind::Archetype);
	TestTrue(TEXT("A parametric class's archetype holds the arguments it is given"), CastNode<FVerseCodeModelArchetypeValue>(Box.Get()) != nullptr && CastNode<FVerseCodeModelArchetypeValue>(Box.Get())->GetInstantiatedType() == IntBox);

	// What the model has no value for: the refusals, each an unsupported value declared as the type.
	TestKind(TEXT("interface"), FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("mu_interface"))), EVerseCodeModelNodeKind::Unsupported);
	TestKind(TEXT("option of what the model has no value for"), FVerseCodeModelType::OptionOf(FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("mu_interface")))), EVerseCodeModelNodeKind::Unsupported);
	TestKind(TEXT("unsupported type"), FVerseCodeModelType::Unsupported(TEXT("weak_map(int, int)")), EVerseCodeModelNodeKind::Unsupported);

	// The model's view: a class added and not built has defaults too.
	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("mu_added"));
	const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.AddClass(AddedPath).Pin();
	if (TestNotNull(TEXT("A class added"), Added.Get()) && TestTrue(TEXT("With a field"), Added->AddField(TEXT("Depth"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(6)).IsValid()))
	{
		const TSharedPtr<FVerseCodeModelValue> AddedArchetype = TestKind(TEXT("added class"), FVerseCodeModelType::Named(AddedPath), EVerseCodeModelNodeKind::Archetype);
		const FVerseCodeModelArchetypeValue* AddedValue = CastNode<FVerseCodeModelArchetypeValue>(AddedArchetype.Get());
		const FVerseCodeModelIntValue* Depth = AddedValue != nullptr ? CastNode<FVerseCodeModelIntValue>(AddedValue->GetElementValue(AddedValue->GetElementIndex(TEXT("Depth"))).Pin().Get()) : nullptr;
		TestTrue(TEXT("The added class's field, as the model has it"), Depth != nullptr && Depth->GetValue() == 6);
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
