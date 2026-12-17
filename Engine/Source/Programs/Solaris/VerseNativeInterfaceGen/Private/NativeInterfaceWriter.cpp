// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NativeInterfaceWriter.h"
#include "uLang/Common/Algo/AnyOf.h"
#include "uLang/Common/Containers/Map.h"
#include "uLang/Common/Text/FilePathUtils.h"
#include "uLang/Common/Text/StringUtils.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/SemanticEnumeration.h"
#include "uLang/Semantics/SemanticTypes.h"
#include "uLang/Semantics/TypeVariable.h"
#include "DiagnosticsProxy.h"
#include "UhtSpecifiers.h"

namespace
{

//-------------------------------------------------------------------------------------------------
bool EmitOptionalComma(bool bNeedsComma, FVniBlockWriter& Writer)
{
	if (bNeedsComma)
	{
		Writer << ", ";
	}
	return true;
}

// TODO - Once the initial version that doesn't change the output is checked in, remove this and 
// replace with the above.
bool EmitOptionalCommaNoSpace(bool bNeedsComma, FVniBlockWriter& Writer)
{
	if (bNeedsComma)
	{
		Writer << ',';
	}
	return true;
}

//-------------------------------------------------------------------------------------------------
static const char* WhatAmI(const uLang::CModulePart& Definition)
{
	return "Module";
}

static const char* WhatAmI(const uLang::CClass& Definition)
{
	switch (Definition.GetClassKind())
	{
	case uLang::EClassKind::Class: return "Class";
	case uLang::EClassKind::Struct: return "Struct";
	case uLang::EClassKind::Interface: return "Interface";
	default: ULANG_UNREACHABLE();
	}
}

static const char* WhatAmI(const uLang::CEnumeration& Definition)
{
	return "Enum";
}

//-------------------------------------------------------------------------------------------------
template<typename ULangType>
static void WriteHeader(const ULangType& Type, bool bIsBegin, FVniBlockWriter& Writer)
{
	const char* Name = GetScope(Type).GetScopeName().AsCString();
	const char* What = WhatAmI(Type);

	if (bIsBegin)
	{
		Writer.WriteFormattedLine(
			"/******************************************************************************/"
			"\n/*  Begin %s %s  */\n"
			"/******************************************************************************/",
			Name,
			What
		);
	}
	else
	{
		Writer.WriteFormattedLine(
			"/******************************************************************************/"
			"\n/*  End %s  */\n"
			"/******************************************************************************/\n",
			What
		);
	}
}

//-------------------------------------------------------------------------------------------------
static void StartScope(const uLang::CScope* ModuleScope, const uLang::CScope* Scope, FVniBlockWriter& CppWriter)
{
	ULANG_VERIFY(ModuleScope && ModuleScope->IsModuleOrSnippet());

	CppWriter << "#define VNI_UEPACKAGE \"";
	if (ULANG_ENSURE(Scope))
	{
		CppWriter << GetUPackagePathForVni(Scope->GetPackage());
	}
	CppWriter << '"' << FVniBlockWriter::EndLine;

	CppWriter << "#define VNI_PACKAGE \"";
	if (ULANG_ENSURE(Scope))
	{
		CppWriter << Scope->GetPackage()->_Name;
	}
	CppWriter << '"' << FVniBlockWriter::EndLine;

	CppWriter << "#define VNI_MODULE \"";
	if (ULANG_ENSURE(ModuleScope))
	{
		// The VersePath to the module
		CppWriter << ModuleScope->GetScopePath('/', uLang::CScope::EPathMode::PrefixSeparator);
	}
	CppWriter << '"' << FVniBlockWriter::EndLine;

	CppWriter << "#define VNI_CPPMODULE ";
	if (ULANG_ENSURE(ModuleScope))
	{
		const uLang::CAstPackage* AstPackage = ModuleScope->GetPackage();
		const Verse::Vst::Package* VstPackage = &AstPackage->GetMappedVstNode()->As<Verse::Vst::Package>();
		ULANG_ENSURE(VstPackage);
		uLang::CUTF8StringView MountPointNameView, CppModuleNameView;
		uLang::FilePathUtils::SplitPath(VstPackage->GetName(), MountPointNameView, CppModuleNameView);
		ULANG_ENSUREF(MountPointNameView.IsFilled() && CppModuleNameView.IsFilled(), "Name of Verse VNI package `%.*s` is not of form `<mount_point_name>/<cpp_module_name>`", VstPackage->GetName().ByteLen(), VstPackage->GetName().Data());
		CppWriter << CppModuleNameView;
	}
	CppWriter << FVniBlockWriter::EndLine;
}

//-------------------------------------------------------------------------------------------------
static void EndScope(FVniBlockWriter& CppWriter)
{
	CppWriter.WriteLine("#undef VNI_UEPACKAGE");
	CppWriter.WriteLine("#undef VNI_PACKAGE");
	CppWriter.WriteLine("#undef VNI_MODULE");
	CppWriter.WriteLine("#undef VNI_CPPMODULE");
}

//-------------------------------------------------------------------------------------------------
template<typename ULangType>
struct FWrapUhtDefinition
{
	FWrapUhtDefinition(const ULangType& InType, const FDefinitionInfo& InInfo, FVniBlockWriter& InUhtWriter)
		: Type(InType)
		, Info(InInfo)
		, UhtWriter(InUhtWriter)
	{
		WriteHeader(Type, true, UhtWriter);
		if (Info.ImportNamespace.IsFilled())
		{
			UhtWriter << "namespace " << Info.ImportNamespace << FVniBlockWriter::EndLine;
			UhtWriter << "{" << FVniBlockWriter::EndLine;
		}
	}

	~FWrapUhtDefinition()
	{
		if (Info.ImportNamespace.IsFilled())
		{
			UhtWriter << "} // namespace " << Info.ImportNamespace << FVniBlockWriter::EndLine;
		}
		WriteHeader(Type, false, UhtWriter);
	}

	const ULangType& Type;
	const FDefinitionInfo& Info;
	FVniBlockWriter& UhtWriter;
};

//-------------------------------------------------------------------------------------------------
void BeginForwardDeclaration(const FDefinitionInfo& Info, FVniBlockWriter& HWriter)
{
	if (Info.ImportNamespace.IsFilled())
	{
		HWriter << "namespace " << Info.ImportNamespace << " { ";
	}
}

//-------------------------------------------------------------------------------------------------
void EndForwardDeclaration(const FDefinitionInfo& Info, FVniBlockWriter& HWriter)
{
	if (Info.ImportNamespace.IsFilled())
	{
		HWriter << "}";
	}
	HWriter << FVniBlockWriter::EndLine;
}

//-------------------------------------------------------------------------------------------------
void WriteVerseUsing(const FDefinitionInfo& Info, FVniBlockWriter& HWriter)
{
	if (Info.ImportType == EImportType::Script && Info.ImportNamespace != "verse")
	{
		HWriter << "namespace verse { using " << Info.VerseName << " = " << Info.QualifiedCppName << "; }" << FVniBlockWriter::EndLine;
	}
}
} // namespace

uLang::CUTF8String GetUPackagePathForVni(const uLang::CAstPackage* Package)
{
	uLang::CUTF8StringBuilder PackagePathNameBuilder;
	const char* PackageName = Package->_Name.AsCString();
	// PackageName is <plugin name>/<module name>, we need /<plugin name>/_Verse/VNI/<module name>
	// Should match the output of Verse::Names::GetUPackagePathForVni
	PackagePathNameBuilder.Append('/');
	for (; *PackageName != '\0'; ++PackageName)
	{
		PackagePathNameBuilder.Append(*PackageName);
		if (*PackageName == '/')
		{
			PackagePathNameBuilder.Append("_Verse/VNI/");
		}
	}
	return PackagePathNameBuilder.MoveToString();
}

/* FNativeInterfaceWriter
 *****************************************************************************/

FNativeInterfaceWriter::FNativeInterfaceWriter(
	const uLang::TSRef<uLang::CSemanticProgram>& InSemProgram,
	const uLang::CUTF8StringView&                InAPIMacro,
	bool                                         bInUseVerseBPVM,
	FDiagnosticsProxy&                           OutDiagnostics
)
	: SemProgram(InSemProgram)
	, APIMacro(InAPIMacro)
	, DeclBlock(ETarget::VNI)
	, DeclCallBlock(ETarget::VNI)
	, ImplBlock(ETarget::VNI)
	, UhtDeclBlock(ETarget::UHT, 1)
	, UhtPrivateDeclBlock(ETarget::UHT, 1)
	, UhtFunctionBlock(ETarget::UHT, 1)
	, InterfaceBlock(ETarget::VNI)
	, InteropBlock(ETarget::VNI)
	, BindingBlock(ETarget::VNI)
	, ThunkBlock(ETarget::VNI)
	, bUseVerseBPVM(bInUseVerseBPVM)
	, Diagnostics(OutDiagnostics)
	, InfoCache(InSemProgram)
{
}

void FNativeInterfaceWriter::WriteModuleClass(
	const uLang::CModulePart* Module, 
	const uLang::TArray<uLang::CFunction*>& NativeModuleFunctions, 
	const uLang::TArray<uLang::CDataDefinition*>& NativeModuleDataDefinitions, 
	IFileWriter& VniFileWriter,
	IFileWriter& UhtFileWriter)
{
	// Similar to WriteClass() - ensure same code path or any changes are kept in synch

	using namespace uLang;
	using FScopedMacro = FVniBlockWriter::FScopedMacro;
	using FScopedIndent = FVniBlockWriter::FScopedIndent;

	FDiagnosticsProxy::FScopedDiagLocus ScopedDiagAst = Diagnostics.PushDiagnosticAst(Module->GetIrNode());

	const FDefinitionInfo& Info = InfoCache.GetInfo(*Module);
	const char* VerseName = Info.VerseName.AsCString();
	const char* CppName = Info.CppName.AsCString();
	const char* CppNamespace = Info.CppNamespace.AsCString();
	const char* MangledVerseName = Info.MangledVerseName.AsCString();

	FVniBlockWriter& HWriter = VniFileWriter.GetCurrentHWriter();
	FVniBlockWriter& CppWriter = VniFileWriter.GetCurrentCppWriter();
	FVniBlockWriter& UhtWriter = UhtFileWriter.GetCurrentHWriter();

	bool bHasCoroutine = false;
	bool bThunkSection = false;

	ThunkBlock.WriteFormattedLine("\nnamespace %s { namespace %s\n{", CppNamespace, VerseName);

	ThunkBlock.WriteFormattedLine("\tinline UVerseClass* ModuleUClass()  { return static_cast<UVerseClass*>(%s::StaticClass()); }\n", CppName);

	FScopedMacro InterfaceMacro = InterfaceBlock.MakeFormattedMacroScope("_V_%s_MODULE_IMPL_API___()", MangledVerseName);
	FScopedMacro InteropMacro = InteropBlock.MakeFormattedMacroScope("_V_%s_MODULE_IMPL_INTEROP___()", MangledVerseName);
	FScopedIndent ImplIndent = ImplBlock.MakeScopedIndent();
	FScopedIndent DeclIndent = DeclBlock.MakeScopedIndent();
	FScopedIndent DeclCallIndent = DeclCallBlock.MakeScopedIndent();

	BindingBlock.WorkingIndent = InteropBlock.WorkingIndent;
	BindingBlock.bInMacroScope = InteropBlock.bInMacroScope;
	{
		FScopedIndent ThunkIndent = ThunkBlock.MakeScopedIndent();

		FScopedIndent BindingFuncIndent = BindingBlock.MakeScopedIndent(/*bEmitBraces =*/true);
		BindingBlock.WriteLine("if (!V_VALIDATE_CLASS_BINDING())");
		{
			FScopedIndent BindingBodyIndent = BindingBlock.MakeScopedIndent(/*bEmitBraces =*/true);
			BindingBlock.WriteLine("return false;");
		}
		BindingBlock.WriteFormattedLine("V_BIND_CLASS(\"%s\");", MangledVerseName);

		for (const uLang::CFunction* Function : NativeModuleFunctions)
		{
			const FFunctionInfo& FunctionInfo = InfoCache.GetInfo(*Function);
			bThunkSection |= FunctionInfo.bNativeCall;
			if (WriteFunction(FunctionInfo))
			{
				bHasCoroutine |= FunctionInfo.bSuspends;
			}
		}

		// Write _all_ data members not just the native ones
		for (const CDataDefinition* DataMember : Module->GetLogicalScope().GetDefinitionsOfKind<CDataDefinition>())
		{
			if (DataMember->_EnclosingScope.GetPackage() == Module->GetIrPackage())
			{
				WriteModuleDataMember(*DataMember);
			}
		}
		BindingBlock.WriteLine("return true;");
	}

	ThunkBlock.WriteLine("}}");

	InteropBlock.WriteFormattedLine("V_BINDING_FUNC()");
	InteropBlock << BindingBlock;
	InteropBlock.WriteLine("V_DEFINE_AUTOBINDING_REGISTRAR();");


	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Write out header
	WriteHeader(*Module, true, HWriter);
	WriteForwardDeclarations(HWriter);

	// If has coroutines then will need `task` class
	if (bHasCoroutine)
	{
		HWriter.WriteLine(R"(#include "VerseTask.h")");
	}

	// Declarations
	// https://jira.it.epicgames.com/browse/SOL-2230 - this should be fully nested set of modules, not just top level - might need to include Verse path too
	HWriter.WriteFormattedLine(R"(
namespace %s { namespace %s
{)", CppNamespace, VerseName);
	HWriter << "\t// Declarations to copy (without *_API) and create implementation bodies" << FVniBlockWriter::EndLine;
	HWriter << DeclBlock;  // Public types such as coroutine task type wrappers and module members
	if (bThunkSection)
	{
		HWriter
			<< FVniBlockWriter::EndLine
			<< "\t// Callable routines with bodies auto-generated"
			<< FVniBlockWriter::EndLine
			<< DeclCallBlock;
	}
	HWriter << "}}" << FVniBlockWriter::EndLine;
	HWriter << FVniBlockWriter::EndLine;
	WriteHeader(*Module, false, HWriter);

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Write out cpp
	static constexpr const char* SuperClassName = "UObject";

	CppWriter.WriteLine(
		"#include \"CoreMinimal.h\""
	);

	CppWriter.WriteLine(
		"#include \"VerseInteropTypes.h\""
	);

	WriteHeader(*Module, true, CppWriter);

	// This is occasionally needed for tuple templates - pop is in EndModule()
	// https://docs.microsoft.com/en-us/cpp/error-messages/compiler-warnings/compiler-warning-level-3-c4686
	//     - possible change in behavior, change in UDT return calling convention
	// 
	// In other words don't give a warning if this:
	//     template verse::tuple<int64, tuple<double, double>>;
	// Is not present before encountering this:
	//    template verse::tuple<int64, tuple<double, double>> GetMyTuple();

	// Purposely not indented, to take advantage of string (indention) formatting
	CppWriter << R"(
// Don't require template specialization instantiation/definition before used as return type
#ifdef _MSC_VER
	#pragma warning(push)
	#pragma warning(disable : 4686)
#endif

)";

	StartScope(Module, Module, CppWriter);

	CppWriter << FVniBlockWriter::EndLine;
	CppWriter << InterfaceBlock << FVniBlockWriter::EndLine;

	CppWriter.WriteFormattedLine("V_DECLARE_CLASS(, %s);", CppName);
	// The module_impl lives in an anonymous namespace (internal linkage) and is both declared and
	// implemented in this same TU, so it must NOT carry the module *_API macro: applying dllexport to
	// an internal-linkage symbol is ill-formed ("must have external linkage when declared 'dllexport'").
	CppWriter.WriteFormattedLine("V_DECLARE_AUTOBINDING_REGISTRAR(%s, );", CppName) << FVniBlockWriter::EndLine;
	CppWriter << InteropBlock << FVniBlockWriter::EndLine;
	CppWriter.WriteLine         ("namespace {");
	CppWriter.WriteFormattedLine("class %s : public %s", CppName, SuperClassName);
	CppWriter.WriteLine         ("{");

	CppWriter.WriteLine         ("public:");
	{
		FScopedIndent PublicIndent = CppWriter.MakeScopedIndent();

		CppWriter.WriteFormattedLine("_V_%s_MODULE_IMPL_API___();", MangledVerseName);
	}

	CppWriter.WriteLine         ("private:");
	{
		FScopedIndent PrivateIndent = CppWriter.MakeScopedIndent();

		CppWriter.WriteFormattedLine("V_VALIDATE_CLASS(%s, %s);", CppName, SuperClassName);
		CppWriter.WriteFormattedLine("V_THISCLASS_CLASS(%s, %s)", CppName, SuperClassName);
		CppWriter.WriteFormattedLine("_V_%s_MODULE_IMPL_INTEROP___();", MangledVerseName);
	}

	CppWriter.WriteLine         ("public:");
	{
		FScopedIndent PublicIndent = CppWriter.MakeScopedIndent();

		CppWriter.WriteFormattedLine("V_UOBJECT_API();");
		CppWriter.WriteLine("V_UOBJECT_BLOCK_CUSTOM_SERIALIZATION();");
	}
	CppWriter.WriteLine("private:");

	CppWriter.WriteLine         ("};");
	CppWriter.WriteLine         ("}");
	CppWriter << FVniBlockWriter::EndLine;

	if (bThunkSection)
	{
		CppWriter << ThunkBlock << FVniBlockWriter::EndLine;
	}

	CppWriter.WriteFormattedLine("V_IMPLEMENT_CLASS(VNI_CPPMODULE, %s, TEXT(\"\"), TEXT(\"%s\"))", CppName, MangledVerseName);

	CppWriter << R"(

#ifdef _MSC_VER
	#pragma warning(pop)
#endif

)";

	WriteHeader(*Module, false, CppWriter);
	EndScope(CppWriter);

	// Write the UHT block
	{
		FWrapUhtDefinition UhtDefinition(*Module, Info, UhtWriter);
		FUhtSpecifiers Specifiers(*SemProgram, Info, *Module);
		Specifiers.Write("VMODULE", true, UhtWriter);
		UhtWriter << "class " << Info.ImportName << " : public UObject" << FVniBlockWriter::EndLine;
		UhtWriter << "{" << FVniBlockWriter::EndLine;
		UhtWriter << "\tGENERATED_BODY()" << FVniBlockWriter::EndLine;
		WriteUhtBlocks(UhtWriter);
		UhtWriter << "};" << FVniBlockWriter::EndLine << FVniBlockWriter::EndLine;
	}

	CommitOutput(Info.ImportType != EImportType::Verse, VniFileWriter);
	CommitOutput(Info.ImportType != EImportType::Script, UhtFileWriter);
	Reset();
	return;
}

// Search all inherited interfaces for data members that need to be added to this class.
// Only scan each interface once.
void FNativeInterfaceWriter::WriteClassDataMembersDueToInterfaces(
	const uLang::CClass& Class,
	uLang::TArray<uLang::CClass*>& InheritedInterfaces,
	const uLang::TArray<const uLang::CDataDefinition*>& ImmediateOverrides,
	uLang::CClass* Interface,
	FVniBlockWriter& DataMemberHasBlock,
	FVniBlockWriter& DataMemberStaticAssertBlock
	)
{
	// Only look for data properties in interfaces that is included for the "First" time, i.e., not in any superclass or through some already done path.
	if (!InheritedInterfaces.Contains(Interface))
	{
		InheritedInterfaces.Add(Interface);
		for (uLang::CClass* SuperInterface : Interface->_SuperInterfaces)
		{
			WriteClassDataMembersDueToInterfaces(Class, InheritedInterfaces, ImmediateOverrides, SuperInterface, DataMemberHasBlock, DataMemberStaticAssertBlock);
		}
		for (uLang::TSRef<uLang::CDataDefinition> DataMember : Interface->GetDefinitionsOfKind<uLang::CDataDefinition>())
		{
			// Don't generate a property that is overridden by the class.
			if (ImmediateOverrides.Contains(DataMember))
			{
				continue;
			}

			WriteClassDataMember(*DataMember, Class, DataMemberHasBlock, DataMemberStaticAssertBlock);
		}
	}
}

void FNativeInterfaceWriter::WriteClass(
	const uLang::CClass& Class,
	IFileWriter& VniFileWriter,
	IFileWriter& UhtFileWriter)
{
	ULANG_ASSERTF(Class.IsNative(), "This should only be called for native types");

	// Similar to WriteModuleClass() - ensure same code path or any changes are kept in synch

	using namespace uLang;
	using FScopedMacro = FVniBlockWriter::FScopedMacro;
	using FScopedIndent = FVniBlockWriter::FScopedIndent;

	FVniBlockWriter& HWriter = VniFileWriter.GetCurrentHWriter();
	FVniBlockWriter& CppWriter = VniFileWriter.GetCurrentCppWriter();
	FVniBlockWriter& UhtWriter = UhtFileWriter.GetCurrentHWriter();

	FDiagnosticsProxy::FScopedDiagLocus ScopedDiagAst = Diagnostics.PushDiagnosticAst(Class.GetIrNode());

	const FDefinitionInfo& Info = InfoCache.GetInfo(Class);
	const char* CppNamespace = Info.CppNamespace.AsCString();
	const char* CppName = Info.CppName.AsCString();
	const char* VerseName = Info.VerseName.AsCString();
	const char* QualifiedCppName = Info.QualifiedCppName.AsCString();
	const char* MangledVerseName = Info.MangledVerseName.AsCString();
	const char* DecoratedVerseName = Info.DecoratedVerseName.AsCString();
	const FDefinitionInfo& SuperInfo = InfoCache.GetSuperClassInfo(Class);

	WriteHeader(Class, true, HWriter);

	const CAstPackage* ClassPackage = Class.GetPackage();

	if (Info.ImportType == EImportType::Script)
	{
		// Declare the translation between the Verse name and the imported name
		WriteClassForward(&Class, HWriter);
		HWriter.WriteLine("");

		if (Class.IsStruct())
		{
			HWriter.WriteFormattedLine("V_DECLARE_IMPORTED_STRUCT(%s, %s, \"%s\", \"%s\")", CppNamespace, CppName, *ClassPackage->_Name, DecoratedVerseName);
		}
	}
	else
	{
		InterfaceBlock << FVniBlockWriter::EndLine;

		FScopedMacro InterfaceMacro = InterfaceBlock.MakeFormattedMacroScope("_V_%s_API___()", MangledVerseName);
		FScopedMacro InteropMacro = InteropBlock.MakeFormattedMacroScope("_V_%s_INTEROP___()", MangledVerseName);
		FScopedIndent ImplIndent = ImplBlock.MakeScopedIndent();
		FScopedIndent DeclIndent = DeclBlock.MakeScopedIndent();

		bool bHasCoroutine = false;

		BindingBlock.WorkingIndent = InteropBlock.WorkingIndent;
		BindingBlock.bInMacroScope = InteropBlock.bInMacroScope;
		FVniBlockWriter DataMemberStaticAssertBlock(BindingBlock, 1);
		FVniBlockWriter DataMemberHasBlock(BindingBlock);

		{
			FScopedIndent BindingFuncIndent = BindingBlock.MakeScopedIndent(/*bEmitBraces =*/true);
			if (Class.IsStruct())
			{
				BindingBlock.WriteLine("if (!V_VALIDATE_STRUCT_BINDING())");
			}
			else
			{
				BindingBlock.WriteLine("if (!V_VALIDATE_CLASS_BINDING())");
			}
			{
				FScopedIndent BindingBodyIndent = BindingBlock.MakeScopedIndent(/*bEmitBraces =*/true);
				BindingBlock.WriteLine("return false;");
			}
			if (Class.IsStruct())
			{
				BindingBlock.WriteFormattedLine("V_BIND_STRUCT(\"%s\");", MangledVerseName);
			}
			else
			{
				BindingBlock.WriteFormattedLine("V_BIND_CLASS(\"%s\");", MangledVerseName);
			}

			for (const CFunction* Function : Class.GetDefinitionsOfKind<CFunction>())
			{
				const FFunctionInfo& FunctionInfo = InfoCache.GetInfo(*Function);
				if (WriteFunction(FunctionInfo))
				{
					bHasCoroutine |= FunctionInfo.bSuspends;
				}
			}

			// Add instances for all DataMembers in interfaces that has their first include here.
			uLang::TArray<uLang::CClass*> InheritedInterfaces;
			uLang::TArray<const uLang::CDataDefinition*> ImmediateOverrides;
			if (Class._Superclass)
			{
				InheritedInterfaces = Class._Superclass->GetImplementedInterfaces();
			}

			uLang::TArray<const uLang::CDataDefinition*> DataMembers;
			for (const uLang::CDataDefinition* DataMember : Class.GetDefinitionsOfKind<CDataDefinition>())
			{
				if (const uLang::CDataDefinition* OverriddenDefinition = DataMember->GetOverriddenDefinition())
				{
					if (uLang::CClass* Interface = OverriddenDefinition->_EnclosingScope.AsClass(uLang::EClassKind::Interface))
					{
						if (!InheritedInterfaces.Contains(Interface))
						{
							// Allow the first class in the hierarchy that inherits from an interfaces to define its properties.
							// TODO: Is this necessary? Or should we just skip these like we do any other inherited property?
							DataMembers.Add(DataMember);
							ImmediateOverrides.Add(OverriddenDefinition);
						}
					}
				}
				else
				{
					// Define properties for new (non-override) definitions.
					DataMembers.Add(DataMember);
				}
			}

			for (CClass* Interface : Class._SuperInterfaces)
			{
				WriteClassDataMembersDueToInterfaces(Class, InheritedInterfaces, ImmediateOverrides, Interface, DataMemberHasBlock, DataMemberStaticAssertBlock);
			}

			for (const CDataDefinition* DataMember : DataMembers)
			{
				WriteClassDataMember(*DataMember, Class, DataMemberHasBlock, DataMemberStaticAssertBlock);
			}

			BindingBlock << DataMemberStaticAssertBlock;

			BindingBlock.WriteLine("return true;");
		}

		InteropBlock << DataMemberHasBlock;
		if (Class.IsStruct())
		{
			// We need to construct an UE struct path name for V_DEFINE_DEFERRED_CPP_STRUCT_OPS
			const uLang::CUTF8String PackagePathName = GetUPackagePathForVni(Class.GetPackage());
			// We're passing the struct path name as TEXT("/Package/Path/Name"), TEXT("ClassName")
			InteropBlock.WriteFormattedLine("V_DEFINE_DEFERRED_CPP_STRUCT_OPS(TEXT(\"%s\"), TEXT(\"%s\"));", PackagePathName.AsCString(), MangledVerseName);
			InteropBlock.WriteFormattedLine("V_DEFINE_STRUCT_TRAITS(%s, %s, %s);", CppNamespace, CppName, *APIMacro);
		}
		InteropBlock.WriteFormattedLine("V_BINDING_FUNC()");
		InteropBlock << BindingBlock;
		InteropBlock.WriteLine("V_DEFINE_AUTOBINDING_REGISTRAR();");

		if (Class._Superclass)
		{
			WorkingClassDependencies.AddUnique(Class._Superclass);
		}

		WriteForwardDeclarations(HWriter);

		const bool bIsTaskClass = &Class == SemProgram->GetTaskClass();

		// If has coroutines then will need `task` class - unless it is already the `task` class
		if (bHasCoroutine && !bIsTaskClass)
		{
			HWriter.WriteLine(R"(#include "VerseTask.h")");
		}

		HWriter << InterfaceBlock;
		HWriter << FVniBlockWriter::EndLine;
		HWriter.WriteFormattedLine("/******* %s -- declaration & implementation stubs for copy ********", QualifiedCppName).WriteLine(" *");
		{
			FVniBlockWriter::FScopedIndent APIIndent = HWriter.MakeScopedIndent();
			HWriter.WriteLine("// Verse API");
		}
		HWriter << DeclBlock;
		HWriter.WriteLine("");
		HWriter << ImplBlock;
		HWriter.WriteLine(" */");
		HWriter << FVniBlockWriter::EndLine;

		WriteClassBody(Class, HWriter, Info, SuperInfo);
		HWriter << FVniBlockWriter::EndLine;

		WriteClassDef(Class, HWriter, Info, SuperInfo);
		HWriter << FVniBlockWriter::EndLine;

		WriteClassImpl(Class, HWriter, Info, SuperInfo);
		HWriter << FVniBlockWriter::EndLine;

		if (Class.IsStruct())
		{
			HWriter.WriteFormattedLine("V_DECLARE_STRUCT(%s, %s)", CppNamespace, CppName);
		}
		else
		{
			HWriter.WriteFormattedLine("V_DECLARE_CLASS(%s, %s)", CppNamespace, CppName);
		}
		HWriter.WriteFormattedLine("V_DECLARE_AUTOBINDING_REGISTRAR(%s, %s)", QualifiedCppName, *APIMacro) << FVniBlockWriter::EndLine;
		if (Class.IsStruct())
		{
			HWriter.WriteFormattedLine("V_DECLARE_STRUCT_TRAITS(%s, %s, \"%s\", \"%s\", %s)", CppNamespace, CppName, *ClassPackage->_Name, DecoratedVerseName, *APIMacro);
		}
		HWriter << InteropBlock << FVniBlockWriter::EndLine;

		StartScope(Class.GetParametricTypeScope().GetParentScope(), &Class.GetLogicalScope(), CppWriter);
		if (Class.IsStruct())
		{
			CppWriter.WriteFormattedLine("V_IMPLEMENT_STRUCT(VNI_CPPMODULE, %s, TEXT(\"%s\"), TEXT(\"%s\"))", QualifiedCppName, VerseName, MangledVerseName);
		}
		else
		{
			CppWriter.WriteFormattedLine("V_IMPLEMENT_CLASS(VNI_CPPMODULE, %s, TEXT(\"%s\"), TEXT(\"%s\"))", QualifiedCppName, VerseName, MangledVerseName);
		}
		EndScope(CppWriter);

		// Write the UHT block
		{
			FWrapUhtDefinition UhtDefinition(Class, Info, UhtWriter);
			if (Class.IsStruct() && Info.ImportType == EImportType::Verse)
			{
				if (Class.GetComparability() != EComparability::Incomparable)
				{
					UhtWriter << "// IMPORTANT!!!: You probably need to add <uht_comparable> to the verse declaration!!!" << FVniBlockWriter::EndLine;
				}
			}
			UhtWriter << "// Add @cpp_name(\"" << Info.QualifiedImportName << "\") to the verse declaration" << FVniBlockWriter::EndLine;
			FUhtSpecifiers Specifiers(*SemProgram, Info, Class);
			if (!Class.IsStruct())
			{
				Specifiers.Specifiers.Insert("MinimalAPI", {});
			}
			Specifiers.Write(Class.IsStruct() ? "USTRUCT" : "UCLASS", true, UhtWriter);
			UhtWriter << (Class.IsStruct() ? "struct" : "class") << " " << Info.ImportName;
			if (!Class.IsStruct())
			{
				UhtWriter << " : public " << SuperInfo.ImportName;
			}
			WriteInterfaces(Class._SuperInterfaces, UhtWriter);
			UhtWriter << FVniBlockWriter::EndLine;
			UhtWriter << "{" << FVniBlockWriter::EndLine;
			UhtWriter << "\tGENERATED_BODY()" << FVniBlockWriter::EndLine;
			WriteUhtBlocks(UhtWriter);
			UhtWriter << "};" << FVniBlockWriter::EndLine << FVniBlockWriter::EndLine;
		}
	}

	HWriter << FVniBlockWriter::EndLine;
	WriteHeader(Class, false, HWriter);

	CommitOutput(Info.ImportType != EImportType::Verse, VniFileWriter);
	CommitOutput(Info.ImportType != EImportType::Script, UhtFileWriter);
	Reset();
	return;
}

void FNativeInterfaceWriter::WriteClassBody(
	const uLang::CClass& Class,
	FVniBlockWriter& HWriter,
	const FDefinitionInfo& Info,
	const FDefinitionInfo& SuperInfo) const
{
	const char* CppName = Info.CppName.AsCString();
	const char* CppNameUpper = Info.CppNameUpper.AsCString();
	const char* MangledVerseName = Info.MangledVerseName.AsCString();
	const char* SuperCppName = SuperInfo.CppName.AsCString();

	FVniBlockWriter::FScopedMacro ClassBodyMacro = HWriter.MakeFormattedMacroScope("%s_BODY()", CppNameUpper);
	
	HWriter.WriteLine("public:");
	HWriter.WriteFormattedLine("_V_%s_API___();", MangledVerseName);
	if (Class.IsStruct())
	{
		HWriter.WriteFormattedLine("V_VALIDATE_STRUCT(%s);", CppName);
		HWriter.WriteFormattedLine("V_THISCLASS_STRUCT(%s);", CppName);
	}
	else
	{
		HWriter.WriteFormattedLine("V_VALIDATE_CLASS(%s, %s);", CppName, SuperCppName);
		HWriter.WriteFormattedLine("V_THISCLASS_CLASS(%s, %s);", CppName, SuperCppName);
	}
	
	HWriter.WriteLine("private:");
	HWriter.WriteFormattedLine("_V_%s_INTEROP___();", MangledVerseName);
	
	if (!Class.IsStruct())
	{
		HWriter.WriteFormattedLine("V_UOBJECT_API();");
		if (!Class._Superclass)
		{
			HWriter.WriteLine("V_UOBJECT_BLOCK_CUSTOM_SERIALIZATION();");
		}
	}

	// Put the object back into its default access level
	if (Class.IsStruct())
	{
		HWriter.WriteLine("public:");
	}
	else
	{
		HWriter.WriteLine("private:");
	}
}

void FNativeInterfaceWriter::WriteClassDef(
	const uLang::CClass& Class,
	FVniBlockWriter& HWriter,
	const FDefinitionInfo& Info,
	const FDefinitionInfo& SuperInfo) const
{
	if (Class.IsStruct())
	{
		return;
	}

	const char* CppName = Info.CppName.AsCString();
	const char* CppNameUpper = Info.CppNameUpper.AsCString();
	const char* MangledVerseName = Info.MangledVerseName.AsCString();
	const char* SuperCppName = SuperInfo.CppName.AsCString();

	FVniBlockWriter::FScopedMacro ClassHeaderMacro = HWriter.MakeFormattedMacroScope("%s_DEF()", CppNameUpper);
	
	HWriter.WriteLine("public:");
	HWriter.WriteFormattedLine("_V_%s_API___()", MangledVerseName);
	HWriter.WriteFormattedLine("V_VALIDATE_CLASS_DEF(%s)", *APIMacro);
	HWriter.WriteFormattedLine("V_THISCLASS_CLASS(%s, %s)", CppName, SuperCppName);
	HWriter.WriteLine("private:");
	HWriter.WriteFormattedLine("_V_%s_INTEROP___()", MangledVerseName);

	HWriter.WriteFormattedLine("V_UOBJECT_API_DEF(%s)", *APIMacro);
	if (!Class._Superclass)
	{
		HWriter.WriteFormattedLine("V_UOBJECT_BLOCK_CUSTOM_SERIALIZATION_DEF(%s)", *APIMacro);
	}	

	// To catch the omission of IMPL
	HWriter.WriteFormattedLine("%s static const bool _V_MISSING__%s_IMPL;", *APIMacro, CppNameUpper);
	HWriter.WriteFormattedLine("inline static const bool bHasImpl = _V_MISSING__%s_IMPL;", CppNameUpper);

	HWriter.WriteLine("private:");
}

void FNativeInterfaceWriter::WriteClassImpl(
	const uLang::CClass& Class,
	FVniBlockWriter& HWriter,
	const FDefinitionInfo& Info,
	const FDefinitionInfo& SuperInfo) const
{
	if (Class.IsStruct())
	{
		return;
	}

	const char* CppName = Info.CppName.AsCString();
	const char* CppNameUpper = Info.CppNameUpper.AsCString();
	const char* SuperCppName = SuperInfo.CppName.AsCString();

	FVniBlockWriter::FScopedMacro ClassImplMacro = HWriter.MakeFormattedMacroScope("%s_IMPL()", CppNameUpper);
	HWriter.WriteFormattedLine("V_VALIDATE_CLASS_IMPL(%s, %s)", CppName, SuperCppName);
	HWriter.WriteFormattedLine("V_UOBJECT_API_IMPL(%s)", CppName);
	if (!Class._Superclass)
	{
		HWriter.WriteFormattedLine("V_UOBJECT_BLOCK_CUSTOM_SERIALIZATION_IMPL(%s)", CppName);
	}

	// To catch the omission of IMPL when there's a DEF
	HWriter.WriteFormattedLine("const bool %s::_V_MISSING__%s_IMPL = false;", CppName, CppNameUpper);
}

void FNativeInterfaceWriter::WriteModuleDataMember(const uLang::CDataDefinition& DataMember)
{
	using namespace uLang;
	FDiagnosticsProxy::FScopedDiagLocus ScopedDiagAst = Diagnostics.PushDiagnosticAst(DataMember.GetIrNode());

	const char* MemberName = DataMember.AsNameCString();
	const CTypeBase* MemberType = DataMember.GetType();
	const CUTF8String CppName = GetDataMemberCppName(DataMember, false); // always add the prefix

	WriteDataMember(DataMember, *CppName, MemberType, ECppTypeContext::ClassMember, false, true, InteropBlock, UhtPrivateDeclBlock);
	BindingBlock.WriteFormattedLine("V_BIND_FIELD(\"%s\", \"%s\", %s);", MemberName, MemberName, CppName.AsCString());
}

void FNativeInterfaceWriter::WriteClassDataMember(const uLang::CDataDefinition& DataMember, const uLang::CClass& ClassContext, FVniBlockWriter& HasDataBlock, FVniBlockWriter& StaticAssertBlock)
{
	using namespace uLang;
	FDiagnosticsProxy::FScopedDiagLocus ScopedDiagAst = Diagnostics.PushDiagnosticAst(DataMember.GetIrNode());

	// Don't emit overrides of data definitions, unless they override a data definition in an interface.
	const uLang::CDataDefinition* BaseDataMember = &DataMember;
	if (const uLang::CDataDefinition* OverriddenDefinition = DataMember.GetOverriddenDefinition())
	{
		ULANG_ASSERT(OverriddenDefinition->_EnclosingScope.AsClass(EClassKind::Interface));
		BaseDataMember = OverriddenDefinition;
	}

	// skip proxy vars (they don't have associated FProperty's)
	// If DataMember is overriding an interface, then also check DataMember itself since if the
	// class overrides a field in an interface, and the override uses acessors, then there will be no FProperty for that field. 
	// (If the interface field had accessors then it's a compiler error to override.)
	if (BaseDataMember->_OptionalAccessors || DataMember._OptionalAccessors)
	{
		return;
	}

	const char* MemberName = BaseDataMember->AsNameCString();
	const CUTF8String CrcMemberName = GetCrcNameString(*BaseDataMember);
	// If this data member is overriding, then it's overriding an interface definition (otherwise we wouldn't be here).
	// It's possible to override a data member from an interface with a native data member.
	// The implementation type will always be the one defined in the interface, the type in the override is only used 
	// when type checkin in verse.
	const bool bMemberNative = DataMember.IsNative();
	const bool IsNativeRepresentation = DataMember.IsNativeRepresentation();
	const CTypeBase* MemberType = BaseDataMember->GetType();

	CUTF8String CppName = GetDataMemberCppName(*BaseDataMember, bMemberNative);
	FVniBlockWriter& MemberDeclBlock = bMemberNative ? DeclBlock : InteropBlock;
	FVniBlockWriter& UhtMemberDeclBlock = bMemberNative ? UhtDeclBlock : UhtPrivateDeclBlock;
	ECppTypeContext CppTypeContext = ClassContext.IsStruct() ? ECppTypeContext::StructMember : ECppTypeContext::ClassMember;

	WriteDataMember(DataMember, *CppName, MemberType, CppTypeContext, bMemberNative, IsNativeRepresentation, MemberDeclBlock, UhtMemberDeclBlock);

	// Generate the VNI definition
	if (bMemberNative && (bUseVerseBPVM || IsNativeRepresentation))
	{
		const FDefinitionInfo& MemberInfo = InfoCache.GetInfo(ClassContext);

		HasDataBlock << FVniBlockWriter::Indent << "V_DECLARE_HAS_DATA(" << MemberName << ", " << CppName << ", V_COMMA_SEPARATED(";
		WriteCppTypeStr(MemberType, CppTypeContext, HasDataBlock);
		HasDataBlock << "))" << FVniBlockWriter::EndLine;

		StaticAssertBlock << FVniBlockWriter::Indent << "V_STATIC_ASSERT_HAS_DATA(" << MemberInfo.CppName << ", " << MemberName << ", \"";
		WriteCppTypeStr(MemberType, CppTypeContext, StaticAssertBlock);
		StaticAssertBlock << ' ' << CppName;
		WriteBraceInitializerStr(MemberType, StaticAssertBlock);
		StaticAssertBlock << "\");" << FVniBlockWriter::EndLine;
	}

	BindingBlock.WriteFormattedLine("V_BIND_FIELD(\"%s\", \"%s\", %s);", MemberName, CrcMemberName.AsCString(), CppName.AsCString());
}

void FNativeInterfaceWriter::WriteDataMember(const uLang::CDataDefinition& DataMember, const char* CppName, const uLang::CTypeBase* MemberType, 
	ECppTypeContext CppTypeContext, bool bIsNative, bool bIsNativeRepresentation, FVniBlockWriter& VniWriter, FVniBlockWriter& UhtWriter)
{
	using namespace uLang;

	// Generate the UHT definition
	FUhtSpecifiers Specifiers(*SemProgram, DataMember);
	Specifiers.Write("UPROPERTY", true, UhtWriter);
	if (!bIsNativeRepresentation)
	{
		UhtWriter << FVniBlockWriter::Indent << "UE_VERSE_FIELD((";
		WriteCppTypeStr(MemberType, CppTypeContext, UhtWriter);
		UhtWriter << "), " << CppName << ", (";
		if (!WriteBraceInitializerStr(MemberType, UhtWriter))
		{
			UhtWriter << "{}";
		}
		UhtWriter << "));";
	}
	else
	{
		UhtWriter << FVniBlockWriter::Indent;
		WriteCppTypeStr(MemberType, CppTypeContext, UhtWriter);
		UhtWriter << " " << CppName;
		WriteBraceInitializerStr(MemberType, UhtWriter);
		UhtWriter << ";";
	}
	UhtWriter << FVniBlockWriter::EndLine << FVniBlockWriter::EndLine;

	// Generate the VNI definition
	if (!bUseVerseBPVM && !bIsNativeRepresentation)
	{
		InteropBlock.WriteFormattedLine("FVerseValue %s{FVerseValue::EConstruct::UninitializedValue};", CppName);
	}
	else
	{
		VniWriter << FVniBlockWriter::Indent;
		WriteCppTypeStr(MemberType, CppTypeContext, VniWriter);
		VniWriter << ' ' << CppName;
		WriteBraceInitializerStr(MemberType, VniWriter);
		VniWriter << ';' << FVniBlockWriter::EndLine;
	}
}


bool FNativeInterfaceWriter::WriteFunction(const FFunctionInfo& FunctionInfo)
{
	using namespace uLang;

	const CFunction* Function = FunctionInfo.Function;

	FDiagnosticsProxy::FScopedDiagLocus ScopedDiagAst = Diagnostics.PushDiagnosticAst(Function->GetIrNode());

	bool bWroteFunction = false;

	const uLang::CScope* Scope = nullptr;
	const CNominalType* ClassContext = nullptr;
	bool bModule = false;

	if (uLang::TOptional<const CClass*> ClassScope = Function->GetMaybeClassScope())
	{
		const CClass* Class = *ClassScope;
		Scope = Class;
		ClassContext = (const CNominalType*)Class;
	}
	else if (uLang::TOptional<const CModule*> Module = Function->GetMaybeModuleScope())
	{
		// Assuming module scope by process of elimination
		bModule = true;
		Scope = Module.GetValue();
	}
	else
	{
		ULANG_ASSERT(false);
	}

	// Always use the base override function
	const FFunctionInfo& BaseOverrideFunctionInfo = *FunctionInfo.BaseOverriddenInfo;
	if (FunctionInfo.bNative)
	{
		const char* DecoratedVerseName = BaseOverrideFunctionInfo.DecoratedVerseName.AsCString();
		const char* MangledVerseName = BaseOverrideFunctionInfo.MangledVerseName.AsCString();

		FVniBlockWriter StaticAssertBlock(ETarget::VNI);
		WriteFunctionDecl(FunctionInfo, ClassContext, StaticAssertBlock);
		WriteFunctionUhtDecl(FunctionInfo, ClassContext, false);
		WriteFunctionThunk(FunctionInfo, Scope, StaticAssertBlock);
		if (BaseOverrideFunctionInfo.bSuspends)
		{
			BindingBlock.WriteFormattedLine("V_BIND_COROUTINE(\"%s\", %s);", DecoratedVerseName, MangledVerseName);
		}
		else
		{
			BindingBlock.WriteFormattedLine("V_BIND_FUNCTION(\"%s\", %s);", DecoratedVerseName, MangledVerseName);
		}

		bWroteFunction = true;
	}

	// Functions can be both native and native_callable
	if (FunctionInfo.bNativeCall)
	{
		WriteFunctionCallable(FunctionInfo, bModule ? EFunctionHookContext::Module : EFunctionHookContext::Instance, nullptr, true);
		bWroteFunction = true;
	}

	return bWroteFunction;
}

void FNativeInterfaceWriter::WriteEnumeration(
	const uLang::CEnumeration* Enumeration,
	IFileWriter& VniFileWriter,
	IFileWriter& UhtFileWriter)
{
	ULANG_ASSERTF(Enumeration->IsNative(), "This should only be called for native types");

	const FDefinitionInfo& Info = InfoCache.GetInfo(*Enumeration);
	const char* VerseName = Info.VerseName.AsCString();
	const char* CppName = Info.CppName.AsCString();
	const char* MangledVerseName = Info.MangledVerseName.AsCString();

	FVniBlockWriter& HWriter = VniFileWriter.GetCurrentHWriter();
	FVniBlockWriter& CppWriter = VniFileWriter.GetCurrentCppWriter();
	FVniBlockWriter& UhtWriter = UhtFileWriter.GetCurrentHWriter();

	FDiagnosticsProxy::FScopedDiagLocus ScopedDiagAst = Diagnostics.PushDiagnosticAst(Enumeration->GetIrNode());

	WriteHeader(*Enumeration, true, HWriter);

	if (Info.ImportType == EImportType::Script)
	{
		// Declare the translation between the Verse name and the imported name
		WriteEnumerationForward(Enumeration, HWriter);
		HWriter.WriteLine("");
		HWriter.WriteFormattedLine("V_DECLARE_IMPORTED_ENUM(%s, \"%s\");", *APIMacro, Info.ImportName.AsCString());
	}
	else
	{
		HWriter.WriteFormattedLine("enum class %s : uint8 {", CppName);
		size_t CountOfEnumeration = 0;
		{
			const FVniBlockWriter::FScopedIndent EnumMemberIndent = HWriter.MakeScopedIndent();
			for (const uLang::CEnumerator* Enum : Enumeration->GetDefinitionsOfKind<uLang::CEnumerator>())
			{
				HWriter.WriteFormattedLine("%s = %d,", Enum->GetName().AsCString(), Enum->_IntValue);
				CountOfEnumeration++;
			}
		}
		HWriter.WriteLine("};");
		HWriter << FVniBlockWriter::EndLine;
		HWriter.WriteFormattedLine("V_DEFINE_ENUM(%s, %s, TEXT(\"%s\"), %zu);", *APIMacro, CppName, MangledVerseName, CountOfEnumeration);
		HWriter << FVniBlockWriter::EndLine;

		StartScope(Enumeration->GetParentScope(), &Enumeration->GetLogicalScope(), CppWriter);
		CppWriter.WriteFormattedLine("V_IMPLEMENT_ENUM(VNI_CPPMODULE, %s, \"%s\", TEXT(\"%s\"))", CppName, VerseName, MangledVerseName);
		EndScope(CppWriter);

		// Write the UHT block
		{
			FWrapUhtDefinition UhtDefinition(*Enumeration, Info, UhtWriter);
			UhtWriter << "// Add @cpp_name(\"" << Info.QualifiedImportName << "\") to the verse declaration" << FVniBlockWriter::EndLine;
			FUhtSpecifiers Specifiers(*SemProgram, Info, *Enumeration);
			Specifiers.Write("UENUM", true, UhtWriter);
			UhtWriter << "enum class " << Info.ImportName << " : uint8" << FVniBlockWriter::EndLine;
			UhtWriter << "{" << FVniBlockWriter::EndLine;
			for (const uLang::CEnumerator* Enum : Enumeration->GetDefinitionsOfKind<uLang::CEnumerator>())
			{
				UhtWriter << "\t\t" << Enum->GetName().AsString() << " = " << Enum->_IntValue << FVniBlockWriter::EndLine;
			}
			UhtWriter << "};" << FVniBlockWriter::EndLine << FVniBlockWriter::EndLine;
		}
	}

	HWriter << FVniBlockWriter::EndLine;
	WriteHeader(*Enumeration, false, HWriter);

	CommitOutput(Info.ImportType != EImportType::Verse, VniFileWriter);
	CommitOutput(Info.ImportType != EImportType::Script, UhtFileWriter);
	Reset();
	return;
}

void FNativeInterfaceWriter::WriteInterface(
	const uLang::CClass* Interface, 
	IFileWriter& VniFileWriter,
	IFileWriter& UhtFileWriter)
{
	ULANG_ASSERTF(Interface->IsNative(), "This should only be called for native types");
	using namespace uLang;

	FVniBlockWriter& HWriter = VniFileWriter.GetCurrentHWriter();
	FVniBlockWriter& CppWriter = VniFileWriter.GetCurrentCppWriter();
	FVniBlockWriter& UhtWriter = UhtFileWriter.GetCurrentHWriter();

	const FDefinitionInfo& Info = InfoCache.GetInfo(*Interface);
	const char* CppNamespace = Info.CppNamespace.AsCString();
	const char* CppName = Info.CppName.AsCString();
	const char* QualifiedCppName = Info.QualifiedCppName.AsCString();
	const char* MangledVerseName = Info.MangledVerseName.AsCString();

	FDiagnosticsProxy::FScopedDiagLocus ScopedDiagAst = Diagnostics.PushDiagnosticAst(Interface->GetIrNode());

	WriteHeader(*Interface, true, HWriter);

	{
		FVniBlockWriter::FScopedIndent InterfaceIndent = InterfaceBlock.MakeScopedIndent(/*bEmitBraces =*/false);
		InterfaceBlock.WriteFormattedLine("V_DECLARE_INTERFACE(%s, \"%s\");", CppName, MangledVerseName);
		InterfaceBlock.WriteLine("public:");

		WriteInterfaceFunctionHooks(Interface, true);

		InterfaceBlock.WriteFormattedLine("%s(const TNonNullPtr<UObject>& InSelf): Self(InSelf) {}", CppName);
		InterfaceBlock.WriteLine("ThisClass* operator->() { return this; }");
		InterfaceBlock.WriteFormattedLine("V_STATICCLASS_API();");
		InterfaceBlock.WriteLine("private:");
		InterfaceBlock.WriteLine("TNonNullPtr<UObject> Self;");

		for (const CClass* SuperInterface : Interface->_SuperInterfaces)
		{
			WriteSuperInterfaceCoercions(Info, SuperInterface);
		}
	}

	WriteForwardDeclarations(HWriter);

	HWriter.WriteFormattedLine("V_DECLARE_CLASS(%s, %s);", CppNamespace, CppName);
	HWriter.WriteFormattedLine("V_DECLARE_AUTOBINDING_REGISTRAR(%s, %s);", QualifiedCppName, *APIMacro);
	HWriter.WriteFormattedLine("namespace %s {", CppNamespace);
	HWriter.WriteFormattedLine("class %s", CppName);
	HWriter.WriteLine("{");
	HWriter << InterfaceBlock;
	HWriter.WriteLine("};");
	HWriter.WriteFormattedLine("} // namespace %s", CppNamespace);

	HWriter << InteropBlock << FVniBlockWriter::EndLine;
	HWriter << FVniBlockWriter::EndLine;
	WriteHeader(*Interface, false, HWriter);

	StartScope(Interface->GetParametricTypeScope().GetParentScope(), &Interface->GetLogicalScope(), CppWriter);
	CppWriter.WriteFormattedLine("V_IMPLEMENT_INTERFACE(VNI_CPPMODULE, %s, TEXT(\"%s\"), TEXT(\"%s\"))", QualifiedCppName, CppName, MangledVerseName);
	EndScope(CppWriter);

	// Write the UHT block
	{
		FWrapUhtDefinition UhtDefinition(*Interface, Info, UhtWriter);
		UhtWriter << "// Add @cpp_name(\"" << Info.QualifiedImportName << "\") to the verse declaration" << FVniBlockWriter::EndLine;
		FUhtSpecifiers Specifiers(*SemProgram, Info, *Interface);
		Specifiers.Write("UINTERFACE", true, UhtWriter);
		UhtWriter << "class U" << Info.ImportName << " : public UInterface";
		WriteInterfaces(Interface->_SuperInterfaces, UhtWriter);
		UhtWriter << FVniBlockWriter::EndLine;
		UhtWriter << "{" << FVniBlockWriter::EndLine;
		UhtWriter << "\tGENERATED_BODY()" << FVniBlockWriter::EndLine;
		UhtWriter << "};" << FVniBlockWriter::EndLine;
		UhtWriter << FVniBlockWriter::EndLine;
		UhtWriter << "class I" << Info.ImportName << " : public IInterface" << FVniBlockWriter::EndLine;
		UhtWriter << "{" << FVniBlockWriter::EndLine;
		UhtWriter << "\tGENERATED_BODY()" << FVniBlockWriter::EndLine;
		WriteUhtBlocks(UhtWriter);
		UhtWriter << "};" << FVniBlockWriter::EndLine << FVniBlockWriter::EndLine;
	}

	CommitOutput(Info.ImportType != EImportType::Verse, VniFileWriter);
	CommitOutput(Info.ImportType != EImportType::Script, UhtFileWriter);
	Reset();
	return;
}

void FNativeInterfaceWriter::WriteInterfaceFunctionHooks(const uLang::CClass* Interface, bool bWriteToUht)
{
	for (const uLang::CFunction* Function : Interface->GetDefinitionsOfKind<uLang::CFunction>())
	{
		const FFunctionInfo& FunctionInfo = InfoCache.GetInfo(*Function);
		if (FunctionInfo.bNativeCall)
		{
			WriteFunctionCallable(FunctionInfo, EFunctionHookContext::Interface, Interface, bWriteToUht);
		}
		else if (bWriteToUht)
		{
			WriteFunctionUhtDecl(FunctionInfo, nullptr, true);
		}
	}

	for (const uLang::CClass* SuperInterface : Interface->_SuperInterfaces)
	{
		WriteInterfaceFunctionHooks(SuperInterface, false);
	}
}

void FNativeInterfaceWriter::WriteSuperInterfaceCoercions(const FDefinitionInfo& Info, const uLang::CClass* SuperInterface)
{
	WorkingInterfaceDependencies.AddUnique(SuperInterface);

	const FDefinitionInfo& SuperInfo = InfoCache.GetInfo(*SuperInterface);

	InteropBlock.WriteFormattedLine(
		"template<> struct TIsSubinterfaceOf<%s,%s> { enum { Value = true }; };",
		SuperInfo.QualifiedCppName.AsCString(),
		Info.QualifiedCppName.AsCString());

	for (const uLang::CClass* SuperSuperInterface : SuperInterface->_SuperInterfaces)
	{
		WriteSuperInterfaceCoercions(Info, SuperSuperInterface);
	}
}

void FNativeInterfaceWriter::WriteInterfaces(
	const uLang::TArray<uLang::CClass*>& Interfaces,
	FVniBlockWriter& Writer)
{
	if (Interfaces.IsFilled())
	{
		Writer << " VINTERFACES(";
		bool bNeedsComma = false;
		for (const uLang::CClass* SuperInterface : Interfaces)
		{
			bNeedsComma = EmitOptionalComma(bNeedsComma, Writer);
			const FDefinitionInfo& InterfaceInfo = InfoCache.GetInfo(*SuperInterface);
			Writer << InterfaceInfo.ImportNamespace << "::I" << InterfaceInfo.ImportName;
		}
		Writer << ')';
	}
}

void FNativeInterfaceWriter::WriteUhtBlocks(FVniBlockWriter& Writer)
{
	if (!UhtDeclBlock.IsEmpty() || !UhtFunctionBlock.IsEmpty())
	{
		Writer << FVniBlockWriter::EndLine;
		Writer << "public:" << FVniBlockWriter::EndLine;
		Writer << UhtDeclBlock;
		Writer << UhtFunctionBlock;
	}
	if (!UhtPrivateDeclBlock.IsEmpty())
	{
		Writer << FVniBlockWriter::EndLine;
		Writer << "private:" << FVniBlockWriter::EndLine;
		Writer << UhtPrivateDeclBlock;
	}
}

void FNativeInterfaceWriter::WriteClassForward(const uLang::CClass* Class, FVniBlockWriter& HWriter)
{
	ULANG_ASSERTF(Class->IsNative(), "This should only be called for native types");
	using namespace uLang;

	const FDefinitionInfo& Info = InfoCache.GetInfo(*Class);

	if (Info.IsImported())
	{
		if (Info.ImportName.IsFilled())
		{
			BeginForwardDeclaration(Info, HWriter);
			HWriter << (Class->IsStruct() ? "struct " : "class ") << Info.ImportName << ';';
			EndForwardDeclaration(Info, HWriter);
			WriteVerseUsing(Info, HWriter);
		}
	}
	else
	{
		const char* CppName = Info.CppName.AsCString();
		const char* CppNamespace = Info.CppNamespace.AsCString();

		if (Class->IsStruct())
		{
			HWriter.WriteFormattedLine("V_DECLARE_STRUCT(%s, %s);", CppNamespace, CppName);
		}
		else
		{
			HWriter.WriteFormattedLine("V_DECLARE_CLASS(%s, %s);", CppNamespace, CppName);
		}
	}
}

void FNativeInterfaceWriter::WriteInterfaceForward(const uLang::CClass* Interface, FVniBlockWriter& HWriter)
{
	using namespace uLang;

	const FDefinitionInfo& Info = InfoCache.GetInfo(*Interface);

	if (Info.IsImported())
	{
		if (Info.ImportName.IsFilled())
		{
			BeginForwardDeclaration(Info, HWriter);
			HWriter << "class " << Info.ImportName << ';';
			EndForwardDeclaration(Info, HWriter);
			WriteVerseUsing(Info, HWriter);
		}
	}
	else
	{
		HWriter.WriteFormattedLine("namespace %s { class %s; }", Info.CppNamespace.AsCString(), Info.CppName.AsCString());
	}
}

void FNativeInterfaceWriter::WriteEnumerationForward(const uLang::CEnumeration* Enumeration, FVniBlockWriter& HWriter)
{
	using namespace uLang;

	const FDefinitionInfo& Info = InfoCache.GetInfo(*Enumeration);

	if (Info.IsImported())
	{
		if (Info.ImportName.IsFilled())
		{
			BeginForwardDeclaration(Info, HWriter);
			HWriter << "enum class " << Info.ImportName << " : uint8;";
			EndForwardDeclaration(Info, HWriter);
			WriteVerseUsing(Info, HWriter);
		}
	}
	else
	{
		HWriter.WriteFormattedLine("V_DECLARE_ENUM(%s);", Info.CppName.AsCString());
	}
}

void FNativeInterfaceWriter::WriteForwardDeclarations(FVniBlockWriter& HWriter)
{
	using namespace uLang;

	// Note that a number of common interop headers are auto included in `VerseInteropTypes.h`

	if (WorkingClassDependencies.IsFilled())
	{
		HWriter << FVniBlockWriter::EndLine;
		HWriter.WriteLine("// class forward declarations");

		for (const CClass* Type : WorkingClassDependencies)
		{
			if (!Type->IsBuiltIn())
			{
				WriteClassForward(Type, HWriter);
			}
		}
	}

	if (WorkingInterfaceDependencies.IsFilled())
	{
		HWriter << FVniBlockWriter::EndLine;
		HWriter.WriteLine("// interface forward declarations");
		for (const CClass* Interface : WorkingInterfaceDependencies)
		{
			WriteInterfaceForward(Interface, HWriter);
		}
	}

	if (WorkingEnumDependencies.IsFilled())
	{
		HWriter << FVniBlockWriter::EndLine;
		HWriter.WriteLine("// enum forward declarations");

		for (const CEnumeration* Type : WorkingEnumDependencies)
		{
			WriteEnumerationForward(Type, HWriter);
		}
	}
}

//-------------------------------------------------------------------------------------------------
void FNativeInterfaceWriter::CommitOutput(bool bSave, IFileWriter& VniFileWriter)
{
	if (bSave)
	{
		VniFileWriter.CommitOutput();
	}
}

void FNativeInterfaceWriter::Reset()
{
	// Header blocks
	DeclBlock.Reset();
	DeclCallBlock.Reset();
	ImplBlock.Reset();
	UhtDeclBlock.Reset();
	UhtPrivateDeclBlock.Reset();
	UhtFunctionBlock.Reset();

	// CPP blocks
	InterfaceBlock.Reset();
	InteropBlock.Reset();
	BindingBlock.Reset();
	ThunkBlock.Reset();

	WorkingClassDependencies.Empty();
	WorkingEnumDependencies.Empty();
	WorkingInterfaceDependencies.Empty();
}

// This method is also used in DefinitionInfo.cpp
bool IsIncompleteType(const uLang::CTypeBase& Type)
{
	using namespace uLang;
	const CNormalType& NormalType = Type.GetNormalType();
	if (const CClass* Class = NormalType.AsNullable<CClass>())
	{
		return Class->IsStruct();
	}
	if (const CArrayType* ArrayType = NormalType.AsNullable<CArrayType>())
	{
		const CTypeBase* ElementType = ArrayType->GetElementType();
		ULANG_ASSERTF(ElementType, "Expected non-nullptr argument to IsIncompleteType");
		return IsIncompleteType(*ElementType);
	}
	if (const CGeneratorType* GeneratorType = NormalType.AsNullable<CGeneratorType>())
	{
		const CTypeBase* ElementType = GeneratorType->GetElementType();
		ULANG_ASSERTF(ElementType, "Expected non-nullptr argument to IsIncompleteType");
		return IsIncompleteType(*ElementType);
	}
	if (const CMapType* MapType = NormalType.AsNullable<CMapType>())
	{
		const CTypeBase* KeyType = MapType->GetKeyType();
		ULANG_ASSERTF(KeyType, "Expected non-nullptr argument to IsIncompleteType");
		if (IsIncompleteType(*KeyType))
		{
			return true;
		}
		const CTypeBase* ValueType = MapType->GetValueType();
		ULANG_ASSERTF(ValueType, "Expected non-nullptr argument to IsIncompleteType");
		if (IsIncompleteType(*ValueType))
		{
			return true;
		}
		return false;
	}
	if (const CTupleType* TupleType = NormalType.AsNullable<CTupleType>())
	{
		return AnyOf(
			TupleType->GetElements(),
			[](const CTypeBase* Element)
			{
				ULANG_ASSERTF(Element, "Expected non-nullptr argument to IsIncompleteType");
				return IsIncompleteType(*Element);
			});
	}
	if (const COptionType* OptionType = NormalType.AsNullable<COptionType>())
	{
		const CTypeBase* ValueType = OptionType->GetValueType();
		ULANG_ASSERTF(ValueType, "Expected non-nullptr argument to IsIncompleteType");
		return IsIncompleteType(*ValueType);
	}
	return false;
}

void FNativeInterfaceWriter::WriteFunctionReturn(
	const FFunctionInfo& FunctionInfo,
	const char* TrailingText,
	FVniBlockWriter& Writer,
	bool bIsNativeCallableFunction)
{
	// Always use the base override function
	const FFunctionInfo& BaseOverrideFunctionInfo = *FunctionInfo.BaseOverriddenInfo;
	if (BaseOverrideFunctionInfo.bSuspends)
	{
		if (bIsNativeCallableFunction)
		{
			if (Writer.IsUHT())
			{
				Writer << "TVerseTask<";
				WriteCppTypeStr(BaseOverrideFunctionInfo.ResultType, ECppTypeContext::Return, Writer, bIsNativeCallableFunction);
				Writer << ">";
			}
			else
			{
				Writer << "FVerseTask";
			}
		}
		else
		{
			Writer << "FVerseResult";
		}
	}
	else if (BaseOverrideFunctionInfo.bResultIsIncompleteType)
	{
		if (bIsNativeCallableFunction)
		{
			Writer << "EVerseNativeCallResult";
		}
		else
		{
			Writer << "void";
		}
	}
	else
	{
		WriteCppTypeStr(BaseOverrideFunctionInfo.ResultType, ECppTypeContext::Return, Writer, bIsNativeCallableFunction);
	}
	Writer << TrailingText;
}

void FNativeInterfaceWriter::WriteFunctionDeclNameAndArgs(
	const FFunctionInfo& FunctionInfo,
	const uLang::CNominalType* ClassContext,
	FVniBlockWriter& Writer)
{
	using namespace uLang;

	// Always use the base override function
	const FFunctionInfo& BaseOverrideFunctionInfo = *FunctionInfo.BaseOverriddenInfo;
	const char* CppName = BaseOverrideFunctionInfo.CppName.AsCString();
	bool bCoroutine = BaseOverrideFunctionInfo.bSuspends;
	const uLang::CTypeBase& ResultType = *BaseOverrideFunctionInfo.ResultType;
	bool bResultIsIncompleteType = BaseOverrideFunctionInfo.bResultIsIncompleteType;
	const uLang::SSignature& Signature = *BaseOverrideFunctionInfo.Signature;

	Writer.WriteFormat("%s(", CppName);

	{
		bool bNeedsComma = false;
		if (bCoroutine)
		{
			Writer << "TVerseCall<";
			WriteCppTypeStr(&ResultType, ECppTypeContext::Return, Writer);
			Writer << "> Call";
			bNeedsComma = true;
		}
		for (const CDataDefinition* Param : Signature.GetParams())
		{
			bNeedsComma = EmitOptionalComma(bNeedsComma, Writer);

			CExprDefinition* ParamNode = Param->GetIrNode();
			bool bHasValue = ParamNode && ParamNode->Value();

			if (Writer.IsUHT())
			{
				if (Param->_bNamed || bHasValue)
				{
					FUhtSpecifiers Params;
					if (Param->_bNamed)
					{
						Params.VerseSpecifiers.Insert("named", {});
					}
					if (bHasValue)
					{
						Params.VerseSpecifiers.Insert("hasdefault", {});
					}
					Params.Write("UPARAM", false, Writer);
					Writer << ' ';
				}
			}

			if (const CTypeVariable* ImplicitParam = Param->_ImplicitParam)
			{
				WriteParamStr(
					ImplicitParam->GetName(),
					ImplicitParam->GetPositiveType(),
					bHasValue,
					Writer);
			}
			else
			{
				WriteParamStr(
					Param->GetName(),
					Param->GetType(),
					bHasValue,
					Writer);
			}
		}
		if (!bCoroutine && bResultIsIncompleteType)
		{
			bNeedsComma = EmitOptionalComma(bNeedsComma, Writer);
			WriteCppTypeStr(&ResultType, ECppTypeContext::Return, Writer);
			Writer << '&';
		}
	}

	Writer << ')';

	if (!bCoroutine && ClassContext)
	{
		Writer << " // const";
	}
}

void FNativeInterfaceWriter::WriteFunctionDecl(
	const FFunctionInfo& FunctionInfo,
	const uLang::CNominalType* ClassContext,
	FVniBlockWriter& StaticAssertBlock)
{
	using namespace uLang;

	FVniBlockWriter::FScopedLine DeclLine = DeclBlock.MakeScopedLine();

	if (!ClassContext)
	{
		DeclBlock << APIMacro << ' ';
	}

	// Always use the base override function
	const FFunctionInfo& BaseOverrideFunctionInfo = *FunctionInfo.BaseOverriddenInfo;
	const char* CppName = BaseOverrideFunctionInfo.CppName.AsCString();
	const char* MangledVerseName = BaseOverrideFunctionInfo.MangledVerseName.AsCString();
	bool bCoroutine = BaseOverrideFunctionInfo.bSuspends;
	const uLang::CTypeBase& ResultType = *BaseOverrideFunctionInfo.ResultType;
	bool bResultIsIncompleteType = BaseOverrideFunctionInfo.bResultIsIncompleteType;
	const uLang::SSignature& Signature = *BaseOverrideFunctionInfo.Signature;

	WriteFunctionReturn(FunctionInfo, " ", DeclBlock, false);

	int32_t DeclIdxBegin = DeclBlock.ByteLen();
	WriteFunctionDeclNameAndArgs(FunctionInfo, ClassContext, DeclBlock);
	int32_t DeclIdxEnd = DeclBlock.ByteLen();
	DeclBlock << ';';

	if (ClassContext)
	{
		const FDefinitionInfo& ContextInfo = InfoCache.GetInfo(*ClassContext);
		const char* ContextCppName = ContextInfo.CppName.AsCString();
		const uLang::UTF8Char* DeclBegin = DeclBlock.ToStringView()._Begin;
		const CUTF8String DeclString = CUTF8StringView(DeclBegin + DeclIdxBegin, DeclBegin + DeclIdxEnd);

		{
			FVniBlockWriter::FScopedLine ImplLine = ImplBlock.MakeScopedLine();
			WriteFunctionReturn(FunctionInfo, "", ImplBlock, false);
			ImplBlock.WriteFormat(" %s::%s", ContextCppName, DeclString.AsCString());
		}

		FVniBlockWriter::FScopedIndent ImplBody = ImplBlock.MakeScopedIndent(/*bEmitBraces =*/true);
		ImplBlock.WriteFormattedLine(R"(static_assert(false, "This `%s` method must be manually authored.");)", BaseOverrideFunctionInfo.VerseName.AsCString());

		FVniBlockWriter::FScopedLine HasFunctionBlockLine = InteropBlock.MakeScopedLine();

		auto WriteMethodPointerType = [&](bool bIncludeDecidesContext)
		{
			InteropBlock << "V_COMMA_SEPARATED(";
			WriteFunctionReturn(FunctionInfo, "", InteropBlock, false);

			InteropBlock.WriteFormat("(%s::*)(", ContextCppName);
			bool bNeedsComma = false;
			if (bCoroutine)
			{
				InteropBlock << "TVerseCall<";
				WriteCppTypeStr(&ResultType, ECppTypeContext::Return, InteropBlock);
				InteropBlock << ">";
				bNeedsComma = true;
			}
			if (bIncludeDecidesContext)
			{
				bNeedsComma = EmitOptionalCommaNoSpace(bNeedsComma, InteropBlock);
				InteropBlock << "FDecidesContext";
			}
			for (const CDataDefinition* Param : Signature.GetParams())
			{
				bNeedsComma = EmitOptionalCommaNoSpace(bNeedsComma, InteropBlock);
				CExprDefinition* ParamNode = Param->GetIrNode();
				if (const CTypeVariable* ImplicitParam = Param->_ImplicitParam)
				{
					WriteParamStr(
						CSymbol(),
						ImplicitParam->GetPositiveType(),
						ParamNode && ParamNode->Value(),
						InteropBlock);
				}
				else
				{
					WriteParamStr(
						CSymbol(),
						Param->GetType(),
						ParamNode && ParamNode->Value(),
						InteropBlock);
				}
			}
			if (!bCoroutine && bResultIsIncompleteType)
			{
				bNeedsComma = EmitOptionalCommaNoSpace(bNeedsComma, InteropBlock);
				WriteCppTypeStr(&ResultType, ECppTypeContext::Return, InteropBlock);
				InteropBlock << '&';
			}
			InteropBlock << "))";
		};

		// Add check to determine if C++ user function exists (modules get linker error if function missing)
		if (FunctionInfo.bDecides && !bCoroutine)
		{
			InteropBlock.WriteFormat("V_DECLARE_HAS_DECIDES_METHOD(%s, %s, ", CppName, MangledVerseName);
			WriteMethodPointerType(/*bIncludeDecidesContext=*/false);
			InteropBlock << ", ";
			WriteMethodPointerType(/*bIncludeDecidesContext=*/true);
			InteropBlock << ')';
		}
		else
		{
			InteropBlock.WriteFormat("V_DECLARE_HAS_METHOD(%s, %s, ", CppName, MangledVerseName);
			WriteMethodPointerType(/*bIncludeDecidesContext=*/false);
			InteropBlock << ')';
		}

		StaticAssertBlock.WorkingIndent = InteropBlock.WorkingIndent + 1;
		StaticAssertBlock.bInMacroScope = InteropBlock.bInMacroScope;
		FVniBlockWriter::FScopedLine StaticAssertBlockLine = StaticAssertBlock.MakeScopedLine();
		if (FunctionInfo.bDecides && !bCoroutine)
		{
			StaticAssertBlock.WriteFormat(
				"static_assert(V_HAS_METHOD(%s, %s), \"%s must declare exactly one matching const or non-const overload, with or without a leading FDecidesContext. The signature without the context is ",
				ContextCppName, MangledVerseName, ContextCppName);
		}
		else
		{
			StaticAssertBlock.WriteFormat("V_STATIC_ASSERT_HAS_METHOD(%s, %s, \"", ContextCppName, MangledVerseName);
		}
		WriteFunctionReturn(FunctionInfo, "", StaticAssertBlock, false);
		StaticAssertBlock.WriteFormat(" %s\");", DeclString.AsCString());
	}
}

static void WriteUhtFunctionName(FVniBlockWriter& UhtFunctionBlock, const FFunctionInfo& FunctionInfo)
{
	uLang::CUTF8StringView NameView = FunctionInfo.DecoratedVerseName.ToStringView();
	int32_t ClosingIndex = NameView.Find(')');
	if (ClosingIndex != uLang::IndexNone)
	{
		NameView = NameView.SubViewTrimBegin(ClosingIndex + 1);
	}
	UhtFunctionBlock << FVniBlockWriter::Indent << "// You may need to add 'verse = (name = \"" << NameView << "\")' if the verse name needs 'where' for a template type" << FVniBlockWriter::EndLine;
}

void FNativeInterfaceWriter::WriteFunctionUhtDecl(
	const FFunctionInfo& FunctionInfo,
	const uLang::CNominalType* ClassContext,
	bool bIsVirtual)
{
	using namespace uLang;

	WriteUhtFunctionName(UhtFunctionBlock, FunctionInfo);
	FUhtSpecifiers Specifiers;
	Specifiers.VerseSpecifiers.Insert("verse_callable", {});
	if (FunctionInfo.bDecides)
	{
		Specifiers.VerseSpecifiers.Insert("decides", {});
	}
	if (FunctionInfo.bNoRollback)
	{
		Specifiers.VerseSpecifiers.Insert("no_rollback", {});
	}
	if (FunctionInfo.bAlwaysOpen)
	{
		Specifiers.VerseSpecifiers.Insert("rtfm_always_open", {});
	}
	if (!FunctionInfo.bEffectful)
	{
		Specifiers.VerseSpecifiers.Insert("no_effect", {});
	}
	if (!FunctionInfo.bWrites)
	{
		Specifiers.VerseSpecifiers.Insert("read_only", {});
	}
	if (FunctionInfo.bOverride)
	{
		Specifiers.VerseSpecifiers.Insert("override", {});
	}
	Specifiers.Write("UFUNCTION", true, UhtFunctionBlock);
	UhtFunctionBlock << FVniBlockWriter::Indent;
	if (bIsVirtual)
	{
		UhtFunctionBlock << "virtual ";
	}
	else if (ClassContext == nullptr)
	{
		UhtFunctionBlock << "static ";
	}
	WriteFunctionReturn(FunctionInfo, " ", UhtFunctionBlock, false);
	WriteFunctionDeclNameAndArgs(FunctionInfo, ClassContext, UhtFunctionBlock);
	if (bIsVirtual)
	{
		UhtFunctionBlock << " = 0";
	}
	UhtFunctionBlock << ';' << FVniBlockWriter::EndLine << FVniBlockWriter::EndLine;
}

void FNativeInterfaceWriter::WriteFunctionCallable(
	const FFunctionInfo& FunctionInfo,
	EFunctionHookContext Context,
	const uLang::CClass* MaybeInterface,
	bool bWriteToUht)
{
	// This handles native_callables only
	using namespace uLang;

	// Always use the base override function
	const FFunctionInfo& BaseOverriddenFunctionInfo = *FunctionInfo.BaseOverriddenInfo;
	const char* VerseName = BaseOverriddenFunctionInfo.VerseName.AsCString();
	const char* DecoratedVerseName = BaseOverriddenFunctionInfo.DecoratedVerseName.AsCString();
	const char* MangledVerseName = BaseOverriddenFunctionInfo.MangledVerseName.AsCString();
	const uLang::SSignature& Signature = *BaseOverriddenFunctionInfo.Signature;
	const CFunctionType* FunctionType = Signature.GetFunctionType();
	bool bCoroutine = BaseOverriddenFunctionInfo.bSuspends;
	bool bDecides = BaseOverriddenFunctionInfo.bDecides;
	const uLang::CTypeBase& ResultType = *BaseOverriddenFunctionInfo.ResultType;
	bool bResultIsIncompleteType = BaseOverriddenFunctionInfo.bResultIsIncompleteType;
	bool bNeedsNamedParams = false;
	for (const CDataDefinition* Param : Signature.GetParams())
	{
		bNeedsNamedParams |= Param->_bNamed;
	}
	bNeedsNamedParams &= !bUseVerseBPVM;

	if (bWriteToUht)
	{
		WriteUhtFunctionName(UhtFunctionBlock, FunctionInfo);
		FUhtSpecifiers Specifiers;
		Specifiers.VerseSpecifiers.Insert("native_callable", {});
		if (bDecides)
		{
			Specifiers.VerseSpecifiers.Insert("decides", {});
		}
		if (FunctionInfo.bOverride)
		{
			Specifiers.VerseSpecifiers.Insert("override", {});
		}
		Specifiers.Write("UFUNCTION", true, UhtFunctionBlock);
		UhtFunctionBlock << FVniBlockWriter::Indent;
		if (MaybeInterface != nullptr)
		{
			UhtFunctionBlock << "virtual ";
		}
		else if (Context == EFunctionHookContext::Module)
		{
			UhtFunctionBlock << "static ";
		}
	}

	// Function declaration: for modules, in header namespace DeclCallBlock; otherwise, in class macro InterfaceBlock
	FVniBlockWriter& DeclWriter = Context == EFunctionHookContext::Module ? DeclCallBlock : InterfaceBlock;
	{
		FVniBlockWriter::FScopedLine DeclLine = DeclWriter.MakeScopedLine();

		int32_t DeclIdxBegin = DeclWriter.ByteLen();
		WriteFunctionReturn(FunctionInfo, "", DeclWriter, true);
		if (bWriteToUht)
		{
			WriteFunctionReturn(FunctionInfo, "", UhtFunctionBlock, true);
		}

		DeclWriter.WriteFormat(" %s(V_EXEC_CONTEXT_PARAM", VerseName);
		if (bWriteToUht)
		{
			UhtFunctionBlock << ' ' << VerseName << '(';
		}

		if (bDecides)
		{
			// <native_callable><decides> functions take an FDecidesContext parameter so that the
			// native caller is required to call FDecidesContext::Transact themselves to obtain one,
			// ensuring a failure context exists before calling into Verse.
			DeclWriter << ", FDecidesContext _Verse_Private___DecidesContext";
		}

		bool bUhtNeedsComma = false;
		for (const CDataDefinition* Param : Signature.GetParams())
		{
			const CTypeVariable* ImplicitParam = Param->_ImplicitParam;
			CSymbol ParamName = ImplicitParam != nullptr ? ImplicitParam->GetName() : Param->GetName();
			const CTypeBase* ParamType = ImplicitParam != nullptr ? ImplicitParam->GetPositiveType() : Param->GetType();
			CExprDefinition* ParamNode = Param->GetIrNode();

			DeclWriter << ", ";
			WriteParamStr(
				ParamName,
				ParamType,
				ParamNode && ParamNode->Value(),
				DeclWriter);

			if (bWriteToUht)
			{
				bUhtNeedsComma = EmitOptionalComma(bUhtNeedsComma, UhtFunctionBlock);
				WriteParamStr(
					ParamName,
					ParamType,
					ParamNode && ParamNode->Value(),
					UhtFunctionBlock);
			}
		}
		if (!bCoroutine && bResultIsIncompleteType)
		{
			DeclWriter << ", ";
			WriteCppTypeStr(&ResultType, ECppTypeContext::Return, DeclWriter, /*bIsNativeCallable =*/true);
			DeclWriter << "& _Verse_Private___Result";

			if (bWriteToUht)
			{
				bUhtNeedsComma = EmitOptionalComma(bUhtNeedsComma, UhtFunctionBlock);
				WriteCppTypeStr(&ResultType, ECppTypeContext::Return, UhtFunctionBlock, /*bIsNativeCallable =*/true);
				UhtFunctionBlock << "& Result";
			}
		}

		DeclWriter << ')';
		int32_t DeclIdxEnd = DeclWriter.ByteLen();

		if (bWriteToUht)
		{
			UhtFunctionBlock << ')';
			if (MaybeInterface != nullptr)
			{
				UhtFunctionBlock << " = 0";
			}
			UhtFunctionBlock << ';' << FVniBlockWriter::EndLine << FVniBlockWriter::EndLine;
		}

		// For modules, this is only a declaration; for instances it is also the definition.
		// The corresponding definition in the CPP namespace ThunkBlock forwards to the definition below.
		if (Context == EFunctionHookContext::Module)
		{
			DeclWriter << ';';

			const uLang::UTF8Char* DeclBegin = DeclWriter.ToStringView()._Begin;
			const CUTF8String DeclString = CUTF8StringView(DeclBegin + DeclIdxBegin, DeclBegin + DeclIdxEnd);

			const CModulePart* ModulePart = BaseOverriddenFunctionInfo.Function->GetModulePart();
			const uLang::CUTF8String ModulePartCStr = ModulePart ? InfoCache.GetInfo(*ModulePart).CppName : "UnknownModule";

			ThunkBlock.WriteLine(DeclString);

			FVniBlockWriter::FScopedIndent ThunkIndent = ThunkBlock.MakeScopedIndent(/*bEmitBraces =*/true);
			ThunkBlock.WriteFormattedLine("return %s::%s(", ModulePartCStr.AsCString(), VerseName);

			FVniBlockWriter::FScopedIndent ParamIndent = ThunkBlock.MakeScopedIndent(/*bEmitBraces =*/false);
			FVniBlockWriter::FScopedLine ParamLine = ThunkBlock.MakeScopedLine();

			ThunkBlock << "_V_EXEC_CONTEXT_PARAM_NAME";
			if (bDecides)
			{
				ThunkBlock << ',' << FVniBlockWriter::EndLineAndKeepIndent << "_Verse_Private___DecidesContext";
			}
			for (const CDataDefinition* Param : Signature.GetParams())
			{
				uLang::CUTF8StringView RemappedParamName = GetRemappedParameterName(*Param);
				ThunkBlock << ',' << FVniBlockWriter::EndLineAndKeepIndent << RemappedParamName;
			}
			if (!bCoroutine && bResultIsIncompleteType)
			{
				ThunkBlock << ',' << FVniBlockWriter::EndLineAndKeepIndent;
				ThunkBlock << "_Verse_Private___Result";
			}
			ThunkBlock << ");";

			FVniBlockWriter::FScopedLine InterfaceLine = InterfaceBlock.MakeScopedLine();
			InterfaceBlock << "static " << DeclString;
		}
	}

	// Function definition: call the actual implementation.
	FVniBlockWriter::FScopedIndent InterfaceIndent = InterfaceBlock.MakeScopedIndent(/*bEmitBraces =*/true);

	{
		FVniBlockWriter::FScopedLine ScopedLine = InterfaceBlock.MakeScopedLine();

		WriteCppTypeStr(FunctionType, ECppTypeContext::Value, InterfaceBlock, /*bIsNativeCallable=*/true);
		InterfaceBlock << " Callee{_V_EXEC_CONTEXT_PARAM_NAME";
		switch (Context)
		{
		case EFunctionHookContext::Instance:
		{
			InterfaceBlock << ", this";
		}
		break;
		case EFunctionHookContext::Module:
		{
			if (bUseVerseBPVM)
			{
				InterfaceBlock << ", V_SAFE_STATIC_CONTEXT()";
			}
			else
			{
				InterfaceBlock << ", VNI_PACKAGE, VNI_MODULE";
			}
		}
		break;
		case EFunctionHookContext::Interface:
		{
			InterfaceBlock << ", V_SAFE_INTERFACE_CONTEXT()";
		}
		break;
		default:
			ULANG_UNREACHABLE();
		}
		if (bUseVerseBPVM)
		{
			InterfaceBlock.WriteFormat(", TEXT(\"%s\")", MangledVerseName);
		}
		else
		{
			InterfaceBlock.WriteFormat(", \"%s\"", DecoratedVerseName);
		}
		InterfaceBlock << "};";
	}

	{
		FVniBlockWriter::FScopedLine ScopedLine = InterfaceBlock.MakeScopedLine();

		if (bCoroutine || !ResultType.GetNormalType().IsA<CVoidType>())
		{
			InterfaceBlock << "return ";
		}

		if (bNeedsNamedParams)
		{
			InterfaceBlock << "Callee.CallWithNamedParams(_V_EXEC_CONTEXT_PARAM_NAME, ECallWithNamedParams::UnsafeDoNotUse";
		}
		else
		{
			InterfaceBlock << "Callee(_V_EXEC_CONTEXT_PARAM_NAME";
		}

		if (!bCoroutine && bResultIsIncompleteType)
		{
			// TVerseFunctions returning EVerseNativeCallResult take the actual return value by reference in the second argument
			InterfaceBlock << ", _Verse_Private___Result";
		}
		if (bDecides)
		{
			// Pass through the caller-provided context obtained via FDecidesContext::Transact
			InterfaceBlock << ", _Verse_Private___DecidesContext";
		}
		if (bNeedsNamedParams)
		{
			InterfaceBlock << ", (TArrayView<const FUtf8StringView>){";
			bool bFirst = true;
			for (const CDataDefinition* Param : Signature.GetParams())
			{
				if (Param->_bNamed)
				{
					if (!bFirst)
					{
						InterfaceBlock << ", ";
					}
					bFirst = false;
					InterfaceBlock << "\"" << Param->GetName().AsStringView() << "\"";
				}
			}
			InterfaceBlock << "}";
		}
		for (const CDataDefinition* Param : Signature.GetParams())
		{
			InterfaceBlock << ", " << GetRemappedParameterName(*Param);
		}
		InterfaceBlock << ");";
	}
}

void FNativeInterfaceWriter::WriteFunctionThunk(
	const FFunctionInfo& FunctionInfo,
	const uLang::CScope* Scope,
	const FVniBlockWriter& StaticAssertBlock)
{
	using namespace uLang;

	// Always use the base override function
	const FFunctionInfo& BaseOverrideFunctionInfo = *FunctionInfo.BaseOverriddenInfo;
	const char* MangledVerseName = BaseOverrideFunctionInfo.MangledVerseName.AsCString();
	const char* CppName = BaseOverrideFunctionInfo.CppName.AsCString();
	const uLang::SSignature& Signature = *BaseOverrideFunctionInfo.Signature;

	// These flags already take into account the base override function
	const bool bCoroutine = FunctionInfo.bSuspends;
	const bool bDecides = FunctionInfo.bDecides;
	const bool bEffectful = FunctionInfo.bEffectful;
	const bool bWrites = FunctionInfo.bWrites;
	const bool bNoRollback = FunctionInfo.bNoRollback;
	const bool bAlwaysOpen = FunctionInfo.bAlwaysOpen;

	const uLang::CTypeBase& ResultType = bUseVerseBPVM
		? *BaseOverrideFunctionInfo.ResultType
		: (bCoroutine ? SemProgram->_voidType : *Signature.GetReturnType());
	const bool bResultIsIncompleteType = IsIncompleteType(ResultType);
	const bool bResultIsVoidType = ResultType.GetNormalType().IsA<CVoidType>();

	// Write _exec_ wrapper that checks for native method implementation
	{
		if (bNoRollback)
		{
			InteropBlock.WriteFormattedLine("V_DECLARE_EXEC_NOROLLBACK(%s)", MangledVerseName);
		}
		else if (bCoroutine)
		{
			InteropBlock.WriteFormattedLine("V_DECLARE_EXEC_SUSPENDS(%s)", MangledVerseName);
		}
		else
		{
			InteropBlock.WriteFormattedLine("V_DECLARE_EXEC(%s)", MangledVerseName);
		}

		FVniBlockWriter::FScopedIndent ScopedIndent = InteropBlock.MakeScopedIndent(/*bEmitBraces=*/true);

		// Insert static assert
		InteropBlock << StaticAssertBlock;

		// Call templated implementation based on existence of the method
		InteropBlock.WriteFormattedLine("V_CALL_IMPL(ThisClass, %s);", MangledVerseName);
	}

	// Write marshalling code to invoke the native method if it exists
	{
		if (Scope->GetKind() == CScope::EKind::Module)
		{
			InteropBlock.WriteFormattedLine("V_DECLARE_IMPL(%s, true)", MangledVerseName);
		}
		else
		{
			InteropBlock.WriteFormattedLine("V_DECLARE_IMPL(%s, !V_HAS_METHOD(_Verse_Private___This,%s)) {}", MangledVerseName, MangledVerseName);
			InteropBlock.WriteFormattedLine("V_DECLARE_IMPL(%s, V_HAS_METHOD(_Verse_Private___This,%s))", MangledVerseName, MangledVerseName);
		}

		FVniBlockWriter::FScopedIndent ScopedIndent = InteropBlock.MakeScopedIndent(/*bEmitBraces=*/true);

		// Extract params from the VM
		InteropBlock.WriteLine("V_MARSHALLING_PARAM_BEGIN");
		if (bEffectful)
		{
			InteropBlock.WriteLine("V_REQUIRE_CONCRETE_EFFECT_TOKEN");
		}
		if (bWrites)
		{
			InteropBlock.WriteLine("V_BUMP_NATIVE_WRITE_EPOCH");
		}
		if (!(bUseVerseBPVM && bCoroutine))
		{
			const CExprFunctionDefinition* BaseOverriddenFunctionDefinition = BaseOverrideFunctionInfo.Function->GetAstNode();
			const TSPtr<CExpressionBase>& Element = BaseOverriddenFunctionDefinition->Element();
			ULANG_ASSERTF(Element, "Function definition AST node must have an element.");
			ULANG_ASSERTF(Element->GetNodeType() == EAstNodeType::Invoke_Invocation, "Function definition element AST node must be an invocation.");
			const CExprInvocation& ElementInvocation = static_cast<const CExprInvocation&>(*Element);
			const uLang::CExpressionBase& ParamExpression = *ElementInvocation.GetArgument();
			WriteParamMarshallingMacros(ParamExpression, Signature.GetParams().begin(), InteropBlock);
		}
		InteropBlock.WriteLine("V_MARSHALLING_END");

		// Native call
		{
			FVniBlockWriter::FScopedLine ScopedLine = InteropBlock.MakeScopedLine();
			InteropBlock << "V_NATIVE_BEGIN(ThisClass, " << (bAlwaysOpen ? "true" : "false") << ", V_COMMA_SEPARATED(";
			if (bUseVerseBPVM)
			{
				if (bCoroutine)
				{
					InteropBlock << "FVerseResult";
				}
				else
				{
					WriteCppTypeStr(&ResultType, ECppTypeContext::Value, InteropBlock);
				}
			}
			else
			{
				WriteCppTypeStr(&ResultType, ECppTypeContext::Value, InteropBlock);
			}
			InteropBlock << "))";
		}

		if (bUseVerseBPVM && bCoroutine)
		{
			WriteCoroutineTask(CppName, Signature, Scope->GetKind() != CScope::EKind::Module, FunctionInfo.Function->_ExtensionFieldAccessorKind, InteropBlock);
		}
		if (!bUseVerseBPVM && !bCoroutine && !bDecides && (bResultIsIncompleteType || bResultIsVoidType))
		{
			FVniBlockWriter::FScopedLine ScopedLine = InteropBlock.MakeScopedLine();
			InteropBlock << "__NativeReturnValue.Emplace();";
		}
		const bool bSupportsOptionalDecidesContext = bDecides && !bCoroutine && Scope->GetKind() != CScope::EKind::Module;
		auto WriteNativeCall = [&](bool bIncludeDecidesContext)
		{
			FVniBlockWriter::FScopedLine ScopedLine = InteropBlock.MakeScopedLine();
			if (bCoroutine)
			{
				if (bUseVerseBPVM)
				{
					InteropBlock << "*__NativeReturnValue = ";
				}
				else
				{
					InteropBlock << "__ControlFlow = ";
				}
			}
			else if (!bResultIsIncompleteType && (bDecides || !bResultIsVoidType))
			{
				if (bUseVerseBPVM)
				{
					InteropBlock << "*";
				}
				InteropBlock << "__NativeReturnValue = ";
			}
			if (Scope->GetKind() == CScope::EKind::Module)
			{
				InteropBlock.WriteFormat("verse::%s::", Scope->GetScopeName().AsCString());
			}
			else
			{
				if (bUseVerseBPVM && bCoroutine)
				{
					InteropBlock << "((FTask*)V_THIS)->_Self->";
				}
				else if (bSupportsOptionalDecidesContext)
				{
					// Make the receiver type dependent so only the selected call is instantiated.
					InteropBlock << "static_cast<_Verse_Private___This*>(V_THIS)->";
				}
				else
				{
					InteropBlock << "V_THIS->";
				}
			}

			InteropBlock.WriteFormat("%s(", CppName);

			bool bNeedsComma = false;
			if (bCoroutine)
			{
				if (bUseVerseBPVM)
				{
					InteropBlock << "(FTask*)V_THIS";
				}
				else
				{
					InteropBlock << "{__Context}";
				}
				bNeedsComma = true;
			}
			if (bIncludeDecidesContext)
			{
				bNeedsComma = EmitOptionalComma(bNeedsComma, InteropBlock);
				InteropBlock << "FDecidesContext(FDecidesContext::EDefaultContruct::UnsafeDoNotUse)";
			}
			for (const CDataDefinition* Param : Signature.GetParams())
			{
				bNeedsComma = EmitOptionalComma(bNeedsComma, InteropBlock);
				if (bUseVerseBPVM && bCoroutine)
				{
					InteropBlock << "((FTask*)V_THIS)->";
				}
				InteropBlock << GetRemappedParameterName(*Param);
			}
			if (!bCoroutine && bResultIsIncompleteType)
			{
				bNeedsComma = EmitOptionalCommaNoSpace(bNeedsComma, InteropBlock);
				if (bUseVerseBPVM)
				{
					InteropBlock << "*__NativeReturnValue";
				}
				else
				{
					if (bDecides)
					{
						InteropBlock << "__NativeReturnValue";
					}
					else
					{
						InteropBlock << "*__NativeReturnValue";
					}
				}
			}

			InteropBlock << ");";
		};

		if (bSupportsOptionalDecidesContext)
		{
			InteropBlock.WriteFormattedLine("if constexpr (V_HAS_METHOD_DECIDES_CONTEXT(_Verse_Private___This, %s))", MangledVerseName);
			{
				FVniBlockWriter::FScopedIndent BranchIndent = InteropBlock.MakeScopedIndent(/*bEmitBraces =*/true);
				WriteNativeCall(/*bIncludeDecidesContext=*/true);
			}
			InteropBlock.WriteLine("else");
			{
				FVniBlockWriter::FScopedIndent BranchIndent = InteropBlock.MakeScopedIndent(/*bEmitBraces =*/true);
				WriteNativeCall(/*bIncludeDecidesContext=*/false);
			}
		}
		else
		{
			WriteNativeCall(/*bIncludeDecidesContext=*/false);
		}
		if (bUseVerseBPVM && bCoroutine)
		{
			InteropBlock.WriteLine("((FTask*)V_THIS)->_bEverSuspended = true;");
		}

		InteropBlock.WriteFormattedLine("V_NATIVE_END(%s)", bAlwaysOpen ? "true" : "false");
		InteropBlock.WriteFormattedLine("V_REPORT_FUNCTION_CALL(\"%s\", \"%s\");", 
			FunctionInfo.Function->GetDecoratedName(static_cast<uint16_t>(uLang::EFunctionStringFlag::Simple)).AsCString(), 
			FunctionInfo.Function->GetQualifier().AsCString());
	}
}

void FNativeInterfaceWriter::WriteCoroutineTask(const char* Name, const uLang::SSignature& Signature, bool bIsInstance, uLang::EExtensionFieldAccessorKind ExtensionFieldAccessorKind, FVniBlockWriter& TaskBlock)
{
	using namespace uLang;

	TaskBlock.WriteLine("struct FTask : verse::task");
	FVniBlockWriter::FScopedIndent TaskIndent = TaskBlock.MakeScopedIndent(/*bEmitBraces =*/true, /*bEmitSemicolon =*/true);

	// Note!!! - The order of these must match the task structure generated by the VM at
	// FSolClassGenerator::FindOrGenerateFunctionFromFunction() in SolarisClassGenerator.cpp

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Self?
	if (bIsInstance)
	{
		TaskBlock.WriteLine("V_THIS_CLASS* _Self;");
	}

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Parameters?

	// The whole sequence of arguments gets a single tuple FProperty, which may include trailing padding.
	// Wrapping the arguments in an anonymous struct preserves that padding, pushing any following fields
	// (i.e. _RetVal if it exists) past it, to match their FProperty offsets.
	TaskBlock.WriteLine("struct");
	TaskBlock.WriteLine("{");
	if (Signature.HasParams())
	{
		auto WriteParam = [this, &TaskBlock](const CDataDefinition* Param)
			{
				FVniBlockWriter::FScopedLine ScopedParam = TaskBlock.MakeScopedLine();
				if (!Param->GetType())
				{
					Diagnostics.AppendGlitch("Attempting to write invalid (null) typed name.");
				}
				else if (Param->GetIrNode()->Value())
				{
					TaskBlock << "TOptional<";
					WriteCppTypeStr(Param->GetType(), ECppTypeContext::Value, TaskBlock);
					TaskBlock << "> ";
					TaskBlock << GetRemappedParameterName(*Param);
					TaskBlock << ';';
				}
				else if (WriteCppTypeStr(Param->GetType(), ECppTypeContext::Value, TaskBlock))
				{
					TaskBlock << ' ';
					TaskBlock << GetRemappedParameterName(*Param);
					TaskBlock << ';';
				}
			};

		FVniBlockWriter::FScopedIndent ScopedIndent = TaskBlock.MakeScopedIndent();

		// If this is an extension method with at least self + 2 parameters
		// the parameters need to be bundled in a struct to enforce proper alignment
		if (ExtensionFieldAccessorKind == EExtensionFieldAccessorKind::ExtensionMethod
			&& Signature.NumParams() >= 3)
		{
			// First write self parameter
			WriteParam(Signature.GetParams()[0]);

			// Then write the rest inside a nested struct to enforce proper alignment
			TaskBlock.WriteLine("struct");
			TaskBlock.WriteLine("{");
			{
				FVniBlockWriter::FScopedIndent NestedIndent = TaskBlock.MakeScopedIndent();
				for (int32_t ParamIndex = 1; ParamIndex < Signature.NumParams(); ++ParamIndex)
				{
					WriteParam(Signature.GetParams()[ParamIndex]);
				}
			}
			TaskBlock.WriteLine("};");
		}
		else
		{
			for (const CDataDefinition* Param : Signature.GetParams())
			{
				WriteParam(Param);
			}
		}
	}
	else
	{
		// No parameters corresponds to an empty tuple, which will have a
		// single byte property added to ensure it is not empty.
		FVniBlockWriter::FScopedIndent ScopedIndent = TaskBlock.MakeScopedIndent();
		TaskBlock.WriteLine("char Arguments;");
	}
	TaskBlock.WriteLine("};");

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Return(s)?

	// Since this is already a coroutine, we could maybe handle errors by just ceasing execution / setting a state,
	// so no need to treat native callables specially?
	const uLang::CTypeBase& ResultType = GetFallibleReturnType(*Signature.GetFunctionType());

	if (!ResultType.GetNormalType().IsA<CVoidType>())
	{
		FVniBlockWriter::FScopedLine ScopedReturn = TaskBlock.MakeScopedLine();
		WriteCppTypeStr(&ResultType, ECppTypeContext::Value, TaskBlock);
		TaskBlock << " _RetVal;";
	}
}

bool FNativeInterfaceWriter::WriteCppTypeStr(const uLang::CTypeBase* Type, ECppTypeContext CppContext, FVniBlockWriter& OutWriter, bool bIsNativeCallable)
{
	using namespace uLang;

	if (Type == nullptr)
	{
		Diagnostics.AppendGlitch("Unexpected null type.");
		return false;
	}

	const CNormalType& NormalType = Type->GetNormalType();

	if (CppContext == ECppTypeContext::ClassMember && !NormalType.IsA<CPointerType>())
	{
		OutWriter << "TVal<";
		const bool bSuccess = WriteCppTypeStr(Type, ECppTypeContext::Value, OutWriter, bIsNativeCallable);
		OutWriter << ">";
		return bSuccess;
	}
	else
	{
		bool bSuccess = false;
        bool bWroteNativeCallableWrapper = false;
		if (CppContext == ECppTypeContext::Return
			&& OutWriter.IsVNI()
			&& bIsNativeCallable
			&& NormalType.GetKind() != ETypeKind::Void
			&& !IsIncompleteType(*Type)) // Incomplete types use the EVerseNativeCallResult mechanism instead of TIfNoRuntimeError
		{
			OutWriter << "TIfNoRuntimeError<";
			bIsNativeCallable = false;
			bWroteNativeCallableWrapper = true;
		}

		switch (NormalType.GetKind())
		{
		case ETypeKind::Unknown:
			Diagnostics.AppendGlitch("Tried to convert `unknown` type to C++ equivalent - likely due to a compiler error in the Verse source.");
            bSuccess = false;
            break;

		case ETypeKind::False:
			OutWriter << "EVerseFalse";
			bSuccess = true;
			break;
			
		case ETypeKind::True:
		case ETypeKind::Void:
			OutWriter << (CppContext == ECppTypeContext::Return ? "void" : "EVerseTrue");
			bSuccess = true;
			break;

		case ETypeKind::Any:
		case ETypeKind::Comparable:
			OutWriter << "FVerseValue";
			if (CppContext == ECppTypeContext::Parameter)
			{
				OutWriter << " const&";
			}
			bSuccess = true;
			break;

		case ETypeKind::Variable:
		{
			const CTypeVariable& TypeVariable = NormalType.AsChecked<CTypeVariable>();
			bSuccess = WriteCppTypeStr(
				TypeVariable.GetPositiveType()->GetNormalType().AsChecked<CTypeType>().PositiveType(),
				CppContext,
				OutWriter,
				bIsNativeCallable);
			break;
		}

		case ETypeKind::Logic: OutWriter << "bool";   bSuccess = true; break;
		case ETypeKind::Int:   OutWriter << "int64";  bSuccess = true; break;
		case ETypeKind::Rational:   OutWriter << "FVerseRational"; bSuccess = true; break;
		case ETypeKind::Float: OutWriter << "double"; bSuccess = true; break;
		case ETypeKind::Char8:  OutWriter << "verse::char8";  bSuccess = true; break;
		case ETypeKind::Char32: OutWriter << "verse::char32"; bSuccess = true; break;
		case ETypeKind::Range:
			OutWriter << "FVerseIntRange";
			bSuccess = true;
			break;

		case ETypeKind::Class:
			{
				const CClass* TypeClass = NormalType.AsChecked<CClass>()._Generalized;
				const FDefinitionInfo& ClassInfo = InfoCache.GetInfo(*TypeClass);
				if (TypeClass->IsStruct())
				{
					// Does not need to recurse members - includes whole definition
					if (OutWriter.IsVNI())
					{
						WorkingClassDependencies.AddUnique(TypeClass);
						OutWriter << ClassInfo.QualifiedCppName;
					}
					else
					{
						OutWriter << ClassInfo.QualifiedImportName;
					}
					if (CppContext == ECppTypeContext::Parameter)
					{
						OutWriter << " const&";
					}
				}
				else if (TypeClass->IsInterface())
				{
					OutWriter << "TInterfaceInstance<" << (OutWriter.IsVNI() ? ClassInfo.QualifiedCppName : ClassInfo.QualifiedImportName) << ">";
					// Does not need to recurse - writes out forward declaration
					if (OutWriter.IsVNI())
					{
						WorkingInterfaceDependencies.AddUnique(TypeClass);
					}
					bSuccess = true;
					break;
				}
				else if (!TypeClass->IsNative())
				{
					// If the class is not native, export it as UObject to avoid declaring the class in C++.
					OutWriter << "TNonNullPtr<UObject>";
				}
				else
				{
					// Does not need to recurse members - reference is sufficient
					if (TypeClass == SemProgram->GetTaskClass())
					{
						OutWriter << "FVerseTask";
					}
					else if (OutWriter.IsVNI())
					{
						WorkingClassDependencies.AddUnique(TypeClass);
						OutWriter << "TNonNullPtr<" << ClassInfo.QualifiedCppName << '>';
					}
					else
					{
						OutWriter << "TNonNullPtr<" << ClassInfo.QualifiedImportName << '>';
					}
				}
				bSuccess = true;
				break;
			}

		case ETypeKind::Pointer:
			{
				const CPointerType* PointerType = &NormalType.AsChecked<CPointerType>();
				OutWriter << "verse::TPtr<";
				bSuccess = WriteCppTypeStr(PointerType->PositiveValueType(), ECppTypeContext::Value, OutWriter);
				OutWriter << ">";
				if (CppContext == ECppTypeContext::Parameter)
				{
					OutWriter << " const&";
				}
			}
			break;

		case ETypeKind::Enumeration:
			{
				const CEnumeration* EnumType = &NormalType.AsChecked<CEnumeration>();
				WorkingEnumDependencies.AddUnique(EnumType);
				OutWriter << "E" << EnumType->GetName().AsCString();
				bSuccess = true;
				break;
			}

		case ETypeKind::Array:
			{
				const CArrayType& ArrayType = NormalType.AsChecked<CArrayType>();
				bSuccess = false;
				if(ArrayType.IsStringType())
				{
					// 'string'
					OutWriter << "verse::string";
					bSuccess = true;
				}
				else
				{
					OutWriter << "TArray<";
					bSuccess = WriteCppTypeStr(ArrayType.GetElementType(), ECppTypeContext::Value, OutWriter);
					OutWriter << '>';
				}
				if (CppContext == ECppTypeContext::Parameter)
				{
					OutWriter << " const&";
				}
				break;
			}


		case ETypeKind::Generator:
		{
			const CGeneratorType& GeneratorType = NormalType.AsChecked<CGeneratorType>();
			bSuccess = false;

			// TODO: generators are just arrays in the initial implementation
			OutWriter << "TArray<";
			bSuccess = WriteCppTypeStr(GeneratorType.GetElementType(), ECppTypeContext::Value, OutWriter);
			OutWriter << '>';

			if (CppContext == ECppTypeContext::Parameter)
			{
				OutWriter << " const&";
			}
			break;
		}

		case ETypeKind::Map:
			{
				const CMapType& MapType = NormalType.AsChecked<CMapType>();
				OutWriter << "TMap<";
				bSuccess = WriteCppTypeStr(MapType.GetKeyType(), ECppTypeContext::Value, OutWriter);
				OutWriter << ',';
				bSuccess &= WriteCppTypeStr(MapType.GetValueType(), ECppTypeContext::Value, OutWriter);
				OutWriter << '>';
				if (CppContext == ECppTypeContext::Parameter)
				{
					OutWriter << " const&";
				}
			}
            break;

		case ETypeKind::Tuple:
			{
				if (CppContext == ECppTypeContext::Parameter)
				{
					OutWriter << "const ";
				}

				bSuccess = WriteCppTupleTypeStr(&NormalType.AsChecked<CTupleType>(), OutWriter);

				if (CppContext == ECppTypeContext::Parameter)
				{
					OutWriter << "&";
				}
			}
			break;

		case ETypeKind::Option:
			{
				const COptionType* OptionType = &NormalType.AsChecked<COptionType>();
				OutWriter << "TOptional<";
				bSuccess = WriteCppTypeStr(OptionType->GetValueType(), ECppTypeContext::Value, OutWriter);
				OutWriter << ">";
				if (CppContext == ECppTypeContext::Parameter)
				{
					OutWriter << " const&";
				}
			}
			break;

		case ETypeKind::Type:
			{
				const CTypeType& TypeType = NormalType.AsChecked<CTypeType>();
				const CNormalType* NormalPositiveType = &SemanticTypeUtils::StripTypeVariables(TypeType.PositiveType()->GetNormalType());
				const ETypeConstraintFlags ConstraintFlags = TypeType.Constraints();

				const CClass* InnerClass = NormalPositiveType->AsNullable<CClass>();
				if (InnerClass && !InnerClass->IsInterface())
				{
					if (!InnerClass->IsNative())
					{
						Diagnostics.AppendGlitch("`%s` is not a native class. Only native classes can be specified for subtype() in native function signatures.", InnerClass->Definition()->AsNameCString());
					}

					const char* SubtypeText = GetConstraintTypeAsCString(ConstraintFlags, true);
					OutWriter << "verse::" << SubtypeText << "<";

					const FDefinitionInfo& ClassInfo = InfoCache.GetInfo(*InnerClass);
					OutWriter << (OutWriter.IsVNI() ? ClassInfo.QualifiedCppName : ClassInfo.QualifiedImportName);
					OutWriter << ">";
					if (OutWriter.IsVNI())
					{
						WorkingClassDependencies.AddUnique(InnerClass);
					}
				}
				else
				{
					const char* SubtypeText = GetConstraintTypeAsCString(ConstraintFlags, false);
					OutWriter << "verse::" << SubtypeText;
				}
				bSuccess = true;
				break;
			}

		case ETypeKind::Function:
			{
				const CFunctionType* FunctionType = &NormalType.AsChecked<CFunctionType>();
				const CTypeBase& ReturnType = FunctionType->GetReturnType();
				bool bCoroutine = FunctionType->GetEffects()[EEffect::suspends];
				bool bDecides = FunctionType->GetEffects()[EEffect::decides];
				bool bResultIsIncompleteType = IsIncompleteType(ReturnType);
				OutWriter << "TVerseFunction<";
				if (bCoroutine)
				{
					OutWriter << "FVerseResult";
				}
				else if (bResultIsIncompleteType)
				{
					OutWriter << "EVerseNativeCallResult";
				}
				else
				{
					bSuccess = WriteCppTypeStr(&ReturnType, ECppTypeContext::Return, OutWriter, false);
				}
				OutWriter << '(';
				bool bFirst = true;
				if (bCoroutine)
				{
					OutWriter << "TVerseCall<";
					bSuccess &= WriteCppTypeStr(&ReturnType, ECppTypeContext::Return, OutWriter, false);
					OutWriter << ">";
					bFirst = false;
				}
				if (bDecides)
				{
					if (bFirst)
					{
						bFirst = false;
					}
					else
					{
						OutWriter << ',';
					}
					OutWriter << "FDecidesContext";
				}
				if (bResultIsIncompleteType)
				{
					if (bFirst)
					{
						bFirst = false;
					}
					else
					{
						OutWriter << ',';
					}
					// TVerseFunctions returning EVerseNativeCallResult take the actual return value by reference in the first argument
					bSuccess &= WriteCppTypeStr(&ReturnType, ECppTypeContext::Return, OutWriter, /*bIsNativeCallable =*/true);
					OutWriter << '&';
				}
				for (const CTypeBase* ParamType : FunctionType->GetParamTypes())
				{
					if (bFirst)
					{
						bFirst = false;
					}
					else
					{
						OutWriter << ',';
					}
					bSuccess &= WriteCppTypeStr(ParamType, ECppTypeContext::Parameter, OutWriter);
				}
				OutWriter << ")>";
			}
			break;

		case ETypeKind::Named:
			{
				const CNamedType& NamedType = NormalType.AsChecked<CNamedType>();
				OutWriter << "TOptional<";
				bSuccess = WriteCppTypeStr(NamedType.GetValueType(), ECppTypeContext::Value, OutWriter);
				OutWriter << ">";
				if (CppContext == ECppTypeContext::Parameter)
				{
					OutWriter << " const&";
				}
				break;
			}

		case ETypeKind::Object:
		case ETypeKind::Persistable:
		case ETypeKind::Path:
		case ETypeKind::Module:
		case ETypeKind::Reference:
		case ETypeKind::Union:
		default:
			Diagnostics.AppendGlitch("Unhandled type (%s `%s`) - unable to convert to C++ equivalent.", TypeKindAsCString(NormalType.GetKind()), NormalType.AsCode().AsCString());
			break;
		}

		if (bWroteNativeCallableWrapper)
		{
			OutWriter << ">";
		}

		return bSuccess;
	}
}

bool FNativeInterfaceWriter::WriteCppTupleTypeStr(const uLang::CTupleType* Tuple, FVniBlockWriter& OutWriter)
{
	using namespace uLang;

	OutWriter << "verse::tuple<";

	bool    bSuccess = true;
	int32_t ElemNum  = Tuple->Num();

	for (const CTypeBase* ElementType : Tuple->GetElements())
	{
		bSuccess = WriteCppTypeStr(ElementType, ECppTypeContext::StructMember, OutWriter) && bSuccess;
		
		ElemNum--;

		if (ElemNum)
		{
			OutWriter << ", ";
		}
	}

	OutWriter << '>';

	return bSuccess;
}

bool FNativeInterfaceWriter::WriteBraceInitializerStr(const uLang::CTypeBase* Type, FVniBlockWriter& OutWriter)
{
	using namespace uLang;

	if (!Type)
	{
		return false;
	}
	const CNormalType& NormalType = Type->GetNormalType();
	if (NormalType.IsA<CFunctionType>())
	{
		OutWriter << "{EDefaultConstructVerseFunction::UnsafeDoNotUse}";
		return true;
	}
	if (const CPointerType* PointerType = NormalType.AsNullable<CPointerType>())
    {
		return WriteBraceInitializerStr(PointerType->PositiveValueType(), OutWriter);
	}
	if (const CClass* Class = NormalType.AsNullable<CClass>())
    {
		if (!Class->IsStruct())
		{
			OutWriter << "{EDefaultConstructNonNullPtr::UnsafeDoNotUse}";
			return true;
		}
	}
	if (auto TypeType = NormalType.AsNullable<CTypeType>())
	{
		OutWriter << "{EDefaultConstructNativeType::UnsafeDoNotUse}";
		return true;
	}
	if (NormalType.GetKind() == Cases<ETypeKind::Any, ETypeKind::Comparable>)
	{
		// These types map to FVerseValue, which is not default-constructible.
		OutWriter << "{FVerseValue::EConstruct::UninitializedValue}";
		return true;
	}
	return false;
}

bool FNativeInterfaceWriter::WriteParamStr(uLang::CSymbol ParamName, const uLang::CTypeBase* ParamType, bool bHasValue, FVniBlockWriter& OutWriter)
{
	if (!ParamType)
	{
		Diagnostics.AppendGlitch("Attempting to write invalid (null) typed name.");
		return false;
	}
	if (bHasValue)
	{
		OutWriter << "TOptional<";
		bool bSuccess = WriteCppTypeStr(ParamType, ECppTypeContext::Value, OutWriter);
		OutWriter << "> const&";
		if (!bSuccess)
		{
			return false;
		}
	}
	else if (!WriteCppTypeStr(ParamType, ECppTypeContext::Parameter, OutWriter))
	{
		return false;
	}
	if (!ParamName.IsNull())
	{
		OutWriter << ' ';
		OutWriter << GetRemappedSymbolString(ParamName);
	}
	return true;
}

bool FNativeInterfaceWriter::WriteParamMarshallingMacroStart(const uLang::CDataDefinition& Param, FVniBlockWriter& OutWriter)
{
	using namespace uLang;
	const CTypeBase* Type = Param.GetType();
	if (!Type)
	{
		Diagnostics.AppendGlitch("Unexpected null type.");
		return false;
	}
	if (Param._bNamed)
	{
		if (Param.GetIrNode()->Value() && bUseVerseBPVM) // the VerseVM does not wrap named arguments in options
		{
			OutWriter << "V_MARSHAL_PARAM_OPTION(";
		}
		else
		{
			OutWriter << "V_MARSHAL_PARAM_NAMED(";
		}
		bool bSuccess = WriteCppTypeStr(Type, ECppTypeContext::Value, OutWriter);
		OutWriter << ", ";
		return bSuccess;
	}
	return WriteParamMarshallingMacroStart(Type, OutWriter);
}

bool FNativeInterfaceWriter::WriteParamMarshallingMacroStart(const uLang::CTypeBase* Type, FVniBlockWriter& OutWriter)
{
	using namespace uLang;
	const CNormalType& NormalType = Type->GetNormalType();
	switch (NormalType.GetKind())
	{
	case ETypeKind::False:
	case ETypeKind::True:
	case ETypeKind::Void:
		return true;

	case ETypeKind::Variable:
		return WriteParamMarshallingMacroStart(
			NormalType.AsChecked<CTypeVariable>().GetNegativeType()->GetNormalType().AsChecked<CTypeType>().PositiveType(),
			OutWriter);

	case ETypeKind::Any:
	case ETypeKind::Comparable:
		OutWriter << "V_MARSHAL_PARAM_ANY(";
		return true;

	case ETypeKind::Logic:    OutWriter << "V_MARSHAL_PARAM_BOOL(";                   return true;
	case ETypeKind::Int:      OutWriter << "V_MARSHAL_PARAM_INT(";                    return true;
	case ETypeKind::Rational: OutWriter << "V_MARSHAL_PARAM_STRUCT(FVerseRational, "; return true;
	case ETypeKind::Float:    OutWriter << "V_MARSHAL_PARAM_FLOAT(";                  return true;
	case ETypeKind::Char8:    OutWriter << "V_MARSHAL_PARAM_CHAR8(";                  return true;
	case ETypeKind::Char32:   OutWriter << "V_MARSHAL_PARAM_CHAR32(";                 return true;
	case ETypeKind::Range:    OutWriter << "V_MARSHAL_PARAM_STRUCT(FVerseIntRange, "; return true;

	case ETypeKind::Class:
		{
			const CClass* TypeClass = NormalType.AsChecked<CClass>()._Generalized;
			if (TypeClass == SemProgram->GetTaskClass())
			{
				OutWriter << "V_MARSHAL_PARAM_TASK(";
				return true;
			}
			const FDefinitionInfo& ClassInfo = InfoCache.GetInfo(*TypeClass);
			switch (TypeClass->GetClassKind())
			{
			case EClassKind::Class: OutWriter.WriteFormat("V_MARSHAL_PARAM_OBJECT(%s, ", ClassInfo.QualifiedCppName.AsCString()); break;
			case EClassKind::Struct: OutWriter.WriteFormat("V_MARSHAL_PARAM_STRUCT(%s, ", ClassInfo.QualifiedCppName.AsCString()); break;
			case EClassKind::Interface: OutWriter.WriteFormat("V_MARSHAL_PARAM_INTERFACE(%s, ", ClassInfo.QualifiedCppName.AsCString()); break;
			default: ULANG_UNREACHABLE();
			}
			return true;
		}

	case ETypeKind::Pointer:
		{
			const uLang::CPointerType& PointerType = NormalType.AsChecked<CPointerType>();
			return WriteParamMarshallingMacroStart(PointerType.PositiveValueType(), OutWriter);
		}

	case ETypeKind::Enumeration:
		{
			const uLang::CEnumeration& EnumType = NormalType.AsChecked<CEnumeration>();
			const FDefinitionInfo & EnumInfo = InfoCache.GetInfo(EnumType);
			OutWriter.WriteFormat("V_MARSHAL_PARAM_ENUM(%s, ", EnumInfo.QualifiedCppName.AsCString());
			return true;
		}

	case ETypeKind::Array:
		{
			const CArrayType& ArrayType = NormalType.AsChecked<CArrayType>();

			if(ArrayType.IsStringType())
			{
				OutWriter << "V_MARSHAL_PARAM_STRING(";
				return true;
			}
			else
			{
				OutWriter << "V_MARSHAL_PARAM_ARRAY(V_COMMA_SEPARATED(";
				bool bSuccess = WriteCppTypeStr(ArrayType.GetElementType(), ECppTypeContext::Value, OutWriter);
				OutWriter << "), ";
				return bSuccess;
			}
		}
	
    case ETypeKind::Generator:
	{
		const uLang::CGeneratorType& GeneratorType = NormalType.AsChecked<uLang::CGeneratorType>();
	
		// TODO: Generators are just arrays in the initial implementation
		OutWriter << "V_MARSHAL_PARAM_ARRAY(V_COMMA_SEPARATED(";
		bool bSuccess = WriteCppTypeStr(GeneratorType.GetElementType(), ECppTypeContext::Value, OutWriter);
		OutWriter << "), ";
		return bSuccess;
	}

	case ETypeKind::Map:
		{
			const uLang::CMapType& MapType = NormalType.AsChecked<uLang::CMapType>();
			OutWriter << "V_MARSHAL_PARAM_MAP(V_COMMA_SEPARATED(";
			bool bSuccess = WriteCppTypeStr(MapType.GetKeyType(), ECppTypeContext::Value, OutWriter);
			OutWriter << "), V_COMMA_SEPARATED(";
			bSuccess &= WriteCppTypeStr(MapType.GetValueType(), ECppTypeContext::Value, OutWriter);
			OutWriter << "), ";
			return bSuccess;
		}

	case ETypeKind::Option:
		{
			const COptionType& OptionType = NormalType.AsChecked<COptionType>();
			OutWriter << "V_MARSHAL_PARAM_OPTION(V_COMMA_SEPARATED(";
			bool bSuccess = WriteCppTypeStr(OptionType.GetValueType(), ECppTypeContext::Value, OutWriter);
			OutWriter << "), ";
			return bSuccess;
		}
			
	case ETypeKind::Type:
		{
			const CTypeType& TypeType = NormalType.AsChecked<CTypeType>();
			const CNormalType* NormalPositiveType = &SemanticTypeUtils::StripTypeVariables(TypeType.PositiveType()->GetNormalType());
			const ETypeConstraintFlags ConstraintFlags = TypeType.Constraints();

			const CClass* InnerClass = NormalPositiveType->AsNullable<CClass>();
			if (InnerClass && !InnerClass->IsInterface())
			{
				const char* SubtypeText = uLang::GetConstraintTypeAsCString(ConstraintFlags, true);
				const FDefinitionInfo& ClassInfo = InfoCache.GetInfo(*InnerClass);
				OutWriter.WriteFormat("V_MARSHAL_PARAM_TYPE(verse::%s<%s>, ", SubtypeText, ClassInfo.QualifiedCppName.AsCString());
				return true;
			}
			const char* TypeText = uLang::GetConstraintTypeAsCString(ConstraintFlags, false);
			OutWriter.WriteFormat("V_MARSHAL_PARAM_TYPE(verse::%s, ", TypeText);
			return true;
		}

	case ETypeKind::Tuple:
		{
			OutWriter << "V_MARSHAL_PARAM_TUPLE(V_COMMA_SEPARATED(";
			bool bSuccess = WriteCppTupleTypeStr(&NormalType.AsChecked<CTupleType>(), OutWriter);
			OutWriter << "), ";
			return bSuccess;
		}

	case ETypeKind::Function:
		{
			const CFunctionType& FunctionType = NormalType.AsChecked<CFunctionType>();
			bool bDecides = FunctionType.GetEffects()[EEffect::decides];
			OutWriter << "V_MARSHAL_PARAM_FUNCTION(V_COMMA_SEPARATED(";
			bool bSuccess = WriteCppTypeStr(&FunctionType.GetReturnType(), ECppTypeContext::Return, OutWriter);
			OutWriter << '(';
			bool bFirst = true;
			if (bDecides)
			{
				OutWriter << "FDecidesContext";
				bFirst = false;
			}
			for (const CTypeBase* ParamType : FunctionType.GetParamTypes())
			{
				if (bFirst)
				{
					bFirst = false;
				}
				else
				{
					OutWriter << ',';
				}
				bSuccess &= WriteCppTypeStr(ParamType, ECppTypeContext::Parameter, OutWriter);
			}
			OutWriter << ")), ";
			return bSuccess;
		}

	case ETypeKind::Named:
		{
			const CNamedType& NamedType = NormalType.AsChecked<CNamedType>();
			if (NamedType.HasValue())
			{
				OutWriter << "V_MARSHAL_PARAM_OPTION(V_COMMA_SEPARATED(";
			}
			else
			{
				OutWriter << "V_MARSHAL_PARAM_NAMED(V_COMMA_SEPARATED(";
			}
			const bool bSuccess = WriteCppTypeStr(NamedType.GetValueType(), ECppTypeContext::Value, OutWriter);
			OutWriter << "), ";
			return bSuccess;
		}

	case ETypeKind::Object:
	case ETypeKind::Persistable:
	case ETypeKind::Unknown:
	case ETypeKind::Path:
	case ETypeKind::Module:
	case ETypeKind::Reference:
	case ETypeKind::Union:
	default:
		Diagnostics.AppendGlitch("Unhandled type (%s).", TypeKindAsCString(NormalType.GetKind()));
		return false;
	}
}

template <typename TParamDefinitionIterator>
TParamDefinitionIterator FNativeInterfaceWriter::WriteParamMarshallingMacros(
	const uLang::CExpressionBase& Expression,
	TParamDefinitionIterator I,
	FVniBlockWriter& OutWriter)
{
	using namespace uLang;
	if (Expression.GetNodeType() == EAstNodeType::Invoke_MakeTuple)
	{
		const CExprMakeTuple& MakeTuple = static_cast<const CExprMakeTuple&>(Expression);
		{
			FVniBlockWriter::FScopedLine ScopedLine = InteropBlock.MakeScopedLine();
			OutWriter << "V_MARSHAL_TUPLE_BEGIN";
		}
		for (const TSRef<CExpressionBase>& SubExpr : MakeTuple.GetSubExprs())
		{
			I = WriteParamMarshallingMacros(*SubExpr, I, OutWriter);
		}
		{
			FVniBlockWriter::FScopedLine ScopedLine = InteropBlock.MakeScopedLine();
			OutWriter << "V_MARSHAL_TUPLE_END";
		}
	}
	else if (Expression.GetNodeType() == EAstNodeType::Definition_Where)
	{
		const CExprWhere& Where = static_cast<const CExprWhere&>(Expression);
		I = WriteParamMarshallingMacros(*Where.Lhs(), I, OutWriter);
	}
	else if (Expression.GetNodeType() == EAstNodeType::Definition)
	{
		FVniBlockWriter::FScopedLine ScopedLine = InteropBlock.MakeScopedLine();
		WriteParamMarshallingMacro(**I, OutWriter);
		++I;
	}
	else
	{
		ULANG_ERRORF("Unexpected parameter expression: %s", Expression.GetErrorDesc().AsCString());
	}
	return I;
}

bool FNativeInterfaceWriter::WriteParamMarshallingMacro(const uLang::CDataDefinition& Param, FVniBlockWriter& OutWriter)
{
	if (WriteParamMarshallingMacroStart(Param, OutWriter))
	{
		OutWriter << GetRemappedParameterName(Param);
		OutWriter << ')';
		return true;
	}
	return false;
}

const uLang::CTypeBase& FNativeInterfaceWriter::GetFallibleReturnType(const uLang::CFunctionType& FunctionType) const
{
	const uLang::CTypeBase& ReturnType = FunctionType.GetReturnType();
	if (FunctionType.GetEffects()[uLang::EEffect::decides])
	{
		return SemProgram->GetOrCreateOptionType(&ReturnType);
	}
	return ReturnType;
}

uLang::CUTF8StringView FNativeInterfaceWriter::GetRemappedParameterName(const uLang::CDataDefinition& Param)
{
	const uLang::CTypeVariable* ImplicitParam = Param._ImplicitParam;
	return GetRemappedSymbolString(ImplicitParam != nullptr ? ImplicitParam->GetName() : Param.GetName());
}

uLang::CUTF8StringView FNativeInterfaceWriter::GetRemappedSymbolString(uLang::CSymbol Symbol)
{
	if (!Symbol.IsGenerated())
	{
		return Symbol.AsStringView();
	}
	else if (uLang::CUTF8String* RemappedSymbolString = GeneratedSymbolMap.Find(Symbol))
	{
		return *RemappedSymbolString;
	}
	else
	{
		uLang::CUTF8StringView Prefix("__dupe___unnamed_parameter_");
		uLang::CUTF8StringView What = Symbol.AsStringView();
		uLang::CUTF8String GeneratedName;
		if (Symbol.AsStringView().StartsWith(Prefix))
		{
			GeneratedName = uLang::CUTF8String("__%s", Symbol.AsCString() + Prefix.ByteLen());
		}
		else
		{
			GeneratedName = uLang::CUTF8String("__G%u", GeneratedSymbolMap.Num());
		}
		uLang::CUTF8StringView GeneratedNameStringView(GeneratedName);
		GeneratedSymbolMap.Insert(uLang::Move(Symbol), uLang::Move(GeneratedName));
		return GeneratedNameStringView;
	}
}

uLang::CUTF8String FNativeInterfaceWriter::GetDataMemberCppName(const uLang::CDataDefinition& DataMember, bool bIsNative)
{
	const char* MemberName = DataMember.AsNameCString();
	return bIsNative ? MemberName : uLang::CUTF8String("__VerseOnly_%s", MemberName);
}
