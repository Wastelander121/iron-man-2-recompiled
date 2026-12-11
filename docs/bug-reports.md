# Bug Report

This document describes the launcher's Bug Report page, report tracking (My reports), fix confirmation, the optional crash report upload, the Worker and the private dashboard. The launcher is compiled with the address `wss://iron-man-2-bug-reports.saulobenigno.workers.dev/reports`. No Worker has been published yet: until the manual deployment described below, sending says the service cannot be reached, and Play is unaffected. No other game's address is used as a fallback.

## Launcher

- The page asks for a description (10 to 500 characters), offers up to 5 game logs, shows what would be sent and sends only when the player presses **Send report**. Nothing is sent on its own, and sending never starts the game.
- Reading the logs, the privacy filter, building the preview and sending run off the UI thread and can be cancelled. Closing the launcher cancels these tasks and waits for them.
- Changing the description, the log, the crash report checkbox or the game data invalidates the preview. The preview shows exactly the fields that go into the request, including the shortened-log indicator.
- Data sent: description, launcher version, game image, Title ID, Media ID, game build, XEX SHA-256 (only when the game is identified), platform, operating system, runtime version, log name, shortened-log indicator and the filtered log text (up to 64 KiB, the end of the file). Unknown fields stay empty; nothing is invented.
- The unknown build technical report (`im2-build-diagnostics/1`, prefix `Build diagnostics:`, up to 400 lines and 32 KiB) is part of the log and can be sent with Detailed logging off, without a valid installation and without starting the game.
- The filter removes user and machine names, personal, profile and installation folders, Windows, Linux and UNC paths (including Unicode), local addresses, tokens, Authorization headers, cookies, receipts and secrets. IDs, SHA-256 hashes, guest addresses, modules, offsets, imports, locators, the build report and the crash stack are kept.
- A failed send keeps the form, the preview, the consent and the report identity. Sending again uses the same retry key (`request_id`) and does not create another report. The send in progress is written atomically to `bug_report_pending.json` (user data folder, readable only by its owner) before the first connection: the `request_id` key, the approved fields with the already filtered log, the preview capabilities, the crash report identity (path, name, size and SHA-256, without a second copy of the file) and, once the service accepts it, the Report ID and the private receipt.
- Closing the launcher in the middle of a send, or losing the response, does not create a new report: on the next start, the page shows "An earlier report was not finished" with **Resume sending** and **Discard**. Nothing is sent again without the player's click. Resuming uses the same key and the same fields; the service returns the same report (`replayed`).
- Editing the form after an attempt is a new report, with a new key: the interrupted report stays available to resume until it is sent, discarded or replaced by a new send. The pending state is cleared when the report is complete, when the service refuses it or when the attachment can no longer be resumed; a damaged or implausible file is set aside (`.damaged`) and nothing is resumed from it.
- If the report was already accepted and only the crash report is incomplete, the report enters My reports when the launcher opens, and the page offers **Send crash report again**.
- The transport is the launcher's WebSocket (`src/online/websocket.h`), not the updater's HTTP transport.

## My reports

The local history (`bug_reports.json`, written atomically) keeps the Report ID, the date, the status, the game build, the version sent, the developer's last message, the confirmation state and the private receipt. The screen refreshes on entry and with **Refresh**, keeps valid data during a refresh and does not repeat requests. "What was sent" shows the snapshot the service stored. "Remove from this PC" only removes the local record; without the receipt, the report can no longer be queried from here, and the screen says so.

Developer messages: "Message from developer" and "New reply" appear on the page tab and in the list. A status change is not a new message, refreshing is not reading, only opening the message marks it as seen, and an edited message returns to unseen.

States (network values preserved): New, Investigating, Awaiting player test (`awaiting_player_test`), Fixed, Cannot reproduce, Duplicate, Closed. Only Fixed carries `fixed_version`. The administrator's status and the player's answer are independent.

## Fix confirmation

With the status Awaiting player test, the screen asks "Did this fix the issue?" with "Yes, fixed" and "No, still happening". The Worker stores the Report ID, the request revision, the port version, the game build, the server time and pending, fixed or not_fixed. The first answer is final; repeating the same answer is a retry, and a different answer receives `already_answered`. A stale request receives `stale_request`, and a wrong receipt `not_found`. "Yes" does not change the status or the fixed version. "No" offers "Send a new report" and sends nothing on its own. The administrator can ask for a new test, which creates a new revision.

## Crash report (optional)

- Off by default: "Attach crash report". The dump is the one from the exact session of the chosen log (`iron_man_2_NNN.dmp` or `_2` to `_16`), never "the most recent". It must be a regular file, not a link, from 32 bytes to 8 MiB, with a minidump signature and stream directory and the correct session comment.
- The preview shows only the name, the size and the notice that the crash report does not go through the privacy filter. The file is verified again before sending and before resuming. If it changed after the preview or after the report was created, it is not sent: the announced SHA-256 identifies it, the protocol does not allow replacing an incomplete attachment, the text report is kept and no new report is created. The page says why.
- Uploaded in 64 KiB chunks with a verified offset, real progress, up to 3 attempts resuming from what the service has stored, and a final size and SHA-256 check. Cancelling keeps the report; sending again continues where it stopped and never creates a second report. An incomplete dump cannot be downloaded.

## Worker and dashboard

Code in `server/iron-man-2-bug-reports`: SQLite Durable Object `IronMan2Reports` (binding `REPORTS`), WebSocket `/reports`, dashboard and API on administrative routes. Once deployed, the Worker answers at `https://iron-man-2-bug-reports.saulobenigno.workers.dev` (`workers_dev = true`; no account, route or secret is kept in the repository). `/health` answers with `service`, `protocol` and `build`, so a running deployment can be identified before the dashboard is opened. Schema changes are additive, without resetting the Durable Object, and work both ways with old and new launchers.

Compatibility: the `hello` response carries `capabilities` (`report_schema`, `incident_feedback`, `incident_dump`, `incident_idempotent`, sizes). The launcher only sends what the service announced. Against an old service, the new fields (Title ID, Media ID, build, XEX SHA-256), `request_id` and the dump are left out of the request **and of the preview**: when the preview opens, the launcher asks the service what it accepts (`hello`, without sending a report), and the preview shows only what would be sent; with a crash report checked and a service without support, the preview says it will not be sent. If the service changes between the preview and the send, nothing is sent and the page asks for a new preview. If the service cannot be queried when the preview opens, the preview shows everything this launcher can send, and the send checks again. The technical data stays in the log, and "What was sent" shows what the service stored.

Private dashboard: before sign-in the page shows only the token form (**Dashboard token**, **Keep for this tab**, **Open dashboard**); after sign-in the form is gone and a menu button at the top right opens **Dashboard session** with **Sign out**. Without **Keep for this tab** the token lives in memory and a reload asks for it again; with it, the token is kept in the tab's `sessionStorage` and a reload restores the session. A refused token, or **Sign out**, clears the token, the stored tab and every report on screen. The page answers `/admin` without any report data; `Authorization: Bearer` authentication is required on every route (no token in the address, no cookie, no CSRF), a summary of the reports by status (Open, Investigating, Awaiting player test, Fixed, Cannot reproduce, Duplicate, Not a bug, Closed) and of the reports that crashed, a paginated list (100 per page), search over the loaded reports (Report ID, description, build, system, log name), sorting (newest, oldest, by status, crashes first), status, player-answer and session-end filters, the log, the game metadata, the unknown build report, authenticated dump download (`no-store`, safe `Content-Disposition`), a message to the player, the status, the fixed version, a new test request and deletion with confirmation (removes the report, log, dump and chunks together). Text is always inserted as `textContent`, and the CSP policy uses hashes. Without a configured `IM2_DASHBOARD_TOKEN`, the dashboard and the API answer 404.

Session end: the Worker reads the sanitized log it stored and names how the session ended (GPU device lost, native crash, startup failure, terminal failure, out of memory, hang, normal exit, or no end line) from the lines the port writes. Exits the player chose (`LauncherQuit`, `InGameQuit`, `WindowClose`, `NormalGuestExit`, `SettingsRelaunch`, `GuestBuildSwitch`, `UpdaterRestart`) are listed as a normal exit and never as a crash. The value is derived from the log, is shown only on the dashboard, and is filled in once for reports stored before it existed.

Receipt: 64 hex characters from a CSPRNG; the Worker stores only `sha256(salt|receipt|receipt)`. The receipt never goes into logs, the preview, the crash report, "What was sent", addresses, administrative messages or the dashboard. The Report ID alone is not enough; invalid attempts are rate limited and the responses do not reveal whether the ID exists. The `request_id` retry key lets the same receipt be derived when the response was lost, without storing it; the same `request_id` with different content receives `request_conflict`.

### Retention and limits

| Data | Value |
| --- | --- |
| Reports with a log | the newest 500 |
| Status and receipt (no log) | the newest 5000 |
| Complete dumps | the newest 100 |
| Incomplete dump upload and its chunks | 24 h |
| Retry key (`request_id`) | 24 h |
| Daily limit counters | 1 day |
| Dump | at most 8 MiB, 64 KiB chunks |
| Log | at most 64 KiB |

The sweep runs on the Durable Object alarm and is tested with a synthetic clock.

Per-operation limits (burst, refill): hello 12 and 1/15 s; send per address 16 and 1/30 s, and in total 40 and 1/3 s; status 20 and 1/15 s; read 10 and 1/30 s; confirmation 10 and 1/30 s; dump 12 and 1/20 s; queries in total 200 and 2/s; invalid receipts 60 and 0.2/s. Per connection: reports 10 and 0.3/s, messages 60 and 20/s, dump chunks 160 and 40/s. Administration: 10 authentication failures and 1 per minute; 120 operations and 2/s. The per-account and daily `INCIDENT` limits still apply (2 per hour, 10 per day per account, 30 per address, 300 in total).

## Transport

- The Bug Report uses the launcher's WebSocket (`src/online/websocket.h`); the updater's checks do not apply. The compiled address only accepts `wss://host[:port]/reports` or `ws://localhost|127.0.0.1:port/reports` (CMake), and at run time the launcher refuses any `ws://` outside localhost and any address with a user, password, query or fragment. There is no fallback address and no downgrade from `wss` to `ws`.
- Windows: WinHTTP with the system certificate store, with no option to ignore certificate or host name errors. Linux: OpenSSL with `SSL_VERIFY_PEER` and host name verification (checked by reading the code, not run).
- Connection in 8 s; each call in 20 s (a watchdog closes the socket); received messages up to 4 MiB; 64 KiB dump chunks; up to 3 dump attempts, each on a new connection; cancelling closes the task's socket. Receipts never go into logs, the preview, the address or error messages.

## Manual setup and publication

The Worker is published only by the maintainer, with the Wrangler already installed and signed in on this PC. The script installs nothing, never logs in, creates no account resource and touches no other game's Worker. The dashboard secret exists only as a Cloudflare secret: it is never written to `wrangler.toml`, source, launcher configuration, logs, arguments or temporary files.

```powershell
npx wrangler login                       # once, manual
.\tools\worker.ps1 -DryRun               # validates the Worker and bundles it; nothing is uploaded
.\tools\worker.ps1                       # deploys, sets IM2_DASHBOARD_TOKEN if missing, verifies /health and the admin lock
.\tools\worker.ps1 -ConfigureSecret      # only the missing secret, for a Worker that is already deployed
```

`.\tools\worker.ps1` validates the Worker folder, `wrangler.toml` (identity `iron-man-2-bug-reports`, entry point and imports, `package.json` without dependencies, `REPORTS`/`IronMan2Reports`, the v1 migration, the `WS_UPGRADE_LIMITER` namespace, `workers_dev` and the absence of placeholders, accounts, routes and secrets), then runs `npx --no-install wrangler deploy`. If `IM2_DASHBOARD_TOKEN` does not exist, it asks for a password of 16 characters or more, masked and typed twice, and sends it to `wrangler secret put` through standard input. An existing secret is preserved. It then checks `/health` (service identity, protocol and Worker build) and that `/admin/api/incidents` answers 401 without a token, and prints the dashboard address. Wrangler's exit code is preserved; 2 means the password was not accepted, 4 means the service check failed. `-DryRun` does not ask for a password or touch a secret. Without Wrangler, the script stops before any deployment and installs nothing.

After the manual deployment, the dashboard is `https://iron-man-2-bug-reports.saulobenigno.workers.dev/admin`. The launcher address is the single value in `cmake/Launcher.cmake` (`IM2_BUG_REPORT_URL`), `wss://iron-man-2-bug-reports.saulobenigno.workers.dev/reports`; CMake and the launcher accept only `wss://.../reports` or `ws://localhost|127.0.0.1:<port>/reports`. No Worker is published until the maintainer runs the commands above.

## Tests

The pending state, the capability-based preview, the restart after a lost response, the changed dump and the address policy are tested in `tests/bug_report_feedback_tests.cpp`. The local test service accepts `legacy=1` (answers like a service without schema 2) and `advance_ms` (advances the test service clock to refill limits).

`.\tools\test.ps1 -Group BugReportFeedback` builds the `iron_man_2_bug_report_feedback_group` target, starts the local test service (`server/iron-man-2-bug-reports/local/server.js`: the real `ReportHub` on in-memory SQLite, only on 127.0.0.1, a free port, a finite lifetime, stopped at the end), runs the C++ tests with `IM2_TEST_REPORT_SERVICE` pointing to it, the Worker's full Node suite, and `tests/worker_script_tests.ps1` with a substitute `npx` and a loopback service in both PowerShell editions. Nothing uses the network, Cloudflare, real logs, dumps, receipts or tokens. When Wrangler is installed, the group also runs the real `.\tools\worker.ps1 -DryRun`, which only bundles.
