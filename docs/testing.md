# Build and validation matrix

This document describes the checks that are expected to fail when the relevant
contract is broken. A green configure step is not a test result.

## AUI rc.33 and CTest

The project pins AUI `v8.0.0-rc.33`. Its `aui_enable_tests(kuni)` macro imports
GoogleTest, creates the `Tests` executable from `tests/*.cpp`, and enables
CTest, but its `gtest_add_tests` call is intentionally commented out. Kuni
therefore registers one explicit CTest driver in `cmake/KuniCTest.cmake`. The
driver writes a GoogleTest XML result and rejects an empty selection or a local
run in which every test was skipped.

Clang 23 rejects rc.33's zero-argument signal emission: the namespace-level
`ASignalInvokable` concept cannot access `ASignal::invokeSignal`, which friends
`AObject` only. `KuniAuiCompatibility.cmake` evaluates that same requirement in
the friend class instead. It generates header overlays in the build directory
for Kuni targets compiled with Clang 23+, checks the reviewed original headers'
SHA256, and leaves the AUI version and shared dependency cache unchanged.
The `ATimer` overlay redirects its sibling includes through the same include
root, preventing a second `AObject` definition. Regression tests cover both
signal-first and timer-first include order. Signal dispatch and object layout
remain the same. A different header is a configure error, so an AUI upgrade
requires reviewing and retiring this compatibility fix.

The `local` suite sets every service gate (`KUNI_TEST_TELEGRAM`,
`KUNI_TEST_TELEGRAM_MUTATIONS`, `KUNI_TEST_OPENAI`, `KUNI_TEST_VISION`,
`KUNI_TEST_EMBEDDING`, `KUNI_TEST_AUDIO`, `KUNI_TEST_SD`, and `KUNI_TEST_WEB`)
to `0` and clears `KUNI_ENV_FILE`. Network tests are excluded with
`--gtest_filter=-*Integration*`. This is a default-deny policy, not a claim that
the external services are healthy.

The `live` suite selects `*Integration*` only. It is not registered unless
`-DKUNI_ENABLE_LIVE_TESTS=ON` is used, and the Python driver returns CTest's
skip code (77) when none of the explicit `KUNI_TEST_*` gates is set to `1`.
The live tests additionally require explicit endpoint/model variables (for
example `KUNI_LLM_URL` and `KUNI_LLM_MODEL`) and bounded request timeouts.
TDLib and video futures have per-operation event-loop deadlines; the watchdog
stops when a result or exception arrives. Local future-only regressions check
prompt completion, queued delivery, concurrent completion/registration, exceptions
and idle-loop timeout without using any service. These regressions also run in
the portable sanitizer jobs. The adapter registers callbacks and reads completion
under the pinned AFuture's mutex because rc.33's public lookaheads are unlocked.
The CTest driver also limits the whole live suite. Set only
the service gates and credentials intended for that run; do not commit them or
put them in an implicit `.env` file.

Provider adapter regressions can run without external credentials or provider
traffic. `ProviderTransportTest` starts an HTTP mock bound only to loopback and
checks the configured route, headers, payloads, streaming/tool flow, bounded
retry behavior, and fail-before-request cases; `ProviderAnthropicTest` exercises
request/response and SSE conversion; `ConfigEnvironmentTest` verifies environment
overlays and rejects invalid configuration. Run these with the private env file
and live-service gates absent, for example:

```sh
env -u KUNI_ENV_FILE -u KUNI_TEST_OPENAI -u KUNI_TEST_EMBEDDING \
  -u KUNI_TEST_VISION -u KUNI_TEST_AUDIO -u KUNI_TEST_SD -u KUNI_TEST_WEB \
  build/release/bin/Tests \
  --gtest_filter='ProviderTransportTest.*:ProviderAnthropic.*:ConfigEnvironment.*'
```

These tests establish local protocol/configuration behavior only. They do not
establish credentials, provider availability, or a live provider request.

Telegram live tests disable interactive authentication by default and bound both connection
and TDLib operations. For a manual first login, the private environment may explicitly set
`KUNI_TELEGRAM_INTERACTIVE_AUTH=1`; the test then allows a bounded 180-second TTY prompt for the
Telegram code and optional cloud password. Secret prompts disable terminal echo. Never place the
one-time code in Git or a chat transcript. Without that opt-in, phone/code/password must already be
in the private environment or the test fails closed. `AuthenticatesReadOnlyAndClosesCleanly` is a
read-only account connectivity check that does not fetch chats/messages or send anything.
Authentication and TDLib initialization errors are reduced to fixed allowlisted categories;
raw server text, phone numbers, codes, and passwords are never logged. Client-update, rejected-app-credential,
account-block, signup-policy, and flood-limit responses stop the flow instead of repeatedly
prompting. Unknown responses remain redacted and retain the existing bounded retry prompt.
`PostMessage` additionally requires
`KUNI_TEST_TELEGRAM_MUTATIONS=1` and an explicit nonzero `KUNI_OWNER_CHAT_ID`;
it never uses the default owner ID as a mutation target. The read-only
`GiftMessage` test requires `KUNI_TEST_TELEGRAM_CHAT_ID` and
`KUNI_TEST_TELEGRAM_MESSAGE_ID` pointing to an accessible gift message. Exact gift
formatting is checked separately with local TDLib objects and strict mocks.
The shared C++ `util::telegramPostMessage` path explicitly attaches
`messageSendOptions` with zero paid-message stars and paid broadcasts disabled
for text, photo, and voice-note sends. `PostMessageTest` verifies the photo and
voice-note request shapes through strict `sendMessage` mocks (using the checked-in
JPEG and audio fixtures); the photo regression also removes the temporary JPEG
written by the sender. These are offline request-shape proofs, not live media
delivery checks.

The optional `kuni.telegram-availability` test is not a TDLib authentication
test and does not prove that an account can log in. With
`KUNI_TEST_TELEGRAM_PROBE=1`, it performs one bounded DNS/TCP or TLS connection
to the explicitly supplied `KUNI_TELEGRAM_PROBE_HOST` and
`KUNI_TELEGRAM_PROBE_PORT` (default port `443`; transport defaults to `tls`).
It performs no TDLib handshake, API request, database creation, or credential
read. Without the probe gate, CTest records a skip (`77`) and opens no socket.
The report contains only status, endpoint, transport, timing, and a stable
error class; raw resolver/TLS/socket messages are intentionally omitted.

```sh
cmake --preset release -DKUNI_ENABLE_LIVE_TESTS=ON
KUNI_TEST_TELEGRAM_PROBE=1 \
KUNI_TELEGRAM_PROBE_HOST=example.telegram-dc.invalid \
ctest --test-dir build/release -R kuni.telegram-availability --output-on-failure
```

Use the actual Telegram/TDLib DC host or an approved proxy endpoint for a
transport check. A successful TLS connection is evidence only for that host,
port, route, and time; a failure does not distinguish Telegram outage from
local DNS, firewall, proxy, or certificate policy without additional public
diagnostics.

`.env.example` lists supported variable names without credential values. Keep a
filled copy outside Git and point `KUNI_ENV_FILE` at it explicitly.

### One-shot Telegram group creation and text smoke (C++/TDLib)

`InteractiveCreateSelfOnlyGroup` and `InteractiveSelfOnlyGroupTextSmoke` are manual,
explicitly gated C++ integration tests using `TelegramClientImpl` and typed TDLib
requests. They are not run by CI or the ordinary local suite. Both require an
already-authorized session and instantiate `TelegramClientImpl(false)`: if TDLib asks
for any login input, the test fails closed instead of reading phone/code/password
from the environment or prompting. The create operation uses an empty participant
list; after TDLib returns the chat, it verifies chat ID/title/type, creator, active
membership and the exact one-member list. The text smoke rechecks the same invariants
immediately before sending its fixed text, then waits for the matching TDLib send
success/failure update when the returned message is pending. Neither operation lists
other chats, reads `KUNI_OWNER_CHAT_ID`, or contacts a provider.

Each operation reserves its own owner-only mode-0600 receipt exclusively before
opening the client, and flushes a pending/may-have-been-sent record before the
non-idempotent request. Create stores the returned chat ID before verification; text
stores its message ID and outcome. Existing receipts, even partial or uncertain,
block another operation; do not delete one, change its path, or use another filename
as a retry mechanism. A timed-out outer wait leaves the pending receipt intact. This
is an at-most-one attempt per receipt, not an exactly-once Telegram guarantee. Raw
TDLib error text is not persisted or printed, and native core dumps are disabled.

Offline C++ fixtures cover request shape, explicit confirmation, pending-before-send,
group identity/membership and delivery-state handling without loading TDLib or
contacting Telegram. They do not establish live service success or power-loss
durability on every filesystem.

```sh
# Local C++ regressions; no Telegram access:
build/release/bin/Tests --gtest_filter='TelegramInteractiveCheck.*'

# Create a new group only if no group-operation receipt exists and you explicitly
# authorize a new creation. Never replace an existing receipt to force a rerun.
KUNI_ENV_FILE=/private/kuni/live.env \
KUNI_TEST_TELEGRAM=1 KUNI_TEST_TELEGRAM_INTERACTIVE=1 KUNI_TEST_TELEGRAM_MUTATIONS=1 \
KUNI_TEST_TELEGRAM_CONFIRM_CREATE_GROUP=1 \
KUNI_TEST_TELEGRAM_GROUP_RECEIPT=/private/kuni/create-group-once.json \
build/release/bin/Tests --gtest_filter='TelegramIntegration.InteractiveCreateSelfOnlyGroup'

# One fixed visible message, only if its existing operation receipt is absent.
KUNI_ENV_FILE=/private/kuni/live.env \
KUNI_TEST_TELEGRAM=1 KUNI_TEST_TELEGRAM_INTERACTIVE=1 KUNI_TEST_TELEGRAM_MUTATIONS=1 \
KUNI_TEST_TELEGRAM_CONFIRM_SEND_TEXT=1 \
KUNI_TEST_TELEGRAM_GROUP_RECEIPT=/private/kuni/create-group-once.json \
KUNI_TEST_TELEGRAM_GROUP_TEXT_RECEIPT=/private/kuni/group-text-once.json \
build/release/bin/Tests --gtest_filter='TelegramIntegration.InteractiveSelfOnlyGroupTextSmoke'
```

The historical group-create and text receipts already exist in the configured
private profile. Their operations must not be replayed; the corresponding live test
will skip when the receipt path already exists.

### Designated-group participant check (C++/TDLib live integration test)

`tests/TelegramInteractiveCheck.cpp` and `tests/TelegramIntegrationTests.cpp`
exercise the project's C++ `TelegramClientImpl` and typed TDLib API. No Python
Telegram client or separate runtime implementation is used. Offline C++ tests
use an in-memory `ITelegramClient` fixture and do not load TDLib or contact
Telegram. The live phase is explicitly gated and has two modes:

* `InteractiveParticipantInspect` checks that the authenticated Kuni ID differs
  from `KUNI_OWNER_CHAT_ID`, reads only the specified group, verifies its title,
  basic-group type, creator, active membership, and exact member list, and records
  whether that list is exactly the Kuni account (`self_only_verified`). It sends no
  mutation.
* `InteractiveParticipantAddPapik` additionally requires both
  `KUNI_TEST_TELEGRAM_MUTATIONS=1` and
  `KUNI_TEST_TELEGRAM_CONFIRM_ADD_PAPIK=1`. It may send at most one
  `addChatMember`, only to the verified group and the configured distinct Papik ID,
  and verifies the resulting member status before reporting success.

Both modes require `KUNI_TEST_TELEGRAM=1`, `KUNI_TEST_TELEGRAM_INTERACTIVE=1`,
the existing positive `KUNI_OWNER_CHAT_ID`, a private existing group-creation
receipt, and a private receipt prefix. The test derives the group ID from that
mode-0600 creation receipt and compares the live TDLib result to it. It never
enumerates chats, calls `getUser`, sends a message, or changes moderation status.
The existing group is basic. The `group_admin_ban_user` tool therefore refuses
to present its permanent-ban semantics for that chat type: TDLib's basic-group
`banChatMember` operation only removes the member and ignores the ban duration,
so a separately authorized supergroup is required for actual ban/unban/promote
coverage. Provider/media testing remains independent and requires runtime
endpoint/model/key plus explicit request bounds.

The interactive operation receipt is exclusive, owner-only mode 0600, and records
private IDs outside public test output. It is reserved before TDLib is opened; a
pending marker is fsynced before the invite request. Existing receipts block
repeats, including after failed or unknown outcomes. A new receipt is not a way to
retry an operation; inspect the private result and diagnose first. Raw server
errors are never copied into the test result or receipt.

```sh
# Offline C++ tests (no Telegram access):
build/release/bin/Tests --gtest_filter='TelegramInteractiveCheck.*'

# Read-only live inspect, after configuring the private env and both receipt paths:
KUNI_ENV_FILE=/private/kuni/live.env \
KUNI_TEST_TELEGRAM=1 KUNI_TEST_TELEGRAM_INTERACTIVE=1 \
KUNI_TEST_TELEGRAM_GROUP_RECEIPT=/private/kuni/test-group-create.receipt.json \
KUNI_TEST_TELEGRAM_INTERACTIVE_RECEIPT_PREFIX=/private/kuni/interactive-check \
build/release/bin/Tests --gtest_filter='TelegramIntegration.InteractiveParticipantInspect'

# Add is a distinct mutation and needs both explicit mutation gates, plus user approval:
KUNI_ENV_FILE=/private/kuni/live.env \
KUNI_TEST_TELEGRAM=1 KUNI_TEST_TELEGRAM_INTERACTIVE=1 \
KUNI_TEST_TELEGRAM_MUTATIONS=1 KUNI_TEST_TELEGRAM_CONFIRM_ADD_PAPIK=1 \
KUNI_TEST_TELEGRAM_GROUP_RECEIPT=/private/kuni/test-group-create.receipt.json \
KUNI_TEST_TELEGRAM_INTERACTIVE_RECEIPT_PREFIX=/private/kuni/interactive-check \
build/release/bin/Tests --gtest_filter='TelegramIntegration.InteractiveParticipantAddPapik'
```

The live add example is not a retry instruction: the already-rejected invitation
attempt has a retained receipt and must not be repeated until its failure is
understood and a new operation is explicitly authorized.

### One-shot Papik direct message (C++/TDLib)

`InteractivePapikDirectMessage` is a separate, explicitly gated one-message
mutation. It uses `TelegramClientImpl(false)` and the positive `KUNI_OWNER_CHAT_ID`
as the Papik user ID; it never uses the basic test-group ID. Before sending, the
helper reads only that exact user, requires `userTypeRegular`, rejects a positive
`paid_message_star_count`, resolves `createPrivateChat(..., force=false)`, and
requires a private chat whose `user_id` is exactly Papik. It constructs a fixed
text message with link previews disabled and zero paid-message stars. No resend,
album, media, provider, chat enumeration, or other target is attempted.

The receipt is reserved before opening TDLib and records a pending/unknown-send
state before the single `sendMessage`. Existing receipts block repeats; a new
filename is not a retry mechanism. TDLib's send-success/failure update carries
an `old_message_id` that can differ from the final message ID, so the C++ helper
matches either the temporary ID or the returned message ID and persists the final
ID. A failure, timeout, or uncertain close remains non-retryable. Raw TDLib error
text and private IDs remain outside public test output.

Offline fixtures cover the regular/private target checks, paid-message refusal,
explicit confirmation gate, pending-receipt failure, exact request options, the
temporary-to-final send-ID transition, and the bounded incoming-reply filter.
This is local proof of request shape and receipt ordering, not proof of a live
Telegram delivery.

```sh
# One fixed DM, only when its dedicated receipt is absent and the user explicitly
# authorizes this exact bounded action. Never replace an existing receipt.
KUNI_ENV_FILE=/private/kuni/live.env \
KUNI_TEST_TELEGRAM=1 KUNI_TEST_TELEGRAM_INTERACTIVE=1 \
KUNI_TEST_TELEGRAM_MUTATIONS=1 KUNI_TEST_TELEGRAM_CONFIRM_SEND_DM=1 \
KUNI_TEST_TELEGRAM_DM_RECEIPT=/private/kuni/papik-dm-once.json \
build/release/bin/Tests --gtest_filter='TelegramIntegration.InteractivePapikDirectMessage'
```

After Papik has replied, `InteractivePapikDirectMessageRead` performs a separate
read-only check. It reads the already-confirmed DM receipt, resolves only that
same private chat, verifies that the receipt belongs to the current Kuni session
and the currently configured Papik target, and requests at most 11 history
messages around the sent message ID (`offset=-10`, `limit=11`). It accepts only
a newer incoming text message whose sender is the exact Papik user; it does not
enumerate chats, fetch unrelated history, send anything, mark messages read, or
call a provider.
The read receipt is separate and mode 0600. The reply text is kept only in that
private receipt; test output reports only the bounded verdict.

```sh
KUNI_ENV_FILE=/private/kuni/live.env \
KUNI_TEST_TELEGRAM=1 KUNI_TEST_TELEGRAM_INTERACTIVE=1 \
KUNI_TEST_TELEGRAM_DM_RECEIPT=/private/kuni/papik-dm-once.json \
KUNI_TEST_TELEGRAM_DM_READ_RECEIPT=/private/kuni/papik-dm-read-once.json \
build/release/bin/Tests --gtest_filter='TelegramIntegration.InteractivePapikDirectMessageRead'
```

## Presets and local commands

Presets use Ninja and put each mode in a separate `build/<preset>` directory:

```sh
cmake --preset release
cmake --build --preset release
ctest --preset local
```

Useful opt-in modes are:

```sh
cmake --preset asan-ubsan
cmake --build --preset asan-ubsan
ctest --preset asan-ubsan

cmake --preset tsan
cmake --build --preset tsan
ctest --preset tsan

cmake --preset coverage
cmake --build --preset coverage
ctest --preset coverage

cmake --preset portable
cmake --build --preset portable
ctest --preset portable
```

Sanitizers and coverage must use separate build trees. Kuni's flags are
target-scoped. ThreadSanitizer also builds the pinned AUI from source with
instrumentation and a separate AUI.Boot cache identity: cached uninstrumented
AFuture template instantiations can otherwise hide atomic synchronization from
TSan even when Kuni's own header instantiations are instrumented. No reports are
suppressed. Other cached third-party dependencies are not guaranteed to be
instrumented. Address plus
Undefined Behavior Sanitizer uses `-fno-sanitize-recover=all` and frame
pointers; the CTest preset requests LeakSanitizer (`detect_leaks=1`) where the
platform runtime provides it. ThreadSanitizer is a separate mode and is not
combined with ASan. A Darwin toolchain that does not ship LeakSanitizer will
report that limitation rather than silently turning leak checks into a pass.
The full application enters through AUI's desktop wrapper; for a fully clean
application sanitizer run, configure the AUI dependency itself with
`AUI_CATCH_UNHANDLED=OFF` rather than treating a target flag as retroactive
instrumentation of an already-built cached AUI library. The portable target
does not compile this signal handler.

## Windows boundary

Windows CI runs `KuniPortableTests`, which links real Kuni unit sources for
JSON, Unicode/time formatting, retry/SSE decoding, message tracking, the
environment parser, terminal streaming, and bounded future waiting. Windows
additionally sets `AUIB_NO_PRECOMPILED=ON` so AUI
and GoogleTest are built with the runner's MSVC toolset; otherwise a cached
binary built by a different MSVC STL can fail at link time on `__std_*` symbols.
It is a genuine C++ target and CTest run, not a configure probe. The full desktop target deliberately fails at configure time on Windows
until `util/FileWatcher` has a native implementation and the unconditional
`AUI/Platform/unix/UnixIoThread.h` dependency is removed. The workflow records
this as a full-build gap instead of turning unsupported code into a decorative
pass. No full Windows application artifact is published.

## Hot-reload smoke

`tools/validation/hot_reload_smoke.py` starts the actual executable in a
temporary directory, waits for the readiness log, edits `config.toml` in
place, requires both the watcher marker and a subsequent successful config
load, then sends a newline for the application's normal shutdown. It limits
the log to 8 MiB, bounds readiness/reload/cleanup, records JSON plus the log,
and terminates the process group on timeout. It never uses a shell pipeline or
an unconditional `kill -9`; a forced kill is only the last bounded cleanup
fallback after SIGTERM fails. The harness itself has tests for success, early
crash, missing reload, malformed reload output, and an unresponsive process.

```sh
python3 -B -m unittest discover -s tools/validation -p 'test_*.py' -v
python3 -B tools/validation/hot_reload_smoke.py \
  --executable build/bin/kuni \
  --artifact-dir build/validation/hot-reload
```

## Application archives

Full Linux and macOS jobs produce a TGZ archive and a ZIP application bundle,
respectively. These packages require a compatible OS and architecture plus the
external runtime libraries used by the runner, including FFmpeg. With the current
static AUI build, the pinned packaging macros do not bundle those system libraries;
`AUI_INSTALL_RUNTIME_DEPENDENCIES=TRUE` does not make these archives self-contained.
CI extracts the generated archive outside the build tree, requires exactly one
executable, and repeats the native hot-reload and graceful-shutdown check. It also
records ELF or Mach-O runtime library requirements in the validation artifact.
That smoke test runs on the build runner, where the dependencies are already
installed; it does not establish clean-machine compatibility.

## Allocation and timing evidence

The optional `allocation-evidence` preset builds two copies of the actual
`util::OpenAIEventDecoder` workload. `KuniSseAllocation` counts C++ `new`/
`delete` calls, requested bytes, and requested peak/live bytes. `KuniSseTiming`
has no allocation hooks. Both consume bounded runtime input and verify event
count plus a checksum; `collect_sse_evidence.py` repeats chunk sizes 1, 17,
and 1024 and stores binary/source hashes and JSON results.

```sh
cmake --preset allocation-evidence
cmake --build --preset allocation-evidence
python3 -B tools/validation/collect_sse_evidence.py \
  --allocation build/allocation-evidence/bin/KuniSseAllocation \
  --timing build/allocation-evidence/bin/KuniSseTiming \
  --output build/allocation-evidence/sse-evidence.json
```

The counters are not malloc/realloc counts, syscall counts, copy-byte counts,
RSS, or a leak proof. `realloc_calls` and `copy_bytes` are intentionally
reported as `null`; no universal speedup is claimed. Compare separate timing
runs only when the same input, binary, host, and build settings are recorded.
