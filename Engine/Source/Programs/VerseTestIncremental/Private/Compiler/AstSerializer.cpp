// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/AstSerializer.h"

#include "Compiler/Ast/UnknownType.h"
#include "QueryEngine/NessBlob.h"
#include "QueryEngine/QueryHash.h"

#include "Algo/BinarySearch.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "HAL/Platform.h"
#include "HAL/UnrealMemory.h"
#include "Hash/CityHash.h"
#include "Misc/AssertionMacros.h"
#include "NessBuild.h"
#include "NessLoadMember.h"
#include "NessSave.h"
#include "NessSpecify.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringView.h"
#include "Compiler/Legacy/Syntax/VstNode.h"

// Blob layout, all integers little-endian:
//   Magic, FormatVersion, the root node, then the definitions under it that have a name:
//   a count, then for each its position among the nodes as written and a hash of its name.
// A node:
//   NodeType, VstMappingType, the mapped Vst node,
//   the attributes: a count, then for each its Type and its expression node,
//   the fields of its type (see WriteTypeFields).
// A Vst node ref and a name are a handle identity followed by an index.
// An optional node is a bool followed by the node if it is true.
// A node list is a count followed by that many nodes. A string is a byte count followed by the bytes.

namespace VerseInc
{
namespace AstSerializerPrivate
{
constexpr uint32 Magic = 0x54534156; // "VAST"
// 1 - initial version
// 2 - the named definitions follow the snippet node
// 3 - a number literal has what the desugarer parses of it
// 4 - a Vst node is named by its id, not its index
// 5 - the root is a top-level member of a snippet, not the snippet
constexpr uint32 FormatVersion = 5;

// The format is little-endian, and the writer and reader copy the bytes of a value as they are
static_assert(PLATFORM_LITTLE_ENDIAN);

constexpr uint64 IdentitySize = sizeof(FQueryHash::ByteArray);

// NodeType, VstMappingType, the mapped Vst node and the attribute count
constexpr uint64 MinNodeSize = 1 + 1 + (IdentitySize + 8) + 4;

constexpr uint8 MappingAst = 0;
constexpr uint8 MappingAstNonReciprocal = 1;
constexpr uint8 MappingIr = 2;

using EClauseForm = VerseLegacy::Verse::Vst::Clause::EForm;

// The nodes of a tree in the order they are written
struct SNodeOrder
{
	::TArray<const CExpressionBase*> Nodes;

	// For each node, the position after the last node under it
	::TArray<int32> Ends;

	// For each node, whether it is an attribute of the node it is under
	::TArray<bool> Attributes;
};

class CAstWriter
{
public:
	::TArray64<uint8> Bytes;

	// If set, gets every node as it is written
	SNodeOrder* Order = nullptr;

	// The next node written is an attribute
	bool bNextIsAttribute = false;

	void WriteU8(uint8 Value)
	{
		Bytes.Add(Value);
	}

	void WriteBool(bool bValue)
	{
		WriteU8(bValue ? 1 : 0);
	}

	void WriteU64(uint64 Value)
	{
		Bytes.Append(reinterpret_cast<const uint8*>(&Value), sizeof(Value));
	}

	void WriteU32(uint32 Value)
	{
		Bytes.Append(reinterpret_cast<const uint8*>(&Value), sizeof(Value));
	}

	void WriteString(const CUTF8String& Text)
	{
		const int32 NumBytes = Text.ByteLen();
		WriteU32(static_cast<uint32>(NumBytes));
		Bytes.Append(reinterpret_cast<const uint8*>(Text.AsCString()), NumBytes);
	}

	void WriteIdentity(const FQueryHash& Identity)
	{
		Bytes.Append(Identity.GetBytes(), static_cast<int64>(IdentitySize));
	}

	void WriteVstRef(const SVstNodeRef& Ref)
	{
		WriteIdentity(Ref.Member.Identity);
		WriteU64(Ref.Id);
	}

	void WriteName(const SAstName& Name)
	{
		WriteIdentity(Name.List.Identity);
		WriteU32(Name.Index);
	}

	void WriteOptionalNode(const TSPtr<CExpressionBase>& Node)
	{
		WriteBool(Node.IsValid());
		if (Node.IsValid())
		{
			WriteNode(*Node);
		}
	}

	void WriteNodes(const TArray<TSRef<CExpressionBase>>& Nodes)
	{
		WriteU32(static_cast<uint32>(Nodes.Num()));
		for (const TSRef<CExpressionBase>& Node : Nodes)
		{
			WriteNode(*Node);
		}
	}

	template <typename TNode>
	void WriteNodes(const TSPtrArray<TNode>& Nodes)
	{
		WriteU32(static_cast<uint32>(Nodes.Num()));
		for (const TNode* Node : Nodes)
		{
			checkf(Node != nullptr, TEXT("A node list of a desugared snippet has no null entries."));
			WriteNode(*Node);
		}
	}

	void WriteNode(const CAstNode& Node)
	{
		const CExpressionBase* Expression = Node.AsExpression();
		checkf(Expression != nullptr, TEXT("Every node of a desugared snippet is an expression."));
		checkf(!Expression->IsAnalyzed(), TEXT("An analyzed node cannot be saved."));

		int32 NodeIndex = INDEX_NONE;
		if (Order != nullptr)
		{
			NodeIndex = Order->Nodes.Add(Expression);
			Order->Ends.Add(0);
			Order->Attributes.Add(bNextIsAttribute);
		}
		bNextIsAttribute = false;

		WriteU8(static_cast<uint8>(Node.GetNodeType()));
		WriteU8(Node.IsIrNode() ? MappingIr : Node.IsVstMappingReciprocal() ? MappingAst : MappingAstNonReciprocal);
		WriteVstRef(Node.GetMappedVstNode());

		WriteU32(static_cast<uint32>(Expression->_Attributes.Num()));
		for (const SAttribute& Attribute : Expression->_Attributes)
		{
			WriteU8(static_cast<uint8>(Attribute._Type));
			bNextIsAttribute = true;
			WriteNode(*Attribute._Expression);
		}

		WriteTypeFields(*Expression);

		if (Order != nullptr)
		{
			Order->Ends[NodeIndex] = Order->Nodes.Num();
		}
	}

private:
	void WriteInvocationFields(const CExprInvocation& Invocation)
	{
		checkf(Invocation.GetResolvedCalleeType() == nullptr, TEXT("An analyzed node cannot be saved."));
		WriteU8(static_cast<uint8>(Invocation._CallsiteBracketStyle));
		WriteOptionalNode(Invocation.GetCallee());
		WriteNode(*Invocation.GetArgument());
	}

	void WriteTypeFormerFields(const CExprTypeFormer& TypeFormer)
	{
		checkf(TypeFormer._TypeType == nullptr, TEXT("An analyzed node cannot be saved."));
	}

	// The node types the desugarer does not make are left to the default case.
	PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
	void WriteTypeFields(const CExpressionBase& Node)
	{
		switch (Node.GetNodeType())
		{
			case EAstNodeType::Error_:
			{
				const CExprError& Typed = static_cast<const CExprError&>(Node);
				WriteBool(Typed.CanFail(nullptr));
				WriteNodes(Typed.GetChildren());
				break;
			}

			case EAstNodeType::Placeholder_:
				break;

			case EAstNodeType::Flow_Break:
				checkf(static_cast<const CExprBreak&>(Node)._AssociatedControlFlow == nullptr, TEXT("An analyzed node cannot be saved."));
				break;

			case EAstNodeType::Literal_Number:
			{
				const CExprNumber& Typed = static_cast<const CExprNumber&>(Node);
				WriteBool(Typed._bIsFloat);
				if (Typed._bIsFloat)
				{
					uint64 ValueBits = 0;
					FMemory::Memcpy(&ValueBits, &Typed._FloatValue, sizeof(ValueBits));
					WriteU8(static_cast<uint8>(Typed._FloatFormat));
					WriteU64(ValueBits);
					WriteBool(Typed._bFloatOutOfRange);
				}
				else
				{
					WriteU64(Typed._Magnitude);
					WriteBool(Typed._bOverflowed);
					WriteBool(Typed._bLegacyOctalUsed);
				}
				break;
			}

			case EAstNodeType::Literal_Char:
			{
				const CExprChar& Typed = static_cast<const CExprChar&>(Node);
				WriteU32(Typed._CodePoint);
				WriteU8(static_cast<uint8>(Typed._Type));
				break;
			}

			case EAstNodeType::Literal_String:
				WriteString(static_cast<const CExprString&>(Node)._String);
				break;

			case EAstNodeType::Literal_Path:
				WriteString(static_cast<const CExprPath&>(Node)._Path);
				break;

			case EAstNodeType::PathPlusSymbol:
				WriteName(static_cast<const CExprPathPlusSymbol&>(Node)._Symbol);
				break;

			case EAstNodeType::Identifier_Unresolved:
			{
				const CExprIdentifierUnresolved& Typed = static_cast<const CExprIdentifierUnresolved&>(Node);
				WriteOptionalNode(Typed.Context());
				WriteOptionalNode(Typed.Qualifier());
				WriteName(Typed._Symbol);
				WriteBool(Typed._bAllowUnrestrictedAccess);
				WriteBool(Typed._bAllowReservedOperators);
				break;
			}

			case EAstNodeType::Definition:
			{
				const CExprDefinition& Typed = static_cast<const CExprDefinition&>(Node);
				WriteOptionalNode(Typed.Element());
				WriteOptionalNode(Typed.ValueDomain());
				WriteOptionalNode(Typed.Value());
				WriteName(Typed.GetName());
				break;
			}

			case EAstNodeType::Invoke_MakeNamed:
			{
				const CExprMakeNamed& Typed = static_cast<const CExprMakeNamed&>(Node);
				WriteName(Typed.GetName());
				WriteOptionalNode(Typed.GetNameIdentifier());
				WriteOptionalNode(Typed.GetValue());
				break;
			}

			case EAstNodeType::MacroCall:
			{
				const CExprMacroCall& Typed = static_cast<const CExprMacroCall&>(Node);
				WriteNode(*Typed.Name());
				WriteU32(static_cast<uint32>(Typed.Clauses().Num()));
				for (const CExprMacroCall::CClause& Clause : Typed.Clauses())
				{
					WriteU32(static_cast<uint32>(Clause.Tag()));
					WriteU8(static_cast<uint8>(Clause.Form()));
					WriteNodes(Clause.Exprs());
				}
				break;
			}

			case EAstNodeType::Invoke_Invocation:
			case EAstNodeType::Invoke_QueryValue:
				WriteInvocationFields(static_cast<const CExprInvocation&>(Node));
				break;

			case EAstNodeType::Invoke_UnaryArithmetic:
				WriteInvocationFields(static_cast<const CExprInvocation&>(Node));
				WriteU8(static_cast<uint8>(static_cast<const CExprUnaryArithmetic&>(Node).Op()));
				break;

			case EAstNodeType::Invoke_BinaryArithmetic:
				WriteInvocationFields(static_cast<const CExprInvocation&>(Node));
				WriteU8(static_cast<uint8>(static_cast<const CExprBinaryArithmetic&>(Node).Op()));
				break;

			case EAstNodeType::Invoke_Comparison:
				WriteInvocationFields(static_cast<const CExprInvocation&>(Node));
				WriteU8(static_cast<uint8>(static_cast<const CExprComparison&>(Node).Op()));
				break;

			case EAstNodeType::Invoke_ShortCircuitAnd:
			case EAstNodeType::Invoke_ShortCircuitOr:
			{
				const CExprBinaryOp& Typed = static_cast<const CExprBinaryOp&>(Node);
				WriteOptionalNode(Typed.Lhs());
				WriteOptionalNode(Typed.Rhs());
				break;
			}

			case EAstNodeType::Invoke_LogicalNot:
			case EAstNodeType::Definition_Live:
				WriteOptionalNode(static_cast<const CExprUnaryOp&>(Node).Operand());
				break;

			case EAstNodeType::Definition_Var:
			{
				const CExprVar& Typed = static_cast<const CExprVar&>(Node);
				WriteOptionalNode(Typed.Operand());
				WriteBool(Typed._bIsLive);
				break;
			}

			case EAstNodeType::Invoke_Set:
			{
				const CExprSet& Typed = static_cast<const CExprSet&>(Node);
				checkf(Typed._LiveScope == nullptr, TEXT("An analyzed node cannot be saved."));
				WriteOptionalNode(Typed.Operand());
				WriteBool(Typed._bIsLive);
				break;
			}

			case EAstNodeType::Invoke_PointerToReference:
			{
				const CExprPointerToReference& Typed = static_cast<const CExprPointerToReference&>(Node);
				WriteOptionalNode(Typed.Operand());
				WriteBool(Typed.IsWritable());
				break;
			}

			case EAstNodeType::Assignment:
			{
				const CExprAssignment& Typed = static_cast<const CExprAssignment&>(Node);
				WriteU8(static_cast<uint8>(Typed.Op()));
				WriteNode(*Typed.Lhs());
				WriteNode(*Typed.Rhs());
				break;
			}

			case EAstNodeType::Invoke_MakeRange:
			{
				const CExprMakeRange& Typed = static_cast<const CExprMakeRange&>(Node);
				WriteNode(*Typed._Lhs);
				WriteNode(*Typed._Rhs);
				break;
			}

			case EAstNodeType::Invoke_Arrow:
			{
				const CExprArrow& Typed = static_cast<const CExprArrow&>(Node);
				WriteTypeFormerFields(Typed);
				WriteNode(*Typed.Domain());
				WriteNode(*Typed.Range());
				break;
			}

			case EAstNodeType::Literal_Function:
			{
				const CExprFunctionLiteral& Typed = static_cast<const CExprFunctionLiteral&>(Node);
				WriteNode(*Typed.Domain());
				WriteNode(*Typed.Range());
				break;
			}

			case EAstNodeType::Invoke_MakeTuple:
				WriteNodes(static_cast<const CExprCompoundBase&>(Node).GetSubExprs());
				break;

			case EAstNodeType::Flow_CodeBlock:
			{
				const CExprCodeBlock& Typed = static_cast<const CExprCodeBlock&>(Node);
				checkf(!Typed._AssociatedScope.IsValid(), TEXT("An analyzed node cannot be saved."));
				WriteNodes(Typed.GetSubExprs());
				break;
			}

			case EAstNodeType::Flow_If:
			{
				const CExprIf& Typed = static_cast<const CExprIf&>(Node);
				WriteBool(Typed._bIsFilter);
				WriteNode(*Typed.GetCondition());
				WriteOptionalNode(Typed.GetThenClause());
				WriteOptionalNode(Typed.GetElseClause());
				break;
			}

			case EAstNodeType::Flow_Return:
			{
				const CExprReturn& Typed = static_cast<const CExprReturn&>(Node);
				checkf(Typed.Function() == nullptr, TEXT("An analyzed node cannot be saved."));
				WriteOptionalNode(Typed.Result());
				break;
			}

			case EAstNodeType::Definition_Where:
			{
				const CExprWhere& Typed = static_cast<const CExprWhere&>(Node);
				WriteOptionalNode(Typed.Lhs());
				WriteNodes(Typed.Rhs());
				break;
			}

			case EAstNodeType::Invoke_ArrayFormer:
			case EAstNodeType::Invoke_OptionFormer:
			{
				const CExprUnaryTypeFormer& Typed = static_cast<const CExprUnaryTypeFormer&>(Node);
				WriteTypeFormerFields(Typed);
				WriteNode(*Typed.GetInnerTypeAst());
				break;
			}

			case EAstNodeType::Invoke_MapFormer:
			{
				const CExprMapTypeFormer& Typed = static_cast<const CExprMapTypeFormer&>(Node);
				WriteTypeFormerFields(Typed);
				WriteNodes(Typed.KeyTypeAsts());
				WriteNode(*Typed.ValueTypeAst());
				break;
			}

			default:
				checkf(false, TEXT("The desugarer does not make '%hs' nodes, so they are not saved."), GetAstNodeTypeInfo(Node.GetNodeType())._CppClassName);
				break;
		}
	}
	PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
};

class CAstReader
{
public:
	explicit CAstReader(FMemoryView Blob)
		: Cursor(static_cast<const uint8*>(Blob.GetData()))
		, End(Cursor + Blob.GetSize())
	{
	}

	bool HasFailed() const { return bFailed; }
	bool IsAtEnd() const { return Cursor == End; }

	uint8 ReadU8()
	{
		if (!CanRead(1))
		{
			return 0;
		}
		return *Cursor++;
	}

	// Fails on a byte that is neither 0 nor 1, so that a blob loads only if it saves to the same bytes.
	bool ReadBool()
	{
		const uint8 Value = ReadU8();
		if (Value > 1)
		{
			bFailed = true;
		}
		return Value == 1;
	}

	uint32 ReadU32()
	{
		if (!CanRead(4))
		{
			return 0;
		}
		uint32 Value;
		FMemory::Memcpy(&Value, Cursor, sizeof(Value));
		Cursor += sizeof(Value);
		return Value;
	}

	uint64 ReadU64()
	{
		if (!CanRead(8))
		{
			return 0;
		}
		uint64 Value;
		FMemory::Memcpy(&Value, Cursor, sizeof(Value));
		Cursor += sizeof(Value);
		return Value;
	}

	// Fails if the value is above Max.
	uint8 ReadEnum(uint8 Max)
	{
		const uint8 Value = ReadU8();
		if (Value > Max)
		{
			bFailed = true;
			return 0;
		}
		return Value;
	}

	CUTF8StringView ReadString()
	{
		const uint32 NumBytes = ReadU32();
		if (!CanRead(NumBytes))
		{
			return CUTF8StringView();
		}
		const CUTF8StringView Text(reinterpret_cast<const char*>(Cursor), static_cast<size_t>(NumBytes));
		Cursor += NumBytes;
		return Text;
	}

	FQueryHash ReadIdentity()
	{
		FQueryHash Identity;
		if (CanRead(IdentitySize))
		{
			FMemory::Memcpy(Identity.GetBytes(), Cursor, IdentitySize);
			Cursor += IdentitySize;
		}
		return Identity;
	}

	SVstNodeRef ReadVstRef()
	{
		SVstNodeRef Ref;
		Ref.Member.Identity = ReadIdentity();
		Ref.Id = ReadU64();
		return Ref;
	}

	SAstName ReadName()
	{
		SAstName Name;
		Name.List.Identity = ReadIdentity();
		Name.Index = ReadU32();
		return Name;
	}

	// Null if the node is absent, or once reading has failed.
	TSPtr<CExpressionBase> ReadOptionalNode()
	{
		return ReadBool() ? ReadNode() : TSPtr<CExpressionBase>();
	}

	// Calls Visit with each node of a list.
	template <typename TVisitor>
	void ReadNodes(TVisitor&& Visit)
	{
		const uint32 Num = ReadU32();
		if (!CanRead(static_cast<uint64>(Num) * MinNodeSize))
		{
			return;
		}
		for (uint32 Index = 0; Index < Num; ++Index)
		{
			TSPtr<CExpressionBase> Node = ReadNode();
			if (!Node.IsValid())
			{
				return;
			}
			Visit(Move(Node.AsRef()));
		}
	}

	TArray<TSRef<CExpressionBase>> ReadNodeArray()
	{
		TArray<TSRef<CExpressionBase>> Nodes;
		ReadNodes([&Nodes](TSRef<CExpressionBase>&& Node) { Nodes.Add(Move(Node)); });
		return Nodes;
	}

	// Null once reading has failed.
	TSPtr<CExpressionBase> ReadNode()
	{
		const uint8 TypeValue = ReadU8();
		const uint8 MappingType = ReadU8();
		const SVstNodeRef MappedVstNode = ReadVstRef();
		if (bFailed || MappingType > MappingIr)
		{
			bFailed = true;
			return nullptr;
		}

		// Before its attributes and children, as it is written
		const int32 NodeIndex = Order.Nodes.Add(nullptr);
		Order.Ends.Add(0);
		Order.Attributes.Add(bNextIsAttribute);
		bNextIsAttribute = false;

		TArray<SAttribute> Attributes;
		const uint32 NumAttributes = ReadU32();
		if (!CanRead(static_cast<uint64>(NumAttributes) * (1 + MinNodeSize)))
		{
			return nullptr;
		}
		for (uint32 Index = 0; Index < NumAttributes; ++Index)
		{
			const SAttribute::EType AttributeType = static_cast<SAttribute::EType>(ReadEnum(static_cast<uint8>(SAttribute::EType::Specifier)));
			bNextIsAttribute = true;
			TSPtr<CExpressionBase> Expression = ReadNode();
			if (!Expression.IsValid())
			{
				return nullptr;
			}
			Attributes.Add(SAttribute{Move(Expression.AsRef()), AttributeType});
		}

		TSPtr<CExpressionBase> Result = ReadTypedNode(TypeValue);
		if (bFailed || !Result.IsValid())
		{
			bFailed = true;
			return nullptr;
		}

		switch (MappingType)
		{
			case MappingAst: Result->SetMappedVstNode(MappedVstNode); break;
			case MappingAstNonReciprocal: Result->SetNonReciprocalMappedVstNode(MappedVstNode); break;
			default: Result->SetIrMappedVstNode(MappedVstNode); break;
		}
		Result->_Attributes = Move(Attributes);
		Order.Nodes[NodeIndex] = Result.Get();
		Order.Ends[NodeIndex] = Order.Nodes.Num();
		return Result;
	}

	// The definitions read that have a name. Empty once reading has failed.
	::TArray<SAstTree::SDefinitionName> ReadDefinitionNames()
	{
		const uint32 NumNames = ReadU32();
		if (!CanRead(static_cast<uint64>(NumNames) * (4 + 8)))
		{
			return {};
		}

		::TArray<SAstTree::SDefinitionName> Names;
		Names.Reserve(static_cast<int32>(NumNames));

		// The root is not among them, and they are saved in the order of their nodes
		uint32 LastIndex = 0;
		for (uint32 Name = 0; Name < NumNames; ++Name)
		{
			const uint32 Index = ReadU32();
			uint64 Hash = ReadU32();
			Hash |= static_cast<uint64>(ReadU32()) << 32;
			if (Index <= LastIndex || Index >= static_cast<uint32>(Order.Nodes.Num()) || Hash == 0)
			{
				bFailed = true;
				return {};
			}
			Names.Add(SAstTree::SDefinitionName{static_cast<int32>(Index), Hash});
			LastIndex = Index;
		}
		return Names;
	}

	// The next node read is an attribute
	bool bNextIsAttribute = false;

	// The nodes read
	SNodeOrder Order;

private:
	template <typename TNode, typename... TArgs>
	static TSPtr<CExpressionBase> MakeNode(TArgs&&... Args)
	{
		return TSPtr<CExpressionBase>(TSRef<TNode>::New(ForwardArg<TArgs>(Args)...));
	}

	struct SInvocationFields
	{
		CExprInvocation::EBracketingStyle BracketStyle = CExprInvocation::EBracketingStyle::Undefined;
		TSPtr<CExpressionBase> Callee;
		TSPtr<CExpressionBase> Argument;
	};

	SInvocationFields ReadInvocationFields()
	{
		SInvocationFields Fields;
		Fields.BracketStyle = static_cast<CExprInvocation::EBracketingStyle>(ReadEnum(static_cast<uint8>(CExprInvocation::EBracketingStyle::SquareBrackets)));
		Fields.Callee = ReadOptionalNode();
		Fields.Argument = ReadNode();
		return Fields;
	}

	// Some invocation types only take their argument when made.
	template <typename TInvocation>
	static TSPtr<CExpressionBase> FinishInvocation(TSRef<TInvocation> Invocation, SInvocationFields&& Fields)
	{
		Invocation->_CallsiteBracketStyle = Fields.BracketStyle;
		Invocation->SetCallee(Move(Fields.Callee));
		return TSPtr<CExpressionBase>(Move(Invocation));
	}

	PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
	// Null if TypeValue is not a type that is saved, or once reading has failed.
	TSPtr<CExpressionBase> ReadTypedNode(uint8 TypeValue)
	{
		switch (static_cast<EAstNodeType>(TypeValue))
		{
			case EAstNodeType::Error_:
			{
				const bool bCanFail = ReadBool();
				TSRef<CExprError> Typed = TSRef<CExprError>::New(bCanFail);
				ReadNodes([&Typed](TSRef<CExpressionBase>&& Child) { Typed->AppendChild(TSPtr<CAstNode>(Move(Child))); });
				return TSPtr<CExpressionBase>(Move(Typed));
			}

			case EAstNodeType::Placeholder_:
				return MakeNode<CExprPlaceholder>();

			case EAstNodeType::Flow_Break:
				return MakeNode<CExprBreak>();

			case EAstNodeType::Literal_Number:
			{
				TSRef<CExprNumber> Typed = TSRef<CExprNumber>::New();
				Typed->_bIsFloat = ReadBool();
				if (Typed->_bIsFloat)
				{
					Typed->_FloatFormat = static_cast<CExprNumber::EFloatFormat>(ReadEnum(static_cast<uint8>(CExprNumber::EFloatFormat::F64)));
					const uint64 ValueBits = ReadU64();
					FMemory::Memcpy(&Typed->_FloatValue, &ValueBits, sizeof(ValueBits));
					Typed->_bFloatOutOfRange = ReadBool();
				}
				else
				{
					Typed->_Magnitude = ReadU64();
					Typed->_bOverflowed = ReadBool();
					Typed->_bLegacyOctalUsed = ReadBool();
				}
				return TSPtr<CExpressionBase>(Move(Typed));
			}

			case EAstNodeType::Literal_Char:
			{
				const uint32 CodePoint = ReadU32();
				const CExprChar::EType Type = static_cast<CExprChar::EType>(ReadEnum(static_cast<uint8>(CExprChar::EType::UnicodeCodePoint)));
				if (bFailed || (Type == CExprChar::EType::UTF8CodeUnit && CodePoint > 0xFF))
				{
					return nullptr;
				}
				return MakeNode<CExprChar>(CodePoint, Type);
			}

			case EAstNodeType::Literal_String:
				return MakeNode<CExprString>(CUTF8String(ReadString()));

			case EAstNodeType::Literal_Path:
				return MakeNode<CExprPath>(CUTF8String(ReadString()));

			case EAstNodeType::PathPlusSymbol:
				return MakeNode<CExprPathPlusSymbol>(ReadName());

			case EAstNodeType::Identifier_Unresolved:
			{
				TSPtr<CExpressionBase> Context = ReadOptionalNode();
				TSPtr<CExpressionBase> Qualifier = ReadOptionalNode();
				const SAstName Symbol = ReadName();
				const bool bAllowUnrestrictedAccess = ReadBool();
				const bool bAllowReservedOperators = ReadBool();
				TSRef<CExprIdentifierUnresolved> Typed = TSRef<CExprIdentifierUnresolved>::New(Symbol, Move(Context), Move(Qualifier), bAllowReservedOperators);
				Typed->_bAllowUnrestrictedAccess = bAllowUnrestrictedAccess;
				return TSPtr<CExpressionBase>(Move(Typed));
			}

			case EAstNodeType::Definition:
			{
				TSPtr<CExpressionBase> Element = ReadOptionalNode();
				TSPtr<CExpressionBase> ValueDomain = ReadOptionalNode();
				TSPtr<CExpressionBase> Value = ReadOptionalNode();
				const SAstName Name = ReadName();
				TSRef<CExprDefinition> Typed = TSRef<CExprDefinition>::New(Move(Element), Move(ValueDomain), Move(Value));
				Typed->SetName(Name);
				return TSPtr<CExpressionBase>(Move(Typed));
			}

			case EAstNodeType::Invoke_MakeNamed:
			{
				const SAstName Name = ReadName();
				TSPtr<CExpressionBase> NameIdentifier = ReadOptionalNode();
				TSPtr<CExpressionBase> Value = ReadOptionalNode();
				return MakeNode<CExprMakeNamed>(Name, Move(NameIdentifier), Move(Value));
			}

			case EAstNodeType::MacroCall:
			{
				TSPtr<CExpressionBase> Name = ReadNode();
				const uint32 NumClauses = ReadU32();
				// Tag, Form and the count of the expressions
				if (!Name.IsValid() || !CanRead(static_cast<uint64>(NumClauses) * (4 + 1 + 4)))
				{
					return nullptr;
				}
				TSRef<CExprMacroCall> Typed = TSRef<CExprMacroCall>::New(Move(Name.AsRef()), static_cast<int32_t>(NumClauses));
				for (uint32 Index = 0; Index < NumClauses; ++Index)
				{
					const EMacroClauseTag Tag = static_cast<EMacroClauseTag>(ReadU32());
					const EClauseForm Form = static_cast<EClauseForm>(ReadEnum(static_cast<uint8>(EClauseForm::IsAppendAttributeHolder)));
					Typed->AppendClause(CExprMacroCall::CClause(Tag, Form, ReadNodeArray()));
				}
				return TSPtr<CExpressionBase>(Move(Typed));
			}

			case EAstNodeType::Invoke_Invocation:
			{
				SInvocationFields Fields = ReadInvocationFields();
				if (!Fields.Argument.IsValid())
				{
					return nullptr;
				}
				return MakeNode<CExprInvocation>(Fields.BracketStyle, Move(Fields.Callee), Move(Fields.Argument.AsRef()));
			}

			case EAstNodeType::Invoke_QueryValue:
			{
				SInvocationFields Fields = ReadInvocationFields();
				if (!Fields.Argument.IsValid())
				{
					return nullptr;
				}
				return FinishInvocation(TSRef<CExprQueryValue>::New(Move(Fields.Argument.AsRef())), Move(Fields));
			}

			case EAstNodeType::Invoke_UnaryArithmetic:
			{
				SInvocationFields Fields = ReadInvocationFields();
				const CExprUnaryArithmetic::EOp Op = static_cast<CExprUnaryArithmetic::EOp>(ReadEnum(static_cast<uint8>(CExprUnaryArithmetic::EOp::Negate)));
				if (!Fields.Argument.IsValid())
				{
					return nullptr;
				}
				return FinishInvocation(TSRef<CExprUnaryArithmetic>::New(Op, Move(Fields.Argument.AsRef())), Move(Fields));
			}

			case EAstNodeType::Invoke_BinaryArithmetic:
			{
				SInvocationFields Fields = ReadInvocationFields();
				const CExprBinaryArithmetic::EOp Op = static_cast<CExprBinaryArithmetic::EOp>(ReadEnum(static_cast<uint8>(CExprBinaryArithmetic::EOp::Div)));
				if (!Fields.Argument.IsValid())
				{
					return nullptr;
				}
				return FinishInvocation(TSRef<CExprBinaryArithmetic>::New(Op, Move(Fields.Argument.AsRef())), Move(Fields));
			}

			case EAstNodeType::Invoke_Comparison:
			{
				SInvocationFields Fields = ReadInvocationFields();
				const CExprComparison::EOp Op = static_cast<CExprComparison::EOp>(ReadEnum(static_cast<uint8>(CExprComparison::EOp::noteq)));
				if (!Fields.Argument.IsValid())
				{
					return nullptr;
				}
				return FinishInvocation(TSRef<CExprComparison>::New(Op, Move(Fields.Argument.AsRef())), Move(Fields));
			}

			case EAstNodeType::Invoke_ShortCircuitAnd:
			{
				TSPtr<CExpressionBase> Lhs = ReadOptionalNode();
				TSPtr<CExpressionBase> Rhs = ReadOptionalNode();
				return MakeNode<CExprShortCircuitAnd>(Move(Lhs), Move(Rhs));
			}

			case EAstNodeType::Invoke_ShortCircuitOr:
			{
				TSPtr<CExpressionBase> Lhs = ReadOptionalNode();
				TSPtr<CExpressionBase> Rhs = ReadOptionalNode();
				return MakeNode<CExprShortCircuitOr>(Move(Lhs), Move(Rhs));
			}

			case EAstNodeType::Invoke_LogicalNot:
				return MakeNode<CExprLogicalNot>(ReadOptionalNode());

			case EAstNodeType::Definition_Live:
				return MakeNode<CExprLive>(ReadOptionalNode());

			case EAstNodeType::Definition_Var:
			{
				TSPtr<CExpressionBase> Operand = ReadOptionalNode();
				const bool bIsLive = ReadBool();
				return MakeNode<CExprVar>(bIsLive, Move(Operand));
			}

			case EAstNodeType::Invoke_Set:
			{
				TSPtr<CExpressionBase> Operand = ReadOptionalNode();
				const bool bIsLive = ReadBool();
				return MakeNode<CExprSet>(bIsLive, Move(Operand));
			}

			case EAstNodeType::Invoke_PointerToReference:
			{
				// The type is made with an operand, though it is saved as any unary op.
				TSPtr<CExpressionBase> Operand = ReadOptionalNode();
				const bool bWritable = ReadBool();
				if (!Operand.IsValid())
				{
					bFailed = true;
					return nullptr;
				}
				return MakeNode<CExprPointerToReference>(Move(Operand.AsRef()), bWritable);
			}

			case EAstNodeType::Assignment:
			{
				const CExprAssignment::EOp Op = static_cast<CExprAssignment::EOp>(ReadEnum(static_cast<uint8>(CExprAssignment::EOp::divAssign)));
				TSPtr<CExpressionBase> Lhs = ReadNode();
				TSPtr<CExpressionBase> Rhs = ReadNode();
				if (!Lhs.IsValid() || !Rhs.IsValid())
				{
					return nullptr;
				}
				return MakeNode<CExprAssignment>(Op, Move(Lhs.AsRef()), Move(Rhs.AsRef()));
			}

			case EAstNodeType::Invoke_MakeRange:
			{
				TSPtr<CExpressionBase> Lhs = ReadNode();
				TSPtr<CExpressionBase> Rhs = ReadNode();
				if (!Lhs.IsValid() || !Rhs.IsValid())
				{
					return nullptr;
				}
				return MakeNode<CExprMakeRange>(Move(Lhs.AsRef()), Move(Rhs.AsRef()));
			}

			case EAstNodeType::Invoke_Arrow:
			{
				TSPtr<CExpressionBase> Domain = ReadNode();
				TSPtr<CExpressionBase> Range = ReadNode();
				if (!Domain.IsValid() || !Range.IsValid())
				{
					return nullptr;
				}
				return MakeNode<CExprArrow>(Move(Domain.AsRef()), Move(Range.AsRef()));
			}

			case EAstNodeType::Literal_Function:
			{
				TSPtr<CExpressionBase> Domain = ReadNode();
				TSPtr<CExpressionBase> Range = ReadNode();
				if (!Domain.IsValid() || !Range.IsValid())
				{
					return nullptr;
				}
				return MakeNode<CExprFunctionLiteral>(Move(Domain.AsRef()), Move(Range.AsRef()));
			}

			case EAstNodeType::Invoke_MakeTuple:
				return MakeNode<CExprMakeTuple>(ReadNodeArray());

			case EAstNodeType::Flow_CodeBlock:
				return MakeNode<CExprCodeBlock>(ReadNodeArray());

			case EAstNodeType::Flow_If:
			{
				const bool bIsFilter = ReadBool();
				TSPtr<CExpressionBase> Condition = ReadNode();
				TSPtr<CExpressionBase> ThenClause = ReadOptionalNode();
				TSPtr<CExpressionBase> ElseClause = ReadOptionalNode();
				if (!Condition.IsValid() || Condition->GetNodeType() != EAstNodeType::Flow_CodeBlock)
				{
					bFailed = true;
					return nullptr;
				}
				TSRef<CExprIf> Typed = TSRef<CExprIf>::New(Move(Condition.AsRef().As<CExprCodeBlock>()), Move(ThenClause), Move(ElseClause));
				Typed->_bIsFilter = bIsFilter;
				return TSPtr<CExpressionBase>(Move(Typed));
			}

			case EAstNodeType::Flow_Return:
				return MakeNode<CExprReturn>(ReadOptionalNode());

			case EAstNodeType::Definition_Where:
			{
				// The type is made with a left side, though it is saved as optional.
				TSPtr<CExpressionBase> Lhs = ReadOptionalNode();
				if (!Lhs.IsValid())
				{
					bFailed = true;
					return nullptr;
				}
				TSPtrArray<CExpressionBase> Rhs;
				ReadNodes([&Rhs](TSRef<CExpressionBase>&& Node) { Rhs.Add(Move(Node)); });
				return MakeNode<CExprWhere>(Move(Lhs.AsRef()), Move(Rhs));
			}

			case EAstNodeType::Invoke_ArrayFormer:
			{
				TSPtr<CExpressionBase> InnerType = ReadNode();
				if (!InnerType.IsValid())
				{
					return nullptr;
				}
				return MakeNode<CExprArrayTypeFormer>(Move(InnerType.AsRef()));
			}

			case EAstNodeType::Invoke_OptionFormer:
			{
				TSPtr<CExpressionBase> InnerType = ReadNode();
				if (!InnerType.IsValid())
				{
					return nullptr;
				}
				return MakeNode<CExprOptionTypeFormer>(Move(InnerType.AsRef()));
			}

			case EAstNodeType::Invoke_MapFormer:
			{
				TArray<TSRef<CExpressionBase>> KeyTypes = ReadNodeArray();
				TSPtr<CExpressionBase> ValueType = ReadNode();
				if (!ValueType.IsValid())
				{
					return nullptr;
				}
				return MakeNode<CExprMapTypeFormer>(Move(KeyTypes), Move(ValueType.AsRef()));
			}

			default:
				return nullptr;
		}
	}
	PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

	bool CanRead(uint64 NumBytes)
	{
		if (bFailed || NumBytes > static_cast<uint64>(End - Cursor))
		{
			bFailed = true;
			return false;
		}
		return true;
	}

	const uint8* Cursor;
	const uint8* End;
	bool bFailed = false;
};
} // namespace AstSerializerPrivate

namespace AstSerializerPrivate
{
// The identifier a definition's left side names, null if it names none
const CExprIdentifierUnresolved* GetDefinedIdentifier(const CExprDefinition& Definition)
{
	const CExpressionBase* Element = Definition.Element().Get();
	if (Element != nullptr && (Element->GetNodeType() == EAstNodeType::Definition_Var || Element->GetNodeType() == EAstNodeType::Definition_Live))
	{
		Element = static_cast<const CExprUnaryOp*>(Element)->Operand().Get();
	}
	if (Element != nullptr && Element->GetNodeType() == EAstNodeType::Invoke_Invocation)
	{
		Element = static_cast<const CExprInvocation*>(Element)->GetCallee().Get();
	}
	return Element != nullptr && Element->GetNodeType() == EAstNodeType::Identifier_Unresolved ? static_cast<const CExprIdentifierUnresolved*>(Element) : nullptr;
}

// The definitions under the root that have a name. The root's id is 0 whatever it is.
::TArray<SAstTree::SDefinitionName> FindDefinitionNames(const SNodeOrder& Order, const CAstNameList& Names)
{
	::TArray<SAstTree::SDefinitionName> DefinitionNames;
	for (int32 NodeIndex = 1; NodeIndex < Order.Nodes.Num(); ++NodeIndex)
	{
		const CExpressionBase& Node = *Order.Nodes[NodeIndex];
		if (Node.GetNodeType() != EAstNodeType::Definition)
		{
			continue;
		}
		if (const CExprIdentifierUnresolved* Identifier = GetDefinedIdentifier(static_cast<const CExprDefinition&>(Node)))
		{
			// 0 is a node with no name
			const CUTF8StringView Name = Names.GetText(Identifier->_Symbol.Index);
			const uint64 NameHash = CityHash64(reinterpret_cast<const char*>(Name.Data()), static_cast<SIZE_T>(Name.ByteLen()));
			DefinitionNames.Add(SAstTree::SDefinitionName{NodeIndex, NameHash != 0 ? NameHash : 1});
		}
	}
	return DefinitionNames;
}

// Gives the tree its nodes and their ids
void SetNodes(SAstTree& Tree, SNodeOrder&& Order, ::TArray<SAstTree::SDefinitionName>&& DefinitionNames)
{
	// What a node is to its parent, which is hashed with the parent's id
	enum class EChildKind : uint64
	{
		Child,
		Attribute,
		NamedDefinition,
	};
	struct SChildKey
	{
		EChildKind Kind = EChildKind::Child;

		// How many children of the same kind, and for a named definition of the same name, come before it
		uint64 NumBefore = 0;

		// 0 unless it is a named definition
		uint64 NameHash = 0;
	};

	// A node the current node is under, and how many children it has had so far
	struct SParent
	{
		uint64 Id = 0;
		int32 End = 0;
		uint64 NumChildren = 0;
		uint64 NumAttributes = 0;
		::TMap<uint64, uint64> NumByNameHash;
	};
	::TArray<SParent> Parents;

	const int32 NumNodes = Order.Nodes.Num();
	Tree.Ids.SetNum(NumNodes);
	Tree.NodesById.Reserve(NumNodes);

	::TSet<uint64> UsedIds;
	int32 NextDefinitionName = 0;
	for (int32 NodeIndex = 0; NodeIndex < NumNodes; ++NodeIndex)
	{
		uint64 NameHash = 0;
		if (NextDefinitionName < DefinitionNames.Num() && DefinitionNames[NextDefinitionName].NodeIndex == NodeIndex)
		{
			NameHash = DefinitionNames[NextDefinitionName++].NameHash;
		}

		// The root is 0
		uint64 Id = 0;
		if (NodeIndex > 0)
		{
			while (NodeIndex >= Parents.Last().End)
			{
				Parents.Pop();
			}
			SParent& Parent = Parents.Last();

			SChildKey Key;
			if (NameHash != 0)
			{
				Key = SChildKey{EChildKind::NamedDefinition, Parent.NumByNameHash.FindOrAdd(NameHash)++, NameHash};
			}
			else if (Order.Attributes[NodeIndex])
			{
				Key = SChildKey{EChildKind::Attribute, Parent.NumAttributes++};
			}
			else
			{
				Key = SChildKey{EChildKind::Child, Parent.NumChildren++};
			}

			// Two nodes of a tree do not share an id
			Id = CityHash64WithSeed(reinterpret_cast<const char*>(&Key), sizeof(Key), Parent.Id);
			while (Id == 0 || UsedIds.Contains(Id))
			{
				Id = CityHash64WithSeed(reinterpret_cast<const char*>(&Key), sizeof(Key), Id + 1);
			}
		}
		UsedIds.Add(Id);

		Tree.Ids[NodeIndex] = SAstNodeId{Id};
		Tree.NodesById.Add(SAstTree::SIdIndex{Id, NodeIndex});
		Parents.Add(SParent{Id, Order.Ends[NodeIndex]});
	}

	Tree.NodesById.Sort([](const SAstTree::SIdIndex& A, const SAstTree::SIdIndex& B) { return A.Hash < B.Hash; });
	Tree.Nodes = MoveTemp(Order.Nodes);
	Tree.DefinitionNames = MoveTemp(DefinitionNames);
}
} // namespace AstSerializerPrivate

SAstTree::SAstTree(const uLang::TSRef<CExpressionBase>& InRoot, const CAstNameList& Names)
	: Root(InRoot)
{
	// The writer finds the nodes, so that they are in the order they are saved in.
	AstSerializerPrivate::SNodeOrder Order;
	AstSerializerPrivate::CAstWriter Writer;
	Writer.Order = &Order;
	Writer.WriteNode(*InRoot);

	::TArray<SDefinitionName> FoundNames = AstSerializerPrivate::FindDefinitionNames(Order, Names);
	AstSerializerPrivate::SetNodes(*this, MoveTemp(Order), MoveTemp(FoundNames));
}

const CExpressionBase* SAstTree::FindNode(const SAstNodeId& Id) const
{
	const int32 NodeIndex = FindNodeIndex(Id);
	return NodeIndex != INDEX_NONE ? Nodes[NodeIndex] : nullptr;
}

int32 SAstTree::FindNodeIndex(const SAstNodeId& Id) const
{
	const int32 Index = ::Algo::LowerBoundBy(NodesById, Id.Hash, [](const SIdIndex& Entry) { return Entry.Hash; });
	return NodesById.IsValidIndex(Index) && NodesById[Index].Hash == Id.Hash ? NodesById[Index].NodeIndex : INDEX_NONE;
}

::TArray64<uint8> SaveAstTree(const SAstTree& Tree)
{
	AstSerializerPrivate::CAstWriter Writer;
	Writer.WriteU32(AstSerializerPrivate::Magic);
	Writer.WriteU32(AstSerializerPrivate::FormatVersion);
	Writer.WriteNode(*Tree.Root);

	Writer.WriteU32(static_cast<uint32>(Tree.DefinitionNames.Num()));
	for (const SAstTree::SDefinitionName& Name : Tree.DefinitionNames)
	{
		Writer.WriteU32(static_cast<uint32>(Name.NodeIndex));
		Writer.WriteU64(Name.NameHash);
	}
	return MoveTemp(Writer.Bytes);
}

SAstTree LoadAstTree(FMemoryView Blob)
{
	AstSerializerPrivate::CAstReader Reader(Blob);
	if (Reader.ReadU32() != AstSerializerPrivate::Magic || Reader.ReadU32() != AstSerializerPrivate::FormatVersion)
	{
		return SAstTree();
	}

	const TSPtr<CExpressionBase> Root = Reader.ReadNode();
	if (Reader.HasFailed() || !Root.IsValid())
	{
		return SAstTree();
	}

	::TArray<SAstTree::SDefinitionName> DefinitionNames = Reader.ReadDefinitionNames();
	if (Reader.HasFailed() || !Reader.IsAtEnd())
	{
		return SAstTree();
	}

	SAstTree Result;
	Result.Root = Root;
	AstSerializerPrivate::SetNodes(Result, MoveTemp(Reader.Order), MoveTemp(DefinitionNames));
	return Result;
}
} // namespace VerseInc

// SAstTree: one member, a range of the bytes SaveAstTree writes. No bytes if there is no root.
struct FAstTreeNessBinding : Ness::ICustomBinding
{
	using Type = VerseInc::SAstTree;
	const Ness::FMemberId MemberIds[1];

	template <class Ids>
	FAstTreeNessBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{Ids::IndexMember("Bytes")}
	{
		Spec.Members[0] = Ness::FMemberSpec(Ness::ESizeType::S32, Ness::FMemberSpec(Ness::SpecU8));
	}

	void Save(Ness::FMemberBuilder& Dst, const Type& Src, const Type* Default, const Ness::FSaveContext& Context) const
	{
		const TArray64<uint8> Blob = Src.Root.IsValid() ? VerseInc::SaveAstTree(Src) : TArray64<uint8>();
		Dst.AddRange(MemberIds[0], Ness::BuildLeafRange(Context.Scratch, Ness::ESizeType::S32, Blob.GetData(), static_cast<uint64>(Blob.Num())));
	}

	void Load(Type& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
	{
		const auto Bytes = Ness::FMemberLoader(Src).GrabRange().AsLeaves().As<uint8>();
		Dst = Bytes.Num() == 0 ? Type() : VerseInc::LoadAstTree(FMemoryView(Bytes.begin(), static_cast<uint64>(Bytes.Num())));
	}

	static bool Diff(const Type& A, const Type& B, const Ness::FBindContext&) { return A.Root != B.Root; }
};
NESS_BLOB_BIND_CUSTOM_STRUCT(FAstTreeNessBinding);
