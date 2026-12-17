// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/Legacy/SemanticAnalyzer/DigestGenerator.h"
#include "Compiler/Legacy/VerseLegacyPrelude.h"

#include "uLang/Common/Algo/Sort.h"
#include "Compiler/Legacy/CompilerPasses/CompilerTypes.h"
#include "Compiler/Legacy/Semantics/Attributable.h"
#include "Compiler/Legacy/Semantics/AccessibilityScope.h"
#include "Compiler/Legacy/Semantics/Expression.h"
#include "Compiler/Legacy/Semantics/ModuleAlias.h"
#include "Compiler/Legacy/Semantics/ScopedAccessLevelType.h"
#include "Compiler/Legacy/Semantics/SemanticClass.h"
#include "Compiler/Legacy/Semantics/SemanticEnumeration.h"
#include "Compiler/Legacy/Semantics/SemanticUnion.h"
#include "Compiler/Legacy/Semantics/SemanticFunction.h"
#include "Compiler/Legacy/Semantics/SmallDefinitionArray.h"
#include "Compiler/Legacy/Semantics/TypeAlias.h"
#include "Compiler/Legacy/Semantics/TypeVariable.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"
#include "Compiler/Legacy/Syntax/VstNode.h"
#include "Compiler/Legacy/Syntax/VstPrint.h"
#include "Compiler/Legacy/Syntax/VstPrint.h"
#include "Compiler/Legacy/Syntax/vsyntax_types.h"

#include <inttypes.h>

using VerseLegacy::Verse::NullWhence;

namespace VerseLegacy
{

/// Helper class that does the actual digest generation
class CDigestGeneratorImpl
{
    static constexpr int32_t NumNewLinesForSpacing = 2;
    static constexpr char LocalHostString[] = "/localhost";
public:

    CDigestGeneratorImpl(
        CSemanticProgram& Program,
        const CAstPackage& Package,
        const TSRef<CDiagnostics>& Diagnostics,
        const CUTF8String* Notes,
        const bool bFiltered,
        const CScope* FilterScope)
        : _Program(Program)
        , _Package(Package)
        , _Diagnostics(Diagnostics)
        , _bFiltered(bFiltered)
        , _FilterScope(FilterScope)
        , _CurrentModule(Package._RootModule->GetModule())
        , _CurrentScope(Package._RootModule)
        , _CurrentGlitchAst(nullptr)
        , _Underscore(Program.GetSymbols()->AddChecked("_"))
        , _Notes(Notes)
    {
    }

    bool Generate(CUTF8String& OutDigestCode, TArray<const CAstPackage*>& OutDigestPackageDependencies) const
    {
        using namespace VerseLegacy::Verse::Vst;
        TNodeRef<Snippet> DigestSnippet = TNodeRef<Snippet>::New(_Package._Name);

        TGuardValue UsingsGuard{_Usings, {}};
        TGuardValue DeprecatedUsingsGuard{_DeprecatedUsings, {}};

        // Do the actual generation work
        GenerateForScope(*_Package._RootModule->GetModule(), DigestSnippet);

        SetLastChildNewLinesAfter(*DigestSnippet);

        // Prepend a list of required using declarations
        PrependUsings(*DigestSnippet);

        // Prepend a comment that indicates the module import path for this particular snippet.
        PrependModuleImportPath(*DigestSnippet);

        // Finally, generate the code
        OutDigestCode = VerseLegacy::Verse::PrettyPrintVst(DigestSnippet);

        // If digest is empty, make it clear there was no error but there was in fact nothing to export
        if (OutDigestCode.IsEmpty())
        {
            OutDigestCode = "# This digest intentionally left blank.\n";
        }

        if (_Notes && !_Notes->IsEmpty())
        {
            OutDigestCode = *_Notes + "\n" + OutDigestCode;
        }

        for (const CAstPackage* DependencyPackage : _DependencyPackages)
        {
            OutDigestPackageDependencies.Add(DependencyPackage);
        }
        uLang::Algo::Sort(OutDigestPackageDependencies, [](const CAstPackage* A, const CAstPackage* B)
            {
                return A->_Name < B->_Name;
            });

        return !_Diagnostics->HasErrors();
    }

private:
    bool GenerateForScope(const CLogicalScope& Scope, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Parent) const
    {
        TGuardValue<const CScope*> CurrentScopeGuard(_CurrentScope, &Scope);

        bool bGeneratedAnything = false;
        for (const TSRef<CDefinition>& Definition : Scope.GetDefinitions())
        {
            switch (Definition->GetKind())
            {
            case CDefinition::EKind::Class: 
            {
                const CClass& Class = Definition->AsChecked<CClass>();
                if (SemanticTypeUtils::IsScopedAccessSpecifier(Class))
                {
                    bGeneratedAnything |= GenerateForScopedAccessLevel(Definition->AsChecked<CScopedAccessLevelDefinition>(), Parent);
                }
                else
                {
                    bGeneratedAnything |= GenerateDefinitionForClass(Class, Parent);
                }
            }
            break;
            case CDefinition::EKind::Data: bGeneratedAnything |= GenerateForDataDefinition(Definition->AsChecked<CDataDefinition>(), Parent); break;
            case CDefinition::EKind::Enumeration: bGeneratedAnything |= GenerateForEnumeration(Definition->AsChecked<CEnumeration>(), Parent); break;
            case CDefinition::EKind::Enumerator: bGeneratedAnything |= GenerateForEnumerator(Definition->AsChecked<CEnumerator>(), Parent); break;
            case CDefinition::EKind::Function: bGeneratedAnything |= GenerateForFunction(Definition->AsChecked<CFunction>(), Parent); break;
            case CDefinition::EKind::Module: bGeneratedAnything |= GenerateForModule(Definition->AsChecked<CModule>(), Parent); break;
            case CDefinition::EKind::ModuleAlias: bGeneratedAnything |= GenerateForModuleAlias(Definition->AsChecked<CModuleAlias>(), Parent); break;
            case CDefinition::EKind::TypeAlias: bGeneratedAnything |= GenerateForTypeAlias(Definition->AsChecked<CTypeAlias>(), Parent); break;
            case CDefinition::EKind::TypeVariable: /* TODO */ break;
            case CDefinition::EKind::Union: bGeneratedAnything |= GenerateForUnion(Definition->AsChecked<CUnion>(), Parent); break;
            case CDefinition::EKind::UnionVariant: bGeneratedAnything |= GenerateForUnionVariant(Definition->AsChecked<CUnionVariant>(), Parent); break;
            default: ULANG_UNREACHABLE();
            }
        }

        return bGeneratedAnything;
    }

    bool GenerateForModule(const CModule& Module, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Parent) const
    {
        using namespace VerseLegacy::Verse::Vst;

        if (!ShouldGenerate(Module, false))
        {
            return false;
        }

        TGuardValue<const CModule*> CurrentModuleGuard(_CurrentModule, &Module);

        TNodeRef<Clause> InnerClause = TNodeRef<Clause>::New(NullWhence(), Clause::EForm::HasSemicolonOrNewline);

        {
            TGuardValue UsingsGuard{_Usings, {}};
            TGuardValue DeprecatedUsingsGuard{_DeprecatedUsings, {}};

            if (GenerateForScope(Module, InnerClause))
            {
                SetLastChildNewLinesAfter(*InnerClause);
            }
            else
            {
                // TODO: (yiliang.siew) This hack is so that we don't produce module definitions for modules whose clauses
                // are empty. We should probably just always prune modules that have no significant children (i.e. comments, empty modules, etc.).
                // This flag is always set for the asset manifest.
                if (_Package._bTreatModulesAsImplicit)
                {
                    return false;
                }
                const bool bModuleHasPartInThisPackage = Module.GetParts().ContainsByPredicate([this](const CModulePart* ModulePart){return ModulePart->GetIrPackage() == &_Package;});
                if (!bModuleHasPartInThisPackage)
                {
                    return false;
                }
            }

            // Prepend a list of required using declarations
            PrependUsings(*InnerClause);
        }

        // Generate definition for this module
        InnerClause->SetNewLineAfter(true);
        TNodeRef<Identifier> Name = GenerateDefinitionIdentifier(Module);
        TNodeRef<Definition> DefinitionVst = TNodeRef<Definition>::New(
            NullWhence(),
            Name,
            TNodeRef<Macro>::New(
                NullWhence(),
                GenerateUseOfIntrinsic("module"),
                ClauseArray{ InnerClause }));

        const CUTF8String ModuleImportPath = Module.GetScopePath('/', VerseLegacy::CScope::EPathMode::PrefixSeparator).AsCString();
        const CUTF8StringView View(ModuleImportPath.ToStringView());
        if (!View.StartsWith(LocalHostString))
        {
            // Create a convenience full path comment for the module
            VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Comment> ImportPathComment = VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Comment>::New(
                VerseLegacy::Verse::Vst::Comment::EType::line,
                CUTF8String("# Module import path: %s", *ModuleImportPath),
                NullWhence());
            ImportPathComment->SetNewLineAfter(true);
            DefinitionVst->AppendPrefixComment(ImportPathComment);
        }

        DefinitionVst->SetNumNewLinesAfter(NumNewLinesForSpacing);
        GenerateForAttributes(Module, Name, DefinitionVst);
        Parent->AppendChild(DefinitionVst);

        return true;
    }

    void PrependUsings(VerseLegacy::Verse::Vst::Node& Node) const
    {
        for (const CUTF8String& UsingPath : _Usings)
        {
            VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Macro> UsingMacro = VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Macro>::New(
                NullWhence(),
                GenerateUseOfIntrinsic("using"),
                VerseLegacy::Verse::Vst::ClauseArray{VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Clause>::New(
                    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::PathLiteral>::New(UsingPath, NullWhence()).As<VerseLegacy::Verse::Vst::Node>(),
                    NullWhence(),
                    VerseLegacy::Verse::Vst::Clause::EForm::NoSemicolonOrNewline)});
            if (_DeprecatedUsings.Contains(UsingPath))
            {
                // `@deprecated` on the `using` acknowledges the deprecated module, so compiling the digest does not warn.
                VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Identifier> DeprecatedIdentifier = GenerateUseOfIntrinsic("deprecated");
                DeprecatedIdentifier->SetNewLineAfter(true);
                UsingMacro->AppendAux(VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Clause>::New(DeprecatedIdentifier.As<VerseLegacy::Verse::Vst::Node>(), NullWhence(), VerseLegacy::Verse::Vst::Clause::EForm::IsPrependAttributeHolder));
            }
            UsingMacro->SetNewLineAfter(true);
            Node.AppendChildAt(UsingMacro, 0);
        }
    }

    void PrependModuleImportPath(VerseLegacy::Verse::Vst::Node& SnippetNode) const
    {
        VerseLegacy::Verse::Vst::Snippet* Snippet = SnippetNode.AsNullable<VerseLegacy::Verse::Vst::Snippet>();
        if (ULANG_ENSUREF(Snippet, "Attempted to add a module import path to a non-snippet!"))
        {
            const CUTF8String ModuleImportPath = _Package._RootModule->GetScopePath('/', VerseLegacy::CScope::EPathMode::PrefixSeparator).AsCString();
            const CUTF8StringView View(ModuleImportPath.ToStringView());
            if (!View.StartsWith(LocalHostString))
            {
                VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Comment> ImportPathComment =
                    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Comment>::New(
                        VerseLegacy::Verse::Vst::Comment::EType::line,
                        CUTF8String("# Verse path: %s", ModuleImportPath.AsCString()),
                        NullWhence());
                ImportPathComment->SetNewLineAfter(true);
                // NOTE: (yiliang.siew) We don't want the amalgamated digests to have these extra per-snippet comments
                // since they'll mean nothing when the digests are actually combined.
                ImportPathComment->SetTag(VerseLegacy::Verse::Vst::Comment::ECommentTag::PerSnippetOnly);
                SnippetNode.AppendPrefixComment(ImportPathComment);
            }
        }
    }

    bool GenerateForModuleAlias(const CModuleAlias& ModuleAlias, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Parent) const
    {
        using namespace VerseLegacy::Verse::Vst;

        if (!ShouldGenerate(ModuleAlias, true))
        {
            return false;
        }

        TGuardValue<const CAstNode*> GlitchAstGuard(_CurrentGlitchAst, ModuleAlias.GetAstNode());

        TNodeRef<Identifier> Name = GenerateDefinitionIdentifier(ModuleAlias);
        TNodeRef<PrePostCall> Call = TNodeRef<PrePostCall>::New(NullWhence());
        TNodeRef<Identifier> ImportIdentifier = GenerateUseOfIntrinsic("import");
        ImportIdentifier->SetTag(PrePostCall::Op::Expression);
        Call->AppendChild(ImportIdentifier);
        TNodeRef<Clause> Arguments = TNodeRef<Clause>::New((uint8_t)PrePostCall::Op::SureCall, NullWhence(), Clause::EForm::NoSemicolonOrNewline);
        Call->AppendChild(Arguments);
        Arguments->AppendChild(TNodeRef<PathLiteral>::New(ModuleAlias.Module()->GetScopePath('/', CScope::EPathMode::PrefixSeparator), NullWhence()));
        TNodeRef<Definition> DefinitionVst = TNodeRef<Definition>::New(NullWhence(), Name, Call);
        DefinitionVst->SetNumNewLinesAfter(NumNewLinesForSpacing);
        GenerateForAttributes(ModuleAlias, Name, DefinitionVst);
        Parent->AppendChild(DefinitionVst);

        return true;
    }

    bool GenerateForTypeAlias(const CTypeAlias& TypeAlias, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Parent) const
    {
        using namespace VerseLegacy::Verse::Vst;

        if (!ShouldGenerate(TypeAlias, true))
        {
            return false;
        }

        TGuardValue<const CAstNode*> GlitchAstGuard(_CurrentGlitchAst, TypeAlias.GetAstNode());

        TNodeRef<Identifier> Name = GenerateDefinitionIdentifier(TypeAlias);
        TNodeRef<Node> Type = GenerateForType(TypeAlias.GetPositiveAliasedType());

        TNodeRef<Definition> DefinitionVst = TNodeRef<Definition>::New(NullWhence(), Name, Type);
        DefinitionVst->SetNumNewLinesAfter(NumNewLinesForSpacing);
        GenerateForAttributes(TypeAlias, Name, DefinitionVst);
        Parent->AppendChild(DefinitionVst);

        return true;
    }

    TArray<VerseLegacy::Verse::Vst::TNodePtr<VerseLegacy::Verse::Vst::Node>> GenerateForSuperType(const CExpressionBase& SuperType, TArray<const CClass*>& VisitedPublicSuperInterfaces) const
    {
        using namespace VerseLegacy::Verse::Vst;
        // Properly generate qualifiers for a subset of syntax.
        TArray<VerseLegacy::Verse::Vst::TNodePtr<VerseLegacy::Verse::Vst::Node>> Ret;

        if (SuperType.GetNodeType() == EAstNodeType::Identifier_Class)
        {
            const CExprIdentifierClass& SuperTypeIdentifier = static_cast<const CExprIdentifierClass&>(SuperType);
            const CClass* SuperClass = SuperTypeIdentifier.GetClass(_Program);
            // TODO: (yiliang.siew) This has to take `scoped` into account. See: https://jira.it.epicgames.com/browse/FORT-941451
            TArray<const CNominalType*> PublicSuperTypes = PublifyType(SuperClass, VisitedPublicSuperInterfaces);

            if (PublicSuperTypes.Num())
            {
                // If the type we are trying to publify is already public we just take it
                if (SuperClass == PublicSuperTypes[0])
                {
                    TNodeRef<Identifier> SuperTypeId = GenerateUseOfDefinition(*SuperClass->Definition());
                    Ret.Add(Move(SuperTypeId));
                }
                else
                {
                    for (const CNominalType* PublicType : PublicSuperTypes)
                    {
                        Ret.Add(GenerateForType(PublicType));
                    }
                }
            }
        }
        
        // Fall back to generating unqualified types.
        if (Ret.Num() == 0)
        {
            const CTypeBase* SuperResultType = SuperType.GetResultType(_Program);
            const CTypeType& SuperTypeType = SuperResultType->GetNormalType().AsChecked<CTypeType>();
            const CNormalType& SuperNormalType = SuperTypeType.PositiveType()->GetNormalType();

            if (SuperNormalType.AsNullable<CClass>())
            {
                TArray<const CNominalType*> PublicSuperTypes = PublifyType(&SuperNormalType, VisitedPublicSuperInterfaces);

                for (const CNominalType* PublicType : PublicSuperTypes)
                {
                    Ret.Add(GenerateForType(PublicType));
                }
            }
            else
            {
                Ret.Add(GenerateForType(SuperTypeType.PositiveType()));
            }
        }

        // Propagate @available attributes through to emitted super-type entries so that
        // consumers of the digest see the correct shape of the class for their packaged version.
        if (SuperType.HasAttributes())
        {
            for (const VerseLegacy::Verse::Vst::TNodePtr<VerseLegacy::Verse::Vst::Node>& SuperNode : Ret)
            {
                if (SuperNode)
                {
                    GenerateForAttributes(SuperType, TOptional<SAccessLevel>{}, SuperNode.AsRef());
                }
            }
        }

        return Ret;
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Macro> GenerateMacroForClassOrInterface(
        const CFunction* Function,
        const CNominalType& NominalType,
        const CUTF8StringView& MacroName,
        const CLogicalScope& MemberScope,
        const TArray<TSRef<CExpressionBase>>& SuperTypes,
        const CAttributable* EffectsAttributable,
        const TOptional<SAccessLevel>& ConstructorAccessLevel) const
    {
        using namespace VerseLegacy::Verse::Vst;

        // Create the class/interface macro.
        TNodeRef<Clause> InnerClause = TNodeRef<Clause>::New(NullWhence(), Clause::EForm::HasSemicolonOrNewline);
        InnerClause->SetNewLineAfter(true);

        TNodeRef<Identifier> ClassId = GenerateUseOfIntrinsic(MacroName);
        TNodeRef<Identifier> ClassIdCopy = ClassId;
        TNodeRef<Macro> ClassMacro = TNodeRef<Macro>::New(
                NullWhence(),
                Move(ClassIdCopy),
                ClauseArray{InnerClause});

        if (!SuperTypes.IsEmpty())
        {
            // Create the super clause.
            TNodeRef<Clause> SuperClause = TNodeRef<Clause>::New(VerseLegacy::vsyntax::res_of, NullWhence(), Clause::EForm::NoSemicolonOrNewline);
            SuperClause->SetNewLineAfter(true);
            bool bEmptySuperClause = true;
            TArray<const CClass*> VisitedSuperInterface;
            for (const TSRef<CExpressionBase>& SuperType : SuperTypes)
            {
                for (TNodePtr<Node> SuperNode : GenerateForSuperType(*SuperType, VisitedSuperInterface))
                {
                    SuperClause->AppendChild(Move(SuperNode.AsRef()));
                    bEmptySuperClause = false;
                }
            }
            // Append the super clause after the macro name.
            if (!bEmptySuperClause)
            {
                ClassMacro->AppendChildAt(SuperClause, 1);
            }
        }

        if (EffectsAttributable)
        {
            GenerateForAttributes(*EffectsAttributable, ConstructorAccessLevel, ClassId);
        }
        
        // Add `Variance` field as needed
        GenerateVariance(Function, NominalType, MemberScope, *InnerClause);

        // Process its members
        GenerateForScope(MemberScope, InnerClause);

        SetLastChildNewLinesAfter(*InnerClause);

        return ClassMacro;
    }

    void SetLastChildNewLinesAfter(VerseLegacy::Verse::Vst::Node& Parent) const
    {
        // NOTE: (yiliang.siew) So that things appear nicely in digests, we do not set extra newlines
        // on the last definition so that the parent definition can handle adding the newline instead
        // of "doubling up" on newlines - since we want to have consistent spacing between definitions.
        if (Parent.IsEmpty())
        {
            return;
        }
        const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& LastChild = Parent.AccessChildren().Last();
        int32_t NumNewLinesAfter = LastChild->NumNewLinesAfter() - NumNewLinesForSpacing;
        LastChild->SetNumNewLinesAfter(NumNewLinesAfter < 0 ? 0 : NumNewLinesAfter);
    }

    bool GenerateVarianceVersion(
        const CFunction* Function,
        const CNominalType& NominalType,
        const CLogicalScope& MemberScope,
        VerseLegacy::Verse::Vst::Node& Parent,
        EMemberOrigin MemberOrigin) const
    {
        using namespace VerseLegacy::Verse;

        if (!Function)
        {
            return false;
        }

        CTupleType::ElementArray VarTypes;
        CTupleType::ElementArray NegativeTypes;
        CTupleType::ElementArray PositiveTypes;
        MemberScope.ForAllDefinitions(MemberOrigin, [&](const CDefinition& MemberDefinition)
        {
            const CTypeBase* MemberDefinitionType;
            bool bIsVar;
            if (MemberDefinition.GetKind() == CDefinition::EKind::Data)
            {
                const CDataDefinition& MemberDataDefinition = MemberDefinition.AsChecked<CDataDefinition>();
                MemberDefinitionType = MemberDataDefinition.GetType();
                bIsVar = MemberDataDefinition.IsVar();
            }
            else if (MemberDefinition.GetKind() == CDefinition::EKind::Function)
            {
                MemberDefinitionType = MemberDefinition.AsChecked<CFunction>()._Signature.GetFunctionType();
                bIsVar = false;
            }
            else
            {
                ULANG_UNREACHABLE();
            }
            SemanticTypeUtils::ForEachTypeRecursive(
                MemberDefinitionType,
                ETypePolarity::Positive,
                [&](const CTypeBase* Type, ETypePolarity TypePolarity) {
                    if (const CTypeVariable* TypeVariable = Type->GetNormalType().AsNullable<CTypeVariable>())
                    {
                        if (&TypeVariable->_EnclosingScope != Function)
                        {
                            return;
                        }
                        if (bIsVar)
                        {
                            if (TypePolarity == ETypePolarity::Positive)
                            {
                                // A var has both negative and positive uses.
                                // Record only the positive use to avoid
                                // duplicate uses.
                                VarTypes.Add(TypeVariable);
                            }
                        }
                        else if (TypePolarity == ETypePolarity::Negative)
                        {
                            NegativeTypes.Add(TypeVariable);
                        }
                        else
                        {
                            PositiveTypes.Add(TypeVariable);
                        }
                    }
                });
        });

        // Don't generate the variance proxy if it would add no constraints.
        if (!NegativeTypes.IsEmpty() || !PositiveTypes.IsEmpty())
        {
            CTupleType& PositiveTupleType = _Program.GetOrCreateTupleType(Move(PositiveTypes));
            Vst::TNodeRef<Vst::Identifier> Identifier = Vst::TNodeRef<Vst::Identifier>::New(GetVarianceName(NominalType, MemberScope, MemberOrigin, "_Variance"), NullWhence());
            CUTF8String MemberScopePath = MemberScope.GetScopePath('/', CScope::EPathMode::PrefixSeparator);
            Identifier->AppendChild(Vst::TNodeRef<Vst::PathLiteral>::New(MemberScopePath, NullWhence()));
            GenerateForAttributeGeneric(_Program._privateClass, {}, [&](const CClass*) { return Identifier; });
            Vst::TNodeRef<Vst::PrePostCall> Call = Vst::TNodeRef<Vst::PrePostCall>::New(NullWhence());
            Identifier->SetTag(Vst::PrePostCall::Expression);
            Call->AppendChild(Move(Identifier));
            Call->AppendChild(GenerateForParamTypes(CFunctionType::ParamTypes(NegativeTypes)));
            Vst::TNodeRef<Vst::TypeSpec> TypeSpec = Vst::TNodeRef<Vst::TypeSpec>::New(NullWhence(), Move(Call), GenerateForType(PositiveTupleType));
            Vst::TNodeRef<Vst::Definition> Definition = Vst::TNodeRef<Vst::Definition>::New(
                NullWhence(),
                Move(TypeSpec),
                GenerateExternalMacro());
            Definition->SetNumNewLinesAfter(NumNewLinesForSpacing);

            // Add an @available{MinUploadedAtFNVersion:=FixSubtypingIgnoringInheritedFieldsVersion} attribute if the variance proxy includes inherited fields for backward compatibility.
            if (MemberOrigin != EMemberOrigin::Original)
            {
                Vst::TNodeRef<Vst::Identifier> AvailableIdentifier = GenerateUseOfDefinition(*_Program._availableClass->Definition());
                Vst::TNodeRef<Vst::Definition> MinUploadedAtFNVersionDefinition = Vst::TNodeRef<Vst::Definition>::New(
                    NullWhence(),
                    Vst::TNodeRef<Vst::Identifier>::New(_Program._IntrinsicSymbols._MinUploadedAtFNVersion.AsStringView(), NullWhence()),
                    Vst::TNodeRef<Vst::IntLiteral>::New(uLang::CUTF8String("%" PRIu32, VerseLegacy::VerseFN::UploadedAtFNVersion::FixSubtypingIgnoringInheritedFieldsVersion), NullWhence()));
                Vst::TNodeRef<Vst::Clause> AvailableMacroClause = Vst::TNodeRef<Vst::Clause>::New(MinUploadedAtFNVersionDefinition.As<Vst::Node>(), NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline);
                Vst::TNodeRef<Vst::Macro> AvailableMacro = Vst::TNodeRef<Vst::Macro>::New(NullWhence(), AvailableIdentifier, Vst::ClauseArray{ AvailableMacroClause });
                AvailableMacro->SetNewLineAfter(true);
                // attribute nodes must be wrapped in a Clause node (elsewhere used to preserve source comments)
                Vst::TNodeRef<Vst::Clause> WrapperClause = Vst::TNodeRef<Vst::Clause>::New(AvailableMacro.As<Vst::Node>(), NullWhence(), Vst::Clause::EForm::IsAppendAttributeHolder);
                Definition->AppendAux(WrapperClause);
            }

            Parent.AppendChild(Move(Definition));
        }
        if (!VarTypes.IsEmpty())
        {
            COptionType& VarType = _Program.GetOrCreateOptionType(&_Program.GetOrCreateTupleType(Move(VarTypes)));
            Vst::TNodeRef<Vst::Identifier> Identifier = Vst::TNodeRef<Vst::Identifier>::New(GetVarianceName(NominalType, MemberScope, MemberOrigin, "_VarVariance"), NullWhence());
            CUTF8String MemberScopePath = MemberScope.GetScopePath('/', CScope::EPathMode::PrefixSeparator);
            Identifier->AppendChild(Vst::TNodeRef<Vst::PathLiteral>::New(MemberScopePath, NullWhence()));
            GenerateForAttributeGeneric(_Program._privateClass, {}, [&](const CClass*) { return Identifier; });
            Vst::TNodeRef<Vst::Mutation> Mutation = Vst::TNodeRef<Vst::Mutation>::New(NullWhence(), Move(Identifier), Vst::Mutation::EKeyword::Var, false);
            Vst::TNodeRef<Vst::TypeSpec> TypeSpec = Vst::TNodeRef<Vst::TypeSpec>::New(NullWhence(), Move(Mutation), GenerateForType(VarType));
            Vst::TNodeRef<Vst::Definition> Definition = Vst::TNodeRef<Vst::Definition>::New(
                NullWhence(),
                Move(TypeSpec),
                GenerateExternalMacro());
            Definition->SetNumNewLinesAfter(NumNewLinesForSpacing);
            Parent.AppendChild(Move(Definition));
        }
        return true;
    }

    bool GenerateVariance(
        const CFunction* Function,
        const CNominalType& NominalType,
        const CLogicalScope& MemberScope,
        VerseLegacy::Verse::Vst::Node& Parent) const
    {
        return GenerateVarianceVersion(Function, NominalType, MemberScope, Parent, EMemberOrigin::Inherited)
            && GenerateVarianceVersion(Function, NominalType, MemberScope, Parent, EMemberOrigin::Original);
    }

    CUTF8String GetVarianceName(const CNominalType& NominalType, const CLogicalScope& LogicalScope, EMemberOrigin MemberOrigin, CUTF8StringView Suffix) const
    {
        const TSPtr<CSymbolTable>& Symbols = _Program.GetSymbols();
        // Data qualification is currently not accounted for, so instead add the name of the enclosing scope as a prefix.
        CUTF8String VarianceBaseName = LogicalScope.GetScopePath('_', EPathMode::PackageRelativeWithRoot) + Suffix;
        CUTF8String VarianceName = VarianceBaseName;
        switch (MemberOrigin)
        {
        case EMemberOrigin::Inherited: VarianceName += "_Inherited"; break;
        case EMemberOrigin::Original: break;
        case EMemberOrigin::InheritedOrOriginal:
        default: ULANG_UNREACHABLE();
        };
        for (uint32_t I = 0;; ++I)
        {
            CSymbol VarianceSymbol = Symbols->AddChecked(VarianceName);
            if (NominalType.FindInstanceMember(VarianceSymbol, EMemberOrigin::Inherited, SQualifier::Unknown()).IsEmpty() &&
                LogicalScope.ResolveDefinition(VarianceSymbol).IsEmpty())
            {
                return VarianceName;
            }
            VarianceName = CUTF8String("%s%u", *VarianceBaseName, I);
        }
    }

    bool GenerateDefinitionForClassOrInterface(
        const CNominalType& NominalType,
        const CUTF8StringView& MacroName,
        const CLogicalScope& MemberScope,
        const CDefinition& DefinitionAst,
        const TArray<TSRef<CExpressionBase>>& SuperTypes,
        const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Parent,
        const CAttributable* EffectsAttributable,
        const TOptional<SAccessLevel>& ConstructorAccessLevel) const
    {
        using namespace VerseLegacy::Verse::Vst;

        TGuardValue<const CAstNode*> GlitchAstGuard(_CurrentGlitchAst, DefinitionAst.GetAstNode());

        // Create the class/interface definition.
        TNodeRef<Identifier> Name = GenerateDefinitionIdentifier(DefinitionAst);
        TNodeRef<Macro> ClassMacro = GenerateMacroForClassOrInterface(
            nullptr,
            NominalType,
            MacroName,
            MemberScope,
            SuperTypes,
            EffectsAttributable,
            ConstructorAccessLevel);
        TNodeRef<Definition> DefinitionVst = TNodeRef<Definition>::New(NullWhence(), Name, ClassMacro);
        DefinitionVst->SetNumNewLinesAfter(NumNewLinesForSpacing);
        GenerateForAttributes(DefinitionAst, Name, DefinitionVst);
        Parent->AppendChild(DefinitionVst);

        return true;
    }

    bool GenerateDefinitionForClass(const CClass& Class, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Parent) const
    {
        // Cull inaccessible classes
        if (!ShouldGenerate(Class))
        {
            return false;
        }
        return GenerateDefinitionForClassOrInterface(
            Class,
            ClassKindAsCString(Class.GetClassKind()),
            Class,
            Class,
            Class.GetIrNode()->SuperTypes(),
            Parent,
            &Class._EffectAttributable,
            Class._ConstructorAccessLevel);
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Macro> GenerateMacroForClass(const CFunction* Function, const CClass& Class) const
    {
        TGuardValue<const CAstNode*> GlitchAstGuard(_CurrentGlitchAst, Class.GetAstNode());
        return GenerateMacroForClassOrInterface(
            // Structs have no need for, nor the ability to hide, a `Variance` field.
            Class.IsStruct() ? nullptr : Function,
            Class,
            ClassKindAsCString(Class.GetClassKind()),
            Class,
            Class.GetIrNode()->SuperTypes(),
            &Class._EffectAttributable,
            Class._ConstructorAccessLevel);
    }

    bool GenerateForEnumerator(const CEnumerator& Enumerator, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Parent) const
    {
        using namespace VerseLegacy::Verse::Vst;

        // Cull inaccessible enumerations
        if (!ShouldGenerate(Enumerator))
        {
            return false;
        }
        // We check here if there are any `@doc` attributes and convert them to comments as well.
        const TNodeRef<Identifier> EnumIdentifier = GenerateDefinitionIdentifier(Enumerator);
        GenerateForAttributes(Enumerator, EnumIdentifier, EnumIdentifier);
        EnumIdentifier->SetNewLineAfter(true);
        Parent->AppendChild(EnumIdentifier);
        return true;
    }

    bool GenerateForEnumeration(const CEnumeration& Enumeration, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Parent) const
    {
        using namespace VerseLegacy::Verse::Vst;

        // Cull inaccessible enumerations
        if (!ShouldGenerate(Enumeration))
        {
            return false;
        }

        TGuardValue<const CAstNode*> GlitchAstGuard(_CurrentGlitchAst, Enumeration.GetAstNode());

        // Create enum definition
        TNodeRef<Clause> InnerClause = TNodeRef<Clause>::New(NullWhence(), Clause::EForm::HasSemicolonOrNewline);
        InnerClause->SetNewLineAfter(true); // If to use vertical format
        GenerateForScope(Enumeration, InnerClause);
        SetLastChildNewLinesAfter(*InnerClause);
        TNodeRef<Identifier> Name = GenerateDefinitionIdentifier(Enumeration);
        TNodeRef<Identifier> EnumIdentifierVst = GenerateUseOfIntrinsic("enum");
        GenerateForAttributes(
            Enumeration._EffectAttributable,
            TOptional<SAccessLevel>{},
            EnumIdentifierVst);
        TNodeRef<Definition> DefinitionVst = TNodeRef<Definition>::New(
            NullWhence(),
            Name,
            TNodeRef<Macro>::New(
                NullWhence(),
                EnumIdentifierVst,
                ClauseArray{ InnerClause }));
        DefinitionVst->SetNumNewLinesAfter(NumNewLinesForSpacing);
        GenerateForAttributes(Enumeration, Name, DefinitionVst);
        Parent->AppendChild(DefinitionVst);

        return true;
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Macro> GenerateMacroForUnion(const CUnion& Union) const
    {
        using namespace VerseLegacy::Verse::Vst;

        TGuardValue<const CAstNode*> GlitchAstGuard(_CurrentGlitchAst, Union.GetAstNode());

        TNodeRef<Clause> InnerClause = TNodeRef<Clause>::New(NullWhence(), Clause::EForm::HasSemicolonOrNewline);
        InnerClause->SetNewLineAfter(true);
        GenerateForScope(Union, InnerClause);
        SetLastChildNewLinesAfter(*InnerClause);
        TNodeRef<Identifier> UnionIdentifierVst = GenerateUseOfIntrinsic("union");
        GenerateForAttributes(
            Union._EffectAttributable,
            TOptional<SAccessLevel>{},
            UnionIdentifierVst);
        return TNodeRef<Macro>::New(
            NullWhence(),
            UnionIdentifierVst,
            ClauseArray{ InnerClause });
    }

    bool GenerateForUnion(const CUnion& Union, const Verse::Vst::TNodeRef<Verse::Vst::Node>& Parent) const
    {
        using namespace Verse::Vst;

        // Cull inaccessible unions
        if (!ShouldGenerate(Union))
        {
            return false;
        }

        TNodeRef<Identifier> Name = GenerateDefinitionIdentifier(Union);
        TNodeRef<Definition> DefinitionVst = TNodeRef<Definition>::New(
            NullWhence(),
            Name,
            GenerateMacroForUnion(Union));
        DefinitionVst->SetNumNewLinesAfter(NumNewLinesForSpacing);
        GenerateForAttributes(Union, Name, DefinitionVst);
        Parent->AppendChild(DefinitionVst);

        return true;
    }

    bool GenerateForUnionVariant(const CUnionVariant& Variant, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Parent) const
    {
        using namespace VerseLegacy::Verse::Vst;

        // Cull inaccessible unions
        if (!ShouldGenerate(Variant))
        {
            return false;
        }

        TGuardValue<const CAstNode*> GlitchAstGuard(_CurrentGlitchAst, Variant.GetAstNode());

        TNodeRef<Identifier> NameNode = GenerateDefinitionIdentifier(Variant);
        const TSPtr<CDataDefinition>& PayloadField = Variant.GetPayloadField();
        const CTypeBase* PayloadType = PayloadField ? PayloadField->GetType() : nullptr;
        TNodeRef<Node> PayloadTypeNode = PayloadType
            ? GenerateForType(PayloadType)
            : GenerateUseOfIntrinsic("void").As<Node>();

        TNodeRef<TypeSpec> TypeSpecNode = TNodeRef<TypeSpec>::New(
            NullWhence(),
            NameNode,
            Move(PayloadTypeNode));
        TypeSpecNode->SetNewLineAfter(true);
        GenerateForAttributes(Variant, NameNode, TypeSpecNode);
        Parent->AppendChild(TypeSpecNode);

        return true;
    }

    bool GenerateForScopedPaths(const CScopedAccessLevelDefinition& ScopedAccessLevel, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Parent) const
    {
        using namespace VerseLegacy::Verse::Vst;

        VerseLegacy::Verse::Vst::ClauseArray NewClauses;
        for (const CScope* Scope : ScopedAccessLevel._Scopes)
        {
            CUTF8String PathString = Scope->GetScopePath('/', CScope::EPathMode::PrefixSeparator);

            TNodeRef<PathLiteral> NewPathLiteral = TNodeRef<PathLiteral>::New(Move(PathString), NullWhence());
            // The syntax should be something like `scoped {/Verse.org`}, we don't want any newlines after the
            // path literal.
            NewPathLiteral->SetNumNewLinesAfter(0);
            Parent->AppendChild(NewPathLiteral);
        }

        // Dropping a path this compilation could not observe would silently widen access on republish.
        for (const CUTF8String& Path : ScopedAccessLevel._UnresolvedScopePaths)
        {
            TNodeRef<PathLiteral> NewPathLiteral = TNodeRef<PathLiteral>::New(CUTF8String(Path), NullWhence());
            NewPathLiteral->SetNumNewLinesAfter(0);
            Parent->AppendChild(NewPathLiteral);
        }

        return true;
    }

    const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Macro> GenerateForScopedMacro(const CScopedAccessLevelDefinition& ScopedAccessLevel) const
    {
        using namespace VerseLegacy::Verse::Vst;

        // Create access level definition
        TNodeRef<Clause> InnerClause = TNodeRef<Clause>::New(NullWhence(), Clause::EForm::HasSemicolonOrNewline);
        InnerClause->SetNewLineAfter(false);

        GenerateForScopedPaths(ScopedAccessLevel, InnerClause);

        return TNodeRef<Macro>::New(
                NullWhence(),
                GenerateUseOfIntrinsic("scoped"),
                ClauseArray{ InnerClause });
    }

    bool GenerateForScopedAccessLevel(const CScopedAccessLevelDefinition& ScopedAccessLevel, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Parent) const
    {
        using namespace VerseLegacy::Verse::Vst;

        // Cull inaccessible access levels
        if (!ShouldGenerate(ScopedAccessLevel))
        {
            return false;
        }

        TGuardValue<const CAstNode*> GlitchAstGuard(_CurrentGlitchAst, ScopedAccessLevel.GetAstNode());

        TNodeRef<Identifier> ScopedDefinitionName = GenerateDefinitionIdentifier(ScopedAccessLevel);
        TNodeRef<Definition> DefinitionVst = TNodeRef<Definition>::New(
            NullWhence(),
            ScopedDefinitionName,
            GenerateForScopedMacro(ScopedAccessLevel));

        DefinitionVst->SetNewLineAfter(true);
        GenerateForAttributes(ScopedAccessLevel, ScopedDefinitionName, DefinitionVst);
        Parent->AppendChild(DefinitionVst);

        return true;
    }

    bool GenerateForFunction(const CFunction& Function, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Parent) const
    {
        using namespace VerseLegacy::Verse::Vst;

        // Cull inaccessible functions
        if (!ShouldGenerate(Function) || Function.IsCoercion())
        {
            return false;
        }

        TGuardValue<const CAstNode*> GlitchAstGuard(_CurrentGlitchAst, Function.GetAstNode());

        // Create function definition
        TNodeRef<PrePostCall> Call = TNodeRef<PrePostCall>::New(NullWhence());
        const CUTF8StringView FunctionNameStringView = Function._ExtensionFieldAccessorKind == EExtensionFieldAccessorKind::ExtensionMethod
            ? _Program._IntrinsicSymbols.StripExtensionFieldOpName(Function.GetName())
            : Function.AsNameStringView();
        TNodeRef<Identifier> FunctionName = GenerateDefinitionIdentifier(FunctionNameStringView, Function);
        TNodeRef<Clause> ParameterList = GenerateForParameters(Function);

        switch (Function._ExtensionFieldAccessorKind)
        {
        case EExtensionFieldAccessorKind::Function:
        {
            FunctionName->SetTag(PrePostCall::Op::Expression);
            Call->AppendChild(FunctionName);
            Call->AppendChild(ParameterList);
            break;
        }
        case EExtensionFieldAccessorKind::ExtensionDataMember:
        {
            _Diagnostics->AppendGlitch(
                SGlitchResult(EDiagnostic::ErrDigest_Unimplemented, uLang::CUTF8String("Extension data members are not implemented yet.")),
                _CurrentGlitchAst);
            break;
        }
        case EExtensionFieldAccessorKind::ExtensionMethod:
        {
            FunctionName->SetTag(PrePostCall::Op::DotIdentifier);
            TNodeRef<Clause> LhsParameter = TNodeRef<Clause>::New(NullWhence(), Clause::EForm::NoSemicolonOrNewline);
            LhsParameter->SetTag(PrePostCall::Op::SureCall);

            TNodeRef<PrePostCall> DotCall = TNodeRef<PrePostCall>::New(NullWhence());
            DotCall->AppendChild(LhsParameter);
            DotCall->AppendChild(FunctionName);
            Call->AppendChild(DotCall);

            if (ParameterList->GetChildCount() == 1)
            {
                TNodeRef<Node> Child = ParameterList->TakeChildAt(0);
                ULANG_ASSERT(Child->IsA<Where>());
                TNodeRef<Where> WhereNode = Child.As<Where>();
                LhsParameter->AppendChild(WhereNode);
                TNodeRef<Node> Lhs = WhereNode->GetLhs();
                ULANG_ASSERT(Lhs->IsA<Parens>());
                ULANG_ASSERT(Lhs->GetChildCount() == 2);
                WhereNode->SetLhs(Lhs->TakeChildAt(0));
                Call->AppendChild(AsClause(Lhs->TakeChildAt(0)));
            }
            else
            {
                ULANG_ASSERT(ParameterList->GetChildCount() == 2);
                LhsParameter->AppendChild(ParameterList->TakeChildAt(0));
                Call->AppendChild(AsClause(ParameterList->TakeChildAt(0)));
            }
            break;
        }
        default:
            ULANG_ERRORF("Missing an alternative in switch.");
        }

        // Is there an implementation?
        if (const CExpressionBase* Body = Function.GetBodyIr())
        {
            if (Body->GetNodeType() == EAstNodeType::Definition_Class)
            {
                const CClass& Class = static_cast<const CExprClassDefinition&>(*Body)._Class;
                TNodeRef<Definition> DefinitionVst = TNodeRef<Definition>::New(
                    NullWhence(),
                    Call,
                    GenerateMacroForClass(&Function, Class));
                DefinitionVst->SetNumNewLinesAfter(NumNewLinesForSpacing);

                TArray<SAttribute> Attributes = Function.GetAttributes()._Attributes;
                if (TOptional<SAttribute> NativeAttribute = Class.GetAttributes().FindAttribute(_Program._nativeClass, _Program))
                {
                    Attributes.Push(Move(*NativeAttribute));
                }
                GenerateForAttributes(Attributes, Function, FunctionName, DefinitionVst);
                Parent->AppendChild(DefinitionVst);
            }
            else if (Body->GetNodeType() == EAstNodeType::Definition_Union)
            {
                const CUnion& Union = static_cast<const CExprUnionDefinition&>(*Body)._Union;
                TNodeRef<Definition> DefinitionVst = TNodeRef<Definition>::New(
                    NullWhence(),
                    Call,
                    GenerateMacroForUnion(Union));
                DefinitionVst->SetNumNewLinesAfter(NumNewLinesForSpacing);
                GenerateForAttributes(Function, FunctionName, DefinitionVst);
                Parent->AppendChild(DefinitionVst);
            }
            else
            {
                const CTypeBase* ReturnType = Function._Signature.GetReturnType();
                if (const CTypeType* ReturnTypeType = ReturnType->GetNormalType().AsNullable<CTypeType>();
                    ReturnTypeType && !Function.GetReturnTypeIr() && Function._Signature.GetEffects() == EffectSets::ParametricTypeDefault)
                {
                    TNodeRef<Definition> DefinitionVst = TNodeRef<Definition>::New(
                        NullWhence(),
                        Call,
                        GenerateForType(ReturnTypeType->PositiveType()));
                    DefinitionVst->SetNumNewLinesAfter(NumNewLinesForSpacing);
                    GenerateForAttributes(Function, FunctionName, DefinitionVst);
                    Parent->AppendChild(DefinitionVst);
                }
                else
                {
                    TNodeRef<TypeSpec> TypedCall = TNodeRef<TypeSpec>::New(
                        NullWhence(),
                        Call,
                        GenerateForType(Function._Signature.GetReturnType()));
                    // Generate an assignment to the external{} macro
                    TNodeRef<Definition> DefinitionVst = TNodeRef<Definition>::New(
                        NullWhence(),
                        TypedCall,
                        GenerateExternalMacro());
                    DefinitionVst->SetNumNewLinesAfter(NumNewLinesForSpacing);
                    GenerateForAttributes(Function, FunctionName, DefinitionVst);
                    Parent->AppendChild(DefinitionVst);
                    GenerateForEffectAttributes(
                        Function._Signature.GetFunctionType()->GetEffects(),
                        EffectSets::FunctionDefault,
                        Function._Signature.GetFunctionType()->IsClosed(),
                        *Call);
                }
            }
        }
        else
        {
            TNodeRef<TypeSpec> TypedCall = TNodeRef<TypeSpec>::New(
                NullWhence(),
                Call,
                GenerateForType(Function._Signature.GetReturnType()));
            // No, just generate the function declaration by itself
            TypedCall->SetNumNewLinesAfter(NumNewLinesForSpacing);
            GenerateForAttributes(Function, FunctionName, TypedCall);
            Parent->AppendChild(TypedCall);
            GenerateForEffectAttributes(
                Function._Signature.GetFunctionType()->GetEffects(),
                EffectSets::FunctionDefault,
                Function._Signature.GetFunctionType()->IsClosed(),
                *Call);
        }

        return true;
    }

    bool GenerateForDataDefinition(const CDataDefinition& DataDefinition, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Parent) const
    {
        using namespace VerseLegacy::Verse::Vst;

        // Cull inaccessible data definitions
        if (!ShouldGenerate(DataDefinition))
        {
            return false;
        }

        TGuardValue<const CAstNode*> GlitchAstGuard(_CurrentGlitchAst, DataDefinition.GetAstNode());

        // Create data definition
        CSymbol Name = DataDefinition.GetName();
        TNodeRef<Identifier> NameNode = GenerateDefinitionIdentifier(DataDefinition);
        TNodePtr<Node> DecoratedNode;
        const CTypeBase* Type = DataDefinition.GetType();
        if (DataDefinition.IsVar())
        {
            DecoratedNode = TNodeRef<Mutation>::New(NullWhence(), NameNode, Mutation::EKeyword::Var, DataDefinition.IsLive());
            GenerateForAttributesGeneric({}, DataDefinition.SelfVarAccessLevel(), [&DecoratedNode] (const CClass*) { return DecoratedNode.AsRef(); });
            Type = Type->GetNormalType().AsChecked<CPointerType>().PositiveValueType();
        }
        else if (DataDefinition.IsLive())
        {
            DecoratedNode = TNodeRef<Mutation>::New(NullWhence(), NameNode, Mutation::EKeyword::Live, DataDefinition.IsLive());
            GenerateForAttributesGeneric({}, DataDefinition.SelfVarAccessLevel(), [&DecoratedNode](const CClass*) { return DecoratedNode.AsRef(); });
            Type = Type->GetNormalType().AsChecked<CPointerType>().PositiveValueType();
        }
        else
        {
            DecoratedNode = NameNode;
        }

        const CExpressionBase* ValueDomain = DataDefinition.GetIrNode()->ValueDomain();
        ULANG_ASSERT(ValueDomain);
        TNodePtr<Node> ValueDomainNode;
        if (ValueDomain->GetResultType(_Program)->GetNormalType().IsA<CFunctionType>())
        {
            ValueDomainNode = GenerateForExpression(DataDefinition.GetIrNode()->ValueDomain());
        }
        else
        {
            ValueDomainNode = GenerateForType(Type);
        }
        TNodeRef<TypeSpec> TypeSpecNode = TNodeRef<TypeSpec>::New(
            NullWhence(),
            Move(DecoratedNode.AsRef()),
            Move(ValueDomainNode.AsRef()));

        // Is there a default value?
        if (DataDefinition.GetIrNode()->Value().IsValid())
        {
            // Yes, generate an assignment to the external{} macro
            TNodeRef<Definition> DefinitionVst = TNodeRef<Definition>::New(
                NullWhence(),
                TypeSpecNode,
                GenerateExternalMacro());
            DefinitionVst->SetNumNewLinesAfter(NumNewLinesForSpacing);
            GenerateForAttributes(DataDefinition, NameNode, DefinitionVst);
            Parent->AppendChild(DefinitionVst);
        }
        else
        {
            // No, just generate the type spec by itself
            TypeSpecNode->SetNumNewLinesAfter(NumNewLinesForSpacing);
            GenerateForAttributes(DataDefinition, NameNode, TypeSpecNode);
            Parent->AppendChild(TypeSpecNode);
        }

        return true;
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Clause> GenerateForParameters(const CFunction& Function) const
    {
        using namespace VerseLegacy::Verse::Vst;
        const CExprFunctionDefinition* FunctionDefinition = Function.GetIrNode();
        const TSPtr<CExpressionBase>& Element = FunctionDefinition->Element();
        ULANG_ASSERTF(Element, "Function definition IR node must have an element.");
        ULANG_ASSERTF(Element->GetNodeType() == EAstNodeType::Invoke_Invocation, "Function definition element IR node must be an invocation.");
        const CExprInvocation& Invocation = static_cast<const CExprInvocation&>(*Element);
        auto ParamDefinitionIterator = Function._Signature.GetParams().begin();
        TNodeRef<Node> Parameter = GenerateForParameter(*Invocation.GetArgument(), ParamDefinitionIterator);
        TArray<TNodeRef<Node>> TypeVariableDefinition;
        for (const TSRef<CTypeVariable>& TypeVariable : Function.GetDefinitionsOfKind<CTypeVariable>())
        {
            if (TypeVariable->_ExplicitParam)
            {
                continue;
            }
            TypeVariableDefinition.Add(TNodeRef<TypeSpec>::New(
                NullWhence(),
                GenerateDefinitionIdentifier(*TypeVariable->Definition()),
                GenerateForType(TypeVariable->GetPositiveType())));
        }
        return AsClause(TypeVariableDefinition.IsEmpty()?
            Move(Parameter) :
            TNodeRef<Where>::New(NullWhence(), Move(Parameter), Move(TypeVariableDefinition)));
    }

    template <typename TParamDefinitionIterator>
    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> GenerateForParameter(
        const CExpressionBase& Expression,
        TParamDefinitionIterator& ParamDefinitionIterator) const
    {
        using namespace VerseLegacy::Verse::Vst;
        if (Expression.GetNodeType() == EAstNodeType::Invoke_MakeTuple)
        {
            TNodeRef<Parens> Result = TNodeRef<Parens>::New(NullWhence(), Clause::EForm::NoSemicolonOrNewline);
            const CExprMakeTuple& ExprMakeTuple = static_cast<const CExprMakeTuple&>(Expression);
            for (const TSRef<CExpressionBase>& SubExpr : ExprMakeTuple.GetSubExprs())
            {
                Result->AppendChild(GenerateForParameter(*SubExpr, ParamDefinitionIterator));
            }
            return Result;
        }
        else if (Expression.GetNodeType() == EAstNodeType::Definition_Where)
        {
            const CExprWhere& ExprWhere = static_cast<const CExprWhere&>(Expression);
            // The right-hand side of `where` is handled separately.  All
            // `where` clauses are collapsed into a single `where`.  Given
            // bindings introduced by `where` are scoped to the entire domain,
            // this shouldn't introduce any ambiguity.
            return GenerateForParameter(*ExprWhere.Lhs(), ParamDefinitionIterator);
        }
        else
        {
            ULANG_ASSERTF(
                Expression.GetNodeType() == EAstNodeType::Definition,
                "Digest generation for '%s' is unimplemented.", Expression.GetErrorDesc().AsCString());
            const CExprDefinition& ExprDefinition = static_cast<const CExprDefinition&>(Expression);
            const CDataDefinition* ParamDefinition = *ParamDefinitionIterator;
            ++ParamDefinitionIterator;
            TNodePtr<Identifier> IdentifierNode;
            const CTypeBase* Type;
            const bool bNeverQualify = ParamDefinition->_bNamed; // TODO: qualified named parameters aren't handled by the desugarer yet.
            if (const CTypeVariable* ImplicitParam = ParamDefinition->_ImplicitParam)
            {
                IdentifierNode = GenerateDefinitionIdentifier(*ImplicitParam, bNeverQualify);
                Type = ImplicitParam->GetPositiveType();
            }
            else
            {
                IdentifierNode = GenerateDefinitionIdentifier(*ParamDefinition, bNeverQualify);
                Type = ParamDefinition->GetType();
            }
            TNodePtr<Node> ElementNode;
            if (ParamDefinition->_bNamed)
            {
                TNodeRef<PrePostCall> QMarkNode = TNodeRef<PrePostCall>::New(IdentifierNode.AsRef(), NullWhence());
                QMarkNode->PrependQMark(NullWhence());
                ElementNode = Move(QMarkNode);
            }
            else
            {
                ElementNode = IdentifierNode;
            }
            TNodeRef<Node> Result = TNodeRef<TypeSpec>::New(
                NullWhence(),
                Move(ElementNode.AsRef()),
                GenerateForType(Type));
            if (ExprDefinition.Value())
            {
                Result = TNodeRef<Definition>::New(
                    NullWhence(),
                    Move(Result),
                    GenerateExternalMacro());
            }
            return Result;
        }
    }

    static VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Clause> AsClause(VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> Node)
    {
        namespace Vst = VerseLegacy::Verse::Vst;
        if (Node->IsA<Vst::Clause>())
        {
            return Node.As<Vst::Clause>();
        }
        if (const Vst::Parens* Parens = Node->AsNullable<Vst::Parens>())
        {
            Vst::TNodeRef<Vst::Clause> Clause = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Parens->GetForm());
            Clause->SetTag(Vst::PrePostCall::Op::SureCall);
            Vst::Node::TransferChildren(Node, Clause);
            return Clause;
        }
        Vst::TNodeRef<Vst::Clause> Clause = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline);
        Clause->SetTag(Vst::PrePostCall::Op::SureCall);
        Clause->AppendChild(Node);
        return Clause;
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Clause> GenerateForParamTypes(CFunctionType::ParamTypes ParamTypes) const
    {
        using namespace VerseLegacy::Verse::Vst;

        TNodeRef<Clause> ParamList = TNodeRef<Clause>::New(NullWhence(), Clause::EForm::NoSemicolonOrNewline);
        for (const CTypeBase* ParamType : ParamTypes)
        {
            const CTypeBase& PositiveParamType = SemanticTypeUtils::AsPositive(*ParamType, {});
            if (const CNamedType* NamedType = PositiveParamType.GetNormalType().AsNamedType())
            {
                TNodeRef<PrePostCall> QMarkNode = TNodeRef<PrePostCall>::New(
                    TNodeRef<Identifier>::New(NamedType->GetName().AsStringView(), NullWhence()),
                    NullWhence());
                QMarkNode->PrependQMark(NullWhence());
                TNodeRef<Node> NamedParam = TNodeRef<TypeSpec>::New(NullWhence(), Move(QMarkNode), GenerateForType(NamedType->GetValueType()));
                if (NamedType->HasValue())
                {
                    NamedParam = TNodeRef<Definition>::New(NullWhence(), Move(NamedParam), GenerateExternalMacro());
                }
                ParamList->AppendChild(Move(NamedParam));
                continue;
            }
            ParamList->AppendChild(TNodeRef<TypeSpec>::New(NullWhence(), GenerateForType(&PositiveParamType)));
        }

        // We assume this node will be used in a PrePostCall so set it up properly for that
        ParamList->SetTag(PrePostCall::Op::SureCall);

        return ParamList;
    }

    // Create VST node representing supplied tuple type
    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::PrePostCall> GenerateForTupleType(const CTupleType& Tuple) const
    {
        using namespace VerseLegacy::Verse::Vst;

        TNodeRef<PrePostCall> Call = TNodeRef<PrePostCall>::New(NullWhence());

        // Add `tuple` identifier
        TNodeRef<Identifier> TupleIdent = GenerateUseOfIntrinsic("tuple");
        TupleIdent->SetTag(PrePostCall::Op::Expression);
        Call->AppendChild(TupleIdent);


        // Add element types
        TNodeRef<Clause> Elements = TNodeRef<Clause>::New(NullWhence(), Clause::EForm::NoSemicolonOrNewline);
        for (const CTypeBase* ElementType : Tuple.GetElements())
        {
            Elements->AppendChild(GenerateForType(ElementType));
        }

        Elements->SetTag(PrePostCall::Op::SureCall);
        Call->AppendChild(Elements);

        return Call;
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> GenerateForIntrinsicInvocation(
        const CUTF8StringView& CalleeName,
        const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Argument) const
    {
        using namespace VerseLegacy::Verse::Vst;
        TNodeRef<Identifier> CalleeIdentifier = GenerateUseOfIntrinsic(CalleeName);
        CalleeIdentifier->SetTag(PrePostCall::Op::Expression);
        Argument->SetTag(PrePostCall::Op::SureCall);
        TNodeRef<PrePostCall> Call = TNodeRef<PrePostCall>::New(NullWhence());
        Call->AppendChild(CalleeIdentifier);
        Call->AppendChild(Argument);
        return Call;
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> GenerateForIntrinsicTypeInvocation(
        const CUTF8StringView& CalleeName,
        const CTypeBase* TypeArgment) const
    {
        using namespace VerseLegacy::Verse::Vst;
        return GenerateForIntrinsicInvocation(
            CalleeName,
            TNodeRef<Clause>::New(
                GenerateForType(TypeArgment),
                NullWhence(),
                Clause::EForm::NoSemicolonOrNewline));
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> GenerateForSubtypeType(const CTypeBase* NegativeType, ETypeConstraintFlags SubtypeConstraints) const
    {
        const char* const DescriptionText = GetConstraintTypeAsCString(SubtypeConstraints, true);

        return GenerateForIntrinsicTypeInvocation(DescriptionText, NegativeType);
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> GenerateForSupertypeType(const CTypeBase* PositiveType) const
    {
        return GenerateForIntrinsicTypeInvocation("supertype", PositiveType);
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> GenerateForWeakMapType(const CTypeBase* KeyType, const CTypeBase* ValueType) const
    {
        using namespace VerseLegacy::Verse::Vst;
        return GenerateForIntrinsicInvocation(
            "weak_map",
            TNodeRef<Clause>::New(
                Node::NodeArray{GenerateForType(KeyType), GenerateForType(ValueType)},
                NullWhence(),
                Clause::EForm::NoSemicolonOrNewline));
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> GenerateForGeneratorType(const CTypeBase* ElementType) const
    {
        using namespace VerseLegacy::Verse::Vst;
        return GenerateForIntrinsicInvocation(
            "generator",
            TNodeRef<Clause>::New(
                Node::NodeArray{GenerateForType(ElementType)},
                NullWhence(),
                Clause::EForm::NoSemicolonOrNewline));
    }

    // A class or union. An instantiation of a parametric type is written as an invocation of its type function, e.g. `t(int)`.
    template <typename TNominalType>
    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> GenerateForNominalType(const TNominalType& Type) const
    {
        using namespace Verse::Vst;
        const CScope& ParentScope = *Type.GetParentScope();
        if (ParentScope.GetKind() != CScope::EKind::Function)
        {
            return GenerateUseOfDefinition(*Type.Definition());
        }
        TNodeRef<Identifier> Name = GenerateUseOfDefinition(static_cast<const CFunction&>(ParentScope));
        Name->SetTag(PrePostCall::Expression);
        TNodeRef<Clause> ArgumentsClause = TNodeRef<Clause>::New(NullWhence(), Clause::EForm::NoSemicolonOrNewline);
        for (const STypeVariableSubstitution& InstTypeVariable : Type._TypeVariableSubstitutions)
        {
            const CDataDefinition* ExplicitParam = InstTypeVariable._TypeVariable->_ExplicitParam;
            if (ExplicitParam && InstTypeVariable._TypeVariable->_NegativeTypeVariable)
            {
                TNodeRef<Node> Argument = GenerateForType(InstTypeVariable._PositiveType);
                if (ExplicitParam->_bNamed)
                {
                    TNodeRef<PrePostCall> QMarkNode = TNodeRef<PrePostCall>::New(
                        TNodeRef<Identifier>::New(InstTypeVariable._TypeVariable->GetName().AsStringView(), NullWhence()),
                        NullWhence());
                    QMarkNode->PrependQMark(NullWhence());
                    Argument = TNodeRef<Definition>::New(NullWhence(), Move(QMarkNode), Move(Argument));
                }
                ArgumentsClause->AppendChild(Move(Argument));
            }
        }
        ArgumentsClause->SetTag(PrePostCall::SureCall);
        TNodeRef<PrePostCall> Invocation = TNodeRef<PrePostCall>::New(NullWhence());
        Invocation->AppendChild(Move(Name));
        Invocation->AppendChild(Move(ArgumentsClause));
        return Move(Invocation);
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> GenerateForType(const CNormalType& Type) const
    {
        using namespace VerseLegacy::Verse::Vst;
        switch (Type.GetKind())
        {
        case ETypeKind::False:
        case ETypeKind::Void:
        case ETypeKind::Any:
        case ETypeKind::Comparable:
        case ETypeKind::Logic:
        case ETypeKind::Int:
        case ETypeKind::Rational:
        case ETypeKind::Float:
        case ETypeKind::Char8:
        case ETypeKind::Char32:
        case ETypeKind::Path:
        case ETypeKind::Range:
            return GenerateUseOfIntrinsic(Type.AsCode());
        case ETypeKind::True:
            // `true` when used with parametric types is incorrectly
            // interpreted to be a `logic` value.
            return GenerateUseOfIntrinsic("void");

        case ETypeKind::Class:
        {
            const CClass& Class = Type.AsChecked<CClass>();
            return GenerateForNominalType(Class);
        }
        case ETypeKind::Tuple:
            return GenerateForTupleType(Type.AsChecked<CTupleType>());
        case ETypeKind::Enumeration:
        {
            const CEnumeration& Enumeration = Type.AsChecked<CEnumeration>();
            return GenerateUseOfDefinition(Enumeration);
        }
        case ETypeKind::Union:
        {
            const CUnion& Union = Type.AsChecked<CUnion>();
            return GenerateForNominalType(Union);
        }
        case ETypeKind::Option:
        {
            TNodeRef<PrePostCall> Option = TNodeRef<PrePostCall>::New(NullWhence());
            Option->AppendChild(TNodeRef<Clause>::New((uint8_t)PrePostCall::Op::Option, NullWhence(), Clause::EForm::Synthetic));
            Option->AppendChild(GenerateForType(Type.AsChecked<COptionType>().GetValueType()));
            return Option;
        }
        case ETypeKind::Type:
        {
            const CTypeType& TypeType = Type.AsChecked<CTypeType>();
            const CNormalType& NegativeType = TypeType.NegativeType()->GetNormalType();
            const CNormalType& PositiveType = TypeType.PositiveType()->GetNormalType();
            if (NegativeType.IsA<CFalseType>())
            {
                if (PositiveType.IsA<CAnyType>() && TypeType.Constraints() == ETypeConstraintFlags::None)
                {
                    return GenerateUseOfIntrinsic("type");
                }
                // The bound as written, which may be an alias.
                return GenerateForSubtypeType(TypeType.PositiveType(), TypeType.Constraints());
            }
            if (PositiveType.IsA<CAnyType>())
            {
                return GenerateForSupertypeType(TypeType.NegativeType());
            }
			// `PositiveType` type is positive with respect to its location
			// (in `TypeType`), but not absolutely.  Convert it to an absolute
			// positive type, and similarly for `NegativeType`.
            const CTypeBase& AbsoluteType = SemanticTypeUtils::AsPositive(PositiveType, {});
            // `PositiveType` will not equal `NegativeType` if it is a non-
            // primitive type or aggregate (array, map, option, etc.),
            // transitively, of non-primitive types.
            if (&AbsoluteType != &SemanticTypeUtils::AsPositive(NegativeType, {}))
            {
                _Diagnostics->AppendGlitch(
                    SGlitchResult(
                        EDiagnostic::ErrSemantic_Unimplemented,
                        CUTF8String("Use of type `%s` in a digest is currently unsupported.", TypeType.AsCode().AsCString())),
                    _CurrentGlitchAst);
            }
            return GenerateForType(&AbsoluteType);
        }
        case ETypeKind::Function:
        {
            TNodeRef<Identifier> Name = GenerateUnderscore();
            TNodeRef<PrePostCall> PrePost = TNodeRef<PrePostCall>::New(NullWhence());
            const CFunctionType* FunctionType = &Type.AsChecked<CFunctionType>();
            PrePost->AppendChild(Name);
            PrePost->AppendChild(GenerateForParamTypes(FunctionType->GetParamTypes()));
            GenerateForEffectAttributes(FunctionType->GetEffects(), EffectSets::FunctionDefault, FunctionType->IsClosed(), *PrePost);
            return TNodeRef<Macro>::New(
                NullWhence(),
                GenerateUseOfIntrinsic("type"),
                ClauseArray{ TNodeRef<Clause>::New(TNodeRef<TypeSpec>::New(NullWhence(), PrePost, GenerateForType(&FunctionType->GetReturnType())).As<Node>(), NullWhence(), Clause::EForm::NoSemicolonOrNewline) });
        }
        case ETypeKind::Array:
        {
            TNodeRef<PrePostCall> ArrayTypeFormer = TNodeRef<PrePostCall>::New(NullWhence());
            ArrayTypeFormer->AppendChild(TNodeRef<Clause>::New((uint8_t)PrePostCall::Op::FailCall, NullWhence(), Clause::EForm::NoSemicolonOrNewline));
            ArrayTypeFormer->AppendChild(GenerateForType(Type.AsChecked<CArrayType>().GetElementType()));
            return ArrayTypeFormer;
        }
        case ETypeKind::Generator:
        {
            const CGeneratorType& GeneratorType = Type.AsChecked<CGeneratorType>();
            return GenerateForGeneratorType(GeneratorType.GetElementType());
        }
        case ETypeKind::Map:
        {
            const CMapType& MapType = Type.AsChecked<CMapType>();
            if (MapType.IsWeak())
            {
                return GenerateForWeakMapType(MapType.GetKeyType(), MapType.GetValueType());
            }
            TNodeRef<PrePostCall> MapTypeFormer = TNodeRef<PrePostCall>::New(NullWhence());
            TNodeRef<Clause> KeyTypeClause = TNodeRef<Clause>::New(GenerateForType(MapType.GetKeyType()), NullWhence(), Clause::EForm::NoSemicolonOrNewline);
            KeyTypeClause->SetTag(PrePostCall::FailCall);
            MapTypeFormer->AppendChild(Move(KeyTypeClause));
            MapTypeFormer->AppendChild(GenerateForType(MapType.GetValueType()));
            return MapTypeFormer;
        }
        case ETypeKind::Pointer:
            ULANG_ERRORF("Pointers must be handled at the type spec level.");
            break;
        case ETypeKind::Variable:
        {
            return GenerateDefinitionIdentifier(*Type.AsChecked<CTypeVariable>().Definition());
        }

        case ETypeKind::Unknown:
        case ETypeKind::Module:
        case ETypeKind::Reference:
        case ETypeKind::Named:
        case ETypeKind::Object:
        case ETypeKind::Persistable:
        default:
            ULANG_ERRORF("Digest generation for %s '%s' is unimplemented.", TypeKindAsCString(Type.GetKind()), Type.AsCode().AsCString());
        };

        return GenerateUseOfIntrinsic("<unknown>");
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> GenerateForType(const CTypeBase* Type) const
    {
        // If the type is a usable type alias, generate a use of that type alias.
        if (const CAliasType* AliasType = Type->AsAliasType())
        {
            if (IsUsable(AliasType->GetDefinition()))
            {
                return GenerateUseOfDefinition(AliasType->GetDefinition());
            }
        }

        return GenerateForType(Type->GetNormalType());
    }

    void GenerateForEffectAttributes(const SEffectSet Effects, const SEffectSet DefaultEffects, bool bClosed, VerseLegacy::Verse::Vst::Node& CallAttributable) const
    {
        using namespace VerseLegacy::Verse::Vst;

        if (TOptional<TArray<const CClass*>> EffectClasses = _Program.ConvertEffectSetToEffectClasses(Effects, DefaultEffects))
        {
            for (const CClass* EffectClass : EffectClasses.GetValue())
            {
                CallAttributable.AppendAux(TNodeRef<Clause>::New(GenerateUseOfDefinition(*EffectClass->Definition()).As<Node>(), NullWhence(), Clause::EForm::IsAppendAttributeHolder));
            }
        }
        if (bClosed)
        {
            CallAttributable.AppendAux(TNodeRef<Clause>::New(GenerateUseOfDefinition(*_Program._closedClass->Definition()).As<Node>(), NullWhence(), Clause::EForm::IsAppendAttributeHolder));
        }
    }

    bool IsFilteredOutAttributeClass(const CClass& AttributeClass) const
    {
        // NOTE: (yiliang.siew) Filtered digests filter out attributes that aren't visible to the current scope
        if (!_bFiltered || AttributeClass.IsBuiltIn())
        {
            return false;
        }

        return !IsAccessibleFromFilterScope(AttributeClass);
    }

    TArray<CUTF8String> ReformatDocCommentAsComments(const CUTF8String& TextValue) const
    {
        TArray<CUTF8String> Result;
        Result.Reserve(8);    // Completely arbitrary choice of how many comments we predict to have as multiline at a time.
        const CUTF8StringView TextView = TextValue.ToStringView();
        const UTF8Char* const ViewEnd = TextView._End;
        const UTF8Char* CommentStart = TextView._Begin;

        // Skip the leading newline that is often found in multiline doc strings.
        if (*CommentStart == '\n')
        {
            ++CommentStart;
        }

        for (const UTF8Char* Ptr = CommentStart; Ptr != ViewEnd; ++Ptr)
        {
            if (*Ptr == '\n')
            {
                const CUTF8StringView CurrentCommentView = CUTF8StringView(CommentStart, Ptr);
                Result.Add(CUTF8String("# %s", CUTF8String(CurrentCommentView).AsCString()));
                CommentStart = Ptr + 1; // Next comment starts after the new line character
            }
        }

        // If the comment doesn't have any newlines at all, or doesn't end in a newline.
        if (CommentStart != ViewEnd)
        {
            const CUTF8StringView CurrentCommentView = CUTF8StringView(CommentStart, ViewEnd);
            Result.Add(CUTF8String("# %s", CUTF8String(CurrentCommentView).AsCString()));
        }
        return Result;
    }

    template<typename Func>
    void GenerateForScopedAttribute(const CScopedAccessLevelDefinition& AccessLevelDefinition, const Func& SelectAttributable) const
    {
        using namespace VerseLegacy::Verse::Vst;
            
        // Determine which attributable to put the attribute on
        VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> Attributable = SelectAttributable(&AccessLevelDefinition);
        TNodeRef<Macro> newScopedMacro = GenerateForScopedMacro(AccessLevelDefinition);

        // attribute nodes must be wrapped in a Clause node (elsewhere used to preserve source comments)
        TNodeRef<Clause> WrapperClause = TNodeRef<Clause>::New(newScopedMacro.As<Node>(), NullWhence(), Clause::EForm::IsAppendAttributeHolder);
        Attributable->AppendAux(WrapperClause);
    }

    const CClass* GetClassForExpression(TSPtr<CExpressionBase> Expression) const
    {
        const CNormalType& ExpressionResultType = Expression->GetResultType(_Program)->GetNormalType();
        if (const CClass* Class = ExpressionResultType.AsNullable<CClass>())
        {
            return Class;
        }
        if (const CTypeType* TypeType = ExpressionResultType.AsNullable<CTypeType>())
        {
            return TypeType->PositiveType()->GetNormalType().AsNullable<CClass>();
        }
        return nullptr;
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> GenerateForExpression(TSPtr<CExpressionBase> ExprValue) const
    {
        using namespace VerseLegacy::Verse::Vst;

        TGuardValue<const CAstNode*> GlitchAstGuard(_CurrentGlitchAst, ExprValue);

        VerseLegacy::Verse::Vst::TNodePtr<VerseLegacy::Verse::Vst::Node> ResultValue;
        const CTypeBase* TypeBase = ExprValue->GetResultType(_Program);

        switch (ExprValue->GetNodeType())
        {

        case EAstNodeType::Invoke_ArchetypeInstantiation:
        {
            // Archetypes look like:              @TypeName{ arg0 := value0, arg1 := value1 ... }
            // The VST looks like this:
            // Clause:                            @TypeName { A := 0 } breaks down into
            //     Macro:
            //         [0]Identifier:             TypeName
            //         [1]Clause:
            //             [0]Definition:         arg0 := value0
            //                 [0]Identifier:     arg0
            //                 [1]Clause:
            //                     [0]TYPE:       value0
            //             [1]Definition:         arg1 := value1
            //                 [0]Identifier:     arg1
            //                 [1]Clause:
            //                     [0]TYPE:       value1

            TSPtr<CExprArchetypeInstantiation> ArchInstValue = ExprValue.As<CExprArchetypeInstantiation>();

            const CClass* AttributeClass = GetClassForExpression(ExprValue);

            CUTF8String AttributeName;

            // special case for parametric types
            TNodePtr<Node> AttribMacro;
            if (ArchInstValue->_ClassAst->GetNodeType() == EAstNodeType::Invoke_Invocation)
            {
                TSPtr<CExprInvocation> ExprInvoke = ArchInstValue->_ClassAst.As<CExprInvocation>();
                const CFunctionType* FuncType = ExprInvoke->GetResolvedCalleeType();
                if (const CTypeType* ReturnTypeType = FuncType->GetReturnType().GetNormalType().AsNullable<CTypeType>())
                {
                    AttribMacro = GenerateForType(ReturnTypeType->PositiveType());
                }
                else
                {
                    _Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrDigest_Unimplemented, uLang::CUTF8String("Unsupported instance of type '%s' in attribute.", FuncType->GetReturnType().GetNormalType().AsCode().AsCString())),
                        _CurrentGlitchAst);
                }
            }
            else
            {
                AttribMacro = GenerateForType(AttributeClass);
            }

            bool bIsEditableAttribute = !!_Program._editable.Get() && AttributeClass->IsSubtypeOf(*_Program._editable.Get());

            TNodeRef<Clause> ValueClause = TNodeRef<Clause>::New(NullWhence(), Clause::EForm::Synthetic, Clause::EPunctuation::Braces);

            // iterate each argument clause and append
            for (const TSRef<VerseLegacy::CExpressionBase>& AttribArg : ArchInstValue->Arguments())
            {
                TNodePtr<Identifier> ArgIdent;
                TNodePtr<Clause> ArgValueClause;
                if (AttribArg->GetNodeType() == EAstNodeType::Definition)
                {
                    TSRef<CExprDefinition> AttribArgDef = AttribArg.As<CExprDefinition>();

                    { // IDENT
                        TSPtr<CExprIdentifierData> AttribArgIdentData = AttribArgDef->Element().As<CExprIdentifierData>();
                        const CUTF8StringView ArgName = AttribArgIdentData->GetName().AsStringView();
                        if (bIsEditableAttribute && (ArgName == "ToolTip" || ArgName == "Categories"))
                        {
                            // We exclude "ToolTip" and "Categories" from the digest so we don't have to write the logic to
                            // ensure that the message is also part of the digest. In the future, if we ever
                            // find a need to include those, we can write that logic.
                            continue;
                        }
                        if (_bFiltered && !AttributeClass->IsBuiltIn() && !IsAccessibleFromFilterScope(AttribArgIdentData->_DataDefinition))
                        {
                            // The field is stripped from this digest, so naming it would make the digest fail to compile
                            continue;
                        }
                        ArgIdent = TNodePtr<Identifier>::New(AttribArgIdentData->GetName().AsStringView(), NullWhence());
                    }

                    { // Value
                        TSPtr<CExprInvokeType> AttribArgValue = AttribArgDef->Value().As<CExprInvokeType>();
                        TNodePtr<Node> ArgValue = GenerateForExpression(AttribArgValue->_Argument);

                        ArgValueClause = TNodePtr<Clause>::New(NullWhence(), Clause::EForm::NoSemicolonOrNewline, Clause::EPunctuation::Unknown);
                        ArgValueClause->AppendChild(ArgValue.AsRef());
                    }
                }

                TNodeRef<Definition> Arg = TNodeRef<Definition>::New(NullWhence(), ArgIdent.AsRef(), ArgValueClause.AsRef());
                ValueClause->AppendChild(Arg);
            }

            TArray<TNodeRef<Clause>> ValueClauses = { ValueClause };

            ResultValue = TNodeRef<Macro>::New(NullWhence(), AttribMacro.AsRef(), TArray<TNodeRef<Clause>>(ValueClauses));
        }
        break;

        case EAstNodeType::Literal_Logic:
        {
            TSPtr<CExprLogic> LogicValue = ExprValue.As<CExprLogic>();
            ResultValue = GenerateUseOfIntrinsic(LogicValue->_Value ? "true" : "false");
        }
        break;

        case EAstNodeType::Literal_Number:
        {
            TSPtr<CExprNumber> Number = ExprValue.As<CExprNumber>();
            if (Number->IsFloat())
            {
                CUTF8String FloatStr = uLang::CUTF8String("%lf", Number->GetFloatValue());
                ResultValue = TNodeRef<FloatLiteral>::New(FloatStr, FloatLiteral::EFormat::F64, NullWhence()).As<Node>();
            }
            else
            {
                CUTF8String IntStr = uLang::CUTF8String("%ld", Number->GetIntValue());
                ResultValue = TNodeRef<IntLiteral>::New(IntStr, NullWhence());
            }
        }
        break;

        case EAstNodeType::Literal_Char:
        {
            TSPtr<CExprChar> CharValue = ExprValue.As<CExprChar>();
            switch (CharValue->_Type)
            {
            case CExprChar::EType::UTF8CodeUnit:
            {
                const bool bIsPrintableASCII = CharValue->_CodePoint >= 32 && CharValue->_CodePoint <= 126;
                ResultValue = TNodeRef<CharLiteral>::New(bIsPrintableASCII ? CharLiteral::EFormat::ASCII : CharLiteral::EFormat::UTF8CodeUnit, CharValue->_CodePoint, NullWhence()).As<Node>();
                break;
            }
            case CExprChar::EType::UnicodeCodePoint:
                ResultValue = TNodeRef<CharLiteral>::New(CharLiteral::EFormat::UnicodeScalarCode, CharValue->_CodePoint, NullWhence()).As<Node>();
                break;
            default:
                _Diagnostics->AppendGlitch(
                    SGlitchResult(EDiagnostic::ErrDigest_Unimplemented, uLang::CUTF8String("Unknown character format type.")),
                    _CurrentGlitchAst);
                break;
            }
        }
        break;

        case EAstNodeType::Literal_String:
        {
            TSPtr<CExprString> StringValue = ExprValue.As<CExprString>();
            ResultValue = TNodeRef<StringLiteral>::New(NullWhence(), StringValue->_String).As<Node>();
        }
        break;

        case EAstNodeType::Literal_Path:
        {
            TSPtr<CExprPath> PathValue = ExprValue.As<CExprPath>();
            ResultValue = TNodeRef<PathLiteral>::New(PathValue->_Path, NullWhence()).As<Node>();
        }
        break;

        case EAstNodeType::Literal_Enum:
        {
            TSPtr<CExprEnumLiteral> EnumValue = ExprValue.As<CExprEnumLiteral>();
            ResultValue = GenerateUseOfDefinition(*EnumValue->_Enumerator).As<Node>();
        }
        break;

        case EAstNodeType::Literal_Type:
        {
            TSPtr<CExprType> TypeValue = ExprValue.As<CExprType>();
            ResultValue = GenerateForType(TypeBase);
        }
        break;

        case EAstNodeType::Identifier_Class:
        {
            TSPtr<CExprIdentifierClass> ClassIdent = ExprValue.As<CExprIdentifierClass>();
            ResultValue = GenerateUseOfDefinition(*ClassIdent->GetClass(_Program)->Definition()).As<Node>();
        }
        break;
        case EAstNodeType::Identifier_Data:
        {
            TSPtr<CExprIdentifierData> DataIdent = ExprValue.As<CExprIdentifierData>();
            ResultValue = GenerateUseOfDefinition(DataIdent->_DataDefinition).As<Node>();
        }
        break;
        case EAstNodeType::Identifier_Function:
        {
            TSPtr<CExprIdentifierFunction> FunctionIdent = ExprValue.As<CExprIdentifierFunction>();
            ResultValue = GenerateUseOfDefinition(FunctionIdent->_Function).As<Node>();
        }
        break;

        case EAstNodeType::Invoke_MakeOption:
        {
            TSPtr<CExprMakeOption> MakeOptionExpr = ExprValue.As<CExprMakeOption>();
            if (TSPtr<CExpressionBase> SubExpr = MakeOptionExpr->Operand())
            {
                TNodePtr<Clause> OptionElementClause = TNodePtr<Clause>::New(NullWhence(), Clause::EForm::NoSemicolonOrNewline, Clause::EPunctuation::Braces);

                OptionElementClause->AppendChild(GenerateForExpression(SubExpr));

                TArray<TNodeRef<Clause>> MacroClauseArray;
                MacroClauseArray.Add(OptionElementClause.AsRef());

                ResultValue = TNodeRef<Macro>::New(NullWhence(),
                    GenerateUseOfIntrinsic("option"),
                    MacroClauseArray
                ).As<Node>();
            }
            else
            {
                // unset option
                ResultValue = GenerateUseOfIntrinsic("false");
            }
        }
        break;

        case EAstNodeType::Invoke_MakeUnion:
        case EAstNodeType::Invoke_UnionPayload:
        case EAstNodeType::Invoke_UnionTag:
            break;

        case EAstNodeType::Invoke_MakeArray:
        {
            const CArrayType& ArrayNormalType = TypeBase->GetNormalType().AsChecked<CArrayType>();
            TSPtr<CExprMakeArray> MakeArrayExpr = ExprValue.As<CExprMakeArray>();
            // NOTE: (yiliang.siew) supports both `a:string = "MyString"` and `a:string = array{'m', 's'}`
            bool bIsCharString = &ArrayNormalType.GetElementType()->GetNormalType() == &_Program._char8Type;
            CUTF8StringBuilder CharString;
            if (bIsCharString)
            {
                for (const TSRef<CExpressionBase>& SubExpr : MakeArrayExpr->GetSubExprs())
                {
                    if (SubExpr->GetNodeType() != EAstNodeType::Literal_Char
                        || static_cast<const CExprChar&>(*SubExpr)._Type != CExprChar::EType::UTF8CodeUnit)
                    {
                        bIsCharString = false;
                        break;
                    }
                    CharString.Append(static_cast<UTF8Char>(static_cast<const CExprChar&>(*SubExpr)._CodePoint));
                }
            }
            if (bIsCharString)
            {
                ResultValue = TNodeRef<StringLiteral>::New(NullWhence(), CharString.MoveToString()).As<Node>();
            }
            else
            {
                TNodeRef<Clause> ArrayElementClause = TNodeRef<Clause>::New(NullWhence(), Clause::EForm::NoSemicolonOrNewline, Clause::EPunctuation::Braces);

                for (TSPtr<CExpressionBase> SubExpr : MakeArrayExpr->GetSubExprs())
                {
                    ArrayElementClause->AppendChild(GenerateForExpression(SubExpr));
                }

                TArray<TNodeRef<Clause>> MacroClauseArray;
                MacroClauseArray.Add(ArrayElementClause);

                ResultValue = TNodeRef<Macro>::New(NullWhence(),
                    GenerateUseOfIntrinsic("array"),
                    MacroClauseArray
                ).As<Node>();
            }
        }
        break;

        // Currently Unsupported
        case EAstNodeType::Error_:
        case EAstNodeType::Placeholder_:
        case EAstNodeType::Noop_:
        case EAstNodeType::External:
        case EAstNodeType::PathPlusSymbol:
        case EAstNodeType::Literal_Function:
        case EAstNodeType::Identifier_Unresolved:
        case EAstNodeType::Identifier_Module:
        case EAstNodeType::Identifier_ModuleAlias:
        case EAstNodeType::Identifier_Enum:
        case EAstNodeType::Identifier_TypeAlias:
        case EAstNodeType::Identifier_TypeVariable:
        case EAstNodeType::Identifier_OverloadedFunction:
        case EAstNodeType::Identifier_Self:
        case EAstNodeType::Identifier_Local:
        case EAstNodeType::Identifier_BuiltInMacro:
        case EAstNodeType::Definition:
        case EAstNodeType::MacroCall:
        case EAstNodeType::Invoke_Invocation:
        case EAstNodeType::Invoke_UnaryArithmetic:
        case EAstNodeType::Invoke_BinaryArithmetic:
        case EAstNodeType::Invoke_ShortCircuitAnd:
        case EAstNodeType::Invoke_ShortCircuitOr:
        case EAstNodeType::Invoke_LogicalNot:
        case EAstNodeType::Invoke_Comparison:
        case EAstNodeType::Invoke_QueryValue:
        case EAstNodeType::Invoke_TupleElement:
        case EAstNodeType::Invoke_MakeMap:
        case EAstNodeType::Invoke_MakeTuple:
        case EAstNodeType::Invoke_MakeRange:
        case EAstNodeType::Invoke_Type:
        case EAstNodeType::Invoke_PointerToReference:
        case EAstNodeType::Invoke_Set:
        case EAstNodeType::Invoke_NewPointer:
        case EAstNodeType::Invoke_ReferenceToValue:
        case EAstNodeType::Assignment:
        case EAstNodeType::Invoke_TypeTypeFormer:
        case EAstNodeType::Invoke_ArrayFormer:
        case EAstNodeType::Invoke_GeneratorFormer:
        case EAstNodeType::Invoke_MapFormer:
        case EAstNodeType::Invoke_OptionFormer:
        case EAstNodeType::Invoke_Subtype:
        case EAstNodeType::Invoke_TupleType:
        case EAstNodeType::Invoke_Arrow:
        case EAstNodeType::Flow_CodeBlock:
        case EAstNodeType::Flow_Let:
        case EAstNodeType::Flow_Defer:
        case EAstNodeType::Flow_If:
        case EAstNodeType::Flow_First:
        case EAstNodeType::Flow_Iteration:
        case EAstNodeType::Flow_Loop:
        case EAstNodeType::Flow_Break:
        case EAstNodeType::Flow_Return:
        case EAstNodeType::Flow_ProfileBlock:
        case EAstNodeType::Ir_AllOne:
        case EAstNodeType::Ir_For:
        case EAstNodeType::Ir_IteratedBody:
        case EAstNodeType::Ir_ArrayAdd:
        case EAstNodeType::Ir_MapAdd:
        case EAstNodeType::Ir_ArrayUnsafeCall:
        case EAstNodeType::Ir_ConvertToDynamic:
        case EAstNodeType::Ir_ConvertFromDynamic:
        case EAstNodeType::Ir_DataOfDynamic:
        case EAstNodeType::Concurrent_Sync:
        case EAstNodeType::Concurrent_Rush:
        case EAstNodeType::Concurrent_Race:
        case EAstNodeType::Concurrent_SyncIterated:
        case EAstNodeType::Concurrent_RushIterated:
        case EAstNodeType::Concurrent_RaceIterated:
        case EAstNodeType::Concurrent_Branch:
        case EAstNodeType::Concurrent_Spawn:
        case EAstNodeType::Concurrent_Await:
        case EAstNodeType::Concurrent_Batch:
        case EAstNodeType::Concurrent_Upon:
        case EAstNodeType::Concurrent_When:
        case EAstNodeType::Definition_Module:
        case EAstNodeType::Definition_Enum:
        case EAstNodeType::Definition_Class:
        case EAstNodeType::Definition_Data:
        case EAstNodeType::Definition_IterationPair:
        case EAstNodeType::Definition_Function:
        case EAstNodeType::Definition_TypeAlias:
        case EAstNodeType::Definition_Using:
        case EAstNodeType::Definition_Import:
        case EAstNodeType::Definition_Where:
        case EAstNodeType::Definition_Var:
        case EAstNodeType::Definition_Live:
        case EAstNodeType::Definition_ScopedAccessLevel:
        case EAstNodeType::Invoke_MakeNamed:
        case EAstNodeType::Context_Project:
        case EAstNodeType::Context_CompilationUnit:
        case EAstNodeType::Context_Package:
        case EAstNodeType::Context_Snippet:
        case EAstNodeType::Literal_UnionVariant:
        case EAstNodeType::Identifier_Union:
        case EAstNodeType::Definition_Union:
        case EAstNodeType::Definition_UnionVariant:
        default:
            _Diagnostics->AppendGlitch(
                SGlitchResult(EDiagnostic::ErrDigest_Unimplemented, uLang::CUTF8String("Unsupported expression type in digest generation.")),
                _CurrentGlitchAst);
            break;
        }

        return ResultValue.AsRef();
    }

    // Return the necessary IsPrependAttributeHolder or IsAppendAttributeHolder form for the specified attribute class
    // @todo: SOL-9981: This code should be formalized in the attribute class so that we don't need this special case code
    VerseLegacy::Verse::Vst::Clause::EForm GetAttributeClauseForm(const CClass& AttributeClass) const
    {
        const CAttributable& AttributeClassAttributes = AttributeClass.GetAttributes();

        const bool bIsAttribute = AttributeClassAttributes.HasAttributeClass(_Program._attributeScopeAttribute, _Program);
        const bool bIsSpecifier = AttributeClassAttributes.HasAttributeClass(_Program._attributeScopeSpecifier, _Program);
        if (bIsAttribute)
        {
            ULANG_ASSERTF(!bIsSpecifier, "Attribute class `%s` cannot be defined for both @attribute and <specifier> scopes.", AttributeClass.AsNameCString());
            return VerseLegacy::Verse::Vst::Clause::EForm::IsPrependAttributeHolder;
        }

        // @todo: include this?
        //ULANG_ASSERTF(bIsSpecifier, "Attribute class `%s` must be defined as either @attribute or <specifier>.", AttributeClass.AsNameCString());
        return VerseLegacy::Verse::Vst::Clause::EForm::IsAppendAttributeHolder;
    }

    template<typename Func>
    void GenerateForAttributeArchetype(TSPtr<VerseLegacy::CExprArchetypeInstantiation> AttributeExpr, const CClass* AttributeClass, const Func& SelectAttributable) const
    {
        using namespace VerseLegacy::Verse::Vst;

        // Determine which attributable to put the attribute on
        VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> Attributable = SelectAttributable(AttributeClass);

        if (IsFilteredOutAttributeClass(*AttributeClass))
        {
            // NOTE: (yiliang.siew) Filter out attributes that are inaccessible from the filter scope.
            return;
        }

        DeclareDependencyOnScope(*AttributeClass);

        TNodeRef<Node> MacroInst = GenerateForExpression(AttributeExpr);
        // Mirror GenerateForAttributeGeneric so that only prefix attributes on a definition (not post fix <specifiers>) get a newline.
        if (Attributable->IsA<Definition>() || Attributable->IsA<TypeSpec>())
        {
            MacroInst->SetNewLineAfter(true);
        }

        // attribute nodes must be wrapped in a Clause node (elsewhere used to preserve source comments)
        TNodeRef<Clause> WrapperClause = TNodeRef<Clause>::New(MacroInst.As<Node>(), NullWhence(), GetAttributeClauseForm(*AttributeClass));
        Attributable->AppendAux(WrapperClause);
    }

    template<typename Func>
    void GenerateForAttributeGeneric(const CClass* AttributeClass, const uLang::TOptional<CUTF8String>& TextValue, const Func& SelectAttributable) const
    {
        using namespace VerseLegacy::Verse::Vst;

        // Determine which attributable to put the attribute on
        VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> Attributable = SelectAttributable(AttributeClass);
        if (_bFiltered && AttributeClass == _Program._doc_attribute.Get() && TextValue.IsSet())
        {
            // Replace doc comments with line comments in the filtered digest, regardless of whether it includes epic_internal definitions.
            for (const CUTF8String& CommentString : ReformatDocCommentAsComments(TextValue.GetValue()))
            {
                VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Comment> NewComment = VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Comment>::New(VerseLegacy::Verse::Vst::Comment::EType::line, CommentString, NullWhence());
                NewComment->SetNumNewLinesAfter(1);
                // NOTE: (yiliang.siew) If the identifier that has this attribute has a qualifier, we need to add
                // this to the correct specific comment storage, or else the pretty printer will make the wrong assumptions
                // about how to print the comments during roundtripping.
                if (VerseLegacy::Verse::Vst::Identifier* MaybeIdentifier = Attributable->AsNullable<VerseLegacy::Verse::Vst::Identifier>(); MaybeIdentifier && MaybeIdentifier->IsQualified())
                {
                    MaybeIdentifier->_QualifierPreComments.Add(NewComment);
                }
                else
                {
                    Attributable->AppendPrefixComment(NewComment);
                }
            }
            return;
        }
        else if (IsFilteredOutAttributeClass(*AttributeClass))
        {
            // NOTE: (yiliang.siew) Filter out attributes that are inaccessible from the filter scope.
            return;
        }
        else if (AttributeClass == _Program._getterClass || AttributeClass == _Program._setterClass || AttributeClass == _Program._removerClass)
        {
            // getters/setters/removers are special; we don't want them to appear in any digests, regardless
            // of access level
            return;
        }

        const CDefinition* AttributeDefinition = AttributeClass->Definition();

        DeclareDependencyOnScope(*AttributeClass);

        // SOL-972 & SOL-2577: Some attributes are implemented as a function and a class, and they can't have the same name.
        // The function has the same name as the attribute, and is what we need here.
        // The class has "_attribute" appended, and is what we have.
        // This is not done for all attributes, hence the if-statement.
        if (AttributeDefinition->AsNameStringView().EndsWith("_attribute"))
        {
            CUTF8StringView ConstructorName = AttributeDefinition->AsNameStringView().SubViewTrimEnd(static_cast<int32_t>(strlen("_attribute")));
            const CSymbol ConstructorSymbol = _Program.GetSymbols()->AddChecked(ConstructorName);
            if (const CFunction* AttributeConstructor = AttributeDefinition->_EnclosingScope.GetLogicalScope().FindFirstDefinitionOfKind<CFunction>(ConstructorSymbol))
            {
                AttributeDefinition = AttributeConstructor;
            }
        }

        if (TextValue.IsSet())
        {
            TNodeRef<StringLiteral> Value = TNodeRef<StringLiteral>::New(NullWhence(), TextValue.GetValue());
            TNodeRef<Clause> ValueClause = TNodeRef<Clause>::New(Value.As<Node>(), NullWhence(), Clause::EForm::Synthetic);
            TNodeRef<Identifier> Name = GenerateUseOfDefinition(*AttributeDefinition);
            Name->SetTag(PrePostCall::Op::Expression);
            ValueClause->SetTag(PrePostCall::Op::SureCall);
            TNodeRef<PrePostCall> Call = TNodeRef<PrePostCall>::New(NullWhence());
            Call->AppendChild(Name);
            Call->AppendChild(ValueClause);
            // For digest purposes, we force newlines after prefix attributes on the definition itself so that it looks neater.
            if (Attributable->IsA<Definition>() || Attributable->IsA<TypeSpec>())
            {
                Call->SetNewLineAfter(true);
            }
            // attribute nodes must be wrapped in a Clause node (elsewhere used to preserve source comments)
            TNodeRef<Clause> WrapperClause = TNodeRef<Clause>::New(Call.As<Node>(), NullWhence(), GetAttributeClauseForm(*AttributeClass));
            Attributable->AppendAux(WrapperClause);
        }
        else
        {
            // attribute nodes must be wrapped in a Clause node (elsewhere used to preserve source comments)
            TNodeRef<Identifier> AttributeIdentifier = GenerateUseOfDefinition(*AttributeDefinition);
            // NOTE: (yiliang.siew) We do this so that `<epic_internal>` and other attributes that are suffixed to the identifier
            // do not get newlines after them, only the prefix attributes on the definition itself.
            if (Attributable->IsA<Definition>() || Attributable->IsA<TypeSpec>())
            {
                AttributeIdentifier->SetNewLineAfter(true);
            }
            TNodeRef<Clause> WrapperClause = TNodeRef<Clause>::New(AttributeIdentifier.As<Node>(), NullWhence(), GetAttributeClauseForm(*AttributeClass));
            Attributable->AppendAux(WrapperClause);
        }
    }

    template<typename Func>
    void GenerateForAttributesGeneric(const TArray<SAttribute>& Attributes, const TOptional<SAccessLevel>& AccessLevel, const Func& SelectAttributable) const
    {
        for (const SAttribute& Attribute : Attributes)
        {
            // Determine the attribute class
            const CClass* AttributeClass = GetClassForExpression(Attribute._Expression);

            if (ULANG_ENSUREF(AttributeClass, "Unrecognized attribute type."))
            {
                const bool bIsAccessLevelAttribute = 
                       AttributeClass == _Program._publicClass
                    || AttributeClass == _Program._internalClass
                    || AttributeClass == _Program._protectedClass
                    || AttributeClass == _Program._privateClass
                    || AttributeClass == _Program._epicInternalClass;

                if (SemanticTypeUtils::IsScopedAccessSpecifier(*AttributeClass))
                {
                    GenerateForScopedAttribute(*static_cast<const CScopedAccessLevelDefinition*>(AttributeClass), SelectAttributable);
                }
                else if (!bIsAccessLevelAttribute)
                {
                    if (Attribute._Expression->GetNodeType() == EAstNodeType::Invoke_ArchetypeInstantiation)
                    {
                        GenerateForAttributeArchetype(Attribute._Expression.As<CExprArchetypeInstantiation>(), AttributeClass, SelectAttributable);
                    }
                    else
                    {
                        const uLang::TOptional<CUTF8String> TextValue = CAttributable::GetAttributeTextValue(Attributes, AttributeClass, _Program);
                        GenerateForAttributeGeneric(AttributeClass, TextValue, SelectAttributable);
                    }
                }
            }
        }

        if (AccessLevel.IsSet())
        {
            switch(AccessLevel.GetValue()._Kind)
            {
            case SAccessLevel::EKind::Public: GenerateForAttributeGeneric(_Program._publicClass, {}, SelectAttributable); break;
            case SAccessLevel::EKind::Internal: GenerateForAttributeGeneric(_Program._internalClass, {}, SelectAttributable); break;
            case SAccessLevel::EKind::Protected: GenerateForAttributeGeneric(_Program._protectedClass, {}, SelectAttributable); break;
            case SAccessLevel::EKind::Private: GenerateForAttributeGeneric(_Program._privateClass, {}, SelectAttributable); break;
            case SAccessLevel::EKind::Scoped: /* handled above */ break;
            case SAccessLevel::EKind::EpicInternal: GenerateForAttributeGeneric(_Program._epicInternalClass, {}, SelectAttributable); break;
            default: ULANG_UNREACHABLE();
            }
        }
    }

    void GenerateForAttributes(const CAttributable& Attributes, const TOptional<SAccessLevel>& AccessLevel, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Attributable) const
    {
        GenerateForAttributesGeneric(Attributes._Attributes, AccessLevel, [&Attributable] (const CClass*) { return Attributable; });
    }

    void GenerateForAttributes(const TArray<SAttribute>& Attributes, const CDefinition& Definition, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Identifier>& NameAttributable, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& DefAttributable) const
    {
        GenerateForAttributesGeneric(
            Attributes,
            Definition.SelfAccessLevel(),
            [this, &NameAttributable, &DefAttributable] (const CClass* AttributeClass)
            {
                VerseLegacy::Verse::Vst::TNodePtr<VerseLegacy::Verse::Vst::Node> Attributable;
                if (AttributeClass->GetAttributes().HasAttributeClass(_Program._attributeScopeName, _Program))
                {
                    Attributable = NameAttributable;
                }
                else
                {
                    Attributable = DefAttributable;
                }
                return Attributable.AsRef();
            });
    }

    void GenerateForAttributes(const CDefinition& Definition, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Identifier>& NameAttributable, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& DefAttributable) const
    {
        GenerateForAttributes(Definition.GetAttributes()._Attributes, Definition, NameAttributable, DefAttributable);
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Macro> GenerateExternalMacro() const
    {
        using namespace VerseLegacy::Verse::Vst;
        return TNodeRef<Macro>::New(
            NullWhence(),
            GenerateUseOfIntrinsic("external"),
            ClauseArray{TNodeRef<Clause>::New(NullWhence(), Clause::EForm::NoSemicolonOrNewline)});
    }

    bool IsAccessibleFromFilterScope(const CDefinition& Definition) const
    {
        ULANG_ASSERTF(_bFiltered, "Accessibility can only be checked against a filter scope when generating a filtered digest.");

        if (Definition._EnclosingScope.GetKind() == CScope::EKind::Function)
        {
            return IsAccessibleFromFilterScope(static_cast<const CFunction&>(Definition._EnclosingScope));
        }

        const CAstPackage* DefinitionPackage = Definition._EnclosingScope.GetPackage();
        if (DefinitionPackage
            && DefinitionPackage->_VerseScope == EVerseScope::InternalAPI
            && !FilterScopeCanAccessEpicInternal())
        {
            return false;
        }

        const CDefinition& AccessibilityRoot = Definition.GetDefinitionAccessibilityRoot();
        if (AccessibilityRoot.DerivedAccessLevel()._Kind == SAccessLevel::EKind::Protected)
        {
            const CDefinition* EnclosingDefinition = AccessibilityRoot.GetEnclosingDefinition();
            return !EnclosingDefinition || IsAccessibleFromFilterScope(*EnclosingDefinition);
        }

        return _FilterScope ? Definition.IsAccessibleFrom(*_FilterScope) : IsAccessibleFromBlankScope(Definition);
    }

    bool IsAccessibleFromBlankScope(const CDefinition& Definition) const
    {
        const CDefinition& AccessibilityRoot = Definition.GetDefinitionAccessibilityRoot();
        if (AccessibilityRoot.DerivedAccessLevel()._Kind != SAccessLevel::EKind::Public)
        {
            return false;
        }
        const CDefinition* EnclosingDefinition = AccessibilityRoot.GetEnclosingDefinition();
        return !EnclosingDefinition || IsAccessibleFromBlankScope(*EnclosingDefinition);
    }

    bool FilterScopeCanAccessEpicInternal() const
    {
        return _FilterScope && _FilterScope->CanAccessEpicInternal();
    }

    bool IsUsable(const CDefinition& Definition) const
    {
        if (!_bFiltered)
        {
            return true;
        }

        // Don't cull inheriting from definitions in the intrinsically defined built-in snippet (e.g. attribute).
        return Definition.IsBuiltIn() || IsAccessibleFromFilterScope(Definition);
    }

    // For a given single interface, find the set of nearest ancestors that are all public
    TArray<const CClass*> PublifySuperInterface(const CClass* Interface) const
    {
        // Is it public?
        if (IsUsable(*Interface))
        {
            // Yes, return as-is
            return {Interface};
        }

        // No, find public super interfaces
        TArray<const CClass*> Result;
        for (const CClass* SuperInterface : Interface->_SuperInterfaces)
        {
            TArray<const CClass*> PublicSuperInterfaces = PublifySuperInterface(SuperInterface);
            for (const CClass* PublicSuperInterface : PublicSuperInterfaces)
            {
                Result.Add(PublicSuperInterface);
            }
        }

        return Result;
    }

    // For a given set of interfaces, find the set of nearest ancestors that are all public
    TArray<const CClass*> PublifySuperInterfaces(const TArray<CClass*>& Interfaces) const
    {
        TArray<const CClass*> Result;
        for (const CClass* Interface : Interfaces)
        {
            TArray<const CClass*> PublicSuperInterfaces = PublifySuperInterface(Interface);
            for (const CClass* PublicSuperInterface : PublicSuperInterfaces)
            {
                Result.Add(PublicSuperInterface);
            }
        }

        return Result;
    }

    TArray<const CNominalType*> PublifyType(const CTypeBase* TypeToPublify, TArray<const CClass*>& VisitedPublicSuperInterfaces) const
    {
        const CClass* Class = TypeToPublify->GetNormalType().AsNullable<CClass>();
        if (!Class)
        {
            return {};
        }

        if (IsUsable(*Class))
        {
            // For interfaces, deduplicate via VisitedPublicSuperInterfaces.
            if (Class->IsInterface())
            {
                int32_t NumVisitedSuperInterfaces = VisitedPublicSuperInterfaces.Num();
                if (VisitedPublicSuperInterfaces.AddUnique(Class) != NumVisitedSuperInterfaces)
                {
                    return {};
                }
            }
            return { Class };
        }

        TArray<const CNominalType*> Publified;

        // Recurse into superclass (null for interfaces, so this is a no-op for them).
        if (Class->_Superclass)
        {
            Publified.Append(PublifyType(Class->_Superclass, VisitedPublicSuperInterfaces));
        }

        // Recurse into super-interfaces.
        for (const CClass* SuperInterface : PublifySuperInterfaces(Class->_SuperInterfaces))
        {
            int32_t NumVisitedSuperInterfaces = VisitedPublicSuperInterfaces.Num();
            if (VisitedPublicSuperInterfaces.AddUnique(SuperInterface) == NumVisitedSuperInterfaces)
            {
                Publified.Add(SuperInterface);
            }
        }

        return Publified;
    }

    bool ShouldGenerate(const CDefinition& Definition, const bool bCheckPackage = true) const
    {
        // NOTE: (yiliang.siew) Don't generate for definitions that are auto-generated and are not meant to be
        // user-visible.  E.g. the special data definitions we create in the IR for interface fields with default values
        // (members that get a special `_def` suffix appended to their names).
        if (Definition.GetName().IsGenerated())
        {
            return false;
        }

        // Don't generate field overrides if their base field wouldn't be generated due to being in an inaccessible
        // class/interface.
        if (&Definition.GetBaseOverriddenDefinition() != &Definition)
        {
            if (const CDefinition* BaseOverrideEnclosingDefinition =
                    Definition.GetBaseClassOverriddenDefinition().GetEnclosingDefinition())
            {
                if (!ShouldGenerate(*BaseOverrideEnclosingDefinition, false)
                    || !IsUsable(*BaseOverrideEnclosingDefinition))
                {
                    return false;
                }
            }
        }

        if (Definition._EnclosingScope.GetKind() == CScope::EKind::Function)
        {
            return ShouldGenerate(static_cast<const CFunction&>(Definition._EnclosingScope), bCheckPackage);
        }

        // Don't generate digest definitions for the intrinsically defined built-in snippet, or definitions outside the current package.
        const CAstPackage* Package = Definition._EnclosingScope.GetPackage();
        if (Definition.IsBuiltIn()
            || (bCheckPackage && Package && Package != &_Package))
        {
            return false;
        }

        return !_bFiltered || IsAccessibleFromFilterScope(Definition);
    }

    void DeclareDependencyOnScope(const CScope& Scope) const
    {
        const CModule* UsingModule = Scope.GetModule();

        ULANG_ASSERTF(UsingModule != nullptr, "Definition._EnclosingScope does not have a module.");

        if (!_CurrentModule->IsSameOrChildOf(UsingModule)
            && UsingModule != _Program._VerseModule)
        {
            CUTF8String UsingVersePath;
            const CModule* ImportedModule = nullptr;
            const TArray<const CModule*> ModuleHierarchyLimitedByAvailable = GetModuleHierarchyLimitedByAvailableAttribute(UsingModule);
            if (!ModuleHierarchyLimitedByAvailable.IsEmpty())
            {
                const CModule* ModuleInAvailableHierarchy = ModuleHierarchyLimitedByAvailable.Last();
                if (const CScope* ModuleParentScope = ModuleInAvailableHierarchy->GetParentScope())
                {
                    UsingVersePath = ModuleParentScope->GetScopePath('/', CScope::EPathMode::PrefixSeparator);
                    ImportedModule = ModuleParentScope->GetModule();
                }
                else
                {
                    _Diagnostics->AppendGlitch(
                        SGlitchResult(
                            EDiagnostic::ErrDigest_DisallowedUsing,
                            uLang::CUTF8String("Expecting `%s` to have an enclosing module since it is using the @available attribute.",
                                *ModuleInAvailableHierarchy->GetName().AsString())),
                        _CurrentGlitchAst);
                }
            }
            else
            {
                UsingVersePath = UsingModule->GetScopePath('/', CScope::EPathMode::PrefixSeparator);
                ImportedModule = UsingModule;
            }

            if (_Usings.Find(UsingVersePath) == IndexNone)
            {
                const CAstPackage* UsingPackage = Scope.GetPackage();
                if (_bFiltered && !FilterScopeCanAccessEpicInternal() && UsingPackage->_VerseScope == EVerseScope::InternalAPI)
                {
                    _Diagnostics->AppendGlitch(
                        SGlitchResult(
                            EDiagnostic::ErrDigest_DisallowedUsing,
                            uLang::CUTF8String("Package `%s` is publicly visible but its public interface depends on `%s` from package `%s` which is not publicly visible.",
                            *_Package._Name,
                            *Scope.GetScopePath('/', CScope::EPathMode::PrefixSeparator),
                            *UsingPackage->_Name)),
                        _CurrentGlitchAst);
                }
                else
                {
                    _Usings.Add(UsingVersePath);
                    // `deprecated` is epic_internal, so the digest acknowledges the import only when its own compile may use the attribute.
                    if (ImportedModule && ImportedModule->IsDeprecatedIncludingEnclosing() && _Package._RootModule->CanAccessEpicInternal())
                    {
                        _DeprecatedUsings.Add(UsingVersePath);
                    }
                }
            }
        }

        const CAstPackage* ScopePackage = Scope.GetPackage();
        if (ScopePackage && ScopePackage != &_Package && ScopePackage != _Program._BuiltInPackage)
        {
            _DependencyPackages.Insert(ScopePackage);
        }
    }

    bool GetModuleHierarchyLimitedByAvailableAttributeImpl(const CModule* CurrentModule, TArray<const CModule*>& ModulesOut) const
    {
        if (!CurrentModule)
        {
            return false;
        }
        
        ModulesOut.Add(CurrentModule);
        
        if (CurrentModule->GetAttributes().FindAttribute(_Program._availableClass, _Program))
        {
            return true;
        }

        if (const CScope* C = CurrentModule->GetParentScope())
        {
            return GetModuleHierarchyLimitedByAvailableAttributeImpl(C->GetModule(), ModulesOut);
        }

        return false;
    }

    // Returns the enclosing modules to `InModule` up to and including the closest enclosing module to `InModule` that is using the @available attribute (either explicitly or implicitly), in reverse order.
    // I.e. the first element in the array is the leaf module `InModule`. If no module in this chain of enclosing scopes is using @available the returned array is empty.
    TArray<const CModule*> GetModuleHierarchyLimitedByAvailableAttribute(const CModule* InModule) const
    {
        TArray<const CModule*> ModulesOut;
        if (GetModuleHierarchyLimitedByAvailableAttributeImpl(InModule, ModulesOut))
        {
            return ModulesOut;
        }

        return {};
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> GenerateForQualifier(VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Identifier> Identifier, const SQualifier& Qualifier, const CScope* Scope) const
    {
        if (Qualifier._Type == SQualifier::EType::Local)
        {
            return GenerateUseOfIntrinsic("local");
        }
        const CScope* LogicalScope;
        if (Qualifier._Type == SQualifier::EType::NominalType)
        {
            ULANG_ASSERTF(Qualifier.GetNominalType(), "Invalid qualifier state encountered.");
            // TODO: (yiliang.siew) For now we are always using the full path for the qualifier in this case until we implement
            // logic to use the minimum qualification path possible.
            const CDefinition* Definition = Qualifier.GetNominalType()->Definition();
            LogicalScope = Definition->DefinitionAsLogicalScopeNullable();
            
            // Only ever use the "MyModule." way of qualifying things outside of the MyModule itself.
            const CModule* Module = LogicalScope->GetModule();
            const TArray<const CModule*> ModuleHierarchyLimitedByAvailable = GetModuleHierarchyLimitedByAvailableAttribute(Module);
            if (!ModuleHierarchyLimitedByAvailable.IsEmpty()
                && Scope 
                &&!Scope->IsSameOrChildOf(Module))
            {
                if (!LogicalScope->IsModuleOrSnippet())
                {
                    // NominalType is a class/interface — the @available module prefix applies to the type, not the member.
                    SQualifier TypeQualifier = Definition->GetImplicitQualifier();
                    if (!TypeQualifier.IsUnspecified())
                    {
                        VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Identifier> TypeIdentifier = VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Identifier>::New(
                            Definition->AsNameStringView(), NullWhence());
                        VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> TypeQualifierNode = GenerateForQualifier(
                            TypeIdentifier, TypeQualifier, Scope);
                        TypeIdentifier->AppendChild(TypeQualifierNode);
                        return TypeIdentifier;
                    }
                }
                else
                {
                    for (const CModule* ModuleInAvailableHierarchy : ModuleHierarchyLimitedByAvailable)
                    {
                        CUTF8String IdentifierPrefix = ModuleInAvailableHierarchy->GetName().AsString();
                        Identifier->_OriginalCode = IdentifierPrefix + "." + Identifier->_OriginalCode;
                        LogicalScope = ModuleInAvailableHierarchy->GetParentScope();
                    }
                }
            }
        }
        else
        {
            ULANG_ASSERT(Qualifier._Type == SQualifier::EType::LogicalScope);
            LogicalScope = Qualifier.GetLogicalScope();
        }

        ULANG_ASSERT(LogicalScope);
        CUTF8String QualifierPath = LogicalScope->GetScopePath('/', CScope::EPathMode::PrefixSeparator);
        return VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::PathLiteral>::New(QualifierPath, NullWhence());
    }

    bool CanQualify(const SQualifier& Qualifier) const
    {
        return _Package._EffectiveVerseVersion >= VerseLegacy::Verse::Version::LocalQualifiers
            ? Qualifier._Type != SQualifier::EType::Unknown
            : Qualifier._Type != Cases<SQualifier::EType::Unknown, SQualifier::EType::Local>;
    }

    bool NeedsQualification(CSymbol Symbol, const CScope* Scope) const
    {
        ULANG_ASSERT(Scope); // Workaround StaticAnalyzer bug: spurious warning C28182: Dereferencing NULL pointer
        const CDefinition* UnambiguousResolution = nullptr;

        auto ProcessDefinition = [&](const CDefinition* Definition) -> bool
        {
            if (!UnambiguousResolution)
            {
                UnambiguousResolution = Definition;
            }
            else if (Definition->GetImplicitQualifier() != UnambiguousResolution->GetImplicitQualifier())
            {
                return true;
            }
            return false;
        };

        // Source 1: Global (module/snippet) definitions — these could become visible
        // through `using` directives added by digest amalgamation.
        if (const SSymbolDefinitionArray* GlobalDefinitions = _Program.GetGlobalDefinitionsBySymbol(Symbol))
        {
            for (const CDefinition* Definition : *GlobalDefinitions)
            {
                if (ProcessDefinition(Definition))
                {
                    return true;
                }
            }
        }

        // Source 2: Non-global definitions visible from Scope via scope hierarchy
        // and inheritance. Walk up from Scope, stopping at module/snippet scopes
        // (already covered by Source 1). At each logical scope, FindDefinitions
        // handles inheritance (superclasses, interfaces) automatically.
        for (const CScope* WalkScope = Scope;
             WalkScope && !WalkScope->IsModuleOrSnippet();
             WalkScope = WalkScope->GetParentScope())
        {
            if (const CLogicalScope* LogicalScope = WalkScope->AsLogicalScopeNullable())
            {
                for (CDefinition* Definition : LogicalScope->FindDefinitions(Symbol))
                {
                    if (ProcessDefinition(Definition))
                    {
                        return true;
                    }
                }
            }
        }

        if (UnambiguousResolution)
        {
            const CModule* EnclosingModule = UnambiguousResolution->_EnclosingScope.GetModule();
            const TArray<const CModule*> ModuleHierarchyLimitedByAvailable = GetModuleHierarchyLimitedByAvailableAttribute(EnclosingModule);
            if (!ModuleHierarchyLimitedByAvailable.IsEmpty()
                && (UnambiguousResolution->DefinitionAsLogicalScopeNullable() || UnambiguousResolution->_EnclosingScope.IsModuleOrSnippet())
                && EnclosingModule && !Scope->IsSameOrChildOf(EnclosingModule))
            {
                return true;
            }
        }

        return false;
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Identifier> GenerateIdentifierWithQualifierIfNeeded(CUTF8StringView IdentifierString, CSymbol SymbolToResolve, SQualifier ImplicitQualifier, const CScope* Scope, bool bNeverQualify = false) const
    {
        using namespace VerseLegacy::Verse::Vst;

        TNodeRef<Identifier> IdentifierNode = TNodeRef<Identifier>::New(IdentifierString, NullWhence());

        TNodePtr<Node> QualifierNode;
        if (!bNeverQualify && CanQualify(ImplicitQualifier) && NeedsQualification(SymbolToResolve, Scope))
        {
            QualifierNode = GenerateForQualifier(IdentifierNode, ImplicitQualifier, Scope);
        }

        if (QualifierNode)
        {
            IdentifierNode->AppendChild(QualifierNode.AsRef());
        }

        return IdentifierNode;
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Identifier> GenerateUnderscore() const
    {
        return VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Identifier>::New(_Underscore.AsStringView(), NullWhence());
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Identifier> GenerateDefinitionIdentifier(CUTF8StringView IdentifierString, const CDefinition& Definition, bool bNeverQualify = false) const
    {
        return GenerateIdentifierWithQualifierIfNeeded(IdentifierString, Definition.GetName(), Definition.GetImplicitQualifier(), &Definition._EnclosingScope, bNeverQualify);
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Identifier> GenerateDefinitionIdentifier(const CDefinition& Definition, bool bNeverQualify = false) const
    {
        return GenerateIdentifierWithQualifierIfNeeded(Definition.AsNameStringView(), Definition.GetName(), Definition.GetImplicitQualifier(), &Definition._EnclosingScope, bNeverQualify);
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Identifier> GenerateUseOfDefinition(const CDefinition& Definition) const
    {
        DeclareDependencyOnScope(Definition._EnclosingScope);
        return GenerateIdentifierWithQualifierIfNeeded(Definition.AsNameStringView(), Definition.GetName(), Definition.GetImplicitQualifier(), _CurrentScope);
    }

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Identifier> GenerateUseOfIntrinsic(const CUTF8StringView& IntrinsicName) const
    {
        return GenerateIdentifierWithQualifierIfNeeded(IntrinsicName, _Program.GetSymbols()->AddChecked(IntrinsicName), SQualifier::NominalType(_Program._VerseModule), _CurrentScope);
    }

    CSemanticProgram& _Program;
    const CAstPackage& _Package;
    TSRef<CDiagnostics> _Diagnostics;
    const bool _bFiltered;
    const CScope* _FilterScope;
    mutable TArray<CUTF8String> _Usings;
    // The entries of `_Usings` whose module is deprecated, emitted with @deprecated so the digest acknowledges the deprecation.
    mutable TArray<CUTF8String> _DeprecatedUsings;
    mutable TSet<const CAstPackage*> _DependencyPackages;
    mutable const CModule* _CurrentModule;
    mutable const CScope* _CurrentScope;
    mutable const CAstNode* _CurrentGlitchAst;
    CSymbol _Underscore;
    const CUTF8String* _Notes;
};

//====================================================================================
// Public API
//====================================================================================

namespace DigestGenerator
{

bool Generate(
    CSemanticProgram& Program, 
    const CAstPackage& Package,
    const EDigestGenerationMode Mode,
    const TOptional<CUTF8String>& FilterVersePath,
    const TSRef<CDiagnostics>& Diagnostics,
    const CUTF8String* Notes,
    CUTF8String& OutDigestCode,
    TArray<const CAstPackage*>& OutDigestPackageDependencies)
{
    const bool bFiltered = Mode == EDigestGenerationMode::Filtered;
    const CScope* FilterScope = nullptr;
    if (bFiltered && FilterVersePath.IsSet() && FilterVersePath.GetValue().IsFilled())
    {
        const CModule* FilterModule = Program.FindDefinitionByVersePath<CModule>(FilterVersePath.GetValue());
        if (!FilterModule || !FilterModule->GetPackage())
        {
            Diagnostics->AppendGlitch(
                SGlitchResult(
                    EDiagnostic::ErrDigest_InvalidFilterScope,
                    CUTF8String("Unable to generate a filtered digest for package `%s`: `%s` does not resolve to a module in a package.",
                        *Package._Name,
                        *FilterVersePath.GetValue())),
                SGlitchLocus());
            return false;
        }
        FilterScope = FilterModule;
    }

    CDigestGeneratorImpl Generator(Program, Package, Diagnostics, Notes, bFiltered, FilterScope);
    return Generator.Generate(OutDigestCode, OutDigestPackageDependencies);
}

} // namespace DigestGenerator

} // namespace uLang
