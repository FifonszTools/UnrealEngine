// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/Ast/Desugarer.h"

#include "uLang/Common/Containers/SharedPointer.h"
#include "uLang/Common/Containers/UniquePointer.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Parser/ParserPass.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/Legacy/Semantics/IntegerLiteralParser.h"
#include "Compiler/Legacy/Semantics/SemanticClass.h"
#include "Compiler/Ast/UnknownType.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"
#include "Compiler/Legacy/Syntax/VstNode.h"
#include "Compiler/Legacy/Syntax/vsyntax_types.h"

#include <cerrno>
#include <cmath>
#include <cstdlib>

namespace
{
namespace Vst = VerseLegacy::Verse::Vst;

class CDesugarerImpl
{
public:

    CDesugarerImpl(const SVstSnippet& Vst, TQueryHandle<FParsedMember> VstHandle, TQueryHandle<VerseInc::CAstNameList> NamesHandle, VerseLegacy::CDiagnostics& Diagnostics, uint32_t EffectiveVerseVersion, uint32_t UploadedAtFNVersion)
        : _Vst(Vst), _VstHandle(VstHandle), _NamesHandle(NamesHandle), _Diagnostics(Diagnostics), _EffectiveVerseVersion(EffectiveVerseVersion), _UploadedAtFNVersion(UploadedAtFNVersion)
    {
        for (const SVstSnippet::SIdIndex& Entry : _Vst.NodesById)
        {
            _IdByNode.Insert(_Vst.Nodes[Entry.NodeIndex], Entry.Id);
        }
    }

    VerseInc::SDesugarResult DesugarSnippet()
    {
        const Vst::Snippet& VstSnippet = *_Vst.Root;

        if (VstSnippet._bScript)
        {
            DesugarScriptSnippet(VstSnippet);
            return MoveTemp(_Result);
        }

        // Desugar all the snippet's top-level expressions.
        for (const Vst::TNodeRef<Vst::Node>& VstNode : VstSnippet.GetChildren())
        {
            if (!VstNode->IsA<Vst::Comment>() && !VstNode->IsA<Vst::Markup>())
            {
                _Result.Members.Add(DesugarExpressionVst(*VstNode));
            }
        }

        return MoveTemp(_Result);
    }

private:

    // Only the leading definitions stay module members, where type definitions are allowed; from the first statement
    // on, the script is a function body, where definitions are locals. The parser cannot produce `$Script`, so no user
    // definition collides with it. The function is the last member.
    void DesugarScriptSnippet(const Vst::Snippet& VstSnippet)
    {
        const Vst::Node::NodeArray& Children = VstSnippet.GetChildren();
        if (Children.IsEmpty() || !Children[0]->IsA<Vst::Clause>())
        {
            AppendGlitch(&VstSnippet, VerseLegacy::EDiagnostic::ErrSemantic_Internal, "A script snippet must start with its parameter clause.");
            return;
        }

        // The function has no syntax of its own, so it is attributed to the script's parameter clause.
        const Vst::Node& ParameterClauseVst = *Children[0];

        uLang::TSRef<VerseInc::CExprCodeBlock> Body = uLang::TSRef<VerseInc::CExprCodeBlock>::New();
        Body->SetNonReciprocalMappedVstNode(RefTo(&ParameterClauseVst));
        auto AppendScriptMember = [this, &Body](const Vst::Node& MemberVst)
        {
            uLang::TSRef<VerseInc::CExpressionBase> Member = DesugarExpressionVst(MemberVst);
            if (Body->IsEmpty() && IsScriptPrefixMember(*Member))
            {
                _Result.Members.Add(uLang::Move(Member));
            }
            else
            {
                Body->AppendSubExpr(uLang::Move(Member));
            }
        };

        for (int32_t Index = 1; Index < Children.Num(); ++Index)
        {
            const Vst::Node& VstNode = *Children[Index];
            if (VstNode.IsA<Vst::Comment>())
            {
                continue;
            }
            // Statements separated by `;` on one top-level line parse as a single clause.
            if (VstNode.IsA<Vst::Clause>())
            {
                for (const Vst::TNodeRef<Vst::Node>& ClauseChild : VstNode.GetChildren())
                {
                    if (!ClauseChild->IsA<Vst::Comment>())
                    {
                        AppendScriptMember(*ClauseChild);
                    }
                }
            }
            else
            {
                AppendScriptMember(VstNode);
            }
        }

        uLang::TSRef<VerseInc::CExprIdentifierUnresolved> Name = uLang::TSRef<VerseInc::CExprIdentifierUnresolved>::New(AddName("$Script"));
        uLang::TSRef<VerseInc::CExprIdentifierUnresolved> Suspends = uLang::TSRef<VerseInc::CExprIdentifierUnresolved>::New(AddName("suspends"));
        uLang::TSRef<VerseInc::CExprIdentifierUnresolved> ReturnType = uLang::TSRef<VerseInc::CExprIdentifierUnresolved>::New(AddName("void"));
        Name->SetNonReciprocalMappedVstNode(RefTo(&ParameterClauseVst));
        Suspends->SetNonReciprocalMappedVstNode(RefTo(&ParameterClauseVst));
        ReturnType->SetNonReciprocalMappedVstNode(RefTo(&ParameterClauseVst));

        // The parameters are separated by commas, as a call's arguments are, whatever the form of the host's clause.
        uLang::TSRef<VerseInc::CExprInvocation> Invocation = uLang::TSRef<VerseInc::CExprInvocation>::New(
            VerseInc::CExprInvocation::EBracketingStyle::Parentheses,
            uLang::Move(Name),
            DesugarExpressionListAsExpression(ParameterClauseVst, Vst::Clause::EForm::NoSemicolonOrNewline, false));
        Invocation->_Attributes.Add(VerseInc::SAttribute{uLang::Move(Suspends), VerseInc::SAttribute::EType::Specifier});
        Invocation->SetNonReciprocalMappedVstNode(RefTo(&ParameterClauseVst));

        // IsScriptBody (ControlFlowAnalysis.cpp) reads this: of the definitions, only the function's is mapped to the parameter clause.
        _Result.Members.Add(AddMapping(ParameterClauseVst, uLang::TSRef<VerseInc::CExprDefinition>::New(uLang::Move(Invocation), uLang::Move(ReturnType), uLang::Move(Body))));
    }

    // A script's prefix is its definitions and its `using` declarations. A member that failed to desugar counts as a
    // definition, so that its error does not end the prefix early.
    bool IsScriptPrefixMember(const VerseInc::CExpressionBase& Member)
    {
        if (Member.GetNodeType() == VerseInc::EAstNodeType::Definition || Member.GetNodeType() == VerseInc::EAstNodeType::Error_)
        {
            return true;
        }

        if (Member.GetNodeType() == VerseInc::EAstNodeType::MacroCall)
        {
            const VerseInc::CExpressionBase& MacroName = *static_cast<const VerseInc::CExprMacroCall&>(Member).Name();
            return MacroName.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
                && static_cast<const VerseInc::CExprIdentifierUnresolved&>(MacroName)._Symbol == AddName("using");
        }

        return false;
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarClauseAsExpression(const Vst::Node& MaybeClauseVst)
    {
        if (MaybeClauseVst.GetElementType() != VerseLegacy::Verse::Vst::NodeType::Clause)
        {
            // If the expression isn't a clause, just desugar it directly.
            return DesugarExpressionVst(MaybeClauseVst);
        }
        else
        {
            const VerseLegacy::Verse::Vst::Clause& ClauseVst = MaybeClauseVst.As<VerseLegacy::Verse::Vst::Clause>();

            // Determine if the clause has a single non-comment child expression.
            const Vst::Node* NonCommentChild = nullptr;
            for (const Vst::Node* ChildVst : ClauseVst.GetChildren())
            {
                if (!ChildVst->IsA<Vst::Comment>() && !ChildVst->IsA<Vst::Markup>())
                {
                    if (NonCommentChild == nullptr)
                    {
                        NonCommentChild = ChildVst;
                    }
                    else
                    {
                        NonCommentChild = nullptr;
                        break;
                    }
                }
            }

            if (NonCommentChild)
            {
                // If so, desugar that expression as though it occurred on its own.
                return DesugarExpressionVst(*NonCommentChild);
            }
            else
            {
                // Otherwise, desugar the clause as a code block.
                return DesugarClauseAsCodeBlock(ClauseVst);
            }
        }
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarWhere(const Vst::Where& WhereVst)
    {
        uLang::TSRef<VerseInc::CExpressionBase> LhsAst = DesugarExpressionVst(*WhereVst.GetLhs());
        Vst::Where::RhsView RhsVstView = WhereVst.GetRhs();
        uLang::TSPtrArray<VerseInc::CExpressionBase> RhsAst;
        RhsAst.Reserve(RhsVstView.Num());
        for (const Vst::TNodeRef<Vst::Node>& RhsVst : RhsVstView)
        {
            RhsAst.Add(DesugarExpressionVst(*RhsVst));
        }
        return AddMapping(WhereVst, uLang::TSRef<VerseInc::CExprWhere>::New(uLang::Move(LhsAst), uLang::Move(RhsAst)));
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarMutation(const Vst::Mutation& MutationVst)
    {
        switch (MutationVst._Keyword)
        {
        case Vst::Mutation::EKeyword::Var:
            return AddMapping(MutationVst, uLang::TSRef<VerseInc::CExprVar>::New(MutationVst._bLive, DesugarExpressionVst(*MutationVst.Child())));
        case Vst::Mutation::EKeyword::Set:
            return AddMapping(MutationVst, uLang::TSRef<VerseInc::CExprSet>::New(MutationVst._bLive, DesugarExpressionVst(*MutationVst.Child())));
        case Vst::Mutation::EKeyword::Live:
            return AddMapping(MutationVst, uLang::TSRef<VerseInc::CExprLive>::New(DesugarExpressionVst(*MutationVst.Child())));
        default:
            ULANG_UNREACHABLE();
        }
    }

    // This is old code that can't handle named parameters.
    // Only kept to compile code published before 20.30, since this code ignores some errors that the new code complains about.

    struct SNameTypeIdentifierPair
    {
        const Vst::Identifier* Name;
        const Vst::Identifier* Type;
    };

    uLang::TSRef<VerseInc::CExpressionBase> DesugarLocalizableOld(
        const Vst::Definition& DefinitionVst,
        const Vst::Identifier& MessageKeyVst,
        const uLang::CUTF8String& MessageDefaultText,
        const Vst::TNodeRef<Vst::Node>& MessageTypeVst,
        const uLang::TArray<SNameTypeIdentifierPair>& NameTypePairs,
        bool bIsFunction)
    {
        const VerseInc::SAstName MessageKeySymbol = VerifyAddSymbol(&MessageKeyVst, MessageKeyVst._OriginalCode);

        uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>> MapClauseExprs;

        const VerseInc::SAstName MakeLocalizableSymbol = AddName("MakeLocalizableValue");

        uLang::TSRef<VerseInc::CExprIdentifierUnresolved> MakeLocalizableIdentifier = uLang::TSRef<VerseInc::CExprIdentifierUnresolved>::New(MakeLocalizableSymbol);
        MakeLocalizableIdentifier->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));

        // ** special exception here to allow looking up this identifier which is <epic_internal> to 
        // another module, we're doing this as a short term protection against users writing 
        // code that depends on internal details of the message type
        MakeLocalizableIdentifier->GrantUnrestrictedAccess();

        auto CreateArgDefinition = [this, &MapClauseExprs, &DefinitionVst, &MakeLocalizableIdentifier](const SNameTypeIdentifierPair& NameTypePair) -> uLang::TSRef<VerseInc::CExprDefinition>
        {
            const VerseInc::SAstName NameSymbol = VerifyAddSymbol(NameTypePair.Name, NameTypePair.Name->_OriginalCode);
            const VerseInc::SAstName TypeSymbol = VerifyAddSymbol(NameTypePair.Type, NameTypePair.Type->_OriginalCode);

            uLang::TSRef<VerseInc::CExpressionBase> NameIdentifier = AddMapping(*NameTypePair.Name, uLang::TSRef<VerseInc::CExprIdentifierUnresolved>::New(NameSymbol));
            uLang::TSRef<VerseInc::CExpressionBase> TypeIdentifier = AddMapping(*NameTypePair.Type, uLang::TSRef<VerseInc::CExprIdentifierUnresolved>::New(TypeSymbol));

            // create the function parameter definition
            uLang::TSRef<VerseInc::CExprDefinition> ArgDefinition =
                uLang::TSRef<VerseInc::CExprDefinition>::New(
                    NameIdentifier,
                    TypeIdentifier,
                    nullptr);
            ArgDefinition->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));

            // create an invocation passing the argument to MakeLocalizableValue
            // so it can be added to the Substitutions map
            uLang::TSRef<VerseInc::CExprInvocation> MakeLocalizableValueInvocation =
                uLang::TSRef<VerseInc::CExprInvocation>::New(
                    VerseInc::CExprInvocation::EBracketingStyle::Parentheses,
                    MakeLocalizableIdentifier,
                    NameIdentifier);
            MakeLocalizableValueInvocation->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));

            uLang::TSRef<VerseInc::CExprString> ArgNameString = uLang::TSRef<VerseInc::CExprString>::New(NameTypePair.Name->_OriginalCode);
            ArgNameString->SetNonReciprocalMappedVstNode(RefTo(NameTypePair.Name));

            uLang::TSRef<VerseInc::CExprFunctionLiteral> MapClauseExpr =
                uLang::TSRef<VerseInc::CExprFunctionLiteral>::New(
                    uLang::Move(ArgNameString),
                    MakeLocalizableValueInvocation);
            MapClauseExpr->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));
            MapClauseExprs.Add(uLang::Move(MapClauseExpr));

            return ArgDefinition;
        };

        // in the function case, we have to differentiate between a single
        // parameter function and a multi-parameter function where for
        // multi-parameter functions the AST is expected to have the
        // list of definitions wrapped by a VerseInc::CExprMakeTuple node, but
        // single parameter functions should not be wrapped
        uLang::TSPtr<VerseInc::CExpressionBase> ElementArguments;

        if (NameTypePairs.Num() == 1)
        {
            ElementArguments = CreateArgDefinition(NameTypePairs[0]);
        }
        else
        {
            // multi-parameter functions need to wrap the 
            // definitions in a VerseInc::CExprMakeTuple node
            uLang::TSRef<VerseInc::CExprMakeTuple> ElementArgumentsTuple = uLang::TSRef<VerseInc::CExprMakeTuple>::New();
            ElementArgumentsTuple->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));

            for (const SNameTypeIdentifierPair& NameTypePair : NameTypePairs)
            {
                ElementArgumentsTuple->AppendSubExpr(CreateArgDefinition(NameTypePair));
            }

            ElementArguments = uLang::Move(ElementArgumentsTuple);
        }

        uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>> ArgumentExprs;

        {
            // Key argument

            // for the function case, the current scope will include the function name, so we pass the null symbol here
            uLang::TSRef<VerseInc::CExprPathPlusSymbol> KeyPath = uLang::TSRef<VerseInc::CExprPathPlusSymbol>::New(bIsFunction ? VerseInc::SAstName() : MessageKeySymbol);
            KeyPath->SetNonReciprocalMappedVstNode(RefTo(&MessageKeyVst));

            ArgumentExprs.Add(uLang::Move(KeyPath));
        }

        {
            // DefaultText argument
            uLang::TSRef<VerseInc::CExpressionBase> DefaultTextString = uLang::TSRef<VerseInc::CExprString>::New(MessageDefaultText);

            ArgumentExprs.Add(uLang::Move(DefaultTextString));
        }

        {
            // Substitutions argument
            const VerseInc::SAstName MapSymbol = AddName("map");
            uLang::TSRef<VerseInc::CExprIdentifierUnresolved> MapIdentifier = uLang::TSRef<VerseInc::CExprIdentifierUnresolved>::New(MapSymbol);
            MapIdentifier->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));
            uLang::TSRef<VerseInc::CExprMacroCall> MapMacroExpr = uLang::TSRef<VerseInc::CExprMacroCall>::New(MapIdentifier);
            MapMacroExpr->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));
            MapMacroExpr->AppendClause(VerseInc::CExprMacroCall::CClause(VerseInc::EMacroClauseTag::None, VerseLegacy::Verse::Vst::Clause::EForm::Synthetic, uLang::Move(MapClauseExprs)));

            ArgumentExprs.Add(uLang::Move(MapMacroExpr));
        }

        uLang::TSRef<VerseInc::CExprMakeTuple> ArgTuple = WrapExpressionListInTuple(uLang::Move(ArgumentExprs), DefinitionVst, false);

        const VerseInc::SAstName MakeMessageSymbol = AddName("MakeMessageInternal");
        uLang::TSRef<VerseInc::CExprIdentifierUnresolved> MakeMessageIdentifier = uLang::TSRef<VerseInc::CExprIdentifierUnresolved>::New(MakeMessageSymbol);

        // ** special exception here to allow looking up this identifier which is <epic_internal> to 
        // another module, we're doing this as a short term protection against users writing 
        // code that depends on internal details of the message type
        MakeMessageIdentifier->GrantUnrestrictedAccess();

        MakeMessageIdentifier->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));

        uLang::TSRef<VerseInc::CExprInvocation> MakeMessageInvocation =
            uLang::TSRef<VerseInc::CExprInvocation>::New(
                VerseInc::CExprInvocation::EBracketingStyle::Parentheses,
                uLang::Move(MakeMessageIdentifier),
                uLang::Move(ArgTuple));
        MakeMessageInvocation->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));

        // We explicitly desugar the identifier because the localizable definition may have an explicit qualifer.
        // i.e. `(super_class:)MyMessage<localizes><override>:message="B"`
        uLang::TSRef<VerseInc::CExpressionBase> MessageKeyIdentifier = DesugarIdentifier(MessageKeyVst);

        if (MessageKeyVst.HasAttributes())
        {
            MessageKeyIdentifier->_Attributes = DesugarAttributes(MessageKeyVst.GetAux()->GetChildren());
        }

        uLang::TSPtr<VerseInc::CExpressionBase> DefinitionElement;

        if (bIsFunction)
        {
            uLang::TSRef<VerseInc::CExprInvocation> ElementInvocation =
                uLang::TSRef<VerseInc::CExprInvocation>::New(
                    VerseInc::CExprInvocation::EBracketingStyle::Parentheses,
                    uLang::Move(MessageKeyIdentifier),
                    uLang::Move(ElementArguments.AsRef()));
            ElementInvocation->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));
            DefinitionElement = ElementInvocation;
        }
        else
        {
            DefinitionElement = MessageKeyIdentifier;
        }

        uLang::TSRef<VerseInc::CExprDefinition> Definition = uLang::TSRef<VerseInc::CExprDefinition>::New(DefinitionElement.AsRef(), DesugarExpressionVst(*MessageTypeVst), uLang::Move(MakeMessageInvocation));
        return Definition;
    }

    // This is the new code that improves localization, see SOL-6057

    void FillinClauseExprs(
        const Vst::Definition& DefinitionVst,
        uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& MapClauseExprs,
        const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Parameters)
    {
        const VerseInc::SAstName MakeLocalizableSymbol = AddName("MakeLocalizableValue");
        uLang::TSRef<VerseInc::CExprIdentifierUnresolved> MakeLocalizableIdentifier = uLang::TSRef<VerseInc::CExprIdentifierUnresolved>::New(MakeLocalizableSymbol);
        MakeLocalizableIdentifier->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));

        // ** special exception here to allow looking up this identifier which is <epic_internal> to 
        // another module, we're doing this as a short term protection against users writing 
        // code that depends on internal details of the message type
        MakeLocalizableIdentifier->GrantUnrestrictedAccess();

        for (const uLang::TSRef<VerseInc::CExpressionBase>& Parameter : Parameters)
        {
            if (Parameter->GetNodeType() == VerseInc::EAstNodeType::Definition)
            {
                uLang::TSPtr<VerseInc::CExprDefinition> ParamDefinition = Parameter.As<VerseInc::CExprDefinition>();
                uLang::TSPtr<VerseInc::CExpressionBase> Element = ParamDefinition->Element();
                if (!Element || Element->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
                {
                    continue;
                }

                uLang::TSPtr<VerseInc::CExprIdentifierUnresolved> ParamUnresolved = Element.As<VerseInc::CExprIdentifierUnresolved>();
                VerseInc::SAstName NameSymbol = ParamUnresolved->_Symbol;
                const SVstNodeRef NameVstNode = ParamUnresolved->GetMappedVstNode();

                uLang::TSRef<VerseInc::CExprIdentifierUnresolved> NameIdentifier = uLang::TSRef<VerseInc::CExprIdentifierUnresolved>::New(NameSymbol);
                NameIdentifier->SetNonReciprocalMappedVstNode(ParamUnresolved->GetMappedVstNode());

                // create an invocation passing the argument to MakeLocalizableValue
                // so it can be added to the Substitutions map
                uLang::TSRef<VerseInc::CExprInvocation> MakeLocalizableValueInvocation =
                    uLang::TSRef<VerseInc::CExprInvocation>::New(
                        VerseInc::CExprInvocation::EBracketingStyle::Parentheses,
                        MakeLocalizableIdentifier,
                        NameIdentifier);
                MakeLocalizableValueInvocation->SetNonReciprocalMappedVstNode(NameVstNode);

                uLang::TSRef<VerseInc::CExprString> ArgNameString = uLang::TSRef<VerseInc::CExprString>::New(uLang::CUTF8String(GetNameText(NameSymbol)));
                ArgNameString->SetNonReciprocalMappedVstNode(NameVstNode);

                uLang::TSRef<VerseInc::CExprFunctionLiteral> MapClauseExpr =
                    uLang::TSRef<VerseInc::CExprFunctionLiteral>::New(
                        uLang::Move(ArgNameString),
                        MakeLocalizableValueInvocation);
                MapClauseExpr->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));
                MapClauseExprs.Add(uLang::Move(MapClauseExpr));
            }
            else if (Parameter->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
            {
                uLang::TSPtr<VerseInc::CExprMakeTuple> ParamTuple = Parameter.As<VerseInc::CExprMakeTuple>();
                FillinClauseExprs(DefinitionVst, MapClauseExprs, ParamTuple->GetSubExprs());
            }
        }
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarLocalizable(
        const Vst::Definition& DefinitionVst,
        const Vst::Identifier& MessageKeyVst,
        const uLang::CUTF8String& MessageDefaultText,
        const Vst::TNodeRef<Vst::Node>& MessageTypeVst,
        uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Parameters,
        bool bIsFunction)
    {
        const VerseInc::SAstName MessageKeySymbol = VerifyAddSymbol(&MessageKeyVst, MessageKeyVst._OriginalCode);

        uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>> MapClauseExprs;
        FillinClauseExprs(DefinitionVst, MapClauseExprs, Parameters);

        uLang::TSPtr<VerseInc::CExpressionBase> ElementParameters;

        if (Parameters.Num() == 1)
        {
            ElementParameters = Parameters[0];
        }
        else
        {
            // multi-parameter functions need to wrap the 
            // definitions in a VerseInc::CExprMakeTuple node
            uLang::TSRef<VerseInc::CExprMakeTuple> ElementParametersTuple = uLang::TSRef<VerseInc::CExprMakeTuple>::New();
            ElementParametersTuple->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));

            for (const uLang::TSRef<VerseInc::CExpressionBase>& Parameter : Parameters)
            {
                ElementParametersTuple->AppendSubExpr(Parameter);
            }

            ElementParameters = uLang::Move(ElementParametersTuple);
        }

        uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>> ArgumentExprs;

        {
            // Key argument

            // for the function case, the current scope will include the function name, so we pass the null symbol here
            uLang::TSRef<VerseInc::CExprPathPlusSymbol> KeyPath = uLang::TSRef<VerseInc::CExprPathPlusSymbol>::New(bIsFunction ? VerseInc::SAstName() : MessageKeySymbol);
            KeyPath->SetNonReciprocalMappedVstNode(RefTo(&MessageKeyVst));

            ArgumentExprs.Add(uLang::Move(KeyPath));
        }

        {
            // DefaultText argument
            uLang::TSRef<VerseInc::CExpressionBase> DefaultTextString = uLang::TSRef<VerseInc::CExprString>::New(MessageDefaultText);
            DefaultTextString->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));
            ArgumentExprs.Add(uLang::Move(DefaultTextString));
        }

        const bool bUseMakeMessageLiteral = MapClauseExprs.IsEmpty();

        if (!bUseMakeMessageLiteral)
        {
            // Substitutions argument
            const VerseInc::SAstName MapSymbol = AddName("map");
            uLang::TSRef<VerseInc::CExprIdentifierUnresolved> MapIdentifier = uLang::TSRef<VerseInc::CExprIdentifierUnresolved>::New(MapSymbol);
            MapIdentifier->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));
            uLang::TSRef<VerseInc::CExprMacroCall> MapMacroExpr = uLang::TSRef<VerseInc::CExprMacroCall>::New(MapIdentifier);
            MapMacroExpr->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));
            MapMacroExpr->AppendClause(VerseInc::CExprMacroCall::CClause(VerseInc::EMacroClauseTag::None, VerseLegacy::Verse::Vst::Clause::EForm::Synthetic, uLang::Move(MapClauseExprs)));

            ArgumentExprs.Add(uLang::Move(MapMacroExpr));
        }

        uLang::TSRef<VerseInc::CExprMakeTuple> ArgTuple = WrapExpressionListInTuple(uLang::Move(ArgumentExprs), DefinitionVst, false);

        const VerseInc::SAstName MakeMessageSymbol = AddName(bUseMakeMessageLiteral ? "MakeMessageLiteral" : "MakeMessageInternal");
        uLang::TSRef<VerseInc::CExprIdentifierUnresolved> MakeMessageIdentifier = uLang::TSRef<VerseInc::CExprIdentifierUnresolved>::New(MakeMessageSymbol);
        
        // ** special exception here to allow looking up this identifier which is <epic_internal> to 
        // another module, we're doing this as a short term protection against users writing 
        // code that depends on internal details of the message type
        MakeMessageIdentifier->GrantUnrestrictedAccess();

        MakeMessageIdentifier->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));

        uLang::TSRef<VerseInc::CExprInvocation> MakeMessageInvocation = 
            uLang::TSRef<VerseInc::CExprInvocation>::New(
                VerseInc::CExprInvocation::EBracketingStyle::Parentheses,
                uLang::Move(MakeMessageIdentifier),
                uLang::Move(ArgTuple));
        MakeMessageInvocation->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));

        // We explicitly desugar the identifier because the localizable definition may have an explicit qualifer.
        // i.e. `(super_class:)MyMessage<localizes><override>:message="B"`
        uLang::TSRef<VerseInc::CExpressionBase> MessageKeyIdentifier = DesugarIdentifier(MessageKeyVst);

        if (MessageKeyVst.HasAttributes())
        {
            MessageKeyIdentifier->_Attributes = DesugarAttributes(MessageKeyVst.GetAux()->GetChildren());
        }

        uLang::TSPtr<VerseInc::CExpressionBase> DefinitionElement;

        if (bIsFunction)
        {
            uLang::TSRef<VerseInc::CExprInvocation> ElementInvocation =
                uLang::TSRef<VerseInc::CExprInvocation>::New(
                    VerseInc::CExprInvocation::EBracketingStyle::Parentheses,
                    uLang::Move(MessageKeyIdentifier),
                    uLang::Move(ElementParameters.AsRef()));
            ElementInvocation->SetNonReciprocalMappedVstNode(RefTo(&DefinitionVst));
            DefinitionElement = ElementInvocation;
        }
        else
        {
            DefinitionElement = MessageKeyIdentifier;
        }

        uLang::TSRef<VerseInc::CExprDefinition> Definition = uLang::TSRef<VerseInc::CExprDefinition>::New(DefinitionElement.AsRef(), DesugarExpressionVst(*MessageTypeVst), uLang::Move(MakeMessageInvocation));
        return Definition;
    }

    // Common code for new and old code for localize.
    // Selects new or old behaviour depending on UploadedAtFNVesrsion.

    uLang::TSPtr<VerseInc::CExpressionBase> TryDesugarLocalizable(const Vst::Definition& DefinitionVst)
    {
        Vst::TNodeRef<Vst::Node> LhsVst = DefinitionVst.GetOperandLeft();

        bool bEnableNamedParametersForLocalize = VerseLegacy::VerseFN::UploadedAtFNVersion::EnableNamedParametersForLocalize(_UploadedAtFNVersion);

        //
        // there are several valid forms for localized definitions
        // this list is mirrored in Localization.versetest
        //
        // 1) TheMsg<localizes> := "The Message"
        // 2) TheMsg<localizes> : message = "The Message"
        // 3) TheMsg<localizes>(Name:string) := "The Message"
        // 4) TheMsg<localizes>(Name:string) : message = "The Message"
        // 5) TheMsg<localizes>(Name:string) := "The Message to {Name}"
        // 6) TheMsg<localizes>(Name:string) : message = "The Message to {Name}"
        //
        // NOTE that currently we do not support any of the forms(1, 3, 5) that omit the type name,
        // but we still parse every form in order to give better error messages here
        //

        const Vst::Identifier* MaybeLocalizedIdentifier = nullptr;
        Vst::TNodePtr<Vst::Node> MaybeLocalizedType;
        const Vst::Clause* MaybeLocalizedArgs = nullptr;

        if (const Vst::Identifier* LhsIdentifier = LhsVst->AsNullable<Vst::Identifier>())
        {
            // this is only hit for case 1 where the identifier is the Lhs of the definition
            MaybeLocalizedIdentifier = LhsIdentifier;
        }
        else if (const Vst::TypeSpec* LhsTypeSpec = LhsVst->AsNullable<Vst::TypeSpec>())
        {
            // this is hit for case 2, 4, and 6, where the user explicitly stated a type

            if (LhsTypeSpec->HasLhs())
            {
                const Vst::Node& LhsNode = *LhsTypeSpec->GetLhs();

                // case 2?
                MaybeLocalizedIdentifier = LhsNode.AsNullable<Vst::Identifier>();

                if (!MaybeLocalizedIdentifier)
                {
                    const Vst::PrePostCall* PrePostCallNode = LhsNode.AsNullable<Vst::PrePostCall>();

                    if (PrePostCallNode && (PrePostCallNode->GetChildCount() >= 2))
                    {
                        Vst::TNodeRef<Vst::Node> PrePostCallFirstChild = PrePostCallNode->GetChildren()[0];
                        Vst::TNodeRef<Vst::Node> PrePostCallSecondChild = PrePostCallNode->GetChildren()[1];

                        // this is case 4 and 6
                        MaybeLocalizedIdentifier = PrePostCallFirstChild->AsNullable<Vst::Identifier>();
                        MaybeLocalizedArgs = PrePostCallSecondChild->AsNullable<Vst::Clause>();
                    }
                }
            }

            MaybeLocalizedType = LhsTypeSpec->GetRhs();
        }
        else if (const Vst::PrePostCall* PrePostCallNode = LhsVst->AsNullable<Vst::PrePostCall>())
        {
            // this is hit for case 3 and 5
            if (PrePostCallNode->GetChildCount() >= 2)
            {
                Vst::TNodeRef<Vst::Node> PrePostCallFirstChild = PrePostCallNode->GetChildren()[0];
                Vst::TNodeRef<Vst::Node> PrePostCallSecondChild = PrePostCallNode->GetChildren()[1];

                // this is case 3 and 5
                MaybeLocalizedIdentifier = PrePostCallFirstChild->AsNullable<Vst::Identifier>();
                MaybeLocalizedArgs = PrePostCallSecondChild->AsNullable<Vst::Clause>();
            }
        }

        if (MaybeLocalizedIdentifier != nullptr)
        {
            uLang::TArray<SNameTypeIdentifierPair> LocalizedArgumentNameTypePairs;
            if (!bEnableNamedParametersForLocalize)
            {
                if (MaybeLocalizedArgs)
                {
                    // this collects the pairs of function parameter name and type, (Subject,string) and (Rank,int) in the above example
                    for (const Vst::TNodeRef<Vst::Node>& ArgNode : MaybeLocalizedArgs->GetChildren())
                    {
                        if (ArgNode->GetElementType() == Vst::NodeType::TypeSpec)
                        {
                            const Vst::TypeSpec& ArgTypeSpecNode = ArgNode->As<Vst::TypeSpec>();

                            if (ArgTypeSpecNode.HasLhs())
                            {
                                const Vst::Identifier* ArgNameIdentifier = ArgTypeSpecNode.GetLhs()->AsNullable<Vst::Identifier>();
                                const Vst::Identifier* ArgTypeIdentifier = ArgTypeSpecNode.GetRhs()->AsNullable<Vst::Identifier>();

                                if (ArgNameIdentifier && ArgTypeIdentifier)
                                {
                                    LocalizedArgumentNameTypePairs.Add(SNameTypeIdentifierPair{ ArgNameIdentifier, ArgTypeIdentifier });
                                }
                            }
                        }
                    }
                }
            }

            // does this identifier have a 'localizes' attribute attached?
            if (MaybeLocalizedIdentifier->IsAttributePresent("localizes"))
            {
                // first ensure that they've specified a type (we don't currently support omitting the type)
                if (MaybeLocalizedType == nullptr)
                {
                    AppendGlitch(&DefinitionVst, VerseLegacy::EDiagnostic::ErrSemantic_LocalizesMustSpecifyType);
                    return AddMapping(DefinitionVst, uLang::TSRef<VerseInc::CExprError>::New());
                }

                uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>> Arguments;
                if (bEnableNamedParametersForLocalize)
                {
                    if (MaybeLocalizedArgs)
                    {
                        for (const Vst::TNodeRef<Vst::Node>& ParamVst : MaybeLocalizedArgs->GetChildren())
                        {
                            Arguments.Add(DesugarExpressionVst(*ParamVst));
                        }
                    }
                }

                // Now get the RHS value
                Vst::TNodeRef<Vst::Node> RhsVst    = DefinitionVst.GetOperandRight();
                Vst::TNodePtr<Vst::Node> ValueNode = RhsVst;

                // Unwrap if wrapped in a clause
                if (RhsVst->GetElementType() == Vst::NodeType::Clause)
                {
                    if (RhsVst->GetChildCount() == 1)
                    {
                        ValueNode = RhsVst->GetChildren()[0];
                    }
                    else
                    {
                        // Bad clause - too many children
                        ValueNode.Reset();
                    }
                }

                // Only support the Rhs being a string literal or an interpolated string expression
                const Vst::Identifier* MessageKeyVst = nullptr;
                uLang::CUTF8String MessageDefaultText;
                bool bIsExternal = false;

                if (ValueNode)
                {
                    if (const Vst::StringLiteral* RhsStringLiteral = ValueNode->AsNullable<Vst::StringLiteral>())
                    {
                        MessageKeyVst = MaybeLocalizedIdentifier;
                        MessageDefaultText = RhsStringLiteral->GetSourceText();
                    }
                    else if (const Vst::InterpolatedString* RhsInterpolatedString = ValueNode->AsNullable<Vst::InterpolatedString>())
                    {
                        bool bHasNonLiteralInterpolants = false;
                        uLang::CUTF8StringBuilder DecodedString;

                        for (const Vst::TNodeRef<Vst::Node>& RhsChildNode : RhsInterpolatedString->GetChildren())
                        {
                            auto AppendInvalidInterpolantError = [&]()
                            {
                                AppendGlitch(RhsChildNode, VerseLegacy::EDiagnostic::ErrSemantic_LocalizesEscape, "Localized message strings may only contain string and character literals, and interpolated arguments.");
                            };

                            if (Vst::StringLiteral* StringLiteral = RhsChildNode->AsNullable<Vst::StringLiteral>())
                            {
                                DecodedString.Append(StringLiteral->GetSourceText());
                            }
                            else if (Vst::Interpolant* Interpolant = RhsChildNode->AsNullable<Vst::Interpolant>())
                            {
                                const Vst::Clause& InterpolantArgClause = Interpolant->GetChildren()[0]->As<Vst::Clause>();
                                uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>> DesugaredInterpolantArgs = DesugarExpressionList(InterpolantArgClause.GetChildren());

                                if (DesugaredInterpolantArgs.Num() == 0)
                                {
                                    // Ignore interpolants that contained no syntax other than whitespace or comment trivia.
                                }
                                else if (DesugaredInterpolantArgs.Num() == 1)
                                {
                                    uLang::TSRef<VerseInc::CExpressionBase> InterpolantArg = DesugaredInterpolantArgs[0];
                                    if (VerseInc::CExprChar* Char = AsNullable<VerseInc::CExprChar>(InterpolantArg))
                                    {
                                        DecodedString.Append(Char->AsString());
                                    }
                                    else if (VerseInc::CExprIdentifierUnresolved* Identifier = AsNullable<VerseInc::CExprIdentifierUnresolved>(InterpolantArg))
                                    {
                                        DecodedString.Append('{');
                                        if (Identifier->Qualifier() || Identifier->Context())
                                        {
                                            AppendGlitch(InterpolantArg->GetMappedVstNode().Get(), VerseLegacy::EDiagnostic::ErrSemantic_LocalizesEscape, "Localized message string interpolated arguments must not be qualified.");
                                        }
                                        // Note: this does not verify that the identifier is an argument to the <localizes> function.
                                        DecodedString.Append(GetNameText(Identifier->_Symbol));
                                        DecodedString.Append('}');
                                        bHasNonLiteralInterpolants = true;
                                    }
                                    else
                                    {
                                        AppendInvalidInterpolantError();
                                    }
                                }
                                else
                                {
                                    AppendInvalidInterpolantError();
                                }
                            }
                            else
                            {
                                AppendInvalidInterpolantError();
                            }
                        }

                        if (MaybeLocalizedArgs || !bHasNonLiteralInterpolants)
                        {
                            MessageKeyVst = MaybeLocalizedIdentifier;
                            MessageDefaultText = DecodedString.MoveToString();
                        }
                    }
                    else if (const Vst::Macro* RhsMacro = ValueNode->AsNullable<Vst::Macro>())
                    {
                        const Vst::Node* RhsMacroName = RhsMacro->GetName();

                        if (RhsMacroName)
                        {
                            const Vst::Identifier* RhsMacroNameIdentifier = RhsMacroName->AsNullable<Vst::Identifier>();

                            if (RhsMacroNameIdentifier)
                            {
                                bIsExternal = RhsMacroNameIdentifier->GetSourceText() == "external";
                            }
                        }
                    }
                }

                if (MessageKeyVst != nullptr &&
                    MaybeLocalizedType != nullptr)
                {
                    // the success case is here - we gathered the message key, default text, and any function arguments
                    const bool bIsFunction = (MaybeLocalizedArgs != nullptr);
                    if (bEnableNamedParametersForLocalize)
                    {
                        return AddMapping(DefinitionVst, DesugarLocalizable(DefinitionVst, *MessageKeyVst, MessageDefaultText, MaybeLocalizedType.AsRef(), Arguments, bIsFunction));
                    }
                    else
                    {
                        return AddMapping(DefinitionVst, DesugarLocalizableOld(DefinitionVst, *MessageKeyVst, MessageDefaultText, MaybeLocalizedType.AsRef(), LocalizedArgumentNameTypePairs, bIsFunction));
                    }
                }
                else if (bIsExternal)
                {
                    // silently allow this through, no need to desugar
                }
                else
                {
                    AppendGlitch(&DefinitionVst, VerseLegacy::EDiagnostic::ErrSemantic_LocalizesRhsMustBeString);
                    return AddMapping(DefinitionVst, uLang::TSRef<VerseInc::CExprError>::New());
                }
            }
        }

        return nullptr;
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarDefinition(const Vst::Definition& DefinitionVst)
    {
        Vst::TNodeRef<Vst::Node> LhsVst = DefinitionVst.GetOperandLeft();
        Vst::TNodeRef<Vst::Node> RhsVst = DefinitionVst.GetOperandRight();
        uLang::TSPtr<VerseInc::CExpressionBase> Element;
        uLang::TSPtr<VerseInc::CExpressionBase> ValueDomain;
        VerseInc::SAstName               Name;

        uLang::TSPtr<VerseInc::CExpressionBase> LocalizableDefinition = TryDesugarLocalizable(DefinitionVst);

        if (LocalizableDefinition != nullptr)
        {
            return LocalizableDefinition.AsRef();
        }

        if (const Vst::TypeSpec* LhsTypeSpec = LhsVst->AsNullable<Vst::TypeSpec>())
        {
            if (LhsTypeSpec->HasLhs())
            {
                // Definition is `x:t = y`
                Element = DesugarMaybeNamed(*LhsTypeSpec->GetLhs(), Name);
            }
            ValueDomain = DesugarExpressionVst(*LhsTypeSpec->GetRhs());
        }
        else
        {
            // Definition is `x := y`
            Element = DesugarMaybeNamed(*LhsVst, Name);
        }
        uLang::TSRef<VerseInc::CExpressionBase> Value = DesugarClauseAsExpression(*RhsVst);
        if (!Name.IsNull() && !ValueDomain)
        {
            // Looks like a named argument - matched `_Parameter` will be set later in semantic analysis
            return AddMapping(DefinitionVst, uLang::TSRef<VerseInc::CExprMakeNamed>::New(Name, uLang::Move(Element), uLang::Move(Value)));
        }
        uLang::TSRef<VerseInc::CExprDefinition> DefinitionAst = uLang::TSRef<VerseInc::CExprDefinition>::New(uLang::Move(Element), uLang::Move(ValueDomain), uLang::Move(Value));
        if (!Name.IsNull())
        {
            // Looks like a named parameter
            DefinitionAst->SetName(Name);
        }
        return AddMapping(DefinitionVst, uLang::Move(DefinitionAst));
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarAssignment(const Vst::Assignment& AssignmentVst)
    {
        Vst::TNodeRef<Vst::Node> LhsVst = AssignmentVst.GetOperandLeft();
        Vst::TNodeRef<Vst::Node> RhsVst = AssignmentVst.GetOperandRight();
        Vst::Assignment::EOp Op = RhsVst->GetTag<Vst::Assignment::EOp>();
        // Desugar the LHS and RHS subexpressions.
        uLang::TSRef<VerseInc::CExpressionBase> LhsAst = DesugarExpressionVst(*LhsVst);
        uLang::TSRef<VerseInc::CExpressionBase> RhsAst = DesugarClauseAsExpression(*RhsVst);
        return AddMapping(AssignmentVst, uLang::TSRef<VerseInc::CExprAssignment>::New(Op, uLang::Move(LhsAst), uLang::Move(RhsAst)));
    }
    
    uLang::TSRef<VerseInc::CExpressionBase> DesugarBinaryOpLogicalAndOr(const Vst::Node& VstNode)
    {
        const Vst::NodeType ThisNodeType = VstNode.GetElementType();
        const bool bIsLogicalOr = ThisNodeType == Vst::NodeType::BinaryOpLogicalOr;
        const bool bIsLogicalAnd = ThisNodeType == Vst::NodeType::BinaryOpLogicalAnd;
        const int32_t NumChildren = VstNode.GetChildCount();
        if (NumChildren == 0)
        {
            AppendGlitch(&VstNode, VerseLegacy::EDiagnostic::ErrSemantic_BinaryOpNoOperands);
            return AddMapping(VstNode, uLang::TSRef<VerseInc::CExprError>::New(/*bCanFail=*/true));
        }

        // Convert the flat operand list into a right-recursive binary tree: (0 (1 (2 3)))

        // Start with the rightmost child
        const Vst::Node* RHSNode = VstNode.GetChildren().Last().Get();
        uLang::TSRef<VerseInc::CExpressionBase> Result = DesugarExpressionVst(*RHSNode);

        // Then loop back and build expression tree
        for (int i = NumChildren - 2; i >= 0; --i)
        {
            // Evaluate LHS expression
            const Vst::Node* LHSNode = VstNode.GetChildren()[i].Get();
            uLang::TSRef<VerseInc::CExpressionBase> LHS = DesugarExpressionVst(*LHSNode);

            // Build expression node
            if (bIsLogicalAnd)
            {
                Result = uLang::TSRef<VerseInc::CExprShortCircuitAnd>::New(uLang::Move(LHS), uLang::Move(Result));
            }
            else if (bIsLogicalOr)
            {
                Result = uLang::TSRef<VerseInc::CExprShortCircuitOr>::New(uLang::Move(LHS), uLang::Move(Result));
            }
            else
            {
                ULANG_UNREACHABLE();
            }
        }

        // RHS contains the final expression tree for this node
        return AddMapping(VstNode, uLang::Move(Result));
    }
    
    uLang::TSRef<VerseInc::CExpressionBase> DesugarPrefixOpLogicalNot(const Vst::PrefixOpLogicalNot& PrefixOpLogicalNotNode)
    {
        if (PrefixOpLogicalNotNode.GetChildCount() == 0)
        {
            AppendGlitch(&PrefixOpLogicalNotNode, VerseLegacy::EDiagnostic::ErrSemantic_PrefixOpNoOperand);
            return AddMapping(PrefixOpLogicalNotNode, uLang::TSRef<VerseInc::CExprError>::New(/*bCanFail=*/true));
        }
        else
        {
            const Vst::Node* OperandVst = PrefixOpLogicalNotNode.GetChildren()[0];
            uLang::TSRef<VerseInc::CExpressionBase> OperandAst = DesugarExpressionVst(*OperandVst);
            return AddMapping(PrefixOpLogicalNotNode, uLang::TSRef<VerseInc::CExprLogicalNot>::New(uLang::Move(OperandAst)));
        }
    }
    
    uLang::TSRef<VerseInc::CExpressionBase> DesugarBinaryOpCompare(const Vst::BinaryOpCompare& BinaryOpCompareNode)
    {
        const int32_t NumChildren = BinaryOpCompareNode.GetChildCount();
        if (NumChildren != 2)
        {
            AppendGlitch(&BinaryOpCompareNode, VerseLegacy::EDiagnostic::ErrSemantic_BinaryOpExpectedTwoOperands);
            return AddMapping(BinaryOpCompareNode, uLang::TSRef<VerseInc::CExprError>::New(/*bCanFail=*/true));
        }
        else
        {
            const Vst::Node* LhsNode = BinaryOpCompareNode.GetChildren()[0].Get();
            uLang::TSRef<VerseInc::CExpressionBase> Lhs = DesugarExpressionVst(*LhsNode);
            
            // Get RHS operand
            const Vst::Node* RhsNode = BinaryOpCompareNode.GetChildren()[1].Get();
            uLang::TSRef<VerseInc::CExpressionBase> Rhs = DesugarExpressionVst(*RhsNode);

            uLang::TSRef<VerseInc::CExprMakeTuple> Argument = uLang::TSRef<VerseInc::CExprMakeTuple>::New(uLang::Move(Lhs), uLang::Move(Rhs));
            Argument->SetNonReciprocalMappedVstNode(RefTo(&BinaryOpCompareNode));
            uLang::TSRef<VerseInc::CExpressionBase> Result = AddMapping(BinaryOpCompareNode, uLang::TSRef<VerseInc::CExprComparison>::New(
                RhsNode->GetTag<Vst::BinaryOpCompare::op>(),
                Argument));
            return Result;
        }
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarBinaryOp(const Vst::BinaryOp& BinaryOpNode)
    {
        using EOp = Vst::BinaryOp::op;

        const int32_t NumChildren = BinaryOpNode.GetChildCount();
        if (NumChildren == 0)
        {
            AppendGlitch(&BinaryOpNode, VerseLegacy::EDiagnostic::ErrSemantic_BinaryOpNoOperands);
            return AddMapping(BinaryOpNode, uLang::TSRef<VerseInc::CExprError>::New());
        }

        // Get our first LHS operand
        const Vst::Node* LHSNode = BinaryOpNode.GetChildren()[0].Get();
        uLang::TSPtr<VerseInc::CExpressionBase> LhsPtr;
        

        bool bHasLeadingOperator = false; 
        if (LHSNode->GetElementType() == Vst::NodeType::Operator && BinaryOpNode.GetChildCount() > 1)
        {
            bHasLeadingOperator = true;

            const Vst::Node* OperatorNode = BinaryOpNode.GetChildren()[0].Get();
            const Vst::Node* OprandNode = BinaryOpNode.GetChildren()[1].Get();

            const uLang::CUTF8String& OpString = OperatorNode->As<Vst::Operator>().GetSourceText();
            uLang::TSRef<VerseInc::CExpressionBase> Result = DesugarExpressionVst(*OprandNode);
            if (OpString[0] == u'-')
            {
                Result = uLang::TSRef<VerseInc::CExprUnaryArithmetic>::New(VerseInc::CExprUnaryArithmetic::EOp::Negate, uLang::Move(Result));
                LhsPtr = AddMapping(BinaryOpNode, uLang::Move(Result));
            }
            else
            {
                LhsPtr = uLang::Move(Result);
            }
        }
        else
        {
            // Get our first LHS operand
            LhsPtr = DesugarExpressionVst(*LHSNode);
        }


        uLang::TSRef<VerseInc::CExpressionBase> Lhs = LhsPtr.AsRef();

        auto HandleMalformedVst = [&Lhs](uLang::TSRef<VerseInc::CExpressionBase>&& Rhs)
        {
            uLang::TSRef<VerseInc::CExprError> ErrorExpr = uLang::TSRef<VerseInc::CExprError>::New();
            ErrorExpr->AppendChild(uLang::Move(Lhs));
            ErrorExpr->AppendChild(uLang::Move(Rhs));
            Lhs = uLang::Move(ErrorExpr);
        };

        // Then loop and build expression tree
        for (int i = bHasLeadingOperator ? 2 : 1; i < NumChildren; i += 2)
        {
            const Vst::Node* OperatorNode = BinaryOpNode.GetChildren()[i].Get();

            ULANG_ENSUREF(OperatorNode->GetTag<EOp>() == EOp::Operator, "Malformed binary op node, expecting an operator. ");
            if (ULANG_ENSUREF(i + 1 < NumChildren, "Malformed binary Op node, no trailing operand."))
            {
                const Vst::Node* RhsOperandNode = BinaryOpNode.GetChildren()[i + 1].Get();
                ULANG_ENSUREF(RhsOperandNode->GetTag<EOp>() == EOp::Operand, "Malformed binary op node, expecting an operand.");
                uLang::TSRef<VerseInc::CExpressionBase> Rhs = DesugarExpressionVst(*RhsOperandNode);

                if (OperatorNode->GetElementType() == Vst::NodeType::Operator)
                {
                    const uLang::CUTF8String& OpString = OperatorNode->As<Vst::Operator>().GetSourceText();
                    if (OpString.ByteLen() == 1)
                    {
                        VerseInc::CExprBinaryArithmetic::EOp ArithmeticOp;
                        if(BinaryOpNode.GetElementType() == Vst::NodeType::BinaryOpAddSub)
                            ArithmeticOp = (OpString[0] == u'+')
                            ? VerseInc::CExprBinaryArithmetic::EOp::Add
                            : VerseInc::CExprBinaryArithmetic::EOp::Sub;
                        else if(BinaryOpNode.GetElementType() == Vst::NodeType::BinaryOpMulDivInfix)
                            ArithmeticOp = (OpString[0] == u'*')
                            ? VerseInc::CExprBinaryArithmetic::EOp::Mul
                            : VerseInc::CExprBinaryArithmetic::EOp::Div;
                        else 
                            ULANG_UNREACHABLE();
                        uLang::TSRef<VerseInc::CExprMakeTuple> Argument = uLang::TSRef<VerseInc::CExprMakeTuple>::New(uLang::Move(Lhs), uLang::Move(Rhs));
                        Argument->SetNonReciprocalMappedVstNode(RefTo(OperatorNode));
                        Lhs = AddMapping(*OperatorNode, uLang::TSRef<VerseInc::CExprBinaryArithmetic>::New(
                            ArithmeticOp,
                            Argument));
                    }
                    else
                    {
                        HandleMalformedVst(uLang::Move(Rhs));
                    }
                }
                else if (OperatorNode->GetElementType() == Vst::NodeType::Identifier)
                {
                    uLang::TSRef<VerseInc::CExprMakeTuple> Argument = uLang::TSRef<VerseInc::CExprMakeTuple>::New(uLang::Move(Lhs), uLang::Move(Rhs));
                    Argument->SetNonReciprocalMappedVstNode(RefTo(OperatorNode));
                    uLang::TSRef<VerseInc::CExprInvocation> Invocation = uLang::TSRef<VerseInc::CExprInvocation>::New(Argument);
                    const VerseInc::SAstName OperatorSymbol = VerifyAddSymbol(OperatorNode, uLang::CUTF8String("operator'%s'", OperatorNode->As<Vst::Identifier>().GetSourceCStr()));
                    Invocation->SetCallee(uLang::TSRef<VerseInc::CExprIdentifierUnresolved>::New(OperatorSymbol));
                    Lhs = AddMapping(*OperatorNode, uLang::Move(Invocation));
                }
                else
                {
                    HandleMalformedVst(uLang::Move(Rhs));
                }
            }
        }

        // LHS contains the final expression tree for this node
        return uLang::Move(Lhs);
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarBinaryOpRange(const Vst::BinaryOpRange& BinaryOpRange)
    {
        uLang::TSRef<VerseInc::CExpressionBase> Lhs = DesugarExpressionVst(*BinaryOpRange.GetChildren()[0]);
        uLang::TSRef<VerseInc::CExpressionBase> Rhs = DesugarExpressionVst(*BinaryOpRange.GetChildren()[1]);
        return AddMapping(BinaryOpRange, uLang::TSRef<VerseInc::CExprMakeRange>::New(uLang::Move(Lhs), uLang::Move(Rhs)));
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarBinaryOpArrow(const Vst::BinaryOpArrow& BinaryOpArrow)
    {
        uLang::TSRef<VerseInc::CExpressionBase> Lhs = DesugarExpressionVst(*BinaryOpArrow.GetChildren()[0]);
        uLang::TSRef<VerseInc::CExpressionBase> Rhs = DesugarExpressionVst(*BinaryOpArrow.GetChildren()[1]);
        return AddMapping(BinaryOpArrow, uLang::TSRef<VerseInc::CExprArrow>::New(uLang::Move(Lhs), uLang::Move(Rhs)));
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarMaybeNamed(const Vst::Node& VstNode, VerseInc::SAstName& Name)
    {
        if ((VstNode.GetElementType() == Vst::NodeType::PrePostCall) && (VstNode.GetChildCount() >= 2))
        {
            const Vst::Node* VarChild0 = VstNode.GetChildren()[0];
            const Vst::Node* VarChild1 = VstNode.GetChildren()[1];

            // No qualified named parameters yet
            if ((VarChild0->GetTag<Vst::PrePostCall::Op>() == Vst::PrePostCall::Op::Option)
                && (VarChild0->GetElementType() == Vst::NodeType::Clause)
                && (VarChild1->GetTag<Vst::PrePostCall::Op>() == Vst::PrePostCall::Op::Expression)
                && (VarChild1->GetElementType() == Vst::NodeType::Identifier))
            {
                const Vst::Identifier& Identifier = VarChild1->As<Vst::Identifier>();
                if (Identifier.IsQualified())
                {
                    AppendGlitch(
                        Identifier.GetQualification(),
                        VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
                        "Qualifiers are not yet supported on named parameters.");
                }

                Name = VerifyAddSymbol(VarChild1, Identifier.GetSourceText());
                // Skip the option clause so option not created and track as explicitly ?named parameter or argument
                uLang::TSRef<VerseInc::CExpressionBase> NamedExpr = DesugarPrePostCall(VstNode.As<Vst::PrePostCall>(), 1);
                // As DesugarExpressionVst
                if (VstNode.HasAttributes())
                {
                    NamedExpr->_Attributes = DesugarAttributes(VstNode.GetAux()->GetChildren());
                }
                return NamedExpr;
            }
        }
        return DesugarExpressionVst(VstNode);
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarTypeSpec(const Vst::TypeSpec& TypeSpecVst)
    {
        uLang::TSPtr<VerseInc::CExpressionBase> Lhs = nullptr;
        VerseInc::SAstName Name;

        if (TypeSpecVst.HasLhs())
        {
            Lhs = DesugarMaybeNamed(*TypeSpecVst.GetLhs(), Name);
        }
        uLang::TSRef<VerseInc::CExpressionBase> Rhs = DesugarExpressionVst(*TypeSpecVst.GetRhs());

        uLang::TSPtr<VerseInc::CExpressionBase> NoDefaultValue = nullptr;

        // Create a VerseInc::CExprDefinition AST node.
        uLang::TSRef<VerseInc::CExprDefinition> DefinitionAst = uLang::TSRef<VerseInc::CExprDefinition>::New(uLang::Move(Lhs), uLang::Move(Rhs), uLang::Move(NoDefaultValue));

        if (!Name.IsNull())
        {
            DefinitionAst->SetName(Name);
        }
        
        // Desugar the type-spec's attributes.
        if (TypeSpecVst.HasAttributes())
        {
            DefinitionAst->_Attributes = DesugarAttributes(TypeSpecVst.GetAux()->GetChildren());
        }

        return AddMapping(TypeSpecVst, uLang::Move(DefinitionAst));
    }
    
    uLang::TSRef<VerseInc::CExpressionBase> DesugarCall(bool bCalledWithBrackets, const Vst::Clause& CallArgs, uLang::TSRef<VerseInc::CExpressionBase>&& Callee)
    {
        // Create an invocation AST node.
        return AddMapping(CallArgs, uLang::TSRef<VerseInc::CExprInvocation>::New(
            bCalledWithBrackets 
            ? VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets 
            : VerseInc::CExprInvocation::EBracketingStyle::Parentheses,
            uLang::Move(Callee),
            DesugarExpressionListAsExpression(CallArgs, CallArgs.GetForm(), false)));
    }

    // The children before FirstChild are not looked at.
    uLang::TSRef<VerseInc::CExpressionBase> DesugarPrePostCall(const Vst::PrePostCall& Ppc, int32_t FirstChild = 0)
    {
        using PpcOp = Vst::PrePostCall::Op;

        const int32_t NumPpcNodes = Ppc.GetChildCount();

        const int32_t ExpressionIndex = [&]()
        {
            for (int32_t i = FirstChild; i < NumPpcNodes; i += 1)
            {
                const Vst::Node* PpcChildNode = Ppc.GetChildren()[i];
                if (PpcChildNode->GetTag<PpcOp>() == PpcOp::Expression)
                {
                    return i;
                }
            }

            ULANG_ERRORF("Malformed Vst : DotIndent cannot be a prefix.");
            return -1;
        }();

        //~~~~ HANDLE POSTFIXES ~~~~~~~~~~~~~~~~
        uLang::TSPtr<VerseInc::CExpressionBase> Lhs;
        for (int32_t i = ExpressionIndex; i < NumPpcNodes; i += 1)
        {
            const Vst::Node& PpcChildNode     = *Ppc.GetChildren()[i];
            switch (PpcChildNode.GetTag<PpcOp>())
            {
            case PpcOp::Expression:
            {
                Lhs = DesugarExpressionVst(PpcChildNode);
            }
            break;
            // Handle <expr>?
            case PpcOp::Option:
            {
                ULANG_ASSERTF(Lhs, "Expected expr on LHS of QMark");
                Lhs = AddMapping(PpcChildNode, uLang::TSRef<VerseInc::CExprQueryValue>::New(uLang::Move(Lhs.AsRef())));
            }
            break;
            case PpcOp::Pointer:
            {
                ULANG_ASSERTF(Lhs, "Expected expr on LHS of Hat");
                Lhs = AddMapping(PpcChildNode, uLang::TSRef<VerseInc::CExprPointerToReference>::New(uLang::Move(Lhs.AsRef())));
            }
            break;
            case PpcOp::DotIdentifier:
            {
                ULANG_ASSERTF(Lhs, "Expected expr on LHS of DotIdentifier");
                const Vst::Identifier& IdentifierNode = PpcChildNode.As<Vst::Identifier>();
                Lhs = DesugarIdentifier(IdentifierNode, uLang::Move(Lhs));
                if (IdentifierNode.HasAttributes())
                {
                    Lhs->_Attributes = DesugarAttributes(IdentifierNode.GetAux()->GetChildren());
                }
            }
            break;
            case PpcOp::SureCall:
            case PpcOp::FailCall:
            {
                ULANG_ASSERTF(Lhs, "Expected expr on LHS of call");
                Lhs = DesugarCall(
                    PpcChildNode.GetTag<PpcOp>() == PpcOp::FailCall,
                    PpcChildNode.As<Vst::Clause>(),   // Arguments
                    uLang::Move(Lhs.AsRef())                 // Receiver expression
                );
            }
            break;
            default: ULANG_ERRORF("Unknown PrePostCall tag!"); break;
            }
        }
        

        uLang::TSRef<VerseInc::CExpressionBase> Rhs = uLang::Move(Lhs.AsRef());

        //~~~~ HANDLE PREFIXES ~~~~~~~~~~~~~~~~~
        // If ExpressionIndex > FirstChild, this expression has prefix subexpressions.
        if (ExpressionIndex > FirstChild)
        {
            // Prefixes are handles right to left.
            // We start with the expression, and work our way to the left, applying
            // whatever modifier we might encounter.
            // e.g. Given `?[]Item` we would have the following `RhsType`
            //   1. RhsType = Item
            //   2. RhsType = []RhsType = []Item  a.k.a array of items
            //   3. RhsType = ?RhsType  = ?[]Item a.k.a. option array of items

            //@jira SOL-998 : This use-case needs to be updated
            for (int32_t i = ExpressionIndex-1; i >= FirstChild; i -= 1)
            {
                const Vst::TNodeRef<Vst::Node>& PpcChildNode = Ppc.GetChildren()[i];
                switch (PpcChildNode->GetTag<PpcOp>())
                {
                case PpcOp::Expression: { ULANG_ERRORF("Expression should have been processed by the 'HANDLE POSTFIXES' above."); } break;
                case PpcOp::DotIdentifier: { ULANG_ERRORF("Malformed Vst : DotIndent cannot be a prefix."); } break;
                case PpcOp::Pointer:
                {
                    AppendGlitch(
                        PpcChildNode.Get(),
                        VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
                        uLang::CUTF8String("Non-unique pointers are not supported yet"));
                    
                    Rhs = AddMapping(*PpcChildNode, uLang::TSRef<VerseInc::CExprError>::New());
                }
                break;
                case PpcOp::Option:
                {
                    Rhs = AddMapping(*PpcChildNode, uLang::TSRef<VerseInc::CExprOptionTypeFormer>::New(uLang::Move(Rhs)));
                }
                break;
                case PpcOp::FailCall:
                {
                    if (PpcChildNode->GetChildCount())
                    {
                        // Desugar the key expressions.
                        ULANG_ASSERTF(PpcChildNode->IsA<Vst::Clause>(), "Expected prefix [] operand to be a clause");
                        Vst::Clause& LhsClause = PpcChildNode->As<Vst::Clause>();
                        uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>> LhsAsts;
                        for (const Vst::TNodeRef<Vst::Node>& LhsVst : LhsClause.GetChildren())
                        {
                            LhsAsts.Add(DesugarExpressionVst(*LhsVst));
                        }

                        Rhs = AddMapping(*PpcChildNode, uLang::TSRef<VerseInc::CExprMapTypeFormer>::New(uLang::Move(LhsAsts), uLang::Move(Rhs)));
                    }
                    else
                    {
                        Rhs = AddMapping(*PpcChildNode, uLang::TSRef<VerseInc::CExprArrayTypeFormer>::New(uLang::Move(Rhs)));
                    }
                }
                break;
                case PpcOp::SureCall:
                {
                    AppendGlitch(
                        PpcChildNode.Get(),
                        VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
                        uLang::CUTF8String("Unsupported: prefix'()' not supported yet"));
                    
                    Rhs = AddMapping(*PpcChildNode, uLang::TSRef<VerseInc::CExprError>::New());
                }
                break;
                default: ULANG_UNREACHABLE();
                }
            }
        }

        return uLang::Move(Rhs);
    }
    
    uLang::TSRef<VerseInc::CExpressionBase> DesugarIdentifier(const Vst::Identifier& IdentifierNode, uLang::TSPtr<VerseInc::CExpressionBase>&& Context = nullptr)
    {
        if (IdentifierNode.IsQualified())
        {
            if (IdentifierNode.GetChildCount() > 1)
            {
                AppendGlitch(IdentifierNode.GetChildren()[0], VerseLegacy::EDiagnostic::ErrSemantic_ExpectedSingleExpression, "Only one qualifying expression is allowed.");
                return AddMapping(*IdentifierNode.GetChildren()[0], uLang::TSRef<VerseInc::CExprError>::New());
            }

            const VerseInc::SAstName Symbol = VerifyAddSymbol(&IdentifierNode, IdentifierNode.GetSourceText());
            uLang::TSRef<VerseInc::CExpressionBase> QualifierAst = DesugarExpressionVst(*IdentifierNode.GetQualification());
            return AddMapping(IdentifierNode, uLang::TSRef<VerseInc::CExprIdentifierUnresolved>::New(Symbol, uLang::Move(Context), uLang::Move(QualifierAst)));
        }
        else
        {
            const VerseInc::SAstName Symbol = VerifyAddSymbol(&IdentifierNode, IdentifierNode.GetSourceText());
            return AddMapping(IdentifierNode, uLang::TSRef<VerseInc::CExprIdentifierUnresolved>::New(Symbol, uLang::Move(Context)));
        }
    }
    
    uLang::TSRef<VerseInc::CExpressionBase> DesugarFlowIf(const Vst::FlowIf& IfNode)
    {
        // All `if` nodes will have clause block children though they may be empty
        // The simplest forms that can get past the parser (though will have semantic issues) is `if:` and `if ():`
        const int32_t         NumChildren = IfNode.GetChildCount();
        const Vst::NodeArray& Clauses     = IfNode.GetChildren();

        // First, desugar the optional final else clause.
        uLang::TSPtr<VerseInc::CExpressionBase> Result;
        int32_t Index = NumChildren - 1;
        if (Clauses[Index]->GetTag<Vst::FlowIf::ClauseTag>() == Vst::FlowIf::ClauseTag::else_body)
        {
            Result = DesugarClauseAsCodeBlock(Clauses[Index]->As<Vst::Clause>());
            --Index;
        }
        
        // Desugar pairs of clauses into nested VerseInc::CExprIf nodes.
        // Must be in this order:
        //   - if identifier   ]
        //   - condition block  |- Repeating
        //   - [then block]    ]
        //   - [else block]    -- Optional last node
        // Loop in reverse order, with the first corresponding to the outermost VerseInc::CExprIf.
        while(Index >= 0)
        {
            switch(Clauses[Index]->GetTag<Vst::FlowIf::ClauseTag>())
            {
            case Vst::FlowIf::ClauseTag::if_identifier:
            {
                Index--;
                break;
            }
            case Vst::FlowIf::ClauseTag::then_body:
            {
                ULANG_ASSERTF(Index > 1, "Clause of FlowIf node is unexpectedly a then clause");
                if (Clauses[Index-1]->GetTag<Vst::FlowIf::ClauseTag>() != Vst::FlowIf::ClauseTag::condition)
                {
                    AppendGlitch(Clauses[Index-1], VerseLegacy::EDiagnostic::ErrSemantic_MalformedConditional, "Expected condition.");
                    uLang::TSRef<VerseInc::CExprError> ErrorNode = uLang::TSRef<VerseInc::CExprError>::New();
                    ErrorNode->AppendChild(uLang::Move(Result));
                    Result = uLang::Move(ErrorNode);
                    --Index;
                }
                else
                {
                    const Vst::Clause& Condition = Clauses[Index-1]->As<Vst::Clause>();
                    uLang::TSRef<VerseInc::CExprCodeBlock> ConditionCodeBlock = DesugarClauseAsCodeBlock(Condition);

                    const Vst::Clause& ThenClause = Clauses[Index]->As<Vst::Clause>();
                    uLang::TSRef<VerseInc::CExprCodeBlock> ThenCodeBlock = DesugarClauseAsCodeBlock(ThenClause);
            
                    Result = uLang::TSRef<VerseInc::CExprIf>::New(uLang::Move(ConditionCodeBlock), uLang::Move(ThenCodeBlock), uLang::Move(Result));
                    Index -= 2;
                }

                break;
            }
            case Vst::FlowIf::ClauseTag::condition:
            {
                ULANG_ASSERTF(Index > 0, "Clause of FlowIf node is unexpectedly a condition clause");
                ULANG_ASSERTF(Clauses[Index-1]->GetTag<Vst::FlowIf::ClauseTag>() == Vst::FlowIf::ClauseTag::if_identifier, "if_identifier clause of FlowIf should precede the condition clause");
                const Vst::Clause& Condition = Clauses[Index]->As<Vst::Clause>();
                uLang::TSRef<VerseInc::CExprCodeBlock> ConditionCodeBlock = DesugarClauseAsCodeBlock(Condition);
                --Index;

                Result = uLang::TSRef<VerseInc::CExprIf>::New(uLang::Move(ConditionCodeBlock), nullptr, uLang::Move(Result));

                break;
            }
            case Vst::FlowIf::ClauseTag::else_body:
            {
                AppendGlitch(
                    Clauses[Index],
                    VerseLegacy::EDiagnostic::ErrSemantic_MalformedConditional,
                    "Expected then clause or condition while parsing `if`.");
                uLang::TSRef<VerseInc::CExprError> ErrorNode = uLang::TSRef<VerseInc::CExprError>::New();
                ErrorNode->AppendChild(uLang::Move(Result));
                Result = uLang::Move(ErrorNode);
                Index -= 2;
                break;
            }
            default:
                ULANG_UNREACHABLE();
            };
        };
        
        return AddMapping(IfNode, uLang::Move(Result.AsRef()));
    }
    
    uLang::TSRef<VerseInc::CExpressionBase> DesugarIntLiteral(const Vst::IntLiteral& IntLiteralNode)
    {
        // Parsed as AnalyzeNumberLiteral of the legacy compiler does
        const bool bUseLegacyOctal = _EffectiveVerseVersion < VerseLegacy::Verse::Version::NoOctalLiterals;
        const VerseLegacy::SParsedIntegerLiteral Parsed = VerseLegacy::ParseIntegerLiteralSourceText(IntLiteralNode.GetSourceText().AsCString(), bUseLegacyOctal);

        uLang::TSRef<VerseInc::CExprNumber> Number = uLang::TSRef<VerseInc::CExprNumber>::New();
        Number->_Magnitude = Parsed.Magnitude;
        Number->_bOverflowed = Parsed.bOverflowed;
        Number->_bLegacyOctalUsed = Parsed.bLegacyOctalUsed;
        return AddMapping(IntLiteralNode, uLang::Move(Number));
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarFloatLiteral(const Vst::FloatLiteral& FloatLiteralNode)
    {
        uLang::TSRef<VerseInc::CExprNumber> Number = uLang::TSRef<VerseInc::CExprNumber>::New();
        Number->_bIsFloat = true;
        Number->_FloatFormat = FloatLiteralNode._Format;

        // Parsed as AnalyzeNumberLiteral of the legacy compiler does, which reports the other formats
        if (FloatLiteralNode._Format == Vst::FloatLiteral::EFormat::F64)
        {
            errno = 0;
            char* StringEnd = nullptr;
            const double Value = ::strtod(FloatLiteralNode.GetSourceText().AsCString(), &StringEnd);

            // Underflow is ignored
            if (errno == ERANGE && std::isinf(Value))
            {
                Number->_bFloatOutOfRange = true;
            }
            else
            {
                Number->_FloatValue = Value;
            }
        }
        return AddMapping(FloatLiteralNode, uLang::Move(Number));
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarCharLiteral(const Vst::CharLiteral& CharLiteralNode)
    {
        VerseInc::CExprChar::EType Type;
        switch (CharLiteralNode._Format)
        {
        case Vst::CharLiteral::EFormat::ASCII:
        case Vst::CharLiteral::EFormat::UTF8CodeUnit:
        case Vst::CharLiteral::EFormat::EscapedCode:
            Type = VerseInc::CExprChar::EType::UTF8CodeUnit;
            break;
        case Vst::CharLiteral::EFormat::UnicodeScalar:
        case Vst::CharLiteral::EFormat::UnicodeScalarCode:
            Type = VerseInc::CExprChar::EType::UnicodeCodePoint;
            break;
        default:
            ULANG_UNREACHABLE();
        }

        return AddMapping(CharLiteralNode, uLang::TSRef<VerseInc::CExprChar>::New(CharLiteralNode._Value, Type));
    }

    // The extra optional VstNode parameter is used when the string literal is created from a temporary StringLiteralNode. 
    uLang::TSRef<VerseInc::CExprString> DesugarStringLiteral(const Vst::StringLiteral& StringLiteralNode)
    {
        return AddMapping(StringLiteralNode, uLang::TSRef<VerseInc::CExprString>::New(StringLiteralNode.GetSourceText()));
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarPathLiteral(const Vst::PathLiteral& PathLiteralNode)
    {
        return AddMapping(PathLiteralNode, uLang::TSRef<VerseInc::CExprPath>::New(PathLiteralNode.GetSourceText()));
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarInterpolatedString(const Vst::InterpolatedString& InterpolatedStringNode)
    {
        const VerseInc::SAstName ToStringSymbol = AddName("ToString");

        uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>> DesugaredChildren;
        uLang::TSPtr<VerseInc::CExprString> TailString;
        for (const Vst::TNodeRef<Vst::Node>& ChildNode : InterpolatedStringNode.GetChildren())
        {
            if (Vst::StringLiteral* StringLiteral = ChildNode->AsNullable<Vst::StringLiteral>())
            {
                if (TailString)
                {
                    TailString->_String += StringLiteral->GetSourceText();
                }
                else
                {
                    uLang::TSRef<VerseInc::CExprString> StringLiteralAst = DesugarStringLiteral(*StringLiteral);
                    TailString = StringLiteralAst;
                    DesugaredChildren.Add(uLang::Move(StringLiteralAst));
                }
            }
            else if (Vst::Interpolant* Interpolant = ChildNode->AsNullable<Vst::Interpolant>())
            {
                const Vst::Clause& InterpolantArgClause = Interpolant->GetChildren()[0]->As<Vst::Clause>();
                uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>> DesugaredInterpolantArgs = DesugarExpressionList(InterpolantArgClause.GetChildren());

                // Ignore interpolants that only contained whitespace and comments.
                if (DesugaredInterpolantArgs.Num())
                {
                    if (DesugaredInterpolantArgs.Num() == 1 && DesugaredInterpolantArgs[0]->GetNodeType() == VerseInc::EAstNodeType::Literal_Char)
                    {
                        const VerseInc::CExprChar& Char = static_cast<const VerseInc::CExprChar&>(*DesugaredInterpolantArgs[0]);
                        if (TailString)
                        {
                            TailString->_String += Char.AsString();
                        }
                        else
                        {
                            uLang::TSRef<VerseInc::CExprString> StringLiteralAst = AddMapping(*Interpolant, uLang::TSRef<VerseInc::CExprString>::New(Char.AsString()));
                            TailString = StringLiteralAst;
                            DesugaredChildren.Add(uLang::Move(StringLiteralAst));
                        }
                    }
                    else
                    {
                        uLang::TSRef<VerseInc::CExpressionBase> ToStringArg = MakeExpressionFromExpressionList(uLang::Move(DesugaredInterpolantArgs), InterpolantArgClause.GetForm(), InterpolantArgClause, false);
                        uLang::TSRef<VerseInc::CExprInvocation> ToStringInvocation = uLang::TSRef<VerseInc::CExprInvocation>::New(
                            VerseInc::CExprInvocation::EBracketingStyle::Parentheses,
                            uLang::TSRef<VerseInc::CExprIdentifierUnresolved>::New(ToStringSymbol),
                            ToStringArg);
                        DesugaredChildren.Add(AddMapping(*Interpolant, uLang::Move(ToStringInvocation)));
                        TailString.Reset();
                    }
                }
            }
            else
            {
                AppendGlitch(ChildNode, VerseLegacy::EDiagnostic::ErrSemantic_Internal, uLang::CUTF8String("Unexpected InterpolatedString child node %s", Vst::GetNodeTypeName(ChildNode->GetElementType())));
            }
        }

        if (DesugaredChildren.Num() == 1)
        {
            return DesugaredChildren[0];
        }
        else if (DesugaredChildren.Num())
        {
            // Build a left-associated chain of `+` operations across the desugared children.
            uLang::TSRef<VerseInc::CExpressionBase> Result = uLang::Move(DesugaredChildren[0]);
            for (int32_t I = 1; I < DesugaredChildren.Num(); ++I)
            {
                uLang::TSRef<VerseInc::CExprMakeTuple> Argument = uLang::TSRef<VerseInc::CExprMakeTuple>::New(uLang::Move(Result), uLang::Move(DesugaredChildren[I]));
                Result = uLang::TSRef<VerseInc::CExprBinaryArithmetic>::New(VerseInc::CExprBinaryArithmetic::EOp::Add, uLang::Move(Argument));
            }
            return AddMapping(InterpolatedStringNode, uLang::Move(Result));
        }
        else
        {
            return AddMapping(InterpolatedStringNode, uLang::TSRef<VerseInc::CExprString>::New(""));
        }
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarLambda(const Vst::Lambda& LambdaVst)
    {
        uLang::TSRef<VerseInc::CExpressionBase> DomainAst = DesugarExpressionVst(*LambdaVst.GetChildren()[0]);
        uLang::TSRef<VerseInc::CExpressionBase> RangeAst = DesugarClauseAsExpression(*LambdaVst.GetChildren()[1]);
        return AddMapping(LambdaVst, uLang::TSRef<VerseInc::CExprFunctionLiteral>::New(uLang::Move(DomainAst), uLang::Move(RangeAst)));
    }
    
    uLang::TSRef<VerseInc::CExpressionBase> DesugarControl(const Vst::Control& ControlNode)
    {
        switch (ControlNode._Keyword)
        {
        case Vst::Control::EKeyword::Return:
            {
                uLang::TSPtr<VerseInc::CExpressionBase> ResultAst;
                if (ControlNode.GetChildCount() == 1)
                {
                    ResultAst = DesugarExpressionVst(*ControlNode.GetReturnExpression());
                }
                else if (ControlNode.GetChildCount() > 1)
                {
                    AppendGlitch(
                        &ControlNode,
                        VerseLegacy::EDiagnostic::ErrSemantic_UnexpectedNumberOfArguments,
                        "`return` may only have a single sub-expression when returning a result.");
                    return AddMapping(ControlNode, uLang::TSRef<VerseInc::CExprError>::New());
                }

                return AddMapping(ControlNode, uLang::TSRef<VerseInc::CExprReturn>::New(uLang::Move(ResultAst)));
            }
        case Vst::Control::EKeyword::Break:
            {
                if (ControlNode.GetChildCount() > 0)
                {
                    AppendGlitch(
                        &ControlNode,
                        VerseLegacy::EDiagnostic::ErrSemantic_UnexpectedNumberOfArguments,
                        "`break` may not have any sub-expressions - it does not return a result.");
                    return AddMapping(ControlNode, uLang::TSRef<VerseInc::CExprError>::New());
                }
                return AddMapping(ControlNode, uLang::TSRef<VerseInc::CExprBreak>::New());
            }
        case Vst::Control::EKeyword::Yield:
            AppendGlitch(&ControlNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented);
            return AddMapping(ControlNode, uLang::TSRef<VerseInc::CExprError>::New());
        case Vst::Control::EKeyword::Continue:
            AppendGlitch(&ControlNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented);
            return AddMapping(ControlNode, uLang::TSRef<VerseInc::CExprError>::New());
        default: 
            return AddMapping(ControlNode, uLang::TSRef<VerseInc::CExprError>::New());
        }  
    }
    
    uLang::TSRef<VerseInc::CExpressionBase> DesugarMacro(const Vst::Macro& MacroVst)
    {
        const int32_t NumMacroChildren = MacroVst.GetChildCount();

        const Vst::Node& MacroNameVst = *MacroVst.GetName();
        uLang::TSRef<VerseInc::CExprMacroCall> MacroCallAst = uLang::TSRef<VerseInc::CExprMacroCall>::New(DesugarExpressionVst(MacroNameVst), NumMacroChildren);

        // Populate the clauses in the macro
        for (int32_t i = 1; i < NumMacroChildren; i += 1)
        {
            Vst::Node& ThisMacroChild = *MacroVst.GetChildren()[i];
            if (!ThisMacroChild.IsA<Vst::Clause>())
            {
                AppendGlitch(MacroVst.GetChildren()[i].Get(), VerseLegacy::EDiagnostic::ErrSemantic_MalformedMacro,
                    "Malformed macro: expected a macro clause");
            }
            else
            {
                // Add clause and its children to the macro

                Vst::Clause& ThisClause = ThisMacroChild.As<Vst::Clause>();

                // Don't allow attributes on macro clauses, since they'll otherwise be thrown away at this point.
                if (ThisClause.HasAttributes())
                {
                    AppendGlitch(ThisClause.GetAux()->GetChildren()[0].Get(), VerseLegacy::EDiagnostic::ErrSemantic_AttributeNotAllowed);
                }

                const VerseInc::EMacroClauseTag ClauseTag = [&ThisClause, this]() {
                    using res_t = VerseLegacy::vsyntax::res_t;
                    switch (ThisClause.GetTag<res_t>())
                    {
                    case res_t::res_none:
                    case res_t::res_until: return VerseInc::EMacroClauseTag::None;
                    case res_t::res_of: return VerseInc::EMacroClauseTag::Of;
                    case res_t::res_do: return VerseInc::EMacroClauseTag::Do;

                    case res_t::res_if:
                    case res_t::res_else:
                    case res_t::res_upon:
                    case res_t::res_where:
                    case res_t::res_catch:
                    case res_t::res_then:
                    case res_t::res_return:
                    case res_t::res_yield:
                    case res_t::res_break:
                    case res_t::res_continue:
                    case res_t::res_at:
                    case res_t::res_var:
                    case res_t::res_set:
                    case res_t::res_and:
                    case res_t::res_or:
                    case res_t::res_not:
                        AppendGlitch(&ThisClause, VerseLegacy::EDiagnostic::ErrSemantic_MalformedMacro,
                            "Malformed macro: reserved word invalid in macro clause");
                        return VerseInc::EMacroClauseTag::None;
                    case res_t::res_max:
                    default:
                        AppendGlitch(&ThisClause, VerseLegacy::EDiagnostic::ErrSemantic_MalformedMacro,
                            "Malformed macro: Unknown keyword");
                        return VerseInc::EMacroClauseTag::None;
                    }
                }();

                uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>> ClauseExprs = DesugarExpressionList(ThisClause.GetChildren());

                MacroCallAst->AppendClause(VerseInc::CExprMacroCall::CClause(ClauseTag, ThisClause.GetForm(), uLang::Move(ClauseExprs)));

                if (ThisClause.HasAttributes())
                {
                    MacroCallAst->_Attributes += DesugarAttributes(ThisClause.GetAux()->GetChildren());
                }
            }
        }

        return AddMapping(MacroVst, uLang::Move(MacroCallAst));
    }

    uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>> DesugarExpressionList(const Vst::NodeArray& Expressions)
    {
        uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>> DesugaredExpressions;
        for (const Vst::Node* Child : Expressions)
        {
            // Ignore comments and markup in the subexpression list.
            if (!Child->IsA<Vst::Comment>() && !Child->IsA<Vst::Markup>())
            {
                DesugaredExpressions.Add(DesugarExpressionVst(*Child));
            }
        }
        return DesugaredExpressions;
    }

    uLang::TSRef<VerseInc::CExprMakeTuple> WrapExpressionListInTuple(uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>&& Expressions, const Vst::Node& OriginNode, bool bReciprocalVstMapping)
    {
        uLang::TSRef<VerseInc::CExprMakeTuple> Tuple = uLang::TSRef<VerseInc::CExprMakeTuple>::New(Expressions.Num());
        Tuple->SetSubExprs(uLang::Move(Expressions));
        if (bReciprocalVstMapping)
        {
            Tuple->SetMappedVstNode(RefTo(&OriginNode));
        }
        else
        {
            Tuple->SetNonReciprocalMappedVstNode(RefTo(&OriginNode));
        }
        return Tuple;
    }

    uLang::TSRef<VerseInc::CExprCodeBlock> WrapExpressionListInCodeBlock(uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>&& Expressions, const Vst::Node& OriginNode, bool bReciprocalVstMapping)
    {
        uLang::TSRef<VerseInc::CExprCodeBlock> Block = uLang::TSRef<VerseInc::CExprCodeBlock>::New(Expressions.Num());
        Block->SetSubExprs(uLang::Move(Expressions));
        if (bReciprocalVstMapping)
        {
            Block->SetMappedVstNode(RefTo(&OriginNode));
        }
        else
        {
            Block->SetNonReciprocalMappedVstNode(RefTo(&OriginNode));
        }
        return Block;
    }

    uLang::TSRef<VerseInc::CExpressionBase> MakeExpressionFromExpressionList(uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>&& DesugaredExpressions, Vst::Clause::EForm Form, const Vst::Node& OriginNode, bool bReciprocalVstMapping = true)
    {
        if (DesugaredExpressions.Num() == 1)
        {
            // If this is a single expression, return it directly.
            return DesugaredExpressions[0];
        }
        else if (Form == Vst::Clause::EForm::NoSemicolonOrNewline)
        {
            // If this is an empty or comma separated list, create a tuple for the subexpressions.
            return WrapExpressionListInTuple(uLang::Move(DesugaredExpressions), OriginNode, bReciprocalVstMapping);
        }
        else
        {
            // Otherwise, create a code block for the subexpressions.
            return WrapExpressionListInCodeBlock(uLang::Move(DesugaredExpressions), OriginNode, bReciprocalVstMapping);
        }
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarExpressionListAsExpression(const Vst::Node& Node, Vst::Clause::EForm Form, bool bReciprocalVstMapping = true)
    {
        return MakeExpressionFromExpressionList(DesugarExpressionList(Node.GetChildren()), Form, Node, bReciprocalVstMapping);
    }

    uLang::TSRef<VerseInc::CExprCodeBlock> DesugarClauseAsCodeBlock(const Vst::Clause& Clause)
    {
        uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>> DesugaredChildren = DesugarExpressionList(Clause.GetChildren());
        if (DesugaredChildren.Num() > 1 && Clause.GetForm() == Vst::Clause::EForm::NoSemicolonOrNewline)
        {
            // If there are multiple comma separated subexpressions, wrap them in a VerseInc::CExprMakeTuple that is
            // the sole subexpression of the resulting code block.
            uLang::TSRef<VerseInc::CExprMakeTuple> Tuple = WrapExpressionListInTuple(uLang::Move(DesugaredChildren), Clause, false);
            DesugaredChildren = {Tuple};
        }

        return WrapExpressionListInCodeBlock(uLang::Move(DesugaredChildren), Clause, true);
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarParens(const Vst::Parens& Parens)
    {
        return DesugarExpressionListAsExpression(Parens, Parens.GetForm());
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarCommas(const Vst::Commas& Commas)
    {
        uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>> DesugaredChildren = DesugarExpressionList(Commas.GetChildren());
        if (DesugaredChildren.Num() <= 1)
        {
            return MakeExpressionFromExpressionList(uLang::Move(DesugaredChildren), Vst::Clause::EForm::NoSemicolonOrNewline, Commas);
        }

        uLang::TSRef<VerseInc::CExprMakeTuple> Tuple = WrapExpressionListInTuple(uLang::Move(DesugaredChildren), Commas, true);

        // NOTE: (yiliang.siew) This preserves the mistake we shipped in `28.20` where mixed use of separators in
        // archetype instantiations wrapped the sub-expressions into an implicit `block`, but in other places, it
        // did not.
        if (_EffectiveVerseVersion >= VerseLegacy::Verse::Version::DontMixCommaAndSemicolonInBlocks
            || VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceDontMixCommaAndSemicolonInBlocks(_UploadedAtFNVersion))
        {
            return Tuple;
        }
        else
        {
            // NOTE: (yiliang.siew) This preserves the old legacy behaviour of potentially wrapping the expression in a
            // code block/tuple/returning a single expression directly.
            // This has implications on scoping (since blocks create their own scope and tuples do not) and how
            // definitions that might previously not have conflicted would conflict if we were not to do this.
            AppendGlitch(&Commas, VerseLegacy::EDiagnostic::WarnSemantic_StricterErrorCheck,
                "Mixing commas with semicolons/newlines in a clause wraps the comma-separated subexpressions in a 'block{...}' "
                "in the version of Verse you are targeting, but this behavior will change in a future version of Verse. You "
                "can preserve the current behavior in future versions of Verse by wrapping the comma-separated subexpressions "
                "in a block{...}.\n"
                "For example, instead of writing this:\n"
                "    A\n"
                "    B,\n"
                "    C\n"
                "Write this:\n"
                "    A\n"
                "    block:\n"
                "        B,\n"
                "        C");
            return WrapExpressionListInCodeBlock({ uLang::Move(Tuple) }, Commas, false);
        }
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarPlaceholder(const Vst::Placeholder& PlaceholderNode)
    {
        return AddMapping(PlaceholderNode, uLang::TSRef<VerseInc::CExprPlaceholder>::New());
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarEscape(const Vst::Escape& EscapeNode)
    {
        AppendGlitch(&EscapeNode, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "Escaped syntax is not yet supported.");
        return AddMapping(EscapeNode, uLang::TSRef<VerseInc::CExprError>::New());
    }

    // Null for a null node
    SVstNodeRef RefTo(const Vst::Node* VstNode) const
    {
        if (!VstNode)
        {
            return SVstNodeRef();
        }

        const uint64_t* Id = _IdByNode.Find(VstNode);
        ULANG_ASSERTF(Id != nullptr, "Expected a node of the snippet being desugared.");
        return SVstNodeRef{_VstHandle, *Id};
    }

    SVstNodeRef RefTo(const Vst::Node& VstNode) const
    {
        return RefTo(&VstNode);
    }

    VerseInc::SAstName AddName(const uLang::CUTF8StringView& Text)
    {
        return VerseInc::SAstName{_NamesHandle, _Result.Names.Add(Text)};
    }

    // The list is not finalized yet, so a name cannot open it.
    uLang::CUTF8StringView GetNameText(const VerseInc::SAstName& Name) const
    {
        ULANG_ASSERTF(Name.IsNull() || Name.List == _NamesHandle, "Expected a name of the snippet being desugared.");
        return _Result.Names.GetText(Name.Index);
    }

    // As uLang::CSymbolTable, which does not take a longer name
    VerseInc::SAstName VerifyAddSymbol(const Vst::Node* VstNode, const uLang::CUTF8StringView& Text)
    {
        if (Text.ByteLen() > static_cast<int32_t>(uLang::CSymbolTable::MaxSymbolLength))
        {
            AppendGlitch(VstNode, VerseLegacy::EDiagnostic::ErrSemantic_TooLongIdentifier);
            return AddName(Text.SubViewBegin(uLang::CSymbolTable::MaxSymbolLength-1));
        }
        return AddName(Text);
    }

    template<typename... ResultArgsType>
    void AppendGlitch(const Vst::Node* VstNode, ResultArgsType&&... ResultArgs)
    {
        _Diagnostics.AppendGlitch(VerseLegacy::SGlitchResult(uLang::ForwardArg<ResultArgsType>(ResultArgs)...), VerseLegacy::SGlitchLocus(VstNode));
    }
    
    template<typename ExpressionType>
    uLang::TSRef<ExpressionType> AddMapping(const Vst::Node& VstNode, uLang::TSRef<ExpressionType>&& AstNode)
    {
        AstNode->SetMappedVstNode(RefTo(&VstNode));
        return uLang::Move(AstNode);
    }
    
    uLang::TArray<VerseInc::SAttribute> DesugarAttributes(const uLang::TArray<Vst::TNodeRef<Vst::Node>>& AttributeVsts)
    {
        auto FilterAcceptAll = [](const Vst::Node&)->bool { return true; };

        return DesugarAttributesFiltered(AttributeVsts, FilterAcceptAll);
    }

    template<typename TPredicate>
    uLang::TArray<VerseInc::SAttribute> DesugarAttributesFiltered(const uLang::TArray<Vst::TNodeRef<Vst::Node>>& AttributeVsts, TPredicate FilterPredicate)
    {
        uLang::TArray<VerseInc::SAttribute> AttributeAsts;
        for (const Vst::TNodeRef<Vst::Node>& AttributeWrapperVst : AttributeVsts)
        {
            // the actual attribute node is wrapped in a dummy Clause (used to preserve comments
            // in the VST and tell us whether it's a prepend attribute or append specifier)
            ULANG_ASSERTF(AttributeWrapperVst->IsA<Vst::Clause>(), "attribute nodes are expected to be wrapped in a dummy Clause node with a single child");
            ULANG_ASSERTF(AttributeWrapperVst->GetChildCount() == 1, "attribute nodes are expected to be wrapped in a dummy Clause node with a single child");

            const Vst::Clause& AttributeClauseVst = AttributeWrapperVst->As<Vst::Clause>();

            VerseInc::SAttribute::EType AttributeType = VerseInc::SAttribute::EType::Attribute;
            switch(AttributeClauseVst.GetForm())
            {
            case Vst::Clause::EForm::IsPrependAttributeHolder:
                AttributeType = VerseInc::SAttribute::EType::Attribute;
                break;
            case Vst::Clause::EForm::IsAppendAttributeHolder:
                AttributeType = VerseInc::SAttribute::EType::Specifier;
                break;

            case Vst::Clause::EForm::Synthetic:
            case Vst::Clause::EForm::NoSemicolonOrNewline:
            case Vst::Clause::EForm::HasSemicolonOrNewline:
            case Vst::Clause::EForm::MarkupList:
            default:
                ULANG_UNREACHABLE();
                break;
            }

            const Vst::Node& AttributeExprVst = *AttributeClauseVst.GetChildren()[0];

            if (!AttributeExprVst.IsA<Vst::Markup>() && FilterPredicate(AttributeExprVst))
            {
                uLang::TSRef<VerseInc::CExpressionBase> AttributeExprAst = DesugarExpressionVst(AttributeExprVst);

                VerseInc::SAttribute AttributeAst{ AttributeExprAst, AttributeType };
                AttributeAsts.Add(uLang::Move(AttributeAst));
            }
        }
        return AttributeAsts;
    }

    uLang::TSRef<VerseInc::CAstNode> DesugarVst(const Vst::Node& VstNode)
    {
        const Vst::NodeType NodeType = VstNode.GetElementType();
        switch (NodeType)
        {
        case Vst::NodeType::Project:                    goto unexpected_node_type;
        case Vst::NodeType::Package:                    goto unexpected_node_type;
        case Vst::NodeType::Module:                     goto unexpected_node_type;
        case Vst::NodeType::Snippet:                    goto unexpected_node_type;
        case Vst::NodeType::Where:                      return DesugarWhere(static_cast<const Vst::Where&>(VstNode));
        case Vst::NodeType::Mutation:                   return DesugarMutation(static_cast<const Vst::Mutation&>(VstNode));
        case Vst::NodeType::Definition:                 return DesugarDefinition(static_cast<const Vst::Definition&>(VstNode));
        case Vst::NodeType::Assignment:                 return DesugarAssignment(static_cast<const Vst::Assignment&>(VstNode));
        case Vst::NodeType::BinaryOpLogicalOr:
        case Vst::NodeType::BinaryOpLogicalAnd:         return DesugarBinaryOpLogicalAndOr(VstNode);
        case Vst::NodeType::PrefixOpLogicalNot:         return DesugarPrefixOpLogicalNot(static_cast<const Vst::PrefixOpLogicalNot&>(VstNode));
        case Vst::NodeType::BinaryOpCompare:            return DesugarBinaryOpCompare(static_cast<const Vst::BinaryOpCompare&>(VstNode));
        case Vst::NodeType::BinaryOpAddSub:             return DesugarBinaryOp(static_cast<const Vst::BinaryOpAddSub&>(VstNode));
        case Vst::NodeType::BinaryOpMulDivInfix:        return DesugarBinaryOp(static_cast<const Vst::BinaryOpMulDivInfix&>(VstNode));
        case Vst::NodeType::BinaryOpRange:              return DesugarBinaryOpRange(static_cast<const Vst::BinaryOpRange&>(VstNode));
        case Vst::NodeType::BinaryOpArrow:              return DesugarBinaryOpArrow(static_cast<const Vst::BinaryOpArrow&>(VstNode));
        case Vst::NodeType::TypeSpec:                   return DesugarTypeSpec(static_cast<const Vst::TypeSpec&>(VstNode));
        case Vst::NodeType::PrePostCall:                return DesugarPrePostCall(static_cast<const Vst::PrePostCall&>(VstNode));
        case Vst::NodeType::Identifier:                 return DesugarIdentifier(static_cast<const Vst::Identifier&>(VstNode));
        case Vst::NodeType::Operator:                   goto unexpected_node_type; 
        case Vst::NodeType::FlowIf:                     return DesugarFlowIf(static_cast<const Vst::FlowIf&>(VstNode));
        case Vst::NodeType::IntLiteral:                 return DesugarIntLiteral(static_cast<const Vst::IntLiteral&>(VstNode));
        case Vst::NodeType::FloatLiteral:               return DesugarFloatLiteral(static_cast<const Vst::FloatLiteral&>(VstNode));
        case Vst::NodeType::CharLiteral:                return DesugarCharLiteral(static_cast<const Vst::CharLiteral&>(VstNode));
        case Vst::NodeType::StringLiteral:              return DesugarStringLiteral(static_cast<const Vst::StringLiteral&>(VstNode));
        case Vst::NodeType::PathLiteral:                return DesugarPathLiteral(static_cast<const Vst::PathLiteral&>(VstNode));
        case Vst::NodeType::Interpolant:                goto unexpected_node_type;
        case Vst::NodeType::InterpolatedString:         return DesugarInterpolatedString(static_cast<const Vst::InterpolatedString&>(VstNode));
        case Vst::NodeType::Lambda:                     return DesugarLambda(static_cast<const Vst::Lambda&>(VstNode));
        case Vst::NodeType::Control:                    return DesugarControl(static_cast<const Vst::Control&>(VstNode));
        case Vst::NodeType::Macro:                      return DesugarMacro(VstNode.As<Vst::Macro>());
        case Vst::NodeType::Clause:                     goto unexpected_node_type;
        case Vst::NodeType::Parens:                     return DesugarParens(static_cast<const Vst::Parens&>(VstNode));
        case Vst::NodeType::Commas:                     return DesugarCommas(static_cast<const Vst::Commas&>(VstNode));
        case Vst::NodeType::Placeholder:                return DesugarPlaceholder(static_cast<const Vst::Placeholder&>(VstNode));
        case Vst::NodeType::ParseError:                 goto unexpected_node_type;
        case Vst::NodeType::Escape:                     return DesugarEscape(static_cast<const Vst::Escape&>(VstNode));
        case Vst::NodeType::MarkupTag:                  goto unexpected_node_type;
        case Vst::NodeType::Markup:                     return WrapExpressionListInCodeBlock({}, VstNode, true);
        case Vst::NodeType::Comment:                    goto unexpected_node_type;
        default:
        unexpected_node_type:
            ULANG_ENSUREF(false, "Did not expect this node type (%s) in an expression context.", VstNode.GetElementName());
            return AddMapping(VstNode, uLang::TSRef<VerseInc::CExprError>::New()); // Return something so semantic analysis can continue
        }
    }

    uLang::TSRef<VerseInc::CExpressionBase> DesugarExpressionVst(const Vst::Node& VstNode)
    {
        uLang::TSRef<VerseInc::CAstNode> AstNode = DesugarVst(VstNode);
        if (AstNode->AsExpression())
        {
            uLang::TSRef<VerseInc::CExpressionBase> Expression = uLang::Move(AstNode.As<VerseInc::CExpressionBase>());
            if (VstNode.HasAttributes())
            {
                Expression->_Attributes = DesugarAttributes(VstNode.GetAux()->GetChildren());
            }
            return uLang::Move(Expression);
        }
        else
        {
            AppendGlitch(&VstNode, VerseLegacy::EDiagnostic::ErrSyntax_ExpectedExpression);
            uLang::TSRef<VerseInc::CExprError> ErrorExpr = uLang::TSRef<VerseInc::CExprError>::New();
            ErrorExpr->AppendChild(uLang::Move(AstNode));
            return AddMapping(VstNode, uLang::Move(ErrorExpr));
        }
    }

    const SVstSnippet& _Vst;
    const TQueryHandle<FParsedMember> _VstHandle;
    uLang::TMap<const Vst::Node*, uint64_t> _IdByNode;

    // The handle the result's names are referred to through
    const TQueryHandle<VerseInc::CAstNameList> _NamesHandle;
    VerseInc::SDesugarResult _Result;
    VerseLegacy::CDiagnostics& _Diagnostics;

    // Of the snippet's package
    const uint32_t _EffectiveVerseVersion;
    const uint32_t _UploadedAtFNVersion;
};
}

namespace VerseInc
{
SDesugarResult DesugarSnippet(const SVstSnippet& Vst, TQueryHandle<FParsedMember> VstHandle, TQueryHandle<CAstNameList> NamesHandle, VerseLegacy::CDiagnostics& Diagnostics, uint32_t EffectiveVerseVersion, uint32_t UploadedAtFNVersion)
{
    CDesugarerImpl DesugarerImpl(Vst, VstHandle, NamesHandle, Diagnostics, EffectiveVerseVersion, UploadedAtFNVersion);
    return DesugarerImpl.DesugarSnippet();
}
}
