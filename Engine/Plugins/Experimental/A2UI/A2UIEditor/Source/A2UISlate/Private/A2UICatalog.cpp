// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UICatalog.h"

#include "A2UIDataModel.h"
#include "Containers/UnrealString.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "SA2UISurface.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/ISlateStyle.h"
#include "Styling/SlateStyleRegistry.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Text/STextBlock.h"

namespace UE::A2UI
{

FString FA2UIBuildContext::GetId() const
{
	return Component->GetStringField(TEXT("id"));
}

bool FA2UIBuildContext::HasProperty(const TCHAR* Property) const
{
	return Component->HasField(Property);
}

TSharedPtr<FJsonValue> FA2UIBuildContext::ResolveProperty(const TCHAR* Property) const
{
	TArray<TPair<FString, TSharedPtr<FJsonValue>>> Reads;
	const TSharedPtr<FJsonValue> Value = Model->ResolveProperty(Component->TryGetField(Property), ScopePath, &Reads);
	for (const TPair<FString, TSharedPtr<FJsonValue>>& Read : Reads)
	{
		Surface.RecordBuildRead(Read.Key, Read.Value);
	}
	return Value;
}

FString ValueToString(const TSharedPtr<FJsonValue>& Value, const FString& Default)
{
	if (!Value.IsValid())
	{
		return Default;
	}

	switch (Value->Type)
	{
	case EJson::String:
		return Value->AsString();
	case EJson::Number:
		return Value->AsString();
	case EJson::Boolean:
		return Value->AsBool() ? TEXT("true") : TEXT("false");
	default:
		return Default;
	}
}

bool ValueToBool(const TSharedPtr<FJsonValue>& Value, bool bDefault)
{
	bool bResult = bDefault;
	if (Value.IsValid() && Value->TryGetBool(bResult))
	{
		return bResult;
	}

	FString Text;
	if (Value.IsValid() && Value->TryGetString(Text))
	{
		return Text == TEXT("true") ? true : Text == TEXT("false") ? false : bDefault;
	}

	return bDefault;
}

static double ValueToNumber(const TSharedPtr<FJsonValue>& Value, double Default)
{
	double Result = Default;
	if (Value.IsValid() && Value->TryGetNumber(Result))
	{
		return Result;
	}

	FString Text;
	if (Value.IsValid() && Value->TryGetString(Text) && LexTryParseString(Result, *Text))
	{
		return Result;
	}

	return Default;
}

FString FA2UIBuildContext::GetString(const TCHAR* Property, const FString& Default) const
{
	return ValueToString(ResolveProperty(Property), Default);
}

bool FA2UIBuildContext::GetBool(const TCHAR* Property, bool bDefault) const
{
	return ValueToBool(ResolveProperty(Property), bDefault);
}

double FA2UIBuildContext::GetNumber(const TCHAR* Property, double Default) const
{
	return ValueToNumber(ResolveProperty(Property), Default);
}

float FA2UIBuildContext::GetWeight() const
{
	double Weight = 0.0;
	Component->TryGetNumberField(TEXT("weight"), Weight);
	return static_cast<float>(Weight);
}

FSlateFontInfo FA2UIBuildContext::GetFont(const FSlateFontInfo& Default) const
{
	const FString Typeface = GetString(TEXT("font"));
	const float Size = static_cast<float>(GetNumber(TEXT("fontSize"), Default.Size));
	if (Typeface == TEXT("mono"))
	{
		return FCoreStyle::GetDefaultFontStyle("Mono", Size);
	}
	if (Typeface == TEXT("bold"))
	{
		return FCoreStyle::GetDefaultFontStyle("Bold", Size);
	}
	if (Typeface == TEXT("regular"))
	{
		return FCoreStyle::GetDefaultFontStyle("Regular", Size);
	}

	FSlateFontInfo Font = Default;
	Font.Size = Size;
	return Font;
}

TAttribute<FString> FA2UIBuildContext::StringAttribute(const TCHAR* Property) const
{
	const TSharedPtr<FJsonValue> Raw = Component->TryGetField(Property);
	if (!FA2UIDataModel::IsDynamic(Raw))
	{
		return ValueToString(Raw, FString());
	}

	return TAttribute<FString>::CreateLambda([Model = Model, Raw, ScopePath = ScopePath]()
	{
		return ValueToString(Model->ResolveProperty(Raw, ScopePath), FString());
	});
}

TAttribute<FText> FA2UIBuildContext::TextAttribute(const TCHAR* Property) const
{
	const TSharedPtr<FJsonValue> Raw = Component->TryGetField(Property);
	if (!FA2UIDataModel::IsDynamic(Raw))
	{
		return FText::FromString(ValueToString(Raw, FString()));
	}

	return TAttribute<FText>::CreateLambda([Model = Model, Raw, ScopePath = ScopePath]()
	{
		return FText::FromString(ValueToString(Model->ResolveProperty(Raw, ScopePath), FString()));
	});
}

TAttribute<bool> FA2UIBuildContext::BoolAttribute(const TCHAR* Property, bool bDefault) const
{
	const TSharedPtr<FJsonValue> Raw = Component->TryGetField(Property);
	if (!FA2UIDataModel::IsDynamic(Raw))
	{
		return ValueToBool(Raw, bDefault);
	}

	return TAttribute<bool>::CreateLambda([Model = Model, Raw, ScopePath = ScopePath, bDefault]()
	{
		return ValueToBool(Model->ResolveProperty(Raw, ScopePath), bDefault);
	});
}

TAttribute<double> FA2UIBuildContext::NumberAttribute(const TCHAR* Property, double Default) const
{
	const TSharedPtr<FJsonValue> Raw = Component->TryGetField(Property);
	if (!FA2UIDataModel::IsDynamic(Raw))
	{
		return ValueToNumber(Raw, Default);
	}

	return TAttribute<double>::CreateLambda([Model = Model, Raw, ScopePath = ScopePath, Default]()
	{
		return ValueToNumber(Model->ResolveProperty(Raw, ScopePath), Default);
	});
}

bool FA2UIBuildContext::SetProperty(const TCHAR* Property, const TSharedPtr<FJsonValue>& Value) const
{
	FString Path;
	return FA2UIDataModel::IsBinding(Component->TryGetField(Property), Path) && Surface.SetModelValue(FA2UIDataModel::JoinPath(ScopePath, Path), Value);
}

void FA2UIBuildContext::FireAction(const TCHAR* Property) const
{
	Surface.DispatchAction(Component->TryGetField(Property), ScopePath);
}

TSharedRef<SWidget> FA2UIBuildContext::BuildChild(const FString& ComponentId) const
{
	return Surface.BuildComponent(ComponentId, ScopePath);
}

void FA2UIBuildContext::BuildChildren(const TCHAR* Property, TArray<TSharedRef<SWidget>>& OutChildren) const
{
	const TArray<TSharedPtr<FJsonValue>>* Ids = nullptr;
	if (Component->TryGetArrayField(Property, Ids))
	{
		for (const TSharedPtr<FJsonValue>& Id : *Ids)
		{
			FString ComponentId;
			if (Id.IsValid() && Id->TryGetString(ComponentId))
			{
				OutChildren.Add(BuildChild(ComponentId));
			}
		}
		return;
	}

	const TSharedPtr<FJsonObject>* Template = nullptr;
	if (!Component->TryGetObjectField(Property, Template))
	{
		return;
	}

	FString Path;
	FString ComponentId;
	if (!(*Template)->TryGetStringField(TEXT("path"), Path) || !(*Template)->TryGetStringField(TEXT("componentId"), ComponentId))
	{
		return;
	}

	FString KeyField;
	(*Template)->TryGetStringField(TEXT("key"), KeyField);
	TArray<FString> ItemScopes;
	Surface.RecordTemplate(FA2UIDataModel::JoinPath(ScopePath, Path), KeyField, ItemScopes);
	for (const FString& ItemScope : ItemScopes)
	{
		OutChildren.Add(Surface.BuildTemplateItem(ComponentId, ItemScope));
	}
}

TArray<TSharedRef<FJsonObject>> FA2UIBuildContext::GetChildComponents(const TCHAR* Property) const
{
	TArray<TSharedRef<FJsonObject>> Children;
	const TArray<TSharedPtr<FJsonValue>>* Ids = nullptr;
	if (Component->TryGetArrayField(Property, Ids))
	{
		for (const TSharedPtr<FJsonValue>& Id : *Ids)
		{
			FString ComponentId;
			if (Id.IsValid() && Id->TryGetString(ComponentId))
			{
				const TSharedPtr<FJsonObject> Child = Surface.FindComponent(ComponentId);
				Children.Add(Child.IsValid() ? Child.ToSharedRef() : MakeShared<FJsonObject>());
			}
		}
		return Children;
	}

	const TSharedPtr<FJsonObject>* Template = nullptr;
	FString ComponentId;
	if (Component->TryGetObjectField(Property, Template) && (*Template)->TryGetStringField(TEXT("componentId"), ComponentId))
	{
		FString Path;
		(*Template)->TryGetStringField(TEXT("path"), Path);
		const TSharedPtr<FJsonObject> Child = Surface.FindComponent(ComponentId);
		const int32 Count = Child.IsValid() ? Model->CountArray(FA2UIDataModel::JoinPath(ScopePath, Path)) : 0;
		for (int32 Index = 0; Index < Count; ++Index)
		{
			Children.Add(Child.ToSharedRef());
		}
	}

	return Children;
}

const FSlateBrush* FindIconBrush(const FString& BrushName)
{
	if (BrushName.IsEmpty())
	{
		return nullptr;
	}

	const FName Name(*BrushName);
	if (const FSlateBrush* Brush = FAppStyle::Get().GetOptionalBrush(Name, nullptr, nullptr))
	{
		return Brush;
	}

	const FSlateBrush* Found = nullptr;
	FSlateStyleRegistry::IterateAllStyles([&Found, Name](const ISlateStyle& Style)
	{
		Found = Style.GetOptionalBrush(Name, nullptr, nullptr);
		return Found == nullptr;
	});
	return Found;
}

void FA2UICatalog::Register(FName ComponentType, FA2UIComponentBuilder Builder)
{
	Builders.Add(ComponentType, MoveTemp(Builder));
}

bool FA2UICatalog::Contains(FName ComponentType) const
{
	return Builders.Contains(ComponentType);
}

TSharedRef<SWidget> FA2UICatalog::BuildContent(const FA2UIBuildContext& Context) const
{
	const FString Type = Context.Component->GetStringField(TEXT("component"));
	const FA2UIComponentBuilder* Builder = Builders.Find(FName(*Type));
	return Builder != nullptr
		? (*Builder)(Context)
		: StaticCastSharedRef<SWidget>(SNew(STextBlock)
			.Text(FText::FromString(FString::Printf(TEXT("Unknown component '%s' (%s)"), *Type, *Context.GetId())))
			.ColorAndOpacity(FAppStyle::Get().GetSlateColor("Colors.Warning")));
}

TSharedRef<SWidget> FA2UICatalog::Build(const FA2UIBuildContext& Context) const
{
	const bool bLazy = Context.HasProperty(TEXT("visible")) && Context.GetBool(TEXT("lazy"), false);
	if (!Context.HasProperty(TEXT("visible")) && !Context.HasProperty(TEXT("enabled")))
	{
		return BuildContent(Context);
	}

	const TAttribute<bool> Visible = Context.BoolAttribute(TEXT("visible"), true);
	const EVisibility HiddenVisibility = Context.GetBool(TEXT("keepSpace"), false) ? EVisibility::Hidden : EVisibility::Collapsed;
	const TSharedRef<SBox> Box = SNew(SBox)
		.Visibility_Lambda([Visible, HiddenVisibility]()
		{
			return Visible.Get() ? EVisibility::Visible : HiddenVisibility;
		})
		.IsEnabled(Context.BoolAttribute(TEXT("enabled"), true))
		[
			bLazy ? SNullWidget::NullWidget : BuildContent(Context)
		];
	if (bLazy)
	{
		Context.Surface.RegisterLazy(Box, Visible, Context.Component, Context.ScopePath);
	}
	return Box;
}

} // namespace UE::A2UI
