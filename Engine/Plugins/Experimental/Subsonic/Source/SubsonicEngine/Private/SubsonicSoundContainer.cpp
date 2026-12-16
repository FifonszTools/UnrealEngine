// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubsonicSoundContainer.h"

#include "Algo/AllOf.h"
#include "Algo/IndexOf.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/DataValidation.h"
#include "Misc/StringBuilder.h"
#include "Sound/SoundWave.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "SubsonicBindingUtils.h"
#include "SubsonicBuiltInParameters.h"
#include "SubsonicEventCollection.h"
#include "SubsonicGeneratorSourceParameterStore.h"
#include "SubsonicValidation.h"
#include "Templates/Tuple.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/TopLevelAssetPath.h"
#include "UObject/UnrealType.h"

namespace UE::Subsonic
{
	namespace SoundContainerPrivate
	{
		// Each registered consumer by its action type's path (see SoundContainer::RegisterConsumer), which a type Live Coding
		// reinstances keeps. Game thread only.
		TMap<FTopLevelAssetPath, FSoundContainerConsumer>& GetConsumers()
		{
			static TMap<FTopLevelAssetPath, FSoundContainerConsumer> Consumers;
			return Consumers;
		}
	} // namespace SoundContainerPrivate

	namespace SoundContainerPrivate
	{
		// The levels in the order their fields come.
		constexpr SoundContainer::ELevels LevelsInOrder[] =
		{
			SoundContainer::ELevels::Volume,
			SoundContainer::ELevels::PitchShift,
			SoundContainer::ELevels::LowpassCutoff,
			SoundContainer::ELevels::HighpassCutoff
		};

		// The name of a level's field, which the shared values and an entry's share.
		FName GetLevelFieldName(const SoundContainer::ELevels Level)
		{
			using SoundContainer::ELevels;
			switch (Level)
			{
				case ELevels::Volume:
					return GET_MEMBER_NAME_CHECKED(FSoundContainerPlaybackData, Volume);
				case ELevels::PitchShift:
					return GET_MEMBER_NAME_CHECKED(FSoundContainerPlaybackData, PitchShift);
				case ELevels::LowpassCutoff:
					return GET_MEMBER_NAME_CHECKED(FSoundContainerPlaybackData, LowpassCutoff);
				case ELevels::HighpassCutoff:
					return GET_MEMBER_NAME_CHECKED(FSoundContainerPlaybackData, HighpassCutoff);
				default:
					return NAME_None;
			}
		}

		// A level's value and its random offset, in the shared values or an entry's.
		struct FLevelFields
		{
			float* Value = nullptr;
			float* RandomOffset = nullptr;
		};

		template <typename DataType>
		FLevelFields GetLevelFields(DataType& Values, const SoundContainer::ELevels Level)
		{
			using SoundContainer::ELevels;
			switch (Level)
			{
				case ELevels::Volume:
					return { &Values.Volume, &Values.VolumeRandomOffset };
				case ELevels::PitchShift:
					return { &Values.PitchShift, &Values.PitchShiftRandomOffset };
				case ELevels::LowpassCutoff:
					return { &Values.LowpassCutoff, &Values.LowpassCutoffRandomOffset };
				case ELevels::HighpassCutoff:
					return { &Values.HighpassCutoff, &Values.HighpassCutoffRandomOffset };
				default:
					return { };
			}
		}

		// Sets Values' level to Value, adding the level to InOutMoved if that moves it.
		template <typename DataType>
		void SetLevel(DataType& Values, const SoundContainer::ELevels Level, const float Value, SoundContainer::ELevels& InOutMoved)
		{
			const FLevelFields Fields = GetLevelFields(Values, Level);
			if (Fields.Value && *Fields.Value != Value)
			{
				*Fields.Value = Value;
				InOutMoved |= Level;
			}
		}

		// Copies a level's random offset from From to To, and its value too if bCopyValue, adding the level to InOutMoved if
		// that moves either, as a binding that supplies what holds them can. If a nearer binding sets the value, then the
		// offset still comes from the holder, since an offset takes no binding of its own.
		template <typename DataType>
		void CopyLevel(DataType& To, const DataType& From, const SoundContainer::ELevels Level, const bool bCopyValue, SoundContainer::ELevels& InOutMoved)
		{
			const FLevelFields ToFields = GetLevelFields(To, Level);
			const FLevelFields FromFields = GetLevelFields(const_cast<DataType&>(From), Level);
			if (!ToFields.Value || !FromFields.Value)
			{
				return;
			}

			const bool bValueMoves = bCopyValue && *ToFields.Value != *FromFields.Value;
			if (bValueMoves || *ToFields.RandomOffset != *FromFields.RandomOffset)
			{
				if (bCopyValue)
				{
					*ToFields.Value = *FromFields.Value;
				}
				*ToFields.RandomOffset = *FromFields.RandomOffset;
				InOutMoved |= Level;
			}
		}

		// How near a binding of each holder sits to a level it sets, nearest lowest: the level itself, then the values holding
		// it, an entry, the entries and the container.
		int32 GetHolderRank(const SoundContainer::FBoundLevels::EHolder Holder)
		{
			using EHolder = SoundContainer::FBoundLevels::EHolder;
			switch (Holder)
			{
				case EHolder::Level:
					return 0;
				case EHolder::SharedValues:
				case EHolder::EntryValues:
					return 1;
				case EHolder::Entry:
					return 2;
				case EHolder::Entries:
					return 3;
				case EHolder::Container:
					return 4;
				default:
					return MAX_int32;
			}
		}

		// Whether a binding of Action on one of Candidates, each a path and its holder's rank, sits nearer than the holder Bound.
		bool HasNearerBinding(const Core::FSubsonicEventActionBase& Action, const SoundContainer::FBoundLevels& Bound, TConstArrayView<TPair<int32, FName>> Candidates)
		{
			const int32 BoundRank = GetHolderRank(Bound.Holder);
			for (const TPair<int32, FName>& Candidate : Candidates)
			{
				if (Candidate.Key < BoundRank && !Action.GetBoundParameterForProperty(Candidate.Value).IsNone())
				{
					return true;
				}
			}
			return false;
		}

		// Whether a binding of Action nearer the level than the holder Bound sets it instead: one on the level, or on a holder of it
		// inside Bound. The level is the shared values' for an EntryIndex of INDEX_NONE, and entry EntryIndex's otherwise.
		bool IsLevelBoundNearer(const Core::FSubsonicEventActionBase& Action, const FName ContainerPath, const SoundContainer::FBoundLevels& Bound, const SoundContainer::ELevels Level, const int32 EntryIndex)
		{
			const FName LevelName = GetLevelFieldName(Level);
			if (EntryIndex == INDEX_NONE)
			{
				const FName Values = Core::BindingUtils::MakePathName({ ContainerPath, GET_MEMBER_NAME_CHECKED(FSoundContainer, ContainerData) });
				const TPair<int32, FName> Candidates[] = { { 0, Core::BindingUtils::MakePathName({ Values, LevelName }) }, { 1, Values } };
				return HasNearerBinding(Action, Bound, Candidates);
			}

			const FName Entry = SoundContainer::MakeEntryPropertyPath(ContainerPath, EntryIndex);
			const FName Values = Core::BindingUtils::MakePathName({ Entry, GET_MEMBER_NAME_CHECKED(FSoundContainerEntry, EntryData) });
			const TPair<int32, FName> Candidates[] =
			{
				{ 0, Core::BindingUtils::MakePathName({ Values, LevelName }) },
				{ 1, Values },
				{ 2, Entry },
				{ 3, Core::BindingUtils::MakePathName({ ContainerPath, GET_MEMBER_NAME_CHECKED(FSoundContainer, SoundData) }) }
			};
			return HasNearerBinding(Action, Bound, Candidates);
		}

		// Whether a binding of Action nearer the wave of entry EntryIndex than the holder Bound supplies the wave instead.
		bool IsWaveBoundNearer(const Core::FSubsonicEventActionBase& Action, const FName ContainerPath, const SoundContainer::FBoundLevels& Bound, const int32 EntryIndex)
		{
			const TPair<int32, FName> Candidates[] =
			{
				{ 0, SoundContainer::MakeWavePropertyPath(ContainerPath, EntryIndex) },
				{ 2, SoundContainer::MakeEntryPropertyPath(ContainerPath, EntryIndex) },
				{ 3, Core::BindingUtils::MakePathName({ ContainerPath, GET_MEMBER_NAME_CHECKED(FSoundContainer, SoundData) }) }
			};
			return HasNearerBinding(Action, Bound, Candidates);
		}

		// The value Context now reads for a level through the parameter its binding names, or unset when none drives it.
		TOptional<float> ReadLevel(const Core::FExecutorContext& Context, const FName ParameterName, const bool bShared, const SoundContainer::ELevels Level)
		{
			// The level fields, the shared values' and then an entry's, found once.
			static const TArray<const FProperty*> LevelProperties = []()
			{
				TArray<const FProperty*> Properties;
				for (const UScriptStruct* DataStruct : { FSoundContainerPlaybackData::StaticStruct(), FSoundContainerEntryPlaybackData::StaticStruct() })
				{
					for (const SoundContainer::ELevels OrderedLevel : LevelsInOrder)
					{
						Properties.Add(DataStruct->FindPropertyByName(GetLevelFieldName(OrderedLevel)));
					}
				}
				return Properties;
			}();

			const int32 LevelIndex = Algo::IndexOf(LevelsInOrder, Level);
			const FProperty* Property = LevelIndex != INDEX_NONE ? LevelProperties[(bShared ? 0 : UE_ARRAY_COUNT(LevelsInOrder)) + LevelIndex] : nullptr;
			float Value = 0.0f;
			if (Property && Core::BindingUtils::CopyBoundParameter(Context, ParameterName, *Property, &Value))
			{
				return Value;
			}
			return { };
		}
	} // namespace SoundContainerPrivate

	namespace SoundContainer
	{
		bool FBoundLevels::SetsShared() const
		{
			return (Holder == EHolder::Level && bShared) || Holder == EHolder::SharedValues || Holder == EHolder::Container;
		}

		bool FBoundLevels::SetsEntry(const int32 Index) const
		{
			switch (Holder)
			{
				case EHolder::Level:
					return !bShared && EntryIndex == Index;
				case EHolder::EntryValues:
				case EHolder::Entry:
					return EntryIndex == Index;
				case EHolder::Entries:
				case EHolder::Container:
					return true;
				default:
					return false;
			}
		}

		FBoundLevels FindBoundLevels(const FName ContainerPath, const FName Path)
		{
			using EHolder = FBoundLevels::EHolder;

			TStringBuilder<256> PathString;
			Path.ToString(PathString);
			TStringBuilder<128> ContainerString;
			ContainerPath.ToString(ContainerString);

			// Names compare as FNames do, without case.
			FStringView Rest(PathString);
			if (!Rest.StartsWith(FStringView(ContainerString), ESearchCase::IgnoreCase))
			{
				return { };
			}

			Rest.RightChopInline(ContainerString.Len());
			if (Rest.IsEmpty())
			{
				return { .Holder = EHolder::Container, .Levels = ELevels::All };
			}

			if (!Rest.StartsWith(TEXT('.')))
			{
				return { };
			}
			Rest.RightChopInline(1);

			// Splits off View's first segment, leaving the rest past its dot in View.
			const auto PopSegment = [](FStringView& View)
			{
				int32 DotIndex = INDEX_NONE;
				const FStringView Segment = View.FindChar(TEXT('.'), DotIndex) ? View.Left(DotIndex) : View;
				View = DotIndex != INDEX_NONE ? View.RightChop(DotIndex + 1) : FStringView();
				return Segment;
			};

			// The level a field is, the shared values and an entry's naming theirs alike.
			const auto FindLevel = [](const FStringView Field)
			{
				for (const ELevels Level : SoundContainerPrivate::LevelsInOrder)
				{
					TStringBuilder<32> LevelName;
					SoundContainerPrivate::GetLevelFieldName(Level).ToString(LevelName);
					if (Field.Equals(FStringView(LevelName), ESearchCase::IgnoreCase))
					{
						return Level;
					}
				}
				return ELevels::None;
			};

			static const FString ContainerDataName = GET_MEMBER_NAME_CHECKED(FSoundContainer, ContainerData).ToString();
			static const FString SoundDataName = GET_MEMBER_NAME_CHECKED(FSoundContainer, SoundData).ToString();
			static const FString EntryDataName = GET_MEMBER_NAME_CHECKED(FSoundContainerEntry, EntryData).ToString();

			const FStringView Segment = PopSegment(Rest);
			if (Segment.Equals(ContainerDataName, ESearchCase::IgnoreCase))
			{
				if (Rest.IsEmpty())
				{
					return { .Holder = EHolder::SharedValues, .Levels = ELevels::All };
				}
				const ELevels Level = FindLevel(Rest);
				return Level != ELevels::None ? FBoundLevels{ .Holder = EHolder::Level, .Levels = Level, .bShared = true } : FBoundLevels();
			}

			// The entries, "SoundData", or one of them, "SoundData[2]".
			if (!Segment.StartsWith(SoundDataName, ESearchCase::IgnoreCase))
			{
				return { };
			}
			const FStringView Index = Segment.RightChop(SoundDataName.Len());
			if (Index.IsEmpty())
			{
				return Rest.IsEmpty() ? FBoundLevels{ .Holder = EHolder::Entries, .Levels = ELevels::All } : FBoundLevels();
			}

			if (Index.Len() < 3 || !Index.StartsWith(TEXT('[')) || !Index.EndsWith(TEXT(']')))
			{
				return { };
			}
			int32 EntryIndex = 0;
			for (const TCHAR Digit : Index.Mid(1, Index.Len() - 2))
			{
				if (!FChar::IsDigit(Digit))
				{
					return { };
				}
				EntryIndex = EntryIndex * 10 + (Digit - TEXT('0'));
			}

			if (Rest.IsEmpty())
			{
				return { .Holder = EHolder::Entry, .Levels = ELevels::All, .EntryIndex = EntryIndex };
			}
			if (!PopSegment(Rest).Equals(EntryDataName, ESearchCase::IgnoreCase))
			{
				return { };
			}
			if (Rest.IsEmpty())
			{
				return { .Holder = EHolder::EntryValues, .Levels = ELevels::All, .EntryIndex = EntryIndex };
			}
			const ELevels Level = FindLevel(Rest);
			return Level != ELevels::None ? FBoundLevels{ .Holder = EHolder::Level, .Levels = Level, .EntryIndex = EntryIndex } : FBoundLevels();
		}

		uint32 FLiveValueKey::Pack() const
		{
			// The value in the top four bits, then the holder, the levels, whether a level is shared, and the entry index plus one
			// in the low 19 bits, zero for none.
			constexpr uint32 MaxEntryIndex = (1u << 19) - 2u;
			const uint32 EntryBits = Levels.EntryIndex >= 0 ? FMath::Min(static_cast<uint32>(Levels.EntryIndex), MaxEntryIndex) + 1u : 0u;
			return (static_cast<uint32>(Value) << 28)
				| (static_cast<uint32>(Levels.Holder) << 24)
				| (static_cast<uint32>(Levels.Levels) << 20)
				| (Levels.bShared ? 1u << 19 : 0u)
				| EntryBits;
		}

		FLiveValueKey FLiveValueKey::Unpack(const uint32 Key)
		{
			FLiveValueKey Unpacked;
			Unpacked.Value = static_cast<EValue>(Key >> 28);
			Unpacked.Levels.Holder = static_cast<FBoundLevels::EHolder>((Key >> 24) & 0xFu);
			Unpacked.Levels.Levels = static_cast<ELevels>((Key >> 20) & 0xFu);
			Unpacked.Levels.bShared = (Key & (1u << 19)) != 0;
			const uint32 EntryBits = Key & ((1u << 19) - 1u);
			Unpacked.Levels.EntryIndex = EntryBits != 0 ? static_cast<int32>(EntryBits) - 1 : INDEX_NONE;
			return Unpacked;
		}

		bool IsInParameterStore(const FName StorePath, const FName Path)
		{
			TStringBuilder<256> PathString;
			Path.ToString(PathString);
			TStringBuilder<128> StoreString;
			StorePath.ToString(StoreString);

			const FStringView PathView(PathString);
			return PathView.StartsWith(FStringView(StoreString), ESearchCase::IgnoreCase)
				&& (PathView.Len() == StoreString.Len() || PathView[StoreString.Len()] == TEXT('.'));
		}

		void KeepChangedParameters(const Core::FSubsonicEventActionBase& Action, FGeneratorSourceParameterStore& Store, const FName StorePath, TConstArrayView<Core::FObservedBindingChange> Changes)
		{
			// A binding on the store, "Context.SourceParameters", or on its bag, "Context.SourceParameters.Parameters", sets every
			// parameter, and one on a parameter, "Context.SourceParameters.Parameters.Frequency", or inside one, sets it.
			const FName BagPath = Core::BindingUtils::MakePathName({ StorePath, GET_MEMBER_NAME_CHECKED(FGeneratorSourceParameterStore, Parameters) });
			TStringBuilder<128> BagString;
			BagPath.ToString(BagString);
			TStringBuilder<128> StoreString;
			StorePath.ToString(StoreString);

			bool bSetsEvery = false;
			TArray<FName, TInlineAllocator<8>> KeptNames;
			for (const Core::FObservedBindingChange& Change : Changes)
			{
				TStringBuilder<256> PathString;
				Change.PropertyPath.ToString(PathString);
				const FStringView PathView(PathString);
				if (PathView.Equals(FStringView(StoreString), ESearchCase::IgnoreCase) || PathView.Equals(FStringView(BagString), ESearchCase::IgnoreCase))
				{
					bSetsEvery = true;
					continue;
				}

				if (!PathView.StartsWith(FStringView(BagString), ESearchCase::IgnoreCase) || PathView.Len() <= BagString.Len() || PathView[BagString.Len()] != TEXT('.'))
				{
					continue;
				}

				// The parameter's name ends at the next dot or bracket, past which a binding sets a value inside it.
				FStringView Name = PathView.RightChop(BagString.Len() + 1);
				int32 EndIndex = INDEX_NONE;
				if (Name.FindChar(TEXT('.'), EndIndex))
				{
					Name.LeftInline(EndIndex);
				}
				if (Name.FindChar(TEXT('['), EndIndex))
				{
					Name.LeftInline(EndIndex);
				}
				KeptNames.AddUnique(FName(Name));
			}

			// A binding on the store or its bag sets each parameter that has no binding of its own, which sets it instead.
			TArray<FName, TInlineAllocator<8>> RemovedNames;
			if (const UPropertyBag* BagStruct = Store.GetConstParameters().GetPropertyBagStruct())
			{
				for (const FPropertyBagPropertyDesc& Desc : BagStruct->GetPropertyDescs())
				{
					const bool bIsKept = KeptNames.Contains(Desc.Name)
						|| (bSetsEvery && Action.GetBoundParameterForProperty(Core::BindingUtils::MakePathName({ BagPath, Desc.Name })).IsNone());
					if (!bIsKept)
					{
						RemovedNames.Add(Desc.Name);
					}
				}
			}

			if (!RemovedNames.IsEmpty())
			{
				Store.Parameters.RemovePropertiesByName(RemovedNames);
			}
		}

		FGeneratorLevels FGeneratorLevels::Make(const FSoundContainerPlay& Play, const ELevels SharedLevels, const ELevels EntryLevels)
		{
			const FSoundContainerPlaybackData Shared = UE::SoundContainer::ApplyRandomDeltas(Play.Shared, Play.SharedDeltas);
			const FSoundContainerEntryPlaybackData Entry = UE::SoundContainer::ApplyRandomDeltas(Play.Entry, Play.EntryDeltas);
			return FGeneratorLevels
			{
				.SharedLevels = SharedLevels,
				.EntryLevels = Play.bStacksEntryLevels ? EntryLevels : ELevels::None,
				.Volume = Shared.Volume,
				.PitchShift = Shared.PitchShift,
				.LowpassCutoff = Shared.LowpassCutoff,
				.HighpassCutoff = Shared.HighpassCutoff,
				.EntryVolume = Entry.Volume,
				.EntryPitchShift = Entry.PitchShift,
				.EntryLowpassCutoff = Entry.LowpassCutoff,
				.EntryHighpassCutoff = Entry.HighpassCutoff
			};
		}

		FPlayLevelUpdater::FPlayLevelUpdater(const Core::FSubsonicEventActionBase& InAction, const FName InContainerPath, const Core::FExecutorContext& InContext, TFunction<FSoundContainer()> InResolveSounds)
			: Action(InAction)
			, ContainerPath(InContainerPath)
			, Context(InContext)
			, ResolveSounds(MoveTemp(InResolveSounds))
		{
		}

		FPlayLevelUpdater::~FPlayLevelUpdater() = default;

		void FPlayLevelUpdater::Add(const Core::FObservedBindingChange& Change, const FBoundLevels& Levels)
		{
			if (Levels.Holder != FBoundLevels::EHolder::None)
			{
				Changes.Add(FChange{ .ParameterName = Change.ParameterName, .Levels = Levels });
			}
		}

		const FSoundContainer& FPlayLevelUpdater::GetSounds()
		{
			if (!Sounds.IsValid())
			{
				Sounds = MakeUnique<FSoundContainer>(ResolveSounds());
			}
			return *Sounds;
		}

		void FPlayLevelUpdater::Update(FSoundContainerPlay& Play, const USoundBase& Wave, ELevels& OutShared, ELevels& OutEntry)
		{
			using namespace SoundContainerPrivate;
			using EHolder = FBoundLevels::EHolder;

			for (FChange& Change : Changes)
			{
				const FBoundLevels& Bound = Change.Levels;

				// A binding on a level reads its parameter, once for every play, and moves another entry's level not at all.
				if (Bound.Holder == EHolder::Level)
				{
					if (!Bound.bShared && Bound.EntryIndex != Play.EntryIndex)
					{
						continue;
					}

					if (!Change.bHasRead)
					{
						Change.Value = ReadLevel(Context, Change.ParameterName, Bound.bShared, Bound.Levels);
						Change.bHasRead = true;
					}

					if (Change.Value.IsSet())
					{
						if (Bound.bShared)
						{
							SetLevel(Play.Shared, Bound.Levels, Change.Value.GetValue(), OutShared);
						}
						else
						{
							SetLevel(Play.Entry, Bound.Levels, Change.Value.GetValue(), OutEntry);
						}
					}
					continue;
				}

				// A holder supplies each level no binding nearer the level sets, and each level's random offset.
				if (Bound.SetsShared())
				{
					if (const FSoundContainerPlaybackData* Resolved = GetSounds().ContainerData.GetPtr<FSoundContainerPlaybackData>())
					{
						for (const ELevels Level : LevelsInOrder)
						{
							const bool bValueBoundNearer = IsLevelBoundNearer(Action, ContainerPath, Bound, Level, INDEX_NONE);
							CopyLevel(Play.Shared, *Resolved, Level, !bValueBoundNearer, OutShared);
						}
					}
				}

				if (Bound.SetsEntry(Play.EntryIndex))
				{
					// If the holder supplies the entry's wave and the entry no longer names the wave the play plays, as after the
					// binding replaced the container, then the entry's values are another wave's.
					const FSoundContainer& Resolved = GetSounds();
					const bool bHoldsWave = Resolved.SoundData.IsValidIndex(Play.EntryIndex) && Resolved.SoundData[Play.EntryIndex].SoundWave.Get() == &Wave;
					if (!bHoldsWave && !IsWaveBoundNearer(Action, ContainerPath, Bound, Play.EntryIndex))
					{
						continue;
					}

					if (const FSoundContainerEntryPlaybackData* ResolvedEntry = Resolved.GetEntryData<FSoundContainerEntryPlaybackData>(Play.EntryIndex))
					{
						for (const ELevels Level : LevelsInOrder)
						{
							const bool bValueBoundNearer = IsLevelBoundNearer(Action, ContainerPath, Bound, Level, Play.EntryIndex);
							CopyLevel(Play.Entry, *ResolvedEntry, Level, !bValueBoundNearer, OutEntry);
						}
					}
				}
			}
		}

		FGeneratorSourceParameterStore MakeBuiltInParameterStore(const FSoundContainerPlaybackData& Shared, const FSoundContainerEntryPlaybackData& Entry)
		{
			const TPair<FName, float> Values[] =
			{
				{ BuiltInParameters::Volume, Shared.Volume },
				{ BuiltInParameters::PitchShift, Shared.PitchShift },
				{ BuiltInParameters::LowpassCutoff, Shared.LowpassCutoff },
				{ BuiltInParameters::HighpassCutoff, Shared.HighpassCutoff },
				{ BuiltInParameters::StartTime, Entry.StartTime },
				{ BuiltInParameters::StopTime, Entry.StopTime },
				{ BuiltInParameters::AttackTime, Entry.AttackTime },
				{ BuiltInParameters::DecayTime, Entry.DecayTime },
				{ BuiltInParameters::ReleaseTime, Entry.ReleaseTime }
			};

			TArray<FPropertyBagPropertyDesc> Descs;
			Descs.Reserve(UE_ARRAY_COUNT(Values));
			for (const TPair<FName, float>& Value : Values)
			{
				Descs.Emplace(Value.Key, EPropertyBagPropertyType::Float);
			}

			FGeneratorSourceParameterStore Store;
			Store.Parameters.AddProperties(Descs);
			for (const TPair<FName, float>& Value : Values)
			{
				Store.Parameters.SetValueFloat(Value.Key, Value.Value);
			}

			return Store;
		}

		void GatherWavesToLoadWithParent(const Core::FSubsonicEventCollectionDefinition& Collection, TArray<FSoftObjectPath>& OutPaths)
		{
			// A set keeps each path once without a scan of the paths gathered so far.
			TSet<FSoftObjectPath> Gathered(OutPaths);
			const auto Gather = [&OutPaths, &Gathered](const FSoftObjectPath& Path)
			{
				bool bIsGathered = false;
				if (!Path.IsNull())
				{
					Gathered.Add(Path, &bIsGathered);
					if (!bIsGathered)
					{
						OutPaths.Add(Path);
					}
				}
			};

			const auto GatherFromEvent = [&Gather](const Core::FSubsonicEvent& Event)
			{
				for (const Core::FSubsonicEventActionDefinition& Definition : Event.GetActionCollection())
				{
					// A disabled action never runs, so its waves are not asked for.
					if (!Definition.IsEnabled())
					{
						continue;
					}

					const TInstancedStruct<Core::FSubsonicEventActionBase>& Action = Definition.GetAction();
					const UScriptStruct* ActionStruct = Action.GetScriptStruct();
					if (!ActionStruct)
					{
						continue;
					}

					UE::SoundContainer::ForEachContainer(*ActionStruct, Action.GetMemory(), [&Gather](const FSoundContainer& Container)
					{
						if (Container.LoadBehavior != ESoundContainerLoadBehavior::WithParent)
						{
							return;
						}

						for (const FSoundContainerEntry& Entry : Container.SoundData)
						{
							Gather(Entry.SoundWave.ToSoftObjectPath());
						}
					});

					// A MetaSound held in place of a container has no load behavior, so a soft one loads with the executor, as
					// its play would otherwise wait on it. The path resolves only while the action holds the MetaSound.
					const FSoundContainerConsumer* Consumer = FindConsumer(*ActionStruct);
					if (Consumer && !Consumer->MetaSoundPath.IsNone())
					{
						const Core::BindingUtils::FResolvedActionProperty Resolved = Core::BindingUtils::ResolvePropertyByPath(Action.GetMemory(), ActionStruct, Consumer->MetaSoundPath);
						if (const FSoftObjectProperty* SoftProperty = CastField<FSoftObjectProperty>(Resolved.Property); SoftProperty && Resolved.ValueAddress)
						{
							Gather(SoftProperty->GetPropertyValue(Resolved.ValueAddress).ToSoftObjectPath());
						}
					}
				}
			};

			// Cooked collections fold their inherited events into their own at load.
#if WITH_EDITORONLY_DATA
			Collection.ForEachEffectiveEvent([&GatherFromEvent](FName /*EventName*/, const Core::FSubsonicEvent& Event, bool /*bIsInherited*/, const Core::FEventCollectionAncestorMetadata& /*Source*/)
			{
				GatherFromEvent(Event);
			});
#else
			for (const TPair<FName, Core::FSubsonicEvent>& EventPair : Collection.GetEvents())
			{
				GatherFromEvent(EventPair.Value);
			}
#endif // WITH_EDITORONLY_DATA
		}

		FName MakeEntryPropertyPath(FName ContainerPath, int32 Index)
		{
			TStringBuilder<96> Path;
			Path << ContainerPath << TEXT('.') << GET_MEMBER_NAME_CHECKED(FSoundContainer, SoundData) << TEXT('[') << Index << TEXT(']');
			return FName(Path);
		}

		FName MakeWavePropertyPath(FName ContainerPath, int32 Index)
		{
			TStringBuilder<128> Path;
			Path << MakeEntryPropertyPath(ContainerPath, Index) << TEXT('.') << GET_MEMBER_NAME_CHECKED(FSoundContainerEntry, SoundWave);
			return FName(Path);
		}

		void RegisterConsumer(const UScriptStruct& ActionStruct, const FSoundContainerConsumer& Consumer)
		{
			SoundContainerPrivate::GetConsumers().Add(ActionStruct.GetStructPathName(), Consumer);
		}

		void UnregisterConsumer(const UScriptStruct& ActionStruct)
		{
			SoundContainerPrivate::GetConsumers().Remove(ActionStruct.GetStructPathName());
		}

		const FSoundContainerConsumer* FindConsumer(const UScriptStruct& ActionStruct)
		{
			for (const UStruct* Struct = &ActionStruct; Struct; Struct = Struct->GetSuperStruct())
			{
				if (const FSoundContainerConsumer* Consumer = SoundContainerPrivate::GetConsumers().Find(Struct->GetStructPathName()))
				{
					return Consumer;
				}
			}
			return nullptr;
		}

#if WITH_EDITOR
		bool IsEntryWaveBound(const Core::FSubsonicEventActionBase& Action, FName ContainerPath, int32 EntryIndex)
		{
			TStringBuilder<96> EntriesPath;
			EntriesPath << ContainerPath << TEXT('.') << GET_MEMBER_NAME_CHECKED(FSoundContainer, SoundData);
			return !Action.GetBoundParameterForProperty(MakeWavePropertyPath(ContainerPath, EntryIndex)).IsNone()
				|| !Action.GetBoundParameterForProperty(MakeEntryPropertyPath(ContainerPath, EntryIndex)).IsNone()
				|| !Action.GetBoundParameterForProperty(FName(EntriesPath)).IsNone()
				|| !Action.GetBoundParameterForProperty(ContainerPath).IsNone();
		}

		void ValidateSounds(const FSoundContainer& Sounds, TFunctionRef<bool(int32 EntryIndex)> IsWaveBound, TArray<Core::Validation::FSubsonicDataValidationContext>& OutValidationContext)
		{
			FDataValidationContext Context;
			Sounds.IsDataValid(IsWaveBound, Context);
			for (const FDataValidationContext::FIssue& Issue : Context.GetIssues())
			{
				Core::Validation::ESeverity Severity = Core::Validation::ESeverity::Info;
				switch (Issue.Severity)
				{
					case EMessageSeverity::Error:
						Severity = Core::Validation::ESeverity::Error;
						break;
					case EMessageSeverity::Warning:
					case EMessageSeverity::PerformanceWarning:
						Severity = Core::Validation::ESeverity::Warning;
						break;
					default:
						break;
				}

				// If an issue holds a tokenized message, then its text is there, since FIssue leaves Message empty for one.
				OutValidationContext.Add(Core::Validation::FSubsonicDataValidationContext
				{
					.Severity = Severity,
					.Message = Issue.TokenizedMessage.IsValid() ? Issue.TokenizedMessage->ToText() : Issue.Message,
					.ProducerId = "ActionConfig"
				});
			}
		}

		bool RemoveBindingsPastEntries(Core::FSubsonicEventActionBase& Action, FName ContainerPath, int32 NumEntries)
		{
			// "<ContainerPath>.SoundData[<Index>]" and what follows it.
			const FString EntryPathPrefix = FString::Printf(TEXT("%s.%s["), *ContainerPath.ToString(), *GET_MEMBER_NAME_CHECKED(FSoundContainer, SoundData).ToString());

			TArray<FName> DanglingPaths;
			for (const TPair<FName, Core::FSubsonicEventActionBoundProperties>& Binding : Action.GetBindings())
			{
				for (const FName& Path : Binding.Value.Properties)
				{
					const FString PathString = Path.ToString();
					if (!PathString.StartsWith(EntryPathPrefix, ESearchCase::CaseSensitive))
					{
						continue;
					}

					const int32 CloseIndex = PathString.Find(TEXT("]"), ESearchCase::CaseSensitive, ESearchDir::FromStart, EntryPathPrefix.Len());
					const FString Digits = CloseIndex == INDEX_NONE ? FString() : PathString.Mid(EntryPathPrefix.Len(), CloseIndex - EntryPathPrefix.Len());
					if (!Digits.IsEmpty() && Digits.IsNumeric() && FCString::Atoi(*Digits) >= NumEntries)
					{
						DanglingPaths.Add(Path);
					}
				}
			}

			for (const FName& Path : DanglingPaths)
			{
				Action.RemovePropertyBinding(Path);
			}

			return !DanglingPaths.IsEmpty();
		}

		bool IsContainerBound(const Core::FSubsonicEventActionBase& Action, const FName ContainerPath)
		{
			return !Action.GetBoundParameterForProperty(ContainerPath).IsNone();
		}

		bool CanBindInContainer(const Core::FSubsonicEventActionBase& Action, const FName ContainerPath, const FName PropertyPath)
		{
			// If the container is bound, then nothing inside it, the paths following it with a dot, takes a binding, since the
			// binding supplies all of it. Without case, as FNames compare.
			return PropertyPath == ContainerPath
				|| !IsContainerBound(Action, ContainerPath)
				|| !PropertyPath.ToString().StartsWith(ContainerPath.ToString() + TEXT("."), ESearchCase::IgnoreCase);
		}

		TArray<FName> FindBindingsInContainer(const Core::FSubsonicEventActionBase& Action, const FName ContainerPath)
		{
			// The paths inside "<ContainerPath>", which follow it with a dot.
			const FString InsidePrefix = ContainerPath.ToString() + TEXT(".");
			TArray<FName> Paths;
			for (const TPair<FName, Core::FSubsonicEventActionBoundProperties>& Binding : Action.GetBindings())
			{
				for (const FName& Path : Binding.Value.Properties)
				{
					if (Path.ToString().StartsWith(InsidePrefix, ESearchCase::IgnoreCase))
					{
						Paths.Add(Path);
					}
				}
			}
			return Paths;
		}

		bool RemoveBindingsUnderBoundContainer(Core::FSubsonicEventActionBase& Action, const FName ContainerPath)
		{
			if (!IsContainerBound(Action, ContainerPath))
			{
				return false;
			}

			const TArray<FName> InsidePaths = FindBindingsInContainer(Action, ContainerPath);
			for (const FName& Path : InsidePaths)
			{
				Action.RemovePropertyBinding(Path);
			}
			return !InsidePaths.IsEmpty();
		}

		void ValidateContainerBindings(const Core::FSubsonicEventActionBase& Action, const FName ContainerPath, TArray<Core::Validation::FSubsonicDataValidationContext>& OutValidationContext)
		{
			if (IsContainerBound(Action, ContainerPath) && !FindBindingsInContainer(Action, ContainerPath).IsEmpty())
			{
				OutValidationContext.Add(Core::Validation::FSubsonicDataValidationContext
				{
					.Severity = Core::Validation::ESeverity::Warning,
					.Message = NSLOCTEXT("SubsonicEngine", "SoundContainer_BindingsUnderBoundContainer",
						"The sounds are bound to a parameter, which supplies everything in them, yet bindings inside them still override what it supplies. Remove them, or unbind the sounds."),
					.ProducerId = "ActionConfig"
				});
			}
		}

		bool IsBindingLeftOutByLoop(const FSoundContainer& Sounds, const FName ContainerPath, const FName PropertyPath)
		{
			if (Sounds.PlaybackMode != ESoundContainerPlaybackMode::Loop)
			{
				return false;
			}

			// "<ContainerPath>.SoundData[<Index>].EntryData.StopTime" or ".DecayTime", the window's end and the fade
			// out to it, which a loop never reaches. Without case, as FNames compare.
			const FString EntriesPrefix = FString::Printf(TEXT("%s.%s["), *ContainerPath.ToString(), *GET_MEMBER_NAME_CHECKED(FSoundContainer, SoundData).ToString());
			const FString PathString = PropertyPath.ToString();
			const int32 CloseIndex = PathString.StartsWith(EntriesPrefix, ESearchCase::IgnoreCase)
				? PathString.Find(TEXT("]"), ESearchCase::CaseSensitive, ESearchDir::FromStart, EntriesPrefix.Len())
				: INDEX_NONE;
			if (CloseIndex <= EntriesPrefix.Len())
			{
				return false;
			}

			const FString Digits = PathString.Mid(EntriesPrefix.Len(), CloseIndex - EntriesPrefix.Len());
			const FString ValuePrefix = FString::Printf(TEXT("].%s."), *GET_MEMBER_NAME_CHECKED(FSoundContainerEntry, EntryData).ToString());
			const FString Rest = PathString.Mid(CloseIndex);
			return Algo::AllOf(Digits, [](const TCHAR Character) { return FChar::IsDigit(Character); })
				&& (Rest.Equals(ValuePrefix + GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, StopTime).ToString(), ESearchCase::IgnoreCase)
					|| Rest.Equals(ValuePrefix + GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, DecayTime).ToString(), ESearchCase::IgnoreCase));
		}

		bool RemoveBindingsLeftOutByLoop(Core::FSubsonicEventActionBase& Action, const FSoundContainer& Sounds, const FName ContainerPath)
		{
			if (Sounds.PlaybackMode != ESoundContainerPlaybackMode::Loop)
			{
				return false;
			}

			TArray<FName> LeftOutPaths;
			for (const TPair<FName, Core::FSubsonicEventActionBoundProperties>& Binding : Action.GetBindings())
			{
				for (const FName& Path : Binding.Value.Properties)
				{
					if (IsBindingLeftOutByLoop(Sounds, ContainerPath, Path))
					{
						LeftOutPaths.Add(Path);
					}
				}
			}

			for (const FName& Path : LeftOutPaths)
			{
				Action.RemovePropertyBinding(Path);
			}
			return !LeftOutPaths.IsEmpty();
		}

		TArray<FName> FindEntryValueBindings(const Core::FSubsonicEventActionBase& Action, const FName ContainerPath, const int32 EntryIndex)
		{
			// "<ContainerPath>.SoundData[<EntryIndex>].EntryData" and the paths under it, which follow it with a dot.
			const FString EntryDataPath = FString::Printf(TEXT("%s.%s[%d].%s"), *ContainerPath.ToString(), *GET_MEMBER_NAME_CHECKED(FSoundContainer, SoundData).ToString(),
				EntryIndex, *GET_MEMBER_NAME_CHECKED(FSoundContainerEntry, EntryData).ToString());
			TArray<FName> Paths;
			for (const TPair<FName, Core::FSubsonicEventActionBoundProperties>& Binding : Action.GetBindings())
			{
				for (const FName& Path : Binding.Value.Properties)
				{
					const FString PathString = Path.ToString();
					const bool bIsEntryData = PathString.Equals(EntryDataPath, ESearchCase::IgnoreCase);
					const bool bIsInsideEntryData = PathString.Len() > EntryDataPath.Len()
						&& PathString.StartsWith(EntryDataPath, ESearchCase::IgnoreCase)
						&& PathString[EntryDataPath.Len()] == TEXT('.');
					if (bIsEntryData || bIsInsideEntryData)
					{
						Paths.Add(Path);
					}
				}
			}
			return Paths;
		}

		bool ResetValuesOfBoundWaves(Core::FSubsonicEventActionBase& Action, FSoundContainer& Sounds, const FName ContainerPath)
		{
			bool bChanged = false;
			for (int32 EntryIndex = 0; EntryIndex < Sounds.SoundData.Num(); ++EntryIndex)
			{
				if (Action.GetBoundParameterForProperty(MakeWavePropertyPath(ContainerPath, EntryIndex)).IsNone())
				{
					continue;
				}

				for (const FName& Path : FindEntryValueBindings(Action, ContainerPath, EntryIndex))
				{
					Action.RemovePropertyBinding(Path);
					bChanged = true;
				}

				// The type conforming gave the values, at its defaults.
				TInstancedStruct<FSoundContainerEntryDataBase>& EntryData = Sounds.SoundData[EntryIndex].EntryData;
				const UScriptStruct* DataType = EntryData.GetScriptStruct();
				if (!DataType)
				{
					continue;
				}

				TInstancedStruct<FSoundContainerEntryDataBase> Defaults;
				Defaults.InitializeAsScriptStruct(DataType);
				if (!DataType->CompareScriptStruct(EntryData.GetMemory(), Defaults.GetMemory(), PPF_None))
				{
					EntryData = MoveTemp(Defaults);
					bChanged = true;
				}
			}
			return bChanged;
		}

		bool RemoveBindingsOutsideHeldKind(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, const FName KindPath)
		{
			// The paths inside "<KindPath>", which follow it with a dot, that name nothing in the kind it holds.
			const FString InsidePrefix = KindPath.ToString() + TEXT(".");
			TArray<FName> DanglingPaths;
			for (const TPair<FName, Core::FSubsonicEventActionBoundProperties>& Binding : Action.GetBindings())
			{
				for (const FName& Path : Binding.Value.Properties)
				{
					if (Path.ToString().StartsWith(InsidePrefix, ESearchCase::IgnoreCase)
						&& !Core::BindingUtils::ResolvePropertyByPath(&Action, &ActionStruct, Path).Property)
					{
						DanglingPaths.Add(Path);
					}
				}
			}

			for (const FName& Path : DanglingPaths)
			{
				Action.RemovePropertyBinding(Path);
			}
			return !DanglingPaths.IsEmpty();
		}
#endif // WITH_EDITOR
	} // namespace SoundContainer
} // namespace UE::Subsonic
