// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Misc/Attribute.h"
#include "StructUtils/PropertyBag.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class FProperty;
class SWidget;
class UScriptStruct;

namespace UE::Subsonic::Core
{
	struct FSubsonicEventActionBase;
	struct FSubsonicEventCollectionDefinition;
} // namespace UE::Subsonic::Core

namespace UE::Subsonic::Editor
{
	/**
	 * The menu that binds one action property to a parameter, shared by the Inspector's binding button (see
	 * FSubsonicPropertyBindingExtension) and the binding buttons on action cards. It lists each parameter name the action's
	 * event can see that a binding on the property can read, as a cooked build reads them (see
	 * BindingUtils::FindBindingSource), but a parameter of a subclass for a property marked ExactClass (see
	 * CanOfferParameter), in two sections: Event Parameters, the names a binding reads from the event's own parameters,
	 * then Collection Parameters, those it reads from the collection's or an ancestor's. A name the event's own parameter
	 * holds, and can drive the property with, shows under Event alone. Each entry is tinted by its type and says
	 * where it is defined, and Remove Binding follows while a parameter is bound. The caller owns the edit: the menu only
	 * reports the pick.
	 */
	namespace BindingMenu
	{
		struct FMenuArgs
		{
			// The collection whose parameters the menu offers, with its ancestors' and those of its event EventName.
			const Core::FSubsonicEventCollectionDefinition* Collection = nullptr;
			FName EventName;

			// The property the binding drives, which decides the parameters offered (see
			// BindingUtils::ArePropertiesBindingCompatible).
			const FProperty* TargetProperty = nullptr;

			// The parameter bound now, or None.
			TFunction<FName()> GetCurrentBinding;

			// Called, once the menu has closed, with a parameter other than the bound one.
			TFunction<void(FName)> OnBind;

			// Called by Remove Binding.
			TFunction<void()> OnUnbind;

			// Selects where a parameter is defined: EventName for an event parameter, None for a collection one. Unset, an
			// entry names its source as plain text rather than a link.
			TFunction<void(FName)> OnNavigate;
		};

		// Whether the menu would offer a parameter for TargetProperty: one visible to EventName that can drive it, as the
		// runtime reads it, and that CanOfferParameter offers. Cheap enough for a binding button to ask as it draws, so the
		// button follows parameters as they are added and removed.
		bool HasCompatibleParameter(const Core::FSubsonicEventCollectionDefinition& CollectionDef, FName EventName, const FProperty& TargetProperty);

		// Whether the menu offers the parameter whose property is Parameter, which can drive TargetProperty (see
		// BindingUtils::FindBindingSource), for TargetProperty. If TargetProperty is marked ExactClass, as
		// FSoundContainerEntry::SoundWave is, then it offers only a parameter of exactly TargetProperty's class, since a
		// parameter of a subclass, such as a MetaSoundSource for a SoundWave, holds only objects the property refuses.
		bool CanOfferParameter(const FProperty& Parameter, const FProperty& TargetProperty);

		// Where a binding on an action of the event EventName reads the parameter ParameterName from, as the runtime binds it
		// (see FSubsonicEventCollectionDefinition::BindAllParameters): the event's own parameter when the event defines one,
		// else the collection's, its own or an ancestor's.
		enum class EParameterLevel : uint8
		{
			// Neither the event nor the collection defines the parameter.
			None,
			Event,
			Collection
		};

		// With TargetProperty, the level of the parameter a binding on it reads (see BindingUtils::FindBindingSource), so an
		// event parameter of another type leaves the collection's to bind. Without one, by name alone: the event's own
		// before the collection's.
		EParameterLevel FindParameterLevel(const Core::FSubsonicEventCollectionDefinition& CollectionDef, FName EventName, FName ParameterName, const FProperty* TargetProperty = nullptr);

		TSharedRef<SWidget> MakeMenu(const FMenuArgs& Args);

		// The face of a binding button that opens the menu: the face of a lane's wave binding button, the action row's container
		// binding button and an Inspector row's binding button. It is the chain icon (see GetBindButtonIcon), 16 units across,
		// on the lanes' binding button shape (see FWaveformLaneStyle::BindButtonBrush). If IsBound returns true, then the face
		// is the linked chain in BoundIconColor on BoundColor, else the broken chain in the text color on a clear background,
		// since the buttons beside it have no background either.
		TSharedRef<SWidget> MakeButtonFace(TAttribute<bool> IsBound);

		// Copies into each value Action, an ActionStruct of the event EventName, binds the value of the parameter its
		// binding reads, outermost first (see BindingUtils::SeedBindings), as BindAllParameters does for the collection, so
		// a value just bound holds its parameter's value and a value inside it keeps its own binding's.
		void SeedBoundValues(const Core::FSubsonicEventCollectionDefinition& CollectionDef, FName EventName, Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct);
	} // namespace BindingMenu
} // namespace UE::Subsonic::Editor
