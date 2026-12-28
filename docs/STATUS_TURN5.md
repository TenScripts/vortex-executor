# Status turn 5 (2026-12-28)

## What works now
- VxDiag.cmd + VxDiag.ps1 self-elevate (one UAC prompt); if refused, prints "Elevation refused; cannot continue." and stops. Then runs: find/start Vortex, inject, trigger diag, copy diag.txt + Vortex log.
- VxInjector.manifest (requireAdministrator) added; needs CMakeLists wiring to embed.
- Offset bootstrap parser: src/dll/vx_offsets.h + vx_offsets.cpp (load_diag). Keys documented in docs/DIAG_KEYS.md.
- Bridge chain test added: tests/bridge_chain_test.cpp (read/write WalkSpeed, GetChildren, FindFirstChild, GetService(Players)).
- Fake tree remains default; real tree only when diag.txt loads with non-zero game_ptr.

## diag.txt keys
See docs/DIAG_KEYS.md. Required: module_base, game_ptr, players_ptr, local_player_ptr, character_ptr, humanoid_ptr, walkspeed.

## One thing Hamza must do
Double-click VxDiag.cmd (UAC once), wait for "DONE send diag.txt back", send diag.txt back. Do not edit it. No sign-in/password/token.
