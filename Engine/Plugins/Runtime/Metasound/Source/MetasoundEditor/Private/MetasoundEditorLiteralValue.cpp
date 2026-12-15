// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MetasoundEditorLiteralValue.h"

#include "AudioEditorScriptingUtils.h"
#include "Dom/JsonValue.h"
#include "MetasoundDataReference.h"
#include "MetasoundEnum.h"
#include "MetasoundFrontendDataTypeRegistry.h"
#include "MetasoundFrontendDocument.h"
#include "MetasoundFrontendLiteral.h"
#include "MetasoundLiteral.h"
#include "MetasoundTrigger.h"
#include "Misc/Char.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Templates/SharedPointer.h"
#include "Templates/ValueOrError.h"
#include "UObject/UObjectGlobals.h"

namespace Metasound::Editor::LiteralValuePrivate
{
	// Shortest form that reads back identically. LexToString's six fixed decimals are noisy and lose
	// anything under 1e-6, and these strings come back as edits.
	static FString FormatFloatRoundTrip(float Value)
	{
		const FString Shortest = FString::Printf(TEXT("%.6g"), Value);
		if (FCString::Atof(*Shortest) == Value)
		{
			return Shortest;
		}
		return FString::Printf(TEXT("%.9g"), Value);
	}

	// IsNumeric alone accepts a bare sign or dot, which would parse as 0.
	static bool IsNumberString(const FString& Text)
	{
		if (!Text.IsNumeric())
		{
			return false;
		}
		for (const TCHAR Char : Text)
		{
			if (FChar::IsDigit(Char))
			{
				return true;
			}
		}
		return false;
	}

	// Plus an exponent, which round-trip formatting emits for very small or large magnitudes.
	static bool IsFloatString(const FString& Text)
	{
		int32 ExponentIndex = INDEX_NONE;
		if (!Text.FindChar(TEXT('e'), ExponentIndex))
		{
			Text.FindChar(TEXT('E'), ExponentIndex);
		}
		if (ExponentIndex == INDEX_NONE)
		{
			return IsNumberString(Text);
		}

		const FString Exponent = Text.Mid(ExponentIndex + 1);
		return IsNumberString(Text.Left(ExponentIndex)) && IsNumberString(Exponent) && !Exponent.Contains(TEXT("."));
	}

	/** Parses a JSON array value, or explains why it is not one. */
	static bool ParseJsonArray(const FString& Value, FName DataType, TArray<TSharedPtr<FJsonValue>>& OutArray,
		FString& OutError)
	{
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Value);
		if (!FJsonSerializer::Deserialize(Reader, OutArray))
		{
			OutError = FString::Printf(
				TEXT("'%s' is an array type, so its value must be a JSON array like '[1, 2, 3]'. Got '%s'."),
				*DataType.ToString(), *Value);
			return false;
		}
		return true;
	}

	// ElementDataType is the scalar type: "WaveAsset" for a "WaveAsset:Array" value's items. Matches the
	// editor's asset picker: an explicit type takes its registered class only, so a MetaSound Source, a
	// Sound Wave subclass, is no WaveAsset.
	static bool LoadObjectValue(const FString& Path, FName ElementDataType, UObject*& OutObject, FString& OutError)
	{
		OutObject = StaticLoadObject(UObject::StaticClass(), nullptr, *Path);
		// A hidden asset gets the missing-asset error, so the reply doesn't confirm it exists.
		if (OutObject && !UE::Audio::EditorScripting::CanReadAsset(OutObject))
		{
			OutObject = nullptr;
		}
		if (!OutObject)
		{
			OutError = FString::Printf(
				TEXT("No asset at '%s' for '%s'. Object values are content-browser object paths, ")
				TEXT("e.g. '/Game/Audio/Kick'."),
				*Path, *ElementDataType.ToString());
			return false;
		}

		Metasound::Frontend::FDataTypeRegistryInfo DataTypeInfo;
		const UClass* RequiredClass = Metasound::Frontend::IDataTypeRegistry::Get().GetDataTypeInfo(ElementDataType, DataTypeInfo)
			? DataTypeInfo.ProxyGeneratorClass
			: nullptr;
		if (!RequiredClass)
		{
			return true;
		}
		const UClass* ObjectClass = OutObject->GetClass();
		const bool bFits = DataTypeInfo.bIsExplicit ? ObjectClass == RequiredClass : ObjectClass->IsChildOf(RequiredClass);
		if (!bFits)
		{
			OutError = FString::Printf(TEXT("'%s' is a %s. A %s value must be a %s%s."),
				*Path, *ObjectClass->GetName(), *ElementDataType.ToString(), *RequiredClass->GetName(),
				ObjectClass->IsChildOf(RequiredClass) ? TEXT(", not a subclass") : TEXT(""));
			OutObject = nullptr;
			return false;
		}
		return true;
	}

	static TValueOrError<int32, FString> ParseEnumValue(const FString& Trimmed, FName DataType,
		const Metasound::Frontend::IEnumDataTypeInterface& Enum)
	{
		const bool bIsInteger = IsNumberString(Trimmed) && !Trimmed.Contains(TEXT("."));
		const TOptional<Metasound::FEnumEntry> Entry = bIsInteger
			? Enum.FindByValue(FCString::Atoi(*Trimmed))
			: Enum.FindByName(FName(*Trimmed, FNAME_Find));
		if (Entry.IsSet())
		{
			return MakeValue(Entry->Value);
		}
		const FString Values = FString::JoinBy(Enum.GetAllEntries(), TEXT(", "),
			[](const Metasound::FEnumEntry& Each) { return FString::Printf(TEXT("%d (%s)"), Each.Value, *Each.Name.ToString()); });
		const FString Shown = bIsInteger ? Trimmed : FString::Printf(TEXT("'%s'"), *Trimmed);
		return MakeError(FString::Printf(TEXT("%s isn't a %s value. Values: %s"), *Shown, *DataType.ToString(), *Values));
	}
}

FString Metasound::Editor::FormatLiteralValue(const FMetasoundFrontendLiteral& Literal)
{
	using namespace Metasound;

	// Arrays as JSON, scalars bare, so a read value can be written straight back.
	auto FormatArray = [&Literal](auto Parsed, auto FormatItem)
	{
		if (!Literal.TryGet(Parsed))
		{
			return FString();
		}
		TArray<FString> Items;
		Items.Reserve(Parsed.Num());
		for (const auto& Item : Parsed)
		{
			Items.Add(FormatItem(Item));
		}
		return FString::Printf(TEXT("[%s]"), *FString::Join(Items, TEXT(", ")));
	};

	switch (static_cast<ELiteralType>(Literal.GetType()))
	{
		case ELiteralType::Boolean:
		{
			bool Parsed = false;
			return Literal.TryGet(Parsed) ? (Parsed ? TEXT("true") : TEXT("false")) : FString();
		}
		case ELiteralType::Integer:
		{
			int32 Parsed = 0;
			return Literal.TryGet(Parsed) ? LexToString(Parsed) : FString();
		}
		case ELiteralType::Float:
		{
			float Parsed = 0.0f;
			return Literal.TryGet(Parsed) ? LiteralValuePrivate::FormatFloatRoundTrip(Parsed) : FString();
		}
		case ELiteralType::String:
		{
			FString Parsed;
			return Literal.TryGet(Parsed) ? Parsed : FString();
		}
		case ELiteralType::UObjectProxy:
		{
			// An object literal legitimately holds null -- an unset WaveAsset pin, for instance -- and
			// that reads as empty, the same string that clears one.
			UObject* Parsed = nullptr;
			return (Literal.TryGet(Parsed) && Parsed) ? Parsed->GetPathName() : FString();
		}
		case ELiteralType::BooleanArray:
			return FormatArray(TArray<bool>(), [](bool Item) { return FString(Item ? TEXT("true") : TEXT("false")); });
		case ELiteralType::IntegerArray:
			return FormatArray(TArray<int32>(), [](int32 Item) { return LexToString(Item); });
		case ELiteralType::FloatArray:
			return FormatArray(TArray<float>(), [](float Item) { return LiteralValuePrivate::FormatFloatRoundTrip(Item); });
		case ELiteralType::StringArray:
			return FormatArray(TArray<FString>(), [](const FString& Item) { return EscapeJsonString(Item); });
		case ELiteralType::UObjectProxyArray:
			return FormatArray(TArray<UObject*>(), [](const UObject* Item) { return EscapeJsonString(Item ? Item->GetPathName() : FString()); });
		default:
			// None, NoneArray and Invalid all mean "carries no value".
			return FString();
	}
}

bool Metasound::Editor::CanDataTypeHaveDefault(FName DataType)
{
	using namespace Metasound;
	return DataType != GetMetasoundDataTypeName<FTrigger>()
		&& Frontend::IDataTypeRegistry::Get().GetDesiredLiteralType(DataType) != ELiteralType::None;
}

FString Metasound::Editor::FormatDefaultValue(FName DataType, const FMetasoundFrontendLiteral& Literal)
{
	if (!CanDataTypeHaveDefault(DataType))
	{
		return FString();
	}
	if (Literal.GetType() == EMetasoundFrontendLiteralType::None)
	{
		FMetasoundFrontendLiteral TypeDefault;
		TypeDefault.SetFromLiteral(Frontend::IDataTypeRegistry::Get().CreateDefaultLiteral(DataType));
		return FormatLiteralValue(TypeDefault);
	}
	return FormatLiteralValue(Literal);
}

bool Metasound::Editor::TryParseLiteralValue(const FString& Value, FName DataType, FMetasoundFrontendLiteral& OutLiteral,
	FString& OutError)
{
	OutLiteral = FMetasoundFrontendLiteral();
	if (Value.IsEmpty())
	{
		return true;
	}

	using namespace Metasound::Frontend;
	const IDataTypeRegistry& Registry = IDataTypeRegistry::Get();
	if (!Registry.FindDataTypeRegistryEntry(DataType))
	{
		OutError = FString::Printf(
			TEXT("'%s' is not a registered MetaSound data type."),
			*DataType.ToString());
		return false;
	}

	const FString Trimmed = Value.TrimStartAndEnd();
	const EMetasoundFrontendLiteralType Hint =
		GetMetasoundFrontendLiteralType(Registry.GetDesiredLiteralType(DataType));

	TArray<TSharedPtr<FJsonValue>> Items;
	switch (Hint)
	{
		case EMetasoundFrontendLiteralType::Boolean:
		{
			const FString Lowered = Trimmed.ToLower();
			if (Lowered != TEXT("true") && Lowered != TEXT("false"))
			{
				OutError = FString::Printf(TEXT("expected 'true' or 'false', got '%s'."), *Value);
				return false;
			}
			OutLiteral.Set(Lowered == TEXT("true"));
			return true;
		}
		case EMetasoundFrontendLiteralType::Integer:
		{
			if (const TSharedPtr<const IEnumDataTypeInterface> Enum = Registry.GetEnumInterfaceForDataType(DataType))
			{
				const TValueOrError<int32, FString> EnumValue = LiteralValuePrivate::ParseEnumValue(Trimmed, DataType, *Enum);
				if (EnumValue.HasError())
				{
					OutError = EnumValue.GetError();
					return false;
				}
				OutLiteral.Set(EnumValue.GetValue());
				return true;
			}
			// A decimal point would be silently truncated by Atoi.
			if (!LiteralValuePrivate::IsNumberString(Trimmed) || Trimmed.Contains(TEXT(".")))
			{
				OutError = FString::Printf(TEXT("expected an integer, got '%s'."), *Value);
				return false;
			}
			OutLiteral.Set(FCString::Atoi(*Trimmed));
			return true;
		}
		case EMetasoundFrontendLiteralType::Float:
		{
			if (!LiteralValuePrivate::IsFloatString(Trimmed))
			{
				OutError = FString::Printf(TEXT("expected a number, got '%s'."), *Value);
				return false;
			}
			OutLiteral.Set(FCString::Atof(*Trimmed));
			return true;
		}
		case EMetasoundFrontendLiteralType::String:
		{
			OutLiteral.Set(Value);
			return true;
		}
		case EMetasoundFrontendLiteralType::UObject:
		{
			UObject* Object = nullptr;
			if (!LiteralValuePrivate::LoadObjectValue(Trimmed, DataType, Object, OutError))
			{
				return false;
			}
			OutLiteral.Set(Object);
			return true;
		}
		case EMetasoundFrontendLiteralType::BooleanArray:
		{
			if (!LiteralValuePrivate::ParseJsonArray(Value, DataType, Items, OutError))
			{
				return false;
			}
			TArray<bool> Values;
			for (const TSharedPtr<FJsonValue>& Item : Items)
			{
				Values.Add(Item->AsBool());
			}
			OutLiteral.Set(Values);
			return true;
		}
		case EMetasoundFrontendLiteralType::IntegerArray:
		{
			if (!LiteralValuePrivate::ParseJsonArray(Value, DataType, Items, OutError))
			{
				return false;
			}
			TArray<int32> Values;
			for (const TSharedPtr<FJsonValue>& Item : Items)
			{
				Values.Add(static_cast<int32>(Item->AsNumber()));
			}
			OutLiteral.Set(Values);
			return true;
		}
		case EMetasoundFrontendLiteralType::FloatArray:
		{
			if (!LiteralValuePrivate::ParseJsonArray(Value, DataType, Items, OutError))
			{
				return false;
			}
			TArray<float> Values;
			for (const TSharedPtr<FJsonValue>& Item : Items)
			{
				Values.Add(static_cast<float>(Item->AsNumber()));
			}
			OutLiteral.Set(Values);
			return true;
		}
		case EMetasoundFrontendLiteralType::StringArray:
		{
			if (!LiteralValuePrivate::ParseJsonArray(Value, DataType, Items, OutError))
			{
				return false;
			}
			TArray<FString> Values;
			for (const TSharedPtr<FJsonValue>& Item : Items)
			{
				Values.Add(Item->AsString());
			}
			OutLiteral.Set(Values);
			return true;
		}
		case EMetasoundFrontendLiteralType::UObjectArray:
		{
			const FName ElementDataType = Metasound::CreateElementTypeNameFromArrayTypeName(DataType);
			if (!LiteralValuePrivate::ParseJsonArray(Value, DataType, Items, OutError))
			{
				return false;
			}
			TArray<UObject*> Values;
			for (const TSharedPtr<FJsonValue>& Item : Items)
			{
				UObject* Object = nullptr;
				FString Path;
				const bool bIsNoObject = Item->TryGetString(Path) && Path.IsEmpty();
				if (!bIsNoObject && !LiteralValuePrivate::LoadObjectValue(Path, ElementDataType, Object, OutError))
				{
					return false;
				}
				Values.Add(Object);
			}
			OutLiteral.Set(Values);
			return true;
		}
		default:
			// None, its array form, and Invalid: nothing to parse, leave the literal empty.
			return true;
	}
}
