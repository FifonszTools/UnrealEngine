// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseClassVarProxy.h"

#if WITH_VERSE_BPVM

#include "Misc/ScopeExit.h"
#include "PropertyReference.h"
#include "UObject/VerseStringProperty.h"
#include "UObject/PropertyOptional.h"
#include "VerseVM/VBPVMDynamicProperty.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseRuntimeType.h"
#include "VerseString.h"
#include "uLang/Common/Common.h"

void CVerseClassVarProxy::AppendArg(FName Value)
{
	verse::string Str{FStringToVerseString(*Value.ToString())};
	AppendArg(const_cast<FVerseStringProperty*>(GetDefault<FVerseStringProperty>()), &Str);
}

void CVerseClassVarProxy::AppendArg(int64 Value)
{
	AppendArg(const_cast<FInt64Property*>(GetDefault<FInt64Property>()), &Value);
}

void CVerseClassVarProxy::AppendArg(FProperty* Type, void* Value)
{
	FValue Arg{Type};
	Arg.Allocate();
	Type->InitializeValue(Arg.Data);
	Type->CopyCompleteValue(Arg.Data, Value);
	Args.Add(Arg);
}

bool CVerseClassVarProxy::Invoke(bool bWantsResult)
{
	ULANG_ASSERT(State == EInvocation::NotCalledYet);

	if (SetterRHS.Type)
	{
		AppendArg(SetterRHS.Type, SetterRHS.Data);
	}

	const int AccessorIndex = Args.Num();
	const FVerseClassVarAccessor* Accessor = Accessors->Find(AccessorIndex);
	ULANG_ASSERT(Accessor);

	UFunction* Func = Accessor->Func;

	void* Buffer = FMemory_Alloca_Aligned(Func->ParmsSize, Func->GetMinAlignment());
	FMemory::Memzero(Buffer, Func->ParmsSize);

	FValue Params;

	// default-initialize all of the function parameters and find the property that represents the function's argument(s)
	for (TFieldIterator<FProperty> It(Func); It; ++It)
	{
		FProperty* ParamProp = *It;

		if (ParamProp->HasAnyPropertyFlags(CPF_ParmFlags))
		{
			void* ParamData = ParamProp->ContainerPtrToValuePtr<void>(Buffer);
			ParamProp->InitializeValue(ParamData);

			if (!ParamProp->HasAnyPropertyFlags(CPF_OutParm))
			{
				Params.Type = ParamProp;
				Params.Data = ParamData;
			}
		}
	}
	
	auto DestroyBufferParams = [Buffer, Func]
	{
		for (TFieldIterator<FProperty> It(Func); It; ++It)
		{
			FProperty* ParamProp = *It;

			if (ParamProp->HasAnyPropertyFlags(CPF_ParmFlags))
			{
				void* ParamData = ParamProp->ContainerPtrToValuePtr<void>(Buffer);
				ParamProp->DestroyValue(ParamData);
			}
		}
	};

	ON_SCOPE_EXIT { DestroyBufferParams(); };

	{ // set up the function's arguments
		if (AccessorIndex > 0)
		{
			const FStructProperty* ArgsTuple = CastFieldChecked<FStructProperty>(Params.Type);
			int CurrentArg = 0;
			for (FProperty* ExpectedArgType = ArgsTuple->Struct->PropertyLink->PropertyLinkNext;
				 ExpectedArgType;
				 ExpectedArgType = ExpectedArgType->PropertyLinkNext, ++CurrentArg)
			{
				void* ArgData = ExpectedArgType->ContainerPtrToValuePtr<void>(Params.Data);
				::UE::Verse::FRuntimeType& ActualArgType = ::UE::Verse::GetRuntimeTypeFromProperty(const_cast<FProperty*>(Args[CurrentArg].Type));

				if (CastField<FVerseDynamicProperty>(ExpectedArgType)
					&& ActualArgType != ::UE::Verse::GetRuntimeTypeFromProperty(ExpectedArgType))
				{
					// the accessor expects this argument to be wrapped in an `any`
					auto* DynamicValue = reinterpret_cast<UE::FDynamicallyTypedValue*>(ArgData);
					DynamicValue->InitializeAsType(ActualArgType);
					void* DataPointer = DynamicValue->GetDataPointer();
					ActualArgType.InitializeValueFromCopy(DataPointer, Args[CurrentArg].Data);
				}
				else
				{
					ExpectedArgType->CopyCompleteValue(ArgData, Args[CurrentArg].Data);
				}
			}
		}

		// our accumulated args aren't needed anymore
		for (FValue& Arg : Args)
		{
			Arg.DestroyAndFree();
		}
		Args.Reset();
	}

	{ // invoke
		(Accessor->bIsInstanceMember ? Obj : Func->GetOuter())->ProcessEvent(Func, Buffer);
		if (FFrame* Frame = FFrame::GetThreadLocalTopStackFrame();
			Frame && Frame->bAbortingExecution)
		{
			return false;
		}

		State = EInvocation::Succeeded;
	}

	FValue ActualResult;

	{ // check for void result or failure
		FProperty* ReturnProp = Func->GetReturnProperty();
		if (!ReturnProp)
		{
			return true;
		}
		ActualResult = {ReturnProp, ReturnProp->ContainerPtrToValuePtr<void>(Buffer)};

		if (Accessor->bIsFallible)
		{
			auto* Option = CastField<FOptionalProperty>(ActualResult.Type);
			ULANG_ASSERT(Option);
			const bool bInvocationSucceeded = Option->IsSet(ActualResult.Data);
			if (!bInvocationSucceeded)
			{
				State = EInvocation::Failed;
			}
		}

		if (SetterRHS.Type || !bWantsResult || State == EInvocation::Failed)
		{
			return true;
		}
	}

	{ // copy return value + perform any required conversions

		// try:	option(any(t)) -> option(t)
		//		option(any(t)) -> t
		if (FOptionalProperty* Option = CastField<FOptionalProperty>(ActualResult.Type))
		{
			if (const void* OptionData = Option->GetValuePointerForReadIfSet(ActualResult.Data))
			{
				if (CastField<FVerseDynamicProperty>(Option->GetValueProperty()))
				{
					const UE::FDynamicallyTypedValue* DynamicValue = reinterpret_cast<const UE::FDynamicallyTypedValue*>(OptionData);
					void* ExpectedData = ExpectedResult.Data;
					FProperty* ExpectedValueProp = ExpectedResult.Type;
					if (ExpectedResult.Outer == FValue::EOuter::Option)
					{
						FOptionalPropertyLayout OptionLayout(ExpectedResult.Type);
						ExpectedData = OptionLayout.MarkSetAndGetInitializedValuePointerToReplace(ExpectedData);
						ExpectedValueProp->DestroyValue(ExpectedData);
					}
					else if (FOptionalProperty* ExpectedOptionProp = !Accessor->bIsFallible ? CastField<FOptionalProperty>(ExpectedResult.Type) : nullptr)
					{
						ExpectedValueProp = ExpectedOptionProp->GetValueProperty();
						ExpectedData = ExpectedOptionProp->MarkSetAndGetInitializedValuePointerToReplace(ExpectedData);
						ExpectedValueProp->DestroyValue(ExpectedData);
					}
					else
					{
						ExpectedResult.Destroy();
					}
					UE::Verse::FRuntimeType& ExpectedValueType = UE::Verse::GetRuntimeTypeFromProperty(ExpectedValueProp);
					if (!ExpectedValueType.TryInitializeValueFrom(ExpectedData, DynamicValue, UE::Verse::FRuntimeTypeDynamic::Get()))
					{
						RAISE_VERSE_RUNTIME_ERROR_CODE(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidConversion);
						return false;
					}
					return true;
				}
			}
		}

		// try: any(t) -> t
		if (CastField<FVerseDynamicProperty>(ActualResult.Type)
			&& !CastField<FVerseDynamicProperty>(ExpectedResult.Type))
		{
			const UE::FDynamicallyTypedValue* DynamicValue = reinterpret_cast<const UE::FDynamicallyTypedValue*>(ActualResult.Data);
			ExpectedResult.Destroy();
			UE::Verse::FRuntimeType& ExpectedRuntimeType = UE::Verse::GetRuntimeTypeFromProperty(ExpectedResult.Type);
			if (!ExpectedRuntimeType.TryInitializeValueFrom(ExpectedResult.Data, DynamicValue, UE::Verse::FRuntimeTypeDynamic::Get()))
			{
				RAISE_VERSE_RUNTIME_ERROR_CODE(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidConversion);
				return false;
			}
			return true;
		}

		// try: option(t) -> t
		if (auto ActualResultOptional = CastField<FOptionalProperty>(ActualResult.Type);
			ActualResultOptional && !ExpectedResult.IsOptional())
		{
			// this conversion is required in situations where the accessor is fallible but the
			// caller expects a non-optional result, eg. when evaluating something like A.B[0].C
			ULANG_ASSERT(Accessor->bIsFallible);
			ActualResultOptional->GetValueProperty()->CopyCompleteValue(ExpectedResult.Data, ActualResult.Data);
			return true;
		}


		::UE::Verse::FRuntimeType* ExpectedRuntimeType =
			&::UE::Verse::GetRuntimeTypeFromProperty(const_cast<FProperty*>(ExpectedResult.Type));
		if (ExpectedResult.Outer == FValue::EOuter::Option)
		{
			ExpectedRuntimeType = &::UE::Verse::FRuntimeTypeOption::Get(*ExpectedRuntimeType);
		}
		::UE::Verse::FRuntimeType* ActualRuntimeType = &::UE::Verse::GetRuntimeTypeFromProperty(const_cast<FProperty*>(ActualResult.Type));
		ULANG_ASSERT(*ExpectedRuntimeType == *ActualRuntimeType);

		ActualResult.CopyTo(ExpectedResult.Data);
	}

	return true;
}

TWeakPtr<CVerseClassVarProxy, ESPMode::NotThreadSafe> CVerseClassVarProxy::New(UObject* Obj, FProperty* ResultType, const TAccessors* Accessors)
{
	TSharedPtr<CVerseClassVarProxy, ESPMode::NotThreadSafe> Proxy = MakeShared<CVerseClassVarProxy, ESPMode::NotThreadSafe>().ToSharedPtr();

	Proxy->Obj = Obj;
	Proxy->SetResultType(ResultType);
	Proxy->Accessors = Accessors;

	TWeakPtr<CVerseClassVarProxy, ESPMode::NotThreadSafe> ProxyWeakPtr = Proxy.ToWeakPtr();
	AllProxies.Add(Proxy.Get(), Proxy);
	return ProxyWeakPtr;
}

CVerseClassVarProxy::~CVerseClassVarProxy()
{
	for (FValue& Arg : Args)
	{
		Arg.DestroyAndFree();
	}
	ExpectedResult.DestroyAndFree();
	SetterRHS.DestroyAndFree();

	for (const void* Proxy : MappedPointers)
	{
		VoidPtrProxies.Remove(Proxy);
	}
}

void CVerseClassVarProxy::Delete(CVerseClassVarProxy* P)
{
	if (!P)
	{
		return;
	}
	if (ensureMsgf(AllProxies.Contains(P), TEXT("Attempt to delete unknown proxy: %p"), P))
	{
		AllProxies.Remove(P);
	}
}

void CVerseClassVarProxy::SetResultTypeOptionOf(FProperty* ResultType)
{
	SetResultType(ResultType, FValue::EOuter::Option);
	FOptionalPropertyLayout OptionLayout(ResultType);
	OptionLayout.MarkSetAndGetInitializedValuePointerToReplace(ExpectedResult.Data);
}

void CVerseClassVarProxy::SetResultTypeReferenceTo(FProperty* ResultType)
{
	FProperty* Prop = const_cast<FReferenceProperty*>(GetDefault<FReferenceProperty>());
	SetResultType(Prop, FValue::EOuter::None);
	FReferencePropertyHelper InitHelper;
	InitHelper.Set(ExpectedResult.Data, ResultType, nullptr);
}

void CVerseClassVarProxy::SetResultType(FProperty* ResultType)
{
	SetResultType(ResultType, FValue::EOuter::None);
	ResultType->InitializeValue(ExpectedResult.Data);
}

void CVerseClassVarProxy::SetResultType(FProperty* ResultType, const FValue::EOuter Outer)
{
	ExpectedResult.DestroyAndFree();

	ExpectedResult.Outer = Outer;
	ExpectedResult.Type = ResultType;
	ExpectedResult.Allocate();
	MapTo(ExpectedResult.Data);
}

void CVerseClassVarProxy::CopyResultTo(void* Dest)
{
	MapTo(Dest);
	ExpectedResult.CopyTo(Dest);
}

void CVerseClassVarProxy::MapTo(const void* P)
{
	if (!P)
	{
		return;
	}

	MappedPointers.Add(P);
	VoidPtrProxies.Add(P, this);
}

void* CVerseClassVarProxy::SetSetterRHS(FProperty* Type)
{
	SetterRHS.DestroyAndFree();

	SetterRHS.Type = Type;
	SetterRHS.Allocate();
	Type->InitializeValue(SetterRHS.Data);
	return SetterRHS.Data;
}

FORCENOINLINE CVerseClassVarProxy* CVerseClassVarProxy::FindProxyOfSlow(void* X)
{
	CVerseClassVarProxy** P = VoidPtrProxies.Find(X);
	return P ? *P : nullptr;
}

void CVerseClassVarProxy::FValue::Allocate()
{
	ULANG_ASSERT(!Data);

	int32 Size{};
	switch (Outer)
	{
	case EOuter::None:
		if (CastField<FOptionalProperty>(Type))
		{
			{
				case EOuter::Option:
					FOptionalPropertyLayout OptionLayout(Type);
					Size = OptionLayout.CalcSize();
					break;
			}
		}
		else if (CastField<FReferenceProperty>(Type))
		{
			Size = sizeof(FReferencePropertyValue);
			break;
		}

		Size = Type->GetSize();
		break;
	}

	ULANG_ASSERTF(Size, "CVerseClassVarProxy: Attempt to allocate type with 0 `Size`.");

	Data = FMemory::Malloc(Size, Type->GetMinAlignment());
	FMemory::Memzero(Data, Size);
}

void CVerseClassVarProxy::FValue::CopyTo(void* Dest)
{
	switch (Outer)
	{
	case EOuter::None:
		Type->CopyCompleteValue(Dest, Data);
		break;

	case EOuter::Option:
		{
			FOptionalPropertyLayout OptionLayout(const_cast<FProperty*>(Type));
			if (!OptionLayout.IsSet(Data))
			{
				OptionLayout.MarkUnset(Dest);
				return;
			}

			Type->CopyCompleteValue(OptionLayout.MarkSetAndGetInitializedValuePointerToReplace(Dest),
									OptionLayout.GetValuePointerForRead(Data));
		}
		break;
	}
}

bool CVerseClassVarProxy::FValue::IsOptional() const
{
	// either (or both) could be true:
	// - FOptionalProperty: we're representing an actual option(t) result
	// - EOuter::Option: we're representing the result of a <decides>
	return Outer == FValue::EOuter::Option || CastField<FOptionalProperty>(Type);
}

TMap<const void*, CVerseClassVarProxy*> CVerseClassVarProxy::VoidPtrProxies;

// NOTE: (yiliang.siew) We are purposely setting this to be the non-thread safe version, since AutoRTFM does not run
// object destructors immediately for the threadsafe version - it defers them until the transaction has committed.
// This means that we cannot rely on the destructor handling "clean-up" to handle lookup of the memory then.
// The non-threadsafe version otherwise runs without behavioural changes.
// For implementation details, see `ReleaseSharedReference` in `SharedPointerInternals.h`.
TMap<CVerseClassVarProxy*, TSharedPtr<CVerseClassVarProxy, ESPMode::NotThreadSafe>> CVerseClassVarProxy::AllProxies;
#endif // WITH_VERSE_BPVM
