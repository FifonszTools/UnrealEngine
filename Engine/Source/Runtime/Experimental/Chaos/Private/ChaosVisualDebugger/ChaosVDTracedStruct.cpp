// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChaosVisualDebugger/ChaosVDTracedStruct.h"

#include "ChaosVisualDebugger/ChaosVisualDebuggerTrace.h"
#include "Algo/BinarySearch.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "HAL/IConsoleManager.h"
#include "Logging/LogMacros.h"
#include "Misc/Crc.h"
#include "Misc/Optional.h"
#include "Misc/ScopeLock.h"
#include "Misc/ScopeRWLock.h"
#include "Serialization/Archive.h"
#include "Serialization/MemoryWriter.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "Templates/SharedPointer.h"
#include "Templates/TypeHash.h"
#include "UObject/Class.h"
#include "UObject/GCObject.h"
#include "UObject/EnumProperty.h"
#include "UObject/PropertyOptional.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

#include <atomic>

DEFINE_LOG_CATEGORY_STATIC(LogChaosVDTracedStruct, Log, All);

namespace Chaos::VisualDebugger
{
	const FStringView TracedStructDescriptionTypeName = TEXT("FChaosVDTracedStructDescription");

	namespace TracedStructPrivate
	{
		enum class EOpKind : uint8
		{
			Bytes,
			Bool,
			Name,
			String,
			Array,
			InstancedStruct,
			Set,
			Map,
			Optional,
			Reference,
		};

		/** What a recorded field holds. Together with Size, it decides how the field is written. */
		enum class EFieldKind : uint8
		{
			Bool,
			Int,
			UInt,
			Float,
			Enum,
			Name,
			String,
			Struct,
			Array,
			InstancedStruct,
			Set,
			Map,
			Optional,
			Reference,
			Count
		};

		/**
		 * One recorded field. A recording holds these for every struct it writes, so CVD can read a struct that changed
		 * since, or one it doesn't have at all.
		 */
		struct FFieldDesc
		{
			FString Name;
			FString CPPType;
			EFieldKind Kind = EFieldKind::Int;

			/** Bool and numbers: how many bytes are written. */
			uint8 Size = 0;

			/** Struct and enum fields: the path of their type. Only used to show the field. */
			FString TypePath;

			/** Struct: its fields. Array, set and optional: one element. Map: its key, then its value. */
			TArray<FFieldDesc> Children;

			/** The fewest bytes the field takes once written, and whether it always takes exactly that many. */
			int64 MinSize = 0;
			bool bFixedSize = false;

			FName GetName() const
			{
				return FName(*Name);
			}
		};

		/** The fields of one recorded struct. */
		struct FStructDesc
		{
			TArray<FFieldDesc> Fields;

			/** Whether a field, at any depth, is an object reference. */
			bool bHasReferences = false;
		};

		struct FLayout;

		/** One step of writing or reading a struct, for the field at Offset from the start of the struct. */
		struct FOp
		{
			EOpKind Kind = EOpKind::Bytes;
			uint32 Offset = 0;

			/** Bytes: how many bytes to copy. */
			uint32 Size = 0;

			/** Bool: the bitfield property, which knows its bit. Containers and references: the property itself. */
			const FProperty* Property = nullptr;

			/** Containers: how one element, or a map's key, is written. */
			TSharedPtr<const FLayout> Element;

			/** Map: how a value is written. */
			TSharedPtr<const FLayout> Value;

			/** InstancedStruct: the BaseStruct metadata of the property, which also decides what the viewer may create. */
			FName BaseStructPath;
		};

		/** The values an enum field may hold once read. */
		struct FEnumValues
		{
			explicit FEnumValues(const UEnum& Enum)
				: bIsFlags(Enum.HasAnyEnumFlags(EEnumFlags::Flags))
			{
				for (int32 Index = 0; Index < Enum.NumEnums(); ++Index)
				{
					// The MAX entry, always last, counts the values. Code often sizes arrays with it, so it isn't a value.
					const FString Name = Enum.GetNameStringByIndex(Index);
					if (Index == Enum.NumEnums() - 1
						&& (Name.Equals(TEXT("MAX"), ESearchCase::CaseSensitive) || Name.EndsWith(TEXT("_MAX"), ESearchCase::CaseSensitive)))
					{
						continue;
					}
					const int64 Value = Enum.GetValueByIndex(Index);
					if (Values.IsEmpty())
					{
						FirstValue = Value;
					}
					Values.Add(Value);
					FlagsMask |= Value;
				}
				Values.Sort();
			}

			/** Value if the enum has it. Otherwise the enum's first value, or for a flags enum, only the enum's flags. */
			int64 Sanitize(int64 Value) const
			{
				if (bIsFlags)
				{
					return Value & FlagsMask;
				}
				return Algo::BinarySearch(Values, Value) != INDEX_NONE ? Value : FirstValue;
			}

		private:
			/** Sorted. */
			TArray<int64, TInlineAllocator<16>> Values;
			int64 FirstValue = 0;
			int64 FlagsMask = 0;
			bool bIsFlags = false;
		};

		/** An enum copied as part of a Bytes step: where it is, the number that holds it and the values it may hold. */
		struct FEnumField
		{
			uint32 Offset = 0;
			const FNumericProperty* Number = nullptr;
			FEnumValues Values;
		};

		/** Replaces a value the enum doesn't have. A recording can hold any number for an enum, but code using the struct expects one of its values. */
		void SanitizeEnum(const FNumericProperty& Number, const FEnumValues& Values, void* Field)
		{
			const int64 Value = Number.GetSignedIntPropertyValue(Field);
			const int64 Sanitized = Values.Sanitize(Value);
			if (Sanitized != Value)
			{
				Number.SetIntPropertyValue(Field, Sanitized);
			}
		}

		/** How a struct, or one array element, is written: its steps in order, and the fields they cover. */
		struct FLayout
		{
			TArray<FOp> Ops;

			/** Offsets of C++ bools copied as part of a Bytes step. They are set back to 0 or 1 after reading. */
			TArray<uint32> BoolOffsets;

			/** Enums copied as part of a Bytes step. A value the enum doesn't have is replaced after reading. */
			TArray<FEnumField> EnumFields;

			/** Structs only: the description of the fields, as written in recordings, and its hash. */
			TArray<uint8> Description;
			uint32 Hash = 0;

			/** The fewest bytes one instance takes once written, used to reject impossible array counts. */
			int64 MinWrittenSize = 0;

			/** Array elements only: the element is a single run of bytes, so a whole array is copied at once. */
			bool bIsSingleRun = false;

			/** What the layout was built from, to notice a native struct rebuilt by a hot reload. */
			FName TypePath;
			const FField* ChildProperties = nullptr;
			int32 PropertiesSize = 0;

			/** The recording session this layout's description was last traced in. */
			mutable std::atomic<uint32> DescribedInSession = 0;
		};

		/** Logs once per key, so a type or field that can't be recorded doesn't flood the log every frame. */
		void LogOnce(FName Key, const FString& Message)
		{
			static FCriticalSection Lock;
			static TSet<FName> LoggedKeys;

			{
				FScopeLock ScopeLock(&Lock);
				bool bAlreadyLogged = false;
				LoggedKeys.Add(Key, &bAlreadyLogged);
				if (bAlreadyLogged)
				{
					return;
				}
			}

			UE_LOGF(LogChaosVDTracedStruct, Log, "%ls", *Message);
		}

		/** Hashes the names, C++ types and written sizes of the fields. Both the recording and the viewer compute it the same way. */
		uint32 HashFields(TConstArrayView<FFieldDesc> Fields, uint32 Hash = 0)
		{
			for (const FFieldDesc& Field : Fields)
			{
				Hash = HashCombine(Hash, FCrc::StrCrc32(*Field.Name));
				Hash = HashCombine(Hash, FCrc::StrCrc32(*Field.CPPType));
				Hash = HashCombine(Hash, (static_cast<uint32>(Field.Kind) << 8) | Field.Size);
				Hash = HashCombine(Hash, static_cast<uint32>(Field.Children.Num()));
				Hash = HashFields(Field.Children, Hash);
			}
			return Hash;
		}

		/** The key a field is matched by. Fields of a C++ array after the first get their index added. */
		FName GetFieldKey(FName Name, int32 Index)
		{
			return Index == 0 ? Name : FName(*FString::Printf(TEXT("%s[%d]"), *Name.ToString(), Index));
		}

		template<typename ObjectType>
		ObjectType* FindByPath(const FString& Path)
		{
			return Path.StartsWith(TEXT("/")) ? FindObject<ObjectType>(nullptr, *Path) : nullptr;
		}

		FName GetBaseStructPath(const FProperty& Property)
		{
#if WITH_EDITORONLY_DATA
			// For an element of a container, the metadata is on the container property.
			const FProperty* OwnerContainer = Property.GetOwner<FProperty>();
			const FProperty& MetaDataProperty = OwnerContainer ? *OwnerContainer : Property;
			if (const FString* BaseStruct = MetaDataProperty.FindMetaData(TEXT("BaseStruct")))
			{
				return FName(*BaseStruct);
			}
#endif
			return NAME_None;
		}

		EFieldKind GetNumberKind(const FProperty& Property)
		{
			if (Property.IsA<FEnumProperty>())
			{
				return EFieldKind::Enum;
			}

			const FNumericProperty& Number = static_cast<const FNumericProperty&>(Property);
			if (Number.GetIntPropertyEnum())
			{
				return EFieldKind::Enum;
			}
			if (Number.IsFloatingPoint())
			{
				return EFieldKind::Float;
			}

			const bool bIsSigned = Property.IsA<FInt8Property>() || Property.IsA<FInt16Property>() || Property.IsA<FIntProperty>() || Property.IsA<FInt64Property>();
			return bIsSigned ? EFieldKind::Int : EFieldKind::UInt;
		}

		/** The enum of an enum field, or of a byte that holds one. Null for any other field. */
		const UEnum* GetPropertyEnum(const FProperty& Property)
		{
			if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(&Property))
			{
				return EnumProperty->GetEnum();
			}
			const FNumericProperty* Number = CastField<FNumericProperty>(&Property);
			return Number ? Number->GetIntPropertyEnum() : nullptr;
		}

		/** The number that holds the value of a number or enum field. */
		const FNumericProperty& GetNumber(const FProperty& Property)
		{
			return Property.IsA<FEnumProperty>() ? *static_cast<const FEnumProperty&>(Property).GetUnderlyingProperty() : static_cast<const FNumericProperty&>(Property);
		}

		FString GetEnumPath(const FProperty& Property)
		{
			const UEnum* Enum = GetPropertyEnum(Property);
			return Enum ? Enum->GetPathName() : FString();
		}

		/** Whether a layout writes an object reference, at any depth. */
		bool HasReferences(const FLayout& Layout)
		{
			return Layout.Ops.ContainsByPredicate([](const FOp& Op)
			{
				return Op.Kind == EOpKind::Reference || (Op.Element && HasReferences(*Op.Element)) || (Op.Value && HasReferences(*Op.Value));
			});
		}

		class FLayoutBuilder
		{
		public:
			FLayoutBuilder(FLayout& InLayout, TArray<FFieldDesc>& InFields)
				: Layout(InLayout)
				, Fields(&InFields)
			{
			}

			void AddStructFields(const UStruct& Struct, uint32 BaseOffset)
			{
				for (TFieldIterator<FProperty> It(&Struct); It; ++It)
				{
					const FProperty& Property = **It;

					// Left out so editor and cooked builds agree on the layout.
					if (Property.IsEditorOnlyProperty())
					{
						continue;
					}

					for (int32 Index = 0; Index < Property.ArrayDim; ++Index)
					{
						AddProperty(Property, BaseOffset + Property.GetOffset_ForInternal() + Index * Property.GetElementSize());
					}
				}
			}

			void AddProperty(const FProperty& Property, uint32 Offset)
			{
				if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(&Property))
				{
					AddField(Property, EFieldKind::Bool, 1);
					if (BoolProperty->IsNativeBool())
					{
						AddBytes(Offset, 1);
						Layout.BoolOffsets.Add(Offset);
					}
					else
					{
						AddOp({ .Kind = EOpKind::Bool, .Offset = Offset, .Property = &Property }, 1);
					}
				}
				else if (Property.IsA<FNumericProperty>() || Property.IsA<FEnumProperty>())
				{
					const uint32 Size = static_cast<uint32>(Property.GetElementSize());
					FFieldDesc& Field = AddField(Property, GetNumberKind(Property), static_cast<uint8>(Size));
					if (Field.Kind == EFieldKind::Enum)
					{
						Field.TypePath = GetEnumPath(Property);
						if (const UEnum* Enum = GetPropertyEnum(Property))
						{
							Layout.EnumFields.Add(FEnumField{ Offset, &GetNumber(Property), FEnumValues(*Enum) });
						}
					}
					AddBytes(Offset, Size);
				}
				else if (Property.IsA<FNameProperty>())
				{
					AddField(Property, EFieldKind::Name, 0);
					AddOp({ .Kind = EOpKind::Name, .Offset = Offset }, sizeof(int32));
				}
				else if (Property.IsA<FStrProperty>())
				{
					AddField(Property, EFieldKind::String, 0);
					AddOp({ .Kind = EOpKind::String, .Offset = Offset }, sizeof(int32));
				}
				else if (const FStructProperty* StructProperty = CastField<FStructProperty>(&Property))
				{
					if (StructProperty->Struct == FInstancedStruct::StaticStruct())
					{
						const FName BaseStructPath = GetBaseStructPath(Property);
						AddField(Property, EFieldKind::InstancedStruct, 0).TypePath = BaseStructPath.IsNone() ? FString() : BaseStructPath.ToString();
						AddOp({ .Kind = EOpKind::InstancedStruct, .Offset = Offset, .BaseStructPath = BaseStructPath }, sizeof(int32));
					}
					else
					{
						FFieldDesc& Field = AddField(Property, EFieldKind::Struct, 0);
						Field.TypePath = StructProperty->Struct->GetPathName();

						TGuardValue<TArray<FFieldDesc>*> NestedFields(Fields, &Field.Children);
						AddStructFields(*StructProperty->Struct, Offset);
					}
				}
				else if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(&Property))
				{
					AddContainer(Property, EFieldKind::Array, EOpKind::Array, Offset, *ArrayProperty->Inner);
				}
				else if (const FSetProperty* SetProperty = CastField<FSetProperty>(&Property))
				{
					AddContainer(Property, EFieldKind::Set, EOpKind::Set, Offset, *SetProperty->GetElementProperty());
				}
				else if (const FMapProperty* MapProperty = CastField<FMapProperty>(&Property))
				{
					AddContainer(Property, EFieldKind::Map, EOpKind::Map, Offset, *MapProperty->GetKeyProperty(), MapProperty->GetValueProperty());
				}
				else if (const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(&Property))
				{
					AddContainer(Property, EFieldKind::Optional, EOpKind::Optional, Offset, *OptionalProperty->GetValueProperty());
				}
				else if (Property.IsA<FObjectProperty>() || Property.IsA<FWeakObjectProperty>() || Property.IsA<FInterfaceProperty>())
				{
					AddField(Property, EFieldKind::Reference, 0);
					AddOp({ .Kind = EOpKind::Reference, .Offset = Offset, .Property = &Property }, sizeof(int32));
				}
				else
				{
					LogOnce(FName(Property.GetFullName()), FString::Printf(TEXT("CVD doesn't record %s (%s fields aren't supported)."), *Property.GetFullName(), *Property.GetClass()->GetName()));
				}
			}

			void FinishElement(int32 ElementSize)
			{
				Layout.bIsSingleRun = Layout.Ops.Num() == 1
					&& Layout.Ops[0].Kind == EOpKind::Bytes
					&& Layout.Ops[0].Offset == 0
					&& Layout.Ops[0].Size == static_cast<uint32>(ElementSize)
					&& Layout.BoolOffsets.IsEmpty()
					&& Layout.EnumFields.IsEmpty();
			}

		private:
			/** The layout of a container element, a map key or a map value. Null if none of it can be recorded. */
			static TSharedPtr<const FLayout> BuildElement(const FProperty& Inner, TArray<FFieldDesc>& OutFields)
			{
				TSharedRef<FLayout> Element = MakeShared<FLayout>();
				FLayoutBuilder Builder(*Element, OutFields);
				Builder.AddProperty(Inner, 0);
				Builder.FinishElement(Inner.GetElementSize());
				return Element->Ops.IsEmpty() ? nullptr : Element.ToSharedPtr();
			}

			/** Adds an array, set, map or optional. A map's value is in ValueProperty. Left out if its elements can't be recorded. */
			void AddContainer(const FProperty& Property, EFieldKind Kind, EOpKind OpKind, uint32 Offset, const FProperty& ElementProperty, const FProperty* ValueProperty = nullptr)
			{
				TArray<FFieldDesc> ElementFields;
				TSharedPtr<const FLayout> Element = BuildElement(ElementProperty, ElementFields);
				TSharedPtr<const FLayout> Value = ValueProperty ? BuildElement(*ValueProperty, ElementFields) : nullptr;
				if (!Element || (ValueProperty && !Value))
				{
					return;
				}

				// References read back as null, so sets and map keys holding them would read back as duplicates.
				if ((Kind == EFieldKind::Set || Kind == EFieldKind::Map) && HasReferences(*Element))
				{
					LogOnce(FName(Property.GetFullName()), FString::Printf(TEXT("CVD doesn't record %s (sets and map keys can't hold object references)."), *Property.GetFullName()));
					return;
				}

				AddField(Property, Kind, 0).Children = MoveTemp(ElementFields);
				const int64 MinWrittenSize = Kind == EFieldKind::Optional ? sizeof(uint8) : sizeof(int32);
				AddOp({ .Kind = OpKind, .Offset = Offset, .Property = &Property, .Element = MoveTemp(Element), .Value = MoveTemp(Value) }, MinWrittenSize);
			}

			/** Describes the field. In-memory sizes aren't used: some, like FName's, differ between editor and cooked builds. */
			FFieldDesc& AddField(const FProperty& Property, EFieldKind Kind, uint8 Size)
			{
				return Fields->Add_GetRef({ .Name = Property.GetName(), .CPPType = Property.GetCPPType(), .Kind = Kind, .Size = Size });
			}

			void AddOp(FOp&& Op, int64 MinWrittenSize)
			{
				Layout.MinWrittenSize += MinWrittenSize;
				Layout.Ops.Add(MoveTemp(Op));
			}

			/** Fields that sit right after each other in memory become one copy. */
			void AddBytes(uint32 Offset, uint32 Size)
			{
				Layout.MinWrittenSize += Size;

				FOp* Last = Layout.Ops.IsEmpty() ? nullptr : &Layout.Ops.Last();
				if (Last && Last->Kind == EOpKind::Bytes && Last->Offset + Last->Size == Offset)
				{
					Last->Size += Size;
				}
				else
				{
					Layout.Ops.Add({ .Kind = EOpKind::Bytes, .Offset = Offset, .Size = Size });
				}
			}

			FLayout& Layout;
			TArray<FFieldDesc>* Fields;
		};

		void WriteFieldDescs(FArchive& Ar, TArray<FFieldDesc>& Fields)
		{
			int32 Num = Fields.Num();
			Ar << Num;
			for (FFieldDesc& Field : Fields)
			{
				uint8 Kind = static_cast<uint8>(Field.Kind);
				Ar << Field.Name << Field.CPPType << Kind << Field.Size << Field.TypePath;
				WriteFieldDescs(Ar, Field.Children);
			}
		}

		/**
		 * Keeps the bags built for recorded structs alive for the rest of the session. Rooting a bag isn't enough: a bag
		 * removes itself from the root when its last instance is destroyed.
		 */
		class FKeptBags : public FGCObject
		{
		public:
			static FKeptBags& Get()
			{
				// Never destroyed, since static destruction runs after the GC is gone.
				static FKeptBags* const Bags = new FKeptBags();
				return *Bags;
			}

			void Keep(const UPropertyBag& Bag)
			{
				FWriteScopeLock Lock(Mutex);
				bool bAlreadyKept = false;
				Kept.Add(&Bag, &bAlreadyKept);
				if (!bAlreadyKept)
				{
					Bags.Add(const_cast<UPropertyBag*>(&Bag));
				}
			}

			bool Contains(const UScriptStruct& Struct) const
			{
				FReadScopeLock Lock(Mutex);
				return Kept.Contains(&Struct);
			}

			virtual void AddReferencedObjects(FReferenceCollector& Collector) override
			{
				Collector.AddReferencedObjects(Bags);
			}

			virtual FString GetReferencerName() const override
			{
				return TEXT("ChaosVD recorded struct bags");
			}

		private:
			mutable FRWLock Mutex;
			TSet<const UScriptStruct*> Kept;
			TArray<TObjectPtr<UPropertyBag>> Bags;
		};

		/**
		 * Whether what's built from Struct can be kept. Native structs only change with a hot reload, which the cache notices.
		 * The bags built for recorded structs are never freed. Any other struct, like a user-defined one, can be recompiled,
		 * or freed and replaced at the same address.
		 */
		bool CanCache(const UScriptStruct& Struct)
		{
			return (Struct.StructFlags & STRUCT_Native) != 0 || FKeptBags::Get().Contains(Struct);
		}

		/** Layouts are built the first time a struct is written or read, from any thread. */
		class FLayoutCache
		{
		public:
			static FLayoutCache& Get()
			{
				static FLayoutCache Cache;
				return Cache;
			}

			TSharedRef<const FLayout> Find(const UScriptStruct& Struct)
			{
				const bool bCache = CanCache(Struct);
				if (bCache)
				{
					FReadScopeLock ReadLock(Lock);
					if (const TSharedRef<const FLayout>* Found = Layouts.Find(&Struct))
					{
						if ((*Found)->ChildProperties == Struct.ChildProperties && (*Found)->PropertiesSize == Struct.GetPropertiesSize())
						{
							return *Found;
						}
					}
				}

				TSharedRef<FLayout> Layout = MakeShared<FLayout>();
				Layout->TypePath = FName(Struct.GetPathName());
				Layout->ChildProperties = Struct.ChildProperties;
				Layout->PropertiesSize = Struct.GetPropertiesSize();

				TArray<FFieldDesc> Fields;
				FLayoutBuilder(*Layout, Fields).AddStructFields(Struct, 0);
				Layout->Hash = HashFields(Fields);

				// Kept written, ready to go into a recording as is.
				FMemoryWriter Writer(Layout->Description);
				Writer << Layout->Hash;
				WriteFieldDescs(Writer, Fields);

				if (bCache)
				{
					FWriteScopeLock WriteLock(Lock);
					Layouts.Add(&Struct, Layout);
				}
				return Layout;
			}

		private:
			FRWLock Lock;
			TMap<const UScriptStruct*, TSharedRef<const FLayout>> Layouts;
		};

		struct FRegistry
		{
			static FRegistry& Get()
			{
				static FRegistry Registry;
				return Registry;
			}

			FCriticalSection Lock;
			TArray<const FChaosVDTracedStructRegistration*> Registrations;
		};

		bool IsAllowed(const UScriptStruct& Struct)
		{
			// A struct without C++ code of its own, like a user-defined struct. Creating one still constructs the native structs it
			// contains, but no serializer ever runs.
			if ((Struct.StructFlags & STRUCT_Native) == 0)
			{
				return true;
			}

			FRegistry& Registry = FRegistry::Get();
			FScopeLock ScopeLock(&Registry.Lock);
			return Registry.Registrations.ContainsByPredicate([&Struct](const FChaosVDTracedStructRegistration* Registration)
			{
				return Struct.IsChildOf(Registration->GetStruct());
			});
		}

		int64 GetBytesLeft(FArchive& Ar)
		{
			const int64 TotalSize = Ar.TotalSize();
			return TotalSize < 0 ? MAX_int64 : FMath::Max<int64>(TotalSize - Ar.Tell(), 0);
		}

		/** What reading one struct may allocate for its containers, since a small element on the wire can be large in memory. */
		static constexpr int64 MaxReadAllocation = 256 * 1024 * 1024;

		/** What's left of MaxReadAllocation while ReadStruct runs. Nothing can be allocated outside of it. */
		static thread_local int64 ReadAllocationLeft = 0;

		/** The bytes one element of a container takes in memory, not counting what it allocates itself. */
		int64 GetElementMemorySize(const FProperty& Container)
		{
			if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(&Container))
			{
				return ArrayProperty->Inner->GetElementSize();
			}
			if (const FSetProperty* SetProperty = CastField<FSetProperty>(&Container))
			{
				return SetProperty->GetElementProperty()->GetElementSize();
			}
			const FMapProperty& MapProperty = *CastFieldChecked<FMapProperty>(&Container);
			return MapProperty.GetKeyProperty()->GetElementSize() + MapProperty.GetValueProperty()->GetElementSize();
		}

		/**
		 * Reads the element count of a container. Each element takes at least ElementSize bytes, so a count that doesn't fit in
		 * what's left is malformed. The elements must also fit in what's left of the read's allocation budget.
		 */
		bool ReadCount(FArchive& Ar, int64 ElementSize, const FProperty& Container, int32& OutNum)
		{
			Ar << OutNum;
			if (Ar.IsError() || OutNum < 0 || OutNum * ElementSize > GetBytesLeft(Ar))
			{
				return false;
			}
			ReadAllocationLeft -= OutNum * GetElementMemorySize(Container);
			return ReadAllocationLeft >= 0;
		}

		/** Checks the length a string claims against the bytes left, before FString allocates it. */
		bool StringFits(FArchive& Ar)
		{
			const int64 Position = Ar.Tell();
			int32 SaveNum = 0;
			Ar << SaveNum;
			Ar.Seek(Position);

			// A negative length is a count of UTF-16 characters.
			const int64 NumBytes = SaveNum >= 0 ? int64(SaveNum) : -int64(SaveNum) * int64(sizeof(UTF16CHAR));
			return !Ar.IsError() && NumBytes + int64(sizeof(int32)) <= GetBytesLeft(Ar);
		}

		/** Descriptions of the structs in the recordings loaded so far, by hash. The hash is checked against the fields on load. */
		class FDescriptionTable
		{
		public:
			static FDescriptionTable& Get()
			{
				static FDescriptionTable Table;
				return Table;
			}

			TSharedPtr<const FStructDesc> Find(uint32 Hash)
			{
				FReadScopeLock ReadLock(Lock);
				const TSharedRef<const FStructDesc>* Found = Descriptions.Find(Hash);
				return Found ? Found->ToSharedPtr() : nullptr;
			}

			void Add(uint32 Hash, const TSharedRef<const FStructDesc>& Description)
			{
				FWriteScopeLock WriteLock(Lock);
				if (!Descriptions.Contains(Hash))
				{
					Descriptions.Add(Hash, Description);
				}
			}

		private:
			FRWLock Lock;
			TMap<uint32, TSharedRef<const FStructDesc>> Descriptions;
		};

		bool HasReferences(TConstArrayView<FFieldDesc> Fields)
		{
			return Fields.ContainsByPredicate([](const FFieldDesc& Field)
			{
				return Field.Kind == EFieldKind::Reference || HasReferences(Field.Children);
			});
		}

		bool bShowTracedStructsAsPropertyBags = false;
		FAutoConsoleVariableRef CVarShowTracedStructsAsPropertyBags(
			TEXT("p.Chaos.VD.Tool.ShowTracedStructsAsPropertyBags"),
			bShowTracedStructsAsPropertyBags,
			TEXT("Shows every recorded struct as a bag of the fields the recording describes, as if CVD didn't have the struct, the way recordings from other projects show."));

		/** A recording describes at most this many fields per struct, nested at most this deep. */
		static constexpr int32 MaxDescribedFields = 4096;
		static constexpr int32 MaxDescribedDepth = 32;

		bool ReadFieldDescs(FArchive& Ar, TArray<FFieldDesc>& Fields, int32 Depth, int32& FieldsLeft)
		{
			int32 Num = 0;
			Ar << Num;
			if (Ar.IsError() || Num < 0 || Num > FieldsLeft || Depth > MaxDescribedDepth)
			{
				return false;
			}
			FieldsLeft -= Num;
			Fields.SetNum(Num);

			const auto ReadString = [&Ar](FString& String)
			{
				if (!StringFits(Ar))
				{
					return false;
				}
				Ar << String;
				return !Ar.IsError();
			};

			for (FFieldDesc& Field : Fields)
			{
				uint8 Kind = 0;
				if (!ReadString(Field.Name) || !ReadString(Field.CPPType))
				{
					return false;
				}
				Ar << Kind << Field.Size;

				// Names become FNames, with room for the index of a C++ array.
				static constexpr int32 MaxNameLength = NAME_SIZE - 16;
				if (!ReadString(Field.TypePath) || Field.Name.Len() > MaxNameLength || Field.TypePath.Len() > MaxNameLength
					|| Kind >= static_cast<uint8>(EFieldKind::Count) || !ReadFieldDescs(Ar, Field.Children, Depth + 1, FieldsLeft))
				{
					return false;
				}
				Field.Kind = static_cast<EFieldKind>(Kind);

				// Check the field is one a recording can hold, and work out how many bytes it takes.
				const int32 NumChildren = Field.Children.Num();
				switch (Field.Kind)
				{
				case EFieldKind::Bool:
					Field.MinSize = 1;
					Field.bFixedSize = Field.Size == 1 && NumChildren == 0;
					if (!Field.bFixedSize)
					{
						return false;
					}
					break;
				case EFieldKind::Int:
				case EFieldKind::UInt:
				case EFieldKind::Enum:
				case EFieldKind::Float:
					if (NumChildren != 0 || !(Field.Size == 4 || Field.Size == 8 || (Field.Kind != EFieldKind::Float && (Field.Size == 1 || Field.Size == 2))))
					{
						return false;
					}
					Field.MinSize = Field.Size;
					Field.bFixedSize = true;
					break;
				case EFieldKind::Name:
				case EFieldKind::String:
				case EFieldKind::InstancedStruct:
				case EFieldKind::Reference:
					if (NumChildren != 0)
					{
						return false;
					}
					Field.MinSize = sizeof(int32);
					break;
				case EFieldKind::Array:
				case EFieldKind::Set:
				case EFieldKind::Map:
					// Elements always take some bytes, which is what bounds the counts a recording can claim.
					if (NumChildren != (Field.Kind == EFieldKind::Map ? 2 : 1) || Field.Children.ContainsByPredicate([](const FFieldDesc& Child) { return Child.MinSize <= 0; }))
					{
						return false;
					}
					Field.MinSize = sizeof(int32);
					break;
				case EFieldKind::Optional:
					if (NumChildren != 1)
					{
						return false;
					}
					Field.MinSize = sizeof(uint8);
					break;
				case EFieldKind::Struct:
					Field.bFixedSize = true;
					for (const FFieldDesc& Child : Field.Children)
					{
						Field.MinSize += Child.MinSize;
						Field.bFixedSize &= Child.bFixedSize;
					}
					break;
				default:
					return false;
				}
			}
			return true;
		}

		/** Traces the description of Layout's struct, once per recording session. */
		std::atomic<uint32> RecordingSession = 1;

		void TraceDescription(const FLayout& Layout)
		{
#if WITH_CHAOS_VISUAL_DEBUGGER
			const uint32 Session = RecordingSession.load(std::memory_order_relaxed);
			if (Layout.DescribedInSession.load(std::memory_order_acquire) == Session || !FChaosVisualDebuggerTrace::IsTracing())
			{
				return;
			}

			// Traced while locked, so no entry using the description can reach the trace before it.
			static FCriticalSection Lock;
			static TSet<uint32> TracedHashes;
			static uint32 TracedSession = 0;

			FScopeLock ScopeLock(&Lock);
			if (TracedSession != Session)
			{
				TracedHashes.Reset();
				TracedSession = Session;
			}

			bool bAlreadyTraced = false;
			TracedHashes.Add(Layout.Hash, &bAlreadyTraced);
			if (!bAlreadyTraced)
			{
				FChaosVisualDebuggerTrace::TraceBinaryData(Layout.Description, TracedStructDescriptionTypeName);
			}
			Layout.DescribedInSession.store(Session, std::memory_order_release);
#endif
		}

		/** Whether the field is an object reference, which recordings hold by name. */
		bool IsReferenceProperty(const FProperty& Property)
		{
			return Property.IsA<FObjectProperty>() || Property.IsA<FWeakObjectProperty>() || Property.IsA<FInterfaceProperty>();
		}

		bool HoldsReferences(const FProperty& Property)
		{
			const FStructProperty* StructProperty = CastField<FStructProperty>(&Property);
			return IsReferenceProperty(Property) || (StructProperty && HasReferences(*FLayoutCache::Get().Find(*StructProperty->Struct)));
		}

		const UPropertyBag* FindOrBuildMirrorBag(const UScriptStruct& Struct);

		/**
		 * The bag type that shows a local value: its own type, except that references are text and structs holding references are
		 * mirror bags. False for values WriteStruct doesn't record, and for containers, which bags can't nest.
		 */
		bool GetMirrorValueType(const FProperty& Property, EPropertyBagPropertyType& OutType, const UObject*& OutTypeObject)
		{
			if (IsReferenceProperty(Property))
			{
				OutType = EPropertyBagPropertyType::String;
				return true;
			}
			if (const FStructProperty* StructProperty = CastField<FStructProperty>(&Property))
			{
				const UScriptStruct& Struct = *StructProperty->Struct;
				OutType = EPropertyBagPropertyType::Struct;
				OutTypeObject = HoldsReferences(Property) ? FindOrBuildMirrorBag(Struct) : &Struct;
				return OutTypeObject != nullptr;
			}
			if (Property.IsA<FBoolProperty>() || Property.IsA<FNumericProperty>() || Property.IsA<FEnumProperty>() || Property.IsA<FNameProperty>() || Property.IsA<FStrProperty>())
			{
				const FPropertyBagPropertyDesc Desc(Property.GetFName(), &Property);
				OutType = Desc.ValueType;
				OutTypeObject = Desc.ValueTypeObject;
				return OutType != EPropertyBagPropertyType::None;
			}
			return false;
		}

		/** Adds the bag field that shows a local field, if WriteStruct records it. */
		void AddMirrorField(const FProperty& Property, FName Name, TArray<FPropertyBagPropertyDesc>& OutDescs)
		{
			// Bags have no optionals: an optional shows as its value.
			EPropertyBagContainerType Container = EPropertyBagContainerType::None;
			const FProperty* Value = &Property;
			const FProperty* Key = nullptr;
			if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(&Property))
			{
				Container = EPropertyBagContainerType::Array;
				Value = ArrayProperty->Inner;
			}
			else if (const FSetProperty* SetProperty = CastField<FSetProperty>(&Property))
			{
				Container = EPropertyBagContainerType::Set;
				Value = SetProperty->GetElementProperty();
			}
			else if (const FMapProperty* MapProperty = CastField<FMapProperty>(&Property))
			{
				Container = EPropertyBagContainerType::Map;
				Key = MapProperty->GetKeyProperty();
				Value = MapProperty->GetValueProperty();
			}
			else if (const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(&Property))
			{
				Value = OptionalProperty->GetValueProperty();
			}

			EPropertyBagPropertyType Type = EPropertyBagPropertyType::None;
			const UObject* TypeObject = nullptr;
			EPropertyBagPropertyType KeyType = EPropertyBagPropertyType::None;
			const UObject* KeyTypeObject = nullptr;
			if (!GetMirrorValueType(*Value, Type, TypeObject) || (Key && !GetMirrorValueType(*Key, KeyType, KeyTypeObject)))
			{
				return;
			}

			// Sets and map keys holding references aren't recorded. Bags only hash plain values.
			const FProperty* Hashed = Container == EPropertyBagContainerType::Set ? Value : Key;
			const EPropertyBagPropertyType HashedType = Container == EPropertyBagContainerType::Set ? Type : KeyType;
			if (Hashed && (HoldsReferences(*Hashed) || HashedType == EPropertyBagPropertyType::Struct))
			{
				return;
			}

			OutDescs.Emplace(Name, Container, Type, TypeObject, CPF_Edit, KeyType, KeyTypeObject);
		}

		/** The short name of a recorded type, from its path, with only the characters a struct name may hold. */
		FString GetRecordedTypeName(FStringView TypePath)
		{
			static constexpr int32 MaxLength = 64;
			int32 Start = 0;
			for (int32 Index = TypePath.Len() - 1; Index >= 0; --Index)
			{
				if (TypePath[Index] == TEXT('.') || TypePath[Index] == TEXT(':') || TypePath[Index] == TEXT('/'))
				{
					Start = Index + 1;
					break;
				}
			}

			FString Name;
			for (const TCHAR Char : TypePath.RightChop(Start))
			{
				if (Name.Len() == MaxLength)
				{
					break;
				}
				if (FChar::IsAlnum(Char) || Char == TEXT('_'))
				{
					Name.AppendChar(Char);
				}
			}
			return Name;
		}

		/** Gets the bag with these fields for a recorded type. It shows as the type does. */
		const UPropertyBag* GetOrCreateBag(TConstArrayView<FPropertyBagPropertyDesc> Descs, FStringView TypePath)
		{
			const FString TypeName = GetRecordedTypeName(TypePath);
			const FString Prefix = TypeName.IsEmpty() ? FString(TEXT("CVDRecordedStruct")) : TEXT("CVDRecorded_") + TypeName;
			const UPropertyBag* Bag = UPropertyBag::GetOrCreateFromDescs(Descs, *Prefix);
#if WITH_METADATA
			if (!TypeName.IsEmpty() && !Bag->HasMetaData(TEXT("DisplayName")))
			{
				const_cast<UPropertyBag*>(Bag)->SetMetaData(TEXT("DisplayName"), *FName::NameToDisplayString(TypeName, /* bIsBool = */ false));
			}
#endif
			FKeptBags::Get().Keep(*Bag);
			return Bag;
		}

		/**
		 * A bag with the fields of a local struct, where references are text. It shows a struct whose own object fields can't hold
		 * the recorded references. Only built on the game thread. Null for a struct that holds itself.
		 */
		const UPropertyBag* FindOrBuildMirrorBag(const UScriptStruct& Struct)
		{
			if (!IsInGameThread())
			{
				return nullptr;
			}

			// Native structs don't go away, so their mirrors are kept.
			static TMap<const UScriptStruct*, const UPropertyBag*> Mirrors;
			const bool bCache = (Struct.StructFlags & STRUCT_Native) != 0;
			if (const UPropertyBag* const* Found = bCache ? Mirrors.Find(&Struct) : nullptr)
			{
				return *Found;
			}

			static TSet<const UScriptStruct*> Building;
			bool bAlreadyBuilding = false;
			Building.Add(&Struct, &bAlreadyBuilding);
			if (bAlreadyBuilding)
			{
				return nullptr;
			}

			TArray<FPropertyBagPropertyDesc> Descs;
			for (TFieldIterator<FProperty> It(&Struct); It; ++It)
			{
				const FProperty& Property = **It;
				for (int32 Index = 0; !Property.IsEditorOnlyProperty() && Index < Property.ArrayDim; ++Index)
				{
					AddMirrorField(Property, GetFieldKey(Property.GetFName(), Index), Descs);
				}
			}
			Building.Remove(&Struct);

			const UPropertyBag* Bag = GetOrCreateBag(Descs, Struct.GetPathName());
			if (bCache)
			{
				Mirrors.Add(&Struct, Bag);
			}
			return Bag;
		}

		/** Plain value types that bags of recorded fields show as themselves, so they look as usual. */
		bool IsCoreValueType(const UScriptStruct& Struct)
		{
			static const UScriptStruct* const Types[] =
			{
				TBaseStructure<FVector>::Get(), TVariantStructure<FVector3f>::Get(),
				TBaseStructure<FVector2D>::Get(), TVariantStructure<FVector2f>::Get(),
				TBaseStructure<FVector4>::Get(), TVariantStructure<FVector4f>::Get(),
				TBaseStructure<FRotator>::Get(), TVariantStructure<FRotator3f>::Get(),
				TBaseStructure<FQuat>::Get(), TVariantStructure<FQuat4f>::Get(),
				TBaseStructure<FTransform>::Get(), TVariantStructure<FTransform3f>::Get(),
				TBaseStructure<FLinearColor>::Get(), TBaseStructure<FColor>::Get(),
				TBaseStructure<FIntPoint>::Get(), TBaseStructure<FIntVector>::Get(), TBaseStructure<FGuid>::Get(),
			};
			return MakeArrayView(Types).Contains(&Struct);
		}

		/**
		 * The local struct that shows a recorded nested struct, when it has exactly the recorded fields. The recording names the type,
		 * so only structs CVD may create and core value types are used. Structs holding references show as their mirror bag.
		 * With p.Chaos.VD.Tool.ShowTracedStructsAsPropertyBags on, only core value types are used.
		 */
		const UScriptStruct* FindLocalNestedStruct(const FFieldDesc& Field)
		{
			const UScriptStruct* Local = FindByPath<UScriptStruct>(Field.TypePath);
			if (!Local || !(IsCoreValueType(*Local) || (IsAllowed(*Local) && !bShowTracedStructsAsPropertyBags)))
			{
				return nullptr;
			}

			const TSharedRef<const FLayout> Layout = FLayoutCache::Get().Find(*Local);
			if (Layout->Hash != HashFields(Field.Children))
			{
				return nullptr;
			}
			return HasReferences(*Layout) ? FindOrBuildMirrorBag(*Local) : Local;
		}

		void SetBagValueType(const FFieldDesc& Field, EPropertyBagPropertyType& OutType, const UObject*& OutTypeObject);

		/** Builds a property bag with the recorded fields, to show a struct CVD doesn't have, or won't create. */
		const UPropertyBag* BuildBag(TConstArrayView<FFieldDesc> Fields, FStringView TypePath)
		{
			TArray<FPropertyBagPropertyDesc> Descs;
			TMap<FName, int32> Indices;
			TSet<FName> UsedKeys;
			for (const FFieldDesc& Field : Fields)
			{
				const FName Name = Field.GetName();
				const FName Key = GetFieldKey(Name, Indices.FindOrAdd(Name)++);
				bool bKeyUsed = false;
				UsedKeys.Add(Key, &bKeyUsed);
				if (bKeyUsed)
				{
					continue;
				}

				// Bags have no optionals: an optional shows as its value, which keeps its default when it isn't set.
				EPropertyBagContainerType Container = EPropertyBagContainerType::None;
				const FFieldDesc* Value = &Field;
				const FFieldDesc* MapKey = nullptr;
				switch (Field.Kind)
				{
				case EFieldKind::Array:
					Container = EPropertyBagContainerType::Array;
					Value = &Field.Children[0];
					break;
				case EFieldKind::Set:
					Container = EPropertyBagContainerType::Set;
					Value = &Field.Children[0];
					break;
				case EFieldKind::Map:
					Container = EPropertyBagContainerType::Map;
					MapKey = &Field.Children[0];
					Value = &Field.Children[1];
					break;
				case EFieldKind::Optional:
					Value = &Field.Children[0];
					break;
				default:
					break;
				}

				EPropertyBagPropertyType Type = EPropertyBagPropertyType::None;
				const UObject* TypeObject = nullptr;
				SetBagValueType(*Value, Type, TypeObject);

				EPropertyBagPropertyType KeyType = EPropertyBagPropertyType::None;
				const UObject* KeyTypeObject = nullptr;
				if (MapKey)
				{
					SetBagValueType(*MapKey, KeyType, KeyTypeObject);
				}

				// Set elements and map keys are hashed, which only works for plain values, not for bags.
				const auto IsHashable = [](EPropertyBagPropertyType HashedType)
				{
					return HashedType != EPropertyBagPropertyType::None && HashedType != EPropertyBagPropertyType::Struct;
				};
				const bool bCanShow = Type != EPropertyBagPropertyType::None
					&& (Container != EPropertyBagContainerType::Set || IsHashable(Type))
					&& (Container != EPropertyBagContainerType::Map || IsHashable(KeyType));
				if (Name.IsNone() || !bCanShow)
				{
					continue;
				}

				Descs.Emplace(Key, Container, Type, TypeObject, CPF_Edit, KeyType, KeyTypeObject);
			}

			return GetOrCreateBag(Descs, TypePath);
		}

		void SetBagValueType(const FFieldDesc& Field, EPropertyBagPropertyType& OutType, const UObject*& OutTypeObject)
		{
			using EType = EPropertyBagPropertyType;
			static constexpr EType IntTypes[] = { EType::Int8, EType::Int16, EType::None, EType::Int32, EType::None, EType::None, EType::None, EType::Int64 };
			static constexpr EType UIntTypes[] = { EType::Byte, EType::UInt16, EType::None, EType::UInt32, EType::None, EType::None, EType::None, EType::UInt64 };

			switch (Field.Kind)
			{
			case EFieldKind::Bool:
				OutType = EType::Bool;
				break;
			case EFieldKind::Int:
				OutType = IntTypes[Field.Size - 1];
				break;
			case EFieldKind::Enum:
				// Bags only hold byte enums.
				if (const UEnum* Enum = Field.Size == 1 ? FindByPath<UEnum>(Field.TypePath) : nullptr)
				{
					OutType = EType::Enum;
					OutTypeObject = Enum;
					break;
				}
				OutType = UIntTypes[Field.Size - 1];
				break;
			case EFieldKind::UInt:
				OutType = UIntTypes[Field.Size - 1];
				break;
			case EFieldKind::Float:
				OutType = Field.Size == 4 ? EType::Float : EType::Double;
				break;
			case EFieldKind::Name:
				OutType = EType::Name;
				break;
			case EFieldKind::String:
			case EFieldKind::Reference:
				OutType = EType::String;
				break;
			case EFieldKind::Struct:
				OutType = EType::Struct;
				OutTypeObject = FindLocalNestedStruct(Field);
				if (!OutTypeObject)
				{
					OutTypeObject = BuildBag(Field.Children, Field.TypePath);
				}
				break;
			case EFieldKind::InstancedStruct:
				OutType = EType::Struct;
				OutTypeObject = FInstancedStruct::StaticStruct();
				break;
			default:
				// Arrays of arrays can't be declared, so a recording never holds them.
				OutType = EType::None;
				break;
			}
		}

		/** Bags built for recorded structs, by hash and type. Bags are only created on the game thread. */
		const UScriptStruct* FindOrBuildBag(uint32 Hash, FName TypePath)
		{
			if (!IsInGameThread())
			{
				return nullptr;
			}

			// Bags built with p.Chaos.VD.Tool.ShowTracedStructsAsPropertyBags on have no local nested structs, so they are kept apart.
			static TMap<TPair<uint32, FName>, const UPropertyBag*> BagsByMode[2];
			TMap<TPair<uint32, FName>, const UPropertyBag*>& Bags = BagsByMode[bShowTracedStructsAsPropertyBags ? 1 : 0];
			const TPair<uint32, FName> Key(Hash, TypePath);
			if (const UPropertyBag* const* Found = Bags.Find(Key))
			{
				return *Found;
			}

			const TSharedPtr<const FStructDesc> Description = FDescriptionTable::Get().Find(Hash);
			return Description ? Bags.Add(Key, BuildBag(Description->Fields, TypePath.ToString())) : nullptr;
		}

		/** Reads a recorded field into a local one. Local is null when the field is skipped. */
		struct FReadStep
		{
			const FFieldDesc* Recorded = nullptr;
			const FProperty* Local = nullptr;
			uint32 Offset = 0;

			/** Struct: the steps for its fields. Array: the step for one element. */
			TArray<FReadStep> Children;

			/** InstancedStruct: see FOp. */
			FName BaseStructPath;

			/** A local enum: the values it may hold. */
			TOptional<FEnumValues> EnumValues;
		};

		/** How a struct described by a recording is read into a struct that differs from it. */
		struct FTranslation
		{
			TSharedPtr<const FStructDesc> Recorded;
			TArray<FReadStep> Steps;
			const FField* ChildProperties = nullptr;
			int32 PropertiesSize = 0;
		};

		void PlanStruct(TConstArrayView<FFieldDesc> RecordedFields, const UStruct& LocalStruct, TArray<FReadStep>& OutSteps);

		/** Matches a recorded field to a local field of the same name, when the value can be carried over. */
		void PlanField(const FFieldDesc& Recorded, const FProperty& Local, uint32 Offset, FReadStep& Step)
		{
			const FStructProperty* LocalStruct = CastField<FStructProperty>(&Local);
			const bool bLocalIsInstancedStruct = LocalStruct && LocalStruct->Struct == FInstancedStruct::StaticStruct();
			const FNumericProperty* LocalNumber = Local.IsA<FEnumProperty>() ? static_cast<const FEnumProperty&>(Local).GetUnderlyingProperty() : CastField<FNumericProperty>(&Local);

			// Plans the elements of a container, which match if every recorded child does.
			const auto PlanElements = [&Recorded, &Step](std::initializer_list<const FProperty*> LocalInners)
			{
				int32 Index = 0;
				for (const FProperty* LocalInner : LocalInners)
				{
					FReadStep& Element = Step.Children.AddDefaulted_GetRef();
					Element.Recorded = &Recorded.Children[Index++];
					PlanField(*Element.Recorded, *LocalInner, 0, Element);
					if (!Element.Local)
					{
						return false;
					}
				}
				return true;
			};

			bool bMatches = false;
			switch (Recorded.Kind)
			{
			case EFieldKind::Bool:
				bMatches = Local.IsA<FBoolProperty>();
				break;
			case EFieldKind::Float:
				bMatches = LocalNumber && LocalNumber->IsFloatingPoint();
				break;
			case EFieldKind::Int:
			case EFieldKind::UInt:
			case EFieldKind::Enum:
				bMatches = LocalNumber != nullptr;
				if (const UEnum* Enum = bMatches ? GetPropertyEnum(Local) : nullptr)
				{
					Step.EnumValues.Emplace(*Enum);
				}
				break;
			case EFieldKind::Name:
				bMatches = Local.IsA<FNameProperty>();
				break;
			case EFieldKind::String:
			case EFieldKind::Reference:
				// References can't be resolved in the viewer, so they're only read as text.
				bMatches = Local.IsA<FStrProperty>();
				break;
			case EFieldKind::Struct:
				if (LocalStruct && !bLocalIsInstancedStruct)
				{
					PlanStruct(Recorded.Children, *LocalStruct->Struct, Step.Children);
					bMatches = true;
				}
				break;
			case EFieldKind::Array:
				if (const FArrayProperty* LocalArray = CastField<FArrayProperty>(&Local))
				{
					bMatches = PlanElements({ LocalArray->Inner });
				}
				break;
			case EFieldKind::Set:
				if (const FSetProperty* LocalSet = CastField<FSetProperty>(&Local))
				{
					bMatches = PlanElements({ LocalSet->GetElementProperty() });
				}
				break;
			case EFieldKind::Map:
				if (const FMapProperty* LocalMap = CastField<FMapProperty>(&Local))
				{
					bMatches = PlanElements({ LocalMap->GetKeyProperty(), LocalMap->GetValueProperty() });
				}
				break;
			case EFieldKind::Optional:
				// An optional that is set can also be read into a field that isn't optional.
				if (const FOptionalProperty* LocalOptional = CastField<FOptionalProperty>(&Local))
				{
					bMatches = PlanElements({ LocalOptional->GetValueProperty() });
				}
				else
				{
					bMatches = PlanElements({ &Local });
				}
				break;
			case EFieldKind::InstancedStruct:
				bMatches = bLocalIsInstancedStruct;
				Step.BaseStructPath = GetBaseStructPath(Local);
				break;
			default:
				break;
			}

			if (bMatches)
			{
				Step.Local = &Local;
				Step.Offset = Offset;
			}
			else
			{
				Step.Children.Reset();
			}
		}

		void PlanStruct(TConstArrayView<FFieldDesc> RecordedFields, const UStruct& LocalStruct, TArray<FReadStep>& OutSteps)
		{
			TMap<FName, TPair<const FProperty*, uint32>> LocalFields;
			for (TFieldIterator<FProperty> It(&LocalStruct); It; ++It)
			{
				const FProperty& Property = **It;
				if (!Property.IsEditorOnlyProperty())
				{
					for (int32 Index = 0; Index < Property.ArrayDim; ++Index)
					{
						LocalFields.Add(GetFieldKey(Property.GetFName(), Index), { &Property, Property.GetOffset_ForInternal() + Index * Property.GetElementSize() });
					}
				}
			}

			TMap<FName, int32> Indices;
			OutSteps.Reserve(RecordedFields.Num());
			for (const FFieldDesc& Recorded : RecordedFields)
			{
				FReadStep& Step = OutSteps.AddDefaulted_GetRef();
				Step.Recorded = &Recorded;

				const FName Name = Recorded.GetName();
				if (const TPair<const FProperty*, uint32>* Local = LocalFields.Find(GetFieldKey(Name, Indices.FindOrAdd(Name)++)))
				{
					PlanField(Recorded, *Local->Key, Local->Value, Step);
				}
			}
		}

		/** Translations are built the first time a recorded struct is read into a struct that differs from it. */
		class FTranslationCache
		{
		public:
			static FTranslationCache& Get()
			{
				static FTranslationCache Cache;
				return Cache;
			}

			TSharedPtr<const FTranslation> Find(uint32 Hash, const UScriptStruct& Struct)
			{
				const bool bCache = CanCache(Struct);
				const TPair<uint32, const UScriptStruct*> Key(Hash, &Struct);
				if (bCache)
				{
					FReadScopeLock ReadLock(Lock);
					if (const TSharedRef<const FTranslation>* Found = Translations.Find(Key))
					{
						if ((*Found)->ChildProperties == Struct.ChildProperties && (*Found)->PropertiesSize == Struct.GetPropertiesSize())
						{
							return Found->ToSharedPtr();
						}
					}
				}

				TSharedPtr<const FStructDesc> Recorded = FDescriptionTable::Get().Find(Hash);
				if (!Recorded)
				{
					return nullptr;
				}

				TSharedRef<FTranslation> Translation = MakeShared<FTranslation>();
				Translation->Recorded = Recorded;
				Translation->ChildProperties = Struct.ChildProperties;
				Translation->PropertiesSize = Struct.GetPropertiesSize();
				PlanStruct(Recorded->Fields, Struct, Translation->Steps);

				if (bCache)
				{
					FWriteScopeLock WriteLock(Lock);
					Translations.Add(Key, Translation);
				}
				return Translation;
			}

		private:
			FRWLock Lock;
			TMap<TPair<uint32, const UScriptStruct*>, TSharedRef<const FTranslation>> Translations;
		};

		void WriteFields(FArchive& Ar, const FLayout& Layout, const uint8* Data);
		bool ReadFields(FArchive& Ar, const FLayout& Layout, uint8* Data);
		bool ReadSteps(FArchive& Ar, TConstArrayView<FReadStep> Steps, uint8* Data);

		/** Writes the layout hash then the fields, which is the format of every struct, including the ones inside instanced structs. */
		void WriteHashAndFields(FArchive& Ar, const FLayout& Layout, const void* Data)
		{
			TraceDescription(Layout);
			uint32 Hash = Layout.Hash;
			Ar << Hash;
			WriteFields(Ar, Layout, static_cast<const uint8*>(Data));
		}

		/**
		 * Reads what WriteHashAndFields wrote into Data, an instance of Struct. Bytes written for the struct as it is now are
		 * copied straight in. Bytes written for another version of it are matched field by field, using the description the
		 * recording holds. False when there is no such description, or when the bytes are malformed.
		 */
		bool ReadHashAndFields(FArchive& Ar, const UScriptStruct& Struct, uint8* Data)
		{
			uint32 Hash = 0;
			Ar << Hash;
			if (Ar.IsError())
			{
				return false;
			}

			const TSharedRef<const FLayout> Layout = FLayoutCache::Get().Find(Struct);
			if (Hash == Layout->Hash)
			{
				return ReadFields(Ar, *Layout, Data);
			}

			const TSharedPtr<const FTranslation> Translation = FTranslationCache::Get().Find(Hash, Struct);
			return Translation && ReadSteps(Ar, Translation->Steps, Data);
		}

		uint32 PeekHash(FArchive& Ar)
		{
			if (GetBytesLeft(Ar) < int64(sizeof(uint32)))
			{
				return 0;
			}

			const int64 Position = Ar.Tell();
			uint32 Hash = 0;
			Ar << Hash;
			Ar.Seek(Position);
			return Hash;
		}

		void WriteInstancedStruct(FArchive& Ar, const FInstancedStruct& Instance)
		{
			const UScriptStruct* Struct = Instance.GetScriptStruct();
			const TSharedPtr<const FLayout> Layout = Struct ? FLayoutCache::Get().Find(*Struct).ToSharedPtr() : nullptr;

			FName TypePath = Layout ? Layout->TypePath : NAME_None;
			Ar << TypePath;
			if (!Layout)
			{
				return;
			}

			// The size goes first, so a reader that can't read the type can skip over it.
			const int64 SizePosition = Ar.Tell();
			uint32 Size = 0;
			Ar << Size;
			WriteHashAndFields(Ar, *Layout, Instance.GetMemory());

			const int64 EndPosition = Ar.Tell();
			Size = static_cast<uint32>(EndPosition - SizePosition - sizeof(Size));
			Ar.Seek(SizePosition);
			Ar << Size;
			Ar.Seek(EndPosition);
		}

		/**
		 * The type that shows a struct CVD may create. When the recorded fields include object references, a bag of the struct's
		 * fields shows them as text, since the struct's own object fields can't.
		 */
		const UScriptStruct* FindShownType(const UScriptStruct& Struct, uint32 Hash)
		{
			const TSharedPtr<const FStructDesc> Description = FDescriptionTable::Get().Find(Hash);
			const UScriptStruct* Mirror = Description && Description->bHasReferences ? FindOrBuildMirrorBag(Struct) : nullptr;
			return Mirror ? Mirror : &Struct;
		}

		/** A bag of the recorded fields when Struct changed since the recording, so fields it no longer has still show. */
		const UScriptStruct* FindChangedStructBag(const UScriptStruct& Struct, uint32 Hash, FName TypePath)
		{
			return Hash != FLayoutCache::Get().Find(Struct)->Hash ? FindOrBuildBag(Hash, TypePath) : nullptr;
		}

		const UScriptStruct* FindAllowedInstancedType(FName TypePath, FName BaseStructPath)
		{
			const UScriptStruct* Struct = FindObject<UScriptStruct>(nullptr, *TypePath.ToString());
			if (!Struct)
			{
				return nullptr;
			}

			if (IsAllowed(*Struct))
			{
				return Struct;
			}

			if (!BaseStructPath.IsNone())
			{
				const UScriptStruct* BaseStruct = FindObject<UScriptStruct>(nullptr, *BaseStructPath.ToString());
				if (BaseStruct && Struct->IsChildOf(BaseStruct))
				{
					return Struct;
				}
			}
			return nullptr;
		}

		bool ReadInstancedStruct(FArchive& Ar, FName BaseStructPath, FInstancedStruct& Instance)
		{
			FName TypePath;
			Ar << TypePath;
			if (TypePath.IsNone())
			{
				Instance.Reset();
				return !Ar.IsError();
			}

			uint32 Size = 0;
			Ar << Size;
			const int64 EndPosition = Ar.Tell() + Size;

			// Instanced structs can hold instanced structs, so a recording could nest them deep enough to run out of stack.
			static constexpr int32 MaxDepth = 16;
			static thread_local int32 Depth = 0;
			if (Ar.IsError() || Size > GetBytesLeft(Ar) || Depth >= MaxDepth)
			{
				// Malformed, so the instanced structs holding this one must not skip it either.
				Ar.SetError();
				return false;
			}
			TGuardValue<int32> DepthGuard(Depth, Depth + 1);

			// A type CVD may create, otherwise a bag holding the recorded fields.
			const UScriptStruct* Struct = bShowTracedStructsAsPropertyBags ? nullptr : FindAllowedInstancedType(TypePath, BaseStructPath);
			if (Size >= sizeof(uint32))
			{
				const uint32 Hash = PeekHash(Ar);
				if (!Struct)
				{
					Struct = FindOrBuildBag(Hash, TypePath);
				}
				else if (const UScriptStruct* ChangedBag = FindChangedStructBag(*Struct, Hash, TypePath))
				{
					Struct = ChangedBag;
				}
				else
				{
					Struct = FindShownType(*Struct, Hash);
				}
			}

			if (Struct)
			{
				if (Instance.GetScriptStruct() != Struct)
				{
					Instance.InitializeAs(Struct);
				}
				if (ReadHashAndFields(Ar, *Struct, Instance.GetMutableMemory()))
				{
					if (Ar.Tell() == EndPosition)
					{
						return true;
					}
					Ar.SetError();
					return false;
				}
			}

			// Not a type we can show: skip it and keep reading the rest.
			Instance.Reset();
			if (Ar.IsError())
			{
				return false;
			}
			Ar.Seek(EndPosition);
			return true;
		}

		/** The object a reference field points at. Never loads an object, and pins weak pointers, since recording can run on any thread. */
		const UObject* GetReferencedObject(const FProperty& Property, const uint8* Field, TStrongObjectPtr<UObject>& OutPinned)
		{
			if (const FWeakObjectProperty* WeakProperty = CastField<FWeakObjectProperty>(&Property))
			{
				OutPinned = WeakProperty->GetPropertyValue(Field).Pin();
				return OutPinned.Get();
			}
			if (const FInterfaceProperty* InterfaceProperty = CastField<FInterfaceProperty>(&Property))
			{
				return InterfaceProperty->GetPropertyValue(Field).GetObject();
			}
			const TObjectPtr<UObject>& Object = static_cast<const FObjectProperty&>(Property).GetPropertyValue(Field);
			return Object.IsResolved() ? Object.Get() : nullptr;
		}

		/** Writes what identifies the referenced object: its class name, then the names of its outer and of the object. Only the class name, None, when there is no object. */
		void WriteReference(FArchive& Ar, const FProperty& Property, const uint8* Field)
		{
			TStrongObjectPtr<UObject> Pinned;
			const UObject* Object = GetReferencedObject(Property, Field, Pinned);
			FName ClassName = IsValid(Object) ? Object->GetClass()->GetFName() : NAME_None;
			Ar << ClassName;
			if (!ClassName.IsNone())
			{
				FName OuterName = Object->GetOuter() ? Object->GetOuter()->GetFName() : NAME_None;
				FName ObjectName = Object->GetFName();
				Ar << OuterName << ObjectName;
			}
		}

		/** Reads what WriteReference wrote. OutText, if given, gets it as "Outer.Object (Class)", or is emptied when there was no object. */
		bool ReadReference(FArchive& Ar, FString* OutText)
		{
			FName ClassName;
			Ar << ClassName;
			FName OuterName;
			FName ObjectName;
			if (!ClassName.IsNone())
			{
				Ar << OuterName << ObjectName;
			}
			if (OutText && !Ar.IsError())
			{
				*OutText = ClassName.IsNone() ? FString()
					: OuterName.IsNone() ? FString::Printf(TEXT("%s (%s)"), *ObjectName.ToString(), *ClassName.ToString())
					: FString::Printf(TEXT("%s.%s (%s)"), *OuterName.ToString(), *ObjectName.ToString(), *ClassName.ToString());
			}
			return !Ar.IsError();
		}

		bool SkipField(FArchive& Ar, const FFieldDesc& Field)
		{
			if (Field.bFixedSize)
			{
				if (Field.MinSize > GetBytesLeft(Ar))
				{
					return false;
				}
				Ar.Seek(Ar.Tell() + Field.MinSize);
				return true;
			}

			switch (Field.Kind)
			{
			case EFieldKind::Name:
				{
					FName Name;
					Ar << Name;
				}
				break;
			case EFieldKind::Reference:
				return ReadReference(Ar, /* OutText = */ nullptr);
			case EFieldKind::String:
				{
					FString String;
					if (!StringFits(Ar))
					{
						return false;
					}
					Ar << String;
				}
				break;
			case EFieldKind::Struct:
				for (const FFieldDesc& Child : Field.Children)
				{
					if (!SkipField(Ar, Child))
					{
						return false;
					}
				}
				break;
			case EFieldKind::Array:
			case EFieldKind::Set:
			case EFieldKind::Map:
				{
					// An element is one child, or a key and a value.
					int64 ElementSize = 0;
					bool bFixedElement = true;
					for (const FFieldDesc& Child : Field.Children)
					{
						ElementSize += Child.MinSize;
						bFixedElement &= Child.bFixedSize;
					}

					int32 Num = 0;
					Ar << Num;
					if (Ar.IsError() || Num < 0 || Num * ElementSize > GetBytesLeft(Ar))
					{
						return false;
					}
					if (bFixedElement)
					{
						Ar.Seek(Ar.Tell() + Num * ElementSize);
					}
					else
					{
						for (int32 Index = 0; Index < Num; ++Index)
						{
							for (const FFieldDesc& Child : Field.Children)
							{
								if (!SkipField(Ar, Child))
								{
									return false;
								}
							}
						}
					}
				}
				break;
			case EFieldKind::Optional:
				{
					uint8 bIsSet = 0;
					Ar << bIsSet;
					if (bIsSet != 0 && !SkipField(Ar, Field.Children[0]))
					{
						return false;
					}
				}
				break;
			case EFieldKind::InstancedStruct:
				{
					FName TypePath;
					Ar << TypePath;
					if (!TypePath.IsNone())
					{
						uint32 Size = 0;
						Ar << Size;
						if (Ar.IsError() || Size > GetBytesLeft(Ar))
						{
							return false;
						}
						Ar.Seek(Ar.Tell() + Size);
					}
				}
				break;
			default:
				return false;
			}
			return !Ar.IsError();
		}

		/** Reads a recorded number into a local number of any size, converting it. */
		void ReadNumber(FArchive& Ar, const FFieldDesc& Recorded, const FProperty& Local, const FEnumValues* EnumValues, uint8* Field)
		{
			uint8 Bytes[8] = {};
			Ar.Serialize(Bytes, Recorded.Size);

			const FNumericProperty& Number = GetNumber(Local);
			if (Recorded.Kind == EFieldKind::Float)
			{
				const double Value = Recorded.Size == sizeof(float) ? double(*reinterpret_cast<const float*>(Bytes)) : *reinterpret_cast<const double*>(Bytes);
				Number.SetFloatingPointPropertyValue(Field, Value);
				return;
			}

			uint64 Value = 0;
			FMemory::Memcpy(&Value, Bytes, Recorded.Size);
			const bool bIsSigned = Recorded.Kind == EFieldKind::Int;
			if (bIsSigned && Recorded.Size < sizeof(Value))
			{
				// Sign extend.
				const uint32 Shift = 64 - Recorded.Size * 8;
				Value = static_cast<uint64>(static_cast<int64>(Value << Shift) >> Shift);
			}

			if (Number.IsFloatingPoint())
			{
				Number.SetFloatingPointPropertyValue(Field, bIsSigned ? double(static_cast<int64>(Value)) : double(Value));
			}
			else if (bIsSigned)
			{
				Number.SetIntPropertyValue(Field, static_cast<int64>(Value));
			}
			else
			{
				Number.SetIntPropertyValue(Field, Value);
			}

			if (EnumValues)
			{
				SanitizeEnum(Number, *EnumValues, Field);
			}
		}

		bool ReadStep(FArchive& Ar, const FReadStep& Step, uint8* Field)
		{
			const FFieldDesc& Recorded = *Step.Recorded;
			switch (Recorded.Kind)
			{
			case EFieldKind::Bool:
				{
					uint8 bValue = 0;
					Ar << bValue;
					static_cast<const FBoolProperty*>(Step.Local)->SetPropertyValue(Field, bValue != 0);
				}
				break;
			case EFieldKind::Int:
			case EFieldKind::UInt:
			case EFieldKind::Float:
			case EFieldKind::Enum:
				ReadNumber(Ar, Recorded, *Step.Local, Step.EnumValues.GetPtrOrNull(), Field);
				break;
			case EFieldKind::Name:
				Ar << *reinterpret_cast<FName*>(Field);
				break;
			case EFieldKind::String:
				if (!StringFits(Ar))
				{
					return false;
				}
				Ar << *reinterpret_cast<FString*>(Field);
				break;
			case EFieldKind::Reference:
				return ReadReference(Ar, reinterpret_cast<FString*>(Field));
			case EFieldKind::Struct:
				return ReadSteps(Ar, Step.Children, Field);
			case EFieldKind::Array:
				{
					int32 Num = 0;
					if (!ReadCount(Ar, Recorded.Children[0].MinSize, *Step.Local, Num))
					{
						return false;
					}

					FScriptArrayHelper Array(static_cast<const FArrayProperty*>(Step.Local), Field);
					Array.Resize(Num);
					for (int32 Index = 0; Index < Num; ++Index)
					{
						if (!ReadStep(Ar, Step.Children[0], Array.GetRawPtr(Index)))
						{
							return false;
						}
					}
				}
				break;
			case EFieldKind::Set:
				{
					int32 Num = 0;
					if (!ReadCount(Ar, Recorded.Children[0].MinSize, *Step.Local, Num))
					{
						return false;
					}

					FScriptSetHelper Set(static_cast<const FSetProperty*>(Step.Local), Field);
					Set.EmptyElements(Num);
					bool bRead = true;
					for (int32 Index = 0; bRead && Index < Num; ++Index)
					{
						bRead = ReadStep(Ar, Step.Children[0], Set.GetElementPtr(Set.AddDefaultValue_Invalid_NeedsRehash()));
					}
					// Rehashed even after a failure, so the set stays usable.
					Set.Rehash();
					return bRead && !Ar.IsError();
				}
			case EFieldKind::Map:
				{
					int32 Num = 0;
					if (!ReadCount(Ar, Recorded.Children[0].MinSize + Recorded.Children[1].MinSize, *Step.Local, Num))
					{
						return false;
					}

					FScriptMapHelper Map(static_cast<const FMapProperty*>(Step.Local), Field);
					Map.EmptyValues(Num);
					bool bRead = true;
					for (int32 Index = 0; bRead && Index < Num; ++Index)
					{
						const int32 Pair = Map.AddDefaultValue_Invalid_NeedsRehash();
						bRead = ReadStep(Ar, Step.Children[0], Map.GetKeyPtr(Pair)) && ReadStep(Ar, Step.Children[1], Map.GetValuePtr(Pair));
					}
					Map.Rehash();
					return bRead && !Ar.IsError();
				}
			case EFieldKind::Optional:
				{
					uint8 bIsSet = 0;
					Ar << bIsSet;
					const FOptionalProperty* LocalOptional = CastField<FOptionalProperty>(Step.Local);
					if (bIsSet == 0)
					{
						if (LocalOptional)
						{
							LocalOptional->MarkUnset(Field);
						}
						break;
					}
					uint8* Value = LocalOptional ? static_cast<uint8*>(LocalOptional->MarkSetAndGetInitializedValuePointerToReplace(Field)) : Field;
					return ReadStep(Ar, Step.Children[0], Value);
				}
			case EFieldKind::InstancedStruct:
				return ReadInstancedStruct(Ar, Step.BaseStructPath, *reinterpret_cast<FInstancedStruct*>(Field));
			default:
				return false;
			}
			return !Ar.IsError();
		}

		bool ReadSteps(FArchive& Ar, TConstArrayView<FReadStep> Steps, uint8* Data)
		{
			for (const FReadStep& Step : Steps)
			{
				const bool bRead = Step.Local ? ReadStep(Ar, Step, Data + Step.Offset) : SkipField(Ar, *Step.Recorded);
				if (!bRead || Ar.IsError())
				{
					return false;
				}
			}
			return true;
		}

		/** Writes an array, set, map or optional: a count or a set flag, then the elements. */
		void WriteContainer(FArchive& Ar, const FOp& Op, uint8* Field)
		{
			const FLayout& Element = *Op.Element;
			switch (Op.Kind)
			{
			case EOpKind::Array:
				{
					FScriptArrayHelper Array(static_cast<const FArrayProperty*>(Op.Property), Field);
					int32 Num = Array.Num();
					Ar << Num;
					if (Element.bIsSingleRun)
					{
						Ar.Serialize(Array.GetRawPtr(), Num * Element.MinWrittenSize);
						break;
					}
					for (int32 Index = 0; Index < Num; ++Index)
					{
						WriteFields(Ar, Element, Array.GetRawPtr(Index));
					}
				}
				break;
			case EOpKind::Set:
				{
					FScriptSetHelper Set(static_cast<const FSetProperty*>(Op.Property), Field);
					int32 Num = Set.Num();
					Ar << Num;
					for (int32 Index = 0, Left = Num; Left > 0; ++Index)
					{
						if (Set.IsValidIndex(Index))
						{
							WriteFields(Ar, Element, Set.GetElementPtr(Index));
							--Left;
						}
					}
				}
				break;
			case EOpKind::Map:
				{
					FScriptMapHelper Map(static_cast<const FMapProperty*>(Op.Property), Field);
					int32 Num = Map.Num();
					Ar << Num;
					for (int32 Index = 0, Left = Num; Left > 0; ++Index)
					{
						if (Map.IsValidIndex(Index))
						{
							WriteFields(Ar, Element, Map.GetKeyPtr(Index));
							WriteFields(Ar, *Op.Value, Map.GetValuePtr(Index));
							--Left;
						}
					}
				}
				break;
			case EOpKind::Optional:
				{
					const FOptionalProperty* Optional = static_cast<const FOptionalProperty*>(Op.Property);
					uint8 bIsSet = Optional->IsSet(Field) ? 1 : 0;
					Ar << bIsSet;
					if (bIsSet)
					{
						WriteFields(Ar, Element, static_cast<const uint8*>(Optional->GetValuePointerForRead(Field)));
					}
				}
				break;
			default:
				break;
			}
		}

		bool ReadContainer(FArchive& Ar, const FOp& Op, uint8* Field)
		{
			const FLayout& Element = *Op.Element;
			switch (Op.Kind)
			{
			case EOpKind::Array:
				{
					int32 Num = 0;
					if (!ReadCount(Ar, Element.MinWrittenSize, *Op.Property, Num))
					{
						return false;
					}

					FScriptArrayHelper Array(static_cast<const FArrayProperty*>(Op.Property), Field);
					Array.Resize(Num);
					if (Element.bIsSingleRun)
					{
						Ar.Serialize(Array.GetRawPtr(), Num * Element.MinWrittenSize);
						return !Ar.IsError();
					}
					for (int32 Index = 0; Index < Num; ++Index)
					{
						if (!ReadFields(Ar, Element, Array.GetRawPtr(Index)))
						{
							return false;
						}
					}
					return true;
				}
			case EOpKind::Set:
				{
					int32 Num = 0;
					if (!ReadCount(Ar, Element.MinWrittenSize, *Op.Property, Num))
					{
						return false;
					}

					FScriptSetHelper Set(static_cast<const FSetProperty*>(Op.Property), Field);
					Set.EmptyElements(Num);
					bool bRead = true;
					for (int32 Index = 0; bRead && Index < Num; ++Index)
					{
						bRead = ReadFields(Ar, Element, Set.GetElementPtr(Set.AddDefaultValue_Invalid_NeedsRehash()));
					}
					// Rehashed even after a failure, so the set stays usable.
					Set.Rehash();
					return bRead;
				}
			case EOpKind::Map:
				{
					int32 Num = 0;
					if (!ReadCount(Ar, Element.MinWrittenSize + Op.Value->MinWrittenSize, *Op.Property, Num))
					{
						return false;
					}

					FScriptMapHelper Map(static_cast<const FMapProperty*>(Op.Property), Field);
					Map.EmptyValues(Num);
					bool bRead = true;
					for (int32 Index = 0; bRead && Index < Num; ++Index)
					{
						const int32 Pair = Map.AddDefaultValue_Invalid_NeedsRehash();
						bRead = ReadFields(Ar, Element, Map.GetKeyPtr(Pair)) && ReadFields(Ar, *Op.Value, Map.GetValuePtr(Pair));
					}
					Map.Rehash();
					return bRead;
				}
			case EOpKind::Optional:
				{
					const FOptionalProperty* Optional = static_cast<const FOptionalProperty*>(Op.Property);
					uint8 bIsSet = 0;
					Ar << bIsSet;
					if (bIsSet == 0)
					{
						Optional->MarkUnset(Field);
						return !Ar.IsError();
					}
					return ReadFields(Ar, Element, static_cast<uint8*>(Optional->MarkSetAndGetInitializedValuePointerToReplace(Field)));
				}
			default:
				return false;
			}
		}

		void WriteFields(FArchive& Ar, const FLayout& Layout, const uint8* Data)
		{
			for (const FOp& Op : Layout.Ops)
			{
				// Archives take non-const references even when saving.
				uint8* Field = const_cast<uint8*>(Data) + Op.Offset;

				switch (Op.Kind)
				{
				case EOpKind::Bytes:
					Ar.Serialize(Field, Op.Size);
					break;
				case EOpKind::Bool:
					{
						uint8 bValue = static_cast<const FBoolProperty*>(Op.Property)->GetPropertyValue(Field) ? 1 : 0;
						Ar << bValue;
					}
					break;
				case EOpKind::Name:
					Ar << *reinterpret_cast<FName*>(Field);
					break;
				case EOpKind::String:
					Ar << *reinterpret_cast<FString*>(Field);
					break;
				case EOpKind::Reference:
					WriteReference(Ar, *Op.Property, Field);
					break;
				case EOpKind::Array:
				case EOpKind::Set:
				case EOpKind::Map:
				case EOpKind::Optional:
					WriteContainer(Ar, Op, Field);
					break;
				case EOpKind::InstancedStruct:
					WriteInstancedStruct(Ar, *reinterpret_cast<const FInstancedStruct*>(Field));
					break;
				}
			}
		}

		bool ReadFields(FArchive& Ar, const FLayout& Layout, uint8* Data)
		{
			for (const FOp& Op : Layout.Ops)
			{
				uint8* Field = Data + Op.Offset;

				switch (Op.Kind)
				{
				case EOpKind::Bytes:
					Ar.Serialize(Field, Op.Size);
					break;
				case EOpKind::Bool:
					{
						uint8 bValue = 0;
						Ar << bValue;
						static_cast<const FBoolProperty*>(Op.Property)->SetPropertyValue(Field, bValue != 0);
					}
					break;
				case EOpKind::Name:
					Ar << *reinterpret_cast<FName*>(Field);
					break;
				case EOpKind::String:
					if (!StringFits(Ar))
					{
						return false;
					}
					Ar << *reinterpret_cast<FString*>(Field);
					break;
				case EOpKind::Reference:
					// A struct of this version keeps its own value: the recorded object only exists in the recorded process.
					if (!ReadReference(Ar, /* OutText = */ nullptr))
					{
						return false;
					}
					break;
				case EOpKind::Array:
				case EOpKind::Set:
				case EOpKind::Map:
				case EOpKind::Optional:
					if (!ReadContainer(Ar, Op, Field))
					{
						return false;
					}
					break;
				case EOpKind::InstancedStruct:
					if (!ReadInstancedStruct(Ar, Op.BaseStructPath, *reinterpret_cast<FInstancedStruct*>(Field)))
					{
						return false;
					}
					break;
				}

				if (Ar.IsError())
				{
					return false;
				}
			}

			// A recording can hold any byte for a bool, but a C++ bool must be 0 or 1.
			for (const uint32 BoolOffset : Layout.BoolOffsets)
			{
				Data[BoolOffset] = Data[BoolOffset] != 0 ? 1 : 0;
			}

			for (const FEnumField& EnumField : Layout.EnumFields)
			{
				SanitizeEnum(*EnumField.Number, EnumField.Values, Data + EnumField.Offset);
			}

			return true;
		}
	}

	void WriteStruct(FArchive& Ar, const UScriptStruct& Struct, const void* Data)
	{
		using namespace TracedStructPrivate;
		WriteHashAndFields(Ar, *FLayoutCache::Get().Find(Struct), Data);
	}

	bool ReadStruct(FArchive& Ar, const UScriptStruct& Struct, void* Data)
	{
		using namespace TracedStructPrivate;

		// A string, or a name stored as a string, can't claim more characters than there are bytes left.
		TGuardValue<int64> MaxSerializeSize(Ar.ArMaxSerializeSize, FMath::Max<int64>(GetBytesLeft(Ar), 1));
		TGuardValue<int64> AllocationLeft(ReadAllocationLeft, MaxReadAllocation);

		if (!ReadHashAndFields(Ar, Struct, static_cast<uint8*>(Data)))
		{
			Ar.SetError();
			return false;
		}
		return true;
	}

	bool SkipStruct(FArchive& Ar)
	{
		using namespace TracedStructPrivate;

		TGuardValue<int64> MaxSerializeSize(Ar.ArMaxSerializeSize, FMath::Max<int64>(GetBytesLeft(Ar), 1));

		uint32 Hash = 0;
		Ar << Hash;
		const TSharedPtr<const FStructDesc> Description = Ar.IsError() ? nullptr : FDescriptionTable::Get().Find(Hash);
		bool bSkipped = Description.IsValid();
		for (int32 Index = 0; bSkipped && Index < Description->Fields.Num(); ++Index)
		{
			bSkipped = SkipField(Ar, Description->Fields[Index]);
		}

		if (!bSkipped)
		{
			Ar.SetError();
		}
		return bSkipped;
	}

	void WriteTracedStructDescription(FArchive& Ar, const UScriptStruct& Struct)
	{
		using namespace TracedStructPrivate;
		const TSharedRef<const FLayout> Layout = FLayoutCache::Get().Find(Struct);
		Ar.Serialize(const_cast<uint8*>(Layout->Description.GetData()), Layout->Description.Num());
	}

	bool LoadTracedStructDescription(FArchive& Ar)
	{
		using namespace TracedStructPrivate;

		TGuardValue<int64> MaxSerializeSize(Ar.ArMaxSerializeSize, FMath::Max<int64>(GetBytesLeft(Ar), 1));

		uint32 Hash = 0;
		Ar << Hash;

		TSharedRef<FStructDesc> Description = MakeShared<FStructDesc>();
		int32 FieldsLeft = MaxDescribedFields;
		if (!ReadFieldDescs(Ar, Description->Fields, 0, FieldsLeft) || HashFields(Description->Fields) != Hash)
		{
			Ar.SetError();
			return false;
		}

		Description->bHasReferences = HasReferences(Description->Fields);
		FDescriptionTable::Get().Add(Hash, Description);
		return true;
	}

	void ResetTracedStructDescriptions()
	{
		++TracedStructPrivate::RecordingSession;
	}

	FName GetTracedStructPath(const UScriptStruct& Struct)
	{
		// Non-native layouts aren't cached, so don't build one just for its path.
		if ((Struct.StructFlags & STRUCT_Native) == 0)
		{
			return FName(Struct.GetPathName());
		}
		return TracedStructPrivate::FLayoutCache::Get().Find(Struct)->TypePath;
	}

	const UScriptStruct* FindRecordedStructType(FName TypePath, FArchive& Ar)
	{
		using namespace TracedStructPrivate;

		if (TypePath.IsNone())
		{
			return nullptr;
		}

		const UScriptStruct* Struct = FindObject<UScriptStruct>(nullptr, *TypePath.ToString());
		const uint32 Hash = PeekHash(Ar);
		const bool bAllowed = Struct && IsAllowed(*Struct) && !bShowTracedStructsAsPropertyBags;
		const UScriptStruct* ChangedBag = bAllowed ? FindChangedStructBag(*Struct, Hash, TypePath) : nullptr;
		if (bAllowed && !ChangedBag)
		{
			return FindShownType(*Struct, Hash);
		}

		if (const UScriptStruct* Bag = ChangedBag ? ChangedBag : FindOrBuildBag(Hash, TypePath))
		{
			const TCHAR* Reason = TEXT("the type isn't loaded");
			if (bShowTracedStructsAsPropertyBags)
			{
				Reason = TEXT("p.Chaos.VD.Tool.ShowTracedStructsAsPropertyBags is on");
			}
			else if (ChangedBag)
			{
				Reason = TEXT("the struct changed since the recording");
			}
			else if (Struct)
			{
				Reason = TEXT("it isn't a traced struct type, so CVD won't create it");
			}
			LogOnce(TypePath, FString::Printf(TEXT("CVD shows %s with the fields the recording describes: %s."), *TypePath.ToString(), Reason));
			return Bag;
		}

		LogOnce(TypePath, FString::Printf(TEXT("CVD can't show %s: %s, and the recording doesn't describe it."), *TypePath.ToString(),
			Struct ? TEXT("it isn't a traced struct type") : TEXT("the type isn't loaded")));
		return nullptr;
	}

	bool IsRecordedStructBag(const UScriptStruct& Struct)
	{
		return Struct.IsA<UPropertyBag>();
	}

	FChaosVDTracedStructRegistration::FChaosVDTracedStructRegistration(UScriptStruct* (*InGetStruct)())
		: GetStruct(InGetStruct)
	{
		TracedStructPrivate::FRegistry& Registry = TracedStructPrivate::FRegistry::Get();
		FScopeLock ScopeLock(&Registry.Lock);
		Registry.Registrations.Add(this);
	}

	FChaosVDTracedStructRegistration::~FChaosVDTracedStructRegistration()
	{
		TracedStructPrivate::FRegistry& Registry = TracedStructPrivate::FRegistry::Get();
		FScopeLock ScopeLock(&Registry.Lock);
		Registry.Registrations.RemoveSingleSwap(this);
	}
}
