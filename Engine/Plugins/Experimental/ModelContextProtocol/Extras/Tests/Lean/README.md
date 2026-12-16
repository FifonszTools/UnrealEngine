# HTTP and MCP verification

Use Lean 4.19.0 and Python 3.10 or later. Run these examples from the Lean directory.

```bash
python3 ./VerifyHttpAndMcp.py
```

`VerifyHttpAndMcp.py` is the public verification entry point.
After parsing the command line, a verification run compiles 113 inputs
sequentially with Lean 4.19.0 and `--trust=0`. The inputs are 92 modules,
`Checks.lean`, and 20 executable checkers from the current source tree.
Proofs, 12 inline regression groups, and capture replay share this compilation.
The five migrated groups cover the original Python regressions.

- `adapter_correspondence_regression` checks agreement between the Python adapters and Lean checkers.
- `adapter_defect_repair_regression` exercises fixes for adapter and replay defects.
- `expect_capture_regression` checks Expect capture registration and replay.
- `native_capture_registration_regression` checks native HTTP capture registration.
- `rejection_closure_regression` checks rejection evidence and its registration.

The seven additional groups cover runtime replay, CLI behavior, and review findings.

- `complete_runtime_regression` checks complete runtime replay and missing coverage.
- `live_response_regression` checks live-response handling with controlled fixtures.
- `list_option_regression` checks repeatable CLI list options and their validation.
- `partial_mcp_replay_regression` checks partial MCP replay and explicit case selection.
- `w12_regression` checks trailer grammar, Wave 3 rejection selection, and blank evidence options.
- `w13_regression` checks that live endpoint targets preserve escapes and explicit empty queries.
- `w14_regression` checks RFC 9112/3986 origin-form endpoint validation. Both live endpoint flags
  and direct POST reject malformed URLs before connecting.

The runner defaults to `lean` on PATH. Use `--lean` to choose the executable and
`--output-directory` (also `--output-dir`) to choose where generated captures go.
The default generated output directory is retained in system temporary storage.
The runner removes its separate compilation directory when it exits.
`--help` prints usage and exits 0. A command-line parse error, including an
unrecognized `--skip-build`, exits 1 before compilation. Verification exits 0 when the
requested checks pass and 1 when compilation, an inline regression, or a
requested verification check fails.

### Repeatable checks

The default command requires Python's standard library and Lean. It checks the
proofs and runs the inline controls using synthetic inputs and embedded recorded
HTTP regression fixtures. It reports runtime-dependent coverage that requires
supplied captures. A failed proof or regression check makes the runner exit
with a failure.

For runtime checks, capture the exchange from the Unreal build under test and pass the original wire bytes to this runner.
Record the source changelist, engine build, platform, test filters, and runner arguments with the test results.
Save any diagnostic edits in a separate capture so the original wire result can be replayed.

### Produce runtime captures

Build the Unreal Editor target from the same workspace revision as the C++ capture tests.
Rebuild affected dependent modules when a shared header changes or a module removes an export.
The HTTPServer and MCP automation tests produce the captures through the standard editor target.
Use an empty output directory for each run.

| Coverage | Unreal automation filter | Editor argument |
| --- | --- | --- |
| HTTPServer headers, framing, methods, query decoding, ranges, and conditional responses | `^System.Online.HttpServer.Wire.` | `-HttpWireCaptureDirectory=<absolute path>` |
| MCP listener, routing, and stream behavior | `^AIAssistant.ModelContextProtocol.Server.ListenerState.+^AIAssistant.ModelContextProtocol.Server.ModalLoop.` | `-McpWireCaptureDirectory=<absolute path>` |
| MCP task creation, polling, updates, cancellation, and errors | `^AIAssistant.ModelContextProtocol.Server.ListenerState.reports task execution errors and cooperative cancellation over HTTP$` (included in the listener filter above) | `-McpWireCaptureDirectory=<absolute path>` |
| MCP task admission | `^AIAssistant.ModelContextProtocol.Tasks.rejects task admission when the tool schema getter stops the server$` | `-McpTaskAdmissionCapture=<absolute path to task-admission.json>` |

Pass each filter in `-ExecCmds="Automation RunTests <filter>"` and export the automation report with `-ReportExportPath`.
Use `-TestExit="Automation Test Queue Empty"` to exit after the automation controller completes the queue.
Join filters with `+` to run them in one editor process.
In a modular editor with engine plugins disabled, use `-ExecCmds="Module Load HTTPServer,Automation RunTests ^System.Online.HttpServer.Wire."` for the HTTPServer suite.
Check the exported report for the requested tests and their results before replaying the captures.
Each wire fixture writes the original bytes to `<name>.request.bin` and `<name>.response.bin`.
Rejection fixtures whose closure RFC 9112 requires also need `<name>.result.json` with observed `closed`, `eof`, `socket_error`, `request_sha256`, and `response_sha256` values. The lowercase SHA-256 values use the same capture digest as Expect phase evidence and bind the sidecar to its byte files. RFC 9112 requires closure, not a particular observation of it; this adapter accepts a clean EOF (`closed: true`, `eof: true`, and `socket_error: 0`) as sufficient closure evidence. A terminal socket error leaves closure unknown, including when a later read reports EOF, so the adapter rejects it. Regenerate older byte-only or SHA-1 captures.

Supply both capture directories for complete runtime verification. If the
task admission capture is separate from the MCP capture directory, pass its
path with `--task-admission-failure-capture`.

```bash
python3 ./VerifyHttpAndMcp.py --require-complete-runtime \
  --http-fixture-capture-directory ./captures/http \
  --mcp-fixture-capture-directory ./captures/mcp \
  --task-admission-failure-capture ./Saved/Logs/task-admission.json
```

The explicit path takes precedence over `task-admission.json` in the MCP
capture directory. If the explicit file is missing, strict replay reports
`task-admission` as missing. If it is malformed, replay reports the case as
failed. Both outcomes make strict replay exit nonzero. If the capture is in
the MCP capture directory, omit the option to use that directory's
`task-admission.json`.

Complete runtime verification requires the exact registered HTTP and MCP case
set, including registered families absent from the supplied directories. It
reports the expected and executed case names and exits nonzero when a case or
required file is missing, a selection is unknown, or evidence fails validation.
Each invocation that reaches replay emits one JSON record starting with
`Runtime case sets` for the requested capture set.

For partial replay, omit `--require-complete-runtime`. Supply either directory
on its own or repeat `--fixture-case` to select specific cases. Keep each
selected case's required companion captures and sidecars in its directory.
Partial replay reports registered coverage that was unavailable or unexecuted.

MCP replay checks the resource, progress, subscription, tool input, Origin rejection, and task captures.
Tool input replay gets the advertised schema from the captured tools/list exchange.
Task replay checks the expected result type, poll status, or error for each exchange.
It reports each failed or missing check and exits with a failure after it tries every case.
The rejected duplicate ETag fixture requires an HTTP 500 response.
For earlier captures, the duplicate ETag fixture checks that Lean detects the repeated field.
The invalid status fixtures require an HTTP 500 response for unset and out-of-range handler statuses.
The read error fixtures check invalid `Content-Length` on HEAD and GET. Lean checks HTTP 400, response framing, and the model's closure decision. The Unreal report records connection destruction and zero handler calls.
The `http-chunk-size-large` fixture separately checks the implementation's decoded chunk-body bound: its oversized declaration receives HTTP 413, which is implementation policy for the supplied bound, and a clean observed close. The closure requirement comes from the request's `close` connection option (RFC 9112 section 9.6), because RFC 9110 section 15.5.14 permits but does not require closure after HTTP 413. It does not assign HTTP 413 to malformed chunk-size lines or trailers, which remain RFC framing cases.
The header dispatch and HTTP/1.0 Expect fixtures check the complete response and expected body. The Unreal report records the dispatch timing for the split header.
The response fields fixture checks that `Connection` names `Keep-Alive` when the response sends it.
The upgrade fixtures check HTTP 426 with a valid protocol list and HTTP 500 when a handler supplies missing or malformed upgrade metadata.
Review the Unreal automation report for fixture execution and the Lean output for protocol conformance.

To replay a capture directory from one automation test, repeat `--fixture-case`
for each case to check. Start with the capture filename without `.request.bin`
or `.response.bin`. Add each separately registered Wave 3 check listed below
for the full replay of that exchange. Keep reference captures and required
evidence in the same directory.

### Native HTTP capture replay

Keep the original request, response, and `result.json` files in the same capture directory.
The runner checks each selected sidecar's SHA-256 values before it passes the observed connection state to Lean.
```bash
uv run --no-project python ./VerifyHttpAndMcp.py --http-fixture-capture-directory ../native-replay/captures
```

The native adapters check chunk extensions, transfer coding, exact request fields, field octets, request-line length, and pipeline response order.
The noncanonical sender-field capture records invalid authentication whitespace.
Its replay passes when Lean detects that violation.

### Wave 3 MCP capture replay

For an explicit MCP18 selection, select the basename `mcp18-<revision>-<case>`
for the HTTP exchange and add `--fixture-case` again for each suffix in its
table cell. Append each suffix to the same basename. A cell marked `base only`
has no additional registered checks. MCP25 and MCP32 cases use their basenames.
Keep the captured tool descriptor JSON alongside MCP25 tools/call captures.

| MCP18 case | 2024-11-05 | 2025-06-18 | 2025-11-25 | 2026-07-28 |
| --- | --- | --- | --- | --- |
| `array-body` | `-rejection` | `-protocol`, `-rejection` | `-protocol`, `-rejection` | `-protocol`, `-rejection` |
| `boolean-id` | `-rejection` | `-rejection` | `-rejection` | `-rejection` |
| `ctrl-array-params` | base only | base only | base only | base only |
| `ctrl-posted-response` | `-protocol`, `-rejection` | `-protocol` | `-protocol` | `-protocol`, `-rejection` |
| `invalid-json` | `-rejection` | `-rejection` | `-rejection` | `-rejection` |
| `missing-method-string-id` | `-rejection` | `-rejection` | `-rejection` | `-rejection` |
| `wrong-jsonrpc-int-id` | `-rejection` | `-rejection` | `-rejection` | `-rejection` |

The `-protocol` check runs the MCP HTTP reply checker. The `-rejection` check
requires `<basename>.rejection.json`, matches its contents to the wire bodies,
and binds its version to the registered fixture revision and the recorded
`Mcp-Protocol-Version` header. For explicit replay, the sidecar check runs when
you select the `-rejection` case. With no explicit selection, replay includes the
registered companions of recorded exchanges. Complete runtime replay requires
every registered case.

```bash
python3 ./VerifyHttpAndMcp.py --mcp-fixture-capture-directory ./captures/wave3 \
  --fixture-case mcp18-2025-06-18-array-body \
  --fixture-case mcp18-2025-06-18-array-body-protocol \
  --fixture-case mcp18-2025-06-18-array-body-rejection
```

### Other MCP fixture replay

The MCP method fixtures use `mcp-get` and `mcp-options` as the control capture names.
The `-precondition` captures add `If-None-Match: *` to the same requests.
Lean checks both statuses, `Allow`, `Date`, and the precondition exclusions.
Use the transport report to verify connection closure.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --mcp-fixture-capture-directory ./captures/mcp-methods --fixture-case mcp-get-precondition --fixture-case mcp-options-precondition
```

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --mcp-fixture-capture-directory ./captures/mcp --fixture-case provider-input-2025-11-25-valid --fixture-case provider-input-2025-11-25-invalid
```

To replay only the multipart range exchange, run:

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --http-exchange-request-capture ./captures/http-multipart-ranges.request.bin --http-exchange-response-capture ./captures/http-multipart-ranges.response.bin --expected-http-exchange-statuses 206
```

## HTTP/1.1

### Request head bytes

Pass one request capture to apply the request syntax, Host, and body framing checks to the wire bytes.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --http-request-capture ./captures/request.bin
```

Use the maximum request-target length configured by the server to check a length rejection.
Lean checks that the target exceeds the limit in octets and that the final response is HTTP 414.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --http-request-capture ./captures/request.bin --http-maximum-target-octets 8192 --http-target-limit-reply-capture ./captures/response.bin
```

Add `--http-request-rfc1945` to check an HTTP/1.0 full request to an origin server against RFC 1945.
This mode requires a valid Content-Length on every POST, including an empty POST.
Add `--http-response-rfc1945` with `--http-response-capture` to check one HTTP/1.0 Full-Response.
Set `--http-request-method HEAD` for a HEAD response.
For a body that ends at connection close, set `--http-capture-ends-at-close` when the capture includes a clean close.
This mode checks RFC 1945 response framing and uses no additional response options.
This mode uses the shared strict request head parser and the older rules for the target and body length.

Use `--http-request-expect` with a request prefix to print the RFC 9110 expectation decision.
Include all bytes that arrived before the server decision.
The checker decodes chunked framing to identify received content.
Chunk-size lines and chunk extensions alone keep content pending.
An empty last chunk permits the server to omit HTTP 100.
The model selects HTTP 501 for unsupported transfer codings before chunked.
This mode assumes the server has no other immediate final status.

Add `--http-expect-reply-capture` to check the response bytes received before the client sent content.
Supply a complete request head with `Expect: 100-continue` and pending content.
The phase check validates server reply timing from received request prefixes. Use the complete-request sender checker to enforce the client's content obligation.
The request capture can include a chunk-size line or an incomplete chunk extension.
The response capture must include a complete HTTP 100 or final response head.
The checker validates every informational and final response head.
The capture can end after that head, including when Content-Length declares pending content.
The capture tool must record that the response arrived before the client sent content.
The Lean checker validates response bytes using that recorded order.

Use `--http-expect-reply-capture` only with `--http-expect-phase-evidence`; a response byte file alone is not evidence that it arrived before content.
The evidence is ASCII `expect-phase-v1`: its first two records are lowercase SHA-256 values for the supplied request and response bytes, followed by ordered `send request-head`, `send request-framing`, `send request-content`, and `receive response-head` ranges. The public CLI computes and compares those hashes before it invokes Lean; Lean validates the ordered events and HTTP heads, and does not claim to bind digests itself.
The checker rejects missing, gapped, late, malformed, mixed content/framing, or unobserved response phases; the ranges cover both complete byte files. Chunk framing does not count as decoded content. An Expect capture holds one request: bytes after a complete chunked request, bytes beyond the declared `Content-Length`, and undeterminable framing are rejected. Use the exchange checker for pipelined requests. Phase evidence keeps the byte-only adapter's request-target, Host, and Expect grammar checks.
The HTTPServer `System.Online.HttpServer.Wire` test `captures ordered Expect replies before decoded request content` records a positive chunk-size line, split chunk metadata, and an empty final chunk using the existing `HttpWireCaptureDirectory` control. For split metadata, it checks that the server socket holds the first fragment and that the connection reads it all, without dispatch, before the client sends the second fragment.
Fixture replay registers any present Expect capture. A selected old capture without its phase file fails with a regeneration diagnostic, while an unselected old capture does not block another selected replay.

The capture starts at the request line and keeps the wire bytes, including CRLF.
The checker requires one complete request. It rejects bytes that follow the request body.
For an absolute-form HTTP/1.1 target, the request and exchange checkers require `Host` to match the target authority without userinfo.

To check the RFC 9112 Host rejection rule, supply the request and its response head.
The checker requires a valid request target, a Host field error, and a final status of HTTP 400.
It accepts captures that end after the final response head.
Rejection modes validate each informational and final response head.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --http-request-capture ./captures/request.bin --http-host-rejection-reply-capture ./captures/response.bin
```

Use `--http-unresolved-authority-rejection-reply-capture` with `--http-request-capture` for a listener with no default authority.
The checker requires an origin-form or asterisk-form target and an unresolved authority.
The Host field must pass validation.
It checks for the model's HTTP 400 response.

Use `--http-connect-target-rejection-reply-capture` with `--http-request-capture` to check rejection of an invalid CONNECT authority target.
The checker requires an invalid target and rejects a 2xx final response.
It accepts captures that end after the final response head.

The request and exchange checkers validate the sender syntax of `If-Match` and `If-None-Match`.
They also check that each `If-Modified-Since` or `If-Unmodified-Since` field contains one IMF-fixdate.
The default request and exchange checks validate the media type and require at most one `Content-Type` field.
They check the `TE` list, transfer parameters, and quality values.
The `TE` field requires the `TE` connection option and must omit `chunked`.
They check the `Expect` list and require request content when the sender uses `100-continue`.
If a request includes a `Date` field, they require one IMF-fixdate value.
The request, response, and exchange checkers validate `Content-Encoding` tokens and `Accept-Encoding` weights.
Use `--http-exchange-check-content-coding` to check that each response with content uses a coding that the client accepts.
The check compares the declared codings with the request preferences.

### Response captures

Pass a binary capture of one HTTP exchange to check its response heads, expected status, and body boundary.
The capture must start at the first HTTP status line and keep the wire bytes, including CRLF.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --http-response-capture ./captures/response.bin --expected-http-status 200
```

The checker reads informational heads before the final head. Status 101 ends the HTTP head sequence at a protocol switch.
It checks fixed-length and chunked bodies and rejects bytes beyond an ordinary response boundary.
It checks the response's wire version and rejects HTTP/1.0 responses that contain Transfer-Encoding.
Request, response, exchange, and MCP HTTP checks require `Connection` to name `Keep-Alive` when present.
They reject these end-to-end fields as connection options under RFC 9110 Section 7.6.1.
These fields are `Cache-Control`, `Content-Type`, `Content-Encoding`, `Content-Language`, `Content-Location`, `Content-Range`, `ETag`, `Last-Modified`, `Vary`, and `Expires`.
Unknown extension options remain permitted.
The exchange recipient mode retains its configured empty-member limit and applies the same Connection semantics.
The `--http-response-check-connection-options` option remains accepted.
It checks the sender rules for Content-Length and Transfer-Encoding on every response head.
Sender checks require one decimal `Content-Length` value. Recipient framing permits repeated equal values.
Sender `Transfer-Encoding` lists require nonempty members, including across repeated field lines.
Quoted transfer parameter values can contain commas. Recipient framing retains empty-member normalization.
Sender transfer parameters omit whitespace around `=`. Recipient framing accepts that whitespace.
Sender chunk extensions omit whitespace around `;` and `=`. Quoted extension values can contain whitespace.
Content checks support plain content and chunked transfer coding.
Other transfer codings report an unsupported result before content checks.
HEAD and 304 responses can advertise transfer codings for an absent body.
Responses with status 401 require `WWW-Authenticate`. Responses with status 407 require `Proxy-Authenticate`.
The checker validates challenge syntax and parameters for both fields on every response.
It checks the `Content-Type` field syntax.
The response, exchange, and MCP reply checkers reject repeated lines for known singleton response fields.
This check permits repeated `Set-Cookie` lines and leaves list fields to their field-specific checks.
It checks the `Vary` sender grammar across repeated fields on each response head.
Response checks require unquoted decimal seconds for `max-age` and `s-maxage` in `Cache-Control`.
Use `--http-response-check-cache-recommendations` with `--http-response-capture` to check RFC 9111 sender recommendations.
This option checks for `no-store` with `must-understand` and quoted field lists for qualified `no-cache` and `private`.
The request, response, and exchange checkers validate the `Trailer` field as a list of field names.
Complete sender captures permit `ETag`, `Accept-Ranges`, `Content-Digest`, and `Repr-Digest` trailers. The three list-based fields can repeat.
ETag trailer values must use entity-tag syntax. Accept-Ranges header and trailer values must use nonempty token lists.
The complete header and trailer sections must contain at most one ETag field.
Open MCP captures validate complete chunk-size lines and validate trailers when the captured message ends.
Add a field definition to the trailer checker when a capture uses another field with explicit trailer permission.
They check Upgrade protocol syntax and require the Upgrade connection option when the field appears.
Responses with status 101 or 426 must name at least one protocol.
For HTTP 101, add `--http-upgrade-request-capture` with the original HTTP/1.1 request.
The checker compares protocol names without regard to case and compares protocol versions exactly.
The response, exchange, and MCP reply checkers validate the `ETag` header syntax.
If the request uses `Expect: 100-continue`, the response capture must contain HTTP 100 before HTTP 101.
It requires an `Allow` field on HTTP 405 responses and checks the method list syntax when the field appears.
The `Allow` field on a 405 response must omit the request method. Method names are case-sensitive.
For a single-part 206, Lean checks the `Content-Range` field and the framed byte count for the `bytes` unit.
This byte count check supports captures with no transfer coding or with chunked coding alone.
For a multipart 206, Lean checks the delimiters, rejects a top-level `Content-Range`, and requires one range per part.
For `bytes`, it checks that each part contains the declared number of bytes.
For a multipart 206 reply to GET, exchange replay requires one Range field with more than one range specifier.
Pass the original request and reply to the exchange checker with `--expected-http-exchange-statuses 206`.
For 416, Lean checks the unsatisfied-range syntax if the field appears.
For HTTP 206 and 416, exchange replay requires a GET request with a Range field.
For a byte-range request, exchange replay reports a 416 without Content-Range as an advisory.
Use `--http-request-method HEAD` or `--http-request-method CONNECT` when that method produced the response.
Use `--http-response-request-version HTTP/1.0` if the request for the captured response used HTTP/1.0.
For a close-delimited response, use `--http-capture-ends-at-close` only if the capture includes every byte through a clean connection close.
The checker preserves bytes after a protocol switch or successful CONNECT. It checks framing and leaves representation decoding to the caller.

Use `--http-origin-clock Present` or `--http-origin-clock Absent` to check the origin server's Date fields.
The setting checks each response head, including informational heads and the optional GET reference.
The default `Unspecified` checks the format of an emitted `Date` field and permits omission.
When response replay uses `--http-origin-clock Absent`, any `Expires` field needs evidence for its exact value.
Use `--http-fixed-past-expires` with `--http-earliest-origination` for a fixed expired value. Give both as IMF-fixdates.
Use `--http-clocked-system-expires` when a system with a clock assigned the value to the resource.
Supply these facts from fixture or deployment evidence. The response bytes alone cannot establish them.
The response, exchange, and MCP reply checkers also check the sender format of `Last-Modified`.
When both fields appear, `Last-Modified` must be at or before `Date`.

Use `--http-date-window` with `--http-response-capture` to check an observed origination window.
Give two inclusive IMF-fixdate arguments as `--http-date-window 'Fri, 27 Nov 2026 00:00:23 GMT' 'Fri, 27 Nov 2026 00:00:25 GMT'`.
Include clock uncertainty and timestamp precision in the bounds.
The checker assumes an origin clock and checks each Date in the primary capture.

Use `--http-reference-get-capture` with the corresponding GET response to check HEAD, 304, 206, or 416 metadata.
Capture the same target and representation with the same selection headers.
For 304, 206, or 416 metadata checks without HEAD field parity, use the unconditional 200 response.
For HEAD and 304, the checker compares advertised Content-Length with the GET content size after it removes chunked framing.
Use `--http-check-head-field-parity` with `--http-request-method HEAD` and a GET reference with the same status.
The check compares the parsed value bytes for each field name and preserves the order of values for repeated names.
Use `--http-head-omittable-fields` for fields the specification permits HEAD to omit, such as a content-dependent `Vary` or optional `Transfer-Encoding`.
A field in this list must still match its GET values if HEAD sends it.
Use captures from the same request context and account for changing values such as `Date` when choosing the pair.
For HEAD 304, run the separate check with an unconditional GET reference to verify representation length.
Capture both replies at the same HTTP hop. If HEAD or 304 advertises Transfer-Encoding, the checker requires both replies to use only chunked without parameters.
For 304 and 206, it checks for Date, Cache-Control, ETag, Expires, Content-Location, and Vary when the GET response includes them.
For a multipart 206, the reference checks report when a part's Content-Type is absent, invalid, or differs from the GET Content-Type.
The comparison ignores parameter order and charset casing. Other parameter values must match after decoding quotes.
For 206, Lean compares each byte range with the matching slice of the full GET content.
It checks the complete length when the range supplies one.
It removes chunked framing and keeps the content encoding.
For 416, Lean compares the length in a byte Content-Range with the content size of the reference.
If the reference ends at a clean close, use `--http-reference-ends-at-close` when the reference body is close-delimited.

For multiple requests on one connection, use `--http-exchange-request-capture` and `--http-exchange-response-capture`.
The exchange checker also checks `Allow` and requires empty content for HTTP 205.
Use `--http-origin-clock` to check the Date field on every response head in the exchange.
Use `--http-exchange-sequential` if the client waited for each response before sending the next request.
Use `--http-exchange-check-close` to check closure when the final request or response includes `Connection: close`.
Use `--http-exchange-check-close-signal` to also check the recommendation to signal closure after a request with `Connection: close`.
Supply `--http-exchange-ends-at-close` only when the capture records a clean EOF.
Use `--http-exchange-precondition-reference-capture` to check 304 and 412 decisions for one conditional GET or HEAD exchange.
Supply an unconditional HTTP 200 GET capture with the same selected representation, validators, and request context.
The checker reads `ETag` from the reference header or trailer section and `Last-Modified` from the reference header section.
It assumes these are the origin's current validators.
The 206 and 304 checks require an ETag header when the complete reference contains an ETag field.
The check assumes the origin evaluates `If-Modified-Since` when it applies.
Use `--http-exchange-precondition-receipt-date` with the reference to replay recipient handling of `If-Modified-Since` and `If-Unmodified-Since`.
Supply the origin's receipt time as an IMF-fixdate. Lean uses it to interpret two-digit years in obsolete dates.
The recipient check accepts all three HTTP-date formats and ignores invalid or repeated date fields.
The exchange checker still validates the other request fields as sender fields.
For a 206 or 416 reply to GET with `If-Range`, this option requires a strong ETag match or a strong, exact date match.
Supply date strength with `--http-exchange-if-range-date-strength strong` or `--http-exchange-if-range-date-strength weak`.
The evidence must meet RFC 9110 Section 8.8.2.2. Matching `Last-Modified` text alone cannot establish strength.
Without date strength evidence, the checker reports the date condition as unverified.
Supply the complete reference response for every conditional exchange.
Use `--http-reference-ends-at-close` for a close-delimited reference with a recorded clean close.
For a request with one byte range, the reply can send a subset of the requested bytes.
Lean checks that the returned range stays inside the request after it resolves open ends and suffix lengths.
For multiple byte ranges, Lean checks that each returned range stays within the outer bounds of the satisfiable ranges.
This check permits bytes between ranges because a server can combine nearby ranges.
For a multipart reply, Lean reports an advisory if its parts are out of request order.
For a returned range that spans complete requested ranges, exchange replay reports the minimum separate-part overhead needed to justify coalescing.
The report uses the largest gap between those ranges. The actual overhead depends on the server's representation and boundary.
Every part must match one requested interval and overlap no other requested interval for this order check.
For 416, Lean rejects the status if the request contains one valid, satisfiable byte range.
A nonzero suffix range is satisfiable even if the reference content is empty.
For a 206 reply without `If-Range`, it requires the reference's Content-Encoding, Content-Language, and Last-Modified fields when present.
For single-part replies it also checks Content-Type presence. Multipart replies use their required multipart Content-Type.
When `If-Range` is present, the checker reports extra representation fields under the RFC recommendation to omit them.
The client's previous validators require separate evidence.
The request and exchange checkers require `Range` when `If-Range` appears. They reject weak tags and repeated `If-Range` fields.

## MCP Streamable HTTP

Use the runner to check discovery on a running MCP endpoint.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --discovery-endpoint http://127.0.0.1:18057/mcp
```

The endpoint must support `2026-07-28`. The check sends a read-only `server/discover` request.
Both live endpoint options require an absolute HTTP or HTTPS URL with a host and no userinfo or fragment.
Use a registered name, IPv4 address, or bracketed IPv6 address. An omitted or empty port uses the scheme default. A numeric port must be in 1..65535.
The runner validates the RFC 9112 origin-form path and query before connecting. Each percent escape needs two hexadecimal digits.
Accepted targets preserve escapes and the query delimiter byte for byte.
For example, `http://example.test/mcp?` sends `/mcp?`, `http://example.test?` sends `/?`, and `/mcp%25` keeps its percent escape.
Lean validates the response envelope, request ID, result fields, and presence of the request version in the advertised list.
The runner saves the response bytes as `DiscoveryResponse.body` in the output directory.
Add `--discovery-expect-no-logging` to require discovery to omit the deprecated `logging` capability.

Use the runner to check live task subscriptions on a `2026-07-28` endpoint that supports the Tasks extension.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --task-subscription-endpoint http://127.0.0.1:18057/mcp
```

The check calls the read-only `list_toolsets` tool and subscribes to the returned task ID.
The runner extracts SSE data payloads and saves `TaskSubscriptionCapture.json` in the output directory.
Lean checks the acknowledgement and terminal update, compares the update with `tasks/get`, and checks the missing capability error.
The live probe also calls `list_toolsets` without the Tasks capability and compares its result with the polled task result.
The live probe also checks task updates, cancellation of a completed task, and errors for unknown tasks or missing capabilities.
It polls again after these operations to verify that the completed task remains the same.

Use `--task-subscription-capture` to replay a saved capture. To check structured task output, include the original `tools/call` request as the JSON string `startRequest`.
When `startRequest` is present, the checker matches its ID to the handle and verifies MCP `2026-07-28` and the Tasks capability.
To compare a deterministic tool's direct result, include `directToolCall` with the JSON strings `request` and `response`.
The same capture field supports failed tasks and checks the JSON-RPC error against the direct call.
Include `pollRequest` as a JSON string to verify the poll request's task ID, request ID, revision, and capability.
Add the tool descriptor as the `descriptor` object with its `name` and `outputSchema` fields.
For Unreal's `call_tool` wrapper, supply the descriptor for the tool that it calls.
Lean matches the descriptor to the request and checks the structured output against the schema.
Add `--task-subscription-check-tool-input` and include `inputSchema` in the descriptor to check the original arguments of a successful task.
For `call_tool`, the checker validates the arguments passed to the selected tool.
Use `--task-subscription-expect-tool-input-rejection` with the same capture fields to check a task with schema-invalid arguments.
The task must have status `completed` and a tool result with `isError: true`.
To replay the operation checks, include the `operations` array and the `finalPoll` JSON string.
Each operation records its `request` and `response` as JSON strings and its HTTP `status` as an integer.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --task-subscription-capture ./captures/task-subscription.json
```

Use `--task-cancellation-capture` to replay MCP `2026-07-28` task cancellation.
Save the `start`, `before`, and `cancel` exchanges and a nonempty `polls` array.
Each exchange contains the `request` and `response` JSON objects and the HTTP `status` as an integer.
Record a successful task handle and a poll that reports `working` before sending `tasks/cancel`.
Lean checks request and task IDs, the empty acknowledgement, and the later poll sequence.
The last poll can still report `working`. After a terminal status, later polls must preserve it and its payload.
Use `--task-cancellation-starts-terminal` for a receiver probe that sends `tasks/cancel` after the first poll reports a terminal status.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --task-cancellation-capture ./captures/task-cancellation.json
```

Use `--task-creation-capture` to replay an MCP `2026-07-28` task handle and its first poll.
Supply `start` and `firstPoll` objects with `request`, `status`, and `response` fields.
The checker verifies that the first poll resolves the task from the handle.
To verify timing, add `sentNs` and `receivedNs` to both objects. Use integer nanoseconds from one monotonic clock.
The checker verifies the exchange order and prints the delay before the first poll.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --task-creation-capture ./captures/task-creation.json
```

Use `--task-admission-failure-capture` to check the HTTP 503 status and correlated JSON-RPC Internal error.
Save the decoded `request` and `response` objects and the observed HTTP `status` as an integer in the capture.
For a wire capture, replay the original request and response with the MCP HTTP capture options and revision `2026-07-28`.

Use `--task-retention-capture` to replay an MCP `2026-07-28` task that the server purged after expiry.
Save the creation and two `tasks/get` exchanges as `start`, `before`, and `after`.
Each exchange contains the `request` and `response` JSON objects and the HTTP `status` as an integer.
Record the first poll's reply time in `beforeReceivedAtMs`.
Record a lower bound on the second poll's send time in `afterSentAtOrAfterMs`.
Use integer Unix milliseconds from a clock synchronized with the server.
The task timestamps use the UTC millisecond format `YYYY-MM-DDTHH:mm:ss.sssZ`.
Lean uses the first poll's `createdAt` and finite `ttlMs` to check the timing and the later `-32602` error.
The Tasks extension permits retention after expiry.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --task-retention-capture ./captures/task-retention.json
```

To check structured tool output, save the advertised `outputSchema` and the successful `tools/call` result object in one JSON file.
Also include the negotiated MCP `version` as a string.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --mcp-tool-output-capture ./captures/tool-output.json
```

Add `--mcp-tool-output-require-text-mirror` to check the recommendation to include the serialized structured value in a text block.
This check also accepts a capture that has no advertised `outputSchema`.

The checker supports `2025-06-18`, `2025-11-25`, and `2026-07-28`.
It evaluates a subset of JSON Schema 2020-12 and reports unsupported keywords or dialects.
The capture must contain the schema and the result for the same tool.

To check a `2026-07-28` subscription, save the `subscriptions/listen` request object and the SSE response body in one JSON file.
Use `request` for the request object and `sse` for the body string.
Use `sseBytes` instead of `sse` to replay raw response bytes, including malformed UTF-8. Give each byte as an integer from 0 to 255.
Capture JSON accepts supplementary characters in their literal UTF-8 or escaped surrogate-pair form.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --mcp-subscription-capture ./captures/subscription.json
```

The checker accepts a capture that ends after the acknowledgement or a later valid event.
A nonempty `taskIds` filter requires the `io.modelcontextprotocol/tasks` client extension capability.
Each `resourceSubscriptions` entry in the request and acknowledgement must be a valid RFC 3986 URI.
Add `expectedNotifications` to require an exact decoded acknowledgement filter. Give URI and task ID lists in acknowledgement order.
It reports graceful completion when the capture includes the matching final response.

To check a legacy Streamable HTTP session, use `--mcp-legacy-session-capture` with a JSON capture for `2025-06-18` or `2025-11-25`.
Include `version`, `initialization`, `initialized`, `exchanges`, and `replacement`.
Each exchange records the HTTP `method` and `status`. Include `sentSessionId` when the request sends the session header.
Set `requiresSessionId` to `false` for a server probe of an operation that does not look up a session.
The default checks the recommended HTTP 400 for a required session ID. A probe without an ID cannot end the tracked session.
Record the `request` and `response` JSON objects and the `issuedSessionId` for both initialize exchanges.
The checker requires distinct issued session IDs within the capture. Generator strength and global uniqueness require separate evidence.
Record the `request` object for the initialized notification.
Place the first HTTP 404 for the original session ID in the `exchanges` array.
Include the DELETE before that response if the client ended the session.
Include `replacementInitialized` to check the initialized notification with the replacement session ID.
Include `otherSession` to check an active session across termination of the original session.
Give it `initialization`, `initialized`, `beforeTermination`, and `afterTermination` exchanges.
Both ping exchanges must record the second session ID and the request and response JSON objects.
To check the sender's request IDs, include `pingsBeforeTermination` with all completed pings in order before session termination.
Start with the initialize request ID. Each ping must use a new ID and have a matching reply.
Include `replacementPings` and `replacementInitialized` to check the same rule in the replacement session.
The replacement session can use IDs from the original session.

For the concurrent termination fixture, use `version` and `concurrentTermination` at the top level.
Record `initialization`, `initialized`, `otherInitialization`, and `otherInitialized` in `concurrentTermination`.
Also record `beforeTermination`, `delete`, `concurrent`, `otherConcurrent`, and `afterTermination`.
Include the request JSON for each ping. Include the response JSON for each successful ping.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --mcp-legacy-session-capture ./captures/legacy-session.json
```

To check `resources/read`, use `--mcp-resource-read-capture` with a JSON file that contains `version` and an `exchanges` array.
Each entry contains the JSON-RPC `request` and `response` objects.
Set `outcome` to `found`, `missing`, `invalidUri`, or `failed` according to the provider and request.
Use `missingForClient` to check client compatibility. A `2026-07-28` client accepts both `-32602` and legacy `-32002` for a valid resource URI.
For a `found` entry, add `expectedBlobs` to compare the decoded binary content with known bytes.
Give one byte array for each blob in response order. Each byte is an integer from 0 through 255.
For example, `[[0, 255], []]` expects a two-byte blob followed by an empty blob.
For an SSE response, extract the matching JSON-RPC response object before you save the capture.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --mcp-resource-read-capture ./captures/resource-read.json
```

### Progress across concurrent requests

Use `--mcp-progress-capture` with a JSON file that contains the MCP `version` and an ordered `events` array.
Use one request sender and include all overlapping requests with progress tokens. Start before any included token becomes active.
Each event has a `kind` and a `message`. Use `request`, `notification`, or `response` with its JSON-RPC object as `message`.
For a notification on a response stream, set `replyId` to the ID of the request that opened that stream.
Set `replyRequest` to the zero-based index of that request in `events`. This distinguishes streams when request IDs repeat.
All MCP `2026-07-28` progress notifications require both fields.
For MCP `2025-11-25`, use `taskCreated` for a task creation response and `terminalTask` with its original progress token.
Record `terminalTask` when the task reaches a terminal status. The capture must correlate that status with its original token.
The replay checks token uniqueness across concurrent requests and strictly increasing notifications for each active token.
It accepts capture prefixes that end with requests still active.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --mcp-progress-capture ./captures/progress.json
```

Use `--mcp-request-rejection-capture` to check the error response for a rejected JSON-RPC request.

Use `--mcp-request-id-capture` to check outstanding request IDs for MCP `2026-07-28`.
Supply `version` and ordered `events`. Each event has a `kind` and its JSON-RPC `message`.
Use `request` for a send and `response` or `notification` for a receipt by the same sender.
Start before any included request is outstanding and record request sends and response receipts in order.
Use `extensionResultTypes` for result types declared by supported extensions in the trace.
A valid response with an ID releases that ID. Notifications and errors without IDs release no IDs.
Capture prefixes can end with requests still outstanding.

Use `--mcp-http-reply-request-capture`, `--mcp-http-reply-capture`, and `--mcp-http-reply-revision` together.
Supply one raw HTTP request and its response.
For an MCP `2026-07-28` input-required exchange, add `--mcp-http-input-retry-request-capture` with the raw retry POST.
The check compares the operation parameters, request ID, opaque state, and requested input results.
For a request with a null ID, supply the raw pair without reply options.
The check requires an HTTP client error and a JSON-RPC Invalid Request (`-32600`) error.
The error contains a null ID for MCP `2024-11-05` and `2025-06-18`.
The error omits the ID for MCP `2025-11-25` and `2026-07-28`.
Use `--mcp-http-required-metadata-rejection` for an MCP `2026-07-28` POST that lacks a required metadata field.
The check requires HTTP `400` and JSON-RPC Invalid Params (`-32602`) with the request ID.
Use this switch without other MCP reply options.
For MCP `2026-07-28`, a correlated JSON-RPC MethodNotFound (`-32601`) response requires HTTP `404`.
The reply check rejects removed and unallocated MCP error codes in MCP `2026-07-28`.
It checks the HTTP status and required error data for the defined MCP codes.
An unsupported version reply must identify the version in the request metadata and omit it from its supported list.
It reports other legacy codes as an advisory for new implementations.
For an error reply to a request with an invalid log level, it reports whether the reply uses the recommended JSON-RPC code `-32602`.
Keep other request fields valid when you test the log level.
Use `--mcp-http-expect-method-not-found` for a valid MCP `2026-07-28` request to a method the server does not implement.
The check requires both the status and the correlated error code.
Use `--mcp-http-check-origin` to check the Origin policy and CORS response fields for that exchange.
List the permitted Origin values for the capture with `--mcp-http-allowed-origin`. Omit the list for a policy that permits no Origin values.
Use `--mcp-http-compare-origin-tuples` to compare bare HTTP and HTTPS origins by scheme, host, and effective port.
For Origin checks, supply a complete response from an endpoint that echoes permitted Origin values.
For the two MCP 2025 revisions, the Origin check requires a reply to a permitted Origin to expose any issued `Mcp-Session-Id`.
Use `--mcp-local-listener-log` with an isolated Unreal log for a locally run server. Lean checks every recorded HttpServer listener creation for a numeric loopback address and a bound port.
Add `--mcp-http-expect-preflight-approval` for an OPTIONS exchange that must permit the requested method and headers.
The checker uses CORS-safelisted methods and explicit method and header permissions.
Use `--mcp-http-check-task-advertisement` for a `server/discover` capture from a server that supports Tasks.
Use `--mcp-http-check-server-info` for an MCP `2026-07-28` result from a server that reports its identity.
For `subscriptions/listen`, use a capture that includes the completion result.
Use `--mcp-http-check-client-info` to check that an MCP `2026-07-28` POST includes valid client identity in its request metadata.
The discovery result must list `2026-07-28` and declare `io.modelcontextprotocol/tasks` as an object in `capabilities.extensions`.
For MCP `2026-07-28`, the checker verifies missing capability errors for task operations and subscriptions that request task notifications.
Supply the request with matching MCP headers. The reply must use HTTP 400 and JSON-RPC `-32021`.
The `data.requiredCapabilities` object must list only the Tasks extension with empty settings.
For Streamable HTTP POSTs, the request must list both `application/json` and `text/event-stream` in `Accept`.
The checker applies the HTTP version rules to each response head and checks empty content for HTTP 205.
For a Streamable HTTP notification POST, supply the empty HTTP 202 or the HTTP error response.
The MCP 2025-06-18 and 2025-11-25 checker applies the same rule to a client-sent JSON-RPC response.
For an error with a JSON-RPC body, the error must omit the ID.
For an array POST in a Streamable HTTP revision, supply the JSON-RPC Invalid Request reply.
The checker checks the HTTP client error, JSON media type, and revision-specific error ID.
For an SSE GET in MCP 2025-06-18 or 2025-11-25, supply the GET request and response bytes.
For an open SSE connection, the checker accepts the response head and any captured body prefix.
For HTTP 405 or a closed connection, supply the complete response.
The checker validates each complete SSE message and requires `Last-Event-ID` for JSON-RPC responses.
The checker uses the header to identify a resumption attempt. It does not correlate that attempt with the original stream.
For session DELETE in either 2025 revision, supply the request with one `MCP-Session-Id` field and the complete response.
The DELETE checker accepts HTTP 200, 202, 204, 404, and 405. HTTP 405 requires an `Allow` field.
Use `--mcp-http-expect-missing-session-rejection` for a 2025 POST, GET, or DELETE that requires a session ID.
This check requires an absent session header and a complete HTTP 400 response. It excludes initialization.
Use `--mcp-http-expect-session-not-found` for a 2025 POST, GET, or DELETE with a session ID and an HTTP 404 response.
Use the session lifecycle capture to check that HTTP 404 follows termination and that the client reinitializes.
For a 2025 protocol version header rejection, set `--mcp-http-version-rejection-supported-versions` to the server's supported versions.
The checker requires an invalid or unsupported `MCP-Protocol-Version` field and a complete HTTP 400 response.
For a legacy `initialize` exchange, set `--mcp-http-reply-revision` to the returned version and `--mcp-http-initialization-maximum-version` to Unreal's configured maximum.
The checker requires an echo of a supported offer or the newest enabled legacy version for an unsupported offer.
For a successful 2025 exchange after initialization, any supplied version header must match the capture revision.
If the capture omits the header, the checker uses the supplied capture revision as the server's inferred version.
For a successful MCP 2026-07-28 request, the checker compares the standard headers with the JSON-RPC body.
The checker rejects an `Mcp-Session-Id` response field on an MCP 2026-07-28 POST.
Use `--mcp-http-require-sse-buffering-disabled` to check the recommendation to send one `X-Accel-Buffering: no` field on an MCP 2026-07-28 SSE POST reply.
It checks the required cache hints for complete results and checks that interim results omit cache hints.
It checks complete results for `server/discover`, `tools/list`, `resources/list`, and `resources/read` against the selected revision.
When `mimeType` is present, the checker validates the media type name, subtype, and parameter syntax.
MCP `2025-11-25` and `2026-07-28` icon checks accept HTTP or HTTPS URLs and Base64 data URLs.
For a complete `tools/call` reply, it checks the call parameters and tool result shape.
For an MCP tool call, use `--mcp-http-tool-descriptor-capture` with the tool object from `tools/list`.
The checker matches the descriptor name to the call and checks successful complete results against any advertised output schema.
Add `--mcp-http-check-tool-input` to require a successful complete result and check the request arguments against `inputSchema`.
The checker validates omitted `arguments` as an empty object.
Use `--mcp-http-expect-tool-input-rejection` with the descriptor to check schema-invalid arguments and the revision's error reply.
It requires `isError: true` in a complete tool result, or JSON-RPC Invalid params (`-32602`) on `2024-11-05` and `2025-06-18`.
For `2024-11-05`, this option checks Unreal's direct POST compatibility exchange and its input schema.
For MCP 2026-07-28, it also validates the annotated `Mcp-Param-*` headers.
With valid standard headers, a parameter-header failure must return HTTP 400 and JSON-RPC error -32020 with the request ID.
For legacy `initialize`, use the selected revision. The checker validates both bodies and any issued Streamable HTTP session ID.
For an HTTP success reply to legacy `ping`, the checker requires a correlated JSON-RPC result with an empty object.
For a complete MCP 2025-11-25 SSE POST reply, the checker accepts a priming event with an ID and empty data.
Use `--mcp-http-check-sse-priming` to check the recommendation to send it as the first event.
Use this switch with the three MCP HTTP capture options.
For `input_required`, it checks the revision, request method, state string, and requested client capabilities.
Use `--mcp-http-standard-header-rejection` to check that a mismatch returns HTTP 400 and JSON-RPC error -32020 with the request ID.
Use `--http-capture-ends-at-close` to identify a clean close for a close-delimited response.
Use `--mcp-http-reply-extension-result-type` for any negotiated extension result types that the reply uses.
Supply `task` for a Tasks extension handle. The checker validates its shape and the client's declared capability.
For Tasks operations, the checker validates the routing header and checks the returned status or acknowledgement.
It rejects progress and log notifications on SSE replies with a task handle or to a Tasks operation.
For `subscriptions/listen`, a successful reply requires SSE. The checker accepts a capture through the last complete SSE event.
Omit `--http-capture-ends-at-close` for an open subscription capture.
Use `--mcp-http-require-graceful-subscription-close` to require the correlated completion result and a complete HTTP response.
Use `--mcp-http-require-subscription-cancellation` to check a capture that explicitly expects a cancellation notification.
It requires a cancellation notification with the subscription request ID and a complete HTTP response.
Use both options to require the cancellation notification and the completion result.
For a close-delimited response, record EOF and supply `--http-capture-ends-at-close`.
Capture a subscription request and its reply through server-initiated shutdown.
Replay the exchange with the MCP HTTP capture options and revision `2026-07-28`.
Set both subscription closure options to check the required cancellation notice and the recommended completion result.
For concurrent progress, capture and replay each request and response pair with revision `2026-07-28`.
Save `version`, the original body as the JSON string `request`, and the error envelope as the JSON object `response`.
The checker verifies the error code and request ID for the specified revision.

The MCP list checker takes a captured JSON response body from one of the four modeled revisions.
Give it the method and the string ID from the request.
Set `--mcp-list-protocol-version` to the revision used for the exchange. The default is `2026-07-28`.
Set `--mcp-list-check-tool-names` for a `tools/list` response in MCP `2025-11-25` or `2026-07-28`.
This option checks the recommended name syntax and case-sensitive uniqueness within the captured page.
Set `--mcp-list-check-icon-sizes` in MCP `2025-11-25` or `2026-07-28` to check that each supplied icon size uses `WxH` or `any`.
Use `--mcp-tool-catalogue-capture` or `--mcp-resource-catalogue-capture` to check cursor continuation across all pages in any of the four modeled revisions.
For MCP 2026-07-28, add `--mcp-tool-catalogue-repeat-capture` to compare tool names and order across two complete reads.
For MCP `2026-07-28`, use `--mcp-tool-catalogue-independence-directory` to compare the tool sets in `first-before.json`, `second.json`, and `first-after.json`.
Read the first and last catalogues on one connection with another request between them.
Read the second catalogue on a different connection.
Use the same authorization for all three reads and record the connection and request sequence separately.
Use the same authorization and keep the registered tool set stable between reads. Page boundaries can differ.
For MCP `2025-11-25` and `2026-07-28`, the tool catalogue check also checks name recommendations and uniqueness across pages.
For MCP `2026-07-28`, the catalogue check requires the same `cacheScope` on all pages.
It also checks the required `protocolVersion` and `clientCapabilities` metadata on each request.
Supply a JSON array with one object per exchange in order. Each object contains the JSON-RPC `request` and `response`.
For the three initialization revisions, include `sentSessionId` in every exchange that used a session ID.
Start with a request without a cursor. Copy each response cursor into the next request. End with a response without a cursor.
The catalogue checker reports the total number of descriptors and pages.

Use `--mcp-invalid-cursor-capture` to check the invalid cursor recommendation for `tools/list` or `resources/list`.
Save the original JSON-RPC `request` and `response` objects in one JSON file.
Send a cursor that the test fixture identifies as invalid for that catalogue.
The checker requires a supplied cursor and a correlated JSON-RPC `-32602` error for the requested revision.

```bash
uv run --no-project python ./VerifyHttpAndMcp.py --mcp-list-response-capture ./captures/tools-list.json --mcp-list-method tools/list --mcp-list-request-id lean-tools
uv run --no-project python ./VerifyHttpAndMcp.py --mcp-list-response-capture ./captures/resources-list.json --mcp-list-method resources/list --mcp-list-request-id lean-resources --mcp-list-protocol-version 2025-11-25
```

For MCP `2026-07-28` `tools/list`, pass `--mcp-list-sensitive-parameters` with a JSON policy file.
Use tool names as keys and lists of property paths as values, for example `{"example":[["account","token"]]}`.
Use only tools and property paths in the captured page. The checker rejects annotations on those paths and their descendants.
The tool provider supplies the sensitivity classification.

The checker accepts `tools/list` and `resources/list`.
It checks the JSON-RPC envelope, descriptor fields, and optional next cursor.
The `2026-07-28` check also requires the complete tag and cache hints.
Use a decoded JSON body without HTTP headers.
