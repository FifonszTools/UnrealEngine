// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIDataModel.h"

#include "A2UIClipboard.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/PlatformTime.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/CString.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace UE::A2UI
{

FA2UIDataModel::FA2UIDataModel(const TSharedRef<FJsonObject>& InRoot)
	: Root(InRoot)
{
}

void FA2UIDataModel::SetRoot(const TSharedRef<FJsonObject>& InRoot)
{
	Root = InRoot;
}

const TSharedRef<FJsonObject>& FA2UIDataModel::GetRoot() const
{
	return Root;
}

FString FA2UIDataModel::JoinPath(const FString& ScopePath, const FString& Path)
{
	if (Path.StartsWith(TEXT("/")))
	{
		return Path;
	}

	return ScopePath + TEXT("/") + Path;
}

bool FA2UIDataModel::IsBinding(const TSharedPtr<FJsonValue>& Property, FString& OutPath)
{
	const TSharedPtr<FJsonObject>* Object = nullptr;
	return Property.IsValid() && Property->TryGetObject(Object) && (*Object)->Values.Num() == 1 && (*Object)->TryGetStringField(TEXT("path"), OutPath);
}

static TMap<FString, FA2UIHostFunction>& GetHostFunctions()
{
	static TMap<FString, FA2UIHostFunction> HostFunctions;
	return HostFunctions;
}

void FA2UIDataModel::RegisterFunction(const FString& Name, FA2UIHostFunction Function)
{
	GetHostFunctions().Add(Name, MoveTemp(Function));
}

void FA2UIDataModel::UnregisterFunction(const FString& Name)
{
	GetHostFunctions().Remove(Name);
}

struct FHostFunctionResult
{
	double Time = 0.0;
	TSharedPtr<FJsonValue> Value;
};

// A bound property is polled every frame and a host function may run a script: one result serves every caller with
// the same name, arguments and model revision for a short while.
static TSharedPtr<FJsonValue> CallHostFunction(const FA2UIHostFunction& Function, const FString& Name, const TSharedRef<FJsonObject>& Arguments, const TSharedPtr<FJsonValue>& Revision)
{
	constexpr double ResultLifetimeSeconds = 0.5;
	static TMap<FString, FHostFunctionResult> Results;

	FString ArgumentsJson;
	const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&ArgumentsJson);
	FJsonSerializer::Serialize(Arguments, Writer);
	const FString Key = Name + TEXT("\n") + ArgumentsJson + TEXT("\n") + (Revision.IsValid() ? Revision->AsString() : FString());

	const double Now = FPlatformTime::Seconds();
	const FHostFunctionResult* Cached = Results.Find(Key);
	if (Cached != nullptr && Now - Cached->Time < ResultLifetimeSeconds)
	{
		return Cached->Value;
	}

	for (TMap<FString, FHostFunctionResult>::TIterator It(Results); It; ++It)
	{
		if (Now - It->Value.Time >= ResultLifetimeSeconds)
		{
			It.RemoveCurrent();
		}
	}
	const TSharedPtr<FJsonValue> Value = Function(*Arguments);
	Results.Add(Key, FHostFunctionResult{ Now, Value });
	return Value;
}

static const TSharedPtr<FJsonObject>* AsFunctionCall(const TSharedPtr<FJsonValue>& Property)
{
	const TSharedPtr<FJsonObject>* Object = nullptr;
	return Property.IsValid() && Property->TryGetObject(Object) && (*Object)->HasTypedField<EJson::String>(TEXT("call")) ? Object : nullptr;
}

bool FA2UIDataModel::IsDynamic(const TSharedPtr<FJsonValue>& Property)
{
	FString Path;
	return IsBinding(Property, Path) || AsFunctionCall(Property) != nullptr;
}

static void SplitPath(const FString& AbsolutePath, TArray<FString>& OutSegments)
{
	AbsolutePath.ParseIntoArray(OutSegments, TEXT("/"), true);
}

static int32 FindItemIndex(const TArray<TSharedPtr<FJsonValue>>& Array, const FString& Segment)
{
	if (FCString::IsNumeric(*Segment))
	{
		const int32 Index = FCString::Atoi(*Segment);
		return Array.IsValidIndex(Index) ? Index : INDEX_NONE;
	}

	FString Field;
	FString Key;
	if (!Segment.StartsWith(TEXT("#")) || !Segment.RightChop(1).Split(TEXT("="), &Field, &Key))
	{
		return INDEX_NONE;
	}

	Key.ReplaceInline(TEXT("~1"), TEXT("/"));
	Key.ReplaceInline(TEXT("~0"), TEXT("~"));
	for (int32 Index = 0; Index < Array.Num(); ++Index)
	{
		const TSharedPtr<FJsonObject>* Item = nullptr;
		FString ItemKey;
		if (Array[Index].IsValid() && Array[Index]->TryGetObject(Item) && (*Item)->TryGetStringField(Field, ItemKey) && ItemKey == Key)
		{
			return Index;
		}
	}
	return INDEX_NONE;
}

static TSharedPtr<FJsonValue> Step(const TSharedPtr<FJsonValue>& Current, const FString& Segment)
{
	if (!Current.IsValid())
	{
		return nullptr;
	}

	const TSharedPtr<FJsonObject>* Object = nullptr;
	if (Current->TryGetObject(Object))
	{
		return (*Object)->TryGetField(Segment);
	}

	const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
	if (Current->TryGetArray(Array))
	{
		const int32 Index = FindItemIndex(*Array, Segment);
		return Index != INDEX_NONE ? (*Array)[Index] : nullptr;
	}

	return nullptr;
}

TSharedPtr<FJsonValue> FA2UIDataModel::Resolve(const FString& AbsolutePath) const
{
	TArray<FString> Segments;
	SplitPath(AbsolutePath, Segments);

	TSharedPtr<FJsonValue> Current = MakeShared<FJsonValueObject>(Root);
	for (const FString& Segment : Segments)
	{
		Current = Step(Current, Segment);
		if (!Current.IsValid())
		{
			return nullptr;
		}
	}

	return Current;
}

TSharedPtr<FJsonValue> FA2UIDataModel::ResolveProperty(const TSharedPtr<FJsonValue>& Property, const FString& ScopePath, TArray<TPair<FString, TSharedPtr<FJsonValue>>>* OutReads) const
{
	FString Path;
	if (IsBinding(Property, Path))
	{
		const FString AbsolutePath = JoinPath(ScopePath, Path);
		TSharedPtr<FJsonValue> Value = Resolve(AbsolutePath);
		if (OutReads != nullptr)
		{
			OutReads->Emplace(AbsolutePath, Value);
		}
		return Value;
	}

	if (const TSharedPtr<FJsonObject>* Call = AsFunctionCall(Property))
	{
		return CallFunction(**Call, ScopePath, OutReads);
	}

	return Property;
}

TSharedPtr<FJsonValue> FA2UIDataModel::CallFunction(const FJsonObject& Call, const FString& ScopePath, TArray<TPair<FString, TSharedPtr<FJsonValue>>>* OutReads) const
{
	const FString Name = Call.GetStringField(TEXT("call"));
	const TSharedPtr<FJsonObject>* Args = nullptr;
	Call.TryGetObjectField(TEXT("args"), Args);
	const auto ArgIsTrue = [this, &ScopePath, OutReads](const TSharedPtr<FJsonValue>& Arg)
	{
		bool bValue = false;
		const TSharedPtr<FJsonValue> Value = ResolveProperty(Arg, ScopePath, OutReads);
		return Value.IsValid() && Value->TryGetBool(bValue) && bValue;
	};

	if (Name == TEXT("not"))
	{
		return MakeShared<FJsonValueBoolean>(!ArgIsTrue(Args != nullptr ? (*Args)->TryGetField(TEXT("value")) : nullptr));
	}

	if (Name == TEXT("and") || Name == TEXT("or"))
	{
		const bool bAnd = Name == TEXT("and");
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		if (Args != nullptr)
		{
			(*Args)->TryGetArrayField(TEXT("values"), Values);
		}

		bool bResult = bAnd;
		for (const TSharedPtr<FJsonValue>& Value : Values != nullptr ? *Values : TArray<TSharedPtr<FJsonValue>>())
		{
			if (ArgIsTrue(Value) != bAnd)
			{
				bResult = !bAnd;
				break;
			}
		}
		return MakeShared<FJsonValueBoolean>(bResult);
	}

	if (Name == TEXT("equals"))
	{
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		if (Args == nullptr || !(*Args)->TryGetArrayField(TEXT("values"), Values) || Values->IsEmpty())
		{
			return MakeShared<FJsonValueBoolean>(false);
		}

		const TSharedPtr<FJsonValue> First = ResolveProperty((*Values)[0], ScopePath, OutReads);
		for (int32 Index = 1; Index < Values->Num(); ++Index)
		{
			const TSharedPtr<FJsonValue> Other = ResolveProperty((*Values)[Index], ScopePath, OutReads);
			if (First.IsValid() != Other.IsValid() || (First.IsValid() && !FJsonValue::CompareEqual(*First, *Other)))
			{
				return MakeShared<FJsonValueBoolean>(false);
			}
		}
		return MakeShared<FJsonValueBoolean>(true);
	}

	if (Name == TEXT("clipboard"))
	{
		return MakeShared<FJsonValueString>(PasteFromClipboard());
	}

	if (Name == TEXT("count"))
	{
		const TSharedPtr<FJsonValue> Value = Args != nullptr ? ResolveProperty((*Args)->TryGetField(TEXT("value")), ScopePath, OutReads) : nullptr;
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		return MakeShared<FJsonValueNumber>(Value.IsValid() && Value->TryGetArray(Values) ? Values->Num() : 0);
	}

	if (Name == TEXT("concat"))
	{
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		FString Text;
		if (Args != nullptr && (*Args)->TryGetArrayField(TEXT("values"), Values))
		{
			for (const TSharedPtr<FJsonValue>& Part : *Values)
			{
				const TSharedPtr<FJsonValue> Resolved = ResolveProperty(Part, ScopePath, OutReads);
				Text += Resolved.IsValid() && Resolved->Type != EJson::Null ? Resolved->AsString() : FString();
			}
		}
		return MakeShared<FJsonValueString>(Text);
	}

	if (Name == TEXT("format"))
	{
		const TSharedPtr<FJsonValue> Value = Args != nullptr ? ResolveProperty((*Args)->TryGetField(TEXT("value")), ScopePath, OutReads) : nullptr;
		double Number = 0.0;
		if (!Value.IsValid() || !Value->TryGetNumber(Number))
		{
			return MakeShared<FJsonValueString>(Value.IsValid() && Value->Type == EJson::String ? Value->AsString() : FString());
		}

		const TSharedPtr<FJsonValue> Decimals = Args != nullptr ? ResolveProperty((*Args)->TryGetField(TEXT("decimals")), ScopePath, OutReads) : nullptr;
		double DecimalCount = 0.0;
		if (Decimals.IsValid())
		{
			Decimals->TryGetNumber(DecimalCount);
		}
		return MakeShared<FJsonValueString>(FString::Printf(TEXT("%.*f"), FMath::Clamp(static_cast<int32>(DecimalCount), 0, 10), Number));
	}

	if (Name == TEXT("contains"))
	{
		const TSharedPtr<FJsonValue> Value = Args != nullptr ? ResolveProperty((*Args)->TryGetField(TEXT("value")), ScopePath, OutReads) : nullptr;
		const TSharedPtr<FJsonValue> Search = Args != nullptr ? ResolveProperty((*Args)->TryGetField(TEXT("search")), ScopePath, OutReads) : nullptr;
		const FString SearchText = Search.IsValid() ? Search->AsString() : FString();
		return MakeShared<FJsonValueBoolean>(SearchText.IsEmpty() || (Value.IsValid() && Value->AsString().Contains(SearchText)));
	}

	if (Name == TEXT("lookup"))
	{
		if (Args == nullptr)
		{
			return nullptr;
		}

		const TSharedPtr<FJsonValue> Key = ResolveProperty((*Args)->TryGetField(TEXT("key")), ScopePath, OutReads);
		const TSharedPtr<FJsonObject>* Table = nullptr;
		if (Key.IsValid() && (*Args)->TryGetObjectField(TEXT("table"), Table) && (*Table)->HasField(Key->AsString()))
		{
			return ResolveProperty((*Table)->TryGetField(Key->AsString()), ScopePath, OutReads);
		}
		return ResolveProperty((*Args)->TryGetField(TEXT("default")), ScopePath, OutReads);
	}

	if (Name == TEXT("if"))
	{
		if (Args == nullptr)
		{
			return nullptr;
		}

		const TCHAR* Branch = ArgIsTrue((*Args)->TryGetField(TEXT("condition"))) ? TEXT("then") : TEXT("else");
		return ResolveProperty((*Args)->TryGetField(Branch), ScopePath, OutReads);
	}

	if (const FA2UIHostFunction* HostFunction = GetHostFunctions().Find(Name))
	{
		const TSharedRef<FJsonObject> Resolved = MakeShared<FJsonObject>();
		if (Args != nullptr)
		{
			for (const auto& Entry : (*Args)->Values)
			{
				const TSharedPtr<FJsonValue> Value = ResolveProperty(Entry.Value, ScopePath, OutReads);
				Resolved->SetField(FString(Entry.Key), Value.IsValid() ? Value : MakeShared<FJsonValueNull>());
			}
		}
		return CallHostFunction(*HostFunction, Name, Resolved, Resolve(TEXT("/revision")));
	}

	return nullptr;
}

bool FA2UIDataModel::Set(const FString& AbsolutePath, const TSharedPtr<FJsonValue>& Value)
{
	TArray<FString> Segments;
	SplitPath(AbsolutePath, Segments);
	if (Segments.IsEmpty())
	{
		return false;
	}

	const FString Last = Segments.Pop();
	TSharedPtr<FJsonValue> Parent = MakeShared<FJsonValueObject>(Root);
	for (const FString& Segment : Segments)
	{
		TSharedPtr<FJsonValue> Next = Step(Parent, Segment);
		const TSharedPtr<FJsonObject>* ParentObject = nullptr;
		if (!Next.IsValid() && Parent->TryGetObject(ParentObject) && !(*ParentObject)->HasField(Segment))
		{
			Next = MakeShared<FJsonValueObject>(MakeShared<FJsonObject>());
			(*ParentObject)->SetField(Segment, Next);
		}
		Parent = Next;
		if (!Parent.IsValid())
		{
			return false;
		}
	}

	const TSharedPtr<FJsonObject>* Object = nullptr;
	if (Parent->TryGetObject(Object))
	{
		(*Object)->SetField(Last, Value);
		return true;
	}

	TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
	if (Parent->TryGetArray(Array))
	{
		const int32 Index = FindItemIndex(*Array, Last);
		if (Index != INDEX_NONE)
		{
			(*Array)[Index] = Value;
			return true;
		}
	}

	return false;
}

int32 FA2UIDataModel::CountArray(const FString& AbsolutePath) const
{
	const TSharedPtr<FJsonValue> Value = Resolve(AbsolutePath);
	const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
	return Value.IsValid() && Value->TryGetArray(Array) ? Array->Num() : INDEX_NONE;
}

void FA2UIDataModel::GetItemScopes(const FString& ArrayPath, const FString& KeyField, TArray<FString>& OutScopes) const
{
	OutScopes.Reset();
	const TSharedPtr<FJsonValue> Value = Resolve(ArrayPath);
	const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
	if (!Value.IsValid() || !Value->TryGetArray(Array))
	{
		return;
	}

	TSet<FString> Seen;
	for (int32 Index = 0; Index < Array->Num(); ++Index)
	{
		const TSharedPtr<FJsonObject>* Item = nullptr;
		FString Key;
		if (!KeyField.IsEmpty() && (*Array)[Index].IsValid() && (*Array)[Index]->TryGetObject(Item) && (*Item)->TryGetStringField(KeyField, Key)
			&& !Key.IsEmpty() && !Seen.Contains(Key))
		{
			Seen.Add(Key);
			FString Escaped = Key.Replace(TEXT("~"), TEXT("~0"));
			Escaped.ReplaceInline(TEXT("/"), TEXT("~1"));
			OutScopes.Add(FString::Printf(TEXT("%s/#%s=%s"), *ArrayPath, *KeyField, *Escaped));
		}
		else
		{
			OutScopes.Add(FString::Printf(TEXT("%s/%d"), *ArrayPath, Index));
		}
	}
}

} // namespace UE::A2UI
