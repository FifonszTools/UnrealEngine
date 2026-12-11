// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetOperations/NiagaraStatelessAssetOperations.h"
#include "AssetOperations/NiagaraSystemAssetOperations.h"
#include "Blueprint/ScriptExceptionCapture.h"
#include "EditApi/NiagaraEditApiLightweight.h"
#include "EditApi/NiagaraEditApiLiterals.h"
#include "EditApi/NiagaraEditApiParameterBindings.h"
#include "EditApi/NiagaraEditApiRenderers.h"
#include "EditApi/NiagaraEditApiSubsystem.h"
#include "EditApi/NiagaraEditApiUtilities.h"
#include "Editor.h"
#include "Editor/TransBuffer.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "NiagaraClipboard.h"
#include "NiagaraEditorTestUtilities.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterEditorData.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraStackEditorData.h"
#include "NiagaraSystem.h"
#include "NiagaraTypes.h"
#include "PropertyBindingDataView.h"
#include "ScopedTransaction.h"
#include "Stateless/NiagaraStatelessDistribution.h"
#include "Stateless/NiagaraStatelessEmitter.h"
#include "Stateless/NiagaraStatelessModule.h"
#include "Stateless/NiagaraStatelessSpawnInfo.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/StrongObjectPtr.h"
#include "ViewModels/NiagaraEmitterHandleViewModel.h"
#include "ViewModels/NiagaraSystemViewModel.h"
#include "ViewModels/Stack/NiagaraStackClipboardUtilities.h"
#include "ViewModels/Stack/NiagaraStackObject.h"
#include "ViewModels/Stack/NiagaraStackStatelessEmitterSimulateGroup.h"
#include "ViewModels/Stack/NiagaraStackStatelessEmitterSpawnGroup.h"
#include "ViewModels/Stack/NiagaraStackViewModel.h"

#include <limits>

namespace NiagaraEditApiLightweightTestsPrivate
{

/** The API as Python reaches it, unreal.get_editor_subsystem(unreal.NiagaraEditApiSubsystem).lightweight. */
UNiagaraEditApiLightweight* Api()
{
	return GEditor->GetEditorSubsystem<UNiagaraEditApiSubsystem>()->Lightweight;
}

template<typename TExpression>
TExpression* AddParameterExpression(UMaterial& Material, FName ParameterName)
{
	TExpression* Expression = NewObject<TExpression>(&Material);
	Expression->Material = &Material;
	Expression->ParameterName = ParameterName;
	Expression->ExpressionGUID = FGuid::NewGuid();
	Material.GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(Expression);
	return Expression;
}

FNiagaraApiVariableDescriptor Parameter(const FNiagaraTypeDefinition& Type, const TCHAR* Name)
{
	return FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(Type, Name));
}

const FNiagaraEmitterHandle* FindHandle(const UNiagaraSystem& System, const FGuid& Id)
{
	return System.GetEmitterHandles().FindByPredicate([&Id](const FNiagaraEmitterHandle& Handle) { return Handle.GetId() == Id; });
}

/** Reads the runtime side of a range distribution, which GetDistribution does not report. */
FNiagaraStatelessRangeFloat GetRuntimeRange(const UObject& Object, FName PropertyName)
{
	const FStructProperty* Property = FindFProperty<FStructProperty>(Object.GetClass(), PropertyName);
	return Property ? Property->ContainerPtrToValuePtr<FNiagaraDistributionRangeFloat>(&Object)->CalculateRange() : FNiagaraStatelessRangeFloat(-1.0f, -1.0f);
}

FNiagaraEditApiLightweightDistributionRef MakeRef(UObject* Owner, const TCHAR* Path)
{
	FPropertyBindingPath PropertyPath;
	PropertyPath.FromString(Path);
	return FNiagaraEditApiLightweightDistributionRef(Owner, PropertyPath);
}

/** A float expression reading Parameter, built through reflection as the editor's struct picker builds it. */
FInstancedStruct MakeFloatBindingExpression(FName Parameter)
{
	FInstancedStruct Expression;
	if (const UScriptStruct* Struct = FindObject<UScriptStruct>(nullptr, TEXT("/Script/Niagara.NiagaraStatelessExpressionFloatBinding")))
	{
		Expression.InitializeAs(Struct);
		if (const FNameProperty* Name = FindFProperty<FNameProperty>(Struct, TEXT("A")))
		{
			Name->SetPropertyValue_InContainer(Expression.GetMutableMemory(), Parameter);
		}
	}
	return Expression;
}

/** The distribution at Path on Owner, reached directly rather than through the API under test. */
FNiagaraDistributionBase* FindDistribution(UObject* Owner, const TCHAR* Path)
{
	FPropertyBindingPath PropertyPath;
	PropertyPath.FromString(Path);
	TArray<FPropertyBindingPathIndirection> Indirections;
	if (!PropertyPath.ResolveIndirectionsWithValue(FPropertyBindingDataView(Owner), Indirections) || Indirections.IsEmpty())
	{
		return nullptr;
	}
	return static_cast<FNiagaraDistributionBase*>(Indirections.Last().GetMutablePropertyAddress());
}

const FNiagaraDistributionFloat* FindFloatDistribution(UObject* Owner, const TCHAR* Path)
{
	return static_cast<const FNiagaraDistributionFloat*>(FindDistribution(Owner, Path));
}

FNiagaraEditApiLightweightSpawnInfoId MakeId(UNiagaraStatelessEmitter* Emitter, const FGuid& SourceId)
{
	FNiagaraEditApiLightweightSpawnInfoId Id;
	Id.Emitter = Emitter;
	Id.SourceId = SourceId;
	return Id;
}

}

BEGIN_DEFINE_SPEC(FNiagaraEditApiLightweightSpec, "Niagara.Editor.EditApi.Lightweight",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TStrongObjectPtr<UNiagaraEmitter> Emitter;
	TStrongObjectPtr<UNiagaraSystem> System;
	TStrongObjectPtr<UNiagaraSystem> OtherSystem;
	TStrongObjectPtr<UTransactor> OriginalTransactor;
	TStrongObjectPtr<UTransBuffer> Transactions;
	FNiagaraEmitterHandle Handle;
	TSharedPtr<FNiagaraSystemViewModel> Model;
	UNiagaraStatelessEmitter* Stateless = nullptr;

	/** An editor's view of the system, so stack commands run as they do in the UI. */
	void CreateModel()
	{
		FNiagaraSystemViewModelOptions Options;
		Options.bCanAutoCompile = false;
		Options.bCanSimulate = false;
		Options.bCompileForEdit = false;
		Model = MakeShared<FNiagaraSystemViewModel>();
		Model->Initialize(*System, Options);
		Transactions->Reset(NSLOCTEXT("NiagaraEditApiLightweightTests", "ModelReady", "Model ready"));
	}

	/** A copy brings the parameters it binds, so a test of unresolved bindings takes them away again. */
	void RemoveOtherSystemParameters(std::initializer_list<FNiagaraVariable> Parameters)
	{
		for (const FNiagaraVariable& Parameter : Parameters)
		{
			OtherSystem->GetExposedParameters().RemoveParameter(Parameter);
		}
	}

	UNiagaraStackEntry* StackRoot() const
	{
		return Model->GetEmitterHandleViewModelById(Handle.GetId())->GetEmitterStackViewModel()->GetRootEntry();
	}

	UNiagaraStackStatelessEmitterSpawnGroup* SpawnGroup() const
	{
		TArray<UNiagaraStackStatelessEmitterSpawnGroup*> Groups;
		StackRoot()->GetUnfilteredChildrenOfType(Groups, true);
		return Groups.Num() == 1 ? Groups[0] : nullptr;
	}

	TArray<UNiagaraStackStatelessEmitterSpawnItem*> SpawnItems() const
	{
		TArray<UNiagaraStackStatelessEmitterSpawnItem*> Items;
		StackRoot()->GetUnfilteredChildrenOfType(Items, true);
		return Items;
	}

	UNiagaraStackStatelessModuleItem* ModuleItem(const UNiagaraStatelessModule* Module) const
	{
		TArray<UNiagaraStackStatelessModuleItem*> Items;
		StackRoot()->GetUnfilteredChildrenOfType(Items, true);
		UNiagaraStackStatelessModuleItem* const* Found = Items.FindByPredicate([Module](const UNiagaraStackStatelessModuleItem* Item) { return Item->GetStatelessModule() == Module; });
		return Found ? *Found : nullptr;
	}

	UNiagaraStatelessModule* FindModule(const TCHAR* ModuleName) const
	{
		const FString ClassName = FString(TEXT("NiagaraStatelessModule_")) + ModuleName;
		for (UNiagaraStatelessModule* Module : Stateless->GetModules())
		{
			if (Module && Module->GetClass()->GetName() == ClassName)
			{
				return Module;
			}
		}
		return nullptr;
	}

	FNiagaraEditApiLightweightDistributionRef ModuleRef(const TCHAR* ModuleName, const TCHAR* Property) const
	{
		return NiagaraEditApiLightweightTestsPrivate::MakeRef(FindModule(ModuleName), Property);
	}

	/** Script errors Call raised, which Python turns into exceptions. */
	FString CaptureScriptErrors(TFunction<void()>&& Call)
	{
		// The capture claims the error but ThrowScriptException still logs it, and these errors are expected.
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogScript, ELogVerbosity::Error);
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(Call));
		return Capture.GetCapturedMessage();
	}

	void TestRaised(const TCHAR* What, TFunction<void()>&& Call, const TCHAR* Needle)
	{
		const FString Error = CaptureScriptErrors(MoveTemp(Call));
		TestTrue(FString::Printf(TEXT("%s raises mentioning '%s': %s"), What, Needle, *Error), !Error.IsEmpty() && Error.Contains(Needle));
	}

	void TestNotRaised(const TCHAR* What, TFunction<void()>&& Call)
	{
		const FString Error = CaptureScriptErrors(MoveTemp(Call));
		TestTrue(FString::Printf(TEXT("%s raises nothing: %s"), What, *Error), Error.IsEmpty());
	}

	FNiagaraStatelessSpawnInfo CopySpawnInfo(const FNiagaraEditApiLightweightSpawnInfoId& Id) const
	{
		const FNiagaraStatelessSpawnInfo* Found = Stateless->FindSpawnInfoBySourceId(Id.SourceId);
		return Found ? *Found : FNiagaraStatelessSpawnInfo();
	}

	FString LastTransactionTitle() const
	{
		const FTransaction* Transaction = Transactions->GetQueueLength() > 0 ? Transactions->GetTransaction(Transactions->GetQueueLength() - 1) : nullptr;
		return Transaction ? Transaction->GetTitle().ToString() : FString();
	}

	/** Tests the newest undo entry's title holds every needle, as the history panel shows it. */
	void TestTitleNames(const TCHAR* What, std::initializer_list<FString> Needles)
	{
		const FString Title = LastTransactionTitle();
		for (const FString& Needle : Needles)
		{
			TestTrue(FString::Printf(TEXT("%s's undo title '%s' names '%s'"), What, *Title, *Needle), Title.Contains(Needle));
		}
	}
END_DEFINE_SPEC(FNiagaraEditApiLightweightSpec)

void FNiagaraEditApiLightweightSpec::Define()
{
	using namespace NiagaraEditApiLightweightTestsPrivate;

	BeforeEach([this]()
	{
		// Keep editor undo callbacks while isolating history from existing editor transactions.
		OriginalTransactor.Reset(GEditor->Trans.Get());
		Transactions.Reset(CastChecked<UTransBuffer>(GEditor->CreateTrans()));
		GEditor->Trans = Transactions.Get();
		Emitter.Reset(FNiagaraEditorTestUtilities::CreateEmptyTestEmitter());
		System.Reset(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Emitter.Get()));
		OtherSystem.Reset(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Emitter.Get()));
		Handle = Api()->AddLightweightEmitter(System.Get());
		Stateless = Handle.GetStatelessEmitter();
	});

	AfterEach([this]()
	{
		if (Model)
		{
			Model->Cleanup();
			Model.Reset();
		}
		Stateless = nullptr;
		Handle = FNiagaraEmitterHandle();
		System->KillAllActiveCompilations();
		OtherSystem->KillAllActiveCompilations();
		System.Reset();
		OtherSystem.Reset();
		Emitter.Reset();
		GEditor->Trans = OriginalTransactor.Get();
		Transactions.Reset();
		OriginalTransactor.Reset();
	});

	Describe("Emitters", [this]()
	{
		It("Adding returns the registered handle with one spawn entry and its modules", [this]()
		{
			TestNotNull(TEXT("The returned handle is on the system"), FindHandle(*System, Handle.GetId()));
			TestEqual(TEXT("The handle is lightweight"), Handle.GetEmitterMode(), ENiagaraEmitterMode::Stateless);
			TestFalse(TEXT("The handle is named"), Handle.GetName().IsNone());
			if (TestNotNull(TEXT("The handle holds a stateless emitter"), Stateless))
			{
				TestEqual(TEXT("One spawn entry"), Api()->GetSpawnInfos(Stateless).Num(), 1);
				TestTrue(TEXT("The template's modules are instantiated"), Stateless->GetModules().Num() > 0);
			}
		});

		It("Adding again names the new handle uniquely, and a null system is refused", [this]()
		{
			const FNiagaraEmitterHandle Second = Api()->AddLightweightEmitter(System.Get());
			TestTrue(TEXT("A second handle gets its own name"), !Second.GetName().IsNone() && Second.GetName() != Handle.GetName());
			const int32 NumHandles = System->GetEmitterHandles().Num();
			FNiagaraEmitterHandle Refused;
			TestRaised(TEXT("A null system"), [&Refused]() { Refused = Api()->AddLightweightEmitter(nullptr); }, TEXT("null"));
			TestFalse(TEXT("A refused add returns no handle"), Refused.GetId().IsValid());
			TestEqual(TEXT("A refused add adds nothing"), System->GetEmitterHandles().Num(), NumHandles);
		});

		It("Copying keeps the lightweight mode and its spawn entries", [this]()
		{
			Api()->CreateSpawnInfo(Stateless, FNiagaraStatelessSpawnInfo());
			const FNiagaraEmitterHandle Copied = Api()->CopyEmitterHandle(System.Get(), Handle, OtherSystem.Get());
			TestNotNull(TEXT("The copy is on the target system"), FindHandle(*OtherSystem, Copied.GetId()));
			TestEqual(TEXT("The copy is lightweight"), Copied.GetEmitterMode(), ENiagaraEmitterMode::Stateless);
			TestEqual(TEXT("The copy has the same spawn entries"), Api()->GetSpawnInfos(Copied.GetStatelessEmitter()).Num(), 2);
		});

		It("Copying refuses an unknown handle and a null system", [this]()
		{
			const int32 NumTargetHandles = OtherSystem->GetEmitterHandles().Num();
			const FNiagaraEmitterHandle UnknownHandle(*Handle.GetStatelessEmitter());
			TestRaised(TEXT("An unknown handle"), [this, &UnknownHandle]() { Api()->CopyEmitterHandle(System.Get(), UnknownHandle, OtherSystem.Get()); }, *UE::Niagara::EditApi::FormatId(UnknownHandle.GetId()));
			TestRaised(TEXT("A null target"), [this]() { Api()->CopyEmitterHandle(System.Get(), Handle, nullptr); }, TEXT("valid"));
			TestEqual(TEXT("Refused copies add nothing"), OtherSystem->GetEmitterHandles().Num(), NumTargetHandles);
		});

		It("A system the factory never initialized is refused rather than compiled", [this]()
		{
			const TStrongObjectPtr<UNiagaraSystem> Bare(NewObject<UNiagaraSystem>(GetTransientPackage()));
			TestFalse(TEXT("A bare system can't take emitters"), UE::Niagara::AssetOperations::CanAddEmitters(*Bare));
			TestTrue(TEXT("A factory system can take emitters"), UE::Niagara::AssetOperations::CanAddEmitters(*System));
			TestRaised(TEXT("Adding to a bare system"), [&Bare]() { Api()->AddLightweightEmitter(Bare.Get()); }, TEXT("NiagaraSystemFactoryNew"));
			TestRaised(TEXT("Copying into a bare system"), [this, &Bare]() { Api()->CopyEmitterHandle(System.Get(), Handle, Bare.Get()); }, TEXT("NiagaraSystemFactoryNew"));
			TestFalse(TEXT("The standard add refuses a bare system"), UE::Niagara::AssetOperations::AddEmitter(*Bare, *Emitter, Emitter->GetExposedVersion().VersionGuid).IsValid());
			TestEqual(TEXT("Refused adds leave the bare system empty"), Bare->GetEmitterHandles().Num(), 0);
		});
	});

	Describe("Modules", [this]()
	{
		It("Modules are the emitter's module objects", [this]()
		{
			const TArray<UNiagaraStatelessModule*> Modules = Api()->GetModules(Stateless);
			TestTrue(TEXT("Every module is listed"), Modules.Num() == Stateless->GetModules().Num() && Modules.Contains(FindModule(TEXT("InitializeParticle"))));
			TestRaised(TEXT("Listing a null emitter's modules"), []() { Api()->GetModules(nullptr); }, TEXT("null"));
		});

		It("A mandatory module can't be disabled or removed", [this]()
		{
			UNiagaraStatelessModule* Initialize = FindModule(TEXT("InitializeParticle"));
			if (!TestNotNull(TEXT("InitializeParticle exists"), Initialize))
			{
				return;
			}
			TestFalse(TEXT("InitializeParticle reports it can't be disabled"), Api()->CanDisableModule(Initialize));
			TestRaised(TEXT("Disabling InitializeParticle"), [Initialize]() { Api()->SetModuleEnabled(Initialize, false); }, TEXT("mandatory"));
			TestRaised(TEXT("Removing InitializeParticle"), [Initialize]() { Api()->RemoveModule(Initialize); }, TEXT("mandatory"));
			TestTrue(TEXT("InitializeParticle stays enabled"), Initialize->IsModuleEnabled());
			TestRaised(TEXT("Enabling a null module"), []() { Api()->SetModuleEnabled(nullptr, true); }, TEXT("null"));
			TestRaised(TEXT("Asking about a null module"), []() { Api()->CanDisableModule(nullptr); }, TEXT("null"));
		});

		It("An optional module toggles in one undoable step", [this]()
		{
			UNiagaraStatelessModule* Drag = FindModule(TEXT("Drag"));
			if (!TestNotNull(TEXT("Drag exists"), Drag))
			{
				return;
			}
			TestTrue(TEXT("Drag can be disabled"), Api()->CanDisableModule(Drag));
			const bool bWasEnabled = Drag->IsModuleEnabled();
			const int32 QueueLength = Transactions->GetQueueLength();
			TestNotRaised(TEXT("Setting the current state"), [Drag, bWasEnabled]() { Api()->SetModuleEnabled(Drag, bWasEnabled); });
			TestEqual(TEXT("Setting the current state records nothing"), Transactions->GetQueueLength(), QueueLength);
			TestNotRaised(TEXT("Toggling"), [Drag, bWasEnabled]() { Api()->SetModuleEnabled(Drag, !bWasEnabled); });
			TestEqual(TEXT("Drag is toggled"), Drag->IsModuleEnabled(), !bWasEnabled);
			TestEqual(TEXT("Toggling records one undo entry"), Transactions->GetQueueLength(), QueueLength + 1);
			TestTrue(TEXT("The toggle can be undone"), GEditor->UndoTransaction());
			TestEqual(TEXT("Undo restores the state"), Drag->IsModuleEnabled(), bWasEnabled);
		});

		It("Removing a module resets its settings and disables it in one undoable step", [this]()
		{
			UNiagaraStatelessModule* Drag = FindModule(TEXT("Drag"));
			if (!TestNotNull(TEXT("Drag exists"), Drag))
			{
				return;
			}
			const FNiagaraEditApiLightweightDistributionRef DragRef = Api()->GetDistributions(Drag)[0];
			const TArray<float> DefaultValues = Api()->GetDistribution(DragRef).FloatValues;
			Api()->SetModuleEnabled(Drag, true);
			Api()->SetDistributionConstant(DragRef, { 7.0f });
			const int32 QueueLength = Transactions->GetQueueLength();
			TestNotRaised(TEXT("Removing Drag"), [Drag]() { Api()->RemoveModule(Drag); });
			TestFalse(TEXT("Drag is disabled"), Drag->IsModuleEnabled());
			TestTrue(TEXT("Drag's settings are back to their defaults"), Api()->GetDistribution(DragRef).FloatValues == DefaultValues);
			TestEqual(TEXT("Removing records one undo entry"), Transactions->GetQueueLength(), QueueLength + 1);
			TestTrue(TEXT("The removal can be undone"), GEditor->UndoTransaction());
			TestTrue(TEXT("Undo restores the module and its settings"), Drag->IsModuleEnabled() && Api()->GetDistribution(DragRef).FloatValues == TArray<float>({ 7.0f }));
		});

		It("Removing a module hides it in the stack as the stack's delete does, so it returns to the add menu", [this]()
		{
			UNiagaraStatelessModule* Drag = FindModule(TEXT("Drag"));
			const FVersionedNiagaraEmitterData* EmitterData = Handle.GetInstance().GetEmitterData();
			const UNiagaraEmitterEditorData* EditorData = EmitterData ? Cast<UNiagaraEmitterEditorData>(EmitterData->GetEditorData()) : nullptr;
			if (!TestNotNull(TEXT("Drag exists"), Drag) || !TestNotNull(TEXT("The handle has stack editor data"), EditorData))
			{
				return;
			}
			const FString Key = UNiagaraStackStatelessModuleItem::GenerateStackEditorDataKey(Drag);
			// As the stack's add leaves a module it added.
			EditorData->GetStackEditorData().SetStatelessModuleShowWhenDisabled(Key, true);
			Api()->SetModuleEnabled(Drag, true);
			Api()->RemoveModule(Drag);
			TestFalse(TEXT("The removed module is hidden"), EditorData->GetStackEditorData().GetStatelessModuleShowWhenDisabled(Key));
			TestTrue(TEXT("The removal can be undone"), GEditor->UndoTransaction());
			TestTrue(TEXT("Undo shows it again"), EditorData->GetStackEditorData().GetStatelessModuleShowWhenDisabled(Key));
		});
	});

	Describe("Distributions", [this]()
	{
		It("References include nested distributions and only lightweight owners have them", [this]()
		{
			UNiagaraStatelessModule* Initialize = FindModule(TEXT("InitializeParticle"));
			TestTrue(TEXT("InitializeParticle lists LifetimeDistribution"), Api()->GetDistributions(Initialize).Contains(MakeRef(Initialize, TEXT("LifetimeDistribution"))));
			UNiagaraStatelessModule* Dynamic = FindModule(TEXT("DynamicMaterialParameters"));
			const FNiagaraEditApiLightweightDistributionRef Nested = MakeRef(Dynamic, TEXT("Parameter0.XChannelDistribution"));
			TestTrue(TEXT("DynamicMaterialParameters lists a distribution inside its parameter struct"), Api()->GetDistributions(Dynamic).Contains(Nested));
			TestNotRaised(TEXT("Writing the nested distribution"), [&Nested]() { Api()->SetDistributionConstant(Nested, { 0.5f }); });
			TestTrue(TEXT("The nested distribution reads back"), Api()->GetDistribution(Nested).FloatValues == TArray<float>({ 0.5f }));
			TestTrue(TEXT("The emitter lists its state distributions"), Api()->GetDistributions(Stateless).Num() > 0);
			UNiagaraEmitter* StandardEmitter = Emitter.Get();
			TestRaised(TEXT("Distributions on a standard emitter"), [StandardEmitter]() { Api()->GetDistributions(StandardEmitter); }, TEXT("is not a lightweight module or emitter"));
			TestRaised(TEXT("A reference to a standard emitter"), [StandardEmitter]() { Api()->GetDistribution(MakeRef(StandardEmitter, TEXT("LifetimeDistribution"))); }, TEXT("is not a lightweight module or emitter"));
			TestRaised(TEXT("Distributions on null"), []() { Api()->GetDistributions(nullptr); }, TEXT("is not a lightweight module or emitter"));
		});

		It("Constants and ranges write the authored and runtime sides together", [this]()
		{
			UNiagaraStatelessModule* Initialize = FindModule(TEXT("InitializeParticle"));
			const FNiagaraEditApiLightweightDistributionRef Lifetime = MakeRef(Initialize, TEXT("LifetimeDistribution"));
			TestNotRaised(TEXT("A constant"), [&Lifetime]() { Api()->SetDistributionConstant(Lifetime, { 2.0f }); });
			FNiagaraEditApiDistributionInfo Info = Api()->GetDistribution(Lifetime);
			TestTrue(TEXT("The constant reads back"), Info.Distribution == Lifetime && Info.Mode == ENiagaraDistributionMode::UniformConstant && Info.FloatValues == TArray<float>({ 2.0f }));
			TestEqual(TEXT("The runtime side follows the constant"), GetRuntimeRange(*Initialize, TEXT("LifetimeDistribution")).Max, 2.0f);

			TestNotRaised(TEXT("A range"), [&Lifetime]() { Api()->SetDistributionRange(Lifetime, { 1.0f }, { 3.0f }); });
			Info = Api()->GetDistribution(Lifetime);
			TestTrue(TEXT("The range reads back"), Info.Mode == ENiagaraDistributionMode::UniformRange && Info.FloatValues == TArray<float>({ 1.0f, 3.0f }));
			const FNiagaraStatelessRangeFloat Runtime = GetRuntimeRange(*Initialize, TEXT("LifetimeDistribution"));
			TestTrue(TEXT("The runtime side follows the range"), Runtime.Min == 1.0f && Runtime.Max == 3.0f);
		});

		It("Per-channel values are interleaved by channel", [this]()
		{
			const FNiagaraEditApiLightweightDistributionRef SpriteSize = ModuleRef(TEXT("InitializeParticle"), TEXT("SpriteSizeDistribution"));
			TestNotRaised(TEXT("A per-channel range"), [&SpriteSize]() { Api()->SetDistributionRange(SpriteSize, { 1.0f, 2.0f }, { 3.0f, 4.0f }); });
			const FNiagaraEditApiDistributionInfo Info = Api()->GetDistribution(SpriteSize);
			TestEqual(TEXT("Sprite size has two channels"), Info.NumChannels, 2);
			TestTrue(TEXT("The per-channel range reads back"), Info.Mode == ENiagaraDistributionMode::NonUniformRange && Info.FloatValues == TArray<float>({ 1.0f, 2.0f, 3.0f, 4.0f }));
			TestRaised(TEXT("A wrong channel count"), [&SpriteSize]() { Api()->SetDistributionConstant(SpriteSize, { 1.0f, 2.0f, 3.0f }); }, TEXT("expects 1 or 2"));
		});

		It("Bad values, references and modes are refused without a transaction", [this]()
		{
			UNiagaraStatelessModule* Initialize = FindModule(TEXT("InitializeParticle"));
			const FNiagaraEditApiLightweightDistributionRef Lifetime = MakeRef(Initialize, TEXT("LifetimeDistribution"));
			const TArray<float> Before = Api()->GetDistribution(Lifetime).FloatValues;
			const int32 QueueLength = Transactions->GetQueueLength();
			TestRaised(TEXT("NaN"), [&Lifetime]() { Api()->SetDistributionConstant(Lifetime, { std::numeric_limits<float>::quiet_NaN() }); }, TEXT("finite"));
			TestRaised(TEXT("A reversed range"), [&Lifetime]() { Api()->SetDistributionRange(Lifetime, { 3.0f }, { 1.0f }); }, TEXT("Min cannot exceed Max"));
			TestRaised(TEXT("An unknown path"), [Initialize]() { Api()->SetDistributionConstant(MakeRef(Initialize, TEXT("Nope")), { 1.0f }); }, TEXT("has no distribution"));
			TestRaised(TEXT("No property"), [Initialize]() { Api()->SetDistributionConstant(MakeRef(Initialize, TEXT("")), { 1.0f }); }, TEXT("has no distribution"));
			TestRaised(TEXT("An unknown container"), [Initialize]() { Api()->SetDistributionConstant(MakeRef(Initialize, TEXT("Nope.LifetimeDistribution")), { 1.0f }); }, TEXT("has no distribution"));
			TestRaised(TEXT("A plain struct property"), [Initialize]() { Api()->SetDistributionConstant(MakeRef(Initialize, TEXT("LifetimeDistribution.ParameterBinding")), { 1.0f }); }, TEXT("not a distribution"));
			TestRaised(TEXT("A path past one struct deep"), [Initialize]() { Api()->SetDistributionConstant(MakeRef(Initialize, TEXT("LifetimeDistribution.ParameterBinding.Name")), { 1.0f }); }, TEXT("has no distribution"));
			TestRaised(TEXT("An array element"), [Initialize]() { Api()->SetDistributionConstant(MakeRef(Initialize, TEXT("LifetimeDistribution.ChannelConstantsAndRanges[0]")), { 1.0f }); }, TEXT("has no distribution"));
			TestRaised(TEXT("A curve on a range-only distribution"), [&Lifetime]() { Api()->SetDistributionCurve(Lifetime, { 0.0f, 1.0f }, { 1.0f, 2.0f }, NAME_None); }, TEXT("does not accept"));
			TestRaised(TEXT("A null owner"), []() { Api()->SetDistributionConstant(MakeRef(nullptr, TEXT("LifetimeDistribution")), { 1.0f }); }, TEXT("is not a lightweight module or emitter"));
			TestRaised(TEXT("Reading an unknown path"), [Initialize]() { Api()->GetDistribution(MakeRef(Initialize, TEXT("Nope"))); }, TEXT("has no distribution"));
			TestTrue(TEXT("Refusals leave the value"), Api()->GetDistribution(Lifetime).FloatValues == Before);
			TestEqual(TEXT("Refusals record nothing"), Transactions->GetQueueLength(), QueueLength);
		});

		It("Integer distributions take only the int setters", [this]()
		{
			const FNiagaraEditApiLightweightDistributionRef MeshIndex = ModuleRef(TEXT("MeshIndex"), TEXT("MeshIndex"));
			TestRaised(TEXT("A float constant on an int"), [&MeshIndex]() { Api()->SetDistributionConstant(MeshIndex, { 1.0f }); }, TEXT("integer distribution"));
			TestNotRaised(TEXT("An int range"), [&MeshIndex]() { Api()->SetIntDistributionRange(MeshIndex, 1, 3); });
			FNiagaraEditApiDistributionInfo Info = Api()->GetDistribution(MeshIndex);
			TestTrue(TEXT("The int range reads back exactly"), Info.bIsInteger && Info.Mode == ENiagaraDistributionMode::UniformRange && Info.IntValues == TArray<int32>({ 1, 3 }) && Info.FloatValues.IsEmpty());
			// A float holds whole numbers exactly only to 16777216.
			TestNotRaised(TEXT("A large int constant"), [&MeshIndex]() { Api()->SetIntDistributionConstant(MeshIndex, 16777217); });
			Info = Api()->GetDistribution(MeshIndex);
			TestTrue(TEXT("A large int constant reads back exactly"), Info.Mode == ENiagaraDistributionMode::UniformConstant && Info.IntValues == TArray<int32>({ 16777217, 16777217 }));
			TestRaised(TEXT("A reversed int range"), [&MeshIndex]() { Api()->SetIntDistributionRange(MeshIndex, 3, 1); }, TEXT("Min cannot exceed Max"));
			const FNiagaraEditApiLightweightDistributionRef Lifetime = ModuleRef(TEXT("InitializeParticle"), TEXT("LifetimeDistribution"));
			TestRaised(TEXT("An int range on a float"), [&Lifetime]() { Api()->SetIntDistributionRange(Lifetime, 1, 2); }, TEXT("not an integer distribution"));
		});

		It("Arrays write values, lookup and interpolation", [this]()
		{
			const FNiagaraEditApiLightweightDistributionRef Color = ModuleRef(TEXT("InitializeParticle"), TEXT("ColorDistribution"));
			const TArray<float> Palette = { 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f };
			TestNotRaised(TEXT("An array"), [&Color, &Palette]() { Api()->SetDistributionArray(Color, Palette, TEXT("UniqueID"), ENiagaraDistributionAddressMode::Clamp, ENiagaraDistributionInterpolationMode::None); });
			const FNiagaraEditApiDistributionInfo Info = Api()->GetDistribution(Color);
			TestTrue(TEXT("The array reads back"), Info.Mode == ENiagaraDistributionMode::Array && Info.FloatValues == Palette);
			TestEqual(TEXT("The lookup reads back"), Info.LookupValue, FName(TEXT("UniqueID")));
			TestEqual(TEXT("The interpolation reads back"), Info.InterpolationMode, ENiagaraDistributionInterpolationMode::None);
			TestTrue(TEXT("Allowed lookups are listed"), Info.AllowedLookupValues.Contains(FName(TEXT("Random"))));
			TestRaised(TEXT("A partial entry"), [&Color]() { Api()->SetDistributionArray(Color, { 1.0f, 0.0f, 0.0f, 1.0f, 0.0f }, NAME_None, ENiagaraDistributionAddressMode::Clamp, ENiagaraDistributionInterpolationMode::None); }, TEXT("non-empty multiple of 4"));
			TestRaised(TEXT("An unknown lookup"), [&Color, &Palette]() { Api()->SetDistributionArray(Color, Palette, TEXT("Nope"), ENiagaraDistributionAddressMode::Clamp, ENiagaraDistributionInterpolationMode::None); }, TEXT("not a valid lookup value"));
		});

		It("A nested array gets the same runtime lookup range as a top-level one", [this]()
		{
			const TArray<float> Values = { 0.0f, 10.0f, 20.0f };
			UNiagaraStatelessModule* Dynamic = FindModule(TEXT("DynamicMaterialParameters"));
			UNiagaraStatelessModule* Camera = FindModule(TEXT("CameraOffset"));
			Api()->SetDistributionArray(MakeRef(Camera, TEXT("CameraOffsetDistribution")), Values, NAME_None, ENiagaraDistributionAddressMode::Clamp, ENiagaraDistributionInterpolationMode::Linear);
			Api()->SetDistributionArray(MakeRef(Dynamic, TEXT("Parameter0.XChannelDistribution")), Values, NAME_None, ENiagaraDistributionAddressMode::Clamp, ENiagaraDistributionInterpolationMode::Linear);
			const FNiagaraDistributionFloat* TopLevel = FindFloatDistribution(Camera, TEXT("CameraOffsetDistribution"));
			const FNiagaraDistributionFloat* Nested = FindFloatDistribution(Dynamic, TEXT("Parameter0.XChannelDistribution"));
			if (TestNotNull(TEXT("The top-level distribution"), TopLevel) && TestNotNull(TEXT("The nested distribution"), Nested))
			{
				TestNotEqual(TEXT("Three entries need a lookup range other than the default"), TopLevel->ValuesTimeRange, FVector2f(0.0f, 1.0f));
				TestEqual(TEXT("The nested array's lookup range matches"), Nested->ValuesTimeRange, TopLevel->ValuesTimeRange);
			}
		});

		It("Curves write their keys", [this]()
		{
			const FNiagaraEditApiLightweightDistributionRef Offset = ModuleRef(TEXT("CameraOffset"), TEXT("CameraOffsetDistribution"));
			TestNotRaised(TEXT("A curve"), [&Offset]() { Api()->SetDistributionCurve(Offset, { 0.0f, 1.0f }, { 0.0f, 10.0f }, NAME_None); });
			const FNiagaraEditApiDistributionInfo Info = Api()->GetDistribution(Offset);
			TestTrue(TEXT("The curve reads back"), Info.Mode == ENiagaraDistributionMode::UniformCurve && Info.CurveTimes == TArray<float>({ 0.0f, 1.0f }) && Info.CurveValues == TArray<float>({ 0.0f, 10.0f }));
			TestRaised(TEXT("A one-key curve"), [&Offset]() { Api()->SetDistributionCurve(Offset, { 0.0f }, { 1.0f }, NAME_None); }, TEXT("at least two keys"));
			TestRaised(TEXT("Decreasing times"), [&Offset]() { Api()->SetDistributionCurve(Offset, { 1.0f, 0.0f }, { 1.0f, 2.0f }, NAME_None); }, TEXT("must increase"));
			TestRaised(TEXT("A value count matching neither form"), [&Offset]() { Api()->SetDistributionCurve(Offset, { 0.0f, 1.0f }, { 1.0f, 2.0f, 3.0f }, NAME_None); }, TEXT("Values must hold"));
		});

		It("Curves keyed per channel read back every channel's keys at the times they belong to", [this]()
		{
			UNiagaraStatelessModule* Sprite = FindModule(TEXT("ScaleSpriteSize"));
			const FNiagaraEditApiLightweightDistributionRef Scale = MakeRef(Sprite, TEXT("ScaleDistribution"));
			Api()->SetDistributionCurve(Scale, { 0.0f, 1.0f }, { 0.0f, 0.0f, 2.0f, 0.0f }, NAME_None);
			FNiagaraDistributionBase* Distribution = FindDistribution(Sprite, TEXT("ScaleDistribution"));
			if (!TestNotNull(TEXT("The distribution resolves"), Distribution))
			{
				return;
			}
			if (TestEqual(TEXT("The curve has both channels"), Distribution->ChannelCurves.Num(), 2))
			{
				// As the curve editor keys one channel on its own.
				Distribution->ChannelCurves[1].AddKey(0.5f, 1.0f);
				const FNiagaraEditApiDistributionInfo Info = Api()->GetDistribution(Scale);
				TestTrue(TEXT("Every channel's key times are reported"), Info.CurveTimes == TArray<float>({ 0.0f, 0.5f, 1.0f }));
				TestTrue(TEXT("Each channel's value at each time is reported"), Info.CurveValues.Num() == 6 && Info.CurveValues[3] == 1.0f && Info.CurveValues[4] == 2.0f && Info.CurveValues[5] == 0.0f);
				TestTrue(TEXT("The first channel is evaluated at the second channel's key time"), Info.CurveValues.Num() == 6 && Info.CurveValues[2] == Distribution->ChannelCurves[0].Eval(0.5f));
			}
		});

		It("Each write is one undoable transaction", [this]()
		{
			const FNiagaraEditApiLightweightDistributionRef Lifetime = ModuleRef(TEXT("InitializeParticle"), TEXT("LifetimeDistribution"));
			const TArray<float> Before = Api()->GetDistribution(Lifetime).FloatValues;
			const int32 QueueLength = Transactions->GetQueueLength();
			Api()->SetDistributionConstant(Lifetime, { 5.0f });
			TestEqual(TEXT("The write records one undo entry"), Transactions->GetQueueLength(), QueueLength + 1);
			TestTrue(TEXT("The write can be undone"), GEditor->UndoTransaction());
			TestTrue(TEXT("Undo restores the authored values"), Api()->GetDistribution(Lifetime).FloatValues == Before);
			TestTrue(TEXT("The write can be redone"), GEditor->RedoTransaction());
			TestTrue(TEXT("Redo restores the written value"), Api()->GetDistribution(Lifetime).FloatValues == TArray<float>({ 5.0f }));
			TestTrue(TEXT("Redo restores the runtime side too"), GetRuntimeRange(*FindModule(TEXT("InitializeParticle")), TEXT("LifetimeDistribution")).Min == 5.0f);
		});

		It("Writes that opt out of transacting join the caller's transaction as one undo step", [this]()
		{
			const FNiagaraEditApiLightweightDistributionRef Lifetime = ModuleRef(TEXT("InitializeParticle"), TEXT("LifetimeDistribution"));
			const TArray<float> Before = Api()->GetDistribution(Lifetime).FloatValues;
			const int32 NumSpawnInfos = Stateless->GetNumSpawnInfos();
			const int32 QueueLength = Transactions->GetQueueLength();
			Api()->SetDistributionConstant(Lifetime, { 6.0f }, false);
			TestEqual(TEXT("An opted out write records nothing on its own"), Transactions->GetQueueLength(), QueueLength);
			TestTrue(TEXT("An opted out write still lands"), Api()->GetDistribution(Lifetime).FloatValues == TArray<float>({ 6.0f }));
			{
				const FScopedTransaction Outer(NSLOCTEXT("NiagaraEditApiLightweightTests", "Outer", "Outer"));
				Api()->SetDistributionConstant(Lifetime, { 7.0f }, false);
				Api()->CreateSpawnInfo(Stateless, FNiagaraStatelessSpawnInfo(), false);
			}
			TestEqual(TEXT("The caller's transaction is the only entry"), Transactions->GetQueueLength(), QueueLength + 1);
			TestTrue(TEXT("Undoing it reverts both writes"), GEditor->UndoTransaction() && Api()->GetDistribution(Lifetime).FloatValues == TArray<float>({ 6.0f }) && Stateless->GetNumSpawnInfos() == NumSpawnInfos);
			TestTrue(TEXT("Redoing it reapplies both"), GEditor->RedoTransaction() && Api()->GetDistribution(Lifetime).FloatValues == TArray<float>({ 7.0f }) && Stateless->GetNumSpawnInfos() == NumSpawnInfos + 1);
			Api()->SetDistributionConstant(Lifetime, Before);
		});
	});

	Describe("Bindings", [this]()
	{
		BeforeEach([this]()
		{
			UE::Niagara::AssetOperations::AddUserParameter(*System, FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Speed")), false);
			UE::Niagara::AssetOperations::AddUserParameter(*System, FNiagaraVariableBase(FNiagaraTypeDefinition::GetVec3Def(), TEXT("User.Direction")), false);
		});

		It("Binding to a matching user parameter succeeds", [this]()
		{
			const FNiagaraEditApiLightweightDistributionRef Offset = ModuleRef(TEXT("CameraOffset"), TEXT("CameraOffsetDistribution"));
			const FNiagaraApiVariableDescriptor Speed = Parameter(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Speed"));
			const FNiagaraEditApiLightweightBindingCheck Check = Api()->CanBindDistribution(Offset, Speed);
			TestTrue(TEXT("The check accepts a matching parameter with no reason"), Check.bCanBind && Check.Reason.IsEmpty());
			TestNotRaised(TEXT("The binding"), [&Offset, &Speed]() { Api()->SetDistributionBinding(Offset, Speed); });
			const FNiagaraEditApiDistributionInfo Info = Api()->GetDistribution(Offset);
			TestTrue(TEXT("The binding reads back"), Info.Mode == ENiagaraDistributionMode::Binding && Info.Binding.Name == Speed.Name);
			TestTrue(TEXT("The binding reads back with the distribution's type"), Info.Binding.Type.ClassStructOrEnum == Speed.Type.ClassStructOrEnum);
			Api()->SetDistributionConstant(Offset, { 1.0f });
			TestTrue(TEXT("An unbound distribution reports no binding, though the name survives the mode switch"), Api()->GetDistribution(Offset).Binding.Name.IsNone());
			TestTrue(TEXT("The bound emitter has no unresolved bindings"), Api()->GetUnresolvedBindings(Stateless).IsEmpty());
		});

		It("Unknown, mistyped and integer bindings are refused the same way the check reports", [this]()
		{
			const FNiagaraEditApiLightweightDistributionRef Offset = ModuleRef(TEXT("CameraOffset"), TEXT("CameraOffsetDistribution"));
			const FNiagaraApiVariableDescriptor Missing = Parameter(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Missing"));
			const FNiagaraEditApiLightweightBindingCheck MissingCheck = Api()->CanBindDistribution(Offset, Missing);
			TestTrue(FString::Printf(TEXT("The check refuses an unknown parameter: %s"), *MissingCheck.Reason), !MissingCheck.bCanBind && MissingCheck.Reason.Contains(TEXT("no user parameter")));
			TestRaised(TEXT("Binding an unknown parameter"), [&Offset, &Missing]() { Api()->SetDistributionBinding(Offset, Missing); }, *MissingCheck.Reason);
			const FNiagaraEditApiLightweightBindingCheck WrongType = Api()->CanBindDistribution(Offset, Parameter(FNiagaraTypeDefinition::GetVec3Def(), TEXT("User.Direction")));
			TestTrue(TEXT("The check refuses a descriptor of another type"), !WrongType.bCanBind && WrongType.Reason.Contains(TEXT("does not match this distribution")));
			const FNiagaraEditApiLightweightBindingCheck Mistyped = Api()->CanBindDistribution(Offset, Parameter(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Direction")));
			TestTrue(TEXT("The check refuses a parameter the system holds as another type"), !Mistyped.bCanBind && Mistyped.Reason.Contains(TEXT("but this distribution binds")));
			const FNiagaraEditApiLightweightBindingCheck Integer = Api()->CanBindDistribution(ModuleRef(TEXT("MeshIndex"), TEXT("MeshIndex")), Parameter(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Speed")));
			TestTrue(TEXT("The check refuses an integer distribution"), !Integer.bCanBind && Integer.Reason.Contains(TEXT("integer distribution")));
			TestNotEqual(TEXT("Refused bindings leave the mode"), Api()->GetDistribution(Offset).Mode, ENiagaraDistributionMode::Binding);
		});

		It("A copy to another system brings the parameter it binds, and reports it unresolved once the parameter is gone", [this]()
		{
			const FNiagaraApiVariableDescriptor Speed = Parameter(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Speed"));
			Api()->SetDistributionBinding(ModuleRef(TEXT("CameraOffset"), TEXT("CameraOffsetDistribution")), Speed);
			UNiagaraStatelessEmitter* Copied = Api()->CopyEmitterHandle(System.Get(), Handle, OtherSystem.Get()).GetStatelessEmitter();
			if (TestNotNull(TEXT("The copy is lightweight"), Copied))
			{
				TestTrue(TEXT("The copy brings the parameter"), Api()->GetUnresolvedBindings(Copied).IsEmpty());
				RemoveOtherSystemParameters({ FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Speed")) });
				const TArray<FNiagaraApiVariableDescriptor> Unresolved = Api()->GetUnresolvedBindings(Copied);
				TestTrue(TEXT("The copy reports the missing parameter with its type"), Unresolved.Num() == 1 && Unresolved[0].Name == Speed.Name && Unresolved[0].Type.ClassStructOrEnum == Speed.Type.ClassStructOrEnum);
			}
			TestTrue(TEXT("The original resolves"), Api()->GetUnresolvedBindings(Stateless).IsEmpty());
		});

		It("Whole-struct writes refuse an empty expression and a binding of another type or name, which the runtime would assert on or miss", [this]()
		{
			const FNiagaraEmitterStateData Original = Stateless->GetEmitterState();
			const int32 NumSpawnInfos = Stateless->GetNumSpawnInfos();
			const int32 QueueLength = Transactions->GetQueueLength();
			FNiagaraEmitterStateData State = Original;
			State.LoopDuration.Mode = ENiagaraDistributionMode::Expression;
			TestRaised(TEXT("An empty expression"), [this, State]() { Api()->SetEmitterState(Stateless, State); }, TEXT("Expression mode"));
			State.LoopDuration.ParameterExpression = MakeFloatBindingExpression(TEXT("User.Speed"));
			TestRaised(TEXT("A new well-formed expression, since the API can't check an expression tree"), [this, State]() { Api()->SetEmitterState(Stateless, State); }, TEXT("Expression mode"));
			State = Original;
			State.LoopDuration.Mode = ENiagaraDistributionMode::Binding;
			State.LoopDuration.ParameterBinding = FNiagaraVariableBase(FNiagaraTypeDefinition::GetVec3Def(), TEXT("User.Speed"));
			TestRaised(TEXT("A vec3 binding on a float"), [this, State]() { Api()->SetEmitterState(Stateless, State); }, TEXT("its ParameterBinding is a"));
			State.LoopDuration.ParameterBinding = FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Speed"));
			TestRaised(TEXT("A binding without the parameter's namespace"), [this, State]() { Api()->SetEmitterState(Stateless, State); }, TEXT("exact name"));
			FNiagaraStatelessSpawnInfo SpawnInfo;
			SpawnInfo.Type = ENiagaraStatelessSpawnInfoType::Rate;
			SpawnInfo.Rate.Mode = ENiagaraDistributionMode::Binding;
			SpawnInfo.Rate.ParameterBinding = FNiagaraVariableBase(FNiagaraTypeDefinition::GetVec3Def(), TEXT("User.Speed"));
			TestRaised(TEXT("A vec3 spawn rate binding"), [this, SpawnInfo]() { Api()->CreateSpawnInfo(Stateless, SpawnInfo); }, TEXT("its ParameterBinding is a"));
			SpawnInfo.Rate.Mode = ENiagaraDistributionMode::Expression;
			TestRaised(TEXT("An empty spawn rate expression"), [this, SpawnInfo]() { Api()->CreateSpawnInfo(Stateless, SpawnInfo); }, TEXT("Expression mode"));
			TestEqual(TEXT("Refusals leave the loop duration mode"), Stateless->GetEmitterState().LoopDuration.Mode, Original.LoopDuration.Mode);
			TestEqual(TEXT("Refusals add no spawn entry"), Stateless->GetNumSpawnInfos(), NumSpawnInfos);
			TestEqual(TEXT("Refusals record nothing"), Transactions->GetQueueLength(), QueueLength);
			State.LoopDuration.ParameterBinding = FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Speed"));
			TestNotRaised(TEXT("A binding at the parameter's type and exact name"), [this, State]() { Api()->SetEmitterState(Stateless, State); });
		});

		It("Bound emitter state and spawn ranges, float and integer, count toward unresolved bindings", [this]()
		{
			UE::Niagara::AssetOperations::AddUserParameter(*System, FNiagaraVariableBase(FNiagaraTypeDefinition::GetIntDef(), TEXT("User.Count")), false);
			FNiagaraEmitterStateData State = Api()->GetEmitterState(Stateless);
			State.LoopDuration.Mode = ENiagaraDistributionMode::Binding;
			State.LoopDuration.ParameterBinding = FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Speed"));
			Api()->SetEmitterState(Stateless, State);
			FNiagaraStatelessSpawnInfo SpawnInfo;
			SpawnInfo.Amount.Mode = ENiagaraDistributionMode::Binding;
			SpawnInfo.Amount.ParameterBinding = FNiagaraVariableBase(FNiagaraTypeDefinition::GetIntDef(), TEXT("User.Count"));
			Api()->CreateSpawnInfo(Stateless, SpawnInfo);
			TestTrue(TEXT("The original resolves"), Api()->GetUnresolvedBindings(Stateless).IsEmpty());
			UNiagaraStatelessEmitter* Copied = Api()->CopyEmitterHandle(System.Get(), Handle, OtherSystem.Get()).GetStatelessEmitter();
			if (TestNotNull(TEXT("The copy is lightweight"), Copied))
			{
				TestTrue(TEXT("The copy brings both parameters"), Api()->GetUnresolvedBindings(Copied).IsEmpty());
				RemoveOtherSystemParameters({ FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Speed")), FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("User.Count")) });
				const TArray<FNiagaraApiVariableDescriptor> Unresolved = Api()->GetUnresolvedBindings(Copied);
				const FNiagaraApiVariableDescriptor Speed = Parameter(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Speed"));
				const FNiagaraApiVariableDescriptor Count = Parameter(FNiagaraTypeDefinition::GetIntDef(), TEXT("User.Count"));
				TestEqual(TEXT("Both bindings are unresolved"), Unresolved.Num(), 2);
				TestTrue(TEXT("The loop duration's float binding is reported"), Unresolved.ContainsByPredicate([&Speed](const FNiagaraApiVariableDescriptor& Found) { return Found.Name == Speed.Name; }));
				TestTrue(TEXT("The spawn amount's integer binding is reported"), Unresolved.ContainsByPredicate([&Count](const FNiagaraApiVariableDescriptor& Found) { return Found.Name == Count.Name; }));
			}
		});

		It("A whole-struct write keeps an expression the asset already has but can't change it, and its bindings count toward unresolved", [this]()
		{
			// As the editor authors it, outside the API.
			FNiagaraEmitterStateData Authored = Stateless->GetEmitterState();
			Authored.LoopDuration.Mode = ENiagaraDistributionMode::Expression;
			Authored.LoopDuration.ParameterExpression = MakeFloatBindingExpression(TEXT("User.Speed"));
			Stateless->SetEmitterState(Authored);
			FNiagaraEmitterStateData State = Api()->GetEmitterState(Stateless);
			State.LoopCount = 2;
			TestNotRaised(TEXT("Writing back with the expression unchanged"), [this, State]() { Api()->SetEmitterState(Stateless, State); });
			TestEqual(TEXT("The rest of the write lands"), Stateless->GetEmitterState().LoopCount, 2);
			// The build reads the bounds whatever the mode, and an expression skips their checks.
			State.LoopDuration.Max = -1.0f;
			TestRaised(TEXT("Changing the bounds beside a kept expression"), [this, State]() { Api()->SetEmitterState(Stateless, State); }, TEXT("Expression mode"));
			State.LoopDuration.Max = Stateless->GetEmitterState().LoopDuration.Max;
			State.LoopDuration.ParameterExpression = MakeFloatBindingExpression(TEXT("User.Other"));
			TestRaised(TEXT("Changing the expression"), [this, State]() { Api()->SetEmitterState(Stateless, State); }, TEXT("Expression mode"));
			TestTrue(TEXT("The original resolves"), Api()->GetUnresolvedBindings(Stateless).IsEmpty());
			UNiagaraStatelessEmitter* Copied = Api()->CopyEmitterHandle(System.Get(), Handle, OtherSystem.Get()).GetStatelessEmitter();
			if (TestNotNull(TEXT("The copy is lightweight"), Copied))
			{
				TestTrue(TEXT("The copy brings the expression's parameter"), Api()->GetUnresolvedBindings(Copied).IsEmpty());
				RemoveOtherSystemParameters({ FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Speed")) });
				const TArray<FNiagaraApiVariableDescriptor> Unresolved = Api()->GetUnresolvedBindings(Copied);
				const FNiagaraApiVariableDescriptor Speed = Parameter(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Speed"));
				TestTrue(TEXT("The expression's binding is reported"), Unresolved.ContainsByPredicate([&Speed](const FNiagaraApiVariableDescriptor& Found) { return Found.Name == Speed.Name; }));
			}
		});

		It("Asking about a null emitter or one outside a system raises rather than reporting nothing unresolved", [this]()
		{
			TestRaised(TEXT("A null emitter"), []() { Api()->GetUnresolvedBindings(nullptr); }, TEXT("null"));
			UNiagaraStatelessEmitter* Loose = NewObject<UNiagaraStatelessEmitter>(GetTransientPackage());
			TestRaised(TEXT("An emitter outside a system"), [Loose]() { Api()->GetUnresolvedBindings(Loose); }, TEXT("does not belong to a system"));
		});
	});

	Describe("Emitter state", [this]()
	{
		It("Reading gives a copy, so editing it before the write leaves undo a state to restore", [this]()
		{
			const ENiagaraLoopBehavior Original = Stateless->GetEmitterState().LoopBehavior;
			FNiagaraEmitterStateData State = Api()->GetEmitterState(Stateless);
			TestEqual(TEXT("The copy matches the emitter"), State.LoopBehavior, Original);
			State.LoopBehavior = Original == ENiagaraLoopBehavior::Once ? ENiagaraLoopBehavior::Infinite : ENiagaraLoopBehavior::Once;
			TestEqual(TEXT("Editing the copy leaves the emitter"), Stateless->GetEmitterState().LoopBehavior, Original);
			Api()->SetEmitterState(Stateless, State);
			TestTrue(TEXT("The write can be undone"), GEditor->UndoTransaction());
			TestEqual(TEXT("Undo restores the loop behavior"), Stateless->GetEmitterState().LoopBehavior, Original);
			TestRaised(TEXT("A null emitter"), []() { Api()->GetEmitterState(nullptr); }, TEXT("null"));
		});

		It("A state write lands and re-derives its ranges", [this]()
		{
			const int32 OriginalLoopCount = Stateless->GetEmitterState().LoopCount;
			FNiagaraEmitterStateData State = Stateless->GetEmitterState();
			State.LoopBehavior = ENiagaraLoopBehavior::Multiple;
			State.LoopCount = 3;
			State.LoopDuration.InitRange(2.0f, 4.0f);
			State.bRecalculateDurationEachLoop = true;
			const int32 QueueLength = Transactions->GetQueueLength();
			TestNotRaised(TEXT("The state"), [this, &State]() { Api()->SetEmitterState(Stateless, State); });
			const FNiagaraEmitterStateData& Written = Stateless->GetEmitterState();
			TestTrue(TEXT("The loop settings read back"), Written.LoopBehavior == ENiagaraLoopBehavior::Multiple && Written.LoopCount == 3 && Written.bRecalculateDurationEachLoop);
			TestTrue(TEXT("The duration reads back on both sides"), Written.LoopDuration.Min == 2.0f && Written.LoopDuration.Max == 4.0f && Written.LoopDuration.ChannelConstantsAndRanges == TArray<float>({ 2.0f, 4.0f }));
			TestEqual(TEXT("The write records one undo entry"), Transactions->GetQueueLength(), QueueLength + 1);
			TestTrue(TEXT("The write can be undone"), GEditor->UndoTransaction());
			TestEqual(TEXT("Undo restores the loop count"), Stateless->GetEmitterState().LoopCount, OriginalLoopCount);
			TestNotRaised(TEXT("An unchanged state"), [this]() { Api()->SetEmitterState(Stateless, Stateless->GetEmitterState()); });
		});

		It("A bad state is refused without a change or a transaction", [this]()
		{
			const FNiagaraEmitterStateData Original = Stateless->GetEmitterState();
			const int32 QueueLength = Transactions->GetQueueLength();
			FNiagaraEmitterStateData State = Original;
			State.LoopCount = 0;
			TestRaised(TEXT("Loop count 0"), [this, State]() { Api()->SetEmitterState(Stateless, State); }, TEXT("LoopCount must be at least 1"));
			State = Original;
			State.LoopDuration.InitConstant(-1.0f);
			TestRaised(TEXT("A negative duration"), [this, State]() { Api()->SetEmitterState(Stateless, State); }, TEXT("it must be at least 0"));
			State = Original;
			State.LoopDelay.InitRange(3.0f, 1.0f);
			TestRaised(TEXT("A reversed delay"), [this, State]() { Api()->SetEmitterState(Stateless, State); }, TEXT("above Max"));
			State = Original;
			State.LoopDuration.InitConstant(2.0f);
			State.LoopDuration.ChannelConstantsAndRanges.Reset();
			TestRaised(TEXT("A constant with no authored value"), [this, State]() { Api()->SetEmitterState(Stateless, State); }, TEXT("0 of the 1 values it needs"));
			State = Original;
			State.MaxDistance = std::numeric_limits<float>::quiet_NaN();
			TestRaised(TEXT("A NaN culling distance"), [this, State]() { Api()->SetEmitterState(Stateless, State); }, TEXT("finite"));
			State = Original;
			State.LoopDuration.InitRange(2.0f, 4.0f);
			State.LoopDuration.Min = 3.0f;
			TestRaised(TEXT("A runtime-only duration"), [this, State]() { Api()->SetEmitterState(Stateless, State); }, TEXT("Write the authored values too"));
			TestRaised(TEXT("A null emitter"), [Original]() { Api()->SetEmitterState(nullptr, Original); }, TEXT("null"));
			TestEqual(TEXT("Refusals leave the loop count"), Stateless->GetEmitterState().LoopCount, Original.LoopCount);
			TestEqual(TEXT("Refusals record nothing"), Transactions->GetQueueLength(), QueueLength);
		});
	});

	Describe("Surface", [this]()
	{
		It("The subsystem's lightweight area is Python callable only, and every write can join a caller's transaction", [this]()
		{
			static const FName NAME_PythonCallable("PythonCallable");
			static const FName NAME_AICallable("AICallable");
			static const FName NAME_ShouldTransact("bShouldTransact");
			TestNotNull(TEXT("The subsystem holds the area"), Api());
			int32 NumFunctions = 0;
			for (TFieldIterator<UFunction> FunctionIt(UNiagaraEditApiLightweight::StaticClass(), EFieldIteratorFlags::ExcludeSuper); FunctionIt; ++FunctionIt)
			{
				const UFunction* Function = *FunctionIt;
				++NumFunctions;
				TestTrue(FString::Printf(TEXT("%s is PythonCallable"), *Function->GetName()), Function->HasMetaData(NAME_PythonCallable));
				TestFalse(FString::Printf(TEXT("%s is not BlueprintCallable"), *Function->GetName()), Function->HasAnyFunctionFlags(FUNC_BlueprintCallable));
				TestFalse(FString::Printf(TEXT("%s is not AICallable"), *Function->GetName()), Function->HasMetaData(NAME_AICallable));
				if (!Function->HasAnyFunctionFlags(FUNC_Const))
				{
					TestNotNull(FString::Printf(TEXT("%s takes bShouldTransact"), *Function->GetName()), Function->FindPropertyByName(NAME_ShouldTransact));
				}
			}
			TestTrue(TEXT("The class exposes its functions"), NumFunctions > 0);
		});
	});

	Describe("Undo titles", [this]()
	{
		It("Edit API writes title their undo entries as the stack does, naming the emitter and what was edited", [this]()
		{
			CreateModel();
			const FString EmitterName = Handle.GetName().ToString();
			UNiagaraStatelessModule* Drag = FindModule(TEXT("Drag"));
			UNiagaraStatelessModule* Initialize = FindModule(TEXT("InitializeParticle"));
			if (!TestNotNull(TEXT("Drag exists"), Drag) || !TestNotNull(TEXT("InitializeParticle exists"), Initialize))
			{
				return;
			}
			const FString DragName = Drag->GetClass()->GetDisplayNameText().ToString();

			Api()->SetModuleEnabled(Drag, !Drag->IsModuleEnabled());
			Api()->SetModuleEnabled(Drag, true);
			TestTitleNames(TEXT("Enabling a module"), { TEXT("Change module enabled"), EmitterName, DragName });

			UNiagaraStackStatelessModuleItem* DragItem = ModuleItem(Drag);
			if (TestNotNull(TEXT("The stack shows Drag"), DragItem))
			{
				const FString StackTitle = DragItem->GetDeleteTransactionText().ToString();
				Api()->RemoveModule(Drag);
				TestEqual(TEXT("Removing a module is titled as the stack's delete"), LastTransactionTitle(), StackTitle);
			}

			const TArray<UNiagaraStackStatelessEmitterSpawnItem*> Items = SpawnItems();
			if (TestEqual(TEXT("The stack shows the one spawn entry"), Items.Num(), 1))
			{
				const FString StackTitle = Items[0]->GetDeleteTransactionText().ToString();
				Api()->RemoveSpawnInfo(Stateless, Api()->GetSpawnInfos(Stateless)[0]);
				TestEqual(TEXT("Removing a spawn entry is titled as the stack's delete"), LastTransactionTitle(), StackTitle);
			}

			FNiagaraStatelessSpawnInfo Rate;
			Rate.Type = ENiagaraStatelessSpawnInfoType::Rate;
			Rate.Rate.InitConstant(10.0f);
			const FNiagaraEditApiLightweightSpawnInfoId RateId = Api()->CreateSpawnInfo(Stateless, Rate);
			TestTitleNames(TEXT("Creating a spawn entry"), { TEXT("Add new spawn data"), EmitterName, TEXT("Rate") });
			Rate.Rate.InitConstant(20.0f);
			Api()->SetSpawnInfo(Stateless, RateId, Rate);
			TestTitleNames(TEXT("Writing a spawn entry"), { TEXT("Change spawn data"), EmitterName, TEXT("Rate") });

			Api()->SetDistributionConstant(MakeRef(Initialize, TEXT("LifetimeDistribution")), { 2.0f });
			TestTitleNames(TEXT("Setting a constant"), { TEXT("Set constant value"), EmitterName, Initialize->GetClass()->GetDisplayNameText().ToString(), TEXT("Lifetime") });

			FNiagaraEmitterStateData State = Stateless->GetEmitterState();
			State.LoopBehavior = ENiagaraLoopBehavior::Multiple;
			State.LoopCount = 2;
			Api()->SetEmitterState(Stateless, State);
			TestTitleNames(TEXT("Setting the emitter state"), { TEXT("Change emitter state"), EmitterName });
		});
	});

	Describe("Spawn infos", [this]()
	{
		It("Creating appends the initial value under a new id in one undoable step", [this]()
		{
			const FNiagaraEditApiLightweightSpawnInfoId FirstId = Api()->GetSpawnInfos(Stateless)[0];
			FNiagaraStatelessSpawnInfo InitialValue;
			InitialValue.Type = ENiagaraStatelessSpawnInfoType::Rate;
			InitialValue.Rate.InitRange(10.0f, 20.0f);
			// A caller's SourceId is never trusted; the entry gets a new one.
			InitialValue.SourceId = FirstId.SourceId;
			const int32 QueueLength = Transactions->GetQueueLength();
			const FNiagaraEditApiLightweightSpawnInfoId AddedId = Api()->CreateSpawnInfo(Stateless, InitialValue);
			TestTrue(TEXT("Creating returns a new id"), AddedId.SourceId.IsValid() && !(AddedId == FirstId));
			TestTrue(TEXT("The ids follow stack order"), Api()->GetSpawnInfos(Stateless) == TArray<FNiagaraEditApiLightweightSpawnInfoId>({ FirstId, AddedId }));
			const FNiagaraStatelessSpawnInfo Written = Api()->GetSpawnInfo(Stateless, AddedId);
			TestTrue(TEXT("The entry holds the initial value"), Written.Type == ENiagaraStatelessSpawnInfoType::Rate && Written.Rate.Min == 10.0f && Written.Rate.Max == 20.0f);
			TestEqual(TEXT("Creating records one undo entry"), Transactions->GetQueueLength(), QueueLength + 1);
			TestTrue(TEXT("Creating can be undone"), GEditor->UndoTransaction());
			TestTrue(TEXT("Undo removes the entry"), Api()->GetSpawnInfos(Stateless) == TArray<FNiagaraEditApiLightweightSpawnInfoId>({ FirstId }));
		});

		It("A bad initial value or a null emitter is refused, adding nothing", [this]()
		{
			const int32 NumSpawnInfos = Stateless->GetNumSpawnInfos();
			const int32 QueueLength = Transactions->GetQueueLength();
			FNiagaraStatelessSpawnInfo InitialValue;
			InitialValue.Rate.InitRange(30.0f, 10.0f);
			FNiagaraEditApiLightweightSpawnInfoId Refused;
			TestRaised(TEXT("A reversed rate"), [this, &InitialValue, &Refused]() { Refused = Api()->CreateSpawnInfo(Stateless, InitialValue); }, TEXT("above Max"));
			TestRaised(TEXT("A null emitter"), [&Refused]() { Refused = Api()->CreateSpawnInfo(nullptr, FNiagaraStatelessSpawnInfo()); }, TEXT("null"));
			TestFalse(TEXT("A refused create returns no id"), Refused.SourceId.IsValid());
			TestEqual(TEXT("Refusals add nothing"), Stateless->GetNumSpawnInfos(), NumSpawnInfos);
			TestEqual(TEXT("Refusals record nothing"), Transactions->GetQueueLength(), QueueLength);
		});

		It("A write keeps the target's id and re-derives its ranges", [this]()
		{
			const TArray<FNiagaraEditApiLightweightSpawnInfoId> Ids = Api()->GetSpawnInfos(Stateless);
			FNiagaraStatelessSpawnInfo Entry = Api()->GetSpawnInfo(Stateless, Ids[0]);
			Entry.SourceId = FGuid::NewGuid();
			Entry.Type = ENiagaraStatelessSpawnInfoType::Rate;
			Entry.Rate.InitRange(10.0f, 20.0f);
			Entry.bSpawnProbabilityEnabled = true;
			Entry.SpawnProbability.InitConstant(0.5f);
			const int32 QueueLength = Transactions->GetQueueLength();
			TestNotRaised(TEXT("The rate entry"), [this, &Ids, &Entry]() { Api()->SetSpawnInfo(Stateless, Ids[0], Entry); });
			TestEqual(TEXT("The write records one undo entry"), Transactions->GetQueueLength(), QueueLength + 1);
			TestTrue(TEXT("The target keeps its id"), Api()->GetSpawnInfos(Stateless) == Ids);
			const FNiagaraStatelessSpawnInfo Written = CopySpawnInfo(Ids[0]);
			TestTrue(TEXT("The rate reads back"), Written.Type == ENiagaraStatelessSpawnInfoType::Rate && Written.Rate.Min == 10.0f && Written.Rate.Max == 20.0f);
			TestTrue(TEXT("The probability reads back"), Written.bSpawnProbabilityEnabled && Written.SpawnProbability.Min == 0.5f);
			TestNotRaised(TEXT("An unchanged entry"), [this, &Ids, &Written]() { Api()->SetSpawnInfo(Stateless, Ids[0], Written); });

			FNiagaraStatelessSpawnInfo Burst = Written;
			Burst.Type = ENiagaraStatelessSpawnInfoType::Burst;
			Burst.Amount.Mode = ENiagaraDistributionMode::UniformRange;
			Burst.Amount.Min = 5;
			Burst.Amount.Max = 9;
			Burst.SpawnTime.InitConstant(0.25f);
			TestNotRaised(TEXT("A burst entry"), [this, &Ids, &Burst]() { Api()->SetSpawnInfo(Stateless, Ids[0], Burst); });
			const FNiagaraStatelessSpawnInfo WrittenBurst = CopySpawnInfo(Ids[0]);
			TestTrue(TEXT("The burst reads back"), WrittenBurst.Amount.Min == 5 && WrittenBurst.Amount.Max == 9 && WrittenBurst.SpawnTime.Min == 0.25f);
		});

		It("A bad entry is refused without a change or a transaction", [this]()
		{
			const FNiagaraEditApiLightweightSpawnInfoId Id = Api()->GetSpawnInfos(Stateless)[0];
			FNiagaraStatelessSpawnInfo Valid = CopySpawnInfo(Id);
			Valid.Rate.InitRange(10.0f, 20.0f);
			Api()->SetSpawnInfo(Stateless, Id, Valid);
			const int32 QueueLength = Transactions->GetQueueLength();
			const TFunction<void(const TCHAR*, const FNiagaraStatelessSpawnInfo&, const TCHAR*)> TestEntryRaised = [this, &Id](const TCHAR* What, const FNiagaraStatelessSpawnInfo& Entry, const TCHAR* Needle)
			{
				TestRaised(What, [this, &Id, &Entry]() { Api()->SetSpawnInfo(Stateless, Id, Entry); }, Needle);
			};

			FNiagaraStatelessSpawnInfo Entry = Valid;
			Entry.Rate.Min = 1.0f;
			Entry.Rate.Max = 2.0f;
			TestEntryRaised(TEXT("A runtime-only rate"), Entry, TEXT("Write the authored values too"));
			Entry = Valid;
			Entry.SpawnProbability.InitRange(0.2f, 1.5f);
			TestEntryRaised(TEXT("A probability above 1"), Entry, TEXT("within 0.0 to 1.0"));
			Entry = Valid;
			Entry.Rate.InitRange(30.0f, 10.0f);
			TestEntryRaised(TEXT("A reversed rate"), Entry, TEXT("above Max"));
			Entry = Valid;
			Entry.Amount.InitConstant(-3);
			TestEntryRaised(TEXT("A negative amount"), Entry, TEXT("Amount is -3 to -3"));
			Entry = Valid;
			Entry.SpawnTime.InitConstant(std::numeric_limits<float>::quiet_NaN());
			TestEntryRaised(TEXT("A NaN spawn time"), Entry, TEXT("SpawnTime"));
			Entry = Valid;
			Entry.LoopCountLimit.InitConstant(0);
			TestEntryRaised(TEXT("A loop count limit of 0"), Entry, TEXT("LoopCountLimit"));
			Entry = Valid;
			Entry.Rate.ChannelConstantsAndRanges = { 1.0f };
			Entry.Rate.Min = 1.0f;
			Entry.Rate.Max = 2.0f;
			TestEntryRaised(TEXT("A range with one authored value"), Entry, TEXT("1 of the 2 values it needs"));
			Entry = Valid;
			Entry.Rate.Mode = ENiagaraDistributionMode::Binding;
			Entry.Rate.ParameterBinding = FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Missing"));
			TestEntryRaised(TEXT("An unknown rate binding"), Entry, TEXT("no user parameter"));
			Entry.Rate.ParameterBinding = FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("System.Missing"));
			TestEntryRaised(TEXT("An unknown System rate binding"), Entry, TEXT("not a System attribute"));
			TestRaised(TEXT("An empty id"), [this, &Valid]() { Api()->SetSpawnInfo(Stateless, FNiagaraEditApiLightweightSpawnInfoId(), Valid); }, TEXT("id is empty"));
			TestRaised(TEXT("An unknown id"), [this, &Valid]() { Api()->SetSpawnInfo(Stateless, MakeId(Stateless, FGuid::NewGuid()), Valid); }, TEXT("re-read GetSpawnInfos"));
			TestRaised(TEXT("A null emitter"), [&Id, &Valid]() { Api()->SetSpawnInfo(nullptr, Id, Valid); }, TEXT("null"));

			const FNiagaraStatelessSpawnInfo After = CopySpawnInfo(Id);
			TestTrue(TEXT("Refusals leave the entry"), After.Rate.Min == 10.0f && After.Rate.Max == 20.0f && After.Amount.Min == Valid.Amount.Min);
			TestEqual(TEXT("Refusals record nothing"), Transactions->GetQueueLength(), QueueLength);
		});

		It("A spawn time bound to a System attribute is accepted, as the stack's binding picker offers them", [this]()
		{
			const FNiagaraEditApiLightweightSpawnInfoId Id = Api()->GetSpawnInfos(Stateless)[0];
			FNiagaraStatelessSpawnInfo Entry = CopySpawnInfo(Id);
			Entry.Type = ENiagaraStatelessSpawnInfoType::Burst;
			Entry.SpawnTime.Mode = ENiagaraDistributionMode::Binding;
			Entry.SpawnTime.ParameterBinding = FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("System.Age"));
			TestNotRaised(TEXT("The System binding"), [this, &Id, &Entry]() { Api()->SetSpawnInfo(Stateless, Id, Entry); });
			const FNiagaraStatelessSpawnInfo Written = CopySpawnInfo(Id);
			TestTrue(TEXT("The binding reads back"), Written.SpawnTime.IsBinding() && Written.SpawnTime.ParameterBinding.GetName() == TEXT("System.Age"));
		});

		It("Adding an entry has listeners rebuild their rows before the post the details panel reads them on", [this]()
		{
			bool bRebuilt = false;
			bool bPosted = false;
			bool bRebuiltBeforePost = false;
			const FDelegateHandle Changed = UE::Niagara::AssetOperations::OnStatelessEmitterChanged().AddLambda([&bRebuilt](UNiagaraStatelessEmitter&) { bRebuilt = true; });
			const FDelegateHandle Posted = FCoreUObjectDelegates::OnObjectPropertyChanged.AddLambda([this, &bRebuilt, &bPosted, &bRebuiltBeforePost] AUTORTFM_ENABLE (UObject* Object, FPropertyChangedEvent& Event)
			{
				if (Object == Stateless && Event.GetMemberPropertyName() == TEXT("SpawnInfos"))
				{
					bPosted = true;
					bRebuiltBeforePost = bRebuilt;
				}
			});
			Api()->CreateSpawnInfo(Stateless, FNiagaraStatelessSpawnInfo());
			UE::Niagara::AssetOperations::OnStatelessEmitterChanged().Remove(Changed);
			FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(Posted);
			TestTrue(TEXT("The entries change is posted"), bPosted);
			TestTrue(TEXT("Listeners rebuilt before the post"), bRebuiltBeforePost);
		});

		It("An integer constant with unequal Min and Max is refused, since the runtime would draw between them", [this]()
		{
			const int32 NumSpawnInfos = Stateless->GetNumSpawnInfos();
			const int32 QueueLength = Transactions->GetQueueLength();
			FNiagaraStatelessSpawnInfo Entry;
			Entry.Amount.Mode = ENiagaraDistributionMode::UniformConstant;
			Entry.Amount.Min = 0;
			Entry.Amount.Max = 1;
			TestRaised(TEXT("A constant amount with Max above Min"), [this, Entry]() { Api()->CreateSpawnInfo(Stateless, Entry); }, TEXT("needs them equal"));
			TestEqual(TEXT("The refusal adds no entry"), Stateless->GetNumSpawnInfos(), NumSpawnInfos);
			TestEqual(TEXT("The refusal records nothing"), Transactions->GetQueueLength(), QueueLength);
		});

		It("An id from another emitter is refused", [this]()
		{
			UNiagaraStatelessEmitter* Other = Api()->AddLightweightEmitter(System.Get()).GetStatelessEmitter();
			const FNiagaraEditApiLightweightSpawnInfoId OtherId = Api()->GetSpawnInfos(Other)[0];
			TestRaised(TEXT("Reading another emitter's entry"), [this, &OtherId]() { Api()->GetSpawnInfo(Stateless, OtherId); }, TEXT("belongs to"));
			TestRaised(TEXT("Removing another emitter's entry"), [this, &OtherId]() { Api()->RemoveSpawnInfo(Stateless, OtherId); }, TEXT("belongs to"));
			TestEqual(TEXT("The other emitter keeps its entry"), Other->GetNumSpawnInfos(), 1);
		});

		It("An id from a copied emitter is refused on the copy even though the entry keeps its SourceId", [this]()
		{
			const FNiagaraEditApiLightweightSpawnInfoId OriginalId = Api()->GetSpawnInfos(Stateless)[0];
			UNiagaraStatelessEmitter* Copy = Api()->CopyEmitterHandle(System.Get(), Handle, System.Get()).GetStatelessEmitter();
			if (!TestNotNull(TEXT("The copy is lightweight"), Copy))
			{
				return;
			}
			const FNiagaraEditApiLightweightSpawnInfoId CopyId = Api()->GetSpawnInfos(Copy)[0];
			TestEqual(TEXT("The copied entry keeps its SourceId"), CopyId.SourceId, OriginalId.SourceId);
			TestFalse(TEXT("The two ids differ"), CopyId == OriginalId);
			TestRaised(TEXT("Reading the copy with the original's id"), [&Copy, &OriginalId]() { Api()->GetSpawnInfo(Copy, OriginalId); }, TEXT("belongs to"));
			TestRaised(TEXT("Removing from the copy with the original's id"), [&Copy, &OriginalId]() { Api()->RemoveSpawnInfo(Copy, OriginalId); }, TEXT("belongs to"));
			TestEqual(TEXT("The copy keeps its entry"), Copy->GetNumSpawnInfos(), 1);
			TestNotRaised(TEXT("The copy's own id works"), [&Copy, &CopyId]() { Api()->GetSpawnInfo(Copy, CopyId); });
		});

		It("Separately read ids and refs compare equal through reflection, which is what Python's == uses", [this]()
		{
			const FNiagaraEditApiLightweightSpawnInfoId First = Api()->GetSpawnInfos(Stateless)[0];
			const FNiagaraEditApiLightweightSpawnInfoId Again = Api()->GetSpawnInfos(Stateless)[0];
			TestTrue(TEXT("Spawn ids"), FNiagaraEditApiLightweightSpawnInfoId::StaticStruct()->CompareScriptStruct(&First, &Again, PPF_None));
			UNiagaraStatelessModule* Drag = FindModule(TEXT("Drag"));
			if (!TestNotNull(TEXT("Drag exists"), Drag))
			{
				return;
			}
			const FNiagaraEditApiLightweightDistributionRef FirstRef = Api()->GetDistributions(Drag)[0];
			const FNiagaraEditApiLightweightDistributionRef AgainRef = Api()->GetDistributions(Drag)[0];
			TestTrue(TEXT("Distribution refs"), FNiagaraEditApiLightweightDistributionRef::StaticStruct()->CompareScriptStruct(&FirstRef, &AgainRef, PPF_None));
			TestEqual(TEXT("Equal ids hash equal"), GetTypeHash(First), GetTypeHash(Again));
		});

		It("Listing never writes; the emitter gives an entry without a SourceId one when loaded or edited", [this]()
		{
			Api()->CreateSpawnInfo(Stateless, FNiagaraStatelessSpawnInfo());
			Stateless->GetSpawnInfoByIndex(0)->SourceId.Invalidate();
			const int32 QueueLength = Transactions->GetQueueLength();
			TestFalse(TEXT("Listing reports the missing id as it is"), Api()->GetSpawnInfos(Stateless)[0].SourceId.IsValid());
			TestFalse(TEXT("Listing leaves the entry unchanged"), Stateless->GetSpawnInfoByIndex(0)->SourceId.IsValid());
			TestEqual(TEXT("Listing records nothing"), Transactions->GetQueueLength(), QueueLength);

			// Unsaved ids given on load must not differ between cooks, so they come from position rather than a random guid or the path.
			UNiagaraStatelessEmitter* Copied = Api()->CopyEmitterHandle(System.Get(), Handle, OtherSystem.Get()).GetStatelessEmitter();
			UNiagaraStatelessEmitter* CopiedAgain = Api()->CopyEmitterHandle(System.Get(), Handle, OtherSystem.Get()).GetStatelessEmitter();
			if (TestNotNull(TEXT("The copy is lightweight"), Copied) && TestNotNull(TEXT("The second copy is lightweight"), CopiedAgain))
			{
				TestTrue(TEXT("Loading the copy gives the entry an id"), Copied->GetSpawnInfoByIndex(0)->SourceId.IsValid());
				TestEqual(TEXT("Loading again gives the same id"), CopiedAgain->GetSpawnInfoByIndex(0)->SourceId, Copied->GetSpawnInfoByIndex(0)->SourceId);
			}

			// As the details panel's array controls post after inserting an entry.
			FPropertyChangedEvent ChangeEvent(FindFProperty<FProperty>(UNiagaraStatelessEmitter::StaticClass(), TEXT("SpawnInfos")), EPropertyChangeType::ArrayAdd);
			static_cast<UObject*>(Stateless)->PostEditChangeProperty(ChangeEvent);
			const TArray<FNiagaraEditApiLightweightSpawnInfoId> Ids = Api()->GetSpawnInfos(Stateless);
			TestTrue(TEXT("An edit to the entries gives every entry an id"), Ids.Num() == 2 && Ids[0].SourceId.IsValid() && Ids[1].SourceId.IsValid());

			// An edit's ids are saved, so a fresh one is safe and an entry inserted where one was removed can't take over its id.
			Stateless->GetSpawnInfoByIndex(0)->SourceId.Invalidate();
			static_cast<UObject*>(Stateless)->PostEditChangeProperty(ChangeEvent);
			TestTrue(TEXT("An edit never hands out the id the position had before"), Stateless->GetSpawnInfoByIndex(0)->SourceId.IsValid() && Stateless->GetSpawnInfoByIndex(0)->SourceId != Ids[0].SourceId);
			Stateless->GetSpawnInfoByIndex(0)->SourceId = Ids[0].SourceId;

			// As the details panel's duplicate inserts the copy, holding its source's id, just before the source.
			const FGuid SecondId = Stateless->GetSpawnInfoByIndex(1)->SourceId;
			Stateless->GetSpawnInfoByIndex(0)->SourceId = SecondId;
			FPropertyChangedEvent DuplicateEvent(FindFProperty<FProperty>(UNiagaraStatelessEmitter::StaticClass(), TEXT("SpawnInfos")), EPropertyChangeType::Duplicate);
			static_cast<UObject*>(Stateless)->PostEditChangeProperty(DuplicateEvent);
			TestEqual(TEXT("The source keeps its id"), Stateless->GetSpawnInfoByIndex(1)->SourceId, SecondId);
			TestTrue(TEXT("The duplicate gets its own id"), Stateless->GetSpawnInfoByIndex(0)->SourceId.IsValid() && Stateless->GetSpawnInfoByIndex(0)->SourceId != SecondId);
			Stateless->GetSpawnInfoByIndex(0)->SourceId = Ids[0].SourceId;

			// As the details panel's paste over an entry imports the copied entry's text.
			FString CopiedText;
			FNiagaraStatelessSpawnInfo::StaticStruct()->ExportText(CopiedText, Stateless->GetSpawnInfoByIndex(1), nullptr, nullptr, PPF_Copy, nullptr);
			FNiagaraStatelessSpawnInfo::StaticStruct()->ImportText(*CopiedText, Stateless->GetSpawnInfoByIndex(0), nullptr, PPF_Copy, GLog, FNiagaraStatelessSpawnInfo::StaticStruct()->GetName());
			FProperty* SpawnInfosProperty = FindFProperty<FProperty>(UNiagaraStatelessEmitter::StaticClass(), TEXT("SpawnInfos"));
			FPropertyChangedEvent PasteEvent(SpawnInfosProperty, EPropertyChangeType::ValueSet);
			const TArray<TMap<FPropertyChangeEventContainerKey, int32>> EditedIndices = { { { FPropertyChangeEventContainerKey(SpawnInfosProperty), 0 } } };
			PasteEvent.SetArrayIndexPerObject(EditedIndices);
			PasteEvent.ObjectIteratorIndex = 0;
			static_cast<UObject*>(Stateless)->PostEditChangeProperty(PasteEvent);
			TestEqual(TEXT("The copied entry keeps its id"), Stateless->GetSpawnInfoByIndex(1)->SourceId, SecondId);
			TestTrue(TEXT("The pasted-over entry gets a fresh id, so an id read before the paste is refused rather than addressing the copy's source"), Stateless->GetSpawnInfoByIndex(0)->SourceId.IsValid() && Stateless->GetSpawnInfoByIndex(0)->SourceId != SecondId && Stateless->GetSpawnInfoByIndex(0)->SourceId != Ids[0].SourceId);
			Stateless->GetSpawnInfoByIndex(0)->SourceId = Ids[0].SourceId;

			FNiagaraStatelessSpawnInfo Entry = CopySpawnInfo(Ids[0]);
			Entry.SpawnTime.InitConstant(0.5f);
			TestNotRaised(TEXT("Writing the entry"), [this, &Ids, &Entry]() { Api()->SetSpawnInfo(Stateless, Ids[0], Entry); });
			TestEqual(TEXT("The write lands"), CopySpawnInfo(Ids[0]).SpawnTime.Min, 0.5f);
			TestNotRaised(TEXT("Removing the entry"), [this, &Ids]() { Api()->RemoveSpawnInfo(Stateless, Ids[0]); });
			TestTrue(TEXT("Only the other entry remains"), Api()->GetSpawnInfos(Stateless) == TArray<FNiagaraEditApiLightweightSpawnInfoId>({ Ids[1] }));
		});

		It("Removing by id is undoable and a removed id is refused", [this]()
		{
			const FNiagaraEditApiLightweightSpawnInfoId AddedId = Api()->CreateSpawnInfo(Stateless, FNiagaraStatelessSpawnInfo());
			const TArray<FNiagaraEditApiLightweightSpawnInfoId> Ids = Api()->GetSpawnInfos(Stateless);
			TestNotRaised(TEXT("Removing"), [this, &AddedId]() { Api()->RemoveSpawnInfo(Stateless, AddedId); });
			TestTrue(TEXT("The entry is gone"), Api()->GetSpawnInfos(Stateless) == TArray<FNiagaraEditApiLightweightSpawnInfoId>({ Ids[0] }));
			TestRaised(TEXT("Removing a removed id"), [this, &AddedId]() { Api()->RemoveSpawnInfo(Stateless, AddedId); }, TEXT("has no spawn entry"));
			TestRaised(TEXT("Removing an empty id"), [this]() { Api()->RemoveSpawnInfo(Stateless, FNiagaraEditApiLightweightSpawnInfoId()); }, TEXT("id is empty"));
			TestRaised(TEXT("Removing from a null emitter"), [&AddedId]() { Api()->RemoveSpawnInfo(nullptr, AddedId); }, TEXT("null"));
			TestTrue(TEXT("The removal can be undone"), GEditor->UndoTransaction());
			TestTrue(TEXT("Undo restores the entry and its id"), Api()->GetSpawnInfos(Stateless) == Ids);
		});
	});

	// The stack commands share the asset operations with scripts, so these drive them as the UI does.
	Describe("Stack", [this]()
	{
		BeforeEach([this]()
		{
			CreateModel();
		});

		It("Adding, disabling and deleting spawn entries goes through the shared operations", [this]()
		{
			UNiagaraStackStatelessEmitterSpawnGroup* Group = SpawnGroup();
			if (!TestNotNull(TEXT("The emitter stack has a spawn group"), Group) || !TestEqual(TEXT("One spawn entry is shown"), SpawnItems().Num(), 1))
			{
				return;
			}
			TArray<TSharedRef<INiagaraStackItemGroupAddAction>> Actions;
			Group->GetAddUtilities()->GenerateAddActions(Actions, FNiagaraStackItemGroupAddOptions());
			TSharedRef<INiagaraStackItemGroupAddAction>* RateAction = Actions.FindByPredicate([](const TSharedRef<INiagaraStackItemGroupAddAction>& Action) { return Action->GetDisplayName().ToString().Contains(TEXT("Rate")); });
			if (!TestNotNull(TEXT("The stack offers a rate entry"), RateAction))
			{
				return;
			}
			Group->GetAddUtilities()->ExecuteAddAction(*RateAction, INDEX_NONE);
			const TArray<FNiagaraEditApiLightweightSpawnInfoId> Ids = Api()->GetSpawnInfos(Stateless);
			TestTrue(TEXT("Adding appends a rate entry"), Ids.Num() == 2 && CopySpawnInfo(Ids[1]).Type == ENiagaraStatelessSpawnInfoType::Rate);
			TestEqual(TEXT("Adding records one undo entry"), Transactions->GetQueueLength(), 1);
			TArray<UNiagaraStackStatelessEmitterSpawnItem*> Items = SpawnItems();
			if (!TestEqual(TEXT("Two spawn entries are shown"), Items.Num(), 2))
			{
				return;
			}

			Items[1]->SetIsEnabled(false);
			TestFalse(TEXT("Disabling the entry lands"), CopySpawnInfo(Ids[1]).bEnabled);
			TestEqual(TEXT("Disabling keeps the entry's id"), SpawnItems()[1]->GetSourceId(), Ids[1].SourceId);
			TestEqual(TEXT("Disabling records one undo entry"), Transactions->GetQueueLength(), 2);

			{
				const FScopedTransaction Transaction(Items[1]->GetDeleteTransactionText());
				SpawnItems()[1]->Delete();
			}
			TestTrue(TEXT("Deleting removes the entry"), Api()->GetSpawnInfos(Stateless) == TArray<FNiagaraEditApiLightweightSpawnInfoId>({ Ids[0] }));
			TestEqual(TEXT("One spawn entry is shown again"), SpawnItems().Num(), 1);
			TestTrue(TEXT("The delete can be undone"), GEditor->UndoTransaction());
			TestTrue(TEXT("Undo restores the entry"), Api()->GetSpawnInfos(Stateless) == Ids);
		});

		It("Copying and pasting spawn entries adds them under new ids", [this]()
		{
			TArray<UNiagaraStackStatelessEmitterSpawnItem*> Items = SpawnItems();
			if (!TestEqual(TEXT("One spawn entry is shown"), Items.Num(), 1))
			{
				return;
			}
			const FNiagaraEditApiLightweightSpawnInfoId FirstId = Api()->GetSpawnInfos(Stateless)[0];
			UNiagaraClipboardContent* Clipboard = UNiagaraClipboardContent::Create();
			Items[0]->Copy(Clipboard);
			{
				const FScopedTransaction Transaction(Items[0]->GetPasteTransactionText(Clipboard));
				FText Warning;
				SpawnGroup()->Paste(Clipboard, Warning);
			}
			const TArray<FNiagaraEditApiLightweightSpawnInfoId> Ids = Api()->GetSpawnInfos(Stateless);
			if (!TestEqual(TEXT("The paste adds an entry"), Ids.Num(), 2))
			{
				return;
			}
			TestTrue(TEXT("The pasted entry has a new id"), Ids[0] == FirstId && Ids[1].SourceId.IsValid() && !(Ids[1] == FirstId));
			TestEqual(TEXT("The pasted entry matches the copy"), CopySpawnInfo(Ids[1]).Type, CopySpawnInfo(FirstId).Type);
			TestEqual(TEXT("Two spawn entries are shown"), SpawnItems().Num(), 2);
		});

		It("Adding, disabling and deleting a module goes through the shared operations", [this]()
		{
			UNiagaraStatelessModule* Drag = FindModule(TEXT("Drag"));
			TArray<UNiagaraStackStatelessEmitterSimulateGroup*> Groups;
			StackRoot()->GetUnfilteredChildrenOfType(Groups, true);
			if (!TestNotNull(TEXT("Drag exists"), Drag) || !TestEqual(TEXT("The emitter stack has a simulate group"), Groups.Num(), 1))
			{
				return;
			}
			TestFalse(TEXT("Drag starts disabled"), Drag->IsModuleEnabled());
			TArray<TSharedRef<INiagaraStackItemGroupAddAction>> Actions;
			Groups[0]->GetAddUtilities()->GenerateAddActions(Actions, FNiagaraStackItemGroupAddOptions());
			TSharedRef<INiagaraStackItemGroupAddAction>* DragAction = Actions.FindByPredicate([](const TSharedRef<INiagaraStackItemGroupAddAction>& Action) { return Action->GetDisplayName().ToString().Contains(TEXT("Drag")); });
			if (!TestNotNull(TEXT("The stack offers Drag"), DragAction))
			{
				return;
			}
			Groups[0]->GetAddUtilities()->ExecuteAddAction(*DragAction, INDEX_NONE);
			TestTrue(TEXT("Adding enables Drag"), Drag->IsModuleEnabled());
			UNiagaraStackStatelessModuleItem* Item = ModuleItem(Drag);
			if (!TestNotNull(TEXT("Drag is shown once added"), Item))
			{
				return;
			}
			Item->SetIsEnabled(false);
			TestFalse(TEXT("Disabling lands"), Drag->IsModuleEnabled());
			UNiagaraStackStatelessModuleItem* DisabledItem = ModuleItem(Drag);
			if (!TestNotNull(TEXT("A disabled module stays shown"), DisabledItem))
			{
				return;
			}
			DisabledItem->SetIsEnabled(true);
			TestTrue(TEXT("Enabling lands"), Drag->IsModuleEnabled());

			const FNiagaraEditApiLightweightDistributionRef DragRef = Api()->GetDistributions(Drag)[0];
			const TArray<float> DefaultValues = Api()->GetDistribution(DragRef).FloatValues;
			Api()->SetDistributionConstant(DragRef, { 7.0f });
			Item = ModuleItem(Drag);
			const int32 QueueLength = Transactions->GetQueueLength();
			{
				const FScopedTransaction Transaction(Item->GetDeleteTransactionText());
				Item->Delete();
			}
			TestFalse(TEXT("Deleting disables the module"), Drag->IsModuleEnabled());
			TestNull(TEXT("A deleted module is hidden"), ModuleItem(Drag));
			TestTrue(TEXT("Deleting resets its settings"), Api()->GetDistribution(DragRef).FloatValues == DefaultValues);
			TestEqual(TEXT("Deleting records one undo entry"), Transactions->GetQueueLength(), QueueLength + 1);
			TestTrue(TEXT("The delete can be undone"), GEditor->UndoTransaction());
			TestTrue(TEXT("Undo restores the module"), Drag->IsModuleEnabled() && Api()->GetDistribution(DragRef).FloatValues == TArray<float>({ 7.0f }));
		});

		It("Toggling and deleting several selected modules edits each, holding the rows across the loop", [this]()
		{
			UNiagaraStatelessModule* Drag = FindModule(TEXT("Drag"));
			UNiagaraStatelessModule* Camera = FindModule(TEXT("CameraOffset"));
			if (!TestNotNull(TEXT("Drag exists"), Drag) || !TestNotNull(TEXT("CameraOffset exists"), Camera))
			{
				return;
			}
			Api()->SetModuleEnabled(Drag, true);
			Api()->SetModuleEnabled(Camera, true);
			// As the multi-selection toggle and delete hold every selected row while editing them in turn.
			const TArray<UNiagaraStackStatelessModuleItem*> Toggled = { ModuleItem(Drag), ModuleItem(Camera) };
			if (!TestTrue(TEXT("Both modules are shown"), Toggled[0] != nullptr && Toggled[1] != nullptr))
			{
				return;
			}
			for (UNiagaraStackStatelessModuleItem* Item : Toggled)
			{
				Item->SetIsEnabled(false);
			}
			TestTrue(TEXT("Both modules are disabled"), !Drag->IsModuleEnabled() && !Camera->IsModuleEnabled());
			Api()->SetModuleEnabled(Drag, true);
			Api()->SetModuleEnabled(Camera, true);
			const TArray<UNiagaraStackEntry*> Deleted = { ModuleItem(Drag), ModuleItem(Camera) };
			if (!TestTrue(TEXT("Both modules are shown again"), Deleted[0] != nullptr && Deleted[1] != nullptr))
			{
				return;
			}
			FNiagaraStackClipboardUtilities::DeleteSelection(Deleted);
			TestTrue(TEXT("Both modules are deleted"), !Drag->IsModuleEnabled() && !Camera->IsModuleEnabled());

			// A spawn entry's delete rebuilds every stack, so the module row after it in the selection is already finalized.
			Api()->CreateSpawnInfo(Stateless, FNiagaraStatelessSpawnInfo());
			Api()->SetModuleEnabled(Drag, true);
			const int32 NumSpawnInfos = Stateless->GetNumSpawnInfos();
			const TArray<UNiagaraStackStatelessEmitterSpawnItem*> Rows = SpawnItems();
			UNiagaraStackStatelessModuleItem* DragRow = ModuleItem(Drag);
			if (!TestTrue(TEXT("A spawn row and the Drag row are shown"), Rows.Num() == NumSpawnInfos && Rows.Num() > 1 && DragRow != nullptr))
			{
				return;
			}
			FNiagaraStackClipboardUtilities::DeleteSelection({ Rows.Last(), DragRow });
			TestEqual(TEXT("The spawn entry is deleted"), Stateless->GetNumSpawnInfos(), NumSpawnInfos - 1);
			TestFalse(TEXT("Drag is deleted"), Drag->IsModuleEnabled());
			TestNull(TEXT("The rebuilt stack hides Drag"), ModuleItem(Drag));
		});

		It("A script edit refreshes an open editor's spawn rows", [this]()
		{
			Api()->CreateSpawnInfo(Stateless, FNiagaraStatelessSpawnInfo());
			TestEqual(TEXT("The editor shows the scripted entry"), SpawnItems().Num(), 2);
		});

		// UI such as a live color picker runs during these edits, and reads the emitter handle view models a rebuild resets.
		It("Lightweight edits refresh the open editor's stack without rebuilding its emitter view models", [this]()
		{
			UEditorEngine* const Editor = GEditor;
			UNiagaraEditApiSubsystem* EditApi = Editor != nullptr ? Editor->GetEditorSubsystem<UNiagaraEditApiSubsystem>() : nullptr;
			const TSharedPtr<FNiagaraEmitterHandleViewModel> EmitterHandleViewModel = Model->GetEmitterHandleViewModelById(Handle.GetId());
			if (!TestNotNull(TEXT("The edit API exists"), EditApi) || !TestValid(TEXT("The editor shows the emitter"), EmitterHandleViewModel))
			{
				return;
			}
			TArray<UNiagaraRendererProperties*> Renderers = EditApi->Renderers->GetRenderers(System.Get(), Handle);
			UNiagaraSpriteRendererProperties* Sprite = Renderers.Num() == 1 ? Cast<UNiagaraSpriteRendererProperties>(Renderers[0]) : nullptr;
			UNiagaraStatelessModule* Drag = FindModule(TEXT("Drag"));
			if (!TestNotNull(TEXT("The emitter has one sprite renderer"), Sprite) || !TestNotNull(TEXT("Drag exists"), Drag))
			{
				return;
			}
			TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage()));
			AddParameterExpression<UMaterialExpressionVectorParameter>(*Material, TEXT("Tint"));
			Material->UpdateCachedExpressionData();
			Sprite->Material = Material.Get();

			int32 NumViewModelRebuilds = 0;
			const FDelegateHandle RebuildHandle = Model->OnEmitterHandleViewModelsChanged().AddLambda([&NumViewModelRebuilds]() { ++NumViewModelRebuilds; });

			const FNiagaraParameterBindingHandle Tint = EditApi->Renderers->AddMaterialParameter(Sprite, TEXT("Tint"));
			const FLinearColor Picked(0.1f, 0.6f, 0.3f, 1.0f);
			EditApi->ParameterBindings->SetConstant(Tint, EditApi->Literals->MakeColor(Picked));
			UE::Niagara::AssetOperations::SetModuleEnabled(*Drag, true, false, true);

			TestTrue(TEXT("The color lands"), EditApi->Literals->GetColor(EditApi->ParameterBindings->GetConstant(Tint)).Equals(Picked));
			TestNotNull(TEXT("The stack shows the enabled module"), ModuleItem(Drag));
			TestEqual(TEXT("No edit rebuilds the emitter view models"), NumViewModelRebuilds, 0);
			TestTrue(TEXT("The emitter view model stays initialized"), Model->GetEmitterHandleViewModelById(Handle.GetId()) == EmitterHandleViewModel && EmitterHandleViewModel->GetEmitterHandle() != nullptr);
			Model->OnEmitterHandleViewModelsChanged().Remove(RebuildHandle);
			Sprite->Material = nullptr;
		});

		It("Spawn entry rows rebuild for a distribution mode change and stay for a value change", [this]()
		{
			FNiagaraStatelessSpawnInfo Rate;
			Rate.Type = ENiagaraStatelessSpawnInfoType::Rate;
			Rate.Rate.InitConstant(10.0f);
			const FNiagaraEditApiLightweightSpawnInfoId RateId = Api()->CreateSpawnInfo(Stateless, Rate);
			const auto RateRows = [this, &RateId]() -> UNiagaraStackObject*
			{
				for (UNiagaraStackStatelessEmitterSpawnItem* Item : SpawnItems())
				{
					TArray<UNiagaraStackObject*> Rows;
					Item->GetUnfilteredChildrenOfType(Rows);
					if (Item->GetSourceId() == RateId.SourceId && Rows.Num() == 1)
					{
						return Rows[0];
					}
				}
				return nullptr;
			};
			UNiagaraStackObject* const BuiltRows = RateRows();
			if (!TestNotNull(TEXT("The stack shows the rate entry"), BuiltRows))
			{
				return;
			}

			Rate.Rate.InitConstant(20.0f);
			Api()->SetSpawnInfo(Stateless, RateId, Rate);
			TestTrue(TEXT("A value change keeps the rows"), RateRows() == BuiltRows);

			Rate.Rate.InitRange(5.0f, 15.0f);
			Api()->SetSpawnInfo(Stateless, RateId, Rate);
			UNiagaraStackObject* const RangeRows = RateRows();
			TestTrue(TEXT("A mode change rebuilds the rows"), RangeRows != nullptr && RangeRows != BuiltRows);
			if (RangeRows == nullptr)
			{
				return;
			}

			// As the row's own mode picker writes it.
			FNiagaraStatelessSpawnInfo* const Live = Stateless->FindSpawnInfoBySourceId(RateId.SourceId);
			const TArray<UNiagaraStackStatelessEmitterSpawnItem*> Items = SpawnItems();
			UNiagaraStackStatelessEmitterSpawnItem* const* RateItem = Items.FindByPredicate([&RateId](const UNiagaraStackStatelessEmitterSpawnItem* Item) { return Item->GetSourceId() == RateId.SourceId; });
			if (!TestNotNull(TEXT("The rate entry exists"), Live) || !TestNotNull(TEXT("The stack shows the rate entry"), RateItem))
			{
				return;
			}
			Live->Rate.InitConstant(5.0f);
			(*RateItem)->OnDataObjectModified().Broadcast({ Stateless }, ENiagaraDataObjectChange::Changed);

			Rate.Rate.InitRange(1.0f, 2.0f);
			Api()->SetSpawnInfo(Stateless, RateId, Rate);
			TestTrue(TEXT("An edit back to the mode the rows were built with still rebuilds them after a row's own mode change"), RateRows() != RangeRows);
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
