// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseScriptReflection.h"
#include "SolarisCoreDelegates.h"

#include "BPVerseInteropBindingRules.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ConfigCacheIni.h"
#include "UObject/Class.h"
#include "UObject/TextProperty.h"
#include "UObject/UnrealType.h"
#include "Verse/VerseUObjectBinding.h"

#if WITH_VERSE_COMPILER

#include "AssetRegistry/IAssetRegistry.h"
#include "AutoRTFM.h"
#include "Containers/StringConv.h"
#include "Containers/StringView.h"
#include "Containers/VersePath.h"
#include "HAL/FileManager.h"
#include "Interfaces/IPluginManager.h"
#include "StructUtils/UserDefinedStruct.h"
#include "UObject/PropertyOptional.h"
#include "UObject/Interface.h"
#include "UObject/ObjectRedirector.h"
#include "UObject/WeakObjectPtr.h"
#include "VerseNameStorage.h"
#include "VerseSoftReferenceStorage.h"
#include "VerseTextStorage.h"
#if WITH_ENGINE && WITH_EDITOR
#include "Engine/Blueprint.h"
#include "ISolarisModule.h"
#include "Misc/Crc.h"
#include "SolarisRuntime.h"
#endif
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/PackagePath.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "String/Find.h"
#include "SolarisLogging.h"
#include "UObject/Package.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectIterator.h"
#include "UObject/VerseStringProperty.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseEnum.h"
#include "VerseVM/VVMVerseStruct.h"
#include "ULangUEUtils.h"
#include "uLang/CompilerPasses/ApiLayerInjections.h"
#include "uLang/CompilerPasses/CompilerTypes.h"
#include "uLang/CompilerPasses/IParserPass.h"
#include "uLang/CompilerPasses/IPostIrFilter.h"
#include "uLang/Parser/ReservedSymbols.h"
#include "uLang/Semantics/DataDefinition.h"
#include "uLang/Semantics/DefinitionProvider.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/SemanticEnumeration.h"
#include "uLang/Semantics/SemanticFunction.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Semantics/SemanticScope.h"
#include "uLang/Semantics/SemanticTypes.h"
#include "uLang/Semantics/TypeAlias.h"
#include "uLang/SourceProject/SourceDataProject.h"
#include "uLang/SourceProject/SourceProject.h"
#include "uLang/SourceProject/UploadedAtFNVersion.h"
#include "uLang/SourceProject/VerseVersion.h"
#include "uLang/Syntax/VstNode.h"
#include "uLang/Toolchain/ModularFeatureManager.h"

DEFINE_LOG_CATEGORY_STATIC(LogVerseScriptReflection, Log, All);

#endif // WITH_VERSE_COMPILER

namespace Verse::ScriptReflection
{

#if WITH_VERSE_COMPILER

// The compiler's declarations are AutoRTFM-disabled, and everything below works on them.
AUTORTFM_DISABLE_BEGIN

namespace Private
{
	static const TCHAR* ScriptRoot = TEXT("/Script/");

	// The VNI package that declares `ue_reflection` (narrow numeric refinements used at reflected call boundaries).
	static const TCHAR* ReflectionTypesPackageName = TEXT("VerseReflectionTypes/VerseReflectionTypes");
	static const TCHAR* ReflectionTypesVersePath = TEXT("/UnrealEngine.com/Reflection");
	static const TCHAR* UmbrellaPackageName = TEXT("Script/Reflection"); // Stateless binding: depends on every module package, see AddStatelessPackages.

	/** Verse names are case-sensitive; FString's default key functions are not. */
	struct FCaseSensitiveStringKeyFuncs : BaseKeyFuncs<FString, FString>
	{
		static FORCEINLINE const FString& GetSetKey(const FString& Element) { return Element; }
		static FORCEINLINE bool Matches(const FString& A, const FString& B) { return A.Equals(B, ESearchCase::CaseSensitive); }
		static FORCEINLINE uint32 GetKeyHash(const FString& Key) { return FCrc::StrCrc32(*Key); }
	};
	using FCaseSensitiveStringSet = TSet<FString, FCaseSensitiveStringKeyFuncs>;

	/** Words that cannot be used as Verse identifiers (parser keywords plus the compiler's reserved symbols), in the one spelling Verse reserves: `set` and `type` are reserved, `Set` and `Type` are identifiers. */
	static const FCaseSensitiveStringSet& GetReservedWords()
	{
		static FCaseSensitiveStringSet Reserved = []
		{
			FCaseSensitiveStringSet Result;
			for (const uLang::CUTF8String& Symbol : uLang::GetReservedSymbols(Verse::Version::Maximum, VerseFN::UploadedAtFNVersion::Latest))
			{
				Result.Add(UTF8_TO_TCHAR(Symbol.AsCString()));
			}
			// Grammar-level keywords and built-in type names that the reserved-symbol table does not list.
			for (const TCHAR* Keyword : {
				TEXT("if"), TEXT("else"), TEXT("then"), TEXT("for"), TEXT("loop"), TEXT("var"), TEXT("set"), TEXT("true"), TEXT("false"),
				TEXT("not"), TEXT("and"), TEXT("or"), TEXT("return"), TEXT("break"), TEXT("using"), TEXT("where"), TEXT("of"), TEXT("do"),
				TEXT("until"), TEXT("yield"), TEXT("spawn"), TEXT("sync"), TEXT("race"), TEXT("rush"), TEXT("branch"), TEXT("defer"),
				TEXT("block"), TEXT("case"), TEXT("option"), TEXT("void"), TEXT("any"), TEXT("comparable"), TEXT("int"), TEXT("float"),
				TEXT("logic"), TEXT("string"), TEXT("char"), TEXT("rational"), TEXT("type"), TEXT("array"), TEXT("map"), TEXT("tuple"),
				TEXT("struct"), TEXT("interface"), TEXT("module"), TEXT("enum"), TEXT("class"), TEXT("external"), TEXT("profile"),
				TEXT("Self"), TEXT("Super"), TEXT("self"), TEXT("super"), TEXT("subtype"), TEXT("castable_subtype"), TEXT("generator") })
			{
				Result.Add(Keyword);
			}
			return Result;
		}();
		return Reserved;
	}

	static bool IsValidIdentifier(const FString& Name)
	{
		if (Name.IsEmpty() || !(FChar::IsAlpha(Name[0]) || Name[0] == TEXT('_')))
		{
			return false;
		}
		for (TCHAR Char : Name)
		{
			if (!(FChar::IsAlnum(Char) || Char == TEXT('_')))
			{
				return false;
			}
		}
		return !GetReservedWords().Contains(Name);
	}

	/** UStaticMeshComponent -> static_mesh_component, HLODProxy -> hlod_proxy. */
	static FString ToVerseTypeName(const FString& UEName)
	{
		FString Result;
		Result.Reserve(UEName.Len() + 8);
		const int32 Len = UEName.Len();
		for (int32 Index = 0; Index < Len; ++Index)
		{
			const TCHAR Char = UEName[Index];
			if (Index > 0 && FChar::IsUpper(Char))
			{
				const TCHAR Prev = UEName[Index - 1];
				const bool bNextIsLower = Index + 1 < Len && FChar::IsLower(UEName[Index + 1]);
				if (FChar::IsLower(Prev) || FChar::IsDigit(Prev) || (FChar::IsUpper(Prev) && bNextIsLower))
				{
					Result.AppendChar(TEXT('_'));
				}
			}
			Result.AppendChar(FChar::ToLower(Char));
		}
		return Result;
	}

	/** A delegate's type name without UHT's signature suffix and type prefix: `FOnHit__DelegateSignature` -> `OnHit`. */
	static FString GetDelegateTypeName(const UFunction& Signature)
	{
		FString Name = Signature.GetName();
		Name.RemoveFromEnd(TEXT("__DelegateSignature"));
		if (Name.Len() > 1 && Name[0] == TEXT('F') && FChar::IsUpper(Name[1]))
		{
			Name.RightChopInline(1);
		}
		return Name;
	}

	/**
	 * Verse name of a class, struct, enum or delegate type: its UE object name, which UHT already made unique within the
	 * module. The `A`/`U`/`F` prefixes are gone from that name (`Actor`, `CollisionResponse`) and the `E` is not
	 * (`ECollisionResponse`), so `e_collision_response` sits next to `collision_response` exactly as it does in UE. A
	 * delegate keeps its `F` and carries UHT's signature suffix; both go (`FOnHit__DelegateSignature` -> `on_hit`).
	 */
	static FString GetVerseName(const UField* Field)
	{
		const UFunction* Delegate = Cast<UFunction>(Field);
		return ToVerseTypeName(Delegate && Delegate->HasAnyFunctionFlags(FUNC_Delegate) ? GetDelegateTypeName(*Delegate) : Field->GetName());
	}

	static FName GetModuleName(const UField* Field)
	{
		return FName(*::FPackageName::GetShortName(Field->GetOutermost()->GetName()));
	}

	static bool IsScriptPackage(const UPackage* Package)
	{
		return Package && Package->GetName().StartsWith(ScriptRoot);
	}

	/** An enum asset in a content directory, which Blueprint authored (UUserDefinedEnum): neither a module's native enum nor a Verse one. */
	static bool IsEnumAsset(const UEnum* Enum)
	{
		return Enum && !IsScriptPackage(Enum->GetOutermost()) && !Enum->IsA<UVerseEnum>();
	}

	/** A struct asset in a content directory, which Blueprint authored (UUserDefinedStruct): neither a module's native struct nor a Verse one. */
	static bool IsStructAsset(const UStruct* Type)
	{
		return Type && Type->IsA<UScriptStruct>() && !IsScriptPackage(Type->GetOutermost()) && !Type->IsA<UVerseStruct>();
	}

	/** One of Solaris's native storage structs (VerseTextStorage.h, VerseSoftReferenceStorage.h, VerseNameStorage.h), which stand for a UE value type rather than for themselves. */
	static bool IsStorageStruct(const UScriptStruct* Struct)
	{
		return Struct == FVerseTextStorage::StaticStruct()
			|| Struct == FVerseSoftObjectReferenceStorage::StaticStruct()
			|| Struct == FVerseSoftClassReferenceStorage::StaticStruct()
			|| Struct == FVerseNameStorage::StaticStruct();
	}

	/**
	 * The Verse name of a field. A struct asset names its properties `Name_N_<guid>` and keeps the authored names aside;
	 * UStruct::GetAuthoredNameForField returns those for it, and the property's own name for every other type.
	 */
	static FString GetFieldName(const UStruct& Owner, const FProperty& Property)
	{
		return Owner.GetAuthoredNameForField(&Property);
	}

	/** Indices of the enumerators Verse declares: Blueprint's view of the enum, without hidden entries, spacers and the `_MAX` sentinel. */
	static TArray<int32> GetVerseEnumerators(const UEnum* Enum)
	{
		TArray<int32> Indices;
		const int32 Num = Enum->NumEnums();
		for (int32 Index = 0; Index < Num; ++Index)
		{
			if (Index == Num - 1 && Enum->GetNameStringByIndex(Index).EndsWith(TEXT("_MAX"), ESearchCase::CaseSensitive))
			{
				continue;
			}
#if WITH_EDITORONLY_DATA
			if (Enum->HasMetaData(TEXT("Hidden"), Index) || Enum->HasMetaData(TEXT("Spacer"), Index))
			{
				continue;
			}
#endif
			Indices.Add(Index);
		}
		return Indices;
	}

	static bool IsBlueprintExposedFunction(const UFunction* Function)
	{
		if (!Function->HasAnyFunctionFlags(FUNC_BlueprintCallable | FUNC_BlueprintEvent))
		{
			return false;
		}
		if (Function->HasAnyFunctionFlags(FUNC_Delegate | FUNC_EditorOnly | FUNC_Private))
		{
			return false;
		}
#if WITH_EDITORONLY_DATA
		if (Function->HasMetaData(TEXT("DeprecatedFunction")))
		{
			return false;
		}
		// A custom thunk reads its parameters from the caller's property types rather than the declared signature (the
		// declared wildcard placeholder is a stand-in K2 replaces); called with the placeholder type it dereferences null.
		// There is no function flag for this, only editor metadata, so cooked builds cannot filter these.
		if (Function->HasMetaData(TEXT("CustomThunk")) || Function->HasMetaData(TEXT("CustomStructureParam"))
			|| Function->HasMetaData(TEXT("ArrayParm")) || Function->HasMetaData(TEXT("SetParam"))
			|| Function->HasMetaData(TEXT("MapParam")) || Function->HasMetaData(TEXT("Variadic")))
		{
			return false;
		}
#endif
		return true;
	}

	static bool IsBlueprintExposedProperty(const FProperty* Property)
	{
		if (!Property->HasAnyPropertyFlags(CPF_BlueprintVisible | CPF_Edit | CPF_BlueprintAssignable))
		{
			return false;
		}
		if (Property->HasAnyPropertyFlags(CPF_Deprecated | CPF_EditorOnly))
		{
			return false;
		}
		return true;
	}

	/**
	 * True if an ancestor already exposes a member with this name (Verse members share one namespace), or an interface the
	 * class or an ancestor implements declares a function by it: the interface's declaration is the member, and the
	 * UFunction a Blueprint implementer has under that name is its implementation, which by-name dispatch reaches.
	 */
	static bool IsInheritedMemberName(const UClass* Class, FName Name)
	{
		for (const UClass* Current = Class; Current; Current = Current->GetSuperClass())
		{
			if (Current != Class && (Current->FindFunctionByName(Name, EIncludeSuperFlag::ExcludeSuper) || FindFProperty<FProperty>(Current, Name)))
			{
				return true;
			}
			for (const FImplementedInterface& Implemented : Current->Interfaces)
			{
				if (Implemented.Class && Implemented.Class->FindFunctionByName(Name, EIncludeSuperFlag::IncludeSuper))
				{
					return true;
				}
			}
		}
		return false;
	}

	/** Whether a class member would be declared, its types aside. */
	static bool IsDeclarableClassFunction(const UClass* Class, const UFunction* Function)
	{
		return IsBlueprintExposedFunction(Function) && !Function->HasAnyFunctionFlags(FUNC_Static)
			&& IsValidIdentifier(Function->GetName()) && !IsInheritedMemberName(Class, Function->GetFName());
	}

	static bool IsDeclarableClassProperty(const UClass* Class, const FProperty* Property)
	{
		return IsBlueprintExposedProperty(Property) && IsValidIdentifier(Property->GetName())
			&& !Class->FindFunctionByName(Property->GetFName(), EIncludeSuperFlag::ExcludeSuper)
			&& !IsInheritedMemberName(Class, Property->GetFName());
	}

	static FString SanitizeParameterName(const FString& Name, int32 Index)
	{
		if (Name.IsEmpty() || !IsValidIdentifier(Name))
		{
			return FString::Printf(TEXT("Param%d"), Index);
		}
		return Name;
	}

	/*
	 * Module catalogue
	 * ================
	 * Everything of one UE module that Verse could declare. It is computed over the whole module, never over the part a
	 * build touches, so that the set of types and the collisions between their Verse names are the same no matter what
	 * a particular build asks for.
	 */
	struct FModuleCatalogue
	{
		FName ModuleName;
		bool bIsLoaded = false;
		TMap<FString, const UStruct*> TypesByVerseName; // Classes and structs, minus those whose Verse names collide (with each other or an enum).
		TSet<const UStruct*> Types;                      // The values of TypesByVerseName, for membership tests.
		TMap<FString, const UEnum*> EnumsByVerseName;   // Enums, minus collisions likewise.
		TSet<const UEnum*> Enums;
		TMap<FString, const UFunction*> DelegatesByVerseName;  // Dynamic delegate types declared at module scope, by Verse name (`FOnHit` -> `on_hit`), minus collisions likewise.
	};

	/*
	 * Source scan
	 * ===========
	 * What the source packages import, read from their syntax trees: the UE modules (any `/Script/` path literal in code,
	 * which is the `using { /Script/<Module> }` form or a `(/Script/<Module>:)` qualifier) and the content roots (any
	 * `/<Root>/` path literal whose root is a mount point). Comments and string contents are not path literals to the
	 * parser, so the `/Script/` paths inside the `@import_as` strings of hand-written native Verse do not count.
	 *
	 * Parsing here is separate from the compiler's own parse of the same text; the parser is fast enough for that not
	 * to matter, and only packages whose text mentions an import prefix at all are parsed.
	 */
	struct FSourceScan
	{
		TMap<FName, TArray<uLang::CSourcePackage*>> ModuleReferences;  // UE module -> source packages that import it.
		TMap<FName, TArray<uLang::CSourcePackage*>> ContentReferences; // Content root (`Game`, a plugin name) -> source packages that import a path under it.
	};

	/** Module named by a `/Script/<Module>[/...]` path, or NAME_None. */
	static FName ParseScriptModule(const FString& Path)
	{
		if (!Path.StartsWith(ScriptRoot, ESearchCase::CaseSensitive))
		{
			return NAME_None;
		}
		const int32 Start = FCString::Strlen(ScriptRoot);
		int32 End = Start;
		while (End < Path.Len() && (FChar::IsAlnum(Path[End]) || Path[End] == TEXT('_')))
		{
			++End;
		}
		return End > Start ? FName(*Path.Mid(Start, End - Start)) : NAME_None;
	}

	/**
	 * Content root named by a `/<Root>[/...]` path (`/Game/Blueprints`, `/VerseActorTest/Blueprints`), or NAME_None. A root is
	 * a mounted content path other than `/Script/`. Verse's own roots (`/Verse.org`, `/UnrealEngine.com`) contain a dot and
	 * are never mount points, so they do not qualify.
	 */
	static FName ParseContentRoot(const FString& Path)
	{
		if (Path.Len() < 2 || Path[0] != TEXT('/'))
		{
			return NAME_None;
		}
		int32 End = 1;
		while (End < Path.Len() && (FChar::IsAlnum(Path[End]) || Path[End] == TEXT('_')))
		{
			++End;
		}
		if (End == 1 || (End < Path.Len() && Path[End] != TEXT('/')))
		{
			return NAME_None;
		}
		const FString Root = Path.Mid(1, End - 1);
		if (Root == TEXT("Script") || !::FPackageName::MountPointExists(FString::Printf(TEXT("/%s/"), *Root)))
		{
			return NAME_None;
		}
		return FName(*Root);
	}

	static void CollectFromVst(const Verse::Vst::Node& InNode, TSet<FName>& OutModules, TSet<FName>& OutContentRoots)
	{
		using namespace Verse::Vst;
		if (InNode.GetElementType() == NodeType::PathLiteral)
		{
			const FString Path(FULangConversionUtils::ULangStrToFString(InNode.As<PathLiteral>().GetSourceText()));
			if (const FName Module = ParseScriptModule(Path); !Module.IsNone())
			{
				OutModules.Add(Module);
			}
			else if (const FName Root = ParseContentRoot(Path); !Root.IsNone())
			{
				OutContentRoots.Add(Root);
			}
		}
		for (const TNodeRef<Node>& Child : InNode.GetChildren())
		{
			CollectFromVst(*Child, OutModules, OutContentRoots);
		}
	}

	static void ForEachSnippet(const uLang::CSourceModule& Module, TFunctionRef<void(const uLang::ISourceSnippet&)> Visitor)
	{
		for (const uLang::TSRef<uLang::ISourceSnippet>& Snippet : Module._SourceSnippets)
		{
			Visitor(*Snippet);
		}
		for (const uLang::TSRef<uLang::CSourceModule>& Submodule : Module._Submodules)
		{
			ForEachSnippet(*Submodule, Visitor);
		}
	}

	static FUtf8StringView ToView(const uLang::CUTF8String& Text)
	{
		return FUtf8StringView(reinterpret_cast<const UTF8CHAR*>(Text.AsCString()), Text.ByteLen());
	}

	static FSourceScan ScanProject(uLang::CSourceProject& SourceProject)
	{
		FSourceScan Scan;
		uLang::TOptional<uLang::TSRef<uLang::IParserPass>> Parser = uLang::GetModularFeature<uLang::IParserPass>();
		if (!Parser)
		{
			UE_LOGF(LogVerseScriptReflection, Warning, "No Verse parser is registered; `/Script/` modules cannot be reflected.");
			return Scan;
		}
		// The prefixes a package must mention to import anything: `/Script/` for a UE module, `/<Root>/` for content.
		TArray<TArray<UTF8CHAR>> ImportPrefixes;
		{
			TArray<FString> RootPaths;
			::FPackageName::QueryRootContentPaths(RootPaths);
			RootPaths.Add(ScriptRoot);
			for (const FString& RootPath : RootPaths)
			{
				const FTCHARToUTF8 Converted(*RootPath);
				ImportPrefixes.Emplace(reinterpret_cast<const UTF8CHAR*>(Converted.Get()), Converted.Length());
			}
		}
		auto MentionsImport = [&ImportPrefixes](const uLang::CUTF8String& Text)
		{
			const FUtf8StringView View = ToView(Text);
			for (const TArray<UTF8CHAR>& Prefix : ImportPrefixes)
			{
				if (UE::String::FindFirst(View, FUtf8StringView(Prefix.GetData(), Prefix.Num())) != INDEX_NONE)
				{
					return true;
				}
			}
			return false;
		};

		for (uLang::CSourceProject::SPackage& Entry : SourceProject._Packages)
		{
			uLang::CSourcePackage& Package = *Entry._Package;
			if (Package.GetSettings()._Role != uLang::EPackageRole::Source)
			{
				continue;
			}
			// A cheap gate before parsing: a package whose text never mentions an import prefix cannot import anything. This is
			// only a gate; a mention in a comment costs a parse, never a declaration.
			bool bMentionsImport = false;
			ForEachSnippet(*Package._RootModule, [&bMentionsImport, &MentionsImport](const uLang::ISourceSnippet& Snippet)
			{
				if (bMentionsImport)
				{
					return;
				}
				if (uLang::TOptional<uLang::CUTF8String> Text = Snippet.GetText())
				{
					bMentionsImport = MentionsImport(*Text);
				}
			});
			if (!bMentionsImport)
			{
				continue;
			}

			const uint32_t VerseVersion = Package.GetSettings()._VerseVersion.Get(Verse::Version::Default);
			const uint32_t UploadedAtFNVersion = Package.GetSettings().GetUploadedAtFNVersion(VerseFN::UploadedAtFNVersion::Latest);
			TSet<FName> Modules;
			TSet<FName> ContentRoots;
			ForEachSnippet(*Package._RootModule, [&](const uLang::ISourceSnippet& Snippet)
			{
				uLang::TOptional<uLang::CUTF8String> Text = Snippet.GetText();
				if (!Text)
				{
					return;
				}
				// Parse errors are left for the compiler to report; whatever parsed is still scanned.
				uLang::SBuildContext ParseContext;
				Verse::Vst::TNodeRef<Verse::Vst::Snippet> Vst = Verse::Vst::TNodeRef<Verse::Vst::Snippet>::New(Snippet.GetPath());
				(*Parser)->ProcessSnippet(Vst, *Text, ParseContext, VerseVersion, UploadedAtFNVersion);
				CollectFromVst(*Vst, Modules, ContentRoots);
			});
			for (FName Root : ContentRoots)
			{
				Scan.ContentReferences.FindOrAdd(Root).Add(&Package);
			}
			for (FName Module : Modules)
			{
				Scan.ModuleReferences.FindOrAdd(Module).Add(&Package);
			}
		}
		return Scan;
	}

	static FString GetReflectionDir(const uLang::CSourceProject& SourceProject)
	{
		const FString ProjectName = FULangConversionUtils::ULangStrToFString(SourceProject.GetName());
		return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("VerseProject") / ProjectName / TEXT("ScriptReflection"));
	}

	static uLang::CSourceProject::SPackage* FindProjectPackage(uLang::CSourceProject& SourceProject, const uLang::CUTF8String& PackageName)
	{
		return SourceProject._Packages.FindByPredicate([&PackageName](const uLang::CSourceProject::SPackage& Entry)
		{
			return Entry._Package.IsValid() && Entry._Package->GetName() == PackageName;
		});
	}

	/** The catalogues of the modules a build touches, built on first use. */
	struct FCatalogues
	{
		UClass* LibraryBase = FindObject<UClass>(nullptr, TEXT("/Script/Engine.BlueprintFunctionLibrary")); // Null without the Engine module.
		mutable TMap<FName, TUniquePtr<FModuleCatalogue>> Catalogues; // Pointers: catalogues are added while references to others are held.

		/** A function library is a module of static functions (GetOrCreateStaticModule), not a class. */
		bool IsFunctionLibrary(const UClass* Class) const
		{
			return LibraryBase && Class->IsChildOf(LibraryBase) && Class != LibraryBase;
		}

		/** Whether the class gets a Verse class at all (name collisions aside). UObject itself is `object`, the root of every reflected class. */
		bool IsReflectableClass(const UClass* Class) const
		{
			if (!Class || Class->HasAnyClassFlags(CLASS_Deprecated | CLASS_Interface | CLASS_NewerVersionExists | CLASS_Hidden))
			{
				return false;
			}
			// The default object of a UClass subclass (`Default__BlueprintGeneratedClass`) is a UClass in the package too, but no type.
			if (Class->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
			{
				return false;
			}
			if (!IsScriptPackage(Class->GetOutermost()) || Cast<UVerseClass>(Class) != nullptr || IsFunctionLibrary(Class))
			{
				return false;
			}
			return IsValidIdentifier(ToVerseTypeName(Class->GetName()));
		}

		/** Whether the UInterface gets a Verse interface: every one below UInterface itself that is not deprecated or hidden. */
		bool IsReflectableInterface(const UClass* Class) const
		{
			if (!Class || !Class->HasAnyClassFlags(CLASS_Interface) || Class == UInterface::StaticClass()
				|| Class->HasAnyClassFlags(CLASS_Deprecated | CLASS_NewerVersionExists | CLASS_Hidden) || Class->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
			{
				return false;
			}
			if (!IsScriptPackage(Class->GetOutermost()) || Cast<UVerseClass>(Class) != nullptr)
			{
				return false;
			}
			return IsValidIdentifier(ToVerseTypeName(Class->GetName()));
		}

		/**
		 * Whether the struct gets a Verse struct at all (name collisions aside). Verse structs cannot inherit, and neither
		 * Blueprint nor UFunction parameters accept a derived struct where a base is declared, so a UE struct hierarchy is
		 * flattened: every UScriptStruct is declared standalone with its inherited fields included.
		 */
		bool IsReflectableStruct(const UScriptStruct* Struct) const
		{
			if (!Struct || !IsScriptPackage(Struct->GetOutermost()) || Cast<UVerseStruct>(Struct) != nullptr)
			{
				return false;
			}
			if (IsStorageStruct(Struct))
			{
				return false; // Declared as `text`, `soft_object_reference`... in UObject's module, not as a struct of /Script/Solaris (storage types).
			}
			return IsValidIdentifier(ToVerseTypeName(Struct->GetName()));
		}

		/**
		 * Whether the enum gets a Verse enum at all (name collisions aside): its enumerators must be Verse identifiers and
		 * their values must fit the byte Verse stores an enum value in (EmitEnumerator).
		 */
		bool IsReflectableEnum(const UEnum* Enum) const
		{
			if (!Enum || !IsScriptPackage(Enum->GetOutermost()) || Cast<UVerseEnum>(Enum) != nullptr || !IsValidIdentifier(GetVerseName(Enum)))
			{
				return false;
			}
			const TArray<int32> Enumerators = GetVerseEnumerators(Enum);
			if (Enumerators.IsEmpty())
			{
				return false;
			}
			FCaseSensitiveStringSet Names;
			for (int32 Index : Enumerators)
			{
				const int64 Value = Enum->GetValueByIndex(Index);
				const FString Name = Enum->GetNameStringByIndex(Index);
				if (Value < 0 || Value > MAX_uint8 || !IsValidIdentifier(Name) || Names.Contains(Name))
				{
					return false;
				}
				Names.Add(Name);
			}
			return true;
		}

		const FModuleCatalogue& GetCatalogue(FName ModuleName) const
		{
			if (const TUniquePtr<FModuleCatalogue>* Existing = Catalogues.Find(ModuleName))
			{
				return **Existing;
			}
			FModuleCatalogue& Catalogue = *Catalogues.Add(ModuleName, MakeUnique<FModuleCatalogue>());
			Catalogue.ModuleName = ModuleName;
			UPackage* ScriptPackage = FindPackage(nullptr, *GetVersePath(ModuleName));
			if (!ScriptPackage)
			{
				return Catalogue;
			}
			Catalogue.bIsLoaded = true;

			TArray<const UField*> Candidates;
			ForEachObjectWithPackage(ScriptPackage, [&](UObject* Object)
			{
				if (UClass* Class = Cast<UClass>(Object))
				{
					if (IsReflectableClass(Class) || IsReflectableInterface(Class))
					{
						Candidates.Add(Class);
					}
				}
				else if (UScriptStruct* Struct = Cast<UScriptStruct>(Object))
				{
					if (IsReflectableStruct(Struct))
					{
						Candidates.Add(Struct);
					}
				}
				else if (UEnum* Enum = Cast<UEnum>(Object))
				{
					if (IsReflectableEnum(Enum))
					{
						Candidates.Add(Enum);
					}
				}
				else if (UFunction* Function = Cast<UFunction>(Object))
				{
					if (Function->HasAnyFunctionFlags(FUNC_Delegate))
					{
						Candidates.Add(Function);
					}
				}
				return true;
			}, EGetObjectsFlags::None);

			// Structs, classes, enums and delegate types share one Verse namespace, as they share the module's object namespace in
			// UE. UHT keeps the UE names unique, so only two names that fold to the same snake_case can collide; when they do, both
			// are dropped.
			TMap<FString, const UField*> ByVerseName;
			TSet<FString> CollidingNames;
			for (const UField* Field : Candidates)
			{
				const FString VerseName = GetVerseName(Field);
				if (const UField** Existing = ByVerseName.Find(VerseName))
				{
					if (!CollidingNames.Contains(VerseName))
					{
						UE_LOGF(LogVerseScriptReflection, Warning, "Skipping %ls and %ls: both map to the Verse name `%ls`.", *Field->GetName(), *(*Existing)->GetName(), *VerseName);
						CollidingNames.Add(VerseName);
					}
				}
				else
				{
					ByVerseName.Add(VerseName, Field);
				}
			}
			for (const TPair<FString, const UField*>& Pair : ByVerseName)
			{
				if (CollidingNames.Contains(Pair.Key))
				{
					continue;
				}
				if (const UFunction* Delegate = Cast<UFunction>(Pair.Value))
				{
					Catalogue.DelegatesByVerseName.Add(Pair.Key, Delegate);
				}
				else if (const UStruct* Type = Cast<UStruct>(Pair.Value))
				{
					Catalogue.TypesByVerseName.Add(Pair.Key, Type);
					Catalogue.Types.Add(Type);
				}
				else if (const UEnum* Enum = Cast<UEnum>(Pair.Value))
				{
					Catalogue.EnumsByVerseName.Add(Pair.Key, Enum);
					Catalogue.Enums.Add(Enum);
				}
			}
			return Catalogue;
		}

		/** Whether a type can be declared at all: reflectable, and its Verse name unique within its module. */
		bool IsDeclarable(const UStruct* Type) const
		{
			return Type && IsScriptPackage(Type->GetOutermost()) && GetCatalogue(GetModuleName(Type)).Types.Contains(Type);
		}

		bool IsDeclarable(const UEnum* Enum) const
		{
			return Enum && IsScriptPackage(Enum->GetOutermost()) && GetCatalogue(GetModuleName(Enum)).Enums.Contains(Enum);
		}
	};
} // namespace Private

FString GetPackageName(FName ModuleName)
{
	return FString::Printf(TEXT("Script/%s"), *ModuleName.ToString());
}

FString GetVersePath(FName ModuleName)
{
	return FString::Printf(TEXT("/Script/%s"), *ModuleName.ToString());
}

/*
 * Stateless binding
 * =================
 * No declaration text is generated. Every loaded UE module gets an empty External package (`Script/<Module>` at Verse
 * path `/Script/<Module>`), so that a type reached through any signature has a home, and the compiler's lookup hook
 * (uLang::IDefinitionProvider) materializes definitions the first time a name is looked up: a type or enum by its Verse
 * name in a module, a member by its UE name in a class or struct, and a class in UE spelling as the module of its static
 * functions. Definitions are built the way CSemanticProgram::PopulateCoreAPI builds the core API, with no syntax tree;
 * the UE object each one stands for is kept in a side table the class generator reads (FindReflectedObject) in place of
 * an `@import_as` attribute. See Docs/VerseStatelessBinding.md.
 */
namespace Private
{
	/** Name of the empty package that stands for a content root, e.g. "Content/Game". */
	static FString GetContentPackageName(FName Root)
	{
		return FString::Printf(TEXT("Content/%s"), *Root.ToString());
	}

	/** Verse path of that package: the content root itself, e.g. "/Game". Content directories below it are submodules. */
	static FString GetContentVersePath(FName Root)
	{
		return FString::Printf(TEXT("/%s"), *Root.ToString());
	}

	/** Everything one build materializes. Discarded when the next project is assembled. */
	struct FStatelessBuild
	{
		FCatalogues Catalogues; // What each module can declare, name collisions resolved.
		UClass* GeneratedClassBase = FindObject<UClass>(nullptr, TEXT("/Script/Engine.BlueprintGeneratedClass")); // Null without the Engine module.
		UClass* BlueprintAssetBase = FindObject<UClass>(nullptr, TEXT("/Script/Engine.BlueprintCore"));           // Likewise.
		UClass* WorldClass = FindObject<UClass>(nullptr, TEXT("/Script/Engine.World"));                           // Likewise.
		uLang::CSemanticProgram* Program = nullptr;
		FString ReflectionDir;                                         // Where verse.reflection.Dump writes.
		TArray<FName> Modules;                                         // Every loaded UE module, each with a `Script/<Module>` package.
		TMap<const uLang::CDefinition*, UObject*> Objects;             // What FindReflectedObject answers.
		TMap<const UStruct*, uLang::CClass*> Classes;                 // Null once known not to be declarable.
		TMap<const uLang::CClass*, const UStruct*> TypesByClass;
		TMap<const UEnum*, uLang::CEnumeration*> Enums;
		TMap<const UClass*, uLang::CModule*> StaticModules;
		TMap<const uLang::CModule*, const UClass*> StaticOwnersByModule;
		TMap<const uLang::CModule*, FName> UEModulesByModule;
		TMap<FName, uLang::CModulePart*> ModuleParts;
		TMap<const uLang::CModule*, FString> ContentDirsByModule;      // Module -> the content directory it stands for (`/Game/Blueprints`), empty for any other module.
		TMap<FString, uLang::CModulePart*> ContentParts;               // Content directory -> its module part; null once known to have none.
		TMap<FString, UObject*> LoadedAssets;                          // Asset package path -> the Blueprint class, enum, struct or value asset loaded for it; null once known to have none.
		TMap<FString, uLang::CDataDefinition*> AssetValues;            // Asset package path -> the data definition for its value asset; null once known undeclarable.
		TMap<FName, TArray<FName>> ContentImporters;                   // Content root -> Verse packages that import a path under it, from the source scan.
		TArray<uLang::CModulePart*> LazyParts;                         // Module parts created here; see FStatelessIrFixup.
		bool bIrGenerated = false;                                     // Set by FStatelessIrFixup; parts then answer only for their IR package.
		TMap<const UScriptStruct*, bool> TransparentStructs;
		TMap<const UClass*, bool> StaticOwners;
		TMap<FString, const uLang::CTypeBase*> Refinements;
		TSet<TPair<const uLang::CLogicalScope*, FName>> InProgress;
		TSet<TPair<const uLang::CClass*, FName>> Members;              // Members created so far, by owning class.
		TSet<const uLang::CClass*> FieldsDone;                         // Classes whose declarable fields all exist.
		TMap<const uLang::CFunction*, BPVerseInterop::EDelegateOperation> DelegateOperations; // Cache that associates reflected functions to their delegate function type
		TMap<const UFunction*, uLang::CClass*> DelegateTypes;          // Delegate signature -> the class standing for the delegate; null once known undeclarable.
		TMap<const UFunction*, uLang::CClass*> DelegateParams;         // Delegate signature -> the class of its parameter struct; null likewise.
	};

	static uLang::CSymbol MakeSymbol(uLang::CSemanticProgram& Program, const FString& Name)
	{
		return Program.GetSymbols()->AddChecked(FULangConversionUtils::FStringToULangStr(Name).ToStringView());
	}

	static bool SameSpelling(const FString& A, const FString& B)
	{
		return A.Equals(B, ESearchCase::CaseSensitive);
	}

	static void SetPublic(uLang::CDefinition& Definition)
	{
		Definition.SetAccessLevel({uLang::SAccessLevel::EKind::Public});
	}

	static void MarkNative(uLang::CSemanticProgram& Program, uLang::CDefinition& Definition)
	{
		if (Program._nativeClass)
		{
			Definition.AddAttributeClass(Program._nativeClass);
		}
	}

	/** Revisions only rise toward the root scope and a signature revision must exceed its initial 1; the program's current revision satisfies both. */
	static uLang::SemanticRevision CurrentRevision(uLang::CSemanticProgram& Program)
	{
		return FMath::Max<uLang::SemanticRevision>(Program.GetRevision(), 2);
	}

	/** The analyzer sets a class's negative member types once, after analyzing all members; here members arrive one at a time. */
	static void CreateNegativeMember(uLang::CClass& Class, const uLang::CDefinition& Positive)
	{
		Positive.CreateNegativeDefinition(*Class.GetNegativeScope());
		const uLang::TArray<uLang::TSRef<uLang::CDefinition>>& Negatives = Class._Negative->GetDefinitions();
		uLang::CDefinition& Negative = *Negatives[Negatives.Num() - 1];
		if (const uLang::CDataDefinition* PositiveData = Positive.AsNullable<uLang::CDataDefinition>())
		{
			uLang::CDataDefinition& NegativeData = Negative.AsChecked<uLang::CDataDefinition>();
			NegativeData._NegativeType = PositiveData->GetType();
			NegativeData.SetType(PositiveData->_NegativeType);
		}
		else if (const uLang::CFunction* PositiveFunction = Positive.AsNullable<uLang::CFunction>())
		{
			uLang::CFunction& NegativeFunction = Negative.AsChecked<uLang::CFunction>();
			NegativeFunction._NegativeType = PositiveFunction->_Signature.GetFunctionType();
			NegativeFunction.SetSignature(
				uLang::SSignature(*PositiveFunction->_NegativeType, uLang::TArray<uLang::CDataDefinition*>(PositiveFunction->_Signature.GetParams())),
				PositiveFunction->GetSignatureRevision());
		}
	}

	static uLang::CClass* GetOrCreateClass(FStatelessBuild& Build, const UStruct* Type);
	static uLang::CEnumeration* GetOrCreateEnum(FStatelessBuild& Build, const UEnum* Enum);
	static bool HasDefinitionNamed(const uLang::CLogicalScope& Scope, const FString& Name);
	static uLang::CClass* GetOrCreateDelegateType(FStatelessBuild& Build, const UFunction& Signature);
	static uLang::CClass* GetOrCreateSoftReferenceType(FStatelessBuild& Build, bool bIsClass);
	static uLang::CClass* GetOrCreateTextType(FStatelessBuild& Build);
	static uLang::CClass* GetOrCreateNameType(FStatelessBuild& Build);
	static uLang::CFunction& DeclareFunction(FStatelessBuild& Build, uLang::CScope& Owner, uLang::CClass* OwningClass, const FString& Name, const TArray<FString>& ParamNames, const TArray<const uLang::CTypeBase*>& ParamTypes, const uLang::CTypeBase* ReturnType, uLang::SEffectSet Effects, bool bIsFinal);
	static uLang::CClass* GetOrCreateDelegateParams(FStatelessBuild& Build, const UFunction& Signature);
	static void EnsureFields(FStatelessBuild& Build, uLang::CClass& Class, const UStruct& Type);

	/** The root module part of the `Script/<Module>` package, where that module's types live. Null if the module has no package. */
	static uLang::CModulePart* GetModulePart(FStatelessBuild& Build, FName UEModule)
	{
		if (uLang::CModulePart* const* Known = Build.ModuleParts.Find(UEModule))
		{
			return *Known;
		}
		uLang::CModulePart* Result = nullptr;
		if (Build.Program)
		{
			const uLang::CUTF8String VersePath = FULangConversionUtils::FStringToULangStr(GetVersePath(UEModule));
			const uLang::CUTF8String PackageName = FULangConversionUtils::FStringToULangStr(GetPackageName(UEModule));
			if (const uLang::CModule* Module = Build.Program->FindDefinitionByVersePath<uLang::CModule>(VersePath.ToStringView()))
			{
				for (const uLang::CModulePart* Part : Module->GetParts())
				{
					const uLang::CAstPackage* Package = Part->GetIrPackage();
					if (Package && Package->_Name == PackageName)
					{
						Result = const_cast<uLang::CModulePart*>(Part);
						break;
					}
				}
			}
		}
		Build.ModuleParts.Add(UEModule, Result);
		return Result;
	}

	/** The UE module a Verse module stands for (`/Script/Engine` -> Engine), or NAME_None for any other module. */
	static FName GetUEModule(FStatelessBuild& Build, const uLang::CModule& Module)
	{
		if (const FName* Known = Build.UEModulesByModule.Find(&Module))
		{
			return *Known;
		}
		FName Result;
		if (const uLang::CAstPackage* Package = Module.GetIrPackage())
		{
			const FString ModuleName(UTF8_TO_TCHAR(Module.GetScopeName().AsCString()));
			if (SameSpelling(FULangConversionUtils::ULangStrToFString(Package->_VersePath), GetVersePath(FName(*ModuleName))))
			{
				Result = FName(*ModuleName);
			}
		}
		Build.UEModulesByModule.Add(&Module, Result);
		return Result;
	}

	static const uLang::CTypeBase* GetRefinement(FStatelessBuild& Build, const TCHAR* Name)
	{
		if (const uLang::CTypeBase* const* Known = Build.Refinements.Find(Name))
		{
			return *Known;
		}
		const uLang::CTypeBase* Type = nullptr;
		if (Build.Program)
		{
			const FString Path = FString::Printf(TEXT("%s/ue_reflection/%s"), ReflectionTypesVersePath, Name);
			if (const uLang::CTypeAlias* Alias = Build.Program->FindDefinitionByVersePath<uLang::CTypeAlias>(FULangConversionUtils::FStringToULangStr(Path).ToStringView()))
			{
				Type = Alias->GetType();
			}
		}
		if (Type)
		{
			Build.Refinements.Add(Name, Type);
		}
		return Type;
	}

	/**
	 * Whether the Verse type of a UE map key is `comparable`. Reflected structs are opaque and reflected classes are not
	 * `<unique>`, so neither can key a Verse map; the primitive, string and enum types can, and so can `name`, the one
	 * storage type that is comparable (GetOrCreateNameType).
	 */
	static bool IsComparableKey(const FProperty* Key)
	{
		return Key->IsA<FBoolProperty>() || Key->IsA<FNumericProperty>() || Key->IsA<FEnumProperty>()
			|| Key->IsA<FVerseStringProperty>() || Key->IsA<FStrProperty>() || Key->IsA<FNameProperty>();
	}

	/**
	 * Whether a UE property is an object reference the engine may leave null. A Verse class instance value cannot be null,
	 * so such a property is declared as an option (MapType). An object pointer carries CPF_NonNullable only when C++ spells
	 * it `TNonNullPtr<T>`, which is rare; every other `T*` or `TObjectPtr<T>` field, parameter and return value is nullable,
	 * as is a `TScriptInterface<I>`, whose Verse value is its object. A `TSubclassOf<T>` is nullable too but stays
	 * `subtype(t)`: the option of one is not a bare pointer on this backend (FVerseClassProperty carries no intrusive unset
	 * state), so it could not be read in place, and a null class value is left as it was.
	 */
	static bool IsNullableReference(const FProperty* Property)
	{
		return (Property->GetClass() == FObjectProperty::StaticClass() || Property->IsA<FInterfaceProperty>())
			&& !Property->HasAnyPropertyFlags(CPF_NonNullable);
	}

	static const uLang::CTypeBase* MapNonNullType(FStatelessBuild& Build, const FProperty* Property);

	/**
	 * Verse type of a UE property in any position: field, parameter or return value. Null where the property has no Verse
	 * type. Types whose UE layout matches the Verse one are accessed in place, FName among them as the storage type `name`;
	 * int32, int8, uint8, float and FString are converted by the backend wherever a value crosses between Verse and UE.
	 * TArray, TMap and TOptional are `[]t`,
	 * `[k]v` and `?t` of any mapped element type: a Verse array, map or option on this backend is the same FArrayProperty,
	 * FMapProperty or FOptionalProperty, so a container of in-place elements is copied whole by EX_Let, and one whose
	 * elements convert is copied element by element where it crosses (Verse::BPVerseInterop::ConvertValue, BPVerseInteropConversions.h).
	 * TSet is `[k]tuple()`, the keys of a map with no value: Verse has no set type, and a map's property class never matches
	 * a set's, so a set is copied element by element at every crossing whatever its element type.
	 *
	 * A nullable object reference (IsNullableReference) is `?t` of the reflected class: Blueprint lets every object pin be
	 * None, and Verse has no null, so the engine's `AActor*` is Verse's `?actor` wherever one appears, in a field, a
	 * parameter, a result or a container element alike. That option is read and written in place: the backend's object
	 * property is CPF_NonNullable, so its FOptionalProperty uses the intrusive unset state and is one pointer, null when
	 * unset, which is exactly the engine's layout (FObjectPropertyBase::HasIntrusiveUnsetOptionalState). The engine's own
	 * `TOptional<TObjectPtr<T>>` is `?t` too, not `??t`: its set-but-null state has no meaning an unset option lacks, and
	 * the backend's element-wise conversion of such an option lands a null in the intrusive state, which is unset.
	 */
	static const uLang::CTypeBase* MapType(FStatelessBuild& Build, const FProperty* Property)
	{
		const uLang::CTypeBase* Type = MapNonNullType(Build, Property);
		return Type && IsNullableReference(Property) ? &Build.Program->GetOrCreateOptionType(Type) : Type;
	}

	/** MapType without the option a nullable reference is wrapped in: the type of the value when there is one. */
	static const uLang::CTypeBase* MapNonNullType(FStatelessBuild& Build, const FProperty* Property)
	{
		uLang::CSemanticProgram& Program = *Build.Program;
		if (Property->ArrayDim != 1)
		{
			return nullptr;
		}
		if (Property->IsA<FBoolProperty>())
		{
			return &Program._logicType;
		}
		if (Property->IsA<FDoubleProperty>())
		{
			return Program._floatType;
		}
		if (Property->IsA<FInt64Property>())
		{
			return Program._intType;
		}
		if (Property->IsA<FVerseStringProperty>() || Property->IsA<FStrProperty>())
		{
			return Program._stringAlias ? Program._stringAlias->GetType() : nullptr;
		}
		if (Property->IsA<FNameProperty>())
		{
			return GetOrCreateNameType(Build);
		}
		if (Property->IsA<FIntProperty>())
		{
			return GetRefinement(Build, TEXT("int32_t"));
		}
		if (Property->IsA<FInt8Property>())
		{
			return GetRefinement(Build, TEXT("int8_t"));
		}
		if (Property->IsA<FFloatProperty>())
		{
			return GetRefinement(Build, TEXT("float32_t"));
		}
		if (const FByteProperty* ByteProperty = CastField<FByteProperty>(Property))
		{
			return ByteProperty->Enum ? static_cast<const uLang::CTypeBase*>(GetOrCreateEnum(Build, ByteProperty->Enum)) : GetRefinement(Build, TEXT("byte_t"));
		}
		if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
		{
			const FNumericProperty* Storage = EnumProperty->GetUnderlyingProperty();
			const bool bSupportedStorage = Storage->IsA<FByteProperty>() || Storage->IsA<FInt8Property>() || Storage->IsA<FIntProperty>() || Storage->IsA<FInt64Property>();
			return bSupportedStorage ? GetOrCreateEnum(Build, EnumProperty->GetEnum()) : nullptr;
		}
		if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
		{
			return GetOrCreateClass(Build, StructProperty->Struct);
		}
		if (const FMulticastDelegateProperty* MulticastProperty = CastField<FMulticastDelegateProperty>(Property))
		{
			return MulticastProperty->SignatureFunction ? GetOrCreateDelegateType(Build, *MulticastProperty->SignatureFunction) : nullptr;
		}
		if (Property->GetClass() == FObjectProperty::StaticClass())
		{
			// T* or TObjectPtr<T>: the reflected class, which MapType wraps in an option unless the pointer is TNonNullPtr<T>.
			return GetOrCreateClass(Build, static_cast<const FObjectProperty*>(Property)->PropertyClass);
		}
		if (const FInterfaceProperty* InterfaceProperty = CastField<FInterfaceProperty>(Property))
		{
			// TScriptInterface<I>: the object, typed by the Verse interface and wrapped in an option by MapType, since a null
			// interface is a null object. The interface pointer beside it is recomputed whenever a value crosses
			// (Verse::BPVerseInterop's conversion table, the FInterfaceProperty row).
			return GetOrCreateClass(Build, InterfaceProperty->InterfaceClass);
		}
		if (Property->IsA<FSoftObjectProperty>())
		{
			// TSoftObjectPtr<T> or TSoftClassPtr<T>: an opaque struct laid out as the pointer, T dropped (see GetOrCreateSoftReferenceType).
			return GetOrCreateSoftReferenceType(Build, Property->IsA<FSoftClassProperty>());
		}
		if (Property->IsA<FTextProperty>())
		{
			// FText: an opaque struct laid out as the text, localization kept (see GetOrCreateTextType).
			return GetOrCreateTextType(Build);
		}
		if (Property->GetClass() == FClassProperty::StaticClass())
		{
			// TSubclassOf<T>: a class value, which Verse types as `subtype(t)` and stores as the same UClass pointer.
			const UClass* MetaClass = static_cast<const FClassProperty*>(Property)->MetaClass;
			const uLang::CTypeBase* ClassType = GetOrCreateClass(Build, MetaClass ? MetaClass : UObject::StaticClass());
			return ClassType ? &Program.GetOrCreateSubtypeType(ClassType) : nullptr;
		}
		if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
		{
			const uLang::CTypeBase* Element = MapType(Build, ArrayProperty->Inner);
			return Element ? &Program.GetOrCreateArrayType(Element) : nullptr;
		}
		if (const FMapProperty* MapProperty = CastField<FMapProperty>(Property))
		{
			const uLang::CTypeBase* Key = IsComparableKey(MapProperty->KeyProp) ? MapType(Build, MapProperty->KeyProp) : nullptr;
			const uLang::CTypeBase* Value = Key ? MapType(Build, MapProperty->ValueProp) : nullptr;
			return Value ? &Program.GetOrCreateMapType(Key, Value) : nullptr;
		}
		if (const FSetProperty* SetProperty = CastField<FSetProperty>(Property))
		{
			const uLang::CTypeBase* Element = IsComparableKey(SetProperty->ElementProp) ? MapType(Build, SetProperty->ElementProp) : nullptr;
			return Element ? &Program.GetOrCreateMapType(Element, &Program._EmptyTupleType) : nullptr;
		}
		if (const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(Property))
		{
			const uLang::CTypeBase* Value = MapNonNullType(Build, OptionalProperty->GetValueProperty());
			return Value ? &Program.GetOrCreateOptionType(Value) : nullptr;
		}
		return nullptr;
	}

	/*
	 * Content
	 * =======
	 * A content root (`/Game`, `/Engine`, a plugin with content) is the Verse path of an empty package, and every directory
	 * below it is a submodule created on demand. A Blueprint in a directory is a class in that directory's module under
	 * its asset name (`BP_Flip_Actor`, the generated class's `_C` dropped), loaded when the compiler first names it. Any
	 * other asset that is not a map is a value there (`Cube` under `/Engine/BasicShapes`), of type `?t`; see DeclareValueAsset.
	 * Nothing is enumerated: a name is checked against the disk, and only what Verse code reaches is ever loaded.
	 */

	/** The content directory a module stands for, or empty. The root module of a `Content/<Root>` package stands for the root. */
	static FString GetContentDir(FStatelessBuild& Build, const uLang::CModule& Module)
	{
		if (const FString* Known = Build.ContentDirsByModule.Find(&Module))
		{
			return *Known;
		}
		FString Result;
		if (const uLang::CAstPackage* Package = Module.GetIrPackage())
		{
			const FName Root(UTF8_TO_TCHAR(Module.GetScopeName().AsCString()));
			if (SameSpelling(FULangConversionUtils::ULangStrToFString(Package->_VersePath), GetContentVersePath(Root))
				&& SameSpelling(FULangConversionUtils::ULangStrToFString(Package->_Name), GetContentPackageName(Root)))
			{
				Result = GetContentVersePath(Root);
			}
		}
		Build.ContentDirsByModule.Add(&Module, Result);
		return Result;
	}

	/** The module part for a content directory: the root module part of the root's package, or a submodule created here. */
	static uLang::CModulePart* GetOrCreateContentPart(FStatelessBuild& Build, const FString& Dir)
	{
		if (uLang::CModulePart* const* Known = Build.ContentParts.Find(Dir))
		{
			return *Known;
		}
		Build.ContentParts.Add(Dir, nullptr);
		int32 SlashIndex = INDEX_NONE;
		if (!Dir.FindLastChar(TEXT('/'), SlashIndex))
		{
			return nullptr;
		}
		uLang::CModulePart* Result = nullptr;
		if (SlashIndex == 0)
		{
			if (Build.Program)
			{
				const FName Root(*Dir.Mid(1));
				const uLang::CUTF8String VersePath = FULangConversionUtils::FStringToULangStr(Dir);
				const uLang::CUTF8String PackageName = FULangConversionUtils::FStringToULangStr(GetContentPackageName(Root));
				if (const uLang::CModule* Module = Build.Program->FindDefinitionByVersePath<uLang::CModule>(VersePath.ToStringView()))
				{
					for (const uLang::CModulePart* Part : Module->GetParts())
					{
						const uLang::CAstPackage* Package = Part->GetIrPackage();
						if (Package && Package->_Name == PackageName)
						{
							Result = const_cast<uLang::CModulePart*>(Part);
							Build.ContentDirsByModule.Add(Module, Dir);
							break;
						}
					}
				}
			}
		}
		else if (uLang::CModulePart* ParentPart = GetOrCreateContentPart(Build, Dir.Left(SlashIndex)))
		{
			const FString Name = Dir.Mid(SlashIndex + 1);
			if (IsValidIdentifier(Name))
			{
				// As GetOrCreateStaticModule: a module for the directory, plus the part that holds its classes and subdirectories.
				uLang::CSemanticProgram& Program = ParentPart->GetProgram();
				uLang::TSRef<uLang::CModule> NewModule = ParentPart->RegisterModule(MakeSymbol(Program, Name));
				ParentPart->GetLogicalScope().AddRegisteredDefinition(NewModule);
				NewModule->SetAstPackage(ParentPart->GetAstPackage());
				SetPublic(*NewModule);
				uLang::CModulePart& NewPart = NewModule->CreatePart(ParentPart, /*bExplicitDefinition*/ true);
				NewPart.SetAstPackage(ParentPart->GetAstPackage());
				NewModule->SetRevision(CurrentRevision(Program));
				Build.LazyParts.Add(&NewPart);
				Build.ContentDirsByModule.Add(NewModule.Get(), Dir);
				Result = &NewPart;
			}
		}
		Build.ContentParts.FindChecked(Dir) = Result;
		return Result;
	}

	/** A Blueprint's generated class, if this is the current one: not a skeleton and not a copy superseded by reinstancing. */
	static uLang::TArray<uLang::CClass*> GetSuperInterfaces(FStatelessBuild& Build, const UClass* Class);

	static const UClass* AsGeneratedClass(const FStatelessBuild& Build, const UStruct* Type)
	{
		const UClass* Class = Cast<UClass>(Type);
		if (!Class || !Build.GeneratedClassBase || !Class->GetClass()->IsChildOf(Build.GeneratedClassBase))
		{
			return nullptr;
		}
		if (Class->HasAnyClassFlags(CLASS_NewerVersionExists) || Class->GetAuthoritativeClass() != Class)
		{
			return nullptr;
		}
		return Class;
	}

	/** Verse name of a Blueprint class: its asset name, which is the generated class name without the `_C`. */
	static FString GetGeneratedVerseName(const UClass* Class)
	{
		FString Name = Class->GetName();
		if (Name.EndsWith(TEXT("_C"), ESearchCase::CaseSensitive))
		{
			Name.LeftChopInline(2);
		}
		return Name;
	}

	static uLang::CClass* GetOrCreateClass(FStatelessBuild& Build, const UStruct* Type);
	static void BindBlueprint(const UClass& Class, const TArray<FName>* Importers);          // Recorded for the next build to compare; below.
	static void BindEnumAsset(const UEnum& Enum, const TArray<FName>* Importers);            // Likewise.
	static void BindStructAsset(const UScriptStruct& Struct, const TArray<FName>* Importers); // Likewise.
	static void BindValueAsset(const UObject& Asset, const UObject& Named, const TArray<FName>* Importers); // Likewise.

	/** The Verse packages that import the content root an asset lives under, or null if none does. */
	static const TArray<FName>* FindImporters(FStatelessBuild& Build, const UObject& Asset)
	{
		const FString PackageName = Asset.GetOutermost()->GetName();
		int32 RootEnd = INDEX_NONE;
		return Build.ContentImporters.Find(FName(*(PackageName.Mid(1).FindChar(TEXT('/'), RootEnd) ? PackageName.Mid(1, RootEnd) : PackageName.Mid(1))));
	}

	/**
	 * The program's definition at a Verse path. UObject::GetVersePath lower-cases the domain (`/unrealengine.com/...`) while
	 * the program spells it as written, so the first segment is matched case-insensitively and the rest exactly, as
	 * CSemanticProgram::FindDefinitionByVersePath does.
	 */
	static uLang::CDefinition* FindDefinitionAtVersePath(const uLang::CSemanticProgram& Program, const FString& VersePath)
	{
		TArray<FString> Segments;
		VersePath.ParseIntoArray(Segments, TEXT("/"), /*InCullEmpty*/ true);
		const uLang::CLogicalScope* Scope = &Program;
		uLang::CDefinition* Result = nullptr;
		for (int32 Index = 0; Index < Segments.Num() && Scope; ++Index)
		{
			uLang::CDefinition* Match = nullptr;
			for (const uLang::TSRef<uLang::CDefinition>& Definition : Scope->GetDefinitions())
			{
				const FString Name(UTF8_TO_TCHAR(Definition->AsNameCString()));
				if (Name.Equals(Segments[Index], Index == 0 ? ESearchCase::IgnoreCase : ESearchCase::CaseSensitive))
				{
					Match = &*Definition;
					break;
				}
			}
			if (Index == Segments.Num() - 1)
			{
				Result = Match;
			}
			Scope = Match ? Match->DefinitionAsLogicalScopeNullable() : nullptr;
		}
		return Result;
	}

	/** The Verse package whose types the generator puts in a UPackage (FSolClassGenerator::FindOrCreateUPackage), or null. */
	static const uLang::CAstPackage* FindAstPackage(FStatelessBuild& Build, const UPackage& Package)
	{
		const FName VersePackageName = Verse::FPackageName::GetVersePackageNameFromUPackagePath(Package.GetFName());
		const uLang::TSPtr<uLang::CAstProject>& Project = Build.Program->GetIrProject();
		return VersePackageName.IsNone() || !Project ? nullptr : Project->FindPackageByName(FULangConversionUtils::FStringToULangStr(VersePackageName.ToString()));
	}

	/**
	 * A type defined in Verse (a UVerseClass, UVerseStruct or UVerseEnum) is not reflected: it is the program's own
	 * definition. A Blueprint's superclass or a member's type may be one. A generated type carries its Verse path. A
	 * placeholder does not: the linker stands one in for a Verse class an asset imported before any build generated it
	 * (FLinkerLoad::TryCreatePlaceholderClassImport), and all it has is the object path the generator will give the real
	 * one: the package's UPackage and the scope path below the package root with `-` between modules
	 * (FVerseSemanticTypeQuery::GetAssetName).
	 */
	template<typename DefinitionType>
	static DefinitionType* FindVerseDefinition(FStatelessBuild& Build, const UObject& Type)
	{
		if (!Build.Program)
		{
			return nullptr;
		}
		FString VersePath = Type.GetVersePath().ToString();
		if (VersePath.IsEmpty())
		{
			if (const uLang::CAstPackage* Package = FindAstPackage(Build, *Type.GetOutermost()))
			{
				VersePath = FULangConversionUtils::ULangStrToFString(Package->_VersePath) / Type.GetName().Replace(TEXT("-"), TEXT("/"));
			}
		}
		uLang::CDefinition* Definition = VersePath.IsEmpty() ? nullptr : FindDefinitionAtVersePath(*Build.Program, VersePath);
		DefinitionType* Typed = Definition ? Definition->AsNullable<DefinitionType>() : nullptr;
		if (!Typed)
		{
			UE_LOGF(LogVerseScriptReflection, Verbose, "No Verse definition at `%ls` for %ls.", *VersePath, *Type.GetPathName());
		}
		return Typed;
	}

	/** Creates the Verse class for a UE type in a module part: the shared tail of GetOrCreateClass for native and Blueprint classes. */
	static uLang::CClass& DeclareClass(FStatelessBuild& Build, uLang::CModulePart& Part, const UStruct* Type, const FString& Name, uLang::CClass* Super, uLang::TArray<uLang::CClass*>&& SuperInterfaces = {})
	{
		uLang::CSemanticProgram& Program = Part.GetProgram();
		const UClass* Class = Cast<UClass>(Type);
		const bool bIsInterface = Class && Class->HasAnyClassFlags(CLASS_Interface);
		uLang::CClass& NewClass = Part.CreateClass(MakeSymbol(Program, Name), Super, MoveTemp(SuperInterfaces), bIsInterface ? uLang::EClassKind::Interface : Class ? uLang::EClassKind::Class : uLang::EClassKind::Struct);
		SetPublic(NewClass);
		MarkNative(Program, NewClass);
		if (Class && !bIsInterface && Class->HasAnyClassFlags(CLASS_Abstract) && Program._abstractClass)
		{
			NewClass._EffectAttributable.AddAttributeClass(Program._abstractClass);
		}
		NewClass.SetInheritanceInitialized();
		NewClass.SetEffectAttributesAnalyzed(); // Added analyzed, above.
		NewClass.SetRevision(CurrentRevision(Program)); // The class generator processes classes whose revision differs from the package's, which is 0.
		Build.Classes.FindChecked(Type) = &NewClass;
		Build.TypesByClass.Add(&NewClass, Type);
		Build.Objects.Add(&NewClass, const_cast<UStruct*>(Type));
		EnsureFields(Build, NewClass, *Type); // Every class has its fields from the start; see EnsureFields.
		NewClass.SetMembersAdded();
		UE_LOGF(LogVerseScriptReflection, Verbose, "Materialized %ls as `%ls` (revision %u, package %hs).", *Type->GetPathName(), *Name, NewClass.GetRevision(), Part.GetIrPackage() ? Part.GetIrPackage()->_Name.AsCString() : "none");
		return NewClass;
	}

	/**
	 * Where a class, interface or struct of either origin is declared, and as what. A native type lives in its UE module's
	 * part under its snake-cased name, when the module's catalogue admits it. An asset lives in its content directory's
	 * module under its asset name: a Blueprint class or interface (the generated class's name without the `_C`) when not
	 * deprecated or hidden, a struct asset (UUserDefinedStruct) when its last compile succeeded; both are bound for the
	 * next build to compare, here, the first time the type is reached. A struct asset's fields go under their authored
	 * names (GetFieldName); otherwise it behaves as a native struct. Unset for a type that is not declarable.
	 */
	struct FTypeHome
	{
		uLang::CModulePart* Part = nullptr;
		FString Name;
		bool bIsAsset = false;
	};
	static TOptional<FTypeHome> FindTypeHome(FStatelessBuild& Build, const UStruct* Type)
	{
		FTypeHome Home;
		if (const UClass* Generated = AsGeneratedClass(Build, Type))
		{
			Home.Name = GetGeneratedVerseName(Generated);
			Home.bIsAsset = true;
			if (Generated->HasAnyClassFlags(CLASS_Deprecated | CLASS_Hidden) || !IsValidIdentifier(Home.Name))
			{
				return {};
			}
			Home.Part = GetOrCreateContentPart(Build, ::FPackageName::GetLongPackagePath(Generated->GetOutermost()->GetName()));
			if (Home.Part)
			{
				BindBlueprint(*Generated, FindImporters(Build, *Generated)); // Whether named by Verse code or reached through a signature.
			}
		}
		else if (IsStructAsset(Type))
		{
			const UScriptStruct& Struct = *CastChecked<UScriptStruct>(Type);
			Home.Name = Struct.GetName();
			Home.bIsAsset = true;
			if (!IsValidIdentifier(Home.Name))
			{
				UE_LOGF(LogVerseScriptReflection, Warning, "Not declaring %ls: `%ls` is not a Verse identifier.", *Struct.GetPathName(), *Home.Name);
				return {};
			}
			if (const UUserDefinedStruct* UserStruct = Cast<UUserDefinedStruct>(&Struct); UserStruct && UserStruct->Status != UDSS_UpToDate)
			{
				UE_LOGF(LogVerseScriptReflection, Warning, "Not declaring %ls: its last compile did not succeed (status %d).", *Struct.GetPathName(), static_cast<int32>(UserStruct->Status));
				return {};
			}
			Home.Part = GetOrCreateContentPart(Build, ::FPackageName::GetLongPackagePath(Struct.GetOutermost()->GetName()));
			if (Home.Part)
			{
				BindStructAsset(Struct, FindImporters(Build, Struct)); // Likewise.
			}
		}
		else if (Build.Catalogues.IsDeclarable(Type))
		{
			Home.Name = ToVerseTypeName(Type->GetName());
			Home.Part = GetModulePart(Build, GetModuleName(Type));
		}
		return Home.Part ? TOptional<FTypeHome>(MoveTemp(Home)) : TOptional<FTypeHome>();
	}

	static uLang::CClass* GetOrCreateClass(FStatelessBuild& Build, const UStruct* Type)
	{
		if (uLang::CClass* const* Existing = Build.Classes.Find(Type))
		{
			return *Existing;
		}
		Build.Classes.Add(Type, nullptr);
		if (Type->IsA<UVerseClass>() || Type->IsA<UVerseStruct>())
		{
			uLang::CClass* Found = FindVerseDefinition<uLang::CClass>(Build, *Type);
			Build.Classes.FindChecked(Type) = Found;
			return Found;
		}
		const TOptional<FTypeHome> Home = FindTypeHome(Build, Type);
		if (!Home)
		{
			return nullptr;
		}
		const UClass* Class = Cast<UClass>(Type);
		if (Class == nullptr)
		{
			return &DeclareClass(Build, *Home->Part, Type, Home->Name, nullptr);
		}
		if (Class->HasAnyClassFlags(CLASS_Interface))
		{
			// An interface. Its parent below UInterface, when it has one (a Blueprint interface never does), is its super interface.
			uLang::TArray<uLang::CClass*> SuperInterfaces;
			if (const UClass* Parent = Class->GetSuperClass(); Parent && Parent != UInterface::StaticClass())
			{
				if (uLang::CClass* SuperInterface = GetOrCreateClass(Build, Parent))
				{
					SuperInterfaces.Add(SuperInterface);
				}
			}
			return &DeclareClass(Build, *Home->Part, Type, Home->Name, nullptr, MoveTemp(SuperInterfaces));
		}
		// The superclass is always declared, members or not: subtyping is what lets a value flow to a parameter of a base
		// type. A native class whose superclass has no Verse class is a root (UObject is); a Blueprint class is never one,
		// so without a declarable superclass values of it could not flow anywhere, and it is not declared either.
		uLang::CClass* Super = Class->GetSuperClass() ? GetOrCreateClass(Build, Class->GetSuperClass()) : nullptr;
		if (!Super && Home->bIsAsset)
		{
			UE_LOGF(LogVerseScriptReflection, Verbose, "Not declaring %ls: its superclass %ls has no Verse class.", *Class->GetPathName(), *GetPathNameSafe(Class->GetSuperClass()));
			return nullptr;
		}
		return &DeclareClass(Build, *Home->Part, Type, Home->Name, Super, GetSuperInterfaces(Build, Class));
	}

	/**
	 * The Verse interfaces for the interfaces a class implements itself (UClass::Interfaces; the inherited ones come with
	 * the superclass), which is how the interface's functions become members of the class. One with no Verse interface
	 * is skipped.
	 */
	static uLang::TArray<uLang::CClass*> GetSuperInterfaces(FStatelessBuild& Build, const UClass* Class)
	{
		uLang::TArray<uLang::CClass*> Result;
		if (Class)
		{
			for (const FImplementedInterface& Implemented : Class->Interfaces)
			{
				if (uLang::CClass* Interface = GetOrCreateClass(Build, Implemented.Class))
				{
					Result.Add(Interface);
				}
			}
		}
		return Result;
	}

	/** Creates the Verse enum for a UEnum in a module part: the shared tail of GetOrCreateEnum for native enums and enum assets. */
	static uLang::CEnumeration& DeclareEnum(FStatelessBuild& Build, uLang::CModulePart& Part, const UEnum& Enum, const FString& Name, const TArray<TPair<FString, int64>>& Enumerators)
	{
		uLang::CSemanticProgram& Program = Part.GetProgram();
		uLang::CEnumeration& Enumeration = Part.CreateEnumeration(MakeSymbol(Program, Name));
		SetPublic(Enumeration);
		MarkNative(Program, Enumeration);
		for (const TPair<FString, int64>& Enumerator : Enumerators)
		{
			// The UEnum's own value, so EmitEnumerator needs no lookup; the callers keep it within a byte.
			SetPublic(Enumeration.CreateEnumerator(MakeSymbol(Program, Enumerator.Key), static_cast<int32_t>(Enumerator.Value)));
		}
		Enumeration.SetRevision(CurrentRevision(Program));
		Build.Enums.FindChecked(&Enum) = &Enumeration;
		Build.Objects.Add(&Enumeration, const_cast<UEnum*>(&Enum));
		UE_LOGF(LogVerseScriptReflection, Verbose, "Materialized %ls as `%ls` with %d enumerators.", *Enum.GetPathName(), *Name, Enumerators.Num());
		return Enumeration;
	}

	/**
	 * An enum asset is an enum in its directory's module under its asset name, as a Blueprint is a class. Its entries are
	 * known by their authored names, the enum editor's display names (the internal names are NewEnumerator0..N), so those
	 * are the Verse enumerators. An entry whose authored name is not a Verse identifier drops the whole enum: a partial enum
	 * could not be matched exhaustively, and an invented spelling could not be found again by name.
	 */
	static uLang::CEnumeration* DeclareEnumAsset(FStatelessBuild& Build, const UEnum& Enum)
	{
		const FString Name = Enum.GetName();
		if (!IsValidIdentifier(Name))
		{
			UE_LOGF(LogVerseScriptReflection, Warning, "Not declaring %ls: `%ls` is not a Verse identifier.", *Enum.GetPathName(), *Name);
			return nullptr;
		}
		TArray<TPair<FString, int64>> Enumerators;
		for (int32 Index : GetVerseEnumerators(&Enum))
		{
			const FString EntryName = Enum.GetAuthoredNameStringByIndex(Index);
			const int64 Value = Enum.GetValueByIndex(Index);
			const bool bDuplicate = Enumerators.ContainsByPredicate([&EntryName](const TPair<FString, int64>& Known) { return Known.Key.Equals(EntryName, ESearchCase::CaseSensitive); });
			if (!IsValidIdentifier(EntryName) || bDuplicate || Value < 0 || Value > MAX_uint8)
			{
				UE_LOGF(LogVerseScriptReflection, Warning, "Not declaring %ls: its entry `%ls` (value %lld) cannot be a Verse enumerator.", *Enum.GetPathName(), *EntryName, Value);
				return nullptr;
			}
			Enumerators.Emplace(EntryName, Value);
		}
		if (Enumerators.IsEmpty())
		{
			return nullptr;
		}
		uLang::CModulePart* Part = GetOrCreateContentPart(Build, ::FPackageName::GetLongPackagePath(Enum.GetOutermost()->GetName()));
		if (!Part)
		{
			return nullptr;
		}
		BindEnumAsset(Enum, FindImporters(Build, Enum)); // Whether named by Verse code or reached through a signature.
		return &DeclareEnum(Build, *Part, Enum, Name, Enumerators);
	}

	static uLang::CEnumeration* GetOrCreateEnum(FStatelessBuild& Build, const UEnum* Enum)
	{
		if (uLang::CEnumeration* const* Existing = Build.Enums.Find(Enum))
		{
			return *Existing;
		}
		Build.Enums.Add(Enum, nullptr);
		if (Enum->IsA<UVerseEnum>())
		{
			uLang::CEnumeration* Found = FindVerseDefinition<uLang::CEnumeration>(Build, *Enum);
			Build.Enums.FindChecked(Enum) = Found;
			return Found;
		}
		if (IsEnumAsset(Enum))
		{
			return DeclareEnumAsset(Build, *Enum);
		}
		if (!Build.Catalogues.IsDeclarable(Enum))
		{
			return nullptr;
		}
		uLang::CModulePart* Part = GetModulePart(Build, GetModuleName(Enum));
		if (!Part)
		{
			return nullptr;
		}
		TArray<TPair<FString, int64>> Enumerators;
		for (int32 Index : GetVerseEnumerators(Enum))
		{
			Enumerators.Emplace(Enum->GetNameStringByIndex(Index), Enum->GetValueByIndex(Index)); // IsReflectableEnum checked the names and values.
		}
		return &DeclareEnum(Build, *Part, *Enum, GetVerseName(Enum), Enumerators);
	}

	/** Whether a class has static functions Verse can call; such a class is also a module of them, in UE spelling. */
	static bool IsStaticOwner(FStatelessBuild& Build, const UClass* Class)
	{
		if (const bool* Known = Build.StaticOwners.Find(Class))
		{
			return *Known;
		}
		bool bResult = false;
		if (!Class->HasAnyClassFlags(CLASS_Deprecated | CLASS_NewerVersionExists) && IsValidIdentifier(Class->GetName()))
		{
			for (TFieldIterator<UFunction> FunctionIt(Class, EFieldIterationFlags::None); FunctionIt; ++FunctionIt)
			{
				if (FunctionIt->HasAnyFunctionFlags(FUNC_Static) && IsBlueprintExposedFunction(*FunctionIt) && IsValidIdentifier(FunctionIt->GetName()))
				{
					bResult = true;
					break;
				}
			}
		}
		Build.StaticOwners.Add(Class, bResult);
		return bResult;
	}

	static uLang::CModule* GetOrCreateStaticModule(FStatelessBuild& Build, const UClass* Owner)
	{
		if (uLang::CModule* const* Existing = Build.StaticModules.Find(Owner))
		{
			return *Existing;
		}
		Build.StaticModules.Add(Owner, nullptr);
		uLang::CModulePart* Part = GetModulePart(Build, GetModuleName(Owner));
		if (!Part)
		{
			return nullptr;
		}
		uLang::CSemanticProgram& Program = Part->GetProgram();
		// As FindOrCreateModuleByPath creates a module for a path segment, plus the part that holds the functions.
		uLang::TSRef<uLang::CModule> NewModule = Part->RegisterModule(MakeSymbol(Program, Owner->GetName()));
		Part->GetLogicalScope().AddRegisteredDefinition(NewModule);
		SetPublic(*NewModule);
		uLang::CModulePart& NewPart = NewModule->CreatePart(Part, /*bExplicitDefinition*/ true);
		if (Build.bIrGenerated)
		{
			// Only a dump creates modules this late (FDumpInjection); FStatelessIrFixup has already run.
			NewModule->SetIrPackage(Part->GetIrPackage());
			NewPart.SetIrPackage(Part->GetIrPackage());
		}
		else
		{
			NewModule->SetAstPackage(Part->GetAstPackage());
			NewPart.SetAstPackage(Part->GetAstPackage());
			Build.LazyParts.Add(&NewPart);
		}
		NewModule->SetRevision(CurrentRevision(Program));
		Build.StaticModules.FindChecked(Owner) = NewModule.Get();
		Build.StaticOwnersByModule.Add(NewModule.Get(), Owner);
		Build.Objects.Add(NewModule.Get(), const_cast<UClass*>(Owner));
		return NewModule.Get();
	}

	/** A struct's fields are declared only if every field of the flattened UE struct has a Verse type (see AppendStruct). */
	static bool IsTransparentStruct(FStatelessBuild& Build, const UScriptStruct* Struct)
	{
		if (const bool* Known = Build.TransparentStructs.Find(Struct))
		{
			return *Known;
		}
		bool bResult = false;
		FCaseSensitiveStringSet MemberNames;
		for (TFieldIterator<FProperty> PropertyIt(Struct, EFieldIterationFlags::IncludeSuper); PropertyIt; ++PropertyIt)
		{
			bResult = true;
			const FString Name = GetFieldName(*Struct, **PropertyIt);
			if (MapType(Build, *PropertyIt) == nullptr || !IsValidIdentifier(Name) || MemberNames.Contains(Name))
			{
				bResult = false;
				break;
			}
			MemberNames.Add(Name);
		}
		if (bResult)
		{
			Build.TransparentStructs.Add(Struct, bResult); // A negative answer may be early: a field's refinement type may not be analyzed yet.
		}
		return bResult;
	}

	/** AppendFunction with definitions instead of text: inputs are parameters, return value and outputs the results, tuple when several. */
	static const uLang::CTypeBase* MakeTupleType(uLang::CSemanticProgram& Program, const TArray<const uLang::CTypeBase*>& Types)
	{
		uLang::CTupleType::ElementArray Elements;
		for (const uLang::CTypeBase* Type : Types)
		{
			Elements.Add(Type);
		}
		return &Program.GetOrCreateTupleType(MoveTemp(Elements));
	}

	/** Verse parameter type of a parameter list: the one parameter itself, else a tuple (an empty one for none). */
	static const uLang::CTypeBase* MakeParamsType(uLang::CSemanticProgram& Program, const TArray<const uLang::CTypeBase*>& ParamTypes)
	{
		return ParamTypes.Num() == 1 ? ParamTypes[0] : MakeTupleType(Program, ParamTypes);
	}

	/*
	 * Delegate structs
	 * ================
	 * The structs synthesized for a delegate (its type, its parameters) are imported by the generated Verse classes that use
	 * them, so a cooked game has to load them. They live in a package of their own per package declaring delegates, under
	 * `_Verse`, where the cooker cooks in-memory packages from memory (FPackageName::IsVersePackage):
	 *   /Script/<Module>          -> /<Mount>/_Verse/ScriptReflection/Script/<Module>, <Mount> being the module's plugin
	 *                                when it can hold content, else Engine;
	 *   /<Root>/<Path>/<Asset>    -> /<Root>/_Verse/ScriptReflection/Content/<Path>/<Asset> for a Blueprint-declared one.
	 * The third segment is neither `VNI` nor `Assets`, so the Verse package machinery does not take it for a Verse package
	 * (Verse::FPackageName::GetVersePackageNameFromUPackagePath). The package is made as Solaris makes its generated class
	 * packages (in memory, runtime-generated, externally referenceable) and never dirtied; the cooker reaches it as a
	 * dependency of the `_Verse` package whose classes name the structs, and the game loads it before those classes.
	 */

#if WITH_ENGINE && WITH_EDITOR
	// Only the editor makes these packages (GetDelegateStructPackage); a server compiles Verse but has no IPluginManager::GetModuleOwnerPlugin.
	/** The struct package name of a delegate home (above); empty for a home no cooked game could load: transient, /Temp, /Memory. */
	static FString GetDelegateStructPackageName(const UPackage& Home)
	{
		const FString HomeName = Home.GetName();
		const FString Prefix = FString(Verse::Names::GetVerseSubPath<TCHAR>()) + TEXT("/ScriptReflection/");
		if (IsScriptPackage(&Home))
		{
			const FString Module = ::FPackageName::GetShortName(HomeName);
			const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().GetModuleOwnerPlugin(FName(*Module));
			FString Mount = Plugin && Plugin->CanContainContent() ? Plugin->GetMountedAssetPath() : FString(TEXT("/Engine/"));
			if (!Mount.EndsWith(TEXT("/")))
			{
				Mount += TEXT("/");
			}
			return Mount + Prefix + TEXT("Script/") + Module;
		}
		const int32 RootEnd = HomeName.Len() > 1 && HomeName[0] == TEXT('/') ? HomeName.Find(TEXT("/"), ESearchCase::CaseSensitive, ESearchDir::FromStart, 1) : INDEX_NONE;
		if (&Home == GetTransientPackage() || RootEnd == INDEX_NONE || ::FPackageName::IsMemoryPackage(HomeName) || ::FPackageName::IsTempPackage(HomeName))
		{
			return FString();
		}
		return HomeName.Left(RootEnd + 1) + Prefix + TEXT("Content/") + HomeName.RightChop(RootEnd + 1);
	}
#endif // WITH_ENGINE && WITH_EDITOR

	/** The struct package of a delegate, found or made (above). Null outside the editor or for a home no cooked game could load: the structs are then transient, as they were. */
	static UPackage* GetDelegateStructPackage(const UFunction& Signature)
	{
#if WITH_ENGINE && WITH_EDITOR
		const FString Name = GetDelegateStructPackageName(*Signature.GetOutermost());
		if (Name.IsEmpty())
		{
			return nullptr;
		}
		UPackage* Package = FindPackage(nullptr, *Name);
		if (Package == nullptr)
		{
			Package = ISolarisModule::Get().GetRuntime()->CreateUClassPackage(*Name);
		}
		if (Package)
		{
			Package->ClearGarbage();
		}
		return Package;
#else
		return nullptr;
#endif
	}

	/**
	 * A struct synthesized for a delegate, named after the signature's path in its package (`Actor:OnHit__DelegateSignature`
	 * -> `Actor-OnHit__DelegateSignature`, plus the suffix) in the delegate's struct package, so every build and the cook
	 * name the same object. One already there is reused while IsCurrent holds for it; one made for an older signature (a
	 * Blueprint recompile, a hot reload) is moved to the transient package as a dead Verse type is, and the classes still
	 * naming it keep it until they are rebuilt. Fill gives a new struct its properties and links it; when it says the struct
	 * does not lay out as the delegate needs, the struct is moved away too, so it does not hold the name, and null returned.
	 */
	static UScriptStruct* FindOrCreateDelegateStruct(const UFunction& Signature, const TCHAR* Suffix, TFunctionRef<bool(const UScriptStruct&)> IsCurrent, TFunctionRef<bool(UScriptStruct&)> Fill)
	{
		FString BaseName = Signature.GetPathName(Signature.GetOutermost());
		BaseName.ReplaceCharInline(TEXT('.'), TEXT('-'));
		BaseName.ReplaceCharInline(TEXT(':'), TEXT('-'));
		const FName Name(*(BaseName + Suffix));
		UPackage* Package = GetDelegateStructPackage(Signature);
		UScriptStruct* Struct = nullptr;
		if (Package == nullptr)
		{
			Struct = NewObject<UScriptStruct>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UScriptStruct::StaticClass(), Name), RF_Public | RF_Transient);
		}
		else
		{
			if (UObject* Existing = StaticFindObjectFast(nullptr, Package, Name))
			{
				UScriptStruct* ExistingStruct = Cast<UScriptStruct>(Existing);
				if (IsValid(ExistingStruct) && ExistingStruct->GetClass() == UScriptStruct::StaticClass() && IsCurrent(*ExistingStruct))
				{
					return ExistingStruct;
				}
				UE_LOGF(LogVerseScriptReflection, Verbose, "Retiring %ls: made for an older %ls.", *Existing->GetPathName(), *Signature.GetPathName());
				::Verse::Names::MakeTypeDead(Existing, GetTransientPackage());
			}
			Struct = NewObject<UScriptStruct>(Package, Name, RF_Public);
		}
		if (!Fill(*Struct))
		{
			if (Package)
			{
				::Verse::Names::MakeTypeDead(Struct, GetTransientPackage());
			}
			return nullptr;
		}
		return Struct;
	}

	/**
	 * A UScriptStruct holding copies of a delegate signature's input parameters (delegate structs, above). UE links a
	 * function's parameters by the rules it links a struct's members by, so each copy lands at its parameter's offset in the
	 * delegate's parameter block; that is verified. The block may end in padding the struct also has but UE's ParmsSize does
	 * not count (a trailing bool after a pointer, say): a callee reads only its fields, so that is accepted. Reused while its
	 * members are still the inputs by name and type.
	 */
	static UScriptStruct* FindOrCreateDelegateParamsStruct(const UFunction& Signature, TConstArrayView<const FProperty*> Inputs)
	{
		static TMap<TWeakObjectPtr<const UFunction>, TWeakObjectPtr<UScriptStruct>> Structs;
		if (const TWeakObjectPtr<UScriptStruct>* Found = Structs.Find(&Signature))
		{
			if (UScriptStruct* Existing = Found->Get())
			{
				return Existing;
			}
		}
		UScriptStruct* Result = FindOrCreateDelegateStruct(Signature, TEXT("-Params"),
			[Inputs](const UScriptStruct& Struct)
			{
				const FField* Field = Struct.ChildProperties;
				for (const FProperty* Input : Inputs)
				{
					const FProperty* Member = CastField<FProperty>(Field);
					if (Member == nullptr || Member->GetFName() != Input->GetFName() || Member->GetClass() != Input->GetClass() || Member->GetSize() != Input->GetSize() || !Member->SameType(Input))
					{
						return false;
					}
					Field = Field->Next;
				}
				return Field == nullptr;
			},
			[&Signature, Inputs](UScriptStruct& Struct)
			{
				FField** Tail = &Struct.ChildProperties;
				for (const FProperty* Input : Inputs)
				{
					FProperty* Copy = CastFieldChecked<FProperty>(FField::Duplicate(Input, &Struct, Input->GetFName()));
					Copy->PropertyFlags &= ~CPF_ParmFlags;
					Copy->Next = nullptr;
					*Tail = Copy;
					Tail = &Copy->Next;
				}
				Struct.Bind();
				Struct.StaticLink(/*bRelinkExistingProperties*/ true);

				const FField* Field = Struct.ChildProperties;
				for (const FProperty* Input : Inputs)
				{
					const FProperty* Copy = CastFieldChecked<FProperty>(Field);
					if (Copy->GetOffset_ForInternal() != Input->GetOffset_ForUFunction() || Copy->GetSize() != Input->GetSize())
					{
						UE_LOGF(LogVerseScriptReflection, Warning, "Not declaring the delegate %ls: parameter `%ls` is at offset %d in the parameter block but at %d in a struct.", *Signature.GetPathName(), *Input->GetName(), Input->GetOffset_ForUFunction(), Copy->GetOffset_ForInternal());
						return false;
					}
					Field = Field->Next;
				}
				return true;
			});
		if (Result)
		{
			Structs.Add(&Signature, Result);
		}
		return Result;
	}

	/**
	 * A UScriptStruct laid out as a multicast delegate property's storage: one multicast delegate of the signature (delegate
	 * structs, above). A sparse delegate (every built-in actor and component event) stores one byte in the object and keeps
	 * its invocation list in FSparseDelegateStorage, keyed by the owner the opcodes recover from the field's address; an
	 * inline one stores the list itself. Reused while its delegate is still of this signature and kind.
	 */
	static UScriptStruct* FindOrCreateDelegateTypeStruct(const UFunction& Signature)
	{
		static TMap<TWeakObjectPtr<const UFunction>, TWeakObjectPtr<UScriptStruct>> Structs;
		if (const TWeakObjectPtr<UScriptStruct>* Found = Structs.Find(&Signature))
		{
			if (UScriptStruct* Existing = Found->Get())
			{
				return Existing;
			}
		}
		const bool bIsSparse = Signature.IsA<USparseDelegateFunction>();
		UScriptStruct* Result = FindOrCreateDelegateStruct(Signature, TEXT(""),
			[&Signature, bIsSparse](const UScriptStruct& Struct)
			{
				const FMulticastDelegateProperty* Delegate = CastField<FMulticastDelegateProperty>(Struct.ChildProperties);
				const bool bIsKind = bIsSparse ? Delegate && Delegate->IsA<FMulticastSparseDelegateProperty>() : Delegate && Delegate->IsA<FMulticastInlineDelegateProperty>();
				return bIsKind && Delegate->SignatureFunction == &Signature && Delegate->Next == nullptr;
			},
			[&Signature, bIsSparse](UScriptStruct& Struct)
			{
				FMulticastDelegateProperty* Delegate = bIsSparse
					? static_cast<FMulticastDelegateProperty*>(new FMulticastSparseDelegateProperty(&Struct, TEXT("Delegate")))
					: static_cast<FMulticastDelegateProperty*>(new FMulticastInlineDelegateProperty(&Struct, TEXT("Delegate")));
				Delegate->SignatureFunction = const_cast<UFunction*>(&Signature); // TObjectPtr<UFunction>; the property only reads it.
				Struct.ChildProperties = Delegate;
				Struct.Bind();
				Struct.StaticLink(/*bRelinkExistingProperties*/ true);
				const int32 StorageSize = bIsSparse ? sizeof(FSparseDelegate) : sizeof(FMulticastScriptDelegate);
				return ensureMsgf(Struct.GetStructureSize() == StorageSize && Delegate->GetOffset_ForInternal() == 0, TEXT("A struct of one multicast delegate is not laid out as the delegate."));
			});
		if (Result)
		{
			Structs.Add(&Signature, Result);
		}
		return Result;
	}

	/** Where a delegate's types are declared: the module of a native one, the content directory of a Blueprint-declared one. */
	static uLang::CModulePart* GetDelegatePart(FStatelessBuild& Build, const UFunction& Signature)
	{
		const UPackage* Package = Signature.GetOutermost();
		return IsScriptPackage(Package) ? GetModulePart(Build, GetModuleName(&Signature)) : GetOrCreateContentPart(Build, ::FPackageName::GetLongPackagePath(Package->GetName()));
	}

	/** Verse name of a type synthesized for a delegate: snake_case in a UE module, the Blueprint's own spelling in content. */
	static FString GetDelegateVerseName(const UFunction& Signature, const TCHAR* Suffix)
	{
		return (IsScriptPackage(Signature.GetOutermost()) ? GetVerseName(&Signature) : GetDelegateTypeName(Signature)) + Suffix;
	}

	/** Whether a type synthesized for a delegate may take the name: nothing declared under it yet, and in a UE module the delegate is the catalogued one and the name is no type or enum's. */
	static bool IsDelegateNameFree(FStatelessBuild& Build, uLang::CModulePart& Part, const UFunction& Signature, const FString& Name)
	{
		if (!IsValidIdentifier(Name) || HasDefinitionNamed(*Part.GetModule(), Name))
		{
			return false;
		}
		if (!IsScriptPackage(Signature.GetOutermost()))
		{
			return true;
		}
		const FModuleCatalogue& Catalogue = Build.Catalogues.GetCatalogue(GetModuleName(&Signature));
		return Catalogue.DelegatesByVerseName.FindRef(GetVerseName(&Signature)) == &Signature
			&& !Catalogue.TypesByVerseName.Contains(Name) && !Catalogue.EnumsByVerseName.Contains(Name);
	}

	/**
	 * The Verse class standing for a delegate's parameters: a struct named `<delegate>_params` whose fields are the
	 * signature's inputs at their offsets in the parameter block. A Verse method taking one value of it has the delegate's
	 * own parameter layout, so a UE delegate binds it directly, by object and name, with nothing in between; the fields are
	 * read with the usual boundary conversions. Null when a parameter has no Verse type or is an output, or the name is taken.
	 */
	static uLang::CClass* GetOrCreateDelegateParams(FStatelessBuild& Build, const UFunction& Signature)
	{
		if (uLang::CClass* const* Known = Build.DelegateParams.Find(&Signature))
		{
			return *Known;
		}

		// Mapping a parameter type can declare a class whose fields reach this same delegate and so re-enter here; nothing is
		// cached until that is over, and the class map, which DeclareClass fills before it walks fields, says whether the
		// re-entrant call got there first.
		TArray<const FProperty*> Inputs;
		for (TFieldIterator<FProperty> ParamIt(&Signature, EFieldIterationFlags::None); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
		{
			if (MapType(Build, *ParamIt) == nullptr || BPVerseInterop::IsOutputParameter(*ParamIt))
			{
				UE_LOGF(LogVerseScriptReflection, Verbose, "Not declaring the delegate %ls: parameter `%ls` (%ls) has no Verse type or is an output.", *Signature.GetPathName(), *ParamIt->GetName(), *ParamIt->GetCPPType());
				Build.DelegateParams.Add(&Signature, nullptr);
				return nullptr;
			}
			Inputs.Add(*ParamIt);
		}
		if (uLang::CClass* const* Known = Build.DelegateParams.Find(&Signature))
		{
			return *Known;
		}
		uLang::CModulePart* Part = GetDelegatePart(Build, Signature);
		const FString Name = GetDelegateVerseName(Signature, TEXT("_params"));
		UScriptStruct* Struct = Part ? FindOrCreateDelegateParamsStruct(Signature, Inputs) : nullptr;
		if (Struct == nullptr || !IsDelegateNameFree(Build, *Part, Signature, Name))
		{
			UE_LOGF(LogVerseScriptReflection, Verbose, "Not declaring the delegate %ls: `%ls` is not a usable name here, or the parameters do not lay out as a struct.", *Signature.GetPathName(), *Name);
			Build.DelegateParams.Add(&Signature, nullptr);
			return nullptr;
		}
		if (uLang::CClass* const* Declared = Build.Classes.Find(Struct); Declared && *Declared)
		{
			return Build.DelegateParams.Add(&Signature, *Declared);
		}
		Build.Classes.Add(Struct, nullptr);
		uLang::CClass& Class = DeclareClass(Build, *Part, Struct, Name, nullptr);
		return Build.DelegateParams.Add(&Signature, &Class);
	}

	/**
	 * Verse function type of a dynamic delegate's callback: one parameter, the delegate's parameter struct (none for a
	 * parameterless delegate), and no result. A delegate with a return value is not declared: the delegate calls the
	 * Verse method directly, so nothing could convert the value it returns, and Blueprint events return nothing either.
	 */
	static const uLang::CFunctionType* MapDelegateSignature(FStatelessBuild& Build, const UFunction* Signature)
	{
		if (Signature == nullptr)
		{
			return nullptr;
		}
		if (Signature->GetReturnProperty())
		{
			UE_LOGF(LogVerseScriptReflection, Verbose, "Not declaring the delegate %ls: it returns a value.", *Signature->GetPathName());
			return nullptr;
		}
		uLang::CSemanticProgram& Program = *Build.Program;
		const uLang::CTypeBase* ParamsType = nullptr;
		if (Signature->NumParms == 0)
		{
			ParamsType = MakeParamsType(Program, {});
		}
		else
		{
			ParamsType = GetOrCreateDelegateParams(Build, *Signature);
			if (ParamsType == nullptr)
			{
				return nullptr;
			}
		}
		return &Program.GetOrCreateFunctionType(*ParamsType, Program._voidType, uLang::EffectSets::FunctionDefault);
	}

	/**
	 * The extension methods of a delegate type, in its module: `.Bind(Callback)`, `.Unbind(Callback)`, `.UnbindAll()` and
	 * `.Call(...)` with the signature's inputs. Each is a native function named as the analyzer names an extension method
	 * (`operator'.Bind'`) and shaped as the analyzer shapes one: two parameters, the receiver and the call's own arguments
	 * as one value (a tuple when there are several or none). Several delegate types in one module overload them by the
	 * receiver. None has a UFunction: the code generator compiles a call into the multicast opcode on the receiver field
	 * (EmitDelegateOperation), and that is where Blueprint's per-property rules (Assignable, Callable) are checked. Bind,
	 * Unbind and Call need the parameter struct; UnbindAll does not.
	 */
	static void DeclareDelegateOperations(FStatelessBuild& Build, uLang::CModulePart& Part, uLang::CClass& DelegateType, const UFunction& Signature)
	{
		uLang::CSemanticProgram& Program = Part.GetProgram();
		auto Declare = [&Build, &Part, &Program, &DelegateType, &Signature](const TCHAR* Verb, BPVerseInterop::EDelegateOperation Operation, const uLang::CTypeBase* ArgumentsType)
		{
			const uLang::CUTF8String Name = Program._IntrinsicSymbols.MakeExtensionFieldOpName(MakeSymbol(Program, Verb));
			uLang::CFunction& Function = DeclareFunction(Build, Part, nullptr, FULangConversionUtils::ULangStrToFString(Name), {TEXT("Delegate"), TEXT("Arguments")}, {&DelegateType, ArgumentsType}, &Program._voidType, uLang::EffectSets::FunctionDefault, /*bIsFinal*/ false);
			Function._ExtensionFieldAccessorKind = uLang::EExtensionFieldAccessorKind::ExtensionMethod;
			Build.DelegateOperations.Add(&Function, Operation);
		};
		Declare(TEXT("UnbindAll"), BPVerseInterop::EDelegateOperation::UnbindAll, MakeParamsType(Program, {}));
		const uLang::CFunctionType* CallbackType = MapDelegateSignature(Build, &Signature);
		if (CallbackType == nullptr)
		{
			return;
		}
		Declare(TEXT("Bind"), BPVerseInterop::EDelegateOperation::Bind, CallbackType);
		Declare(TEXT("Unbind"), BPVerseInterop::EDelegateOperation::Unbind, CallbackType);
		TArray<const uLang::CTypeBase*> InputTypes;
		for (TFieldIterator<FProperty> ParamIt(&Signature, EFieldIterationFlags::None); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
		{
			InputTypes.Add(MapType(Build, *ParamIt));
		}
		Declare(TEXT("Call"), BPVerseInterop::EDelegateOperation::Call, MakeParamsType(Program, InputTypes));
	}

	/**
	 * The Verse class standing for a delegate type: an opaque struct named after the delegate (`FOnHit` -> `on_hit`), laid
	 * out as the multicast delegate storage, so that a `BlueprintAssignable` property is a field of it and a read copies the
	 * invocation list. Its operations are the extension methods declared with it. Null when the name is taken.
	 */
	static uLang::CClass* GetOrCreateDelegateType(FStatelessBuild& Build, const UFunction& Signature)
	{
		if (uLang::CClass* const* Existing = Build.DelegateTypes.Find(&Signature))
		{
			return *Existing;
		}
		uLang::CClass*& Result = Build.DelegateTypes.Add(&Signature, nullptr);
		uLang::CModulePart* Part = GetDelegatePart(Build, Signature);
		const FString Name = GetDelegateVerseName(Signature, TEXT(""));
		if (Part == nullptr || !IsDelegateNameFree(Build, *Part, Signature, Name))
		{
			UE_LOGF(LogVerseScriptReflection, Verbose, "Not declaring the delegate %ls: `%ls` is not a usable name here.", *Signature.GetPathName(), *Name);
			return nullptr;
		}
		UScriptStruct* Struct = FindOrCreateDelegateTypeStruct(Signature);
		if (Struct == nullptr)
		{
			return nullptr;
		}
		Build.TransparentStructs.Add(Struct, false); // Its one member is the storage, not a field.
		Build.Classes.Add(Struct, nullptr);
		Result = &DeclareClass(Build, *Part, Struct, Name, nullptr);
		DeclareDelegateOperations(Build, *Part, *Result, Signature);
		return Result;
	}

	/*
	 * Storage types
	 * =============
	 * A UE value type with no UScriptStruct of its own gets a Verse type by way of a native UScriptStruct of Solaris's with one
	 * property (VerseSoftReferenceStorage.h, VerseTextStorage.h), laid out as the value and declared as an opaque struct in
	 * UObject's module, next to `object`, `soft_object_path` and `soft_class_path`. A field, parameter, return value or
	 * container element of it is then accessed in place, nothing is converted, and Blueprint's own library functions are the
	 * operations. Native, because a generated Verse class imports the struct by path and a cooked game must resolve that
	 * import: /Script/Solaris is always loaded. The delegate type structs are opaque the same way, but depend on the signature,
	 * so they are made at build time in a cookable package of their own (GetDelegateStructPackage).
	 *
	 * Soft references: TSoftObjectPtr<T> and TSoftClassPtr<T> are `soft_object_reference` and `soft_class_reference`, laid
	 * out as the pointer (FSoftObjectPtr), so the path is kept whether or not the asset is loaded. T is dropped: Verse has no
	 * parametric reflected type, and Blueprint's soft reference functions (KismetSystemLibrary) take a `TSoftObjectPtr<UObject>`
	 * whatever the pointee, which a nominal type per T could not flow to. Those are the operations: to and from
	 * `soft_object_path`, a string or an object, `IsValid...`, `Equal...`, `Load..._Blocking`.
	 *
	 * Text: FText is `text`, laid out as the FText, so a localized text keeps its namespace, key and source wherever it goes,
	 * where a conversion to `string` would have dropped them at every crossing, and a struct with a text member is
	 * transparent. KismetTextLibrary is the operations: `Conv_StringToText`, `Conv_TextToString`, `MakeInvariantText`,
	 * `TextIsEmpty`, `EqualEqual_TextText`, `Format`, the number, currency, percent and date formatters, `FindTextInLocalizationTable`.
	 *
	 * Name: FName is `name`. It used to be converted to `string` at every crossing, which lost what an FName is: two
	 * spellings of one name compare equal and are one key on the UE side, and a name reads back in the spelling the name
	 * table holds, so Verse's case-sensitive `=` and `[]` disagreed with UE about names that came back. To the compiler
	 * it is a storage type like the others, an opaque struct bound to FVerseNameStorage, and the one that is `comparable`:
	 * the Verse type carries `<uht_comparable>`, the attribute by which a native struct with only comparable fields is
	 * comparable (CClass::GetComparability). Past the compiler it is not a struct at all: in a BPVerse build the property
	 * generator gives a `name` an FNameProperty (VersePropertyGenerator.cpp, FClassTraits), so a `[name]t`, `?name` or
	 * `[]name` is the very property its UE counterpart is, and the code generator boxes it as the runtime kind Name
	 * (FRuntimeTypeName, VerseRuntimeType.h), an FName value with FName's identity and hash, which also compares with a
	 * `string` by FName's rules; no other dialect generates an FNameProperty, so no other dialect reaches the kind.
	 * KismetStringLibrary is the operations: `Conv_StringToName`, `Conv_NameToString`; KismetSystemLibrary's
	 * `MakeLiteralName`; KismetMathLibrary's `EqualEqual_NameName` and `NotEqual_NameName`.
	 */
	static FName GetStorageTypeModule()
	{
		return GetModuleName(UObject::StaticClass());
	}

	/**
	 * The opaque Verse struct of a storage struct, declared in UObject's module under the given name, once per build. A
	 * reflected struct is native to the compiler, and a native struct is `comparable` only when it says so with
	 * `<uht_comparable>` and every field of it is comparable (CClass::GetComparability); a storage type declares no fields,
	 * so for one that is comparable the attribute is the whole of it.
	 */
	static uLang::CClass* GetOrCreateStorageType(FStatelessBuild& Build, UScriptStruct* Struct, const TCHAR* Name, bool bComparable = false)
	{
		if (Struct == nullptr)
		{
			return nullptr;
		}
		if (uLang::CClass* const* Existing = Build.Classes.Find(Struct))
		{
			return *Existing;
		}
		Build.Classes.Add(Struct, nullptr);
		const FName Module = GetStorageTypeModule();
		uLang::CModulePart* Part = GetModulePart(Build, Module);
		if (Part == nullptr || HasDefinitionNamed(*Part->GetModule(), Name))
		{
			UE_LOGF(LogVerseScriptReflection, Verbose, "Not declaring `%ls`: %ls is not in the program or already defines the name.", Name, *GetVersePath(Module));
			return nullptr;
		}
		Build.TransparentStructs.Add(Struct, false); // Its one member is the storage, not a field.
		uLang::CClass& Class = DeclareClass(Build, *Part, Struct, Name, nullptr);
		if (bComparable && Build.Program->_uhtComparableClass)
		{
			Class._EffectAttributable.AddAttributeClass(Build.Program->_uhtComparableClass);
		}
		return &Class;
	}

	/** A native storage struct (VerseSoftReferenceStorage.h, VerseTextStorage.h, VerseNameStorage.h), checked to lay out as its one property, which must be exactly of StorageClass. Null when it does not. */
	static UScriptStruct* CheckStorageStruct(UScriptStruct* Struct, const FFieldClass* StorageClass)
	{
		const FProperty* Storage = CastField<FProperty>(Struct->ChildProperties);
		const bool bIsLaidOut = Storage && Storage->GetClass() == StorageClass && Storage->Next == nullptr
			&& Storage->GetOffset_ForInternal() == 0 && Struct->GetStructureSize() == Storage->GetSize();
		return ensureMsgf(bIsLaidOut, TEXT("%s is not laid out as its one %s."), *Struct->GetName(), *StorageClass->GetName()) ? Struct : nullptr;
	}

	static const TCHAR* GetSoftReferenceVerseName(bool bIsClass)
	{
		return bIsClass ? TEXT("soft_class_reference") : TEXT("soft_object_reference");
	}

	/** FVerseSoftClassReferenceStorage or FVerseSoftObjectReferenceStorage, native structs a cooked game can import, as the storage type of their one soft pointer. */
	static uLang::CClass* GetOrCreateSoftReferenceType(FStatelessBuild& Build, bool bIsClass)
	{
		UScriptStruct* Struct = bIsClass
			? CheckStorageStruct(FVerseSoftClassReferenceStorage::StaticStruct(), FSoftClassProperty::StaticClass())
			: CheckStorageStruct(FVerseSoftObjectReferenceStorage::StaticStruct(), FSoftObjectProperty::StaticClass());
		return GetOrCreateStorageType(Build, Struct, GetSoftReferenceVerseName(bIsClass));
	}

	static const TCHAR* GetTextVerseName()
	{
		return TEXT("text");
	}

	/** FVerseTextStorage, a native struct (it carries FText's intrusive unset optional state, which a transient one could not), as the storage type of its FText. */
	static uLang::CClass* GetOrCreateTextType(FStatelessBuild& Build)
	{
		return GetOrCreateStorageType(Build, CheckStorageStruct(FVerseTextStorage::StaticStruct(), FTextProperty::StaticClass()), GetTextVerseName());
	}

	static const TCHAR* GetNameVerseName()
	{
		return TEXT("name");
	}

	/**
	 * FVerseNameStorage, a native struct checked to lay out as its FName and to compare and hash as one, so that wherever
	 * it stands for a name as a struct it behaves as the name. Null when it does not.
	 */
	static UScriptStruct* CheckNameStruct()
	{
		UScriptStruct* Struct = CheckStorageStruct(FVerseNameStorage::StaticStruct(), FNameProperty::StaticClass());
		const UScriptStruct::ICppStructOps* Ops = Struct ? Struct->GetCppStructOps() : nullptr;
		const bool bIsComparable = Ops && Ops->HasIdentical() && Ops->HasGetTypeHash() && Ops->HasIntrusiveUnsetOptionalState();
		return Struct && ensureMsgf(bIsComparable, TEXT("FVerseNameStorage does not compare and hash as its FName.")) ? Struct : nullptr;
	}

	/** The `name` type, the one storage type that is `comparable`. The backend then makes the value an FName outright (see the storage types comment above). */
	static uLang::CClass* GetOrCreateNameType(FStatelessBuild& Build)
	{
		return GetOrCreateStorageType(Build, CheckNameStruct(), GetNameVerseName(), /*bComparable*/ true);
	}

	/**
	 * Verse type of a UFunction parameter. A single-cast delegate is accepted as an input: Verse names a method, which the
	 * backend binds in place (EmitBindDelegate). One coming back out, as a return value or an output, has no Verse value.
	 */
	static const uLang::CTypeBase* MapParameterType(FStatelessBuild& Build, const FProperty* Param)
	{
		if (const FDelegateProperty* DelegateProperty = CastField<FDelegateProperty>(Param))
		{
			const bool bIsInputOnly = BPVerseInterop::IsInputParameter(Param) && !BPVerseInterop::IsOutputParameter(Param);
			return bIsInputOnly ? MapDelegateSignature(Build, DelegateProperty->SignatureFunction) : nullptr;
		}
		return MapType(Build, Param);
	}

	/** A `<native><public>` function of a scope with the given parameters and result, registered as a member of OwningClass when one is given. */
	static uLang::CFunction& DeclareFunction(
		FStatelessBuild& Build,
		uLang::CScope& Owner,
		uLang::CClass* OwningClass,
		const FString& Name,
		const TArray<FString>& ParamNames,
		const TArray<const uLang::CTypeBase*>& ParamTypes,
		const uLang::CTypeBase* ReturnType,
		uLang::SEffectSet Effects,
		bool bIsFinal)
	{
		uLang::CSemanticProgram& Program = Owner.GetProgram();
		const uLang::CFunctionType& FunctionType = Program.GetOrCreateFunctionType(*MakeParamsType(Program, ParamTypes), *ReturnType, Effects);

		uLang::TSRef<uLang::CFunction> NewFunction = Owner.CreateFunction(MakeSymbol(Program, Name));
		uLang::TArray<uLang::CDataDefinition*> ParamDefinitions;
		for (int32 Index = 0; Index < ParamTypes.Num(); ++Index)
		{
			uLang::TSRef<uLang::CDataDefinition> ParamDefinition = NewFunction->CreateDataDefinition(MakeSymbol(Program, ParamNames[Index]));
			ParamDefinition->SetType(ParamTypes[Index]);
			ParamDefinitions.Add(ParamDefinition.Get());
		}
		NewFunction->_NegativeType = &FunctionType;
		NewFunction->SetSignature(uLang::SSignature(FunctionType, MoveTemp(ParamDefinitions)), CurrentRevision(Program));
		SetPublic(*NewFunction);
		MarkNative(Program, *NewFunction);
		if (bIsFinal && OwningClass && Program._finalClass)
		{
			NewFunction->AddAttributeClass(Program._finalClass);
		}
		if (OwningClass)
		{
			CreateNegativeMember(*OwningClass, *NewFunction);
			Build.Members.Add({OwningClass, FName(*Name)});
		}
		return *NewFunction;
	}

	static bool CreateFunction(FStatelessBuild& Build, uLang::CScope& Owner, uLang::CClass* OwningClass, const UFunction& Function)
	{
		uLang::CSemanticProgram& Program = Owner.GetProgram();
		const bool bIsPure = Function.HasAnyFunctionFlags(FUNC_BlueprintPure);
		// A Blueprint latent function is a `<suspends>` function: the call is a task that is its own latent callback target
		// (SolarisLatentTask.h).
		const bool bIsLatent = BPVerseInterop::IsLatentFunction(Function);
		if (bIsLatent && (bIsPure || Program._suspendsClass == nullptr))
		{
			UE_LOGF(LogVerseScriptReflection, Verbose, "Not declaring %ls: a latent function is `<suspends>`, which a pure function cannot be.", *Function.GetPathName());
			return false;
		}
		TArray<const uLang::CTypeBase*> ParamTypes;
		TArray<FString> ParamNames;
		TArray<const uLang::CTypeBase*> Results;
		for (TFieldIterator<FProperty> ParamIt(&Function, EFieldIterationFlags::None); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
		{
			const FProperty* Param = *ParamIt;
			if (BPVerseInterop::GetHiddenParameter(Function, *Param) != BPVerseInterop::EHiddenParameter::None)
			{
				continue; // Not a Verse parameter: the call supplies it (FCodeGenerator::EmitReflectedInvocationImpl, ULatentCallTask::Update).
			}
			const uLang::CTypeBase* Type = MapParameterType(Build, Param);
			if (Type == nullptr)
			{
				UE_LOGF(LogVerseScriptReflection, Verbose, "Not declaring %ls: parameter `%ls` (%ls) has no Verse type.", *Function.GetPathName(), *Param->GetName(), *Param->GetCPPType());
				return false;
			}
			if (Param->HasAnyPropertyFlags(CPF_ReturnParm))
			{
				Results.Insert(Type, 0);
				continue;
			}
			if (BPVerseInterop::IsInputParameter(Param))
			{
				ParamNames.Add(SanitizeParameterName(Param->GetName(), ParamTypes.Num()));
				ParamTypes.Add(Type);
			}
			if (BPVerseInterop::IsOutputParameter(Param))
			{
				Results.Add(Type);
			}
		}
		const bool bDecides = BPVerseInterop::IsDecidesFunction(Function);
		if (bDecides)
		{
			Results.RemoveAt(0);
		}
		const uLang::CTypeBase* ReturnType = Results.Num() == 0 ? static_cast<const uLang::CTypeBase*>(&Program._voidType) : Results.Num() == 1 ? Results[0] : MakeTupleType(Program, Results);

		uLang::SEffectSet Effects = uLang::EffectSets::FunctionDefault;
		if (bIsPure && Program._readsClass && Program._decidesClass && Program._convergesClass)
		{
			Effects = Program.ConvertEffectClassesToEffectSet({ Program._readsClass, bDecides ? Program._decidesClass : Program._convergesClass }, uLang::EffectSets::FunctionDefault).GetValue();
		}
		else if (bIsLatent)
		{
			Effects = Program.ConvertEffectClassesToEffectSet({ Program._suspendsClass }, uLang::EffectSets::FunctionDefault).GetValue();
		}
		// Blueprint's own rule: a final UFunction (every native one that is not an event) cannot be overridden; an event or a
		// Blueprint-defined function can be, in Blueprint or in Verse, and is dispatched by name (EmitReflectedInvocation).
		DeclareFunction(Build, Owner, OwningClass, Function.GetName(), ParamNames, ParamTypes, ReturnType, Effects, Function.HasAnyFunctionFlags(FUNC_Final));
		if (UE_LOG_ACTIVE(LogVerseScriptReflection, Verbose))
		{
			TStringBuilder<256> Parameters;
			for (TFieldIterator<FProperty> ParamIt(&Function, EFieldIterationFlags::None); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
			{
				Parameters << ParamIt->GetName() << TEXT(':') << ParamIt->GetCPPType() << TEXT(' ');
			}
			UE_LOGF(LogVerseScriptReflection, Verbose, "Declared %ls(%ls).", *Function.GetPathName(), Parameters.ToString());
		}
		return true;
	}

	/**
	 * Whether Verse may assign the field. A property Blueprint graphs can see follows Blueprint's own rule
	 * (FBlueprintEditorUtils::IsPropertyWritableInBlueprint); one exposed only through the details panel follows EditConst.
	 */
	static bool IsVarProperty(const FProperty* Property)
	{
		if (Property->IsA<FMulticastDelegateProperty>())
		{
			return false; // Bound and unbound through its operations, never assigned whole.
		}
		if (Property->HasAnyPropertyFlags(CPF_BlueprintVisible))
		{
			return !Property->HasAnyPropertyFlags(CPF_BlueprintReadOnly);
		}
		return Property->HasAnyPropertyFlags(CPF_Edit) && !Property->HasAnyPropertyFlags(CPF_EditConst);
	}

	/** AppendProperty/AppendStruct field with a definition instead of text. */
	static bool CreateField(FStatelessBuild& Build, uLang::CClass& Class, const UStruct& Owner, const FProperty& Property, bool bIsVar, bool bHasInitializer)
	{
		const uLang::CTypeBase* Type = MapType(Build, &Property);
		if (Type == nullptr)
		{
			return false;
		}
		const FString Name = GetFieldName(Owner, Property);
		uLang::CSemanticProgram& Program = Class.GetProgram();
		uLang::TSRef<uLang::CDataDefinition> Field = Class.CreateDataDefinition(MakeSymbol(Program, Name));
		if (bIsVar)
		{
			// The analyzer types `var X:t` as a pointer to t (data member analysis in SemanticAnalyzer.cpp).
			const uLang::CPointerType& PointerType = Program.GetOrCreatePointerType(Type, Type);
			Field->SetType(&PointerType);
			Field->_NegativeType = &PointerType;
			Field->SetIsVar();
			Field->SetVarAccessLevel({uLang::SAccessLevel::EKind::Public});
		}
		else
		{
			Field->SetType(Type);
			Field->_NegativeType = Type;
		}
		SetPublic(*Field);
		MarkNative(Program, *Field);
		if (bHasInitializer)
		{
			Field->SetHasInitializer(); // `= external {}`: the UE default (the class default object's value, or what the struct's initializer leaves), so an archetype need not give it.
		}
		CreateNegativeMember(Class, *Field);
		Build.Members.Add({&Class, Property.GetFName()});
		return true;
	}

	/**
	 * Construction (`vector{X := 1.0}`, `static_mesh_component{StaticMesh := M}`) indexes a class's data members by iterating
	 * them rather than looking names up, so a class gets every declarable field when it is created, up its super chain.
	 * The closure runs over field types only. Functions stay lazy: they are the bulk of a UE class and are only reached by name.
	 * So do event dispatchers: construction never initializes one, and declaring one brings its delegate type, parameter
	 * struct and extension methods along, which an actor would otherwise pay for a dozen times on every build.
	 */
	static void EnsureFields(FStatelessBuild& Build, uLang::CClass& Class, const UStruct& Type)
	{
		if (Build.FieldsDone.Contains(&Class))
		{
			return;
		}
		Build.FieldsDone.Add(&Class);
		if (const UClass* UEClass = Cast<UClass>(&Type))
		{
			if (Class._Superclass)
			{
				if (const UStruct* const* SuperType = Build.TypesByClass.Find(Class._Superclass))
				{
					EnsureFields(Build, *Class._Superclass, **SuperType);
				}
			}
			for (TFieldIterator<FProperty> PropertyIt(UEClass, EFieldIterationFlags::None); PropertyIt; ++PropertyIt)
			{
				if (!PropertyIt->IsA<FMulticastDelegateProperty>() && IsDeclarableClassProperty(UEClass, *PropertyIt) && !Build.Members.Contains({&Class, PropertyIt->GetFName()}))
				{
					CreateField(Build, Class, *UEClass, **PropertyIt, IsVarProperty(*PropertyIt), /*bHasInitializer*/ true);
				}
			}
			return;
		}
		const UScriptStruct* Struct = CastChecked<UScriptStruct>(&Type);
		if (IsTransparentStruct(Build, Struct))
		{
			for (TFieldIterator<FProperty> PropertyIt(Struct, EFieldIterationFlags::IncludeSuper); PropertyIt; ++PropertyIt)
			{
				if (!Build.Members.Contains({&Class, PropertyIt->GetFName()}))
				{
					CreateField(Build, Class, *Struct, **PropertyIt, /*bIsVar*/ false, /*bHasInitializer*/ true);
				}
			}
		}
	}

	static bool MaterializeMember(FStatelessBuild& Build, uLang::CClass& Class, const UStruct& Type, const FString& Name)
	{
		const FName MemberName(*Name);
		if (const UClass* UEClass = Cast<UClass>(&Type))
		{
			if (UFunction* Function = UEClass->FindFunctionByName(MemberName, EIncludeSuperFlag::ExcludeSuper))
			{
				if (!SameSpelling(Function->GetName(), Name) || !IsDeclarableClassFunction(UEClass, Function))
				{
					UE_LOGF(LogVerseScriptReflection, Verbose, "Not declaring %ls (flags 0x%08x): not Blueprint-callable, static, an invalid identifier, or an inherited name.", *Function->GetPathName(), static_cast<uint32>(Function->FunctionFlags));
					return false;
				}
				return CreateFunction(Build, Class, &Class, *Function);
			}
			for (TFieldIterator<FProperty> PropertyIt(UEClass, EFieldIterationFlags::None); PropertyIt; ++PropertyIt)
			{
				if (PropertyIt->GetFName() == MemberName)
				{
					if (!SameSpelling(PropertyIt->GetName(), Name) || !IsDeclarableClassProperty(UEClass, *PropertyIt))
					{
						UE_LOGF(LogVerseScriptReflection, Verbose, "Not declaring %ls: not Blueprint-visible, deprecated, editor-only, an invalid identifier, or shadowing a function or inherited name.", *PropertyIt->GetPathName());
						return false;
					}
					return CreateField(Build, Class, *UEClass, **PropertyIt, IsVarProperty(*PropertyIt), /*bHasInitializer*/ true);
				}
			}
			return false;
		}
		const UScriptStruct* Struct = CastChecked<UScriptStruct>(&Type);
		if (!IsTransparentStruct(Build, Struct))
		{
			return false;
		}
		for (TFieldIterator<FProperty> PropertyIt(Struct, EFieldIterationFlags::IncludeSuper); PropertyIt; ++PropertyIt)
		{
			if (SameSpelling(GetFieldName(*Struct, **PropertyIt), Name))
			{
				return CreateField(Build, Class, *Struct, **PropertyIt, /*bIsVar*/ false, /*bHasInitializer*/ true);
			}
		}
		return false;
	}

	static bool MaterializeStaticFunction(FStatelessBuild& Build, uLang::CModule& Module, const UClass& Owner, const FString& Name)
	{
		UFunction* Function = Owner.FindFunctionByName(FName(*Name), EIncludeSuperFlag::ExcludeSuper);
		if (!Function || !SameSpelling(Function->GetName(), Name) || !Function->HasAnyFunctionFlags(FUNC_Static)
			|| !IsBlueprintExposedFunction(Function) || !IsValidIdentifier(Function->GetName()) || !Module.HasParts())
		{
			return false;
		}
		return CreateFunction(Build, *Module.GetParts()[0], nullptr, *Function);
	}

	static bool MaterializeInModule(FStatelessBuild& Build, FName UEModule, const FString& Name)
	{
		const FModuleCatalogue& Catalogue = Build.Catalogues.GetCatalogue(UEModule);
		if (!Catalogue.bIsLoaded)
		{
			return false;
		}
		if (const UStruct* const* Type = Catalogue.TypesByVerseName.Find(Name))
		{
			if (!SameSpelling(GetVerseName(*Type), Name))
			{
				return false;
			}
			return GetOrCreateClass(Build, *Type) != nullptr;
		}
		if (const UEnum* const* Enum = Catalogue.EnumsByVerseName.Find(Name))
		{
			return SameSpelling(GetVerseName(*Enum), Name) && GetOrCreateEnum(Build, *Enum) != nullptr;
		}
		if (const UFunction* const* Delegate = Catalogue.DelegatesByVerseName.Find(Name))
		{
			return SameSpelling(GetVerseName(*Delegate), Name) && GetOrCreateDelegateType(Build, **Delegate) != nullptr;
		}
		if (Name.EndsWith(TEXT("_params"), ESearchCase::CaseSensitive))
		{
			if (const UFunction* const* Delegate = Catalogue.DelegatesByVerseName.Find(Name.LeftChop(7)))
			{
				return SameSpelling(GetVerseName(*Delegate) + TEXT("_params"), Name) && GetOrCreateDelegateParams(Build, **Delegate) != nullptr;
			}
		}
		if (UEModule == GetStorageTypeModule())
		{
			for (const bool bIsClass : {false, true})
			{
				if (SameSpelling(Name, GetSoftReferenceVerseName(bIsClass)))
				{
					return GetOrCreateSoftReferenceType(Build, bIsClass) != nullptr;
				}
			}
			if (SameSpelling(Name, GetTextVerseName()))
			{
				return GetOrCreateTextType(Build) != nullptr;
			}
			if (SameSpelling(Name, GetNameVerseName()))
			{
				return GetOrCreateNameType(Build) != nullptr;
			}
		}
		// A class in UE spelling is the module of its static functions.
		if (const UClass* Owner = FindObject<UClass>(FindPackage(nullptr, *GetVersePath(UEModule)), *Name))
		{
			return SameSpelling(Owner->GetName(), Name) && IsStaticOwner(Build, Owner) && GetOrCreateStaticModule(Build, Owner) != nullptr;
		}
		return false;
	}

#if WITH_ENGINE && WITH_EDITOR
	/*
	 * Bindings
	 * ========
	 * Verse bytecode holds the FProperty pointers it was bound to and, for a class reference, the UClass and CDO
	 * pointers; an enum literal is the asset's value. The Blueprint compiler keeps the class object but trashes its
	 * properties and its default object and builds new ones, a package reload replaces the object outright, and an
	 * enum edit renumbers the entries, so after any of them the Verse code bound to the asset is stale while the Verse
	 * source that produced it is unchanged, and an incremental build would keep it. Nothing here listens for those
	 * events. The provider records, per asset it binds, which Verse packages imported the asset's content root and a
	 * token for the state it bound against: a Blueprint's default object, which a compile replaces along with the
	 * properties, a value asset itself, which bytecode holds as a pointer and a reload replaces, or a hash of what
	 * Verse sees of an enum or struct asset. The next build compares the tokens before it
	 * decides what to skip. Nothing rebuilds Verse on its own.
	 */
	struct FBinding
	{
		TSet<FName> Importers;               // Verse packages that imported the content root the asset lives under, over every build so far.
		TWeakObjectPtr<const UObject> Token; // A Blueprint class's default object, or a value asset, when bound.
		uint32 Hash = 0;                     // HashEnumAsset or HashStructAsset when bound.
	};

	static TMap<FName, FBinding> GBindings; // By object path.

	/**
	 * A struct asset as Verse sees it: each field's authored name, type and offset, each field's default, and the size.
	 * The defaults matter because a Verse class field initialized by a partial construction bakes them into the Verse
	 * class default object at build time.
	 */
	static uint32 HashStructAsset(const UScriptStruct& Struct)
	{
		const UUserDefinedStruct* UserStruct = Cast<UUserDefinedStruct>(&Struct);
		const uint8* Defaults = UserStruct ? UserStruct->GetDefaultInstance() : nullptr;
		TStringBuilder<1024> Text;
		for (TFieldIterator<FProperty> It(&Struct); It; ++It)
		{
			Text << GetFieldName(Struct, **It) << TEXT(' ') << It->GetCPPType() << TEXT(' ') << It->GetOffset_ForInternal();
			if (Defaults)
			{
				FString Value;
				It->ExportTextItem_InContainer(Value, Defaults, nullptr, nullptr, PPF_None);
				Text << TEXT(" = ") << Value;
			}
			Text << TEXT('\n');
		}
		Text << Struct.GetStructureSize();
		return FCrc::StrCrc32(Text.ToString());
	}

	static uint32 HashEnumAsset(const UEnum& Enum)
	{
		TStringBuilder<512> Text;
		for (int32 Index : GetVerseEnumerators(&Enum))
		{
			Text << Enum.GetAuthoredNameStringByIndex(Index) << TEXT(' ') << Enum.GetValueByIndex(Index) << TEXT('\n');
		}
		return FCrc::StrCrc32(Text.ToString());
	}

	static void BindBlueprint(const UClass& Class, const TArray<FName>* Importers)
	{
		FBinding& Binding = GBindings.FindOrAdd(FName(*Class.GetPathName()));
		if (Importers)
		{
			Binding.Importers.Append(*Importers);
		}
		Binding.Token = Class.GetDefaultObject(false);
	}

	static void BindEnumAsset(const UEnum& Enum, const TArray<FName>* Importers)
	{
		FBinding& Binding = GBindings.FindOrAdd(FName(*Enum.GetPathName()));
		if (Importers)
		{
			Binding.Importers.Append(*Importers);
		}
		Binding.Hash = HashEnumAsset(Enum);
	}

	static void BindStructAsset(const UScriptStruct& Struct, const TArray<FName>* Importers)
	{
		FBinding& Binding = GBindings.FindOrAdd(FName(*Struct.GetPathName()));
		if (Importers)
		{
			Binding.Importers.Append(*Importers);
		}
		Binding.Hash = HashStructAsset(Struct);
	}

	/**
	 * Keyed by Named, the object at the path Verse named, which is a redirector when the asset has moved: deleting or
	 * retargeting the redirector changes what the name means while the asset it led to stays as it was.
	 */
	static void BindValueAsset(const UObject& Asset, const UObject& Named, const TArray<FName>* Importers)
	{
		FBinding& Binding = GBindings.FindOrAdd(FName(*Named.GetPathName()));
		if (Importers)
		{
			Binding.Importers.Append(*Importers);
		}
		Binding.Token = &Asset;
	}

	/** Whether the asset a binding was made against is still what it was: found at its path (through any redirector), with the same default object, object or hash. */
	static bool IsBindingCurrent(FName Path, const FBinding& Binding)
	{
		const UObject* Object = FindObject<UObject>(nullptr, *Path.ToString());
		if (const UClass* Class = Cast<UClass>(Object))
		{
			return Class->GetDefaultObject(false) == Binding.Token.Get();
		}
		if (const UScriptStruct* Struct = Cast<UScriptStruct>(Object))
		{
			return HashStructAsset(*Struct) == Binding.Hash;
		}
		if (const UEnum* Enum = Cast<UEnum>(Object))
		{
			return HashEnumAsset(*Enum) == Binding.Hash;
		}
		// A value asset, or the redirector Verse named one through: compare what the path leads to now. A deleted object can
		// linger, marked as garbage, until it is collected; it leads nowhere.
		while (const UObjectRedirector* Redirector = Cast<UObjectRedirector>(Object))
		{
			Object = IsValid(Redirector) ? Redirector->DestinationObject : nullptr;
		}
		return IsValid(Object) && Object == Binding.Token.Get();
	}

	/**
	 * At the start of a build: the Verse packages bound to an asset that changed since are rebuilt, by forgetting their
	 * last build so the incremental build does not skip them on their own unchanged fingerprint. The binding is dropped
	 * and made anew, with a new token, when the build reaches the asset again.
	 */
	static void RebuildStaleImporters()
	{
		TSharedRef<FSolarisRuntime> Runtime = StaticCastSharedRef<FSolarisRuntime>(ISolarisModule::Get().GetRuntime());
		for (TMap<FName, FBinding>::TIterator It(GBindings); It; ++It)
		{
			if (IsBindingCurrent(It.Key(), It.Value()))
			{
				continue;
			}
			for (FName Importer : It.Value().Importers)
			{
				Runtime->SetLastBuildFingerprint(Importer, uLang::FSolFingerprint::Zero, uLang::SBuildParams{ ._bGenerateDigests = true, ._bGenerateCode = true });
			}
			UE_LOGF(LogVerseScriptReflection, Log, "%ls changed since Verse bound to it; rebuilding %d importing package(s).", *It.Key().ToString(), It.Value().Importers.Num());
			It.RemoveCurrent();
		}
	}

	/** Whether any asset has changed since Verse bound to it, so that the next build would rebuild its importers. */
	static bool HasStaleBindings()
	{
		for (const TPair<FName, FBinding>& Pair : GBindings)
		{
			if (!IsBindingCurrent(Pair.Key, Pair.Value))
			{
				return true;
			}
		}
		return false;
	}

	static FString DescribeLoadedClass(const UClass& Class)
	{
		const UBlueprint* Blueprint = Cast<UBlueprint>(Class.ClassGeneratedBy);
		int32 NumFunctions = 0;
		for (TFieldIterator<UFunction> It(&Class, EFieldIterationFlags::None); It; ++It)
		{
			++NumFunctions;
		}
		int32 NumProperties = 0;
		for (TFieldIterator<FProperty> It(&Class, EFieldIterationFlags::None); It; ++It)
		{
			++NumProperties;
		}
		return FString::Printf(TEXT("status %d, %d functions, %d properties"), Blueprint ? static_cast<int32>(Blueprint->Status) : -1, NumFunctions, NumProperties);
	}
#else
	static void BindBlueprint(const UClass&, const TArray<FName>*) {}
	static void BindEnumAsset(const UEnum&, const TArray<FName>*) {}
	static void BindStructAsset(const UScriptStruct&, const TArray<FName>*) {}
	static void BindValueAsset(const UObject&, const UObject&, const TArray<FName>*) {}
	static void RebuildStaleImporters() {}
	static bool HasStaleBindings() { return false; }
	static FString DescribeLoadedClass(const UClass&) { return FString(); }
#endif

	static FString DescribeLoadedAsset(const UObject& Asset)
	{
		if (const UClass* Class = Cast<UClass>(&Asset))
		{
			return DescribeLoadedClass(*Class);
		}
		if (const UScriptStruct* Struct = Cast<UScriptStruct>(&Asset))
		{
			int32 NumFields = 0;
			for (TFieldIterator<FProperty> It(Struct); It; ++It)
			{
				++NumFields;
			}
			return FString::Printf(TEXT("%d fields"), NumFields);
		}
		if (const UEnum* Enum = Cast<UEnum>(&Asset))
		{
			return FString::Printf(TEXT("%d entries"), GetVerseEnumerators(Enum).Num());
		}
		return FString::Printf(TEXT("a value of class %s"), *Asset.GetClass()->GetName());
	}

	/** Whether a package path names a content directory: the asset registry knows it, or it exists on disk. */
	static bool IsContentDirectory(const FString& PackagePath)
	{
		if (IAssetRegistry* AssetRegistry = IAssetRegistry::Get())
		{
			TArray<FString> SubPaths;
			AssetRegistry->GetSubPaths(::FPackageName::GetLongPackagePath(PackagePath), SubPaths, /*bInRecurse*/ false);
			if (SubPaths.ContainsByPredicate([&PackagePath](const FString& SubPath) { return SameSpelling(SubPath, PackagePath); }))
			{
				return true;
			}
		}
		FString Directory;
		return ::FPackageName::TryConvertLongPackageNameToFilename(PackagePath / TEXT(""), Directory) && IFileManager::Get().DirectoryExists(*Directory);
	}

	/**
	 * Whether a package's asset is a value Verse can name: any asset that is not a type. A Blueprint's own asset
	 * (UBlueprint, and the widget and animation Blueprints that derive from it) is editor-only, and Verse names its
	 * generated class instead; a map is not something to hold a reference to.
	 */
	static bool IsValueAsset(const FStatelessBuild& Build, const UObject& Object)
	{
		if (Object.IsA<UField>() || Object.IsA<UObjectRedirector>())
		{
			return false;
		}
		const UClass* Class = Object.GetClass();
		return !(Build.BlueprintAssetBase && Class->IsChildOf(Build.BlueprintAssetBase)) && !(Build.WorldClass && Class->IsChildOf(Build.WorldClass));
	}

	/**
	 * A value asset is a native data definition in the module of the directory Verse named it in, under that name, of
	 * type `?t` for its class or the nearest superclass with a Verse class, as a nullable object property is (MapType). The
	 * code generator emits a read of it as a constant reference to the asset (EX_ObjectConst), which the saved bytecode
	 * imports: a hard reference, as a Blueprint's is. Named is the object at the path Verse named, a redirector when the
	 * asset has been renamed or moved since; the definition then stands for the asset it leads to.
	 */
	static bool DeclareValueAsset(FStatelessBuild& Build, const FString& Dir, const FString& PackagePath, const FString& Name, UObject& Asset, const UObject& Named)
	{
		if (uLang::CDataDefinition* const* Existing = Build.AssetValues.Find(PackagePath))
		{
			return *Existing != nullptr;
		}
		Build.AssetValues.Add(PackagePath, nullptr);
		uLang::CModulePart* Part = GetOrCreateContentPart(Build, Dir);
		if (!Part)
		{
			return false;
		}
		uLang::CClass* Class = nullptr;
		for (const UClass* It = Asset.GetClass(); It && !Class; It = It->GetSuperClass())
		{
			Class = GetOrCreateClass(Build, It);
		}
		if (!Class)
		{
			UE_LOGF(LogVerseScriptReflection, Verbose, "Not declaring %ls: neither its class %ls nor a superclass has a Verse class.", *Asset.GetPathName(), *Asset.GetClass()->GetPathName());
			return false;
		}
		if (&Named != &Asset)
		{
			UE_LOGF(LogVerseScriptReflection, Log, "Verse named %ls, a redirector to %ls; binding to that asset.", *Named.GetPathName(), *Asset.GetPathName());
		}
		uLang::CSemanticProgram& Program = Part->GetProgram();
		const uLang::CTypeBase* Type = &Program.GetOrCreateOptionType(Class);
		uLang::TSRef<uLang::CDataDefinition> Value = Part->CreateDataDefinition(MakeSymbol(Program, Name));
		Value->SetType(Type);
		Value->_NegativeType = Type;
		SetPublic(*Value);
		MarkNative(Program, *Value);
		Value->SetHasInitializer(); // `= external {}`: the value is the asset, which the code generator supplies.
		Build.AssetValues.FindChecked(PackagePath) = Value.Get();
		Build.Objects.Add(Value.Get(), &Asset);
		BindValueAsset(Asset, Named, FindImporters(Build, Named));
		return true;
	}

	/**
	 * In a content directory module, a name is a Blueprint asset, an enum or struct asset, a value asset or a
	 * subdirectory. The asset is loaded here, in the middle of semantic analysis: the compiler asked for it, so the build
	 * cannot proceed without it, and whatever the load entails (a Blueprint compile-on-load, the imports that brings in)
	 * happens now.
	 */
	static bool MaterializeInContent(FStatelessBuild& Build, const FString& Dir, const FString& Name)
	{
		const FString PackagePath = Dir / Name;
		const FString ObjectPath = FString::Printf(TEXT("%s.%s"), *PackagePath, *Name);
		UObject* Asset = nullptr;
		if (UObject* const* Loaded = Build.LoadedAssets.Find(PackagePath))
		{
			Asset = *Loaded;
		}
		else
		{
			Build.LoadedAssets.Add(PackagePath, nullptr);
			// Every name the compiler fails to resolve arrives here, operator names included (`operator'='`). The string
			// overload of DoesPackageExist warns when the name is not a mountable package path; convert first, silently.
			FPackagePath MountedPath;
			if (FPackagePath::TryFromMountedName(PackagePath, MountedPath) && ::FPackageName::DoesPackageExist(MountedPath))
			{
				const double StartTime = FPlatformTime::Seconds();
				// A Blueprint's asset is its generated class `Name_C`, the one object a cooked package keeps; any other asset is `Name`.
				Asset = LoadClass<UObject>(nullptr, *FString::Printf(TEXT("%s.%s_C"), *PackagePath, *Name), nullptr, LOAD_NoWarn);
				if (!Asset)
				{
					// Follows a redirector to the asset it leads to.
					UObject* Object = LoadObject<UObject>(nullptr, *ObjectPath, nullptr, LOAD_NoWarn);
					Asset = Object && (Object->IsA<UEnum>() || Object->IsA<UScriptStruct>() || IsValueAsset(Build, *Object)) ? Object : nullptr;
				}
				// The file system found the package case-insensitively; Verse names are exact. A type is spelled as named; a value
				// asset as the object at the path, which is a redirector when the asset has moved.
				const UObject* Spelled = Asset && !Asset->IsA<UField>() ? FindObject<UObject>(nullptr, *ObjectPath) : Asset;
				if (Asset && !(Spelled && SameSpelling(Spelled->GetName(), Asset->IsA<UClass>() ? Name + TEXT("_C") : Name)))
				{
					Asset = nullptr;
				}
				UE_LOGF(LogVerseScriptReflection, Verbose, "Verse named `%ls`: loaded %ls in %.1f ms (%ls).", *Name, Asset ? *Asset->GetPathName() : *PackagePath, (FPlatformTime::Seconds() - StartTime) * 1000.0, Asset ? *DescribeLoadedAsset(*Asset) : TEXT("no class, struct, enum or value asset"));
				Build.LoadedAssets.FindChecked(PackagePath) = Asset;
			}
		}
		if (UStruct* Type = Cast<UStruct>(Asset))
		{
			return GetOrCreateClass(Build, Type) != nullptr; // A Blueprint's class or a struct asset.
		}
		if (UEnum* Enum = Cast<UEnum>(Asset))
		{
			return GetOrCreateEnum(Build, Enum) != nullptr;
		}
		if (Asset)
		{
			const UObject* Named = FindObject<UObject>(nullptr, *ObjectPath);
			return DeclareValueAsset(Build, Dir, PackagePath, Name, *Asset, Named ? *Named : *Asset);
		}
		return IsContentDirectory(PackagePath) && GetOrCreateContentPart(Build, PackagePath) != nullptr;
	}

	class FStatelessProvider final : public uLang::IDefinitionProvider
	{
	public:
		FStatelessBuild& BeginBuild()
		{
			Build = MakeUnique<FStatelessBuild>();
			return *Build;
		}

		void EndBuild()
		{
			Build.Reset();
		}

		FStatelessBuild* GetBuild() const
		{
			return Build.Get();
		}

		/** True while a lookup is being served, which may be loading an asset. */
		bool IsMaterializing() const
		{
			return MaterializeDepth > 0;
		}

		virtual bool Materialize(uLang::CLogicalScope& Scope, const uLang::CSymbol& Name, const uLang::CAstPackage* ContextPackage) override
		{
			if (!Build)
			{
				return false;
			}
			// Only the BPVerse dialect reaches UE reflection: refuse for a package of another dialect, and for a package-less
			// lookup in a program of another dialect. Standard (UEFN) Verse never sees the engine surface this way.
			const uLang::EVerseDialect Dialect = ContextPackage ? ContextPackage->_Dialect : Scope.GetProgram()._Dialect;
			if (Dialect != uLang::EVerseDialect::BPVerse)
			{
				return false;
			}
			const uLang::CScope::EKind Kind = Scope.GetKind();
			if (Kind != uLang::CScope::EKind::Module && Kind != uLang::CScope::EKind::Class)
			{
				return false; // Only modules and classes hold reflected definitions; function and control scopes miss constantly.
			}
			if (Build->Program == nullptr)
			{
				Build->Program = &Scope.GetProgram();
			}
			else if (Build->Program != &Scope.GetProgram())
			{
				return false;
			}

			const FString NameString(UTF8_TO_TCHAR(Name.AsCString()));
			const TPair<const uLang::CLogicalScope*, FName> Key(&Scope, FName(*NameString));
			if (Build->InProgress.Contains(Key))
			{
				return false;
			}
			Build->InProgress.Add(Key);
			++MaterializeDepth;
			ON_SCOPE_EXIT { --MaterializeDepth; Build->InProgress.Remove(Key); };

			if (Kind == uLang::CScope::EKind::Class)
			{
				// Construction and writes are analyzed against a class's negative-polarity twin; members are created on the
				// positive class, which registers the negative counterpart as well (CreateNegativeMember).
				uLang::CClass* Class = Scope.AsClass();
				uLang::CClass* Positive = Class->IsPositiveType() ? Class : Class->_Negative;
				const UStruct* const* Type = Positive ? Build->TypesByClass.Find(Positive) : nullptr;
				return Type && MaterializeMember(*Build, *Positive, **Type, NameString);
			}
			uLang::CModule& Module = static_cast<uLang::CModule&>(Scope);
			if (const UClass* const* Owner = Build->StaticOwnersByModule.Find(&Module))
			{
				return MaterializeStaticFunction(*Build, Module, **Owner, NameString);
			}
			const FName UEModule = GetUEModule(*Build, Module);
			if (!UEModule.IsNone())
			{
				return MaterializeInModule(*Build, UEModule, NameString);
			}
			const FString ContentDir = GetContentDir(*Build, Module);
			return !ContentDir.IsEmpty() && MaterializeInContent(*Build, ContentDir, NameString);
		}

	private:
		TUniquePtr<FStatelessBuild> Build;
		int32 MaterializeDepth = 0;
	};

	static FStatelessProvider GProvider;

	/**
	 * The IR generator gives a package's root module chain its IR package, and a module defined in source gets it from
	 * its definition. A module part created here has neither, and the class generator looks packages up by IR package,
	 * so stamp it after IR generation.
	 */
	class FStatelessIrFixup final : public uLang::IPostIrFilter
	{
	public:
		virtual void FilterIr(const uLang::TSRef<uLang::CSemanticProgram>& Program, const uLang::SBuildContext&, const uLang::SProgramContext&) override
		{
			FStatelessBuild* Build = GProvider.GetBuild();
			if (!Build || Build->Program != Program.Get())
			{
				return;
			}
			Build->bIrGenerated = true;
			const uLang::TSPtr<uLang::CAstProject>& IrProject = Program->GetIrProject();
			for (uLang::CModulePart* Part : Build->LazyParts)
			{
				const uLang::CAstPackage* AstPackage = Part->GetIrPackage(); // Still the AST package: nothing set the IR one.
				if (const uLang::CAstPackage* IrPackage = AstPackage && IrProject ? IrProject->FindPackageByName(AstPackage->_Name) : nullptr)
				{
					Part->SetIrPackage(const_cast<uLang::CAstPackage*>(IrPackage));
					Part->GetModule()->SetIrPackage(const_cast<uLang::CAstPackage*>(IrPackage));
				}
			}
		}
	};

	static TUniquePtr<uLang::TModularFeatureRegHandle<FStatelessIrFixup>> GIrFixupRegistration;

	/*
	 * Dump
	 * ====
	 * Definitions exist only for the names Verse code reaches, so there is nothing to read back as a whole. On request, after
	 * a build has linked, every declarable type, enum and function library of the named modules is materialized into that
	 * build's program, functions included, and written out as Verse to Saved/VerseProject/<Project>/ScriptReflection. The
	 * class generator has already run by then, so the extra definitions are never bound. The text is for reading, not
	 * compiling: native types carry no `@import_as` (the binding is FindReflectedObject's side table), and a type from another
	 * module is written qualified.
	 */
	static TAutoConsoleVariable<FString> CVarDump(
		TEXT("verse.reflection.Dump"),
		TEXT(""),
		TEXT("After each Verse build that imports a /Script module, write everything Verse can see of these UE modules to ")
		TEXT("Saved/VerseProject/<Project>/ScriptReflection/<Module>.verse. Module names separated by commas, spaces or + (Engine+CoreUObject; ")
		TEXT("-dpcvars needs +), ")
		TEXT("or * for every loaded module. Empty: off."));

	/** Whether a name is already defined in a scope; a static function the source reached is not created twice. */
	static bool HasDefinitionNamed(const uLang::CLogicalScope& Scope, const FString& Name)
	{
		for (const uLang::TSRef<uLang::CDefinition>& Definition : Scope.GetDefinitions())
		{
			if (SameSpelling(UTF8_TO_TCHAR(Definition->AsNameCString()), Name))
			{
				return true;
			}
		}
		return false;
	}

	/** Everything a lookup could ever materialize in a module: its types with all their functions, its enums, its function libraries. */
	static void MaterializeModule(FStatelessBuild& Build, FName UEModule)
	{
		const FModuleCatalogue& Catalogue = Build.Catalogues.GetCatalogue(UEModule);
		if (!Catalogue.bIsLoaded)
		{
			return;
		}
		for (const UStruct* Type : Catalogue.Types)
		{
			uLang::CClass* Class = GetOrCreateClass(Build, Type);
			const UClass* UEClass = Cast<UClass>(Type);
			if (!Class || !UEClass)
			{
				continue;
			}
			for (TFieldIterator<UFunction> FunctionIt(UEClass, EFieldIterationFlags::None); FunctionIt; ++FunctionIt)
			{
				if (IsDeclarableClassFunction(UEClass, *FunctionIt) && !Build.Members.Contains({Class, FunctionIt->GetFName()}))
				{
					CreateFunction(Build, *Class, Class, **FunctionIt);
				}
			}
		}
		for (const UEnum* Enum : Catalogue.Enums)
		{
			GetOrCreateEnum(Build, Enum);
		}
		for (const TPair<FString, const UFunction*>& Delegate : Catalogue.DelegatesByVerseName)
		{
			GetOrCreateDelegateType(Build, *Delegate.Value);
		}
		if (UEModule == GetStorageTypeModule())
		{
			GetOrCreateSoftReferenceType(Build, false);
			GetOrCreateSoftReferenceType(Build, true);
			GetOrCreateTextType(Build);
			GetOrCreateNameType(Build);
		}
		TArray<const UClass*> Owners;
		ForEachObjectWithPackage(FindPackage(nullptr, *GetVersePath(UEModule)), [&Build, &Owners](UObject* Object)
		{
			if (const UClass* Class = Cast<UClass>(Object); Class && !Class->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject) && IsStaticOwner(Build, Class))
			{
				Owners.Add(Class);
			}
			return true;
		}, EGetObjectsFlags::None);
		for (const UClass* Owner : Owners)
		{
			uLang::CModule* Module = GetOrCreateStaticModule(Build, Owner);
			if (!Module)
			{
				continue;
			}
			for (TFieldIterator<UFunction> FunctionIt(Owner, EFieldIterationFlags::None); FunctionIt; ++FunctionIt)
			{
				if (!HasDefinitionNamed(*Module, FunctionIt->GetName()))
				{
					MaterializeStaticFunction(Build, *Module, *Owner, FunctionIt->GetName());
				}
			}
		}
	}

	/** Writes types as the declarations would spell them: unqualified within the dumped module, refinements by their alias. */
	struct FDumpWriter
	{
		FStatelessBuild& Build;
		uLang::CSemanticProgram& Program;
		FString OwnPrefix;                         // `(/Script/Engine:)`, dropped from type names.
		TArray<TPair<FString, FString>> Aliases;   // A type alias's structural spelling (`[]char`) -> its name (`string`), longest first.
		TStringBuilder<4096> Text;

		FDumpWriter(FStatelessBuild& InBuild, FName UEModule)
			: Build(InBuild)
			, Program(*InBuild.Program)
			, OwnPrefix(FString::Printf(TEXT("(%s:)"), *GetVersePath(UEModule)))
		{
			for (const TPair<FString, const uLang::CTypeBase*>& Refinement : Build.Refinements)
			{
				Aliases.Emplace(UTF8_TO_TCHAR(Refinement.Value->AsCode(uLang::ETypeSyntaxPrecedence::Min, uLang::ETypeStringFlag::Qualified).AsCString()), TEXT("ue_reflection.") + Refinement.Key);
			}
			if (Program._stringAlias && Program._stringAlias->GetType())
			{
				Aliases.Emplace(UTF8_TO_TCHAR(Program._stringAlias->GetType()->AsCode(uLang::ETypeSyntaxPrecedence::Min, uLang::ETypeStringFlag::Qualified).AsCString()), TEXT("string"));
			}
			Aliases.Sort([](const TPair<FString, FString>& A, const TPair<FString, FString>& B) { return A.Key.Len() > B.Key.Len(); });
		}

		FString TypeCode(const uLang::CTypeBase& Type) const
		{
			FString Code = UTF8_TO_TCHAR(Type.AsCode(uLang::ETypeSyntaxPrecedence::Min, uLang::ETypeStringFlag::Qualified).AsCString());
			for (const TPair<FString, FString>& Alias : Aliases)
			{
				Code.ReplaceInline(*Alias.Key, *Alias.Value, ESearchCase::CaseSensitive);
			}
			Code.ReplaceInline(*OwnPrefix, TEXT(""), ESearchCase::CaseSensitive);
			return Code;
		}

		void WriteFunction(const uLang::CFunction& Function, const TCHAR* Indent)
		{
			const uLang::CFunctionType* FunctionType = Function._Signature.GetFunctionType();
			if (!FunctionType)
			{
				return;
			}
			Text << Indent << UTF8_TO_TCHAR(Function.AsNameCString()) << TEXT("<native><public>");
			if (Program._finalClass && Function.HasAttributeClass(Program._finalClass, Program))
			{
				Text << TEXT("<final>");
			}
			Text << TEXT('(');
			const TCHAR* Separator = TEXT("");
			for (const uLang::CDataDefinition* Param : Function._Signature.GetParams())
			{
				Text << Separator << UTF8_TO_TCHAR(Param->AsNameCString()) << TEXT(':') << (Param->GetType() ? TypeCode(*Param->GetType()) : FString(TEXT("?")));
				Separator = TEXT(", ");
			}
			Text << TEXT(')');
			if (uLang::TOptional<uLang::TArray<const uLang::CClass*>> Effects = Program.ConvertEffectSetToEffectClasses(FunctionType->GetEffects(), uLang::EffectSets::FunctionDefault); Effects.IsSet())
			{
				for (const uLang::CClass* Effect : Effects.GetValue())
				{
					Text << TEXT('<') << UTF8_TO_TCHAR(Effect->AsNameCString()) << TEXT('>');
				}
			}
			Text << TEXT(':') << TypeCode(FunctionType->GetReturnType()) << TEXT('\n');
		}

		void WriteField(const uLang::CDataDefinition& Field)
		{
			const uLang::CTypeBase* Type = Field.GetType();
			if (!Type)
			{
				return;
			}
			if (Field.IsVar())
			{
				if (const uLang::CPointerType* Pointer = Type->GetNormalType().AsNullable<uLang::CPointerType>())
				{
					Type = Pointer->PositiveValueType();
				}
			}
			Text << TEXT("    ") << (Field.IsVar() ? TEXT("var ") : TEXT("")) << UTF8_TO_TCHAR(Field.AsNameCString()) << TEXT("<native><public>:") << TypeCode(*Type);
			Text << (Field.HasInitializer() ? TEXT(" = external {}\n") : TEXT("\n"));
		}

		void WriteClass(const UStruct& Type, const uLang::CClass& Class)
		{
			Text << TEXT('\n') << TEXT("# ") << Type.GetPathName() << TEXT('\n');
			Text << UTF8_TO_TCHAR(Class.AsNameCString()) << TEXT("<native><public> := ") << (Class.IsStruct() ? TEXT("struct") : TEXT("class"));
			if (Class.IsAbstract())
			{
				Text << TEXT("<abstract>");
			}
			if (Class._Superclass)
			{
				Text << TEXT('(') << TypeCode(*Class._Superclass) << TEXT(')');
			}
			TArray<const uLang::CDataDefinition*> Fields;
			TArray<const uLang::CFunction*> Functions;
			for (const uLang::TSRef<uLang::CDefinition>& Definition : Class.GetDefinitions())
			{
				if (const uLang::CDataDefinition* Field = Definition->AsNullable<uLang::CDataDefinition>())
				{
					Fields.Add(Field);
				}
				else if (const uLang::CFunction* Function = Definition->AsNullable<uLang::CFunction>())
				{
					Functions.Add(Function);
				}
			}
			if (Fields.IsEmpty() && Functions.IsEmpty())
			{
				Text << TEXT("{}\n");
				return;
			}
			Text << TEXT(":\n");
			for (const uLang::CDataDefinition* Field : Fields) // UE declaration order: EnsureFields creates them all at once.
			{
				WriteField(*Field);
			}
			Functions.Sort([](const uLang::CFunction& A, const uLang::CFunction& B) { return FCStringAnsi::Strcmp(A.AsNameCString(), B.AsNameCString()) < 0; });
			for (const uLang::CFunction* Function : Functions)
			{
				WriteFunction(*Function, TEXT("    "));
			}
		}

		void WriteEnum(const UEnum& Enum, const uLang::CEnumeration& Enumeration)
		{
			Text << TEXT('\n') << TEXT("# ") << Enum.GetPathName() << TEXT('\n');
			Text << UTF8_TO_TCHAR(Enumeration.AsNameCString()) << TEXT("<native><public> := enum:\n");
			for (const uLang::TSRef<uLang::CEnumerator>& Enumerator : Enumeration.GetDefinitionsOfKind<uLang::CEnumerator>())
			{
				Text << TEXT("    ") << UTF8_TO_TCHAR(Enumerator->AsNameCString()) << TEXT(" # ") << Enumerator->_IntValue << TEXT('\n');
			}
		}

		void WriteStaticModule(const UClass& Owner, const uLang::CModule& Module)
		{
			TArray<const uLang::CFunction*> Functions;
			for (const uLang::TSRef<uLang::CFunction>& Function : Module.GetDefinitionsOfKind<uLang::CFunction>())
			{
				Functions.Add(Function.Get());
			}
			Functions.Sort([](const uLang::CFunction& A, const uLang::CFunction& B) { return FCStringAnsi::Strcmp(A.AsNameCString(), B.AsNameCString()) < 0; });
			Text << TEXT('\n') << TEXT("# ") << Owner.GetPathName() << TEXT(" (static functions)\n");
			Text << UTF8_TO_TCHAR(Module.AsNameCString()) << TEXT("<public> := module:\n");
			for (const uLang::CFunction* Function : Functions)
			{
				WriteFunction(*Function, TEXT("    "));
			}
		}
	};

	static void DumpModule(FStatelessBuild& Build, FName UEModule)
	{
		FDumpWriter Writer(Build, UEModule);
		Writer.Text << TEXT("<#\nEverything Verse can see of the UE module ") << GetVersePath(UEModule) << TEXT(": every type, enum and function library\n")
			<< TEXT("materialized as a lookup would (VerseScriptReflection.cpp, verse.reflection.Dump). For reading only; not compiled.\n#>\n")
			<< TEXT("using { /UnrealEngine.com/Reflection }\n");

		auto ByVerseName = [](const auto& A, const auto& B) { return FCStringAnsi::Strcmp(A.Value->AsNameCString(), B.Value->AsNameCString()) < 0; };
		TArray<TPair<const UStruct*, uLang::CClass*>> Classes;
		for (const TPair<const UStruct*, uLang::CClass*>& Pair : Build.Classes)
		{
			if (Pair.Value && IsScriptPackage(Pair.Key->GetOutermost()) && GetModuleName(Pair.Key) == UEModule)
			{
				Classes.Add(Pair);
			}
		}
		Classes.Sort(ByVerseName);
		TArray<TPair<const UEnum*, uLang::CEnumeration*>> Enums;
		for (const TPair<const UEnum*, uLang::CEnumeration*>& Pair : Build.Enums)
		{
			if (Pair.Value && GetModuleName(Pair.Key) == UEModule)
			{
				Enums.Add(Pair);
			}
		}
		Enums.Sort(ByVerseName);
		TArray<TPair<const UClass*, uLang::CModule*>> StaticModules;
		for (const TPair<const UClass*, uLang::CModule*>& Pair : Build.StaticModules)
		{
			if (Pair.Value && GetModuleName(Pair.Key) == UEModule)
			{
				StaticModules.Add(Pair);
			}
		}
		StaticModules.Sort(ByVerseName);

		for (const TPair<const UStruct*, uLang::CClass*>& Pair : Classes)
		{
			Writer.WriteClass(*Pair.Key, *Pair.Value);
		}
		for (const TPair<const UEnum*, uLang::CEnumeration*>& Pair : Enums)
		{
			Writer.WriteEnum(*Pair.Key, *Pair.Value);
		}
		for (const TPair<const UClass*, uLang::CModule*>& Pair : StaticModules)
		{
			Writer.WriteStaticModule(*Pair.Key, *Pair.Value);
		}

		const FString Path = Build.ReflectionDir / UEModule.ToString() + TEXT(".verse");
		if (!FFileHelper::SaveStringToFile(Writer.Text.ToView(), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), FILEWRITE_EvenIfReadOnly))
		{
			UE_LOGF(LogVerseScriptReflection, Warning, "Could not write %ls.", *Path);
			return;
		}
		UE_LOGF(LogVerseScriptReflection, Log, "Dumped %ls: %d types, %d enums, %d function libraries to %ls.", *GetVersePath(UEModule), Classes.Num(), Enums.Num(), StaticModules.Num(), *Path);
	}

	class FDumpInjection final : public uLang::IPostLinkInjection
	{
	public:
		virtual bool Ingest(const uLang::SProgramContext& ProgramContext, const uLang::SBuildContext&) override
		{
			const FString Setting = CVarDump.GetValueOnAnyThread().TrimStartAndEnd();
			FStatelessBuild* Build = GProvider.GetBuild();
			if (Setting.IsEmpty() || !Build)
			{
				return false;
			}
			if (Build->Program == nullptr)
			{
				Build->Program = ProgramContext._Program.Get();
			}
			else if (Build->Program != ProgramContext._Program.Get())
			{
				return false;
			}

			TArray<FName> Requested;
			if (Setting == TEXT("*"))
			{
				Requested = Build->Modules;
			}
			else
			{
				TArray<FString> Names;
				const TCHAR* Separators[] = { TEXT(","), TEXT("+"), TEXT(" ") }; // -dpcvars splits its own argument on commas.
				Setting.ParseIntoArray(Names, Separators, UE_ARRAY_COUNT(Separators));
				for (const FString& Name : Names)
				{
					const FName Module(*Name.TrimStartAndEnd());
					if (Build->Modules.Contains(Module))
					{
						Requested.Add(Module);
					}
					else
					{
						UE_LOGF(LogVerseScriptReflection, Warning, "verse.reflection.Dump: no UE module `%ls` is loaded.", *Module.ToString());
					}
				}
			}

			const double StartTime = FPlatformTime::Seconds();
			for (FName Module : Requested)
			{
				MaterializeModule(*Build, Module);
			}
			// Written after all are materialized so each file lists every type of its module, whichever module reached it.
			for (FName Module : Requested)
			{
				DumpModule(*Build, Module);
			}
			UE_LOGF(LogVerseScriptReflection, Log, "verse.reflection.Dump: %d modules in %.1f s.", Requested.Num(), FPlatformTime::Seconds() - StartTime);
			return false;
		}
	};

	static TUniquePtr<uLang::TModularFeatureRegHandle<FDumpInjection>> GDumpRegistration;

	/** One empty External package per loaded UE module; the packages that import a module depend on its package. */
	static TArray<FName> AddStatelessPackages(uLang::CSourceProject& SourceProject, const FSourceScan& Scan)
	{
		TArray<FName> AddedPackages;
		FStatelessBuild& Build = GProvider.BeginBuild();
		for (const TPair<FName, TArray<uLang::CSourcePackage*>>& Pair : Scan.ContentReferences)
		{
			TArray<FName>& Importers = Build.ContentImporters.Add(Pair.Key);
			for (const uLang::CSourcePackage* Package : Pair.Value)
			{
				Importers.Add(FName(UTF8_TO_TCHAR(Package->GetName().AsCString())));
			}
		}
		RebuildStaleImporters(); // Before the incremental build decides what to skip.

		TArray<FName> Modules;
		ForEachObjectOfClass(UPackage::StaticClass(), [&Modules](UObject* Object)
		{
			if (const UPackage* Package = static_cast<UPackage*>(Object); IsScriptPackage(Package))
			{
				Modules.Add(FName(*Package->GetName().Mid(FCString::Strlen(ScriptRoot))));
			}
		}, /*bIncludeDerivedClasses*/ false);
		Modules.Sort(FNameLexicalLess());

		// Content roots likewise: `/Game`, `/Engine` and every plugin with content. A Blueprint class reached through a
		// signature needs a home just as a native type does, so every root gets a package, referenced or not.
		TArray<FName> ContentRoots;
		{
			TArray<FString> RootPaths;
			::FPackageName::QueryRootContentPaths(RootPaths, /*bIncludeReadOnlyRoots*/ false, /*bWithoutLeadingSlashes*/ true, /*bWithoutTrailingSlashes*/ true);
			for (const FString& RootPath : RootPaths)
			{
				if (RootPath != TEXT("Script") && IsValidIdentifier(RootPath))
				{
					ContentRoots.Add(FName(*RootPath));
				}
			}
			ContentRoots.Sort(FNameLexicalLess());
		}

		const FString ReflectionDir = GetReflectionDir(SourceProject);
		Build.ReflectionDir = ReflectionDir;
		Build.Modules = Modules;
		const uLang::CUTF8String ReflectionTypesName = FULangConversionUtils::FStringToULangStr(ReflectionTypesPackageName);
		auto AddPackage = [&](const FString& PackageName, const FString& VersePath, TFunctionRef<void(uLang::CSourcePackage::SSettings&)> AddDependencies)
		{
			const uLang::CUTF8String Name = FULangConversionUtils::FStringToULangStr(PackageName);
			if (FindProjectPackage(SourceProject, Name))
			{
				return;
			}
			uLang::CSourcePackage::SSettings Settings;
			Settings._VersePath = FULangConversionUtils::FStringToULangStr(VersePath);
			Settings._VerseScope = uLang::EVerseScope::PublicAPI;
			Settings._Role = uLang::EPackageRole::External;
			Settings._VniDestDir = uLang::CUTF8String("Reflected");
			// The reflected surface is where the BPVerse dialect begins: every package that reaches one of these packages,
			// directly or through its dependencies, is compiled as BPVerse (CSourceProject::ApplyPackageDialects).
			Settings._Dialect = uLang::EVerseDialect::BPVerse;
			Settings._bEnableVNI = false;
			Settings._DependencyPackages.Add(ReflectionTypesName);
			AddDependencies(Settings);
			uLang::CSourceProject::SPackage& Entry = SourceProject._Packages.AddDefaulted_GetRef();
			Entry._bReadonly = true;
			Entry._Package = uLang::TSRef<uLang::CSourceDataPackage>::New(Name, FULangConversionUtils::FStringToULangStr(ReflectionDir), Settings);
			AddedPackages.Add(FName(*PackageName));
		};
		for (FName Module : Modules)
		{
			AddPackage(GetPackageName(Module), GetVersePath(Module), [](uLang::CSourcePackage::SSettings&) {});
		}
		for (FName Root : ContentRoots)
		{
			AddPackage(GetContentPackageName(Root), GetContentVersePath(Root), [](uLang::CSourcePackage::SSettings&) {});
		}

		// A value can carry a type from a module nobody imports (a hit result's physical material), and the class generator
		// binds types in package dependency order. An empty umbrella package that depends on every module and content
		// package, and that every importer depends on, orders all of them before any importer.
		const uLang::CUTF8String UmbrellaName = FULangConversionUtils::FStringToULangStr(UmbrellaPackageName);
		AddPackage(UmbrellaPackageName, TEXT("/Script"), [&Modules, &ContentRoots](uLang::CSourcePackage::SSettings& Settings)
		{
			for (FName Module : Modules)
			{
				Settings._DependencyPackages.Add(FULangConversionUtils::FStringToULangStr(GetPackageName(Module)));
			}
			for (FName Root : ContentRoots)
			{
				Settings._DependencyPackages.Add(FULangConversionUtils::FStringToULangStr(GetContentPackageName(Root)));
			}
		});

		// The named package for the dependency rule, the umbrella for ordering.
		auto AddImporterDependencies = [&UmbrellaName](const TArray<uLang::CSourcePackage*>& Importers, const FString& PackageName)
		{
			const uLang::CUTF8String Name = FULangConversionUtils::FStringToULangStr(PackageName);
			for (uLang::CSourcePackage* Package : Importers)
			{
				for (const uLang::CUTF8String* Dependency : { &Name, &UmbrellaName })
				{
					if (!Package->GetSettings()._DependencyPackages.Contains(*Dependency))
					{
						Package->AddDependencyPackage(*Dependency);
					}
				}
			}
		};
		const TSet<FName> LoadedModules(Modules);
		for (const TPair<FName, TArray<uLang::CSourcePackage*>>& Pair : Scan.ModuleReferences)
		{
			if (!LoadedModules.Contains(Pair.Key))
			{
				UE_LOGF(LogVerseScriptReflection, Warning, "Verse code references `%ls` but no such UE module is loaded.", *GetVersePath(Pair.Key));
				continue;
			}
			AddImporterDependencies(Pair.Value, GetPackageName(Pair.Key));
		}
		const TSet<FName> MountedRoots(ContentRoots);
		for (const TPair<FName, TArray<uLang::CSourcePackage*>>& Pair : Scan.ContentReferences)
		{
			if (!MountedRoots.Contains(Pair.Key))
			{
				UE_LOGF(LogVerseScriptReflection, Warning, "Verse code references `%ls` but no such content root is mounted under a Verse identifier.", *GetContentVersePath(Pair.Key));
				continue;
			}
			AddImporterDependencies(Pair.Value, GetContentPackageName(Pair.Key));
		}
		UE_LOGF(LogVerseScriptReflection, Log, "Stateless reflection: %d UE modules and %d content roots available to Verse, %d modules and %d roots imported.",
			Modules.Num(), ContentRoots.Num(), Scan.ModuleReferences.Num(), Scan.ContentReferences.Num());
		return AddedPackages;
	}

	/**
	 * Makes the UPackage of every source package before the build starts. A lookup loads content in the middle of semantic
	 * analysis (MaterializeInContent), and that content may import a Verse class this same build is about to generate: a
	 * Blueprint that Verse derives from, with a function that takes a Verse class. The class generator makes a source
	 * package's UPackage only when it generates the package's first type, after analysis, so such a load would find none:
	 * the loader records the package as missing, the linker makes it anyway for the placeholder class it stands in
	 * (FLinkerLoad::TryCreatePlaceholderClassImport), and the next load to import it warns that a missing package has
	 * appeared. Made here, as the generator would make it (FSolClassGenerator::FindOrCreateUPackage), the package is
	 * never missing.
	 */
	static void CreateSourceUPackages(const uLang::CSourceProject& SourceProject)
	{
#if WITH_ENGINE && WITH_EDITOR
		for (const uLang::CSourceProject::SPackage& Entry : SourceProject._Packages)
		{
			if (!Entry._Package.IsValid() || Entry._Package->GetSettings()._Role != uLang::EPackageRole::Source)
			{
				continue;
			}
			const FString PackagePath(Verse::Names::GetUPackagePath(FULangConversionUtils::ULangStrToFUtf8StringView(Entry._Package->GetName())));
			if (PackagePath.Len() >= NAME_SIZE)
			{
				continue; // The generator reports it.
			}
			if (UPackage* Package = ISolarisModule::Get().GetRuntime()->CreateUClassPackage(*PackagePath))
			{
				Package->ClearGarbage();
			}
		}
#endif
	}
} // namespace Private

bool HasStaleBindings()
{
	return Private::HasStaleBindings();
}

void Startup()
{
	uLang::SetDefinitionProvider(&Private::GProvider);
	Private::GIrFixupRegistration = MakeUnique<uLang::TModularFeatureRegHandle<Private::FStatelessIrFixup>>();
	Private::GDumpRegistration = MakeUnique<uLang::TModularFeatureRegHandle<Private::FDumpInjection>>();
	Verse::FBPVerseCompilerDelegates::FindReflectedObject.BindStatic(&FindReflectedObject);
	Verse::FBPVerseCompilerDelegates::FindDelegateOperation.BindStatic(&FindDelegateOperation);
	Verse::FBPVerseCompilerDelegates::GetVerseType.BindStatic(&GetVerseType);
}

void Shutdown()
{
	Verse::FBPVerseCompilerDelegates::FindReflectedObject.Unbind();
	Verse::FBPVerseCompilerDelegates::FindDelegateOperation.Unbind();
	Verse::FBPVerseCompilerDelegates::GetVerseType.Unbind();
#if WITH_ENGINE && WITH_EDITOR
	Private::GBindings.Reset();
#endif
	Private::GDumpRegistration.Reset();
	Private::GIrFixupRegistration.Reset();
	uLang::SetDefinitionProvider(nullptr);
	Private::GProvider.EndBuild();
}

UObject* FindReflectedObject(const uLang::CDefinition& Definition)
{
	if (const Private::FStatelessBuild* Build = Private::GProvider.GetBuild())
	{
		if (UObject* const* Object = Build->Objects.Find(&Definition))
		{
			return *Object;
		}
	}
	return nullptr;
}

TOptional<BPVerseInterop::EDelegateOperation> FindDelegateOperation(const uLang::CFunction& Function)
{
	if (const Private::FStatelessBuild* Build = Private::GProvider.GetBuild())
	{
		if (const BPVerseInterop::EDelegateOperation* Operation = Build->DelegateOperations.Find(&Function))
		{
			return *Operation;
		}
	}
	return {};
}

const uLang::CTypeBase* GetVerseType(const FProperty& Property)
{
	Private::FStatelessBuild* Build = Private::GProvider.GetBuild();
	return Build ? Private::MapType(*Build, &Property) : nullptr;
}

TArray<FName> AddScriptPackagesToProject(uLang::CSourceProject& SourceProject)
{
	using namespace Private;
	TArray<FName> AddedPackages;
	// A lookup may be loading a Blueprint, and that load must not start another Verse build: it would discard the build
	// in progress and bind the definitions it materializes to a program that is about to be thrown away.
	ensureMsgf(!GProvider.IsMaterializing(), TEXT("A Verse project is being assembled while the definition provider is serving a lookup for another build."));
	GProvider.EndBuild(); // Whatever the previous build materialized belongs to a program that no longer exists.
	if (!UE::Private::GIsVerseUObjectBindingActive)
	{
		return AddedPackages;
	}

	const FSourceScan Scan = ScanProject(SourceProject);
	if (Scan.ModuleReferences.IsEmpty() && Scan.ContentReferences.IsEmpty())
	{
		return AddedPackages;
	}

	// Reflected declarations reference `ue_reflection` types, so the plugin that declares them must be enabled.
	const uLang::CUTF8String ReflectionTypesName = FULangConversionUtils::FStringToULangStr(ReflectionTypesPackageName);
	const bool bHasReflectionTypes = SourceProject._Packages.ContainsByPredicate(
		[&ReflectionTypesName](const uLang::CSourceProject::SPackage& Package) { return Package._Package->GetName() == ReflectionTypesName; });
	if (!bHasReflectionTypes)
	{
		UE_LOGF(LogVerseScriptReflection, Warning, "The VerseReflectionTypes plugin is not enabled; reflected declarations that use `ue_reflection` types will not compile.");
	}

	CreateSourceUPackages(SourceProject);
	return AddStatelessPackages(SourceProject, Scan);
}

AUTORTFM_DISABLE_END

#endif // WITH_VERSE_COMPILER

bool IsBoundUObjectType(const uLang::CDefinition& Definition)
{
#if WITH_VERSE_COMPILER
	return UE::Private::GIsVerseUObjectBindingActive && FindReflectedObject(Definition) != nullptr;
#else
	return false;
#endif
}

} // namespace Verse::ScriptReflection
