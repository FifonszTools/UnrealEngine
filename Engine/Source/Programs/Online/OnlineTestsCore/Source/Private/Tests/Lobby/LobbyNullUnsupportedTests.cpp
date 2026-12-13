// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Helpers/LambdaStep.h"
#include "Online/Lobbies.h"
#include "OnlineCatchHelper.h"

// FLobbiesNull does not override RestoreLobbies, InviteLobbyMember, DeclineLobbyInvitation, KickLobbyMember,
// PromoteLobbyMember, ModifyLobbySchema, ModifyLobbyJoinPolicy, ModifyLobbyAttributes, ModifyLobbyMemberAttributes or
// GetReceivedInvitations; these reach FLobbiesCommon stubs that return Errors::NotImplemented(). GetPresenceLobby and
// IsPresenceLobby have real FLobbiesCommon implementations and are not covered here. This case pins the fallback, so a
// Null implementation of one of the 10 calls, or a change to the common fallback, shows up here.

// The case is Null-only: its first statement SKIPs on any other service and off desktop. The [suite_lobbies] interface
// gate runs before that SKIP, so the NotForLicensees test configs disable [lobbynull] for every other service and for
// platforms where the Null cases are not yet proven. Not tagged [Lobby], which the Null test config disables. Null
// CreateLobby hosts the OnlineBase LAN beacon (UDP, default port 14001, LAN only); the case does not search, so a
// create failing with Unknown points at the beacon socket.
#define LOBBY_NULL_UNSUPPORTED_TAG "[suite_lobbies][lobbynull][lobbynullunsupported]"
#define LOBBY_NULL_UNSUPPORTED_TEST_CASE(x, ...) ONLINE_TEST_CASE(x, LOBBY_NULL_UNSUPPORTED_TAG __VA_ARGS__)

namespace LobbyNullUnsupportedTestsPrivate
{
	// Waits for the async op and checks once that it completed with NotImplemented.
	template <typename OpType>
	void CheckCompletesWithNotImplemented(UE::Online::TOnlineAsyncOpHandle<OpType>&& Handle, FAsyncLambdaResult Promise)
	{
		Handle.OnComplete([Promise = MoveTemp(Promise)](const UE::Online::TOnlineResult<OpType>& Result) mutable
		{
			CHECK_OP_ERROR(Result, UE::Online::Errors::NotImplemented());
			Promise->SetValue(true);
		});
	}

	// Checks the lobby is listed by GetJoinedLobbies with the values it was created with. Uses CHECK only, so the
	// pipeline still reaches the LeaveLobby cleanup step when something differs.
	void CheckLobbyAsCreated(UE::Online::ILobbies& Lobbies, const UE::Online::FAccountId& AccountId, const UE::Online::FLobbyId& LobbyId,
		const UE::Online::FSchemaAttributeId& LobbyAttributeId, int64 LobbyAttributeValue,
		const UE::Online::FSchemaAttributeId& MemberAttributeId, int64 MemberAttributeValue)
	{
		using namespace UE::Online;

		CHECK(LobbyId.IsValid());

		TOnlineResult<FGetJoinedLobbies> JoinedLobbies = Lobbies.GetJoinedLobbies({ AccountId });
		CHECK_OP(JoinedLobbies);
		if (!JoinedLobbies.IsOk())
		{
			return;
		}

		const TSharedRef<const FLobby>* FoundLobby = JoinedLobbies.GetOkValue().Lobbies.FindByPredicate(
			[&LobbyId](const TSharedRef<const FLobby>& Lobby) { return Lobby->LobbyId == LobbyId; });
		CHECK(FoundLobby != nullptr);
		if (FoundLobby == nullptr)
		{
			return;
		}

		const FLobby& Lobby = **FoundLobby;
		CHECK(Lobby.OwnerAccountId == AccountId);
		CHECK(Lobby.JoinPolicy == ELobbyJoinPolicy::PublicAdvertised);
		CHECK(Lobby.Attributes.Num() == 1);
		const FSchemaVariant* LobbyAttribute = Lobby.Attributes.Find(LobbyAttributeId);
		CHECK(LobbyAttribute != nullptr);
		if (LobbyAttribute != nullptr)
		{
			CHECK(*LobbyAttribute == FSchemaVariant(LobbyAttributeValue));
		}

		CHECK(Lobby.Members.Num() == 1);
		const TSharedRef<const FLobbyMember>* Member = Lobby.Members.Find(AccountId);
		CHECK(Member != nullptr);
		if (Member != nullptr)
		{
			CHECK((*Member)->Attributes.Num() == 1);
			const FSchemaVariant* MemberAttribute = (*Member)->Attributes.Find(MemberAttributeId);
			CHECK(MemberAttribute != nullptr);
			if (MemberAttribute != nullptr)
			{
				CHECK(*MemberAttribute == FSchemaVariant(MemberAttributeValue));
			}
		}
	}
}

LOBBY_NULL_UNSUPPORTED_TEST_CASE("Lobby calls Null leaves to FLobbiesCommon return NotImplemented and change nothing")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins the FLobbiesCommon NotImplemented fallback for lobby calls FLobbiesNull does not override");
	}

	using namespace UE::Online;
	using namespace LobbyNullUnsupportedTestsPrivate;

	const FName LobbyLocalName = FName("LobbyNullUnsupported_NotImplementedCalls");
	const FSchemaAttributeId LobbyAttributeId = FName("LobbyNullUnsupportedLobbyAttr");
	const FSchemaAttributeId MemberAttributeId = FName("LobbyNullUnsupportedMemberAttr");
	const int64 LobbyAttributeValue = 10;
	const int64 MemberAttributeValue = 5;

	FAccountId AccountId;
	FLobbyId LobbyId;

	GetLoginPipeline({ AccountId })
		// Positive control: a real lobby that Null creates and lists.
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			FCreateLobby::Params Params;
			Params.LocalAccountId = AccountId;
			Params.LocalName = LobbyLocalName;
			Params.SchemaId = FName("Test");
			Params.MaxMembers = 2;
			Params.JoinPolicy = ELobbyJoinPolicy::PublicAdvertised;
			Params.Attributes.Emplace(LobbyAttributeId, FSchemaVariant(LobbyAttributeValue));
			Params.UserAttributes.Emplace(MemberAttributeId, FSchemaVariant(MemberAttributeValue));

			Services->GetLobbiesInterface()->CreateLobby(MoveTemp(Params))
				.OnComplete([&LobbyId, Promise = MoveTemp(Promise)](const TOnlineResult<FCreateLobby>& Result) mutable
				{
					CHECK_OP(Result);
					if (Result.IsOk() && Result.GetOkValue().Lobby.IsValid())
					{
						LobbyId = Result.GetOkValue().Lobby->LobbyId;
					}
					Promise->SetValue(true);
				});
		})
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			CheckLobbyAsCreated(*Services->GetLobbiesInterface(), AccountId, LobbyId, LobbyAttributeId, LobbyAttributeValue, MemberAttributeId, MemberAttributeValue);
		})
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			// Pins current Null behaviour: FLobbiesCommon::RestoreLobbies returns NotImplemented (its Params have no fields)
			CheckCompletesWithNotImplemented(Services->GetLobbiesInterface()->RestoreLobbies({}), MoveTemp(Promise));
		})
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			// Pins current Null behaviour: FLobbiesCommon::InviteLobbyMember returns NotImplemented
			CheckCompletesWithNotImplemented(Services->GetLobbiesInterface()->InviteLobbyMember({ AccountId, LobbyId, AccountId }), MoveTemp(Promise));
		})
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			// Pins current Null behaviour: FLobbiesCommon::DeclineLobbyInvitation returns NotImplemented
			CheckCompletesWithNotImplemented(Services->GetLobbiesInterface()->DeclineLobbyInvitation({ AccountId, LobbyId }), MoveTemp(Promise));
		})
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			// Pins current Null behaviour: FLobbiesCommon::KickLobbyMember returns NotImplemented
			CheckCompletesWithNotImplemented(Services->GetLobbiesInterface()->KickLobbyMember({ AccountId, LobbyId, AccountId }), MoveTemp(Promise));
		})
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			// Pins current Null behaviour: FLobbiesCommon::PromoteLobbyMember returns NotImplemented
			CheckCompletesWithNotImplemented(Services->GetLobbiesInterface()->PromoteLobbyMember({ AccountId, LobbyId, AccountId }), MoveTemp(Promise));
		})
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			// Pins current Null behaviour: FLobbiesCommon::ModifyLobbySchema returns NotImplemented (its Params have no fields)
			CheckCompletesWithNotImplemented(Services->GetLobbiesInterface()->ModifyLobbySchema({}), MoveTemp(Promise));
		})
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			// Pins current Null behaviour: FLobbiesCommon::ModifyLobbyJoinPolicy returns NotImplemented
			CheckCompletesWithNotImplemented(Services->GetLobbiesInterface()->ModifyLobbyJoinPolicy({ AccountId, LobbyId, ELobbyJoinPolicy::InvitationOnly }), MoveTemp(Promise));
		})
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			FModifyLobbyAttributes::Params Params;
			Params.LocalAccountId = AccountId;
			Params.LobbyId = LobbyId;
			Params.UpdatedAttributes.Emplace(LobbyAttributeId, FSchemaVariant(LobbyAttributeValue + 1));

			// Pins current Null behaviour: FLobbiesCommon::ModifyLobbyAttributes returns NotImplemented
			CheckCompletesWithNotImplemented(Services->GetLobbiesInterface()->ModifyLobbyAttributes(MoveTemp(Params)), MoveTemp(Promise));
		})
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			FModifyLobbyMemberAttributes::Params Params;
			Params.LocalAccountId = AccountId;
			Params.LobbyId = LobbyId;
			Params.UpdatedAttributes.Emplace(MemberAttributeId, FSchemaVariant(MemberAttributeValue + 1));

			// Pins current Null behaviour: FLobbiesCommon::ModifyLobbyMemberAttributes returns NotImplemented
			CheckCompletesWithNotImplemented(Services->GetLobbiesInterface()->ModifyLobbyMemberAttributes(MoveTemp(Params)), MoveTemp(Promise));
		})
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			// Pins current Null behaviour: FLobbiesCommon::GetReceivedInvitations returns NotImplemented
			TOnlineResult<FGetReceivedInvitations> Result = Services->GetLobbiesInterface()->GetReceivedInvitations({ AccountId });
			CHECK_OP_ERROR(Result, Errors::NotImplemented());
		})
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			// The failed calls changed nothing: same JoinPolicy, lobby and member attributes as at creation.
			CheckLobbyAsCreated(*Services->GetLobbiesInterface(), AccountId, LobbyId, LobbyAttributeId, LobbyAttributeValue, MemberAttributeId, MemberAttributeValue);
		})
		// Cleanup: leave the lobby this case created.
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			Services->GetLobbiesInterface()->LeaveLobby({ AccountId, LobbyId })
				.OnComplete([Promise = MoveTemp(Promise)](const TOnlineResult<FLeaveLobby>& Result) mutable
				{
					CHECK_OP(Result);
					Promise->SetValue(true);
				});
		});

	RunToCompletion();
}
