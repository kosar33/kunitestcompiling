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

### One-shot Telegram group creation (manual POSIX operator tool)

`tools/validation/telegram_create_group.py` is a separate, explicitly confirmed
mutation runner for the TDLib 1.8.62 JSON API. It is never invoked by CTest or CI.
It uses an **existing authorized session** only; it cannot ask for a phone, login
code, password, or provider credential. The only mutation is one
`createNewBasicGroupChat` request with an empty `user_ids` list. Telegram itself
creates the normal group-created service event; the runner sends no user message.
Two read-only requests verify that the returned chat is the requested basic group
and the account is its creator and sole member. It does not list other chats.

```sh
python3 -B -m unittest discover -s tools/validation -p 'test_telegram_create_group.py' -v
# Only after explicit account-owner authorization:
python3 -B tools/validation/telegram_create_group.py \
  --env-file /private/kuni/live.env \
  --tdjson /absolute/path/to/libtdjson.so \
  --receipt /private/kuni/create-group-once.json \
  --title 'Kuni interactive test' --confirm-create-group
```

The environment must be a user-owned regular file with mode `0600`; symlinks are
rejected. Only API ID/hash and the existing database/files directory fields are
selected, without shell evaluation. The receipt directory must already exist,
be user-owned, and not be group/world-writable. The receipt is reserved exclusively
**before loading TDLib**, then a durable pending marker is flushed before sending
the create request. The returned `chat_id` is saved immediately, before verification
or close; the receipt stays `0600`. Every existing receipt, even partial, pending,
rejected or failed, blocks another run. This is at-most-one attempt **per receipt**,
not an exactly-once Telegram transaction. Never delete/change the receipt or choose
another path to work around an uncertain result: inspect Telegram manually first.

The operation deadline is 60 seconds plus a separate 10-second close deadline.
The receive loop remains active until `authorizationStateClosed` or that deadline.
A late creation response during close is retained. A confirmed creation with a
verification/close failure is reported as `created_unverified`, not "not created";
a lost response is `outcome_unknown_do_not_retry`. There are no automatic retries.
Native core dumps are disabled; raw TDLib logging goes to `logStreamEmpty`, without
a Python log callback (TDLib's level-zero callback is a fatal-error path). Public
output includes status/title/counts only; account/chat IDs stay in the private
receipt. Offline fake-transport tests exercise gates, schema, pending ordering,
unknown outcomes, membership rejection and bounded close; they do not prove live
account/network availability or power-loss durability on every filesystem.

`telegram_group_text_smoke.py` is a separate one-shot live text smoke for the
same previously verified self-only group. It rechecks group type, title, creator,
and sole-member status immediately before sending, then waits for TDLib send-success
confirmation. It never reads or uses `KUNI_OWNER_CHAT_ID`, does not enumerate chats,
and stores a separate private mode-0600 receipt before sending. Any existing receipt,
including an unknown outcome, blocks retry. Use only after the account owner explicitly
requests a visible message; the message remains in Telegram for the owner to see.
Its offline tests use a fake transport and send nothing.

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
