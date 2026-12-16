// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetOperations/NiagaraSystemAssetOperations.h"
#include "Curves/RichCurve.h"
#include "Editor.h"
#include "Editor/TransBuffer.h"
#include "NiagaraDataInterfaceCurve.h"
#include "NiagaraDataInterfaceVectorCurve.h"
#include "NiagaraEditorTestUtilities.h"
#include "NiagaraEditorUtilities.h"
#include "NiagaraComponent.h"
#include "Math/Box2D.h"
#include "UObject/BaseStructure.h"
#include "NiagaraEmitter.h"
#include "NiagaraExternalSystemEditorUtilities.h"
#include "NiagaraParameterStore.h"
#include "NiagaraSystem.h"
#include "NiagaraTypes.h"
#include "NiagaraUserRedirectionParameterStore.h"
#include "Tests/NiagaraUserParameterTestDataInterface.h"
#include "NiagaraVariant.h"
#include "ScopedTransaction.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "ViewModels/NiagaraSystemViewModel.h"

BEGIN_DEFINE_SPEC(FNiagaraSystemUserParameterOperationsSpec, "Niagara.Editor.AssetOperations.UserParameters",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TStrongObjectPtr<UNiagaraEmitter> Emitter;
	TStrongObjectPtr<UNiagaraSystem> System;
	TStrongObjectPtr<UTransactor> OriginalTransactor;
	TStrongObjectPtr<UTransBuffer> Transactions;
	TSharedPtr<FNiagaraSystemViewModel> Model;
	FNiagaraVariable Parameter;
	FDelegateHandle StoreChangedHandle;
	int32 StoreChanges = 0;
END_DEFINE_SPEC(FNiagaraSystemUserParameterOperationsSpec)

void FNiagaraSystemUserParameterOperationsSpec::Define()
{
	using namespace UE::Niagara::AssetOperations;

	BeforeEach([this]()
	{
		OriginalTransactor.Reset(GEditor->Trans.Get());
		Transactions.Reset(CastChecked<UTransBuffer>(GEditor->CreateTrans()));
		GEditor->Trans = Transactions.Get();
		Emitter.Reset(FNiagaraEditorTestUtilities::CreateEmptyTestEmitter());
		System.Reset(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Emitter.Get()));
		Parameter = FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), FName("User.Amount"));
		StoreChanges = 0;
	});

	AfterEach([this]()
	{
		System->GetExposedParameters().RemoveOnChangedHandler(StoreChangedHandle);
		StoreChangedHandle.Reset();
		if (Model)
		{
			Model->Cleanup();
			Model.Reset();
		}
		System->KillAllActiveCompilations();
		System.Reset();
		Emitter.Reset();
		GEditor->Trans = OriginalTransactor.Get();
		Transactions.Reset();
		OriginalTransactor.Reset();
	});

	It("Native add and default edits without a view are independently undoable", [this]()
	{
		const float Value = 23.5f;
		AddUserParameter(*System, Parameter);
		TestTrue(TEXT("Added parameter is present"), System->GetExposedParameters().IndexOf(Parameter) != INDEX_NONE);
		TestEqual(TEXT("Add records one transaction"), Transactions->GetQueueLength(), 1);
		TestTrue(TEXT("Default edit succeeds"), SetUserParameterDefaultValue(*System, Parameter, FNiagaraVariant(&Value, sizeof(Value))));
		TestEqual(TEXT("Default is stored"), System->GetExposedParameters().GetParameterValue<float>(Parameter), Value);
		TestEqual(TEXT("Default edit records another transaction"), Transactions->GetQueueLength(), 2);

		TestTrue(TEXT("Undo default succeeds"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo restores initial default"), System->GetExposedParameters().GetParameterValue<float>(Parameter), 0.0f);
		TestTrue(TEXT("Undo add succeeds"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo removes parameter membership"), System->GetExposedParameters().IndexOf(Parameter), INDEX_NONE);
		TestTrue(TEXT("Redo add succeeds"), GEditor->RedoTransaction());
		TestTrue(TEXT("Redo default succeeds"), GEditor->RedoTransaction());
		TestEqual(TEXT("Redo restores the edited default"), System->GetExposedParameters().GetParameterValue<float>(Parameter), Value);
	});

	for (bool bShouldTransact : {true, false})
	{
		It(bShouldTransact ? "Native edits join an outer transaction" : "Opted out edits still record in an outer transaction",
			[this, bShouldTransact]()
		{
			const float Value = 7.25f;
			{
				const FScopedTransaction Outer(NSLOCTEXT("NiagaraSystemUserParameterOperationsTests", "AddWithDefault", "Add parameter with default"));
				AddUserParameter(*System, Parameter, bShouldTransact);
				TestTrue(TEXT("Default edit succeeds"),
					SetUserParameterDefaultValue(*System, Parameter, FNiagaraVariant(&Value, sizeof(Value)), bShouldTransact));
			}
			TestEqual(TEXT("Outer scope groups both operations"), Transactions->GetQueueLength(), 1);
			TestTrue(TEXT("Undo grouped edit succeeds"), GEditor->UndoTransaction());
			TestEqual(TEXT("Undo removes the added parameter"), System->GetExposedParameters().IndexOf(Parameter), INDEX_NONE);
			TestTrue(TEXT("Redo grouped edit succeeds"), GEditor->RedoTransaction());
			TestEqual(TEXT("Redo restores its default"), System->GetExposedParameters().GetParameterValue<float>(Parameter), Value);
		});
	}

	It("Opted out edits retain parameter-store notifications", [this]()
	{
		StoreChangedHandle = System->GetExposedParameters().AddOnChangedHandler(
			FNiagaraParameterStore::FOnChanged::FDelegate::CreateLambda([this]() { ++StoreChanges; }));
		AddUserParameter(*System, Parameter, false);
		TestTrue(TEXT("Add notifies the store"), StoreChanges > 0);
		StoreChanges = 0;
		const float Value = 12.0f;
		TestTrue(TEXT("Default edit succeeds"),
			SetUserParameterDefaultValue(*System, Parameter, FNiagaraVariant(&Value, sizeof(Value)), false));
		TestEqual(TEXT("Default edit notifies once"), StoreChanges, 1);
		TestEqual(TEXT("Default is stored"), System->GetExposedParameters().GetParameterValue<float>(Parameter), Value);
		TestEqual(TEXT("Opted out edits create no undo entries"), Transactions->GetQueueLength(), 0);
	});

	It("Missing parameters and incorrect byte sizes are rejected without mutation", [this]()
	{
		const float Value = 19.0f;
		TestFalse(TEXT("Missing parameter is rejected"), SetUserParameterDefaultValue(*System, Parameter, FNiagaraVariant(&Value, sizeof(Value))));
		TestEqual(TEXT("Rejected default does not add a parameter"), System->GetExposedParameters().IndexOf(Parameter), INDEX_NONE);

		System->GetExposedParameters().AddParameter(Parameter);
		StoreChangedHandle = System->GetExposedParameters().AddOnChangedHandler(
			FNiagaraParameterStore::FOnChanged::FDelegate::CreateLambda([this]() { ++StoreChanges; }));
		const double WrongSizeValue = 32.0;
		TestFalse(TEXT("Wrong byte size is rejected"),
			SetUserParameterDefaultValue(*System, Parameter, FNiagaraVariant(&WrongSizeValue, sizeof(WrongSizeValue))));
		TestEqual(TEXT("Rejected default preserves the value"), System->GetExposedParameters().GetParameterValue<float>(Parameter), 0.0f);
		TestEqual(TEXT("Rejected edits create no undo entries"), Transactions->GetQueueLength(), 0);
		TestEqual(TEXT("Rejected default does not notify"), StoreChanges, 0);
	});

	It("Create validates the initial payload before adding or transacting", [this]()
	{
		const double WrongSize = 2.0;
		TestFalse(TEXT("Wrong initial size is rejected"), CreateUserParameter(*System, Parameter, FNiagaraVariant(&WrongSize, sizeof(WrongSize))));
		TestEqual(TEXT("Rejected create leaves no parameter"), System->GetExposedParameters().IndexOf(Parameter), INDEX_NONE);
		TestEqual(TEXT("Rejected create leaves no transaction"), Transactions->GetQueueLength(), 0);
		const float Initial = 4.0f;
		StoreChangedHandle = System->GetExposedParameters().AddOnChangedHandler(
			FNiagaraParameterStore::FOnChanged::FDelegate::CreateLambda([this, Initial]()
			{
				++StoreChanges;
				TestEqual(TEXT("Observer sees the authored initial value"), System->GetExposedParameters().GetParameterValue<float>(Parameter), Initial);
			}));
		TestTrue(TEXT("Create with initial default"), CreateUserParameter(*System, Parameter, FNiagaraVariant(&Initial, sizeof(Initial))));
		TestEqual(TEXT("One undo entry for the complete create"), Transactions->GetQueueLength(), 1);
		TestFalse(TEXT("Collision is rejected"), CreateUserParameter(*System, Parameter, FNiagaraVariant(&Initial, sizeof(Initial))));
		TestEqual(TEXT("Only the successful create notifies"), StoreChanges, 1);
		System->GetExposedParameters().RemoveOnChangedHandler(StoreChangedHandle);
		StoreChangedHandle.Reset();
		TestTrue(TEXT("Undo complete create"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo removes membership"), System->GetExposedParameters().IndexOf(Parameter), INDEX_NONE);
		TestTrue(TEXT("Redo complete create"), GEditor->RedoTransaction());
		TestEqual(TEXT("Redo restores initial default"), System->GetExposedParameters().GetParameterValue<float>(Parameter), Initial);
	});

	It("Failed data interface creation preserves the enclosing undo transaction", [this]()
	{
		TStrongObjectPtr<UNiagaraUserParameterTestDataInterface> Source(NewObject<UNiagaraUserParameterTestDataInterface>());
		const FNiagaraVariable Rejected(FNiagaraTypeDefinition(Source->GetClass()), FName("User.Rejected"));
		FNiagaraUserRedirectionParameterStore& Store = System->GetExposedParameters();
		{
			const FScopedTransaction Outer(NSLOCTEXT("NiagaraSystemUserParameterOperationsTests", "CreateParameters", "Create parameters"));
			AddUserParameter(*System, Parameter, false);
			TestFalse(TEXT("Create reports the failed copy"), CreateUserParameter(*System, Rejected, FNiagaraVariant(Source.Get())));
			TestTrue(TEXT("The compatible data interface was asked to copy"), Source->bCopyAttempted);
			TestTrue(TEXT("Caller's transaction remains active"), GEditor->IsTransactionActive());
		}
		TestEqual(TEXT("Failed create removes its parameter"), Store.IndexOf(Rejected), INDEX_NONE);
		TestTrue(TEXT("Earlier edit survives the failed create"), Store.IndexOf(Parameter) != INDEX_NONE);
		TestEqual(TEXT("Caller has one undo entry"), Transactions->GetQueueLength(), 1);
		TestTrue(TEXT("Undo caller's edit"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo removes the earlier parameter"), Store.IndexOf(Parameter), INDEX_NONE);
		TestTrue(TEXT("Redo caller's edit"), GEditor->RedoTransaction());
		TestTrue(TEXT("Redo restores the earlier parameter"), Store.IndexOf(Parameter) != INDEX_NONE);
		TestEqual(TEXT("Redo preserves the failed create rollback"), Store.IndexOf(Rejected), INDEX_NONE);
	});

	It("Position defaults retain authored precision through native edits and undo", [this]()
	{
		const FNiagaraVariable PositionParameter(FNiagaraTypeDefinition::GetPositionDef(), FName("User.Position"));
		const FVector Initial(1000000000.125, 0.25, -2000000000.5);
		const FVector Changed(3000000000.75, 7.25, -4000000000.125);
		AddUserParameter(*System, PositionParameter, false);
		TestTrue(TEXT("Initialize position"), SetUserParameterDefaultValue(*System, PositionParameter, FNiagaraVariant(&Initial, sizeof(Initial)), false));
		TestTrue(TEXT("Set position"), SetUserParameterDefaultValue(*System, PositionParameter, FNiagaraVariant(&Changed, sizeof(Changed))));
		FNiagaraVariant Read;
		TestTrue(TEXT("Read authored position"), System->GetExposedParameters().GetParameterValue(PositionParameter, Read));
		TestTrue(TEXT("Authored position retains exact double bytes"), Read == FNiagaraVariant(&Changed, sizeof(Changed)));
		TestTrue(TEXT("Undo position"), GEditor->UndoTransaction());
		TestTrue(TEXT("Read position after undo"), System->GetExposedParameters().GetParameterValue(PositionParameter, Read));
		TestTrue(TEXT("Undo restores exact authored bytes"), Read == FNiagaraVariant(&Initial, sizeof(Initial)));
		const FNiagaraPosition NativePosition(1.25f, -2.5f, 3.75f);
		TestTrue(TEXT("Native float position input is accepted"), SetUserParameterDefaultValue(*System, PositionParameter, FNiagaraVariant(&NativePosition, sizeof(NativePosition)), false));
		TestTrue(TEXT("Native float input reads back as authored position"), System->GetExposedParameters().GetParameterValue(PositionParameter, Read));
		if (TestTrue(TEXT("Position reads use double storage"), Read.IsValid(FNiagaraTypeHelper::GetVectorDef())))
		{
			TestEqual(TEXT("Returned position contains the promoted coordinates"), Read.GetBytesValue<FVector>(FNiagaraTypeHelper::GetVectorDef()), FVector(NativePosition), 0.0f);
		}
		const float MalformedPosition[] = {1.0f, 2.0f, 3.0f, 4.0f};
		const int32 TransactionCount = Transactions->GetQueueLength();
		TestFalse(TEXT("Unsupported position byte size is rejected"), SetUserParameterDefaultValue(*System, PositionParameter, FNiagaraVariant(MalformedPosition, sizeof(MalformedPosition))));
		const FNiagaraVariant BeforeRejection = Read;
		TestTrue(TEXT("Read position after rejection"), System->GetExposedParameters().GetParameterValue(PositionParameter, Read));
		TestTrue(TEXT("Rejected position write preserves authored bytes"), Read == BeforeRejection);
		TestEqual(TEXT("Rejected position write does not transact"), Transactions->GetQueueLength(), TransactionCount);
		TestTrue(TEXT("Rejected write retains redo history"), GEditor->RedoTransaction());
		TestTrue(TEXT("Read redone position"), System->GetExposedParameters().GetParameterValue(PositionParameter, Read));
		TestTrue(TEXT("Redo restores the original edit"), Read == FNiagaraVariant(&Changed, sizeof(Changed)));
	});

	It("Object defaults reject wrong variant modes and incompatible classes without writes", [this]()
	{
		const FNiagaraVariable ObjectParameter(FNiagaraTypeDefinition(UNiagaraEmitter::StaticClass()), FName("User.Emitter"));
		AddUserParameter(*System, ObjectParameter, false);
		TestTrue(TEXT("Initialize non-null object"), SetUserParameterDefaultValue(*System, ObjectParameter, FNiagaraVariant(TObjectPtr<UObject>(Emitter.Get())), false));
		const int32 Bytes = 0;
		TestFalse(TEXT("Bytes are not an object value"), SetUserParameterDefaultValue(*System, ObjectParameter, FNiagaraVariant(&Bytes, sizeof(Bytes))));
		TestFalse(TEXT("Wrong object class is rejected"), SetUserParameterDefaultValue(*System, ObjectParameter, FNiagaraVariant(TObjectPtr<UObject>(System.Get()))));
		TestEqual(TEXT("Rejected values preserve the existing object"), System->GetExposedParameters().GetUObject(ObjectParameter).Get(), static_cast<UObject*>(Emitter.Get()));
		TestEqual(TEXT("Rejections do not transact"), Transactions->GetQueueLength(), 0);
	});

	It("Allocated position defaults retain their supplied coordinates", [this]()
	{
		FNiagaraVariable PositionParameter(FNiagaraTypeDefinition::GetPositionDef(), FName("User.Position"));
		const FNiagaraPosition Position(1.0f, -2.0f, 3.0f);
		PositionParameter.SetValue(Position);
		System->GetExposedParameters().AddParameter(PositionParameter);
		const TOptional<FNiagaraVariant> Default = FNiagaraEditorUtilities::UserParameters::FindUserParameterDefaultForSystem(*System, PositionParameter);
		const FVector Expected(Position);
		if (TestTrue(TEXT("Allocated position has a default"), Default.IsSet()))
		{
			TestTrue(TEXT("Allocated position initializes authored data"), Default.GetValue() == FNiagaraVariant(&Expected, sizeof(Expected)));
		}
	});

	It("Legacy default getter preserves null data interface mode", [this]()
	{
		const FNiagaraVariable CurveParameter(FNiagaraTypeDefinition(UNiagaraDataInterfaceCurve::StaticClass()), FName("User.Curve"));
		System->GetExposedParameters().AddParameter(CurveParameter, false);
		const TOptional<FNiagaraVariant> Default = FNiagaraEditorUtilities::UserParameters::FindUserParameterDefaultForSystem(*System, CurveParameter);
		if (TestTrue(TEXT("Existing null interface has a default"), Default.IsSet())
			&& TestTrue(TEXT("Null interface retains its storage mode"), Default->GetMode() == ENiagaraVariantMode::DataInterface))
		{
			TestNull(TEXT("Stored null interface is returned"), Default->GetDataInterface());
		}
	});

	It("Legacy default getters round trip authored positions", [this]()
	{
		const FNiagaraVariable PositionParameter(FNiagaraTypeDefinition::GetPositionDef(), FName("User.Position"));
		const FVector Authored(1000000000.125, -2000000000.25, 3000000000.5);
		System->GetExposedParameters().SetPositionParameterValue(Authored, PositionParameter.GetName(), true);
		const TOptional<FNiagaraVariant> Default = FNiagaraEditorUtilities::UserParameters::FindUserParameterDefaultForSystem(*System, PositionParameter);
		if (TestTrue(TEXT("Legacy getter finds position"), Default.IsSet()))
		{
			TestTrue(TEXT("Legacy getter returns exact authored bytes"), Default.GetValue() == FNiagaraVariant(&Authored, sizeof(Authored)));
			TestTrue(TEXT("Legacy default can be written back"), SetUserParameterDefaultValue(*System, PositionParameter, Default.GetValue(), false));
			FNiagaraVariant Read;
			TestTrue(TEXT("Read round-tripped position"), System->GetExposedParameters().GetParameterValue(PositionParameter, Read));
			TestTrue(TEXT("Round trip retains authored precision"), Read == FNiagaraVariant(&Authored, sizeof(Authored)));
		}
	});

	It("Legacy default getters round trip native LWC structs", [this]()
	{
		const FNiagaraTypeDefinition Type(TBaseStructure<FBox2D>::Get());
		FNiagaraTypeHelper::GetSWCStruct(Type.GetScriptStruct());
		FNiagaraVariable BoundsParameter(Type, FName("User.Bounds"));
		const FBox2D Bounds(FVector2D(1.25, -2.5), FVector2D(4.5, 5.75));
		BoundsParameter.SetValue(Bounds);
		System->GetExposedParameters().AddParameter(BoundsParameter);
		TestTrue(TEXT("Fixture uses a simulation converter"), System->GetExposedParameters().GetStructConverter(BoundsParameter).IsValid());
		const TOptional<FNiagaraVariant> Default = FNiagaraEditorUtilities::UserParameters::FindUserParameterDefaultForSystem(*System, BoundsParameter);
		if (TestTrue(TEXT("Legacy getter finds bounds"), Default.IsSet()))
		{
			TestTrue(TEXT("Legacy default can be written back"), SetUserParameterDefaultValue(*System, BoundsParameter, Default.GetValue(), false));
			FNiagaraVariant Read;
			if (TestTrue(TEXT("Read round-tripped bounds"), System->GetExposedParameters().GetParameterValue(BoundsParameter, Read))
				&& TestTrue(TEXT("Bounds use native storage"), Read.IsValidLiteral(Type)))
			{
				const FBox2D Actual = Read.GetBytesValue<FBox2D>(Type);
				TestTrue(TEXT("Round trip retains minimum"), Actual.Min == Bounds.Min);
				TestTrue(TEXT("Round trip retains maximum"), Actual.Max == Bounds.Max);
				TestEqual(TEXT("Round trip retains validity"), Actual.bIsValid, Bounds.bIsValid);
			}
		}
	});

	It("Component resets preserve default positions when copied and resolved", [this]()
	{
		const FNiagaraVariable PositionParameter(FNiagaraTypeDefinition::GetPositionDef(), FName("User.Position"));
		const FVector Authored(1000000000.125, -2000000000.25, 3000000000.5);
		const FVector Origin(1000000000.0, -2000000000.0, 3000000000.0);
		System->GetExposedParameters().SetPositionParameterValue(Authored, PositionParameter.GetName(), true);
		TStrongObjectPtr<UNiagaraComponent> Component(NewObject<UNiagaraComponent>());
		Component->SetAsset(System.Get());
		Component->SetVariablePosition(PositionParameter.GetName(), FVector(42.0, 43.0, 44.0));
		Component->SetUserParametersToDefaultValues();
		FNiagaraUserRedirectionParameterStore ProxyStore;
		Component->GetOverrideParameters().CopyParametersTo(ProxyStore, false);
		FNiagaraVariant Read;
		TestTrue(TEXT("Copied reset default reads back"), ProxyStore.GetParameterValue(PositionParameter, Read));
		TestTrue(TEXT("Reset restores authored default"), Read == FNiagaraVariant(&Authored, sizeof(Authored)));
		ProxyStore.ResolvePositions(FNiagaraLWCConverter(Origin));
		if (TestTrue(TEXT("Copied reset parameter exists"), ProxyStore.IndexOf(PositionParameter) != INDEX_NONE))
		{
			TestTrue(TEXT("Copied reset resolves the default instead of the old override"), FVector3f(ProxyStore.GetParameterValue<FNiagaraPosition>(PositionParameter)) == FVector3f(0.125f, -0.25f, 0.5f));
		}
	});

	for (bool bReadOnly : {false, true})
	{
		It(bReadOnly ? "Read-only editor callers still reject parameter edits" : "Editor callers retain parameter undo behavior", [this, bReadOnly]()
		{
			System->GetExposedParameters().AddParameter(Parameter);
			FNiagaraSystemViewModelOptions Options;
			Options.bCanAutoCompile = false;
			Options.bCanSimulate = false;
			Options.bCompileForEdit = false;
			Options.bIsReadOnly = bReadOnly;
			Model = MakeShared<FNiagaraSystemViewModel>();
			Model->Initialize(*System, Options);

			const FNiagaraVariable Added(FNiagaraTypeDefinition::GetFloatDef(), FName("User.Added"));
			Model->AddParameter(Added);
			const float Value = 41.0f;
			TestEqual(TEXT("Default edit respects view-model access"),
				Model->SetParameterDefaultValue(Parameter, FNiagaraVariant(&Value, sizeof(Value))), !bReadOnly);
			TestEqual(TEXT("Add respects view-model access"), System->GetExposedParameters().IndexOf(Added) != INDEX_NONE, !bReadOnly);
			TestEqual(TEXT("Default respects view-model access"),
				System->GetExposedParameters().GetParameterValue<float>(Parameter), bReadOnly ? 0.0f : Value);
			TestEqual(TEXT("Editor transaction policy is preserved"), Transactions->GetQueueLength(), bReadOnly ? 0 : 2);
			if (!bReadOnly)
			{
				TestTrue(TEXT("Undo editor default succeeds"), GEditor->UndoTransaction());
				TestEqual(TEXT("Undo restores editor default"), System->GetExposedParameters().GetParameterValue<float>(Parameter), 0.0f);
				TestTrue(TEXT("Undo editor add succeeds"), GEditor->UndoTransaction());
				TestEqual(TEXT("Undo restores editor membership"), System->GetExposedParameters().IndexOf(Added), INDEX_NONE);
			}
		});
	}

	It("Existing object-reference and data-interface copy semantics are preserved", [this]()
	{
		const FNiagaraVariable ObjectParameter(FNiagaraTypeDefinition(UObject::StaticClass()), FName("User.Object"));
		const FNiagaraVariable CurveParameter(FNiagaraTypeDefinition(UNiagaraDataInterfaceCurve::StaticClass()), FName("User.Curve"));
		AddUserParameter(*System, ObjectParameter, false);
		AddUserParameter(*System, CurveParameter, false);
		UObject* Object = Emitter.Get();
		TestTrue(TEXT("Object default is accepted"),
			SetUserParameterDefaultValue(*System, ObjectParameter, FNiagaraVariant(TObjectPtr<UObject>(Object)), false));
		TestEqual(TEXT("Object reference is retained"), System->GetExposedParameters().GetUObject(ObjectParameter).Get(), Object);

		UNiagaraDataInterfaceCurve* OwnedCurve = CastChecked<UNiagaraDataInterfaceCurve>(
			System->GetExposedParameters().GetDataInterface(CurveParameter));
		TStrongObjectPtr<UNiagaraDataInterfaceCurve> SourceCurve(NewObject<UNiagaraDataInterfaceCurve>());
		SourceCurve->Curve.AddKey(0.0f, 2.0f);
		SourceCurve->Curve.AddKey(1.0f, 8.0f);
		TestTrue(TEXT("Curve default is copied"),
			SetUserParameterDefaultValue(*System, CurveParameter, FNiagaraVariant(SourceCurve.Get()), false));
		TestEqual(TEXT("Existing owned interface identity is retained"),
			System->GetExposedParameters().GetDataInterface(CurveParameter), static_cast<UNiagaraDataInterface*>(OwnedCurve));
		TestEqual(TEXT("Curve content is copied"), OwnedCurve->Curve.Eval(1.0f), 8.0f);

		TStrongObjectPtr<UNiagaraDataInterfaceVectorCurve> WrongClass(NewObject<UNiagaraDataInterfaceVectorCurve>());
		TestFalse(TEXT("Mismatched interface class is rejected"),
			SetUserParameterDefaultValue(*System, CurveParameter, FNiagaraVariant(WrongClass.Get())));
		TestEqual(TEXT("Rejected interface default preserves content"), OwnedCurve->Curve.Eval(1.0f), 8.0f);
		TestEqual(TEXT("Rejected interface default creates no transaction"), Transactions->GetQueueLength(), 0);

		System->GetExposedParameters().SetDataInterface(WrongClass.Get(), System->GetExposedParameters().IndexOf(CurveParameter));
		int32 ModifiedInterfaces = 0;
		const FDelegateHandle ModifiedHandle = FCoreUObjectDelegates::OnObjectModified.AddLambda([&ModifiedInterfaces, Interface = WrongClass.Get()] AUTORTFM_ENABLE (UObject* Object)
		{
			if (Object == Interface)
			{
				++ModifiedInterfaces;
			}
		});
		TestFalse(TEXT("Incompatible stored interface rejects a valid source"),
			SetUserParameterDefaultValue(*System, CurveParameter, FNiagaraVariant(SourceCurve.Get())));
		TestEqual(TEXT("Incompatible destination is retained"), System->GetExposedParameters().GetDataInterface(CurveParameter), static_cast<UNiagaraDataInterface*>(WrongClass.Get()));
		FCoreUObjectDelegates::OnObjectModified.Remove(ModifiedHandle);
		TestEqual(TEXT("Rejected destination does not modify the interface"), ModifiedInterfaces, 0);
		TestEqual(TEXT("Rejected destination creates no transaction"), Transactions->GetQueueLength(), 0);
	});

	It("The external add keeps a configured data interface default, in one transaction that undo removes", [this]()
	{
		TStrongObjectPtr<UNiagaraDataInterfaceCurve> SourceCurve(NewObject<UNiagaraDataInterfaceCurve>());
		SourceCurve->Curve.AddKey(0.0f, 2.0f);
		SourceCurve->Curve.AddKey(1.0f, 8.0f);
		FNiagaraExt_UserVariable Variable;
		Variable.Name = FName("User.Curve");
		Variable.Type = FNiagaraTypeDefinition(UNiagaraDataInterfaceCurve::StaticClass());
		Variable.DefaultValue.Set(Variable.Type, FNiagaraVariant(SourceCurve.Get()));
		const FNiagaraVariable CurveParameter(Variable.Type, Variable.Name);

		FNiagaraExternalEditContext Context(System.Get());
		UNiagaraExternalEditUtilities::AddUserVariable(System.Get(), Variable, Context);
		TestTrue(TEXT("No errors are reported"), Context.Errors.IsEmpty());
		UNiagaraDataInterfaceCurve* OwnedCurve = Cast<UNiagaraDataInterfaceCurve>(System->GetExposedParameters().GetDataInterface(CurveParameter));
		if (!TestNotNull(TEXT("The system owns a curve for the variable"), OwnedCurve))
		{
			return;
		}
		TestTrue(TEXT("It is the system's own copy"), OwnedCurve != SourceCurve.Get() && OwnedCurve->GetOuter() == System.Get());
		TestEqual(TEXT("With the configured keys"), OwnedCurve->Curve.Eval(1.0f), 8.0f);
		TestEqual(TEXT("One transaction"), Transactions->GetQueueLength(), 1);
		TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo removes the variable"), System->GetExposedParameters().IndexOf(CurveParameter), INDEX_NONE);

		FNiagaraExt_UserVariable Mismatched = Variable;
		Mismatched.Name = FName("User.Mismatched");
		TStrongObjectPtr<UNiagaraDataInterfaceVectorCurve> WrongClass(NewObject<UNiagaraDataInterfaceVectorCurve>());
		Mismatched.DefaultValue.Set(Mismatched.Type, FNiagaraVariant(WrongClass.Get()));
		const int32 NumTransactions = Transactions->GetQueueLength();
		FNiagaraExternalEditContext RefusedContext(System.Get());
		UNiagaraExternalEditUtilities::AddUserVariable(System.Get(), Mismatched, RefusedContext);
		TestFalse(TEXT("A default of another class is refused with an error"), RefusedContext.Errors.IsEmpty());
		TestEqual(TEXT("Without adding the variable"), System->GetExposedParameters().IndexOf(FNiagaraVariable(Mismatched.Type, Mismatched.Name)), INDEX_NONE);
		TestEqual(TEXT("Or recording a transaction"), Transactions->GetQueueLength(), NumTransactions);
		TestTrue(TEXT("So the undone add can still be redone"), Transactions->CanRedo());
	});

	It("The external add refuses a user variable of the same name and another type, without writing", [this]()
	{
		const float Value = 1.25f;
		FNiagaraExt_UserVariable FloatVariable;
		FloatVariable.Name = FName("User.Swap");
		FloatVariable.Type = FNiagaraTypeDefinition::GetFloatDef();
		FloatVariable.DefaultValue.Set(FloatVariable.Type, FNiagaraVariant(&Value, sizeof(Value)));
		FNiagaraExternalEditContext Context(System.Get());
		UNiagaraExternalEditUtilities::AddUserVariable(System.Get(), FloatVariable, Context);
		TestTrue(TEXT("The float is added"), Context.Errors.IsEmpty());

		const int32 IntValue = 7;
		FNiagaraExt_UserVariable IntVariable = FloatVariable;
		IntVariable.Type = FNiagaraTypeDefinition::GetIntDef();
		IntVariable.DefaultValue.Set(IntVariable.Type, FNiagaraVariant(&IntValue, sizeof(IntValue)));
		const int32 NumTransactions = Transactions->GetQueueLength();
		FNiagaraExternalEditContext CheckContext(System.Get());
		TestFalse(TEXT("Another type of the same name is refused"), UNiagaraExternalEditUtilities::CanAddUserVariable(System.Get(), IntVariable, CheckContext));
		FNiagaraExternalEditContext RefusedContext(System.Get());
		UNiagaraExternalEditUtilities::AddUserVariable(System.Get(), IntVariable, RefusedContext);
		TestTrue(TEXT("The add says to remove it first"), RefusedContext.Errors.Num() > 0 && RefusedContext.Errors.Last().ToString().Contains(TEXT("Remove it first")));
		FNiagaraExt_UserVariable ShortName = IntVariable;
		ShortName.Name = FName("Swap");
		FNiagaraExternalEditContext ShortContext(System.Get());
		TestFalse(TEXT("A name without the User namespace is the same variable"), UNiagaraExternalEditUtilities::CanAddUserVariable(System.Get(), ShortName, ShortContext));
		TestEqual(TEXT("The int is not added"), System->GetExposedParameters().IndexOf(FNiagaraVariable(IntVariable.Type, IntVariable.Name)), INDEX_NONE);
		TestEqual(TEXT("The float keeps its value"), System->GetExposedParameters().GetParameterValue<float>(FNiagaraVariable(FloatVariable.Type, FloatVariable.Name)), Value);
		TestEqual(TEXT("No transaction is recorded"), Transactions->GetQueueLength(), NumTransactions);

		const float NewValue = 2.5f;
		FloatVariable.DefaultValue.Set(FloatVariable.Type, FNiagaraVariant(&NewValue, sizeof(NewValue)));
		FNiagaraExternalEditContext UpdateContext(System.Get());
		UNiagaraExternalEditUtilities::AddUserVariable(System.Get(), FloatVariable, UpdateContext);
		TestTrue(TEXT("The same name and type updates the default"), UpdateContext.Errors.IsEmpty() && System->GetExposedParameters().GetParameterValue<float>(FNiagaraVariable(FloatVariable.Type, FloatVariable.Name)) == NewValue);
	});

	It("Remove deletes a parameter in one undo step that undo restores with its value", [this]()
	{
		const float Value = 3.5f;
		AddUserParameter(*System, Parameter, false);
		SetUserParameterDefaultValue(*System, Parameter, FNiagaraVariant(&Value, sizeof(Value)), false);
		TestTrue(TEXT("Remove succeeds"), RemoveUserParameter(*System, Parameter));
		TestEqual(TEXT("The parameter is gone"), System->GetExposedParameters().IndexOf(Parameter), INDEX_NONE);
		TestEqual(TEXT("Remove records one transaction"), Transactions->GetQueueLength(), 1);
		TestTrue(TEXT("Undo succeeds"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo restores the parameter's value"), System->GetExposedParameters().GetParameterValue<float>(Parameter), Value);
		TestTrue(TEXT("Redo succeeds"), GEditor->RedoTransaction());
		TestEqual(TEXT("Redo removes it again"), System->GetExposedParameters().IndexOf(Parameter), INDEX_NONE);
	});

	It("Remove refuses a parameter the system does not have, with a reason, recording and notifying nothing", [this]()
	{
		StoreChangedHandle = System->GetExposedParameters().AddOnChangedHandler(
			FNiagaraParameterStore::FOnChanged::FDelegate::CreateLambda([this]() { ++StoreChanges; }));
		FText Reason;
		TestFalse(TEXT("CanRemoveUserParameter refuses"), CanRemoveUserParameter(*System, Parameter, Reason));
		TestFalse(TEXT("The refusal has a reason"), Reason.IsEmpty());
		FText OutReason;
		TestFalse(TEXT("RemoveUserParameter refuses"), RemoveUserParameter(*System, Parameter, &OutReason));
		TestFalse(TEXT("Remove gives the reason"), OutReason.IsEmpty());
		TestEqual(TEXT("Nothing is recorded"), Transactions->GetQueueLength(), 0);
		TestEqual(TEXT("The store hears nothing"), StoreChanges, 0);
	});

	It("Remove with bShouldTransact false joins an outer transaction", [this]()
	{
		AddUserParameter(*System, Parameter);
		const int32 QueueLength = Transactions->GetQueueLength();
		{
			const FScopedTransaction Outer(NSLOCTEXT("NiagaraSystemUserParameterOperationsTests", "OuterRemove", "Remove parameter"));
			TestTrue(TEXT("Remove succeeds"), RemoveUserParameter(*System, Parameter, nullptr, false));
		}
		TestEqual(TEXT("The outer scope is the one undo step"), Transactions->GetQueueLength(), QueueLength + 1);
		TestEqual(TEXT("The parameter is removed"), System->GetExposedParameters().IndexOf(Parameter), INDEX_NONE);
		TestTrue(TEXT("Undo succeeds"), GEditor->UndoTransaction());
		TestNotEqual(TEXT("Undo restores the parameter"), System->GetExposedParameters().IndexOf(Parameter), int32(INDEX_NONE));
	});

	It("Remove takes the parameter's name without its User namespace and removes the stored one", [this]()
	{
		AddUserParameter(*System, Parameter);
		const FNiagaraVariableBase ShortName(Parameter.GetType(), FName("Amount"));
		FText Reason;
		TestTrue(TEXT("Can remove by the short name"), CanRemoveUserParameter(*System, ShortName, Reason));
		TestTrue(TEXT("Remove succeeds"), RemoveUserParameter(*System, ShortName));
		TestEqual(TEXT("The stored parameter is removed"), System->GetExposedParameters().IndexOf(Parameter), INDEX_NONE);
	});

	It("The editor's delete removes a User parameter as the operation does", [this]()
	{
		AddUserParameter(*System, Parameter, false);
		FNiagaraSystemViewModelOptions Options;
		Options.bCanAutoCompile = false;
		Options.bCanSimulate = false;
		Options.MessageLogGuid = FGuid::NewGuid();
		Model = MakeShared<FNiagaraSystemViewModel>();
		Model->Initialize(*System, Options);
		Transactions->Reset(NSLOCTEXT("NiagaraSystemUserParameterOperationsTests", "ModelSetup", "Model setup"));
		TestTrue(TEXT("The editor's delete succeeds"), Model->DeleteParameter(Parameter));
		TestEqual(TEXT("The parameter is gone"), System->GetExposedParameters().IndexOf(Parameter), INDEX_NONE);
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);
		TestTrue(TEXT("Undo succeeds"), GEditor->UndoTransaction());
		TestTrue(TEXT("Undo restores the parameter"), System->GetExposedParameters().IndexOf(Parameter) != INDEX_NONE);
	});
}

#endif

