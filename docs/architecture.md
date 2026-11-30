# Architecture

Two separate processes:

- **Core** (C++17): samples the foreground window and process state, keeps counters in RAM and flushes them to SQLite in batches. Platform code lives in `platform/` and the `app_*` folders.
- **UI** (Flutter, `ui/`): reads the database read-only and talks to the core through small flag files in the data folder and a local RPC.

The core keeps running when the UI is closed.

| Folder | Role |
|---|---|
| `core/` | engine, trackers, process statistics, local API routing |
| `platform/` | window and process probes for Windows, Linux, macOS |
| `storage/` | SQLite store |
| `ipc/` | core to UI RPC |
| `i18n/` | translations, generated from `i18n/translations/*.json` |
| `app_win/`, `app_linux/` | executables: core, guard, installer |
| `ui/` | Flutter UI and Android templates |

## Flag files

The UI and the core coordinate through plain files in the data folder: `consent`, `localapi`, `discordrpc`, `noupdates`, `paused`, `metrics`. The UI also keeps `columns` and `colwidths` for the table.

## Windows control

Focusing and closing apps from the UI uses native Win32 calls through Dart FFI. No PowerShell or other helper processes are involved.

## Resource & system metrics

A per-process tracker computes deltas per PID every 10 seconds, results are summed per app in 5-minute slots and flushed with the regular batch. Memory is private memory, CPU is normalized by logical core count. System RAM, per-mount disk capacity (`sysmon`), and OS power state transitions (`sys_events`: `sleep`, `hibernate`, `lock`, `reboot`, `shutdown`) are recorded alongside app usage.

## Cross-device LAN P2P sync & Android workers

- Paired devices exchange snapshots over LAN (port `9096`), authenticated with a per-peer bearer token, storing peer data in `remote_*` tables (`remote_usage`, `remote_timeline`, `remote_apps`, `remote_browser_usage`, `remote_browser_timeline`, `remote_day_stats`, `remote_app_stats`, `remote_slot_stats`, `remote_res`, `remote_sysmon`, `remote_afk`, `remote_sys_events`).
- On desktop the core process serves the same P2P endpoints while the UI is closed (the UI window is detected natively on Windows; on Linux and macOS the UI writes a `p2p_ui` heartbeat every 5 seconds). The UI serves them while it is open.
- The background server accepts at most 8 KB of request body from unauthenticated clients, 64 MB from paired peers, and 16 simultaneous connections.
- A phone that is closed or asleep cannot be reached from a computer without a persistent foreground service, which Wolium deliberately does not run. The phone exchanges data with the computer instead, through `SyncWorker` and when the app is opened.
- On Android, `SyncWorker` handles periodic background collection and silent LAN P2P sync without keeping a persistent foreground P2P notification when the app is in the background.
- Each pair has a sync interval (15 min to 24 h, default 1 h) stored in `peers.json` as `intervalMin` and `intervalTs`. It is exchanged as `sync_interval` in every sync request and response, and the newer `ts` wins on both devices. `SyncWorker` re-schedules itself to the shortest interval among paired devices and each sync is a two-way exchange: the phone sends its data and receives the computer's.
- Browser website tracking uses `extensions/wolium-browser/` on desktop (`POST /v1/browser`) and an optional `BrowserService` (`AccessibilityService`) on Android, normalizing clean page titles separately from URLs.

