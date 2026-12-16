import argparse
import base64
import codecs
import decimal
import hashlib
import http.client
import io
import ipaddress
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import zlib
from contextlib import contextmanager, redirect_stderr, redirect_stdout
from dataclasses import dataclass
from email.message import Message
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, patch
from urllib.parse import urlsplit
from uuid import uuid4

SOURCE_DIRECTORY = Path(__file__).resolve().parent
LATEST_REVISION = "2026-07-28"
REVISIONS = ("2024-11-05", "2025-06-18", "2025-11-25", LATEST_REVISION)
LEGACY_STREAMABLE_REVISIONS = ("2025-06-18", "2025-11-25")
MODERN_LIST_REVISIONS = ("2025-11-25", LATEST_REVISION)
HTTP_TIMEOUT = 15
MODULES = (
    "Http/Rfc1945/Framing",
    "Http/Rfc3986/Components",
    "Http/Rfc3986/Authority",
    "Http/Rfc3986/AbsoluteUri",
    "Http/Rfc9110/SecureTarget",
    "Http/Rfc9110/ContentLength",
    "Http/Rfc9110/LengthLimits",
    "Http/Rfc9110/FieldSyntax",
    "Http/Rfc9110/TransferCoding",
    "Http/Rfc9110/Accept",
    "Http/Rfc9112/FieldLine",
    "Http/Rfc9112/FieldLineGrammar",
    "Http/Rfc9110/ContentCoding",
    "Http/Rfc9111/CacheControl",
    "Http/Rfc9110/Connection",
    "Http/Rfc9110/TransferPreference",
    "Http/Rfc9110/ContentType",
    "Http/Rfc9112/HeaderSection",
    "Http/Rfc9112/HeaderSectionGrammar",
    "Http/Rfc9112/Framing",
    "Http/Rfc9112/Chunked",
    "Http/Rfc9112/ChunkWire",
    "Http/Rfc9112/Persistence",
    "Http/Rfc9110/Upgrade",
    "Http/Rfc9112/RequestLine",
    "Http/Rfc9112/RequestLineGrammar",
    "Http/Rfc9110/MethodDispatch",
    "Http/Rfc9110/Authentication",
    "Http/Rfc9112/StatusLine",
    "Http/Rfc9112/StatusLineGrammar",
    "Http/Rfc9112/ResponseSequence",
    "Http/Rfc9112/ResponseHeadGrammar",
    "Http/Rfc9110/Date",
    "Http/Rfc9111/Expires",
    "Http/Rfc9110/ResponseMetadata",
    "Http/Rfc9110/Preconditions",
    "Http/Rfc9110/Trailer",
    "Http/Rfc8297/EarlyHints",
    "Http/Rfc9112/RequestTarget",
    "Http/Rfc9110/Expect",
    "Http/Rfc9112/Completion",
    "Http/Rfc9110/ExpectCapture",
    "Http/Rfc9110/RequestMetadata",
    "Http/Rfc1945/Request",
    "Http/Rfc1945/Response",
    "Rfc4648/Base64",
    "Mcp/Media",
    "Mcp/Initialization",
    "Mcp/JsonRpc",
    "Json/Rfc8259",
    "Mcp/JsonRpcEnvelope",
    "JsonSchema/Pattern",
    "JsonSchema/Validation",
    "Mcp/TraceParent",
    "Mcp/TraceState",
    "Whatwg/Utf8",
    "Mcp/Baggage",
    "Mcp/MetadataKeys",
    "Mcp/LegacyCancellation",
    "Mcp/LegacyHttpSession",
    "Mcp/HttpOrigin",
    "Mcp/LegacyLifecycle",
    "Mcp/LegacyInitializationFields",
    "Mcp/ProgressToken",
    "Mcp/ProgressNotification",
    "Mcp/LegacyProgress",
    "Mcp/Pagination",
    "Mcp/ToolsAndResources",
    "Mcp/StreamableHttp",
    "Mcp/SseWire",
    "Mcp/LegacyStreamableHttp",
    "Mcp/Revision2024_11_05/Lifecycle",
    "Mcp/Revision2025_06_18/Lifecycle",
    "Mcp/Revision2025_11_25/Lifecycle",
    "Mcp/Revision2026_07_28/Headers",
    "Mcp/Revision2026_07_28/ParameterHeaders",
    "Mcp/Revision2026_07_28/Metadata",
    "Mcp/Revision2026_07_28/Authorization",
    "Mcp/Revision2026_07_28/InputRequired",
    "Mcp/Revision2026_07_28/Progress",
    "Mcp/Revision2026_07_28/RequestIds",
    "Mcp/Revision2026_07_28/Versioning",
    "Mcp/Revision2026_07_28/StreamableHttp",
    "Mcp/Revision2026_07_28/TaskTimestamps",
    "Mcp/Revision2026_07_28/Tasks",
    "Mcp/Revision2026_07_28/Subscriptions",
    "Mcp/HttpReply",
    "Mcp/Revision2026_07_28/Caching",
    "Mcp/ResourceRead",
    "Mcp/Revision2026_07_28/Descriptors",
    "Mcp/Revision2026_07_28/Discovery",
    "Protocol",
)


class VerificationError(Exception):
    pass


def _unique_json_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise VerificationError(f"Duplicate JSON key {key!r}")
        result[key] = value
    return result


def _reject_json_constant(value):
    raise ValueError(f"Non-finite JSON constant {value}")


def decode_json_text(raw):
    if raw.startswith(b"\xef\xbb\xbf"):
        raise ValueError("JSON must omit the UTF-8 BOM")
    if raw.startswith((b"\xff\xfe\x00\x00", b"\x00\x00\xfe\xff")):
        raise ValueError("JSON must use utf-8 and omit the UTF-32 BOM")
    if raw.startswith((b"\xff\xfe", b"\xfe\xff")):
        raise ValueError("JSON must use utf-8 and omit the UTF-16 BOM")
    text = raw.decode("utf-8")
    if text.startswith("\ufeff"):
        raise ValueError("JSON must omit the UTF-8 BOM")
    return text


def parse_json_strict(raw):
    return parse_json_text_strict(decode_json_text(raw))


def parse_json_text_strict(text):
    try:
        return json.loads(text, object_pairs_hook=_unique_json_object, parse_float=decimal.Decimal,
                          parse_constant=_reject_json_constant)
    except decimal.InvalidOperation as error:
        raise ValueError("JSON number exceeds the Decimal representation range") from error


def _strict_json_equal(left, right):
    if type(left) is not type(right):
        return False
    if isinstance(left, dict):
        return left.keys() == right.keys() and all(_strict_json_equal(left[key], right[key]) for key in left)
    if isinstance(left, list):
        return len(left) == len(right) and all(_strict_json_equal(a, b) for a, b in zip(left, right))
    if isinstance(left, decimal.Decimal):
        return left.is_finite() and right.is_finite() and left == right
    return left == right


def capture_sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def valid_capture_sha256(value):
    return type(value) is str and len(value) == 64 and all(character in "0123456789abcdef" for character in value)


def read_capture_connection_end(metadata, name, capture_digests):
    try:
        result = parse_json_strict(metadata.read_bytes())
    except (OSError, ValueError, VerificationError) as error:
        raise VerificationError(f"Malformed connection-end metadata for {name}: {metadata}: {error}.") from error
    if not isinstance(result, dict) or set(result) != {"closed", "eof", "socket_error", "request_sha256", "response_sha256"}:
        raise VerificationError(
            f"Malformed connection-end metadata for {name}: {metadata}; "
            "expected closed, eof, socket_error, request_sha256, and response_sha256 observations."
        )
    if type(result["closed"]) is not bool or type(result["eof"]) is not bool or type(result["socket_error"]) is not int:
        raise VerificationError(
            f"Malformed connection-end metadata for {name}: {metadata}; "
            "closed and eof must be booleans and socket_error must be an integer."
        )
    if not valid_capture_sha256(result["request_sha256"]) or not valid_capture_sha256(result["response_sha256"]):
        raise VerificationError(
            f"Malformed connection-end metadata for {name}: {metadata}; "
            "request_sha256 and response_sha256 must be lowercase SHA-256 digests."
        )
    if (result["request_sha256"], result["response_sha256"]) != capture_digests:
        raise VerificationError(
            f"Connection-end metadata does not bind to {name}.request.bin and {name}.response.bin: {metadata}."
        )
    if result["closed"]:
        if result["eof"] and result["socket_error"] == 0:
            return "closed"
        if not result["eof"] and result["socket_error"] != 0:
            return "unknown"
        raise VerificationError(
            f"Inconsistent connection-end metadata for {name}: {metadata}; "
            "closed requires clean EOF with socket_error 0, or a non-EOF terminal error."
        )
    if result["eof"]:
        raise VerificationError(
            f"Inconsistent connection-end metadata for {name}: {metadata}; eof requires closed."
        )
    return "open" if result["socket_error"] == 0 else "unknown"


def verify_expect_phase_evidence(request_path, response_path, evidence_path):
    try:
        lines = Path(evidence_path).read_text(encoding="ascii").splitlines()
    except (OSError, UnicodeError) as error:
        raise VerificationError(f"Cannot read Expect phase evidence: {error}.") from error
    if len(lines) < 4 or lines[0] != "expect-phase-v1":
        raise VerificationError("Expect phase evidence must begin with expect-phase-v1 and contain phases.")
    digests = {}
    for line in lines[1:3]:
        fields = line.split(" ")
        if len(fields) != 2 or fields[0] not in ("request-sha256", "response-sha256"):
            raise VerificationError("Expect phase evidence must declare request-sha256 and response-sha256.")
        if not valid_capture_sha256(fields[1]):
            raise VerificationError(f"Expect phase evidence has an invalid {fields[0]} value.")
        digests[fields[0]] = fields[1]
    if set(digests) != {"request-sha256", "response-sha256"}:
        raise VerificationError("Expect phase evidence must declare each original byte file exactly once.")
    for label, path in (("request-sha256", request_path), ("response-sha256", response_path)):
        try:
            actual = capture_sha256(path)
        except OSError as error:
            raise VerificationError(f"Cannot hash the original Expect {label[:-7]} bytes: {error}.") from error
        if actual != digests[label]:
            raise VerificationError(f"Expect phase evidence {label} does not bind the supplied original byte file.")


class ArgumentParser(argparse.ArgumentParser):
    def error(self, message):
        self.print_usage(sys.stderr)
        self.exit(1, f"{self.prog}: error: {message}\n")


class StoreOnce(argparse.Action):
    def __call__(self, parser, namespace, values, option_string=None):
        seen = vars(namespace).setdefault("_single_use_options", set())
        if self.dest in seen:
            raise argparse.ArgumentError(self, "may only be supplied once")
        seen.add(self.dest)
        setattr(namespace, self.dest, values)


def integer(value):
    number = int(value)
    if not -2147483648 <= number <= 2147483647:
        raise argparse.ArgumentTypeError("expected a 32-bit signed integer")
    return number


def nonnegative_int(value):
    number = integer(value)
    if number < 0:
        raise argparse.ArgumentTypeError("expected a nonnegative integer")
    return number


def nonblank(value):
    if not value.strip():
        raise argparse.ArgumentTypeError("expected a nonblank value")
    return value


# RFC 3986 reg-name and pchar share unreserved, sub-delims, and pct-encoded.
_URI_NAME_CHARACTERS = r"A-Za-z0-9._~!$&'()*+,;=\-"
_URI_PERCENT_ENCODED = r"%[0-9A-Fa-f]{2}"
_HTTP_ORIGIN_FORM = re.compile(
    rf"/(?:[{_URI_NAME_CHARACTERS}:@/]|{_URI_PERCENT_ENCODED})*"
    rf"(?:\?(?:[{_URI_NAME_CHARACTERS}:@/?]|{_URI_PERCENT_ENCODED})*)?"
)
_HTTP_ENDPOINT_URL = re.compile(
    rf"(?P<scheme>https?)://(?P<host>\[[0-9A-Fa-f:.]+\]|"
    rf"(?:[{_URI_NAME_CHARACTERS}]|{_URI_PERCENT_ENCODED})+)"
    r"(?::(?P<port>[0-9]*))?(?P<target>[/?].*)?",
    re.IGNORECASE | re.ASCII | re.DOTALL,
)
_URI_REG_NAME = re.compile(rf"(?:[{_URI_NAME_CHARACTERS}]|{_URI_PERCENT_ENCODED})+")


@dataclass(frozen=True)
class HttpEndpoint:
    scheme: str
    hostname: str
    port: int | None
    request_target: str

    def __post_init__(self):
        if self.scheme not in ("http", "https"):
            raise ValueError("expected HTTP or HTTPS")
        if ":" in self.hostname:
            if "%" in self.hostname:
                raise ValueError("expected an IPv6 address without a zone identifier")
            ipaddress.IPv6Address(self.hostname)
        elif not _URI_REG_NAME.fullmatch(self.hostname):
            raise ValueError("expected a valid HTTP hostname")
        if self.port is not None and not 1 <= self.port <= 65535:
            raise ValueError("expected an HTTP port in 1..65535")
        if not _HTTP_ORIGIN_FORM.fullmatch(self.request_target):
            raise ValueError("expected an RFC 9112 origin-form path and optional query")


def parse_http_endpoint(value):
    # Read the original URL so parsing cannot drop controls or an empty query.
    match = _HTTP_ENDPOINT_URL.fullmatch(value)
    if not match:
        raise ValueError("expected an absolute HTTP or HTTPS URL without userinfo or a fragment")
    scheme, hostname, port, target = match.groups()
    if hostname.startswith("[") and ":" not in hostname:
        raise ValueError("expected a bracketed IPv6 address")
    if port:
        significant_digits = port.lstrip("0")
        if len(significant_digits) > 5:
            raise ValueError("expected an HTTP port in 1..65535")
        port = int(significant_digits or "0")
    else:
        port = None
    target = target or "/"
    if target.startswith("?"):
        target = "/" + target
    return HttpEndpoint(scheme.lower(), hostname.strip("[]").lower(), port, target)


def endpoint(value):
    nonblank(value)
    try:
        return parse_http_endpoint(value)
    except ValueError as error:
        raise argparse.ArgumentTypeError(str(error)) from error

def argument_parser():
    parser = ArgumentParser(description="Verify HTTP and MCP with Lean 4.19.0.", allow_abbrev=False)

    def add(name, **settings):
        option = re.sub(r"(?<=[a-z0-9])(?=[A-Z])", "-", name).lower()
        settings.setdefault("action", StoreOnce)
        if settings["action"] in (StoreOnce, "append"):
            settings.setdefault("type", nonblank)
        parser.add_argument(f"--{option}", f"-{name}", **settings)

    add("Lean", type=nonblank, default="lean")
    add("DiscoveryEndpoint", type=endpoint)
    add("DiscoveryExpectNoLogging", action="store_true")
    add("TaskSubscriptionEndpoint", type=endpoint)
    add("HttpResponseCapture")
    add("HttpResponseRfc1945", action="store_true")
    add("ExpectedHttpStatus", type=integer, default=200)
    add("HttpRequestMethod", default="GET")
    add("HttpCaptureEndsAtClose", action="store_true")
    add("HttpOriginClock", type=str.lower, choices=("unspecified", "present", "absent"), default="unspecified")
    add("HttpFixedPastExpires")
    add("HttpEarliestOrigination")
    add("HttpClockedSystemExpires")
    add("HttpReferenceGetCapture")
    add("HttpReferenceEndsAtClose", action="store_true")
    add("HttpCheckHeadFieldParity", action="store_true")
    add("HttpHeadOmittableFields", nargs="+", default=[])
    add("HttpRequestCapture")
    add("HttpReceiverAuthorityRequestCapture")
    add("HttpReceiverAuthorityResponseCapture")
    add("McpListResponseCapture")
    add("McpListMethod", choices=("tools/list", "resources/list"))
    add("McpListRequestId", type=str)  # A JSON-RPC string ID can be empty.
    add("McpListProtocolVersion", choices=REVISIONS)
    add("McpToolOutputCapture")
    add("McpSubscriptionCapture")
    add("HttpRequestRfc1945", action="store_true")
    add("HttpRequestExpect", action="store_true")
    add("McpLegacySessionCapture")
    add("McpResourceReadCapture")
    add("McpProgressCapture")
    add("TaskSubscriptionCapture")
    add("TaskCancellationCapture")
    add("TaskRetentionCapture")
    add("HttpResponseRequestVersion")
    add("McpRequestRejectionCapture")
    add("McpHttpReplyRequestCapture")
    add("McpHttpReplyCapture")
    add("McpHttpInputRetryRequestCapture")
    add("McpHttpReplyRevision", choices=REVISIONS)
    add("McpHttpCheckSsePriming", action="store_true")
    add("McpHttpReplyExtensionResultType", nargs="+", default=[])
    add("McpHttpStandardHeaderRejection", action="store_true")
    add("McpHttpRequiredMetadataRejection", action="store_true")
    add("HttpExchangeRequestCapture")
    add("HttpExchangeResponseCapture")
    add("HttpExchangeEndsAtClose", action="store_true")
    add("HttpExchangeSequential", action="store_true")
    add("HttpExchangeMaximumEmptyConnectionMembers", type=nonnegative_int,
        help="Check request Connection fields as a recipient with this empty-member limit.")
    add("HttpExchangeCheckClose", action="store_true")
    add("HttpExchangeCheckCloseSignal", action="store_true")
    add("HttpExchangeCheckContentCoding", action="store_true")
    add("HttpExchangePreconditionReferenceCapture")
    add("HttpExchangePreconditionReceiptDate")
    add("HttpExchangeIfRangeDateStrength", choices=("strong", "weak"),
        help="Supply explicit If-Range date validator strength evidence from RFC 9110 Section 8.8.2.2.")
    add("ExpectedHttpExchangeStatuses", nargs="+", type=integer, default=[])
    add("OutputDirectory")
    parser.add_argument("--output-dir", dest="output_directory", action=StoreOnce, type=nonblank)
    add("HttpExpectReplyCapture")
    add("HttpExpectPhaseEvidence", type=nonblank)
    add("HttpHostRejectionReplyCapture")
    add("HttpUnresolvedAuthorityRejectionReplyCapture")
    add("HttpConnectTargetRejectionReplyCapture")
    add("HttpPlaintextSecureTargetReplyCapture")
    add("McpHttpVersionRejectionSupportedVersions", nargs="+", type=str, default=None)
    add("McpHttpInitializationMaximumVersion", choices=REVISIONS)
    add("McpHttpToolDescriptorCapture")
    add("McpHttpCheckToolInput", action="store_true")
    add("McpHttpExpectToolInputRejection", action="store_true")
    add("TaskSubscriptionCheckToolInput", action="store_true")
    add("TaskSubscriptionExpectToolInputRejection", action="store_true")
    add("McpHttpCheckTaskAdvertisement", action="store_true")
    add("McpHttpCheckServerInfo", action="store_true")
    add("McpHttpCheckClientInfo", action="store_true")
    add("McpHttpCheckOrigin", action="store_true")
    add("McpHttpAllowedOrigin", nargs="+", default=[])
    add("McpHttpExpectPreflightApproval", action="store_true")
    add("McpHttpExpectSessionNotFound", action="store_true")
    add("McpHttpExpectMissingSessionRejection", action="store_true")
    add("McpListCheckToolNames", action="store_true")
    add("McpListSensitiveParameters")
    add("McpToolCatalogueCapture")
    add("McpToolCatalogueRepeatCapture")
    add("McpToolCatalogueIndependenceDirectory")
    add("McpListCheckIconSizes", action="store_true")
    add("McpResourceCatalogueCapture")
    add("McpInvalidCursorCapture")
    add("HttpUpgradeRequestCapture")
    add("TaskCreationCapture")
    add("TaskAdmissionFailureCapture")
    add("HttpResponseExpectedAllow", nargs="*", help="Check the Allow method list. Omit values to require an empty Allow field.")
    add("McpHttpRequireUnqualifiedNoCache", action="store_true")
    add("McpHttpRequireSseBufferingDisabled", action="store_true")
    add("HttpResponseCheckConnectionOptions", action="store_true")
    add("HttpResponseCheckCacheRecommendations", action="store_true")
    add("McpRequestIdCapture")
    add("McpHttpExpectMethodNotFound", action="store_true")
    add("McpHttpRequireGracefulSubscriptionClose", action="store_true")
    add("McpHttpRequireSubscriptionCancellation", action="store_true")
    add("McpHttpExpectedLegacyListChanges", type=nonnegative_int)
    add("McpHttpLegacyCancellationCapture", nargs=2, default=None)
    add("TaskCancellationStartsTerminal", action="store_true")
    add("McpHttpCompareOriginTuples", action="store_true")
    add("McpLocalListenerLog", type=nonblank)
    add("HttpDateWindow", nargs=2)
    add("McpToolOutputRequireTextMirror", action="store_true")
    add("RequireCompleteRuntime", action="store_true", help="Require the full registered HTTP and MCP fixture case set.")
    add("HttpFixtureCaptureDirectory")
    add("McpFixtureCaptureDirectory")
    parser.add_argument("--mcp-capture-directory", dest="mcp_fixture_capture_directory", action=StoreOnce, type=nonblank)
    add("FixtureCase", action="append", default=[], help="Replay only this named fixture. Repeat to select more fixtures.")
    add("HttpTargetLimitReplyCapture")
    add("HttpMaximumTargetOctets", type=nonnegative_int)
    return parser

def validate_options(options):
    if any(not value.strip() for value in options.mcp_http_version_rejection_supported_versions or ()):
        raise VerificationError("--mcp-http-version-rejection-supported-versions requires nonblank version tokens.")
    if options.fixture_case and not (options.http_fixture_capture_directory or options.mcp_fixture_capture_directory):
        raise VerificationError("--fixture-case requires an HTTP or MCP fixture capture directory.")
    if options.mcp_fixture_capture_directory and not Path(options.mcp_fixture_capture_directory).is_dir():
        raise VerificationError(
            f"--mcp-fixture-capture-directory requires an existing directory: {options.mcp_fixture_capture_directory}."
        )
    if bool(options.http_receiver_authority_request_capture) != bool(options.http_receiver_authority_response_capture):
        raise VerificationError("Supply --http-receiver-authority-request-capture and --http-receiver-authority-response-capture together.")
    if options.discovery_expect_no_logging and not options.discovery_endpoint:
        raise VerificationError("--discovery-expect-no-logging requires --discovery-endpoint.")
    if options.mcp_tool_output_require_text_mirror and not options.mcp_tool_output_capture:
        raise VerificationError("--mcp-tool-output-require-text-mirror requires --mcp-tool-output-capture.")
    if options.task_subscription_check_tool_input and not options.task_subscription_capture:
        raise VerificationError("--task-subscription-check-tool-input requires --task-subscription-capture.")
    if options.task_subscription_expect_tool_input_rejection and (
        not options.task_subscription_capture or options.task_subscription_check_tool_input
    ):
        raise VerificationError("Supply --task-subscription-capture alone when expecting task tool input rejection.")
    if options.task_cancellation_starts_terminal and not options.task_cancellation_capture:
        raise VerificationError("--task-cancellation-starts-terminal requires --task-cancellation-capture.")
    if options.mcp_http_check_tool_input and not options.mcp_http_tool_descriptor_capture:
        raise VerificationError("--mcp-http-check-tool-input requires --mcp-http-tool-descriptor-capture.")
    if options.mcp_http_expect_tool_input_rejection and (
        not options.mcp_http_tool_descriptor_capture or options.mcp_http_check_tool_input
    ):
        raise VerificationError("Supply --mcp-http-tool-descriptor-capture alone when expecting tool input rejection.")
    if (options.mcp_http_allowed_origin or options.mcp_http_compare_origin_tuples) and not options.mcp_http_check_origin:
        raise VerificationError("Origin settings require --mcp-http-check-origin.")
    if options.mcp_http_expect_preflight_approval and (
        not options.mcp_http_check_origin or not options.mcp_http_allowed_origin
    ):
        raise VerificationError("Preflight approval requires --mcp-http-check-origin and --mcp-http-allowed-origin.")

    other_reply_checks = any((
        options.mcp_http_reply_extension_result_type,
        options.mcp_http_standard_header_rejection,
        options.mcp_http_version_rejection_supported_versions,
        options.mcp_http_tool_descriptor_capture,
        options.mcp_http_check_task_advertisement,
    ))
    session_check = options.mcp_http_expect_session_not_found or options.mcp_http_expect_missing_session_rejection
    complete_reply = all((
        options.mcp_http_reply_request_capture, options.mcp_http_reply_capture, options.mcp_http_reply_revision
    ))
    if options.mcp_http_check_origin and other_reply_checks:
        raise VerificationError("Use --mcp-http-check-origin without other MCP reply checks.")
    if (options.mcp_http_input_retry_request_capture or options.mcp_http_required_metadata_rejection) and (
        not complete_reply or options.mcp_http_reply_revision != LATEST_REVISION
    ):
        raise VerificationError("An input retry or metadata rejection requires both HTTP captures and MCP 2026-07-28.")
    if session_check and (
        (options.mcp_http_expect_session_not_found and options.mcp_http_expect_missing_session_rejection)
        or options.mcp_http_reply_revision not in LEGACY_STREAMABLE_REVISIONS
        or options.mcp_http_check_origin
        or other_reply_checks
    ):
        raise VerificationError("Use one session check for a 2025 Streamable HTTP capture without other reply options.")
    if not complete_reply and any((
        options.mcp_http_reply_capture,
        options.mcp_http_reply_request_capture,
        options.mcp_http_reply_revision,
        other_reply_checks,
        options.mcp_http_initialization_maximum_version,
        options.mcp_http_check_server_info,
        options.mcp_http_check_client_info,
        options.mcp_http_check_origin,
        session_check,
        options.mcp_http_check_sse_priming,
        options.mcp_http_require_unqualified_no_cache,
        options.mcp_http_require_sse_buffering_disabled,
        options.mcp_http_expect_method_not_found,
        options.mcp_http_require_graceful_subscription_close,
        options.mcp_http_require_subscription_cancellation,
        options.mcp_http_expected_legacy_list_changes is not None,
        options.mcp_http_legacy_cancellation_capture,
    )):
        raise VerificationError(
            "Supply --mcp-http-reply-capture, --mcp-http-reply-request-capture, and --mcp-http-reply-revision together."
        )
    if options.mcp_http_tool_descriptor_capture and (
        options.mcp_http_standard_header_rejection or options.mcp_http_version_rejection_supported_versions
    ):
        raise VerificationError("A tool descriptor capture requires a tools/call exchange without a header rejection option.")
    if options.mcp_http_version_rejection_supported_versions and (
        options.mcp_http_reply_revision not in LEGACY_STREAMABLE_REVISIONS
        or options.mcp_http_standard_header_rejection
        or options.mcp_http_reply_extension_result_type
    ):
        raise VerificationError("Use version header rejection for a 2025 Streamable HTTP capture without other reply options.")

    supplied = getattr(options, "_single_use_options", ())
    if not options.http_response_capture and any((
        "expected_http_status" in supplied,
        "http_request_method" in supplied,
        options.http_response_rfc1945,
        options.http_reference_get_capture,
        options.http_response_request_version,
        options.http_response_check_connection_options,
        options.http_response_check_cache_recommendations,
    )):
        raise VerificationError("These HTTP response options require --http-response-capture.")
    if options.http_capture_ends_at_close and not (options.http_response_capture or complete_reply):
        raise VerificationError("--http-capture-ends-at-close requires an HTTP response or MCP HTTP reply capture.")
    if options.http_reference_ends_at_close and not (
        options.http_reference_get_capture or options.http_exchange_precondition_reference_capture
    ):
        raise VerificationError("--http-reference-ends-at-close requires a GET or precondition reference capture.")
    if (options.http_check_head_field_parity or options.http_head_omittable_fields) and (
        not options.http_check_head_field_parity
        or not options.http_reference_get_capture
        or options.http_request_method != "HEAD"
    ):
        raise VerificationError("Use --http-check-head-field-parity with a HEAD response and --http-reference-get-capture.")
    if options.http_response_expected_allow is not None and (
        not options.http_response_capture or options.expected_http_status != 405 or options.http_reference_get_capture
    ):
        raise VerificationError("Checking Allow requires an HTTP 405 response capture without a GET reference capture.")
    if options.http_upgrade_request_capture and (
        not options.http_response_capture
        or options.expected_http_status != 101
        or options.http_reference_get_capture
        or options.http_response_request_version
    ):
        raise VerificationError("Use --http-upgrade-request-capture with an HTTP 101 response capture and the request method.")
    if options.http_origin_clock != "unspecified" and not (
        options.http_response_capture or options.http_exchange_response_capture
    ):
        raise VerificationError("--http-origin-clock requires an HTTP response or exchange response capture.")
    if options.http_fixed_past_expires or options.http_earliest_origination or options.http_clocked_system_expires:
        if not options.http_response_capture or options.http_origin_clock != "absent":
            raise VerificationError("Expires evidence requires --http-response-capture and --http-origin-clock absent.")
        if (options.http_fixed_past_expires or options.http_earliest_origination) and (
            not options.http_fixed_past_expires or not options.http_earliest_origination or options.http_clocked_system_expires
        ):
            raise VerificationError("Supply both fixed Expires bounds or supply --http-clocked-system-expires.")
    if options.http_date_window is not None and (
        not options.http_response_capture or len(options.http_date_window) != 2 or options.http_origin_clock == "absent"
    ):
        raise VerificationError("--http-date-window requires an HTTP response, an origin clock, and two IMF-fixdate bounds.")
    if any((
        options.http_exchange_request_capture,
        options.http_exchange_response_capture,
        options.http_exchange_ends_at_close,
        options.http_exchange_sequential,
        options.http_exchange_maximum_empty_connection_members is not None,
        options.http_exchange_check_close,
        options.http_exchange_check_close_signal,
        options.http_exchange_check_content_coding,
        options.http_exchange_precondition_reference_capture,
        options.expected_http_exchange_statuses,
    )) and not (options.http_exchange_request_capture and options.http_exchange_response_capture):
        raise VerificationError("Supply --http-exchange-request-capture and --http-exchange-response-capture together.")
    if options.http_exchange_precondition_receipt_date is not None and (
        not options.http_exchange_precondition_receipt_date or not options.http_exchange_precondition_reference_capture
    ):
        raise VerificationError("The precondition receipt date requires an IMF-fixdate and a precondition reference capture.")
    if options.http_exchange_if_range_date_strength is not None and not options.http_exchange_precondition_reference_capture:
        raise VerificationError("If-Range date strength requires a precondition reference capture.")
    if options.http_request_rfc1945 and not options.http_request_capture:
        raise VerificationError("--http-request-rfc1945 requires --http-request-capture.")
    if options.http_request_expect and (not options.http_request_capture or options.http_request_rfc1945):
        raise VerificationError("Use --http-request-expect with --http-request-capture and without --http-request-rfc1945.")
    if options.http_expect_reply_capture and not options.http_request_expect:
        raise VerificationError("--http-expect-reply-capture requires --http-request-capture and --http-request-expect.")
    if options.http_expect_reply_capture and not options.http_expect_phase_evidence:
        raise VerificationError("A claimed pre-content Expect response requires --http-expect-phase-evidence with ordered observations.")
    if options.http_expect_phase_evidence and (
        not options.http_request_capture or not options.http_request_expect or not options.http_expect_reply_capture
    ):
        raise VerificationError("--http-expect-phase-evidence requires the Expect request and response captures.")
    if options.http_host_rejection_reply_capture and (
        not options.http_request_capture or options.http_request_rfc1945 or options.http_request_expect
    ):
        raise VerificationError("Host rejection requires --http-request-capture without other HTTP request modes.")
    if options.http_unresolved_authority_rejection_reply_capture and (
        not options.http_request_capture or options.http_request_rfc1945 or options.http_request_expect
        or options.http_host_rejection_reply_capture or options.http_connect_target_rejection_reply_capture
        or options.http_plaintext_secure_target_reply_capture or options.http_target_limit_reply_capture
    ):
        raise VerificationError("Unresolved authority rejection requires --http-request-capture without other HTTP request modes.")
    if options.http_connect_target_rejection_reply_capture and (
        not options.http_request_capture or options.http_request_rfc1945 or options.http_request_expect
        or options.http_host_rejection_reply_capture or options.http_target_limit_reply_capture
    ):
        raise VerificationError("CONNECT target rejection requires --http-request-capture without other HTTP request modes.")
    if options.http_plaintext_secure_target_reply_capture and (
        not options.http_request_capture or options.http_request_rfc1945 or options.http_request_expect
        or options.http_host_rejection_reply_capture or options.http_connect_target_rejection_reply_capture
        or options.http_target_limit_reply_capture
    ):
        raise VerificationError("Plaintext HTTPS target rejection requires --http-request-capture without other HTTP request modes.")
    if (options.http_target_limit_reply_capture or options.http_maximum_target_octets is not None) and (
        not options.http_target_limit_reply_capture
        or options.http_maximum_target_octets is None
        or not options.http_request_capture
        or options.http_request_rfc1945
        or options.http_request_expect
        or options.http_host_rejection_reply_capture
    ):
        raise VerificationError("Target length rejection requires a target limit, a request and a reply without other request modes.")

    version = options.mcp_list_protocol_version or LATEST_REVISION
    if options.mcp_list_sensitive_parameters and (
        not options.mcp_list_response_capture or options.mcp_list_method != "tools/list" or version != LATEST_REVISION
    ):
        raise VerificationError("Sensitive parameters require a tools/list response capture for MCP 2026-07-28.")
    if options.mcp_tool_catalogue_repeat_capture and (
        not options.mcp_tool_catalogue_capture or version != LATEST_REVISION
    ):
        raise VerificationError("A repeat catalogue requires --mcp-tool-catalogue-capture for MCP 2026-07-28.")
    if options.mcp_tool_catalogue_independence_directory and version != LATEST_REVISION:
        raise VerificationError("The tool catalogue independence check requires MCP 2026-07-28.")
    catalogue = (
        options.mcp_tool_catalogue_capture or options.mcp_resource_catalogue_capture or options.mcp_invalid_cursor_capture
        or options.mcp_tool_catalogue_independence_directory
    )
    single_page = any((
        options.mcp_list_response_capture, options.mcp_list_method, options.mcp_list_check_tool_names,
        options.mcp_list_check_icon_sizes, options.mcp_list_request_id is not None,
    ))
    if catalogue and single_page:
        raise VerificationError("Use catalogue and invalid cursor captures without the single page options.")
    if not catalogue and (single_page or options.mcp_list_protocol_version) and (
        not options.mcp_list_response_capture or not options.mcp_list_method or options.mcp_list_request_id is None
    ):
        raise VerificationError("Supply --mcp-list-response-capture, --mcp-list-method, and --mcp-list-request-id together.")
    if options.mcp_list_check_tool_names and (
        options.mcp_list_method != "tools/list" or version not in MODERN_LIST_REVISIONS
    ):
        raise VerificationError("Checking tool names requires tools/list in MCP 2025-11-25 or 2026-07-28.")
    if options.mcp_list_check_icon_sizes and version not in MODERN_LIST_REVISIONS:
        raise VerificationError("Checking icon sizes requires MCP 2025-11-25 or 2026-07-28.")

def fixture_cases(http_directory, mcp_directory, selected_cases=None, *, include_absent=False,
                  task_admission_capture=None):
    selected_cases = None if selected_cases is None else set(selected_cases)

    def selected(name):
        return selected_cases is None or name in selected_cases

    def rejection_connection_end(directory, name):
        request = directory / f"{name}.request.bin"
        response = directory / f"{name}.response.bin"
        metadata = directory / f"{name}.result.json"
        missing = [path for path in (request, response) if not path.is_file()]
        if missing:
            raise VerificationError(
                f"Missing paired rejection capture for {name}: {', '.join(map(str, missing))}. "
                "A closure sidecar is valid only with its request and response bytes."
            )
        if not metadata.is_file():
            raise VerificationError(
                f"Missing observed connection-end metadata for {name}: {metadata}. "
                f"Regenerate {name}.request.bin and {name}.response.bin with the current native fixture; "
                "response bytes and Connection fields cannot establish closure."
            )
        return read_capture_connection_end(metadata, name, (capture_sha256(request), capture_sha256(response)))

    def rejection_capture_present(directory, name):
        return any((directory / f"{name}.{suffix}").exists() for suffix in ("request.bin", "response.bin", "result.json"))

    def rejection_evidence(directory, name):
        return rejection_connection_end(directory, name) if selected(name) else "unknown"

    def capture_connection_end(directory, name, case_name=None, require_clean=True):
        if not selected(name if case_name is None else case_name):
            return "open"
        request = directory / f"{name}.request.bin"
        response = directory / f"{name}.response.bin"
        metadata = directory / f"{name}.result.json"
        if not request.is_file() and not response.is_file() and not metadata.is_file():
            return "open"
        end = rejection_connection_end(directory, name)
        if require_clean and end == "unknown":
            raise VerificationError(
                f"Capture metadata for {name} recorded a terminal socket error: {metadata}."
            )
        return end

    def exchange(directory, name, checker, *arguments, required=()):
        request = directory / f"{name}.request.bin"
        response = directory / f"{name}.response.bin"
        return name, checker, (request, response, *arguments), (request, response, *required)

    def http_exchange(directory, name, *arguments, required=()):
        end = capture_connection_end(directory, name)
        metadata = directory / f"{name}.result.json"
        return exchange(directory, name, "CheckHttpExchange", end, *arguments, required=(metadata, *required))

    def native_exchange(directory, name, *arguments):
        end = rejection_evidence(directory, name)
        metadata = directory / f"{name}.result.json"
        return exchange(directory, name, "CheckHttpExchange", end, *arguments, required=(metadata,))

    def native_capture(directory, name, checker, *arguments, expected_end="closed"):
        end = rejection_evidence(directory, name)
        if selected(name) and end != expected_end:
            raise VerificationError(f"Expected {name} to observe a {expected_end} connection, observed {end}.")
        request = directory / f"{name}.request.bin"
        response = directory / f"{name}.response.bin"
        metadata = directory / f"{name}.result.json"
        checker_arguments = ((request, "sender-fields", end, response, arguments[1])
                             if arguments[:1] == ("sender-fields",)
                             else (request, *arguments, end, response))
        return name, checker, checker_arguments, (request, response, metadata)

    if http_directory:
        directory = Path(http_directory)
        checker = "CheckHttpExchange"
        ordinary = {
            "http-response-fields": 200,
            "http-multipart-reference": 200,
            "http-options": 200,
            "http-options-content": 200,
            "http-options-asterisk": 404,
            "http-connect": 404,
            "http-trace": 200,
            "http-reference-get": 200,
            "http-reference-head": 200,
            "http-reference-not-modified": 304,
            "http-precedence-reference": 200,
        }
        for name, status in ordinary.items():
            yield http_exchange(directory, name, status)
        get_reference_request = directory / "http-reference-get.request.bin"
        get_reference = directory / "http-reference-get.response.bin"
        get_reference_metadata = directory / "http-reference-get.result.json"
        for name, status, method in (("http-reference-head", 200, "HEAD"), ("http-reference-not-modified", 304, "GET")):
            case_name = f"{name}-metadata"
            request = directory / f"{name}.request.bin"
            response = directory / f"{name}.response.bin"
            metadata = directory / f"{name}.result.json"
            end = capture_connection_end(directory, name, case_name=case_name)
            reference_end = capture_connection_end(directory, "http-reference-get", case_name=case_name)
            yield (
                case_name,
                "CheckHttpResponse",
                (response, status, method, end, "unspecified", get_reference, reference_end),
                (request, response, metadata, get_reference_request, get_reference, get_reference_metadata),
            )
        for name, body in (("http-header-dispatch", "complete"), ("http-request-fields-http10-expect", "request-payload")):
            if include_absent or any(directory.glob(f"{name}.*")):
                yield http_exchange(directory, name, "expected-body", body, "origin-clock", "present", 200)
        for name in ("http-expect-chunk-size", "http-expect-split-metadata", "http-expect-empty-final"):
            if include_absent or any(directory.glob(f"{name}.*")):
                request = directory / f"{name}.request.bin"
                response = directory / f"{name}.response.bin"
                evidence = directory / f"{name}.expect-phases.txt"
                yield name, "CheckHttpRequest", (request, "expect", response, evidence), (request, response, evidence)
        if include_absent or any(rejection_capture_present(directory, name) for name in ("http-head-read-error", "http-head-read-error-get-control")):
            for name, method in (("http-head-read-error", "HEAD"), ("http-head-read-error-get-control", "GET")):
                request = directory / f"{name}.request.bin"
                response = directory / f"{name}.response.bin"
                metadata = directory / f"{name}.result.json"
                end = rejection_evidence(directory, name) if rejection_capture_present(directory, name) else "unknown"
                yield name, "CheckHttpRequest", (request, "content-length-rejection", method, end, response), (request, response, metadata)
        for name in ("http-chunk-http10-transfer-coding", "http-request-coding-nonfinal"):
            if include_absent or rejection_capture_present(directory, name):
                request = directory / f"{name}.request.bin"
                response = directory / f"{name}.response.bin"
                metadata = directory / f"{name}.result.json"
                end = rejection_evidence(directory, name)
                yield name, "CheckHttpRequest", (request, "transfer-coding-rejection", end, response), (request, response, metadata)
        name = "http-chunk-size-large"
        if include_absent or rejection_capture_present(directory, name):
            request = directory / f"{name}.request.bin"
            response = directory / f"{name}.response.bin"
            metadata = directory / f"{name}.result.json"
            end = rejection_evidence(directory, name)
            yield name, "CheckHttpRequest", (request, "chunk-size-limit-rejection", 2147483647, end, response), (request, response, metadata)
        for name in ("http-chunk-extension-control", "http-chunk-extension-compact",
                     "http-chunk-extension-quoted"):
            if include_absent or any(directory.glob(f"{name}.*")):
                yield native_exchange(directory, name, "expected-body", "", 200)
        name = "http-chunk-extension-whitespace"
        if include_absent or any(directory.glob(f"{name}.*")):
            yield native_capture(directory, name, "CheckHttpNativeCapture", "receiver-chunk-extension")
        for name in ("http-chunk-extension-empty-name", "http-chunk-extension-empty-value",
                     "http-chunk-extension-open-quote", "http-chunk-extension-trailing-whitespace",
                     "http-chunk-extension-invalid-token", "http-chunk-coding-parameter"):
            if include_absent or any(directory.glob(f"{name}.*")):
                yield native_capture(directory, name, "CheckHttpNativeCapture", "malformed-request-rejection")
        name = "http-chunk-http10-fixed"
        if include_absent or any(directory.glob(f"{name}.*")):
            yield native_exchange(directory, name, 200)
        for name, count, octets in (("http-field-length-control", 1, 128),
                                    ("http-field-length-single", 1, 16384),
                                    ("http-field-length-section", 8, 4096)):
            if include_absent or any(directory.glob(f"{name}.*")):
                yield native_exchange(directory, name, "expected-body", "received",
                                      "expected-numbered-request-fields", "x-fixture-", count, octets, 200)
        for name, observation, octets in (("http-field-octets-ascii", "0041 end", "65"),
                                          ("http-field-octets-utf8", "00E9 end", "195,169"),
                                          ("http-field-octets-80", "003F end", "128"),
                                          ("http-field-octets-ff", "003F end", "255")):
            if include_absent or any(directory.glob(f"{name}.*")):
                yield native_exchange(directory, name, "expected-body", observation,
                                      "expected-request-field-octets", "x-fixture", octets, 200)
        name = "http-long-request-line"
        if include_absent or any(directory.glob(f"{name}.*")):
            yield native_exchange(directory, name, "expected-body", "received",
                                  "expected-request-line-octets", 8002, 200)
        name = "http-mixed-pipeline-partial-body"
        if include_absent or any(directory.glob(f"{name}.*")):
            yield native_capture(directory, name, "CheckHttpNativeCapture", "pipeline-receiver-close-probe")
        for name in ("http-request-coding-fixed", "http-request-coding-chunked"):
            if include_absent or any(directory.glob(f"{name}.*")):
                yield native_exchange(directory, name, "expected-body", "", 200)
        name = "http-request-coding-unsupported"
        if include_absent or any(directory.glob(f"{name}.*")):
            yield native_capture(directory, name, "CheckHttpNativeCapture", "unsupported-transfer-coding")
        for name, field, value in (("http-request-fields-control", "content-type", "text/plain"),
                                   ("http-request-fields-unrecognized", "x-unrecognized", "present"),
                                   ("http-request-fields-content-location", "content-location", "/source-representation")):
            if include_absent or any(directory.glob(f"{name}.*")):
                yield native_exchange(directory, name, "expected-body", "request-payload",
                                      "expected-request-field", field, value, 200)
        for name, kind in (("http-sender-fields-control", "control"),
                           ("http-sender-fields-noncanonical", "noncanonical")):
            if include_absent or any(directory.glob(f"{name}.*")):
                yield native_capture(directory, name, "CheckHttpNativeCapture", "sender-fields", kind)
        response_fields_request = directory / "http-response-fields.request.bin"
        response_fields = directory / "http-response-fields.response.bin"
        response_fields_metadata = directory / "http-response-fields.result.json"
        response_fields_end = capture_connection_end(directory, "http-response-fields",
                                                     case_name="http-response-connection-options")
        yield (
            "http-response-connection-options",
            "CheckHttpResponse",
            (response_fields, 200, "GET", response_fields_end, "unspecified", "check-connection-options"),
            (response_fields_request, response_fields, response_fields_metadata),
        )
        if include_absent or any(directory.glob("http-connect-*")):
            for name in ("http-connect-empty-port", "http-connect-port-out-of-range"):
                request = directory / f"{name}.request.bin"
                response = directory / f"{name}.response.bin"
                metadata = directory / f"{name}.result.json"
                end = capture_connection_end(directory, name)
                yield name, "CheckHttpRequest", (request, "connect-target-rejection", end, response), (request, response, metadata)
        root_targets = ("http-origin-root", "http-absolute-empty-path", "http-absolute-root")
        if include_absent or any(directory.glob("http-absolute-empty-path.*")) or any(directory.glob("http-absolute-root.*")):
            for name in root_targets:
                yield http_exchange(directory, name, "expected-body", "/\nend\n", 200)
        name = "http-absolute-root-different-host"
        if include_absent or any(directory.glob(f"{name}.*")):
            request = directory / f"{name}.request.bin"
            response = directory / f"{name}.response.bin"
            metadata = directory / f"{name}.result.json"
            capture_connection_end(directory, name)
            yield name, "CheckHttpReceiverAuthority", (request, response), (request, response, metadata)
        unresolved_authority = ("http-origin-empty-host", "http-origin-no-host", "http-asterisk-empty-host")
        if include_absent or any(rejection_capture_present(directory, name) for name in unresolved_authority):
            for name in unresolved_authority:
                request = directory / f"{name}.request.bin"
                response = directory / f"{name}.response.bin"
                metadata = directory / f"{name}.result.json"
                end = capture_connection_end(directory, name)
                yield name, "CheckHttpRequest", (request, "unresolved-authority-rejection", end, response), (request, response, metadata)
        for mode in ("secure-target-plaintext", "unsupported-target-scheme"):
            name = f"http-{mode}"
            if include_absent or any(directory.glob(f"{name}.*")):
                request = directory / f"{name}.request.bin"
                response = directory / f"{name}.response.bin"
                metadata = directory / f"{name}.result.json"
                end = capture_connection_end(directory, name)
                yield name, "CheckHttpRequest", (request, mode, end, response), (request, response, metadata)
        if include_absent or any(directory.glob("http-declined-*")):
            for name in ("http-declined-tunnel", "http-declined-upgrade"):
                yield http_exchange(directory, name, 500)
        if include_absent or any(directory.glob("http-rejected-*-status.*")):
            for name in ("http-rejected-unset-status", "http-rejected-out-of-range-status"):
                yield http_exchange(directory, name, 500)
        if include_absent or any(directory.glob("http-upgrade-required*.*")):
            yield http_exchange(directory, "http-upgrade-required", 426)
            for name in ("http-upgrade-required-missing", "http-upgrade-required-malformed"):
                yield http_exchange(directory, name, 500)
        name = "http-replaced-invalid-date"
        if include_absent or any(directory.glob(f"{name}.*")):
            yield http_exchange(directory, name, "origin-clock", "present", 200)
        name = "http-rejected-duplicate-etag"
        if include_absent or any(directory.glob(f"{name}.*")):
            yield http_exchange(directory, name, 500)
        if include_absent or not any(directory.glob(f"{name}.*")):
            yield http_exchange(directory, "http-duplicate-etag", "expect-repeated-etag", 200)
        yield http_exchange(directory, "http-uri-query", "expected-body", "3\nvalue&part%2F\na?b\n%\nend\n", 200)
        name = "http-uri-query-raw-utf8"
        if include_absent or any(directory.glob(f"{name}.*")):
            request = directory / f"{name}.request.bin"
            response = directory / f"{name}.response.bin"
            metadata = directory / f"{name}.result.json"
            end = capture_connection_end(directory, name)
            yield name, "CheckHttpRequest", (request, "request-line-rejection", end, response), (request, response, metadata)
        yield http_exchange(directory, "http-reset-content", "sequential", 205, 200)
        if include_absent or any(rejection_capture_present(directory, name) for name in ("http-handler-close-control", "http-handler-close")):
            yield native_exchange(directory, "http-handler-close-control", 200, 200)
            yield native_exchange(directory, "http-handler-close", "check-server-close-with-pending-request", 200)
        name = "http-handler-interim-close"
        if include_absent or rejection_capture_present(directory, name):
            yield native_exchange(directory, name, "check-server-interim-close-with-pending-request", 200)
        name = "http-handler-deferred-close"
        if include_absent or rejection_capture_present(directory, name):
            yield native_exchange(directory, name, "check-server-deferred-close-with-pending-request", "expected-body", "first", 200)

        ranges = {
            "http-multipart-ranges": 206,
            "http-coalesced-range": 206,
            "http-if-range-current": 206,
            "http-if-range-stale": 200,
            "http-range-unsatisfied": 416,
            "http-range-unsatisfied-if-range-current": 416,
            "http-range-unsatisfied-if-range-stale": 200,
        }
        preconditions = {
            "http-precedence-ims-only": 304,
            "http-precedence-ius-only": 412,
            "http-precedence-inm-match-over-ims": 304,
            "http-precedence-inm-nomatch-over-ims": 200,
            "http-precedence-im-nomatch-over-ius": 412,
            "http-precedence-im-match-over-ius": 200,
        }
        for cases, reference_name in ((ranges, "http-multipart-reference"), (preconditions, "http-precedence-reference")):
            reference_request = directory / f"{reference_name}.request.bin"
            reference = directory / f"{reference_name}.response.bin"
            reference_metadata = directory / f"{reference_name}.result.json"
            for name, status in cases.items():
                reference_end = capture_connection_end(directory, reference_name, case_name=name)
                reference_arguments = ("reference-ends-at-close",) if reference_end == "closed" else ()
                yield http_exchange(
                    directory, name, *reference_arguments, "precondition-reference", reference, status,
                    required=(reference_request, reference, reference_metadata),
                )

    if mcp_directory:
        directory = Path(mcp_directory)
        checker = "CheckMcpHttpReply"
        method_cases = (("mcp-get", "GET"), ("mcp-options", "OPTIONS"))
        if include_absent or any(any(directory.glob(f"{name}{suffix}.*.bin"))
               for name, _ in method_cases for suffix in ("", "-precondition")):
            for name, method in method_cases:
                conditional = f"{name}-precondition"
                captures = tuple(directory / f"{prefix}.{side}.bin"
                                 for prefix in (name, conditional) for side in ("request", "response"))
                yield conditional, "CheckMcpMethodPair", (method, *captures), captures
        if include_absent or any(directory.glob("initialization-*-offer-*.bin")):
            for maximum in REVISIONS[:-1]:
                for offer in (*REVISIONS, "2099-01-01"):
                    negotiated = min(offer, maximum)
                    yield exchange(directory, f"initialization-{maximum}-offer-{offer}", checker,
                                   negotiated, "closed", "initialization-maximum-version", maximum)
        if include_absent or any(directory.glob("post-envelope-*.bin")):
            for revision in REVISIONS[1:-1]:
                for suffix in ("request", "batch", "notification", "response"):
                    yield exchange(directory, f"post-envelope-{revision}-{suffix}", checker, revision, "closed")
            for suffix in ("request", "batch", "notification", "rejected-notification"):
                yield exchange(directory, f"post-envelope-modern-{suffix}", checker, LATEST_REVISION, "closed")
            for suffix in ("result", "error"):
                yield exchange(directory, f"post-envelope-modern-{suffix}", "CheckHttpExchange", "closed", 400)
        for name in ("subscription-modal", "subscription-slow-task", "progress-first", "progress-second"):
            yield exchange(directory, name, checker, LATEST_REVISION, "open", "require-sse-buffering-disabled")
        for name in ("resource-page-1", "resource-page-2", "resource-page-3"):
            yield exchange(directory, name, checker, LATEST_REVISION, "open")
        resource_prefix = f"resource-annotations-{LATEST_REVISION}"
        if include_absent or any(directory.glob(f"{resource_prefix}-discover.*.bin")):
            yield exchange(directory, f"{resource_prefix}-discover", checker,
                           LATEST_REVISION, "closed", "resources-advertisement")
            yield exchange(directory, f"{resource_prefix}-tool", checker,
                           LATEST_REVISION, "closed", "embedded-resource")
        yield exchange(directory, "shutdown", checker, LATEST_REVISION, "open", "require-graceful-subscription-close")
        for revision in REVISIONS:
            for suffix in ("binary", "failed"):
                yield exchange(directory, f"resource-{revision}-{suffix}", checker, revision, "open")
        if include_absent or any(directory.glob("provider-input-*.bin")):
            for revision in REVISIONS[:-1]:
                prefix = f"provider-input-{revision}"
                listed_tool = (directory / f"{prefix}-list.request.bin", directory / f"{prefix}-list.response.bin")
                yield exchange(directory, f"{prefix}-list", checker, revision, "closed")
                yield exchange(directory, f"{prefix}-valid", checker, revision, "closed",
                               "tool-input", "tool-list", *listed_tool, required=listed_tool)
                yield exchange(directory, f"{prefix}-invalid", checker, revision, "closed",
                               "tool-input-rejection", "tool-list", *listed_tool, required=listed_tool)
        listed_tool = (directory / "annotation-list.request.bin", directory / "annotation-list.response.bin")
        yield exchange(directory, "annotation-match", checker, LATEST_REVISION, "open",
                       "tool-input", "tool-list", *listed_tool, required=listed_tool)
        yield exchange(directory, "annotation-invalid-arguments", checker, LATEST_REVISION, "open",
                       "tool-input-rejection", "tool-list", *listed_tool, required=listed_tool)
        yield exchange(directory, "annotation-opaque-origin", checker, LATEST_REVISION, "open",
                       "require-origin-rejection", "origin-tuple-policy", "http://localhost", "http://127.0.0.1", "http://[::1]")
        task_replies = {
            "task-error-direct": "internal-error",
            "task-error-start": "handle",
            "task-error-poll": "failed",
            "task-error-cancel": "ack",
            "task-error-poll-again": "failed",
            "task-cancel-start": "handle",
            "task-cancel-before": "working",
            "task-missing-capability-get": "missing-capability",
            "task-missing-capability-update": "missing-capability",
            "task-missing-capability-cancel": "missing-capability",
            "task-missing-capability-listen": "missing-capability",
            "task-missing-capability-after": "working",
            "task-update-unknown-input": "ack",
            "task-update-after": "working",
            "task-cancel-request": "ack",
            "task-cancel-repeat": "ack",
            "task-cancel-working": "working",
            "task-cancel-completed": "completed",
            "task-queued-start": "handle",
            "task-queued-before": "working",
            "task-queued-cancel": "ack",
            "task-queued-poll": "cancelled",
            "task-queued-poll-again": "cancelled",
        }
        for name, result in task_replies.items():
            arguments = [LATEST_REVISION, "open", "task-fixture-reply", result]
            if result == "handle":
                arguments.append("task")
            yield exchange(directory, name, checker, *arguments)
        if include_absent or any(directory.glob("mcp18-*")):
            for revision in REVISIONS:
                for suffix in ("array-body", "boolean-id", "ctrl-array-params", "ctrl-posted-response",
                               "invalid-json", "missing-method-string-id", "wrong-jsonrpc-int-id"):
                    name = f"mcp18-{revision}-{suffix}"
                    yield exchange(directory, name, "CheckHttpExchange", "closed", 400)
                    if suffix == "ctrl-posted-response" or (suffix == "array-body" and revision != REVISIONS[0]):
                        _, entry, arguments, paths = exchange(directory, name, checker, revision, "closed")
                        yield f"{name}-protocol", entry, arguments, paths
                    needs_sidecar = suffix not in ("ctrl-array-params", "ctrl-posted-response")
                    needs_sidecar |= suffix == "ctrl-posted-response" and revision in (REVISIONS[0], LATEST_REVISION)
                    if needs_sidecar:
                        sidecar = directory / f"{name}.rejection.json"
                        _, _, _, paths = exchange(directory, name, checker)
                        yield f"{name}-rejection", "CheckMcpRequestRejection", (sidecar, revision), (*paths, sidecar)
        if include_absent or any(directory.glob("mcp25-*")):
            descriptor = directory / f"mcp25-{LATEST_REVISION}-tool-descriptor.json"
            for suffix in ("neg-case", "neg-empty", "neg-nullable", "neg-number", "tools-list",
                           "tools-call-matching", "tools-call-mismatched"):
                name = f"mcp25-{LATEST_REVISION}-{suffix}"
                extra = ("tool-descriptor", descriptor) if suffix.startswith("tools-call-") else ()
                yield exchange(directory, name, checker, LATEST_REVISION, "closed", *extra,
                               required=(descriptor,) if extra else ())
        if include_absent or any(directory.glob("mcp32-*")):
            for revision in REVISIONS:
                suffixes = ("resources-list", "tools-call-invalid")
                if revision != REVISIONS[0]:
                    suffixes += ("tools-call-valid",)
                for suffix in suffixes:
                    yield exchange(directory, f"mcp32-{revision}-{suffix}", checker, revision, "closed")
    if task_admission_capture is not None or mcp_directory:
        path = (Path(task_admission_capture) if task_admission_capture is not None
                else Path(mcp_directory) / "task-admission.json")
        yield "task-admission", "CheckTaskRetention", (path, "admission-failure"), (path,)


def fixture_inventory(http_directory=None, mcp_directory=None, *, task_admission_capture=None):
    return {case[0]: case for case in fixture_cases(
        http_directory, mcp_directory, (), include_absent=True, task_admission_capture=task_admission_capture)}


def runtime_summary(expected, executed, passed, failed, missing):
    summary = {"expected": sorted(expected), "executed": sorted(executed), "passed": passed,
                   "failed": failed, "missing": missing,
                   "unavailable": sorted(COMPLETE_RUNTIME_CASES - executed)}
    print("Runtime case sets " + json.dumps(summary, sort_keys=True), flush=True)
    if summary["unavailable"]:
        print(f"Runtime-dependent coverage unavailable or unexecuted for {len(summary['unavailable'])} registered cases.",
              flush=True)


# The current native ETag rejection supersedes the old repeated-field capture.
# Expand the registered controls with discovery disabled, regardless of input files.
COMPLETE_RUNTIME_CASES = fixture_inventory("http", "mcp").keys() - {"http-duplicate-etag"}


_HTTP_TOKEN = rb"[!#$%&'*+\-.^_\x60|~0-9A-Za-z]+"
_HTTP_FIELD_LINE = re.compile(rb"(" + _HTTP_TOKEN + rb"):([\t\x20-\x7e\x80-\xff]*)")
_HTTP_REQUEST_LINE = re.compile(rb"(" + _HTTP_TOKEN + rb") ([!-~]+) HTTP/1\.1")
_HTTP_STATUS_LINE = re.compile(rb"HTTP/1\.1 ([0-9]{3}) [\t\x20-\x7e\x80-\xff]*")
_LIVE_STATUS_LINE = re.compile(rb"HTTP/1\.([01]) ([1-5][0-9]{2}) [\t\x20-\x7e\x80-\xff]*")
_URI_NAME_CHAR = rb"(?:[A-Za-z0-9._~!$&'()*+,;=-]|%[0-9A-Fa-f]{2})"
_IP_FUTURE = rb"[vV][0-9A-Fa-f]+\.[A-Za-z0-9._~!$&'()*+,;=:\-]+"
_HOST_FIELD = re.compile(rb"(?:\[([0-9A-Fa-f:.]+|" + _IP_FUTURE + rb")\]|" + _URI_NAME_CHAR + rb"+)(?::[0-9]*)?")
_URI_PCHAR = rb"(?:" + _URI_NAME_CHAR + rb"|[:@])"
_URI_SEGMENT = _URI_PCHAR + rb"*"
_URI_QUERY = rb"(?:\?(?:" + _URI_PCHAR + rb"|[/?])*)?"
_URI_HOST = rb"(?:\[[A-Za-z0-9.:!$&'()*+,;=_~-]+\]|" + _URI_NAME_CHAR + rb"*)"
_URI_AUTHORITY = rb"(?:(?:" + _URI_NAME_CHAR + rb"|:)*@)?" + _URI_HOST + rb"(?::[0-9]*)?"
_URI_PATH_TAIL = rb"(?:/" + _URI_SEGMENT + rb")*"
_URI_ORIGIN_TARGET = re.compile(rb"/" + _URI_SEGMENT + _URI_PATH_TAIL + _URI_QUERY)
_URI_ABSOLUTE_TARGET = re.compile(
    rb"[A-Za-z][A-Za-z0-9+.-]*:(?://" + _URI_AUTHORITY + _URI_PATH_TAIL
    + rb"|/(?!/)" + _URI_SEGMENT + _URI_PATH_TAIL + rb"|" + _URI_PCHAR + rb"+" + _URI_PATH_TAIL
    + rb")?" + _URI_QUERY
)
_URI_CONNECT_TARGET = re.compile(rb"(" + _URI_HOST + rb"):[0-9]+")
_HTTP_QUOTED_STRING = rb'"(?:[\t !\x23-\x5b\x5d-\x7e\x80-\xff]|\\[\t\x20-\x7e\x80-\xff])*"'
_CHUNK_SIZE_LINE = re.compile(
    rb"([0-9A-Fa-f]+)(?:[ \t]*;[ \t]*" + _HTTP_TOKEN
    + rb'(?:[ \t]*=[ \t]*(?:' + _HTTP_TOKEN + rb"|" + _HTTP_QUOTED_STRING + rb"))?)*"
)

_LIVE_CONTENT_TYPE = re.compile(
    rb"(" + _HTTP_TOKEN + rb"/" + _HTTP_TOKEN + rb")"
    rb"((?:[ \t]*;[ \t]*(?:" + _HTTP_TOKEN + rb"=(?:" + _HTTP_TOKEN + rb"|" + _HTTP_QUOTED_STRING + rb"))?)*)"
)


def valid_rejection_request_target(method, target):
    if method == b"CONNECT":
        authority = _URI_CONNECT_TARGET.fullmatch(target)
        if not authority or not authority[1]:
            return False
        target = b"//" + target
    elif target == b"*":
        return method == b"OPTIONS"
    elif _URI_ORIGIN_TARGET.fullmatch(target):
        return True
    elif not _URI_ABSOLUTE_TARGET.fullmatch(target):
        return False
    # urlsplit validates bracketed IP literals in the authority.
    try:
        urlsplit(target)
    except ValueError:
        return False
    return True


def parse_rejection_header_fields(lines, path):
    fields = {}
    for line in lines:
        match = _HTTP_FIELD_LINE.fullmatch(line)
        if match is None:
            raise VerificationError(f"Invalid HTTP header field line: {path}.")
        name, value = match.groups()
        fields.setdefault(name.lower(), []).append(value.strip(b" \t"))
    return fields


def valid_rejection_host(value):
    match = _HOST_FIELD.fullmatch(value)
    if match is None:
        return False
    literal = match[1]
    if literal is None:
        return b"," not in value
    if literal.startswith((b"v", b"V")):
        return True
    try:
        ipaddress.IPv6Address(literal.decode("ascii"))
    except ValueError:
        return False
    return True


def split_rejection_http_message(wire, path):
    head, separator, body = wire.partition(b"\r\n\r\n")
    if not separator:
        raise VerificationError(f"Missing HTTP header terminator: {path}.")
    start_line, *fields = head.split(b"\r\n")
    return start_line, fields, body


# Regression inputs for RFC 9110 Section 6.5.1 fields needed before processing content.
_PROHIBITED_TRAILER_FIELDS = frozenset((
    b"transfer-encoding", b"content-length",
    b"host",
    b"accept", b"accept-charset", b"accept-encoding", b"accept-language",
    b"cache-control", b"max-forwards", b"te", b"if-match", b"if-none-match", b"if-modified-since",
    b"if-unmodified-since", b"if-range", b"range", b"expect",
    b"authorization", b"proxy-authenticate", b"proxy-authorization", b"www-authenticate",
    b"age", b"expires", b"date", b"location", b"retry-after", b"vary", b"warning",
    b"content-encoding", b"content-type", b"content-range", b"trailer",
))


# Keep these definitions aligned with Http/Rfc9110/Trailer.lean.
_CAPTURED_TRAILER_FIELDS = frozenset((b"etag", b"accept-ranges", b"content-digest", b"repr-digest"))
_ENTITY_TAG = re.compile(rb'(?:W/)?"[\x21\x23-\x7e\x80-\xff]*"')


def validate_chunk_trailers(lines, context, header_etags=()):
    fields = parse_rejection_header_fields(lines, context)
    prohibited = fields.keys() - _CAPTURED_TRAILER_FIELDS
    if prohibited:
        names = ", ".join(field.decode("ascii") for field in sorted(prohibited))
        raise VerificationError(f"HTTP trailer contains prohibited fields ({names}): {context}.")

    # Completion.lean validates ETag across both sections and Accept-Ranges in trailers.
    etags = (*header_etags, *fields.get(b"etag", ()))
    if len(etags) > 1:
        raise VerificationError(f"Repeated singleton response field: etag: {context}.")
    if etags and not _ENTITY_TAG.fullmatch(etags[0]):
        raise VerificationError(f"Invalid ETag field: {context}.")
    ranges = fields.get(b"accept-ranges")
    if ranges and any(not re.fullmatch(_HTTP_TOKEN, member.strip(b" \t"))
                      for value in ranges for member in value.split(b",")):
        raise VerificationError(f"Invalid Accept-Ranges field: {context}.")


def decode_rejection_chunks(body, path, header_etags=()):
    chunks = []
    offset = 0
    while True:
        end = body.find(b"\r\n", offset)
        size_line = _CHUNK_SIZE_LINE.fullmatch(body[offset:end]) if end >= 0 else None
        if size_line is None:
            raise VerificationError(f"Invalid HTTP chunk size line: {path}.")
        size = int(size_line[1], 16)
        offset = end + 2
        if size == 0:
            break
        end = offset + size
        if body[end:end + 2] != b"\r\n":
            raise VerificationError(f"Invalid HTTP chunk data length or terminator: {path}.")
        chunks.append(body[offset:end])
        offset = end + 2

    if body[offset:] != b"\r\n":
        trailers, separator, remainder = body[offset:].partition(b"\r\n\r\n")
        if not separator or remainder:
            raise VerificationError(f"Invalid HTTP chunked trailer terminator or trailing bytes: {path}.")
        validate_chunk_trailers(trailers.split(b"\r\n"), path, header_etags)
    else:
        validate_chunk_trailers((), path, header_etags)
    return b"".join(chunks)


def framed_rejection_body(fields, body, path, message):
    lengths = fields.get(b"content-length", ())
    codings = fields.get(b"transfer-encoding", ())
    if codings:
        if lengths:
            raise VerificationError(f"HTTP {message} has both Transfer-Encoding and Content-Length: {path}.")
        if len(codings) != 1 or codings[0].lower() != b"chunked":
            raise VerificationError(f"Unsupported HTTP {message} transfer coding: {path}.")
        return decode_rejection_chunks(body, path, fields.get(b"etag", ()))
    if not lengths:
        return None

    values = [item.strip(b" \t") for field in lengths for item in field.split(b",")]
    if any(not value.isdigit() for value in values):
        raise VerificationError(f"Invalid HTTP {message} Content-Length: {path}.")
    normalized = {value.lstrip(b"0") or b"0" for value in values}
    if len(normalized) != 1:
        raise VerificationError(f"Conflicting HTTP {message} Content-Length fields: {path}.")
    if normalized != {str(len(body)).encode("ascii")}:
        raise VerificationError(f"HTTP {message} body length does not match Content-Length: {path}.")
    return body


def rejection_response_body(fields, body, path, request_method, status, observe_end=None):
    if request_method == b"HEAD" or 100 <= status < 200 or status in (204, 304):
        if body:
            raise VerificationError(f"HTTP response must have zero body octets for this request method or status: {path}.")
        return b""
    framed = framed_rejection_body(fields, body, path, "response")
    if framed is not None:
        return framed
    if observe_end is None or observe_end() != "closed":
        raise VerificationError(f"Close-delimited HTTP response requires bound clean connection-end evidence: {path}.")
    return body


def verify_rejection_wire_evidence(request, response, sidecar, expected_revision, expected_status=400):
    request_wire = request.read_bytes()
    request_line, request_fields, request_tail = split_rejection_http_message(request_wire, request)
    request_match = _HTTP_REQUEST_LINE.fullmatch(request_line)
    if not request_match or not valid_rejection_request_target(*request_match.groups()):
        raise VerificationError(f"Invalid HTTP/1.1 request line: {request}.")
    if request_match[1] != b"POST":
        raise VerificationError(f"Recorded MCP rejection request must use POST: {request}.")
    request_headers = parse_rejection_header_fields(request_fields, request)
    host = request_headers.get(b"host", ())
    if len(host) != 1:
        raise VerificationError(f"HTTP/1.1 request requires exactly one Host field: {request}.")
    if not valid_rejection_host(host[0]):
        raise VerificationError(f"Invalid HTTP/1.1 Host field: {request}.")
    if b"content-encoding" in request_headers:
        raise VerificationError(f"Content-Encoding is not supported in recorded MCP rejection requests: {request}.")

    request_body = framed_rejection_body(request_headers, request_tail, request, "request")
    if request_body is None:
        if request_tail:
            raise VerificationError(f"HTTP request without framing must have zero body octets: {request}.")
        request_body = b""
    # Rejection fixtures can carry syntactically invalid JSON.
    try:
        request_text = decode_json_text(request_body)
    except ValueError as error:
        raise VerificationError(f"{error} in recorded MCP rejection request: {request}.") from error

    response_wire = response.read_bytes()
    status_line, response_fields, body = split_rejection_http_message(response_wire, response)
    status_match = _HTTP_STATUS_LINE.fullmatch(status_line)
    if not status_match:
        raise VerificationError(f"Invalid HTTP/1.1 status line: {response}.")
    try:
        evidence = parse_json_strict(sidecar.read_bytes())
    except (ValueError, VerificationError) as error:
        raise VerificationError(f"{error} in MCP rejection sidecar: {sidecar}.") from error
    status = int(status_match[1])
    declared_status = evidence.get("status", expected_status) if isinstance(evidence, dict) else expected_status
    if not (400 <= status <= 499 and status == expected_status
            and type(declared_status) is int and status == declared_status):
        raise VerificationError(f"Unexpected HTTP rejection status {status}, expected {expected_status}: {response}.")

    def observe_end():
        name = request.name.removesuffix(".request.bin")
        metadata = request.with_name(f"{name}.result.json")
        if not metadata.is_file():
            return None
        return read_capture_connection_end(
            metadata, name, (hashlib.sha256(request_wire).hexdigest(), hashlib.sha256(response_wire).hexdigest())
        )

    response_headers = parse_rejection_header_fields(response_fields, response)
    if b"content-encoding" in response_headers:
        raise VerificationError(f"Content-Encoding is not supported in recorded MCP rejection responses: {response}.")
    response_body = rejection_response_body(response_headers, body, response, request_match[1], status, observe_end)
    try:
        recorded_response = parse_json_strict(response_body)
    except (ValueError, VerificationError) as error:
        raise VerificationError(f"{error} in recorded MCP rejection response: {response}.") from error
    sidecar_request = evidence.get("request") if isinstance(evidence, dict) else None
    if isinstance(sidecar_request, str) and sidecar_request.startswith("\ufeff"):
        raise VerificationError(f"Leading U+FEFF in MCP rejection sidecar request: {sidecar}.")
    if (sidecar_request != request_text
            or not _strict_json_equal(evidence.get("response"), recorded_response)):
        raise VerificationError(f"MCP rejection evidence does not match the original byte files: {sidecar}.")
    version = evidence.get("version")
    if version != expected_revision:
        raise VerificationError(
            f"MCP rejection sidecar version {version!r} does not match registered fixture revision "
            f"{expected_revision!r}: {sidecar}."
        )
    version_headers = request_headers.get(b"mcp-protocol-version", ())
    if len(version_headers) > 1:
        raise VerificationError(f"Duplicate Mcp-Protocol-Version headers: {request}.")
    # All registered rejection revisions carry the header in the Linux and Win64 recordings.
    if not version_headers and expected_revision in REVISIONS:
        raise VerificationError(f"Missing Mcp-Protocol-Version header for revision {expected_revision}: {request}.")
    if version_headers and version_headers[0] != version.encode("ascii"):
        raise VerificationError(
            f"MCP rejection sidecar version {version!r} does not match recorded "
            f"Mcp-Protocol-Version {version_headers[0]!r}: {request}."
        )


def replay_fixtures(run_checker, options):
    http_dir = options.http_fixture_capture_directory
    mcp_dir = options.mcp_fixture_capture_directory
    complete = getattr(options, "require_complete_runtime", False)
    admission_capture = getattr(options, "task_admission_failure_capture", None) if complete else None
    available_registry = fixture_inventory(http_dir, mcp_dir, task_admission_capture=admission_capture)
    selected = set(options.fixture_case)
    if complete:
        expected = COMPLETE_RUNTIME_CASES
    elif selected:
        expected = selected
    else:
        expected = {case[0] for case in fixture_cases(http_dir, None, ())}
        for name, checker, _, paths in fixture_cases(None, mcp_dir, (), include_absent=True):
            # A shared tool list or descriptor cannot establish that another exchange was recorded.
            own_captures = paths if checker in ("CheckMcpMethodPair", "CheckMcpRequestRejection") else paths[:2]
            if any(path.exists() for path in own_captures):
                expected.add(name)
    executed = set()

    unknown = selected - available_registry.keys()
    if unknown:
        runtime_summary(expected, executed, 0, 0, len(expected))
        raise VerificationError(f"Unknown fixture cases for the supplied captures: {', '.join(sorted(unknown))}.")
    if complete and selected and selected != expected:
        runtime_summary(expected, executed, 0, 0, len(expected))
        raise VerificationError("Complete runtime selection must match the registered case set.")

    failed = missing = 0
    for name in sorted(expected):
        print(f"Replay {name}", flush=True)
        if name not in available_registry:
            print(f"Missing {name}: capture directory not supplied.", flush=True)
            missing += 1
            continue
        try:
            cases = fixture_cases(http_dir, mcp_dir, [name], include_absent=True,
                                  task_admission_capture=admission_capture)
            _, checker, arguments, paths = next(case for case in cases if case[0] == name)
            missing_files = [str(path) for path in paths if not path.is_file()]
            if missing_files:
                if checker == "CheckHttpRequest" and len(arguments) == 4 and arguments[1] == "expect":
                    print(f"Missing {name}: ordered Expect phase evidence is required; regenerate this capture: {arguments[3]}", flush=True)
                else:
                    print(f"Missing {name}: {', '.join(missing_files)}", flush=True)
                missing += 1
                continue
            if checker == "CheckHttpRequest" and len(arguments) == 4 and arguments[1] == "expect":
                verify_expect_phase_evidence(arguments[0], arguments[2], arguments[3])
            if checker == "CheckMcpRequestRejection":
                sidecar, revision = arguments
                verify_rejection_wire_evidence(*paths, revision)
                arguments = (sidecar,)
            executed.add(name)
            if not run_checker(checker, *arguments):
                continue
            print(f"Failed {name}", flush=True)
        except (VerificationError, OSError, ValueError) as error:
            print(f"Failed {name}: {error}", flush=True)
        failed += 1
    passed = len(expected) - failed - missing
    print(f"Unreal fixture replay: {passed} passed, {failed} failed, {missing} missing ({len(expected)} checks).", flush=True)
    runtime_summary(expected, executed, passed, failed, missing)
    if failed or missing or executed != expected:
        raise VerificationError("Unreal fixture replay failed.")



def connection_end(closed):
    return "closed" if closed else "open"


def http_request_arguments(options):
    arguments = [options.http_request_capture]
    if options.http_request_rfc1945:
        arguments.append("rfc1945")
    if options.http_request_expect:
        arguments.append("expect")
    if options.http_expect_reply_capture:
        arguments.append(options.http_expect_reply_capture)
    if options.http_expect_phase_evidence:
        arguments.append(options.http_expect_phase_evidence)
    if options.http_host_rejection_reply_capture:
        arguments.extend(("host-rejection", options.http_host_rejection_reply_capture))
    if options.http_unresolved_authority_rejection_reply_capture:
        arguments.extend(("unresolved-authority-rejection", options.http_unresolved_authority_rejection_reply_capture))
    if options.http_connect_target_rejection_reply_capture:
        arguments.extend(("connect-target-rejection", options.http_connect_target_rejection_reply_capture))
    if options.http_plaintext_secure_target_reply_capture:
        arguments.extend(("secure-target-plaintext", options.http_plaintext_secure_target_reply_capture))
    if options.http_target_limit_reply_capture:
        arguments.extend(("target-length-rejection", options.http_maximum_target_octets, options.http_target_limit_reply_capture))
    return arguments


def http_response_arguments(options):
    arguments = [
        options.http_response_capture, options.expected_http_status, options.http_request_method,
        connection_end(options.http_capture_ends_at_close), options.http_origin_clock,
    ]
    if options.http_response_rfc1945:
        arguments.append("rfc1945")
    if options.http_response_check_connection_options:
        arguments.append("check-connection-options")
    if options.http_response_check_cache_recommendations:
        arguments.append("check-cache-recommendations")
    if options.http_fixed_past_expires:
        arguments.extend(("expires-fixed-past", options.http_fixed_past_expires, options.http_earliest_origination))
    if options.http_clocked_system_expires:
        arguments.extend(("expires-assigned-by-clocked-system", options.http_clocked_system_expires))
    if options.http_date_window:
        arguments.extend(("date-window", *options.http_date_window))
    if options.http_response_request_version:
        arguments.extend(("request-version", options.http_response_request_version))
    if options.http_reference_get_capture:
        arguments.extend((options.http_reference_get_capture, connection_end(options.http_reference_ends_at_close)))
        if options.http_check_head_field_parity:
            arguments.extend(("head-field-parity", *options.http_head_omittable_fields))
    if options.http_upgrade_request_capture:
        arguments.extend(("upgrade-request", options.http_upgrade_request_capture))
    if options.http_response_expected_allow is not None:
        arguments.extend(("expected-allow", *options.http_response_expected_allow))
    return arguments


def http_exchange_arguments(options):
    arguments = [
        options.http_exchange_request_capture, options.http_exchange_response_capture,
        connection_end(options.http_exchange_ends_at_close),
    ]
    if options.http_exchange_sequential:
        arguments.append("sequential")
    if options.http_exchange_maximum_empty_connection_members is not None:
        arguments.extend(("received-connection", options.http_exchange_maximum_empty_connection_members))
    for enabled, argument in (
        (options.http_exchange_check_close, "check-close"),
        (options.http_exchange_check_close_signal, "check-close-signal"),
        (options.http_exchange_check_content_coding, "check-content-coding"),
    ):
        if enabled:
            arguments.append(argument)
    if options.http_origin_clock != "unspecified":
        arguments.extend(("origin-clock", options.http_origin_clock))
    if options.http_exchange_precondition_reference_capture:
        if options.http_reference_ends_at_close:
            arguments.append("reference-ends-at-close")
        arguments.extend(("precondition-reference", options.http_exchange_precondition_reference_capture))
        if options.http_exchange_precondition_receipt_date:
            arguments.extend(("precondition-receipt-date", options.http_exchange_precondition_receipt_date))
        if options.http_exchange_if_range_date_strength:
            arguments.extend(("if-range-date-strength", options.http_exchange_if_range_date_strength))
    arguments.extend(options.expected_http_exchange_statuses)
    return arguments


def mcp_reply_arguments(options):
    arguments = [
        options.mcp_http_reply_request_capture, options.mcp_http_reply_capture, options.mcp_http_reply_revision,
        connection_end(options.http_capture_ends_at_close),
    ]
    checks = []
    if options.mcp_http_check_server_info:
        checks.append("server-info")
    if options.mcp_http_check_client_info:
        checks.append("client-info")
    if options.mcp_http_legacy_cancellation_capture:
        checks.extend(("legacy-cancelled", *options.mcp_http_legacy_cancellation_capture))
    if options.mcp_http_expected_legacy_list_changes is not None:
        checks.extend(("legacy-list-changes", options.mcp_http_expected_legacy_list_changes))
    for enabled, check in (
        (options.mcp_http_require_graceful_subscription_close, "require-graceful-subscription-close"),
        (options.mcp_http_require_subscription_cancellation, "require-subscription-cancellation"),
        (options.mcp_http_expect_method_not_found, "method-not-found"),
        (options.mcp_http_require_unqualified_no_cache, "require-unqualified-no-cache"),
        (options.mcp_http_require_sse_buffering_disabled, "require-sse-buffering-disabled"),
        (options.mcp_http_check_sse_priming, "sse-priming"),
        (options.mcp_http_expect_session_not_found, "session-not-found"),
        (options.mcp_http_expect_missing_session_rejection, "missing-session-rejection"),
    ):
        if enabled:
            checks.append(check)
    if options.mcp_http_check_origin:
        if options.mcp_http_expect_preflight_approval:
            checks.append("preflight-approval")
        policy = "origin-tuple-policy" if options.mcp_http_compare_origin_tuples else "origin-policy"
        checks.extend((policy, *options.mcp_http_allowed_origin))
    for enabled, check in (
        (options.mcp_http_check_task_advertisement, "task-advertisement"),
        (options.mcp_http_standard_header_rejection, "standard-header-rejection"),
        (options.mcp_http_required_metadata_rejection, "required-metadata-rejection"),
    ):
        if enabled:
            checks.append(check)
    if options.mcp_http_version_rejection_supported_versions:
        checks.extend(("version-header-rejection", *options.mcp_http_version_rejection_supported_versions))
    if options.mcp_http_tool_descriptor_capture:
        if options.mcp_http_check_tool_input:
            checks.append("tool-input")
        if options.mcp_http_expect_tool_input_rejection:
            checks.append("tool-input-rejection")
        checks.extend(("tool-descriptor", options.mcp_http_tool_descriptor_capture))
    checks.extend(options.mcp_http_reply_extension_result_type)
    if options.mcp_http_initialization_maximum_version:
        if checks:
            raise VerificationError("Use --mcp-http-initialization-maximum-version without other MCP reply options.")
        checks.extend(("initialization-maximum-version", options.mcp_http_initialization_maximum_version))
    if options.mcp_http_input_retry_request_capture:
        if checks:
            raise VerificationError("Use --mcp-http-input-retry-request-capture without other MCP reply options.")
        checks.extend(("input-retry", options.mcp_http_input_retry_request_capture))
    return arguments + checks

@contextmanager
def post(address: HttpEndpoint | str, method, body, name=None, *, content_type="application/json"):
    if isinstance(address, str):
        address = parse_http_endpoint(address)
    elif not isinstance(address, HttpEndpoint):
        raise TypeError("expected an HTTP endpoint URL or HttpEndpoint")
    connection_type = http.client.HTTPSConnection if address.scheme == "https" else http.client.HTTPConnection
    connection = connection_type(address.hostname, address.port, timeout=HTTP_TIMEOUT)
    headers = {
        "Accept": "application/json, text/event-stream",
        "Content-Type": content_type,
        "MCP-Protocol-Version": LATEST_REVISION,
        "Mcp-Method": method,
    }
    if name:
        headers["Mcp-Name"] = name
    deadline = time.monotonic() + HTTP_TIMEOUT
    try:
        connection.connect()
        transport = connection.sock
        transport.settimeout(remaining_time(deadline))
        connection.request("POST", address.request_target, body.encode("utf-8"), headers)
        with transport.makefile("rb") as stream:
            response = read_live_response_head(stream, transport, deadline, method)
            yield response, transport, deadline
    finally:
        connection.close()


def remaining_time(deadline):
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        raise TimeoutError(f"The HTTP probe exceeded {HTTP_TIMEOUT} seconds.")
    return remaining


def read_live_response_head(stream, transport, deadline, method):
    context = f"live {method} response"

    def read_line():
        transport.settimeout(remaining_time(deadline))
        raw = stream.readline(65537)
        if len(raw) > 65536 or not raw.endswith(b"\r\n"):
            raise VerificationError(f"Incomplete or invalid HTTP header section in {context}.")
        return raw

    # Validate each raw field line before the email-based parser can drop it.
    while True:
        match = _LIVE_STATUS_LINE.fullmatch(read_line()[:-2])
        if match is None:
            raise VerificationError(f"Invalid HTTP status line in {context}.")
        version = 10 + int(match[1])
        status = int(match[2])
        lines = []
        while (line := read_line()) != b"\r\n":
            if len(lines) >= 100 or not _HTTP_FIELD_LINE.fullmatch(line[:-2]):
                raise VerificationError(f"Invalid HTTP header field line in {context}.")
            lines.append(line)
        headers = http.client.parse_headers(io.BytesIO(b"".join(lines) + b"\r\n"))
        if headers.defects:
            raise VerificationError(f"HTTP header parsing defects in {context}.")
        if version == 10 and "Transfer-Encoding" in headers:
            raise VerificationError(f"HTTP/1.0 response has Transfer-Encoding in {context}.")
        if status < 200 and ("Transfer-Encoding" in headers or "Content-Length" in headers):
            raise VerificationError(f"HTTP informational response contains a framing field in {context}.")
        if status >= 200 or status == 101:
            return SimpleNamespace(status=status, version=version, headers=headers, fp=stream)


def live_chunked_body(stream, transport, deadline, context, header_etags=()):
    # HTTPResponse's chunk decoder accepts EOF while discarding trailers.
    # Read from its buffered wire stream to require the final empty line.
    def line(section):
        transport.settimeout(remaining_time(deadline))
        raw = stream.readline(65537)
        if len(raw) > 65536 or not raw.endswith(b"\r\n"):
            raise VerificationError(f"Incomplete or invalid HTTP chunked {section}: {context}.")
        return raw[:-2]

    while True:
        match = _CHUNK_SIZE_LINE.fullmatch(line("size line"))
        if match is None:
            raise VerificationError(f"Invalid HTTP chunk size line: {context}.")
        remaining = int(match[1], 16)
        if not remaining:
            break
        while remaining:
            transport.settimeout(remaining_time(deadline))
            chunk = stream.read1(min(remaining, 65536))
            if not chunk:
                raise VerificationError(f"Incomplete HTTP chunk data: {context}.")
            remaining -= len(chunk)
            yield chunk
        if line("data terminator"):
            raise VerificationError(f"Invalid HTTP chunk data terminator: {context}.")

    trailers = []
    while field := line("trailer terminator"):
        trailers.append(field)
    validate_chunk_trailers(trailers, context, header_etags)


def response_chunks(response, transport, deadline, method):
    context = f"live {method} response"
    lengths = response.headers.get_all("Content-Length", ())
    codings = response.headers.get_all("Transfer-Encoding", ())
    if response.status in (101, 204, 304):
        return
    if codings:
        if response.version == 10:
            raise VerificationError(f"HTTP/1.0 response has Transfer-Encoding in {context}.")
        if lengths:
            raise VerificationError(f"HTTP {context} has both Transfer-Encoding and Content-Length.")
        if len(codings) != 1 or codings[0].strip(" \t").lower() != "chunked":
            raise VerificationError(f"Unsupported HTTP transfer coding in {context}.")
        header_etags = tuple(value.encode("latin-1").strip(b" \t") for value in response.headers.get_all("ETag", ()))
        yield from live_chunked_body(response.fp, transport, deadline, context, header_etags)
        return

    remaining = None
    if lengths:
        values = [item.strip(" \t") for field in lengths for item in field.split(",")]
        if any(not re.fullmatch(r"[0-9]+", value) for value in values):
            raise VerificationError(f"Invalid HTTP Content-Length in {context}.")
        normalized = {value.lstrip("0") or "0" for value in values}
        if len(normalized) != 1:
            raise VerificationError(f"Conflicting HTTP Content-Length fields in {context}.")
        try:
            remaining = int(normalized.pop())
        except ValueError as error:
            raise VerificationError(f"HTTP Content-Length exceeds the supported range in {context}.") from error

    while remaining is None or remaining > 0:
        transport.settimeout(remaining_time(deadline))
        try:
            chunk = response.fp.read1(65536 if remaining is None else min(remaining, 65536))
        except http.client.IncompleteRead as error:
            raise VerificationError(f"Incomplete HTTP body in {context}.") from error
        if not chunk:
            if remaining is not None:
                raise VerificationError(f"Incomplete HTTP body in {context}: {remaining} Content-Length bytes missing.")
            return
        if remaining is not None:
            remaining -= len(chunk)
            if remaining < 0:
                raise VerificationError(f"HTTP body exceeds Content-Length in {context}.")
        yield chunk


def sse_lines(chunks):
    # utf-8-sig removes a single leading BOM, including one split across reads.
    decoder = codecs.getincrementaldecoder("utf-8-sig")(errors="replace")
    pending = ""
    skip_line_feed = False
    for raw in chunks:
        chunk = decoder.decode(raw)
        if not chunk:
            continue
        if skip_line_feed:
            chunk = chunk.removeprefix("\n")
            skip_line_feed = False
        if not chunk:
            continue
        lines = re.split(r"\r\n|\r|\n", pending + chunk)
        pending = lines.pop()
        skip_line_feed = chunk.endswith("\r")
        yield from lines


def mcp_request(method, request_id, parameters, capabilities):
    metadata = {
        "io.modelcontextprotocol/protocolVersion": LATEST_REVISION,
        "io.modelcontextprotocol/clientCapabilities": capabilities,
    }
    return json.dumps({
        "jsonrpc": "2.0", "id": request_id, "method": method,
        "params": {**parameters, "_meta": metadata},
    }, separators=(",", ":"))


def require_uncoded_live_response(response, method):
    if "Content-Encoding" in response.headers:
        raise VerificationError(f"Content-Encoding is not supported in the live {method} response.")


def require_live_content_type(response, method, *allowed):
    values = response.headers.get_all("Content-Type", ())
    types = set()
    for value in values:
        match = _LIVE_CONTENT_TYPE.fullmatch(value.strip(" \t").encode("latin-1"))
        if match is None:
            raise VerificationError(f"Invalid Content-Type in live {method} response: {value!r}.")
        types.add((match[1].decode("ascii").lower(), match[2].strip(b" \t")))
    if len(types) == 1:
        media_type, _ = next(iter(types))
        if media_type in allowed:
            return media_type
    raise VerificationError(f"Expected {' or '.join(allowed)} Content-Type in live {method} response; got {values!r}.")


def live_json_value(text, context):
    try:
        return parse_json_text_strict(text)
    except (ValueError, VerificationError) as error:
        raise VerificationError(f"Invalid JSON in {context}: {error}.") from error


def live_json_object(text, context):
    decoded = live_json_value(text, context)
    if not isinstance(decoded, dict):
        raise VerificationError(f"Expected a JSON object in {context}.")
    if "params" in decoded and not isinstance(decoded["params"], dict):
        raise VerificationError(f"Expected a JSON object for params in {context}.")
    return decoded


def discovery_capture(address, output):
    method = "server/discover"
    request_id = "lean-discovery"
    request = mcp_request(method, request_id, {}, {})
    path = output / "DiscoveryResponse.body"
    with post(address, method, request) as (response, transport, deadline):
        require_uncoded_live_response(response, method)
        content_type = require_live_content_type(response, method, "application/json", "text/event-stream")
        with path.open("wb") as capture:
            for chunk in response_chunks(response, transport, deadline, method):
                capture.write(chunk)
        if response.status != 200:
            raise VerificationError(f"Discovery returned HTTP {response.status}. See {path}.")
    return path, content_type, request_id, LATEST_REVISION


def subscription_frames(address, request):
    method = "subscriptions/listen"
    frames = []
    data_lines = []
    event_type = ""
    terminal = False
    with post(address, method, request, content_type="application/json; charset=utf-8") as (response, transport, deadline):
        require_uncoded_live_response(response, method)
        require_live_content_type(response, method, "text/event-stream")
        if response.status != 200:
            raise VerificationError(f"{method} returned HTTP {response.status}. Expected 200.")
        for line in sse_lines(response_chunks(response, transport, deadline, method)):
            field, _, value = line.partition(":")
            if field == "data":
                data_lines.append(value.removeprefix(" "))
            elif field == "event":
                event_type = value.removeprefix(" ")
            elif line == "":
                # The task capture contains the data of message events only.
                if data_lines and event_type in ("", "message"):
                    frames.append("\n".join(data_lines))
                    context = f"{method} frame {len(frames)}"
                    if terminal:
                        live_json_value(frames[-1], context)
                    else:
                        message = live_json_object(frames[-1], context)
                        status = message.get("params", {}).get("status")
                        terminal = message.get("method") == "notifications/tasks" and status in (
                            "completed", "failed", "cancelled"
                        )
                data_lines.clear()
                event_type = ""
    if not terminal:
        raise VerificationError("The subscription closed before the terminal task status.")
    return frames


def task_subscription_capture(address, path):
    prefix = f"lean-task-{uuid4().hex}"
    extension = {"extensions": {"io.modelcontextprotocol/tasks": {}}}

    def request_body(method, suffix, parameters, capabilities):
        return mcp_request(method, f"{prefix}-{suffix}", parameters, capabilities)

    def invoke(method, name, body, expected=None):
        with post(address, method, body, name) as (response, transport, deadline):
            require_uncoded_live_response(response, method)
            require_live_content_type(response, method, "application/json")
            status = response.status
            if expected is not None and status != expected:
                raise VerificationError(f"{method} returned HTTP {status}. Expected {expected}.")
            raw = b"".join(response_chunks(response, transport, deadline, method))
        context = f"live {method} response"
        try:
            text = decode_json_text(raw)
        except ValueError as error:
            raise VerificationError(f"Invalid JSON text in {context}: {error}.") from error
        return status, text, live_json_object(text, context)

    def operation(method, suffix, parameters, capabilities):
        body = request_body(method, suffix, parameters, capabilities)
        status, response, _ = invoke(method, parameters["taskId"], body)
        return {"request": body, "status": status, "response": response}

    tool = "list_toolsets"
    call_parameters = {"name": tool, "arguments": {}}
    start_body = request_body("tools/call", "start", call_parameters, extension)
    _, start, start_message = invoke("tools/call", tool, start_body, 200)
    handle = start_message.get("result")
    if not isinstance(handle, dict) or handle.get("resultType") != "task":
        raise VerificationError(f"Expected {tool} to return a task handle.")
    task_id = handle.get("taskId")
    if not isinstance(task_id, str) or not task_id:
        raise VerificationError("Expected a nonempty task ID.")

    parameters = {"taskId": task_id}
    filter_parameters = {"notifications": {"taskIds": [task_id]}}
    listen_body = request_body("subscriptions/listen", "listen", filter_parameters, extension)
    frames = subscription_frames(address, listen_body)
    poll_body = request_body("tasks/get", "poll", parameters, extension)
    _, poll, _ = invoke("tasks/get", task_id, poll_body, 200)
    direct_body = request_body("tools/call", "direct", call_parameters, {})
    _, direct, _ = invoke("tools/call", tool, direct_body, 200)
    rejected_body = request_body("subscriptions/listen", "no-capability", filter_parameters, {})
    _, rejected, _ = invoke("subscriptions/listen", None, rejected_body, 400)

    operations = [
        operation("tasks/update", "update", {**parameters, "inputResponses": {"unissued": {"roots": []}}}, extension),
        operation("tasks/update", "update-malformed", {**parameters, "inputResponses": []}, extension),
        operation("tasks/update", "update-missing", parameters, extension),
        operation("tasks/cancel", "cancel", parameters, extension),
    ]
    for method in ("tasks/get", "tasks/update", "tasks/cancel"):
        operation_parameters = {**parameters, "inputResponses": {}} if method == "tasks/update" else parameters
        operations.append(operation(method, f"{method}-no-capability", operation_parameters, {}))
        unknown = {**operation_parameters, "taskId": f"{prefix}-unknown-task"}
        operations.append(operation(method, f"{method}-unknown", unknown, extension))

    final_body = request_body("tasks/get", "final-poll", parameters, extension)
    _, final, _ = invoke("tasks/get", task_id, final_body, 200)
    path.write_text(json.dumps({
        "requestPrefix": prefix,
        "startRequest": start_body,
        "start": start,
        "listen": listen_body,
        "frames": frames,
        "pollRequest": poll_body,
        "poll": poll,
        "rejected": rejected,
        "operations": operations,
        "finalPoll": final,
        "directToolCall": {"request": direct_body, "response": direct},
    }, indent=2) + "\n", encoding="utf-8")


def compile_lean(lean, compiled_output):
    environment = dict(os.environ, LEAN_PATH=str(compiled_output), LEAN_NUM_THREADS="1")
    command = [lean, "--trust=0"]
    version = subprocess.run([*command, "--version"], env=environment, capture_output=True, text=True, check=False)
    if version.returncode or not re.match(r"Lean \(version 4\.19\.0(?:,|\s)", version.stdout):
        raise VerificationError(f"Lean 4.19.0 is required. {version.stdout.strip()} {version.stderr.strip()}")
    print(version.stdout.strip(), flush=True)
    checkers = tuple(path.stem for path in sorted(SOURCE_DIRECTORY.glob("Check*.lean")) if path.stem != "Checks")
    modules = (*MODULES, "Checks", *checkers)
    print(f"Lean compilation 1: {len(MODULES)} modules, Checks.lean, {len(checkers)} checkers (--trust=0)", flush=True)
    for module in modules:
        artifact = compiled_output / f"{module}.olean"
        artifact.parent.mkdir(parents=True, exist_ok=True)
        result = subprocess.run([*command, f"--root={SOURCE_DIRECTORY}", "-o", artifact,
                                 SOURCE_DIRECTORY / f"{module}.lean"], env=environment, check=False)
        if result.returncode:
            raise VerificationError(f"Lean could not check {module}.")
    print(f"Lean compilation passed: {len(modules)} inputs", flush=True)

    # Lean --run resolves an imported main in the compiled checker module.
    # Each generated entry point imports only one checker to avoid main collisions.
    for checker in checkers:
        (compiled_output / f"Run{checker}.lean").write_text(f"import {checker}\n", encoding="ascii")

    def run_checker(checker, *arguments, capture_output=False):
        if checker not in checkers:
            raise VerificationError(f"Unknown Lean checker: {checker}.")
        return subprocess.run([*command, f"--root={compiled_output}", "--run",
                               compiled_output / f"Run{checker}.lean", *map(str, arguments)],
                              env=environment, check=False, text=True, capture_output=capture_output)

    return run_checker


def verify_captures(options, output, run_checker):
    def checker_exit(checker, *arguments):
        return run_checker(checker, *arguments).returncode

    def verify(checker, *arguments):
        if checker_exit(checker, *arguments):
            raise VerificationError(f"{checker} rejected {arguments[0]}.")

    replay_fixtures(checker_exit, options)
    if options.mcp_local_listener_log:
        verify("CheckMcpLocalListeners", options.mcp_local_listener_log)
    version = options.mcp_list_protocol_version or LATEST_REVISION
    if options.mcp_list_response_capture:
        arguments = [options.mcp_list_response_capture, options.mcp_list_method, options.mcp_list_request_id, version]
        if options.mcp_list_sensitive_parameters:
            arguments.extend(("sensitive-parameters", options.mcp_list_sensitive_parameters))
        if options.mcp_list_check_tool_names:
            arguments.append("tool-names")
        if options.mcp_list_check_icon_sizes:
            arguments.append("icon-sizes")
        verify("CheckMcpListResponse", *arguments)
    if options.mcp_tool_catalogue_capture:
        repeat = [options.mcp_tool_catalogue_repeat_capture] if options.mcp_tool_catalogue_repeat_capture else []
        verify("CheckMcpListResponse", "tool-catalogue", options.mcp_tool_catalogue_capture, version, *repeat)
    if options.mcp_tool_catalogue_independence_directory:
        verify("CheckMcpListResponse", "tool-catalogue-independence", options.mcp_tool_catalogue_independence_directory)
    if options.mcp_resource_catalogue_capture:
        verify("CheckMcpListResponse", "resource-catalogue", options.mcp_resource_catalogue_capture, version)
    if options.mcp_invalid_cursor_capture:
        verify("CheckMcpListResponse", "invalid-cursor", options.mcp_invalid_cursor_capture, version)
    if options.mcp_tool_output_capture:
        arguments = [options.mcp_tool_output_capture]
        if options.mcp_tool_output_require_text_mirror:
            arguments.append("text-mirror")
        verify("CheckMcpToolOutput", *arguments)
    for capture, checker in (
        (options.mcp_subscription_capture, "CheckMcpSubscription"),
        (options.mcp_legacy_session_capture, "CheckMcpLegacySession"),
        (options.mcp_resource_read_capture, "CheckMcpResourceRead"),
        (options.mcp_request_rejection_capture, "CheckMcpRequestRejection"),
    ):
        if capture:
            verify(checker, capture)
    if options.task_subscription_capture:
        arguments = [options.task_subscription_capture]
        if options.task_subscription_check_tool_input:
            arguments.append("tool-input")
        if options.task_subscription_expect_tool_input_rejection:
            arguments.append("tool-input-rejection")
        verify("CheckTaskSubscription", *arguments)
    if options.task_cancellation_capture:
        arguments = ["terminal"] if options.task_cancellation_starts_terminal else []
        verify("CheckTaskCancellation", options.task_cancellation_capture, *arguments)
    if options.mcp_progress_capture:
        verify("CheckMcpProgress", options.mcp_progress_capture)
    if options.mcp_request_id_capture:
        verify("CheckMcpRequestIds", options.mcp_request_id_capture)
    if options.task_creation_capture:
        verify("CheckTaskRetention", options.task_creation_capture, "creation")
    if options.task_admission_failure_capture and not options.require_complete_runtime:
        verify("CheckTaskRetention", options.task_admission_failure_capture, "admission-failure")
    if options.task_retention_capture:
        verify("CheckTaskRetention", options.task_retention_capture)
    if options.http_request_capture:
        if options.http_expect_phase_evidence:
            verify_expect_phase_evidence(options.http_request_capture, options.http_expect_reply_capture,
                                         options.http_expect_phase_evidence)
        verify("CheckHttpRequest", *http_request_arguments(options))
    if options.http_receiver_authority_request_capture:
        verify("CheckHttpReceiverAuthority", options.http_receiver_authority_request_capture,
               options.http_receiver_authority_response_capture)
    if options.mcp_http_reply_capture:
        verify("CheckMcpHttpReply", *mcp_reply_arguments(options))
    if options.http_response_capture:
        verify("CheckHttpResponse", *http_response_arguments(options))
    if options.http_exchange_request_capture:
        verify("CheckHttpExchange", *http_exchange_arguments(options))
    if options.discovery_endpoint:
        arguments = discovery_capture(options.discovery_endpoint, output)
        if options.discovery_expect_no_logging:
            arguments += ("omit-logging",)
        verify("CheckDiscovery", *arguments)
    if options.task_subscription_endpoint:
        path = output / "TaskSubscriptionCapture.json"
        task_subscription_capture(options.task_subscription_endpoint, path)
        verify("CheckTaskSubscription", path)


# Bootstrapped HTTP regression captures (package SHA-256
# 1994714afc17fef96b2972ab5e1b1bfd8168a87d31243c02afd70803494506a7).
# Base85(zlib(sorted JSON mapping filenames to Base64-encoded original bytes)).
# Retains the positive recorded controls and all 85 hash-bound closure sidecars.
REGRESSION_CAPTURE_PAYLOAD_SHA256 = "1794f6e63e15851987297b4699a2c2b5a6453d3071c6a63b5aaf3194ae2143fe"
REGRESSION_CAPTURE_BUNDLE = (
    'c-rl~ZFkzp(k}d8_UGe$O9HaTXRY}F7ARuetr2cX?*4`aL260hZR3D+*7M(=t3+OG2NN<0iD&L!teT8%A$7Ov<*Mqc>i_qzY'
    '`wlco8H{7%7^v*Y+l{2>$BVGI{WwC{J#(L`}MzX^5wt&@4qHi9Qj^m&EEFkT-N9JHxAEkyzG723Eyzhx46p|SEET3UHrDa)I'
    ')wz?EdC^+xOBL-A}#qX6CMJ=7tvASbv1h`NK^W>zP-+ztO9ObhhtPC*l_i>yLl^pF^X%zg;cw=O2dk=#dMi`y0P+{ULGdnHN'
    '9IE^KRlJt%{GV5#fOy6g<@Wl}x_4qwUZaigxo^V#*Jx)ck3Q7+cPq2G-im4xf?I<_$6dU`$S;rsih%P%Va{-)}cvNO58ak`i'
    ')zrX45(hYA5c|D=$MzbWk_uYQiA5KbH_iN_*4u0MSI%+^$e>mgu(=p$xq_>=Ti#NV2+vT|2+?F?0__bwuDA)hi_bXbJc|F!Q'
    'Sa8fF50;a<9YqztSGoUY_I7Nmt4*Fd=X&bI*0mGYX?0%vdbPQ{7}x50WUFg#U3aib!nZlT<Lj(qiQfxcm2+Km0vF_Q&2-pfI'
    '?k9V99D(36bsCdHC#kpuBEM9m9d0trHA+%>jk3UVNSSZ?yxI`%y-Y@n;WOssQA2@dc&II_d)J=m5XOPLp-Z}M!_A4`Akag#u'
    '`kt36i*y&P2;5D_Aqiq>gh{4IQR^OI4$syW>(-W3Aj-soX)%nxf|~_b}JpYPCL_<?r6j@8-+(S+)Yte>3mD_lH>&kNWS~Rd)'
    '*p@WBWc7~uWP%gQwGm2+>jPQ5KLhl}YxsDxY7<op5G>|Rx9{o#hI-;W%g5rVI*&q<{rvREP=CSonMU#lc8nNU^WjWidNLU|K'
    '#D2G%G@l3hljc-Fz?7&Ss%$;fOs)|<=NQJ6YHOaUac9rm7k2L%^_TSGk#Y-%+!mIxM_m{?Gc>ei<oRrCj78qM|?Qa68b)_c-'
    '(+mt%mb_v;NlZ<uT!5jp-|%MW5cA7q0>)#t@*?~kTD)1<K{D(zU38fUe=U>WujhC9eeuC??$PwZ9z<8sc@Wk8|L$e!#gWKm?'
    '~`6+VD7%iz*+isa6e6W);=yj|1VzRen$R&rmPP$<)Yh4=<+^?u+%r5F$~$H1QRX5Xe~pfbx+?o)`Pkp+)8Jb-6U~yS&`-#>;'
    '&xEf0!mcM<&}_H9B9>l3qJm38sOO^zZ$PahWd1@6*CA(+<y+6M-@MIbP!LUs>9dio#e2i7EoHSK#uJ>2U#cQ-ig^(zA-WlU!'
    'CnI*q^K)hOf62>P8@0Z@>tBCvO{1zY0pStdoa!F>uP`iDfJ69}+>B5j!{9f%3o8n8JT7l9aVq-HhuV*I}7aoCi=gN;e>d_mX'
    'yP9Q>CiZR5Y*z$&+m%>(o!ybu3nmsIwvvf7fmkS`syJ<DYvhGv-7g(sb@x!#X%lX?$d9&oiUSG%h{R5IxPHLH8(qNm*D1HFD'
    '6<~`cVWIX}PFw^|+?9#Fx$&a&Sv9)HOKc^K^`GLT7bo({g)OuX3tQ3r2w}TPM)wNW;%~)u2f}q7L$D_Are2&WFRuN3^XYy9-'
    '%p*<QeA=NFZ}#n`1=v7d{Vh9Gg%SOM>S+1XM$~|1JvX$8mZ+52n=Q-?eb<^vZl;9Oa^O0TtU1)%M}(|IzyPQV#}NnaGA=Pd('
    'i9HFvst(Dz3QacVND{%o}dWq~YFpzTC=&a9yc+62bH-m?+<p3EMzEYbM5;HE}7y^7y$UF@7!v*_U!R->&C)v#TYRw7Q+9>sK'
    'UrE!*k-e*m1ao9n^75;o~;`?-Vi@=Q*H)4pHgn!^&;e`3K8Oz)&D-?vzW(Yj%WyBXLkE(4MFl*oX@z=ooPVFBBL9fKt5%4U)'
    'WLiXU4Z<rXgY!?WyW8!yYB7wdNEAS4ZuD~6EZHFBtfcQMt<8&WA%ixmK3Z{)$q0RLO=ud7KxjGF5&-LNZ54Vg)<C2&F^@$mf'
    '89utO53~GoeYYxKAIpE`{eK+wKa{;cP4Bc$MF*gM!(IF<(uTP}L;(EItQ)TT(7Z!vZ?L_<tlUANG|)~%KW7<phHwYKmJo{on'
    'ih^&1M5)Yd#{SUcd&E`3;7C_`g0fi;NV|7g0jAXpth$(P_jBN=2yqLEQeS5r1Az7lMrg5m@G_+7g{hI4R;qnPQxB={4K9q=Y'
    '1>5V@b%gz>8_3o)jFOOk}HMoWaQk%F3$1V>U|;A*gXCn?;A5eklra*h{IS9&^SOOjpjyf!C4En#fTk{~q1j?<jASOWg-b^CA'
    'C3i@9YhcY#NqQdoao-ri5khxw~UQPx5I`*apY@=hvwpO*QQqF04II3P9!3s{4HMQXRf1J}2};@viA><(+@#1;Jw;#UNT+$cE'
    'yfm`Mfv(AoSg5c1|rr2=rb%|cS#7gF~v-PT&FaHiM%+>jBKW1^*m3cldBaSB$$1fK8q_&WC0>X}7RP&_WnQ4^kLl7n!UcMvs'
    '!osy(?(h<V;BetX_y`A%GNmEBqQ8MX+$a|q(u;sSCzTS>s}ji7?R<Im--p%um7Bu+aYXN^$ruqlkqACr<&zr3p(PzvFt=Y5K'
    'g)*re}Vgh|GgpnJ@|pnq>zrp;-+2hO2}MF5jpsYeH)%v7Z`RMP-I(6+EKLv@wyCRyN<J0E_+g}Q@<Lg*B;9QCtjy-C%r$f{Q'
    'PUa;it*H)&Pk0Jpqu<vpa2g&tVi<Zu%Xjc^-hTm0%WgA}er1Tf)9@_-aZN;7OIybyB1q>Ch%;Xu~gaWHsCbZq((lKV0K_F+3'
    'Fi*m411u3}y0P5?Ly2Y|Db4#wj#_;`>=&#z(E;0v-Y**Yl}ux}WffFGFnJr0lxIjbc_+9AV1GVC0Zf%V-qFKL@#ljUph$~2w'
    '-Eui6H_SiowW0g*1m0noxlbR<<{+X6~Sd-|{hAwZyj&eE72t=d-Toe(+DJ!`%Y0XFAQrI$bIQ%*3(B>0FCm~TwA*Oy4h~ib5'
    'r`IfziwkkTxJW*2`r>D6adEA(o40ZKHPdvQQ2w3G)6bIw-ERW8J<N->5^#x<amj_Mlx8*)Fkf2byn&14^1S6mF)Cpyx|HS_c'
    'p<r1rEEg*D<wk6Efaq4FiiVdCW`*ow$9$=+rJ3W`bYCW7Q0L@?Ci!X9ojbyKfiHy_>Dgs<O{sq|4v?>!1zRO{LzHiW5L|TVu'
    'IK0yZ(l0iJymWxL|L%8!aZ59f8O7vy|04mBgD%DE{fSA{lt{GmT-I*yT+pw*C}D8{^#o!Ee|%@&5Cbc!}pLQW3laf0Z|meEf'
    '5B<M2CmJ$bjYZhju<{=L8aY@t#o%NX=G<RRy7oO1^{-5Y|3Mg^;AXLSPp9yXL%6VQ%ov#_A=ZK*@ph{7VC=U!+lj~6_dP*MO'
    'E5OSmA60&1+vVQcu&fq=RseEd0c#ef{+V4;p-to68k+t&TLJH{oDxy3%CvdT#?!w`2mebZ3*#Jg~qwcUL9oVNzT7Zx}xJMT3'
    'RsQaaxYmb-gh^fAznkBE$m00P5)i)~XSiPlz_6Yq1S+6MtCaNUYL@iCKjDG&o)@R^qI{SnpTC;q^YU7sHr1zqWYwyo%ugR&K'
    'gfWj9A3$u^2VCd*uedidRH->wo<~t`Lc;D<<Z7&1WN_0B=9p(ni90Jd(bhmAn9Z|DA&Sf?g$oc0IRkO5;BKvWW(yfEqYv}-M'
    '}R@H^Z|hg>wCF0IR43hvgf?VnG@OEFY}jmsaOKZ{}y^^ltI`FxPOWm7md<()VNv2V9<E^EZ&Vle#>qQ@&B(<nlaS+ta3AfP?'
    '*QAQ<dNnL~<tjBHS%fbR;xZYtC9Df9s8;Tjk$1J?t8g?1o@T~@(HHSmqxv}P5)1DhxH;&3vZ8*QcF#jZF4_|ctck{YQ?NDpB'
    '**t%xeV}b$ejW7=QQVD$zBo-a!QO-AmHVC_{f%G-cl2}*Ma(<uAXJ=4WFA3OsmTax*HJET2uG4Dtpq#ilqFe!j1d~<Gi0Se<'
    'm@jRt&83jdC05{4V3vof*r>!|Ndg_N1(;BECMz(&<_kyWiy0j9UYuhP--iMt3p{UK#?Piu_c!g(>)!z8eGKy>66E$xPDoHLM'
    '0E~%8UnP3gbaZKi#M!EKO#XFjIvT!cKZx4-97HTme-55OlIYu0*aH+ToFeyfprISKo>35HOukc(fsY;Hm%|Y-x0H<OLFY^!`'
    '}N@4*3P3!p}X(Fo<<N%JF0DOt0tTQeQf@ee-s5n|h-ffBX0xyf%ebUA*y!BMql~GkbOqx^9-h0*ci_C0&elo8fh@MM8Q~-9q'
    '3FtVjBMJ@iY(T>JG89F-Q~+-5Qv{XHl=$gU?<S#Tp0P6iiHH|nT1r@rqf3b9n+w1g5LSqIPSa+gCr3`u<eDpQTsfbxVX)2wC'
    '`VsXYro5fNcth2J1hVd5^b%k{leW<?)xX1_GFEiGRVC=)Lszw!DTmmXx)vCv_4&0$dDhkih%o|s-8Uqv*HW%Zk`M;~>a-Oa~'
    'mTs=@o~QnX);T00cH@huwMR#3tRoAn_737T$1*K=Zq~1a(laO-*bVDwD7|-uPn+pw%VYu>h#(7#t#W4-Z=}PUOmmo0xT6ltz'
    'YTEQmAbH$21u?(IinCx>v|4h5f;#LfCSAXQvkiP3J-^ETsWN~>OuPfthd=^4cBGGTmWOpCTqd9gj}?)EaZ?vN(I1lOgk4n{B'
    'Fw{`X~T=-;rOK_uV4W@|~?7K=1Y%`j<q8x8YOyeQ0`d+<1)ioIrZ^F7!$F0HQkZq$BkR3_7W}nB}}-VAKfMmjq+jNIlD$OF~'
    '7N`oOPRZUPTNm(Uhov;pMExPZY*SS^92xf{I(Av#uM1ZAxCkL=_S)$H3u=PQC@{S5@A{t<$L>ulWn-PD6S;%&>c#1cYKAUyU'
    '>t9APy@6W+F4Poo{8Tt5p&yt=tYii3JRRrF+1O{tl6BlsFI!a5}6u%pIs$?SC1}^XpmE9&BKlj1bnPwH)l(<kyoVA(yl;+rw'
    'jXCHxT3if)n~Dt=s+5)72KYX`CAgzDVK@m~Nae<Xo6<ZjxRF{`lT1>zKt*--#Rg(&LnLiku`Q^1EE2PMTINfD*!2UJusl{Y+'
    '^{*S${p7o+vMTPk-RJ(;#CARox|cW-0T9lxBvMl4$uz8PRD-;i7Xj~q}G>Jyup~4GO^*7_ExjElT8YSoKe_n89$_*c$0ePHJ'
    '$-mGJq&dpncBouRFW&*7Ula!%?ELXPHkbGL*5K!i9h<;=zi51>541wv><>qolALwA;l1!NNwh7Kd#E4;BVuMIy$Vw8I+`tx?'
    'W(XvxD#_hgyi;z$w?he{Oj9NZ6rD`3e46}2pC=190qql_g~VXtyVi6sR4G@xP<I!qK0??J(;k%n8f-77K=w~M>!?1fN^Md6j'
    'yDO;ZZOAgB@-l)zvQyyNyXXcDkZ&p){_%7DLt;=Tk#Jubo-fI`6&fi*)9<B3fjZa&4!l>+u_TIcWmm<rhhB2vNC|ud&2^oZx'
    'axiEgt;1n-X#bb%J`BycVihFM4SNy>Ls2U4!JG`g$E&!c00Shlfzw}7ensHUGDbZvTna)!zFbHe3{RV;<ret=i1INuG6`X<a'
    'GjvtfyD;W*f5H!K9Z#Q_LiXS=jiXhKm6u4o8Hgw|GnO>v6AXK+mP|NydHr0czJm(w-=vwF2nVwol7@^o7cx^`;MX_wj}B>+9'
    '7u+xop^x8m8A#6{pd)WzvI;stYK&nfCNKWxFI%1J}<XGtV@GYv}($K{_xEggJWjED3!jTRlOwr<CQwJu<@(*aXP5qO1XY-yK'
    '@qp->HUnKLf%+ybi$q{=pUd$hXr?2_C~=)OO|tPkp9@QDL16KV(%F4#qX%iR8+zbi1VP1}cywylB7XuMh_rK7F}pWp12y;8}'
    'jfY2>4{yq2k6r-j4G`^dD<ypfGUGwsre5w?q;kk$}`tLuzODLA~?Zi&2=qQ);s4deX?xr5Fx4UZB;=`P7Z<ZgDW^@X$I>_b;'
    '?oHP}t8(2phnFMJwAjOE4|o(-`f#&d%;R0YoR;6o+cCVL7(6Yv;49h@*h)dwG(*Zz*(mawT%HADqG30;@O+>RCY2Pi=AHyB#'
    'NVlK({00fUG9vvs-oA$+kc5~pYwn8$AMSy8kur06FwdE_j2L=ZJDpns`+|4o35wd$A}($h!)WGoq&3JY4|`;{hTT(p<Dr&D&'
    '<iYuk0zkumb_c)nL|yfmuTMK$Ic{2GxrWx$hKS07L!Fl<eYb*L2%!zFQFwov$lmzuBXRpS|%{sf_<~Q;pV-3SekgY$LBrpyC'
    'nj%5RS2=I;=Xclo@Wot5+DVx1js#ZXO?_+EWRrQeyAuvky3vO9Yl*XqjJ5ZeCx?0_AY!S}+_zS4Zu=qr(~MLV}o@|=WUW1$m'
    'AW?}n7hc|IX-Q_6TPElqmP&$J{8F+q=HSl%4Q2}(`p#~0tI{<R;Z{bUCI7M(>sAyp2AZfP>si5ePPhGMKMA@a3b*(AmRg$_d'
    'Bo!rzVNFFzs_j(Q-vVQF+dL$S3~QgVw!2C*S~iEWSfP$LJdw_0PvFTi-b2ds)zV0!Awz}?88T$ZkRd~c3>h+H$dDmJh77%Wa'
    '>HAB8L8X(ZkK7z#A+d{ac;<vAwz}?88T$ZkRd~c3>h+H$dDmJhK{6#^+$4Hd(-R8nq7~}OW{*Cw3dz`Lxv0)GGxe*Awz}?88'
    'T$ZkRd~c3>i9(*z?{2)W^S2-o%h0Lxv0)GGxe*Awz}?88T$ZkRd~c3>`_&dk1ir&MKvYDGV7hWXO;qLxv0)GGxe*Awz}?88T'
    '$Z&`}gV?;Q}m@jX?UkNKF7`IwLSn2-6GkNKF7`IwLSn2-6GkNKF7`IyhKANjm@fD`0{rE+G53>h+H$dDmJh71`pWXO;qLxv0'
    ')GGypT`l5G0vsz5OY-PxhAwz}?88T$ZkRd~c3>h+H$dDmJhK{7Z^+)KOKg_)NVRm6NmGqV~Z}G-=`}|^I{qe8=^RH~ZzCC-F'
    '&&%0aIbSZ;+1dR(UFWOizwhSvx2xs-{NFeE@?Zb=Ust0^6kYtbz0|`6)BTN)d&|%Fw&vG^GROy(y3VZ2&fs1q<wM}`mAoD|>'
    'N-51T~De@vEUaKe}7Z;O4*s*-Z<SizQ^xxI=pnl+d^JX=pNB5iS9ARu0NcVvhLT+^&R}Y4Rq9iEPpuT@zdwuf1cZ-om*PPS|'
    'z2UlJNJh&GVsL|6AX$XqxkStZ%&Y24BmA<)m(hQpN98?!TG69oy<^lc&zPo;tC0?ZkCjo!7ozZ7wgywYnbJ>Y7{E9ZXyJHph'
    '2-y=YidYA$9u_l8#B7B+8un`yrZT)AOxh=0eGa<f9YgOVq#mb&k-rjKh1e0Q;Bp5HJr$pR7ff`pDallks>d~@UU8Wo>6Q*T&'
    'vA@d*~m#hLMevemvM`>OvS2o;Hg%s(Ai6NG=Z!0(K;Wcg*mRVt3c)sQu<7%R=(u|hP;U4R$gl%{t9e?=}yX4D7Imasg_hEj&'
    '{=h5~D~|k&^J<#J_v-V@Sv+DQeo<ua(@qEm*uIy}=zfY-pM7B18@#-kSH8c|tA%v7?^7pwo}9e_qhvA}88T$ZkRd~c3>h+H$'
    'dDmJh71`pWXO;qLxv0)GGxe*Awz}?88T$ZkRd~c3>h+H$dDmJh71`pWXO;qLxv0)GGxe*Awz}?88T$ZkRd~c3>h+H$dDmJh7'
    '1`pWXRCphTQPhy>WV$N_y61v@LI{nKgA+3)Z*(aKqK_hr7W3!+QpQn&v5623Ny|=~%NQw51+yWs`20<J*A<yIjPD)Dx||up5'
    'X$!93q#n)L#2SgT}G$tK(eLTM(3J=rWe_*<hy+L4X_3R(uQ()E0OfA*VoxLxpjyytTEmi@SP!D6*o>}B7_BYLH*8}^Q2UA&-'
    'Xk`ExQ;h`y>lx-)O^2P=C{0-O=?3da+i7To57IS&Vy|`dHv>1NJw91q&I$SSo=8g)ML|_@#;hqBP71aH@!-VWeQ5;}f-{CIX'
    'C_$|6J3%te@o&v_x=~tol!$5)pFpHr?y4+E<c3uci)x%PPudD%6yW;68<pId<lN&r@UYr1vF-Fe&GTQtxnX#Kb3YF1wK8w_N'
    'anTJ)dA-HG|Q8AYR95@P=gx0r{jVP-;p}C@c-alUNMJlm|ko+_==H=bGYVizvjuPRMn^m#IPe1@OU!OQmBf%;Rb&{#J}Lp89'
    'k>7+(E^fLCKnNE}Ozul_FWHcmtIzCK*e{;NP&Tk|9jMBo9R7a8dMvL{-eg!dFoPMPFhp`HTGf?%gk7-v8MgVBU5_|7^9po8n'
    '2?cARr}mT_2YCPpO#Tc~PiNx>_qx1Q3e!<!LU7}sksmImu+T<7+Cu<RSKI1mEVwU#udMkZjS#D6_%_hJ3+w_m`xn>WRtGcul'
    'z>2J=ugHdou>3*E#NtqYSS;-EoWS0rQ%i5oZ4w$r&dIXk?OXiGnXxc3B2+D>Q;BO%t!Ull83GhPYTTFzFf}RfCXbVO>#Jm<y'
    'z@}9QVZj&#VUseK(ES`Zg*W{TAgm>w$mVX;1><C3UW+>ncw|sYM*+`dTI#3^jIxmppm;U3A2V+@UCzq+-C0_$?&oLeYPr5!m'
    'HQc3V|))P;np-cf4EF`@7W(_Q9SCuXII@V-noz8S$OC7HxAEkyq2lK+~ASrq`X;%Yk~KxI+In9_czeA_}gq0U-aM0$BdrayZ'
    '3fwS2xZU&zafj#lVk8lkl<`J}^LxD-sa+dALr?WV@p0e((i9jS=J6-6uTmV40WJ;zWWo$!1>k#ve_H5f{u|EGAy8eHVaKOZ+'
    '^1!v%W-O}Us@c7)04XOp{ANxZpCpe?Qy3EY#PX$;fEE^j)q^`{uxml!Lw=!U&0Xi>Wusw(TWGx@yOS0u3g#fRtb9PR5#FQu`'
    '+os{#p;rrCvX49nmAL(RSy5!}|we6WF*TIKp?bTp^ZT`FGC!Zbtp!Jk)KQl`I_us$zLQkqBqAjckoCkm~51wWd0-%x4S=h{h'
    'V0*qLlOg6f%i!xmz$5soX{|iD3537p%@7tahLsxPd$3kwknt)yq$F(efeC!UpRU_`iLk>Ry4NU&@_^FFa^5Vuu(@6M%}@(u;'
    'h@SePF%O)4aa!<J)R7mzzr?#jrEI4!YGIP(}j+T@3yASVQczW$iv@XoZLT3K*nJ7s0V9UG7pwoL>6;6yq6KY`e*~+CxbT+t2'
    '`+P0`ey8DGF2(ysTIaFA8fss{%2u6yT=RVJ#hhuN9rm-_7st<})KH`xfJ6krDmI-|6wcjosnl&hAVh!m~X#=gZmuvt&w>8wL'
    '3Q!d)~xnN&cc8woTl;l{Bh1==hemB4k=03$9h0#|mqW<BPF6p(eK7-<@tY|<VVgGwgqNi-mvPiJR$^dGF_>h5eYUmwP&D?F{'
    'ZydIY_3D@d+T;Fv3qn)fTnA$5JW)-eU!l%rAa8xgHICoz(3R(JgfXDD`C$s1O#fv|ct5qL14n?=sCCmGKw|ryhfk_F*TYx!R'
    'CQR!dq``Vn*MnQ>%(9y#ZZ50Ln!O!htYb%A`w!Ek2PW9ws?qr;$+>nuNX}^Yns6PMtN-yi983mZeztp7K0ZHkxlbLba7JLJV'
    'FRS(ux3%yK8C8It@5H;CSc!+^|)JBQlwo;vl6U}@8fq-M>aeUym3xPA_igs(U8Do;UOGH-)p!d@tkNQ9b7Mb65}2mN{EoOnO'
    'jf*FJlzZ(EbM3!4aKk-pnBOz<CbFn!q`2h8raci-Lj&MCzFsT@B;G1U6*q#hJRW>sFkS4=eST?bG1)W~p#ZS+u;hc%&)67|l'
    'OJd=5|Xq$~@~>jBSbRgf0vdX|H28l}O0WEsRDrvMt*x?m!*Tb9+bCM49xE?mC>E9pRtfP!YQ0zg3e;8t7_c*7nOWeG%8a4&?'
    'l;Z@*GG)s8d#(xt@*TOAXIJmzpozUhLSXM`1=d9!cs7$9@Jij9Aqui+boMp+H=J&VLb($T}{7@-t<&{n9jV$RLcY0?6jW4fT'
    'R^Fsl+>ol;_YR+q;1|XN!Z+-v#RGPMH~ei4oK<3MhnD0ewyq%iZ+Qt8DsLS5_~!<?<4#>q-hD9Dd7%6E{&HNV*KwJ4Cht<9I'
    '%q!!EDtT3cHzN-O|lB?(p3Wb)ni+($C(te$Ex9$IRGO9-m948j6z=`asYS==7u%%hFbs?fEBQ+UTkSwPhI)D=XD0qTfBU_Jv'
    'c78Gj!lEI1JBH-lS4^6Qson^l*{F+b*D?Q;W7UxHBmzyvKyfrD#D-v)hV+)1XHMAW4UbMgH#5=0g7N>~6YT%+JyX0LA5cKX0'
    '#R$<~@)L(f62rq$>{IdOB8Ixfc<OfJ3nd=CAVHrD16L*w<Pfs?=HVo2W|tK7blc<B^I#&WdZNo)U*FM3qQ#h&RM5*+6R!FfF'
    'Y_i|Z6kUosDxnIcY+`fU}q|4&`<Jw?+!w>pg%#tqYbNIx)_p=;&97d7!J4KxX%{m|TdFYJv)Qi?F5_~&;e?u-&GU`Hjur5}^'
    'HMv>0qu3iQ;d14l-U9?=a-D791YkU?MbwEO0Bbfp9|SiY2(2i396twQWq}%A58jISxv7Nfb^T$DUwGemb^?Xb!<+^ZzH9n6J'
    'Y>)IJ1p*Sr`vMt@qItP%XqJI^<=D3`#oIajeB@c4c2na08%cSXv-F@L-hB_9)bgRd1cov?_aYg^Nin?8<Gdiu{*ms-`sek+n'
    'dD`PvMiy?0Awb0Q9U&fpxh0&BmIv%5%QFee?IAr+jgFWj(Qh`(*i~K&I8Ooi;~D0M5A3o<QMTl)&7(-9QB(6NpU1Pv3G8!$L'
    'swyQ~S4p#z-W1aNH`X?wR1P%$py?jFM4loPatovl?Bk|nXZ7?sKcp08LVE8l|4+6_Eakh`k%uz{uNz_N5y6&G-wDG_8VMc)Y'
    'o1F(XSx{D{fgrAo1em#BZ1oEG&>&p}9`j3<QZiw{1MvFhW2d?YD`D!(6Ol#1h)62+y4`fRl$i;#6=saJKmqTEmpLz2+koZY!'
    '{f+WJ*Efl6=m*o^$Z8$XKqs|NU_M7~DUUVqIBdcUsK0=x5W+KwpmO7iS0QWxJcwp!!Cp`TRIT98@g#!HfcGL;7amN*nqo_Fr'
    'NcR|v>g$3nTzL;J<@|x=}E@nk*Lb=N{2at3&-2-)BS4hP?CaA9#a<{6zmkd76<?85H_mVz?PO!K-pvaRIZkbvkzA3tjw1$m?'
    ')T?-jaf>J1>nCNco_|`9>y_VhYppr%6gTWXO;qLxv0)GGxe*Awz}?88T$ZkRd~c3>h+H$dDmJh71`pWXO;qLxv0)I)a8rl{-'
    'F8+25D%`D+^;3HDP98~3%(-Mc6!E^VY9Bs>{*0;+!XCb>+Q!yVRTBF>cPH_9Do>gdJA!ci{%)+`*Uvpn!7g`#5cgl!~|9+!C'
    '8T8gli`JvLrux3frC_z0<(jKFN7g5wq^Gr6>BSKod;yDw{3PiMF-Y5@Tj7yKTtR@BbB!17@j$*vYGT!uiyosKaHdgs|K0CY3'
    'Z|Ag#XSdV4bv`Z6ZdSAUSz2*4JQvisB=yRTO18H*Rdf_9$8X0OW>!(v?<Aq71QUEWrOK7nEa`zmc6}R|SU*T`$DdbYYDxeO^'
    'udw1ukQcn#v6SQi`%!8I9z~>Z&NS6pC-NI8nWR2e|7x(8>t+s#93k7WBnlwdozXfwW-%v$24?#TG4#??fhaTu=uIn&XQ*MM#'
    'lCJ>pG*nkwwK-@!Pnh5~AQ@FjNVnwX1oK@raepnw5>;?@EZiDB@g~>bk$C{u#51N_C$6Ok=pcN#gf2tSuAKLpw*eEo<6e^to'
    'g28>Vk(uc*KISNiPA5ATM(krkgE$+jo0_h`F<)=c<Nn?qZP1vO^Ol*bzCBr0`C{Wz!zqYYKuQv$zB;!IX!sL`nA)R$aSb-F5'
    'Wy#+3>WfdN7tdI=5tinA6+sX#t^M*F7WRE*xH}J+<dC?YXmsD{bxKSe;UUK2rQj`@>BCG9GDzZXRgKJ$t#mmj(dXEb0mD3vT'
    '>SpeLO-15&HJaKp1yf=E&#X<Po~iA-|DhGz7uJ^P^gVd7-r3i`)43O`_2oxC-8`9R^g=!Dqe}m0vRU^($>gI-{x^S{I>4uVv'
    'Azrs>xh$D3RNjLw4rf(flC&n-(z0XQLqru);5VbYbGVMH$c3~xd#9*1{JPzm@}$)6ITG%V0ZjpkF;_XfId6e{WI{$B8>~)40'
    '7dBYvNK%2hW2QfMsf^(<c{^ql7BCi~9>^D|bj1p@W~b)YRJ~>~b&caXqwQNs1RN1@*L>FVi1hzW$x%=le%!YS2v$x~V}oHRw'
    'OB2K@y!bkb97cu6PIFc((4fpZ{c8LP;&P!G-!Cc^Kj1iz;ihK*nIYMcdbmPx&!(?P7j8x{C&Et?^%CmqN%s_^qKEks}4u5&2'
    'vv+4bMewW`D&uopb2hmk@9z=Ejzu#wDo(4tsJoZpKLhBc|BeVkD|H>(0Mg1eXdEz=7_kK4e!{BYpw1h(MOx~&1F$$0B;<;~a'
    'PkXi#+-`s#;Cb#0;T|u*fql5&)I4rjD^C&EgG0gnO}`@>*i|=lWJ5=m6}1A03*0j28g@`)xm}X5;o)-{#L&ifH`LEiR&pD_{'
    'ioLzxW28bVV8gyb=eKvl;&yiB&KL8ByqTrRcPZG8>yvDop~WyTavDQQbEm6zw8zFNGRS<-%hOb!d|QE$qFyL`PSB*M|e`~Nf'
    '_;rfGr30jWaG^p2b%|T9{Dh>hz62JP+ex`KKt^y+4{<g%Ka^i4uMaARH5k<L+w1>PL~dF9FHsB|Y(I3Mcg^7Mr$1zg{%V<2i'
    'L20jtzt4jV+Qi&<hebX1uhLn-@P3e-a(H*}gF*FNw+l)4DFJfYUe(vitQ1>a+Opo4_EVWnF-lZR0sM7QX{IFt~nin?tDZq(r'
    '(gCXeGQZR?Rvx4g^hh}uRz*sRp=mLu(R#K0uJ*<2R7Cv6j|BYGi^e(K1b_B~6&{jp4dBYwxv;mIT!glup!RZ9AEumi~#%0@d'
    'Sn~ob*QJy4+M}5?13MLT*rNrvvJSlP*RtGQzQ~tn^Xhh8pJl82{k=AS+q-jfC`$R*3ElUMSKiP#+J5Eer61i7yxoqvb~5OpN'
    'tx0n<ptc`<@kMC*k#(`<aXxd7USg|Uf7eu2ii=H02hX~OnhR>8jPONIc2J%ezSCN#1LS6TyiZbZUWO!?Tp7@$i;@td*Jz7<@'
    'xxRHfQ~YCkLbbxe^qY$*O=LN;S%*&I-VTs%_yc{F?gRVhlNV03%%1qa&oaD53B1`zq=JZj^YYLq|#x^q^SN9syXcj^qCR@#^'
    '&XjSb8HIF^63s;52HtWh4Tl{<zbx7ezL;*@k=9`O~xaC;_S8^f$y#orWgC`WMo2Dz#xg%X1Tf5-P{fZaY6FzY};zXpE4Tdlr'
    'D)j!#!cUO>TpsLM*Q}`AyJ@GV~=;dN9obis!l5ibf#}<ZKPp>DvXK?5ZofU_L`w<eeIcBr=a&t>(^S!hjCso%zytiRP?7&<`'
    'C*=|J?X<18se^q}W^^JSt9G825_CWovG=eGoU!H20_^U?`;#@iMBt0a;od=r3@;IC-|>6g!#$dDj(c~QLz}XbT#EjdyI@Z-%'
    'IORtB_<_LCIu6+&8JZW!%1{>0r)-wR3Bxsil4+lZtv#ld`1DJv%EU1sLA@->izugEPuFv`Bb4|+6I4n+0BK$*`+rDR94?`y3'
    'l?`p|-Ic%%Umw?l0w*g4I`vT*paoO^G+EDob@?3#dI!z&CP6RvWy&dKSEPp9QZMM^E`g$8E)tOaSmN#tx&zpkkX*PeYNM7t='
    ')Df<@o>BW~a1l(8ZgqB@6Q01k_gGFaYlw|K*v^reiIZ*mAID}?6<9fIwLY!0yHfLIfMpX^NLBZK_4bv&sd;ZVc?JuXH46ga!'
    'oq_jC5Dd$iNWs*u}12Ao|Yz>sR%@TknvFJeO)R0D-j)H>!P}0dnxJM?N#ldJK`5FLM4y!nfN?C9^&zRb4YKqB}8Kf^)Ug*$S'
    '-*^ofuizBBvI|4jl|UQ-a$Cx<gA)x&CZjfNUY5k=>b1$@=4-Mj=#(*%#rm(x;+{z#0C~guyFuP-lgg`uQfc$ucKLrk0z{yNL'
    'S6YZ{`Sp3;)Zvs8r|Z%g^#g+yj}o6rp{=&`;MQ#3ty7veQ)Blz_5n(EC`UXhU9Xwp|mFs5J+d=O0ufWER)W#*B-p#Dov4pMb'
    '}d{t6;dE(vnihH^oDT7Hi}|c?PH~$WxFy?FR7b6`d6>q{9TIRY~ZFvOVF9EGVaQ$LaiYIwr}ZU4;PvBF5*0aM(uBKxNM0oV_'
    'T|_h+kRS^pv-K8dh?n$gSlvf1rjOyWtVn$PxJP%`YrqhYxRHld#n=lemX{Sjn74yn8_wG$tq6oA#F4tva1Mc|VE&+PVS<tDD'
    '^czfOybQJS8Ait!6Ptw3&(SwRRWO~9HU=u))VzIIpBqSmSO<1=zdAfj!qKrcLSYo0XR*E`Gs|0=${3@<fn|XBd0i8n*|3?%s'
    'r4WZ^R?>Mhw2{UH9YZ~|AS~UNSbq5w5>&s)f(5v5c^TQT1)OwfKGVbekYIc-qTDy{f1HTyo#aV9FX<4o((!lXfHOS-ei~J@;'
    'Q)-)A&-nI6DX1lfr3{w>~Km&)fBNEw+A#SI$n>C)kvZqY{uqr;NYhV%TtT{io~U#pVE%(pZWg|AMEPK`d}|C<*836Na#4fEN'
    '42}DuQf)Y22YW86XyAuUCGL3r<0aj;baQ6S<MiB*SW0GLf)tlLAn!E4ADNbh4xv9y|<|dw!Sl8I=w@$^+!{$Q7h*Z-R0Qi#a'
    '5kaIr`<t8g0#f|ha%m#@nlzpF4FCgPkY{#I4e4#e<9*!J)%VOxAteNKeCjQK6ymlERSbx6wF{#t_IOUnD<>(I?OSEqBX9)1$'
    'M1hjM_r_GO|43osSV4-@-9X85kwo2#_*g;Ow6WNS1h?f&kbb}6`)qtZ^%;8ORkc{DJ74Wz?o!R_aJgTqc2cJ+jpKeOMFeGEY'
    'zTJNPv`j_~E*DfuIs;3LaxBjloZnS$T(D|X0MBWqhaKR(j3t~5&W5>z42G#g6|2gH0i&bXDmscS+HgAS_Mqc+dZV>FkmzA~K'
    'V9ed@ACQV7aaLX3DxUU9`kwBBoCQ1=g3t2L**;~{aCg#`5+}nyJZE>q>}+$x6)GII2){hoy{+7+L%2D25M_aKf8jDS1#_RUJ'
    '3SM2PC|BF5!<?m3A9HNP7SM&2@YaN!&ogSdUA4;%ZdSF{co052>{dX^H(?bfMj9$nsMGI-G^Uu3YA7aGTbH_t0j|6q?w7J6Y'
    'j(2erd-Z~U}D8izNqo((J$9e+-H2Xus%E;X#$28)`r1lCj+kkhEknxc!PD+9`ereu!9haU=kLm5Rbm@OH@@*T9I_zvx7%;@+'
    '>=n4tl5W<qjq%$f-{v{p3zB>T8Jxg0@=&h!NA541_4Ay-H>sj=q_HEkj3tUzosVjccfsy+)Mfp=Sg*i6Tl<b(29aFON(@S=a'
    '(MhMRRG=yaEi1nhxapQRtY+=e@rxe!B+ze}F_#zIBa5+sWy8Pl{gjTjfk%B~08g5%gjKPm<HMg*K+3~kTEFwflKwo?^<CWr_'
    'Kn-%)*p*oAK!znv#DAL>rvi(<Ms+~j^19`-xuXW|CgwWx3eT}W)wDhyBoXjm5uM6+q1X)R(a84=4HUeu<=9=-nF-z`$5JzDg'
    '1>?>WwlgCE|KgN&zUEPyrw9Q7!;A0g0Q`VNKZM<U#{>vIfcmg3Fyzh4*U(v=v`5N_exm<2UMXg1$q!pp;@m&>6e}xD5#GvMr'
    '-zHitgriaUVFx^MAH0&dSLscCCwOfbEmn)kL@l*Y4@&|=N_snYluW;k2SU+{`+1$doS@dFgl8gkd3Hv2QG%b$<!)L|q{RMPH'
    '_MOra+FzMW;5E+5F2NGrozI{WDfewPTV;e4g6mU3*I{fgxwm;TW?f85VPRigzn^#efyI?9Yu9z+>YG^<V3k#RgeqNg#>@Hw6'
    '%L4wGjc0e62w}yBlpDL1nirU}O^n8?xKQrF<CQxs8Ez@zAC|R87EftOl`nOh^sg7&Hoq(x6$};=LeP^9!}u0mYQv)hB~FJ;;'
    '89lSunF3ZY{Sid2G8cx=O*!L7!M}YM68M{1#g1lp_j>r7hWIJ;Oje0-}Ax!EEYd@>-+1z$-&v2lviieYy+rGZg~<{QmBgZ4}'
    'r!y;0-8E;wSK?W?NM;JD?U)iErb&90;!?b!0PVoU3*(y`+eL13o_3@I&g<R-%Nm9T(s|-6o?@o2Y~;zsHns1wI~HvWasp;)0'
    '2^7bHM(-q6}L0D&_0qMGs|S)y_p+kReMuGVMOYL>qY<4&QK_ilNUZ1{_B<>zM;_-e|>uj1?dvpR%pp6+<OJmZt{J~gY!;7L%'
    'Pg#zDE<(&`DVWPq3-9VJk!O)wehXsQtAzMAm9q_FiYw9vdjd0rTmYUk6!8SSaV9Xvo+oc36nW#c(cqx!EB|>VIRshU&6af%1'
    'Dgwv_6N|2-LM^w1$5hb09S*sGcU3E@w{9flaF##ieLYXt@B?QLw`HDA*YmUadb)Ut`9F^G%BC>Oy?V?3N4<?VH(p6$9VqeG0'
    '&ASJtD}|p5pd+C5x(rLh#ygUbqt^g-+;q^QU}Lk`-4lh9y8tUbzU4-u65v*oVa<cY^cbVI{r~}4~T+0%XS4Xl&Tw2JAp<~!7'
    'j`Z^_i0G7S^DG7*ci97Jfv*T?V~WQqga>O~Jo9&^#8no?0kKXOgx3r7D6*fISI8HNPeSQ!O-00nJ8uZrBM#40r^1rDYw!Jkp'
    'LOqgpeM!uBI-H2b7^?5EXSJ*>}GkHRtQmlE!8Z<bg-uPiR1p&)m5`kkQ3J$^VR7P{}v8Vox>qe;jMLe!9}JiBH`H3|9JI-k~'
    '~hUJEL>#%L$`CXPoHPfR~i7X2|I3R*r>rn4a-^SlyP_WeSuqpkb4V3{vQM(avdMT-_D}e`oI4y&UV4Bv+sYZZ{11%dWRqMln'
    'pf)_LQSBzzu!d97@W$^_Yi21}uT2L@sI+ZTNZsE;;)(zujuIR98nOql=lY=d*d*m(i;u7C=my4LN8<a(U}WY;%gplyK55LFs'
    '-)mqxFdMP_}7WG6oV4XxuF~(R#BS~FelI!1f#2}5CYQgNkKKxK!KEHp^HXR>3lWLSTg_v%U>)kx8*dY=>PKlw9H}1VZ*-x^L'
    '=`k7k0~I05IRt1^l@)vwv(SDlu*~0T}xHZko`3qPk6&oDkWUe|t-~;`~9mR=szRvQ*SIm)fV)(`5FkiO^%MF~6{%pu|gxi|_'
    'RgpY_Eq7waeY%I%0470;)vvW7tP<2_qdl{N00e?xbz`lAwnV3g^FO#s8$HAX7eDmk}juC?V?-OYy{+()-@dGUpw7%MUz7r=j'
    '3Kz%AI-=X9_*6<u+x|IR~n$VttPpR@f4rH$=;V+?h@xoR*BV3nJD1!^yeDXW83b!pnei17cy?}a-Ho%~8*V-Nd8c*|RqpE=0'
    'ws2INekFSh0?u$Pm6HYDaI19M1W+oxi8U;7#VEAq$qrn}XIOD}RznJpceyxAvxjBzMX2IakN%Ir{+8+5^8&ul)RhxTqG=Sg{'
    '$)fVkX`tLkmU4j`~b!&c5&6`68*xUPt<z<)Exkho!x1}a1}g@9)odWO}J5%8VHmIU!|)waGe)XIZ6-yip`t0gL>5_&%!rqTd'
    '~2sC>QtA1^ymw+jPH!JzJ=}SW%4^{3$9+!M&ZZP1X%WYm_V{V1#s8z*u#tESd@4CiZeM!-z1diaERrE#~-^#3ExZy{AU$$wI'
    '!P_V+)Fv!A4w98zU_hxkwA<4<!tZ7U0C#iE9m?r{w-y^83p0Qec1=J2EefokqjFaJr!8wPHU@VB%FxZ`m0tZB<Wf&ES50)BY'
    'GlTpsSSH;E4)$(1woR+^{MK9-7`89@qG}_nR*XS#}T{J(!XSqp6_X^kIZ^d=zGt8KJai+YuKDP4Wz%rk>`eK){0`SvhaQEd_'
    'HVX=770gY$ZT`3m*WZDM;?QYG{#LmJh9YX<1(EDij=CkOw%w&BMT<^wurSJR0+(tLse2s^kw<lhKE68wsLApmVK%Ec?HR#ag'
    '4aTg!YIVhEP8mZ#l1<UC_4xMO|^}VBt$*x91t(~fe*L0tGo4U072#48?94s3#9r@favKY4h0Lge*?jDeuUu7u)?$J!3N*AR5'
    'E!t`*i%(_}!;nx4$NQ&sO`S@<&J3z~Rs^D*$VdJ(!s+<L;<b?gUN=<N+X`)4oxY;dg!;Es$biQPmUm%MB9BP8;L_9EQN9j!%'
    'd7^~V{W)l=TE%M&WxpJ+OcM^$60HzsESKo9`1p*__>&H)->VmnO8M&f!!$No66=D3!(jte7sw)V;2yL?{GK6QmXD_7~1nsq)'
    'G!qLYV!ftgg+XA6&@g!c||Hl0x5q)$2UfPKLD9D!`{(g2n*6PaMllK3ySm?ueuLs#Yfns=cX5QCV-~|cpe@j;P_cvSpT3uB5'
    'L#BG#vWE?|SYhPDxPAk(0W&fyiIrJ1?8t^%OH)o4rJ=+n*t`T%E2)XA(iEhlw%CgvZ_P*vaiX>@2YXWxvV;#$dpA@YjPGj7<'
    'x(Z(d*QiViiFddAwYi}Nj)(2XlFVF?yV`wG@?fI9a)X3T;C!S_7(BDTa~X!YW@OC>?ZI!nEv7<O#fkqr|o;)P+*r)DosK?A3'
    '69gZrgidK`LrEOeTRj6DokMnQpxn@LyK3gaXFYenNH_r51Q`$z9^XgEj0K#l-?|1kZ*+?K6u!B2LeBBAb$=TeCrXnHUEpOOq'
    'UM4cM4OFhdmX9&X{C;klD45WB+|4)8kt&bH3x+uM1%enlKlB`w5r#2?J<uXlV}0)j*z&rSUZAUE>5yuWcq#gS9|ry7DU=6Tu'
    '}0XVB@;J0h;s4ReU!5aXkw&4~XXb?J5kR&YXKr9?;+{H;!C<-Rv#5Cz95Cp*F2He}U=Mw7ZHCcg&<=s48EtYxnr5E!H1tYnz'
    '<C`VrJD)Fas`5=++5Pq-U<$ugIG)Y&pK33jPxG|LbUM^;k`m0RFOX`_;E)b=U=2jyZcj|E;A@l5pGdpS6-(d`h!9E}EZgSqQ'
    'nv%zuwY&I<dlc}i;V_t?CwAH<I#>}xpU`t%>At=etZ$(EoP$+p#pN2*Pl4gJ%1pM`<C6!?~5)!o%^A%vi)6Q<-NOh$LFUVD_'
    '&1}GaTC8q@JFyBWzAPq4wbj$4>L%MR#ZY126BSHgR0FXWddG2thkIqmp@1!yMQf9nx{;B|IeRAYKL3Ji?`&O}|5({TLj25_T'
    's1Ef*8orR)auU6&mW?6u7)C?*e~t>_4h(B_&FykT?QbVCK;l6G0C#dAgX4jYP_<M&Vibdn3(P-pXYtYQXxIw+qBe#`D3^yu-'
    ')2tP3K;Q0tl%E4(<4z{ODIr!pLo;umUi|8;>h*o4#e-=t8pi^1eJ_(|zSt8+G@QhLY40Ua9LR%$NM>E6kByDSTz_4w7!><3!'
    'IAisJWCPlgY9fnk342NhAVJ8QS-~qnR<WRzzOACe1`<Z+YdNy*Q=L^(mrxb5rzogG*+mJBLjgmmievtdlMU|Y>BHUpY(2eOK'
    '(*bL(;UieyVokW7I+|n{I~ayAt;55sZ!|ji2T%#*B+av`ts-wY+d==|1C#y+$3eAsOlBVND=hUNd34R?*q$wQp-li$;A*GD$'
    '@xa<w~22wAW^+(z(73>jo}CR#-Z>--CCy<#hHh)q0A;3g}3>24dzG4YgE<h3vqaJ9svS6b#>mElU7sAre7C@RmF`iof`FKru'
    '#VXsasPNP@J<u%Uw#WD{r9z)V8isU<YioN~%7jO$5x(fxcmo8KJ{`F*f&q*M#My*1SX-*}Usa+>f<<2$qiy!{^Qmo8PAf}O9'
    'tQ4Q<Tr1fuG|02t-FS7jlqSV);ZSe=BJ+^1pm(j?kf@Em@TPngP>kw9>W(v3omc}Aj=YBOx0g2LUkL5q2r5MY<?VPd~7x2V;'
    'OLW4Ha{UdbUgQlRp-VO>YqLL<H-ye_6MH(U3T@fIKNLQgKI$s!8`QvOY%;(<ziAJn!OtWR2WycMI$;$It_xgCy@0^@)PJlZ8'
    '&ptwxMm*pDuX?1X0S;Vw&?>ZvTj?8C&)jgqHGAZE@3-W@v@*SSIcyY|K#cPSZVpw=|K`88P)j%>GB)Eho3J&&j$We#pvRyzx'
    'ZRc&Avf=78e3^HBKdU^ZS15R)0&<(czUlZ3#q=i!7I9SlWzk@M$xqhOljeSS9*(;7&5aM+~gQ+holwgUmp_$eqbDPCdAis3#'
    'o>Ob6`c9jv+Tsa9S{W@U#{H6V-yOC}W;bYAO(dS`8Rp+qWBlC`9>LOe$Mvo_V*D#5xKrxQ>yk(Mw>PkTA9@1|e0qKrr5L1;y'
    'bONZb=e+{TWXDAgvvSR4tbN`CFwEmdt|6zdtkpR^x)n~XiI9INN?=JeM8a?*7MsH7djH2br?^~>=M&Z+<oD?m^0PrInc)XC5'
    '`AN*2_#5f?8)~u29Qf>F2%p>sGt>4)nFTH-=g`rUTq}11H)7c3dXiHxj(PO+!Ps~W!vcqaP+69<2F{8@P0dFc6@_zZnNy8RJ'
    'PS_H41b4UIda21-&WeE#sL-3n2l>KCbEK#v7(L|kD2&Udd5fad7ozUYHxYM+qk~bx1aKEf@+k%@UD*TrF!W3#<BPTj>W+RKJ'
    '77=y|%@-7{j|J1{}eKpxPK-2FYZ13}0K!CT%E>Eg(HS=6+9-H}3X3JW&NpsC<()hsJr}F?ipLU+P*s+%E2>vw6D*k>6oKt7-'
    'XebyvOAy}(Yr86A9IUS79hj9a|C;!lSHFY0|-*)UDtfS8U5X&)TmE2!V5hA`}ZUH$gqw{qf08D+n*rm*QK8S3{<9Y)*Wvgh}'
    'x<4xOgi8|3}>QECGbkvL@q~s3ZUHJIjq9Zl!cnvo|TofXxgM(!`koqQW`*`Cyy}+f@G~lsRKD;8xUlr13E$$BlC&-w_rEF#u'
    'ou0-Tcr8s<vTC?xZ8;8gVI7scd0Lk9<$~t-_xW=1ZBlrP_eJ@sKeT<qfuR}sdo}X+`JJ3v`keLz^InipzZ}Xb4L6*6io29>R'
    'M^~29Vv>sZD^MG78T5~YLZJzchFg`^rGSJB&YHVSSZ{h!f0NX^nHWWozm8Q1u!~)-S>|-szV@xHi+8I9E^Xn09WF>;|BtZd!'
    '*^p{Ev{dV*zLLgEnxsACA5FG{(07;D>i~XnjvCEx?EE$rQ>>H`M=AHf1U4)F*eQ+stflQpjZJ$O`zZNqf>6RgC(TieW<?d8q'
    'P&dYbZN3<>ZXS*eO2l9q~&iXL{E8&XvUq;5<lsTwXaFk$F$%}Zd^os*{rnmfRt)QW^U4(YPkb=C@j6QjCKR1zf|uHvb*+~sE'
    'wkGuNpZn`;pSik%2C3&feb-O6b;(zdddw-_EZ$DIC_6_7UmmM9E8*tjPqnS6V72KU;D<Af+@JXX;(C#_|zmoQ5T}FL$X}d=F'
    'ZAAjCg)Q4+JxX^?8_0~ssDqo!=md%_cOpBW64iz>ji`&&q@oh&gZ+J}`xR9&HOwMR86*^BSZo3jcH6BaI?B+Y$Xi?R2U(RE!'
    '<fov=?Hi_mzqjuH=Gjv+>(xGe-f4cw1`KF$yo4ViWfC=Z2}5d!>H!Vw(oBVy;4tdwaY3>hW{gT1(gdGUXAYmr0aep@Ow1w6B'
    'Vc)8-0s@62kL$wMUx$F~fp_nXC3iTwu``x7nYL|Hn9ddTjfXMLKowDnXg2)Fg!Jw5fg@LL&gBk};(KYy&EPgJA(Y>b6@_U|L'
    'Qs-vm%(LMe63<~r7N*g7bu@;rXX@u?`~&hPPrkxixc*H++B77sPsW?kAQ3OtqX+J45RN*JAc2IG-ZAY@Ce<QTQNtE2@ZXye+'
    '7i)d#|{=fepW=3cq'
)


def adapter_correspondence_regression(run_checker, captures):
    def sha256_bytes(data: bytes) -> str:
        return hashlib.sha256(data).hexdigest()

    def make_sidecar(
        request: bytes,
        response: bytes,
        *,
        closed: bool = True,
        eof: bool = True,
        socket_error: int = 0,
        request_sha256: str | None = None,
        response_sha256: str | None = None,
    ) -> dict:
        return {
            "closed": closed,
            "eof": eof,
            "socket_error": socket_error,
            "request_sha256": sha256_bytes(request) if request_sha256 is None else request_sha256,
            "response_sha256": sha256_bytes(response) if response_sha256 is None else response_sha256,
        }

    def write_capture(directory: Path, name: str, request: bytes, response: bytes, sidecar: dict | None = None):
        req_path = directory / f"{name}.request.bin"
        resp_path = directory / f"{name}.response.bin"
        req_path.write_bytes(request)
        resp_path.write_bytes(response)
        if sidecar is not None:
            (directory / f"{name}.result.json").write_text(json.dumps(sidecar), encoding="utf-8")
        return req_path, resp_path

    def run_lean(checker: str, arguments: list[str]) -> subprocess.CompletedProcess:
        return run_checker(checker, *arguments, capture_output=True)

    def assert_lean_ok(checker: str, arguments: list[str], label: str) -> subprocess.CompletedProcess:
        result = run_lean(checker, arguments)
        if result.returncode != 0:
            raise AssertionError(
                f"[{label}] expected exit 0 from {checker}, got {result.returncode}\n"
                f"args: {arguments}\nstdout: {result.stdout}\nstderr: {result.stderr}"
            )
        return result

    def assert_lean_fail(checker: str, arguments: list[str], label: str, expected_fragment: str = "") -> subprocess.CompletedProcess:
        result = run_lean(checker, arguments)
        if result.returncode == 0:
            raise AssertionError(
                f"[{label}] expected non-zero exit from {checker}, got 0\n"
                f"args: {arguments}\nstdout: {result.stdout}\nstderr: {result.stderr}"
            )
        combined = f"{result.stdout}\n{result.stderr}"
        if expected_fragment and expected_fragment not in combined:
            raise AssertionError(
                f"[{label}] expected fragment {expected_fragment!r} in failure output, got:\n{combined}"
            )
        return result

    def collect_fixture_case(directory: Path, fixture_case: str):
        return [case for case in fixture_cases(str(directory), None, [fixture_case]) if case[0] == fixture_case]

    def reassemble_chunks(chunks: list[bytes]) -> bytes:
        out = bytearray()
        for chunk in chunks:
            out.extend(chunk)
        return bytes(out)

    def split_variants(payload: bytes) -> list[tuple[str, list[bytes]]]:
        length = len(payload)
        variants = [
            ("single-byte", [payload[idx : idx + 1] for idx in range(length)]),
            (
                "empty-interleaved",
                [b"", payload[:1], b"", payload[1 : length // 2], b"", payload[length // 2 :], b""],
            ),
            (
                "three-way",
                [
                    payload[: max(1, length // 3)],
                    payload[max(1, length // 3) : max(1, (2 * length) // 3)],
                    payload[max(1, (2 * length) // 3) :],
                ],
            ),
        ]
        crlf_idx = payload.find(b"\r\n\r\n")
        if crlf_idx >= 0:
            variants.append(
                (
                    "mid-header-terminator",
                    [payload[: crlf_idx + 1], payload[crlf_idx + 1 : crlf_idx + 3], payload[crlf_idx + 3 :]],
                )
            )
        return variants

    def test_sidecar_correspondence(tmp: Path):
        req_ok = b"GET /ok HTTP/1.1\r\nHost: example.test\r\nConnection: close\r\n\r\n"
        resp_ok = b"HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: 2\r\n\r\nok"
        req_host_bad = b"GET /bad HTTP/1.1\r\n\r\n"
        resp_host_400 = b"HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 3\r\n\r\nbad"
        req_malformed = b"POST /bad HTTP/1.1\r\nHost: example.test\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\na"

        # 1. Clean closed sidecar translates to "closed" and succeeds in VerifyHttpAndMcp -> Lean
        d_closed = tmp / "sidecar_closed"
        d_closed.mkdir()
        write_capture(
            d_closed,
            "http-response-fields",
            req_ok,
            resp_ok,
            make_sidecar(req_ok, resp_ok, closed=True, eof=True, socket_error=0),
        )
        cases = collect_fixture_case(d_closed, "http-response-fields")
        assert len(cases) == 1
        case_name, checker, arguments, _required = cases[0]
        assert case_name == "http-response-fields" and checker == "CheckHttpExchange"
        assert arguments[2] == "closed", f"Expected 'closed', got {arguments[2]!r}"
        assert_lean_ok(checker, [str(arg) for arg in arguments], "sidecar-clean-closed-exchange")

        # 2. Clean open sidecar translates to "open", accepted by CheckHttpRequest
        #    but rejected by CheckHttpExchange close check and CheckHttpNativeCapture
        d_open = tmp / "sidecar_open"
        d_open.mkdir()
        write_capture(
            d_open,
            "http-response-fields",
            req_ok,
            resp_ok,
            make_sidecar(req_ok, resp_ok, closed=False, eof=False, socket_error=0),
        )
        cases_open = collect_fixture_case(d_open, "http-response-fields")
        assert len(cases_open) == 1
        assert cases_open[0][2][2] == "open"
        open_req_p, open_resp_p = cases_open[0][2][0], cases_open[0][2][1]
        assert_lean_fail(
            "CheckHttpExchange",
            [str(open_req_p), str(open_resp_p), "open", "check-close", "check-close-signal", "200"],
            "sidecar-clean-open-exchange-close-rejected",
        )

        h_req_p, h_resp_p = write_capture(d_open, "host-open", req_host_bad, resp_host_400)
        assert_lean_ok(
            "CheckHttpRequest",
            [str(h_req_p), "host-rejection", "open", str(h_resp_p)],
            "sidecar-open-host-rejection-accepted",
        )

        m_req_p, m_resp_p = write_capture(d_open, "native-open", req_malformed, resp_host_400)
        assert_lean_fail(
            "CheckHttpNativeCapture",
            [str(m_req_p), "malformed-request-rejection", "open", str(m_resp_p)],
            "sidecar-open-native-rejected",
            "observed the connection open",
        )

        # 3. Corrupt sidecars rejected by py
        bad_sidecars = [
            ("bad-request-digest", make_sidecar(req_ok, resp_ok, request_sha256="0" * 64)),
            ("bad-response-digest", make_sidecar(req_ok, resp_ok, response_sha256="f" * 64)),
            ("eof-without-closed", make_sidecar(req_ok, resp_ok, closed=False, eof=True, socket_error=0)),
            ("eof-with-socket-error", make_sidecar(req_ok, resp_ok, closed=True, eof=True, socket_error=5)),
            ("closed-no-eof-zero-error", make_sidecar(req_ok, resp_ok, closed=True, eof=False, socket_error=0)),
            ("terminal-socket-error", make_sidecar(req_ok, resp_ok, closed=True, eof=False, socket_error=10054)),
        ]
        for label, sidecar in bad_sidecars:
            d_bad = tmp / f"sidecar_{label}"
            d_bad.mkdir()
            write_capture(d_bad, "http-response-fields", req_ok, resp_ok, sidecar)
            try:
                collect_fixture_case(d_bad, "http-response-fields")
            except VerificationError:
                pass
            else:
                raise AssertionError(f"[{label}] expected VerificationError")

        # 4. Missing sidecar file rejected
        d_missing = tmp / "sidecar_missing"
        d_missing.mkdir()
        write_capture(d_missing, "http-response-fields", req_ok, resp_ok, None)
        try:
            collect_fixture_case(d_missing, "http-response-fields")
        except VerificationError:
            pass
        else:
            raise AssertionError("[missing-sidecar] expected VerificationError")

        # 5. Terminal socket error translates to "unknown" in rejection_evidence;
        #    Lean entry points reject "unknown" and bogus tokens
        d_unk = tmp / "sidecar_unknown"
        d_unk.mkdir()
        write_capture(
            d_unk,
            "http-chunk-coding-parameter",
            req_malformed,
            resp_host_400,
            make_sidecar(req_malformed, resp_host_400, closed=True, eof=False, socket_error=10054),
        )
        try:
            collect_fixture_case(d_unk, "http-chunk-coding-parameter")
        except VerificationError as err:
            assert "observed unknown" in str(err), f"Unexpected error: {err}"
        else:
            raise AssertionError("[native-unknown-python-rejected] expected VerificationError")
        unk_req_p = d_unk / "http-chunk-coding-parameter.request.bin"
        unk_resp_p = d_unk / "http-chunk-coding-parameter.response.bin"
        assert_lean_fail(
            "CheckHttpNativeCapture",
            [str(unk_req_p), "malformed-request-rejection", "unknown", str(unk_resp_p)],
            "native-unknown-rejected",
            "unknown",
        )
        assert_lean_fail(
            "CheckHttpRequest",
            [str(h_req_p), "host-rejection", "unknown", str(h_resp_p)],
            "request-unknown-rejected",
            "unknown",
        )
        assert_lean_fail(
            "CheckHttpRequest",
            [str(h_req_p), "host-rejection", "bogus", str(h_resp_p)],
            "request-bogus-rejected",
        )
        assert_lean_fail(
            "CheckHttpNativeCapture",
            [str(m_req_p), "malformed-request-rejection", "bogus", str(m_resp_p)],
            "native-bogus-rejected",
        )
        print("PASS: sidecar_correspondence")

    def test_incomplete_capture_rejection(tmp: Path):
        work = tmp / "incomplete"
        work.mkdir()

        valid_req = b"GET /item HTTP/1.1\r\nHost: example.test\r\n\r\n"
        valid_resp = b"HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\ndone"
        bad_host_req = b"GET /item HTTP/1.1\r\n\r\n"
        malformed_req = b"POST /bad HTTP/1.1\r\nHost: example.test\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\na"

        # Incomplete requests
        inc_req_head = b"GET /item HTTP/1.1\r\nHost: example.test\r\n"
        inc_req_fixed = b"POST /item HTTP/1.1\r\nHost: example.test\r\nContent-Length: 10\r\n\r\nshort"
        inc_req_chunked = b"POST /item HTTP/1.1\r\nHost: example.test\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nab"

        for name, req_bytes in [
            ("inc-req-head", inc_req_head),
            ("inc-req-fixed", inc_req_fixed),
            ("inc-req-chunked", inc_req_chunked),
        ]:
            rp, sp = write_capture(work, name, req_bytes, valid_resp)
            assert_lean_fail("CheckHttpExchange", [str(rp), str(sp), "closed", "200"], f"{name}-exchange")

        inc_req_p = work / "inc_req_only.bin"
        inc_req_p.write_bytes(inc_req_head)
        assert_lean_fail("CheckHttpRequest", [str(inc_req_p)], "inc-req-head-check-http-request")

        # Incomplete responses
        inc_resp_head = b"HTTP/1.1 200 OK\r\nContent-Length: 4\r\n"
        inc_resp_fixed = b"HTTP/1.1 200 OK\r\nContent-Length: 8\r\n\r\nabc"
        inc_resp_chunked = b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\nab"
        close_delim_resp = b"HTTP/1.1 200 OK\r\n\r\nstreamed-until-eof"

        for name, resp_bytes in [
            ("inc-resp-head", inc_resp_head),
            ("inc-resp-fixed", inc_resp_fixed),
            ("inc-resp-chunked", inc_resp_chunked),
        ]:
            rp, sp = write_capture(work, name, valid_req, resp_bytes)
            assert_lean_fail("CheckHttpResponse", [str(sp), "200", "GET", "closed", "unspecified"], f"{name}-response")
            assert_lean_fail("CheckHttpExchange", [str(rp), str(sp), "closed", "200"], f"{name}-exchange")

            # Also check 400 rejection paths (CheckHttpRequest & CheckHttpNativeCapture)
            resp_400_inc = resp_bytes.replace(b"200 OK", b"400 Bad Request")
            hrp, hsp = write_capture(work, f"{name}-400", bad_host_req, resp_400_inc)
            assert_lean_fail("CheckHttpRequest", [str(hrp), "host-rejection", "closed", str(hsp)], f"{name}-host-rejection")
            mrp, msp = write_capture(work, f"{name}-native", malformed_req, resp_400_inc)
            assert_lean_fail("CheckHttpNativeCapture", [str(mrp), "malformed-request-rejection", "closed", str(msp)], f"{name}-native-capture")

        # Close-delimited response: rejected when open, accepted when cleanly closed
        cd_req_p, cd_resp_p = write_capture(work, "close-delim", valid_req, close_delim_resp)
        assert_lean_fail("CheckHttpResponse", [str(cd_resp_p), "200", "GET", "open", "unspecified"], "close-delim-open-rejected")
        assert_lean_ok("CheckHttpResponse", [str(cd_resp_p), "200", "GET", "closed", "unspecified"], "close-delim-closed-accepted")
        assert_lean_fail("CheckHttpExchange", [str(cd_req_p), str(cd_resp_p), "open", "200"], "close-delim-exchange-open-rejected")
        assert_lean_ok("CheckHttpExchange", [str(cd_req_p), str(cd_resp_p), "closed", "200"], "close-delim-exchange-closed-accepted")
        print("PASS: incomplete_capture_rejection")

    def test_chunk_split_and_event_fold_invariance(tmp: Path):
        work = tmp / "chunks"
        work.mkdir()

        # 1. Synthetic fixed, chunked, and pipelined payloads under arbitrary chunk splits
        pipe_req = (
            b"GET /a HTTP/1.1\r\nHost: example.test\r\n\r\n"
            b"POST /b HTTP/1.1\r\nHost: example.test\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
            b"2\r\nhi\r\n4\r\n!\r\n!\r\n0\r\n\r\n"
        )
        pipe_resp = (
            b"HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\na"
            b"HTTP/1.1 200 OK\r\nConnection: close\r\nTransfer-Encoding: chunked\r\n\r\n"
            b"4\r\npart\r\n2\r\n-2\r\n0\r\n\r\n"
        )

        req_splits = split_variants(pipe_req)
        resp_splits = split_variants(pipe_resp)
        for (variant_name, req_chunks), (resp_variant, resp_chunks) in zip(req_splits, resp_splits):
            reassembled_req = reassemble_chunks(req_chunks)
            reassembled_resp = reassemble_chunks(resp_chunks)
            assert sha256_bytes(reassembled_req) == sha256_bytes(pipe_req)
            assert sha256_bytes(reassembled_resp) == sha256_bytes(pipe_resp)
            rp, sp = write_capture(work, f"pipe-{variant_name}-{resp_variant}", reassembled_req, reassembled_resp)
            assert_lean_ok(
                "CheckHttpExchange",
                [str(rp), str(sp), "closed", "check-close", "check-close-signal", "200", "200"],
                f"chunk-split-pipeline-{variant_name}-{resp_variant}",
            )

        # 2. Real Win64 recorded captures reassembled through single-byte and mid-header splits
        real_cases = [
            ("http-response-fields", "closed", ["200"]),
            ("http-options", "closed", ["200"]),
            ("http-handler-close-control", "closed", ["200", "200"]),
        ]
        checked_real = 0
        for name, conn_end, statuses in real_cases:
            src_req = captures / f"{name}.request.bin"
            src_resp = captures / f"{name}.response.bin"
            if not src_req.is_file() or not src_resp.is_file():
                continue
            raw_req = src_req.read_bytes()
            raw_resp = src_resp.read_bytes()
            for variant_name, chunks in split_variants(raw_req):
                re_req = reassemble_chunks(chunks)
                re_resp = reassemble_chunks([raw_resp[idx : idx + 1] for idx in range(len(raw_resp))])
                assert re_req == raw_req and re_resp == raw_resp
                rp, sp = write_capture(work, f"real-{name}-{variant_name}", re_req, re_resp)
                assert_lean_ok(
                    "CheckHttpExchange",
                    [str(rp), str(sp), conn_end, *statuses],
                    f"real-capture-chunk-fold-{name}-{variant_name}",
                )
            checked_real += 1
        assert checked_real >= 2, f"Expected at least 2 real Win64 captures checked, got {checked_real}"

        # 3. Expect ordered phase-evidence event-fold correspondence
        expect_head = b"POST /upload HTTP/1.1\r\nHost: example.test\r\nExpect: 100-continue\r\nContent-Length: 5\r\n\r\n"
        expect_body = b"hello"
        expect_req = expect_head + expect_body
        expect_resp_head = b"HTTP/1.1 100 Continue\r\n\r\n"
        expect_req_re = reassemble_chunks([expect_head[:10], b"", expect_head[10:], expect_body[:2], expect_body[2:]])
        expect_resp_re = reassemble_chunks([expect_resp_head[:15], expect_resp_head[15:]])
        assert expect_req_re == expect_req and expect_resp_re == expect_resp_head

        er_p, es_p = write_capture(work, "expect-valid", expect_req_re, expect_resp_re)
        ev_valid = work / "expect-valid.evidence.txt"
        ev_valid.write_text(
            "\n".join(
                [
                    "expect-phase-v1",
                    f"request-sha256 {sha256_bytes(expect_req_re)}",
                    f"response-sha256 {sha256_bytes(expect_resp_re)}",
                    f"send request-head 0 {len(expect_head)}",
                    f"receive response-head 0 {len(expect_resp_head)}",
                    f"send request-content {len(expect_head)} {len(expect_body)}",
                ]
            )
            + "\n",
            encoding="utf-8",
        )
        assert_lean_ok("CheckHttpRequest", [str(er_p), "expect", str(es_p), str(ev_valid)], "expect-valid-ordered-events")

        # Empty event list rejected
        ev_empty = work / "expect-empty.evidence.txt"
        ev_empty.write_text(
            "\n".join(
                [
                    "expect-phase-v1",
                    f"request-sha256 {sha256_bytes(expect_req_re)}",
                    f"response-sha256 {sha256_bytes(expect_resp_re)}",
                ]
            )
            + "\n",
            encoding="utf-8",
        )
        assert_lean_fail("CheckHttpRequest", [str(er_p), "expect", str(es_p), str(ev_empty)], "expect-empty-events-rejected")

        # Non-initial response-head event rejected
        ev_bad_order = work / "expect-bad-order.evidence.txt"
        ev_bad_order.write_text(
            "\n".join(
                [
                    "expect-phase-v1",
                    f"request-sha256 {sha256_bytes(expect_req_re)}",
                    f"response-sha256 {sha256_bytes(expect_resp_re)}",
                    f"receive response-head 0 {len(expect_resp_head)}",
                    f"send request-head 0 {len(expect_head)}",
                ]
            )
            + "\n",
            encoding="utf-8",
        )
        assert_lean_fail("CheckHttpRequest", [str(er_p), "expect", str(es_p), str(ev_bad_order)], "expect-bad-order-rejected")
        print("PASS: chunk_split_and_event_fold_invariance")

    def test_protocol_switch_trailing_and_corrupt_inputs(tmp: Path):
        work = tmp / "adversarial"
        work.mkdir()

        ok_resp = b"HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\ndone"
        switch_resp = b"HTTP/1.1 101 Switching Protocols\r\nConnection: upgrade\r\nUpgrade: h2c\r\n\r\nRAW-FRAME"
        bad_host_req = b"GET / HTTP/1.1\r\n\r\n"
        resp_400 = b"HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 2\r\n\r\nno"
        malformed_req = b"POST /bad HTTP/1.1\r\nHost: example.test\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\na"

        # 1. CheckHttpResponse accepts 101 Switching Protocols with trailing raw frame octets
        sw_p = work / "switch.response.bin"
        sw_p.write_bytes(switch_resp)
        assert_lean_ok("CheckHttpResponse", [str(sw_p), "101", "GET", "open", "unspecified"], "response-101-protocol-switch-accepted")

        # 2. Trailing bytes rejected on non-switch responses across CheckHttpResponse, CheckHttpRequest, CheckHttpNativeCapture
        trail_ok_p = work / "trail_ok.response.bin"
        trail_ok_p.write_bytes(ok_resp + b"EXTRA")
        assert_lean_fail("CheckHttpResponse", [str(trail_ok_p), "200", "GET", "closed", "unspecified"], "response-trailing-bytes-rejected")

        hr_p, hs_p = write_capture(work, "trail-host-400", bad_host_req, resp_400 + b"EXTRA")
        assert_lean_fail("CheckHttpRequest", [str(hr_p), "host-rejection", "closed", str(hs_p)], "request-rejection-trailing-bytes-rejected")

        mr_p, ms_p = write_capture(work, "trail-native-400", malformed_req, resp_400 + b"EXTRA")
        assert_lean_fail("CheckHttpNativeCapture", [str(mr_p), "malformed-request-rejection", "closed", str(ms_p)], "native-capture-trailing-bytes-rejected")

        # 3. Wrong expected status rejected
        ok_p = work / "ok.response.bin"
        ok_p.write_bytes(ok_resp)
        assert_lean_fail("CheckHttpResponse", [str(ok_p), "201", "GET", "closed", "unspecified"], "response-wrong-status-rejected")

        # 4. Empty request / empty response captures rejected
        empty_req_p, empty_resp_p = write_capture(work, "empty-pair", b"", b"")
        assert_lean_fail("CheckHttpExchange", [str(empty_req_p), str(empty_resp_p), "closed", "200"], "exchange-empty-rejected")
        assert_lean_fail("CheckHttpResponse", [str(empty_resp_p), "200", "GET", "closed", "unspecified"], "response-empty-rejected")

        # 5. Exchange status mismatch, sequential reuse, and close-signal violation rejected
        req_close = b"GET / HTTP/1.1\r\nHost: example.test\r\nConnection: close\r\n\r\n"
        resp_no_close_signal = b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok"
        rc_p, rn_p = write_capture(work, "missing-close-signal", req_close, resp_no_close_signal)
        assert_lean_fail(
            "CheckHttpExchange",
            [str(rc_p), str(rn_p), "closed", "check-close", "check-close-signal", "200"],
            "exchange-missing-close-signal-rejected",
        )
        assert_lean_fail(
            "CheckHttpExchange",
            [str(rc_p), str(rn_p), "closed", "404"],
            "exchange-status-mismatch-rejected",
        )

        # 6. Sequential reuse accepts valid sequential two-request exchange and rejects missing EOF on close
        seq_req = (
            b"GET /one HTTP/1.1\r\nHost: example.test\r\n\r\n"
            b"GET /two HTTP/1.1\r\nHost: example.test\r\nConnection: close\r\n\r\n"
        )
        seq_resp = (
            b"HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\n1"
            b"HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: 1\r\n\r\n2"
        )
        sr_p, ss_p = write_capture(work, "seq-exchange", seq_req, seq_resp)
        assert_lean_ok(
            "CheckHttpExchange",
            [str(sr_p), str(ss_p), "closed", "sequential", "check-close", "check-close-signal", "200", "200"],
            "exchange-sequential-valid-accepted",
        )
        assert_lean_fail(
            "CheckHttpExchange",
            [str(sr_p), str(ss_p), "open", "sequential", "check-close", "check-close-signal", "200", "200"],
            "exchange-sequential-open-close-rejected",
        )
        print("PASS: protocol_switch_trailing_and_corrupt_inputs")

    with tempfile.TemporaryDirectory(prefix="adapter-correspondence-") as tempdir:
        tmp = Path(tempdir)
        test_sidecar_correspondence(tmp)
        test_incomplete_capture_rejection(tmp)
        test_chunk_split_and_event_fold_invariance(tmp)
        test_protocol_switch_trailing_and_corrupt_inputs(tmp)
    print("All adapter correspondence regression controls passed.")


def adapter_defect_repair_regression(run_checker, captures, compiled_output):
    def sha256_bytes(data):
        return hashlib.sha256(data).hexdigest()

    def sha256_file(path):
        return sha256_bytes(Path(path).read_bytes())

    def write_meta(directory, name, closed=True, eof=True, socket_error=0,
                   request_sha256=None, response_sha256=None):
        payload = {
            "closed": closed,
            "eof": eof,
            "socket_error": socket_error,
            "request_sha256": (
                sha256_file(directory / f"{name}.request.bin")
                if request_sha256 is None else request_sha256
            ),
            "response_sha256": (
                sha256_file(directory / f"{name}.response.bin")
                if response_sha256 is None else response_sha256
            ),
        }
        (directory / f"{name}.result.json").write_text(
            json.dumps(payload), encoding="utf-8"
        )
        return payload

    def rebind(directory, name):
        meta_path = directory / f"{name}.result.json"
        value = json.loads(meta_path.read_text(encoding="utf-8"))
        value["request_sha256"] = sha256_file(directory / f"{name}.request.bin")
        value["response_sha256"] = sha256_file(directory / f"{name}.response.bin")
        meta_path.write_text(json.dumps(value), encoding="utf-8")
        return value

    def run_lean_checker(checker, *arguments):
        proc = run_checker(checker, *arguments, capture_output=True)
        return proc.returncode, (proc.stdout + proc.stderr).strip()

    def run_replay(directory, selected_cases):
        transcript = []

        def collect_checker(checker, *arguments):
            rc, out = run_lean_checker(checker, *arguments)
            transcript.append(out + "\n")
            return rc

        printed = io.StringIO()
        try:
            with redirect_stdout(printed):
                replay_fixtures(
                    collect_checker,
                    SimpleNamespace(
                        http_fixture_capture_directory=str(directory),
                        mcp_fixture_capture_directory=None,
                        fixture_case=selected_cases,
                    ),
                )
        except VerificationError as error:
            return 1, printed.getvalue() + f"VerificationError: {error}\n" + "".join(transcript)
        return 0, printed.getvalue() + "".join(transcript)

    def expect_case(label, rc, output, expected_ok, diagnostic=None):
        actual_ok = rc == 0
        if actual_ok != expected_ok:
            raise SystemExit(
                f"{label}: expected ok={expected_ok}, got exit={rc}\n{output}"
            )
        if diagnostic and diagnostic not in output:
            raise SystemExit(
                f"{label}: missing expected diagnostic {diagnostic!r}\n{output}"
            )
        state = "accepted" if expected_ok else "rejected"
        print(f"[PASS] {label}: {state}")

    def check_adapter_compilation():
        for adapter in ("CheckHttpRequest", "CheckHttpNativeCapture"):
            if not (compiled_output / f"{adapter}.olean").is_file():
                raise SystemExit(f"Missing compiled Lean adapter: {adapter}")
        print("[PASS] lean-adapter-compile: CheckHttpRequest.lean and CheckHttpNativeCapture.lean compiled with --trust=0")

    def test_defect_01_handler_close(scratch_root):
        # Valid controls for all 3 present handler-close fixtures + synthetic interim-close
        root = scratch_root / "d01-valid"
        shutil.copytree(captures, root)
        rc, out = run_replay(
            root,
            ["http-handler-close-control", "http-handler-close", "http-handler-deferred-close"],
        )
        expect_case("D01-valid-controls", rc, out, True, "3 passed")

        # Synthetic http-handler-interim-close valid control and open rejection
        interim_req = (
            b"GET /interim-close HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\n\r\n"
            b"GET /followup HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nContent-Length: 0\r\n\r\n"
        )
        interim_resp = (
            b"HTTP/1.1 103 Early Hints\r\nConnection: close\r\n\r\n"
            b"HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nDate: Tue, 08 Dec 2026 01:53:46 GMT\r\n"
            b"Content-Length: 5\r\n\r\nfirst"
        )
        (root / "http-handler-interim-close.request.bin").write_bytes(interim_req)
        (root / "http-handler-interim-close.response.bin").write_bytes(interim_resp)
        write_meta(root, "http-handler-interim-close", closed=True, eof=True, socket_error=0)
        rc, out = run_replay(root, ["http-handler-interim-close"])
        expect_case("D01-valid-interim-close", rc, out, True, "1 passed")

        write_meta(root, "http-handler-interim-close", closed=False, eof=False, socket_error=0)
        rc, out = run_replay(root, ["http-handler-interim-close"])
        expect_case(
            "D01-invalid-interim-close-open", rc, out, False,
            "Server close with a pending request requires a closed connection",
        )

        # 1a: http-handler-close with closed=false, eof=false, socket_error=0 (valid hashes)
        write_meta(root, "http-handler-close", closed=False, eof=False, socket_error=0)
        rc, out = run_replay(root, ["http-handler-close"])
        expect_case(
            "D01-invalid-handler-close-open", rc, out, False,
            "Server close with a pending request requires a closed connection",
        )

        # 1b: http-handler-deferred-close with missing .result.json
        (root / "http-handler-deferred-close.result.json").unlink()
        rc, out = run_replay(root, ["http-handler-deferred-close"])
        expect_case(
            "D01-invalid-deferred-close-missing-meta", rc, out, False,
            "Missing observed connection-end metadata",
        )

        # 1c: http-handler-close with terminal socket_error=10054 and VALID hashes
        write_meta(root, "http-handler-close", closed=True, eof=False, socket_error=10054)
        rc, out = run_replay(root, ["http-handler-close"])
        expect_case(
            "D01-invalid-handler-close-socket-error-valid-hashes", rc, out, False,
            "Expected an open or closed connection.",
        )

        # 1d: http-handler-close-control with close-delimited 2nd response and closed=false (hash-rebound!)
        resp_ctrl = root / "http-handler-close-control.response.bin"
        raw_ctrl = resp_ctrl.read_bytes()
        mutated_ctrl = raw_ctrl.replace(b"content-length: 8\r\n", b"", 1)
        assert mutated_ctrl != raw_ctrl
        resp_ctrl.write_bytes(mutated_ctrl)
        write_meta(root, "http-handler-close-control", closed=False, eof=False, socket_error=0)
        rc, out = run_replay(root, ["http-handler-close-control"])
        expect_case(
            "D01-invalid-control-close-delimited-open-rebound", rc, out, False,
            "Close-delimited HTTP response requires a clean connection close.",
        )

    def test_defect_02_check_http_request_complete_body(scratch_root):
        fixture_targets = [
            "http-uri-query-raw-utf8",          # request-line-rejection
            "http-origin-empty-host",           # unresolved-authority-rejection
            "http-connect-empty-port",          # connect-target-rejection
            "http-secure-target-plaintext",     # secure-target-plaintext
            "http-unsupported-target-scheme",   # unsupported-target-scheme
        ]

        # Valid control across all 5 fixture targets
        root_valid = scratch_root / "d02-valid"
        shutil.copytree(captures, root_valid)
        rc, out = run_replay(root_valid, fixture_targets)
        expect_case("D02-valid-fixture-controls", rc, out, True, "5 passed")

        # 2a: Truncated fixed-length bodies WITH REBOUND SHA-256 so Lean checker actually runs!
        root_trunc = scratch_root / "d02-trunc"
        shutil.copytree(captures, root_trunc)
        for name in fixture_targets:
            resp_path = root_trunc / f"{name}.response.bin"
            head, body = resp_path.read_bytes().split(b"\r\n\r\n", 1)
            assert len(body) >= 88
            resp_path.write_bytes(head + b"\r\n\r\n" + body[:10])
            rebind(root_trunc, name)
            rc, out = run_replay(root_trunc, [name])
            expect_case(
                f"D02-truncated-fixed-rebound-{name}", rc, out, False,
                "Incomplete fixed-length HTTP response.",
            )

        # 2b: Smuggled trailing HTTP/1.1 200 response WITH REBOUND SHA-256!
        root_smug = scratch_root / "d02-smug"
        shutil.copytree(captures, root_smug)
        smuggled = b"HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nEVIL"
        for name in fixture_targets:
            resp_path = root_smug / f"{name}.response.bin"
            resp_path.write_bytes(resp_path.read_bytes() + smuggled)
            rebind(root_smug, name)
            rc, out = run_replay(root_smug, [name])
            expect_case(
                f"D02-smuggled-trailing-rebound-{name}", rc, out, False,
                "Bytes remain without an outstanding request.",
            )

        # 2c: Malformed chunked body WITH REBOUND SHA-256!
        root_chunk = scratch_root / "d02-chunk"
        shutil.copytree(captures, root_chunk)
        for name in fixture_targets:
            resp_path = root_chunk / f"{name}.response.bin"
            head, _ = resp_path.read_bytes().split(b"\r\n\r\n", 1)
            lines = [
                ln for ln in head.split(b"\r\n")
                if not ln.lower().startswith(b"content-length:")
            ]
            lines.append(b"Transfer-Encoding: chunked")
            resp_path.write_bytes(b"\r\n".join(lines) + b"\r\n\r\nNOT-HEX-CHUNKED-GARBAGE\r\n")
            rebind(root_chunk, name)
            rc, out = run_replay(root_chunk, [name])
            expect_case(
                f"D02-malformed-chunked-rebound-{name}", rc, out, False,
                "Invalid chunked HTTP response body.",
            )

        # 2d: Direct CLI modes host-rejection and target-length-rejection (both valid controls + invalid subcases)
        direct = scratch_root / "d02-direct"
        direct.mkdir(parents=True, exist_ok=True)
        host_req = direct / "bad-host.req.bin"
        host_req.write_bytes(b"GET / HTTP/1.1\r\n\r\n")
        host_valid_resp = direct / "host-valid.resp.bin"
        host_valid_resp.write_bytes(b"HTTP/1.1 400 Bad Request\r\nContent-Length: 4\r\n\r\nfail")
        rc, out = run_lean_checker("CheckHttpRequest", host_req, "host-rejection", host_valid_resp)
        expect_case("D02-direct-host-rejection-valid-3arg", rc, out, True, "Lean accepted HTTP 400 for the Host field.")

        host_trunc_resp = direct / "host-trunc.resp.bin"
        host_trunc_resp.write_bytes(b"HTTP/1.1 400 Bad Request\r\nContent-Length: 50\r\n\r\nshort")
        rc, out = run_lean_checker("CheckHttpRequest", host_req, "host-rejection", host_trunc_resp)
        expect_case("D02-direct-host-rejection-truncated", rc, out, False, "Incomplete fixed-length HTTP response.")

        host_smug_resp = direct / "host-smug.resp.bin"
        host_smug_resp.write_bytes(host_valid_resp.read_bytes() + smuggled)
        rc, out = run_lean_checker("CheckHttpRequest", host_req, "host-rejection", host_smug_resp)
        expect_case("D02-direct-host-rejection-smuggled", rc, out, False, "Bytes remain without an outstanding request.")

        host_chunk_resp = direct / "host-chunk.resp.bin"
        host_chunk_resp.write_bytes(b"HTTP/1.1 400 Bad Request\r\nTransfer-Encoding: chunked\r\n\r\nGARBAGE\r\n")
        rc, out = run_lean_checker("CheckHttpRequest", host_req, "host-rejection", host_chunk_resp)
        expect_case("D02-direct-host-rejection-malformed-chunk", rc, out, False, "Invalid chunked HTTP response body.")

        long_req = direct / "long-target.req.bin"
        long_req.write_bytes(b"GET /" + b"a" * 30 + b" HTTP/1.1\r\nHost: localhost\r\n\r\n")
        tl_valid_resp = direct / "tl-valid.resp.bin"
        tl_valid_resp.write_bytes(b"HTTP/1.1 414 URI Too Long\r\nContent-Length: 4\r\n\r\nlong")
        rc, out = run_lean_checker("CheckHttpRequest", long_req, "target-length-rejection", "10", tl_valid_resp)
        expect_case("D02-direct-target-length-valid-4arg", rc, out, True, "Lean accepted HTTP 414 for the request target length.")

        tl_trunc_resp = direct / "tl-trunc.resp.bin"
        tl_trunc_resp.write_bytes(b"HTTP/1.1 414 URI Too Long\r\nContent-Length: 50\r\n\r\ntruncated")
        rc, out = run_lean_checker("CheckHttpRequest", long_req, "target-length-rejection", "10", tl_trunc_resp)
        expect_case("D02-direct-target-length-truncated", rc, out, False, "Incomplete fixed-length HTTP response.")

        tl_smug_resp = direct / "tl-smug.resp.bin"
        tl_smug_resp.write_bytes(tl_valid_resp.read_bytes() + smuggled)
        rc, out = run_lean_checker("CheckHttpRequest", long_req, "target-length-rejection", "10", tl_smug_resp)
        expect_case("D02-direct-target-length-smuggled", rc, out, False, "Bytes remain without an outstanding request.")

        # Close-delimited rejection response requires observed 'closed' (rejected with default 3-arg/4-arg 'open', accepted with explicit 'closed')
        host_close_delim = direct / "host-close-delim.resp.bin"
        host_close_delim.write_bytes(b"HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\nclose-body")
        rc, out = run_lean_checker("CheckHttpRequest", host_req, "host-rejection", host_close_delim)
        expect_case("D02-direct-host-close-delim-without-closed-evidence", rc, out, False, "Close-delimited HTTP response requires a clean connection close.")
        rc, out = run_lean_checker("CheckHttpRequest", host_req, "host-rejection", "closed", host_close_delim)
        expect_case("D02-direct-host-close-delim-with-closed-evidence", rc, out, True, "Lean accepted HTTP 400 for the Host field.")
        rc, out = run_lean_checker("CheckHttpRequest", host_req, "host-rejection", "unknown", host_valid_resp)
        expect_case("D02-direct-host-unknown-evidence", rc, out, False, "Observed connection-end evidence is unknown")

    def test_defect_03_native_capture_sender_body(scratch_root):
        root = scratch_root / "d03"
        shutil.copytree(captures, root)

        # Valid controls across all CheckHttpNativeCapture fixture classes
        valid_cases = [
            "http-chunk-coding-parameter",
            "http-request-coding-unsupported",
            "http-sender-fields-control",
            "http-sender-fields-noncanonical",
            "http-chunk-extension-whitespace",
        ]
        rc, out = run_replay(root, valid_cases)
        expect_case("D03-valid-controls", rc, out, True, "5 passed")

        # 3a: malformed-request-rejection with sender BWS chunk-ext + forbidden Content-Length trailer (rebound!)
        resp_3a = (
            b"HTTP/1.1 400 Bad Request\r\n"
            b"content-type: application/json;charset=utf-8\r\n"
            b"connection: close\r\n"
            b"date: Tue, 08 Dec 2026 01:53:45 GMT\r\n"
            b"transfer-encoding: chunked\r\n"
            b"\r\n"
            b"0 ;a=b\r\n"
            b"Content-Length: 5\r\n"
            b"\r\n"
        )
        (root / "http-chunk-coding-parameter.response.bin").write_bytes(resp_3a)
        rebind(root, "http-chunk-coding-parameter")
        rc, out = run_replay(root, ["http-chunk-coding-parameter"])
        expect_case(
            "D03-invalid-malformed-req-sender-bws-and-trailer-rebound", rc, out, False,
            "Invalid sender chunk syntax or HTTP trailer section.",
        )

        # 3a-separate: valid chunk-ext (no BWS) but forbidden Content-Length trailer (rebound!)
        resp_3a_trailer = (
            b"HTTP/1.1 400 Bad Request\r\n"
            b"content-type: application/json;charset=utf-8\r\n"
            b"connection: close\r\n"
            b"date: Tue, 08 Dec 2026 01:53:45 GMT\r\n"
            b"transfer-encoding: chunked\r\n"
            b"\r\n"
            b"0\r\n"
            b"Content-Length: 5\r\n"
            b"\r\n"
        )
        (root / "http-chunk-coding-parameter.response.bin").write_bytes(resp_3a_trailer)
        rebind(root, "http-chunk-coding-parameter")
        rc, out = run_replay(root, ["http-chunk-coding-parameter"])
        expect_case(
            "D03-invalid-malformed-req-forbidden-trailer-rebound", rc, out, False,
            "HTTP trailers contain a field without permission or an invalid repeated field.",
        )

        # 3b: unsupported-transfer-coding with Transfer-Encoding: gzip, chunked response (rebound!)
        resp_3b = (
            b"HTTP/1.1 501 Not Implemented\r\n"
            b"content-type: application/json;charset=utf-8\r\n"
            b"connection: close\r\n"
            b"date: Tue, 08 Dec 2026 01:53:50 GMT\r\n"
            b"transfer-encoding: gzip, chunked\r\n"
            b"\r\n"
            b"0\r\n\r\n"
        )
        (root / "http-request-coding-unsupported.response.bin").write_bytes(resp_3b)
        rebind(root, "http-request-coding-unsupported")
        rc, out = run_replay(root, ["http-request-coding-unsupported"])
        expect_case(
            "D03-invalid-unsupported-te-gzip-chunked-rebound", rc, out, False,
            "Unsupported transfer coding. Content validation requires complete transfer decoding.",
        )

        # 3c: sender-fields control with sender BWS chunk-ext + forbidden Content-Length trailer (rebound!)
        resp_3c = (
            b"HTTP/1.1 401 Unauthorized\r\n"
            b"content-type: text/plain;charset=utf-8\r\n"
            b"Server: Harness/1 (a\\(b\\)c\\\\d)\r\n"
            b"WWW-Authenticate: Basic realm=\"a\\\"b\\\\c\"\r\n"
            b"connection: close\r\n"
            b"date: Tue, 08 Dec 2026 01:53:52 GMT\r\n"
            b"transfer-encoding: chunked\r\n"
            b"\r\n"
            b"0 ;a=b\r\n"
            b"Content-Length: 5\r\n"
            b"\r\n"
        )
        (root / "http-sender-fields-control.response.bin").write_bytes(resp_3c)
        rebind(root, "http-sender-fields-control")
        rc, out = run_replay(root, ["http-sender-fields-control"])
        expect_case(
            "D03-invalid-sender-fields-bws-and-trailer-rebound", rc, out, False,
            "Invalid sender chunk syntax or HTTP trailer section.",
        )

        # 3d: sender-fields control with unsupported Transfer-Encoding: gzip, chunked (rebound!)
        resp_3d = (
            b"HTTP/1.1 401 Unauthorized\r\n"
            b"content-type: text/plain;charset=utf-8\r\n"
            b"Server: Harness/1 (a\\(b\\)c\\\\d)\r\n"
            b"WWW-Authenticate: Basic realm=\"a\\\"b\\\\c\"\r\n"
            b"connection: close\r\n"
            b"date: Tue, 08 Dec 2026 01:53:52 GMT\r\n"
            b"transfer-encoding: gzip, chunked\r\n"
            b"\r\n"
            b"0\r\n\r\n"
        )
        (root / "http-sender-fields-control.response.bin").write_bytes(resp_3d)
        rebind(root, "http-sender-fields-control")
        rc, out = run_replay(root, ["http-sender-fields-control"])
        expect_case(
            "D03-invalid-sender-fields-unsupported-te-rebound", rc, out, False,
            "Unsupported transfer coding. Content validation requires complete transfer decoding.",
        )

        # 3e: valid canonical chunked response on sender-fields control (rebound!) -> must PASS
        resp_3e = (
            b"HTTP/1.1 401 Unauthorized\r\n"
            b"content-type: text/plain;charset=utf-8\r\n"
            b"Server: Harness/1 (a\\(b\\)c\\\\d)\r\n"
            b"WWW-Authenticate: Basic realm=\"a\\\"b\\\\c\"\r\n"
            b"connection: close\r\n"
            b"date: Tue, 08 Dec 2026 01:53:52 GMT\r\n"
            b"transfer-encoding: chunked\r\n"
            b"\r\n"
            b"0\r\n\r\n"
        )
        (root / "http-sender-fields-control.response.bin").write_bytes(resp_3e)
        rebind(root, "http-sender-fields-control")
        rc, out = run_replay(root, ["http-sender-fields-control"])
        expect_case("D03-valid-sender-fields-canonical-chunked-rebound", rc, out, True, "1 passed")

    def test_defect_04_metadata_coverage_all_85(scratch_root):
        # Verify programmatically that EVERY ONE of the 85 .result.json-backed captures is validated
        # by fixture_cases (corrupting response_sha256, request_sha256, socket_error=10054,
        # or deleting .result.json causes VerificationError across all 85 captures!).
        all_cases = list(fixture_cases(str(captures), None))
        assert len(all_cases) == 91, f"Expected 91 checks, got {len(all_cases)}"
        result_stems = sorted(
            p.name[:-len(".result.json")] for p in captures.glob("*.result.json")
        )
        assert len(result_stems) == 85, f"Expected 85 .result.json captures, got {len(result_stems)}"

        # Map each .result.json stem to a case that uses it
        stem_to_case = {}
        for case_name, _checker, _args, paths in all_cases:
            for path in paths:
                if path.name.endswith(".result.json"):
                    stem = path.name[:-len(".result.json")]
                    stem_to_case.setdefault(stem, case_name)
        missing_coverage = sorted(set(result_stems) - set(stem_to_case))
        if missing_coverage:
            raise SystemExit(
                f"D04-coverage: captures missing .result.json in required paths: {missing_coverage}"
            )
        print(f"[PASS] D04-all-85-in-required-paths: {len(stem_to_case)}/85 captures include .result.json in required paths")

        # Test metadata rejection across ALL 85 captures in-process (fast, no Lean fork needed for hash/missing/socket-error checks)
        root = scratch_root / "d04-all85"
        shutil.copytree(captures, root)
        for stem in result_stems:
            case_name = stem_to_case[stem]
            meta_path = root / f"{stem}.result.json"
            orig_text = meta_path.read_text(encoding="utf-8")
            orig_data = json.loads(orig_text)

            # (i) Corrupted response_sha256
            bad_resp = dict(orig_data, response_sha256="0" * 64)
            meta_path.write_text(json.dumps(bad_resp), encoding="utf-8")
            try:
                list(fixture_cases(str(root), None, [case_name]))
            except VerificationError as err:
                assert "does not bind" in str(err), f"{stem} bad response hash: {err}"
            else:
                raise SystemExit(f"D04-all85: {stem} ({case_name}) accepted bad response_sha256")

            # (ii) Corrupted request_sha256
            bad_req = dict(orig_data, request_sha256="f" * 64)
            meta_path.write_text(json.dumps(bad_req), encoding="utf-8")
            try:
                list(fixture_cases(str(root), None, [case_name]))
            except VerificationError as err:
                assert "does not bind" in str(err), f"{stem} bad request hash: {err}"
            else:
                raise SystemExit(f"D04-all85: {stem} ({case_name}) accepted bad request_sha256")

            # (iii) Missing .result.json
            meta_path.unlink()
            try:
                list(fixture_cases(str(root), None, [case_name]))
            except VerificationError as err:
                assert "Missing observed connection-end metadata" in str(err), f"{stem} missing meta: {err}"
            else:
                raise SystemExit(f"D04-all85: {stem} ({case_name}) accepted missing .result.json")

            # (iv) Terminal socket_error=10054 with VALID hashes (either fails in fixture_cases or maps to 'unknown')
            sock_err = dict(orig_data, closed=True, eof=False, socket_error=10054)
            meta_path.write_text(json.dumps(sock_err), encoding="utf-8")
            try:
                yielded = list(fixture_cases(str(root), None, [case_name]))
            except VerificationError as err:
                assert (
                    "terminal socket error" in str(err)
                    or "observed unknown" in str(err)
                ), f"{stem} socket_error: {err}"
            else:
                # Must have mapped to 'unknown' (which the Lean checker then rejects!)
                matched = [case for case in yielded if case[0] == case_name]
                assert len(matched) == 1
                assert "unknown" in matched[0][2], (
                    f"D04-all85: {stem} ({case_name}) did not reject or pass 'unknown' for socket_error=10054: {matched[0][2]}"
                )

            # Restore original sidecar
            meta_path.write_text(orig_text, encoding="utf-8")

        print("[PASS] D04-all-85-metadata-enforced: corrupted request/response SHA-256, missing sidecar, and socket_error=10054 enforced on all 85/85 captures")

        # End-to-end replay checks across all representative affected check classes:
        # CheckHttpExchange (ordinary, range/precondition + reference), CheckHttpResponse (+ reference),
        # CheckHttpReceiverAuthority, CheckHttpRequest, and native_exchange control.
        representative_cases = [
            ("http-response-fields", "http-response-fields"),
            ("http-response-connection-options", "http-response-fields"),
            ("http-reference-head-metadata", "http-reference-head"),
            ("http-reference-head-metadata", "http-reference-get"),
            ("http-absolute-root-different-host", "http-absolute-root-different-host"),
            ("http-uri-query-raw-utf8", "http-uri-query-raw-utf8"),
            ("http-multipart-ranges", "http-multipart-ranges"),
            ("http-multipart-ranges", "http-multipart-reference"),
            ("http-reset-content", "http-reset-content"),
            ("http-chunk-extension-control", "http-chunk-extension-control"),
        ]
        # Valid control
        unique_cases = sorted({case_name for case_name, _ in representative_cases})
        rc, out = run_replay(root, unique_cases)
        expect_case("D04-valid-representative-controls", rc, out, True, f"{len(unique_cases)} passed")

        # End-to-end socket_error=10054 with VALID hashes must fail replay for every representative pair
        for case_name, target_stem in representative_cases:
            meta_path = root / f"{target_stem}.result.json"
            orig_text = meta_path.read_text(encoding="utf-8")
            write_meta(root, target_stem, closed=True, eof=False, socket_error=10054)
            rc, out = run_replay(root, [case_name])
            expect_case(
                f"D04-e2e-socket-error-{case_name}-via-{target_stem}",
                rc, out, False,
            )
            meta_path.write_text(orig_text, encoding="utf-8")

    def run_public_cli(directory, selected_cases):
        return capture_cli_replay(run_checker, directory, selected_cases)

    def test_repair_defect_01_missing_request_sidecar_bypass(scratch_root):
        # P13-REPAIR-DEFECT-01:
        # 1. Confirm ZERO fixture cases omit a paired .request.bin (or .response.bin) when
        #    requiring .response.bin / .result.json.
        all_cases = list(fixture_cases(str(captures), None))
        assert len(all_cases) == 91, f"Expected 91 checks, got {len(all_cases)}"
        for case_name, _checker, _args, req_paths in all_cases:
            req_names = [path.name for path in req_paths]
            stems_req = {name[:-len(".request.bin")] for name in req_names if name.endswith(".request.bin")}
            stems_resp = {name[:-len(".response.bin")] for name in req_names if name.endswith(".response.bin")}
            stems_meta = {name[:-len(".result.json")] for name in req_names if name.endswith(".result.json")}
            omitted_req = sorted((stems_resp | stems_meta) - stems_req)
            omitted_resp = sorted((stems_req | stems_meta) - stems_resp)
            if omitted_req or omitted_resp:
                raise SystemExit(
                    f"R01-paired-paths: {case_name} omits paired files: "
                    f"missing_request={omitted_req} missing_response={omitted_resp}"
                )
        print("[PASS] R01-all-91-paired-required-paths: 91/91 cases pair .request.bin and .response.bin for every referenced capture")

        # 2. All 16 previously affected fixture cases with missing paired .request.bin AND corrupted
        #    .result.json (socket_error=10054, zeroed SHA-256 digests, invalid JSON), plus missing
        #    paired .response.bin and orphaned .result.json-only states.
        affected_16 = [
            ("http-response-connection-options", ["http-response-fields"]),
            ("http-reference-head-metadata", ["http-reference-head", "http-reference-get"]),
            ("http-reference-not-modified-metadata", ["http-reference-not-modified", "http-reference-get"]),
            ("http-multipart-ranges", ["http-multipart-reference"]),
            ("http-coalesced-range", ["http-multipart-reference"]),
            ("http-if-range-current", ["http-multipart-reference"]),
            ("http-if-range-stale", ["http-multipart-reference"]),
            ("http-range-unsatisfied", ["http-multipart-reference"]),
            ("http-range-unsatisfied-if-range-current", ["http-multipart-reference"]),
            ("http-range-unsatisfied-if-range-stale", ["http-multipart-reference"]),
            ("http-precedence-ims-only", ["http-precedence-reference"]),
            ("http-precedence-ius-only", ["http-precedence-reference"]),
            ("http-precedence-inm-match-over-ims", ["http-precedence-reference"]),
            ("http-precedence-inm-nomatch-over-ims", ["http-precedence-reference"]),
            ("http-precedence-im-nomatch-over-ius", ["http-precedence-reference"]),
            ("http-precedence-im-match-over-ius", ["http-precedence-reference"]),
        ]

        corrupt_payloads = [
            (
                "socket-error-10054",
                json.dumps({
                    "closed": True,
                    "eof": False,
                    "socket_error": 10054,
                    "request_sha256": "0" * 64,
                    "response_sha256": "0" * 64,
                }),
            ),
            (
                "zeroed-sha256",
                json.dumps({
                    "closed": False,
                    "eof": False,
                    "socket_error": 0,
                    "request_sha256": "0" * 64,
                    "response_sha256": "0" * 64,
                }),
            ),
            (
                "invalid-json",
                "{not-valid-json",
            ),
        ]

        root = scratch_root / "r01-missing-request"
        shutil.copytree(captures, root)
        checked_pairs = 0
        for case_name, target_stems in affected_16:
            for stem in target_stems:
                req_path = root / f"{stem}.request.bin"
                resp_path = root / f"{stem}.response.bin"
                meta_path = root / f"{stem}.result.json"
                orig_req = req_path.read_bytes()
                orig_resp = resp_path.read_bytes()
                orig_meta = meta_path.read_text(encoding="utf-8")

                # Missing .request.bin with each corrupted .result.json payload
                req_path.unlink()
                for label, payload in corrupt_payloads:
                    meta_path.write_text(payload, encoding="utf-8")
                    try:
                        list(fixture_cases(str(root), None, [case_name]))
                    except VerificationError as err:
                        assert "Missing paired rejection capture" in str(err), (
                            f"R01-{case_name}-{stem}-{label}: unexpected error: {err}"
                        )
                    else:
                        raise SystemExit(
                            f"R01-{case_name}-{stem}-{label}: accepted missing .request.bin with corrupted .result.json"
                        )

                # Orphaned .result.json only (both .request.bin and .response.bin missing)
                resp_path.unlink()
                try:
                    list(fixture_cases(str(root), None, [case_name]))
                except VerificationError as err:
                    assert "Missing paired rejection capture" in str(err), (
                        f"R01-{case_name}-{stem}-orphan-meta: unexpected error: {err}"
                    )
                else:
                    raise SystemExit(
                        f"R01-{case_name}-{stem}-orphan-meta: accepted orphaned .result.json"
                    )

                # Missing .response.bin with .request.bin and .result.json present
                req_path.write_bytes(orig_req)
                try:
                    list(fixture_cases(str(root), None, [case_name]))
                except VerificationError as err:
                    assert "Missing paired rejection capture" in str(err), (
                        f"R01-{case_name}-{stem}-missing-resp: unexpected error: {err}"
                    )
                else:
                    raise SystemExit(
                        f"R01-{case_name}-{stem}-missing-resp: accepted missing .response.bin"
                    )

                # Restore capture triplet
                resp_path.write_bytes(orig_resp)
                meta_path.write_text(orig_meta, encoding="utf-8")
                checked_pairs += 1

        print(
            f"[PASS] R01-all-16-affected-cases-rejected: verified {checked_pairs} case/stem pairs "
            "across socket_error=10054, zeroed SHA-256, invalid JSON, orphaned .result.json, and missing .response.bin"
        )

        # 3. End-to-end replay_fixtures rejection across all 5 affected fixture classes
        representative_5 = [
            ("http-response-connection-options", "http-response-fields", corrupt_payloads[0][1]),
            ("http-reference-head-metadata", "http-reference-head", corrupt_payloads[2][1]),
            ("http-reference-not-modified-metadata", "http-reference-get", corrupt_payloads[1][1]),
            ("http-multipart-ranges", "http-multipart-reference", corrupt_payloads[0][1]),
            ("http-precedence-ims-only", "http-precedence-reference", corrupt_payloads[0][1]),
        ]
        for case_name, stem, payload in representative_5:
            req_path = root / f"{stem}.request.bin"
            meta_path = root / f"{stem}.result.json"
            orig_req = req_path.read_bytes()
            orig_meta = meta_path.read_text(encoding="utf-8")
            req_path.unlink()
            meta_path.write_text(payload, encoding="utf-8")
            rc, out = run_replay(root, [case_name])
            expect_case(
                f"R01-replay-missing-request-{case_name}-via-{stem}",
                rc, out, False, "Missing paired rejection capture",
            )
            req_path.write_bytes(orig_req)
            meta_path.write_text(orig_meta, encoding="utf-8")

        # 4. Direct public CLI invocation: py --fixture-case
        cli_req = root / "http-response-fields.request.bin"
        cli_meta = root / "http-response-fields.result.json"
        orig_cli_req = cli_req.read_bytes()
        orig_cli_meta = cli_meta.read_text(encoding="utf-8")
        cli_req.unlink()
        cli_meta.write_text(corrupt_payloads[0][1], encoding="utf-8")
        rc, out = run_public_cli(root, ["http-response-connection-options"])
        expect_case(
            "R01-cli-missing-request-http-response-connection-options",
            rc, out, False, "Missing paired rejection capture",
        )
        cli_req.write_bytes(orig_cli_req)
        cli_meta.write_text(orig_cli_meta, encoding="utf-8")

    check_adapter_compilation()
    with tempfile.TemporaryDirectory(prefix="p13-adapter-repair-") as tmp:
        scratch = Path(tmp)
        test_defect_01_handler_close(scratch)
        test_defect_02_check_http_request_complete_body(scratch)
        test_defect_03_native_capture_sender_body(scratch)
        test_defect_04_metadata_coverage_all_85(scratch)
        test_repair_defect_01_missing_request_sidecar_bypass(scratch)
    print("All PROOF-13 adapter defect repair regression controls passed.")


def expect_capture_regression(run_checker):
    def digest(value):
        return hashlib.sha256(value).hexdigest()

    def evidence(request, response, events, bad_request_hash=False, bad_response_hash=False):
        request_hash = "0" * 64 if bad_request_hash else digest(request)
        response_hash = "0" * 64 if bad_response_hash else digest(response)
        return "\n".join(("expect-phase-v1", f"request-sha256 {request_hash}",
                          f"response-sha256 {response_hash}", *events, ""))

    def run(case, request, response, phase_evidence, expected, public=False, diagnostic=None):
        with tempfile.TemporaryDirectory(prefix="expect-capture-") as directory:
            directory = Path(directory)
            request_path = directory / "request.bin"
            response_path = directory / "response.bin"
            evidence_path = directory / "phases.txt"
            request_path.write_bytes(request)
            response_path.write_bytes(response)
            evidence_path.write_bytes(phase_evidence.encode("ascii"))
            if public:
                exit_code, transcript = capture_cli(run_checker, [
                    "--http-request-capture", str(request_path), "--http-request-expect",
                    "--http-expect-reply-capture", str(response_path),
                    "--http-expect-phase-evidence", str(evidence_path),
                ])
            else:
                result = run_checker("CheckHttpRequest", request_path, "expect", response_path,
                                     evidence_path, capture_output=True)
                exit_code, transcript = result.returncode, result.stdout + result.stderr
            if (exit_code == 0) != expected:
                raise SystemExit(f"{case}: unexpected exit {exit_code}\n{transcript}")
            if diagnostic and diagnostic not in transcript:
                raise SystemExit(f"{case}: missing diagnostic {diagnostic!r}\n{transcript}")
            print(f"{case}: {'accepted' if expected else 'rejected'}")

    def run_byte_only_refusal(request, response):
        with tempfile.TemporaryDirectory(prefix="expect-byte-only-") as directory:
            directory = Path(directory)
            request_path = directory / "request.bin"
            response_path = directory / "response.bin"
            request_path.write_bytes(request)
            response_path.write_bytes(response)
            result = run_checker("CheckHttpRequest", request_path, "expect", response_path, capture_output=True)
            if not result.returncode or "requires ordered phase evidence" not in result.stderr:
                raise SystemExit(f"byte-only-response-claim: expected refusal\n{result.stdout}\n{result.stderr}")
            print("byte-only-response-claim: rejected")

    def run_fixture_replay(request, response, ordered):
        with tempfile.TemporaryDirectory(prefix="expect-fixture-") as temporary:
            directory = Path(temporary)
            name = "http-expect-chunk-size"
            (directory / f"{name}.request.bin").write_bytes(request)
            (directory / f"{name}.response.bin").write_bytes(response)
            (directory / f"{name}.expect-phases.txt").write_text(evidence(request, response, ordered), encoding="ascii")
            # An old selected fixture must not vanish merely because phase evidence is absent.
            old = "http-expect-split-metadata"
            (directory / f"{old}.request.bin").write_bytes(request)
            (directory / f"{old}.response.bin").write_bytes(response)
            exit_code, transcript = capture_cli_replay(run_checker, directory, [name])
            if exit_code:
                raise SystemExit(f"fixture-unselected-old-capture: unexpected exit {exit_code}\n{transcript}")
            exit_code, transcript = capture_cli_replay(run_checker, directory, [old])
            if exit_code != 1 or "ordered Expect phase evidence is required" not in transcript:
                raise SystemExit(f"fixture-selected-old-capture: expected clear failure\n{transcript}")
            print("fixture-unselected-old-capture: accepted")
            print("fixture-selected-old-capture: rejected")

    head = (b"POST /capture HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n"
            b"Expect: 100-continue\r\n\r\n")
    continue_response = b"HTTP/1.1 100 Continue\r\n\r\n"
    size = b"7\r\n"
    payload = b"payload"
    terminator = b"\r\n0\r\n\r\n"
    request = head + size + payload + terminator
    head_end = len(head)
    data_end = head_end + len(size) + len(payload)
    ordered = [f"send request-head 0 {head_end}", f"send request-framing {head_end} {len(size)}",
               f"receive response-head 0 {len(continue_response)}",
               f"send request-content {head_end + len(size)} {len(payload)}",
               f"send request-framing {data_end} {len(terminator)}"]
    run("chunk-size-before-body", request, continue_response, evidence(request, continue_response, ordered),
        True, public=True)
    run("crlf-phase-evidence", request, continue_response, evidence(request, continue_response, ordered).replace("\n", "\r\n"),
        True)
    run_byte_only_refusal(request, continue_response)

    metadata_a = b"7;name=\""
    metadata_b = b"value\"\r\n"
    split_request = head + metadata_a + metadata_b + payload + terminator
    split = [f"send request-head 0 {head_end}", f"send request-framing {head_end} {len(metadata_a)}",
             f"send request-framing {head_end + len(metadata_a)} {len(metadata_b)}",
             f"receive response-head 0 {len(continue_response)}",
             f"send request-content {head_end + len(metadata_a) + len(metadata_b)} {len(payload)}",
             f"send request-framing {head_end + len(metadata_a) + len(metadata_b) + len(payload)} {len(terminator)}"]
    run("split-chunk-metadata", split_request, continue_response, evidence(split_request, continue_response, split),
        True)

    empty = head + b"0\r\n\r\n"
    empty_events = [f"send request-head 0 {head_end}", f"receive response-head 0 {len(continue_response)}",
                    f"send request-framing {head_end} 5"]
    run("empty-final-chunk", empty, continue_response, evidence(empty, continue_response, empty_events),
        True)

    final_response = b"HTTP/1.1 417 Expectation Failed\r\n\r\n"
    final = [f"send request-head 0 {head_end}", f"send request-framing {head_end} {len(size)}",
             f"receive response-head 0 {len(final_response)}",
             f"send request-content {head_end + len(size)} {len(payload)}",
             f"send request-framing {data_end} {len(terminator)}"]
    run("immediate-final-response", request, final_response, evidence(request, final_response, final), True)

    hints = b"HTTP/1.1 103 Early Hints\r\n\r\n"
    repeated = hints + continue_response
    repeated_events = [f"send request-head 0 {head_end}", f"send request-framing {head_end} {len(size)}",
                       f"receive response-head 0 {len(hints)}",
                       f"receive response-head {len(hints)} {len(continue_response)}",
                       f"send request-content {head_end + len(size)} {len(payload)}",
                       f"send request-framing {data_end} {len(terminator)}"]
    run("interim-then-continue", request, repeated, evidence(request, repeated, repeated_events), True)

    late = [f"send request-head 0 {head_end}", f"send request-framing {head_end} {len(size)}",
            f"send request-content {head_end + len(size)} {len(payload)}",
            f"receive response-head 0 {len(continue_response)}",
            f"send request-framing {data_end} {len(terminator)}"]
    run("late-continue", request, continue_response, evidence(request, continue_response, late), False,
        diagnostic="Decoded request content was sent")

    missing = [f"send request-head 0 {head_end}", f"send request-framing {head_end} {len(size)}",
               f"send request-content {head_end + len(size)} {len(payload)}",
               f"send request-framing {data_end} {len(terminator)}"]
    run("missing-response-event", request, b"", evidence(request, b"", missing), False,
        diagnostic="Decoded request content was sent")

    mixed = [f"send request-head 0 {head_end}", f"send request-framing {head_end} {len(size)}",
             f"receive response-head 0 {len(continue_response)}",
             f"send request-content {head_end + len(size)} {len(payload) + 2}",
             f"send request-framing {data_end + 2} {len(terminator) - 2}"]
    run("mixed-content-and-framing", request, continue_response, evidence(request, continue_response, mixed),
        False, diagnostic="must contain only newly decoded content")

    unobserved = continue_response + b"HTTP/1.1 200 OK\r\n\r\n"
    run("unobserved-response-bytes", request, unobserved, evidence(request, unobserved, ordered), False,
        diagnostic="does not cover all original response bytes")
    run("malformed-response", request, b"not an HTTP response", evidence(request, b"not an HTTP response",
        [*ordered[:2], "receive response-head 0 20", *ordered[3:]]), False,
        diagnostic="does not contain a complete HTTP response head")

    following = b"GET /next HTTP/1.1\r\nHost: localhost\r\n\r\n"
    followed = request + following
    run("trailing-bytes-in-final-framing", followed, continue_response, evidence(followed, continue_response,
        [*ordered[:4], f"send request-framing {data_end} {len(terminator) + len(following)}"]), False,
        diagnostic="continue after the complete chunked request")
    run("trailing-bytes-after-chunked-request", followed, continue_response, evidence(followed, continue_response,
        [*ordered, f"send request-framing {len(request)} {len(following)}"]), False,
        diagnostic="continue after the complete chunked request")

    fixed_head = (b"POST /capture HTTP/1.1\r\nHost: localhost\r\nContent-Length: 7\r\n"
                  b"Expect: 100-continue\r\n\r\n")
    fixed = fixed_head + payload
    fixed_events = [f"send request-head 0 {len(fixed_head)}", f"receive response-head 0 {len(continue_response)}",
                    f"send request-content {len(fixed_head)} {len(payload)}"]
    run("fixed-length-content", fixed, continue_response, evidence(fixed, continue_response, fixed_events),
        True)
    overlong = fixed + b"!!"
    run("overlong-fixed-length-content", overlong, continue_response, evidence(overlong, continue_response,
        [*fixed_events[:2], f"send request-content {len(fixed_head)} {len(payload) + 2}"]), False,
        diagnostic="exceed the declared Content-Length")
    run("overlong-fixed-length-extra-phase", overlong, continue_response, evidence(overlong, continue_response,
        [*fixed_events, f"send request-content {len(fixed)} 2"]), False,
        diagnostic="exceed the declared Content-Length")

    for label, bad_head, message in (
        ("invalid-expect-member", head.replace(b"Expect: 100-continue", b"Expect: 100-continue, @"), "Invalid Expect field"),
        ("missing-host", head.replace(b"Host: localhost\r\n", b""), "Invalid HTTP request target or Host field"),
        ("repeated-host", head.replace(b"Host: localhost\r\n", b"Host: localhost\r\nHost: other.example\r\n"),
         "Invalid HTTP request target or Host field"),
        ("malformed-host", head.replace(b"Host: localhost", b"Host: local host"), "Invalid HTTP request target or Host field"),
        ("invalid-target", head.replace(b"POST /capture ", b"POST /capture#fragment "), "Invalid HTTP request target or Host field"),
    ):
        shift = len(bad_head) - head_end
        bad_request = bad_head + size + payload + terminator
        bad_events = [f"send request-head 0 {len(bad_head)}", f"send request-framing {len(bad_head)} {len(size)}",
                      f"receive response-head 0 {len(continue_response)}",
                      f"send request-content {len(bad_head) + len(size)} {len(payload)}",
                      f"send request-framing {data_end + shift} {len(terminator)}"]
        run(label, bad_request, continue_response, evidence(bad_request, continue_response, bad_events), False,
            diagnostic=message)

    run_fixture_replay(request, continue_response, ordered)

    with tempfile.TemporaryDirectory(prefix="expect-capture-hash-") as directory:
        directory = Path(directory)
        request_path = directory / "request.bin"
        response_path = directory / "response.bin"
        evidence_path = directory / "phases.txt"
        request_path.write_bytes(request)
        response_path.write_bytes(continue_response)
        for label, bad_evidence in (
            ("request", evidence(request, continue_response, ordered, bad_request_hash=True)),
            ("response", evidence(request, continue_response, ordered, bad_response_hash=True)),
        ):
            evidence_path.write_text(bad_evidence, encoding="ascii")
            try:
                verify_expect_phase_evidence(request_path, response_path, evidence_path)
            except VerificationError as error:
                if "does not bind" not in str(error):
                    raise
                print(f"external-{label}-hash-binding: rejected")
            else:
                raise SystemExit(f"external-{label}-hash-binding: evidence was accepted")
        valid = evidence(request, continue_response, ordered)
        malformed = (
            ("uppercase-digest", valid.replace(digest(request), digest(request).upper()), "invalid request-sha256"),
            ("missing-response-digest", valid.replace(f"response-sha256 {digest(continue_response)}\n", ""),
             "must declare request-sha256 and response-sha256"),
            ("repeated-request-digest", valid.replace("response-sha256 ", "request-sha256 "), "exactly once"),
            ("wrong-version", valid.replace("expect-phase-v1", "expect-phase-v0"), "must begin with expect-phase-v1"),
            ("non-ascii", valid + "send request-head 0 \u00e9\n", "Cannot read Expect phase evidence"),
        )
        for label, bad_evidence, message in malformed:
            evidence_path.write_text(bad_evidence, encoding="utf-8")
            try:
                verify_expect_phase_evidence(request_path, response_path, evidence_path)
            except VerificationError as error:
                if message not in str(error):
                    raise SystemExit(f"malformed-sidecar-{label}: unexpected diagnostic {error}")
                print(f"malformed-sidecar-{label}: rejected")
            else:
                raise SystemExit(f"malformed-sidecar-{label}: evidence was accepted")
        evidence_path.write_text(valid, encoding="ascii")
        verify_expect_phase_evidence(request_path, response_path, evidence_path)
        for label, path, changed in (("request", request_path, request.replace(b"payload", b"PAYLOAD")),
                                     ("response", response_path, b"HTTP/1.1 100 Continue \r\n\r\n")):
            original = path.read_bytes()
            path.write_bytes(changed)
            try:
                verify_expect_phase_evidence(request_path, response_path, evidence_path)
            except VerificationError as error:
                if "does not bind" not in str(error):
                    raise
                print(f"changed-{label}-capture-bytes: rejected")
            else:
                raise SystemExit(f"changed-{label}-capture-bytes: evidence was accepted")
            path.write_bytes(original)


def native_capture_registration_regression(run_checker, captures):
    CASES = [
        "http-chunk-coding-parameter", "http-chunk-extension-compact", "http-chunk-extension-control",
        "http-chunk-extension-empty-name", "http-chunk-extension-empty-value", "http-chunk-extension-invalid-token",
        "http-chunk-extension-open-quote", "http-chunk-extension-quoted", "http-chunk-extension-trailing-whitespace",
        "http-chunk-extension-whitespace", "http-chunk-http10-fixed", "http-field-length-control",
        "http-field-length-section", "http-field-length-single", "http-field-octets-80", "http-field-octets-ascii",
        "http-field-octets-ff", "http-field-octets-utf8", "http-long-request-line",
        "http-mixed-pipeline-partial-body", "http-request-coding-chunked", "http-request-coding-fixed",
        "http-request-coding-unsupported", "http-request-fields-content-location", "http-request-fields-control",
        "http-request-fields-unrecognized", "http-sender-fields-control", "http-sender-fields-noncanonical",
    ]

    def rebind(directory, name):
        value = json.loads((directory / f"{name}.result.json").read_text(encoding="utf-8"))
        for side in ("request", "response"):
            value[f"{side}_sha256"] = hashlib.sha256((directory / f"{name}.{side}.bin").read_bytes()).hexdigest()
        (directory / f"{name}.result.json").write_text(json.dumps(value), encoding="utf-8")
        return value

    def replay(directory, selected, accepted, diagnostic):
        transcript = []

        def collect_checker(checker, *arguments):
            result = run_checker(checker, *arguments, capture_output=True)
            transcript.append(result.stdout + result.stderr)
            return result.returncode

        printed = io.StringIO()
        try:
            with redirect_stdout(printed):
                replay_fixtures(collect_checker, SimpleNamespace(
                    http_fixture_capture_directory=str(directory), mcp_fixture_capture_directory=None,
                    fixture_case=selected))
        except VerificationError as error:
            actual, detail = False, printed.getvalue() + str(error) + "".join(transcript)
        else:
            actual, detail = True, printed.getvalue() + "".join(transcript)
        if actual != accepted or diagnostic not in detail:
            raise SystemExit(f"unexpected replay accepted={actual}\n{detail}")

    def public_replay(directory, selected, accepted, diagnostic):
        exit_code, detail = capture_cli_replay(run_checker, directory, selected)
        actual = exit_code == 0
        if actual != accepted or diagnostic not in detail:
            raise SystemExit(f"unexpected public replay accepted={actual}\n{detail}")

    with tempfile.TemporaryDirectory(prefix="native-registration-") as temporary:
        root = Path(temporary) / "captures"
        shutil.copytree(captures, root)
        replay(root, CASES, True, "28 passed")
        public_replay(root, ["http-chunk-coding-parameter", "http-request-coding-unsupported",
                             "http-sender-fields-control", "http-sender-fields-noncanonical"],
                      True, "4 passed")

        name = "http-long-request-line"
        request = (root / f"{name}.request.bin").read_bytes()
        position = request.index(b" HTTP/1.1")
        (root / f"{name}.request.bin").write_bytes(request[:position - 1] + request[position:])
        rebind(root, name)
        replay(root, [name], False, "8002-octet request line")

        shutil.rmtree(root)
        shutil.copytree(captures, root)
        name = "http-field-length-single"
        request = (root / f"{name}.request.bin").read_bytes()
        marker = b"X-Fixture-0: "
        value_start = request.index(marker) + len(marker)
        value_end = request.index(b"\r\n", value_start)
        original_value = request[value_start:value_end]
        assert len(original_value) == 16384, "fixture X-Fixture-0 value must be 16384 octets"
        assert request[value_end:].startswith(b"\r\nContent-Length: "), \
            "X-Fixture-0 must be followed by Content-Length"
        changed = request[:value_start] + request[value_start + 1:]
        changed_value_end = changed.index(b"\r\n", value_start)
        changed_value = changed[value_start:changed_value_end]
        assert len(changed_value) == 16383, "mutated X-Fixture-0 value must be 16383 octets"
        assert changed[:value_start] == request[:value_start], "mutation changed bytes before the first value octet"
        assert changed[value_start:] == request[value_start + 1:], "mutation did not preserve the full suffix"
        assert changed[changed_value_end:].startswith(b"\r\nContent-Length: "), \
            "mutation did not preserve the following Content-Length header"
        (root / f"{name}.request.bin").write_bytes(changed)
        rebound = rebind(root, name)
        assert rebound["request_sha256"] == hashlib.sha256(changed).hexdigest()
        assert rebound["response_sha256"] == hashlib.sha256((root / f"{name}.response.bin").read_bytes()).hexdigest()
        public_replay(root, [name], False, "Expected x-fixture-0 to contain 16384 octets.")
        print("field-length mutation: original_value_octets=16384 changed_value_octets=16383 "
              f"request_sha256={rebound['request_sha256']} response_sha256={rebound['response_sha256']} "
              "public_adapter_assertion=Expected x-fixture-0 to contain 16384 octets.")

        shutil.rmtree(root)
        shutil.copytree(captures, root)
        name = "http-field-octets-80"
        request = (root / f"{name}.request.bin").read_bytes()
        marker = b"X-Fixture: \x80"
        (root / f"{name}.request.bin").write_bytes(request.replace(marker, b"X-Fixture: \xff", 1))
        rebind(root, name)
        replay(root, [name], False, "exact octets for request field x-fixture")

        shutil.rmtree(root)
        shutil.copytree(captures, root)
        name = "http-mixed-pipeline-partial-body"
        response = (root / f"{name}.response.bin").read_bytes()
        (root / f"{name}.response.bin").write_bytes(response.replace(b"[3:bc]", b"[3:bd]", 1))
        rebind(root, name)
        replay(root, [name], False, "response statuses or bodies differ")

        shutil.rmtree(root)
        shutil.copytree(captures, root)
        name = "http-mixed-pipeline-partial-body"
        request = (root / f"{name}.request.bin").read_bytes()
        (root / f"{name}.request.bin").write_bytes(request.replace(b"\r\na\r\n0;last", b"\r\nz\r\n0;last", 1))
        rebind(root, name)
        replay(root, [name], False, "response statuses or bodies differ")

        shutil.rmtree(root)
        shutil.copytree(captures, root)
        name = "http-sender-fields-noncanonical"
        response = (root / f"{name}.response.bin").read_bytes()
        (root / f"{name}.response.bin").write_bytes(response.replace(b"Basic realm \t= \t\"\\a\"", b"Basic realm=\"a\"", 1))
        rebind(root, name)
        replay(root, [name], False, "noncanonical sender fields differ")

        shutil.rmtree(root)
        shutil.copytree(captures, root)
        name = "http-chunk-coding-parameter"
        evidence = json.loads((root / f"{name}.result.json").read_text(encoding="utf-8"))
        evidence.update(closed=False, eof=False, socket_error=0)
        (root / f"{name}.result.json").write_text(json.dumps(evidence), encoding="utf-8")
        public_replay(root, [name], False, "observed open")
    print("Native capture registration controls passed.")


def rejection_closure_regression(run_checker):
    def check_return(arguments, expected):
        result = run_checker("CheckHttpRequest", *arguments, capture_output=True)
        if result.returncode != expected:
            raise RuntimeError(f"Expected exit {expected}, got {result.returncode}: {arguments}\n{result.stdout}{result.stderr}")

    def metadata(request, response, closed=True, eof=True, socket_error=0):
        return {
            "closed": closed,
            "eof": eof,
            "socket_error": socket_error,
            "request_sha256": hashlib.sha256(request).hexdigest(),
            "response_sha256": hashlib.sha256(response).hexdigest(),
        }

    def write_capture(directory, name, request, response, result=None):
        (directory / f"{name}.request.bin").write_bytes(request)
        (directory / f"{name}.response.bin").write_bytes(response)
        if result is not None:
            (directory / f"{name}.result.json").write_text(json.dumps(result), encoding="utf-8")

    def expect_metadata_error(directory, selected, expected):
        try:
            list(fixture_cases(directory, None, selected))
        except VerificationError as error:
            if expected not in str(error):
                raise RuntimeError(f"Expected {expected!r}, got {error!s}") from error
        else:
            raise RuntimeError("Expected fixture metadata validation to fail.")

    def check_public(directory, name, expected):
        actual, detail = capture_cli_replay(run_checker, directory, [name])
        if actual != expected:
            raise RuntimeError(f"Expected public fixture exit {expected}, got {actual}: {name}\n{detail}")

    response = b"HTTP/1.1 400 \r\nDate: Sun, 06 Nov 1994 08:49:37 GMT\r\nContent-Length: 0\r\n\r\n"
    head_request = b"HEAD /reject HTTP/1.1\r\nHost: localhost\r\nContent-Length: invalid\r\n\r\n"
    get_request = head_request.replace(b"HEAD", b"GET", 1)
    http10_coding = b"GET /reject HTTP/1.0\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n"
    http11_nonfinal = b"POST /reject HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: gzip\r\n\r\n"
    unsupported = b"POST /reject HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: example, chunked\r\n\r\n0\r\n\r\n"
    large_chunk = b"GET /chunk-extension HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nTransfer-Encoding: chunked\r\n\r\n10000000000000000\r\n"
    ordinary_request = b"GET / HTTP/1.1\r\nHost: localhost\r\n\r\n"
    ordinary_response = b"HTTP/1.1 200 \r\nContent-Length: 0\r\n\r\n"
    response_413 = b"HTTP/1.1 413 \r\nDate: Sun, 06 Nov 1994 08:49:37 GMT\r\nContent-Length: 0\r\n\r\n"
    with tempfile.TemporaryDirectory(prefix="rejection-closure-") as temporary:
        directory = Path(temporary)
        request = directory / "request.bin"
        reply = directory / "reply.response.bin"
        request.write_bytes(head_request)
        reply.write_bytes(response)
        check_return([request, "content-length-rejection", "HEAD", "closed", reply], 0)
        check_return([request, "content-length-rejection", "HEAD", "open", reply], 1)
        check_return([request, "content-length-rejection", "HEAD", "unknown", reply], 1)
        request.write_bytes(http10_coding)
        check_return([request, "transfer-coding-rejection", "closed", reply], 0)
        request.write_bytes(http11_nonfinal)
        check_return([request, "transfer-coding-rejection", "closed", reply], 0)
        request.write_bytes(unsupported)
        check_return([request, "transfer-coding-rejection", "closed", reply], 1)
        request.write_bytes(large_chunk)
        reply.write_bytes(response_413)
        check_return([request, "chunk-size-limit-rejection", "2147483647", "closed", reply], 0)
        check_return([request, "chunk-size-limit-rejection", "18446744073709551616", "closed", reply], 1)
        reply.write_bytes(response)
        check_return([request, "chunk-size-limit-rejection", "2147483647", "closed", reply], 1)
        reply.write_bytes(response_413)
        check_return([request, "chunk-size-limit-rejection", "2147483647", "open", reply], 1)
        check_return([request, "chunk-size-limit-rejection", "2147483647", "unknown", reply], 1)
        request.write_bytes(large_chunk.replace(b"Connection: close\r\n", b""))
        check_return([request, "chunk-size-limit-rejection", "2147483647", "closed", reply], 1)

        head = "http-head-read-error"
        control = "http-head-read-error-get-control"
        write_capture(directory, head, head_request, response)
        write_capture(directory, control, get_request, response)
        write_capture(directory, "http-response-fields", ordinary_request, ordinary_response, metadata(ordinary_request, ordinary_response, closed=False, eof=False, socket_error=0))
        list(fixture_cases(directory, None, ["http-response-fields"]))
        expect_metadata_error(directory, None, "Missing observed connection-end metadata")
        expect_metadata_error(directory, [head], "Missing observed connection-end metadata")
        write_capture(directory, head, head_request, response, metadata(head_request, response))
        incomplete = "http-request-coding-nonfinal"
        (directory / f"{incomplete}.request.bin").write_bytes(http11_nonfinal)
        expect_metadata_error(directory, [incomplete], "Missing paired rejection capture")
        write_capture(directory, incomplete, http11_nonfinal, response, metadata(http11_nonfinal, response))
        invalid = metadata(get_request, response)
        invalid["closed"] = 1
        write_capture(directory, control, get_request, response, invalid)
        expect_metadata_error(directory, [control], "closed and eof must be booleans")
        invalid = metadata(get_request, response, closed=True, eof=False, socket_error=0)
        write_capture(directory, control, get_request, response, invalid)
        expect_metadata_error(directory, [control], "Inconsistent connection-end metadata")
        invalid = metadata(get_request, response)
        invalid["response_sha256"] = "0" * 64
        write_capture(directory, control, get_request, response, invalid)
        expect_metadata_error(directory, [control], "does not bind")
        sha1_sidecar = {key: value for key, value in metadata(get_request, response).items() if not key.endswith("_sha256")}
        sha1_sidecar.update(request_sha1=hashlib.sha1(get_request).hexdigest(), response_sha1=hashlib.sha1(response).hexdigest())
        write_capture(directory, control, get_request, response, sha1_sidecar)
        expect_metadata_error(directory, [control], "expected closed, eof, socket_error, request_sha256, and response_sha256")
        invalid = metadata(get_request, response)
        invalid["request_sha256"] = invalid["request_sha256"].upper()
        write_capture(directory, control, get_request, response, invalid)
        expect_metadata_error(directory, [control], "must be lowercase SHA-256 digests")
        write_capture(directory, control, get_request, response)
        (directory / f"{control}.result.json").write_text("{\"closed\": true,", encoding="utf-8")
        expect_metadata_error(directory, [control], "Malformed connection-end metadata")
        write_capture(directory, control, get_request, response, metadata(get_request, response))
        (directory / f"{control}.response.bin").write_bytes(response.replace(b"Content-Length: 0", b"Content-Length:  0"))
        expect_metadata_error(directory, [control], "does not bind")
        invalid = metadata(get_request, response, closed=True, eof=True, socket_error=1)
        write_capture(directory, control, get_request, response, invalid)
        expect_metadata_error(directory, [control], "Inconsistent connection-end metadata")
        write_capture(directory, control, get_request, response, metadata(get_request, response))
        write_capture(directory, "http-chunk-http10-transfer-coding", http10_coding, response, metadata(http10_coding, response))
        write_capture(directory, "http-chunk-size-large", large_chunk, response_413, metadata(large_chunk, response_413))
        cases = {case[0]: case for case in fixture_cases(directory, None)}
        if cases[head][2][3] != "closed" or cases[incomplete][2][2] != "closed":
            raise RuntimeError("Clean EOF metadata was not passed to the rejection checker.")
        terminal_error = metadata(head_request, response, closed=True, eof=False, socket_error=1)
        write_capture(directory, head, head_request, response, terminal_error)
        cases = {case[0]: case for case in fixture_cases(directory, None, [head])}
        if cases[head][2][3] != "unknown":
            raise RuntimeError("A terminal socket error was treated as proof of clean EOF.")
        check_public(directory, head, 1)
        # The native client records a reset followed by EOF as closed, not EOF, with the first terminal error.
        for label, closed in (("reset-then-eof", True), ("reset-before-eof", False)):
            write_capture(directory, head, head_request, response, metadata(head_request, response, closed=closed, eof=False, socket_error=26))
            cases = {case[0]: case for case in fixture_cases(directory, None, [head])}
            if cases[head][2][3] != "unknown":
                raise RuntimeError(f"{label}: a terminal socket error was treated as closure evidence.")
            check_public(directory, head, 1)
            print(f"{label}: unknown closure evidence rejected")
        write_capture(directory, head, head_request, response, metadata(head_request, response, closed=False, eof=False, socket_error=0))
        cases = {case[0]: case for case in fixture_cases(directory, None, [head])}
        if cases[head][2][3] != "open":
            raise RuntimeError("Open metadata was not passed to the rejection checker.")
        check_public(directory, head, 1)
        write_capture(directory, head, head_request, response, metadata(head_request, response))
        check_public(directory, head, 0)
        check_public(directory, "http-chunk-size-large", 0)
    print("Rejection closure regression controls passed.")


def run_capture_options(options, output, run_checker):
    try:
        validate_options(options)
        verify_captures(options, output, run_checker)
    except (VerificationError, OSError, ValueError, http.client.HTTPException) as error:
        print(f"Verification failed. {error}", file=sys.stderr)
        return 1
    return 0


def capture_cli(run_checker, arguments):
    transcript = io.StringIO()

    def collect_checker(checker, *checker_arguments):
        result = run_checker(checker, *checker_arguments, capture_output=True)
        transcript.write(result.stdout + result.stderr)
        return result

    with redirect_stdout(transcript), redirect_stderr(transcript):
        # The public parser and capture exit path, using the current invocation's checks.
        try:
            options = argument_parser().parse_args(arguments)
        except SystemExit as error:
            return error.code, transcript.getvalue()
        exit_code = run_capture_options(options, None, collect_checker)
    return exit_code, transcript.getvalue()


def capture_cli_replay(run_checker, directory, selected):
    arguments = ["--http-fixture-capture-directory", str(directory)]
    for name in selected:
        arguments.extend(("--fixture-case", name))
    return capture_cli(run_checker, arguments)


def complete_runtime_regression(run_checker, captures):
    with tempfile.TemporaryDirectory(prefix="complete-runtime-regression-") as temporary:
        scratch = Path(temporary)
        http_dir = scratch / "http"
        shutil.copytree(captures, http_dir)
        mcp_dir = scratch / "mcp"
        mcp_dir.mkdir()
        # Exercise real Lean on this minimal GET method family. The full dispatch
        # and failure matrix is also exercised through public runtime invocations.
        request = b"GET /mcp HTTP/1.1\r\nHost: localhost\r\n"
        response = (b"HTTP/1.1 405 Method Not Allowed\r\nAllow: POST, DELETE, OPTIONS\r\n"
                    b"Date: Sun, 06 Nov 1994 08:49:37 GMT\r\nContent-Length: 0\r\n\r\n")
        for name, condition in (("mcp-get", b""), ("mcp-get-precondition", b"If-None-Match: *\r\n")):
            (mcp_dir / f"{name}.request.bin").write_bytes(request + condition + b"\r\n")
            (mcp_dir / f"{name}.response.bin").write_bytes(response)
        base = ["--http-fixture-capture-directory", str(http_dir), "--mcp-fixture-capture-directory", str(mcp_dir)]

        def expect(arguments, exit_code, expected, executed, diagnostic):
            actual, detail = capture_cli(run_checker, arguments)
            summaries = [json.loads(line.removeprefix("Runtime case sets ")) for line in detail.splitlines()
                         if line.startswith("Runtime case sets ")]
            if len(summaries) != 1:
                raise VerificationError(f"Expected one runtime case summary, got {len(summaries)}:\n{detail}")
            summary = summaries[0]
            if (actual != exit_code or summary["expected"] != sorted(expected)
                    or summary["executed"] != sorted(executed) or diagnostic not in detail):
                raise VerificationError(f"Unexpected runtime control result ({actual}):\n{detail}")

        names = {"http-chunk-size-large", "mcp-get-precondition"}
        partial = [*base, "--fixture-case", "http-chunk-size-large", "--fixture-case", "mcp-get-precondition"]
        expect(partial, 0, names, names, "Runtime-dependent coverage unavailable")
        print("Partial runtime control emitted one summary for the requested cases.", flush=True)
        expect([*base, "--fixture-case", "unknown-regression-case"], 1,
               {"unknown-regression-case"}, set(), "Unknown fixture cases")
        sidecar = http_dir / "http-chunk-size-large.result.json"
        original = sidecar.read_bytes()
        sidecar.unlink()
        expect(partial, 1, names, {"mcp-get-precondition"}, "Missing observed connection-end metadata")
        sidecar.write_bytes(b'{"closed":false,' + original.lstrip()[1:])
        expect(partial, 1, names, {"mcp-get-precondition"}, "Duplicate JSON key 'closed'")
        print("[PASS] W3 duplicate HTTP connection-end metadata key rejected.", flush=True)
        for label, metadata_bytes, diagnostic in (
            ("metadata-nonfinite", original.replace(b'"socket_error":', b'"socket_error": NaN, "_old":', 1),
             "Non-finite JSON constant NaN"),
            ("metadata-bom", b"\xef\xbb\xbf" + original, "JSON must omit the UTF-8 BOM"),
            ("metadata-utf16", original.decode("utf-8").encode("utf-16"), "Malformed connection-end metadata"),
        ):
            sidecar.write_bytes(metadata_bytes)
            expect(partial, 1, names, {"mcp-get-precondition"}, diagnostic)
            print(f"[PASS] W4 {label}", flush=True)
        sidecar.write_bytes(original)
        response_path = http_dir / "http-chunk-size-large.response.bin"
        response_path.write_bytes(response_path.read_bytes() + b"\r\n")
        expect(partial, 1, names, {"mcp-get-precondition"}, "does not bind")

        # A specifically omitted directory must fail before replay; report the
        # exact complete expectation even if a selection attempts to narrow it.
        expect(["--require-complete-runtime"], 1, COMPLETE_RUNTIME_CASES, set(),
               "capture directory not supplied")
        expect(["--mcp-capture-directory", str(mcp_dir), "--require-complete-runtime"], 1,
               COMPLETE_RUNTIME_CASES, {"mcp-get-precondition"}, "Missing provider-input")
        expect([*partial, "--require-complete-runtime"], 1, COMPLETE_RUNTIME_CASES, set(),
               "must match the registered case set")

        stem = "mcp18-2025-06-18-invalid-json"
        rejection_case = f"{stem}-rejection"
        request_path = mcp_dir / f"{stem}.request.bin"
        version_header = b"Mcp-Protocol-Version: 2025-06-18\r\n"
        rejection_request = (b"POST /mcp HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1\r\n"
                             + version_header + b"\r\n{")
        request_path.write_bytes(rejection_request)
        error = {"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": "Invalid JSON body"}}
        response_path = mcp_dir / f"{stem}.response.bin"
        def fixed_response(body):
            return b"HTTP/1.1 400 Bad Request\r\nContent-Length: %d\r\n\r\n" % len(body) + body

        response_json = json.dumps(error).encode("ascii")
        response_path.write_bytes(fixed_response(response_json))
        rejection_sidecar = mcp_dir / f"{stem}.rejection.json"
        evidence = {"version": "2025-06-18", "request": "{", "response": error}
        rejection_sidecar.write_text(json.dumps(evidence), encoding="ascii")
        selected = [*base, "--fixture-case", rejection_case]
        expect(selected, 0, {rejection_case}, {rejection_case}, "1 passed, 0 failed, 0 missing")
        evidence["version"] = "2024-11-05"
        rejection_sidecar.write_text(json.dumps(evidence), encoding="ascii")
        expect(selected, 1, {rejection_case}, set(), "does not match registered fixture revision")
        evidence["version"] = "2025-06-18"
        rejection_sidecar.write_text(json.dumps(evidence), encoding="ascii")
        request_path.write_bytes(request_path.read_bytes().replace(b"2025-06-18", b"2024-11-05"))
        expect(selected, 1, {rejection_case}, set(), "does not match recorded Mcp-Protocol-Version")
        print("MCP rejection revision controls passed (sidecar-only swap and request-header mismatch).", flush=True)
        request_path.write_bytes(rejection_request)

        response_path.write_bytes(fixed_response(json.dumps(dict(error, id=True)).encode("ascii")))
        typed_evidence = dict(evidence, response=dict(error, id=1))
        rejection_sidecar.write_text(json.dumps(typed_evidence), encoding="ascii")
        expect(selected, 1, {rejection_case}, set(), "does not match the original byte files")
        print("[PASS] W3 typed JSON mismatch rejected.", flush=True)

        response_path.write_bytes(fixed_response(response_json))
        sidecar_json = json.dumps(evidence)
        rejection_sidecar.write_text('{"version": "2024-11-05", ' + sidecar_json[1:], encoding="ascii")
        expect(selected, 1, {rejection_case}, set(), "Duplicate JSON key 'version' in MCP rejection sidecar")
        print("[PASS] W3 duplicate MCP rejection sidecar key rejected.", flush=True)

        rejection_sidecar.write_text(sidecar_json, encoding="ascii")
        response_path.write_bytes(fixed_response(b'{"id":1,' + response_json[1:]))
        expect(selected, 1, {rejection_case}, set(), "Duplicate JSON key 'id' in recorded MCP rejection response")
        print("[PASS] W3 duplicate recorded response JSON key rejected.", flush=True)
        response_path.write_bytes(fixed_response(response_json))

        request_path.write_bytes(rejection_request.replace(version_header, version_header * 2))
        expect(selected, 1, {rejection_case}, set(), "Duplicate Mcp-Protocol-Version headers")
        print("[PASS] W3 duplicate Mcp-Protocol-Version header rejected.", flush=True)
        request_path.write_bytes(rejection_request.replace(version_header, b""))
        expect(selected, 1, {rejection_case}, set(), "Missing Mcp-Protocol-Version header")
        print("[PASS] W3 missing Mcp-Protocol-Version header rejected.", flush=True)

        request_path.write_bytes(rejection_request)
        nested = dict(error, error=dict(error["error"], data={"values": ["NUMBER"]}))
        nested_response = json.dumps(nested).encode("ascii")
        nested_sidecar = json.dumps(dict(evidence, response=nested)).encode("ascii")
        for label, wire_value, sidecar_value, diagnostic in (
            ("nested-float-precision-loss", b"100000000000000000000.0", b"100000000000000000001.0",
             "does not match the original byte files"),
            ("nested-float-overflow", b"1e400", b"1e500", "does not match the original byte files"),
            ("nested-integer-decimal", b"1", b"1.0", "does not match the original byte files"),
            ("non-json-infinity-wire", b"Infinity", b"0", "Non-finite JSON constant Infinity in recorded"),
        ):
            rejection_sidecar.write_bytes(nested_sidecar.replace(b'"NUMBER"', sidecar_value))
            response_path.write_bytes(fixed_response(nested_response.replace(b'"NUMBER"', wire_value)))
            expect(selected, 1, {rejection_case}, set(), diagnostic)
            print(f"[PASS] W4 {label}", flush=True)

        rejection_sidecar.write_text(sidecar_json, encoding="ascii")
        status_line = b"HTTP/1.1 400 \r\n"
        length = b"Content-Length: %d\r\n" % len(response_json)
        chunked = status_line + b"Transfer-Encoding: chunked\r\n"
        chunks = (b'%x; source="fixture"\r\n' % len(response_json) + response_json
                  + b"\r\n0\r\nAccept-Ranges: bytes\r\n\r\n")
        for wire in (status_line + length + b"content-length: 0%d\r\n\r\n" % len(response_json) + response_json,
                     chunked + b"\r\n" + chunks):
            response_path.write_bytes(wire)
            expect(selected, 0, {rejection_case}, {rejection_case}, "1 passed, 0 failed, 0 missing")
        print("[PASS] W4 valid fixed-length and chunked response framing", flush=True)

        for label, wire, diagnostic in (
            ("utf16-wire-response", fixed_response(response_json.decode("ascii").encode("utf-16")), "utf-8"),
            ("bom-wire-response", fixed_response(b"\xef\xbb\xbf" + response_json), "JSON must omit the UTF-8 BOM"),
            ("utf32-wire-response", fixed_response(response_json.decode("ascii").encode("utf-32")), "utf-8"),
            ("response-header-name-whitespace", status_line + b"X-Fixture : value\r\n\r\n" + response_json,
             "Invalid HTTP header field line"),
            ("response-header-bare-lf", status_line + b"X-Fixture: value\n\r\n\r\n" + response_json,
             "Invalid HTTP header field line"),
            ("response-truncated-http-body", status_line + length + b"\r\n" + response_json[:-1],
             "body length does not match Content-Length"),
            ("response-overlong-http-body", status_line + length + b"\r\n" + response_json + b" ",
             "body length does not match Content-Length"),
            ("response-conflicting-length", status_line + length + b"Content-Length: 0\r\n\r\n" + response_json,
             "Conflicting HTTP response Content-Length"),
            ("response-invalid-length", status_line + b"Content-Length: +1\r\n\r\n" + response_json,
             "Invalid HTTP response Content-Length"),
            ("response-invalid-start", b"HTTP/1.1 400\r\n\r\n" + response_json, "Invalid HTTP/1.1 status line"),
            ("response-wrong-status", b"HTTP/1.1 200 OK\r\n\r\n" + response_json, "Unexpected HTTP rejection status"),
            ("response-other-4xx", b"HTTP/1.1 406 \r\n\r\n" + response_json, "Unexpected HTTP rejection status"),
            ("response-coding-and-length", chunked + length + b"\r\n" + chunks, "both Transfer-Encoding and Content-Length"),
            ("response-incomplete-chunks", chunked + b"\r\n" + chunks[:-2], "Invalid HTTP chunked trailer terminator"),
            ("response-extra-chunk-bytes", chunked + b"\r\n" + chunks + b"x", "Invalid HTTP chunked trailer terminator"),
        ):
            response_path.write_bytes(wire)
            expect(selected, 1, {rejection_case}, set(), diagnostic)
            print(f"[PASS] W4 {label}", flush=True)

        response_path.write_bytes(fixed_response(response_json))
        for label, wire, diagnostic in (
            ("header-name-whitespace", rejection_request.replace(b"Host:", b"Host :"), "Invalid HTTP header field line"),
            ("header-continuation", rejection_request.replace(version_header, version_header + b"\tcontinued\r\n"),
             "Invalid HTTP header field line"),
            ("request-head-invalid-start", rejection_request.replace(b"POST", b"PO(ST"), "Invalid HTTP/1.1 request line"),
            ("request-head-invalid-target", rejection_request.replace(b"/mcp", b"/bad%zz"), "Invalid HTTP/1.1 request line"),
        ):
            request_path.write_bytes(wire)
            expect(selected, 1, {rejection_case}, set(), diagnostic)
            print(f"[PASS] W4 {label}", flush=True)

        content_length = b"Content-Length: 1\r\n"
        request_path.write_bytes(rejection_request)
        rejection_sidecar.write_text(sidecar_json, encoding="ascii")
        expect(selected, 0, {rejection_case}, {rejection_case}, "1 passed, 0 failed, 0 missing")
        print("[PASS] W6 syntactically invalid request JSON without BOM accepted as rejection evidence", flush=True)

        for path, wire, message in (
            (request_path, rejection_request, "requests"),
            (response_path, fixed_response(response_json), "responses"),
        ):
            for field in (b"Content-Encoding: gzip", b"cOnTeNt-EnCoDiNg:"):
                path.write_bytes(wire.replace(b"\r\n\r\n", b"\r\n" + field + b"\r\n\r\n", 1))
                expect(selected, 1, {rejection_case}, set(),
                       f"Content-Encoding is not supported in recorded MCP rejection {message}")
            path.write_bytes(wire)
            print(f"[PASS] W7 Content-Encoding rejected in recorded MCP rejection {message}", flush=True)

        for label, bom, encoding in (
            ("UTF-8", b"\xef\xbb\xbf", "UTF-8"),
            ("UTF-16 LE", b"\xff\xfe", "UTF-16"),
            ("UTF-16 BE", b"\xfe\xff", "UTF-16"),
            ("UTF-32 LE", b"\xff\xfe\x00\x00", "UTF-32"),
            ("UTF-32 BE", b"\x00\x00\xfe\xff", "UTF-32"),
        ):
            request_body = bom + b"{"
            request_path.write_bytes(rejection_request.replace(
                content_length, b"Content-Length: %d\r\n" % len(request_body)
            ).removesuffix(b"{") + request_body)
            sidecar_request = "\ufeff{" if encoding == "UTF-8" else "{"
            rejection_sidecar.write_text(json.dumps(dict(evidence, request=sidecar_request)), encoding="ascii")
            expect(selected, 1, {rejection_case}, set(), f"{encoding} BOM in recorded MCP rejection request")
            print(f"[PASS] W6 leading {label} BOM in rejection request body rejected", flush=True)

        request_path.write_bytes(rejection_request)
        rejection_sidecar.write_text(json.dumps(dict(evidence, request="\ufeff{")), encoding="ascii")
        expect(selected, 1, {rejection_case}, set(), "Leading U+FEFF in MCP rejection sidecar request")
        print("[PASS] W6 leading U+FEFF in rejection sidecar request rejected", flush=True)

        rejection_sidecar.write_text(sidecar_json, encoding="ascii")
        response_path.write_bytes(fixed_response(b"\xef\xbb\xbf" + response_json))
        expect(selected, 1, {rejection_case}, set(), "UTF-8 BOM in recorded MCP rejection response")
        print("[PASS] W6 leading UTF-8 BOM in rejection response body rejected", flush=True)
        response_path.write_bytes(fixed_response(response_json))

        request_coding = b"Transfer-Encoding: chunked\r\n"
        request_chunks = b"1\r\n{\r\n0\r\n\r\n"
        chunked_request = rejection_request.replace(content_length, request_coding).removesuffix(b"{") + request_chunks
        for label, wire, diagnostic in (
            ("truncated-request-content-length", rejection_request.replace(content_length, b"Content-Length: 2\r\n"),
             "HTTP request body length does not match Content-Length"),
            ("trailing-fixed-request-bytes", rejection_request + b" ", "HTTP request body length does not match Content-Length"),
            ("unframed-request-body", rejection_request.replace(content_length, b""),
             "HTTP request without framing must have zero body octets"),
            ("invalid-request-content-length", rejection_request.replace(content_length, b"Content-Length: 1,\r\n"),
             "Invalid HTTP request Content-Length"),
            ("conflicting-request-content-length", rejection_request.replace(content_length, b"Content-Length: 1, 2\r\n"),
             "Conflicting HTTP request Content-Length"),
            ("request-transfer-encoding-with-content-length", rejection_request.replace(content_length, content_length + request_coding),
             "HTTP request has both Transfer-Encoding and Content-Length"),
            ("truncated-chunked-request", chunked_request[:-2], "Invalid HTTP chunked trailer terminator"),
        ):
            request_path.write_bytes(wire)
            expect(selected, 1, {rejection_case}, set(), diagnostic)
            print(f"[PASS] W5 {label}", flush=True)

        request_path.write_bytes(rejection_request.replace(content_length, b"Content-Length: 01, 1\r\n" + content_length))
        expect(selected, 0, {rejection_case}, {rejection_case}, "1 passed, 0 failed, 0 missing")
        print("[PASS] W5 identical request content-length values", flush=True)

        for wire, diagnostic in (
            (rejection_request.replace(b"POST ", b"GET ", 1), "must use POST"),
            (rejection_request.replace(b"POST ", b"HEAD ", 1), "must use POST"),
            (rejection_request.replace(b"HTTP/1.1", b"HTTP/1.0", 1), "Invalid HTTP/1.1 request line"),
            (rejection_request.replace(b"Host: localhost\r\n", b""), "exactly one Host field"),
            (rejection_request.replace(b"Host: localhost\r\n", b"Host: localhost\r\nhOsT: localhost\r\n"),
             "exactly one Host field"),
        ):
            request_path.write_bytes(wire)
            expect(selected, 1, {rejection_case}, set(), diagnostic)
        print("[PASS] W7-R1-06 recorded rejection method, version, and Host cardinality", flush=True)

        for host in (b"example.test", b"192.0.2.10:80", b"[2001:db8::1]", b"[::ffff:192.0.2.10]:443",
                     b"example%2Etest:00080"):
            request_path.write_bytes(rejection_request.replace(b"Host: localhost", b"Host: " + host))
            expect(selected, 0, {rejection_case}, {rejection_case}, "1 passed, 0 failed, 0 missing")
        for host in (b"", b"example.test, other.test", b"example.test,other.test", b"example\ttest",
                     b"user@example.test", b"example.test/path", b"example.test:abc",
                     b"example%xx.test", b"[2001:db8::g]", b"[2001:db8::1", b"2001:db8::1"):
            request_path.write_bytes(rejection_request.replace(b"Host: localhost", b"Host: " + host))
            expect(selected, 1, {rejection_case}, set(), "Invalid HTTP/1.1 Host field")
        request_path.write_bytes(rejection_request)
        print("[PASS] W8-R1-06 recorded rejection Host field syntax", flush=True)

        for host in (b"[v1.example]:80", b"[VAb.abc_~!$&'()*+,;=:-]"):
            request_path.write_bytes(rejection_request.replace(b"Host: localhost", b"Host: " + host))
            expect(selected, 0, {rejection_case}, {rejection_case}, "1 passed, 0 failed, 0 missing")
        for host in (b"[v.example]", b"[vx.example]", b"[v1.]", b"[v1example]", b"[v1.ex%61mple]",
                     b"[v1.ex@mple]", b"[v1.example]:abc", b"v1.example]"):
            request_path.write_bytes(rejection_request.replace(b"Host: localhost", b"Host: " + host))
            expect(selected, 1, {rejection_case}, set(), "Invalid HTTP/1.1 Host field")
        request_path.write_bytes(rejection_request)
        print("[PASS] W9-R1-03 recorded rejection Host accepts valid IPvFuture literals", flush=True)

        for host in (b"example.test:", b"192.0.2.10:", b"[2001:db8::1]:", b"[v1.example]:"):
            request_path.write_bytes(rejection_request.replace(b"Host: localhost", b"Host: " + host))
            expect(selected, 0, {rejection_case}, {rejection_case}, "1 passed, 0 failed, 0 missing")
        request_path.write_bytes(rejection_request)
        print("[PASS] W10-R1-05 recorded Host accepts empty ports", flush=True)

        for status in (100, 199, 204, 304):
            assert rejection_response_body({b"content-length": [b"10"]}, b"", response_path, b"GET", status) == b""
            try:
                rejection_response_body({}, b"{}", response_path, b"GET", status)
            except VerificationError as error:
                assert "HTTP response must have zero body octets" in str(error)
            else:
                raise VerificationError(f"HTTP status {status} permitted response body bytes.")
        assert rejection_response_body({b"transfer-encoding": [b"chunked"]}, b"", response_path, b"HEAD", 400) == b""
        print("[PASS] W5 bodyless response status and HEAD framing", flush=True)

        request_path.write_bytes(chunked_request)
        response_path.write_bytes(chunked + b"\r\n" + chunks)
        expect(selected, 0, {rejection_case}, {rejection_case}, "1 passed, 0 failed, 0 missing")
        print("[PASS] W5 valid chunked request and response bodies", flush=True)
        response_path.write_bytes(chunked + b"\r\n" + chunks[:-2])
        expect(selected, 1, {rejection_case}, set(), "Invalid HTTP chunked trailer terminator")
        print("[PASS] W5 truncated chunked response rejected", flush=True)

        response_path.write_bytes(chunked + b"\r\n" + chunks)
        for path, wire in ((request_path, chunked_request), (response_path, chunked + b"\r\n" + chunks)):
            for field in sorted(_PROHIBITED_TRAILER_FIELDS):
                path.write_bytes(wire[:-2] + field.title() + b": value\r\n\r\n")
                expect(selected, 1, {rejection_case}, set(),
                       f"HTTP trailer contains prohibited fields ({field.decode('ascii')})")
            path.write_bytes(wire[:-2] + b"X-Fixture: value\r\n\r\n")
            expect(selected, 1, {rejection_case}, set(), "HTTP trailer contains prohibited fields (x-fixture)")
            path.write_bytes(wire)
        print("[PASS] W7-R1-07 Content-Encoding rejected in request and response trailers", flush=True)
        print("[PASS] W9-R1-02 prohibited fields rejected in recorded request and response trailers", flush=True)
        response_path.write_bytes(chunked + b"\r\n" + chunks[:-2] + b'ETag: "fixture"\r\n\r\n')
        expect(selected, 0, {rejection_case}, {rejection_case}, "1 passed, 0 failed, 0 missing")
        print("[PASS] W10-R1-04 recorded negotiation trailers rejected and ETag accepted", flush=True)

        request_path.write_bytes(rejection_request)
        response_path.write_bytes(status_line + b"Connection: close\r\n\r\n" + response_json)
        expect(selected, 1, {rejection_case}, set(), "requires bound clean connection-end evidence")
        print("[PASS] W5 missing connection-end evidence rejected", flush=True)
        metadata_path = mcp_dir / f"{stem}.result.json"
        metadata = {"closed": True, "eof": True, "socket_error": 0,
                    "request_sha256": capture_sha256(request_path), "response_sha256": capture_sha256(response_path)}
        metadata_path.write_text(json.dumps(dict(metadata, eof=False, socket_error=104)), encoding="ascii")
        expect(selected, 1, {rejection_case}, set(), "requires bound clean connection-end evidence")
        print("[PASS] W5 terminal socket error does not establish completion", flush=True)
        metadata_path.write_text(json.dumps(metadata), encoding="ascii")
        expect(selected, 0, {rejection_case}, {rejection_case}, "1 passed, 0 failed, 0 missing")
        print("[PASS] W5 bound clean EOF accepted", flush=True)
        response_path.write_bytes(response_path.read_bytes() + b" ")
        expect(selected, 1, {rejection_case}, set(), "Connection-end metadata does not bind")
        print("[PASS] W5 stale connection-end evidence rejected", flush=True)
    print("Complete-runtime orchestration controls passed.", flush=True)


def live_response_regression(captures, run_checker):
    @contextmanager
    def stub_post(address, method, *args, **kwargs):
        headers = Message()
        headers["cOnTeNt-EnCoDiNg"] = "gzip"
        is_sse = method == "subscriptions/listen"
        headers["Content-Type"] = "text/event-stream" if is_sse else "application/json"
        body = io.BytesIO(b'data: {"method":"notifications/tasks","params":{"status":"completed"}}\n\n'
                          if is_sse else b'{"result":{"resultType":"task","taskId":"stub"}}')
        response = SimpleNamespace(status=200, version=11, headers=headers, fp=body)
        yield response, SimpleNamespace(settimeout=lambda _: None), time.monotonic() + HTTP_TIMEOUT

    with patch(f"{__name__}.post", stub_post):
        for capture, argument, method in (
            (discovery_capture, captures, "server/discover"),
            (subscription_frames, "{}", "subscriptions/listen"),
            (task_subscription_capture, captures / "task.json", "tools/call"),
        ):
            try:
                capture("unused", argument)
            except VerificationError as error:
                assert str(error) == f"Content-Encoding is not supported in the live {method} response.", str(error)
            else:
                raise VerificationError(f"{capture.__name__} accepted a Content-Encoding header.")
            print(f"[PASS] W7 Content-Encoding rejected by {capture.__name__}", flush=True)

    for chunks, expected in (
        ([b"\xef\xbb\xbfdata: {}\r", b"\n", b"\n"], ["data: {}", ""]),
        ([b"data: {}\r", b"", b"\n", b"\n"], ["data: {}", ""]),
        ([b"\xef", b"\xbb", b"\xbfdata: {}\r", b"\n", b"\n"], ["data: {}", ""]),
        ([b"data: {}\r", b"\n\n"], ["data: {}", ""]),
        ([b"data: {}\r\n", b"\n"], ["data: {}", ""]),
        ([b"data: a\r", b"\r\n"], ["data: a", ""]),
    ):
        assert list(sse_lines(chunks)) == expected, repr(chunks)
    print("[PASS] W7 SSE split-CRLF delimiter preserved in six boundary cases", flush=True)


    terminal = b'{"method":"notifications/tasks","params":{"status":"completed"}}'
    task_handle = b'{"result":{"resultType":"task","taskId":"stub"}}'
    default_responses = {
        "tools/call": (b"Content-Type: application/json\r\n", task_handle),
        "subscriptions/listen": (b"Content-Type: text/event-stream\r\n", b"data: " + terminal + b"\n\n"),
    }

    def wire(head, body, status_line=b"HTTP/1.1 200 OK\r\n"):
        return status_line + head + b"\r\n" + body

    def probe(capture, argument, method, headers, body, diagnostic=None, *, status_line=b"HTTP/1.1 200 OK\r\n"):
        transport = SimpleNamespace(settimeout=lambda _: None)

        def request(verb, target, payload, request_headers):
            called_method = request_headers["Mcp-Method"]
            response_wire = (wire(headers, body, status_line) if called_method == method
                             else wire(*default_responses[called_method]))
            transport.makefile = lambda _: io.BytesIO(response_wire)

        connection = SimpleNamespace(sock=transport, connect=lambda: None, request=request, close=lambda: None)
        with patch.object(http.client, "HTTPConnection", return_value=connection):
            try:
                result = capture(endpoint("http://example.test/mcp"), argument)
            except VerificationError as error:
                if diagnostic is None or diagnostic not in str(error):
                    raise
            else:
                if diagnostic is not None:
                    raise VerificationError(f"{capture.__name__} accepted a response expected to fail: {diagnostic}.")
                return result

    json_type = b"Content-Type: application/json\r\n"
    sse_type = b"Content-Type: text/event-stream\r\n"
    chunked = b"Transfer-Encoding: chunked\r\n"
    for headers, body, diagnostic in (
        (b"Content-Length: 2\r\n", b"{}", None),
        (b"Content-Length: 3\r\n", b"{}", "Content-Length bytes missing"),
        (b"Content-Length: 02\r\n", b"{}", None),
        (b"Content-Length: 002, 02\r\nContent-Length: 2\r\n", b"{}", None),
        (b"Content-Length: 2\r\nContent-Length: 3\r\n", b"{}", "Conflicting HTTP Content-Length"),
        (b"Content-Length: 2, 3\r\n", b"{}", "Conflicting HTTP Content-Length"),
        (b"Content-Length: +2\r\n", b"{}", "Invalid HTTP Content-Length"),
        (b"Content-Length: -2\r\n", b"{}", "Invalid HTTP Content-Length"),
        (b"Content-Length: \t\r\n", b"{}", "Invalid HTTP Content-Length"),
        (b"Content-Length: 2x\r\n", b"{}", "Invalid HTTP Content-Length"),
        (chunked + b"Content-Length: 2\r\n", b"", "both Transfer-Encoding and Content-Length"),
        (b"Transfer-Encoding: gzip\r\n", b"", "Unsupported HTTP transfer coding"),
        (chunked, b"2\r\n{}\r\n0\r\n\r\n", None),
        (chunked, b"2\r\n{}\r\n0\r\nContent-Digest: sha-256=:YQ==:\r\n\r\n", None),
        (chunked, b"2\r\n{}\r\n", "chunked size line"),
        (chunked, b"2\r\n{}\r\n0\r\n", "chunked trailer terminator"),
        (chunked, b"2\r\n{}\r\n0\r\nX-Example: value\r\n", "chunked trailer terminator"),
    ):
        found = probe(discovery_capture, captures, "server/discover", json_type + headers, body, diagnostic)
        if found:
            assert found[0].read_bytes() == b"{}"

    for field in sorted(_PROHIBITED_TRAILER_FIELDS):
        body = b"2\r\n{}\r\n0\r\n" + field.title() + b": value\r\n\r\n"
        probe(discovery_capture, captures, "server/discover", json_type + chunked, body,
              f"HTTP trailer contains prohibited fields ({field.decode('ascii')})")
    print("[PASS] W9-R1-02 prohibited fields rejected in live response trailers", flush=True)
    found = probe(discovery_capture, captures, "server/discover", json_type + chunked,
                  b'2\r\n{}\r\n0\r\nETag: "fixture"\r\n\r\n')
    assert found[0].read_bytes() == b"{}"
    print("[PASS] W10-R1-04 live negotiation trailers rejected and ETag accepted", flush=True)

    transport = SimpleNamespace(settimeout=lambda _: None)
    deadline = time.monotonic() + HTTP_TIMEOUT
    with io.BytesIO(wire(json_type + b"Content-Length: 3\r\n", b"{}")) as stream:
        response = read_live_response_head(stream, transport, deadline, "server/discover")
        with patch.object(stream, "read1", side_effect=http.client.IncompleteRead(b"{}", 1)):
            try:
                list(response_chunks(response, transport, deadline, "server/discover"))
            except VerificationError as error:
                assert "Incomplete HTTP body" in str(error), str(error)
            else:
                raise VerificationError("HTTP IncompleteRead escaped detection.")
    probe(task_subscription_capture, captures / "task.json", "tools/call", json_type + chunked,
          b"%x\r\n%s\r\n0\r\n" % (len(task_handle), task_handle), "chunked trailer terminator")
    print("[PASS] W7-R1-01 exact live body framing and complete chunk trailers", flush=True)
    print("[PASS] W8-R1-03 live decimal Content-Length and conflicting value checks", flush=True)

    for malformed in (b"Invalid Field: bad\r\n", b"X-Fixture : bad\r\n", b"X-Fixture: bad\x00\r\n",
                      b"\tcontinued\r\n"):
        probe(discovery_capture, captures, "server/discover", malformed + json_type + b"Content-Length: 2\r\n",
              b"{}", "Invalid HTTP header field line")
    probe(discovery_capture, captures, "server/discover", json_type + b"X-Fixture: bad\n", b"{}",
          "Incomplete or invalid HTTP header section")
    defect_headers = http.client.parse_headers(io.BytesIO(b"Invalid Field: bad\r\n" + json_type + b"\r\n"))
    assert defect_headers.defects
    with patch.object(http.client, "parse_headers", return_value=defect_headers):
        probe(discovery_capture, captures, "server/discover", json_type, b"{}", "HTTP header parsing defects")
    print("[PASS] W8-R1-02 raw live header syntax and parser defects", flush=True)

    http10 = b"HTTP/1.0 200 OK\r\n"
    probe(discovery_capture, captures, "server/discover", json_type + b"Content-Length: 2\r\n", b"{}",
          status_line=http10)
    probe(discovery_capture, captures, "server/discover", json_type + chunked, b"2\r\n{}\r\n0\r\n\r\n",
          "HTTP/1.0 response has Transfer-Encoding", status_line=http10)
    print("[PASS] W8-R1-04 HTTP/1.0 transfer coding rejected", flush=True)

    hints = b"HTTP/1.1 103 Early Hints\r\nLink: </example>; rel=preload\r\n\r\n"
    interim = b"HTTP/1.1 100 Continue\r\n\r\n" + hints + b"HTTP/1.1 200 OK\r\n"
    found = probe(discovery_capture, captures, "server/discover", json_type + b"Content-Length: 2\r\n", b"{}",
                  status_line=interim)
    assert found[0].read_bytes() == b"{}"
    probe(discovery_capture, captures, "server/discover", json_type, b"{}", "Invalid HTTP header field line",
          status_line=hints.replace(b"Link:", b"Link :") + b"HTTP/1.1 200 OK\r\n")
    probe(discovery_capture, captures, "server/discover", json_type, b"", "Discovery returned HTTP 101",
          status_line=hints + b"HTTP/1.1 101 Switching Protocols\r\n")
    probe(discovery_capture, captures, "server/discover", json_type + b"Content-Length: 2\r\n", b"",
          "Discovery returned HTTP 304", status_line=b"HTTP/1.1 304 Not Modified\r\n")
    print("[PASS] W8-R1-05 informational header sections checked before final response", flush=True)

    plain_type = b"Content-Type: text/plain\r\n"
    for capture, argument, method, headers, body in (
        (discovery_capture, captures, "server/discover", json_type, b"{}"),
        (subscription_frames, "{}", "subscriptions/listen", sse_type, b"data: " + terminal + b"\n\n"),
        (task_subscription_capture, captures / "task.json", "tools/call", json_type, task_handle),
        (task_subscription_capture, captures / "task.json", "tasks/get", json_type, b"{}"),
    ):
        probe(capture, argument, method, headers + plain_type, body, f"Content-Type in live {method} response")
    probe(task_subscription_capture, captures / "task.json", "tools/call", plain_type,
          task_handle, "Content-Type in live tools/call response")
    probe(task_subscription_capture, captures / "task.json", "tasks/get", plain_type,
          b"{}", "Content-Type in live tasks/get response")
    probe(discovery_capture, captures, "server/discover", json_type + json_type, b"{}")
    probe(discovery_capture, captures, "server/discover",
          b"Content-Type: application/json; charset=utf-8, text/plain\r\n", b"{}", "Invalid Content-Type")
    print("[PASS] W7-R1-02 all live Content-Type field lines checked", flush=True)

    frames = probe(subscription_frames, "{}", "subscriptions/listen", sse_type,
                   b"data\ndata:\ndata:  " + terminal + b"\n\n")
    assert frames == ["\n\n " + terminal.decode("ascii")], frames
    event = b"data: " + terminal + b"\n\n"
    chunk = b"%x\r\n%s\r\n" % (len(event), event)
    frames = probe(subscription_frames, "{}", "subscriptions/listen", sse_type + chunked,
                   chunk + b"0\r\nAccept-Ranges: bytes\r\n\r\n")
    assert frames == [terminal.decode("ascii")], frames
    length = b"Content-Length: %d\r\n"
    frames = probe(subscription_frames, "{}", "subscriptions/listen", sse_type + length % (len(event) + 2),
                   event + b":\n")
    assert frames == [terminal.decode("ascii")], frames
    for framing, body, diagnostic in (
        (length % (len(event) + 1), event, "Content-Length bytes missing"),
        (chunked, chunk, "chunked size line"),
        (chunked, chunk + b"0\r\n", "chunked trailer terminator"),
        (chunked, chunk + b"0\r\nX-Fixture: complete\r\n", "chunked trailer terminator"),
        (chunked, chunk + b"0\r\nInvalid Field: value\r\n\r\n", "Invalid HTTP header field line"),
    ):
        probe(subscription_frames, "{}", "subscriptions/listen", sse_type + framing, body, diagnostic)
    print("[PASS] W8-R1-01 terminal SSE still requires complete HTTP framing", flush=True)
    print("[PASS] W7-R1-03 colonless and empty SSE data fields, with one ASCII space removed", flush=True)

    def check_framed_subscription(payload, diagnostic=None):
        parts = (payload[:len(event) - 1], payload[len(event) - 1:])
        chunk_body = b"".join(b"%x\r\n%s\r\n" % (len(part), part) for part in parts) + b"0\r\n\r\n"
        for framing, body in ((length % len(payload), payload), (chunked, chunk_body)):
            yield probe(subscription_frames, "{}", "subscriptions/listen", sse_type + framing, body, diagnostic)

    for status in (b"completed", b"failed", b"cancelled"):
        status_frame = terminal.replace(b"completed", status)
        stream = b"data: " + status_frame + b"\n\ndata: {}\n\ndata: []\n\ndata: {"
        for frames in check_framed_subscription(stream):
            assert frames == [status_frame.decode("ascii"), "{}", "[]"], frames
    frame_context = "Invalid JSON in subscriptions/listen frame 2"
    for payload, diagnostic in ((b"{", frame_context), (b'{"n":NaN}', f"{frame_context}: Non-finite JSON constant"),
                                (b'{"n":0,"n":1}', f"{frame_context}: Duplicate JSON key")):
        for _ in check_framed_subscription(event + b"data: " + payload + b"\n\n", diagnostic):
            pass
    print("[PASS] W9-R1-01 complete post-terminal SSE events dispatched and validated in both framings", flush=True)

    named = b"event: review-status\n" + event
    for _ in check_framed_subscription(named, "closed before the terminal task status"):
        pass
    for dispatch in (event, b"event: message\n" + event, b"event: other\nevent:\n" + event,
                     b"event: other\n\n" + event):
        for frames in check_framed_subscription(named + dispatch + b"event: other\ndata: text\n\n"):
            assert frames == [terminal.decode("ascii")], frames
    print("[PASS] W10-R1-06 only SSE message events can satisfy or enter the task capture", flush=True)

    prefix = "fixture-task"
    owner = f"{prefix}-listen"
    filters = {"taskIds": ["stub"]}
    metadata = {"io.modelcontextprotocol/subscriptionId": owner}
    capabilities = {"extensions": {"io.modelcontextprotocol/tasks": {}}}
    task = {"taskId": "stub", "createdAt": "2026-01-01T00:00:00.000Z",
            "lastUpdatedAt": "2026-01-01T00:00:00.000Z", "ttlMs": None}
    acknowledged = {"jsonrpc": "2.0", "method": "notifications/subscriptions/acknowledged",
                    "params": {"notifications": filters, "_meta": metadata}}
    cancelled = {"jsonrpc": "2.0", "method": "notifications/tasks",
                 "params": {**task, "status": "cancelled", "_meta": metadata}}
    stream = b"".join(b"data: " + json.dumps(message).encode("ascii") + b"\n\n"
                      for message in (acknowledged, cancelled, {}))
    capture = captures / "post-terminal-task.json"
    for frames in check_framed_subscription(stream):
        capture.write_text(json.dumps({
            "requestPrefix": prefix,
            "start": json.dumps({"jsonrpc": "2.0", "id": f"{prefix}-start",
                                 "result": {**task, "status": "working", "resultType": "task"}}),
            "listen": mcp_request("subscriptions/listen", owner, {"notifications": filters}, capabilities),
            "frames": frames,
        }), encoding="ascii")
        result = run_checker("CheckTaskSubscription", capture, capture_output=True)
        assert result.returncode and "Unexpected event after the captured terminal status." in result.stderr, result
    print("[PASS] W9-R1-01 Lean rejects the captured post-terminal SSE event in both framings", flush=True)

    assert list(sse_lines([b"\xef", b"", b"\xbb", b"\xbf: \xff\r", b"", b"\n", b"\n"])) == [": \ufffd", ""]
    assert list(sse_lines([b": \xe2", b"", b"\x82", b"\xac\r", b"\n"])) == [": \u20ac"]
    assert list(sse_lines([b"\xef\xbb\xbf\xef\xbb\xbfdata: {}\n"])) == ["\ufeffdata: {}"]
    frames = probe(subscription_frames, "{}", "subscriptions/listen", sse_type,
                   b": \xff\ndata: " + terminal + b"\n\n")
    assert frames == [terminal.decode("ascii")], frames
    print("[PASS] W7-R1-04 SSE replacement decoding with split BOM, code points, and CRLF", flush=True)

    for payload, diagnostic in ((b"[]", "Expected a JSON object"), (b"null", "Expected a JSON object"),
                                (b'{"method":"notifications/tasks","params":[]}', "for params")):
        probe(subscription_frames, "{}", "subscriptions/listen", sse_type, b"data: " + payload + b"\n\n",
              f"{diagnostic} in subscriptions/listen frame 1")
    for method in ("tools/call", "tasks/get"):
        probe(task_subscription_capture, captures / "task.json", method, json_type, b"[]",
              f"Expected a JSON object in live {method} response")
    print("[PASS] W7-R1-05 JSON object and params shape checked before lookup", flush=True)

    for payload, diagnostic in (
        (b'{"value": NaN}', "Non-finite JSON constant NaN"),
        (b'{"value": Infinity}', "Non-finite JSON constant Infinity"),
        (b'{"value": -Infinity}', "Non-finite JSON constant -Infinity"),
        (b'{"params":{"status":"completed","status":"failed"}}', "Duplicate JSON key 'status'"),
        (b'{"value":}', "Invalid JSON"),
    ):
        probe(task_subscription_capture, captures / "task.json", "tools/call", json_type, payload, diagnostic)
        probe(task_subscription_capture, captures / "task.json", "subscriptions/listen", sse_type,
              b"data: " + payload + b"\n\n" + event, diagnostic)
    print("[PASS] W8-R1-07 invalid JSON and duplicate keys rejected before task actions", flush=True)
    for exponent in ("1e400", "-1e400", "1e-400"):
        text = '{"value":' + exponent + '}'
        value = live_json_object(text, "test response")["value"]
        assert isinstance(value, decimal.Decimal) and value.is_finite() and value == decimal.Decimal(exponent)
        for frames in check_framed_subscription(event + b"data: " + text.encode("ascii") + b"\n\n"):
            assert frames[-1] == text, frames
    print("[PASS] W9-R1-04 live JSON preserves finite large and small exponents as Decimal", flush=True)


def list_option_regression(run_checker):
    versions = "--mcp-http-version-rejection-supported-versions"
    cancellation = "--mcp-http-legacy-cancellation-capture"
    reply = ["--mcp-http-reply-capture", "reply.bin", "--mcp-http-reply-request-capture", "request.bin",
             "--mcp-http-reply-revision", "2025-06-18"]
    for flag, values, diagnostic in (
        (versions, [], "expected at least one argument"),
        (cancellation, [], "expected 2 arguments"),
        (cancellation, ["cancel-request.bin"], "expected 2 arguments"),
        (cancellation, ["cancel-request.bin", "cancel-reply.bin", "extra.bin"], "unrecognized arguments"),
    ):
        code, detail = capture_cli(run_checker, [*reply, flag, *values])
        assert code == 1 and diagnostic in detail and "Runtime case sets" not in detail, detail

    for flag, values, check in (
        (versions, ["2025-06-18"], "version-header-rejection"),
        (cancellation, ["cancel-request.bin", "cancel-reply.bin"], "legacy-cancelled"),
    ):
        options = argument_parser().parse_args([*reply, flag, *values])
        validate_options(options)
        assert mcp_reply_arguments(options)[-len(values)-1:] == [check, *values]
    print("[PASS] W7-R1-08 CLI rejects missing or extra list values before dispatch", flush=True)

    for arguments in (
        [*reply, cancellation, "a.bin", "b.bin", cancellation, "c.bin", "d.bin"],
        [*reply, cancellation, "a.bin", "b.bin", "-McpHttpLegacyCancellationCapture", "a.bin", "b.bin"],
        ["--expected-http-status", "200", "-ExpectedHttpStatus", "200"],
        ["--output-directory", "first", "--output-dir", "second"],
        ["--mcp-capture-directory", "first", "--mcp-fixture-capture-directory", "second"],
        [*reply, versions, "2025-06-18", versions, "2025-06-18"],
    ):
        code, detail = capture_cli(run_checker, arguments)
        assert code == 1 and "may only be supplied once" in detail and "Runtime case sets" not in detail, detail
    print("[PASS] W8-R1-08 duplicate single-use options and aliases rejected", flush=True)

    for blank in ("", " \t"):
        code, detail = capture_cli(run_checker, [*reply, versions, "2025-06-18", blank])
        assert code == 1 and "requires nonblank version tokens" in detail and "Runtime case sets" not in detail, detail
    print("[PASS] W8-R1-09 empty and whitespace-only version tokens rejected", flush=True)

    for flag, diagnostic in (
        ("--expected-http-exchange-statuses", "expected at least one argument"),
        ("--http-head-omittable-fields", "expected at least one argument"),
        ("--mcp-http-reply-extension-result-type", "expected at least one argument"),
        ("--mcp-http-allowed-origin", "expected at least one argument"),
        ("--http-date-window", "expected 2 arguments"),
        ("--http-response-expected-allow", "Checking Allow requires an HTTP 405 response capture"),
    ):
        code, detail = capture_cli(run_checker, [flag])
        assert code == 1 and diagnostic in detail and "Runtime case sets" not in detail, detail
    options = argument_parser().parse_args([
        "--http-response-capture", "response.bin", "--expected-http-status", "405",
        "--http-response-expected-allow",
    ])
    validate_options(options)
    assert http_response_arguments(options)[-1] == "expected-allow"
    print("[PASS] W8-R1-10 empty list options cannot silently skip their checks", flush=True)

    for flag in ("--task-subscription-capture", "-TaskSubscriptionCapture", "--http-fixture-capture-directory",
                 "--mcp-fixture-capture-directory", "--mcp-capture-directory", "--output-dir",
                 "--output-directory", "--http-expect-phase-evidence", "--mcp-local-listener-log",
                 "--task-subscription-endpoint", "--discovery-endpoint"):
        for blank in ("", " \t"):
            code, detail = capture_cli(run_checker, [flag, blank])
            assert code == 1 and "expected a nonblank value" in detail and "Runtime case sets" not in detail, detail
    for values in (["", "reply.bin"], ["request.bin", " \t"]):
        code, detail = capture_cli(run_checker, [cancellation, *values])
        assert code == 1 and "expected a nonblank value" in detail, detail
    print("[PASS] W9-R1-05 blank capture, directory, and endpoint arguments rejected before dispatch", flush=True)

    capture_close = "--http-capture-ends-at-close"
    reference_close = "--http-reference-ends-at-close"
    for arguments, diagnostic in (
        (["--expected-http-status", "404"], "require --http-response-capture"),
        (["-ExpectedHttpStatus", "200"], "require --http-response-capture"),
        (["--http-request-method", "GET"], "require --http-response-capture"),
        ([*reply, "--expected-http-status", "200"], "require --http-response-capture"),
        ([capture_close], "requires an HTTP response or MCP HTTP reply capture"),
        ([reference_close], "requires a GET or precondition reference capture"),
        (["--http-response-capture", "response.bin", reference_close], "requires a GET or precondition reference capture"),
    ):
        code, detail = capture_cli(None, arguments)
        assert code == 1 and diagnostic in detail and "Runtime case sets" not in detail, detail

    calls = []

    def record_check(name, *args, capture_output):
        assert capture_output
        calls.append((name, args))
        return SimpleNamespace(returncode=0, stdout="", stderr="")

    for arguments, checker, expected in (
        (["--http-response-capture", "response.bin", "--expected-http-status", "404", capture_close],
         "CheckHttpResponse", ("response.bin", 404, "GET", "closed", "unspecified")),
        ([*reply, capture_close], "CheckMcpHttpReply", ("request.bin", "reply.bin", "2025-06-18", "closed")),
        (["--http-response-capture", "response.bin", "--http-reference-get-capture", "reference.bin",
          "--http-request-method", "HEAD", reference_close],
         "CheckHttpResponse", ("response.bin", 200, "HEAD", "open", "unspecified", "reference.bin", "closed")),
        (["--http-exchange-request-capture", "request.bin", "--http-exchange-response-capture", "response.bin",
          "--http-exchange-precondition-reference-capture", "reference.bin", reference_close],
         "CheckHttpExchange", ("request.bin", "response.bin", "open", "reference-ends-at-close",
                               "precondition-reference", "reference.bin")),
    ):
        calls.clear()
        code, detail = capture_cli(record_check, arguments)
        assert code == 0 and calls == [(checker, expected)], (detail, calls)
    print("[PASS] W10-R1-03 response options require and reach compatible capture checks", flush=True)


def partial_mcp_replay_regression(run_checker, captures):
    directory = captures / "partial-mcp"
    directory.mkdir()
    request = json.loads(mcp_request("tools/call", "fixture-admission", {"name": "list_toolsets", "arguments": {}},
                                    {"extensions": {"io.modelcontextprotocol/tasks": {}}}))
    response = {"jsonrpc": "2.0", "id": "fixture-admission",
                "error": {"code": -32603, "message": "Task admission unavailable"}}
    (directory / "task-admission.json").write_text(json.dumps({"request": request, "status": 503,
                                                               "response": response}), encoding="ascii")
    arguments = ["--mcp-fixture-capture-directory", str(directory)]
    note = directory / "notes.txt"
    note.write_text("notes", encoding="ascii")
    for path in (directory / "missing", note):
        code, detail = capture_cli(None, [arguments[0], str(path)])
        assert code == 1 and "requires an existing directory" in detail and "Runtime case sets" not in detail, detail
    code, detail = capture_cli(None, [])
    assert code == 0 and "0 passed, 0 failed, 0 missing" in detail, detail
    print("[PASS] W10-R1-01 supplied MCP fixture path must be an existing directory", flush=True)
    code, detail = capture_cli(run_checker, arguments)
    summary = json.loads(next(line.removeprefix("Runtime case sets ") for line in detail.splitlines()
                              if line.startswith("Runtime case sets ")))
    assert code == 0 and summary["expected"] == summary["executed"] == ["task-admission"], detail
    assert (summary["passed"], summary["failed"], summary["missing"]) == (1, 0, 0), detail
    assert "subscription-modal" in summary["unavailable"], detail
    split_capture = captures / "task-admission.json"
    (directory / split_capture.name).rename(split_capture)
    code, detail = capture_cli(run_checker, [*arguments, "--require-complete-runtime",
                                           "--task-admission-failure-capture", str(split_capture)])
    summary = json.loads(next(line.removeprefix("Runtime case sets ") for line in detail.splitlines()
                              if line.startswith("Runtime case sets ")))
    assert code == 1 and summary["expected"] == sorted(COMPLETE_RUNTIME_CASES), detail
    assert summary["executed"] == ["task-admission"], detail
    assert (summary["passed"], summary["failed"], summary["missing"]) == (1, 0, len(COMPLETE_RUNTIME_CASES) - 1), detail
    print("[PASS] Strict runtime replay checks the explicit split-path task admission capture.", flush=True)
    code, detail = capture_cli(run_checker, [*arguments, "--fixture-case", "subscription-modal"])
    assert code == 1 and "0 passed, 0 failed, 1 missing" in detail, detail
    print("[PASS] W9-R1-06 implicit one-file MCP replay and explicit missing-case failure", flush=True)

    for side, missing_side in (("request", "response"), ("response", "request")):
        partial = captures / f"partial-mcp-{side}"
        partial.mkdir()
        (partial / f"subscription-modal.{side}.bin").write_bytes(b"")
        for selection in ([], ["--fixture-case", "subscription-modal"]):
            code, detail = capture_cli(None, [arguments[0], str(partial), *selection])
            assert code == 1 and "0 passed, 0 failed, 1 missing" in detail, detail
            assert f"subscription-modal.{missing_side}.bin" in detail, detail
    print("[PASS] W10-R1-02 partially recorded MCP cases report their missing companions", flush=True)


def w12_regression(run_checker, readme):
    transport = SimpleNamespace(settimeout=lambda _: None)

    def decode_live(wire, context, header_etags):
        return b"".join(live_chunked_body(io.BytesIO(wire), transport, time.monotonic() + HTTP_TIMEOUT,
                                          context, header_etags))

    for decode in (decode_rejection_chunks, decode_live):
        for fields, header_etags, diagnostic in (
            (b"", (), None),
            (b'ETag: "one"\r\n', (), None),
            (b'eTaG: W/"\x80"\r\n', (), None),
            (b'ETag: "one"\r\netag: "two"\r\n', (), "Repeated singleton response field"),
            (b'etag: "two"\r\n', (b'"one"',), "Repeated singleton response field"),
            (b"ETag: one\r\n", (), "Invalid ETag field"),
            (b"X-Review-Note: sample\r\n", (), "prohibited fields (x-review-note)"),
            (b"Accept-Ranges: bytes, custom\r\naccept-ranges: other\r\n", (), None),
            (b"Accept-Ranges: bytes,\r\n", (), "Invalid Accept-Ranges field"),
            (b"Content-Digest: sha-256=:YQ==:\r\ncontent-digest: sha-512=:Yg==:\r\n", (), None),
            (b"Repr-Digest: sha-256=:YQ==:\r\nrepr-digest: sha-512=:Yg==:\r\n", (), None),
        ):
            wire = b"2\r\n{}\r\n0\r\n" + fields + b"\r\n"
            try:
                decoded = decode(wire, "W12 regression", header_etags)
            except VerificationError as error:
                assert diagnostic and diagnostic in str(error), (decode.__name__, fields, error)
            else:
                assert diagnostic is None and decoded == b"{}", (decode.__name__, fields, decoded)
    print("[PASS] W11-R1-01 trailer permissions, repetition, and value grammar", flush=True)

    wave3 = readme.split("### Wave 3 MCP capture replay\n", 1)[1].split("\n### ", 1)[0]
    rows = re.findall(r"^\| `([a-z-]+)` \| ([^\n]+) \|$", wave3, re.MULTILINE)
    documented = set()
    for suffix, columns in rows:
        cells = columns.split(" | ")
        assert len(cells) == len(REVISIONS), (suffix, cells)
        for revision, cell in zip(REVISIONS, cells):
            name = f"mcp18-{revision}-{suffix}"
            documented.add(name)
            documented.update(name + extra for extra in re.findall(r"`(-[a-z]+)`", cell))

    with tempfile.TemporaryDirectory(prefix="wave3-selection-") as temporary:
        directory = Path(temporary)
        registered = {name for name, _, _, _ in fixture_cases(None, directory, include_absent=True)
                      if name.startswith("mcp18-")}
        assert documented == registered, sorted(documented ^ registered)

        selection = re.findall(r"--fixture-case (mcp18-[a-z0-9-]+)", wave3)
        stem = "mcp18-2025-06-18-array-body"
        assert selection == [stem, f"{stem}-protocol", f"{stem}-rejection"], selection
        args = ["--mcp-fixture-capture-directory", str(directory)]
        for case in selection:
            args.extend(("--fixture-case", case))

        request_body = b'[{"jsonrpc":"2.0","id":1,"method":"ping"}]'
        request = (
            b"POST /mcp HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n"
            b"Content-Type: application/json\r\nAccept: application/json, text/event-stream\r\n"
            b"Mcp-Protocol-Version: 2025-06-18\r\nContent-Length: %d\r\n\r\n" % len(request_body)
        )
        (directory / f"{stem}.request.bin").write_bytes(request + request_body)
        response = {"jsonrpc": "2.0", "id": None,
                    "error": {"code": -32600, "message": "Expected a JSON-RPC request object"}}
        response_body = json.dumps(response).encode("ascii")
        (directory / f"{stem}.response.bin").write_bytes(
            b"HTTP/1.1 400 Bad Request\r\nContent-Type: application/json\r\n"
            b"Date: Sun, 06 Nov 1994 08:49:37 GMT\r\nConnection: close\r\n"
            b"Content-Length: %d\r\n\r\n" % len(response_body) + response_body
        )
        sidecar = directory / f"{stem}.rejection.json"
        evidence = {"version": "2025-06-18", "request": request_body.decode("ascii"), "response": response}
        for version, expected, counts, diagnostic in (
            (None, 1, "2 passed, 0 failed, 1 missing", sidecar.name),
            ("2024-11-05", 1, "2 passed, 1 failed, 0 missing", "does not match registered fixture revision"),
            ("2025-06-18", 0, "3 passed, 0 failed, 0 missing", "Replay " + stem + "-protocol"),
        ):
            if version:
                sidecar.write_text(json.dumps(dict(evidence, version=version)), encoding="ascii")
            code, detail = capture_cli(run_checker, args)
            assert code == expected and counts in detail and diagnostic in detail, detail
    print("[PASS] W11-R1-02 documented Wave 3 selection enforces protocol and revision-bound sidecar", flush=True)

    expires = ("--http-fixed-past-expires", "--http-earliest-origination", "--http-clocked-system-expires")
    for flag in (*expires, "--http-response-request-version", "--http-request-method",
                 "--http-exchange-precondition-receipt-date", "--mcp-list-sensitive-parameters",
                 "--fixture-case", "--mcp-http-allowed-origin", "--http-head-omittable-fields",
                 "--http-response-expected-allow", "--mcp-http-reply-extension-result-type"):
        for value in ("", " \t"):
            code, detail = capture_cli(None, [flag, value])
            assert code == 1 and "expected a nonblank value" in detail and "Runtime case sets" not in detail, detail

    date = "Sun, 06 Nov 1994 08:49:37 GMT"
    response = ["--http-response-capture", "response.bin"]
    fixed_bounds = [expires[0], date, expires[1], date]
    clocked = [expires[2], date]
    for arguments in (fixed_bounds, clocked):
        for base in ([], response, [*response, "--http-origin-clock", "present"]):
            code, detail = capture_cli(None, [*base, *arguments])
            assert code == 1 and "Expires evidence requires" in detail, detail
        options = argument_parser().parse_args([*response, "--http-origin-clock", "absent", *arguments])
        validate_options(options)
        expected = ["expires-fixed-past", date, date] if arguments == fixed_bounds else [
            "expires-assigned-by-clocked-system", date,
        ]
        assert http_response_arguments(options)[-len(expected):] == expected

    # Empty JSON-RPC string IDs are passed through to the checker.
    options = argument_parser().parse_args([
        "--mcp-list-response-capture", "response.json", "--mcp-list-method", "tools/list", "--mcp-list-request-id", "",
    ])
    validate_options(options)
    assert options.mcp_list_request_id == ""
    print("[PASS] W11-R1-03 explicit blank evidence flags fail before dispatch", flush=True)


def w13_regression():
    parser = argument_parser()
    for option, method in (
        ("--discovery-endpoint", "server/discover"),
        ("--task-subscription-endpoint", "tools/call"),
    ):
        for url, target in (
            ("http://example.test/mcp", "/mcp"),
            ("http://example.test/mcp?", "/mcp?"),
            ("http://example.test/mcp?q=1", "/mcp?q=1"),
            ("http://example.test?", "/?"),
            ("http://example.test", "/"),
            ("http://example.test:/mcp", "/mcp"),
            ("http://example.test/mcp%25", "/mcp%25"),
            ("http://example.test/mcp?a=%2F&b=1:2@3", "/mcp?a=%2F&b=1:2@3"),
            ("http://example.test/mcp%3F?q=%23", "/mcp%3F?q=%23"),
            ("http://example.test//a/./../Az09-._~!$&'()*+,;=:@?//?%aF", "//a/./../Az09-._~!$&'()*+,;=:@?//?%aF"),
            ("http://example.test/%00/%ff?q=%0D%0a", "/%00/%ff?q=%0D%0a"),
            ("HtTp://127.0.0.1:00080/mcp", "/mcp"),
            ("https://[2001:db8::1]:65535/mcp", "/mcp"),
        ):
            args = parser.parse_args([option, url])
            address = args.discovery_endpoint or args.task_subscription_endpoint
            for endpoint_value in (address, url):
                stream = io.BytesIO(b"HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n")
                sock = SimpleNamespace(settimeout=Mock(), makefile=Mock(return_value=stream))
                connection = SimpleNamespace(sock=sock, connect=Mock(), request=Mock(), close=Mock())
                constructor = "HTTPSConnection" if address.scheme == "https" else "HTTPConnection"
                with (
                    patch.object(http.client, constructor, return_value=connection) as connect,
                    post(endpoint_value, method, "{}"),
                ):
                    pass
                connect.assert_called_once_with(address.hostname, address.port, timeout=HTTP_TIMEOUT)
                connection.request.assert_called_once()
                assert connection.request.call_args.args[1] == target, (option, url, connection.request.call_args.args[1])
    print("[PASS] W12-R1-01 live endpoint request-targets preserve empty queries and escapes", flush=True)


def w14_regression():
    invalid_components = ("%", "%2", "%ZZ", "%2G", " ", "\n", "\r", "\t", "\x00", "\x7f", "\xe9",
                          "<", ">", '"', "\\", "^", "`", "{", "|", "}", "[", "]", "#x")
    invalid_urls = [
        f"http://example.test{prefix}{suffix}"
        for prefix in ("/mcp", "/mcp?a=") for suffix in invalid_components
    ]
    invalid_urls.extend((
        "http://example.test/mcp?#", "http://example.test#", "http://user@example.test/mcp",
        "http://user:pass@example.test/mcp", "ftp://example.test/mcp", "http:///mcp", "//example.test/mcp",
        " http://example.test/mcp", "ht\ttp://example.test/mcp", "http://exa\nmple.test/mcp",
        "http://bad%2G.test/mcp", "http://bad\\host/mcp", "http://\xe9.test/mcp",
        "http://example.test:0/mcp", "http://example.test:65536/mcp",
        "http://example.test:abc/mcp", "http://example.test:+80/mcp", "http://[::1]extra/mcp",
        "http://[127.0.0.1]/mcp", "http://[2001:::1]/mcp", "http://[fe80::1%25eth0]/mcp",
    ))
    parser = argument_parser()
    for url in invalid_urls:
        for option in ("--discovery-endpoint", "--task-subscription-endpoint"):
            with redirect_stderr(io.StringIO()):
                try:
                    parser.parse_args([option, url])
                except SystemExit as error:
                    assert error.code == 1, (option, url, error.code)
                else:
                    raise AssertionError(f"{option} accepted {url!r}")
        with patch.object(http.client, "HTTPConnection") as plain, patch.object(http.client, "HTTPSConnection") as secure:
            try:
                with post(url, "server/discover", "{}"):
                    raise AssertionError(f"post accepted {url!r}")
            except ValueError:
                pass
            plain.assert_not_called()
            secure.assert_not_called()
    print("[PASS] W13-R1-01 both endpoint flags and direct POST reject invalid URLs before dispatch", flush=True)


def run_regressions(run_checker, compiled_output):
    readme = (SOURCE_DIRECTORY / "README.md").read_text(encoding="ascii")
    with tempfile.TemporaryDirectory(prefix="http-mcp-regressions-") as temporary:
        captures = Path(temporary)
        payload = zlib.decompress(base64.b85decode(REGRESSION_CAPTURE_BUNDLE))
        if hashlib.sha256(payload).hexdigest() != REGRESSION_CAPTURE_PAYLOAD_SHA256:
            raise VerificationError("Embedded HTTP regression fixtures failed their SHA-256 check.")
        for name, contents in json.loads(payload).items():
            (captures / name).write_bytes(base64.b64decode(contents, validate=True))
        groups = (
            (adapter_correspondence_regression, (run_checker, captures)),
            (adapter_defect_repair_regression, (run_checker, captures, compiled_output)),
            (expect_capture_regression, (run_checker,)),
            (native_capture_registration_regression, (run_checker, captures)),
            (rejection_closure_regression, (run_checker,)),
            (complete_runtime_regression, (run_checker, captures)),
            (live_response_regression, (captures, run_checker)),
            (list_option_regression, (run_checker,)),
            (partial_mcp_replay_regression, (run_checker, captures)),
            (w12_regression, (run_checker, readme)),
            (w13_regression, ()),
            (w14_regression, ()),
        )
        documented = re.findall(r"\b([0-9]+) inline regression groups\b", readme)
        assert documented == [str(len(groups))], "README.md must report the number of inline regression groups."
        for regression, arguments in groups:
            regression(*arguments)
    print(f"Inline regression groups: {len(groups)} passed, 0 failed.", flush=True)


def main(argv=None):
    options = argument_parser().parse_args(argv)
    try:
        if not __debug__:
            raise VerificationError("Run Python without optimization to keep regression assertions active.")
        with tempfile.TemporaryDirectory(prefix="lean-http-mcp-") as temporary:
            scratch = Path(temporary)
            compiled_output = scratch / "compiled"
            compiled_output.mkdir()
            output = (Path(options.output_directory).resolve() if options.output_directory
                      else Path(tempfile.mkdtemp(prefix="lean-http-mcp-captures-")))
            output.mkdir(parents=True, exist_ok=True)
            print(f"Lean compiled output directory is {compiled_output}", flush=True)
            print(f"Generated output directory is {output}", flush=True)
            run_checker = compile_lean(options.lean, compiled_output)
            run_regressions(run_checker, compiled_output)
            return run_capture_options(options, output, run_checker)
    except (VerificationError, OSError, ValueError, AssertionError, RuntimeError, SystemExit) as error:
        if "\n" in str(error):
            print("Verification failed.", file=sys.stderr)
            for line in str(error).splitlines():
                print(f"  {line}", file=sys.stderr)
            return 1
        print(f"Verification failed. {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
