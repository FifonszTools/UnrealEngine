// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetworkAutomationTest.h"
#include "NetworkAutomationTestMacros.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Optional.h"
#include "Iris/IrisConstants.h"
#include "Iris/ReplicationSystem/ReplicationSystem.h"
#include "Iris/ReplicationSystem/Conditionals/ReplicationCondition.h"
#include "Iris/ReplicationSystem/Filtering/NetObjectFilter.h"
#include "Tests/ReplicationSystem/ReplicatedTestObject.h"
#include "Tests/ReplicationSystem/ReplicationSystemServerClientTestFixture.h"

namespace UE::Net::Private
{

// Connection ids are reused lowest first, so a client created after a removal gets the removed client's id.
class FTestRemovedConnectionOwnershipFixture : public FReplicationSystemServerClientTestFixture
{
protected:
	virtual void SetUp() override
	{
		FReplicationSystemServerClientTestFixture::SetUp();
		ClearOwnersOnConnectionRemovedGuard.Emplace(TEXT("net.Iris.ClearOwnersOnConnectionRemoved"), true);
	}

	virtual void TearDown() override
	{
		ClearOwnersOnConnectionRemovedGuard.Reset();
		FReplicationSystemServerClientTestFixture::TearDown();
	}

	static UTestReplicatedIrisObject::FComponents GetConditionalComponents()
	{
		UTestReplicatedIrisObject::FComponents Components;
		Components.ConnectionFilteredComponentCount = 1;
		return Components;
	}

	static UTestReplicatedIrisLifetimeConditionalsPropertyState* GetConditionalState(const UTestReplicatedIrisObject* Object)
	{
		return Object->ConnectionFilteredComponents[0].Get();
	}

private:
	// Set in SetUp() as fixtures can outlive their tests.
	TOptional<TGuardConsoleVariable<bool>> ClearOwnersOnConnectionRemovedGuard;
};

UE_NET_TEST_FIXTURE(FTestRemovedConnectionOwnershipFixture, OwnerIsClearedWhenOwningConnectionIsRemoved)
{
	FReplicationSystemTestClient* OwningClient = CreateClient();
	const uint32 RemovedConnectionId = OwningClient->ConnectionIdOnServer;

	UTestReplicatedIrisObject* ServerObject = Server->CreateObject();
	Server->ReplicationSystem->SetOwningNetConnection(ServerObject->NetRefHandle, RemovedConnectionId);
	Server->UpdateAndSend({OwningClient});

	DestroyClient(OwningClient);
	FReplicationSystemTestClient* Client = CreateClient();
	UE_NET_ASSERT_EQ(Client->ConnectionIdOnServer, RemovedConnectionId);

	UE_NET_ASSERT_EQ(Server->ReplicationSystem->GetOwningNetConnection(ServerObject->NetRefHandle), InvalidConnectionId);

	Server->UpdateAndSend({Client});
	UE_NET_ASSERT_EQ(Server->ReplicationSystem->GetOwningNetConnection(ServerObject->NetRefHandle), InvalidConnectionId);
}

UE_NET_TEST_FIXTURE(FTestRemovedConnectionOwnershipFixture, OwnerFilteredObjectIsNotCreatedForConnectionReusingOwnerId)
{
	FReplicationSystemTestClient* OwningClient = CreateClient();
	const uint32 RemovedConnectionId = OwningClient->ConnectionIdOnServer;

	UTestReplicatedIrisObject* ServerObject = Server->CreateObject();
	Server->ReplicationSystem->SetFilter(ServerObject->NetRefHandle, ToOwnerFilterHandle);
	Server->ReplicationSystem->SetOwningNetConnection(ServerObject->NetRefHandle, RemovedConnectionId);
	Server->UpdateAndSend({OwningClient});
	UE_NET_ASSERT_NE(OwningClient->GetReplicationBridge()->GetReplicatedObject(ServerObject->NetRefHandle), nullptr);

	DestroyClient(OwningClient);
	FReplicationSystemTestClient* Client = CreateClient();
	UE_NET_ASSERT_EQ(Client->ConnectionIdOnServer, RemovedConnectionId);

	Server->UpdateAndSend({Client});
	UE_NET_ASSERT_EQ(Client->GetReplicationBridge()->GetReplicatedObject(ServerObject->NetRefHandle), nullptr);
}

UE_NET_TEST_FIXTURE(FTestRemovedConnectionOwnershipFixture, OwnerOnlyStateIsNotReplicatedToConnectionReusingOwnerId)
{
	FReplicationSystemTestClient* OwningClient = CreateClient();
	const uint32 RemovedConnectionId = OwningClient->ConnectionIdOnServer;

	UTestReplicatedIrisObject* ServerObject = Server->CreateObject(GetConditionalComponents());
	Server->ReplicationSystem->SetOwningNetConnection(ServerObject->NetRefHandle, RemovedConnectionId);
	Server->UpdateAndSend({OwningClient});

	DestroyClient(OwningClient);
	FReplicationSystemTestClient* Client = CreateClient();
	UE_NET_ASSERT_EQ(Client->ConnectionIdOnServer, RemovedConnectionId);

	GetConditionalState(ServerObject)->ToOwnerA = 13;
	GetConditionalState(ServerObject)->SkipOwnerA = 37;
	Server->UpdateAndSend({Client});

	const UTestReplicatedIrisObject* ClientObject = Client->GetObjectAs<UTestReplicatedIrisObject>(ServerObject->NetRefHandle);
	UE_NET_ASSERT_NE(ClientObject, nullptr);
	UE_NET_ASSERT_EQ(GetConditionalState(ClientObject)->ToOwnerA, 0);
	UE_NET_ASSERT_EQ(GetConditionalState(ClientObject)->SkipOwnerA, 37);
}

UE_NET_TEST_FIXTURE(FTestRemovedConnectionOwnershipFixture, AutonomousOnlyStateIsNotReplicatedToConnectionReusingAutonomousId)
{
	FReplicationSystemTestClient* AutonomousClient = CreateClient();
	const uint32 RemovedConnectionId = AutonomousClient->ConnectionIdOnServer;

	UTestReplicatedIrisObject* ServerObject = Server->CreateObject(GetConditionalComponents());
	Server->ReplicationSystem->SetReplicationConditionConnectionFilter(ServerObject->NetRefHandle, EReplicationCondition::RoleAutonomous, RemovedConnectionId, true);
	Server->UpdateAndSend({AutonomousClient});

	DestroyClient(AutonomousClient);
	FReplicationSystemTestClient* Client = CreateClient();
	UE_NET_ASSERT_EQ(Client->ConnectionIdOnServer, RemovedConnectionId);

	GetConditionalState(ServerObject)->AutonomousOnlyInt = 13;
	GetConditionalState(ServerObject)->SimulatedOnlyInt = 37;
	Server->UpdateAndSend({Client});

	const UTestReplicatedIrisObject* ClientObject = Client->GetObjectAs<UTestReplicatedIrisObject>(ServerObject->NetRefHandle);
	UE_NET_ASSERT_NE(ClientObject, nullptr);
	UE_NET_ASSERT_EQ(GetConditionalState(ClientObject)->AutonomousOnlyInt, 0);
	UE_NET_ASSERT_EQ(GetConditionalState(ClientObject)->SimulatedOnlyInt, 37);
}

// A subobject holds a copy of its root's owner, also when it is added after the owner was set.
UE_NET_TEST_FIXTURE(FTestRemovedConnectionOwnershipFixture, SubObjectOwnerIsClearedWhenOwningConnectionIsRemoved)
{
	FReplicationSystemTestClient* OwningClient = CreateClient();
	const uint32 RemovedConnectionId = OwningClient->ConnectionIdOnServer;

	UTestReplicatedIrisObject* ServerObject = Server->CreateObject(GetConditionalComponents());
	UTestReplicatedIrisObject* ServerSubObject = Server->CreateSubObject(ServerObject->NetRefHandle, GetConditionalComponents());
	Server->ReplicationSystem->SetOwningNetConnection(ServerObject->NetRefHandle, RemovedConnectionId);
	Server->UpdateAndSend({OwningClient});

	UTestReplicatedIrisObject* ServerLateSubObject = Server->CreateSubObject(ServerObject->NetRefHandle, GetConditionalComponents());
	Server->UpdateAndSend({OwningClient});
	UE_NET_ASSERT_EQ(Server->ReplicationSystem->GetOwningNetConnection(ServerSubObject->NetRefHandle), RemovedConnectionId);
	UE_NET_ASSERT_EQ(Server->ReplicationSystem->GetOwningNetConnection(ServerLateSubObject->NetRefHandle), RemovedConnectionId);

	DestroyClient(OwningClient);
	FReplicationSystemTestClient* Client = CreateClient();
	UE_NET_ASSERT_EQ(Client->ConnectionIdOnServer, RemovedConnectionId);

	UE_NET_ASSERT_EQ(Server->ReplicationSystem->GetOwningNetConnection(ServerSubObject->NetRefHandle), InvalidConnectionId);
	UE_NET_ASSERT_EQ(Server->ReplicationSystem->GetOwningNetConnection(ServerLateSubObject->NetRefHandle), InvalidConnectionId);

	for (UTestReplicatedIrisObject* Object : {ServerSubObject, ServerLateSubObject})
	{
		GetConditionalState(Object)->ToOwnerA = 13;
		GetConditionalState(Object)->SkipOwnerA = 37;
	}
	Server->UpdateAndSend({Client});

	for (const UTestReplicatedIrisObject* Object : {ServerSubObject, ServerLateSubObject})
	{
		const UTestReplicatedIrisObject* ClientSubObject = Client->GetObjectAs<UTestReplicatedIrisObject>(Object->NetRefHandle);
		UE_NET_ASSERT_NE(ClientSubObject, nullptr);
		UE_NET_ASSERT_EQ(GetConditionalState(ClientSubObject)->ToOwnerA, 0);
		UE_NET_ASSERT_EQ(GetConditionalState(ClientSubObject)->SkipOwnerA, 37);
	}
}

UE_NET_TEST_FIXTURE(FTestRemovedConnectionOwnershipFixture, OtherConnectionKeepsOwnershipWhenAConnectionIsRemoved)
{
	FReplicationSystemTestClient* RemovedClient = CreateClient();
	FReplicationSystemTestClient* OtherClient = CreateClient();
	const uint32 RemovedConnectionId = RemovedClient->ConnectionIdOnServer;
	const uint32 OtherConnectionId = OtherClient->ConnectionIdOnServer;

	UTestReplicatedIrisObject* RemovedClientObject = Server->CreateObject(GetConditionalComponents());
	UTestReplicatedIrisObject* OtherClientObject = Server->CreateObject(GetConditionalComponents());
	Server->ReplicationSystem->SetOwningNetConnection(RemovedClientObject->NetRefHandle, RemovedConnectionId);
	Server->ReplicationSystem->SetOwningNetConnection(OtherClientObject->NetRefHandle, OtherConnectionId);
	Server->ReplicationSystem->SetReplicationConditionConnectionFilter(OtherClientObject->NetRefHandle, EReplicationCondition::RoleAutonomous, OtherConnectionId, true);
	Server->UpdateAndSend({RemovedClient, OtherClient});

	DestroyClient(RemovedClient);
	FReplicationSystemTestClient* Client = CreateClient();
	UE_NET_ASSERT_EQ(Client->ConnectionIdOnServer, RemovedConnectionId);

	UE_NET_ASSERT_EQ(Server->ReplicationSystem->GetOwningNetConnection(OtherClientObject->NetRefHandle), OtherConnectionId);

	GetConditionalState(OtherClientObject)->ToOwnerA = 13;
	GetConditionalState(OtherClientObject)->AutonomousOnlyInt = 37;
	Server->UpdateAndSend({OtherClient, Client});

	const UTestReplicatedIrisObject* OtherClientCopy = OtherClient->GetObjectAs<UTestReplicatedIrisObject>(OtherClientObject->NetRefHandle);
	UE_NET_ASSERT_NE(OtherClientCopy, nullptr);
	UE_NET_ASSERT_EQ(GetConditionalState(OtherClientCopy)->ToOwnerA, 13);
	UE_NET_ASSERT_EQ(GetConditionalState(OtherClientCopy)->AutonomousOnlyInt, 37);

	const UTestReplicatedIrisObject* ClientCopy = Client->GetObjectAs<UTestReplicatedIrisObject>(OtherClientObject->NetRefHandle);
	UE_NET_ASSERT_NE(ClientCopy, nullptr);
	UE_NET_ASSERT_EQ(GetConditionalState(ClientCopy)->ToOwnerA, 0);
	UE_NET_ASSERT_EQ(GetConditionalState(ClientCopy)->AutonomousOnlyInt, 0);
}

UE_NET_TEST_FIXTURE(FTestRemovedConnectionOwnershipFixture, OwnerCanBeSetToConnectionReusingOwnerId)
{
	FReplicationSystemTestClient* OwningClient = CreateClient();
	const uint32 RemovedConnectionId = OwningClient->ConnectionIdOnServer;

	UTestReplicatedIrisObject* ServerObject = Server->CreateObject(GetConditionalComponents());
	Server->ReplicationSystem->SetFilter(ServerObject->NetRefHandle, ToOwnerFilterHandle);
	Server->ReplicationSystem->SetOwningNetConnection(ServerObject->NetRefHandle, RemovedConnectionId);
	Server->UpdateAndSend({OwningClient});

	DestroyClient(OwningClient);
	FReplicationSystemTestClient* Client = CreateClient();
	UE_NET_ASSERT_EQ(Client->ConnectionIdOnServer, RemovedConnectionId);

	Server->ReplicationSystem->SetOwningNetConnection(ServerObject->NetRefHandle, Client->ConnectionIdOnServer);
	UE_NET_ASSERT_EQ(Server->ReplicationSystem->GetOwningNetConnection(ServerObject->NetRefHandle), Client->ConnectionIdOnServer);

	GetConditionalState(ServerObject)->ToOwnerA = 13;
	Server->UpdateAndSend({Client});

	const UTestReplicatedIrisObject* ClientObject = Client->GetObjectAs<UTestReplicatedIrisObject>(ServerObject->NetRefHandle);
	UE_NET_ASSERT_NE(ClientObject, nullptr);
	UE_NET_ASSERT_EQ(GetConditionalState(ClientObject)->ToOwnerA, 13);
}

// The connection is removed before an update has processed the owner change.
UE_NET_TEST_FIXTURE(FTestRemovedConnectionOwnershipFixture, OwnerSetInSameFrameAsConnectionRemovalIsCleared)
{
	FReplicationSystemTestClient* OwningClient = CreateClient();
	const uint32 RemovedConnectionId = OwningClient->ConnectionIdOnServer;

	UTestReplicatedIrisObject* OwnerFilteredObject = Server->CreateObject();
	Server->ReplicationSystem->SetFilter(OwnerFilteredObject->NetRefHandle, ToOwnerFilterHandle);
	UTestReplicatedIrisObject* ServerObject = Server->CreateObject(GetConditionalComponents());
	UTestReplicatedIrisObject* ServerSubObject = Server->CreateSubObject(ServerObject->NetRefHandle, GetConditionalComponents());
	Server->UpdateAndSend({OwningClient});

	Server->ReplicationSystem->SetOwningNetConnection(OwnerFilteredObject->NetRefHandle, RemovedConnectionId);
	Server->ReplicationSystem->SetOwningNetConnection(ServerObject->NetRefHandle, RemovedConnectionId);
	DestroyClient(OwningClient);
	FReplicationSystemTestClient* Client = CreateClient();
	UE_NET_ASSERT_EQ(Client->ConnectionIdOnServer, RemovedConnectionId);

	for (UTestReplicatedIrisObject* Object : {ServerObject, ServerSubObject})
	{
		GetConditionalState(Object)->ToOwnerA = 13;
	}
	Server->UpdateAndSend({Client});

	UE_NET_ASSERT_EQ(Server->ReplicationSystem->GetOwningNetConnection(ServerObject->NetRefHandle), InvalidConnectionId);
	UE_NET_ASSERT_EQ(Server->ReplicationSystem->GetOwningNetConnection(ServerSubObject->NetRefHandle), InvalidConnectionId);
	UE_NET_ASSERT_EQ(Client->GetReplicationBridge()->GetReplicatedObject(OwnerFilteredObject->NetRefHandle), nullptr);
	for (const UTestReplicatedIrisObject* Object : {ServerObject, ServerSubObject})
	{
		const UTestReplicatedIrisObject* ClientObject = Client->GetObjectAs<UTestReplicatedIrisObject>(Object->NetRefHandle);
		UE_NET_ASSERT_NE(ClientObject, nullptr);
		UE_NET_ASSERT_EQ(GetConditionalState(ClientObject)->ToOwnerA, 0);
	}
}

UE_NET_TEST_FIXTURE(FTestRemovedConnectionOwnershipFixture, OwnerIsKeptWhenClearOwnersOnConnectionRemovedIsDisabled)
{
	TGuardConsoleVariable<bool> DisableClearOwnersGuard(TEXT("net.Iris.ClearOwnersOnConnectionRemoved"), false);

	FReplicationSystemTestClient* OwningClient = CreateClient();
	const uint32 RemovedConnectionId = OwningClient->ConnectionIdOnServer;

	UTestReplicatedIrisObject* ServerObject = Server->CreateObject(GetConditionalComponents());
	Server->ReplicationSystem->SetOwningNetConnection(ServerObject->NetRefHandle, RemovedConnectionId);
	Server->ReplicationSystem->SetReplicationConditionConnectionFilter(ServerObject->NetRefHandle, EReplicationCondition::RoleAutonomous, RemovedConnectionId, true);
	Server->UpdateAndSend({OwningClient});

	DestroyClient(OwningClient);
	FReplicationSystemTestClient* Client = CreateClient();
	UE_NET_ASSERT_EQ(Client->ConnectionIdOnServer, RemovedConnectionId);

	UE_NET_ASSERT_EQ(Server->ReplicationSystem->GetOwningNetConnection(ServerObject->NetRefHandle), RemovedConnectionId);

	GetConditionalState(ServerObject)->ToOwnerA = 13;
	GetConditionalState(ServerObject)->AutonomousOnlyInt = 37;
	Server->UpdateAndSend({Client});

	const UTestReplicatedIrisObject* ClientObject = Client->GetObjectAs<UTestReplicatedIrisObject>(ServerObject->NetRefHandle);
	UE_NET_ASSERT_NE(ClientObject, nullptr);
	UE_NET_ASSERT_EQ(GetConditionalState(ClientObject)->ToOwnerA, 13);
	UE_NET_ASSERT_EQ(GetConditionalState(ClientObject)->AutonomousOnlyInt, 37);
}

// SetProxyConnection treats the connection's autonomous role as simulated.
UE_NET_TEST_FIXTURE(FTestRemovedConnectionOwnershipFixture, AutonomousAsSimulatedIsClearedWhenConnectionIsRemoved)
{
	FReplicationSystemTestClient* ProxyClient = CreateClient();
	const uint32 RemovedConnectionId = ProxyClient->ConnectionIdOnServer;
	Server->ReplicationSystem->SetProxyConnection(RemovedConnectionId, true);

	DestroyClient(ProxyClient);
	FReplicationSystemTestClient* Client = CreateClient();
	UE_NET_ASSERT_EQ(Client->ConnectionIdOnServer, RemovedConnectionId);

	UTestReplicatedIrisObject* ServerObject = Server->CreateObject(GetConditionalComponents());
	Server->ReplicationSystem->SetOwningNetConnection(ServerObject->NetRefHandle, Client->ConnectionIdOnServer);
	Server->ReplicationSystem->SetReplicationConditionConnectionFilter(ServerObject->NetRefHandle, EReplicationCondition::RoleAutonomous, Client->ConnectionIdOnServer, true);
	GetConditionalState(ServerObject)->AutonomousOnlyInt = 13;
	GetConditionalState(ServerObject)->SimulatedOnlyInt = 37;
	Server->UpdateAndSend({Client});

	const UTestReplicatedIrisObject* ClientObject = Client->GetObjectAs<UTestReplicatedIrisObject>(ServerObject->NetRefHandle);
	UE_NET_ASSERT_NE(ClientObject, nullptr);
	UE_NET_ASSERT_EQ(GetConditionalState(ClientObject)->AutonomousOnlyInt, 13);
	UE_NET_ASSERT_EQ(GetConditionalState(ClientObject)->SimulatedOnlyInt, 0);
}

// A client replication system does not replicate objects, so it has no dirty object tracking.
UE_NET_TEST_FIXTURE(FTestRemovedConnectionOwnershipFixture, OwnerCanBeSetAndClearedOnClient)
{
	FReplicationSystemTestClient* Client = CreateClient();

	UTestReplicatedIrisObject* ServerObject = Server->CreateObject();
	Server->UpdateAndSend({Client});
	UE_NET_ASSERT_NE(Client->GetReplicationBridge()->GetReplicatedObject(ServerObject->NetRefHandle), nullptr);

	const uint32 OwningConnectionId = Client->AddConnection();
	Client->ReplicationSystem->SetOwningNetConnection(ServerObject->NetRefHandle, OwningConnectionId);
	UE_NET_ASSERT_EQ(Client->ReplicationSystem->GetOwningNetConnection(ServerObject->NetRefHandle), OwningConnectionId);

	Client->RemoveConnection(OwningConnectionId);
	UE_NET_ASSERT_EQ(Client->ReplicationSystem->GetOwningNetConnection(ServerObject->NetRefHandle), InvalidConnectionId);
}

}
