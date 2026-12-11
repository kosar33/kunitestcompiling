# Kuni fork and Telegram testing — requirements ledger

This file records the direct requirements from the human messages in the current conversation trajectory. It separates the original fork-wide objective from the later Telegram live-test work, and separates user requirements from implementation choices and observed status. It is a working specification, not a claim that every item has been completed.

## Source and interpretation

- Read the complete persisted trajectory for this session and identified 63 direct user messages, plus one user-approval event. The user messages are ordered by their event sequence numbers below; automatic summaries and agent messages are not treated as user requirements.
- Two attached images were reviewed. One describes broad software-testing dimensions; the other shows the user's GitHub commit list. The user's subsequent text requires quality comparable to AUI, better test coverage, use of the user's GitHub nickname rather than a personal display-name placeholder, and validation on GitHub runners before upstream integration.
- Several short messages only make sense with their preceding exchange; their intent is recorded only where that context is clear. Ambiguous wording is explicitly left unresolved instead of silently translated into a technical requirement.

## A. Main project objective: clean integration of the fork into Kuni

1. Review the user's fork, its existing PR and commits, and bring the fork into a clean, high-quality state for eventual integration into upstream `Alex2772/kuni`. Use AUI and preserve its idioms. [seq 16, 70, 99, 123, 134, 160–162, 218, 2384, 2393, 4702]
2. Do not mistake the user's PR #5 in `kosar33/kunitestcompiling` for the PR-format example. Find examples among closed upstream Kuni PRs authored by the user's GitHub account. [seq 70, 99, 134, 160–162]
3. Update from the user's Kuni fork broadly, not just one branch. [seq 218]
4. The user's correction to the workflow is controlling: do the work and run CI on `kosar33/kunitestcompiling` first. Upstream integration/PR comes only after the fork is clean and the relevant CI results have been checked. Do not repeat the earlier premature opening of upstream PR #80; the current recorded state is that PR #80 is closed. [seq 7072, 7091, 7104]
5. Attribute commits to the user's GitHub nickname, not a personal display name or placeholder. [seq 7240, 7289]
6. Keep C++ application/test work in C++ and use AUI where appropriate. Do not replace AUI types or infrastructure for convenience; change/extend AUI only when the case is justified. [seq 4702, 5610, 5662, 5683, 5744]
7. Consider useful configurable TOML options and explicit support for multiple provider API standards as part of the project. [seq 4951]
8. The early note “only on my/your own model, without parameters” (seq 4983) is retained as an historical constraint, but its exact scope is unclear from the text alone. Do not use it to infer unbounded provider access or to overwrite the present runtime configuration.

## B. Quality and validation expectations

1. Deliver a thorough result, not merely a report: test coverage should exceed the existing baseline and be comparable in engineering quality to AUI. [seq 4702; attached testing taxonomy at seq 4703]
2. Include local and integration tests, including tests that use a real account only when the required parameters are explicitly supplied. Never commit the user's account or key. Use private environment/configuration rather than hard-coding credentials; tests must be opt-in/gated. [seq 4702]
3. Include a bounded check of Telegram server connectivity; distinguish transport reachability from successful TDLib authentication or full service health. [seq 4702]
4. Provide a usable TUI. Validate on multiple environments and operating systems, preferring real GitHub CI runners over pretending that an OS/container simulation proves native behavior. [seq 4702, 7104]
5. After functional and platform checks, investigate memory leaks, allocation behavior, and the user's stated “репликации”, then optimize; assembler-course material in `tg-research` may inform the optimization. “Репликации” is not sufficiently precise to substitute with “reallocations” or a different metric without confirmation. [seq 4702]
6. The supplied testing-taxonomy image is a breadth reference (functional/non-functional, unit through end-to-end, smoke/regression/retest, black-/white-box and positive/negative cases), not evidence that all those dimensions have already been implemented.

## C. Telegram account roles and authorization

1. The already-authorized TDLib session is Kuni's/neural account. Papik is the user's separate personal Telegram account. These identities must never be conflated. The earlier opposite assumption was an agent error. [seq 14661; correction recorded and acted on before seq 14706]
2. The user asked where to configure their own account ID, then confirmed “готово”. The applicable setting is the existing `KUNI_OWNER_CHAT_ID` entry in the private `live.env`, representing the owner's personal user/private-chat ID. Replace its value; do not add a duplicate, use the group ID, or recompile just for this value. Do not expose the value in chat, receipts intended for public output, logs, or Git. [seq 14238, 14248–14250, 14661, 14706]
3. The user explicitly authorized interactive checks of the possible participant/message operations: add/remove, ban/unban, promote/appoint, messages and DMs, etc. The user specifically asked for broad live coverage of images, audio, video, stickers, GIFs and other supported functionality. Use only the user's designated Papik account and the designated test group; do not expand to other users/chats. [seq 14229, 14238, 14250, 14494, 14661]
4. This is authorization to test, not permission to claim unsupported coverage or to ignore a rejected/uncertain outcome. Existing one-shot mutation receipts remain authoritative: inspect and diagnose the prior Papik-add rejection before any new attempt. Never silently repeat a rejected or uncertain mutation.
5. The already-created test group and the already-sent single text smoke are completed actions. Do not recreate the group or replay the text smoke. The user confirmed the group was visible. [seq 13819, 14206; text smoke was a separate one-shot after the interactive-test request]

## D. Implementation boundary for interactive tests

1. Do not add the Telegram live test runner as a Python implementation in the main Kuni repository. Implement the operator/live path using the project's existing C++/TDLib path, including `TelegramClientImpl`; retain C++ offline fixtures for deterministic regression tests. Python may remain for unrelated existing repository validation/harness tools, but it must not be the implementation of these Telegram operations. [seq 15103, interpreted in the context of the C++ Kuni application and the Telegram test request]
2. A local fake/in-memory `ITelegramClient` is appropriate only as an offline test fixture. It is not the live Telegram client and must not replace `TelegramClientImpl` in live tests.
3. Live test coverage must be bounded, opt-in, and explicit about target, action and timeout. Use the existing authorized TDLib session; do not trigger login/code/password entry as an incidental side effect of a feature test. Keep credentials and private state outside the repository.
4. Reserve a private receipt before each one-shot mutation and durably record pending/may-have-been-sent before sending. Any existing receipt blocks replay, including unknown/rejected/failure states. Do not interpret a new receipt filename as authorization to retry.
5. Verify the exact test-group identity, type, owner/creator, active membership, and allowed participant set before mutating or sending. Read only explicitly designated resources; do not enumerate unrelated chats.
6. The existing group is a basic group. Do not claim ban/unban/promote coverage there unless TDLib supports the requested operation for that group type. If moderation needs a supergroup, create/use a distinct, properly authorized bounded scenario rather than silently changing the existing group.
7. Provider/media live checks are separate from Telegram transport checks. Keep provider endpoint/model/key settings runtime-configurable; do not use this assistant session's provider credentials, invent endpoint/model values, or make paid/unbounded calls. If endpoint/model/key and explicit request bounds are not present in the private runtime config, do not make the provider call. Local media fixtures may establish only local encoding/path behavior, not live end-to-end provider/media success.

## E. Work status and gaps at this revision

| Requirement area | Current evidence/status | Still outstanding |
| --- | --- | --- |
| Fork integration / current CI | Previous recorded fork work includes upstream-baseline preservation, CI and package checks. The C++ Telegram conversion and follow-up fixes are pushed to `kosar33/kunitestcompiling:pr/upstream-full-fork`; run `48865820040` passed full Linux and full macOS, plus portable Windows, Linux address/undefined, and Linux thread jobs. Its macOS portable address/undefined job was cancelled after 15 minutes with no steps/logs, so only that portable sanitizer result is inconclusive. | The full macOS runner gap is closed. Do not start upstream integration or PR action until the remaining project/live-service gaps are separately reviewed; the macOS portable address/undefined runner remains inconclusive. |
| Existing test group | One self-only basic group was created with the authorized Kuni session; user confirmed it was visible. | Do not create another group. Basic-group type limits moderation coverage. |
| Existing text smoke | One separately authorized text test was sent to the verified self-only group and acknowledged by TDLib. | No duplicate text send. |
| Papik participant operation | Earlier add attempt was rejected; Papik was not added. A private receipt exists and must be preserved. | Diagnose the rejection from safe/private evidence before any new, separately bounded attempt. No repeat during this work. |
| C++ participant helper | `TelegramInteractiveCheck.{h,cpp}` uses `ITelegramClient`, typed TDLib calls, private receipts and group/member checks; gated integration tests use `TelegramClientImpl(false)`, which refuses authentication input and suppresses TDLib logging for session-only operator checks. Focused tests previously passed **18/18**, complete local `kuni.local` passed **379/379**, and a bounded live `InteractiveParticipantInspect` passed with distinct roles, one member, Papik absent, zero mutations, and clean close. Follow-up fixes `6f5cef0` and `7ee47aa` set `self_only_verified` from the exact member list and clear it after a successful add; full Linux and full macOS CI passed on `48865820040`. The earlier private inspect receipt predates the fix and is not rewritten or replayed. | No live mutation was run. A fresh local focused run after the fix is not available in this checkout; CI compiled and exercised the full application/test targets. The macOS portable address/undefined runner was cancelled without steps/logs. |
| Group-create/text-smoke operator scenarios | Ported to gated C++/TDLib integration tests; `docs/testing.md` documents them and their receipt/gate rules. The four corresponding Python runner/test files were removed; a repository-wide search found no remaining references to those names. | No live create/text operation was replayed; historical receipts remain authoritative and prevent replay. |
| Moderation, DM, participant messaging | Not verified by the current C++ helper. | Design bounded C++ scenarios with target-specific receipts; obtain/confirm the correct group kind for moderation before sending operations. |
| Images/audio/video/stickers/GIF | Not live-tested. | Build C++/TDLib coverage with explicit media fixtures and target checks; keep provider/media network tests gated on complete runtime configuration and bounds. |
| TUI, platform and memory/performance | These are part of the broader fork objective, with prior evidence in project state; not a result of the present Telegram changes. | Keep their platform/domain boundaries explicit and do not declare the broad objective complete based only on Telegram tests. |

## F. Source anchors

All source anchors are event sequence numbers in the complete current session trajectory (the 63 direct human messages). Key anchors: fork/AUI/test scope seq 16–5744; fork-first CI correction seq 7072–7104; identity and nickname seq 7240–7289; login/Telegram diagnosis seq 11536–13622; group, interactive operations and media seq 13819–14706; no-Python correction seq 15103; request to reread the entire trajectory seq 15693. User-authored image attachments are at seq 4703 and 7240.
