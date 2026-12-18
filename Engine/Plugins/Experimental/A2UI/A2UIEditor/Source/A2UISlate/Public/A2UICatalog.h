// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Fonts/SlateFontInfo.h"
#include "Internationalization/Text.h"
#include "Misc/Attribute.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class FJsonObject;
class FJsonValue;
class FReply;
class SWidget;
struct FSlateBrush;

namespace UE::A2UI
{

class FA2UIDataModel;
class SA2UISurface;

/**
 * What a component builder gets: the component's JSON, the scope its relative paths resolve in, the model and the
 * surface being built. The Get* helpers read a property once; the *Attribute helpers return a live Slate attribute
 * for a dynamic property and a constant for a literal. Reads made through a context while the surface builds are
 * recorded, so the surface knows which data each unit depends on.
 */
struct A2UISLATE_API FA2UIBuildContext
{
	TSharedRef<FJsonObject> Component;
	FString ScopePath;
	TSharedRef<FA2UIDataModel> Model;
	SA2UISurface& Surface;

	FString GetId() const;
	bool HasProperty(const TCHAR* Property) const;
	TSharedPtr<FJsonValue> ResolveProperty(const TCHAR* Property) const;
	FString GetString(const TCHAR* Property, const FString& Default = FString()) const;
	bool GetBool(const TCHAR* Property, bool bDefault) const;
	double GetNumber(const TCHAR* Property, double Default) const;
	/** The component's weight inside a Row or Column; 0 when it has none. */
	float GetWeight() const;
	/** Default with the component's font and fontSize applied: mono, bold or regular, and a size in points. */
	FSlateFontInfo GetFont(const FSlateFontInfo& Default) const;

	TAttribute<FText> TextAttribute(const TCHAR* Property) const;
	TAttribute<FString> StringAttribute(const TCHAR* Property) const;
	TAttribute<bool> BoolAttribute(const TCHAR* Property, bool bDefault = false) const;
	TAttribute<double> NumberAttribute(const TCHAR* Property, double Default = 0.0) const;

	/** Writes through a two-way binding: false when the property is not a binding or its parent path is missing. */
	bool SetProperty(const TCHAR* Property, const TSharedPtr<FJsonValue>& Value) const;
	/** Dispatches the action the property holds, its context resolved in this scope. */
	void FireAction(const TCHAR* Property) const;

	TSharedRef<SWidget> BuildChild(const FString& ComponentId) const;
	/** Builds a children property: an id list, or a template {path, componentId, key} iterated over an array. */
	void BuildChildren(const TCHAR* Property, TArray<TSharedRef<SWidget>>& OutChildren) const;
	/** The child components a children property names, one entry per built child, without building them; an unknown id yields an empty object, so the entries line up with BuildChildren's widgets. */
	TArray<TSharedRef<FJsonObject>> GetChildComponents(const TCHAR* Property) const;
};

using FA2UIComponentBuilder = TFunction<TSharedRef<SWidget>(const FA2UIBuildContext&)>;

/** A resolved value as text: strings as is, numbers and booleans spelled, anything else Default. */
A2UISLATE_API FString ValueToString(const TSharedPtr<FJsonValue>& Value, const FString& Default);

/** A resolved value as a boolean: booleans as is, the strings "true" and "false", anything else bDefault. */
A2UISLATE_API bool ValueToBool(const TSharedPtr<FJsonValue>& Value, bool bDefault);

/** A brush by name from the app style, then from every registered style; null when none has it. */
A2UISLATE_API const FSlateBrush* FindIconBrush(const FString& BrushName);

/** What a click does for a Button and its kin: applies the component's set entries, then fires its action. */
A2UISLATE_API FReply RunClickAction(const FA2UIBuildContext& Context);

/** The component types a surface can draw, by name. */
class A2UISLATE_API FA2UICatalog
{
public:
	void Register(FName ComponentType, FA2UIComponentBuilder Builder);

	bool Contains(FName ComponentType) const;

	/** Builds a component with its visible, enabled, keepSpace and lazy handling; an unknown type draws a warning. */
	TSharedRef<SWidget> Build(const FA2UIBuildContext& Context) const;

	/** Builds the component itself, without the visible and enabled wrapper. */
	TSharedRef<SWidget> BuildContent(const FA2UIBuildContext& Context) const;

	/** Row, Column, Text, List, Card, Divider, Box, Collapsible, Switch, Button, Image, Menu, Shortcut, CodeText, TextField, CheckBox, Slider, ChoicePicker, SearchPicker, ColorPicker, Tabs, Modal, MenuBar, ToolBar, and NumberField, ErrorText, ReorderableList, Table, Tree. */
	static void RegisterBasicComponents(FA2UICatalog& Catalog);

private:
	TMap<FName, FA2UIComponentBuilder> Builders;
};

} // namespace UE::A2UI
