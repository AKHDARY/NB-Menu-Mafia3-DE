# NB Menu — Mafia III: Definitive Edition Mod Menu

**by AKHDARY** · Version `1.0.0`

A sleek, keyboard-controlled GTA / World Smith–style vertical trainer and mod menu for **Mafia III: Definitive Edition (x64)** — built with **C++20**, **DirectX 11**, **Dear ImGui**, and **MinHook**, hooking Mafia III's native **HavokScript (HKS)** VM via version-independent AOB pattern scanning (works on both **Steam** and **GOG** builds).

Ships as a standalone **`version.dll`** proxy (zero external runtime dependencies) so it coexists cleanly alongside `dinput8.dll` mods such as **Modern Tweaks – NVIDIA DLAA**.

---

## Features

- **Compact Keyboard-First UI:** Left-side vertical trainer (`NB MENU` + `by AKHDARY`), scaled for high-DPI displays (`1080p` / `1440p` / `1600p` / `4K`), with top-right `[NB]` toast notifications and automatic game control locking while open.
- **Player & Money:** Add Wallet Money (`+$10k / +$100k / +$1M`), Add Safe Money (`+$100k`), `+5` Wiretap Relays, God Mode, Unlimited Ammo, No Injury, Restore Full Health, Hide Player Model, Unlock Stuck Input.
- **Weapons & Outfits:** `37` verified weapons, Refill Max Ammo, `+2` Grenades, `+2` Molotovs, Clear Inventory, and `21` Lincoln outfits (including *Vito's Leather Jacket*, *Full Metal*, *Pinstripe Suit*, *Mr. Clay*, *Fed*, etc.).
- **Police & Wanted:** Never Wanted, Clear Wanted Level (`F7`), Set Wanted Level (`1–5` Stars), Disable Police System, Disable Offences, Mute Police Dispatch, Lock Wanted Decay.
- **Teleport & NoClip:** Smooth Free-Fly NoClip (`F6` — works on foot and in vehicles, `WASD + Space/Ctrl + Shift`, adjustable fly speed `5–150 m/s`), `10` New Bordeaux district teleports, Nudge Up/Forward, and Custom Saved Bookmarks (`NBMenu\bookmarks.ini`).
- **Vehicles & Spawner:** Vehicle Boost (`Numpad .`) with speed slider, Instant Stop, Repair & Clean (`F8`), Vehicle God Mode, Always Clean, Bulletproof Tires, Siren & Headlights toggles, plus **`32` Cars + `5` Boats** spawner.
- **World, Weather, Time & HUD:** `15` weather presets, Time of Day (`±1h`, Noon, Sunset, Midnight), Game Speed (`25%–200%`), Traffic/Population & Open Season toggles, Clear Dropped Weapons, Photo Mode / Hide HUD (`F9`), Water Visibility, Rebindable Hotkeys, Auto-Saved Config (`NBMenu\config.ini`), and one-click **Disable ALL Cheats**.

---

## Installation

1. Download **`NB_Menu_v1.0.0_by_AKHDARY.zip`** from the [Releases](https://github.com/AKHDARY/NB-Menu-Mafia3-DE/releases) page.
2. Extract **`version.dll`** into your Mafia III: Definitive Edition root folder (next to `Mafia3DefinitiveEdition.exe`).
3. Launch the game and press **`INSERT`** or **`F4`** to open the menu.

> **Tip:** Make sure you do not have Windows Compatibility Mode / `AppCompatFlags` enabled on `Mafia3DefinitiveEdition.exe`, as Windows compatibility shims pre-load `System32\version.dll` before local proxy DLLs.

---

## Default Controls

| Action | Default Key |
|---|---|
| Open / Close Menu | `INSERT` or `F4` |
| Navigate Up / Down | `Up` / `Down` or `Numpad 8` / `2` |
| Adjust Value / Toggle | `Left` / `Right` or `Numpad 4` / `6` |
| Select / Enter Submenu | `Enter` or `Numpad 5` (or Mouse Click) |
| Back / Close | `Backspace`, `Esc`, or `Numpad 0` |
| Toggle NoClip | `F6` (`WASD` + `Space`/`Ctrl` + `Shift`) |
| Clear Wanted Level | `F7` |
| Repair & Clean Vehicle | `F8` *(rebindable in Settings)* |
| Photo Mode / Hide HUD | `F9` |
| Vehicle Boost | `Numpad .` |

---

## Building from Source

Requires CMake 3.18+, Ninja, and MinGW-w64 (GCC 13+ / WinLibs):

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Output: `build/version.dll`

---

## License

MIT License — see [LICENSE](LICENSE).
