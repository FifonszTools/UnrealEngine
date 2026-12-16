// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CQTest.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Engine/StaticMesh.h"
#include "MetasoundSource.h"
#include "Sound/SoundAttenuation.h"
#include "Sound/SoundWave.h"
#include "SoundContainer.h"
#include "StandardActions/SubsonicAction_GeneratorSource.h"
#include "StructUtils/PropertyBag.h"
#include "SubsonicBindingMenu.h"
#include "SubsonicBindingUtils.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicParameterBagSchema.h"
#include "SubsonicParameterStore.h"
#include "SubsonicSoundContainer.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"


namespace UE::Subsonic::Editor::Test
{
	namespace BindingMenuTestPrivate
	{
		// No public API authors event-own parameters, so reach the Parameters member by reflection.
		FSubsonicParameterStore& GetEventParameters(Core::FSubsonicEvent& Event)
		{
			const FStructProperty* ParametersProperty = CastField<FStructProperty>(
				Core::FSubsonicEvent::StaticStruct()->FindPropertyByName(Core::FSubsonicEvent::GetParametersPropertyName()));
			check(ParametersProperty != nullptr);
			return *ParametersProperty->ContainerPtrToValuePtr<FSubsonicParameterStore>(&Event);
		}
	} // namespace BindingMenuTestPrivate

	TEST_CLASS_WITH_FLAGS(SubsonicBindingMenuTest, "Audio.Subsonic.Editor",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	{
		TEST_METHOD(ABindingReadsTheEventsParameterBeforeTheCollections)
		{
			using namespace BindingMenu;
			using namespace BindingMenuTestPrivate;

			const FName EventName = "TestEvent";
			const FName OtherEventName = "OtherEvent";
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			Definition.AddEvent(EventName);
			Definition.AddEvent(OtherEventName);
			Core::FSubsonicEvent* Event = Definition.FindMutableEvent({ .Collection = Collection->GetHandle(), .EventName = EventName });
			ASSERT_THAT(IsNotNull(Event));

			// A collection parameter, an event parameter, and a name both define.
			FInstancedPropertyBag& CollectionParameters = Definition.GetMutableParameters().GetParameters();
			CollectionParameters.AddProperty("Shared", EPropertyBagPropertyType::Float);
			CollectionParameters.AddProperty("Both", EPropertyBagPropertyType::Float);
			FInstancedPropertyBag& EventParameters = GetEventParameters(*Event).GetParameters();
			EventParameters.AddProperty("Local", EPropertyBagPropertyType::Float);
			EventParameters.AddProperty("Both", EPropertyBagPropertyType::Float);

			// The event's own parameter hides the collection's of its name, as the runtime binds them.
			ASSERT_THAT(IsTrue(FindParameterLevel(Definition, EventName, "Shared") == EParameterLevel::Collection));
			ASSERT_THAT(IsTrue(FindParameterLevel(Definition, EventName, "Local") == EParameterLevel::Event));
			ASSERT_THAT(IsTrue(FindParameterLevel(Definition, EventName, "Both") == EParameterLevel::Event));
			ASSERT_THAT(IsTrue(FindParameterLevel(Definition, EventName, "Missing") == EParameterLevel::None));

			// So does a binding on a value both can drive, as the menu and the runtime read it.
			const FProperty* VolumeProperty = FSoundContainerPlaybackData::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FSoundContainerPlaybackData, Volume));
			ASSERT_THAT(IsNotNull(VolumeProperty));
			ASSERT_THAT(IsTrue(FindParameterLevel(Definition, EventName, "Both", VolumeProperty) == EParameterLevel::Event));
			ASSERT_THAT(IsTrue(FindParameterLevel(Definition, EventName, "Shared", VolumeProperty) == EParameterLevel::Collection));

			// Another event sees only the collection's.
			ASSERT_THAT(IsTrue(FindParameterLevel(Definition, OtherEventName, "Both") == EParameterLevel::Collection));
			ASSERT_THAT(IsTrue(FindParameterLevel(Definition, OtherEventName, "Local") == EParameterLevel::None));
		}

		TEST_METHOD(AnEventParameterOfAnotherTypeLeavesTheCollectionsToBind)
		{
			using namespace BindingMenu;
			using namespace BindingMenuTestPrivate;

			const FName EventName = "TestEvent";
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			Definition.AddEvent(EventName);
			Core::FSubsonicEvent* Event = Definition.FindMutableEvent({ .Collection = Collection->GetHandle(), .EventName = EventName });
			ASSERT_THAT(IsNotNull(Event));

			// A float field. An event object parameter cannot drive it, so the runtime passes over it to the collection's
			// float parameter of the same name, which the menu offers and the level names.
			const FProperty* VolumeProperty = FSoundContainerPlaybackData::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FSoundContainerPlaybackData, Volume));
			ASSERT_THAT(IsNotNull(VolumeProperty));
			GetEventParameters(*Event).GetParameters().AddProperty("Gain", EPropertyBagPropertyType::Object, UObject::StaticClass());
			ASSERT_THAT(IsFalse(HasCompatibleParameter(Definition, EventName, *VolumeProperty)));
			ASSERT_THAT(IsTrue(FindParameterLevel(Definition, EventName, "Gain", VolumeProperty) == EParameterLevel::None));

			Definition.GetMutableParameters().GetParameters().AddProperty("Gain", EPropertyBagPropertyType::Float);
			ASSERT_THAT(IsTrue(HasCompatibleParameter(Definition, EventName, *VolumeProperty)));
			ASSERT_THAT(IsTrue(FindParameterLevel(Definition, EventName, "Gain", VolumeProperty) == EParameterLevel::Collection));

			// Without a target, the event's own still comes first.
			ASSERT_THAT(IsTrue(FindParameterLevel(Definition, EventName, "Gain") == EParameterLevel::Event));
		}

		TEST_METHOD(AnEntrysWaveIsOfferedOnlyAParameterOfExactlyItsClass)
		{
			using namespace BindingMenu;

			const FName EventName = "TestEvent";
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			Definition.AddEvent(EventName);
			FInstancedPropertyBag& Parameters = Definition.GetMutableParameters().GetParameters();

			// UMetaSoundSource derives from USoundWave, so the type gate admits a MetaSound Source parameter for an entry's
			// wave, but the wave is marked ExactClass and takes exactly a SoundWave, so the menu offers no such parameter.
			const FProperty* WaveProperty = FSoundContainerEntry::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FSoundContainerEntry, SoundWave));
			ASSERT_THAT(IsNotNull(WaveProperty));
			Parameters.AddProperty("Source", EPropertyBagPropertyType::Object, UMetaSoundSource::StaticClass());
			const FProperty* SourceParameter = Parameters.FindPropertyDescByName("Source")->CachedProperty;
			ASSERT_THAT(IsTrue(Core::BindingUtils::ArePropertiesBindingCompatible(SourceParameter, WaveProperty)));
			ASSERT_THAT(IsFalse(CanOfferParameter(*SourceParameter, *WaveProperty)));
			ASSERT_THAT(IsFalse(HasCompatibleParameter(Definition, EventName, *WaveProperty)));

			// A Sound Wave parameter is offered, a soft one as a hard one.
			Parameters.AddProperty("Wave", EPropertyBagPropertyType::SoftObject, USoundWave::StaticClass());
			ASSERT_THAT(IsTrue(HasCompatibleParameter(Definition, EventName, *WaveProperty)));

			// So is the MetaSound Source parameter for Play Source's MetaSound, which no ExactClass marks. The bag struct
			// changed as Wave was added, so its property is read again.
			const FProperty* MetaSoundProperty = FGeneratorSourcePlaySound_MetaSound::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FGeneratorSourcePlaySound_MetaSound, MetaSound));
			ASSERT_THAT(IsNotNull(MetaSoundProperty));
			SourceParameter = Parameters.FindPropertyDescByName("Source")->CachedProperty;
			ASSERT_THAT(IsTrue(CanOfferParameter(*SourceParameter, *MetaSoundProperty)));
			ASSERT_THAT(IsTrue(HasCompatibleParameter(Definition, EventName, *MetaSoundProperty)));
		}

		TEST_METHOD(AnAncestorParameterIsHiddenOnlyByAPublicOneOfItsName)
		{
			using namespace BindingMenu;

			const FName EventName = "TestEvent";
			USubsonicEventCollection* Parent = NewObject<USubsonicEventCollection>(GetTransientPackage());
			USubsonicEventCollection* Child = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Child->GetMutableDefinition();
			Definition.AddEvent(EventName);
			Definition.AddReferencedCollection(TScriptInterface<Core::ISubsonicEventCollectionCore>(Parent));

			// An ancestor's float parameter, public, as a cooked build keeps it, drives a float field.
			const FProperty* VolumeProperty = FSoundContainerPlaybackData::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FSoundContainerPlaybackData, Volume));
			ASSERT_THAT(IsNotNull(VolumeProperty));
			Parent->GetMutableDefinition().GetMutableParameters().GetParameters().AddProperty("Gain", EPropertyBagPropertyType::Float);
			Parent->GetMutableDefinition().GetMutableParameters().SetMemberAccess("Gain", ESubsonicMemberAccess::Public);
			ASSERT_THAT(IsTrue(HasCompatibleParameter(Definition, EventName, *VolumeProperty)));
			ASSERT_THAT(IsTrue(FindParameterLevel(Definition, EventName, "Gain", VolumeProperty) == EParameterLevel::Collection));

			// The collection's own object of its name, private as a new parameter is, is passed over, as a cooked build
			// strips it.
			Definition.GetMutableParameters().GetParameters().AddProperty("Gain", EPropertyBagPropertyType::Object, UObject::StaticClass());
			ASSERT_THAT(IsTrue(HasCompatibleParameter(Definition, EventName, *VolumeProperty)));
			ASSERT_THAT(IsTrue(FindParameterLevel(Definition, EventName, "Gain", VolumeProperty) == EParameterLevel::Collection));

			// Made public, it is the one parameter of the name a cooked build keeps, and it cannot drive the field, so
			// nothing is left to bind.
			Definition.GetMutableParameters().SetMemberAccess("Gain", ESubsonicMemberAccess::Public);
			ASSERT_THAT(IsFalse(HasCompatibleParameter(Definition, EventName, *VolumeProperty)));
			ASSERT_THAT(IsTrue(FindParameterLevel(Definition, EventName, "Gain", VolumeProperty) == EParameterLevel::None));
		}

		TEST_METHOD(TheParameterTypesOfferOnlyWhatABindingTakes)
		{
			// Of the structs, the sound container alone, under the parent node that lets the tree expand to it. Vector, Rotator
			// and Transform, which the type tree lists at its top level, no binding takes.
			FEdGraphPinType StructNode;
			StructNode.PinCategory = UEdGraphSchema_K2::PC_Struct;
			ASSERT_THAT(IsTrue(USubsonicParameterBagSchema::IsPinTypeAccepted(StructNode, false)));

			FEdGraphPinType SoundContainerType = StructNode;
			SoundContainerType.PinSubCategoryObject = FSoundContainer::StaticStruct();
			ASSERT_THAT(IsTrue(USubsonicParameterBagSchema::IsPinTypeAccepted(SoundContainerType, true)));

			for (UScriptStruct* TopLevelStruct : { TBaseStructure<FVector>::Get(), TBaseStructure<FRotator>::Get(), TBaseStructure<FTransform>::Get() })
			{
				FEdGraphPinType TopLevelType = StructNode;
				TopLevelType.PinSubCategoryObject = TopLevelStruct;
				ASSERT_THAT(IsFalse(USubsonicParameterBagSchema::IsPinTypeAccepted(TopLevelType, false)));
			}

			// A value as one or an array, an object as a set too, and the sound container as one value only.
			const USubsonicParameterBagSchema* Schema = GetDefault<USubsonicParameterBagSchema>();
			const TWeakPtr<const FEdGraphSchemaAction> NoAction;
			FEdGraphPinType FloatType;
			FloatType.PinCategory = UEdGraphSchema_K2::PC_Real;
			FEdGraphPinType ObjectType;
			ObjectType.PinCategory = UEdGraphSchema_K2::PC_Object;
			ASSERT_THAT(IsTrue(Schema->SupportsPinTypeContainer(NoAction, FloatType, EPinContainerType::None)));
			ASSERT_THAT(IsTrue(Schema->SupportsPinTypeContainer(NoAction, FloatType, EPinContainerType::Array)));
			ASSERT_THAT(IsFalse(Schema->SupportsPinTypeContainer(NoAction, FloatType, EPinContainerType::Set)));
			ASSERT_THAT(IsFalse(Schema->SupportsPinTypeContainer(NoAction, FloatType, EPinContainerType::Map)));
			ASSERT_THAT(IsTrue(Schema->SupportsPinTypeContainer(NoAction, ObjectType, EPinContainerType::Set)));
			ASSERT_THAT(IsTrue(Schema->SupportsPinTypeContainer(NoAction, SoundContainerType, EPinContainerType::None)));
			ASSERT_THAT(IsFalse(Schema->SupportsPinTypeContainer(NoAction, SoundContainerType, EPinContainerType::Array)));
			ASSERT_THAT(IsFalse(Schema->SupportsPinTypeContainer(NoAction, SoundContainerType, EPinContainerType::Set)));
		}

		TEST_METHOD(TheParameterTypesOfferAnObjectClassAnInstancedModifierHolds)
		{
			// Play Sound holds its attenuation in one of its modifiers, an instanced UStruct, which the object types follow into
			// as they do an action's own members, so a parameter can drive it. A class no binding takes is not offered.
			FEdGraphPinType ObjectType;
			ObjectType.PinCategory = UEdGraphSchema_K2::AllObjectTypes;
			ObjectType.PinSubCategoryObject = USoundAttenuation::StaticClass();
			ASSERT_THAT(IsTrue(USubsonicParameterBagSchema::IsPinTypeAccepted(ObjectType, true)));

			ObjectType.PinSubCategoryObject = UStaticMesh::StaticClass();
			ASSERT_THAT(IsFalse(USubsonicParameterBagSchema::IsPinTypeAccepted(ObjectType, true)));
		}
	};
} // namespace UE::Subsonic::Editor::Test
