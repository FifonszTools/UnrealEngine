// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AI/Blackboard/VBlackboard.h"

#include "AI/Blackboard/BlackboardAccess.h"
#include "AITypes.h"
#include "ActorEntitySubsystem.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_Bool.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_Class.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_Float.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_Int.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_Name.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_Object.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_Rotator.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_String.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_Vector.h"
#include "BehaviorTree/BlackboardComponent.h"
#include "Entity.h"
#include "GameFramework/Actor.h"
#include "VerseEvent.h"
#include "VerseValue.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseEnum.h"

#include "AI.blackboard.gen.ipp"

namespace verse
{
	BLACKBOARD_IMPL();

	namespace VerseBlackboardPrivate
	{
		/** The resolved component and the converted key name, or null when either one is missing. */
		UBlackboardComponent* ResolveKey(const blackboard& Blackboard, verse::string const& Key, FName& OutKeyName)
		{
			// Resolved first: an invalid key name must not stop the listener from following a new controller or asset
			UBlackboardComponent* Component = Blackboard.ResolveBlackboard();
			if (!UE::VerseBlackboard::TryMakeKeyName(Key, OutKeyName))
			{
				return nullptr;
			}
			return Component;
		}

		TOptional<EVerseTrue> ToVerseResult(const bool bSucceeded)
		{
			if (bSucceeded)
			{
				return EVerseTrue::Value;
			}
			return {};
		}
	}

	void blackboard::SetBlackboardResolver(FBlackboardResolver&& InResolver)
	{
		Resolver = MoveTemp(InResolver);
	}

	UBlackboardComponent* blackboard::ResolveBlackboard() const
	{
		UBlackboardComponent* Component = Resolver ? Resolver() : nullptr;
		if (!Component || !UE::VerseBlackboard::IsReady(*Component))
		{
			// Without a component of this owner, the event must not report the changes of the previous one: it could now belong to another character
			if (Listener)
			{
				Listener->SetBlackboard(nullptr);
			}
			return nullptr;
		}

		if (!Listener)
		{
			Listener = MakeUnique<UE::VerseBlackboard::FBlackboardChangeListener>(*this, [this](FName KeyName)
			{
				HandleValueChanged(KeyName);
			});
		}
		Listener->SetBlackboard(Component);
		return Component;
	}

	void blackboard::HandleValueChanged(FName KeyName) const
	{
		// The rebind of ResolveBlackboard can be rolled back with the transaction of a failing call, and a deferred report can
		// outlive the observation, so the current component of the owner is checked here instead
		const UBlackboardComponent* Component = Resolver ? Resolver() : nullptr;
		if (!Component || !Listener || Component != Listener->GetBlackboard())
		{
			return;
		}

		subscribable_event_intrnl* Event = Cast<subscribable_event_intrnl>(ValueChangedEvent.Get().GetObject().Get());
		if (!Event || !Event->HasListeners())
		{
			return;
		}

		Event->Signal(FVerseValue(FStringToVerseString(KeyName.ToString())));
	}

	TOptional<EVerseTrue> blackboard::IsSameKey(verse::string const& A, verse::string const& B) const
	{
		return VerseBlackboardPrivate::ToVerseResult(UE::VerseBlackboard::IsSameKeyName(A, B));
	}

	TOptional<EVerseTrue> blackboard::HasKey(verse::string const& Key) const
	{
		FName KeyName;
		FBlackboard::FKey KeyID = FBlackboard::InvalidKey;
		const UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		return VerseBlackboardPrivate::ToVerseResult(Component && UE::VerseBlackboard::FindKey(*Component, KeyName, KeyID));
	}

	TOptional<Eblackboard_key_type> blackboard::GetKeyType(verse::string const& Key) const
	{
		FName KeyName;
		FBlackboard::FKey KeyID = FBlackboard::InvalidKey;
		const UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		if (const FBlackboardEntry* Entry = Component ? UE::VerseBlackboard::FindKey(*Component, KeyName, KeyID) : nullptr)
		{
			return UE::VerseBlackboard::GetVerseKeyType(Entry->KeyType);
		}
		return {};
	}

	TArray<verse::tuple<verse::string, Eblackboard_key_type>> blackboard::GetKeys() const
	{
		TArray<verse::tuple<verse::string, Eblackboard_key_type>> Result;
		const UBlackboardComponent* Component = ResolveBlackboard();
		if (!Component)
		{
			return Result;
		}

		TArray<TTuple<FName, Eblackboard_key_type>> Keys;
		UE::VerseBlackboard::ListKeys(*Component, Keys);
		Result.Reserve(Keys.Num());
		for (const TTuple<FName, Eblackboard_key_type>& KeyInfo : Keys)
		{
			Result.Emplace(FStringToVerseString(KeyInfo.Get<0>().ToString()), KeyInfo.Get<1>());
		}
		return Result;
	}

	TOptional<EVerseTrue> blackboard::IsSet(verse::string const& Key) const
	{
		FName KeyName;
		const UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		return VerseBlackboardPrivate::ToVerseResult(Component && UE::VerseBlackboard::IsValueSet(*Component, KeyName));
	}

	TOptional<EVerseTrue> blackboard::ClearValue(verse::string const& Key)
	{
		FName KeyName;
		UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		return VerseBlackboardPrivate::ToVerseResult(Component && UE::VerseBlackboard::TryClearValue(*Component, KeyName));
	}

	TOptional<bool> blackboard::GetLogic(verse::string const& Key) const
	{
		FName KeyName;
		bool bValue = false;
		const UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		if (Component && UE::VerseBlackboard::TryGetValue<UBlackboardKeyType_Bool>(*Component, KeyName, bValue))
		{
			return bValue;
		}
		return {};
	}

	TOptional<EVerseTrue> blackboard::SetLogic(verse::string const& Key, bool Value)
	{
		FName KeyName;
		UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		return VerseBlackboardPrivate::ToVerseResult(Component && UE::VerseBlackboard::TrySetValue<UBlackboardKeyType_Bool>(*Component, KeyName, Value));
	}

	TOptional<int64> blackboard::GetInt(verse::string const& Key) const
	{
		FName KeyName;
		int32 Value = 0;
		const UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		if (Component && UE::VerseBlackboard::TryGetValue<UBlackboardKeyType_Int>(*Component, KeyName, Value))
		{
			return Value;
		}
		return {};
	}

	TOptional<EVerseTrue> blackboard::SetInt(verse::string const& Key, int64 Value)
	{
		FName KeyName;
		UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		return VerseBlackboardPrivate::ToVerseResult(Component && UE::VerseBlackboard::TrySetIntValue(*Component, KeyName, Value));
	}

	TOptional<double> blackboard::GetFloat(verse::string const& Key) const
	{
		FName KeyName;
		float Value = 0.0f;
		const UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		if (Component && UE::VerseBlackboard::TryGetValue<UBlackboardKeyType_Float>(*Component, KeyName, Value))
		{
			return Value;
		}
		return {};
	}

	TOptional<EVerseTrue> blackboard::SetFloat(verse::string const& Key, double Value)
	{
		FName KeyName;
		UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		return VerseBlackboardPrivate::ToVerseResult(Component && UE::VerseBlackboard::TrySetFloatValue(*Component, KeyName, Value));
	}

	TOptional<verse::string> blackboard::GetString(verse::string const& Key) const
	{
		FName KeyName;
		FString Value;
		const UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		if (Component && UE::VerseBlackboard::TryGetValue<UBlackboardKeyType_String>(*Component, KeyName, Value))
		{
			return FStringToVerseString(Value);
		}
		return {};
	}

	TOptional<EVerseTrue> blackboard::SetString(verse::string const& Key, verse::string const& Value)
	{
		FName KeyName;
		UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		return VerseBlackboardPrivate::ToVerseResult(Component && UE::VerseBlackboard::TrySetValue<UBlackboardKeyType_String>(*Component, KeyName, VerseStringToFString(Value)));
	}

	TOptional<verse::string> blackboard::GetName(verse::string const& Key) const
	{
		FName KeyName;
		FName Value;
		const UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		if (Component && UE::VerseBlackboard::TryGetValue<UBlackboardKeyType_Name>(*Component, KeyName, Value))
		{
			// An unset Name key holds NAME_None, which reads as an empty string rather than "None"
			return Value.IsNone() ? verse::string() : FStringToVerseString(Value.ToString());
		}
		return {};
	}

	TOptional<EVerseTrue> blackboard::SetName(verse::string const& Key, verse::string const& Value)
	{
		FName KeyName;
		FName NameValue;
		if (!UE::VerseBlackboard::TryMakeNameValue(Value, NameValue))
		{
			return {};
		}

		UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		return VerseBlackboardPrivate::ToVerseResult(Component && UE::VerseBlackboard::TrySetValue<UBlackboardKeyType_Name>(*Component, KeyName, NameValue));
	}

	void blackboard::GetVector(verse::string const& Key, TOptional<FVVector3>& OutValue) const
	{
		FName KeyName;
		FVector Value = FAISystem::InvalidLocation;
		const UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		if (Component
			&& UE::VerseBlackboard::TryGetValue<UBlackboardKeyType_Vector>(*Component, KeyName, Value)
			&& FAISystem::IsValidLocation(Value))
		{
			OutValue = VerseSpatialMath::FromFVector(Value);
		}
	}

	TOptional<EVerseTrue> blackboard::SetVector(verse::string const& Key, FVVector3 const& Value)
	{
		FName KeyName;
		UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		return VerseBlackboardPrivate::ToVerseResult(Component && UE::VerseBlackboard::TrySetVectorValue(*Component, KeyName, VerseSpatialMath::ToFVector(Value)));
	}

	void blackboard::GetRotation(verse::string const& Key, TOptional<FVRotation>& OutValue) const
	{
		FName KeyName;
		FRotator Value = FAISystem::InvalidRotation;
		const UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		if (Component
			&& UE::VerseBlackboard::TryGetValue<UBlackboardKeyType_Rotator>(*Component, KeyName, Value)
			&& FAISystem::IsValidRotation(Value))
		{
			FVRotation Rotation;
			Rotation.Quaternion = Value.Quaternion();
			OutValue = MoveTemp(Rotation);
		}
	}

	TOptional<EVerseTrue> blackboard::SetRotation(verse::string const& Key, FVRotation const& Value)
	{
		FName KeyName;
		UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		return VerseBlackboardPrivate::ToVerseResult(Component && UE::VerseBlackboard::TrySetValue<UBlackboardKeyType_Rotator>(*Component, KeyName, Value.Quaternion.Rotator()));
	}

	TOptional<TNonNullPtr<entity>> blackboard::GetEntity(verse::string const& Key) const
	{
		FName KeyName;
		UObject* Value = nullptr;
		UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		if (!Component || !UE::VerseBlackboard::TryGetValue<UBlackboardKeyType_Object>(*Component, KeyName, Value) || !Value)
		{
			return {};
		}

		if (entity* Entity = Cast<entity>(Value))
		{
			return TNonNullPtr<entity>(Entity);
		}

		AActor* Actor = Cast<AActor>(Value);
		UActorEntitySubsystem* ActorEntitySubsystem = Actor ? UActorEntitySubsystem::Get(Component) : nullptr;
		if (entity* ActorEntity = ActorEntitySubsystem ? ActorEntitySubsystem->FindEntityForActor(Actor, /*bAllowCreateEntity*/ false) : nullptr)
		{
			return TNonNullPtr<entity>(ActorEntity);
		}
		return {};
	}

	TOptional<EVerseTrue> blackboard::SetEntity(verse::string const& Key, TNonNullPtr<entity> Value)
	{
		FName KeyName;
		UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		if (!Component)
		{
			return {};
		}

		// Behavior tree nodes read actors from Object keys, so the entity of an actor is stored as that actor
		UObject* StoredObject = Value.Get();
		if (const UActorEntitySubsystem* ActorEntitySubsystem = UActorEntitySubsystem::Get(Component))
		{
			if (AActor* Actor = ActorEntitySubsystem->FindActorForEntity(Value.Get()))
			{
				StoredObject = Actor;
			}
		}
		return VerseBlackboardPrivate::ToVerseResult(UE::VerseBlackboard::TrySetObjectValue(*Component, KeyName, StoredObject));
	}

	TOptional<castable_subtype<entity>> blackboard::GetEntityClass(verse::string const& Key) const
	{
		FName KeyName;
		UClass* Value = nullptr;
		const UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		if (!Component || !UE::VerseBlackboard::TryGetValue<UBlackboardKeyType_Class>(*Component, KeyName, Value))
		{
			return {};
		}

		// Verse can only name Verse classes; castable_subtype enforces a non-parametric child of entity
		if (!Cast<UVerseClass>(Value))
		{
			return {};
		}
		return castable_subtype<entity>::TryCreate(Value);
	}

	TOptional<EVerseTrue> blackboard::SetEntityClass(verse::string const& Key, castable_subtype<entity> Value)
	{
		FName KeyName;
		UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		if (!Component || !Value.IsValid())
		{
			return {};
		}

		UClass* ClassToStore = Value.AsUEClassChecked();
		const UVerseClass* VerseClass = Cast<UVerseClass>(ClassToStore);
		// Refuses what GetEntityClass would refuse, so that a stored class always reads back
		if (!VerseClass || VerseClass->IsParametric())
		{
			return {};
		}
		return VerseBlackboardPrivate::ToVerseResult(UE::VerseBlackboard::TrySetClassValue(*Component, KeyName, ClassToStore));
	}

	TOptional<int64> blackboard::GetEnumValue(verse::string const& Key) const
	{
		FName KeyName;
		uint8 Value = 0;
		const UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		if (Component && UE::VerseBlackboard::TryGetEnumValue(*Component, KeyName, Value))
		{
			return Value;
		}
		return {};
	}

	TOptional<EVerseTrue> blackboard::SetEnumValue(verse::string const& Key, int64 Value)
	{
		FName KeyName;
		UBlackboardComponent* Component = VerseBlackboardPrivate::ResolveKey(*this, Key, KeyName);
		return VerseBlackboardPrivate::ToVerseResult(Component && UE::VerseBlackboard::TrySetEnumValue(*Component, KeyName, Value));
	}
}
