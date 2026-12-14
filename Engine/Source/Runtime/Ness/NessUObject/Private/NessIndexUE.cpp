// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessIndexUE.h"
#include "NessBindStruct.h"
#include "UObject/Class.h"

namespace Ness::UE
{

FGlobalIds::FGlobalIds()
: Scopes(Indexer)
, EnumIds(Scopes, Indexer)
, Structs(Scopes, Indexer)
, Properties(Scopes, Indexer)
, Templates(Indexer)
, Ranges(Indexer)
, Members(Indexer)
, VersePrimitiveIds(Scopes, Indexer)
, Debug(Indexer)
{}

FGlobalIds::~FGlobalIds() = default;

FCommonScopeIds::FCommonScopeIds(TIdIndexer<FSensitiveName>& Names)
: CoreUObject(				Names.MakeScope("/Script/CoreUObject"))
, Engine(					Names.MakeScope("/Script/Engine"))
, VerseNative(				Names.MakeScope("/Script/VerseNative"))
{}

FCommonTemplatedIds::FCommonTemplatedIds(TIdIndexer<FSensitiveName>& Names)
: Set(						Names.NameType(ToAnsiView(UEName::Set)))
, Map(						Names.NameType(ToAnsiView(UEName::Map)))
, OverridableMap(			Names.NameType("OverridableMap"))
, OverridableArray(			Names.NameType("OverridableArray"))
, Pair(						Names.NameType(ToAnsiView(UEName::Pair)))
{}

// These don't need to match UEName:: range names since range bind names aren't persisted
FCommonRangeIds::FCommonRangeIds(TIdIndexer<FSensitiveName>& Names)
: Set(						Names.NameType(ToAnsiView(UEName::SetRange)))
, Map(						Names.NameType(ToAnsiView(UEName::MapRange)))
, LeafArray(				Names.NameType("UELeafArray"))
, TrivialArray(				Names.NameType("UETrivialArray"))
, NonTrivialArray(			Names.NameType("UENonTrivialArray"))
// Also used as persisted template name for large static arrays
, StaticArray(				Names.NameType(ToAnsiView(FStaticArrayTypename::DeclName)))
, TrivialOptional(			Names.NameType("UETrivialOptional"))
, IntrusiveOptional(		Names.NameType("UEIntrusiveOptional"))
, NonIntrusiveOptional(		Names.NameType("UENonIntrusiveOptional"))
, String(					Names.NameType(ToAnsiView(TTypename<FString>::RangeBindName)))
, Utf8String(				Names.NameType(ToAnsiView(TTypename<FUtf8String>::RangeBindName)))
, AnsiString(				Names.NameType(ToAnsiView(TTypename<FAnsiString>::RangeBindName)))
, VerseString(				Names.NameType("VerseString"))
{}

FCommonEnumIds::FCommonEnumIds(const FCommonScopeIds& Scopes, TIdIndexer<FSensitiveName>& Names)
: PixelFormat(Names.IndexEnum({Scopes.CoreUObject, Names.MakeTypename("PixelFormat")}))
{}

FCommonPropertyStructIds::FCommonPropertyStructIds(const FCommonScopeIds& Scopes, TIdIndexer<FSensitiveName>& Names)
: Property(								Names.IndexStruct({NoId, Names.MakeTypename("Property")}))
, Int8Property(							Names.IndexStruct({NoId, Names.MakeTypename("Int8Property")}))
, ByteProperty(							Names.IndexStruct({NoId, Names.MakeTypename("ByteProperty")}))
, IntProperty(							Names.IndexStruct({NoId, Names.MakeTypename("IntProperty")}))
, FloatProperty(						Names.IndexStruct({NoId, Names.MakeTypename("FloatProperty")}))
, UInt64Property(						Names.IndexStruct({NoId, Names.MakeTypename("UInt64Property")}))
, ClassProperty(						Names.IndexStruct({NoId, Names.MakeTypename("ClassProperty")}))
, UInt32Property(						Names.IndexStruct({NoId, Names.MakeTypename("UInt32Property")}))
, InterfaceProperty(					Names.IndexStruct({NoId, Names.MakeTypename("InterfaceProperty")}))
, NameProperty(							Names.IndexStruct({NoId, Names.MakeTypename("NameProperty")}))
, StrProperty(							Names.IndexStruct({NoId, Names.MakeTypename("StrProperty")}))
, ObjectProperty(						Names.IndexStruct({NoId, Names.MakeTypename("ObjectProperty")}))
, BoolProperty(							Names.IndexStruct({NoId, Names.MakeTypename("BoolProperty")}))
, UInt16Property(						Names.IndexStruct({NoId, Names.MakeTypename("UInt16Property")}))
, StructProperty(						Names.IndexStruct({NoId, Names.MakeTypename("StructProperty")}))
, ArrayProperty(						Names.IndexStruct({NoId, Names.MakeTypename("ArrayProperty")}))
, Int64Property(						Names.IndexStruct({NoId, Names.MakeTypename("Int64Property")}))
, DelegateProperty(						Names.IndexStruct({NoId, Names.MakeTypename("DelegateProperty")}))
, NumericProperty(						Names.IndexStruct({NoId, Names.MakeTypename("NumericProperty")}))
, MulticastDelegateProperty(			Names.IndexStruct({NoId, Names.MakeTypename("MulticastDelegateProperty")}))
, ObjectPropertyBase(					Names.IndexStruct({NoId, Names.MakeTypename("ObjectPropertyBase")}))
, WeakObjectProperty(					Names.IndexStruct({NoId, Names.MakeTypename("WeakObjectProperty")}))
, LazyObjectProperty(					Names.IndexStruct({NoId, Names.MakeTypename("LazyObjectProperty")}))
, SoftObjectProperty(					Names.IndexStruct({NoId, Names.MakeTypename("SoftObjectProperty")}))
, TextProperty(							Names.IndexStruct({NoId, Names.MakeTypename("TextProperty")}))
, Int16Property(						Names.IndexStruct({NoId, Names.MakeTypename("Int16Property")}))
, DoubleProperty(						Names.IndexStruct({NoId, Names.MakeTypename("DoubleProperty")}))
, SoftClassProperty(					Names.IndexStruct({NoId, Names.MakeTypename("SoftClassProperty")}))
, MapProperty(							Names.IndexStruct({NoId, Names.MakeTypename("MapProperty")}))
, SetProperty(							Names.IndexStruct({NoId, Names.MakeTypename("SetProperty")}))
, EnumProperty(							Names.IndexStruct({NoId, Names.MakeTypename("EnumProperty")}))
, MulticastInlineDelegateProperty(		Names.IndexStruct({NoId, Names.MakeTypename("MulticastInlineDelegateProperty")}))
, MulticastSparseDelegateProperty(		Names.IndexStruct({NoId, Names.MakeTypename("MulticastSparseDelegateProperty")}))
, FieldPathProperty(					Names.IndexStruct({NoId, Names.MakeTypename("FieldPathProperty")}))
, OptionalProperty(						Names.IndexStruct({NoId, Names.MakeTypename("OptionalProperty")}))
, Utf8StrProperty(						Names.IndexStruct({NoId, Names.MakeTypename("Utf8StrProperty")}))
, AnsiStrProperty(						Names.IndexStruct({NoId, Names.MakeTypename("AnsiStrProperty")}))
, VerseStringProperty(					Names.IndexStruct({NoId, Names.MakeTypename("VerseStringProperty")}))
, VerseFunctionProperty(				Names.IndexStruct({NoId, Names.MakeTypename("VerseFunctionProperty")}))
, VerseDynamicProperty(					Names.IndexStruct({NoId, Names.MakeTypename("VerseDynamicProperty")}))
, VerseClassProperty(					Names.IndexStruct({NoId, Names.MakeTypename("VerseClassProperty")}))
, ReferenceProperty(					Names.IndexStruct({NoId, Names.MakeTypename("ReferenceProperty")}))
, PrimitiveIds()
{
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FInt8Property))]						= Int8Property;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FByteProperty))]						= ByteProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FIntProperty))]						= IntProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FFloatProperty))]						= FloatProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FUInt64Property))]					= UInt64Property;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FClassProperty))]						= ClassProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FUInt32Property))]					= UInt32Property;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FInterfaceProperty))]					= InterfaceProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FNameProperty))]						= NameProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FStrProperty))]						= StrProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FObjectProperty))]					= ObjectProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FBoolProperty))]						= BoolProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FUInt16Property))]					= UInt16Property;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FStructProperty))]					= StructProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FInt64Property))]						= Int64Property;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FDelegateProperty))]					= DelegateProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FMulticastDelegateProperty))]			= MulticastDelegateProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FWeakObjectProperty))]				= WeakObjectProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FLazyObjectProperty))]				= LazyObjectProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FSoftObjectProperty))]				= SoftObjectProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FTextProperty))]						= TextProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FInt16Property))]						= Int16Property;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FDoubleProperty))]					= DoubleProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FSoftClassProperty))]					= SoftClassProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FMulticastInlineDelegateProperty))]	= MulticastInlineDelegateProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FMulticastSparseDelegateProperty))]	= MulticastSparseDelegateProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FFieldPathProperty))]					= FieldPathProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FLargeWorldCoordinatesRealProperty))]	= DoubleProperty; // FLargeWorldCoordinatesRealProperty is just an alias
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FUtf8StrProperty))]					= Utf8StrProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FAnsiStrProperty))]					= AnsiStrProperty;
	PrimitiveIds[static_cast<int32>(FMath::CountTrailingZeros64(CASTFIELD_FVerseStringProperty))]				= VerseStringProperty;
}

FCommonStructIds::FCommonStructIds(const FCommonScopeIds& Scopes, TIdIndexer<FSensitiveName>& Names)
: Name(						Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("Name")}))
, Text(						Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("Text")}))
, Guid(						Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("Guid")}))
, FieldPath(				Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("FieldPath")}))
, Struct(					Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("Struct")}))
, Class(					Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("Class")}))
, ClassDefaultInstance(		Names.IndexStruct({Names.NestScope(Scopes.CoreUObject, "Class"), Names.MakeTypename("Default") }))
, Function(					Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("Function")}))
, ScriptStruct(				Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("ScriptStruct")}))
, UserDefinedStruct(		Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("UserDefinedStruct")}))
, UserDefinedStructDefaultInstance(Names.IndexStruct({Names.NestScope(Scopes.CoreUObject, "UserDefinedStruct"), Names.MakeTypename("Default")}))
, Enum(						Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("Enum")}))
, SoftObjectPath(			Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("SoftObjectPath")}))
, ClassPtr(					Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("ClassPtr")}))
, ObjectPtr(				Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("ObjectPtr")}))
, ScriptStructPtr(			Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("ScriptStructPtr")}))
, WeakObjectPtr(			Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("WeakObjectPtr")}))
, LazyObjectPtr(			Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("LazyObjectPtr")}))
, SoftObjectPtr(			Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("SoftObjectPtr")}))
, ScriptInterface(			Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("ScriptInterface")}))
, Delegate(					Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("Delegate")}))
, MulticastDelegate(		Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("MulticastDelegate")}))
, MulticastInlineDelegate(	Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("MulticastInlineDelegate")}))
, MulticastSparseDelegate(	Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("MulticastSparseDelegate")}))
, PropertyBag(				Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("PropertyBag")}))
, PropertyBagContainerTypes(Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("PropertyBagContainerTypes")}))
, PropertyBagMeta(			Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("PropertyBagMeta")}))
, PropertyBagPropertyDesc(	Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("PropertyBagPropertyDesc")}))
, InstancedStruct(			Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("InstancedStruct")}))
, InstancedStructContainer(	Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("InstancedStructContainer")}))
, InstancedStructContainerItem(Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("InstancedStructContainerItem")}))
, InstancedPropertyBag(		Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("InstancedPropertyBag")}))
, IntPoint(					Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("IntPoint")}))
, Quat(						Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("Quat")}))
, Transform(				Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("Transform")}))
, Vector(					Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("Vector")}))
, Vector4(					Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("Vector4")}))
, Color(					Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("Color")}))
, LinearColor(				Names.IndexStruct({Scopes.CoreUObject, Names.MakeTypename("LinearColor")}))
{}

FCommonMemberIds::FCommonMemberIds(TIdIndexer<FSensitiveName>& Names)
: Key(						Names.NameMember("Key"))
, Value(					Names.NameMember("Value"))
, Assign(					Names.NameMember("Assign"))
, Remove(					Names.NameMember("Remove"))
, Insert(					Names.NameMember("Insert"))
, Modify(					Names.NameMember("Modify"))
, Id(						Names.NameMember("Id"))
, Object(					Names.NameMember("Object"))
, PropertyBag(				Names.NameMember("PropertyBag"))
, Function(					Names.NameMember("Function"))
, Invocations(				Names.NameMember("Invocations"))
, Path(						Names.NameMember("Path"))
, Owner(					Names.NameMember("Owner"))
, Items(					Names.NameMember("Items"))
, Numerator(				Names.NameMember("Numerator"))
, Denominator(				Names.NameMember("Denominator"))
, Type(						Names.NameMember("Type"))
, Params(					Names.NameMember("Params"))
{}

FVersePrimitiveIds::FVersePrimitiveIds(const FCommonScopeIds& Scopes, TIdIndexer<FSensitiveName>& Names)
: Dynamic(					Names.IndexStruct({ Scopes.CoreUObject, Names.MakeTypename("DynamicallyTypedValue") }))
, Logic(					Names.IndexStruct({ Scopes.VerseNative, Names.MakeTypename("Logic") }))
, Float(					Names.IndexStruct({ Scopes.VerseNative, Names.MakeTypename("Float") }))
, Char8(					Names.IndexStruct({ Scopes.VerseNative, Names.MakeTypename("Char8") }))
, Char32(					Names.IndexStruct({ Scopes.VerseNative, Names.MakeTypename("Char32") }))
, Int64(					Names.IndexStruct({ Scopes.VerseNative, Names.MakeTypename("Int64") }))
, Rational(					Names.IndexStruct({ Scopes.CoreUObject, Names.MakeTypename("VerseRational") }))
, String(					Names.IndexStruct({ Scopes.VerseNative, Names.MakeTypename("String") }))
// The native FVerseFunction, not the reflected UVerseFunction.
, Function(					Names.IndexStruct({ NoId,				Names.MakeTypename("VerseFunction") }))
, ReferencePropertyValue(	Names.IndexStruct({ Scopes.CoreUObject, Names.MakeTypename("ReferencePropertyValue") }))
{}

////////////////////////////////////////////////////////////////////////////////////////////////

static FScopeId IndexOuterScope(const UObject* Object)
{
	// This wouldn't be needed in an intrusive or cached solution
	TArray<FFlatScopeId, TInlineAllocator<64>> ReversedOuters;
	for (const UObject* Outer = Object; Outer; Outer = Outer->GetOuter())
	{
		ReversedOuters.Add(GIds.Indexer.NameScope(Outer->GetFName()));
	}
	return GIds.Indexer.NestReversedScopes(ReversedOuters);
}

FType IndexType(const UField* Field)
{
	return { IndexOuterScope(Field->GetOuter()), GIds.Indexer.MakeTypename(Field->GetFName()) };
}

// Index nested structs/enums, e.g. UEnum::ECppCorm
static FScopeId IndexNestedScope(const UField* Field)
{
	FType Type = IndexType(Field);
	return GIds.Indexer.NestScope(Type.Scope, Type.Name.AsConcrete().Id);
}

FScopeId FIds::IndexNested(const UClass* Class)
{
	return IndexNestedScope(Class);
}

FScopeId FIds::IndexNested(const UScriptStruct* Struct)
{
	return IndexNestedScope(Struct);
}

FType IndexNestedType(FType Outer, FAnsiStringView Name)
{
	return { GIds.Indexer.NestScope(Outer.Scope, Outer.Name.AsConcrete().Id), GIds.Indexer.MakeTypename(FName(Name)) };
}

FType IndexNestedType(FStructId Outer, FAnsiStringView Name)
{
	return IndexNestedType(GIds.Indexer.Resolve(Outer), Name);
}

namespace Private
{
	FEnumId IndexUEnum(const UEnum* Enum)
	{
		return FIds::IndexEnum(IndexType(Enum));
	}

	FStructId IndexUStruct(const UScriptStruct* Struct)
	{
		return FIds::IndexStruct(IndexType(Struct));
	}

	FStructId IndexUClass(const UClass* Class)
	{
		return FIds::IndexStruct(IndexType(Class));
	}

} // namespace Private

} // namespace Ness::UE
