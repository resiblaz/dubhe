# Dubhe Android Client Agent Guidelines

Scope: This file applies to the Android companion app under `mobile/android/`. For desktop C++/WinRT code, `tools/remote-bridge/`, or unified release packaging, also follow the repository root `AGENT.md` (including preserving build caches and maintaining `REPO_EOL_CLEAN`).

## Project Overview & Architecture

- **Stack**: 100% Jetpack Compose + Material 3 (no XML Views/Fragments), Kotlin `2.0.21`, AGP `8.7.3`, Gradle `8.11.1`, JVM target `17` (local builds use JDK 17/21), `compileSdk = 36`, `targetSdk = 35`, `minSdk = 26`.
- **Key dependencies**: Compose BOM, OkHttp `4.12`, Kotlinx Coroutines, ZXing (`zxing-android-embedded`) for QR pairing.
- **Module layout** (`app/src/main/`):
  - `java/com/winmux/mobile/MainActivity.kt`, `WinmuxApp.kt` — single-activity Compose entry, edge-to-edge dark bars, deep-link routing (`dubhe://pair`, `winmux://pair`).
  - `data/` — `WinmuxApiClient.kt` (HTTP/WebSocket client), `WinmuxRepository.kt` (shared state & bridge sync), `SettingsRepository.kt` (persisted pairing/device config).
  - `model/Models.kt` — immutable DTOs and UI state models.
  - `service/` — `WinmuxConnectionService.kt` (`foregroundServiceType="dataSync"`), `NotificationHelper.kt`, `DecisionActionReceiver.kt`.
  - `ui/screens/` — `WorkspacesScreen`, `TerminalScreen`, `DecisionsScreen`, `StatusScreen` (OLED Bento usage dashboard), `PairingScreen`.
  - `ui/components/` & `ui/theme/` — `AnsiTerminalParser`, `DecisionRiskAnalyzer`, `AgentIcons`, `Theme.kt` (`WinmuxTheme` / `WinmuxColors` dark obsidian palette).
  - `res/` — `drawable/ic_launcher_winmux.xml`, `values/strings.xml` (`天枢`), `values-en/strings.xml` (`Dubhe`), `values/themes.xml`.

## Dubhe-Specific Constraints

- **Preserve dual-track branding and identifiers**:
  - User-facing identity is **天枢 / Dubhe** (`applicationId = "com.dubhe.mobile"`, app labels in `strings.xml`, release artifact `dist/dubhe_mobile_<version>_android.apk`).
  - Internal `namespace = "com.winmux.mobile"`, Kotlin package paths (`com.winmux.mobile.*`), existing class names (`WinmuxApp`, `WinmuxRepository`, `WinmuxApiClient`, `WinmuxTheme`, etc.), and signing env vars (`WINMUX_KEYSTORE_*`) are intentionally retained. Do **not** mass-rename internal packages, classes, or preference keys unless explicitly requested.
- **Cross-end protocol compatibility**:
  - `Models.kt`, `WinmuxApiClient.kt`, and `WinmuxRepository.kt` are tightly coupled to `tools/remote-bridge/` (pairing tokens, `ANDROID_ID`-based paired-device deduplication, agent status/decisions, usage snapshots, WebSocket events). Whenever changing API payloads, routes, or field names, inspect `tools/remote-bridge/` to ensure both ends stay compatible.
  - Keep both `dubhe://pair` and `winmux://pair` deep links working in `AndroidManifest.xml` and `MainActivity.kt`.
  - Keep `android:usesCleartextTraffic="true"` intact for local LAN bridge connections.
- **Lifecycle & UI constraints**:
  - Respect Android 13+ notification permissions (`POST_NOTIFICATIONS`) and Android 14+ foreground service rules (`FOREGROUND_SERVICE_DATA_SYNC`).
  - Keep all screens consistent with the dark obsidian OLED aesthetic in `Theme.kt`, `enableEdgeToEdge` insets, and `adjustResize` soft-keyboard behavior on `TerminalScreen`.

## Build & Verification (Allowed, with Restraint)

This project does **not** ship `gradlew` / `gradlew.bat`. Use the repository script `mobile/android/build-apk.ps1`, which locates JDK 17/21 and Android SDK `android-36`, caches Gradle `8.11.1`, generates the ignored `local.properties`, and manages the local Release signing keystore:

- Debug build: `pwsh -NoLogo -NoProfile -File .\build-apk.ps1`
- Signed Release build: `pwsh -NoLogo -NoProfile -File .\build-apk.ps1 -Release`
- Install to connected device (manual/explicit only): `pwsh -NoLogo -NoProfile -File .\build-apk.ps1 -Release -Install`
- Unified Windows + Android dist bundle (from repo root): `pwsh -NoLogo -NoProfile -File .\tools\deploy\build-all-release.ps1`

**Restraint rules for coding agents**:
- Do **not** run Gradle builds after doc/comment-only changes or repeatedly after every small edit.
- Batch related Kotlin/resource edits first, then run at most one targeted verification build (`.\build-apk.ps1`, or `-Release` only when release packaging, signing, or ProGuard is affected) after finishing the change set.
- Do **not** run `clean`, delete `.gradle/` or `build/` caches, or run `-Install` / `adb` device commands unless the user explicitly asks.
- If build verification was intentionally skipped, report that clearly in the final response.

## Coding Style & Commenting Conventions

- Follow official Kotlin style with 4-space indentation, `PascalCase` for types/composables, `camelCase` for functions/properties, `UPPER_SNAKE_CASE` for constants, and lowercase `snake_case` for Android resources.
- Prefer focused composables, unidirectional state flow (`StateFlow`), and immutable state snapshots.
- **Chinese comments**: When adding or modifying non-trivial code, write clear, meaningful comments in **Chinese** explaining intent and design rationale (*why*, not just *what*) — especially for bridge protocol rules, ANSI/risk parsing, service lifecycle, concurrency, edge-to-edge/IME quirks, and backward-compatibility guards. Keep comments synced with edits, and avoid redundant comments on trivial fields or self-evident code.

## Code Quality & Design Principles

- **KISS & YAGNI**: Prefer simple, direct implementations over speculative layers, DI frameworks, or abstractions beyond current needs.
- **Pragmatic SOLID & SRP**: Keep composables, repositories, parsers, and services focused without fragmenting small modules into excessive files.
- **Clean Code & DRY**: Use descriptive names, minimal state variables, and clear control flow.
- **Idiomatic Kotlin**: Use Kotlin features cleanly; avoid overly dense chained expressions that hurt readability.
- **Targeted Defensive Programming**: Add null/bounds checks, JSON fallback parsing, lifecycle guards, and coroutine cancellation handling where failures can genuinely occur (network, IPC, OS callbacks); avoid noisy boilerplate checks.

## Testing Guidelines (Allowed, with Restraint)

- Currently `app/src/` only contains `main/` (no `test/` or `androidTest/` configured yet).
- Agents may add or update focused JVM unit tests (`app/src/test/.../*Test.kt`) **only when genuinely valuable** — e.g., non-trivial pure logic like `AnsiTerminalParser`, `DecisionRiskAnalyzer`, pairing URI parsing, or protocol deserialization — or when explicitly requested by the user.
- Do **not** introduce `androidTest`/Espresso scaffolding, add heavy test dependencies for trivial UI changes, or write low-value boilerplate tests.

## Commit & Pull Request Guidelines

- Follow the repository's Conventional Commits style with scope, e.g. `feat(android): add OLED Bento usage dashboard` or `fix(android): handle IME insets on terminal screen`.
- Keep changes focused, preserve existing line endings (`REPO_EOL_CLEAN`), and never include unrelated formatting churn or generated outputs in the diff.

## Security & Configuration

- Never commit `local.properties`, keystores (`.jks`/`.keystore`), signing passwords, pairing tokens, API credentials, or generated `.apk`/`.aab` binaries.
- Keep `dist/` release APKs untracked; do not modify signing paths or keystore generation logic unless explicitly asked.
