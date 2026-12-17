// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/LegacyBuild.h"

#include "Compiler/GlitchRecord.h"
#include "Compiler/IdentifierLine.h"
#include "Compiler/TypeDumpText.h"

#include "Compiler/Legacy/CompilerPasses/CompilerTypes.h"
#include "Compiler/Legacy/Diagnostics/Diagnostics.h"
#include "Compiler/Legacy/HostServices/FileSystem.h"
#include "Compiler/Legacy/Parser/ParserPass.h"
#include "Compiler/Legacy/SemanticAnalyzer/DigestGenerator.h"
#include "Compiler/Legacy/SemanticAnalyzer/SemanticAnalyzerPass.h"
#include "Compiler/Legacy/Semantics/AccessLevel.h"
#include "Compiler/Legacy/Semantics/AstPrinter.h"
#include "Compiler/Legacy/Semantics/Attributable.h"
#include "Compiler/Legacy/Semantics/AvailableAttributeUtils.h"
#include "Compiler/Legacy/Semantics/DataDefinition.h"
#include "Compiler/Legacy/Semantics/Definition.h"
#include "Compiler/Legacy/Semantics/Expression.h"
#include "Compiler/Legacy/Semantics/ModuleAlias.h"
#include "Compiler/Legacy/Semantics/ScopedAccessLevelType.h"
#include "Compiler/Legacy/Semantics/SemanticClass.h"
#include "Compiler/Legacy/Semantics/SemanticEnumeration.h"
#include "Compiler/Legacy/Semantics/SemanticFunction.h"
#include "Compiler/Legacy/Semantics/SemanticProgram.h"
#include "Compiler/Legacy/Semantics/SemanticScope.h"
#include "Compiler/Legacy/Semantics/SemanticTypes.h"
#include "Compiler/Legacy/Semantics/SemanticUnion.h"
#include "Compiler/Legacy/SourceProject/SourceFileProject.h"
#include "Compiler/Legacy/SourceProject/SourceProject.h"
#include "Compiler/Legacy/Semantics/TypeAlias.h"
#include "Compiler/Legacy/Semantics/TypeVariable.h"
#include "Compiler/Legacy/Syntax/VstNode.h"
#include "Compiler/Legacy/Toolchain/ProgramBuildManager.h"

#include "Algo/StableSort.h"
#include "Containers/ArrayView.h"

#include <cinttypes>
#include <cmath>

struct FLegacyBuild::FImpl
{
	uLang::TSPtr<VerseLegacy::CProgramBuildManager> BuildManager;
	uLang::TSPtr<VerseLegacy::CSourceFileProject> Project;

	// Of the last build
	TArray<FGlitchRecord> Glitches;
	bool bHasErrors = false;
	VerseLegacy::EVerseDialect Dialect = VerseLegacy::EVerseDialect::Standard;
};

FSemaFact MakeGlitchFact(const FGlitchRecord& Glitch)
{
	const auto LegacyGlitch = MakeGlitch(Glitch);
	const VerseLegacy::SGlitchResult& Result = LegacyGlitch->_Result;

	FSemaFact Fact;
	Fact.Path = Glitch.SnippetPath;
	Fact.Row = static_cast<int32>(Glitch.BeginRow) + 1;
	Fact.Column = static_cast<int32>(Glitch.BeginColumn) + 1;
	Fact.Text = uLang::CUTF8String("glitch %u to %u:%u  %s",
		VerseLegacy::GetDiagnosticInfo(Result._Id).ReferenceCode, Glitch.EndRow + 1, Glitch.EndColumn + 1, Result._Message.AsCString());
	return Fact;
}

FLegacyBuild::FLegacyBuild()
	: Impl(MakeUnique<FImpl>())
{
}

FLegacyBuild::~FLegacyBuild() = default;

FBuildRecord FLegacyBuild::Build(const uLang::CUTF8String& ProjectPath, const FBuildSettings& Settings)
{
	checkf(Settings.bTargetVerseVM, TEXT("Targeting the BPVM is unsupported. The Legacy copy is compiled for the Verse VM only."));
	checkf(Settings.bEnableUnions, TEXT("Compiling with verse.EnableUnions off is unsupported."));

	Reset();

	FBuildRecord Record;
	const uLang::TSRef<VerseLegacy::CDiagnostics> Diagnostics = uLang::TSRef<VerseLegacy::CDiagnostics>::New();
	const uLang::TSRef<VerseLegacy::CSourceFileProject> Project = uLang::TSRef<VerseLegacy::CSourceFileProject>::New(
		ProjectPath, uLang::TSRef<VerseLegacy::CFileSystem>::New(), Diagnostics);
	Record.NumPackages = Project->_Packages.Num();
	Record.NumSnippets = Project->GetNumSnippets();

	bool bCompiled = false;
	if (!Diagnostics->HasErrors())
	{
		// Front end only: a parser and a semantic analyzer, and no assembler.
		VerseLegacy::SBuildManagerParams ManagerParams;
		ManagerParams._ToolchainOverrides.Parser = uLang::TSPtr<VerseLegacy::IParserPass>(uLang::TSPtr<VerseLegacy::CParserPass>::New());
		ManagerParams._ToolchainOverrides.SemanticAnalyzer = uLang::TSPtr<VerseLegacy::ISemanticAnalyzerPass>(uLang::TSPtr<VerseLegacy::CSemanticAnalyzerPass>::New());
		const uLang::TSRef<VerseLegacy::CProgramBuildManager> BuildManager = uLang::TSRef<VerseLegacy::CProgramBuildManager>::New(ManagerParams);

		VerseLegacy::SBuildContext BuildContext(Diagnostics);
		BuildContext._Params._bSemanticAnalysisOnly = true;
		BuildContext._Params._bGenerateDigests = false;
		BuildContext._Params._bGenerateCode = false;
		BuildContext._Params._LinkType = VerseLegacy::SBuildParams::ELinkParam::Skip;
		BuildContext._Params._TargetVM = VerseLegacy::SBuildParams::EWhichVM::VerseVM;
		BuildContext._Params._bUObjectLeniency = Settings.bUObjectLeniency;
		BuildContext._Params._bQualifyIdentifiers = Settings.bQualifyIdentifiers;
		BuildContext._Params._UploadedAtFNVersion = Settings.UploadedAtFNVersion;
		BuildContext._Params._Dialect = Settings.Dialect;

		BuildManager->SetSourceProject(Project);
		bCompiled = !BuildManager->BuildProject(*Project, BuildContext).HasFailure();

		Impl->BuildManager = BuildManager;
		Impl->Project = Project;
	}

	Record.NumErrors = Diagnostics->GetErrorNum();
	Record.NumWarnings = Diagnostics->GetWarningNum();
	Record.bSucceeded = bCompiled && Record.NumErrors == 0;
	for (const uLang::TSRef<VerseLegacy::SGlitch>& Glitch : Diagnostics->GetGlitches())
	{
		Record.Glitches.Add(MakeGlitchRecord(*Glitch));
	}
	Impl->Glitches = Record.Glitches.ToArray();
	Impl->bHasErrors = Record.NumErrors > 0;
	Impl->Dialect = Settings.Dialect;
	return Record;
}

void FLegacyBuild::Reset()
{
	Impl->BuildManager.Reset();
	Impl->Project.Reset();
	Impl->Glitches.Empty();
}

bool FLegacyBuild::HasErrors() const
{
	return Impl->bHasErrors;
}

bool FLegacyBuild::HasProgram() const
{
	return Impl->BuildManager && Impl->BuildManager->GetProgramContext()._Program->_AstProject;
}

TArray<uLang::CUTF8String> FLegacyBuild::GetPackageNames() const
{
	TArray<uLang::CUTF8String> Names;
	if (Impl->Project)
	{
		for (const VerseLegacy::CSourceProject::SPackage& Package : Impl->Project->_Packages)
		{
			Names.Add(Package._Package->GetName());
		}
	}
	return Names;
}

bool FLegacyBuild::PrintAst(const uLang::CUTF8String& PackageName, uLang::CUTF8String& OutText) const
{
	if (!HasProgram())
	{
		return false;
	}

	const VerseLegacy::CSemanticProgram& Program = *Impl->BuildManager->GetProgramContext()._Program;
	const VerseLegacy::CAstPackage* Package = Program._AstProject->FindPackageByName(PackageName);
	if (Package == nullptr)
	{
		return false;
	}

	OutText = VerseLegacy::PrintAst(Program, *Package);
	return true;
}

static void AppendFloatBound(uLang::CUTF8StringBuilder& Text, double Value)
{
	if (std::isnan(Value))
	{
		Text.Append("nan");
	}
	else if (std::isinf(Value))
	{
		Text.Append(Value > 0.0 ? "inf" : "-inf");
	}
	else
	{
		Text.AppendFormat("%.17g", Value);
	}
}

void AppendTypeDump(uLang::CUTF8StringBuilder& Text, const VerseLegacy::CTypeBase* Type, FTypeDump& Dump)
{
	using namespace VerseLegacy;

	const auto AppendParts = [&Text, &Dump](const char* Open, const CTypeBase* First, const CTypeBase* Second = nullptr)
	{
		Text.Append(Open);
		AppendTypeDump(Text, First, Dump);
		if (Second != nullptr)
		{
			Text.Append(", ");
			AppendTypeDump(Text, Second, Dump);
		}
	};

	if (Type == nullptr)
	{
		Text.Append("null");
		return;
	}
	if (const CAliasType* AliasType = Type->AsAliasType())
	{
		Text.AppendFormat("Alias(%s, ", GetQualifiedNameString(AliasType->GetDefinition()).AsCString());
		AppendTypeDump(Text, AliasType->GetAliasedType(), Dump);
		Text.Append(")");
		return;
	}
	if (const CFlowType* FlowType = Type->AsFlowType())
	{
		if (Dump.VisitedFlowTypes.Contains(FlowType))
		{
			Text.Append("Flow(...)");
			return;
		}
		Dump.VisitedFlowTypes.Push(FlowType);

		// As TypeConstraints of the child, which is no flow type (LegacySemanticTypes.cpp)
		const auto HasConstraintsOfChild = [FlowType]()
		{
			return FlowType->Constraints()
				== (FlowType->Polarity() == VerseLegacy::ETypePolarity::Negative ? ETypeConstraintFlags::None : SemanticTypeUtils::PositiveTypeConstraints(*FlowType->GetChild()));
		};
		if (Dump.bFlowTypesAsChild || (Dump.bUnconstrainedFlowTypesAsChild && HasConstraintsOfChild()))
		{
			AppendTypeDump(Text, FlowType->GetChild(), Dump);
		}
		else
		{
			Text.Append(FlowType->Polarity() == VerseLegacy::ETypePolarity::Negative ? "Flow(negative, " : "Flow(positive, ");
			AppendTypeDump(Text, FlowType->GetChild(), Dump);
			if (Dump.bUnconstrainedFlowTypesAsChild)
			{
				Text.Append(Enum_HasAnyFlags(FlowType->Constraints(), ETypeConstraintFlags::Castable) ? ", castable" : "");
				Text.Append(Enum_HasAnyFlags(FlowType->Constraints(), ETypeConstraintFlags::Concrete) ? ", concrete" : "");
			}
			Text.Append(")");
		}
		Dump.VisitedFlowTypes.Pop();
		return;
	}

	const CNormalType& NormalType = Type->GetNormalType();
	if (static_cast<const CTypeBase*>(&NormalType) != Type)
	{
		if (Dump.bInstantiatedTypesAsNormal)
		{
			Dump.bHasInstantiatedType = true;
			AppendTypeDump(Text, &NormalType, Dump);
			return;
		}
		AppendParts("Instantiated(", &NormalType);
		Text.Append(")");
		return;
	}

	switch (NormalType.GetKind())
	{
	case VerseLegacy::ETypeKind::Int:
	{
		const CIntType& IntType = NormalType.AsChecked<CIntType>();
		Text.Append("Int(");
		if (IntType.GetMin().IsFinite())
		{
			Text.AppendFormat("%lld", static_cast<long long>(IntType.GetMin().GetFiniteInt()));
		}
		else
		{
			Text.Append("-inf");
		}
		Text.Append("..");
		if (IntType.GetMax().IsFinite())
		{
			Text.AppendFormat("%lld", static_cast<long long>(IntType.GetMax().GetFiniteInt()));
		}
		else
		{
			Text.Append("inf");
		}
		Text.Append(")");
		break;
	}
	case VerseLegacy::ETypeKind::Float:
	{
		const CFloatType& FloatType = NormalType.AsChecked<CFloatType>();
		Text.Append("Float(");
		AppendFloatBound(Text, FloatType.GetMin());
		Text.Append("..");
		AppendFloatBound(Text, FloatType.GetMax());
		Text.Append(")");
		break;
	}
	case VerseLegacy::ETypeKind::Type:
	{
		const CTypeType& TypeType = NormalType.AsChecked<CTypeType>();
		AppendParts("Type(", TypeType.NegativeType(), TypeType.PositiveType());
		Text.Append(TypeType.IsCastable() ? ", castable" : "");
		Text.Append(TypeType.IsConcrete() ? ", concrete" : "");
		Text.Append(")");
		break;
	}
	case VerseLegacy::ETypeKind::Array:
		AppendParts("Array(", NormalType.AsChecked<CArrayType>().GetElementType());
		Text.Append(")");
		break;
	case VerseLegacy::ETypeKind::Generator:
		AppendParts("Generator(", NormalType.AsChecked<CGeneratorType>().GetElementType());
		Text.Append(")");
		break;
	case VerseLegacy::ETypeKind::Option:
		AppendParts("Option(", NormalType.AsChecked<COptionType>().GetValueType());
		Text.Append(")");
		break;
	case VerseLegacy::ETypeKind::Map:
	{
		const CMapType& MapType = NormalType.AsChecked<CMapType>();
		AppendParts("Map(", MapType.GetKeyType(), MapType.GetValueType());
		Text.Append(MapType.IsWeak() ? ", weak)" : ")");
		break;
	}
	case VerseLegacy::ETypeKind::Pointer:
	{
		const CPointerType& PointerType = NormalType.AsChecked<CPointerType>();
		AppendParts("Pointer(", PointerType.NegativeValueType(), PointerType.PositiveValueType());
		Text.Append(")");
		break;
	}
	case VerseLegacy::ETypeKind::Reference:
	{
		const CReferenceType& ReferenceType = NormalType.AsChecked<CReferenceType>();
		AppendParts("Reference(", ReferenceType.NegativeValueType(), ReferenceType.PositiveValueType());
		Text.Append(")");
		break;
	}
	case VerseLegacy::ETypeKind::Tuple:
	{
		const CTupleType& TupleType = NormalType.AsChecked<CTupleType>();
		CTupleType::ElementArray Elements = TupleType.GetElements();
		if (Dump.bSortNamedElements)
		{
			::Algo::StableSort(MakeArrayView(Elements.GetData() + TupleType.GetFirstNamedIndex(), Elements.Num() - TupleType.GetFirstNamedIndex()), [](const CTypeBase* Type1, const CTypeBase* Type2)
			{
				return Type1->GetNormalType().AsChecked<CNamedType>().GetName().AsStringView() < Type2->GetNormalType().AsChecked<CNamedType>().GetName().AsStringView();
			});
		}
		Text.Append("Tuple(");
		for (int32 Index = 0; Index < Elements.Num(); ++Index)
		{
			Text.Append(Index > 0 ? ", " : "");
			AppendTypeDump(Text, Elements[Index], Dump);
		}
		if (TupleType.GetFirstNamedIndex() != TupleType.Num())
		{
			Text.AppendFormat(" named from %d", TupleType.GetFirstNamedIndex());
		}
		Text.Append(")");
		break;
	}
	case VerseLegacy::ETypeKind::Named:
	{
		const CNamedType& NamedType = NormalType.AsChecked<CNamedType>();
		Text.AppendFormat("Named(%s, ", NamedType.GetName().AsCString());
		AppendTypeDump(Text, NamedType.GetValueType(), Dump);
		Text.Append(NamedType.HasValue() ? ", has value)" : ")");
		break;
	}
	case VerseLegacy::ETypeKind::Function:
	{
		const CFunctionType& FunctionType = NormalType.AsChecked<CFunctionType>();
		AppendParts("Function(", &FunctionType.GetParamsType(), &FunctionType.GetReturnType());
		Text.Append(", {");
		const char* Separator = "";
		const SEffectSet Effects = FunctionType.GetEffects();
#define VISIT_EFFECT(Name) \
		if (Effects[EEffect::Name]) \
		{ \
			Text.Append(Separator); \
			Text.Append(#Name); \
			Separator = "|"; \
		}
		VERSE_ENUM_EFFECTS(VISIT_EFFECT)
#undef VISIT_EFFECT
		Text.Append("}");
		Text.Append(FunctionType.IsClosed() ? ", closed" : "");
		if (FunctionType.GetTypeVariables().Num() > 0)
		{
			Separator = ", vars(";
			for (const CTypeVariable* Variable : FunctionType.GetTypeVariables())
			{
				Text.Append(Separator);
				Separator = "; ";
				Text.AppendFormat("%s: ", Variable->AsNameCString());
				AppendTypeDump(Text, Variable->GetNegativeType(), Dump);
				Text.Append(" .. ");
				AppendTypeDump(Text, Variable->GetPositiveType(), Dump);
				Text.Append(Variable->_ExplicitParam != nullptr ? " explicit" : "");
				if (Variable->_NegativeTypeVariable != nullptr)
				{
					Text.AppendFormat(" negative variable %s", Variable->_NegativeTypeVariable->AsNameCString());
				}
			}
			Text.Append(")");
		}
		Text.Append(FunctionType.ImplicitlySpecialized() ? ", implicitly specialized" : "");
		Text.Append(")");
		break;
	}
	case VerseLegacy::ETypeKind::Variable:
		Text.AppendFormat("Variable(%s)", NormalType.AsChecked<CTypeVariable>().AsNameCString());
		break;
	case VerseLegacy::ETypeKind::Class:
	{
		const CClass& Class = NormalType.AsChecked<CClass>();
		const CClass& PositiveClass = Class.IsPositiveType() ? Class : *Class._Negative;
		Text.AppendFormat("Class(%s%s", Class.IsPositiveType() ? "" : "negative ", GetQualifiedNameString(*Class.Definition()).AsCString());
		if (PositiveClass._TypeVariableSubstitutions.Num() > 0)
		{
			const char* Separator = " [";
			// What a type variable is in an instance is a pair of flow types, dumped as their children, which the queries have: but
			// for bUnconstrainedFlowTypesAsChild, which says where one's constraints are not its child's
			const ::TGuardValue<bool> FlowTypesAsChild(Dump.bFlowTypesAsChild, Dump.bFlowTypesAsChild || !Dump.bUnconstrainedFlowTypesAsChild);
			for (const STypeVariableSubstitution& Substitution : PositiveClass._TypeVariableSubstitutions)
			{
				// Not the second variable of an explicit type parameter: what flows into its flow types depends on bodies
				if (Substitution._TypeVariable->_ExplicitParam != nullptr && Substitution._TypeVariable->_NegativeTypeVariable == nullptr)
				{
					continue;
				}
				Text.Append(Separator);
				Separator = ", ";
				Text.AppendFormat("%s := ", Substitution._TypeVariable->AsNameCString());
				AppendTypeDump(Text, Substitution._NegativeType, Dump);
				Text.Append(" / ");
				AppendTypeDump(Text, Substitution._PositiveType, Dump);
			}
			Text.Append("]");
		}
		Text.Append(")");
		break;
	}
	case VerseLegacy::ETypeKind::Union:
	{
		// As a class. A union of no function has no polarity to the queries.
		const CUnion& Union = NormalType.AsChecked<CUnion>();
		const CUnion& PositiveUnion = Union.IsPositiveType() ? Union : *Union._Negative;
		const bool bParametric = Union.GetParentScope()->GetKind() == CScope::EKind::Function;
		Text.AppendFormat("Union(%s%s", bParametric && !Union.IsPositiveType() ? "negative " : "", GetQualifiedNameString(*Union.Definition()).AsCString());
		const char* Separator = " [";
		const ::TGuardValue<bool> FlowTypesAsChild(Dump.bFlowTypesAsChild, Dump.bFlowTypesAsChild || !Dump.bUnconstrainedFlowTypesAsChild);
		for (const STypeVariableSubstitution& Substitution : PositiveUnion._TypeVariableSubstitutions)
		{
			if (Substitution._TypeVariable->_ExplicitParam != nullptr && Substitution._TypeVariable->_NegativeTypeVariable == nullptr)
			{
				continue;
			}
			Text.Append(Separator);
			Separator = ", ";
			Text.AppendFormat("%s := ", Substitution._TypeVariable->AsNameCString());
			AppendTypeDump(Text, Substitution._NegativeType, Dump);
			Text.Append(" / ");
			AppendTypeDump(Text, Substitution._PositiveType, Dump);
		}
		Text.Append(PositiveUnion._TypeVariableSubstitutions.Num() > 0 ? "])" : ")");
		break;
	}
	case VerseLegacy::ETypeKind::Module:
	case VerseLegacy::ETypeKind::Enumeration:
		Text.AppendFormat("%s(%s)", TypeKindAsCString(NormalType.GetKind()), GetQualifiedNameString(*NormalType.AsNominalType()->Definition()).AsCString());
		break;
	case VerseLegacy::ETypeKind::Unknown:
	case VerseLegacy::ETypeKind::False:
	case VerseLegacy::ETypeKind::True:
	case VerseLegacy::ETypeKind::Void:
	case VerseLegacy::ETypeKind::Any:
	case VerseLegacy::ETypeKind::Comparable:
	case VerseLegacy::ETypeKind::Logic:
	case VerseLegacy::ETypeKind::Rational:
	case VerseLegacy::ETypeKind::Char8:
	case VerseLegacy::ETypeKind::Char32:
	case VerseLegacy::ETypeKind::Path:
	case VerseLegacy::ETypeKind::Range:
	case VerseLegacy::ETypeKind::Persistable:
	case VerseLegacy::ETypeKind::Object:
		Text.Append(TypeKindAsCString(NormalType.GetKind()));
		break;
	}
}

static uLang::CUTF8String DumpType(const VerseLegacy::CTypeBase* Type, bool bFlowTypesAsChild = false)
{
	uLang::CUTF8StringBuilder Text;
	FTypeDump Dump;
	Dump.bFlowTypesAsChild = bFlowTypesAsChild;
	Dump.bInstantiatedTypesAsNormal = true;
	AppendTypeDump(Text, Type, Dump);
	return Text.MoveToString();
}

// A data definition that has a type, and where its facts are
struct FTypedDataDefinition
{
	const VerseLegacy::CDataDefinition* DataMember = nullptr;
	FSemaFact Position;
};

// For each typed data definition, the first one in fact order that has the same type object
static void ListTypeIdentityFacts(TArray<FTypedDataDefinition>& TypedDefinitions, TArray<FSemaFact>& OutFacts)
{
	TypedDefinitions.StableSort([](const FTypedDataDefinition& A, const FTypedDataDefinition& B)
	{
		if (A.Position.Path != B.Position.Path)
		{
			return A.Position.Path < B.Position.Path;
		}
		if (A.Position.Row != B.Position.Row)
		{
			return A.Position.Row < B.Position.Row;
		}
		return A.Position.Column < B.Position.Column;
	});

	for (const FTypedDataDefinition& Typed : TypedDefinitions)
	{
		const VerseLegacy::CDataDefinition* FirstPositive = nullptr;
		const VerseLegacy::CDataDefinition* FirstNegative = nullptr;
		for (const FTypedDataDefinition& Other : TypedDefinitions)
		{
			check(Other.DataMember != nullptr);
			if (FirstPositive == nullptr && Other.DataMember->GetType() == Typed.DataMember->GetType())
			{
				FirstPositive = Other.DataMember;
			}
			if (FirstNegative == nullptr && Other.DataMember->_NegativeType == Typed.DataMember->_NegativeType)
			{
				FirstNegative = Other.DataMember;
			}
		}

		// Typed is one of them
		check(FirstPositive != nullptr && FirstNegative != nullptr);

		FSemaFact& Fact = OutFacts.Add_GetRef(Typed.Position);
		Fact.Text = uLang::CUTF8String("type identity %s  negative %s",
			VerseLegacy::GetQualifiedNameString(*FirstPositive).AsCString(), VerseLegacy::GetQualifiedNameString(*FirstNegative).AsCString());
	}
}

// A data definition or function of a module that has a type, and where it is
struct FRelatedDefinition
{
	const VerseLegacy::CDefinition* Definition = nullptr;

	// Of data GetType and _NegativeType, of a function its function type and _NegativeType
	const VerseLegacy::CTypeBase* PositiveType = nullptr;
	const VerseLegacy::CTypeBase* NegativeType = nullptr;

	int32 Row = 0;
	int32 Column = 0;
};

// Those of a snippet, or of the body of a `module{..}` in it, and of each `module{..}` among them
static void ListRelatedDefinitions(const VerseLegacy::CMemberDefinitions& Members, TArray<FRelatedDefinition>& OutData, TArray<FRelatedDefinition>& OutFunctions)
{
	for (const uLang::TSRef<VerseLegacy::CExpressionBase>& Member : Members.Members())
	{
		FRelatedDefinition Related;
		if (const VerseLegacy::Verse::Vst::Node* VstNode = Member->GetMappedVstNode())
		{
			Related.Row = VstNode->Whence().BeginRow() + 1;
			Related.Column = VstNode->Whence().BeginColumn() + 1;
		}

		if (Member->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Data)
		{
			const VerseLegacy::CDataDefinition& DataMember = *static_cast<const VerseLegacy::CExprDataDefinition&>(*Member)._DataMember;
			Related.Definition = &DataMember;
			Related.PositiveType = DataMember.GetType();
			Related.NegativeType = DataMember._NegativeType;
			if (Related.PositiveType != nullptr && Related.NegativeType != nullptr)
			{
				OutData.Add(Related);
			}
		}
		else if (Member->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Function)
		{
			const VerseLegacy::CFunction& Function = *static_cast<const VerseLegacy::CExprFunctionDefinition&>(*Member)._Function;
			Related.Definition = &Function;
			Related.PositiveType = Function._Signature.GetFunctionType();
			Related.NegativeType = Function._NegativeType;
			if (Related.PositiveType != nullptr && Related.NegativeType != nullptr)
			{
				OutFunctions.Add(Related);
			}
		}
		else if (Member->GetNodeType() == VerseLegacy::EAstNodeType::Definition)
		{
			const VerseLegacy::CExpressionBase* Value = static_cast<const VerseLegacy::CExprDefinition&>(*Member).Value().Get();
			if (Value != nullptr && Value->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Module)
			{
				ListRelatedDefinitions(static_cast<const VerseLegacy::CExprModuleDefinition&>(*Value), OutData, OutFunctions);
			}
		}
	}
}

// The relations of the type of each definition with that of the next one, in the order they are written: one fact per relation,
// at the first of the two, as SemanticTypeUtils says it at the end of the compile
static void ListTypeRelationFacts(const uLang::CUTF8String& Path, TArray<FRelatedDefinition>& Definitions, uint32 UploadedAtFNVersion, TArray<FTypeRelationFact>& OutFacts)
{
	Definitions.StableSort([](const FRelatedDefinition& A, const FRelatedDefinition& B)
	{
		return A.Row != B.Row ? A.Row < B.Row : A.Column < B.Column;
	});

	for (int32 Index = 0; Index + 1 < Definitions.Num(); ++Index)
	{
		const FRelatedDefinition& First = Definitions[Index];
		const FRelatedDefinition& Next = Definitions[Index + 1];
		const uLang::CUTF8String NextName = VerseLegacy::GetQualifiedNameString(*Next.Definition);
		const bool bSameButInstances = IsSameButForInstances(DumpType(First.PositiveType, /*bFlowTypesAsChild =*/true), DumpType(Next.PositiveType, /*bFlowTypesAsChild =*/true));

		const auto AddFact = [&Path, &First, &NextName, &OutFacts, bSameButInstances](const char* Relation, bool bHolds)
		{
			FTypeRelationFact& Fact = OutFacts.AddDefaulted_GetRef();
			Fact.Path = Path;
			Fact.Row = First.Row;
			Fact.Column = First.Column;
			Fact.Relation = uLang::CUTF8String("%s %s", Relation, NextName.AsCString());
			Fact.Answer = bHolds ? "yes" : "no";
			Fact.bSameButInstances = bSameButInstances;
		};
		AddFact("subtype", VerseLegacy::SemanticTypeUtils::IsSubtype(First.PositiveType, Next.PositiveType, UploadedAtFNVersion));
		AddFact("supertype", VerseLegacy::SemanticTypeUtils::IsSubtype(Next.PositiveType, First.PositiveType, UploadedAtFNVersion));
		AddFact("equivalent", VerseLegacy::SemanticTypeUtils::IsEquivalent(First.PositiveType, Next.PositiveType, UploadedAtFNVersion));
		AddFact("matches", VerseLegacy::SemanticTypeUtils::Matches(First.PositiveType, Next.NegativeType, UploadedAtFNVersion));
	}
}

// The join of the positive type and the meet of the negative type of each definition with that of the next one, in the order
// they are written: one fact each, at the first of the two, as SemanticTypeUtils says them at the end of the compile. Not
// the meet of the positive types: a meet joins the parts that go the other way, and JoinClasses asserts on a negative
// instance of a parametric class.
static void ListJoinMeetFacts(const uLang::CUTF8String& Path, TArray<FRelatedDefinition>& Definitions, uint32 UploadedAtFNVersion, TArray<FTypeRelationFact>& OutFacts)
{
	Definitions.StableSort([](const FRelatedDefinition& A, const FRelatedDefinition& B)
	{
		return A.Row != B.Row ? A.Row < B.Row : A.Column < B.Column;
	});

	for (int32 Index = 0; Index + 1 < Definitions.Num(); ++Index)
	{
		const FRelatedDefinition& First = Definitions[Index];
		const FRelatedDefinition& Next = Definitions[Index + 1];
		const uLang::CUTF8String NextName = VerseLegacy::GetQualifiedNameString(*Next.Definition);
		const bool bSameButInstances = IsSameButForInstances(DumpType(First.PositiveType, /*bFlowTypesAsChild =*/true), DumpType(Next.PositiveType, /*bFlowTypesAsChild =*/true));

		const auto AddFact = [&Path, &First, &NextName, &OutFacts, bSameButInstances](const char* Relation, const VerseLegacy::CTypeBase* Type)
		{
			uLang::CUTF8StringBuilder Text;
			FTypeDump Dump;
			Dump.bUnconstrainedFlowTypesAsChild = true;
			Dump.bSortNamedElements = true;
			Dump.bInstantiatedTypesAsNormal = true;
			AppendTypeDump(Text, Type, Dump);

			FTypeRelationFact& Fact = OutFacts.AddDefaulted_GetRef();
			Fact.Path = Path;
			Fact.Row = First.Row;
			Fact.Column = First.Column;
			Fact.Relation = uLang::CUTF8String("%s %s", Relation, NextName.AsCString());
			Fact.Answer = Text.MoveToString();
			Fact.bSameButInstances = bSameButInstances;
		};
		AddFact("join", VerseLegacy::SemanticTypeUtils::Join(First.PositiveType, Next.PositiveType, UploadedAtFNVersion));
		AddFact("meet", VerseLegacy::SemanticTypeUtils::Meet(First.NegativeType, Next.NegativeType, UploadedAtFNVersion));
	}
}

// Whether the type of each definition and that of the next one share no value, as SemanticTypeUtils::AreDomainsDistinct says
// it: `distinct` of the types of two data definitions, `params distinct` of the parameter types of two functions, which is
// what the legacy compiler asks of two functions of one name. Definitions are in the order ListTypeRelationFacts left them.
static void ListTypeDistinctFacts(const uLang::CUTF8String& Path, const TArray<FRelatedDefinition>& Definitions, bool bFunctions, uint32 UploadedAtFNVersion,
	TArray<FTypeRelationFact>& OutFacts)
{
	for (int32 Index = 0; Index + 1 < Definitions.Num(); ++Index)
	{
		const FRelatedDefinition& First = Definitions[Index];
		const FRelatedDefinition& Next = Definitions[Index + 1];
		const VerseLegacy::CTypeBase* Type1 = First.PositiveType;
		const VerseLegacy::CTypeBase* Type2 = Next.PositiveType;
		if (bFunctions)
		{
			Type1 = &static_cast<const VerseLegacy::CFunctionType*>(Type1)->GetParamsType();
			Type2 = &static_cast<const VerseLegacy::CFunctionType*>(Type2)->GetParamsType();
		}

		FTypeRelationFact& Fact = OutFacts.AddDefaulted_GetRef();
		Fact.Path = Path;
		Fact.Row = First.Row;
		Fact.Column = First.Column;
		Fact.Relation = uLang::CUTF8String("%s %s", bFunctions ? "params distinct" : "distinct", VerseLegacy::GetQualifiedNameString(*Next.Definition).AsCString());
		Fact.Answer = VerseLegacy::SemanticTypeUtils::AreDomainsDistinct(Type1, Type2, UploadedAtFNVersion) ? "yes" : "no";
	}
}

// Those of the snippets under Members: of a package, or of a directory module of one. Of data and of functions apart.
static void ListTypeRelationFacts(const VerseLegacy::CMemberDefinitions& Members, uint32 UploadedAtFNVersion, TArray<FTypeRelationFact>& OutFacts)
{
	for (const uLang::TSRef<VerseLegacy::CExpressionBase>& Member : Members.Members())
	{
		if (Member->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Module)
		{
			ListTypeRelationFacts(static_cast<const VerseLegacy::CExprModuleDefinition&>(*Member), UploadedAtFNVersion, OutFacts);
		}
		else if (Member->GetNodeType() == VerseLegacy::EAstNodeType::Context_Snippet)
		{
			const VerseLegacy::CExprSnippet& Snippet = static_cast<const VerseLegacy::CExprSnippet&>(*Member);
			TArray<FRelatedDefinition> Data;
			TArray<FRelatedDefinition> Functions;
			ListRelatedDefinitions(Snippet, Data, Functions);
			ListTypeRelationFacts(Snippet._Path, Data, UploadedAtFNVersion, OutFacts);
			ListTypeRelationFacts(Snippet._Path, Functions, UploadedAtFNVersion, OutFacts);
			ListJoinMeetFacts(Snippet._Path, Data, UploadedAtFNVersion, OutFacts);
			ListJoinMeetFacts(Snippet._Path, Functions, UploadedAtFNVersion, OutFacts);
			ListTypeDistinctFacts(Snippet._Path, Data, false, UploadedAtFNVersion, OutFacts);
			ListTypeDistinctFacts(Snippet._Path, Functions, true, UploadedAtFNVersion, OutFacts);
		}
	}
}

// "  /a/b, /c  unresolved /d, /e": the modules a scoped level allows, each by its path, then its paths that name no module,
// as the digest prints them (GenerateForScopedPaths). Empty of none.
static uLang::CUTF8String GetScopedPathsText(const uLang::TArray<const VerseLegacy::CScope*>& Scopes, const uLang::TArray<uLang::CUTF8String>& UnresolvedScopePaths)
{
	uLang::CUTF8StringBuilder Text;
	const char* Separator = "  ";
	for (const VerseLegacy::CScope* Scope : Scopes)
	{
		Text.AppendFormat("%s%s", Separator, Scope->GetScopePath('/', VerseLegacy::CScope::EPathMode::PrefixSeparator).AsCString());
		Separator = ", ";
	}
	Separator = "  unresolved ";
	for (const uLang::CUTF8String& Path : UnresolvedScopePaths)
	{
		Text.AppendFormat("%s%s", Separator, Path.AsCString());
		Separator = ", ";
	}
	return Text.MoveToString();
}

// "access public", "access internal  default", "access scoped  /a/b, /c  unresolved /d": an access level, with the modules of
// a scoped one and its paths that name none, as `sema` prints it. bStated: it is no default.
static uLang::CUTF8String GetAccessFactText(const VerseLegacy::SAccessLevel& Level, bool bStated)
{
	return uLang::CUTF8String("access %s%s%s",
		VerseLegacy::SAccessLevel::KindAsCString(Level._Kind),
		GetScopedPathsText(Level._Scopes, Level._UnresolvedScopePaths).AsCString(),
		bStated ? "" : "  default");
}

// The access level of a definition at the end of the compile
static uLang::CUTF8String GetAccessFactText(const VerseLegacy::CDefinition& Definition)
{
	return GetAccessFactText(Definition.DerivedAccessLevel(), Definition.SelfAccessLevel().IsSet());
}

// The class an analyzed attribute is, as CAttributable::IsAttributeClassImpl finds it. Null if it has none.
static const VerseLegacy::CClass* GetAttributeClass(const VerseLegacy::CSemanticProgram& Program, const VerseLegacy::SAttribute& Attribute)
{
	if (Attribute._Expression->GetNodeType() == VerseLegacy::EAstNodeType::Identifier_Class)
	{
		return static_cast<const VerseLegacy::CExprIdentifierClass&>(*Attribute._Expression).GetClass(Program);
	}

	const VerseLegacy::CClass* Class = nullptr;
	if (const VerseLegacy::CTypeBase* ResultType = Attribute._Expression->GetResultType(Program))
	{
		if (const VerseLegacy::CTypeType* TypeType = ResultType->GetNormalType().AsNullable<VerseLegacy::CTypeType>())
		{
			if (const VerseLegacy::CTypeBase* PositiveType = TypeType->PositiveType())
			{
				Class = PositiveType->GetNormalType().AsNullable<VerseLegacy::CClass>();
			}
		}
		if (Class == nullptr)
		{
			Class = ResultType->GetNormalType().AsNullable<VerseLegacy::CClass>();
		}
	}
	return Class;
}

// "attributes  (/Verse.org/Verse:)native, (/Verse.org/Verse:)public": the class of each analyzed attribute of Attributable,
// sorted by its text. One that is no specifier has the `@`, one named through a type alias ` alias`, and `scoped{..}` is that.
// Nothing if it has no attribute that is written.
static void AddAttributesFact(const VerseLegacy::CSemanticProgram& Program, const VerseLegacy::CAttributable& Attributable, const char* Label, const FSemaFact& Position, TArray<FSemaFact>& OutFacts)
{
	TArray<uLang::CUTF8String> Texts;
	for (const VerseLegacy::SAttribute& Attribute : Attributable._Attributes)
	{
		if (Attribute._Expression->GetMappedVstNode() == nullptr)
		{
			// One the compiler adds, as those of the class of a scoped level
			continue;
		}
		const char* Prefix = Attribute._Type == VerseLegacy::SAttribute::EType::Attribute ? "@" : "";
		const VerseLegacy::CClass* Class = GetAttributeClass(Program, Attribute);
		if (Class == nullptr)
		{
			Texts.Add(uLang::CUTF8String("%s?", Prefix));
		}
		else if (VerseLegacy::SemanticTypeUtils::IsScopedAccessSpecifier(*Class) && Class->Definition()->AsChecked<VerseLegacy::CScopedAccessLevelDefinition>()._IsAnonymous)
		{
			Texts.Add(uLang::CUTF8String("%sscoped{..}", Prefix));
		}
		else
		{
			Texts.Add(uLang::CUTF8String("%s%s%s", Prefix, VerseLegacy::GetQualifiedNameString(*Class->Definition()).AsCString(),
				Attribute._Expression->GetNodeType() == VerseLegacy::EAstNodeType::Identifier_TypeAlias ? " alias" : ""));
		}
	}
	if (Texts.IsEmpty())
	{
		return;
	}
	Texts.Sort([](const uLang::CUTF8String& Left, const uLang::CUTF8String& Right) { return FCStringAnsi::Strcmp(Left.AsCString(), Right.AsCString()) < 0; });

	uLang::CUTF8StringBuilder Text;
	Text.Append(Label);
	const char* Separator = "  ";
	for (const uLang::CUTF8String& AttributeText : Texts)
	{
		Text.AppendFormat("%s%s", Separator, AttributeText.AsCString());
		Separator = ", ";
	}
	OutFacts.Add_GetRef(Position).Text = Text.MoveToString();
}

// The facts of a definition's specifiers that its kind does not say: its analyzed attributes, and `final` and `native`.
// Prefix: "member X  " of a member of a class.
static void ListSpecifierFacts(const VerseLegacy::CDefinition& Definition, const char* Prefix, const FSemaFact& Position, TArray<FSemaFact>& OutFacts)
{
	const VerseLegacy::CSemanticProgram& Program = Definition._EnclosingScope.GetProgram();
	AddAttributesFact(Program, Definition.GetAttributes(), uLang::CUTF8String("%sattributes", Prefix).AsCString(), Position, OutFacts);

	const VerseLegacy::CAstPackage* Package = Definition._EnclosingScope.GetPackage();
	if (Definition.IsFinal(Package != nullptr ? Package->_UploadedAtFNVersion : VerseLegacy::VerseFN::UploadedAtFNVersion::Latest))
	{
		OutFacts.Add_GetRef(Position).Text = uLang::CUTF8String("%sfinal", Prefix);
	}
	if (Definition.IsNative())
	{
		OutFacts.Add_GetRef(Position).Text = uLang::CUTF8String("%snative", Prefix);
	}
}

// The attributes of the `var` of a data definition, which the analyzer leaves on its node
static void ListVarAttributesFact(const VerseLegacy::CDataDefinition& DataMember, const VerseLegacy::CExpressionBase* Element, const char* Prefix, const FSemaFact& Position, TArray<FSemaFact>& OutFacts)
{
	for (; Element != nullptr; Element = static_cast<const VerseLegacy::CExprUnaryOp&>(*Element).Operand().Get())
	{
		if (Element->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Var)
		{
			AddAttributesFact(DataMember._EnclosingScope.GetProgram(), *Element, uLang::CUTF8String("%svar attributes", Prefix).AsCString(), Position, OutFacts);
		}
		else if (Element->GetNodeType() != VerseLegacy::EAstNodeType::Definition_Live)
		{
			break;
		}
	}
}

// What the specifiers of the class macro say of Class, at the end of the compile, at the place of its definition
static void ListClassSpecifierFacts(const VerseLegacy::CClass& Class, const FSemaFact& Position, TArray<FSemaFact>& OutFacts)
{
	const VerseLegacy::CSemanticProgram& Program = Class._EnclosingScope.GetProgram();
	AddAttributesFact(Program, Class.GetEffectAttributable(), "macro attributes", Position, OutFacts);

	OutFacts.Add_GetRef(Position).Text = uLang::CUTF8String("constructor %s",
		GetAccessFactText(Class.DerivedConstructorAccessLevel(), Class._ConstructorAccessLevel.IsSet()).AsCString());

	uLang::CUTF8StringBuilder Effects;
	Effects.Append("constructor effects {");
	const char* Separator = "";
#define VISIT_EFFECT(Name) \
	if (Class._ConstructorEffects[VerseLegacy::EEffect::Name]) \
	{ \
		Effects.Append(Separator); \
		Effects.Append(#Name); \
		Separator = "|"; \
	}
	VERSE_ENUM_EFFECTS(VISIT_EFFECT)
#undef VISIT_EFFECT
	Effects.Append("}");
	OutFacts.Add_GetRef(Position).Text = Effects.MoveToString();

	const TPair<const char*, bool> Properties[] = {
		{"abstract", Class.IsAbstract()},
		{"unique", Class.IsUnique()},
		{"final", Class.GetEffectAttributable().HasAttributeClass(Program._finalClass, Program)},
		{"persistable", Class.IsPersistable()},
		{"castable", Class.IsCastable()},
		{"concrete", Class.IsConcrete()},
		{"marked concrete", Class.IsMarkedConcrete()},
	};
	for (const TPair<const char*, bool>& Property : Properties)
	{
		if (Property.Value)
		{
			OutFacts.Add_GetRef(Position).Text = Property.Key;
		}
	}
}

// The super types of Class and what it inherits, at the place of its definition
static void ListSuperTypeFacts(const VerseLegacy::CClass& Class, const FSemaFact& Position, TArray<FSemaFact>& OutFacts)
{
	uLang::CUTF8StringBuilder Text;
	Text.Append("super  class ");
	if (Class._Superclass != nullptr)
	{
		Text.AppendFormat("%s  negative %s", DumpType(Class._Superclass).AsCString(), DumpType(Class._Negative->_Superclass).AsCString());
	}
	else
	{
		Text.Append("none");
	}
	for (int32 Index = 0; Index < Class._SuperInterfaces.Num(); ++Index)
	{
		Text.AppendFormat("  interface %s  negative %s", DumpType(Class._SuperInterfaces[Index]).AsCString(), DumpType(Class._Negative->_SuperInterfaces[Index]).AsCString());
	}

	OutFacts.Add_GetRef(Position).Text = Text.MoveToString();

	// What the class inherits, in the order of its closure, as the queries have it: each by its definition, so an instance of
	// a parametric class as the function of its class, once. No line of a class that inherits nothing.
	if (!Class._Generalized->IsInheritanceInitialized())
	{
		return;
	}
	const VerseLegacy::CClass::SInheritanceClosure& Closure = Class.GetOrComputeInheritanceClosure();
	if (Closure._bCyclic)
	{
		OutFacts.Add_GetRef(Position).Text = "closure: inherits from itself";
		return;
	}
	TArray<const VerseLegacy::CDefinition*> Listed;
	uLang::CUTF8StringBuilder ClosureText;
	ClosureText.Append("closure");
	for (int32 Index = 1; Index < Closure._OriginalAndInherited.Num(); ++Index)
	{
		const VerseLegacy::CClass::SClassAtVersion& Entry = Closure._OriginalAndInherited[Index];
		const VerseLegacy::CDefinition& Definition = *Entry._Class->Definition();
		const VerseLegacy::CDefinition* Function = Definition._EnclosingScope._bIsParametricTypeScope ? Definition._EnclosingScope.ScopeAsDefinition() : nullptr;
		const VerseLegacy::CDefinition& Inherited = Function != nullptr ? *Function : Definition;
		if (Listed.Contains(&Inherited))
		{
			continue;
		}
		Listed.Add(&Inherited);
		ClosureText.AppendFormat("  %s", VerseLegacy::GetQualifiedNameString(Inherited).AsCString());
		if (Entry._AvailableAtVersion != 0)
		{
			ClosureText.AppendFormat("@%llu", Entry._AvailableAtVersion);
		}
	}
	if (!Listed.IsEmpty())
	{
		OutFacts.Add_GetRef(Position).Text = ClosureText.MoveToString();
	}
}

// What the digest reads of a class, struct or interface, a scoped level, a type alias or a module alias besides its access
// level, at the place of its definition: which of the three a class is, the modules of a level, the type an alias names and
// the module of an import
static void ListTypeMemberFacts(const FSemaFact& Position, const VerseLegacy::CDefinition& Definition, TArray<FSemaFact>& OutFacts)
{
	const VerseLegacy::CClass* Class = Definition.AsNullable<VerseLegacy::CClass>();
	if (Class != nullptr && VerseLegacy::SemanticTypeUtils::IsScopedAccessSpecifier(*Class))
	{
		// "scoped  /a/b, /c": as GenerateForScopedPaths
		const VerseLegacy::CScopedAccessLevelDefinition& ScopedLevel = Class->CDefinition::AsChecked<VerseLegacy::CScopedAccessLevelDefinition>();
		OutFacts.Add_GetRef(Position).Text = uLang::CUTF8String("scoped%s", GetScopedPathsText(ScopedLevel._Scopes, ScopedLevel._UnresolvedScopePaths).AsCString());

		// A scoped level is a class with no specifier, whose super class is the built-in `scoped`
		ListClassSpecifierFacts(*Class, Position, OutFacts);
		ListSuperTypeFacts(*Class, Position, OutFacts);
	}
	else if (Class != nullptr)
	{
		// "kind struct": as GenerateDefinitionForClass
		OutFacts.Add_GetRef(Position).Text = uLang::CUTF8String("kind %s", VerseLegacy::ClassKindAsCString(Class->GetClassKind()));
	}
	else if (const VerseLegacy::CTypeAlias* TypeAlias = Definition.AsNullable<VerseLegacy::CTypeAlias>())
	{
		// "alias []int  negative []int": as GenerateForTypeAlias, and the negative type its type type has
		if (TypeAlias->IsInitialized())
		{
			const VerseLegacy::CTypeBase* PositiveType = TypeAlias->GetPositiveAliasedType();
			const VerseLegacy::CAliasType* NegativeAlias = TypeAlias->GetTypeType()->NegativeType()->AsAliasType();
			const VerseLegacy::CTypeBase* NegativeType = NegativeAlias != nullptr ? NegativeAlias->GetAliasedType() : nullptr;
			OutFacts.Add_GetRef(Position).Text = uLang::CUTF8String("alias %s  negative %s", PositiveType->AsCode().AsCString(), NegativeType != nullptr ? NegativeType->AsCode().AsCString() : "null");
			OutFacts.Add_GetRef(Position).Text = uLang::CUTF8String("alias structure %s  negative %s", DumpType(PositiveType).AsCString(), DumpType(NegativeType).AsCString());
		}
	}
	else if (const VerseLegacy::CModuleAlias* ModuleAlias = Definition.AsNullable<VerseLegacy::CModuleAlias>())
	{
		// "import /a/b": as GenerateForModuleAlias
		if (ModuleAlias->Module() != nullptr)
		{
			OutFacts.Add_GetRef(Position).Text = uLang::CUTF8String("import %s", ModuleAlias->Module()->GetScopePath('/', VerseLegacy::CScope::EPathMode::PrefixSeparator).AsCString());
		}
	}
}

// The facts of one data definition, each in the text `sema` prints the same fact in.
// bClassMember: a member of a class, which has its name and access level in the facts of the class
static void ListDataDefinitionFacts(const VerseLegacy::CSemanticProgram& Program, const uLang::CUTF8String& Path, const VerseLegacy::CExprDataDefinition& Definition, TArray<FSemaFact>& OutFacts, TArray<FTypedDataDefinition>& OutTypedDefinitions, bool bClassMember = false)
{
	const auto AddFact = [&Path, &OutFacts](const VerseLegacy::CExpressionBase& Node, uLang::CUTF8String Text)
	{
		FSemaFact& Fact = OutFacts.AddDefaulted_GetRef();
		Fact.Path = Path;
		if (const VerseLegacy::Verse::Vst::Node* VstNode = Node.GetMappedVstNode())
		{
			Fact.Row = VstNode->Whence().BeginRow() + 1;
			Fact.Column = VstNode->Whence().BeginColumn() + 1;
		}
		Fact.Text = MoveTemp(Text);
	};

	const VerseLegacy::CDataDefinition& DataMember = *Definition._DataMember;

	if (!bClassMember)
	{
		AddFact(Definition, uLang::CUTF8String("%s%sdata  %s", DataMember.IsVar() ? "var " : "", DataMember.IsLive() ? "live " : "", DataMember.AsNameCString()));
	}
	AddFact(Definition, uLang::CUTF8String("qualified %s", VerseLegacy::GetQualifiedNameString(DataMember).AsCString()));

	if (DataMember.GetType() != nullptr && DataMember._NegativeType != nullptr)
	{
		AddFact(Definition, uLang::CUTF8String("type %s  negative %s", DataMember.GetType()->AsCode().AsCString(), DataMember._NegativeType->AsCode().AsCString()));

		uLang::CUTF8StringBuilder Structure;
		Structure.Append("type structure ");
		Structure.Append(DumpType(DataMember.GetType()));
		Structure.Append("  negative ");
		Structure.Append(DumpType(DataMember._NegativeType));
		AddFact(Definition, Structure.MoveToString());

		FTypedDataDefinition& Typed = OutTypedDefinitions.AddDefaulted_GetRef();
		Typed.DataMember = &DataMember;
		Typed.Position = OutFacts.Last();
	}

	if (const VerseLegacy::CExpressionBase* ValueDomain = Definition.ValueDomain().Get())
	{
		uLang::CUTF8String Alias;
		if (ValueDomain->GetNodeType() == VerseLegacy::EAstNodeType::Identifier_TypeAlias)
		{
			const VerseLegacy::CTypeAlias& TypeAlias = static_cast<const VerseLegacy::CExprIdentifierTypeAlias&>(*ValueDomain)._TypeAlias;
			Alias = uLang::CUTF8String("  alias %s", VerseLegacy::GetQualifiedNameString(TypeAlias).AsCString());
		}

		const VerseLegacy::CTypeBase* ResultType = ValueDomain->GetResultType(Program);
		const VerseLegacy::CTypeType* TypeType = ResultType != nullptr ? ResultType->GetNormalType().AsNullable<VerseLegacy::CTypeType>() : nullptr;
		if (TypeType != nullptr)
		{
			AddFact(*ValueDomain, uLang::CUTF8String("value domain: %s  negative %s%s", TypeType->PositiveType()->AsCode().AsCString(), TypeType->NegativeType()->AsCode().AsCString(), Alias.AsCString()));
		}
		else
		{
			AddFact(*ValueDomain, uLang::CUTF8String("value domain: not a type%s", Alias.AsCString()));
		}
	}

	if (!bClassMember)
	{
		AddFact(Definition, GetAccessFactText(DataMember));
		const FSemaFact Position = OutFacts.Last();
		ListSpecifierFacts(DataMember, "", Position, OutFacts);
		ListVarAttributesFact(DataMember, Definition.Element().Get(), "", Position, OutFacts);
	}

	// "var access private", "var access public  default": who can write a `var`, as DerivedVarAccessLevel, which reads the
	// first definition the data overrides. "var access: root is no var" where that one is no `var`: Legacy has no level
	// there, and DerivedVarAccessLevel asserts.
	if (DataMember.IsVar())
	{
		if (DataMember.GetDefinitionVarAccessibilityRoot().IsVar())
		{
			AddFact(Definition, uLang::CUTF8String("var %s", GetAccessFactText(DataMember.DerivedVarAccessLevel(), DataMember.SelfVarAccessLevel().IsSet()).AsCString()));
		}
		else
		{
			AddFact(Definition, "var access: root is no var");
		}
	}

	// As GenerateForDataDefinition, which writes `= external{}` of a definition that has a value
	if (DataMember.GetIrNode() != nullptr && DataMember.GetIrNode()->Value().IsValid())
	{
		AddFact(Definition, "has default");
	}

	// The value is inside the CExprInvokeType that applies the definition's type to it, of a `var` inside the CExprNewPointer
	// around that
	const VerseLegacy::CExpressionBase* Value = Definition.Value().Get();
	if (Value != nullptr && Value->GetNodeType() == VerseLegacy::EAstNodeType::Invoke_NewPointer)
	{
		Value = static_cast<const VerseLegacy::CExprNewPointer&>(*Value)._Value.Get();
	}
	if (Value != nullptr && Value->GetNodeType() == VerseLegacy::EAstNodeType::Invoke_Type)
	{
		Value = static_cast<const VerseLegacy::CExprInvokeType&>(*Value)._Argument.Get();
	}
	if (Value != nullptr && Value->GetNodeType() == VerseLegacy::EAstNodeType::Literal_Number)
	{
		const VerseLegacy::CExprNumber& Number = static_cast<const VerseLegacy::CExprNumber&>(*Value);
		const uLang::CUTF8String Type = Number.GetResultType(Program)->AsCode();
		AddFact(Number, Number.IsFloat()
			? uLang::CUTF8String("number %.17g  type %s", Number.GetFloatValue(), Type.AsCString())
			: uLang::CUTF8String("number %" PRId64 "  type %s", Number.GetIntValue(), Type.AsCString()));
	}
	else if (Value != nullptr && Value->GetNodeType() == VerseLegacy::EAstNodeType::Error_)
	{
		AddFact(*Value, "value: error");
	}
}

// The facts of one function definition: its signature as stored, and each parameter's data definition.
// A flow type in them is dumped as its child, which is what the queries store for the bound of a type variable of a `where`.
// bClassMember: a method of a class, which has its name and access level in the facts of the class
static void ListFunctionDefinitionFacts(const uLang::CUTF8String& Path, const VerseLegacy::CExprFunctionDefinition& Definition, TArray<FSemaFact>& OutFacts, bool bClassMember = false)
{
	const VerseLegacy::CFunction& Function = *Definition._Function;

	FSemaFact Position;
	Position.Path = Path;
	if (const VerseLegacy::Verse::Vst::Node* VstNode = Definition.GetMappedVstNode())
	{
		Position.Row = VstNode->Whence().BeginRow() + 1;
		Position.Column = VstNode->Whence().BeginColumn() + 1;
	}
	const auto AddFact = [&Position, &OutFacts](uLang::CUTF8String Text)
	{
		OutFacts.Add_GetRef(Position).Text = MoveTemp(Text);
	};
	const auto AppendBoth = [](uLang::CUTF8StringBuilder& Text, const VerseLegacy::CTypeBase* PositiveType, const VerseLegacy::CTypeBase* NegativeType)
	{
		Text.Append(DumpType(PositiveType, true));
		Text.Append("  negative ");
		Text.Append(DumpType(NegativeType, true));
	};

	if (!bClassMember)
	{
		AddFact(uLang::CUTF8String("function  %s", Function.AsNameCString()));
	}
	AddFact(uLang::CUTF8String("qualified %s", VerseLegacy::GetQualifiedNameString(Function).AsCString()));

	const VerseLegacy::CFunctionType* PositiveType = Function._Signature.GetFunctionType();
	const VerseLegacy::CFunctionType* NegativeType = Function._NegativeType;
	const bool bFlowNegativeReturnType = NegativeType != nullptr && NegativeType->GetReturnType().AsFlowType() != nullptr;
	AddFact(uLang::CUTF8String("signature %s  negative %s",
		PositiveType != nullptr ? PositiveType->AsCode().AsCString() : "null",
		NegativeType != nullptr ? NegativeType->AsCode().AsCString() : "null"));
	OutFacts.Last().bFlowNegativeReturnType = bFlowNegativeReturnType;

	uLang::CUTF8StringBuilder Structure;
	Structure.Append("signature structure ");
	AppendBoth(Structure, PositiveType, NegativeType);
	AddFact(Structure.MoveToString());
	OutFacts.Last().bFlowNegativeReturnType = bFlowNegativeReturnType;

	for (const VerseLegacy::CDataDefinition* Param : Function._Signature.GetParams())
	{
		uLang::CUTF8StringBuilder Text;
		Text.AppendFormat("param %s  type structure ", Param->AsNameCString());
		AppendBoth(Text, Param->GetType(), Param->_NegativeType);
		Text.Append(Param->_bNamed ? "  named" : "");
		// Legacy has no flag for the default: it is the value of the parameter's definition node
		Text.Append(Param->GetAstNode() != nullptr && Param->GetAstNode()->Value() ? "  has default" : "");
		if (Param->_ImplicitParam != nullptr)
		{
			Text.AppendFormat("  type variable %s", Param->_ImplicitParam->AsNameCString());
		}
		AddFact(Text.MoveToString());
	}

	if (Function._ExtensionFieldAccessorKind == VerseLegacy::EExtensionFieldAccessorKind::ExtensionMethod)
	{
		AddFact("extension method");
	}
	else if (Function._ExtensionFieldAccessorKind == VerseLegacy::EExtensionFieldAccessorKind::ExtensionDataMember)
	{
		AddFact("extension data member");
	}
	if (Function.IsConstructor())
	{
		AddFact("constructor");
	}
	if (Function._bIsParametricTypeScope)
	{
		AddFact("parametric type");
	}

	if (!bClassMember)
	{
		AddFact(GetAccessFactText(Function));
		ListSpecifierFacts(Function, "", Position, OutFacts);
	}

	// As GenerateForFunction: whether the function has a body, which it writes as `= external{}`, and of a parametric type
	// which of class, struct and interface its class is
	const VerseLegacy::CExpressionBase* Body = Function.GetIrNode() != nullptr ? Function.GetBodyIr() : nullptr;
	if (Body != nullptr)
	{
		AddFact("has body");
	}
	if (!bClassMember && Body != nullptr && Body->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Class)
	{
		AddFact(uLang::CUTF8String("kind %s", VerseLegacy::ClassKindAsCString(static_cast<const VerseLegacy::CExprClassDefinition&>(*Body)._Class.GetClassKind())));
	}
}

// The definition a member that is no data, function or `module{..}` defines: a class, struct or interface, an enumeration, a
// scoped level, a type alias or a module alias. Null of any other member.
static const VerseLegacy::CDefinition* GetTypeMemberDefinition(const VerseLegacy::CExpressionBase& Member)
{
	if (Member.GetNodeType() == VerseLegacy::EAstNodeType::Definition_TypeAlias)
	{
		return static_cast<const VerseLegacy::CExprTypeAliasDefinition&>(Member)._TypeAlias.Get();
	}
	if (Member.GetNodeType() == VerseLegacy::EAstNodeType::Definition_Import)
	{
		return static_cast<const VerseLegacy::CExprImport&>(Member)._ModuleAlias.Get();
	}
	if (Member.GetNodeType() != VerseLegacy::EAstNodeType::Definition)
	{
		return nullptr;
	}

	// A type is the value of its definition (AnalyzeTypeDefinition)
	const VerseLegacy::CExpressionBase* Value = static_cast<const VerseLegacy::CExprDefinition&>(Member).Value().Get();
	if (Value == nullptr)
	{
		return nullptr;
	}
	if (Value->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Class)
	{
		return &static_cast<const VerseLegacy::CExprClassDefinition&>(*Value)._Class;
	}
	if (Value->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Enum)
	{
		return &static_cast<const VerseLegacy::CExprEnumDefinition&>(*Value)._Enum;
	}
	if (Value->GetNodeType() == VerseLegacy::EAstNodeType::Definition_ScopedAccessLevel)
	{
		return static_cast<const VerseLegacy::CExprScopedAccessLevelDefinition&>(*Value)._AccessLevelDefinition.Get();
	}
	if (Value->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Union)
	{
		return &static_cast<const VerseLegacy::CExprUnionDefinition&>(*Value)._Union;
	}
	return nullptr;
}

// What the specifiers of `union<..>` say of Union, as CUnion::GetOpenness and IsPersistable, and of each variant the type of
// its payload and the type of a use of it, where the variant is written
static void ListUnionFacts(const VerseLegacy::CUnion& Union, const FSemaFact& Position, TArray<FSemaFact>& OutFacts)
{
	const VerseLegacy::CSemanticProgram& Program = Union._EnclosingScope.GetProgram();
	AddAttributesFact(Program, Union._EffectAttributable, "macro attributes", Position, OutFacts);
	const VerseLegacy::CUnion::EUnionOpenness Openness = Union.GetOpenness();
	OutFacts.Add_GetRef(Position).Text = Openness == VerseLegacy::CUnion::EUnionOpenness::Open ? "open"
		: Openness == VerseLegacy::CUnion::EUnionOpenness::Closed ? "closed" : "open and closed";
	if (Union.IsPersistable())
	{
		OutFacts.Add_GetRef(Position).Text = "persistable";
	}

	for (const uLang::TSRef<VerseLegacy::CUnionVariant>& Variant : Union.GetVariants())
	{
		FSemaFact VariantPosition;
		VariantPosition.Path = Position.Path;
		const VerseLegacy::CExpressionBase* Node = Variant->GetAstNode();
		if (const VerseLegacy::Verse::Vst::Node* VstNode = Node != nullptr ? Node->GetMappedVstNode() : nullptr)
		{
			VariantPosition.Row = VstNode->Whence().BeginRow() + 1;
			VariantPosition.Column = VstNode->Whence().BeginColumn() + 1;
		}

		const VerseLegacy::CDataDefinition* Payload = Variant->GetPayloadField().Get();
		if (Payload != nullptr && Payload->GetType() != nullptr && Payload->_NegativeType != nullptr)
		{
			OutFacts.Add_GetRef(VariantPosition).Text = uLang::CUTF8String("variant %s  payload %s  negative %s", Variant->AsNameCString(),
				DumpType(Payload->GetType()).AsCString(), DumpType(Payload->_NegativeType).AsCString());
		}
		if (Variant->_ConstructorType != nullptr)
		{
			OutFacts.Add_GetRef(VariantPosition).Text = uLang::CUTF8String("variant %s  constructor %s", Variant->AsNameCString(), DumpType(Variant->_ConstructorType).AsCString());
		}
	}
}

// The class, struct, interface, enumeration or union that is the value of Member: the definitions of its scope, if it has any,
// the access level of each where it is written, what a class has of each name it has or inherits, and the super types of a
// class or interface, as stored. Those of a struct are never analyzed.
static void ListTypeScopeFacts(const uLang::CUTF8String& Path, const VerseLegacy::CExprDefinition& Member, TArray<FSemaFact>& OutFacts)
{
	const VerseLegacy::CExpressionBase* Value = Member.Value().Get();
	const VerseLegacy::CClass* ClassOrNull = nullptr;
	const VerseLegacy::CUnion* UnionOrNull = nullptr;
	const VerseLegacy::CLogicalScope* Scope = nullptr;
	if (Value != nullptr && Value->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Class)
	{
		ClassOrNull = &static_cast<const VerseLegacy::CExprClassDefinition&>(*Value)._Class;
		Scope = ClassOrNull;
	}
	else if (Value != nullptr && Value->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Enum)
	{
		Scope = &static_cast<const VerseLegacy::CExprEnumDefinition&>(*Value)._Enum;
	}
	else if (Value != nullptr && Value->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Union)
	{
		UnionOrNull = &static_cast<const VerseLegacy::CExprUnionDefinition&>(*Value)._Union;
		Scope = UnionOrNull;
	}
	else
	{
		return;
	}

	FSemaFact Position;
	Position.Path = Path;
	if (const VerseLegacy::Verse::Vst::Node* VstNode = Member.GetMappedVstNode())
	{
		Position.Row = VstNode->Whence().BeginRow() + 1;
		Position.Column = VstNode->Whence().BeginColumn() + 1;
	}

	if (Scope->GetDefinitions().Num() > 0)
	{
		uLang::CUTF8StringBuilder Members;
		const char* Separator = "members  ";
		for (const uLang::TSRef<VerseLegacy::CDefinition>& Definition : Scope->GetDefinitions())
		{
			const VerseLegacy::CDefinition::EKind DefinitionKind = Definition->GetKind();
			const char* Kind = DefinitionKind == VerseLegacy::CDefinition::EKind::Data ? "data"
				: DefinitionKind == VerseLegacy::CDefinition::EKind::Function ? "function"
				: DefinitionKind == VerseLegacy::CDefinition::EKind::Enumerator ? "enumerator"
				: VerseLegacy::DefinitionKindAsCString(DefinitionKind);
			Members.AppendFormat("%s%s %s", Separator, Kind, Definition->AsNameCString());
			Separator = ", ";
		}
		OutFacts.Add_GetRef(Position).Text = Members.MoveToString();

		for (const uLang::TSRef<VerseLegacy::CDefinition>& Definition : Scope->GetDefinitions())
		{
			FSemaFact& Fact = OutFacts.AddDefaulted_GetRef();
			Fact.Path = Path;
			const VerseLegacy::CExpressionBase* Node = Definition->GetAstNode();
			if (const VerseLegacy::Verse::Vst::Node* VstNode = Node != nullptr ? Node->GetMappedVstNode() : nullptr)
			{
				Fact.Row = VstNode->Whence().BeginRow() + 1;
				Fact.Column = VstNode->Whence().BeginColumn() + 1;
			}
			Fact.Text = uLang::CUTF8String("member %s  %s", Definition->AsNameCString(), GetAccessFactText(*Definition).AsCString());

			const FSemaFact MemberPosition = Fact;
			const uLang::CUTF8String Prefix("member %s  ", Definition->AsNameCString());
			ListSpecifierFacts(*Definition, Prefix.AsCString(), MemberPosition, OutFacts);
			if (Definition->GetKind() == VerseLegacy::CDefinition::EKind::Data && Node != nullptr && Node->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Data)
			{
				ListVarAttributesFact(Definition->AsChecked<VerseLegacy::CDataDefinition>(), static_cast<const VerseLegacy::CExprDataDefinition&>(*Node).Element().Get(), Prefix.AsCString(), MemberPosition, OutFacts);
			}

			// What the member overrides, as LinkOverrides left it
			if (const VerseLegacy::CDefinition* Overridden = Definition->GetOverriddenDefinition())
			{
				OutFacts.Add_GetRef(MemberPosition).Text = uLang::CUTF8String("member %s  overrides %s", Definition->AsNameCString(), GetLegacyDefinitionText(*Overridden).AsCString());
			}

			// What the member constrains, as LinkCompatConstraints left it
			if (const VerseLegacy::CDefinition* Constrained = Definition->GetConstrainedDefinition())
			{
				OutFacts.Add_GetRef(MemberPosition).Text = uLang::CUTF8String("member %s  constrains %s", Definition->AsNameCString(), GetLegacyDefinitionText(*Constrained).AsCString());
			}
		}
	}

	if (ClassOrNull != nullptr)
	{
		// What a lookup from the class finds of each name it has or inherits, for the class's own package, in order
		TArray<VerseLegacy::CSymbol> Names;
		Scope->ForAllDefinitions(VerseLegacy::EMemberOrigin::InheritedOrOriginal, [&Names](const VerseLegacy::CDefinition& Definition) { Names.AddUnique(Definition.GetName()); });
		for (const VerseLegacy::CSymbol& Name : Names)
		{
			uLang::CUTF8StringBuilder Has;
			const char* Separator = "";
			Has.AppendFormat("has %s  ", Name.AsCString());
			const VerseLegacy::SmallDefinitionArray Definitions = Scope->FindDefinitions(Name, VerseLegacy::EMemberOrigin::InheritedOrOriginal, VerseLegacy::SQualifier::Unknown(), Scope->GetPackage());
			for (const VerseLegacy::CDefinition* Definition : Definitions)
			{
				Has.AppendFormat("%s%s", Separator, VerseLegacy::GetQualifiedNameString(*Definition).AsCString());
				Separator = ", ";
			}
			if (Definitions.Num() == 0)
			{
				Has.Append("nothing");
			}
			OutFacts.Add_GetRef(Position).Text = Has.MoveToString();
		}
	}

	if (UnionOrNull != nullptr)
	{
		ListUnionFacts(*UnionOrNull, Position, OutFacts);
		return;
	}

	if (ClassOrNull == nullptr)
	{
		// As CEnumeration::GetOpenness and IsPersistable
		const VerseLegacy::CEnumeration& Enumeration = static_cast<const VerseLegacy::CExprEnumDefinition&>(*Value)._Enum;
		const VerseLegacy::CSemanticProgram& Program = Enumeration._EnclosingScope.GetProgram();
		AddAttributesFact(Program, Enumeration._EffectAttributable, "macro attributes", Position, OutFacts);
		const VerseLegacy::CEnumeration::EEnumOpenness Openness = Enumeration.GetOpenness();
		OutFacts.Add_GetRef(Position).Text = Openness == VerseLegacy::CEnumeration::EEnumOpenness::Open ? "open"
			: Openness == VerseLegacy::CEnumeration::EEnumOpenness::Closed ? "closed" : "open and closed";
		if (Enumeration.IsPersistable())
		{
			OutFacts.Add_GetRef(Position).Text = "persistable";
		}
		return;
	}
	const VerseLegacy::CClass& Class = *ClassOrNull;

	ListClassSpecifierFacts(Class, Position, OutFacts);

	if (Class.IsStruct())
	{
		return;
	}

	ListSuperTypeFacts(Class, Position, OutFacts);
}

// The data members and methods of the class, struct or interface that is the value of Member, each where it is written: the
// facts of a data definition and of a function of a module, but the name and the access level, which the class's facts have
static void ListClassMemberFacts(const VerseLegacy::CSemanticProgram& Program, const uLang::CUTF8String& Path, const VerseLegacy::CExprDefinition& Member, TArray<FSemaFact>& OutFacts, TArray<FTypedDataDefinition>& OutTypedDefinitions)
{
	const VerseLegacy::CExpressionBase* Value = Member.Value().Get();
	if (Value == nullptr || Value->GetNodeType() != VerseLegacy::EAstNodeType::Definition_Class)
	{
		return;
	}

	for (const uLang::TSRef<VerseLegacy::CExpressionBase>& ClassMember : static_cast<const VerseLegacy::CExprClassDefinition&>(*Value).Members())
	{
		if (ClassMember->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Data)
		{
			ListDataDefinitionFacts(Program, Path, static_cast<const VerseLegacy::CExprDataDefinition&>(*ClassMember), OutFacts, OutTypedDefinitions, true);
		}
		else if (ClassMember->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Function)
		{
			ListFunctionDefinitionFacts(Path, static_cast<const VerseLegacy::CExprFunctionDefinition&>(*ClassMember), OutFacts, true);
		}
	}
}

// The members of a snippet, or of the body of a `module{..}` in it, and those of each `module{..}` among them
static void ListSnippetMemberFacts(const VerseLegacy::CSemanticProgram& Program, const uLang::CUTF8String& Path, const VerseLegacy::CMemberDefinitions& Members, TArray<FSemaFact>& OutFacts, TArray<FTypedDataDefinition>& OutTypedDefinitions);
static void ListOneSnippetMemberFacts(const VerseLegacy::CSemanticProgram& Program, const uLang::CUTF8String& Path, const VerseLegacy::CExpressionBase& MemberNode, TArray<FSemaFact>& OutFacts, TArray<FTypedDataDefinition>& OutTypedDefinitions);

// The type aliases and type definitions written where Node, in a type of a member, expects a type: each is a member of the
// scope the type is analyzed in
static void ListTypePositionMemberFacts(const VerseLegacy::CSemanticProgram& Program, const uLang::CUTF8String& Path, const VerseLegacy::CAstNode& Node, TArray<FSemaFact>& OutFacts, TArray<FTypedDataDefinition>& OutTypedDefinitions)
{
	const VerseLegacy::EAstNodeType Type = Node.GetNodeType();
	if (Type == VerseLegacy::EAstNodeType::Definition_TypeAlias || Type == VerseLegacy::EAstNodeType::Definition)
	{
		ListOneSnippetMemberFacts(Program, Path, static_cast<const VerseLegacy::CExpressionBase&>(Node), OutFacts, OutTypedDefinitions);
		return;
	}
	if (Type == VerseLegacy::EAstNodeType::Definition_Data)
	{
		// TODO: data, and a function, written in a type
		const VerseLegacy::CExprDataDefinition& Data = static_cast<const VerseLegacy::CExprDataDefinition&>(Node);
		if (Data.ValueDomain() && Data.Element() && Data.Element()->GetNodeType() != VerseLegacy::EAstNodeType::Definition_Var && Data.Element()->GetNodeType() != VerseLegacy::EAstNodeType::Definition_Live)
		{
			ListTypePositionMemberFacts(Program, Path, *Data.ValueDomain(), OutFacts, OutTypedDefinitions);
		}
		return;
	}
	if (Type == VerseLegacy::EAstNodeType::Definition_Function || Type == VerseLegacy::EAstNodeType::Definition_Import)
	{
		return;
	}
	if (Type == VerseLegacy::EAstNodeType::Literal_Type || Type == VerseLegacy::EAstNodeType::Definition_Class || Type == VerseLegacy::EAstNodeType::Definition_Enum
		|| Type == VerseLegacy::EAstNodeType::Definition_Union || Type == VerseLegacy::EAstNodeType::Definition_Module || Type == VerseLegacy::EAstNodeType::Flow_CodeBlock)
	{
		// A scope of its own
		return;
	}
	Node.VisitChildrenLambda([&](const VerseLegacy::SAstVisitor&, const VerseLegacy::CAstNode& Child)
	{
		ListTypePositionMemberFacts(Program, Path, Child, OutFacts, OutTypedDefinitions);
	});
}

static void ListSnippetMemberFacts(const VerseLegacy::CSemanticProgram& Program, const uLang::CUTF8String& Path, const VerseLegacy::CMemberDefinitions& Members, TArray<FSemaFact>& OutFacts, TArray<FTypedDataDefinition>& OutTypedDefinitions)
{
	for (const uLang::TSRef<VerseLegacy::CExpressionBase>& Member : Members.Members())
	{
		ListOneSnippetMemberFacts(Program, Path, *Member, OutFacts, OutTypedDefinitions);
	}
}

// Of one member of a snippet or of the body of a `module{..}`, and of the definitions written in its types
static void ListOneSnippetMemberFacts(const VerseLegacy::CSemanticProgram& Program, const uLang::CUTF8String& Path, const VerseLegacy::CExpressionBase& MemberNode, TArray<FSemaFact>& OutFacts, TArray<FTypedDataDefinition>& OutTypedDefinitions)
{
	const VerseLegacy::CExpressionBase* Member = &MemberNode;
	{
		if (Member->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Data)
		{
			ListDataDefinitionFacts(Program, Path, static_cast<const VerseLegacy::CExprDataDefinition&>(*Member), OutFacts, OutTypedDefinitions);
			if (const VerseLegacy::CExpressionBase* ValueDomain = static_cast<const VerseLegacy::CExprDataDefinition&>(*Member).ValueDomain().Get())
			{
				ListTypePositionMemberFacts(Program, Path, *ValueDomain, OutFacts, OutTypedDefinitions);
			}
		}
		else if (Member->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Function)
		{
			ListFunctionDefinitionFacts(Path, static_cast<const VerseLegacy::CExprFunctionDefinition&>(*Member), OutFacts);

			// The class of a parametric type is the value of its function
			ListTypeScopeFacts(Path, static_cast<const VerseLegacy::CExprFunctionDefinition&>(*Member), OutFacts);
			ListClassMemberFacts(Program, Path, static_cast<const VerseLegacy::CExprFunctionDefinition&>(*Member), OutFacts, OutTypedDefinitions);
		}
		else if (const VerseLegacy::CDefinition* TypeDefinition = GetTypeMemberDefinition(*Member))
		{
			FSemaFact& Fact = OutFacts.AddDefaulted_GetRef();
			Fact.Path = Path;
			if (const VerseLegacy::Verse::Vst::Node* VstNode = Member->GetMappedVstNode())
			{
				Fact.Row = VstNode->Whence().BeginRow() + 1;
				Fact.Column = VstNode->Whence().BeginColumn() + 1;
			}
			Fact.Text = GetAccessFactText(*TypeDefinition);
			{
				const FSemaFact Position = Fact;
				ListTypeMemberFacts(Position, *TypeDefinition, OutFacts);
				ListSpecifierFacts(*TypeDefinition, "", Position, OutFacts);
			}

			if (Member->GetNodeType() == VerseLegacy::EAstNodeType::Definition_TypeAlias)
			{
				if (const VerseLegacy::CExpressionBase* Value = static_cast<const VerseLegacy::CExprTypeAliasDefinition&>(*Member).Value().Get())
				{
					ListTypePositionMemberFacts(Program, Path, *Value, OutFacts, OutTypedDefinitions);
				}
			}
			if (Member->GetNodeType() == VerseLegacy::EAstNodeType::Definition)
			{
				ListTypeScopeFacts(Path, static_cast<const VerseLegacy::CExprDefinition&>(*Member), OutFacts);
				ListClassMemberFacts(Program, Path, static_cast<const VerseLegacy::CExprDefinition&>(*Member), OutFacts, OutTypedDefinitions);

				// The super types of a class are analyzed in the scope the class is written in
				const VerseLegacy::CExpressionBase* Value = static_cast<const VerseLegacy::CExprDefinition&>(*Member).Value().Get();
				if (Value != nullptr && Value->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Class)
				{
					for (const uLang::TSRef<VerseLegacy::CExpressionBase>& SuperType : static_cast<const VerseLegacy::CExprClassDefinition&>(*Value).SuperTypes())
					{
						ListTypePositionMemberFacts(Program, Path, *SuperType, OutFacts, OutTypedDefinitions);
					}
				}
			}
		}
		else if (Member->GetNodeType() == VerseLegacy::EAstNodeType::Definition)
		{
			// A `module{..}` is the value of its definition (AnalyzeTypeDefinition)
			const VerseLegacy::CExpressionBase* Value = static_cast<const VerseLegacy::CExprDefinition&>(*Member).Value().Get();
			if (Value != nullptr && Value->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Module)
			{
				ListSnippetMemberFacts(Program, Path, static_cast<const VerseLegacy::CExprModuleDefinition&>(*Value), OutFacts, OutTypedDefinitions);
			}
		}
	}
}

// The members of the snippets under Members: of a package, or of a directory module of one. OutSnippetPaths gets the path of each snippet.
static void ListMemberFacts(const VerseLegacy::CSemanticProgram& Program, const VerseLegacy::CMemberDefinitions& Members, TArray<FSemaFact>& OutFacts, TArray<uLang::CUTF8String>& OutSnippetPaths, TArray<FTypedDataDefinition>& OutTypedDefinitions)
{
	for (const uLang::TSRef<VerseLegacy::CExpressionBase>& Member : Members.Members())
	{
		if (Member->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Module)
		{
			ListMemberFacts(Program, static_cast<const VerseLegacy::CExprModuleDefinition&>(*Member), OutFacts, OutSnippetPaths, OutTypedDefinitions);
		}
		else if (Member->GetNodeType() == VerseLegacy::EAstNodeType::Context_Snippet)
		{
			const VerseLegacy::CExprSnippet& Snippet = static_cast<const VerseLegacy::CExprSnippet&>(*Member);
			OutSnippetPaths.Add(Snippet._Path);
			ListSnippetMemberFacts(Program, Snippet._Path, Snippet, OutFacts, OutTypedDefinitions);
		}
	}
}

// The attributes of a built-in definition, in order: "intrinsic, @available{4200}". One that is no specifier has the `@`.
static uLang::CUTF8String ListBuiltInAttributes(const VerseLegacy::CSemanticProgram& Program, const VerseLegacy::CAttributable& Attributable)
{
	uLang::CUTF8StringBuilder Text;
	bool bFirst = true;
	for (const VerseLegacy::SAttribute& Attribute : Attributable._Attributes)
	{
		if (!bFirst)
		{
			Text.Append(", ");
		}
		bFirst = false;
		Text.Append(Attribute._Type == VerseLegacy::SAttribute::EType::Attribute ? "@" : "");

		const VerseLegacy::CExpressionBase& Expression = *Attribute._Expression;
		if (Expression.GetNodeType() == VerseLegacy::EAstNodeType::Identifier_Class)
		{
			Text.Append(static_cast<const VerseLegacy::CExprIdentifierClass&>(Expression).GetClass(Program)->AsNameCString());
		}
		else if (const auto Version = VerseLegacy::GetAvailableAttributeVersion(Attribute, Program))
		{
			Text.Append(uLang::CUTF8String("available{%" PRIu64 "}", static_cast<uint64>(*Version)));
		}
		else
		{
			Text.Append("?");
		}
	}
	return Text.MoveToString();
}

// What PopulateCoreAPI made in Module and the modules under it, for each module Package has a part of.
// A fact has the module's Verse path as its path and no position.
static void ListBuiltInFacts(const VerseLegacy::CSemanticProgram& Program, const VerseLegacy::CModule& Module, const VerseLegacy::CAstPackage& Package, TArray<FSemaFact>& OutFacts)
{
	bool bInPackage = false;
	for (const VerseLegacy::CModulePart* Part : Module.GetParts())
	{
		bInPackage = bInPackage || Part->GetAstPackage() == &Package;
	}

	const uLang::CUTF8String Path = Module.GetScopePath('/', VerseLegacy::CScope::EPathMode::PrefixSeparator);
	const auto AddFact = [&Path, &OutFacts](const VerseLegacy::CDefinition& Definition, const uLang::CUTF8String& Text)
	{
		FSemaFact& Fact = OutFacts.AddDefaulted_GetRef();
		Fact.Path = Path;
		Fact.Text = uLang::CUTF8String("built-in %s  %s", VerseLegacy::GetQualifiedNameString(Definition).AsCString(), Text.AsCString());
	};
	const auto IsListed = [](const VerseLegacy::CDefinition& Definition)
	{
		return Definition.IsBuiltIn() && !Definition.IsA<VerseLegacy::CModule>();
	};

	const auto& Definitions = Module.GetDefinitions();
	for (int32 Index = 0; Index < Definitions.Num(); ++Index)
	{
		const VerseLegacy::CDefinition& Definition = *Definitions[Index];
		if (const VerseLegacy::CModule* Submodule = Definition.AsNullable<VerseLegacy::CModule>())
		{
			ListBuiltInFacts(Program, *Submodule, Package, OutFacts);
		}
		if (!bInPackage || !IsListed(Definition))
		{
			continue;
		}

		// One line for the name: its kind, and how many definitions it has if more than one
		int32 NumBefore = 0;
		int32 NumDefinitions = 0;
		for (int32 OtherIndex = 0; OtherIndex < Definitions.Num(); ++OtherIndex)
		{
			const VerseLegacy::CDefinition& Other = *Definitions[OtherIndex];
			if (IsListed(Other) && Other.GetName() == Definition.GetName())
			{
				++NumDefinitions;
				NumBefore += OtherIndex < Index ? 1 : 0;
			}
		}
		if (NumBefore == 0)
		{
			const char* Kind = VerseLegacy::DefinitionKindAsCString(Definition.GetKind());
			AddFact(Definition, NumDefinitions > 1 ? uLang::CUTF8String("%s x%d", Kind, NumDefinitions) : uLang::CUTF8String(Kind));
		}

		const char* Access = VerseLegacy::SAccessLevel::KindAsCString(Definition.DerivedAccessLevel()._Kind);
		const uLang::CUTF8String Attributes = ListBuiltInAttributes(Program, Definition.GetAttributes());

		if (const VerseLegacy::CFunction* Function = Definition.AsNullable<VerseLegacy::CFunction>())
		{
			// A name can have several functions, so one line has all of a function
			const VerseLegacy::CFunctionType& FunctionType = *Function->_Signature.GetFunctionType();
			uLang::CUTF8StringBuilder Text;
			Text.Append(uLang::CUTF8String("signature %s", FunctionType.AsCode().AsCString()));

			// AsCode leaves out the names of the parameters, the negative type of a reference and the type of a type variable
			const auto AsCodeWithReference = [](const VerseLegacy::CTypeBase& Type)
			{
				const VerseLegacy::CReferenceType* Reference = Type.GetNormalType().AsNullable<VerseLegacy::CReferenceType>();
				return Reference == nullptr ? Type.AsCode()
					: uLang::CUTF8String("ref(%s, %s)", Reference->NegativeValueType()->AsCode().AsCString(), Reference->PositiveValueType()->AsCode().AsCString());
			};
			const char* Separator = "  params ";
			for (const VerseLegacy::CDataDefinition* Param : Function->_Signature.GetParams())
			{
				Text.Append(uLang::CUTF8String("%s%s:%s", Separator, Param->AsNameCString(), AsCodeWithReference(*Param->GetType()).AsCString()));
				Separator = ", ";
			}
			if (FunctionType.GetReturnType().GetNormalType().IsA<VerseLegacy::CReferenceType>())
			{
				Text.Append(uLang::CUTF8String("  returns %s", AsCodeWithReference(FunctionType.GetReturnType()).AsCString()));
			}
			Separator = "  where ";
			for (const VerseLegacy::CTypeVariable* Variable : FunctionType.GetTypeVariables())
			{
				Text.Append(uLang::CUTF8String("%s%s:%s", Separator, Variable->AsNameCString(), Variable->GetPositiveType()->AsCode().AsCString()));
				if (Variable->GetNegativeType() != Variable->GetPositiveType())
				{
					Text.Append(uLang::CUTF8String(" negative %s", Variable->GetNegativeType()->AsCode().AsCString()));
				}
				Separator = ", ";
			}
			if (FunctionType.ImplicitlySpecialized())
			{
				Text.Append("  implicitly specialized");
			}

			Text.Append(uLang::CUTF8String("  access %s", Access));
			if (!Attributes.IsEmpty())
			{
				Text.Append(uLang::CUTF8String("  attributes %s", Attributes.AsCString()));
			}
			if (Function->_ExtensionFieldAccessorKind == VerseLegacy::EExtensionFieldAccessorKind::ExtensionMethod)
			{
				Text.Append("  extension method");
			}
			else if (Function->_ExtensionFieldAccessorKind == VerseLegacy::EExtensionFieldAccessorKind::ExtensionDataMember)
			{
				Text.Append("  extension data member");
			}
			AddFact(Definition, Text.MoveToString());

			uLang::CUTF8StringBuilder Structure;
			Structure.Append("signature structure ");
			Structure.Append(DumpType(&FunctionType));
			for (const VerseLegacy::CDataDefinition* Param : Function->_Signature.GetParams())
			{
				Structure.AppendFormat("  param %s:", Param->AsNameCString());
				Structure.Append(DumpType(Param->GetType()));
			}
			AddFact(Definition, Structure.MoveToString());
			continue;
		}

		AddFact(Definition, uLang::CUTF8String("access %s", Access));
		if (!Attributes.IsEmpty())
		{
			AddFact(Definition, uLang::CUTF8String("attributes %s", Attributes.AsCString()));
		}

		if (const VerseLegacy::CTypeAlias* TypeAlias = Definition.AsNullable<VerseLegacy::CTypeAlias>())
		{
			if (TypeAlias->GetType() != nullptr)
			{
				AddFact(Definition, uLang::CUTF8String("type %s", TypeAlias->GetPositiveAliasedType()->AsCode().AsCString()));
				AddFact(Definition, uLang::CUTF8String("type structure %s", DumpType(TypeAlias->GetType()).AsCString()));
			}
		}
		else if (const VerseLegacy::CDataDefinition* Data = Definition.AsNullable<VerseLegacy::CDataDefinition>())
		{
			if (Data->GetType() != nullptr)
			{
				AddFact(Definition, uLang::CUTF8String("type %s", Data->GetType()->AsCode().AsCString()));
				AddFact(Definition, uLang::CUTF8String("type structure %s  negative %s", DumpType(Data->GetType()).AsCString(), DumpType(Data->_NegativeType).AsCString()));
			}
		}
		else if (const VerseLegacy::CClass* Class = Definition.AsNullable<VerseLegacy::CClass>())
		{
			if (Class->_Superclass != nullptr)
			{
				AddFact(Definition, uLang::CUTF8String("super %s", Class->_Superclass->AsNameCString()));
			}
			for (const auto& Member : Class->GetDefinitions())
			{
				if (const VerseLegacy::CDataDefinition* DataMember = Member->AsNullable<VerseLegacy::CDataDefinition>())
				{
					AddFact(Definition, uLang::CUTF8String("member %s:%s%s", DataMember->AsNameCString(),
						DataMember->GetType() != nullptr ? DataMember->GetType()->AsCode().AsCString() : "?", DataMember->HasInitializer() ? "  has default" : ""));
					AddFact(Definition, uLang::CUTF8String("member %s  type structure %s  negative %s", DataMember->AsNameCString(),
						DumpType(DataMember->GetType()).AsCString(), DumpType(DataMember->_NegativeType).AsCString()));
				}
			}
		}
	}
}

// "module members  class c, data X, function F, module M": the definitions of Module that the digest of Package writes
// (GenerateForScope, ShouldGenerate, GenerateForModule), each by its kind and name. Sorted by name, then kind: the digest
// writes them in the order the legacy compiler makes them, which is not compared.
static void ListModuleMembersFact(const VerseLegacy::CModule& Module, const VerseLegacy::CAstPackage& Package, TArray<FSemaFact>& OutFacts)
{
	struct FMemberKind
	{
		const char* Name = nullptr;
		const char* Kind = nullptr;
	};
	TArray<FMemberKind> Members;
	for (const uLang::TSRef<VerseLegacy::CDefinition>& Definition : Module.GetDefinitions())
	{
		if (Definition->GetName().IsGenerated())
		{
			continue;
		}
		if (const VerseLegacy::CModule* Submodule = Definition->AsNullable<VerseLegacy::CModule>())
		{
			// A module is written if the package has a part of it
			if (!Submodule->GetParts().ContainsByPredicate([&Package](const VerseLegacy::CModulePart* Part) { return Part->GetAstPackage() == &Package; }))
			{
				continue;
			}
		}
		else
		{
			const VerseLegacy::CAstPackage* DefinitionPackage = Definition->_EnclosingScope.GetPackage();
			if (Definition->IsBuiltIn() || (DefinitionPackage != nullptr && DefinitionPackage != &Package))
			{
				continue;
			}
		}
		Members.Add({ Definition->AsNameCString(), VerseLegacy::DefinitionKindAsCString(Definition->GetKind()) });
	}
	Members.StableSort([](const FMemberKind& A, const FMemberKind& B)
	{
		const int32 NameOrder = FCStringAnsi::Strcmp(A.Name, B.Name);
		return NameOrder != 0 ? NameOrder < 0 : FCStringAnsi::Strcmp(A.Kind, B.Kind) < 0;
	});

	uLang::CUTF8StringBuilder Text;
	Text.Append("module members");
	for (int32 Index = 0; Index < Members.Num(); ++Index)
	{
		Text.AppendFormat("%s%s %s", Index == 0 ? "  " : ", ", Members[Index].Kind, Members[Index].Name);
	}

	FSemaFact& Fact = OutFacts.AddDefaulted_GetRef();
	Fact.Path = Module.GetScopePath('/', VerseLegacy::CScope::EPathMode::PrefixSeparator);
	Fact.Text = Text.MoveToString();
}

// The parts of each module under Scope that Package has a directory, its root or a `module{..}` definition of, in the order
// of CModule::_Parts: the package of each, and of the part of a `module{..}` definition where the macro is.
// A fact has the module's Verse path as its path and no position.
static void ListModulePartsFacts(const VerseLegacy::CLogicalScope& Scope, const VerseLegacy::CAstPackage& Package, TArray<FSemaFact>& OutFacts)
{
	for (const uLang::TSRef<VerseLegacy::CDefinition>& Definition : Scope.GetDefinitions())
	{
		const VerseLegacy::CModule* Module = Definition->AsNullable<VerseLegacy::CModule>();
		if (Module == nullptr)
		{
			continue;
		}

		// Not a module Package has only as a segment of its Verse path above its root
		bool bListed = false;
		uLang::CUTF8StringBuilder Text;
		Text.Append("module parts: ");
		for (const VerseLegacy::CModulePart* Part : Module->GetParts())
		{
			bListed = bListed || (Part->GetAstPackage() == &Package && (Part->GetAstNode() != nullptr || Part == Package._RootModule));

			if (Part != Module->GetParts()[0])
			{
				Text.Append(", ");
			}
			Text.Append(Part->GetAstPackage() != nullptr ? Part->GetAstPackage()->_Name.AsCString() : "?");
			const VerseLegacy::Verse::Vst::Node* VstNode = Part->GetAstNode() != nullptr ? Part->GetAstNode()->GetMappedVstNode() : nullptr;
			if (VstNode != nullptr && VstNode->IsA<VerseLegacy::Verse::Vst::Macro>())
			{
				Text.AppendFormat(" module{}@%s:%d:%d", GetSnippetFileName(VstNode->GetSnippetPath()).AsCString(), VstNode->Whence().BeginRow() + 1, VstNode->Whence().BeginColumn() + 1);
			}
		}
		if (bListed)
		{
			FSemaFact& Fact = OutFacts.AddDefaulted_GetRef();
			Fact.Path = Module->GetScopePath('/', VerseLegacy::CScope::EPathMode::PrefixSeparator);
			Fact.Text = Text.MoveToString();

			FSemaFact& AccessFact = OutFacts.AddDefaulted_GetRef();
			AccessFact.Path = Module->GetScopePath('/', VerseLegacy::CScope::EPathMode::PrefixSeparator);
			AccessFact.Text = uLang::CUTF8String("module %s", GetAccessFactText(*Module).AsCString());

			ListModuleMembersFact(*Module, Package, OutFacts);
		}

		ListModulePartsFacts(*Module, Package, OutFacts);
	}
}

bool FLegacyBuild::ListFacts(const uLang::CUTF8String& PackageName, TArray<FSemaFact>& OutFacts) const
{
	if (!HasProgram())
	{
		return false;
	}

	const VerseLegacy::CSemanticProgram& Program = *Impl->BuildManager->GetProgramContext()._Program;
	const VerseLegacy::CAstPackage* Package = Program._AstProject->FindPackageByName(PackageName);
	if (Package == nullptr)
	{
		return false;
	}

	TArray<uLang::CUTF8String> SnippetPaths;
	TArray<FTypedDataDefinition> TypedDefinitions;
	ListMemberFacts(Program, *Package, OutFacts, SnippetPaths, TypedDefinitions);
	ListTypeIdentityFacts(TypedDefinitions, OutFacts);

	// As GetRootScope: the modules of the package are under the root of its role
	const VerseLegacy::CLogicalScope* Root = &Program;
	switch (Package->_Role)
	{
	case VerseLegacy::EPackageRole::GeneralCompatConstraint: Root = Program._GeneralCompatConstraintRoot.Get(); break;
	case VerseLegacy::EPackageRole::PersistenceCompatConstraint: Root = Program._PersistenceCompatConstraintRoot.Get(); break;
	case VerseLegacy::EPackageRole::PersistenceSoftCompatConstraint: Root = Program._PersistenceSoftCompatConstraintRoot.Get(); break;
	case VerseLegacy::EPackageRole::Source:
	case VerseLegacy::EPackageRole::External:
	default:
		break;
	}
	ListModulePartsFacts(*Root, *Package, OutFacts);

	if (Program._BuiltInPackage && Program._BuiltInPackage->_RootModule != nullptr)
	{
		ListBuiltInFacts(Program, *Program._BuiltInPackage->_RootModule->GetModule(), *Package, OutFacts);
	}

	for (const FGlitchRecord& Glitch : Impl->Glitches)
	{
		if (SnippetPaths.Contains(Glitch.SnippetPath))
		{
			OutFacts.Add(MakeGlitchFact(Glitch));
		}
	}
	return true;
}

bool FLegacyBuild::PrintDigest(const uLang::CUTF8String& PackageName, uLang::CUTF8String& OutText, TArray<FGlitchRecord>& OutGlitches)
{
	if (!HasProgram() || HasErrors())
	{
		return false;
	}

	VerseLegacy::CSemanticProgram& Program = *Impl->BuildManager->GetProgramContext()._Program;
	const VerseLegacy::CAstPackage* Package = Program._AstProject->FindPackageByName(PackageName);
	if (Package == nullptr)
	{
		return false;
	}

	const uLang::TSRef<VerseLegacy::CDiagnostics> Diagnostics = uLang::TSRef<VerseLegacy::CDiagnostics>::New();
	uLang::TArray<const VerseLegacy::CAstPackage*> Dependencies;
	VerseLegacy::DigestGenerator::Generate(Program, *Package, VerseLegacy::DigestGenerator::EDigestGenerationMode::Unfiltered, uLang::TOptional<uLang::CUTF8String>(), Diagnostics, nullptr, OutText,
		Dependencies);
	for (const uLang::TSRef<VerseLegacy::SGlitch>& Glitch : Diagnostics->GetGlitches())
	{
		OutGlitches.Add(MakeGlitchRecord(*Glitch));
	}
	return true;
}

bool FLegacyBuild::ListTypeRelations(const uLang::CUTF8String& PackageName, TArray<FTypeRelationFact>& OutRelations) const
{
	if (!HasProgram())
	{
		return false;
	}

	const VerseLegacy::CSemanticProgram& Program = *Impl->BuildManager->GetProgramContext()._Program;
	const VerseLegacy::CAstPackage* Package = Program._AstProject->FindPackageByName(PackageName);
	if (Package == nullptr)
	{
		return false;
	}

	ListTypeRelationFacts(*Package, Package->_UploadedAtFNVersion, OutRelations);
	return true;
}

bool FLegacyBuild::ListIdentifiers(const uLang::CUTF8String& PackageName, TArray<FLegacySnippetIdentifiers>& OutSnippets) const
{
	if (!HasProgram())
	{
		return false;
	}

	const VerseLegacy::CSemanticProgram& Program = *Impl->BuildManager->GetProgramContext()._Program;
	const VerseLegacy::CAstPackage* Package = Program._AstProject->FindPackageByName(PackageName);
	if (Package == nullptr)
	{
		return false;
	}

	TArray<FLegacySnippetIdentifiers> Places;
	if (const VerseLegacy::Verse::Vst::TNodePtr<VerseLegacy::Verse::Vst::Project>& VstProject = Impl->BuildManager->GetProjectVst())
	{
		ListLegacyIdentifierPlaces(*VstProject, PackageName, Impl->Dialect, Places);
	}
	ListLegacyIdentifiers(Program, *Package, Places, OutSnippets);
	return true;
}
