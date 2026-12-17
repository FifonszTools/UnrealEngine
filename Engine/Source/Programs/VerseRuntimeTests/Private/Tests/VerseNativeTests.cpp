// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Containers/VersePath.h"
#include "Misc/AutomationTest.h"
#include "Misc/TransactionCommon.h"
#include "UObject/FastReferenceCollector.h"
#include "UObject/UObjectIterator.h"
#include "UObject/WeakObjectPtr.h"

#include "ISolarisIde.h"
#include "ISolarisModule.h"
#include "SolBuildDiagnostic.h"
#include "Templates/SharedPointer.h"
#include "TestUtils/ComparisonBlueprintBase.h"
#include "TestUtils/CoroUtils.h"
#include "TestUtils/SolarisEmbeddedTestApi.h"
#include "TestUtils/SolarisTestUtils.h"
#include "TestUtils/UObjWrapper.h"
#include "TestUtils/VerseErrorLogs.h"
#include "TestUtils/VerseTestNativeImportAsStruct.h"
#include "ULangUEUtils.h"
#include "VerseContentScope.h"
#include "VerseRuntimeTests.h"
#include "VerseRuntimeType.h"
#include "VNITests.h"

#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "UObject/PropertyTag.h"
#include "UObject/ReachabilityAnalysis.h"
#include "UObject/VerseValueProperty.h"
#include "Verse/VersePathRegistry.h"
#include "VerseVM/LegacyFunctionProperty.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMClass.h"
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMGlobalProgram.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMNativeProcedure.h"
#include "VerseVM/VVMNativeType.h"
#include "VerseVM/VVMPackage.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMProcedure.h"
#include "VerseVM/VVMProgram.h"
#include "VerseVM/VVMUniqueString.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseFunction.h"
#include "VerseVM/VVMVerseHangDetection.h"

#include "uLang/Common/Text/FilePathUtils.h"
#include "uLang/SourceProject/SourceFileProject.h"
#include "uLang/Toolchain/ProgramBuildManager.h"

// Private
#include "SolFileSystemBroker.h"

DEFINE_LOG_CATEGORY_STATIC(LogVerseNativeTests, Log, All);

/* FProgramBuilderTestFixture
 *****************************************************************************/

BEGIN_DEFINE_SPEC(FProgramBuilderTestFixture, "Solaris.Runtime.Toolchain", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
ISolarisModule* SolarisModule = nullptr;
uLang::TSPtr<uLang::CToolchain> ULangToolchain;
END_DEFINE_SPEC(FProgramBuilderTestFixture)

void FProgramBuilderTestFixture::Define()
{
	BeforeEach([this]() {
		SolarisModule = &ISolarisModule::Get();
	});

	Describe("The Solaris plugin", [this]() {
		It("should initialize uLang", [this]() {
			SOL_TEST_TRUE(uLang::IsInitialized());
		});

		Describe("when a toolchain is created through the ProgramBuildManager", [this]() {
			BeforeEach([this]() {
				uLang::SBuildManagerParams PbmParams;
				uLang::CProgramBuildManager Pbm(PbmParams);

				ULangToolchain = Pbm.GetToolchain();
			});

			It("should fill out all required passes", [this]() {
				SOL_TEST_TRUE(ULangToolchain->GetParser().IsSet());
				SOL_TEST_TRUE(ULangToolchain->GetSemanticAnalyzer().IsSet());
				SOL_TEST_TRUE(ULangToolchain->GetAssembler().IsSet());
			});

			AfterEach([this]() {
				ULangToolchain.Reset();
			});
		});
	});

	AfterEach([this]() {
		SolarisModule = nullptr;
	});
}

/* FSourcePackageTestFixture
 *****************************************************************************/

BEGIN_DEFINE_SPEC(FSourcePackageTestFixture, "Solaris.Runtime.SourcePackage", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
ISolarisModule* SolarisModule;
uLang::TSPtr<uLang::CSourcePackage> SourcePackage;
END_DEFINE_SPEC(FSourcePackageTestFixture)

void FSourcePackageTestFixture::Define()
{
	BeforeEach([this]() {
		SolarisModule = &ISolarisModule::Get();
	});

	Describe("The source package", [this]() {
		BeforeEach([this]() {
			uLang::TSRef<FSolFileSystemBroker> FileHandler = uLang::TSRef<FSolFileSystemBroker>::New();
			uLang::CUTF8String ExecutableDirectory = FULangConversionUtils::FStringToULangStr(FPaths::GetPath(FPlatformProcess::ExecutablePath()));
			uLang::CUTF8String FullPackageFilePath = uLang::FilePathUtils::CombinePaths(ExecutableDirectory, "../../Source/Programs/VerseRuntimeTests/TestPackage/TestPackage.vpackage");
			uLang::TSRef<uLang::CDiagnostics> Diagnostics = uLang::TSRef<uLang::CDiagnostics>::New();
			SourcePackage = uLang::TSRef<uLang::CSourceFilePackage>::New(FullPackageFilePath, FileHandler, Diagnostics);
			SOL_TEST_TRUE(!Diagnostics->HasErrors());
		});

		It("should properly parse the content folder for uLang text files", [this]() {
			auto FindSnippetInModule = [&](const uLang::TSRef<uLang::CSourceModule>& Module, const TCHAR* CleanFilename, auto& FindSnippetInModule) -> uLang::ISourceSnippet* {
				uLang::TOptional<uLang::TSRef<uLang::ISourceSnippet>> MaybeSnippet =
					Module->_SourceSnippets.FindByPredicate([=](uLang::ISourceSnippet* File) -> bool { return CleanFilename == FPaths::GetCleanFilename(FULangConversionUtils::ULangStrToFString(File->GetPath())); });
				if (MaybeSnippet)
				{
					return MaybeSnippet->Get();
				}

				for (const uLang::TSRef<uLang::CSourceModule>& Submodule : Module->_Submodules)
				{
					uLang::ISourceSnippet* SubSnippet = FindSnippetInModule(Submodule, CleanFilename, FindSnippetInModule);
					if (SubSnippet)
					{
						return SubSnippet;
					}
				}

				return nullptr;
			};

			auto ModuleFileHasContent = [&](const uLang::TSRef<uLang::CSourceModule>& Module, const TCHAR* CleanFilename, const char* Content) -> bool {
				uLang::ISourceSnippet* SourceSnippet = FindSnippetInModule(Module, CleanFilename, FindSnippetInModule);
				if (SourceSnippet)
				{
					uLang::TOptional<uLang::CUTF8String> Text = SourceSnippet->GetText();
					if (Text.IsSet())
					{
						// Normalize line endings to LF to account for workspace differences.
						uLang::CUTF8String TextLF{Text.GetValue()};
						TextLF = TextLF.Replace("\r", "");

						uLang::CUTF8String ContentLF{Content};
						ContentLF = ContentLF.Replace("\r", "");
						return TextLF == ContentLF;
					}
				}
				return false;
			};

			auto PackageContainsFile = [&](const uLang::TSRef<uLang::CSourcePackage>& Package, const TCHAR* CleanFilename) -> bool {
				return !!FindSnippetInModule(Package->_RootModule, CleanFilename, FindSnippetInModule);
			};

			// Check for validity
			if (SOL_TEST_EQUAL(SourcePackage->_RootModule->_Submodules.Num(), 1))
			{
				uLang::TOptional<uLang::TSRef<uLang::CSourceModule>> MyModule = SourcePackage->_RootModule->FindSubmodule(uLang::CUTF8StringView("MyModule"));
				if (SOL_TEST_TRUE(MyModule.IsSet()))
				{
					if (SOL_TEST_EQUAL((*MyModule)->_SourceSnippets.Num(), 4))
					{
						SOL_TEST_TRUE(!!FindSnippetInModule(*MyModule, TEXT("MyModule.verse"), FindSnippetInModule));
						SOL_TEST_TRUE(!!FindSnippetInModule(*MyModule, TEXT("MyModuleHelper.verse"), FindSnippetInModule));
						SOL_TEST_TRUE(!!FindSnippetInModule(*MyModule, TEXT("Test1.verse"), FindSnippetInModule));
						SOL_TEST_TRUE(!!FindSnippetInModule(*MyModule, TEXT("Test2.verse"), FindSnippetInModule));
						SOL_TEST_TRUE(ModuleFileHasContent(*MyModule, TEXT("MyModule.verse"), "# Copyright Epic Games, Inc. All Rights Reserved.\r\n# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.\r\n\r\nmy_module := class {}"));
					}
				}

				// Check that only files underneath modules are included in the package
				SOL_TEST_TRUE(PackageContainsFile(SourcePackage.AsRef(), TEXT("MyModule.verse")));  // Control test to make sure PackageContainsFile works properly
				SOL_TEST_TRUE(PackageContainsFile(SourcePackage.AsRef(), TEXT("LooseFile.verse"))); // LooseFile.verse is not under any module
			}
		});
	});

	AfterEach([this]() {
	});
}

/* FExecutionResultTestFixture
 *****************************************************************************/

struct ContentScopeAndErrorPair
{
	ContentScopeAndErrorPair()
		: Scope(verse::MakeContentScope(NewObject<verse::my_class>(GetTransientPackage())))
	{
	}

	~ContentScopeAndErrorPair()
	{
	}

	TSharedRef<verse::FContentScope> Scope;
	TUObjWrapper<verse::runtime_error_test_class> RuntimeErrorTest;

	void Reset(verse::runtime_error_test_class* NewTestClass)
	{
		RuntimeErrorTest = NewTestClass;
		Scope->ResetTerminationState();
	}
};

struct FNativeLoadTester
{
	struct FEntry
	{
		UObject* Object{nullptr};
		UE::Transaction::FSerializedObject SerializedObject;
	};

	TArray<FEntry> Entries;

	void Store(UObject* Object)
	{
		if (UVerseClass* VerseClass = Cast<UVerseClass>(Object))
		{
			for (UField* Field = VerseClass->Children; Field != nullptr; Field = Field->Next)
			{
				Store(Field);
			}
		}
		FEntry& Entry = Entries.AddDefaulted_GetRef();
		Entry.Object = Object;
		UE::Transaction::FSerializedObjectDataWriter ArWriter(Entry.SerializedObject);
		Object->Serialize(ArWriter);
	}

	void Load()
	{
		for (FEntry& Entry : Entries)
		{
			UE::Transaction::FSerializedObjectDataReader ArReader(Entry.SerializedObject);
			Entry.Object->Serialize(ArReader);
		}
	}
};

BEGIN_DEFINE_SPEC(FExecutionResultTestFixture, "Solaris.Runtime.UeExecution", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
ISolarisModule* SolarisModule;
TSharedPtr<ISolarisIde> SolarisEnv;
TUObjWrapper<verse::script_unit_test_lib> ScriptUnitTestLib;
TUObjWrapper<verse::script_unit_test_lib_vni> ScriptUnitTestLib_vni;
TUObjWrapper<verse::test_inheritance_object> TestInheritanceObj;
TUObjWrapper<verse::test_inheritance_object_child> TestInheritanceObj_Child;
TUObjWrapper<verse::test_sub_interface_impl> TestSubInterfaceImpl;
TUObjWrapper<verse::test_inheritance_object_vni> TestInheritanceObj_vni;
TUObjWrapper<verse::test_inheritance_object_child_vni> TestInheritanceObj_Child_vni;
TUObjWrapper<verse::test_sub_interface_impl_vni> TestSubInterfaceImpl_vni;
TUObjWrapper<verse::my_class> TestMyClass;
TSharedPtr<ContentScopeAndErrorPair> ScopeAndErrorObjToKill;
TSharedPtr<ContentScopeAndErrorPair> ScopeAndErrorObjNotKilled;
TUniquePtr<verse::FTransientContentScopeGuard> TransientContentScopeGuard;
END_DEFINE_SPEC(FExecutionResultTestFixture)

#define EXEC_CONTEXT verse::FExecutionContext::GetActiveContext()

// A functor invoking a <native_callable><decides> wrapper returns TIfNoRuntimeError<TOptional<T>>,
// which derives from TOptional<TOptional<T>>; this resolves to that base TOptional type, which is
// what FDecidesContext::Transact requires its functor to return.
template <typename FunctorType>
using TDecidesInvokeResult = TOptional<typename TInvokeResult_T<FunctorType, FDecidesContext>::ElementType>;

// <native_callable><decides> wrappers take an FDecidesContext that must be obtained via
// FDecidesContext::Transact. This helper runs the given invocation inside such a transaction while
// preserving the wrapper's TIfNoRuntimeError<TOptional<T>> result shape:
// runtime error -> outer unset, decides failure -> outer set / inner unset.
template <typename FunctorType>
static TDecidesInvokeResult<FunctorType> InvokeDecides(AUTORTFM_IMPLICIT_ENABLE const FunctorType& Functor)
{
	return FDecidesContext::Transact(
		[&Functor](FDecidesContext DecidesContext) -> TDecidesInvokeResult<FunctorType> {
			return Functor(DecidesContext);
		});
}

// The per-test content scope guard counts its whole lifetime against the script hang threshold. A full collection runs no
// Verse and can take seconds when CI runs several test processes at once, so it is excluded as overhead.
static void CollectGarbageAsHangDetectionOverhead()
{
	VerseHangDetection::BeginOverheadScope();
	::CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	VerseHangDetection::EndOverheadScope();
}

#if WITH_VERSE_VM
// Builds what BPVM would have written for a function field holding FunctionTestLib.the_function.
// BPVM named a function value indirectly: the object it is bound to, plus the mangled name of a
// UFunction on that object's class. For a module-scoped function that object is the module's CDO.
// Nothing in this program was saved by BPVM, so the tests construct such a pair by hand.
Verse::FLegacyFunction GetLegacyFunctionTestLibRecord()
{
	FString PackagePath = FString(Verse::Names::GetUPackagePathForVni<TCHAR>(TEXT("Engine"), TEXT("VerseRuntimeTests")));
	UPackage* Package = FindObjectChecked<UPackage>(nullptr, *PackagePath);
	UClass* FunctionTestLibClass = FindObjectChecked<UClass>(Package, TEXT("FunctionTestLib"));

	TUtf8StringBuilder<64> VerseScopePath = WriteToUtf8String<64>(UTF8TEXTVIEW("/Verse.org/Tests/VerseRuntimeTests"), "/", UTF8TEXTVIEW("FunctionTestLib"));
	TUtf8StringBuilder<Verse::Names::DefaultNameLength> DecoratedName = Verse::Names::GetDecoratedName(VerseScopePath.ToView(), UTF8TEXTVIEW("the_function(:int,:?int)"));

	return Verse::FLegacyFunction(
		FunctionTestLibClass->GetDefaultObject(),
		Verse::Names::VerseFuncToUEFName(FString(DecoratedName)));
}

// As above, but for FunctionTestLib.NestedLib.the_nested_function, whose module class name is
// flattened from two path segments rather than one.
Verse::FLegacyFunction GetLegacyNestedFunctionRecord()
{
	FString PackagePath = FString(Verse::Names::GetUPackagePathForVni<TCHAR>(TEXT("Engine"), TEXT("VerseRuntimeTests")));
	UPackage* Package = FindObjectChecked<UPackage>(nullptr, *PackagePath);
	UClass* NestedLibClass = FindObjectChecked<UClass>(Package, TEXT("FunctionTestLib_NestedLib"));

	TUtf8StringBuilder<96> VerseScopePath = WriteToUtf8String<96>(UTF8TEXTVIEW("/Verse.org/Tests/VerseRuntimeTests"), "/", UTF8TEXTVIEW("FunctionTestLib/NestedLib"));
	TUtf8StringBuilder<Verse::Names::DefaultNameLength> DecoratedName = Verse::Names::GetDecoratedName(VerseScopePath.ToView(), UTF8TEXTVIEW("the_nested_function(:int,:?int)"));

	return Verse::FLegacyFunction(
		NestedLibClass->GetDefaultObject(),
		Verse::Names::VerseFuncToUEFName(FString(DecoratedName)));
}

// As above, but for FunctionTestLib.the_native_function, which is implemented in C++ and takes a
// flat parameter list, so it runs on a VNativeProcedure rather than on compiled bytecode.
Verse::FLegacyFunction GetLegacyNativeFunctionRecord()
{
	FString PackagePath = FString(Verse::Names::GetUPackagePathForVni<TCHAR>(TEXT("Engine"), TEXT("VerseRuntimeTests")));
	UPackage* Package = FindObjectChecked<UPackage>(nullptr, *PackagePath);
	UClass* FunctionTestLibClass = FindObjectChecked<UClass>(Package, TEXT("FunctionTestLib"));

	auto VerseScopePath = WriteToUtf8String<64>(UTF8TEXTVIEW("/Verse.org/Tests/VerseRuntimeTests"), "/", UTF8TEXTVIEW("FunctionTestLib"));
	auto DecoratedName = Verse::Names::GetDecoratedName(VerseScopePath.ToView(), UTF8TEXTVIEW("the_native_function(:int)"));

	return Verse::FLegacyFunction(
		FunctionTestLibClass->GetDefaultObject(),
		Verse::Names::VerseFuncToUEFName(FString(DecoratedName)));
}

// The pair BPVM wrote for a method rather than a module-scoped function: the object the method is
// bound to, plus the mangled name of the UFunction for function_wrapper.call.
Verse::FLegacyFunction GetLegacyMethodRecord(UObject* Wrapper)
{
	auto VerseScopePath = WriteToUtf8String<96>(UTF8TEXTVIEW("/Verse.org/Tests/VerseRuntimeTests"), "/", UTF8TEXTVIEW("function_wrapper"));
	auto DecoratedName = Verse::Names::GetDecoratedName(VerseScopePath.ToView(), UTF8TEXTVIEW("call(:int,:?int)"));

	return Verse::FLegacyFunction(
		Wrapper,
		Verse::Names::VerseFuncToUEFName(FString(DecoratedName)));
}

// function_wrapper's the_function field, which VerseVM represents as a VRestValue.
FVRestValueProperty* FindTheFunctionProperty(UObject* Wrapper)
{
	TFieldIterator<FVRestValueProperty> It(Wrapper->GetClass());
	return It ? *It : nullptr;
}

// Serializes Record the way an asset would hold it, then drives ConvertFromType on the VRestValue
// property with a tag claiming BPVM's property type.
EConvertFromTypeResult ConvertLegacyFunctionRecord(
	FVRestValueProperty* RestValueProperty, UObject* Wrapper, const Verse::FLegacyFunction& Record)
{
	TUniquePtr<FVerseFunctionProperty> LegacyProperty =
		MakeUnique<FVerseFunctionProperty>(GetTransientPackage(), TEXT("LegacyFunctionUnderTest"));

	TArray<uint8> Buffer;
	{
		FMemoryWriter Writer(Buffer);
		FObjectAndNameAsStringProxyArchive Objects(Writer, /*bInLoadIfFindFails*/ false);
		FStructuredArchiveFromArchive Adapter(Objects);
		Verse::FLegacyFunction Copy = Record;
		LegacyProperty->SerializeItem(Adapter.GetSlot(), &Copy, nullptr);
	}

	FPropertyTag Tag;
	Tag.Type = LegacyProperty->GetID();
	Tag.Name = RestValueProperty->GetFName();
	Tag.ArrayIndex = 0;

	FMemoryReader Reader(Buffer);
	FObjectAndNameAsStringProxyArchive Objects(Reader, /*bInLoadIfFindFails*/ false);
	FStructuredArchiveFromArchive Adapter(Objects);
	return RestValueProperty->ConvertFromType(Tag, Adapter.GetSlot(), (uint8*)Wrapper, Wrapper->GetClass(), nullptr);
}

// A function compiled from Verse runs on a VProcedure; one implemented in C++ runs on a
// VNativeProcedure.
FUtf8StringView GetProcedureName(Verse::VFunction& Function)
{
	if (Verse::VProcedure* Procedure = Function.Procedure.Get().DynamicCast<Verse::VProcedure>())
	{
		return Procedure->Name->AsStringView();
	}
	if (Verse::VNativeProcedure* NativeProcedure = Function.Procedure.Get().DynamicCast<Verse::VNativeProcedure>())
	{
		return NativeProcedure->Name->AsStringView();
	}
	return FUtf8StringView();
}

// Names a decoded function the way BPVM would have, so a test can compare it against the pair it
// decoded from. Nothing in the engine does this - the pair is a load-only format - so this is the
// tests' own expression of what each pair means.
//
// Returns nothing for a value BPVM could not have named: anything other than a function, a method
// bound to a VObject rather than a UObject, or a local function. It also names nothing for a
// `suspends` function, whose decorated name carries no scope qualifier to recover a module from.
AUTORTFM_DISABLE TOptional<Verse::FLegacyFunction> EncodeLegacyFunctionRecord(Verse::VValue Value)
{
	using namespace Verse;

	VFunction* Function = Value ? Value.DynamicCast<VFunction>() : nullptr;
	if (Function == nullptr || !Function->HasProcedure())
	{
		return NullOpt;
	}

	// A method carries the object it is bound to, which is what BPVM named directly.
	if (UObject* SelfObject = Function->Self.Get().ExtractUObject())
	{
		return Verse::FLegacyFunction(
			SelfObject,
			UVerseFunction::GetUFunctionFName(*Function));
	}

	// We need to lookup the module package manually here.
	const FUtf8StringView ScopePath = Names::GetScopePath(GetProcedureName(*Function));
	const TUtf8StringBuilder<Names::DefaultNameLength> PackageName = Names::GetVersePackageNameForVni(UTF8TEXTVIEW("Engine"), UTF8TEXTVIEW("VerseRuntimeTests"));
	VPackage* Package = GlobalProgram->LookupPackage(PackageName.ToView());
	if (ScopePath.IsEmpty() || Package == nullptr)
	{
		return NullOpt;
	}

	// A module is a definition on its package, keyed by its own scope path. BeginModule resolves
	// that definition to the module's class; BPVM named its default object.
	UClass* ModuleClass = Cast<UClass>(Package->LookupDefinition(ScopePath).Follow().ExtractUObject());
	if (ModuleClass == nullptr)
	{
		return NullOpt;
	}

	return Verse::FLegacyFunction(
		ModuleClass->GetDefaultObject(),
		UVerseFunction::GetUFunctionFName(*Function));
}

namespace InheritedMethodUFunctionTests
{
// Classes and interfaces from InheritedMethodUFunctions.native.verse.
const FUtf8StringView InterfaceName = UTF8TEXTVIEW("inherited_method_interface");
const FUtf8StringView BaseName = UTF8TEXTVIEW("inherited_method_base");
const FUtf8StringView ChildName = UTF8TEXTVIEW("inherited_method_child");
const FUtf8StringView GrandchildName = UTF8TEXTVIEW("inherited_method_grandchild");
const FUtf8StringView IntroducedInterfaceName = UTF8TEXTVIEW("inherited_method_introduced_interface");
const FUtf8StringView IntroducingChildName = UTF8TEXTVIEW("inherited_method_introducing_child");
const FUtf8StringView DerivedInterfaceName = UTF8TEXTVIEW("inherited_method_derived_interface");
const FUtf8StringView DerivedInterfaceClassName = UTF8TEXTVIEW("inherited_method_derived_interface_class");

// A method as seen from Class, and the class or interface whose UFunction it resolves to. An empty Definer means
// no UFunction exists for the method: it is abstract or its parameters are unsupported.
struct FMethodResolution
{
	FUtf8StringView Class;
	FUtf8StringView Method;
	FUtf8StringView Definer;
};

const FMethodResolution MethodResolutions[] = {
	{InterfaceName, UTF8TEXTVIEW("InterfaceMethod"), InterfaceName},
	{InterfaceName, UTF8TEXTVIEW("OverriddenInterfaceMethod"), InterfaceName},
	{InterfaceName, UTF8TEXTVIEW("AbstractInterfaceMethod"), {}},

	{BaseName, UTF8TEXTVIEW("InterfaceMethod"), InterfaceName},
	{BaseName, UTF8TEXTVIEW("OverriddenInterfaceMethod"), BaseName},
	{BaseName, UTF8TEXTVIEW("AbstractInterfaceMethod"), BaseName},
	{BaseName, UTF8TEXTVIEW("BaseMethod"), BaseName},
	{BaseName, UTF8TEXTVIEW("OverriddenMethod"), BaseName},
	{BaseName, UTF8TEXTVIEW("GrandchildOverriddenMethod"), BaseName},
	{BaseName, UTF8TEXTVIEW("ParamMethod"), BaseName},
	{BaseName, UTF8TEXTVIEW("UnsupportedParamMethod"), {}},

	{ChildName, UTF8TEXTVIEW("InterfaceMethod"), InterfaceName},
	{ChildName, UTF8TEXTVIEW("OverriddenInterfaceMethod"), BaseName},
	{ChildName, UTF8TEXTVIEW("AbstractInterfaceMethod"), ChildName},
	{ChildName, UTF8TEXTVIEW("BaseMethod"), BaseName},
	{ChildName, UTF8TEXTVIEW("OverriddenMethod"), ChildName},
	{ChildName, UTF8TEXTVIEW("GrandchildOverriddenMethod"), BaseName},
	{ChildName, UTF8TEXTVIEW("ParamMethod"), BaseName},
	{ChildName, UTF8TEXTVIEW("UnsupportedParamMethod"), {}},

	{GrandchildName, UTF8TEXTVIEW("InterfaceMethod"), InterfaceName},
	{GrandchildName, UTF8TEXTVIEW("OverriddenInterfaceMethod"), BaseName},
	{GrandchildName, UTF8TEXTVIEW("AbstractInterfaceMethod"), ChildName},
	{GrandchildName, UTF8TEXTVIEW("BaseMethod"), BaseName},
	{GrandchildName, UTF8TEXTVIEW("OverriddenMethod"), ChildName},
	{GrandchildName, UTF8TEXTVIEW("GrandchildOverriddenMethod"), GrandchildName},

	{IntroducedInterfaceName, UTF8TEXTVIEW("IntroducedMethod"), IntroducedInterfaceName},
	{IntroducedInterfaceName, UTF8TEXTVIEW("IntroducedAbstractMethod"), {}},

	{IntroducingChildName, UTF8TEXTVIEW("IntroducedMethod"), IntroducedInterfaceName},
	{IntroducingChildName, UTF8TEXTVIEW("IntroducedAbstractMethod"), IntroducingChildName},
	{IntroducingChildName, UTF8TEXTVIEW("InterfaceMethod"), InterfaceName},
	{IntroducingChildName, UTF8TEXTVIEW("AbstractInterfaceMethod"), BaseName},
	{IntroducingChildName, UTF8TEXTVIEW("BaseMethod"), BaseName},

	{DerivedInterfaceName, UTF8TEXTVIEW("DerivedInterfaceMethod"), DerivedInterfaceName},
	{DerivedInterfaceName, UTF8TEXTVIEW("InterfaceMethod"), InterfaceName},
	{DerivedInterfaceName, UTF8TEXTVIEW("AbstractInterfaceMethod"), {}},

	{DerivedInterfaceClassName, UTF8TEXTVIEW("DerivedInterfaceMethod"), DerivedInterfaceName},
	{DerivedInterfaceClassName, UTF8TEXTVIEW("InterfaceMethod"), InterfaceName},
	{DerivedInterfaceClassName, UTF8TEXTVIEW("OverriddenInterfaceMethod"), InterfaceName},
	{DerivedInterfaceClassName, UTF8TEXTVIEW("AbstractInterfaceMethod"), DerivedInterfaceClassName},
};

// A method seen from Class, overridden by Overrider, whose UFunction should shadow the one declared by Overridden.
struct FMethodOverride
{
	FUtf8StringView Class;
	FUtf8StringView Method;
	FUtf8StringView Overrider;
	FUtf8StringView Overridden;
};

const FMethodOverride MethodOverrides[] = {
	{BaseName, UTF8TEXTVIEW("OverriddenInterfaceMethod"), BaseName, InterfaceName},
	{ChildName, UTF8TEXTVIEW("OverriddenMethod"), ChildName, BaseName},
	{ChildName, UTF8TEXTVIEW("AbstractInterfaceMethod"), ChildName, BaseName},
	{GrandchildName, UTF8TEXTVIEW("OverriddenMethod"), ChildName, BaseName},
	{GrandchildName, UTF8TEXTVIEW("AbstractInterfaceMethod"), ChildName, BaseName},
	{GrandchildName, UTF8TEXTVIEW("GrandchildOverriddenMethod"), GrandchildName, BaseName},
};

UClass* FindVerseClass(const FUtf8StringView VerseName)
{
	const FString PathSuffix = TEXT("/") + FString(VerseName);
	for (TObjectIterator<UVerseClass> ClassIt; ClassIt; ++ClassIt)
	{
		if (ClassIt->Class.Get() == nullptr)
		{
			continue;
		}
		const UE::Core::FVersePath VersePath = ClassIt->GetVersePath();
		if (VersePath.IsValid() && VersePath.ToString().EndsWith(PathSuffix, ESearchCase::CaseSensitive))
		{
			return *ClassIt;
		}
	}
	return nullptr;
}

// Matches MethodName as a whole segment of a procedure name, e.g. "(/Path/class:)MethodName".
bool IsProcedureForMethod(const FUtf8StringView ProcedureName, const FUtf8StringView MethodName)
{
	for (int32 Index = ProcedureName.Find(MethodName); Index != INDEX_NONE; Index = ProcedureName.Find(MethodName, Index + 1))
	{
		const int32 End = Index + MethodName.Len();
		const bool bStartsSegment = Index == 0 || ProcedureName[Index - 1] == ')';
		const bool bEndsSegment = End == ProcedureName.Len() || ProcedureName[End] == '(';
		if (bStartsSegment && bEndsSegment)
		{
			return true;
		}
	}
	return false;
}

// Finds the UVerseFunction declared on Class itself, excluding supers and interfaces, that calls MethodName.
UVerseFunction* FindOwnFunction(const UClass* Class, const FUtf8StringView MethodName)
{
	for (TFieldIterator<UVerseFunction> FunctionIt(Class, EFieldIterationFlags::None); FunctionIt; ++FunctionIt)
	{
		const Verse::VFunction* const Callee = FunctionIt->Callee.Get();
		if (Callee == nullptr)
		{
			continue;
		}
		if (const Verse::VProcedure* const Procedure = Callee->Procedure.Get().DynamicCast<Verse::VProcedure>())
		{
			if (IsProcedureForMethod(Procedure->Name->AsStringView(), MethodName))
			{
				return *FunctionIt;
			}
		}
	}
	return nullptr;
}

FString DescribeMethod(const FUtf8StringView Class, const FUtf8StringView Method)
{
	return FString::Printf(TEXT("%s.%s"), *FString(Class), *FString(Method));
}
} // namespace InheritedMethodUFunctionTests
#endif // WITH_VERSE_VM

verse::function_type GetFunctionTestLibFunction()
{
	const TCHAR* MountPointName = TEXT("Engine");
	const TCHAR* CppModuleName = TEXT("VerseRuntimeTests");
	FUtf8StringView VersePackagePath = "/Verse.org/Tests/VerseRuntimeTests";
	FUtf8StringView VerseModulePath = "FunctionTestLib";
	auto VerseScopePath = WriteToUtf8String<64>(VersePackagePath, "/", VerseModulePath);
	auto DecoratedName = Verse::Names::GetDecoratedName(VerseScopePath.ToView(), UTF8TEXTVIEW("the_function(:int,:?int)"));
#if WITH_VERSE_BPVM
	FString PackagePath = FString(Verse::Names::GetUPackagePathForVni<TCHAR>(MountPointName, CppModuleName));
	UPackage* Package = FindObjectChecked<UPackage>(nullptr, *PackagePath);
	FString VerseModulePathStr(VerseModulePath);
	UClass* FunctionTestLibClass = FindObjectChecked<UClass>(Package, *VerseModulePathStr);
	UObject* FunctionTestLibObject = FunctionTestLibClass->GetDefaultObject();
	FName UEName = Verse::Names::VerseFuncToUEFName(FString(DecoratedName));
	return verse::function_type(FunctionTestLibObject, UEName);
#else
	auto VersePackageName = WriteToUtf8String<32>(MountPointName, "/", CppModuleName);
	return verse::function_type(EXEC_CONTEXT, VersePackageName, VerseScopePath, DecoratedName);
#endif
}

void FExecutionResultTestFixture::Define()
{
	BeforeEach([this] {
		if (!SOL_TEST_TRUE(VerseRuntimeTestsCpp::GetConfig().MaybeSourceProject.IsSet()))
		{
			return;
		}

		SolarisModule = &ISolarisModule::Get();
		SolarisEnv = SolarisModule->MakeDevEnvironment({});
		SolarisEnv->SetSourceProject(*VerseRuntimeTestsCpp::GetConfig().MaybeSourceProject);
		// Every test builds the same unchanging project, so reuse the previous test's parse.
		SolarisEnv->GetBuildManager()->EnableVstReuse();

		VerseRuntimeTestsCpp::EnterFrankenGCContext();

		// Compile all source files
		const bool bWasCompileSuccessful = SolarisEnv->BuildAll({}, MakeDefaultLoggingIdeDiagnostics());
		if (bWasCompileSuccessful)
		{
			TArray<FSolDiagnostic> ThrowAwayErrors;
			SolarisEnv->GetRuntime()->TryLink(ThrowAwayErrors);
			SolarisEnv->GetRuntime()->ForceLinking(ThrowAwayErrors);

			ScriptUnitTestLib = NewObject<verse::script_unit_test_lib>(GetTransientPackage());
			ScriptUnitTestLib->AddToRoot();
			ScriptUnitTestLib_vni = NewObject<verse::script_unit_test_lib_vni>(GetTransientPackage());
			ScriptUnitTestLib_vni->AddToRoot();
			verse::native_unit_test_lib::TestInst = NewObject<verse::test_inheritance_object>(GetTransientPackage());
			verse::native_unit_test_lib::TestInst->AddToRoot();
			verse::native_unit_test_lib_vni::TestInst = NewObject<verse::test_inheritance_object_vni>(GetTransientPackage());
			verse::native_unit_test_lib_vni::TestInst->AddToRoot();

			TestMyClass = NewObject<verse::my_class>(GetTransientPackage());

			TransientContentScopeGuard = MakeUnique<verse::FTransientContentScopeGuard>(TestMyClass);

			ScopeAndErrorObjToKill = MakeShared<ContentScopeAndErrorPair>();
			ScopeAndErrorObjNotKilled = MakeShared<ContentScopeAndErrorPair>();

			FNativeLoadTester LoadTester;
			LoadTester.Store(StaticStruct<FVNativeStructWithExtraProperties>());
			LoadTester.Store(StaticClass<UVScriptUnitTestLib>());
			LoadTester.Store(StaticEnum<ESolarisTestEnum>());
			LoadTester.Load();
		}
		else
		{
			SOL_TEST_TRUE(bWasCompileSuccessful);
			return;
		}
	});

	// Ensure paths VersePaths work outside of cooked builds
	Describe("VersePathRegistry compilation payloads (non-cook build)", [this]() {
		It("stay transient and unsaveable so they cannot double-register paths", [this]() {
			using namespace UE::VersePathRegistry;
			const FName BuiltinsPackageName(UVersePathRegistryPayload::BuiltinsPackageName);
			int32 NumPayloads = 0;
			int32 NumBuiltinsPayloads = 0;
			for (TObjectIterator<UVersePathRegistryPayload> PayloadIt; PayloadIt; ++PayloadIt)
			{
				UVersePathRegistryPayload* Payload = *PayloadIt;
				// The builtins payload is saved by the cook and imported by every cooked payload, and its paths are never
				// unregistered, so it lives in its own public package instead.
				if (Payload->GetOutermost()->GetFName() == BuiltinsPackageName)
				{
					++NumBuiltinsPayloads;
					SOL_TEST_TRUE(Payload->HasAllFlags(RF_Standalone | RF_Public));
					continue;
				}
				++NumPayloads;
				SOL_TEST_TRUE(!Payload->HasAnyFlags(RF_Standalone | RF_Public));
				SOL_TEST_TRUE(Payload->GetOutermost() == GetTransientPackage());
			}
			// The VerseRuntimeTests project has source packages, so compiling it must now produce at least one payload.
			SOL_TEST_TRUE(NumPayloads > 0);
			SOL_TEST_TRUE(NumBuiltinsPayloads == 1);
		});

#if WITH_VERSE_BPVM
		It("resolve GetVersePathHandle() to each class's own registered path, and only return null when the class has no Verse path", [this]() {
			using namespace UE::VersePathRegistry;
			FVersePathRegistry& Registry = FVersePathRegistry::Get();
			int32 NumResolvedHandles = 0;
			for (TObjectIterator<UVerseClass> ClassIt; ClassIt; ++ClassIt)
			{
				const FPathHandle Handle = ClassIt->GetVersePathHandle();
				const UE::Core::FWeakVersePath WeakPath = ClassIt->GetWeakVersePath();

				if (Handle.IsNull())
				{
					// A null handle is only acceptable when the class genuinely has no Verse path to resolve (e.g.
					// native/VNI classes with no compilation payload). A class that reports a valid weak path but fails
					// to resolve a handle is a broken half-resolution.
					SOL_TEST_TRUE(!WeakPath.IsValidHandle());
					continue;
				}
				++NumResolvedHandles;

				// A resolved handle must come with a valid weak path.
				SOL_TEST_TRUE(WeakPath.IsValidHandle());

				// The payload-derived weak path must equal the class's own independently-computed Verse
				// path, proving the stored blob index points at THIS class's path and not merely some
				// other valid path.
				const UE::Core::FVersePath SelfVersePath = ClassIt->GetVersePath();
				if (SOL_TEST_TRUE(SelfVersePath.IsValid()))
				{
					const UE::Core::FStrongVersePath SelfPath{ FWideStringView(SelfVersePath.ToString()) };
					SOL_TEST_TRUE(SelfPath.IsValidHandle());
					SOL_TEST_TRUE(WeakPath == SelfPath.ToWeak());
				}

				// An independent registry lookup of the weak path must return the same handle.
				SOL_TEST_TRUE(Registry.FindPath(WeakPath).UEOpEquals(Handle));

				// The registry's data for the handle must round-trip back to the same weak path and carry
				// a real (classified) path kind.
				FPathData PathData;
				if (SOL_TEST_TRUE(Registry.TryGetPathData(Handle, PathData)))
				{
					SOL_TEST_TRUE(PathData.Path.IsValidHandle());
					SOL_TEST_TRUE(PathData.Path == WeakPath);
					SOL_TEST_TRUE(PathData.Kind != EPathKind::Unknown);
				}
			}
			// With payloads created outside of cook, compiled Verse classes must round-trip through the registry.
			SOL_TEST_TRUE(NumResolvedHandles > 0);
		});
#endif // WITH_VERSE_BPVM

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
		// A VClass resolves its Verse path from the blob index stamped onto its FVersePathData at construction (plumbed in
		// via the class-body constructor procedure). This confirms that stamped path (a) round-trips through the live
		// registry and (b) stays in sync with the path independently derived from the class scope (AppendScopeName, via
		// GetVersePath) -- so the stamped blob index and the scope agree, and the UObject accessors delegate to the cell.
		It("VClass resolves a registry path that matches its scope-derived path", [this]() {
			const UE::VersePathRegistry::FVersePathRegistry& Registry = UE::VersePathRegistry::FVersePathRegistry::Get();
			int32 NumResolved = 0;
			for (TObjectIterator<UVerseClass> ClassIt; ClassIt; ++ClassIt)
			{
				Verse::VClass* Cell = ClassIt->Class.Get();
				if (Cell == nullptr)
				{
					continue;
				}

				// The UObject accessors delegate to the cell in the VM config, so they must return the same path/handle.
				const UE::Core::FWeakVersePath CellPath = Cell->GetWeakVersePath();
				SOL_TEST_TRUE(ClassIt->GetWeakVersePath() == CellPath);
				SOL_TEST_TRUE(ClassIt->GetVersePathHandle().UEOpEquals(Cell->GetVersePathHandle()));

				const UE::VersePathRegistry::FPathHandle Handle = Cell->GetVersePathHandle();
				if (Handle.IsNull())
				{
					continue;
				}
				++NumResolved;

				// (a) The stamped path round-trips through the registry.
				SOL_TEST_TRUE(Registry.GetPath(Handle) == CellPath);

				// (b) It matches the path independently derived from the class scope, proving the stamped blob index and
				// AppendScopeName stay in sync.
				const UE::Core::FVersePath ScopePath = ClassIt->GetVersePath();
				if (SOL_TEST_TRUE(ScopePath.IsValid()))
				{
					const UE::Core::FStrongVersePath ScopeStrong{ FWideStringView(ScopePath.ToString()) };
					SOL_TEST_TRUE(CellPath == ScopeStrong.ToWeak());
				}
			}
			// If this fires, the VM test environment registered no classes, so there is nothing to resolve here and the
			// check belongs in a VM end-to-end harness (e.g. VerseTestScriptCmdVM) instead.
			SOL_TEST_TRUE(NumResolved > 0);
		});
#endif // WITH_VERSE_VM
	});

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	Describe("VClass UFunction creation for inherited methods", [this]() {
		const auto FindTestClass = [this](const FUtf8StringView VerseName) {
			UClass* const Class = InheritedMethodUFunctionTests::FindVerseClass(VerseName);
			TestNotNull(FString::Printf(TEXT("%s has a UClass"), *FString(VerseName)), Class);
			return Class;
		};

		const auto FindTestFunction = [this, FindTestClass](const FUtf8StringView ClassName, const FUtf8StringView Method) -> UVerseFunction* {
			const UClass* const Class = FindTestClass(ClassName);
			if (Class == nullptr)
			{
				return nullptr;
			}
			UVerseFunction* const Function = InheritedMethodUFunctionTests::FindOwnFunction(Class, Method);
			TestNotNull(InheritedMethodUFunctionTests::DescribeMethod(ClassName, Method) + TEXT(" has its own UFunction"), Function);
			return Function;
		};

		It("should create a UFunction only on the class or interface that defines the method", [this, FindTestClass]() {
			using namespace InheritedMethodUFunctionTests;

			for (const FMethodResolution& Resolution : MethodResolutions)
			{
				const UClass* const Class = FindTestClass(Resolution.Class);
				if (Class == nullptr)
				{
					continue;
				}

				const FString What = DescribeMethod(Resolution.Class, Resolution.Method);
				const UVerseFunction* const Function = FindOwnFunction(Class, Resolution.Method);
				if (Resolution.Definer.Equals(Resolution.Class, ESearchCase::CaseSensitive))
				{
					TestNotNull(What + TEXT(" has its own UFunction"), Function);
				}
				else
				{
					TestNull(What + TEXT(" has no UFunction of its own"), Function);
				}
			}
		});

		It("should resolve an inherited method to the UFunction of the class or interface that defines it", [this, FindTestClass, FindTestFunction]() {
			using namespace InheritedMethodUFunctionTests;

			for (const FMethodResolution& Resolution : MethodResolutions)
			{
				if (Resolution.Definer.IsEmpty() || Resolution.Definer.Equals(Resolution.Class, ESearchCase::CaseSensitive))
				{
					continue;
				}

				const UClass* const Class = FindTestClass(Resolution.Class);
				const UVerseFunction* const DefinerFunction = FindTestFunction(Resolution.Definer, Resolution.Method);
				if (Class == nullptr || DefinerFunction == nullptr)
				{
					continue;
				}

				TestTrue(FString::Printf(TEXT("%s resolves to %s"), *DescribeMethod(Resolution.Class, Resolution.Method), *FString(Resolution.Definer)),
					Class->FindFunctionByName(DefinerFunction->GetFName()) == DefinerFunction);
			}
		});

		It("should resolve the name of an overridden method's UFunction to the override", [this, FindTestClass, FindTestFunction]() {
			using namespace InheritedMethodUFunctionTests;

			for (const FMethodOverride& Override : MethodOverrides)
			{
				const UClass* const Class = FindTestClass(Override.Class);
				const UVerseFunction* const OverriderFunction = FindTestFunction(Override.Overrider, Override.Method);
				const UVerseFunction* const OverriddenFunction = FindTestFunction(Override.Overridden, Override.Method);
				if (Class == nullptr || OverriderFunction == nullptr || OverriddenFunction == nullptr)
				{
					continue;
				}

				TestTrue(FString::Printf(TEXT("%s calls a different method than %s"), *DescribeMethod(Override.Overrider, Override.Method), *DescribeMethod(Override.Overridden, Override.Method)),
					OverriderFunction->Callee.Get() != OverriddenFunction->Callee.Get());
				TestTrue(FString::Printf(TEXT("%s resolves the name of %s to %s"), *FString(Override.Class), *DescribeMethod(Override.Overridden, Override.Method), *FString(Override.Overrider)),
					Class->FindFunctionByName(OverriddenFunction->GetFName()) == OverriderFunction);
			}
		});
	});
#endif // WITH_VERSE_VM

	Describe("Instantiating script objects in native code", [this]() {
		It("should initialize said object with the expected member value", [this]() {
			SOL_TEST_EQUAL(ScriptUnitTestLib->IntMember, 0xDEADBEEF);
		});
	});

	Describe("Calling script functions", [this]() {
		Describe("that return an integer value (UHT)", [this]() {
			It("should return the expected value to UE", [this]() {
				TIfNoRuntimeError<int64> RetVal = ScriptUnitTestLib->Return42Test(EXEC_CONTEXT);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(RetVal, 42);
			});
		});

		Describe("that return an integer value (VNI)", [this]() {
			It("should return the expected value to UE", [this]() {
				TIfNoRuntimeError<int64> RetVal = ScriptUnitTestLib_vni->Return42Test(EXEC_CONTEXT);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(RetVal, 42);
			});
		});

		Describe("that return an optional int passed in (UHT)", [this]() {
			It("should return the correct result", [this]() {
				TOptional<int64> OptionalInt(42);
				TIfNoRuntimeError<TOptional<int64>> ReturnVal = ScriptUnitTestLib->OptionTest_ReturnOptionalInt(EXEC_CONTEXT, OptionalInt);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnVal, OptionalInt);
			});
		});

		Describe("that return an optional int passed in (VNI)", [this]() {
			It("should return the correct result", [this]() {
				TOptional<int64> OptionalInt(42);
				TIfNoRuntimeError<TOptional<int64>> ReturnVal = ScriptUnitTestLib_vni->OptionTest_ReturnOptionalInt(EXEC_CONTEXT, OptionalInt);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnVal, OptionalInt);
			});
		});

		Describe("that return an array of optional ints passed in (UHT)", [this]() {
			It("should return the correct result", [this]() {
				TArray<TOptional<int64>> ArrayOfOptionalInts{{42}, {43}, {}, {45}};
				TIfNoRuntimeError<TArray<TOptional<int64>>> ReturnVal = ScriptUnitTestLib->OptionTest_ReturnArrayOfOptionalInts(EXEC_CONTEXT, ArrayOfOptionalInts);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnVal, ArrayOfOptionalInts);
			});
		});

		Describe("that return an array of optional ints passed in (VNI)", [this]() {
			It("should return the correct result", [this]() {
				TArray<TOptional<int64>> ArrayOfOptionalInts{{42}, {43}, {}, {45}};
				TIfNoRuntimeError<TArray<TOptional<int64>>> ReturnVal = ScriptUnitTestLib_vni->OptionTest_ReturnArrayOfOptionalInts(EXEC_CONTEXT, ArrayOfOptionalInts);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnVal, ArrayOfOptionalInts);
			});
		});

		Describe("that return a boolean value (UHT)", [this]() {
			It("should return the expected value to UE", [this]() {
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ScriptUnitTestLib->BoolTest_AlwaysFalse(EXEC_CONTEXT), false);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ScriptUnitTestLib->BoolTest_AlwaysTrue(EXEC_CONTEXT), true);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ScriptUnitTestLib->BoolTest_ReturnParam(EXEC_CONTEXT, false), false);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ScriptUnitTestLib->BoolTest_ReturnParam(EXEC_CONTEXT, true), true);
			});
		});

		Describe("that return a boolean value (VNI)", [this]() {
			It("should return the expected value to UE", [this]() {
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ScriptUnitTestLib_vni->BoolTest_AlwaysFalse(EXEC_CONTEXT), false);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ScriptUnitTestLib_vni->BoolTest_AlwaysTrue(EXEC_CONTEXT), true);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ScriptUnitTestLib_vni->BoolTest_ReturnParam(EXEC_CONTEXT, false), false);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ScriptUnitTestLib_vni->BoolTest_ReturnParam(EXEC_CONTEXT, true), true);
			});
		});

		Describe("that use ASCII string literals (UHT)", [this]() {
			It("should return the correct result", [this]() {
				TIfNoRuntimeError<verse::string> ReturnVal = ScriptUnitTestLib->StringTest_AlwaysArmadillo(EXEC_CONTEXT, "Gnu");
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnVal, "Armadillo");
			});
		});

		Describe("that use ASCII string literals (VNI)", [this]() {
			It("should return the correct result", [this]() {
				TIfNoRuntimeError<verse::string> ReturnVal = ScriptUnitTestLib_vni->StringTest_AlwaysArmadillo(EXEC_CONTEXT, "Gnu");
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnVal, "Armadillo");
			});
		});

		Describe("that return a string passed in (UHT)", [this]() {
			It("should return the correct result", [this]() {
				TIfNoRuntimeError<verse::string> ReturnVal = ScriptUnitTestLib->StringTest_ReturnParam(EXEC_CONTEXT, "Dodo");
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnVal, "Dodo");
			});
		});

		Describe("that return a string passed in (VNI)", [this]() {
			It("should return the correct result", [this]() {
				TIfNoRuntimeError<verse::string> ReturnVal = ScriptUnitTestLib_vni->StringTest_ReturnParam(EXEC_CONTEXT, "Dodo");
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnVal, "Dodo");
			});
		});

		Describe("that return a character passed in (UHT)", [this]() {
			It("should return the correct result", [this]() {
				TIfNoRuntimeError<verse::char8> ReturnVal = ScriptUnitTestLib->CharTest_ReturnParam(EXEC_CONTEXT, UTF8CHAR('A'));
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnVal, UTF8CHAR('A'));
			});
		});

		Describe("that return a character passed in (VNI)", [this]() {
			It("should return the correct result", [this]() {
				TIfNoRuntimeError<verse::char8> ReturnVal = ScriptUnitTestLib_vni->CharTest_ReturnParam(EXEC_CONTEXT, UTF8CHAR('A'));
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnVal, UTF8CHAR('A'));
			});
		});

		Describe("that invoke a native method (UHT)", [this]() {
			BeforeEach([this]() {
				verse::native_unit_test_lib::bSwapExecuted = false;
				verse::native_unit_test_lib::SwapRegister = 0xCAFEBABE;
			});

			It("should execute the native method", [this]() {
				ScriptUnitTestLib->Call_SwapValue(EXEC_CONTEXT);
				const bool bNativeFuncExecuted = verse::native_unit_test_lib::bSwapExecuted;
				SOL_TEST_TRUE(bNativeFuncExecuted);
			});

			It("should pass the native method the correct param value", [this]() {
				ScriptUnitTestLib->Call_SwapValue(EXEC_CONTEXT);
				const int64 PassedParamValue = verse::native_unit_test_lib::SwapRegister;
				SOL_TEST_EQUAL(PassedParamValue, 1337);
			});

			It("should return the expected value from native to script", [this]() {
				const TIfNoRuntimeError<int64> ScriptReturnVal = ScriptUnitTestLib->Call_SwapValue(EXEC_CONTEXT);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ScriptReturnVal, 0xCAFEBABE);
			});

			AfterEach([this]() {
				verse::native_unit_test_lib::bSwapExecuted = false;
			});
		});

		Describe("that invoke a native method (VNI)", [this]() {
			BeforeEach([this]() {
				verse::native_unit_test_lib_vni::bSwapExecuted = false;
				verse::native_unit_test_lib_vni::SwapRegister = 0xCAFEBABE;
			});

			It("should execute the native method", [this]() {
				ScriptUnitTestLib_vni->Call_SwapValue(EXEC_CONTEXT);
				const bool bNativeFuncExecuted = verse::native_unit_test_lib_vni::bSwapExecuted;
				SOL_TEST_TRUE(bNativeFuncExecuted);
			});

			It("should pass the native method the correct param value", [this]() {
				ScriptUnitTestLib_vni->Call_SwapValue(EXEC_CONTEXT);
				const int64 PassedParamValue = verse::native_unit_test_lib_vni::SwapRegister;
				SOL_TEST_EQUAL(PassedParamValue, 1337);
			});

			It("should return the expected value from native to script", [this]() {
				const TIfNoRuntimeError<int64> ScriptReturnVal = ScriptUnitTestLib_vni->Call_SwapValue(EXEC_CONTEXT);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ScriptReturnVal, 0xCAFEBABE);
			});

			AfterEach([this]() {
				verse::native_unit_test_lib_vni::bSwapExecuted = false;
			});
		});

		Describe("that hardcode a function call test (UHT)", [this]() {
			BeforeEach([this]() {
				verse::native_unit_test_lib::bSwapExecuted = false;
				verse::native_unit_test_lib::SwapRegister = 0xDEADBEEF;
			});

			It("should successfully execute and call testFunction_NoReturn", [this]() {
				ScriptUnitTestLib->Call_NoReturnTest(EXEC_CONTEXT);
				const bool bTestFunctionNoReturnExecuted = verse::native_unit_test_lib::bSwapExecuted;
				SOL_TEST_TRUE(bTestFunctionNoReturnExecuted);
				SOL_TEST_EQUAL(verse::native_unit_test_lib::SwapRegister, 4711);
			});
		});

		Describe("that hardcode a function call test (VNI)", [this]() {
			BeforeEach([this]() {
				verse::native_unit_test_lib_vni::bSwapExecuted = false;
				verse::native_unit_test_lib_vni::SwapRegister = 0xDEADBEEF;
			});

			It("should successfully execute and call testFunction_NoReturn", [this]() {
				ScriptUnitTestLib_vni->Call_NoReturnTest(EXEC_CONTEXT);
				const bool bTestFunctionNoReturnExecuted = verse::native_unit_test_lib_vni::bSwapExecuted;
				SOL_TEST_TRUE(bTestFunctionNoReturnExecuted);
				SOL_TEST_EQUAL(verse::native_unit_test_lib_vni::SwapRegister, 4711);
			});
		});

		Describe("that test passing an enum into a function and returning an enum back (UHT)", [this]() {
			It("should ignore enum passed in and return enumerator 'Kris'", [this]() {
				TIfNoRuntimeError<ESolarisTestEnum> RetVal = ScriptUnitTestLib->EnumTest_ReturnKris(EXEC_CONTEXT, ESolarisTestEnum::Stanislaw);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(RetVal, ESolarisTestEnum::Kris);
			});
		});

		Describe("that test passing an enum into a function and returning an enum back (VNI)", [this]() {
			It("should ignore enum passed in and return enumerator 'Kris'", [this]() {
				TIfNoRuntimeError<ESolarisTestEnum_vni> RetVal = ScriptUnitTestLib_vni->EnumTest_ReturnKris(EXEC_CONTEXT, ESolarisTestEnum_vni::Stanislaw);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(RetVal, ESolarisTestEnum_vni::Kris);
			});
		});

		Describe("that test passing an enum into a function, swapping it with an enum in an object and returning an enum back (UHT)", [this]() {
			It("should work as expected", [this]() {
				verse::my_enum_class* Obj = NewObject<verse::my_enum_class>(GetTransientPackage());
				Obj->E = ESolarisTestEnum::Kelvin;
				TIfNoRuntimeError<ESolarisTestEnum> RetVal = ScriptUnitTestLib->EnumTest_SwapEnum(EXEC_CONTEXT, ESolarisTestEnum::Lem, Obj);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(RetVal, ESolarisTestEnum::Kelvin);
				SOL_TEST_EQUAL(Obj->E.Get(), ESolarisTestEnum::Lem);
			});
		});

		Describe("that test passing an enum into a function, swapping it with an enum in an object and returning an enum back (VNI)", [this]() {
			It("should work as expected", [this]() {
				verse::my_enum_class_vni* Obj = NewObject<verse::my_enum_class_vni>(GetTransientPackage());
				Obj->E = ESolarisTestEnum_vni::Kelvin;
				TIfNoRuntimeError<ESolarisTestEnum_vni> RetVal = ScriptUnitTestLib_vni->EnumTest_SwapEnum(EXEC_CONTEXT, ESolarisTestEnum_vni::Lem, Obj);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(RetVal, ESolarisTestEnum_vni::Kelvin);
				SOL_TEST_EQUAL(Obj->E.Get(), ESolarisTestEnum_vni::Lem);
			});
		});

		Describe("a native enum", [this] {
			It("should have a UEnum without being used by a property", [this] {
				SOL_TEST_NOT_NULL(StaticEnum<Esolaris_unused_enum>());
			});
		});

		Describe("that test passing a UObject into a function and returning it back (UHT)", [this]() {
			It("should return the actor class passed in", [this]() {
				TNonNullPtr<verse::my_class> PassedObject = &*TestMyClass;
				TIfNoRuntimeError<TNonNullPtr<verse::my_class>> ReturnedObject = ScriptUnitTestLib->ObjectTest_ReturnObject(EXEC_CONTEXT, PassedObject);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnedObject, PassedObject);
			});
		});

		Describe("that test passing a UObject into a function and returning it back (VNI)", [this]() {
			It("should return the actor class passed in", [this]() {
				TNonNullPtr<verse::my_class> PassedObject = &*TestMyClass;
				TIfNoRuntimeError<TNonNullPtr<verse::my_class>> ReturnedObject = ScriptUnitTestLib_vni->ObjectTest_ReturnObject(EXEC_CONTEXT, PassedObject);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnedObject, PassedObject);
			});
		});

		// Option object arguments and returns.
		Describe("that test passing a UObject into a function and returning it back as an option (UHT)", [this]() {
			It("should return the actor class passed in", [this]() {
				TNonNullPtr<verse::my_class> PassedObject = &*TestMyClass;
				TIfNoRuntimeError<TOptional<TNonNullPtr<verse::my_class>>> ReturnedObject = ScriptUnitTestLib->ObjectTest_ReturnOptionObject(EXEC_CONTEXT, PassedObject);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnedObject, PassedObject);
			});
		});

		// Option object arguments and returns.
		Describe("that test passing a UObject into a function and returning it back as an option (VNI)", [this]() {
			It("should return the actor class passed in", [this]() {
				TNonNullPtr<verse::my_class> PassedObject = &*TestMyClass;
				TIfNoRuntimeError<TOptional<TNonNullPtr<verse::my_class>>> ReturnedObject = ScriptUnitTestLib_vni->ObjectTest_ReturnOptionObject(EXEC_CONTEXT, PassedObject);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnedObject, PassedObject);
			});
		});

		Describe("that test passing an option UObject into a function and returning it (UHT)", [this]() {
			It("should return the actor class passed in", [this]() {
				TNonNullPtr<verse::my_class> PassedObject = &*TestMyClass;
				TIfNoRuntimeError<TOptional<TNonNullPtr<verse::my_class>>> ReturnedObject = ScriptUnitTestLib->ObjectTest_OptionObjectArg(EXEC_CONTEXT, PassedObject);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnedObject, PassedObject);
			});
		});

		Describe("that test passing an option UObject into a function and returning it (VNI)", [this]() {
			It("should return the actor class passed in", [this]() {
				TNonNullPtr<verse::my_class> PassedObject = &*TestMyClass;
				TIfNoRuntimeError<TOptional<TNonNullPtr<verse::my_class>>> ReturnedObject = ScriptUnitTestLib_vni->ObjectTest_OptionObjectArg(EXEC_CONTEXT, PassedObject);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnedObject, PassedObject);
			});
		});

		Describe("that test archetype instantiation (UHT)", [this]() {
			It("should initialize member fields to the values set", [this]() {
				verse::string PassthroughVal = "I Am the Very Model of a Modern Major-General";
				TIfNoRuntimeError<verse::string> ReturnedValue = ScriptUnitTestLib->ObjectTest_ArchetypeInstantiation(EXEC_CONTEXT, PassthroughVal);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnedValue, PassthroughVal);
			});
		});

		Describe("that test archetype instantiation (VNI)", [this]() {
			It("should initialize member fields to the values set", [this]() {
				verse::string PassthroughVal = "I Am the Very Model of a Modern Major-General";
				TIfNoRuntimeError<verse::string> ReturnedValue = ScriptUnitTestLib_vni->ObjectTest_ArchetypeInstantiation(EXEC_CONTEXT, PassthroughVal);
				SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ReturnedValue, PassthroughVal);
			});
		});

		Describe("that test passing a UClass into a function and returning it back (UHT)", [this]() {
			It("should return the class passed in", [this]() {
				UClass* PassedClass = verse::script_unit_test_lib::StaticClass();
				TIfNoRuntimeError<verse::type> ReturnedClass = ScriptUnitTestLib->ClassTest_ReturnClass(EXEC_CONTEXT, PassedClass);
				SOL_TEST_TRUE(ReturnedClass.IsSet());
				if (ReturnedClass.IsSet())
				{
					SOL_TEST_EQUAL(ReturnedClass->AsUEClassNullableUnsafeDoNotUse(), PassedClass);
				}
			});
		});

		Describe("that test passing a UClass into a function and returning it back (VNI)", [this]() {
			It("should return the class passed in", [this]() {
				UClass* PassedClass = verse::script_unit_test_lib::StaticClass();
				TIfNoRuntimeError<verse::type> ReturnedClass = ScriptUnitTestLib_vni->ClassTest_ReturnClass(EXEC_CONTEXT, PassedClass);
				SOL_TEST_TRUE(ReturnedClass.IsSet());
				if (ReturnedClass.IsSet())
				{
					SOL_TEST_EQUAL(ReturnedClass->AsUEClassNullableUnsafeDoNotUse(), PassedClass);
				}
			});
		});

		Describe("that test passing a UClass into a function and returning the same class (UHT)", [this]() {
			It("should return the Actor class", [this]() {
				UClass* PassedClass = verse::script_unit_test_lib::StaticClass();
				TIfNoRuntimeError<verse::type> ReturnedClass = ScriptUnitTestLib->ClassTest_ReturnMyClass(EXEC_CONTEXT, PassedClass);
				SOL_TEST_TRUE(ReturnedClass.IsSet());
				if (ReturnedClass.IsSet())
				{
					SOL_TEST_EQUAL(ReturnedClass->AsUEClassNullableUnsafeDoNotUse(), verse::my_class::StaticClass());
				}
			});
		});

		Describe("that test passing a UClass into a function and returning the same class (VNI)", [this]() {
			It("should return the Actor class", [this]() {
				UClass* PassedClass = verse::script_unit_test_lib::StaticClass();
				TIfNoRuntimeError<verse::type> ReturnedClass = ScriptUnitTestLib_vni->ClassTest_ReturnMyClass(EXEC_CONTEXT, PassedClass);
				SOL_TEST_TRUE(ReturnedClass.IsSet());
				if (ReturnedClass.IsSet())
				{
					SOL_TEST_EQUAL(ReturnedClass->AsUEClassNullableUnsafeDoNotUse(), verse::my_class::StaticClass());
				}
			});
		});

		Describe("that test passing a TSubclassOf into a function and returning it back (UHT)", [this]() {
			It("should return SelfClass", [this]() {
				{
					TIfNoRuntimeError<verse::subtype<verse::script_unit_test_lib>> Result = ScriptUnitTestLib->ClassTest_Identity(EXEC_CONTEXT, verse::script_unit_test_lib::StaticClass());
					SOL_TEST_TRUE(Result.IsSet());
					if (Result.IsSet())
					{
						SOL_TEST_EQUAL(Result->AsUEClassNullableUnsafeDoNotUse(), verse::script_unit_test_lib::StaticClass());
					}
				}

				{
					TIfNoRuntimeError<verse::castable_subtype<verse::script_unit_test_lib>> Result = ScriptUnitTestLib->ClassTest_Identity_Castable(EXEC_CONTEXT, verse::script_unit_test_lib::StaticClass());
					SOL_TEST_TRUE(Result.IsSet());
					if (Result.IsSet())
					{
						SOL_TEST_EQUAL(Result->AsUEClassNullableUnsafeDoNotUse(), verse::script_unit_test_lib::StaticClass());
					}
				}

				{
					TIfNoRuntimeError<verse::castable_concrete_subtype<verse::script_unit_test_lib>> Result = ScriptUnitTestLib->ClassTest_Identity_Castable_Concrete(EXEC_CONTEXT, verse::script_unit_test_lib::StaticClass());
					SOL_TEST_TRUE(Result.IsSet());
					if (Result.IsSet())
					{
						SOL_TEST_EQUAL(Result->AsUEClassNullableUnsafeDoNotUse(), verse::script_unit_test_lib::StaticClass());
					}
				}
			});
		});

		Describe("that test passing a TSubclassOf into a function and returning it back (VNI)", [this]() {
			It("should return SelfClass", [this]() {
				{
					TIfNoRuntimeError<verse::subtype<verse::script_unit_test_lib_vni>> Result = ScriptUnitTestLib_vni->ClassTest_Identity(EXEC_CONTEXT, verse::script_unit_test_lib_vni::StaticClass());
					SOL_TEST_TRUE(Result.IsSet());
					if (Result.IsSet())
					{
						SOL_TEST_EQUAL(Result->AsUEClassNullableUnsafeDoNotUse(), verse::script_unit_test_lib_vni::StaticClass());
					}
				}

				{
					TIfNoRuntimeError<verse::castable_subtype<verse::script_unit_test_lib_vni>> Result = ScriptUnitTestLib_vni->ClassTest_Identity_Castable(EXEC_CONTEXT, verse::script_unit_test_lib_vni::StaticClass());
					SOL_TEST_TRUE(Result.IsSet());
					if (Result.IsSet())
					{
						SOL_TEST_EQUAL(Result->AsUEClassNullableUnsafeDoNotUse(), verse::script_unit_test_lib_vni::StaticClass());
					}
				}

				{
					TIfNoRuntimeError<verse::castable_concrete_subtype<verse::script_unit_test_lib_vni>> Result = ScriptUnitTestLib_vni->ClassTest_Identity_Castable_Concrete(EXEC_CONTEXT, verse::script_unit_test_lib_vni::StaticClass());
					SOL_TEST_TRUE(Result.IsSet());
					if (Result.IsSet())
					{
						SOL_TEST_EQUAL(Result->AsUEClassNullableUnsafeDoNotUse(), verse::script_unit_test_lib_vni::StaticClass());
					}
				}
			});
		});

		Describe("that test passing a type into a function, swapping it with a type in an object and returning a type back (UHT)", [this]() {
			It("should work as expected", [this]() {
				verse::my_type_class* Obj = NewObject<verse::my_type_class>(GetTransientPackage());
				Obj->c = verse::script_unit_test_lib::StaticClass();
				Obj->d = verse::my_enum_class::StaticClass();

				TIfNoRuntimeError<verse::subtype<verse::script_unit_test_lib>> RetVal1 = ScriptUnitTestLib->ClassTest_Swap1(EXEC_CONTEXT, verse::script_unit_test_lib2::StaticClass(), Obj);
				SOL_TEST_TRUE(RetVal1.IsSet());
				if (RetVal1.IsSet())
				{
					SOL_TEST_EQUAL(RetVal1->AsUEClassNullableUnsafeDoNotUse(), verse::script_unit_test_lib::StaticClass());
				}
				SOL_TEST_EQUAL(Obj->c.Get().AsUEClassNullableUnsafeDoNotUse(), verse::script_unit_test_lib2::StaticClass());

				TIfNoRuntimeError<verse::type> RetVal2 = ScriptUnitTestLib->ClassTest_Swap2(EXEC_CONTEXT, verse::my_type_class::StaticClass(), Obj);
				SOL_TEST_TRUE(RetVal2.IsSet());
				if (RetVal2.IsSet())
				{
					SOL_TEST_EQUAL(RetVal2->AsUEClassNullableUnsafeDoNotUse(), verse::my_enum_class::StaticClass());
				}
				SOL_TEST_EQUAL(Obj->d.Get().AsUEClassNullableUnsafeDoNotUse(), verse::my_type_class::StaticClass());

				// Also test the returning of imported classes
				Obj->d = verse::my_imported_class::StaticClass();
				TIfNoRuntimeError<verse::type> RetVal3 = ScriptUnitTestLib->ClassTest_Swap2(EXEC_CONTEXT, verse::my_type_class::StaticClass(), Obj);
				SOL_TEST_TRUE(RetVal3.IsSet());
				if (RetVal3.IsSet())
				{
					SOL_TEST_EQUAL(RetVal3->AsUEClassNullableUnsafeDoNotUse(), verse::my_imported_class::StaticClass());
				}
				SOL_TEST_EQUAL(Obj->d.Get().AsUEClassNullableUnsafeDoNotUse(), verse::my_type_class::StaticClass());
			});
		});

		Describe("that test passing a type into a function, swapping it with a type in an object and returning a type back (VNI)", [this]() {
			It("should work as expected", [this]() {
				verse::my_type_class_vni_alt_name* Obj = NewObject<verse::my_type_class_vni_alt_name>(GetTransientPackage());
				Obj->c = verse::script_unit_test_lib_vni::StaticClass();
				Obj->d = verse::my_enum_class_vni::StaticClass();

				TIfNoRuntimeError<verse::subtype<verse::script_unit_test_lib_vni>> RetVal1 = ScriptUnitTestLib_vni->ClassTest_Swap1(EXEC_CONTEXT, verse::script_unit_test_lib2_vni::StaticClass(), Obj);
				SOL_TEST_TRUE(RetVal1.IsSet());
				if (RetVal1.IsSet())
				{
					SOL_TEST_EQUAL(RetVal1->AsUEClassNullableUnsafeDoNotUse(), verse::script_unit_test_lib_vni::StaticClass());
				}
				SOL_TEST_EQUAL(Obj->c.Get().AsUEClassNullableUnsafeDoNotUse(), verse::script_unit_test_lib2_vni::StaticClass());

				TIfNoRuntimeError<verse::type> RetVal2 = ScriptUnitTestLib_vni->ClassTest_Swap2(EXEC_CONTEXT, verse::my_type_class_vni_alt_name::StaticClass(), Obj);
				SOL_TEST_TRUE(RetVal2.IsSet());
				if (RetVal2.IsSet())
				{
					SOL_TEST_EQUAL(RetVal2->AsUEClassNullableUnsafeDoNotUse(), verse::my_enum_class_vni::StaticClass());
				}
				SOL_TEST_EQUAL(Obj->d.Get().AsUEClassNullableUnsafeDoNotUse(), verse::my_type_class_vni_alt_name::StaticClass());

				// Also test the returning of imported classes
				Obj->d = verse::my_imported_class::StaticClass();
				TIfNoRuntimeError<verse::type> RetVal3 = ScriptUnitTestLib_vni->ClassTest_Swap2(EXEC_CONTEXT, verse::my_type_class_vni_alt_name::StaticClass(), Obj);
				SOL_TEST_TRUE(RetVal3.IsSet());
				if (RetVal3.IsSet())
				{
					SOL_TEST_EQUAL(RetVal3->AsUEClassNullableUnsafeDoNotUse(), verse::my_imported_class::StaticClass());
				}
				SOL_TEST_EQUAL(Obj->d.Get().AsUEClassNullableUnsafeDoNotUse(), verse::my_type_class_vni_alt_name::StaticClass());
			});
		});

		Describe("that test calling a native function that fails or returns an integer (UHT)", [this]() {
			It("should fail as expected", [this]() {
				TIfNoRuntimeError<TOptional<int64>> ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib->divide(EXEC_CONTEXT, DecidesContext, 1, 0); });
				// A decides failure is reported as inner-unset (BPVM) or as an aborted transaction /
				// outer-unset (VerseVM); either way it must not produce a value.
				SOL_TEST_TRUE(!(ReturnedValue.IsSet() && ReturnedValue.GetValue().IsSet()));
			});

			It("should return the expected integer", [this]() {
				TIfNoRuntimeError<TOptional<int64>> ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib->divide(EXEC_CONTEXT, DecidesContext, 6, 3); });
				SOL_TEST_TRUE(ReturnedValue.IsSet());
				if (ReturnedValue.IsSet())
				{
					TOptional<int64> UnwrappedResult = ReturnedValue.IsSet();
					SOL_TEST_TRUE(UnwrappedResult.IsSet());
					if (UnwrappedResult.IsSet())
					{
						SOL_TEST_EQUAL(2, ReturnedValue.GetValue());
					}
				}
			});
		});

		Describe("that test calling a native function that fails or returns an integer (VNI)", [this]() {
			It("should fail as expected", [this]() {
				TIfNoRuntimeError<TOptional<int64>> ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib_vni->divide(EXEC_CONTEXT, DecidesContext, 1, 0); });
				// A decides failure is reported as inner-unset (BPVM) or as an aborted transaction /
				// outer-unset (VerseVM); either way it must not produce a value.
				SOL_TEST_TRUE(!(ReturnedValue.IsSet() && ReturnedValue.GetValue().IsSet()));
			});

			It("should return the expected integer", [this]() {
				TIfNoRuntimeError<TOptional<int64>> ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib_vni->divide(EXEC_CONTEXT, DecidesContext, 6, 3); });
				SOL_TEST_TRUE(ReturnedValue.IsSet());
				if (ReturnedValue.IsSet())
				{
					TOptional<int64> UnwrappedResult = ReturnedValue.IsSet();
					SOL_TEST_TRUE(UnwrappedResult.IsSet());
					if (UnwrappedResult.IsSet())
					{
						SOL_TEST_EQUAL(2, ReturnedValue.GetValue());
					}
				}
			});
		});

		Describe("that test calling a native function that fails or returns void (UHT)", [this]() {
			It("should fail as expected", [this]() {
				TIfNoRuntimeError<TOptional<EVerseTrue>> ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib->fail_if_negative(EXEC_CONTEXT, DecidesContext, -3); });
				// A decides failure is reported as inner-unset (BPVM) or as an aborted transaction /
				// outer-unset (VerseVM); either way it must not produce a value.
				SOL_TEST_TRUE(!(ReturnedValue.IsSet() && ReturnedValue.GetValue().IsSet()));

				ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib->fail_if_negative(EXEC_CONTEXT, DecidesContext, -2); });
				// A decides failure is reported as inner-unset (BPVM) or as an aborted transaction /
				// outer-unset (VerseVM); either way it must not produce a value.
				SOL_TEST_TRUE(!(ReturnedValue.IsSet() && ReturnedValue.GetValue().IsSet()));

				ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib->fail_if_negative(EXEC_CONTEXT, DecidesContext, -1); });
				// A decides failure is reported as inner-unset (BPVM) or as an aborted transaction /
				// outer-unset (VerseVM); either way it must not produce a value.
				SOL_TEST_TRUE(!(ReturnedValue.IsSet() && ReturnedValue.GetValue().IsSet()));
			});

			It("should return void as expected", [this]() {
				TIfNoRuntimeError<TOptional<EVerseTrue>> ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib->fail_if_negative(EXEC_CONTEXT, DecidesContext, 0); });
				SOL_TEST_TRUE(ReturnedValue.IsSet());
				if (ReturnedValue.IsSet())
				{
					TOptional<EVerseTrue> UnwrappedResult = ReturnedValue.GetValue();
					SOL_TEST_TRUE(UnwrappedResult.IsSet());
				}

				ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib->fail_if_negative(EXEC_CONTEXT, DecidesContext, 1); });
				SOL_TEST_TRUE(ReturnedValue.IsSet());
				if (ReturnedValue.IsSet())
				{
					TOptional<EVerseTrue> UnwrappedResult = ReturnedValue.GetValue();
					SOL_TEST_TRUE(UnwrappedResult.IsSet());
				}

				ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib->fail_if_negative(EXEC_CONTEXT, DecidesContext, 2); });
				SOL_TEST_TRUE(ReturnedValue.IsSet());
				if (ReturnedValue.IsSet())
				{
					TOptional<EVerseTrue> UnwrappedResult = ReturnedValue.GetValue();
					SOL_TEST_TRUE(UnwrappedResult.IsSet());
				}
			});
		});

		Describe("that test calling a native function that fails or returns void (VNI)", [this]() {
			It("should fail as expected", [this]() {
				TIfNoRuntimeError<TOptional<EVerseTrue>> ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib_vni->fail_if_negative(EXEC_CONTEXT, DecidesContext, -3); });
				// A decides failure is reported as inner-unset (BPVM) or as an aborted transaction /
				// outer-unset (VerseVM); either way it must not produce a value.
				SOL_TEST_TRUE(!(ReturnedValue.IsSet() && ReturnedValue.GetValue().IsSet()));

				ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib_vni->fail_if_negative(EXEC_CONTEXT, DecidesContext, -2); });
				// A decides failure is reported as inner-unset (BPVM) or as an aborted transaction /
				// outer-unset (VerseVM); either way it must not produce a value.
				SOL_TEST_TRUE(!(ReturnedValue.IsSet() && ReturnedValue.GetValue().IsSet()));

				ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib_vni->fail_if_negative(EXEC_CONTEXT, DecidesContext, -1); });
				// A decides failure is reported as inner-unset (BPVM) or as an aborted transaction /
				// outer-unset (VerseVM); either way it must not produce a value.
				SOL_TEST_TRUE(!(ReturnedValue.IsSet() && ReturnedValue.GetValue().IsSet()));
			});

			It("should return void as expected", [this]() {
				TIfNoRuntimeError<TOptional<EVerseTrue>> ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib_vni->fail_if_negative(EXEC_CONTEXT, DecidesContext, 0); });
				SOL_TEST_TRUE(ReturnedValue.IsSet());
				if (ReturnedValue.IsSet())
				{
					TOptional<EVerseTrue> UnwrappedResult = ReturnedValue.GetValue();
					SOL_TEST_TRUE(UnwrappedResult.IsSet());
				}

				ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib_vni->fail_if_negative(EXEC_CONTEXT, DecidesContext, 1); });
				SOL_TEST_TRUE(ReturnedValue.IsSet());
				if (ReturnedValue.IsSet())
				{
					TOptional<EVerseTrue> UnwrappedResult = ReturnedValue.GetValue();
					SOL_TEST_TRUE(UnwrappedResult.IsSet());
				}

				ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib_vni->fail_if_negative(EXEC_CONTEXT, DecidesContext, 2); });
				SOL_TEST_TRUE(ReturnedValue.IsSet());
				if (ReturnedValue.IsSet())
				{
					TOptional<EVerseTrue> UnwrappedResult = ReturnedValue.GetValue();
					SOL_TEST_TRUE(UnwrappedResult.IsSet());
				}
			});
		});

		Describe("decides function that returns an array (UHT)", [this]() {
			It("returns a value when it succeeds", [this]() {
				TIfNoRuntimeError<TOptional<EVerseTrue>> ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib->TestTryGetArray(EXEC_CONTEXT, DecidesContext); });
				SOL_TEST_TRUE(ReturnedValue.IsSet());
				if (ReturnedValue.IsSet())
				{
					TOptional<EVerseTrue> UnwrappedResult = ReturnedValue.GetValue();
					SOL_TEST_TRUE(UnwrappedResult.IsSet());
				}
			});
		});

		Describe("decides function that returns an array (VNI)", [this]() {
			It("returns a value when it succeeds", [this]() {
				TIfNoRuntimeError<TOptional<EVerseTrue>> ReturnedValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib_vni->TestTryGetArray(EXEC_CONTEXT, DecidesContext); });
				SOL_TEST_TRUE(ReturnedValue.IsSet());
				if (ReturnedValue.IsSet())
				{
					TOptional<EVerseTrue> UnwrappedResult = ReturnedValue.GetValue();
					SOL_TEST_TRUE(UnwrappedResult.IsSet());
				}
			});
		});

		Describe("native decides function with optional FDecidesContext parameter (UHT)", [this]() {
			It("forwards FDecidesContext on success and rolls back on failure", [this]() {
				TIfNoRuntimeError<int64> SuccessResult = ScriptUnitTestLib->TestNativeDecidesWithContext(EXEC_CONTEXT, 7);
				SOL_TEST_TRUE(SuccessResult.IsSet());
				SOL_TEST_EQUAL(SuccessResult.GetValue(), 1007);

				TIfNoRuntimeError<int64> FailResult = ScriptUnitTestLib->TestNativeDecidesWithContext(EXEC_CONTEXT, -1);
				SOL_TEST_TRUE(FailResult.IsSet());
				SOL_TEST_EQUAL(FailResult.GetValue(), 0);

				TIfNoRuntimeError<TOptional<int64>> NoParamsResult = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib->TestNativeDecidesWithContextNoParams(EXEC_CONTEXT, DecidesContext); });
				SOL_TEST_TRUE(NoParamsResult.IsSet());
				SOL_TEST_TRUE(NoParamsResult.GetValue().IsSet());
				SOL_TEST_EQUAL(NoParamsResult.GetValue().GetValue(), 21);
			});
		});

		Describe("native decides function with optional FDecidesContext parameter (VNI)", [this]() {
			It("forwards FDecidesContext on success and rolls back on failure", [this]() {
				TIfNoRuntimeError<int64> SuccessResult = ScriptUnitTestLib_vni->TestNativeDecidesWithContext(EXEC_CONTEXT, 7);
				SOL_TEST_TRUE(SuccessResult.IsSet());
				SOL_TEST_EQUAL(SuccessResult.GetValue(), 1007);

				TIfNoRuntimeError<int64> FailResult = ScriptUnitTestLib_vni->TestNativeDecidesWithContext(EXEC_CONTEXT, -1);
				SOL_TEST_TRUE(FailResult.IsSet());
				SOL_TEST_EQUAL(FailResult.GetValue(), 0);

				TIfNoRuntimeError<TOptional<int64>> NoParamsResult = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib_vni->TestNativeDecidesWithContextNoParams(EXEC_CONTEXT, DecidesContext); });
				SOL_TEST_TRUE(NoParamsResult.IsSet());
				SOL_TEST_TRUE(NoParamsResult.GetValue().IsSet());
				SOL_TEST_EQUAL(NoParamsResult.GetValue().GetValue(), 21);
			});
		});

		Describe("that test calling a native function that fails or returns an object (UHT)", [this]() {
			BeforeEach([this]() {
				TestInheritanceObj_Child = NewObject<verse::test_inheritance_object_child>(GetTransientPackage());
				TestInheritanceObj = NewObject<verse::test_inheritance_object>(GetTransientPackage());
				TestInheritanceObj->outer.Init(TOptional<TNonNullPtr<verse::test_inheritance_object>>{&*TestInheritanceObj_Child}, TestInheritanceObj);
			});

			It("should fail when passed null", [this]() {
				TIfNoRuntimeError<TOptional<TNonNullPtr<verse::test_inheritance_object>>> ReturnedObject = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib->get_outer_or_fail(EXEC_CONTEXT, DecidesContext, {}); });
				// A decides failure is reported as inner-unset (BPVM) or as an aborted transaction /
				// outer-unset (VerseVM); either way it must not produce a value.
				SOL_TEST_TRUE(!(ReturnedObject.IsSet() && ReturnedObject.GetValue().IsSet()));
			});

			It("should return the correct result", [this]() {
				TIfNoRuntimeError<TOptional<TNonNullPtr<verse::test_inheritance_object>>> WrappedReturnedObject = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib->get_outer_or_fail(EXEC_CONTEXT, DecidesContext, {&*TestInheritanceObj}); });
				SOL_TEST_TRUE(WrappedReturnedObject.IsSet());
				if (WrappedReturnedObject.IsSet())
				{
					TOptional<TNonNullPtr<verse::test_inheritance_object>> ReturnedObject = WrappedReturnedObject.GetValue();
					SOL_TEST_TRUE(ReturnedObject.IsSet());
					if (ReturnedObject.IsSet())
					{
						SOL_TEST_EQUAL(ReturnedObject.GetValue(), TestInheritanceObj_Child);
					}
				}
			});

			AfterEach([this]() {
				if (TestInheritanceObj_Child)
				{
					TestInheritanceObj_Child->MarkAsGarbage();
					TestInheritanceObj_Child.Release();
				}

				if (TestInheritanceObj)
				{
					TestInheritanceObj->MarkAsGarbage();
					TestInheritanceObj.Release();
				}
			});
		});

		Describe("that test calling a native function that fails or returns an object (VNI)", [this]() {
			BeforeEach([this]() {
				TestInheritanceObj_Child_vni = NewObject<verse::test_inheritance_object_child_vni>(GetTransientPackage());
				TestInheritanceObj_vni = NewObject<verse::test_inheritance_object_vni>(GetTransientPackage());
				TestInheritanceObj_vni->outer.Init(TOptional<TNonNullPtr<verse::test_inheritance_object_vni>>{&*TestInheritanceObj_Child_vni}, TestInheritanceObj_vni);
			});

			It("should fail when passed null", [this]() {
				TIfNoRuntimeError<TOptional<TNonNullPtr<verse::test_inheritance_object_vni>>> ReturnedObject = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib_vni->get_outer_or_fail(EXEC_CONTEXT, DecidesContext, {}); });
				// A decides failure is reported as inner-unset (BPVM) or as an aborted transaction /
				// outer-unset (VerseVM); either way it must not produce a value.
				SOL_TEST_TRUE(!(ReturnedObject.IsSet() && ReturnedObject.GetValue().IsSet()));
			});

			It("should return the correct result", [this]() {
				TIfNoRuntimeError<TOptional<TNonNullPtr<verse::test_inheritance_object_vni>>> WrappedReturnedObject = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib_vni->get_outer_or_fail(EXEC_CONTEXT, DecidesContext, {&*TestInheritanceObj_vni}); });
				SOL_TEST_TRUE(WrappedReturnedObject.IsSet());
				if (WrappedReturnedObject.IsSet())
				{
					TOptional<TNonNullPtr<verse::test_inheritance_object_vni>> ReturnedObject = WrappedReturnedObject.GetValue();
					SOL_TEST_TRUE(ReturnedObject.IsSet());
					if (ReturnedObject.IsSet())
					{
						SOL_TEST_EQUAL(ReturnedObject.GetValue(), TestInheritanceObj_Child_vni);
					}
				}
			});

			AfterEach([this]() {
				if (TestInheritanceObj_Child_vni)
				{
					TestInheritanceObj_Child_vni->MarkAsGarbage();
					TestInheritanceObj_Child_vni.Release();
				}

				if (TestInheritanceObj_vni)
				{
					TestInheritanceObj_vni->MarkAsGarbage();
					TestInheritanceObj_vni.Release();
				}
			});
		});

		Describe("that test calling a interface method on a interface instance (UHT)", [this]() {
			BeforeEach([this]() {
				TestSubInterfaceImpl = NewObject<verse::test_sub_interface_impl>(GetTransientPackage());
			});

			Describe("from script code", [this]() {
				It("should return the correct result", [this]() {
					const TIfNoRuntimeError<int64> ScriptCallReturnValue1 = ScriptUnitTestLib->call_interface_func1(EXEC_CONTEXT, TInterfaceInstance<verse::test_interface>(TNonNullPtr<UObject>(&*TestSubInterfaceImpl)), 47);
					SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ScriptCallReturnValue1, 48);
					const TIfNoRuntimeError<double> ScriptCallReturnValue2 = ScriptUnitTestLib->call_interface_func2(EXEC_CONTEXT, TInterfaceInstance<verse::test_sub_interface>(TNonNullPtr<UObject>(&*TestSubInterfaceImpl)), 47.0f);
					SOL_TEST_VAL_WAS_RETURNED_AND_FP_EQUALS(ScriptCallReturnValue2, 49.0);
				});
			});

			Describe("from native code", [this]() {
				It("should return the correct result", [this]() {
					const TIfNoRuntimeError<int64> NativeCallReturnValue1 = TInterfaceInstance<verse::test_interface>(TNonNullPtr<UObject>(&*TestSubInterfaceImpl))->interfaceFunc1(EXEC_CONTEXT, 50);
					SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(NativeCallReturnValue1, 51);
					const TIfNoRuntimeError<double> NativeCallReturnValue2 = TInterfaceInstance<verse::test_sub_interface>(TNonNullPtr<UObject>(&*TestSubInterfaceImpl))->interfaceFunc2(EXEC_CONTEXT, 51.0f);
					SOL_TEST_VAL_WAS_RETURNED_AND_FP_EQUALS(NativeCallReturnValue2, 53.0);
				});
			});

			Describe("from native code called by script code", [this]() {
				It("should return the correct result", [this]() {
					const TIfNoRuntimeError<int64> ScriptNativeCallReturnValue1 = ScriptUnitTestLib->native_call_interface_func1(EXEC_CONTEXT, TInterfaceInstance<verse::test_interface>(TNonNullPtr<UObject>(&*TestSubInterfaceImpl)), 52);
					SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ScriptNativeCallReturnValue1, 53);
					const TIfNoRuntimeError<double> ScriptNativeCallReturnValue2 = ScriptUnitTestLib->native_call_interface_func2(EXEC_CONTEXT, TInterfaceInstance<verse::test_sub_interface>(TNonNullPtr<UObject>(&*TestSubInterfaceImpl)), 53.0);
					SOL_TEST_VAL_WAS_RETURNED_AND_FP_EQUALS(ScriptNativeCallReturnValue2, 55.0);
				});
			});

			Describe("from script code following a native upcast", [this]() {
				It("should return the correct result", [this]() {
					const TIfNoRuntimeError<TOptional<int64>> WrappedReturnValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib->upcast_call_interface_func1(EXEC_CONTEXT, DecidesContext, TInterfaceInstance<verse::test_sub_interface>(TNonNullPtr<UObject>(&*TestSubInterfaceImpl)), 53); });
					SOL_TEST_TRUE(WrappedReturnValue.IsSet());
					if (WrappedReturnValue.IsSet())
					{
						TOptional<int64> ReturnValue = WrappedReturnValue.GetValue();
						SOL_TEST_TRUE(!!ReturnValue);
						SOL_TEST_EQUAL(*ReturnValue, 54);
					}
				});
			});

			Describe("from native code called by script code following a native upcast", [this]() {
				It("should return the correct result", [this]() {
					const TIfNoRuntimeError<TOptional<int64>> WrappedReturnValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib->upcast_native_call_interface_func1(EXEC_CONTEXT, DecidesContext, TInterfaceInstance<verse::test_sub_interface>(TNonNullPtr<UObject>(&*TestSubInterfaceImpl)), 54); });
					SOL_TEST_TRUE(WrappedReturnValue.IsSet());
					if (WrappedReturnValue.IsSet())
					{
						TOptional<int64> ReturnValue = WrappedReturnValue.GetValue();
						SOL_TEST_TRUE(!!ReturnValue);
						SOL_TEST_EQUAL(*ReturnValue, 55);
					}
				});
			});

			AfterEach([this]() {
				if (TestSubInterfaceImpl)
				{
					TestSubInterfaceImpl->MarkAsGarbage();
					TestSubInterfaceImpl.Release();
				}
			});
		});

		Describe("that test calling a interface method on a interface instance (VNI)", [this]() {
			BeforeEach([this]() {
				TestSubInterfaceImpl_vni = NewObject<verse::test_sub_interface_impl_vni>(GetTransientPackage());
			});

			Describe("from script code", [this]() {
				It("should return the correct result", [this]() {
					const TIfNoRuntimeError<int64> ScriptCallReturnValue1 = ScriptUnitTestLib_vni->call_interface_func1(EXEC_CONTEXT, TInterfaceInstance<verse::test_interface_vni>(TNonNullPtr<UObject>(&*TestSubInterfaceImpl_vni)), 47);
					SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ScriptCallReturnValue1, 48);
					const TIfNoRuntimeError<double> ScriptCallReturnValue2 = ScriptUnitTestLib_vni->call_interface_func2(EXEC_CONTEXT, TInterfaceInstance<verse::test_sub_interface_vni>(TNonNullPtr<UObject>(&*TestSubInterfaceImpl_vni)), 47.0f);
					SOL_TEST_VAL_WAS_RETURNED_AND_FP_EQUALS(ScriptCallReturnValue2, 49.0);
				});
			});

			Describe("from native code", [this]() {
				It("should return the correct result", [this]() {
					const TIfNoRuntimeError<int64> NativeCallReturnValue1 = TInterfaceInstance<verse::test_interface_vni>(TNonNullPtr<UObject>(&*TestSubInterfaceImpl_vni))->interfaceFunc1(EXEC_CONTEXT, 50);
					SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(NativeCallReturnValue1, 51);
					const TIfNoRuntimeError<double> NativeCallReturnValue2 = TInterfaceInstance<verse::test_sub_interface_vni>(TNonNullPtr<UObject>(&*TestSubInterfaceImpl_vni))->interfaceFunc2(EXEC_CONTEXT, 51.0f);
					SOL_TEST_VAL_WAS_RETURNED_AND_FP_EQUALS(NativeCallReturnValue2, 53.0);
				});
			});

			Describe("from native code called by script code", [this]() {
				It("should return the correct result", [this]() {
					const TIfNoRuntimeError<int64> ScriptNativeCallReturnValue1 = ScriptUnitTestLib_vni->native_call_interface_func1(EXEC_CONTEXT, TInterfaceInstance<verse::test_interface_vni>(TNonNullPtr<UObject>(&*TestSubInterfaceImpl_vni)), 52);
					SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ScriptNativeCallReturnValue1, 53);
					const TIfNoRuntimeError<double> ScriptNativeCallReturnValue2 = ScriptUnitTestLib_vni->native_call_interface_func2(EXEC_CONTEXT, TInterfaceInstance<verse::test_sub_interface_vni>(TNonNullPtr<UObject>(&*TestSubInterfaceImpl_vni)), 53.0);
					SOL_TEST_VAL_WAS_RETURNED_AND_FP_EQUALS(ScriptNativeCallReturnValue2, 55.0);
				});
			});

			Describe("from script code following a native upcast", [this]() {
				It("should return the correct result", [this]() {
					const TIfNoRuntimeError<TOptional<int64>> WrappedReturnValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib_vni->upcast_call_interface_func1(EXEC_CONTEXT, DecidesContext, TInterfaceInstance<verse::test_sub_interface_vni>(TNonNullPtr<UObject>(&*TestSubInterfaceImpl_vni)), 53); });
					SOL_TEST_TRUE(WrappedReturnValue.IsSet());
					if (WrappedReturnValue.IsSet())
					{
						TOptional<int64> ReturnValue = WrappedReturnValue.GetValue();
						SOL_TEST_TRUE(!!ReturnValue);
						SOL_TEST_EQUAL(*ReturnValue, 54);
					}
				});
			});

			Describe("from native code called by script code following a native upcast", [this]() {
				It("should return the correct result", [this]() {
					const TIfNoRuntimeError<TOptional<int64>> WrappedReturnValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib_vni->upcast_native_call_interface_func1(EXEC_CONTEXT, DecidesContext, TInterfaceInstance<verse::test_sub_interface_vni>(TNonNullPtr<UObject>(&*TestSubInterfaceImpl_vni)), 54); });
					SOL_TEST_TRUE(WrappedReturnValue.IsSet());
					if (WrappedReturnValue.IsSet())
					{
						TOptional<int64> ReturnValue = WrappedReturnValue.GetValue();
						SOL_TEST_TRUE(!!ReturnValue);
						SOL_TEST_EQUAL(*ReturnValue, 55);
					}
				});
			});

			AfterEach([this]() {
				if (TestSubInterfaceImpl_vni)
				{
					TestSubInterfaceImpl_vni->MarkAsGarbage();
					TestSubInterfaceImpl_vni.Release();
				}
			});
		});

		Describe("that iterate over an array and return a list comprehension of it (UHT)", [this]() {
			It("should return the correct result", [this]() {
				verse::native_unit_test_lib::IntArray = {2, 3, 4, 5, 6};
				ScriptUnitTestLib->ComprehensionTest(EXEC_CONTEXT);
				TArray<int64> ExpectedResult({4, 9, 16, 25, 36});
				SOL_TEST_EQUAL(verse::native_unit_test_lib::IntArray, ExpectedResult);
			});
		});

		Describe("that iterate over an array and return a list comprehension of it (VNI)", [this]() {
			It("should return the correct result", [this]() {
				verse::native_unit_test_lib_vni::IntArray = {2, 3, 4, 5, 6};
				ScriptUnitTestLib_vni->ComprehensionTest(EXEC_CONTEXT);
				TArray<int64> ExpectedResult({4, 9, 16, 25, 36});
				SOL_TEST_EQUAL(verse::native_unit_test_lib_vni::IntArray, ExpectedResult);
			});
		});

		Describe("that branch", [this]() {
			Describe("using a failure context (UHT)", [this]() {
				BeforeEach([this]() {
					TestInheritanceObj = NewObject<verse::test_inheritance_object>(GetTransientPackage());
				});

				It("should branch accordingly", [this]() {
					TIfNoRuntimeError<int64> ScriptReturnVal1 = ScriptUnitTestLib->ObjectTest_ReturnInteger(EXEC_CONTEXT, TOptional<TNonNullPtr<verse::test_inheritance_object>>(&*TestInheritanceObj));
					SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ScriptReturnVal1, 42);
					TIfNoRuntimeError<int64> ScriptReturnVal2 = ScriptUnitTestLib->ObjectTest_ReturnInteger(EXEC_CONTEXT, TOptional<TNonNullPtr<verse::test_inheritance_object>>());
					SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ScriptReturnVal2, -7);
				});

				AfterEach([this]() {
					if (TestInheritanceObj)
					{
						TestInheritanceObj->MarkAsGarbage();
						TestInheritanceObj.Release();
					}
				});
			});

			Describe("using a failure context (VNI)", [this]() {
				BeforeEach([this]() {
					TestInheritanceObj_vni = NewObject<verse::test_inheritance_object_vni>(GetTransientPackage());
				});

				It("should branch accordingly", [this]() {
					TIfNoRuntimeError<int64> ScriptReturnVal1 = ScriptUnitTestLib_vni->ObjectTest_ReturnInteger(EXEC_CONTEXT, TOptional<TNonNullPtr<verse::test_inheritance_object_vni>>(&*TestInheritanceObj_vni));
					SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ScriptReturnVal1, 42);
					TIfNoRuntimeError<int64> ScriptReturnVal2 = ScriptUnitTestLib_vni->ObjectTest_ReturnInteger(EXEC_CONTEXT, TOptional<TNonNullPtr<verse::test_inheritance_object_vni>>());
					SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ScriptReturnVal2, -7);
				});

				AfterEach([this]() {
					if (TestInheritanceObj_vni)
					{
						TestInheritanceObj_vni->MarkAsGarbage();
						TestInheritanceObj_vni.Release();
					}
				});
			});

			Describe("using two nested failure contexts (UHT)", [this]() {
				BeforeEach([this]() {
					TestInheritanceObj = NewObject<verse::test_inheritance_object>(GetTransientPackage());
					TestInheritanceObj_Child = NewObject<verse::test_inheritance_object_child>(GetTransientPackage());
				});

				It("should branch accordingly", [this]() {
					TIfNoRuntimeError<int64> ScriptReturnVal1 = ScriptUnitTestLib->ObjectTest_NestedObject(EXEC_CONTEXT, &*TestInheritanceObj_Child);
					SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ScriptReturnVal1, 42);
					TIfNoRuntimeError<int64> ScriptReturnVal2 = ScriptUnitTestLib->ObjectTest_NestedObject(EXEC_CONTEXT, &*TestInheritanceObj);
					SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ScriptReturnVal2, 4711);
				});

				AfterEach([this]() {
					if (TestInheritanceObj_Child)
					{
						TestInheritanceObj_Child->MarkAsGarbage();
						TestInheritanceObj_Child.Release();
					}

					if (TestInheritanceObj)
					{
						TestInheritanceObj->MarkAsGarbage();
						TestInheritanceObj.Release();
					}
				});
			});

			Describe("using two nested failure contexts (VNI)", [this]() {
				BeforeEach([this]() {
					TestInheritanceObj_vni = NewObject<verse::test_inheritance_object_vni>(GetTransientPackage());
					TestInheritanceObj_Child_vni = NewObject<verse::test_inheritance_object_child_vni>(GetTransientPackage());
				});

				It("should branch accordingly", [this]() {
					TIfNoRuntimeError<int64> ScriptReturnVal1 = ScriptUnitTestLib_vni->ObjectTest_NestedObject(EXEC_CONTEXT, &*TestInheritanceObj_Child_vni);
					SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ScriptReturnVal1, 42);
					TIfNoRuntimeError<int64> ScriptReturnVal2 = ScriptUnitTestLib_vni->ObjectTest_NestedObject(EXEC_CONTEXT, &*TestInheritanceObj_vni);
					SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(ScriptReturnVal2, 4711);
				});

				AfterEach([this]() {
					if (TestInheritanceObj_Child_vni)
					{
						TestInheritanceObj_Child_vni->MarkAsGarbage();
						TestInheritanceObj_Child_vni.Release();
					}

					if (TestInheritanceObj_vni)
					{
						TestInheritanceObj_vni->MarkAsGarbage();
						TestInheritanceObj_vni.Release();
					}
				});
			});
		});

		Describe("The garbage collector", [this]() {
			It("should successfully collect references on a test class with option object properties and through AddReferencedObjects function", [this]() {
				FString PackagePath = FString(Verse::Names::GetUPackagePathForVni<TCHAR>(TEXT("Engine"), TEXT("VerseRuntimeTests")));
				UClass* OptionTestClass = FindObject<UClass>(nullptr, *(PackagePath + TEXT(".option_test")));
				if (SOL_TEST_TRUE(OptionTestClass != nullptr))
				{
					// Custom reference processor class that checks for proper behavior
					struct FTestReferenceProcessor : public FSimpleReferenceProcessorBase
					{
						FTestReferenceProcessor()
							: bFoundBadObjects(false)
							, HelperObjectCount(0) {}

						FORCENOINLINE void HandleTokenStreamObjectReference(UE::GC::FWorkerContext& Context, const UObject* ReferencingObject, UObject*& Object, UE::GC::FTokenId TokenId, EGCTokenType TokenType, bool bAllowReferenceElimination)
						{
							if (Object)
							{
								if (Object->IsValidLowLevel())
								{
									static const FName HelperName("option_test_helper");
									if (Object->GetClass()->GetFName() == HelperName)
									{
										++HelperObjectCount;
									}
									AllReferencedObjects.Add(Object);
								}
								else
								{
									bFoundBadObjects = true;
								}
							}
						}

						bool bFoundBadObjects;
						uint32 HelperObjectCount;
						TSet<UObject*> AllReferencedObjects;
					};

					// Create new object of type OptionTest
#if WITH_VERSE_BPVM
					UObject* ObjectTestInstance = NewObject<UObject>(GetTransientPackage(), OptionTestClass, "ObjectTestInstance");
#else
                    UObject* ObjectTestInstance = verse::VerseRuntimeTests::MakeOptionTest(EXEC_CONTEXT).GetValue().Get();
#endif
					// Create new package object that's going to be referenced through native AddReferencedObjects function
					UObject* NativeReference = NewObject<UPackage>(nullptr, TEXT("DummyPackage"));
					// Create new native reference test object
					verse::test_native_references* NativeReferenceTest = NewObject<verse::test_native_references>(GetTransientPackage());
					// Set the native reference object on non-UProperty and non-verse exposed member
					NativeReferenceTest->native_reference = NativeReference;

					// Create a dummy reference collector
					FTestReferenceProcessor Processor;
					// Process the object instance
					TArray<UObject*> ObjectsToSerialize = {ObjectTestInstance, NativeReferenceTest};
					FGCArrayStruct ArrayStruct;
					ArrayStruct.SetInitialObjectsUnpadded(ObjectsToSerialize);
					CollectReferences(Processor, ArrayStruct);
					// Make sure we found no bad object pointers, and that we encountered the helper object exactly twice
					SOL_TEST_TRUE(!Processor.bFoundBadObjects);
					SOL_TEST_EQUAL(Processor.HelperObjectCount, 2);
					// Make sure we found the object referenced only through native AddReferencedObjects function
					SOL_TEST_TRUE(Processor.AllReferencedObjects.Contains(NativeReference));
				}
			});
		});

		Describe("Classes with native data members with default values (UHT)", [this]() {
			It("should use the default values when instantiating an archetype that doesn't have values for those data members", [this]() {
				const TIfNoRuntimeError<TOptional<EVerseTrue>> WrappedReturnValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib->TestNativeClassWithDefaults0(EXEC_CONTEXT, DecidesContext); });
				SOL_TEST_TRUE(WrappedReturnValue.IsSet());
				if (WrappedReturnValue.IsSet())
				{
					const TOptional<EVerseTrue> ReturnValue = WrappedReturnValue.GetValue();
					SOL_TEST_TRUE(ReturnValue.IsSet());
				}
			});

			It("should use the archetype's values when instantiating an archetype that has values for those data members", [this]() {
				const TIfNoRuntimeError<TOptional<EVerseTrue>> WrappedReturnValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib->TestNativeClassWithDefaults1(EXEC_CONTEXT, DecidesContext); });
				SOL_TEST_TRUE(WrappedReturnValue.IsSet());
				if (WrappedReturnValue.IsSet())
				{
					const TOptional<EVerseTrue> ReturnValue = WrappedReturnValue.GetValue();
					SOL_TEST_TRUE(ReturnValue.IsSet());
				}
			});
		});

		Describe("Classes with native data members with default values (VNI)", [this]() {
			It("should use the default values when instantiating an archetype that doesn't have values for those data members", [this]() {
				const TIfNoRuntimeError<TOptional<EVerseTrue>> WrappedReturnValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib_vni->TestNativeClassWithDefaults0(EXEC_CONTEXT, DecidesContext); });
				SOL_TEST_TRUE(WrappedReturnValue.IsSet());
				if (WrappedReturnValue.IsSet())
				{
					const TOptional<EVerseTrue> ReturnValue = WrappedReturnValue.GetValue();
					SOL_TEST_TRUE(ReturnValue.IsSet());
				}
			});

			It("should use the archetype's values when instantiating an archetype that has values for those data members", [this]() {
				const TIfNoRuntimeError<TOptional<EVerseTrue>> WrappedReturnValue = InvokeDecides([&](FDecidesContext DecidesContext) { return ScriptUnitTestLib_vni->TestNativeClassWithDefaults1(EXEC_CONTEXT, DecidesContext); });
				SOL_TEST_TRUE(WrappedReturnValue.IsSet());
				if (WrappedReturnValue.IsSet())
				{
					const TOptional<EVerseTrue> ReturnValue = WrappedReturnValue.GetValue();
					SOL_TEST_TRUE(ReturnValue.IsSet());
				}
			});
		});

		Describe("Functions that take structs (UHT)", [this]() {
			It("should handle them properly", [this]() {
				const verse::my_compound_struct Argument{
					42, {4711, 1138}
                };
				verse::my_struct ReturnValue;
				EVerseNativeCallResult Validity = ScriptUnitTestLib->TestStruct(EXEC_CONTEXT, Argument, ReturnValue);
				SOL_TEST_TRUE(Validity == EVerseNativeCallResult::Valid);
				if (Validity == EVerseNativeCallResult::Valid)
				{
					SOL_TEST_EQUAL(ReturnValue.x, Argument.w.x);
					SOL_TEST_EQUAL(ReturnValue.y, Argument.w.y);
				}
			});
		});

		Describe("Functions that take structs (VNI)", [this]() {
			It("should handle them properly", [this]() {
				const verse::my_compound_struct Argument{
					42, {4711, 1138}
                };
				verse::my_struct ReturnValue;
				EVerseNativeCallResult Validity = ScriptUnitTestLib_vni->TestStruct(EXEC_CONTEXT, Argument, ReturnValue);
				SOL_TEST_TRUE(Validity == EVerseNativeCallResult::Valid);
				if (Validity == EVerseNativeCallResult::Valid)
				{
					SOL_TEST_EQUAL(ReturnValue.x, Argument.w.x);
					SOL_TEST_EQUAL(ReturnValue.y, Argument.w.y);
				}
			});
		});

		Describe("Functions that take maps (UHT)", [this]() {
			It("should handle them properly", [this]() {
				TMap<verse::string, verse::string> Argument{
					{"key", "value"}
                };
				TIfNoRuntimeError<TMap<verse::string, verse::string>> WrappedReturnValue = ScriptUnitTestLib->TestMapNativeCallable(EXEC_CONTEXT, Argument);
				SOL_TEST_TRUE(WrappedReturnValue.IsSet());
				if (WrappedReturnValue.IsSet())
				{
					TMap<verse::string, verse::string> ReturnValue = WrappedReturnValue.GetValue();
					SOL_TEST_EQUAL(ReturnValue.Num(), 2);

					verse::string* Value1 = ReturnValue.Find("key");
					SOL_TEST_TRUE(Value1 && *Value1 == "value");
					verse::string* Value2 = ReturnValue.Find("hello");
					SOL_TEST_TRUE(Value2 && *Value2 == "world");
				}
			});
		});

		Describe("Functions that take maps (VNI)", [this]() {
			It("should handle them properly", [this]() {
				TMap<verse::string, verse::string> Argument{
					{"key", "value"}
                };
				TIfNoRuntimeError<TMap<verse::string, verse::string>> WrappedReturnValue = ScriptUnitTestLib_vni->TestMapNativeCallable(EXEC_CONTEXT, Argument);
				SOL_TEST_TRUE(WrappedReturnValue.IsSet());
				if (WrappedReturnValue.IsSet())
				{
					TMap<verse::string, verse::string> ReturnValue = WrappedReturnValue.GetValue();
					SOL_TEST_EQUAL(ReturnValue.Num(), 2);

					verse::string* Value1 = ReturnValue.Find("key");
					SOL_TEST_TRUE(Value1 && *Value1 == "value");
					verse::string* Value2 = ReturnValue.Find("hello");
					SOL_TEST_TRUE(Value2 && *Value2 == "world");
				}
			});
		});

		Describe("Using TVerseFunction", [this] {
			It("as an argument to script function that calls it", [this] {
				auto Function = GetFunctionTestLibFunction();
				SOL_TEST_EQUAL(verse::FunctionTestLib::call(EXEC_CONTEXT, Function, 1, {}), 1);
				SOL_TEST_EQUAL(verse::FunctionTestLib::call(EXEC_CONTEXT, Function, 1, {1}), 2);
				SOL_TEST_EQUAL(verse::FunctionTestLib::call(EXEC_CONTEXT, Function, 2, {1}), 3);
				SOL_TEST_EQUAL(verse::FunctionTestLib::call(EXEC_CONTEXT, Function, 2, {2}), 4);
			});

			It("as an argument to a script function that calls a native function that calls it", [this] {
				auto Function = GetFunctionTestLibFunction();
				SOL_TEST_EQUAL(verse::FunctionTestLib::script_to_native_call(EXEC_CONTEXT, Function, 3, {}), 3);
				SOL_TEST_EQUAL(verse::FunctionTestLib::script_to_native_call(EXEC_CONTEXT, Function, 3, {1}), 4);
				SOL_TEST_EQUAL(verse::FunctionTestLib::script_to_native_call(EXEC_CONTEXT, Function, 4, {1}), 5);
				SOL_TEST_EQUAL(verse::FunctionTestLib::script_to_native_call(EXEC_CONTEXT, Function, 4, {2}), 6);
			});

			It("as a data member value that is called by a script function", [this] {
				auto FunctionWrapper = verse::FunctionTestLib::wrap(EXEC_CONTEXT, GetFunctionTestLibFunction());
				SOL_TEST_EQUAL((*FunctionWrapper)->call(EXEC_CONTEXT, 5, {}), 5);
				SOL_TEST_EQUAL((*FunctionWrapper)->call(EXEC_CONTEXT, 5, {1}), 6);
				SOL_TEST_EQUAL((*FunctionWrapper)->call(EXEC_CONTEXT, 6, {1}), 7);
				SOL_TEST_EQUAL((*FunctionWrapper)->call(EXEC_CONTEXT, 6, {2}), 8);
			});
		});

#if WITH_VERSE_VM_LAYOUT
		// BPVM names a function value indirectly, as the object it was bound to plus the mangled
		// name of a UFunction on that object's class. VerseVM holds the VFunction itself, so loading
		// a function field from an asset BPVM saved has to decode that pair.
		Describe("Loading a function field saved by BPVM", [this] {
			It("decodes the pair into the function it names", [this] {
				auto FunctionWrapper = verse::FunctionTestLib::wrap(EXEC_CONTEXT, GetFunctionTestLibFunction());
				UObject* Wrapper = *FunctionWrapper;
				FVRestValueProperty* TheFunction = FindTheFunctionProperty(Wrapper);
				SOL_TEST_TRUE(TheFunction != nullptr);

				const EConvertFromTypeResult Result =
					ConvertLegacyFunctionRecord(TheFunction, Wrapper, GetLegacyFunctionTestLibRecord());
				SOL_TEST_TRUE(Result != EConvertFromTypeResult::CannotConvert);

				// the_function is x + (y or 0), so a successful decode leaves the field callable.
				SOL_TEST_EQUAL((*FunctionWrapper)->call(EXEC_CONTEXT, 3, {}), 3);
				SOL_TEST_EQUAL((*FunctionWrapper)->call(EXEC_CONTEXT, 3, {1}), 4);
				SOL_TEST_EQUAL((*FunctionWrapper)->call(EXEC_CONTEXT, 4, {2}), 6);
			});

			It("encodes the decoded function back into the pair that named it", [this] {
				// ConvertFromType expresses a field's current value in BPVM's terms before delta
				// serializing against it, so the decode has to survive a trip back out. A
				// module-scoped function stores `false` for its self, so getting here at all means
				// the module was recovered from the scope in the function's name.
				auto FunctionWrapper = verse::FunctionTestLib::wrap(EXEC_CONTEXT, GetFunctionTestLibFunction());
				UObject* Wrapper = *FunctionWrapper;
				FVRestValueProperty* TheFunction = FindTheFunctionProperty(Wrapper);
				SOL_TEST_TRUE(TheFunction != nullptr);

				const Verse::FLegacyFunction Record = GetLegacyFunctionTestLibRecord();
				const EConvertFromTypeResult Result = ConvertLegacyFunctionRecord(TheFunction, Wrapper, Record);
				SOL_TEST_TRUE(Result != EConvertFromTypeResult::CannotConvert);

				const Verse::VValue Decoded =
					TheFunction->GetPropertyValuePtr_InContainer((uint8*)Wrapper, 0)->Get(EXEC_CONTEXT.GetContext());
				// Names compared as strings so a failure reports what was encoded; SOL_TEST_EQUAL has
				// no FName overload that prints values.
				const TOptional<Verse::FLegacyFunction> Encoded = EncodeLegacyFunctionRecord(Decoded);
				SOL_TEST_TRUE(Encoded.IsSet());
				SOL_TEST_EQUAL(Encoded->FunctionName.ToString(), Record.FunctionName.ToString());
				SOL_TEST_EQUAL(Encoded->SelfObject.Get(), Record.SelfObject.Get());
			});

			It("treats an empty pair as serialized, so the property is still marked initialized", [this] {
				// BPVM stored a function field with no initializer as an empty pair. Reporting
				// CannotConvert would skip the property, and a skipped property is never marked
				// initialized, which export validation rejects.
				auto FunctionWrapper = verse::FunctionTestLib::wrap(EXEC_CONTEXT, GetFunctionTestLibFunction());
				UObject* Wrapper = *FunctionWrapper;
				FVRestValueProperty* TheFunction = FindTheFunctionProperty(Wrapper);
				SOL_TEST_TRUE(TheFunction != nullptr);

				const EConvertFromTypeResult Result =
					ConvertLegacyFunctionRecord(TheFunction, Wrapper, Verse::FLegacyFunction{});
				SOL_TEST_TRUE(Result != EConvertFromTypeResult::CannotConvert);
			});

			It("decodes a pair naming a nested module's function", [this] {
				// The module class name is flattened from the scope path, so more than one segment
				// exercises more of that mapping than a module directly under the package root.
				auto FunctionWrapper = verse::FunctionTestLib::wrap(EXEC_CONTEXT, GetFunctionTestLibFunction());
				UObject* Wrapper = *FunctionWrapper;
				FVRestValueProperty* TheFunction = FindTheFunctionProperty(Wrapper);
				SOL_TEST_TRUE(TheFunction != nullptr);

				const Verse::FLegacyFunction Record = GetLegacyNestedFunctionRecord();
				const EConvertFromTypeResult Result = ConvertLegacyFunctionRecord(TheFunction, Wrapper, Record);
				SOL_TEST_TRUE(Result != EConvertFromTypeResult::CannotConvert);

				// the_nested_function adds 100, so calling through the field proves which one landed.
				SOL_TEST_EQUAL((*FunctionWrapper)->call(EXEC_CONTEXT, 3, {1}), 104);

				const Verse::VValue Decoded =
					TheFunction->GetPropertyValuePtr_InContainer((uint8*)Wrapper, 0)->Get(EXEC_CONTEXT.GetContext());
				const TOptional<Verse::FLegacyFunction> Encoded = EncodeLegacyFunctionRecord(Decoded);
				SOL_TEST_TRUE(Encoded.IsSet());
				SOL_TEST_EQUAL(Encoded->FunctionName.ToString(), Record.FunctionName.ToString());
				SOL_TEST_EQUAL(Encoded->SelfObject.Get(), Record.SelfObject.Get());
			});

			It("round trips a pair naming a module-scoped native function", [this] {
				// A native function with flat parameters needs no bytecode wrapper, so it runs on a
				// VNativeProcedure. Encoding still has to recover the module it was defined in.
				auto FunctionWrapper = verse::FunctionTestLib::wrap(EXEC_CONTEXT, GetFunctionTestLibFunction());
				UObject* Wrapper = *FunctionWrapper;
				FVRestValueProperty* TheFunction = FindTheFunctionProperty(Wrapper);
				SOL_TEST_TRUE(TheFunction != nullptr);

				const Verse::FLegacyFunction Record = GetLegacyNativeFunctionRecord();
				const EConvertFromTypeResult Result = ConvertLegacyFunctionRecord(TheFunction, Wrapper, Record);
				SOL_TEST_TRUE(Result != EConvertFromTypeResult::CannotConvert);

				// Not called: it takes one parameter where the field's type takes two, and the
				// conversion does not check that. Encoding is what this is here to exercise.
				const Verse::VValue Decoded =
					TheFunction->GetPropertyValuePtr_InContainer((uint8*)Wrapper, 0)->Get(EXEC_CONTEXT.GetContext());
				const TOptional<Verse::FLegacyFunction> Encoded = EncodeLegacyFunctionRecord(Decoded);
				SOL_TEST_TRUE(Encoded.IsSet());
				SOL_TEST_EQUAL(Encoded->FunctionName.ToString(), Record.FunctionName.ToString());
				SOL_TEST_EQUAL(Encoded->SelfObject.Get(), Record.SelfObject.Get());
			});

			It("decodes a pair naming a method, binding it to the object it names", [this] {
				// A method lives in the object's shape rather than on the package, and is stored
				// unbound so that shapes can be shared, so decoding has to bind it to that object.
				auto FunctionWrapper = verse::FunctionTestLib::wrap(EXEC_CONTEXT, GetFunctionTestLibFunction());
				UObject* Wrapper = *FunctionWrapper;
				FVRestValueProperty* TheFunction = FindTheFunctionProperty(Wrapper);
				SOL_TEST_TRUE(TheFunction != nullptr);

				const Verse::FLegacyFunction Record = GetLegacyMethodRecord(Wrapper);
				const EConvertFromTypeResult Result = ConvertLegacyFunctionRecord(TheFunction, Wrapper, Record);
				SOL_TEST_TRUE(Result != EConvertFromTypeResult::CannotConvert);

				// Not called: function_wrapper.call reads the_function, which now holds call itself.
				// Encoding instead proves the bind, since only a bound method has a UObject self.
				const Verse::VValue Decoded =
					TheFunction->GetPropertyValuePtr_InContainer((uint8*)Wrapper, 0)->Get(EXEC_CONTEXT.GetContext());
				const TOptional<Verse::FLegacyFunction> Encoded = EncodeLegacyFunctionRecord(Decoded);
				SOL_TEST_TRUE(Encoded.IsSet());
				SOL_TEST_EQUAL(Encoded->FunctionName.ToString(), Record.FunctionName.ToString());
				SOL_TEST_EQUAL(Encoded->SelfObject.Get(), Record.SelfObject.Get());
			});

			It("names nothing for a value BPVM could not have named", [this] {
				// Guards the comparisons above: an encoder that succeeded on anything would make them
				// pass without proving which function was decoded.
				SOL_TEST_TRUE(!EncodeLegacyFunctionRecord(Verse::VValue()).IsSet());
			});

			It("does not decode a pair that names only half of a function", [this] {
				// Only a wholly empty pair means "no initializer". Half a pair names nothing callable,
				// so it must be rejected rather than quietly treated as absent.
				auto FunctionWrapper = verse::FunctionTestLib::wrap(EXEC_CONTEXT, GetFunctionTestLibFunction());
				UObject* Wrapper = *FunctionWrapper;
				FVRestValueProperty* TheFunction = FindTheFunctionProperty(Wrapper);
				SOL_TEST_TRUE(TheFunction != nullptr);

				Verse::FLegacyFunction WithoutName = GetLegacyFunctionTestLibRecord();
				WithoutName.FunctionName = FName();
				SOL_TEST_TRUE(ConvertLegacyFunctionRecord(TheFunction, Wrapper, WithoutName) == EConvertFromTypeResult::CannotConvert);

				Verse::FLegacyFunction WithoutObject = GetLegacyFunctionTestLibRecord();
				WithoutObject.SelfObject = nullptr;
				SOL_TEST_TRUE(ConvertLegacyFunctionRecord(TheFunction, Wrapper, WithoutObject) == EConvertFromTypeResult::CannotConvert);
			});

			It("does not decode a pair naming a function the class does not have", [this] {
				auto FunctionWrapper = verse::FunctionTestLib::wrap(EXEC_CONTEXT, GetFunctionTestLibFunction());
				UObject* Wrapper = *FunctionWrapper;
				FVRestValueProperty* TheFunction = FindTheFunctionProperty(Wrapper);
				SOL_TEST_TRUE(TheFunction != nullptr);

				Verse::FLegacyFunction Record = GetLegacyFunctionTestLibRecord();
				Record.FunctionName = FName(TEXT("NoSuchFunctionName"));

				// An asset can name a function that no longer exists, which must degrade rather than crash.
				const EConvertFromTypeResult Result = ConvertLegacyFunctionRecord(TheFunction, Wrapper, Record);
				SOL_TEST_TRUE(Result == EConvertFromTypeResult::CannotConvert);
			});
		});
#endif // WITH_VERSE_VM

#if WITH_VERSE_BPVM
		Describe("Calling a function with an interface type as argument", [this] {
			It("it returns the correct result", [this]() {
				auto FunctionWrapper = verse::FunctionTestLib::wrap(EXEC_CONTEXT, GetFunctionTestLibFunction());
				SOL_TEST_EQUAL(verse::FunctionTestLib::call_with_interface_type_as_arg(EXEC_CONTEXT, 1), 10);
				SOL_TEST_EQUAL(verse::FunctionTestLib::call_with_interface_type_as_arg(EXEC_CONTEXT, 2), 10);
				SOL_TEST_EQUAL(verse::FunctionTestLib::call_with_interface_type_as_arg(EXEC_CONTEXT, 3), 20);
			});
		});

		Describe("Calling a function with an class as argument", [this] {
			It("it returns the correct result", [this]() {
				auto FunctionWrapper = verse::FunctionTestLib::wrap(EXEC_CONTEXT, GetFunctionTestLibFunction());
				SOL_TEST_EQUAL(verse::FunctionTestLib::call_with_class_type_as_arg(EXEC_CONTEXT, 1), 30);
				SOL_TEST_EQUAL(verse::FunctionTestLib::call_with_class_type_as_arg(EXEC_CONTEXT, 2), 30);
				SOL_TEST_EQUAL(verse::FunctionTestLib::call_with_class_type_as_arg(EXEC_CONTEXT, 3), 40);
			});
		});
#endif

		Describe("Calling a module-scoped native_callable script function", [this]() {
			It("returns the correct result", [this]() {
				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(verse::VerseRuntimeTests::magnitude(EXEC_CONTEXT, 1.0, 0.0), 1.0);
				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(verse::VerseRuntimeTests::magnitude(EXEC_CONTEXT, 2.0, 0.0), 2.0);
				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(verse::VerseRuntimeTests::magnitude(EXEC_CONTEXT, 1.0, 1.0), static_cast<double>(FMath::Sqrt(2.0f)));
			});
		});

		Describe("Calling an overloaded native method", [this]() {
			It("returns the correct result", [this]() {
				verse::class_with_overloaded_methods* ClassWithOverloadedMethods = NewObject<verse::class_with_overloaded_methods>(GetTransientPackage());
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ClassWithOverloadedMethods->TestNativeOverloadedMethodInt(EXEC_CONTEXT, 1), 5);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ClassWithOverloadedMethods->TestNativeOverloadedMethodInt(EXEC_CONTEXT, 2), 10);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ClassWithOverloadedMethods->TestNativeOverloadedMethodInt(EXEC_CONTEXT, 3), 15);

				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(ClassWithOverloadedMethods->TestNativeOverloadedMethodFloat(EXEC_CONTEXT, 1.0), 6.0);
				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(ClassWithOverloadedMethods->TestNativeOverloadedMethodFloat(EXEC_CONTEXT, 2.0), 12.0);
				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(ClassWithOverloadedMethods->TestNativeOverloadedMethodFloat(EXEC_CONTEXT, 3.0), 18.0);
			});
		});

		Describe("Calling an overloaded native async method", [this]() {
			It("returns the correct result", [this]() {
				verse::class_with_overloaded_methods* ClassWithOverloadedMethods = NewObject<verse::class_with_overloaded_methods>(GetTransientPackage());
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ClassWithOverloadedMethods->TestNativeOverloadedAsyncMethodInt(EXEC_CONTEXT, 1), 7);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ClassWithOverloadedMethods->TestNativeOverloadedAsyncMethodInt(EXEC_CONTEXT, 2), 14);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ClassWithOverloadedMethods->TestNativeOverloadedAsyncMethodInt(EXEC_CONTEXT, 3), 21);

				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(ClassWithOverloadedMethods->TestNativeOverloadedAsyncMethodFloat(EXEC_CONTEXT, 1.0), 8.0);
				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(ClassWithOverloadedMethods->TestNativeOverloadedAsyncMethodFloat(EXEC_CONTEXT, 2.0), 16.0);
				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(ClassWithOverloadedMethods->TestNativeOverloadedAsyncMethodFloat(EXEC_CONTEXT, 3.0), 24.0);
			});
		});

		Describe("Calling a native async method with defer (UHT)", [this]() {
			It("returns the correct result", [this]() {
				verse::class_with_async_methods_with_defer* ClassWithAsyncMethodsWithDefer = NewObject<verse::class_with_async_methods_with_defer>(GetTransientPackage());
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ClassWithAsyncMethodsWithDefer->TestNativeAsyncMethodWithDefer(EXEC_CONTEXT, 7), 7);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ClassWithAsyncMethodsWithDefer->TestNativeAsyncMethodWithCancelledDefer(EXEC_CONTEXT, 7), 0);
			});
		});

		Describe("Calling a native async method with defer (VNI)", [this]() {
			It("returns the correct result", [this]() {
				verse::class_with_async_methods_with_defer_vni* ClassWithAsyncMethodsWithDefer = NewObject<verse::class_with_async_methods_with_defer_vni>(GetTransientPackage());
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ClassWithAsyncMethodsWithDefer->TestNativeAsyncMethodWithDefer(EXEC_CONTEXT, 7), 7);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ClassWithAsyncMethodsWithDefer->TestNativeAsyncMethodWithCancelledDefer(EXEC_CONTEXT, 7), 0);
			});
		});

		Describe("Calling an overloaded native module function", [this]() {
			It("returns the correct result", [this]() {
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(verse::VerseRuntimeTests::TestNativeOverloadedFunctionInt(EXEC_CONTEXT, 1), 9);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(verse::VerseRuntimeTests::TestNativeOverloadedFunctionInt(EXEC_CONTEXT, 2), 18);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(verse::VerseRuntimeTests::TestNativeOverloadedFunctionInt(EXEC_CONTEXT, 3), 27);

				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(verse::VerseRuntimeTests::TestNativeOverloadedFunctionFloat(EXEC_CONTEXT, 1.0), 10.0);
				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(verse::VerseRuntimeTests::TestNativeOverloadedFunctionFloat(EXEC_CONTEXT, 2.0), 20.0);
				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(verse::VerseRuntimeTests::TestNativeOverloadedFunctionFloat(EXEC_CONTEXT, 3.0), 30.0);
			});
		});

		Describe("Calling an overloaded native_callable module function", [this]() {
			It("returns the correct result", [this]() {
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(verse::VerseRuntimeTests::NativeCallableOverloadedFunction(EXEC_CONTEXT, 1LL), 11LL);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(verse::VerseRuntimeTests::NativeCallableOverloadedFunction(EXEC_CONTEXT, 2LL), 22LL);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(verse::VerseRuntimeTests::NativeCallableOverloadedFunction(EXEC_CONTEXT, 3LL), 33LL);

				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(verse::VerseRuntimeTests::NativeCallableOverloadedFunction(EXEC_CONTEXT, 1.0), 12.0);
				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(verse::VerseRuntimeTests::NativeCallableOverloadedFunction(EXEC_CONTEXT, 2.0), 24.0);
				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(verse::VerseRuntimeTests::NativeCallableOverloadedFunction(EXEC_CONTEXT, 3.0), 36.0);
			});
		});

		Describe("Calling an overloaded native_callable method", [this]() {
			It("returns the correct result", [this]() {
				verse::class_with_overloaded_methods* ClassWithOverloadedMethods = NewObject<verse::class_with_overloaded_methods>(GetTransientPackage());
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ClassWithOverloadedMethods->NativeCallableOverloadedMethod(EXEC_CONTEXT, 1LL), 13LL);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ClassWithOverloadedMethods->NativeCallableOverloadedMethod(EXEC_CONTEXT, 2LL), 26LL);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ClassWithOverloadedMethods->NativeCallableOverloadedMethod(EXEC_CONTEXT, 3LL), 39LL);

				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(ClassWithOverloadedMethods->NativeCallableOverloadedMethod(EXEC_CONTEXT, 1.0), 14.0);
				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(ClassWithOverloadedMethods->NativeCallableOverloadedMethod(EXEC_CONTEXT, 2.0), 28.0);
				SOL_TEST_VERSE_OK_AND_RESULT_FP_EQUALS(ClassWithOverloadedMethods->NativeCallableOverloadedMethod(EXEC_CONTEXT, 3.0), 42.0);
			});
		});

		Describe("Calling a interface method implemented as native (UHT)", [this]() {
			It("should return the correct result", [this]() {
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ScriptUnitTestLib->TestNativeInterface_CallClass(EXEC_CONTEXT, 21), 42);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ScriptUnitTestLib->TestNativeInterface_CallInterface(EXEC_CONTEXT, 42), 84);
			});
		});

		Describe("Calling a interface method implemented as native (VNI)", [this]() {
			It("should return the correct result", [this]() {
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ScriptUnitTestLib_vni->TestNativeInterface_CallClass(EXEC_CONTEXT, 21), 42);
				SOL_TEST_VERSE_OK_AND_RESULT_EQUALS(ScriptUnitTestLib_vni->TestNativeInterface_CallInterface(EXEC_CONTEXT, 42), 84);
			});
		});

#if WITH_VERSE_BPVM
		Describe("Creating a Verse class with a do clause from C++", [this] {
			It("should execute the do clause", [this] {
				TIfNoRuntimeError<TOptional<EVerseTrue>> WrappedResult = InvokeDecides([&](FDecidesContext DecidesContext) { return verse::VerseRuntimeTests::TestMakeClassWithDoClause(EXEC_CONTEXT, DecidesContext); });
				SOL_TEST_TRUE(WrappedResult.IsSet());
				if (WrappedResult.IsSet())
				{
					TOptional<EVerseTrue> Result = WrappedResult.GetValue();
					SOL_TEST_TRUE(Result.IsSet());
				}
			});
		});
#endif

		Describe("Class instances that contain members of type any", [this] {
			It("should mark references in that member as reachable for GC", [this] {
				verse::class_with_any* ClassWithAnyRoot = NewObject<verse::class_with_any>(GetTransientPackage());
				verse::class_with_any* ClassWithAnyLeaf = NewObject<verse::class_with_any>(GetTransientPackage());
				FWeakObjectPtr ClassWithAnyLeafWeakPtr = ClassWithAnyLeaf;
				ClassWithAnyRoot->AddToRoot();

				ClassWithAnyRoot->SetToInstance(EXEC_CONTEXT, ClassWithAnyLeaf);
				CollectGarbageAsHangDetectionOverhead();
				SOL_TEST_TRUE(ClassWithAnyLeafWeakPtr.IsValid());

				ClassWithAnyRoot->SetToOptionInstance(EXEC_CONTEXT, ClassWithAnyLeaf);
				CollectGarbageAsHangDetectionOverhead();
				SOL_TEST_TRUE(ClassWithAnyLeafWeakPtr.IsValid());

				ClassWithAnyRoot->SetToArrayOfInstance(EXEC_CONTEXT, ClassWithAnyLeaf);
				CollectGarbageAsHangDetectionOverhead();
				SOL_TEST_TRUE(ClassWithAnyLeafWeakPtr.IsValid());

				ClassWithAnyRoot->SetToMapFromInstance(EXEC_CONTEXT, ClassWithAnyLeaf);
				CollectGarbageAsHangDetectionOverhead();
				SOL_TEST_TRUE(ClassWithAnyLeafWeakPtr.IsValid());

				ClassWithAnyRoot->SetToMapToInstance(EXEC_CONTEXT, ClassWithAnyLeaf);
				CollectGarbageAsHangDetectionOverhead();
				SOL_TEST_TRUE(ClassWithAnyLeafWeakPtr.IsValid());

				ClassWithAnyRoot->SetToTupleOfInstance(EXEC_CONTEXT, ClassWithAnyLeaf);
				CollectGarbageAsHangDetectionOverhead();
				SOL_TEST_TRUE(ClassWithAnyLeafWeakPtr.IsValid());

				ClassWithAnyRoot->Anything.Set(FVerseValue{FVerseValue::EConstruct::UninitializedValue},
					ClassWithAnyRoot);
				CollectGarbageAsHangDetectionOverhead();
				SOL_TEST_TRUE(!ClassWithAnyLeafWeakPtr.IsValid());

				ClassWithAnyRoot->RemoveFromRoot();
			});
		});

		Describe("Closures should strongly reference Self", [this] {
			It("function that gets Self", [this] {
				verse::class_with_any* ClassWithClosure = NewObject<verse::class_with_any>(GetTransientPackage());
				FWeakObjectPtr WeakClassWithClosure = ClassWithClosure;

				TIfNoRuntimeError<TOptional<TNonNullPtr<verse::class_with_closure>>> WrappedClassWithRoot = verse::VerseRuntimeTests::GetClassWithClosureHoldingF(EXEC_CONTEXT, ClassWithClosure);
				if (SOL_TEST_TRUE(WrappedClassWithRoot.IsSet() && WrappedClassWithRoot.GetValue().IsSet()))
				{
					verse::class_with_closure* ClassWithRoot = WrappedClassWithRoot.GetValue().GetValue();
					ClassWithRoot->AddToRoot();
					CollectGarbageAsHangDetectionOverhead();
					SOL_TEST_TRUE(WeakClassWithClosure.IsValid());
					ClassWithRoot->RemoveFromRoot();
				}
			});
		});

		Describe("An <@import_as(...)> Verse struct (UHT)", [this] {
			It("can be returned from and passed to native functions", [this] {
				SOL_TEST_EQUAL(verse::NativeImportAsStruct::Test(EXEC_CONTEXT, 42), 42);
			});
			It("can be nested in a tuple", [this] {
				SOL_TEST_EQUAL(verse::NativeImportAsStruct::TestTuple(EXEC_CONTEXT, 42), 42);
			});
			It("can be nested in an option", [this] {
				SOL_TEST_EQUAL(verse::NativeImportAsStruct::TestOption(EXEC_CONTEXT, 42), 42);
			});
			It("can be nested in a struct", [this] {
				SOL_TEST_EQUAL(verse::NativeImportAsStruct::TestStruct(EXEC_CONTEXT, 42), 42 * 2 + 2);
			});
			It("can be nested in a struct when 16-byte aligned", [this] {
				SOL_TEST_EQUAL(verse::NativeImportAsStruct::TestStruct16(EXEC_CONTEXT, 42), 42 * 2);
			});
			It("can be passed to a <suspends> extension method when 16-byte aligned", [this] {
				FVerseTask Task = verse::NativeImportAsStruct::TestStruct16Ext(EXEC_CONTEXT, 42);
				SOL_TEST_TRUE(Task.Completed().IsSet());
				SOL_TEST_EQUAL(Task.GetResult<int64>(), 2 * 42 + 5 * 4711);
			});
			It("can be nested in a native struct", [this] {
				SOL_TEST_EQUAL(verse::NativeImportAsStruct::TestNativeStruct(EXEC_CONTEXT, 42), 42);
			});
			It("can be nested in a class", [this] {
				SOL_TEST_EQUAL(verse::NativeImportAsStruct::TestClass(EXEC_CONTEXT, 42), 42 * 2 + 2);
			});
			It("can be coerced to a dynamically typed value", [this] {
				verse::parametric_wrapper_struct ReturnValue;
				EVerseNativeCallResult Validity = verse::NativeImportAsStruct::TestWrapNativeImportAsStruct(EXEC_CONTEXT, 42, ReturnValue);
				ULANG_ASSERT(Validity == EVerseNativeCallResult::Valid);
#if !WITH_VERSE_VM_LAYOUT
				SOL_TEST_TRUE(&ReturnValue.Value.GetType() == &UE::Verse::FRuntimeTypeStruct::Get(StaticStruct<FVerseTestNativeImportAsStruct>()));
				SOL_TEST_EQUAL(reinterpret_cast<FVerseTestNativeImportAsStruct*>(ReturnValue.Value.GetDataPointer())->Property, 42);
#else
                SOL_TEST_TRUE(ReturnValue.Value.GetValue().IsCellOfType<Verse::VNativeStruct>()
                    && ReturnValue.Value.GetValue().StaticCast<Verse::VNativeStruct>().GetStruct<FVerseTestNativeImportAsStruct>().Property == 42);
#endif
			});
			It("make sure that uht native types are comparable", [this] {
				FNativeStructWithProperties Struct1{10.0f, 20.0f, 30.0f};
				FNativeStructWithProperties Struct2{10.0f, 20.0f, 30.0f};
				FNativeStructWithProperties Struct3{10.0f, 20.0f, 99.0f};
				SOL_TEST_EQUAL(verse::NativeImportAsStruct::TestEqualsOperator(EXEC_CONTEXT, Struct1, Struct2), 1);
				SOL_TEST_EQUAL(verse::NativeImportAsStruct::TestEqualsOperator(EXEC_CONTEXT, Struct1, Struct3), 0);
			});
		});

		Describe("An <@import_as(...)> Verse struct (VNI)", [this] {
			It("can be returned from and passed to native functions", [this] {
				SOL_TEST_EQUAL(verse::NativeImportAsStruct_vni::Test(EXEC_CONTEXT, 42), 42);
			});
			It("can be nested in a tuple", [this] {
				SOL_TEST_EQUAL(verse::NativeImportAsStruct_vni::TestTuple(EXEC_CONTEXT, 42), 42);
			});
			It("can be nested in an option", [this] {
				SOL_TEST_EQUAL(verse::NativeImportAsStruct_vni::TestOption(EXEC_CONTEXT, 42), 42);
			});
			It("can be nested in a struct", [this] {
				SOL_TEST_EQUAL(verse::NativeImportAsStruct_vni::TestStruct(EXEC_CONTEXT, 42), 42 * 2 + 2);
			});
			It("can be nested in a struct when 16-byte aligned", [this] {
				SOL_TEST_EQUAL(verse::NativeImportAsStruct_vni::TestStruct16(EXEC_CONTEXT, 42), 42 * 2);
			});
			It("can be passed to a <suspends> extension method when 16-byte aligned", [this] {
				FVerseTask Task = verse::NativeImportAsStruct_vni::TestStruct16Ext(EXEC_CONTEXT, 42);
				SOL_TEST_TRUE(Task.Completed().IsSet());
				SOL_TEST_EQUAL(Task.GetResult<int64>(), 2 * 42 + 5 * 4711);
			});
			It("can be nested in a native struct", [this] {
				SOL_TEST_EQUAL(verse::NativeImportAsStruct_vni::TestNativeStruct(EXEC_CONTEXT, 42), 42);
			});
			It("can be nested in a class", [this] {
				SOL_TEST_EQUAL(verse::NativeImportAsStruct_vni::TestClass(EXEC_CONTEXT, 42), 42 * 2 + 2);
			});
			It("can be coerced to a dynamically typed value", [this] {
				verse::parametric_wrapper_struct_vni ReturnValue;
				EVerseNativeCallResult Validity = verse::NativeImportAsStruct_vni::TestWrapNativeImportAsStruct(EXEC_CONTEXT, 42, ReturnValue);
				ULANG_ASSERT(Validity == EVerseNativeCallResult::Valid);
#if !WITH_VERSE_VM_LAYOUT
				SOL_TEST_TRUE(&ReturnValue.Value.GetType() == &UE::Verse::FRuntimeTypeStruct::Get(StaticStruct<FVerseTestNativeImportAsStruct>()));
				SOL_TEST_EQUAL(reinterpret_cast<FVerseTestNativeImportAsStruct*>(ReturnValue.Value.GetDataPointer())->Property, 42);
#else
                SOL_TEST_TRUE(ReturnValue.Value.GetValue().IsCellOfType<Verse::VNativeStruct>()
                    && ReturnValue.Value.GetValue().StaticCast<Verse::VNativeStruct>().GetStruct<FVerseTestNativeImportAsStruct>().Property == 42);
#endif
			});
		});

		Describe("A `native` Verse `struct` with destructor (UHT)", [this] {
			It("will not repeatedly call property destructors when destroyed", [this] {
				int Count = 0;
				{
					verse::native_struct_with_destructor Arg;
					Arg.Property = FObservablyDestructed(&Count);
					TIfNoRuntimeError<int64> Result = verse::NativeStructWithDestructor::TestInput(EXEC_CONTEXT, Arg);
					CollectGarbageAsHangDetectionOverhead();
					SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(Result, 6);
					// `Arg` +
					// `TestInput(Arg:native_struct_with_destructor)` +
					// `X := native_struct_with_native_struct_with_destructor{Property:=Arg}` +
					// `Y := class_with_native_struct_with_native_struct_with_destructor{Property:=X}` +
					// `Y.Property` +
					// `Y.Property.Property`
					SOL_TEST_EQUAL(Count, 1);
				}
			});
			It("destroys native structs once, and on the game thread with concurrent post-marking", [this] {
#if WITH_VERSE_VM
				const bool bSavedConcurrentPostMarking = Verse::GConcurrentPostMarking;
				for (const bool bConcurrentPostMarking : {false, true})
				{
					Verse::CVarConcurrentPostMarking->Set(bConcurrentPostMarking);
#endif
					for (const bool bTimeSliced : {false, true})
					{
						FObservablyDestructed::NumDecrementedOffGameThread = 0;
						int Count = 0;
						{
							verse::native_struct_with_destructor Arg;
							Arg.Property = FObservablyDestructed(&Count);
							TIfNoRuntimeError<int64> Result = verse::NativeStructWithDestructor::TestInput(EXEC_CONTEXT, Arg);
							// The copies of `Arg` that Verse made are dead and destroyed exactly once each when this returns.
							// Only with concurrent post-marking does the game thread destroy them, before the UScriptStruct is purged.
							if (bTimeSliced)
							{
								// Destroyed when the Verse mark terminates, in the last slice if reachability analysis is time-sliced,
								// or when the purge destroys a UObject that holds one.
								VerseRuntimeTestsCpp::CollectGarbageIncrementally();
							}
							else
							{
								::CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
							}
							SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(Result, 6);
							SOL_TEST_EQUAL(Count, 1);
#if WITH_VERSE_VM
							if (bConcurrentPostMarking)
#endif
							{
								SOL_TEST_EQUAL(FObservablyDestructed::NumDecrementedOffGameThread.load(), 0);
							}
						}
					}
#if WITH_VERSE_VM
				}
				Verse::CVarConcurrentPostMarking->Set(bSavedConcurrentPostMarking);
#endif
			});
		});

		Describe("A `native` Verse `struct` with destructor (VIN)", [this] {
			It("will not repeatedly call property destructors when destroyed", [this] {
				int Count = 0;
				{
					verse::native_struct_with_destructor_vni Arg;
					Arg.Property = FObservablyDestructed(&Count);
					TIfNoRuntimeError<int64> Result = verse::NativeStructWithDestructor_vni::TestInput(EXEC_CONTEXT, Arg);
					CollectGarbageAsHangDetectionOverhead();
					SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(Result, 6);
					// `Arg` +
					// `TestInput(Arg:native_struct_with_destructor_vni)` +
					// `X := native_struct_with_native_struct_with_destructor_vni{Property:=Arg}` +
					// `Y := class_with_native_struct_with_native_struct_with_destructor_vni{Property:=X}` +
					// `Y.Property` +
					// `Y.Property.Property`
					SOL_TEST_EQUAL(Count, 1);
				}
			});
		});

		Describe("A `native` Verse `struct` (UHT)", [this] {
			// The loader serializes a cooked export onto an object that is already in memory only when that object
			// does not have RF_LoadCompleted.
			It("is left for the loader to serialize from its cooked export", [this] {
				const UScriptStruct* Struct = StaticStruct<FVNativeStructWithExtraProperties>();
				SOL_TEST_TRUE(!Struct->HasAnyFlags(RF_WasLoaded | RF_LoadCompleted));
			});
			It("gets its `PredictsVars` back when its saved form is loaded onto it", [this] {
				UVerseStruct* Struct = CastChecked<UVerseStruct>(StaticStruct<FVNativeStructWithExtraProperties>());
				const TMap<FAnsiString, FName> OriginalPredictsVars = Struct->PredictsVars;
				const FAnsiString VarKey("Property1");
				const FName PropertyName = GET_MEMBER_NAME_CHECKED(FVNativeStructWithExtraProperties, Property1);

				Struct->PredictsVars.Add(VarKey, PropertyName);
				FNativeLoadTester LoadTester;
				LoadTester.Store(Struct);

				Struct->PredictsVars.Empty();
				LoadTester.Load();

				const FName* LoadedPropertyName = Struct->PredictsVars.Find(VarKey);
				SOL_TEST_TRUE(LoadedPropertyName != nullptr && *LoadedPropertyName == PropertyName);

				Struct->PredictsVars = OriginalPredictsVars;
			});
			It("can have extra C++ properties interleaved with Verse-declared properties", [this] {
				SOL_TEST_EQUAL(verse::NativeStructWithExtraProperties::Test(EXEC_CONTEXT, 1, 2, 3, 4), 1 + 2 * 2 + 3 * 3 + 4 * 4);
			});
			It("can have extra C++ properties interleaved with Verse-declared properties in an array", [this] {
				SOL_TEST_TRUE(!!InvokeDecides([&](FDecidesContext DecidesContext) { return verse::NativeStructWithExtraProperties::TestArray(EXEC_CONTEXT, DecidesContext, 5, 1, 2, 3, 4); }));
			});
			It("can have extra C++ properties interleaved with Verse-declared properties in a map", [this] {
				SOL_TEST_TRUE(!!InvokeDecides([&](FDecidesContext DecidesContext) { return verse::NativeStructWithExtraProperties::TestMap(EXEC_CONTEXT, DecidesContext, 5, 1, 2, 3, 4); }));
			});
			It("can have extra C++ properties interleaved with Verse-declared properties in a tuple", [this] {
				SOL_TEST_EQUAL(verse::NativeStructWithExtraProperties::TestTuple(EXEC_CONTEXT, 1, 2, 3, 4), 1 + 2 * 2 + 3 * 3 + 4 * 4);
			});
			It("can have extra C++ properties interleaved with Verse-declared properties in an option", [this] {
				SOL_TEST_EQUAL(verse::NativeStructWithExtraProperties::TestOption(EXEC_CONTEXT, 1, 2, 3, 4), 1 + 2 * 2 + 3 * 3 + 4 * 4);
			});
			It("can have extra C++ properties interleaved with Verse-declared properties in another struct", [this] {
				SOL_TEST_EQUAL(verse::NativeStructWithExtraProperties::TestStruct(EXEC_CONTEXT, 1, 2, 3, 4), 1 * 2 + 2 * 2 * 2 + 3 * 3 * 2 + 4 * 4 * 2 + 2);
			});
			It("can have extra C++ properties interleaved with Verse-declared properties in a class", [this] {
				SOL_TEST_EQUAL(verse::NativeStructWithExtraProperties::TestClass(EXEC_CONTEXT, 1, 2, 3, 4), 1 * 2 + 2 * 2 * 2 + 3 * 3 * 2 + 4 * 4 * 2 + 2);
			});
			It("can be returned from a module `native_callable` function", [this] {
				int Count = 0;
				{
					verse::native_struct_with_extra_properties Arg;
					Arg.Property1 = 1;
					Arg.Property2 = 2;
#if WITH_VERSE_VM_LAYOUT
					Arg.__VerseOnly_Property3 = FVerseValue(Verse::VValue::FromInt32(3));
#else
                    Arg.__VerseOnly_Property3 = 3;
#endif
					Arg.Property4 = 4;
					Arg.Property5 = FObservablyDestructed(&Count);
					verse::native_struct_with_extra_properties ReturnValue;
					EVerseNativeCallResult Validity = verse::NativeStructWithExtraProperties::TestIO(EXEC_CONTEXT, Arg, ReturnValue);
					CollectGarbageAsHangDetectionOverhead();
					SOL_TEST_TRUE(Validity == EVerseNativeCallResult::Valid);
					if (Validity == EVerseNativeCallResult::Valid)
					{
						SOL_TEST_EQUAL(ReturnValue.Property1, 1);
						SOL_TEST_EQUAL(ReturnValue.Property2, 2);
#if WITH_VERSE_VM_LAYOUT
						SOL_TEST_EQUAL(ReturnValue.__VerseOnly_Property3, FVerseValue(Verse::VValue::FromInt32(3)));
#else
                        SOL_TEST_EQUAL(ReturnValue.__VerseOnly_Property3, 3);
#endif
						SOL_TEST_EQUAL(ReturnValue.Property4, 4);
						SOL_TEST_EQUAL(Count, 2);
					}
				}
			});
			It("can be returned from a `class` `native_callable` function", [this] {
				int Count = 0;
				{
					verse::native_class_with_native_struct_with_extra_properties* This = NewObject<verse::native_class_with_native_struct_with_extra_properties>(GetTransientPackage());
					verse::native_struct_with_extra_properties Arg;
					Arg.Property1 = 1;
					Arg.Property2 = 2;
#if WITH_VERSE_VM_LAYOUT
					Arg.__VerseOnly_Property3 = FVerseValue(Verse::VValue::FromInt32(3));
#else
                    Arg.__VerseOnly_Property3 = 3;
#endif
					Arg.Property4 = 4;
					Arg.Property5 = FObservablyDestructed(&Count);
					verse::native_struct_with_extra_properties ReturnValue;
					EVerseNativeCallResult Validity = This->TestIO(EXEC_CONTEXT, Arg, ReturnValue);
					CollectGarbageAsHangDetectionOverhead();
					SOL_TEST_TRUE(Validity == EVerseNativeCallResult::Valid);
					if (Validity == EVerseNativeCallResult::Valid)
					{
						SOL_TEST_EQUAL(ReturnValue.Property1, 1);
						SOL_TEST_EQUAL(ReturnValue.Property2, 2);
#if WITH_VERSE_VM_LAYOUT
						SOL_TEST_EQUAL(ReturnValue.__VerseOnly_Property3, FVerseValue(Verse::VValue::FromInt32(3)));
#else
                        SOL_TEST_EQUAL(ReturnValue.__VerseOnly_Property3, 3);
#endif
						SOL_TEST_EQUAL(ReturnValue.Property4, 4);
						SOL_TEST_EQUAL(Count, 2);
					}
				}
			});
		});

		Describe("A `native` Verse `struct` (VNI)", [this] {
			It("can have extra C++ properties interleaved with Verse-declared properties", [this] {
				SOL_TEST_EQUAL(verse::NativeStructWithExtraProperties_vni::Test(EXEC_CONTEXT, 1, 2, 3, 4), 1 + 2 * 2 + 3 * 3 + 4 * 4);
			});
			It("can have extra C++ properties interleaved with Verse-declared properties in an array", [this] {
				SOL_TEST_TRUE(!!InvokeDecides([&](FDecidesContext DecidesContext) { return verse::NativeStructWithExtraProperties_vni::TestArray(EXEC_CONTEXT, DecidesContext, 5, 1, 2, 3, 4); }));
			});
			It("can have extra C++ properties interleaved with Verse-declared properties in a map", [this] {
				SOL_TEST_TRUE(!!InvokeDecides([&](FDecidesContext DecidesContext) { return verse::NativeStructWithExtraProperties_vni::TestMap(EXEC_CONTEXT, DecidesContext, 5, 1, 2, 3, 4); }));
			});
			It("can have extra C++ properties interleaved with Verse-declared properties in a tuple", [this] {
				SOL_TEST_EQUAL(verse::NativeStructWithExtraProperties_vni::TestTuple(EXEC_CONTEXT, 1, 2, 3, 4), 1 + 2 * 2 + 3 * 3 + 4 * 4);
			});
			It("can have extra C++ properties interleaved with Verse-declared properties in an option", [this] {
				SOL_TEST_EQUAL(verse::NativeStructWithExtraProperties_vni::TestOption(EXEC_CONTEXT, 1, 2, 3, 4), 1 + 2 * 2 + 3 * 3 + 4 * 4);
			});
			It("can have extra C++ properties interleaved with Verse-declared properties in another struct", [this] {
				SOL_TEST_EQUAL(verse::NativeStructWithExtraProperties_vni::TestStruct(EXEC_CONTEXT, 1, 2, 3, 4), 1 * 2 + 2 * 2 * 2 + 3 * 3 * 2 + 4 * 4 * 2 + 2);
			});
			It("can have extra C++ properties interleaved with Verse-declared properties in a class", [this] {
				SOL_TEST_EQUAL(verse::NativeStructWithExtraProperties_vni::TestClass(EXEC_CONTEXT, 1, 2, 3, 4), 1 * 2 + 2 * 2 * 2 + 3 * 3 * 2 + 4 * 4 * 2 + 2);
			});
			It("can be returned from a module `native_callable` function", [this] {
				int Count = 0;
				{
					verse::native_struct_with_extra_properties_vni Arg;
					Arg.Property1 = 1;
					Arg.Property2 = 2;
					Arg.Property3 = 3;
					Arg.Property4 = 4;
					Arg.Property5 = FObservablyDestructed(&Count);
					verse::native_struct_with_extra_properties_vni ReturnValue;
					EVerseNativeCallResult Validity = verse::NativeStructWithExtraProperties_vni::TestIO(EXEC_CONTEXT, Arg, ReturnValue);
					CollectGarbageAsHangDetectionOverhead();
					SOL_TEST_TRUE(Validity == EVerseNativeCallResult::Valid);
					if (Validity == EVerseNativeCallResult::Valid)
					{
						SOL_TEST_EQUAL(ReturnValue.Property1, 1);
						SOL_TEST_EQUAL(ReturnValue.Property2, 2);
						SOL_TEST_EQUAL(ReturnValue.Property3, 3);
						SOL_TEST_EQUAL(ReturnValue.Property4, 4);
						SOL_TEST_EQUAL(Count, 2);
					}
				}
			});
			It("can be returned from a `class` `native_callable` function", [this] {
				int Count = 0;
				{
					verse::native_class_with_native_struct_with_extra_properties_vni* This = NewObject<verse::native_class_with_native_struct_with_extra_properties_vni>(GetTransientPackage());
					verse::native_struct_with_extra_properties_vni Arg;
					Arg.Property1 = 1;
					Arg.Property2 = 2;
					Arg.Property3 = 3;
					Arg.Property4 = 4;
					Arg.Property5 = FObservablyDestructed(&Count);
					verse::native_struct_with_extra_properties_vni ReturnValue;
					EVerseNativeCallResult Validity = This->TestIO(EXEC_CONTEXT, Arg, ReturnValue);
					CollectGarbageAsHangDetectionOverhead();
					SOL_TEST_TRUE(Validity == EVerseNativeCallResult::Valid);
					if (Validity == EVerseNativeCallResult::Valid)
					{
						SOL_TEST_EQUAL(ReturnValue.Property1, 1);
						SOL_TEST_EQUAL(ReturnValue.Property2, 2);
						SOL_TEST_EQUAL(ReturnValue.Property3, 3);
						SOL_TEST_EQUAL(ReturnValue.Property4, 4);
						SOL_TEST_EQUAL(Count, 2);
					}
				}
			});
#if WITH_VERSE_BPVM && UE_WITH_GC_BARRIER
			It("keeps an object it references alive when copied by CopyScriptStruct during incremental reachability analysis", [this] {
				// The per-test content scope guard counts its whole lifetime against the script hang threshold. This test runs
				// no Verse, and its deliberately slow reachability analysis must not be mistaken for a hung script.
				TransientContentScopeGuard.Reset();

				const bool bWasIncrementalReachabilityEnabled = GetIncrementalReachabilityAnalysisEnabled();
				const float PreviousTimeLimit = GetReachabilityAnalysisTimeLimit();
				SetIncrementalReachabilityAnalysisEnabled(true);
				// The smallest possible time limit makes sure reachability analysis is still pending after CollectGarbage returns.
				SetReachabilityAnalysisTimeLimit(FLT_MIN);

				// Both boxes exist before the collection starts and are only ever referenced from the stack, which the garbage
				// collector does not scan, so each one survives only if a barrier marks it while reachability analysis is pending.
				verse::my_native_box_class* CopiedByCopyScriptStruct = NewObject<verse::my_native_box_class>(GetTransientPackage());
				verse::my_native_box_class* CopiedByAssignment = NewObject<verse::my_native_box_class>(GetTransientPackage());
				TWeakObjectPtr<verse::my_native_box_class> WeakCopiedByCopyScriptStruct = CopiedByCopyScriptStruct;
				TWeakObjectPtr<verse::my_native_box_class> WeakCopiedByAssignment = CopiedByAssignment;

				bool bCopiedWhileReachabilityAnalysisPending = false;
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, false);
				if (IsIncrementalReachabilityAnalysisPending())
				{
					const verse::my_native_aro_struct Source(CopiedByCopyScriptStruct);
					verse::my_native_aro_struct Destination;
					StaticStruct<verse::my_native_aro_struct>()->CopyScriptStruct(&Destination, &Source);

					// Control: the struct's own copy assignment stores the TNonNullPtr without a barrier.
					const verse::my_native_aro_struct AssignmentSource(CopiedByAssignment);
					verse::my_native_aro_struct AssignmentDestination;
					AssignmentDestination = AssignmentSource;

					bCopiedWhileReachabilityAnalysisPending = true;
				}

				SetReachabilityAnalysisTimeLimit(PreviousTimeLimit);
				while (IsIncrementalReachabilityAnalysisPending())
				{
					PerformIncrementalReachabilityAnalysis(GetReachabilityAnalysisTimeLimit());
				}
				if (IsIncrementalPurgePending())
				{
					IncrementalPurgeGarbage(false);
				}
				SetIncrementalReachabilityAnalysisEnabled(bWasIncrementalReachabilityEnabled);

				SOL_TEST_TRUE(bCopiedWhileReachabilityAnalysisPending);
				SOL_TEST_TRUE(WeakCopiedByCopyScriptStruct.IsValid());
				SOL_TEST_TRUE(!WeakCopiedByAssignment.IsValid());
			});
#endif
		});

		Describe("An empty `native` Verse `struct` (UHT)", [this] {
			It("can be passed to and from a function", [this] {
				verse::empty_native_struct Arg;
				verse::empty_native_struct ReturnValue;
				EVerseNativeCallResult Validity = verse::EmptyNativeStruct::Test(EXEC_CONTEXT, Arg, ReturnValue);
				SOL_TEST_TRUE(Validity == EVerseNativeCallResult::Valid);
				SOL_TEST_TRUE(sizeof(verse::empty_native_struct) != 0);
			});
			It("can be passed to and from a function inside a `tuple`", [this] {
				verse::tuple<int64, verse::empty_native_struct, int64> Arg{19, verse::empty_native_struct{}, 42};
				verse::tuple<int64, verse::empty_native_struct, int64> Result;
				EVerseNativeCallResult Validity = verse::EmptyNativeStruct::TestTuple(EXEC_CONTEXT, Arg, Result);
				SOL_TEST_TRUE(Validity == EVerseNativeCallResult::Valid);
				if (Validity == EVerseNativeCallResult::Valid)
				{
					SOL_TEST_EQUAL(Result.Get<0>(), 19);
					SOL_TEST_EQUAL(Result.Get<2>(), 42);
				}
			});
			It("can be passed to and from a function inside an `option`", [this] {
				TOptional<verse::empty_native_struct> Arg{};
				TOptional<verse::empty_native_struct> Result;
				EVerseNativeCallResult Validity = verse::EmptyNativeStruct::TestOption(EXEC_CONTEXT, Arg, Result);
				SOL_TEST_TRUE(Validity == EVerseNativeCallResult::Valid);
				if (Validity == EVerseNativeCallResult::Valid)
				{
					SOL_TEST_TRUE(!Result);
				}
				Arg = verse::empty_native_struct{};
				Validity = verse::EmptyNativeStruct::TestOption(EXEC_CONTEXT, Arg, Result);
				SOL_TEST_TRUE(Validity == EVerseNativeCallResult::Valid);
				if (Validity == EVerseNativeCallResult::Valid)
				{
					SOL_TEST_TRUE(!!Result);
				}
			});
		});

		Describe("An empty `native` Verse `struct` (VNI)", [this] {
			It("can be passed to and from a function", [this] {
				verse::empty_native_struct_vni Arg;
				verse::empty_native_struct_vni ReturnValue;
				EVerseNativeCallResult Validity = verse::EmptyNativeStruct_vni::Test(EXEC_CONTEXT, Arg, ReturnValue);
				SOL_TEST_TRUE(Validity == EVerseNativeCallResult::Valid);
				SOL_TEST_TRUE(sizeof(verse::empty_native_struct_vni) != 0);
			});
			It("can be passed to and from a function inside a `tuple`", [this] {
				verse::tuple<int64, verse::empty_native_struct_vni, int64> Arg{19, verse::empty_native_struct_vni{}, 42};
				verse::tuple<int64, verse::empty_native_struct_vni, int64> Result;
				EVerseNativeCallResult Validity = verse::EmptyNativeStruct_vni::TestTuple(EXEC_CONTEXT, Arg, Result);
				SOL_TEST_TRUE(Validity == EVerseNativeCallResult::Valid);
				if (Validity == EVerseNativeCallResult::Valid)
				{
					SOL_TEST_EQUAL(Result.Get<0>(), 19);
					SOL_TEST_EQUAL(Result.Get<2>(), 42);
				}
			});
			It("can be passed to and from a function inside an `option`", [this] {
				TOptional<verse::empty_native_struct_vni> Arg{};
				TOptional<verse::empty_native_struct_vni> Result;
				EVerseNativeCallResult Validity = verse::EmptyNativeStruct_vni::TestOption(EXEC_CONTEXT, Arg, Result);
				SOL_TEST_TRUE(Validity == EVerseNativeCallResult::Valid);
				if (Validity == EVerseNativeCallResult::Valid)
				{
					SOL_TEST_TRUE(!Result);
				}
				Arg = verse::empty_native_struct_vni{};
				Validity = verse::EmptyNativeStruct_vni::TestOption(EXEC_CONTEXT, Arg, Result);
				SOL_TEST_TRUE(Validity == EVerseNativeCallResult::Valid);
				if (Validity == EVerseNativeCallResult::Valid)
				{
					SOL_TEST_TRUE(!!Result);
				}
			});
		});

		Describe("A `native` Verse `class`", [this] {
			It("can have extra C++ properties interleaved with Verse-declared properties", [this] {
				SOL_TEST_EQUAL(verse::NativeClassWithExtraProperties::Test(EXEC_CONTEXT, 1, 2, 3), 1 + 2 * 2 + 3 * 3);
			});
		});

		Describe("A `native` `class` with `var` data", [this] {
			It("can have `var` data read and written", [this] {
				verse::native_class_with_var_data* Arg = NewObject<verse::native_class_with_var_data>(GetTransientPackage());
				Arg->Property.Set(1, Arg);
				TIfNoRuntimeError<int64> Result = verse::NativeClassWithVarData::Test(EXEC_CONTEXT, Arg, 2);
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, 1);
				}
				SOL_TEST_EQUAL(Arg->Property.Get(), 2);
			});

			It("gets properly initialized inside a NewObject<> call", [this] {
				verse::native_class_with_initialized_var_data* BaseClass = NewObject<verse::native_class_with_initialized_var_data>(GetTransientPackage());
				SOL_TEST_EQUAL(BaseClass->BaseProperty.Get(), 42);

				verse::native_derived_class_with_initialized_var_data* DerivedClass = NewObject<verse::native_derived_class_with_initialized_var_data>(GetTransientPackage());
				SOL_TEST_EQUAL(DerivedClass->BaseProperty.Get(), 42);
				SOL_TEST_EQUAL(DerivedClass->DerivedProperty.Get(), 4711);
			});
		});

#if WITH_VERSE_BPVM
		Describe("An `interface` with `var` data used in a `native` class", [this] {
			It("can have `var` data read and written", [this] {
				verse::native_class_with_interface_with_var_data* Arg = NewObject<verse::native_class_with_interface_with_var_data>(GetTransientPackage());
				SOL_TEST_EQUAL(Arg->GetInterfaceValue(), 11); // Default from verse code
				Arg->SetInterfaceValue(1);
				SOL_TEST_EQUAL(Arg->GetInterfaceValue(), 1);
				TIfNoRuntimeError<int64> Result = verse::NativeClassWithInterfaceWithVarData::TestClass(EXEC_CONTEXT, Arg, 2);
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, 1);
				}
				SOL_TEST_EQUAL(Arg->GetInterfaceValue(), 2);
				Result = verse::NativeClassWithInterfaceWithVarData::TestInterface(EXEC_CONTEXT, Arg, 3);
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, 2);
				}
				SOL_TEST_EQUAL(Arg->GetInterfaceValue(), 3);
			});
		});

		Describe("An `interface` with `var` data used in a `native` class with override", [this] {
			It("can have `var` data read and written", [this] {
				verse::native_class_with_interface_with_var_data_override* Arg = NewObject<verse::native_class_with_interface_with_var_data_override>(GetTransientPackage());
				SOL_TEST_EQUAL(Arg->GetInterfaceValue(), 10); // Default from verse code
				Arg->SetInterfaceValue(1);
				SOL_TEST_EQUAL(Arg->GetInterfaceValue(), 1);
				TIfNoRuntimeError<int64> Result = verse::NativeClassWithInterfaceWithVarData::TestClass(EXEC_CONTEXT, Arg, 2);
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, 1);
				}
				SOL_TEST_EQUAL(Arg->GetInterfaceValue(), 2);
				Result = verse::NativeClassWithInterfaceWithVarData::TestInterface(EXEC_CONTEXT, Arg, 3);
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, 2);
				}
				SOL_TEST_EQUAL(Arg->GetInterfaceValue(), 3);
			});
		});

		Describe("An `interface` with `var` data used in a `native` class with native override", [this] {
			It("can have `var` data read and written", [this] {
				verse::native_class_with_interface_with_var_data_native_override* Arg = NewObject<verse::native_class_with_interface_with_var_data_native_override>(GetTransientPackage());
				SOL_TEST_EQUAL(Arg->InterfaceValue.Get(), 9); // Default from verse code
				SOL_TEST_EQUAL(Arg->GetInterfaceValue(), 9);  // access via C++ native function.
				Arg->SetInterfaceValue(1);
				SOL_TEST_EQUAL(Arg->GetInterfaceValue(), 1);
				TIfNoRuntimeError<int64> Result = verse::NativeClassWithInterfaceWithVarData::TestClass(EXEC_CONTEXT, Arg, 2);
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, 1);
				}
				SOL_TEST_EQUAL(Arg->GetInterfaceValue(), 2);
				Result = verse::NativeClassWithInterfaceWithVarData::TestInterface(EXEC_CONTEXT, Arg, 3);
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, 2);
				}
				SOL_TEST_EQUAL(Arg->GetInterfaceValue(), 3);
			});
		});

		Describe("An `interface` with array data used in a `native` class with native tuple override", [this] {
			It("can have data read", [this] {
				verse::native_class_with_interface_with_array_native_override_with_tuple* Arg = NewObject<verse::native_class_with_interface_with_array_native_override_with_tuple>(GetTransientPackage());
				SOL_TEST_EQUAL(Arg->InterfaceValue.Get().Num(), 2); // Default from verse code
				SOL_TEST_EQUAL(Arg->InterfaceValue.Get()[0], 1);
				SOL_TEST_EQUAL(Arg->InterfaceValue.Get()[1], 2);
				SOL_TEST_EQUAL(Arg->GetInterfaceValue(0), 1); // Also access using native C++ method
				SOL_TEST_EQUAL(Arg->GetInterfaceValue(1), 2);
				SOL_TEST_EQUAL(Arg->GetInterfaceValue(2), -3);

				TIfNoRuntimeError<int64> Result = verse::NativeClassWithInterfaceWithVarData::TestClass(EXEC_CONTEXT, Arg, 0);
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, 1);
				}
				Result = verse::NativeClassWithInterfaceWithVarData::TestClass(EXEC_CONTEXT, Arg, 1);
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, 2);
				}
				Result = verse::NativeClassWithInterfaceWithVarData::TestClass(EXEC_CONTEXT, Arg, 2);
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, -1);
				}

				Result = verse::NativeClassWithInterfaceWithVarData::TestInterface(EXEC_CONTEXT, Arg, 0);
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, 1);
				}
				Result = verse::NativeClassWithInterfaceWithVarData::TestInterface(EXEC_CONTEXT, Arg, 1);
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, 2);
				}
				Result = verse::NativeClassWithInterfaceWithVarData::TestInterface(EXEC_CONTEXT, Arg, 2);
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, -2);
				}
			});
		});

		Describe("An `interface` with a native base class value used in a `native` class with native subclass override", [this] {
			It("can have data read", [this] {
				verse::class_with_interface_overriding_with_sub* Arg = NewObject<verse::class_with_interface_overriding_with_sub>(GetTransientPackage());
				// Default from verse code
				SOL_TEST_EQUAL(Arg->Class.Get()->BaseValue, 1);
				SOL_TEST_EQUAL(static_cast<verse::native_sub_class*>(Arg->Class.Get().Get())->SubValue, 2);

				TIfNoRuntimeError<int64> Result = verse::NativeClassWithInterfaceWithVarData::GetClassBaseValue(EXEC_CONTEXT, Arg);
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, 1);
				}
				Result = verse::NativeClassWithInterfaceWithVarData::GetClassSubValue(EXEC_CONTEXT, Arg);
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, 2);
				}

				Result = verse::NativeClassWithInterfaceWithVarData::GetInterfaceBaseValue(EXEC_CONTEXT, Arg);
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, 1);
				}
			});
		});
#endif

		Describe("A `native` function with a single parameter of tuple type", [this] {
			It("can be invoked with a single tuple argument or a series of arguments", [this] {
				verse::tuple<int64, int64> Arg{3, 4};
				SOL_TEST_EQUAL(verse::NativeSingleParamTuple::Test(EXEC_CONTEXT, Arg), 6);
				verse::native_single_param_tuple_object* This = NewObject<verse::native_single_param_tuple_object>(GetTransientPackage());
				SOL_TEST_EQUAL(This->Test(EXEC_CONTEXT, Arg), 6);
			});
		});

		Describe("A `native` tuple member whose native layout differs from a flat layout", [this] {
			// (logic, logic, int) is verse::tuple<bool, bool, int64>.  TNativeTuple nests the elements after the first, so they
			// are at the offsets 0, 8, and 16, while a flat structure has them at 0, 1, and 8.  The values are chosen so that
			// reading an element at the wrong offset can't produce the expected value.
			static constexpr int64 Third = 0x0102030405060708;

			It("written by C++ is read by Verse", [this] {
				verse::native_tuple_layout* Object = NewObject<verse::native_tuple_layout>(GetTransientPackage());
				Object->Value.Set(verse::tuple<bool, bool, int64>{true, true, Third}, Object);

				TIfNoRuntimeError<bool> First = Object->GetFirst(EXEC_CONTEXT);
				TIfNoRuntimeError<bool> Second = Object->GetSecond(EXEC_CONTEXT);
				TIfNoRuntimeError<int64> ThirdResult = Object->GetThird(EXEC_CONTEXT);
				SOL_TEST_TRUE(First.IsSet() && *First);
				SOL_TEST_TRUE(Second.IsSet() && *Second);
				SOL_TEST_TRUE(ThirdResult.IsSet());
				if (ThirdResult.IsSet())
				{
					SOL_TEST_EQUAL(*ThirdResult, Third);
				}
			});

			It("written by Verse is read by C++", [this] {
				verse::native_tuple_layout* Object = NewObject<verse::native_tuple_layout>(GetTransientPackage());
				Object->SetValue(EXEC_CONTEXT, true, true, Third);

				const verse::tuple<bool, bool, int64>& Value = Object->Value.Get();
				SOL_TEST_TRUE(Value.Get<0>());
				SOL_TEST_TRUE(Value.Get<1>());
				SOL_TEST_EQUAL(Value.Get<2>(), Third);
			});
		});

		Describe("A `native` function with a parameter named `T`", [this] {
			It("can be invoked", [this] {
				SOL_TEST_EQUAL(verse::NativeFunctionWithParamNamedT::Test(EXEC_CONTEXT, 19), 19);
			});
		});

		Describe("A `native` `struct` containing a `string` (UHT)", [this] {
			It("shouldn't trigger a warning when preparing the corresponding C++ operations", [this] {
				verse::native_struct_with_string Arg;
				Arg.Property = "hello";
				verse::native_struct_with_string Result;
				EVerseNativeCallResult Validity = verse::NativeStructWithString::Test(EXEC_CONTEXT, Arg, Result);
				SOL_TEST_TRUE(Validity == EVerseNativeCallResult::Valid);
				if (Validity == EVerseNativeCallResult::Valid)
				{
					SOL_TEST_EQUAL(Arg.Property, Result.Property);
				}
			});
		});

		Describe("A `native` `struct` containing a `string` (VNI)", [this] {
			It("shouldn't trigger a warning when preparing the corresponding C++ operations", [this] {
				verse::native_struct_with_string_vni Arg;
				Arg.Property = "hello";
				verse::native_struct_with_string_vni Result;
				EVerseNativeCallResult Validity = verse::NativeStructWithString_vni::Test(EXEC_CONTEXT, Arg, Result);
				SOL_TEST_TRUE(Validity == EVerseNativeCallResult::Valid);
				if (Validity == EVerseNativeCallResult::Valid)
				{
					SOL_TEST_EQUAL(Arg.Property, Result.Property);
				}
			});
		});

		Describe("A `native` function with named parameters (UHT)", [this] {
			It("can be invoked using the default value", [this] {
				TIfNoRuntimeError<verse::string> Result = verse::NativeNamed::Test(EXEC_CONTEXT, "world", {});
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, "hello, world!");
				}
			});
			It("can be invoked with a non-default value", [this] {
				TIfNoRuntimeError<verse::string> Result = verse::NativeNamed::Test(EXEC_CONTEXT, "world", {"?"});
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, "hello, world?");
				}
			});
			It("can be invoked as a method", [this] {
				verse::native_named* This = NewObject<verse::native_named>(GetTransientPackage());
				TIfNoRuntimeError<verse::string> Result = This->Test(EXEC_CONTEXT, "world", {});
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, "hello, world!");
				}
			});
			It("can be invoked in a manner similar to `screen_log`", [this] {
				TIfNoRuntimeError<verse::string> Result = verse::NativeNamed::LoggerTest(EXEC_CONTEXT, "message");
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, "message");
				}
			});
			It("receives default arguments when it is <suspends>", [this] {
				FVerseTask Task = verse::NativeNamed::TestAsync(EXEC_CONTEXT);
				SOL_TEST_TRUE(Task.Completed().IsSet());
				SOL_TEST_EQUAL(Task.GetResult<verse::string>(), "hello, world! grr, world!!");
			});
		});

		Describe("A `native` function with named parameters (VNI)", [this] {
			It("can be invoked using the default value", [this] {
				TIfNoRuntimeError<verse::string> Result = verse::NativeNamed_vni::Test(EXEC_CONTEXT, "world", {});
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, "hello, world!");
				}
			});
			It("can be invoked with a non-default value", [this] {
				TIfNoRuntimeError<verse::string> Result = verse::NativeNamed_vni::Test(EXEC_CONTEXT, "world", {"?"});
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, "hello, world?");
				}
			});
			It("can be invoked as a method", [this] {
				verse::native_named* This = NewObject<verse::native_named>(GetTransientPackage());
				TIfNoRuntimeError<verse::string> Result = This->Test(EXEC_CONTEXT, "world", {});
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, "hello, world!");
				}
			});
			It("can be invoked in a manner similar to `screen_log`", [this] {
				TIfNoRuntimeError<verse::string> Result = verse::NativeNamed_vni::LoggerTest(EXEC_CONTEXT, "message");
				SOL_TEST_TRUE(Result.IsSet());
				if (Result.IsSet())
				{
					SOL_TEST_EQUAL(*Result, "message");
				}
			});
			It("receives default arguments when it is <suspends>", [this] {
				FVerseTask Task = verse::NativeNamed_vni::TestAsync(EXEC_CONTEXT);
				SOL_TEST_TRUE(Task.Completed().IsSet());
				SOL_TEST_EQUAL(Task.GetResult<verse::string>(), "hello, world! grr, world!!");
			});
		});
	});

	Describe("Native class binding dependency cycles", [this]() {
		It("Separate UClass linking and CDO construction", [this]() {
			verse::weapon* Weapon = NewObject<verse::weapon>();
			SOL_TEST_TRUE(Weapon->Device != nullptr);
			SOL_TEST_TRUE(Weapon->Device->IsA<verse::device>());
			SOL_TEST_TRUE(!Weapon->Device->HasAnyFlags(RF_ArchetypeObject));
		});

		It("Effect token threading", [this]() {
			verse::rankings* Rankings = NewObject<verse::rankings>();
			SOL_TEST_EQUAL(Rankings->One->X, 50);
			SOL_TEST_EQUAL(Rankings->Two->X, 100);
		});

		It("<converges> and the effect token", [this]() {
			verse::capsule* Capsule = NewObject<verse::capsule>();
			SOL_TEST_TRUE(Capsule->Profile != nullptr);
			SOL_TEST_TRUE(Capsule->Profile->IsA<verse::collision_profile>());
		});

		It("Interface forward reference", [this]() {
			UClass* Class = verse::test_transitive_impl_forward_reference::StaticClass();
			UClass* Interface = verse::test_interface_vni::StaticClass();
			SOL_TEST_TRUE(Class->ImplementsInterface(Interface));
		});
	});

	Describe("Runtime error handling", [this]() {
		BeforeEach([this]() {
			ScopeAndErrorObjToKill->Reset(NewObject<verse::runtime_error_test_class>(GetTransientPackage()));
			ScopeAndErrorObjNotKilled->Reset(NewObject<verse::runtime_error_test_class>(GetTransientPackage()));
		});

		It("Runtime errors should stop further code from running in the same content scope", [this]() {
			verse::FExecutionContext ActiveContext = verse::FExecutionContext::GetActiveContext();

			verse::FContentScopeGuard ToKillScope(ScopeAndErrorObjToKill->Scope);
			ScopeAndErrorObjToKill->RuntimeErrorTest->SetValue(ActiveContext, 42);
			TIfNoRuntimeError<int64> WrappedResult = ScopeAndErrorObjToKill->RuntimeErrorTest->GetValue(ActiveContext);
			SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(WrappedResult, 42);

			// After triggering an error in this ContentScope, we should not execute any more code if we use the same ContentScope
			FVerseErrorLogs::Suppress();
			ScopeAndErrorObjToKill->RuntimeErrorTest->TriggerRuntimeError(ActiveContext);
			FVerseErrorLogs::Unsuppress();

			WrappedResult = ScopeAndErrorObjToKill->RuntimeErrorTest->GetValue(ActiveContext);
			SOL_TEST_TRUE(!WrappedResult.IsSet());

			// But with a different scope, it should be fine.
			{
				verse::FExecutionContext ChildContext = verse::FExecutionContext::GetActiveContext();

				verse::FContentScopeGuard NotKilledScoped(ScopeAndErrorObjNotKilled->Scope);
				ScopeAndErrorObjNotKilled->RuntimeErrorTest->SetValue(ChildContext, 44);
				WrappedResult = ScopeAndErrorObjNotKilled->RuntimeErrorTest->GetValue(ChildContext);
			}
			SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(WrappedResult, 44);

			// Now let's try running some code in the terminated scope and then resetting the termination state and peeking in to
			// ensure that the code we ran while it was terminated had no effect
			ScopeAndErrorObjToKill->RuntimeErrorTest->SetValue(ActiveContext, 12);
			WrappedResult = ScopeAndErrorObjToKill->RuntimeErrorTest->GetValue(ActiveContext);
			SOL_TEST_TRUE(!WrappedResult.IsSet());

			ScopeAndErrorObjToKill->Scope->ResetTerminationState();
			WrappedResult = ScopeAndErrorObjToKill->RuntimeErrorTest->GetValue(ActiveContext);
			SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(WrappedResult, 42);
		});

		It("Test cancellation of tasks", [this]() {
			verse::FExecutionContext ActiveContext = verse::FExecutionContext::GetActiveContext();

			verse::FContentScopeGuard ScopedContext(ScopeAndErrorObjToKill->Scope);

			// Simple SetValue gets us to 42
			ScopeAndErrorObjToKill->RuntimeErrorTest->SetValue(ActiveContext, 42);
			TIfNoRuntimeError<int64> WrappedResult = ScopeAndErrorObjToKill->RuntimeErrorTest->GetValue(ActiveContext);
			SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(WrappedResult, 42);

			// Executing without triggering an error for 10 ticks results leaves the value unchanged because the script doesn't tick long enough to set the requested value
			ScopeAndErrorObjToKill->RuntimeErrorTest->TestWithCoroutinesNoError(ActiveContext, 50, /*ticks=*/10);
			WrappedResult = ScopeAndErrorObjToKill->RuntimeErrorTest->GetValue(ActiveContext);
			SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(WrappedResult, 42);

			// Executing without triggering an error for 50 ticks results in the value being set to twenty through a deferred subtask
			ScopeAndErrorObjToKill->RuntimeErrorTest->TestWithCoroutinesNoError(ActiveContext, 50, /*ticks=*/50);
			WrappedResult = ScopeAndErrorObjToKill->RuntimeErrorTest->GetValue(ActiveContext);
			SOL_TEST_VAL_WAS_RETURNED_AND_EQUALS(WrappedResult, 20);

			// Executing WITH an error after 0 ticks results in the value staying 42
			ScopeAndErrorObjToKill->RuntimeErrorTest->SetValue(ActiveContext, 42);
			FVerseErrorLogs::Suppress();
			ScopeAndErrorObjToKill->RuntimeErrorTest->TestRuntimeErrorsWithCoroutines(ActiveContext, 50, /*ticks=*/0);
			FVerseErrorLogs::Unsuppress();
			ScopeAndErrorObjToKill->RuntimeErrorTest->GetValue(ActiveContext);
			SOL_TEST_EQUAL(ScopeAndErrorObjToKill->RuntimeErrorTest->TestInteger.Get(), 42);
			ScopeAndErrorObjToKill->Scope->ResetTerminationState();

			// Executing WITH an error after just 5 ticks results in the value remaining unchanged (42)
			FVerseErrorLogs::Suppress();
			ScopeAndErrorObjToKill->RuntimeErrorTest->TestRuntimeErrorsWithCoroutines(ActiveContext, 50, /*ticks=*/5);
			FVerseErrorLogs::Unsuppress();
			SOL_TEST_TRUE(!ScopeAndErrorObjToKill->Scope->HasActiveTasks());
			SOL_TEST_EQUAL(ScopeAndErrorObjToKill->RuntimeErrorTest->TestInteger.Get(), 42);
			ScopeAndErrorObjToKill->Scope->ResetTerminationState();

			// Executing WITH an error after 25 ticks STILL results in the value remaining unchanged (42), because failure at the top level is still failure
			FVerseErrorLogs::Suppress();
			ScopeAndErrorObjToKill->RuntimeErrorTest->TestRuntimeErrorsWithCoroutines(ActiveContext, 50, /*ticks=*/25);
			FVerseErrorLogs::Unsuppress();
			SOL_TEST_TRUE(!ScopeAndErrorObjToKill->Scope->HasActiveTasks());
#if WITH_VERSE_VM
			SOL_TEST_EQUAL(ScopeAndErrorObjToKill->RuntimeErrorTest->TestInteger.Get(), 42);
#endif
		});

		It("Runtime errors should propagate through intermediate native functions", [this]() {
			verse::FContentScopeGuard ScopedContext(ScopeAndErrorObjToKill->Scope);

			// call into a verse function, that calls into a native function, that calls a verse function that trips a runtime error
			FVerseErrorLogs::Suppress();
			TIfNoRuntimeError<int64> WrappedResult = ScopeAndErrorObjToKill->RuntimeErrorTest->MixedStackRuntimeErrorTest_Verse(verse::FExecutionContext::GetActiveContext());
			FVerseErrorLogs::Unsuppress();
			SOL_TEST_TRUE(!WrappedResult.IsSet());
		});
	});

	Describe("a task handle (Common)", [this] {
		It("should mark its closure", [this] {
			int64 RetVal = 0;
			FVerseTask Task = verse::SuspendsLoop::F(EXEC_CONTEXT, 5);
			CollectGarbageAsHangDetectionOverhead();
			for (int I = 0; I != 5; ++I)
			{
				verse::CoroUtils::Tick(1);
				if (Task.Completed().IsSet())
				{
					RetVal = Task.GetResult<int64>();
				}
				CollectGarbageAsHangDetectionOverhead();
			}
			SOL_TEST_EQUAL(RetVal, 5);
		});

		It("should run deferred Await hooks", [this] {
			int64 RetVal = 0;
			FVerseTask Task = verse::SuspendsLoop::F(EXEC_CONTEXT, 3);
			bool bFinished = false;
			Task.Await(verse::FExecutionContext::GetActiveContext(), [&bFinished](const FVerseTask InFinishedTask) {
				bFinished = true;
			});
			for (int I = 0; I != 5; ++I)
			{
				verse::CoroUtils::Tick(1);
				SOL_TEST_EQUAL(bFinished, Task.Completed().IsSet());
				if (Task.Completed().IsSet())
				{
					RetVal = Task.GetResult<int64>();
				}
			}
			SOL_TEST_EQUAL(RetVal, 3);
		});

		It("should run deferred Await hooks when cancelled", [this] {
			int64 RetVal = -1;
			FVerseTask Task = verse::SuspendsLoop::F(EXEC_CONTEXT, 4);
			bool bFinished = false;
			Task.Await(verse::FExecutionContext::GetActiveContext(), [&bFinished](const FVerseTask InFinishedTask) {
				bFinished = true;
			});
			for (int I = 0; I != 5; ++I)
			{
				verse::CoroUtils::Tick(1);
				if (I == 2)
				{
					Task.Cancel(verse::FExecutionContext::GetActiveContext());
				}
				SOL_TEST_TRUE(!Task.Completed().IsSet());
				SOL_TEST_EQUAL(bFinished, !Task.Active().IsSet());
				if (Task.Completed().IsSet())
				{
					RetVal = Task.GetResult<int64>();
				}
			}
			SOL_TEST_EQUAL(RetVal, -1);
		});

		It("should reinstall its content scope when cancelled", [this] {
			// This test sets up and tears down its own content scope.
			TransientContentScopeGuard.Reset();
			TSharedRef<verse::FContentScope> ContentScope = verse::MakeContentScope(NewObject<verse::my_class>(GetTransientPackage()));

			// Spawn a task with a content scope installed, then uninstall it.
			FVerseTask Task;
			{
				verse::FContentScopeGuard ScopeGuard(ContentScope);
				Task = verse::SuspendsLoop::G(EXEC_CONTEXT);
			}

			// Cancel the task, whose `defer` will spawn another task and then call WaitTicks.
			// This will crash if there is no content scope installed.
			Task.Cancel(EXEC_CONTEXT);

			verse::FContentScopeGuard::ScheduleTerminateContentScope(ContentScope);
		});
	});

	Describe("a task handle (UHT)", [this] {
		It("should survive GC when using a TStrongVerseCall", [this] {
			// Start the call and let is suspend
			SOL_TEST_TRUE(!verse::native_unit_test_lib::SleepDuringGCCall.IsSet());
			SOL_TEST_TRUE(!verse::native_unit_test_lib::bSleepDuringGCTaskAlive);
			FVerseTask Task = ScriptUnitTestLib->AsyncSleepDuringGCCallable(EXEC_CONTEXT);
			SOL_TEST_TRUE(!Task.Completed().IsSet());
			SOL_TEST_TRUE(verse::native_unit_test_lib::SleepDuringGCCall.IsSet());
			SOL_TEST_TRUE(verse::native_unit_test_lib::bSleepDuringGCTaskAlive);

			// Now run GC while the task is suspended
			CollectGarbageAsHangDetectionOverhead();

#if WITH_VERSE_BPVM
			// For BPVM: Check that the task pointer has not been GC'ed
			SOL_TEST_TRUE(Task.IsValid());
#endif
			// For VerseVM: Return from call - this will V_DIE if the VTask has been GC'ed, and if WITH_VERSE_CALL_USE_AFTER_FREE_CHECK is 1
			verse::native_unit_test_lib::SleepDuringGCCall->Return(EXEC_CONTEXT);
			SOL_TEST_TRUE(!verse::native_unit_test_lib::bSleepDuringGCTaskAlive);
			verse::native_unit_test_lib::SleepDuringGCCall.Reset();

			CollectGarbageAsHangDetectionOverhead();
		});
	});

	Describe("a task handle (VNI)", [this] {
		It("should survive GC when using a TStrongVerseCall", [this] {
			// Start the call and let is suspend
			SOL_TEST_TRUE(!verse::native_unit_test_lib_vni::SleepDuringGCCall.IsSet());
			SOL_TEST_TRUE(!verse::native_unit_test_lib_vni::bSleepDuringGCTaskAlive);
			FVerseTask Task = ScriptUnitTestLib_vni->SleepDuringGCCallable(EXEC_CONTEXT);
			SOL_TEST_TRUE(!Task.Completed().IsSet());
			SOL_TEST_TRUE(verse::native_unit_test_lib_vni::SleepDuringGCCall.IsSet());
			SOL_TEST_TRUE(verse::native_unit_test_lib_vni::bSleepDuringGCTaskAlive);

			// Now run GC while the task is suspended
			CollectGarbageAsHangDetectionOverhead();

#if WITH_VERSE_BPVM
			// For BPVM: Check that the task pointer has not been GC'ed
			SOL_TEST_TRUE(Task.IsValid());
#endif
			// For VerseVM: Return from call - this will V_DIE if the VTask has been GC'ed, and if WITH_VERSE_CALL_USE_AFTER_FREE_CHECK is 1
			verse::native_unit_test_lib_vni::SleepDuringGCCall->Return(EXEC_CONTEXT);
			SOL_TEST_TRUE(!verse::native_unit_test_lib_vni::bSleepDuringGCTaskAlive);
			verse::native_unit_test_lib_vni::SleepDuringGCCall.Reset();

			CollectGarbageAsHangDetectionOverhead();
		});
	});

	Describe("a defer block", [this] {
		It("should not run in the event of a runtime error", [this] {
			verse::int_ref* Ref = NewObject<verse::int_ref>(GetTransientPackage());
			FVerseErrorLogs::Suppress();
			FVerseTask Task = verse::RuntimeErrorWithDefer::Main(EXEC_CONTEXT, Ref);
			FVerseErrorLogs::Unsuppress();
			SOL_TEST_TRUE(!Task.Completed().IsSet());
			SOL_TEST_EQUAL(Ref->Contents.Get(), 0);
		});
	});

	Describe("a `weak_map`", [this] {
		It("should be represented as a `TMap`", [this] {
			TMap<int64, int64> Arg{
				{1, 2},
				{3, 4}
            };
			TIfNoRuntimeError<TMap<int64, int64>> Result = verse::WeakMap::Identity(EXEC_CONTEXT, Arg);
			SOL_TEST_TRUE(Result.IsSet());
			if (Result.IsSet())
			{
				SOL_TEST_EQUAL(Result->Num(), 2);
				{
					auto Found = Result->Find(1);
					SOL_TEST_TRUE(!!Found);
					if (Found)
					{
						SOL_TEST_EQUAL(*Found, 2);
					}
				}
				{
					auto Found = Result->Find(3);
					SOL_TEST_TRUE(!!Found);
					if (Found)
					{
						SOL_TEST_EQUAL(*Found, 4);
					}
				}
			}
		});
	});

	Describe("TNativeSubtype::TryCreate", [this] {
		It("should validate castable subtypes without asserting on invalid, unlinked, or parametric classes", [this] {
			using FObjectSubtype = Verse::TNativeCastableSubtype<UObject>;
			using FBaseSubtype = Verse::TNativeCastableSubtype<verse::test_inheritance_object_vni>;

			// Null class -> unset
			SOL_TEST_TRUE(!FObjectSubtype::TryCreate(nullptr).IsSet());
			SOL_TEST_TRUE(!FBaseSubtype::TryCreate(nullptr).IsSet());

			// Non-child class -> unset
			SOL_TEST_TRUE(!FBaseSubtype::TryCreate(verse::my_class::StaticClass()).IsSet());

			// Valid non-parametric UVerseClass child -> set on both BPVM and VVM
			UClass* ValidChildClass = verse::test_inheritance_object_child_vni::StaticClass();
			SOL_TEST_NOT_NULL(Cast<UVerseClass>(ValidChildClass));
			{
				TOptional<FObjectSubtype> AsObject = FObjectSubtype::TryCreate(ValidChildClass);
				SOL_TEST_TRUE(AsObject.IsSet());
				if (AsObject.IsSet())
				{
					SOL_TEST_TRUE(AsObject->IsValid());
					SOL_TEST_EQUAL(AsObject->AsUEClassChecked(), ValidChildClass);
				}

				TOptional<FBaseSubtype> AsBase = FBaseSubtype::TryCreate(ValidChildClass);
				SOL_TEST_TRUE(AsBase.IsSet());
				if (AsBase.IsSet())
				{
					SOL_TEST_TRUE(AsBase->IsValid());
					SOL_TEST_EQUAL(AsBase->AsUEClassChecked(), ValidChildClass);
				}
			}

			// Transient unlinked UVerseClass child (Class.Get() == nullptr on VVM)
			UVerseClass* UnlinkedChild = NewObject<UVerseClass>(GetTransientPackage());
			UnlinkedChild->SetSuperStruct(verse::test_inheritance_object_vni::StaticClass());
			{
				TOptional<FObjectSubtype> AsObject = FObjectSubtype::TryCreate(UnlinkedChild);
				TOptional<FBaseSubtype> AsBase = FBaseSubtype::TryCreate(UnlinkedChild);
#if WITH_VERSE_BPVM
				SOL_TEST_TRUE(AsObject.IsSet());
				SOL_TEST_TRUE(AsBase.IsSet());
				if (AsBase.IsSet())
				{
					SOL_TEST_EQUAL(AsBase->AsUEClassChecked(), static_cast<UClass*>(UnlinkedChild));
				}
#else
				SOL_TEST_TRUE(!AsObject.IsSet());
				SOL_TEST_TRUE(!AsBase.IsSet());
#endif
			}

			// Parametric UVerseClass children -> unset without hitting check(IsValid()) on both BPVM and VVM
			UVerseClass* ParametricChild = NewObject<UVerseClass>(GetTransientPackage());
			ParametricChild->SetSuperStruct(verse::test_inheritance_object_vni::StaticClass());
			ParametricChild->SolClassFlags |= VCLASS_Parametric;
			SOL_TEST_TRUE(!FObjectSubtype::TryCreate(ParametricChild).IsSet());
			SOL_TEST_TRUE(!FBaseSubtype::TryCreate(ParametricChild).IsSet());

			UVerseClass* CastableParametricChild = NewObject<UVerseClass>(GetTransientPackage());
			CastableParametricChild->SetSuperStruct(verse::test_inheritance_object_vni::StaticClass());
			CastableParametricChild->SolClassFlags |= VCLASS_Castable | VCLASS_Parametric;
			SOL_TEST_TRUE(!FObjectSubtype::TryCreate(CastableParametricChild).IsSet());
			SOL_TEST_TRUE(!FBaseSubtype::TryCreate(CastableParametricChild).IsSet());

			// Un-imported non-Verse UClass* -> unset on VVM without V_DIE_UNLESS(ImportedType)
			{
				TOptional<FObjectSubtype> Unimported = FObjectSubtype::TryCreate(UPackage::StaticClass());
#if WITH_VERSE_BPVM
				SOL_TEST_TRUE(Unimported.IsSet());
				if (Unimported.IsSet())
				{
					SOL_TEST_EQUAL(Unimported->AsUEClassChecked(), UPackage::StaticClass());
				}
#else
				SOL_TEST_TRUE(!Unimported.IsSet());
#endif
			}

			UnlinkedChild->MarkAsGarbage();
			ParametricChild->MarkAsGarbage();
			CastableParametricChild->MarkAsGarbage();
		});
	});

#if WITH_VERSE_BPVM
	Describe("a concrete class`", [this] {
		It("should have the VCLASS_Concrete flag set on it", [this] {
			UPackage* Package = FindObjectChecked<UPackage>(nullptr, TEXT("/Engine/_Verse/VNI/VerseRuntimeTests"));
			UVerseClass* MyConcreteClass = FindObjectChecked<UVerseClass>(Package, TEXT("my_concrete_class"));
			SOL_TEST_TRUE(!!MyConcreteClass);
			if (MyConcreteClass)
			{
				SOL_TEST_TRUE(MyConcreteClass->IsConcrete());
			}
			// Also, no property should be required
			for (TFieldIterator<FProperty> PropertyIt(MyConcreteClass); PropertyIt; ++PropertyIt)
			{
				SOL_TEST_TRUE(!(PropertyIt->PropertyFlags & CPF_RequiredParm));
			}
		});
	});

	Describe("a non-concrete class`", [this] {
		It("should not have the VCLASS_Concrete flag set on it", [this] {
			UPackage* Package = FindObjectChecked<UPackage>(nullptr, TEXT("/Engine/_Verse/VNI/VerseRuntimeTests"));
			UVerseClass* MyNonconcreteClass = FindObjectChecked<UVerseClass>(Package, TEXT("my_nonconcrete_class"));
			SOL_TEST_TRUE(!!MyNonconcreteClass);
			if (MyNonconcreteClass)
			{
				SOL_TEST_TRUE(!MyNonconcreteClass->IsConcrete());
			}
			// Also, only the "Bar" property should be required
			for (TFieldIterator<FProperty> PropertyIt(MyNonconcreteClass); PropertyIt; ++PropertyIt)
			{
				SOL_TEST_TRUE(!!(PropertyIt->PropertyFlags & CPF_RequiredParm) == (PropertyIt->GetName() == TEXT("__verse_0x3227FA7A_Bar")));
			}
		});
	});
#endif

	AfterEach([this]() {
		ScopeAndErrorObjToKill.Reset();
		ScopeAndErrorObjNotKilled.Reset();
		TransientContentScopeGuard.Reset();

		if (verse::native_unit_test_lib::TestInst)
		{
			verse::native_unit_test_lib::TestInst->RemoveFromRoot();
			verse::native_unit_test_lib::TestInst->MarkAsGarbage();
			verse::native_unit_test_lib::TestInst = nullptr;
		}

		if (verse::native_unit_test_lib_vni::TestInst)
		{
			verse::native_unit_test_lib_vni::TestInst->RemoveFromRoot();
			verse::native_unit_test_lib_vni::TestInst->MarkAsGarbage();
			verse::native_unit_test_lib_vni::TestInst = nullptr;
		}

		if (ScriptUnitTestLib)
		{
			ScriptUnitTestLib->RemoveFromRoot();
			ScriptUnitTestLib->MarkAsGarbage();
			ScriptUnitTestLib.Release();
		}

		if (ScriptUnitTestLib_vni)
		{
			ScriptUnitTestLib_vni->RemoveFromRoot();
			ScriptUnitTestLib_vni->MarkAsGarbage();
			ScriptUnitTestLib_vni.Release();
		}

		SolarisEnv.Reset();
		SolarisModule = nullptr;

		VerseRuntimeTestsCpp::ResetGlobalProgramAndExitFrankenGCContext();
	});
}
