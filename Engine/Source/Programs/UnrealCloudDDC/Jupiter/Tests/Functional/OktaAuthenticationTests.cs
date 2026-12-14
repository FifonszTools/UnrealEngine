// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.IdentityModel.Tokens.Jwt;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Security.Claims;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.AspNetCore.Authentication;
using Microsoft.AspNetCore.Authentication.JwtBearer;
using Microsoft.AspNetCore.Authorization;
using Microsoft.AspNetCore.Http;
using Microsoft.Extensions.Configuration;
using Microsoft.Extensions.DependencyInjection;
using Microsoft.Extensions.Logging.Abstractions;
using Microsoft.Extensions.Options;
using Microsoft.IdentityModel.JsonWebTokens;
using Microsoft.IdentityModel.Tokens;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using Okta.AspNet.Abstractions;

namespace Jupiter.Tests.Functional
{
	[TestClass]
	public class OktaAuthenticationTests
	{
		private const string Scheme = "TestOkta";
		private const string Issuer = "https://test.okta.com/oauth2/default";
		private const string Audience = "api://jupiter";
		private const string ActorJson = "{\"sub\":\"exchange-client\",\"sub_profile\":\"service\",\"act\":{\"sub\":\"previous-client\"}}";

		[TestMethod]
		[DataRow(true, "subject", false)]
		[DataRow(true, "subject", true)]
		[DataRow(false, "display-name", false)]
		[DataRow(false, "display-name", true)]
		public async Task PreservesClaimsAsync(bool remapNameClaim, string expectedName, bool delegated)
		{
			using RSA rsa = RSA.Create(2048);
			using DiscoveryHandler handler = new DiscoveryHandler(rsa);
			await using ServiceProvider provider = CreateProvider(handler, remapNameClaim);
			JwtBearerOptions options = provider.GetRequiredService<IOptionsMonitor<JwtBearerOptions>>().Get(Scheme);
			using HttpClient backchannel = options.Backchannel;

			Assert.IsFalse(options.UseSecurityTokenValidators);
			Assert.IsInstanceOfType(options.TokenHandlers.Single(), typeof(JsonWebTokenHandler));
			Assert.AreEqual(TimeSpan.FromSeconds(10), backchannel.Timeout);
			string token = CreateToken(rsa, delegated ? "delegated" : null);
			AuthenticateResult result = await AuthenticateAsync(provider, token);
			Assert.IsTrue(result.Succeeded, result.Failure?.ToString());
			Assert.AreEqual(expectedName, result.Principal!.Identity!.Name);
			Assert.AreEqual("subject", result.Principal.FindFirst(ClaimTypes.NameIdentifier)?.Value);
			Assert.AreEqual(delegated ? "exchange-client" : "interactive-client", result.Principal.FindFirst("cid")?.Value);
			Assert.AreEqual(delegated ? ActorJson : null, result.Principal.FindFirst("act")?.Value);
			Assert.IsTrue(result.Principal.IsInRole("reader"));
			Assert.IsTrue(result.Principal.HasClaim("http://schemas.microsoft.com/identity/claims/scope", "cache.read"));

			TokenValidationParameters legacyParameters = options.TokenValidationParameters.Clone();
			legacyParameters.IssuerSigningKey = new RsaSecurityKey(rsa) { KeyId = "test-key" };
			TokenValidationResult legacyResult = await new StrictTokenHandler().ValidateTokenAsync(token, legacyParameters);
			Assert.IsTrue(legacyResult.IsValid, legacyResult.Exception?.ToString());
			CollectionAssert.AreEquivalent(legacyResult.ClaimsIdentity.Claims.Select(claim => (claim.Type, claim.Value)).ToArray(),
				result.Principal.Claims.Select(claim => (claim.Type, claim.Value)).ToArray());
		}

		[TestMethod]
		[DataRow("issuer", false)]
		[DataRow("audience", false)]
		[DataRow("expired", false)]
		[DataRow("unsigned", false)]
		[DataRow("rs512", true)]
		[DataRow("signature", false)]
		public async Task ValidatesTokensUsingOktaDefaultsAsync(string tokenVariant, bool expectedSuccess)
		{
			using RSA rsa = RSA.Create(2048);
			using RSA otherRsa = RSA.Create(2048);
			using DiscoveryHandler handler = new DiscoveryHandler(rsa);
			await using ServiceProvider provider = CreateProvider(handler);
			using HttpClient backchannel = provider.GetRequiredService<IOptionsMonitor<JwtBearerOptions>>().Get(Scheme).Backchannel;

			string token = CreateToken(tokenVariant == "signature" ? otherRsa : rsa, tokenVariant);
			AuthenticateResult result = await AuthenticateAsync(provider, token);
			Assert.AreEqual(expectedSuccess, result.Succeeded, result.Failure?.ToString());
			if (!expectedSuccess)
			{
				Assert.IsNotNull(result.Failure);
			}
		}

		[TestMethod]
		[DataRow(false)]
		[DataRow(true)]
		public async Task ConfigurationWaitDoesNotBlockAuthenticationCallersAsync(bool delayKeys)
		{
			using RSA rsa = RSA.Create(2048);
			using DiscoveryHandler handler = new DiscoveryHandler(rsa) { DelayKeys = delayKeys, DelayResponses = true };
			await using ServiceProvider provider = CreateProvider(handler);
			using HttpClient backchannel = provider.GetRequiredService<IOptionsMonitor<JwtBearerOptions>>().Get(Scheme).Backchannel;
			string token = CreateToken(rsa);
			// Separate threads let this test detect synchronous waits without starving the test runner itself.
			Task<Task<AuthenticateResult>>[] callers = Enumerable.Range(0, 16).Select(_ => Task.Factory.StartNew(
				() => AuthenticateAsync(provider, token), CancellationToken.None, TaskCreationOptions.LongRunning, TaskScheduler.Default)).ToArray();
			try
			{
				await handler.RequestStarted.Task.WaitAsync(TimeSpan.FromSeconds(5));
				Task<AuthenticateResult>[] pending = await Task.WhenAll(callers).WaitAsync(TimeSpan.FromSeconds(5));
				Assert.IsTrue(pending.All(task => !task.IsCompleted), "Authentication should yield while configuration is unavailable.");
			}
			finally
			{
				handler.ReleaseResponse.TrySetResult();
				await Task.WhenAll(callers.Select(task => task.Unwrap())).WaitAsync(TimeSpan.FromSeconds(15));
			}

			AuthenticateResult[] results = await Task.WhenAll(callers.Select(task => task.Unwrap()));
			Assert.IsTrue(results.All(result => result.Succeeded));
			Assert.AreEqual(1, handler.DiscoveryRequests);
			Assert.AreEqual(1, handler.KeyRequests);
		}

		[TestMethod]
		public async Task BackchannelCancelsStalledConfigurationRequestAsync()
		{
			using RSA rsa = RSA.Create(2048);
			using DiscoveryHandler handler = new DiscoveryHandler(rsa) { DelayResponses = true };
			await using ServiceProvider provider = CreateProvider(handler);
			using HttpClient backchannel = provider.GetRequiredService<IOptionsMonitor<JwtBearerOptions>>().Get(Scheme).Backchannel;
			Assert.AreEqual(TimeSpan.FromSeconds(10), backchannel.Timeout);
			backchannel.Timeout = TimeSpan.FromSeconds(1);
			// Exercise the configured client's cancellation without waiting for the production timeout.
			await Assert.ThrowsExactlyAsync<TaskCanceledException>(async () =>
			{
				using HttpResponseMessage response = await backchannel.GetAsync(new Uri(Issuer + "/.well-known/openid-configuration"));
			});
			Assert.IsTrue(handler.RequestCancelled.Task.IsCompletedSuccessfully);
			handler.ReleaseResponse.TrySetResult();
			AuthenticateResult result = await AuthenticateAsync(provider, CreateToken(rsa));
			Assert.IsTrue(result.Succeeded, result.Failure?.ToString());
		}

		private static ServiceProvider CreateProvider(HttpMessageHandler handler, bool remapNameClaim = true)
		{
			IConfiguration configuration = new ConfigurationBuilder().AddInMemoryCollection(new Dictionary<string, string?>
			{
				["Auth:Enabled"] = "true",
				["Auth:DefaultScheme"] = Scheme,
				["Auth:RemapNameClaim"] = remapNameClaim.ToString(),
				[$"Auth:Schemes:{Scheme}:Implementation"] = "Okta",
				[$"Auth:Schemes:{Scheme}:OktaDomain"] = "https://test.okta.com",
				[$"Auth:Schemes:{Scheme}:OktaAuthorizationServerId"] = "default",
				[$"Auth:Schemes:{Scheme}:JwtAudience"] = Audience,
				["OpenTelemetry:Enabled"] = "false",
			}).Build();
			ServiceCollection services = new ServiceCollection();
			new AuthenticationStartup(configuration).ConfigureServices(services);
			services.Configure<JwtBearerOptions>(Scheme, options => options.BackchannelHttpHandler = handler);
			return services.BuildServiceProvider(validateScopes: true);
		}

		private static async Task<AuthenticateResult> AuthenticateAsync(IServiceProvider provider, string token)
		{
			await using AsyncServiceScope scope = provider.CreateAsyncScope();
			DefaultHttpContext context = new DefaultHttpContext { RequestServices = scope.ServiceProvider };
			context.Request.Headers.Authorization = "Bearer " + token;
			return await context.AuthenticateAsync(Scheme);
		}

		private static string CreateToken(RSA rsa, string? tokenVariant = null)
		{
			RsaSecurityKey key = new RsaSecurityKey(rsa) { KeyId = "test-key" };
			DateTime now = DateTime.UtcNow;
			JwtSecurityToken token = new JwtSecurityToken(
				issuer: tokenVariant == "issuer" ? "https://wrong.okta.com" : Issuer,
				audience: tokenVariant == "audience" ? "wrong-audience" : Audience,
				claims: new[] { new Claim("sub", "subject"), new Claim("unique_name", "display-name"), new Claim("role", "reader"), new Claim("scp", "cache.read"), new Claim("cid", "interactive-client") },
				notBefore: now.AddHours(-1),
				expires: tokenVariant == "expired" ? now.AddMinutes(-30) : now.AddMinutes(5),
				signingCredentials: tokenVariant == "unsigned" ? null : new SigningCredentials(key, tokenVariant == "rs512" ? SecurityAlgorithms.RsaSha512 : SecurityAlgorithms.RsaSha256));
			if (tokenVariant == "delegated")
			{
				token.Payload["cid"] = "exchange-client";
				token.Payload["act"] = JsonSerializer.Deserialize<JsonElement>(ActorJson);
			}
			return new JwtSecurityTokenHandler().WriteToken(token);
		}

		private sealed class DiscoveryHandler : HttpMessageHandler
		{
			private readonly string _keys;
			private int _discoveryRequests;
			private int _keyRequests;

			public DiscoveryHandler(RSA rsa)
			{
				RSAParameters parameters = rsa.ExportParameters(false);
				_keys = JsonSerializer.Serialize(new { keys = new[] { new { kty = "RSA", kid = "test-key", use = "sig", n = Base64UrlEncoder.Encode(parameters.Modulus!), e = Base64UrlEncoder.Encode(parameters.Exponent!) } } });
			}

			public bool DelayKeys { get; init; }
			public bool DelayResponses { get; init; }
			public int DiscoveryRequests => Volatile.Read(ref _discoveryRequests);
			public int KeyRequests => Volatile.Read(ref _keyRequests);
			public TaskCompletionSource RequestStarted { get; } = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
			public TaskCompletionSource ReleaseResponse { get; } = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
			public TaskCompletionSource RequestCancelled { get; } = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);

			protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancellationToken)
			{
				bool keys = request.RequestUri!.AbsolutePath.EndsWith("/keys", StringComparison.Ordinal);
				if (keys)
				{
					Interlocked.Increment(ref _keyRequests);
				}
				else
				{
					Interlocked.Increment(ref _discoveryRequests);
				}
				if (DelayResponses && keys == DelayKeys)
				{
					RequestStarted.TrySetResult();
					try
					{
						await ReleaseResponse.Task.WaitAsync(cancellationToken);
					}
					catch (OperationCanceledException)
					{
						RequestCancelled.TrySetResult();
						throw;
					}
				}

				string document = keys ? _keys : JsonSerializer.Serialize(new { issuer = Issuer, jwks_uri = Issuer + "/v1/keys" });
				return new HttpResponseMessage(HttpStatusCode.OK) { Content = new StringContent(document, Encoding.UTF8, "application/json") };
			}
		}

		private sealed class AuthenticationStartup : BaseStartup
		{
			public AuthenticationStartup(IConfiguration configuration) : base(configuration, NullLogger.Instance)
			{
			}

			protected override void OnAddHealthChecks(IServiceCollection services, IHealthChecksBuilder healthChecks)
			{
			}

			protected override void OnAddAuthorization(AuthorizationOptions authorizationOptions, List<string> defaultSchemes)
			{
			}

			protected override void OnAddService(IServiceCollection services)
			{
			}
		}
	}
}
