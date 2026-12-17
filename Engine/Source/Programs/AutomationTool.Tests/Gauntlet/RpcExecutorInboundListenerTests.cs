// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.IO;
using System.Diagnostics;
using System.Globalization;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Net.Sockets;
using System.Reflection;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Gauntlet;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using Logging = Microsoft.Extensions.Logging;

namespace AutomationTool.Tests.Gauntlet
{
	[TestClass]
	public sealed class RpcExecutorInboundListenerTests
	{
		/// <summary>
		/// Kestrel's default request-body cap, which the relay leaves in place and therefore
		/// enforces. Bodies at or below this succeed; the first byte past it is rejected with 413.
		/// </summary>
		private const int KestrelDefaultMaxRequestBodySize = 30_000_000;

		/// <summary>
		/// Worker-thread floor for the whole class. Route delegates are invoked synchronously, so a
		/// test that needs N requests resident inside the delegate simultaneously needs N thread-pool
		/// workers simultaneously. Beyond ThreadPool.MinThreads — which defaults to the processor
		/// count — the pool injects additional workers at roughly one or two per second, so on a 2-4
		/// core CI agent the last of eight concurrent requests can arrive several seconds late and
		/// blow the bounded waits in these tests. This floor leaves headroom for the blocked
		/// delegates plus the client-side request tasks.
		/// </summary>
		private const int MinimumWorkerThreads = 32;

		private static readonly TimeSpan HttpTimeout = TimeSpan.FromSeconds(10);

		private const string LostConnectionRoute = "/lost-connection-post";
		private const string FailingRoute = "/failing-post";
		private RpcExecutor? Executor;

		[ClassInitialize]
		public static void ClassSetup(TestContext Context)
		{
			ThreadPool.GetMinThreads(out int MinWorkerThreads, out int MinCompletionPortThreads);
			ThreadPool.SetMinThreads(Math.Max(MinWorkerThreads, MinimumWorkerThreads), MinCompletionPortThreads);

			// Gauntlet.Log throws when no UAT entry point set this flag; set it from the environment (InitializeIsBuildMachine needs GlobalCommandLine)
			try
			{
				_ = Automation.IsBuildMachine;
			}
			catch (AutomationException)
			{
				MethodInfo? Setter = typeof(Automation).GetProperty(nameof(Automation.IsBuildMachine))?.GetSetMethod(nonPublic: true);
				Assert.IsNotNull(Setter);
				bool bIsBuildMachine = int.TryParse(Environment.GetEnvironmentVariable("IsBuildMachine"), out int Value) && Value != 0;
				Setter.Invoke(null, new object[] { bIsBuildMachine });
			}
		}

		[TestCleanup]
		public void Cleanup()
		{
			Executor?.ShutdownListenThread();
			Executor = null;
		}

		[TestMethod]
		public async Task RegisteredPost_ForwardsUtf8BodyAndDelegateResponse()
		{
			// Arrange
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			const string RequestBody = "Gauntlet relay: café 東京 🚀";
			const string ExpectedResponseBody = "accepted: grüße 世界";
			string? ReceivedBody = null;
			TestExecutor.RegisterHttpRoute(new RouteMapping("/custom-response"), (Body, Response) =>
			{
				ReceivedBody = Body;
				Response.ResponseCode = (int)HttpStatusCode.Accepted;
				Response.ResponseBody = ExpectedResponseBody;
			});
			using HttpClient Client = StartAndCreateClient(TestExecutor);

			// Act
			(HttpStatusCode StatusCode, string Body, string ContentType) Result = await PostAsync(Client, "/custom-response", RequestBody);

			// Assert
			Assert.AreEqual(RequestBody, ReceivedBody);
			Assert.AreEqual(HttpStatusCode.Accepted, Result.StatusCode);
			Assert.AreEqual(ExpectedResponseBody, Result.Body);
			Assert.AreEqual("text/plain", Result.ContentType);
		}

		[TestMethod]
		public async Task RegisteredPost_DeclaredLatin1Charset_DecodesRequestBody()
		{
			// Arrange
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			string? ReceivedBody = null;
			TestExecutor.RegisterHttpRoute(new RouteMapping("/latin1"), (Body, _) => ReceivedBody = Body);
			using HttpClient Client = StartAndCreateClient(TestExecutor);
			using var Request = new HttpRequestMessage(HttpMethod.Post, "/latin1");
			Request.Content = new ByteArrayContent(Encoding.Latin1.GetBytes("café"));
			Request.Content.Headers.ContentType = new System.Net.Http.Headers.MediaTypeHeaderValue("text/plain")
			{
				CharSet = "iso-8859-1",
			};

			// Act
			using HttpResponseMessage Response = await Client.SendAsync(Request);

			// Assert
			Assert.AreEqual(HttpStatusCode.OK, Response.StatusCode);
			Assert.AreEqual("café", ReceivedBody);
		}

		[TestMethod]
		public async Task RegisteredPost_LargerThanMaxRequestBodySize_RejectedWithoutCallingDelegate()
		{
			// Arrange
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			int DelegateCallCount = 0;
			TestExecutor.RegisterHttpRoute(new RouteMapping("/oversized-body"), (_, _) =>
				Interlocked.Increment(ref DelegateCallCount));
			using HttpClient Client = StartAndCreateClient(TestExecutor);

			// Kestrel compares Content-Length against the limit while building the message body,
			// before the application delegate runs, so it can reject without reading the payload.
			// Expect: 100-continue makes the client wait for that verdict instead of streaming
			// 30 MB first — the body below is never actually transmitted.
			using var Request = new HttpRequestMessage(HttpMethod.Post, "/oversized-body")
			{
				Content = new DeclaredLengthContent(KestrelDefaultMaxRequestBodySize + 1),
			};
			Request.Headers.ExpectContinue = true;

			// Act
			using HttpResponseMessage Response = await Client.SendAsync(Request);

			// Assert
			Assert.AreEqual(HttpStatusCode.RequestEntityTooLarge, Response.StatusCode);
			Assert.AreEqual(0, Volatile.Read(ref DelegateCallCount),
				"An oversized body should be rejected by Kestrel before route dispatch.");
		}

		[TestMethod]
		public async Task RegisteredPost_AtMaxRequestBodySize_ForwardsEntireBody()
		{
			// Arrange
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			int ReceivedLength = 0;
			TestExecutor.RegisterHttpRoute(new RouteMapping("/limit-body"), (Body, _) => ReceivedLength = Body.Length);
			using HttpClient Client = StartAndCreateClient(TestExecutor);
			string RequestBody = new string('x', KestrelDefaultMaxRequestBodySize);

			// Act
			(HttpStatusCode StatusCode, string Body, string ContentType) Result = await PostAsync(Client, "/limit-body", RequestBody);

			// Assert
			Assert.AreEqual(HttpStatusCode.OK, Result.StatusCode);
			Assert.AreEqual(RequestBody.Length, ReceivedLength);
		}

		[TestMethod]
		public async Task RegisteredPost_SlowerThanKestrelDefaultDataRate_ForwardsEntireBody()
		{
			// Arrange
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			string? ReceivedBody = null;
			TestExecutor.RegisterHttpRoute(new RouteMapping("/slow-body"), (Body, _) => ReceivedBody = Body);
			using HttpClient Client = StartAndCreateClient(TestExecutor);
			Client.Timeout = TimeSpan.FromSeconds(20);
			using var Request = new HttpRequestMessage(HttpMethod.Post, "/slow-body")
			{
				Content = new SlowRequestBodyContent("slow ", "request"),
			};
			Request.Content.Headers.ContentType = new System.Net.Http.Headers.MediaTypeHeaderValue("text/plain")
			{
				CharSet = "utf-8",
			};

			// Act
			using HttpResponseMessage Response = await Client.SendAsync(Request);

			// Assert
			Assert.AreEqual(HttpStatusCode.OK, Response.StatusCode);
			Assert.AreEqual("slow request", ReceivedBody);
		}

		[TestMethod]
		public async Task RegisteredPost_CallerClosesBeforeBodyArrives_LogsConnectionLostNotFailed()
		{
			// Arrange
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			int DelegateCallCount = 0;
			TestExecutor.RegisterHttpRoute(new RouteMapping(LostConnectionRoute), (_, _) =>
				Interlocked.Increment(ref DelegateCallCount));
			using GauntletLogCapture Capture = new GauntletLogCapture("Call to " + LostConnectionRoute);
			TestExecutor.StartListenThread();
			IPEndPoint Endpoint = TestExecutor.BoundEndpoint;

			// Act
			using (Socket Caller = new Socket(AddressFamily.InterNetwork, SocketType.Stream, ProtocolType.Tcp))
			{
				await Caller.ConnectAsync(Endpoint);
				byte[] PartialRequest = Encoding.ASCII.GetBytes(
					"POST " + LostConnectionRoute + " HTTP/1.1\r\nHost: localhost\r\nContent-Type: text/plain\r\nContent-Length: 100\r\n\r\npartial");
				int BytesSent = 0;
				while (BytesSent < PartialRequest.Length)
				{
					BytesSent += await Caller.SendAsync(PartialRequest.AsMemory(BytesSent), SocketFlags.None);
				}
			}

			// Assert
			(Logging.LogLevel Level, string Line) Verdict = await Capture.FirstMatch.WaitAsync(HttpTimeout);
			StringAssert.Contains(Verdict.Line, "lost its connection", "A connection that is gone must be noted, not logged as a failed route.");
			Assert.AreEqual(Logging.LogLevel.Information, Verdict.Level, "The note must not carry a level the step summary promotes. Logged: " + Verdict.Line);
			Assert.AreEqual(0, Volatile.Read(ref DelegateCallCount), "The delegate must not run on a body that never arrived.");
		}

		[TestMethod]
		public async Task RegisteredPost_DelegateThrows_LogsFailedAtWarning()
		{
			// Arrange
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			TestExecutor.RegisterHttpRoute(new RouteMapping(FailingRoute), (_, _) => throw new InvalidOperationException("route failure"));
			using GauntletLogCapture Capture = new GauntletLogCapture("Call to " + FailingRoute);
			using HttpClient Client = StartAndCreateClient(TestExecutor);

			// Act
			(HttpStatusCode StatusCode, string Body, string ContentType) Result = await PostAsync(Client, FailingRoute, "complete body");

			// Assert
			Assert.AreEqual(HttpStatusCode.InternalServerError, Result.StatusCode);
			(Logging.LogLevel Level, string Line) Verdict = await Capture.FirstMatch.WaitAsync(HttpTimeout);
			StringAssert.Contains(Verdict.Line, " failed.", "A route delegate that throws is a failed route.");
			Assert.AreEqual(Logging.LogLevel.Warning, Verdict.Level, "Logged: " + Verdict.Line);
		}

		[TestMethod]
		public async Task RegisteredPost_GetRequest_ReturnsNotFoundWithoutCallingDelegate()
		{
			// Arrange
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			int DelegateCallCount = 0;
			TestExecutor.RegisterHttpRoute(new RouteMapping("/post-only"), (_, _) =>
				Interlocked.Increment(ref DelegateCallCount));
			using HttpClient Client = StartAndCreateClient(TestExecutor);

			// Act
			using HttpResponseMessage Response = await Client.GetAsync("/post-only");
			string ResponseBody = await Response.Content.ReadAsStringAsync();

			// Assert
			Assert.AreEqual(HttpStatusCode.NotFound, Response.StatusCode);
			Assert.AreEqual("This endpoint is not handled", ResponseBody);
			Assert.AreEqual(0, Volatile.Read(ref DelegateCallCount));
		}

		[TestMethod]
		public async Task UnknownRoute_ReturnsNotFoundWithLegacyBody()
		{
			// Arrange
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			using HttpClient Client = StartAndCreateClient(TestExecutor);

			// Act
			(HttpStatusCode StatusCode, string Body, string ContentType) Result = await PostAsync(Client, "/not-registered", "ignored");

			// Assert
			Assert.AreEqual(HttpStatusCode.NotFound, Result.StatusCode);
			Assert.AreEqual("This endpoint is not handled", Result.Body);
		}

		[TestMethod]
		public async Task SendMessage_ValidJson_ReturnsOkAndEnqueuesMatchingMessage()
		{
			// Arrange
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			using HttpClient Client = StartAndCreateClient(TestExecutor);
			const string MessageJson = "{\"SenderId\":\"client-α\",\"Category\":\"automation\",\"Payload\":\"payload-雪\"}";

			// Act
			(HttpStatusCode StatusCode, string Body, string ContentType) Result = await PostAsync(Client, "/sendmessage", MessageJson);
			var Messages = TestExecutor.GetNewMessages();

			// Assert
			Assert.AreEqual(HttpStatusCode.OK, Result.StatusCode);
			Assert.AreEqual(1, Messages.Count);
			Assert.AreEqual("client-α", Messages[0].SenderId);
			Assert.AreEqual("automation", Messages[0].Category);
			Assert.AreEqual("payload-雪", Messages[0].Payload);
		}

		[TestMethod]
		public async Task RegisteredRoute_MixedCaseRequestPath_DispatchesCaseInsensitively()
		{
			// Arrange
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			TestExecutor.RegisterHttpRoute(new RouteMapping("/case-sensitive-looking"), (_, Response) =>
			{
				Response.ResponseBody = "matched";
			});
			using HttpClient Client = StartAndCreateClient(TestExecutor);

			// Act
			(HttpStatusCode StatusCode, string Body, string ContentType) Result = await PostAsync(Client, "/CaSe-SeNsItIvE-LoOkInG", string.Empty);

			// Assert
			Assert.AreEqual(HttpStatusCode.OK, Result.StatusCode);
			Assert.AreEqual("matched", Result.Body);
		}

		[TestMethod]
		public async Task RouteOverrideThenDeregister_ChangesDispatchAtRuntime()
		{
			// Arrange
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			var Mapping = new RouteMapping("/mutable");
			TestExecutor.RegisterHttpRoute(Mapping, (_, Response) => Response.ResponseBody = "original");
			using HttpClient Client = StartAndCreateClient(TestExecutor);

			// Act
			(HttpStatusCode StatusCode, string Body, string ContentType) OriginalResult = await PostAsync(Client, "/mutable", string.Empty);
			TestExecutor.RegisterHttpRoute(new RouteMapping("/mutable"), (_, Response) => Response.ResponseBody = "override", true);
			(HttpStatusCode StatusCode, string Body, string ContentType) OverrideResult = await PostAsync(Client, "/mutable", string.Empty);
			TestExecutor.DeregisterHttpRoute(new RouteMapping("/mutable"));
			(HttpStatusCode StatusCode, string Body, string ContentType) DeregisteredResult = await PostAsync(Client, "/mutable", string.Empty);

			// Assert
			Assert.AreEqual(HttpStatusCode.OK, OriginalResult.StatusCode);
			Assert.AreEqual("original", OriginalResult.Body);
			Assert.AreEqual(HttpStatusCode.OK, OverrideResult.StatusCode);
			Assert.AreEqual("override", OverrideResult.Body);
			Assert.AreEqual(HttpStatusCode.NotFound, DeregisteredResult.StatusCode);
			Assert.AreEqual("This endpoint is not handled", DeregisteredResult.Body);
		}

		[TestMethod]
		public async Task ConcurrentRequests_ReceiveIndependentStatusAndBodies()
		{
			// Arrange
			const int RequestCount = 8;
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			using var RequestsEntered = new CountdownEvent(RequestCount);
			using var ReleaseRequests = new ManualResetEventSlim(false);
			TestExecutor.RegisterHttpRoute(new RouteMapping("/concurrent"), (Body, Response) =>
			{
				RequestsEntered.Signal();
				if (!ReleaseRequests.Wait(HttpTimeout))
				{
					throw new TimeoutException("Concurrent relay requests did not overlap before the test timeout.");
				}

				int RequestIndex = int.Parse(Body, CultureInfo.InvariantCulture);
				Response.ResponseCode = RequestIndex % 2 == 0
					? (int)HttpStatusCode.Created
					: (int)HttpStatusCode.Accepted;
				Response.ResponseBody = $"response-{RequestIndex}";
			});
			using HttpClient Client = StartAndCreateClient(TestExecutor);

			// Act
			Task<(HttpStatusCode StatusCode, string Body, string ContentType)>[] PendingResponses = Enumerable.Range(0, RequestCount)
				.Select(Index => PostAsync(Client, "/concurrent", Index.ToString(CultureInfo.InvariantCulture)))
				.ToArray();
			bool AllRequestsEntered = RequestsEntered.Wait(HttpTimeout);
			ReleaseRequests.Set();
			(HttpStatusCode StatusCode, string Body, string ContentType)[] Results = await Task.WhenAll(PendingResponses);

			// Assert
			Assert.IsTrue(AllRequestsEntered, "All requests should reach the delegate concurrently.");
			for (int Index = 0; Index < RequestCount; Index++)
			{
				HttpStatusCode ExpectedStatus = Index % 2 == 0 ? HttpStatusCode.Created : HttpStatusCode.Accepted;
				Assert.AreEqual(ExpectedStatus, Results[Index].StatusCode, $"Unexpected status for request {Index}.");
				Assert.AreEqual($"response-{Index}", Results[Index].Body, $"Unexpected body for request {Index}.");
			}
		}

		[TestMethod]
		public async Task StartListenThread_CalledTwice_IsIdempotentAndKeepsServing()
		{
			// Arrange
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			TestExecutor.RegisterHttpRoute(new RouteMapping("/health"), (_, Response) => Response.ResponseBody = "healthy");
			TestExecutor.StartListenThread();
			IPEndPoint FirstEndpoint = TestExecutor.BoundEndpoint;

			// Act
			TestExecutor.StartListenThread();
			IPEndPoint SecondEndpoint = TestExecutor.BoundEndpoint;
			using HttpClient Client = CreateClient(SecondEndpoint);
			(HttpStatusCode StatusCode, string Body, string ContentType) Result = await PostAsync(Client, "/health", string.Empty);

			// Assert
			Assert.AreEqual(FirstEndpoint, SecondEndpoint);
			Assert.AreEqual(HttpStatusCode.OK, Result.StatusCode);
			Assert.AreEqual("healthy", Result.Body);
		}

		[TestMethod]
		public void ShutdownListenThread_CalledTwice_IsIdempotentAndClearsBoundEndpoint()
		{
			// Arrange
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			TestExecutor.StartListenThread();
			Assert.IsNotNull(TestExecutor.BoundEndpoint);

			// Act
			TestExecutor.ShutdownListenThread();
			TestExecutor.ShutdownListenThread();

			// Assert
			Assert.IsNull(TestExecutor.BoundEndpoint);
		}

		[TestMethod]
		public async Task ShutdownListenThread_InFlightRequest_CompletesWithinBound()
		{
			// Arrange
			TimeSpan ShutdownCompletionTimeout = TimeSpan.FromSeconds(8);
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			using var RequestEntered = new ManualResetEventSlim(false);
			using var ReleaseRequest = new ManualResetEventSlim(false);
			TestExecutor.RegisterHttpRoute(new RouteMapping("/in-flight"), (_, Response) =>
			{
				RequestEntered.Set();
				if (!ReleaseRequest.Wait(TimeSpan.FromSeconds(30)))
				{
					throw new TimeoutException("The in-flight request was not released before the delegate timeout.");
				}
				Response.ResponseBody = "released";
			});
			using HttpClient Client = StartAndCreateClient(TestExecutor);
			Task<(HttpStatusCode StatusCode, string Body, string ContentType)> RequestTask =
				PostAsync(Client, "/in-flight", string.Empty);
			Task? ShutdownTask = null;
			bool ShutdownCompletedWithinBound = false;
			Stopwatch ShutdownTimer = new Stopwatch();

			try
			{
				Assert.IsTrue(RequestEntered.Wait(HttpTimeout), "The request should enter the blocking route delegate.");

				// Act
				ShutdownTimer.Start();
				ShutdownTask = Task.Run(TestExecutor.ShutdownListenThread);
				try
				{
					await ShutdownTask.WaitAsync(ShutdownCompletionTimeout);
					ShutdownCompletedWithinBound = true;
				}
				catch (TimeoutException)
				{
					// Assert after cleanup so the delegate and request task are never leaked.
				}
				finally
				{
					ShutdownTimer.Stop();
				}
			}
			finally
			{
				ReleaseRequest.Set();
				try
				{
					await RequestTask;
				}
				catch (Exception)
				{
					// Shutdown may terminate the in-flight connection; observing that fault is sufficient.
				}

				if (ShutdownTask != null && !ShutdownTask.IsCompleted)
				{
					try
					{
						await ShutdownTask.WaitAsync(HttpTimeout);
					}
					catch (Exception)
					{
						// Preserve the bounded assertion below without leaking an unobserved task fault.
					}
				}
			}

			// Assert
			Assert.IsTrue(ShutdownCompletedWithinBound,
				$"Shutdown should complete within {ShutdownCompletionTimeout}, but took at least {ShutdownTimer.Elapsed}.");
			Assert.IsNull(TestExecutor.BoundEndpoint);
		}

		[TestMethod]
		public async Task StartAfterShutdown_BindsNewPortAndServesRequests()
		{
			// Arrange
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, 0));
			TestExecutor.StartListenThread();
			IPEndPoint FirstEndpoint = TestExecutor.BoundEndpoint;
			TestExecutor.ShutdownListenThread();
			Assert.IsNull(TestExecutor.BoundEndpoint);

			using var FirstPortGuard = new TcpListener(IPAddress.Loopback, FirstEndpoint.Port);
			FirstPortGuard.Start();

			// Act
			TestExecutor.StartListenThread();
			IPEndPoint SecondEndpoint = TestExecutor.BoundEndpoint;
			using HttpClient Client = CreateClient(SecondEndpoint);
			(HttpStatusCode StatusCode, string Body, string ContentType) Result = await PostAsync(Client, "/not-registered", string.Empty);

			// Assert
			Assert.AreNotEqual(FirstEndpoint.Port, SecondEndpoint.Port);
			Assert.AreNotEqual(0, SecondEndpoint.Port);
			Assert.AreEqual(HttpStatusCode.NotFound, Result.StatusCode);
			Assert.AreEqual("This endpoint is not handled", Result.Body);
		}

		[TestMethod]
		public void StartListenThread_OccupiedExplicitPort_FailsFastWithDescriptiveException()
		{
			// Arrange
			using var OccupiedPortListener = new TcpListener(IPAddress.Loopback, 0);
			OccupiedPortListener.Start();
			int OccupiedPort = ((IPEndPoint)OccupiedPortListener.LocalEndpoint).Port;
			RpcExecutor TestExecutor = CreateExecutor(new IPEndPoint(IPAddress.Loopback, OccupiedPort));
			Stopwatch StartupTimer = Stopwatch.StartNew();

			// Act
			InvalidOperationException Exception = Assert.ThrowsExactly<InvalidOperationException>(TestExecutor.StartListenThread);
			StartupTimer.Stop();

			// Assert
			Assert.IsTrue(StartupTimer.Elapsed < TimeSpan.FromSeconds(5),
				$"Occupied-port startup should fail fast, but took {StartupTimer.Elapsed}.");
			StringAssert.Contains(Exception.Message, $"http://{IPAddress.Loopback}:{OccupiedPort}/");
			StringAssert.Contains(Exception.Message, $"port {OccupiedPort}");
			Assert.IsNotNull(Exception.InnerException);
		}

		[TestMethod]
		public void GetListenEndpoint_WithoutOverride_AgreesWithAdvertisedProductionAddress()
		{
			// The production branch (EndpointOverride == null) is otherwise untested: every other
			// test here binds loopback:0. Nothing is started, so the fixed port is never occupied —
			// this only pins the address contract.
			//
			// What matters is that the endpoint the relay would bind and the "ip:port" string handed
			// to every target as -externalrpclistenaddress come from the SAME resolution. Fortnite
			// calls GetListenAddressAndPort() from ~20 sites during role setup, before the bind, so
			// if that resolution were re-run per call a NIC change between calls could advertise an
			// address the relay never bound.
			RpcExecutor ProductionExecutor = new RpcExecutor(null);

			IPEndPoint Endpoint = ProductionExecutor.GetListenEndpoint();
			string AdvertisedAddress = RpcExecutor.GetListenAddressAndPort();

			Assert.AreEqual(AdvertisedAddress, $"{Endpoint.Address}:{Endpoint.Port}",
				"The bound endpoint and the address advertised to targets must not diverge.");
			Assert.AreEqual(AddressFamily.InterNetwork, Endpoint.Address.AddressFamily,
				"Production discovery should resolve an IPv4 address.");
			Assert.AreNotEqual(0, Endpoint.Port, "Production binds a fixed port, never an ephemeral one.");

			// Repeated resolution must be stable — the ~20 call sites each call this independently.
			Assert.AreEqual(AdvertisedAddress, RpcExecutor.GetListenAddressAndPort());
			Assert.AreEqual(Endpoint, ProductionExecutor.GetListenEndpoint());
		}

		private RpcExecutor CreateExecutor(IPEndPoint Endpoint)
		{
			Assert.IsNull(Executor, "Each test must create only one RpcExecutor.");
			Executor = new RpcExecutor(Endpoint);
			return Executor;
		}

		private static HttpClient StartAndCreateClient(RpcExecutor Executor)
		{
			Executor.StartListenThread();
			return CreateClient(Executor.BoundEndpoint);
		}

		private static HttpClient CreateClient(IPEndPoint Endpoint)
		{
			Assert.IsNotNull(Endpoint, "The executor should expose a bound endpoint after startup.");
			Assert.AreNotEqual(0, Endpoint.Port, "Kestrel should resolve loopback port 0 to a concrete port.");
			return new HttpClient
			{
				BaseAddress = new Uri($"http://{Endpoint.Address}:{Endpoint.Port}/"),
				Timeout = HttpTimeout,
			};
		}

		private static async Task<(HttpStatusCode StatusCode, string Body, string ContentType)> PostAsync(HttpClient Client, string Path, string Body)
		{
			using var Content = new StringContent(Body, Encoding.UTF8, "text/plain");
			using HttpResponseMessage Response = await Client.PostAsync(Path, Content);
			string ResponseBody = await Response.Content.ReadAsStringAsync();
			string ContentType = Response.Content.Headers.ContentType?.ToString() ?? string.Empty;
			return (Response.StatusCode, ResponseBody, ContentType);
		}

		/// <summary>
		/// Declares a Content-Length without materialising a buffer of that size. Used to drive the
		/// oversized-body rejection, where the point is the declared length rather than the bytes:
		/// paired with Expect: 100-continue the server rejects on the header and
		/// <see cref="SerializeToStreamAsync"/> is never reached. It still writes real bytes in
		/// small chunks if a server does ask for the body, so the content stays well-formed.
		/// </summary>
		private sealed class DeclaredLengthContent : HttpContent
		{
			private const int ChunkSize = 64 * 1024;
			private readonly long DeclaredLength;

			public DeclaredLengthContent(long InDeclaredLength)
			{
				DeclaredLength = InDeclaredLength;
			}

			protected override async Task SerializeToStreamAsync(Stream TargetStream, TransportContext? Context)
			{
				byte[] Chunk = new byte[ChunkSize];
				Array.Fill(Chunk, (byte)'x');
				for (long Remaining = DeclaredLength; Remaining > 0; Remaining -= ChunkSize)
				{
					await TargetStream.WriteAsync(Chunk.AsMemory(0, (int)Math.Min(ChunkSize, Remaining)));
				}
			}

			protected override bool TryComputeLength(out long Length)
			{
				Length = DeclaredLength;
				return true;
			}
		}

		private sealed class SlowRequestBodyContent : HttpContent
		{
			private readonly byte[] FirstChunk;
			private readonly byte[] SecondChunk;

			public SlowRequestBodyContent(string InFirstChunk, string InSecondChunk)
			{
				FirstChunk = Encoding.UTF8.GetBytes(InFirstChunk);
				SecondChunk = Encoding.UTF8.GetBytes(InSecondChunk);
			}

			protected override async Task SerializeToStreamAsync(Stream Stream, TransportContext? Context)
			{
				await Stream.WriteAsync(FirstChunk);
				await Stream.FlushAsync();
				await Task.Delay(TimeSpan.FromSeconds(7));
				await Stream.WriteAsync(SecondChunk);
			}

			protected override bool TryComputeLength(out long Length)
			{
				Length = FirstChunk.Length + SecondChunk.Length;
				return true;
			}
		}

		/// <summary>Wraps Gauntlet.Log's sink for its lifetime and completes with the level and text of the first line containing the marker.</summary>
		private sealed class GauntletLogCapture : Logging.ILogger, IDisposable
		{
			private static readonly SemaphoreSlim OneAtATime = new SemaphoreSlim(1, 1);
			private readonly string Marker;
			private readonly Logging.ILogger Inner;
			private readonly TaskCompletionSource<(Logging.LogLevel Level, string Line)> Match =
				new TaskCompletionSource<(Logging.LogLevel Level, string Line)>(TaskCreationOptions.RunContinuationsAsynchronously);

			public Task<(Logging.LogLevel Level, string Line)> FirstMatch => Match.Task;

			public GauntletLogCapture(string InMarker)
			{
				OneAtATime.Wait();
				Marker = InMarker;
				Inner = global::Gauntlet.Log.Logger;
				global::Gauntlet.Log.Logger = this;
			}

			public void Dispose()
			{
				global::Gauntlet.Log.Logger = Inner;
				OneAtATime.Release();
			}

			public IDisposable? BeginScope<TState>(TState State) where TState : notnull => Inner.BeginScope(State);

			public bool IsEnabled(Logging.LogLevel Level) => Inner.IsEnabled(Level);

			public void Log<TState>(Logging.LogLevel Level, Logging.EventId EventId, TState State, Exception? Exception, Func<TState, Exception?, string> Formatter)
			{
				string Line = Formatter(State, Exception);
				if (Line.Contains(Marker, StringComparison.Ordinal))
				{
					// The line under test is the assertion's, not the test log's: a Warning provoked on purpose must not colour the run
					Match.TrySetResult((Level, Line));
					return;
				}
				Inner.Log(Level, EventId, State, Exception, Formatter);
			}
		}
	}
}
