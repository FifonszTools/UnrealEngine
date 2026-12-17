// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using EpicGames.Core;
using Microsoft.AspNetCore.Builder;
using Microsoft.AspNetCore.Hosting;
using Microsoft.AspNetCore.Http;
using Microsoft.AspNetCore.Server.Kestrel.Core;
using Microsoft.Extensions.DependencyInjection;
using Microsoft.Extensions.DependencyInjection.Extensions;
using Microsoft.Extensions.Hosting;

using Newtonsoft.Json;
using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Runtime.CompilerServices;
using System.Text;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;

namespace Gauntlet
{
	/// <summary>
	/// Contains all relevant information for a registered RPC route on a target
	/// </summary>
	[DebuggerDisplay("{Name}")]
	public class RpcDefinition
	{
		public string Name;
		public string Route;
		public string Verb;
		public string InputContentType;
		public List<RpcArgumentDesc> Args;
	}
	/// <summary>
	/// Definition of a ledger entry when looking at our request history
	/// </summary>
	public class RpcLedgerEntry
	{
		public string RpcName;
		public string RequestTimestamp;
		public string RequestBody;
	}

	/// <summary>
	/// Definition of an individual argument expected by an RPC. 
	/// </summary>
	[DebuggerDisplay("{Name}")]
	public class RpcArgumentDesc
	{
		public string Name;
		public string Type;
		public string Desc;
		public bool Optional;
	}
	/// <summary>
	/// Full response body and code.
	/// </summary>
	public class ResponseData
	{
		public string ResponseBody;
		public int ResponseCode;
		public ResponseData()
		{
			ResponseBody = "";
			ResponseCode = (int)HttpStatusCode.OK;
		}
	}

	/// <summary>
	/// Description for a route mapping that we are listening on from Gauntlet. 
	/// </summary>
	public class RouteMapping : IEquatable<RouteMapping>
	{
		public string Path;
		public string Verb;
		public RouteMapping(string InPath, string InVerb = "post")
		{
			Path = InPath.ToLower();
			Verb = InVerb.ToLower();
		}

		public override bool Equals(object TargetObject)
		{
			return this.Equals(TargetObject as RouteMapping);
		}

		// IEquatable so dictionary lookups bind to this overload directly instead of routing
		// through Equals(object) and its cast on every probe.
		public bool Equals(RouteMapping InMap)
		{
			return InMap != null
				&& InMap.Path.ToLower() == Path.ToLower()
				&& InMap.Verb.ToLower() == Verb.ToLower();
		}

		public override int GetHashCode()
		{
			string OverallString = string.Format("{0}|{1}", Path.ToLower(), Verb.ToLower());
			return OverallString.GetHashCode();
		}
		public override string ToString()
		{
			return string.Format("{0}|{1}", Path.ToLower(), Verb.ToLower());
		}

	}

	/// <summary>
	/// Singleton responsible for all of the communication from Gauntlet to the targets.
	/// </summary>
	public partial class RpcExecutor
	{
		private static RpcExecutor ExecutorInstance = null;
		private static readonly object ThreadLock = new object();
		public static GauntletHttpClient ExecutorClient = new GauntletHttpClient();

		protected static int GauntletRPCListenPort = 23232;
		protected RpcTargetRegistry ActiveTargetRegistry = null;

		/// <summary>
		/// Command line value added to the relay port, to the RPC port of every target that runs on this machine, and to the
		/// default game and beacon ports of a local server, so several tests can run on one machine when each uses a different
		/// offset. Targets on consoles and other machines keep their fixed ports: devkits only allow fixed inbound ports, and
		/// those ports are not shared with this machine. -ServerPortStart and -BeaconPortStart win when they differ from their defaults.
		/// Runs need offsets further apart than their count of targets per role and of test configs, e.g. steps of 100.
		/// Read from the global command line only.
		/// </summary>
		internal const string PortOffsetParam = "RpcPortOffset";

		/// <summary>
		/// Largest -RpcPortOffset. Keeps offset targets below the next role's base port (11321, 12321, 13321).
		/// </summary>
		internal const int MaxPortOffset = 899;

		/// <summary>
		/// Returns the value of -RpcPortOffset=N, or 0 when it is not given.
		/// </summary>
		/// <param name="InParams">Command line to read.</param>
		/// <exception cref="TestException">-RpcPortOffset has no value or is not a number from 0 to <see cref="MaxPortOffset"/>.</exception>
		internal static int ResolvePortOffset(Params InParams)
		{
			string RequestedOffsetString = InParams.ParseValue(PortOffsetParam, null);
			if (RequestedOffsetString == null && !InParams.ParseParam(PortOffsetParam))
			{
				return 0;
			}

			if (!int.TryParse(RequestedOffsetString, out int RequestedOffset) || RequestedOffset < 0 || RequestedOffset > MaxPortOffset)
			{
				throw new TestException("-{0} needs a number from 0 to {1}, got '{2}'.", PortOffsetParam, MaxPortOffset, RequestedOffsetString ?? string.Empty);
			}
			return RequestedOffset;
		}

		/// <summary>
		/// Bounded graceful shutdown budget. StopAsync will be forced to complete within this
		/// window so <see cref="ShutdownListenThread"/> cannot hang the caller.
		/// </summary>
		private static readonly TimeSpan ShutdownTimeout = TimeSpan.FromSeconds(5);

		/// <summary>
		/// Bounded startup wait: how long the synchronous <see cref="StartListenThread"/> will block waiting
		/// for the Kestrel host to bind before it either returns (running) or surfaces the startup error.
		/// </summary>
		private static readonly TimeSpan StartupTimeout = TimeSpan.FromSeconds(10);

		/// <summary>
		/// Floor applied to the disposal half of <see cref="ShutdownTimeout"/>. A graceful stop that
		/// consumes the entire budget must still leave a non-zero window to observe host disposal —
		/// otherwise the disposal task is abandoned and the host can report a completed shutdown while
		/// its listen socket is still bound, which a subsequent restart on the fixed
		/// <see cref="GauntletRPCListenPort"/> would then fail to rebind.
		/// </summary>
		private static readonly TimeSpan MinimumDisposeTimeout = TimeSpan.FromSeconds(1);

		/// <summary>
		/// Serializes all lifecycle transitions (start/stop) on a single instance. Distinct from the
		/// static <see cref="ThreadLock"/> that guards singleton construction.
		/// </summary>
		private readonly object LifecycleLock = new object();

		/// <summary>
		/// Currently-active relay host, or null when stopped. Guarded by <see cref="LifecycleLock"/>.
		/// </summary>
		private KestrelRpcRelayHost CurrentRelayHost = null;

		/// <summary>
		/// Disposal left in flight by a <see cref="ShutdownListenThread"/> that exceeded its budget,
		/// or null in the normal case where disposal completed before the timeout. Guarded by
		/// <see cref="LifecycleLock"/>.
		/// </summary>
		/// <remarks>
		/// Bounding the shutdown wait means <see cref="ShutdownListenThread"/> can return while the
		/// old host is still tearing down, and it releases <see cref="LifecycleLock"/> when it does.
		/// A <see cref="StartListenThread"/> that then wins the lock would race the dying host for
		/// the listen socket — invisible in tests, which bind port 0 and get a fresh port every
		/// time, but on the fixed <see cref="GauntletRPCListenPort"/> the rebind hits address-in-use
		/// and now fails the whole run. Handing the task forward lets the next start wait it out.
		/// </remarks>
		private Task PendingHostDisposal = null;

		/// <summary>
		/// Optional endpoint override supplied at construction. Non-null iff constructed via the
		/// internal test constructor. Immutable after construction — a test binds once and reads
		/// <see cref="BoundEndpoint"/> afterwards. Distinct from the production discovery path in
		/// <see cref="GetListenAddressAndPort"/> so the production log/child-command-line shape is preserved.
		/// </summary>
		private readonly IPEndPoint EndpointOverride;

		/// <summary>
		/// The actual endpoint the relay host bound to after the most recent successful
		/// <see cref="StartListenThread"/> (may differ from the requested endpoint when the
		/// requested port was 0). Null when the executor is not currently running. Internal so
		/// AutomationTool.Tests can observe the OS-assigned port; not part of the public surface.
		/// Guarded by <see cref="LifecycleLock"/> for writes.
		/// </summary>
		internal IPEndPoint BoundEndpoint { get; private set; }

		public static RpcExecutor Instance
		{
			get
			{
				lock (ThreadLock)
				{
					if (ExecutorInstance == null)
					{
						ExecutorInstance = new RpcExecutor();
						ExecutorClient.Timeout = Globals.Params.ParseParam("NoRPCHttpTimeout") ? Timeout.InfiniteTimeSpan 
							: TimeSpan.FromMilliseconds(Globals.Params.ParseValue("RPCHttpTimeoutInMilliseconds", 100 * 1000));
					}
					return ExecutorInstance;
				}
			}
		}

		/// <summary>
		/// Production constructor. Delegates to the endpoint-override constructor with a null
		/// override so <see cref="GetListenEndpoint"/> falls back to the production discovery path.
		/// </summary>
		private RpcExecutor()
			: this(EndpointOverrideParam: null)
		{
		}

		/// <summary>
		/// Test constructor. Callers in <c>AutomationTool.Tests</c> pass an explicit
		/// <see cref="IPEndPoint"/> (typically <c>IPAddress.Loopback</c> with port 0) so a real
		/// Kestrel bind can be exercised without touching the fixed production port. After
		/// <see cref="StartListenThread"/>, the concrete OS-assigned endpoint is available on
		/// <see cref="BoundEndpoint"/>. Internal — <see cref="InternalsVisibleToAttribute"/> in
		/// <c>Properties/AssemblyInfo.cs</c> makes this reachable from the test assembly without
		/// widening the public API.
		/// </summary>
		/// <param name="EndpointOverrideParam">Endpoint to bind (address + port); when null, the
		/// production discovery path is used.</param>
		internal RpcExecutor(IPEndPoint EndpointOverrideParam)
		{
			EndpointOverride = EndpointOverrideParam;
		}

		// Note: no finalizer. The previous ~RpcExecutor called RequestListener.Abort() from the GC
		// finalizer thread, which is unsafe (order of finalization, thread-affinity, and Abort()'s
		// disposed-listener semantics). Deterministic shutdown is done via ShutdownListenThread().

		/// <summary>
		/// Enables a message queue for each target application in the current test, reducing async lock contention
		/// </summary>
		/// <param name="CurrentRegistry">RpcTargetRegistry for the currently running test</param>
		public void SetRpcTargetRegistry(RpcTargetRegistry CurrentRegistry, [CallerFilePath] string Caller = "", [CallerLineNumber] int Line = 0)
		{
			if (ActiveTargetRegistry != null && ActiveTargetRegistry != CurrentRegistry)
			{
				Log.Warning($"{nameof(SetRpcTargetRegistry)} unexpectedly invoked from {Caller} line {Line} while another registry was already set. This may disable RPC communication in another running test.");
			}
			ActiveTargetRegistry = CurrentRegistry;
		}

		/// <summary>
		/// The "ip:port" the relay advertises to targets, resolved once per process.
		/// </summary>
		/// <remarks>
		/// Memoization is load-bearing, not an optimization. Fortnite passes this string to every
		/// target as <c>-externalrpclistenaddress</c> from ~20 separate call sites (see
		/// <c>FortTest.RpcTargetConfiguration.cs</c> and the per-test node configs), and those calls
		/// happen during role setup — before <see cref="StartListenThread"/> binds. Re-running the
		/// NIC enumeration per call means a VPN connect/disconnect or adapter flap between two calls
		/// can hand the client and the server different addresses, or advertise an address that is
		/// not the one Kestrel went on to bind. Resolving once guarantees every consumer — the
		/// command line, the log line, and <see cref="GetListenEndpoint"/> — agrees.
		/// </remarks>
		private static string CachedListenAddressAndPort = null;
		private static readonly object ListenAddressLock = new object();

		public static string GetListenAddressAndPort()
		{
			lock (ListenAddressLock)
			{
				if (CachedListenAddressAndPort == null)
				{
					CachedListenAddressAndPort = ResolveListenAddressAndPort();
				}
				return CachedListenAddressAndPort;
			}
		}

		/// <summary>
		/// One-shot NIC discovery backing <see cref="GetListenAddressAndPort"/>. Call that instead —
		/// this is deliberately uncached so the memoization stays in exactly one place.
		/// </summary>
		private static string ResolveListenAddressAndPort()
		{
			string LocalIP = "127.0.0.1";
			try
			{
				IEnumerable<NetworkInterface> NetworkInterfaces = NetworkInterface.GetAllNetworkInterfaces()
					.Where(ni => ni.OperationalStatus == OperationalStatus.Up
								&& ni.NetworkInterfaceType != NetworkInterfaceType.Loopback
								&& ni.NetworkInterfaceType != NetworkInterfaceType.Tunnel)
					// Prefer a routable interface (one with an IPv4 default gateway), else on VPN we bind to an
					// unroutable address and traffic dies with "Network unreachable".
					.OrderByDescending(ni => ni.GetIPProperties().GatewayAddresses.Any(G => G.Address.AddressFamily == AddressFamily.InterNetwork
								&& !G.Address.Equals(IPAddress.Any)));

				foreach (var ni in NetworkInterfaces)
				{
					IPInterfaceProperties IpProperties = ni.GetIPProperties();
					UnicastIPAddressInformation Ipv4Address = IpProperties.UnicastAddresses
						.FirstOrDefault(ip => ip.Address.AddressFamily == AddressFamily.InterNetwork
								&& ip.Address.GetAddressBytes()[0] != 169);

					if (Ipv4Address != null)
					{
						LocalIP = Ipv4Address.Address.ToString();
						break;
					}
				}
			}
			catch (Exception ex)
			{
				Log.Verbose($"Failed to get network IP, using loopback: {ex.Message}");
			}
			return String.Format("{0}:{1}", LocalIP, GauntletRPCListenPort + ResolvePortOffset(Globals.Params));
		}

		/// <summary>
		/// Resolves the endpoint the relay will actually bind to for this instance.
		/// Returns the constructor-supplied override when present (test path); otherwise falls
		/// back to the production discovery path — parsing the same "ip:port" string
		/// <see cref="GetListenAddressAndPort"/> exposes for the child command-line contract, so
		/// production and Kestrel-bind selection stay in lockstep. That lockstep depends on
		/// <see cref="GetListenAddressAndPort"/> being memoized: both sides must read one
		/// resolution, not two independent NIC enumerations.
		/// </summary>
		internal IPEndPoint GetListenEndpoint()
		{
			if (EndpointOverride != null)
			{
				return EndpointOverride;
			}

			string AddressAndPort = GetListenAddressAndPort();
			int ColonIndex = AddressAndPort.LastIndexOf(':');
			IPAddress LocalIP = IPAddress.Loopback;
			int Port = GauntletRPCListenPort;
			if (ColonIndex > 0)
			{
				if (!IPAddress.TryParse(AddressAndPort.Substring(0, ColonIndex), out LocalIP))
				{
					LocalIP = IPAddress.Loopback;
				}
				if (!int.TryParse(AddressAndPort.Substring(ColonIndex + 1), out Port))
				{
					Port = GauntletRPCListenPort;
				}
			}
			return new IPEndPoint(LocalIP, Port);
		}

		public ConcurrentQueue<GauntletIncomingRpcMessage> IncomingMessageQueue = [];
		protected ConcurrentDictionary<GauntletRpcDelegateRegistryFilter, GauntletIncomingRpcMessageDelegate> MessageDelegates = [];
		protected ConcurrentDictionary<RouteMapping, GauntletHttpRouteDelegate> HttpRoutes = [];

		protected object ReceivedTerminationCallLock = new ();
		private bool _bHasReceivedTerminationCall = false;
		public bool bHasReceivedTerminationCall
		{
			get
			{
				lock(ReceivedTerminationCallLock)
				{
					return _bHasReceivedTerminationCall;
				}
			}
			private set
			{
				lock (ReceivedTerminationCallLock)
				{
					_bHasReceivedTerminationCall = value;
				}
			}
		}

		public virtual void HandleIncomingMessage(string MessageBody, ResponseData CallResponse)
		{
			CallResponse.ResponseCode = (int)HttpStatusCode.OK;
			GauntletIncomingRpcMessage IncomingMessage = JsonConvert.DeserializeObject<GauntletIncomingRpcMessage>(MessageBody);
			if (IncomingMessage != null)
			{
				FireRelevantMessageDelegates(IncomingMessage);

				if (null == ActiveTargetRegistry)
				{
					IncomingMessageQueue.Enqueue(IncomingMessage);
				}
				else
				{
					RpcTarget Target = ActiveTargetRegistry.GetTarget(IncomingMessage.SenderId);
					if( null == Target )
					{
						Log.Warning($"No RPC target registered for '{IncomingMessage.SenderId}' in active registry; routing to central queue to prevent message loss (Category: '{IncomingMessage.Category}').");
						IncomingMessageQueue.Enqueue(IncomingMessage);
					}
					else
					{
						Target.IncomingMessageQueue.Enqueue(IncomingMessage);
					}
				}
				CallResponse.ResponseBody = String.Format("New message enqueued! Source: {0} \n Category: {1} \n Payload: {2} \n", IncomingMessage.SenderId, IncomingMessage.Category, IncomingMessage.Payload);
			}
			else
			{
				CallResponse.ResponseBody = "Body could not be processed. Contents: " + MessageBody;
				CallResponse.ResponseCode = (int)HttpStatusCode.UnprocessableEntity;
			}
			Log.Verbose(CallResponse.ResponseBody);
		}

		public List<GauntletIncomingRpcMessage> GetNewMessages(bool bClearMessageQueue = true)
		{
			List<GauntletIncomingRpcMessage> NewMessages = [];
			int TargetsMessageCount = 0;
			if(null != ActiveTargetRegistry)
			{
				foreach (RpcTarget Target in ActiveTargetRegistry.RpcTargets.Values)
				{
					TargetsMessageCount += Target.IncomingMessageQueue.Count;
				}
			}
			if (IncomingMessageQueue.Count == 0 && TargetsMessageCount == 0)
			{
				return NewMessages;
			}

			PopulateNewMessagesFromCentralQueue(NewMessages, bClearMessageQueue);
			PopulateNewMessagesFromActiveTargetQueues(NewMessages, bClearMessageQueue);
			return NewMessages;
		}

		/// <summary>
		/// Returns the string representations of all messages across all queues, without modifying the queues.
		/// </summary>
		/// <returns>List of message strings formatted as "[SenderId][Category] Payload"</returns>
		public List<string> GetAllMessageStrings()
		{
			return GetNewMessages(bClearMessageQueue: false)
				.Select(Msg => $"[{Msg.SenderId}][{Msg.Category}] {Msg.Payload}")
				.ToList();
		}

		private void PopulateNewMessagesFromQueue(ConcurrentQueue<GauntletIncomingRpcMessage> Queue, List<GauntletIncomingRpcMessage> Messages, bool bClearMessageQueue)
		{
			int InitialCount = Queue.Count;
			if (InitialCount > 0)
			{
				if (bClearMessageQueue)
				{
					for(int MessageIndex = 0; MessageIndex < InitialCount; ++MessageIndex)
					{
						if(Queue.TryDequeue(out GauntletIncomingRpcMessage NewMessage))
						{
							Messages.Add(new GauntletIncomingRpcMessage(NewMessage));
						}
						else
						{
							Log.Warning("Message queue unexpectedly dequeued from another thread. RPC messages may be missing.");
						}
					}
				}
				else
				{
					foreach (GauntletIncomingRpcMessage NewMessage in Queue)
					{
						Messages.Add(new GauntletIncomingRpcMessage(NewMessage));
					}
				}
			}
		}

		private void PopulateNewMessagesFromCentralQueue(List<GauntletIncomingRpcMessage> Messages, bool bClearMessageQueue = true)
		{
			PopulateNewMessagesFromQueue(IncomingMessageQueue, Messages, bClearMessageQueue);
		}

		private void PopulateNewMessagesFromActiveTargetQueues(List<GauntletIncomingRpcMessage> Messages, bool bClearMessageQueue = true)
		{
			if (null != ActiveTargetRegistry)
			{
				foreach (RpcTarget Target in ActiveTargetRegistry.RpcTargets.Values)
				{
					PopulateNewMessagesFromQueue(Target.IncomingMessageQueue, Messages, bClearMessageQueue);
				}
			}
		}

		/// <summary>
		/// Dequeues a number messages, allowing new messages to be concurrently enqueued
		/// </summary>
		private void SafeClearMessages(ConcurrentQueue<GauntletIncomingRpcMessage> Queue, int MessagesToClear)
		{
			for (int MessageIndex = 0; MessageIndex < MessagesToClear; ++MessageIndex)
			{
				Queue.TryDequeue(out GauntletIncomingRpcMessage Unused);
			}
		}

		public void ClearIncomingMessageQueue()
		{
			SafeClearMessages(IncomingMessageQueue, IncomingMessageQueue.Count);
			if (null != ActiveTargetRegistry)
			{
				foreach (RpcTarget Target in ActiveTargetRegistry.RpcTargets.Values)
				{
					SafeClearMessages(Target.IncomingMessageQueue, Target.IncomingMessageQueue.Count);
				}
			}
		}

		public void ClearMessageDelegates()
		{
			MessageDelegates.Clear();
		}

		/// <summary>
		/// Checks a single message for matches against a list of message filters to see if it matches any of them.
		/// </summary>
		/// <param name="NewMessage">Gauntlet inbound message to be checked if it matches the filters</param>
		/// <param name="MessageFilters">List of filters that represent the message(s) that we are looking
		/// for </param>
		/// <returns></returns>
		public int GetMessageFilterMatches(GauntletIncomingRpcMessage NewMessage, List<GauntletRpcDelegateRegistryFilter> MessageFilters)
		{
			int FiltersMatched = 0;

			if (NewMessage == null)
			{
				Log.Warning("Cannot check message because it is null.");
				return 0;
			}

			if (MessageFilters == null || MessageFilters.Count == 0)
			{
				Log.Warning("No Filter provided, cannot match without a filter.");
				return 0;
			}

			foreach (GauntletRpcDelegateRegistryFilter MessageFilter in MessageFilters.Where(filter => NewMessage.MatchesMessageFilter(filter)).ToList())
			{
				string SenderId = string.IsNullOrEmpty(NewMessage.SenderId) ? "Any Sender ID" : NewMessage.SenderId;
				string Category = string.IsNullOrEmpty(NewMessage.Category) ? "Any Category" : NewMessage.Category;
				string Payload = string.IsNullOrEmpty(NewMessage.Payload) ? "Any Payload" : NewMessage.Payload;

				Log.Info("Incoming message from RPC Target: {0} Found! Category: {1} Payload: {2}", SenderId, Category, Payload);

				FiltersMatched++;
			}

			return FiltersMatched;
		}

		/// <summary>
		/// Process a message queue and return how many messages match a filter, optionally retaining any unmatched messages. <see cref="GauntletRpcDelegateRegistryFilter"/>
		/// </summary>
		/// <param name="MessageQueue">Queue to search for matches</param>
		/// <param name="QueueLock">Lock object guarding the queue</param>
		/// <param name="MessageFilters">List of Filters that match message properties</param>
		/// <param name="bSaveUnmatchedMessages">Preserve entries in MessageQueue which are not matched. When false all entries are purged from the queue.</param>
		/// <returns>Count of matched messages</returns>
		private int ConsumeIncomingMessagesFromQueue(ConcurrentQueue<GauntletIncomingRpcMessage> MessageQueue, List<GauntletRpcDelegateRegistryFilter> MessageFilters, bool bSaveUnmatchedMessages)
		{
			ArgumentNullException.ThrowIfNull(MessageQueue);
			ArgumentNullException.ThrowIfNull(MessageFilters);
			if (MessageFilters.Count == 0)
			{
				Log.Warning("Requested Incoming Messages to be matched, but no filters were provided to match against.");
				return 0;
			}

			int MatchesFound = 0;
			List<GauntletIncomingRpcMessage> UnmatchedMessages = [];
			List<GauntletIncomingRpcMessage> NewMessages = [];
			PopulateNewMessagesFromQueue(MessageQueue, NewMessages, bClearMessageQueue: true);
			foreach (var Message in NewMessages)
			{
				if (GetMessageFilterMatches(Message, MessageFilters) > 0)
				{
					++MatchesFound;
				}
				else if(bSaveUnmatchedMessages)
				{
					UnmatchedMessages.Add(Message);
				}
			}
			
			foreach (var Message in UnmatchedMessages)
			{
				MessageQueue.Enqueue(Message);
			}
			Log.Verbose("Matched {0} messages from {1} filters.", MatchesFound, MessageFilters.Count);
			return MatchesFound;
		}

		/// <summary>
		/// Process an RpcTarget's queue and return how many messages match a filter, optionally retaining any unmatched messages. <see cref="GauntletRpcDelegateRegistryFilter"/>
		/// </summary>
		/// <param name="Target">Queue to search for matches</param>
		/// <param name="MessageFilters">List of Filters that match message properties</param>
		/// <param name="bSaveUnmatchedMessages">Preserve entries in MessageQueue which are not matched. When false all entries are purged from the queue.</param>
		/// <returns>Count of matched messages</returns>
		public int ConsumeIncomingMessagesFromTarget(RpcTarget Target, List<GauntletRpcDelegateRegistryFilter> MessageFilters, bool bSaveUnmatchedMessages)
		{
			return ConsumeIncomingMessagesFromQueue(Target.IncomingMessageQueue, MessageFilters, bSaveUnmatchedMessages);
		}

		/// <summary>
		/// Process all active queues and return how many messages match a filter, optionally retaining any unmatched messages. <see cref="GauntletRpcDelegateRegistryFilter"/>
		/// </summary>
		/// <param name="MessageFilters">List of Filters that match message properties</param>
		/// <param name="bSaveUnmatchedMessages">Preserve entries in MessageQueue which are not matched. When false all entries are purged from the queue.</param>
		/// <returns>Count of matched messages</returns>
		public int ConsumeIncomingMessagesFromAllQueues(List<GauntletRpcDelegateRegistryFilter> MessageFilters, bool bSaveUnmatchedMessages)
		{
			int MatchesFound = ConsumeIncomingMessagesFromQueue(IncomingMessageQueue, MessageFilters, bSaveUnmatchedMessages);

			if (null != ActiveTargetRegistry)
			{
				foreach (RpcTarget Target in ActiveTargetRegistry.RpcTargets.Values)
				{
					MatchesFound += ConsumeIncomingMessagesFromTarget(Target, MessageFilters, bSaveUnmatchedMessages);
				}
			}
			return MatchesFound;
		}

		/// <summary>
		/// Checks the IncomingMessages queue for messages matching a list of GauntletRpcDelegateRegistryFilters, which represent 
		/// all of the messages that we are looking for. 
		/// </summary>
		/// <param name="MessageFilters">List of GauntletRpcDelegateRegistryFilters which hold the message properties we are checking
		/// for. DesiredSenderId, DesiredCategory, and DesiredPayload can be null and will act as wild cards allowing you to match on 
		/// specific messages or groups of messages.</param>
		/// <param name="bSaveUnmatchedMessages">If true, messages that are in the IncomingMessages queue but do not match our filter 
		/// will be preserved and can be later matched. If false, then all new messages retrieved are purged regardless of if they were 
		/// matched or not. Matched messages are always removed.</param>
		/// <returns>The number of matched messages found.</returns>
		public int CheckIncomingMessages(List<GauntletRpcDelegateRegistryFilter> MessageFilters, bool bSaveUnmatchedMessages)
		{
			Log.Info("Checking for new Messages from {0} Targets. Category: {1}, Contents: {2}", MessageFilters.Count, MessageFilters[0].DesiredCategory, MessageFilters[0].DesiredPayload);
			int MatchesFound = ConsumeIncomingMessagesFromAllQueues(MessageFilters, bSaveUnmatchedMessages);
			Log.Info("Found {0} messages from {1} targets.", MatchesFound, MessageFilters.Count);
			return MatchesFound;
		}

		/// <summary>
		/// Checks the IncomingMessages queue for a message matching a category and payload contents for a list of RPC Targets
		/// </summary>
		/// <param name="InTargets">Targets to check if there are incoming messages for</param>
		/// <param name="TargetMessageCategory">Category of message to be checked.</param>
		/// <param name="TargetMessagePayload">All or part of the contens of the message payload to be checked. Is case sensitive. </param>
		/// <param name="bSaveUnmatchedMessages">If true, messages that are in the IncomingMessages queue but do not match our filter 
		/// will be preserved and can be later matched. If false, then all new messages retrieved are purged regardless of if they were 
		/// matched or not. Matched messages are always removed.</param>
		/// <returns>The number of matched messages found.</returns>
		public int CheckIncomingMessages(List<RpcTarget> InTargets, string TargetMessageCategory, string TargetMessagePayload, bool bSaveUnmatchedMessages)
		{
			List<GauntletRpcDelegateRegistryFilter> NewFilters = new List<GauntletRpcDelegateRegistryFilter>();

			foreach(RpcTarget Target in InTargets)
			{
				NewFilters.Add(new GauntletRpcDelegateRegistryFilter(Target.TargetName, TargetMessageCategory, TargetMessagePayload, false));
			}

			return CheckIncomingMessages(NewFilters, bSaveUnmatchedMessages);

		}

		/// <summary>
		/// Basic filter class that allows users to filter what incoming messages they would like to fire their delegate functions on.
		/// Null values act as wild cards.
		/// </summary>
		public class GauntletRpcDelegateRegistryFilter
		{
			public string DesiredSenderId;
			public string DesiredCategory;
			public string DesiredPayload;
			public bool bDeregisterAfterFirstTrigger;
			public GauntletRpcDelegateRegistryFilter(string InSender, string InCategory, string InPayload, bool bInDeregisterAfterFirstTrigger)
			{
				DesiredSenderId = InSender;
				DesiredCategory = InCategory;
				DesiredPayload = InPayload;
				bDeregisterAfterFirstTrigger = bInDeregisterAfterFirstTrigger;
			}

		}

		/// <summary>
		/// Basic class for handling and deserializing incoming messages from Unreal processes
		/// </summary>
		public class GauntletIncomingRpcMessage
		{
			public string SenderId;
			public string Category;
			public string Payload;

			public GauntletIncomingRpcMessage()
			{
				SenderId = string.Empty;
				Category = string.Empty;
				Payload = string.Empty;

			}

			public GauntletIncomingRpcMessage(GauntletIncomingRpcMessage CopyTarget)
			{
				SenderId = CopyTarget.SenderId;
				Category = CopyTarget.Category;
				Payload = CopyTarget.Payload;
			}

			public GauntletIncomingRpcMessage(string InSender, string InCategory, string InPayload)
			{
				SenderId = InSender;
				Category = InCategory;
				Payload = InPayload;
			}

			public bool MatchesMessageFilter(GauntletRpcDelegateRegistryFilter MessageFilter)
			{
				if (!string.IsNullOrEmpty(MessageFilter.DesiredSenderId) && SenderId != MessageFilter.DesiredSenderId)
				{
					return false;
				}
				if (!string.IsNullOrEmpty(MessageFilter.DesiredCategory) && Category != MessageFilter.DesiredCategory)
				{
					return false;
				}
				if (!string.IsNullOrEmpty(MessageFilter.DesiredPayload) && Payload != MessageFilter.DesiredPayload)
				{
					return false;
				}
				return true;
			}
		} 

		/// <summary>
		/// Delegate type for incoming messages from Unreal processes.
		/// </summary>
		public delegate void GauntletIncomingRpcMessageDelegate(GauntletIncomingRpcMessage Message);

		/// <summary>
		///  Delegate registry function. Set any fields that don't matter to the filter to "" or String.Empty, and your delegate
		///  will fire off any time a message comes in that matches all criteria of your filter. It does not fuzzy match.
		/// </summary>
		/// <param name="FunctionToRun"> Delegate of function to run. Signature is void YourFunction(GauntletIncomingRpcMessage IncMessage)</param>
		/// <param name="SenderFilter">If you care about what process the message is sent from, put it here.</param>
		/// <param name="CategoryFilter">Message category you care about filtering on.</param>
		/// <param name="PayloadFilter">Exact message payload you'd likte to trigger on.</param>
		public virtual void RegisterMessageDelegate(GauntletIncomingRpcMessageDelegate FunctionToRun, string SenderFilter = "", string CategoryFilter = "", string PayloadFilter = "", bool bDeregisterAfterTrigger = false)
		{
			if (string.IsNullOrEmpty(SenderFilter) && string.IsNullOrEmpty(CategoryFilter) && string.IsNullOrEmpty(PayloadFilter))
			{
				Log.Warning("Cannot register Delegate with no filter at all.");
				return;
			}
			
			if(MessageDelegates.TryAdd(new GauntletRpcDelegateRegistryFilter(SenderFilter, CategoryFilter, PayloadFilter, bDeregisterAfterTrigger), FunctionToRun))
			{
				Log.Info("New delegate registered: " + SenderFilter + " | " + CategoryFilter + " | " + PayloadFilter);
			}
			else
			{
				Log.Error("Unexpectedly failed to register new delegate with duplicate filter");
			}
		}

		/// <summary>
		/// Delegate deregistry function. We will remove the delegate only if it matches everything passed in exactly.
		/// </summary>
		/// <param name="FunctionToRun">Function delegate name.</param>
		/// <param name="SenderFilter">Sender filter for the delegate trigger.</param>
		/// <param name="CategoryFilter">Category filter for the delegate trigger.</param>
		/// <param name="PayloadFilter">Payload filter for the delegate trigger.</param>
		/// <returns></returns>
		public virtual bool DeregisterMessageDelegate(GauntletIncomingRpcMessageDelegate FunctionToRun, string SenderFilter = "", string CategoryFilter = "", string PayloadFilter = "")
		{
			bool bDeregisteredDelegate = false;
			foreach (GauntletRpcDelegateRegistryFilter MessageFilter in MessageDelegates.Keys)
			{
				if (MessageFilter.DesiredSenderId == SenderFilter && MessageFilter.DesiredCategory == CategoryFilter && MessageFilter.DesiredPayload == PayloadFilter)
				{
					if (MessageDelegates.TryGetValue(MessageFilter, out GauntletIncomingRpcMessageDelegate RegisteredFunction) && FunctionToRun == RegisteredFunction)
					{
						if(MessageDelegates.TryRemove(MessageFilter, out var Unused))
						{
							bDeregisteredDelegate = true;
							Log.Verbose("Delegate removed for filter: Sender: " + SenderFilter + " | Category: " + CategoryFilter + " | Payload: " + PayloadFilter);
						}
						else
						{
							Log.Verbose("Delegate unexpectedly already removed");
						}
					}
				}
			}

			return bDeregisteredDelegate;
		}


		protected virtual void FireRelevantMessageDelegates(GauntletIncomingRpcMessage NewMessage)
		{
			var MatchedFilters = MessageDelegates.Keys
				.Where(key => NewMessage.MatchesMessageFilter(key))
				.ToList();

			foreach (GauntletRpcDelegateRegistryFilter MessageFilter in MatchedFilters)
			{
				if (!MessageDelegates.TryGetValue(MessageFilter, out GauntletIncomingRpcMessageDelegate MessageDelegate))
				{
					continue;
				}

				MessageDelegate.Invoke(NewMessage);
				if (MessageFilter.bDeregisterAfterFirstTrigger)
				{
					MessageDelegates.TryRemove(MessageFilter, out var Unused);
				}
			}
		}

		/// <summary>
		/// Idempotent, synchronous start. Safe to call multiple times; a call while the relay is
		/// already running is a no-op with a warning. Restartable after a matching
		/// <see cref="ShutdownListenThread"/>.
		/// Fails fast with a descriptive message that includes the endpoint and port when the
		/// bind or startup fails.
		/// </summary>
		public void StartListenThread()
		{
			lock (LifecycleLock)
			{
				if (CurrentRelayHost != null && CurrentRelayHost.IsRunning)
				{
					Gauntlet.Log.Info(
						"RPC Executor tried to start a new listening host but one is already running on {Endpoint}",
						BoundEndpoint != null ? BoundEndpoint.ToString() : GetListenAddressAndPort());
					return;
				}

				// Reset termination state so a restart cycle after ShutdownListenThread works.
				bHasReceivedTerminationCall = false;

				// Clear any stale bound endpoint left over from a prior failed start.
				BoundEndpoint = null;

				// A prior shutdown may have returned while its host was still disposing. Settle that
				// before binding, or the two hosts race for the listen socket.
				WaitForPendingHostDisposal();

				// The /sendmessage route is always the built-in inbound message handler. The
				// dynamic /updateip route is registered by RpcTargetRegistry via RegisterHttpRoute
				// once a target registry attaches; the Kestrel middleware dispatches from the
				// shared HttpRoutes dictionary so no per-route rebind is required.
				RegisterHttpRoute(new RouteMapping("/sendmessage"), HandleIncomingMessage, true);

				IPEndPoint RequestedEndpoint = GetListenEndpoint();

				KestrelRpcRelayHost NewHost;
				try
				{
					NewHost = new KestrelRpcRelayHost(RequestedEndpoint, HttpRoutes, this);
					NewHost.Start();
				}
				catch (Exception Ex)
				{
					// Fail fast with a descriptive, actionable error including endpoint and port.
					string EndpointStr = $"http://{RequestedEndpoint.Address}:{RequestedEndpoint.Port}/";
					Log.Error(KnownLogEvents.Gauntlet,
						"RPC relay failed to start on {Endpoint} (port {Port}): {Error}",
						EndpointStr, RequestedEndpoint.Port, Ex.Message);
					throw new InvalidOperationException(
						$"Failed to start Gauntlet RPC relay on {EndpointStr} (port {RequestedEndpoint.Port}). See inner exception.", Ex);
				}

				CurrentRelayHost = NewHost;
				// After a successful Start, the host has resolved the actual bound endpoint from
				// Kestrel's IServerAddressesFeature. This is the endpoint tests should target
				// (matters when the requested port was 0).
				BoundEndpoint = NewHost.BoundEndpoint;

				// Production log messages continue to use the shape callers expect for the child
				// command-line contract; tests read BoundEndpoint directly.
				if (EndpointOverride == null)
				{
					Console.WriteLine(String.Format("Listening on port {0}...", RequestedEndpoint.Port));
					Log.Info("Base URL is: http://{0}/", GetListenAddressAndPort());
				}
				else
				{
					Log.Info("Base URL is: http://{0}/ (test override)", BoundEndpoint);
				}
			}
		}

		/// <summary>
		/// Blocks until a disposal handed forward by a previous <see cref="ShutdownListenThread"/>
		/// settles, so a restart cannot race the dying host for the listen socket. A no-op in the
		/// normal case, where shutdown already disposed the host inside its budget.
		/// Must be called while holding <see cref="LifecycleLock"/>.
		/// </summary>
		private void WaitForPendingHostDisposal()
		{
			Task Pending = PendingHostDisposal;
			PendingHostDisposal = null;

			if (Pending == null || Pending.IsCompleted)
			{
				return;
			}

			Log.Info(KnownLogEvents.Gauntlet,
				"Waiting for the previous RPC relay host to finish disposing before rebinding.");
			try
			{
				Pending.WaitAsync(ShutdownTimeout).GetAwaiter().GetResult();
			}
			catch (Exception Ex)
			{
				// Bounded on purpose — a wedged disposal must not make startup unbounded. If the
				// socket really is still held, the bind below fails fast with a descriptive error
				// rather than hanging here.
				Log.Warning(KnownLogEvents.Gauntlet,
					"Previous RPC relay host disposal did not settle before restart: {Error}", Ex.Message);
			}
		}

		/// <summary>
		/// Idempotent, synchronous shutdown. Safe to call multiple times. The graceful stop is
		/// bounded by <see cref="ShutdownTimeout"/> so a wedged host cannot hang the caller.
		/// After shutdown the executor can be started again via <see cref="StartListenThread"/>.
		/// </summary>
		public void ShutdownListenThread()
		{
			Gauntlet.Log.Verbose("RPC Executor shutting down Listen Thread");
			lock (LifecycleLock)
			{
				bHasReceivedTerminationCall = true;

				if (CurrentRelayHost == null)
				{
					// Already stopped: clear any lingering BoundEndpoint from a failed start attempt
					// so restart semantics are deterministic.
					BoundEndpoint = null;
					return;
				}

				KestrelRpcRelayHost HostToStop = CurrentRelayHost;
				CurrentRelayHost = null;
				// Clear BoundEndpoint before Stop so a concurrent observer never sees a stale
				// endpoint pointing at a torn-down host.
				BoundEndpoint = null;

				try
				{
					// Non-null only when disposal outran the budget; the next StartListenThread
					// waits on it before rebinding so a restart cannot race the dying host.
					PendingHostDisposal = HostToStop.Stop(ShutdownTimeout);
				}
				catch (Exception Ex)
				{
					Log.Warning(KnownLogEvents.Gauntlet,
						"RPC relay stop encountered an error (continuing): {Error}", Ex.Message);
				}
			}
		}

		/// <summary>
		/// Delegate type for handling messages on a http route.
		/// </summary>
		public delegate void GauntletHttpRouteDelegate(string MessageBody, ResponseData CallResponse);

		public void RegisterHttpRoute(RouteMapping Path, GauntletHttpRouteDelegate RouteDelegate, bool bOverrideIfExists = false)
		{
			if (HttpRoutes.ContainsKey(Path))
			{
				if (bOverrideIfExists)
				{
					Log.Info(string.Format("Overwriting endpoint {0} | {1} with new delegate.", Path.Path, Path.Verb));
					HttpRoutes[Path] = RouteDelegate;
				}
				else
				{
					Log.Error(string.Format("Unable to register endpoint {0} | {1}  as that route is already in use and bOverrideIfExists is set to false.", Path.Path, Path.Verb));
				}
			}
			else
			{
				Log.Info(string.Format("Registering endpoint {0} | {1} with new delegate.", Path.Path, Path.Verb));
				if(!HttpRoutes.TryAdd(Path, RouteDelegate))
				{
					Log.Error($"Unexpectedly encountered existing RouteMapping for {Path}");
				}
			}
		}

		public void DeregisterHttpRoute(RouteMapping Path)
		{
			if (HttpRoutes.ContainsKey(Path) && HttpRoutes.TryRemove(Path, out var Unused))
			{
				Log.Info(string.Format("Deregistered endpoint {0}", Path));
			}
			else
			{
				Log.Info(string.Format("Failed to deregister nonexistant endpoint {0}", Path));
			}
		}

		/// <summary>
		/// Kestrel-backed relay host. Binds a raw socket via <see cref="KestrelServerOptions.Listen(IPAddress,int)"/>
		/// (no HttpListener, no URL ACLs, no admin required). Uses a single terminal middleware for
		/// exact case-insensitive path+verb dispatch against the executor's <see cref="HttpRoutes"/>.
		/// </summary>
		private sealed class KestrelRpcRelayHost
		{
			private readonly IPEndPoint RequestedEndpoint;
			private readonly ConcurrentDictionary<RouteMapping, GauntletHttpRouteDelegate> Routes;
			private readonly RpcExecutor Owner;
			private WebApplication App;

			public bool IsRunning { get; private set; }

			/// <summary>
			/// Resolved after Start via Kestrel's <c>IServerAddressesFeature</c>. Matters when the
			/// requested port was 0 — the OS assigns the concrete port on bind, so the requested
			/// endpoint is not what a client should connect to. Null before Start / after Stop.
			/// </summary>
			public IPEndPoint BoundEndpoint { get; private set; }

			public KestrelRpcRelayHost(IPEndPoint InEndpoint, ConcurrentDictionary<RouteMapping, GauntletHttpRouteDelegate> InRoutes, RpcExecutor InOwner)
			{
				RequestedEndpoint = InEndpoint;
				Routes = InRoutes;
				Owner = InOwner;
			}

			public void Start()
			{
				WebApplicationBuilder Builder = WebApplication.CreateBuilder();
				// AutomationTool owns process-signal handling. The embedded relay must not install
				// ConsoleLifetime handlers that intercept Ctrl+C or SIGTERM for the whole process.
				Builder.Services.RemoveAll<IHostLifetime>();
				Builder.Services.AddSingleton<IHostLifetime, EmbeddedHostLifetime>();

				// Note: we intentionally do NOT reconfigure Builder.Logging here — the
				// Microsoft.Extensions.Logging LoggingBuilderExtensions type is exported from two
				// assemblies in the .NET 10 shared framework (Microsoft.Extensions.Logging and
				// Microsoft.Extensions.Logging.Configuration), which produces a CS0433 ambiguity in
				// this assembly. Kestrel's default logging is acceptable for the relay.
				Builder.WebHost.ConfigureKestrel(Options =>
				{
					// Raw socket bind. No URL ACLs. No admin. A port of 0 requests an
					// ephemeral OS-assigned port that we resolve after StartAsync completes.
					Options.Listen(RequestedEndpoint.Address, RequestedEndpoint.Port);

					// MinRequestBodyDataRate = null disables Kestrel's minimum-throughput read
					// timeout so slow test targets on constrained hardware or under heavy IO load
					// do not have their request bodies aborted with a 408 mid-upload — matching
					// HttpListener, which had no such rate check. No other limit is relaxed:
					// MaxRequestBodySize, RequestHeadersTimeout, KeepAliveTimeout,
					// MaxRequestHeadersTotalSize, MaxRequestLineSize etc. keep their defaults.
					Options.Limits.MinRequestBodyDataRate = null;
				});

				App = Builder.Build();

				// Single terminal middleware — no MVC, no controllers, no routing table.
				// App.Run is terminal by definition: it never calls the next delegate, so ANY
				// middleware registered after this line (App.Use, App.Map, UseRouting, ...) is dead
				// code that will never run for any request. New behavior belongs inside
				// HandleRequestAsync, or must be registered above this call.
				App.Run(HandleRequestAsync);

				// StartAsync completes only once the socket is bound (or throws with a bind error).
				// Block synchronously with a bounded timeout so lifecycle stays deterministic.
				using (CancellationTokenSource StartCts = new CancellationTokenSource(StartupTimeout))
				{
					try
					{
						App.StartAsync(StartCts.Token).GetAwaiter().GetResult();
					}
					catch
					{
						// Best-effort cleanup so a failed start doesn't leak a half-initialized host.
						// Bound the disposal wait: a hung DisposeAsync must not turn a failed Start
						// into an unbounded hang. Task.WaitAsync surfaces a TimeoutException if the
						// disposal task does not complete within ShutdownTimeout; both that and any
						// disposal exception are swallowed because the outer throw preserves the
						// original start failure as the caller-visible error.
						try
						{
							App.DisposeAsync().AsTask().WaitAsync(ShutdownTimeout).GetAwaiter().GetResult();
						}
						catch { /* swallow */ }
						App = null;
						throw;
					}
				}

				// Resolve the actual bound endpoint. When the caller requested port 0, this is
				// the OS-assigned port; when a concrete port was requested, it matches. The
				// feature is populated by Kestrel during StartAsync.
				BoundEndpoint = ResolveBoundEndpoint(App, RequestedEndpoint);

				IsRunning = true;
			}

			/// <summary>
			/// Stops and disposes the host, bounded by <paramref name="Timeout"/> shared across both
			/// phases. Returns the still-running disposal task when disposal did not finish inside
			/// that budget so the caller can gate a subsequent <see cref="Start"/> on it; returns
			/// null in the normal case where teardown completed.
			/// </summary>
			public Task Stop(TimeSpan Timeout)
			{
				if (App == null)
				{
					IsRunning = false;
					BoundEndpoint = null;
					return null;
				}

				Task PendingDisposal = null;

				Stopwatch StopTimer = Stopwatch.StartNew();
				try
				{
					using (CancellationTokenSource StopCts = new CancellationTokenSource(Timeout))
					{
						App.StopAsync(StopCts.Token).GetAwaiter().GetResult();
					}
				}
				finally
				{
					// Share the caller's deadline with disposal so shutdown cannot consume one full
					// timeout waiting for StopAsync and another waiting for DisposeAsync. The
					// remaining share is floored at MinimumDisposeTimeout: a StopAsync that burns the
					// whole budget must still leave a window to observe disposal, because abandoning
					// the disposal task while reporting a completed shutdown is what allows a listen
					// socket to survive into the next StartListenThread and fail the rebind.
					TimeSpan RemainingTimeout = Timeout - StopTimer.Elapsed;
					if (RemainingTimeout < MinimumDisposeTimeout)
					{
						RemainingTimeout = MinimumDisposeTimeout;
					}

					Task DisposeTask = App.DisposeAsync().AsTask();
					try
					{
						DisposeTask.WaitAsync(RemainingTimeout).GetAwaiter().GetResult();
					}
					catch (TimeoutException)
					{
						// Disposal is still running. Hand it back rather than abandoning it: the
						// listen socket may still be held, and on the fixed GauntletRPCListenPort a
						// rebind that races a dying host fails with address-in-use.
						Log.Warning(KnownLogEvents.Gauntlet,
							"RPC relay host did not complete disposal within {Timeout}; deferring the wait to the next start.",
							Timeout);
						PendingDisposal = DisposeTask;
					}
					catch (Exception Ex)
					{
						Log.Warning(KnownLogEvents.Gauntlet,
							"RPC relay host disposal failed: {Error}", Ex.Message);
					}

					// Observe any eventual fault unconditionally so a late failure cannot surface as
					// an unobserved TaskException on the finalizer thread, whether or not the caller
					// ends up waiting on the handed-back task. A no-op when disposal succeeded.
					DisposeTask.ContinueWith(
						Completed => Log.Verbose($"Late RPC relay host disposal failed: {Completed.Exception?.Message}"),
						TaskContinuationOptions.OnlyOnFaulted | TaskContinuationOptions.ExecuteSynchronously);

					App = null;
					IsRunning = false;
					BoundEndpoint = null;
				}

				return PendingDisposal;
			}

			private sealed class EmbeddedHostLifetime : IHostLifetime
			{
				public Task WaitForStartAsync(CancellationToken CancellationToken)
				{
					return Task.CompletedTask;
				}

				public Task StopAsync(CancellationToken CancellationToken)
				{
					return Task.CompletedTask;
				}
			}

			/// <summary>
			/// Reads the actual endpoint Kestrel bound from <c>IServer.Features</c> /
			/// <c>IServerAddressesFeature</c>. Falls back to the requested endpoint if the
			/// addresses list is unexpectedly empty (would only happen for a misconfigured host);
			/// this keeps Start non-fatal on that unlikely path since the socket is already bound.
			/// </summary>
			private static IPEndPoint ResolveBoundEndpoint(WebApplication InApp, IPEndPoint InRequested)
			{
				try
				{
					Microsoft.AspNetCore.Hosting.Server.IServer Server = InApp.Services.GetService(typeof(Microsoft.AspNetCore.Hosting.Server.IServer))
						as Microsoft.AspNetCore.Hosting.Server.IServer;
					Microsoft.AspNetCore.Hosting.Server.Features.IServerAddressesFeature AddressesFeature =
						Server?.Features.Get<Microsoft.AspNetCore.Hosting.Server.Features.IServerAddressesFeature>();
					if (AddressesFeature != null)
					{
						foreach (string Address in AddressesFeature.Addresses)
						{
							if (Uri.TryCreate(Address, UriKind.Absolute, out Uri Parsed) && Parsed.Port > 0)
							{
								// Prefer the requested IP over Uri.Host, which can be a name like
								// "localhost" rather than an address; only the port is unknown here.
								//
								// The exception is a wildcard request. 0.0.0.0 and [::] are bind-only
								// addresses — echoing one back would hand callers something they
								// cannot connect to — so report loopback with the resolved port.
								// Not reachable today (only IPAddress.Loopback or a concrete NIC
								// address is ever passed in) but the wildcard is the obvious next
								// thing someone binds, and the failure would be silent.
								IPAddress ResolvedAddress = InRequested.Address;
								if (ResolvedAddress.Equals(IPAddress.Any))
								{
									ResolvedAddress = IPAddress.Loopback;
								}
								else if (ResolvedAddress.Equals(IPAddress.IPv6Any))
								{
									ResolvedAddress = IPAddress.IPv6Loopback;
								}
								return new IPEndPoint(ResolvedAddress, Parsed.Port);
							}
						}
					}
				}
				catch (Exception Ex)
				{
					Log.Verbose($"Could not resolve Kestrel bound endpoint from IServerAddressesFeature, falling back to requested endpoint: {Ex.Message}");
				}
				return InRequested;
			}

			/// <summary>
			/// Resolve the request-body <see cref="Encoding"/> from a Content-Type header value,
			/// matching legacy <c>HttpListenerRequest.ContentEncoding</c> semantics: if the
			/// header declares a valid <c>charset</c> parameter (e.g. <c>text/plain; charset=iso-8859-1</c>)
			/// return the matching encoding; if the header is absent, has no charset parameter,
			/// or names a charset that <see cref="Encoding.GetEncoding(string)"/> refuses (unknown
			/// or malformed), fall back to <see cref="Encoding.UTF8"/> without throwing so the
			/// listener cannot be crashed by a single malformed request header.
			/// </summary>
			private static Encoding ResolveRequestBodyEncoding(string ContentTypeHeader)
			{
				if (string.IsNullOrEmpty(ContentTypeHeader))
				{
					return Encoding.UTF8;
				}
				try
				{
					// System.Net.Mime.ContentType parses the RFC-2045 header (media type +
					// parameters) and normalizes the charset key; failure throws instead of
					// returning null, so both are handled by the surrounding catch.
					System.Net.Mime.ContentType Parsed = new System.Net.Mime.ContentType(ContentTypeHeader);
					if (!string.IsNullOrEmpty(Parsed.CharSet))
					{
						return Encoding.GetEncoding(Parsed.CharSet);
					}
				}
				catch (Exception Ex)
				{
					Log.Verbose($"Ignoring malformed Content-Type charset '{ContentTypeHeader}', falling back to UTF-8: {Ex.Message}");
				}
				return Encoding.UTF8;
			}

			private async Task HandleRequestAsync(HttpContext Context)
			{
				RouteMapping CallPath = new RouteMapping(Context.Request.Path.Value ?? string.Empty, Context.Request.Method);
				Log.Verbose(string.Format("In relay middleware for {0} | {1}", CallPath.Path, CallPath.Verb));

				ResponseData CallResponse = new ResponseData
				{
					// Preserve the legacy HttpListener 404 body verbatim so existing tests /
					// clients that string-match this response continue to succeed.
					ResponseBody = "This endpoint is not handled"
				};

				// Hash lookup rather than a linear scan. RouteMapping lowercases both fields in its
				// constructor and keys Equals and GetHashCode off the same "path|verb" pair, so the
				// dictionary resolves exactly the case-insensitive match the previous foreach did.
				// TryGetValue leaves the out parameter null when the route is not registered.
				Routes.TryGetValue(CallPath, out GauntletHttpRouteDelegate MatchedDelegate);

				bool bInConnectionIo = false;
				try
				{
					if (MatchedDelegate != null)
					{
						// Decode the request body using the charset declared on Content-Type when
						// present and valid (e.g. ISO-8859-1). Legacy HttpListener honored
						// HttpListenerRequest.ContentEncoding, which was populated from the same
						// header; existing Gauntlet callers that post non-UTF-8 bodies rely on
						// that. A malformed / unknown charset must NOT crash the listener — we
						// fall back to UTF-8, matching the pre-Kestrel behavior when the header
						// was absent.
						Encoding RequestEncoding = ResolveRequestBodyEncoding(Context.Request.ContentType);

						string RequestBody;
						using (StreamReader Reader = new StreamReader(Context.Request.Body, RequestEncoding))
						{
							bInConnectionIo = true;
							RequestBody = await Reader.ReadToEndAsync();
							bInConnectionIo = false;
						}

						MatchedDelegate.Invoke(RequestBody, CallResponse);
						Context.Response.StatusCode = CallResponse.ResponseCode;
					}
					else
					{
						Context.Response.StatusCode = (int)HttpStatusCode.NotFound;
					}

					// Preserve the pre-Kestrel Content-Type header exactly ("text/plain", no
					// charset parameter) so downstream clients that string-match the header keep
					// working. The body bytes are UTF-8 — this matches the legacy behavior where
					// HttpListenerResponse.OutputStream was written with Encoding.UTF8 bytes while
					// Content-Type was set to bare "text/plain".
					Context.Response.ContentType = "text/plain";
					byte[] ResponseBuffer = Encoding.UTF8.GetBytes(CallResponse.ResponseBody ?? string.Empty);
					Context.Response.ContentLength = ResponseBuffer.Length;
					bInConnectionIo = true;
					await Context.Response.Body.WriteAsync(ResponseBuffer, 0, ResponseBuffer.Length);
				}
				catch (Exception Error)
				{
					// Set the status before logging. A throwing route delegate must not read as
					// success — without this the response completes with Kestrel's default 200 and
					// an empty body, so the caller cannot distinguish a failed RPC from one that
					// legitimately returned nothing. Doing it first also means a logging failure
					// cannot leave the caller with that misleading 200.
					//
					// Kestrel reports protocol-level rejections (an oversized body against
					// MaxRequestBodySize, a malformed request line) by throwing from the body read
					// inside this try, and those carry their own status — 413, 400 — which is far
					// more useful to the caller than a blanket 500. Honor it when present.
					//
					// HasStarted guards the case where the failure happened during the response
					// write: the status line is already on the wire and cannot be rewritten.
					if (!Context.Response.HasStarted)
					{
						Context.Response.StatusCode = Error is Microsoft.AspNetCore.Http.BadHttpRequestException BadRequest
							? BadRequest.StatusCode
							: (int)HttpStatusCode.InternalServerError;
					}

					try
					{
						if (Owner.bHasReceivedTerminationCall)
						{
							Log.SuspendECErrorParsing();
							Log.Info("Prevented Shutdown failure. Discarded response for call to {CallPath} because we are in the process of shutting down. Error: {ErrorMessage}", CallPath.Path, Error.Message);
							Log.ResumeECErrorParsing();
						}
						else if (bInConnectionIo && Context.RequestAborted.IsCancellationRequested)
						{
							// The body read or the response write ended because the connection was aborted: the route did not fail, and the caller's fate is the test's call
							Log.Info(KnownLogEvents.Horde_BuildHealth_Ignore, "Call to {CallPath} lost its connection before it completed. Error: {ErrorMessage}", CallPath.Path, Error.Message);
						}
						else
						{
							Log.SuspendECErrorParsing();
							Log.Warning("Call to {CallPath} failed. Error: {ErrorMessage}", CallPath.Path, Error.Message);
							Log.ResumeECErrorParsing();
						}
					}
					catch (Exception LoggingError)
					{
						// Gauntlet's log plumbing depends on AutomationTool global state that is not
						// always initialized (CommandUtils.IsBuildMachine throws when it is not).
						// A logging failure must not escape this terminal middleware and turn a
						// handled request failure into an aborted connection.
						Console.WriteLine($"Failed to log RPC relay error for {CallPath.Path}: {LoggingError.Message}");
					}
				}
			}
		}

		/// <summary>
		/// GET routes read their arguments from the query string (e.g. GetAllActorsInRadius reads Request.QueryParams), and
		/// the game's HTTP server rejects a GET with a body (invalid_content_length_header), so a GET sends its arguments
		/// as a query string only. Used by CallRpc and CallRpcAsync.
		/// </summary>
		internal static string AppendGetQueryString(string InRpcUrl, IReadOnlyDictionary<string, object> InArgs)
		{
			if (InArgs.Count == 0)
			{
				return InRpcUrl;
			}
			return InRpcUrl + "?" + string.Join("&", InArgs.Where(Arg => Arg.Value != null).Select(Arg =>
				$"{Uri.EscapeDataString(Arg.Key)}={Uri.EscapeDataString(Convert.ToString(Arg.Value, System.Globalization.CultureInfo.InvariantCulture))}"));
		}

		public static HttpResponseMessage CallRpc(RpcTarget InTarget, string RpcName, int Timeout = 5000, Dictionary<string, object> InArgs = null, string InContentType = "application/json")
		{
			return CallRpc(InTarget, RpcName, UseFreshConnection: false, Timeout, InArgs, InContentType);
		}

		public static HttpResponseMessage CallRpc(RpcTarget InTarget, string RpcName, bool UseFreshConnection, int Timeout = 5000, Dictionary<string, object> InArgs = null, string InContentType = "application/json")
		{
			string RpcUrl = InTarget.CreateRpcUrl(RpcName);
			RpcDefinition RpcEntry = InTarget.GetRpc(RpcName);

			Log.VeryVerbose($"Calling RPC {RpcName} on target {InTarget.TargetName} at {RpcUrl}");
			if (string.IsNullOrEmpty(RpcUrl) || RpcEntry == null)
			{
				Log.Verbose($"Failed Calling RPC {RpcName}");
				return null;
			}
			if (InArgs == null)
			{
				InArgs = new Dictionary<string, object>();
			}

			HttpMethod MethodToUse = new HttpMethod(RpcEntry.Verb);
			if (MethodToUse == HttpMethod.Get)
			{
				RpcUrl = AppendGetQueryString(RpcUrl, InArgs);
			}
			HttpRequestMessage RpcRequest = new HttpRequestMessage(MethodToUse, RpcUrl);
			RpcRequest.Headers.Add("rpcname", RpcName);
			RpcRequest.Headers.Connection.Add("keep-alive");
			RpcRequest.Headers.Add("Keep-Alive", $"{Timeout}");
			if (RpcEntry.Args != null && RpcEntry.Args.Count > 0)
			{
				foreach (RpcArgumentDesc ArgDesc in RpcEntry.Args)
				{
					object ArgValue;

					if (!InArgs.TryGetValue(ArgDesc.Name, out ArgValue))
					{
						if ( !ArgDesc.Optional )
						{
							Log.Warning(string.Format("RPC {0} lists mandatory argument {1} of type {2} which was not provided. Please either repair argument list or update RPC Definition.",
								RpcName, ArgDesc.Name, ArgDesc.Type));
						}
						continue;
					}
					
					if (ArgValue == null)
					{
						Log.Warning(string.Format("RPC {0} argument {1} of expected type {2} is null. If null is a possible value please make value optional in RPC instead.",
								RpcName, ArgDesc.Name, ArgDesc.Type));
						continue;
					}
					bool CastSucceeded = false;
					switch (ArgDesc.Type.ToLower())
					{
						case "bool":
							{
								CastSucceeded = ArgValue is bool;
								break;
							}
						case "int":
							{
								CastSucceeded = ArgValue is int;
								break;
							}
						case "float":
							{
								CastSucceeded = ArgValue is float;
								break;
							}
						case "double":
							{
								CastSucceeded = ArgValue is double;
								break;
							}
						case "string":
							{
								CastSucceeded = ArgValue is string;
								break;
							}
						case "object":
							{
								CastSucceeded = ArgValue is not null;
								break;
							}
						default:
							{
								// If listed object type is something not handled in this switch, either add a new handler or we basically just
								// accept that it is a var type that is not going to be automatically linted.
								break;
							}
					}
					if (!CastSucceeded)
					{
						Log.Warning(string.Format("RPC {0} unable to cast arg {1} value \"{2}\" to defined type {3}. Please either repair argument list or update RPC Definition.",
							RpcName, ArgDesc.Name, ArgValue, ArgDesc.Type));
					}
				}
			}
			if (InArgs.Count > 0 && MethodToUse != HttpMethod.Get)
			{
				ASCIIEncoding Encoding = new ASCIIEncoding();
				string JsonBody = JsonConvert.SerializeObject(InArgs);
				byte[] RequestBytes = Encoding.GetBytes(JsonBody);
				RpcRequest.Content = new StringContent(JsonBody);
			}
			// We might timeout calling CallRpc on a client that's closing - we do not want this to be a fail;
			try
			{
				// A new client creates its own handler and pool, avoiding idle connections left over from startup.
				using GauntletHttpClient FreshClient = UseFreshConnection
					? new GauntletHttpClient { Timeout = ExecutorClient.Timeout }
					: null;
				HttpResponseMessage RpcResponse = (FreshClient ?? ExecutorClient).Send(RpcRequest);
				return RpcResponse;
			}
			catch (Exception Error)
			{
				string Message = $"CallRpc for: {RpcName} failed with following exception: {Error}";

				Log.SuspendECErrorParsing();
				if (InTarget.IsInvalidated())
				{
					Log.Verbose(Message);
				}
				else
				{
					Log.Info(Message);
				}
				Log.ResumeECErrorParsing();
				return null;
			}
		}
		
		public static HttpResponseMessage CallRPCWithUrlParams(RpcTarget InTarget, string RpcName, Dictionary<string, object> InArgs, int Timeout = 5000,  string InContentType = "application/json")
        {
        	Log.VeryVerbose($"Calling RPC {RpcName}");
        	string RpcUrl = InTarget.CreateRpcUrl(RpcName);
        	RpcDefinition RpcEntry = InTarget.GetRpc(RpcName);
        	if (string.IsNullOrEmpty(RpcUrl) || RpcEntry == null)
        	{
        		Log.Verbose($"Failed Calling RPC {RpcName}");
        		return null;
        	}
            
            //format the arguments for the url, sanitizing to remove invalid characters e.g. & = and /
            //only special characters allowed are _ - and . 
            string UrlArgs = string.Empty;
            string SanitizingRegex = "[^a-zA-Z0-9._-]";
            foreach (KeyValuePair<string, object> Argument in InArgs)
            {
	            string Key = Regex.Replace(Argument.Key, SanitizingRegex, string.Empty);
	            if (Key != Argument.Key)
	            {
					Log.Verbose($"Argument Key {Argument.Key} sanitized to remove invalid characters. New Value: {Key}");    
	            }

	            string ArgumentValue = $"{Argument.Value}";
	            string Value = Regex.Replace(ArgumentValue, SanitizingRegex, string.Empty);
	            if (Value != ArgumentValue)
	            {
		            Log.Verbose($"Argument Value {ArgumentValue} sanitized to remove invalid characters. New Value: {Value}");   
	            }
	            
	            UrlArgs += $"{Key}={Value}";
	            if (!Argument.Equals(InArgs.Last()))
	            {
		            UrlArgs += "&";
	            }
            }
            RpcUrl = String.Format($"{RpcUrl}?{UrlArgs}");
            HttpMethod MethodToUse = new HttpMethod(RpcEntry.Verb);
        	HttpRequestMessage RpcRequest = new HttpRequestMessage(MethodToUse, RpcUrl);
			RpcRequest.Headers.Connection.Add("keep-alive");
			RpcRequest.Headers.Add("Keep-Alive", "600");

			// We might timeout calling CallRpc on a client that's closing - we do not want this to be a fail;
			try
        	{
				HttpResponseMessage RpcResponse = ExecutorClient.Send(RpcRequest);
        		return RpcResponse;
        	}
        	catch (Exception Error)
        	{
				string Message = $"CallRpc for: {RpcName} failed with following exception: {Error}";

				Log.SuspendECErrorParsing();
				if (InTarget.IsInvalidated())
				{
					Log.Verbose(Message);
				}
				else
				{
					Log.Info(Message);
				}
				Log.ResumeECErrorParsing();
        		return null;
        	}
        }
	}
}
