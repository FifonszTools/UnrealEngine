// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetOperations/NiagaraStatelessAssetOperations.h"
#include "NiagaraEditorTestUtilities.h"
#include "ScopedTransaction.h"
#include "Stateless/NiagaraStatelessEmitter.h"
#include "Stateless/NiagaraStatelessEmitterTemplate.h"
#include "Stateless/NiagaraStatelessModule.h"
#include "Templates/UniquePtr.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

BEGIN_DEFINE_SPEC(FNiagaraStatelessAssetOperationsSpec, "Niagara.Editor.AssetOperations.Stateless",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TStrongObjectPtr<UNiagaraStatelessEmitter> Emitter;
	TStrongObjectPtr<UNiagaraStatelessEmitter> OtherEmitter;
	TStrongObjectPtr<UNiagaraStatelessEmitterTemplate> Narrow;
	UNiagaraStatelessEmitterTemplate* Default = nullptr;
	TUniquePtr<FNiagaraEditorTestUtilities::FScopedTestTransactionBuffer> Transactions;

	UNiagaraStatelessEmitter* CreateEmitter() const
	{
		UNiagaraStatelessEmitter* New = NewObject<UNiagaraStatelessEmitter>(GetTransientPackage(), NAME_None, RF_Transactional);
		New->SetEmitterTemplate(Default);
		return New;
	}
END_DEFINE_SPEC(FNiagaraStatelessAssetOperationsSpec)

void FNiagaraStatelessAssetOperationsSpec::Define()
{
	using namespace UE::Niagara::AssetOperations;
	using FTemplateCounter = FNiagaraEditorTestUtilities::TScopedDelegateCounter<UNiagaraStatelessEmitter::FOnTemplateChanged>;
	using FChangeCounter = FNiagaraEditorTestUtilities::TScopedDelegateCounter<FOnStatelessEmitterChanged>;

	Describe("SetEmitterTemplate", [this]()
	{
		BeforeEach([this]()
		{
			Transactions = MakeUnique<FNiagaraEditorTestUtilities::FScopedTestTransactionBuffer>();
			UClass* DefaultClass = FindObject<UClass>(nullptr, TEXT("/Script/Niagara.NiagaraStatelessEmitterDefault"));
			Default = DefaultClass != nullptr ? Cast<UNiagaraStatelessEmitterTemplate>(DefaultClass->GetDefaultObject()) : nullptr;
			Emitter.Reset(CreateEmitter());
			OtherEmitter.Reset(CreateEmitter());
			// A template keeping the default's first two module classes.
			Narrow.Reset(NewObject<UNiagaraStatelessEmitterTemplate>(GetTransientPackage(), NAME_None, RF_Transactional));
			if (Default != nullptr && Default->GetModules().Num() > 2)
			{
				Narrow->GetMutableModules().Append(Default->GetModules().Left(2).GetData(), 2);
			}
			Transactions->Reset();
		});

		AfterEach([this]()
		{
			Emitter.Reset();
			OtherEmitter.Reset();
			Narrow.Reset();
			Default = nullptr;
			Transactions.Reset();
		});

		It("Switches templates in one undo step, keeping the modules both have and broadcasting for that emitter only", [this]()
		{
			if (!TestTrue(TEXT("The default template has more than two modules"), Default != nullptr && Narrow->GetModules().Num() == 2))
			{
				return;
			}
			const int32 DefaultModuleCount = Emitter->GetModules().Num();
			UNiagaraStatelessModule* Kept = Emitter->GetModules()[0];
			FTemplateCounter TemplateChanges(Emitter->GetOnTemplateChanged());
			FTemplateCounter OtherTemplateChanges(OtherEmitter->GetOnTemplateChanged());
			FChangeCounter EmitterChanges(OnStatelessEmitterChanged());
			SetEmitterTemplate(*Emitter, *Narrow);
			TestTrue(TEXT("The emitter uses the new template"), Emitter->GetEmitterTemplate() == Narrow.Get());
			if (TestEqual(TEXT("With its two modules"), Emitter->GetModules().Num(), 2))
			{
				TestTrue(TEXT("Keeping the module object of a class both have"), Emitter->GetModules()[0] == Kept);
			}
			TestEqual(TEXT("The emitter's template change broadcasts once, inside the transaction"), TemplateChanges.CountInsideTransaction, 1);
			TestEqual(TEXT("The other emitter's does not"), OtherTemplateChanges.Count, 0);
			TestEqual(TEXT("Nor does the lightweight emitter change, as the details panel's edit does not"), EmitterChanges.Count, 0);
			TestEqual(TEXT("As one undo step"), Transactions->GetQueueLength(), 1);

			TestTrue(TEXT("Undo"), Transactions->Undo());
			TestTrue(TEXT("Undo restores the template"), Emitter->GetEmitterTemplate() == Default);
			TestEqual(TEXT("And its modules"), Emitter->GetModules().Num(), DefaultModuleCount);
			TestTrue(TEXT("Redo"), Transactions->Redo());
			TestTrue(TEXT("Redo switches again"), Emitter->GetEmitterTemplate() == Narrow.Get());
			TestEqual(TEXT("With its two modules"), Emitter->GetModules().Num(), 2);
		});

		It("Rebuilds a drifted module list from the template the emitter uses, in one undo step", [this]()
		{
			FArrayProperty* ModulesProperty = FindFProperty<FArrayProperty>(UNiagaraStatelessEmitter::StaticClass(), TEXT("Modules"));
			if (Default == nullptr || ModulesProperty == nullptr || Emitter->GetModules().Num() <= 2)
			{
				AddError(TEXT("Expected the default template, with more than two modules, and the emitter's module list property"));
				return;
			}
			const TArray<UNiagaraStatelessModule*> Modules(Emitter->GetModules());
			TArray<TObjectPtr<UNiagaraStatelessModule>>* MutableModules = ModulesProperty->ContainerPtrToValuePtr<TArray<TObjectPtr<UNiagaraStatelessModule>>>(Emitter.Get());
			MutableModules->Swap(0, 1);
			MutableModules->RemoveAt(MutableModules->Num() - 1);
			const TArray<UNiagaraStatelessModule*> Drifted(Emitter->GetModules());
			FTemplateCounter TemplateChanges(Emitter->GetOnTemplateChanged());
			SetEmitterTemplate(*Emitter, *Default);
			TestTrue(TEXT("The emitter keeps its template"), Emitter->GetEmitterTemplate() == Default);
			if (TestEqual(TEXT("With every template module"), Emitter->GetModules().Num(), Modules.Num()))
			{
				const int32 Last = Modules.Num() - 1;
				bool bKeptInOrder = true;
				for (int32 Index = 0; Index < Last; ++Index)
				{
					bKeptInOrder &= Emitter->GetModules()[Index] == Modules[Index];
				}
				TestTrue(TEXT("In template order, keeping the module objects it had"), bKeptInOrder);
				const UNiagaraStatelessModule* Remade = Emitter->GetModules()[Last];
				TestTrue(TEXT("And making a new one for the class it lost"), Remade != nullptr && Remade != Modules[Last] && Remade->GetClass() == Modules[Last]->GetClass());
			}
			TestEqual(TEXT("Broadcasting once"), TemplateChanges.Count, 1);
			TestEqual(TEXT("As one undo step"), Transactions->GetQueueLength(), 1);
			TestTrue(TEXT("Undo"), Transactions->Undo());
			TestTrue(TEXT("Undo restores the drifted list"), TArray<UNiagaraStatelessModule*>(Emitter->GetModules()) == Drifted);
		});

		It("Records no undo step when the module list already matches the template", [this]()
		{
			if (!TestNotNull(TEXT("The default template"), Default))
			{
				return;
			}
			const TArray<UNiagaraStatelessModule*> Modules(Emitter->GetModules());
			FTemplateCounter TemplateChanges(Emitter->GetOnTemplateChanged());
			SetEmitterTemplate(*Emitter, *Default);
			TestTrue(TEXT("The emitter keeps its module objects"), TArray<UNiagaraStatelessModule*>(Emitter->GetModules()) == Modules);
			TestEqual(TEXT("Broadcasting once"), TemplateChanges.Count, 1);
			TestEqual(TEXT("The unchanged transaction is dropped"), Transactions->GetQueueLength(), 0);
		});

		It("Records into the caller's transaction without one of its own", [this]()
		{
			{
				const FScopedTransaction Outer(NSLOCTEXT("NiagaraStatelessAssetOperationsTests", "Outer", "Outer"));
				SetEmitterTemplate(*Emitter, *Narrow, false);
				SetEmitterTemplate(*OtherEmitter, *Narrow, false);
			}
			TestEqual(TEXT("One undo step"), Transactions->GetQueueLength(), 1);
			TestTrue(TEXT("Undo"), Transactions->Undo());
			TestTrue(TEXT("Undo restores the first emitter's template"), Emitter->GetEmitterTemplate() == Default);
			TestTrue(TEXT("And the second's"), OtherEmitter->GetEmitterTemplate() == Default);
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
