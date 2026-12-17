// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Verse.h"
#include "ClassifiableSubset.h"
#include "ILocalizableMessageModule.h"
#include "Internationalization/Internationalization.h"
#include "IVerseModule.h"
#include "LocalizableMessage.h"
#include "LocalizableMessageProcessor.h"
#include "Localization/VerseMessage.h"
#include "Localization/VerseLocalizationProcessor.h"
#include "Localization/VerseLocalizableMessage.h"
#include "LocalizationContext.h"
#include "Misc/CoreDelegates.h"
#include "uLang/Common/Misc/MathUtils.h"
#include "UObject/Object.h"
#include "VerseString.h"
#include "VerseType.h"
#include "VerseVM/VVMFloat.h"
#include "VerseVM/VVMFloatPrinting.h"
#include "VerseVM/VVMRuntimeError.h"

#if WITH_VERSE_VM
#include "VerseVM/Inline/VVMContextImplInline.h"
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMFrame.h"
#include "VerseVM/VVMProcedure.h"
#endif

#if WITH_VERSE_BPVM
#include "UObject/Stack.h"
#include "VerseVM/VVMVerseFunction.h"
#endif

#if WITH_VERSE_COMPILER
#include "ISolarisModule.h"
#endif

namespace verse
{
	namespace Verse
	{
		TNonNullPtr<verse::message> MakeMessageInternal(verse::string const& Key, verse::string const& DefaultText, TMap<verse::string, TNonNullPtr<verse::localizable_value>> const& Substitutions);
		
		EVerseFalse Err(verse::string const& Message)
		{
			RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrorRequested, TEXT("User Message: '%s'"), *VerseStringToFString(Message));
			return EVerseFalse::Value;
		}

		int64 GetIntegerOrRuntimeError(double Value)
		{
			const double TwoPow63 = 9223372036854775808.0; // This is a machine number (exact) since it's a pow2.
			if (Value >= TwoPow63 || Value < -TwoPow63)
			{
				RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_IntegerBoundsExceeded, TEXT("The value %f cannot be converted to an integer because it does not fall inside the representable range of a Verse integer."), Value);
				return 0; // Doesn't matter what we use here since we've triggered a runtime error and the Verse script will terminate before using it
			}
			return (int64)Value;
		}

		TOptional<int64> Ceil(double Val)
		{
			TOptional<int64> Result;
			if (FMath::IsFinite(Val))
			{
				double Rounded = ::ceil(Val);
				Result = GetIntegerOrRuntimeError(Rounded);
			}
			return Result;
		}

		TOptional<int64> Floor(double Val)
		{
			TOptional<int64> Result;
			if (FMath::IsFinite(Val))
			{
				double Rounded = ::floor(Val);
				Result = GetIntegerOrRuntimeError(Rounded);
			}
			return Result;
		}

		TOptional<int64> Round(double Val)
		{
			TOptional<int64> Result;
			if (FMath::IsFinite(Val))
			{
				// Use nearbyint rather than llrint: it rounds the same way (ties-to-even) but stays in double, so
				// out-of-range values reach the bounds check below instead of being converted to an unspecified int64.
				double Rounded = ::nearbyint(Val);
				Result = GetIntegerOrRuntimeError(Rounded);
			}
			return Result;
		}

		TOptional<int64> Int(double Val)
		{
			TOptional<int64> Result;
			if (FMath::IsFinite(Val))
			{
				double Rounded = ::trunc(Val);
				Result = GetIntegerOrRuntimeError(Rounded);
			}
			return Result;
		}

		verse::string ToString(double Val)
		{
			TUtf8StringBuilder<32> Builder;
			::Verse::AppendDecimalToString(Builder, ::Verse::VFloat(Val), ::Verse::EFloatStringFormat::Legacy);
			return FUtf8StringViewToVerseString(Builder.ToView());
		}

		verse::string ToString(int64 Val)
		{
			return verse::string::Printf("%" INT64_FMT, Val);
		}

		verse::string Localize(TNonNullPtr<verse::message> Message)
		{
#if WITH_VERSE_BPVM
			const UObject* WorldContext = verse::FContentScopeGuard::GetActiveScope()->GetWorldContext();
#else
			const UObject* WorldContext = nullptr;
#endif
			FLocalizationContext LocContext(WorldContext);
			IVerseModule& VerseModule = IVerseModule::Get();
			ILocalizableMessageModule& LocalizableMessageModule = ILocalizableMessageModule::Get();
			FLocalizableMessage LocMessage = VerseModule.GetLocalizationProcessor().ToLocalizableMessage(Message, LocContext.WorldContext.Get());

			FText LocalizedFText = LocalizableMessageModule.GetLocalizableMessageProcessor().Localize(LocMessage, LocContext);
			FString LocalizedFString = LocalizedFText.ToString();
			verse::string LocalizedVerseString = FStringToVerseString(LocalizedFString);

			return LocalizedVerseString;
		}
		
		TNonNullPtr<verse::message> Join(TArray<TNonNullPtr<verse::message>> const& Messages, TNonNullPtr<verse::message> Separator)
		{
			if (Messages.Num() == 0)
			{
				return MakeMessageInternal("", "", {});
			}
			
			if (Messages.Num() == 1)
			{
				return Messages[0];
			}
			
			TMap<verse::string, TNonNullPtr<verse::localizable_value>> SubstitutionMap{};
			SubstitutionMap.Reserve((Messages.Num() * 2) - 1);
			
			//Add separator once.
			TNonNullPtr<verse::localizable_message> SeparatorEntry = NewObject<localizable_message>();
			SeparatorEntry->Value.Init(Separator, SeparatorEntry);
			SubstitutionMap.Add({verse::string("s"), SeparatorEntry});
			
			FString JoinString{""};
			int32 Count = 0;
			while (Count < Messages.Num() - 1)
			{
				JoinString.Appendf(TEXT("{%i}{s}"), Count);
				
				//Add each message as a localizable_message.
				verse::localizable_message* MessageEntry = NewObject<localizable_message>();
				MessageEntry->Value.Init(Messages[Count], MessageEntry);
				SubstitutionMap.Add({verse::string(FString::Printf(TEXT("%i"), Count)), MessageEntry});
				
				Count++;
			}
			
			JoinString.Appendf(TEXT("{%i}"), Count);
			verse::localizable_message* MessageEntry = NewObject<localizable_message>();
			MessageEntry->Value.Init(Messages[Count], MessageEntry);
			SubstitutionMap.Add({verse::string(FString::Printf(TEXT("%i"), Count)), MessageEntry});
			
			return MakeMessageInternal("", FStringToVerseString(JoinString), SubstitutionMap);
		}

		TNonNullPtr<verse::message> MakeMessageInternal(verse::string const& Key, verse::string const& DefaultText, TMap<verse::string, TNonNullPtr<verse::localizable_value>> const& Substitutions)
		{
#if WITH_VERSE_COMPILER
			// in the compiler, we could be executing this as part of baking out the CDO,
			// so we'll want any objects created during that process to have their Outer
			// hooked up to the object currently being created
			ISolarisModule& SolarisModule = ISolarisModule::Get();
			TSharedRef<ISolarisRuntime> SolarisRuntime = SolarisModule.GetRuntime();
			UObject* Outer = SolarisRuntime->GetInstantiationOuter();
			EObjectFlags ObjectFlags = SolarisRuntime->GetInstantiationFlags();
#else
			UObject* Outer = GetTransientPackage();
			EObjectFlags ObjectFlags = RF_NoFlags;
#endif

			// ensure this object is created with NAME_None, otherwise if we try to give it a stable name then
			// successive calls to this function with potentially different Substitutions will hand back the same
			// verse::message pointer and we will end up overwriting some previously-returned message object.
			//
			// this is OK to do even for message objects that are meant to get serialized because in that
			// case there is a postprocess pass on subobjects that renames them so they will serialize properly
			FName MessageObjectName = NAME_None;

			verse::message* NewMessage = NewObject<verse::message>(Outer, MessageObjectName, ObjectFlags);
			NewMessage->Key.Init(Key, NewMessage);
			NewMessage->DefaultText.Init(DefaultText, NewMessage);
			NewMessage->Substitutions.Init(Substitutions, NewMessage);
			return NewMessage;
		}

		TNonNullPtr<verse::message> MakeMessageLiteral(verse::string const& Key, verse::string const& DefaultText)
		{
			return MakeMessageInternal(Key, DefaultText, {});
		}

	namespace
	{
	static FDateTime TransactionTimeSinceEpoch;
	static FDelegateHandle TransactionTimeDelegate;

	void UpdateTransactionTime()
	{
		FDateTime NewTime = FDateTime::UtcNow();
		if (TransactionTimeSinceEpoch <= NewTime)
		{
			TransactionTimeSinceEpoch = NewTime;
		}
	}
	}

	void InitializeTransactionTime()
	{
		UpdateTransactionTime();
		TransactionTimeDelegate = FCoreDelegates::OnBeginFrame.AddStatic(UpdateTransactionTime);
	}

	void ShutdownTransactionTime()
	{
		FCoreDelegates::OnBeginFrame.Remove(TransactionTimeDelegate);
	}

	double GetSecondsSinceEpoch()
	{
		return TransactionTimeSinceEpoch.ToUnixTimestampDecimal();
	}

	bool CanCallerAccessEpicInternal_Impl()
	{
		// 0=CanCallerAccessEpicInternal_Impl<native>, 1=CanCallerAccessEpicInternal<native_callable>, 2=API caller, 3=Caller's caller (what we want to check)
		constexpr int32 CallerDepth = 3;
		return ::Verse::VerseVM::CanCallerAccessEpicInternal(CallerDepth);
	}

	bool ImplementsInterfaceDirectly(const UVerseClass* VerseType, const UClass* InterfaceClassType)
	{
		check(InterfaceClassType && InterfaceClassType->HasAnyClassFlags(CLASS_Interface))

		for (const UVerseClass* ImplementedInterfaceClass : VerseType->DirectInterfaces)
		{
			// We don't care about interface subtypes here. We need to reference it directly
			if (ImplementedInterfaceClass == InterfaceClassType)
			{
				return true;
			}
		}

		return false;
	}

	// GetCastableFinalSuperClassFromType<public><native>(base_type:type, sub_type:subtype(base_type))<reads><decides> : castable_subtype(base_type)
	TOptional<verse::castable_type> GetCastableFinalSuperClassFromType(verse::type base_type, verse::type sub_type)
	{
		if (base_type.IsNullUnsafeDoNotUse() || sub_type.IsNullUnsafeDoNotUse())
		{
			// early fail because one of the types passed in aren't set. Realistically, this should never happen at runtime.
			return TOptional<verse::castable_type>();
		}

		const UVerseClass* BaseVerseClass = Cast<UVerseClass>(base_type.AsUEClassCheckedUnsafeDoNotUse());
		UClass* SubClass = sub_type.AsUEClassCheckedUnsafeDoNotUse();

		if (!BaseVerseClass || !SubClass)
		{
			// failure because one of the types is not Suitable for this purpose
			return TOptional<verse::castable_type>();
		}

		TOptional<verse::castable_type> ResultType;

		bool bInterfaceBase = BaseVerseClass->HasAnyClassFlags(CLASS_Interface);

		while (SubClass && SubClass != BaseVerseClass)
		{
			UClass* ParentClass = SubClass->GetSuperClass();
			UVerseClass* SubVerseClass = Cast<UVerseClass>(SubClass);
			UVerseClass* ParentVerseClass = Cast<UVerseClass>(ParentClass);

			// If this is the base class we're looking for OR we implement the interface we're looking for, then we might have the result we're after
			if (ParentVerseClass == BaseVerseClass
				|| (SubVerseClass && bInterfaceBase && ImplementsInterfaceDirectly(SubVerseClass, BaseVerseClass)))
			{
				// Found the base type, so return the last class we looked at assuming it is marked both direct and castable
				if (UVerseClass* VerseClassResult = Cast<UVerseClass>(SubVerseClass))
				{
					// Serialized UVerseClass assets can carry both VCLASS_Castable and VCLASS_Parametric.
					if (VerseClassResult->IsFinalSuper() && VerseClassResult->IsCastable() && !VerseClassResult->IsParametric())
					{
						// Success
						ResultType = VerseClassResult;
					}
				}

				// we found our base type, so stop searching even if the subclass isn't useable
				break;
			}
			else if (ParentClass == nullptr)
			{
				// Found the base-most class-type without finding our desired base
				// We don't have to dig into the interface-inheritance chain because 
				// <final_super> can't exist on interfaces - thus the sub_type can't be an interface.
				break;
			}

			// Walk up the hierarchy
			SubClass = ParentClass;
		}

		return ResultType;
	}

	// GetCastableFinalSuperClass<public><native>(base_type:type, Instance:base_type)<reads><decides> : castable_subtype(base_type)
	TOptional<verse::castable_type> GetCastableFinalSuperClass(verse::type base_type, const FVerseValue& Instance)
	{
		// Early out if Instance isn't actually an object so we don't assert later.
		if (!Instance.IsUObject())
		{
			return TOptional<verse::castable_type>();
		}

		UObject* InstanceObject = Instance.AsUObjectChecked<UObject>();

		return GetCastableFinalSuperClassFromType(base_type, Cast<UVerseClass>(InstanceObject->GetClass()));
	}

	} // namespace Verse
} // namespace verse
