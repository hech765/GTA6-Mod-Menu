# GTA VI Mod Menu (`gta6_mod_menu.asi` v1.11.0)

Standalone, zero-idle-CPU native `.asi` mod menu for **GTA VI (Xbox Series 1.0.2.1)** on **VODKA** (or Larp / VIctory) — zero ViceHook/VISE or external DLL dependencies.

![GTA VI Mod Menu v1.9.0 Preview](docs/ui_preview.png)

## Highlights
- **7-Tab Dark-Glass Overlay:** `VEHICLES | CAR MODS | WEAPONS | PLAYER | WORLD | MONEY | ACTIVE`
- **Full In-Game Control Lock While Open:** Subclasses the game window `WndProc` and IAT-hooks `GetAsyncKeyState`, `GetRawInputData`, and `XInputGetState` so no keyboard, mouse, or controller inputs leak into the game while the menu is open (`F4` restores controls cleanly on release).
- **Zero Idle Overhead:** 0% CPU when closed (DIB freed, thread sleeps `INFINITE`), strict dirty-rect GDI+ rendering while open, and non-blocking script-thread state machines (zero `Sleep()` calls on the game's script thread).
- **194/194 Verified 1.0.2.1 Signatures:** Every hooked/invoked engine RVA is byte-verified against `game_scarlett_master.exe` at bind time and guarded with hardware VEH exception recovery (`seh_guard`).

## Features
- **`VEHICLES` Tab (523 Vehicles / 18 Categories):**
  - Live search (`/` or `Ctrl+F`) by name, model code, category, or `0x...` hash (with raw custom model fallback).
  - **`Rare & Special` Category (162 Named Unobtainable Builds):** Spawn-only character, story, showroom, and real-world Artist Collaboration builds (`Dre'Quan's Dubsta (Widebody)`, `Freddie's / Fatstaks / Gilded / Red Queen Dubsta`, `Status RSX`, `Dolce Vita RSX`, `Itali RSX (Fang Stripes / Gellhorn Raceway Pro)`, `Raul's Tempesta`, `Dante's Vitello`, `Jason's Squalo`, `Artist Felipe Pantone Emerus`, `D*Face 'Shark Bait'`, etc.) fitted directly via `kAddPartRva` (bypassing mod-shop locks).
  - **Police & Service Presets (34 Entries):** Includes all Police cruisers (`Police Buffalo`, `Police Lowline`, `Police Stanier`, `Police Granger`, `Police Gauntlet`, etc.) with automatic model-specific front pushbars/bullbars & police platereaders.
- **`CAR MODS` Tab (17 Controls):**
  - **Apply Max Engine Upgrade** (performance-only, zero cosmetic changes)
  - **Cycle Real Game Body Kit** (cycles authentic in-game shop kits matched to vehicle class)
  - **Apply Max Engine + Game Body Kit (MAXED)**
  - **Reset Vehicle to Stock** (restores pre-mod factory part snapshot 1:1 or strips aftermarket upgrades, resets boosts & nitrous, repairs & washes)
  - Repair & Wash, Flip Upright, Nitrous + Infinite Nitrous, Vehicle God Mode, Auto-Repair, Bulletproof Tires, Seatbelt, Engine Power Boost, Top Speed Boost, Dirt Level (`0.0–1.0`), Zero Gravity, and Remove All Trackers.
- **`WEAPONS` Tab (117 Weapons + Trunk/Locker Fill):**
  - **Add All Weapons to Locker / Trunk** (non-blocking batched deposit directly into GTA VI's shared Weapon Locker — accessible from both car trunks and Ammu-Nation gun lockers).
  - **Equip Preset Loadout** (`Assault`, `Close Quarters`, `Marksman`, `Heavy`), **Refill All Weapon Ammo**, **Open Wardrobe & Trunk Storage**, and live-searchable catalog of all **117** GTA VI weapons.
- **`PLAYER` Tab (32 Controls):**
  - Live Health, Focus, Physique, and Character dashboard.
  - Refresh Health/Focus, Refill Body Armour, Fill Consumables, Clean Up Ped, Always Max Health (Invincible), Infinite Focus & Stamina, Infinite Ammo (Current Weapon), No Reload, No Ragdoll, No Bike Ejection.
  - **Physique & Stats:** Fitness Shape slider + Undo backup, Fatness / Weight Tier (`Lean` → `Max Fat`), Strength / Cardio / Focus Levels, Max Health & Stamina Cap.
  - **World & Story:** Wanted Level controls, Police/Everyone Ignore, Run Speed, Super Jump, Criminal Profile (`Professional` → `Irredeemable`), Jason & Lucia Relationship slider (`0%–100%`).
  - **Appearance & Characters:** Change Clothes (Random Saved Outfit), **Change Appearance (Random Style)** (MetaPed built-in looks + story/wardrobe fallback), **Open Wardrobe & Trunk (Anywhere)**, Bring Other Protagonist, and Swap Character (`Jason <-> Lucia`).
- **`WORLD` Tab (Weather & Time):**
  - Live Weather & Clock tiles, all **33** GTA VI `am_*` weather types with immediate cloud swap, Freeze / Release Weather, Rain Intensity (GPU timecycle modifiers), Wind Speed, Ground Wetness / Puddles, Snow / Frost Level, Trigger Lightning Flash, Time of Day presets, and Freeze Time.
- **`MONEY` Tab:**
  - Live **Wallet (Cash)**, **Bank (BuckMe)**, **Stash**, and **Total Net** cards with quick add/subtract and custom exact `$` amount entry.
- **`ACTIVE` Tab:**
  - Live list of all currently active Player, Car Mod, and World overrides with per-mod **`Undo` / `Revert`** and a one-click **`Turn Off All Active Mods`** button.

## Controls
- **`F4`** (or controller **`RB + D-Pad Up`**): Open / close Mod Menu
- **`Tab` / `Shift+Tab`** (or **`RB` / `LB`**): Switch tabs forward / backward
- **`/` or `Ctrl+F`**: Jump to Search bar (`VEHICLES` / `WEAPONS`)
- **`Up` / `Down` / `PgUp` / `PgDn`**: Navigate & scroll
- **`Left` / `Right`**: Adjust sliders, categories, and money buckets
- **`Enter` / `Space`** (or **`A`**): Apply / spawn / equip / toggle
- **`Esc`** (or **`B`**): Exit search / close menu

## Build & Install
Requires MSYS2 MinGW64 `g++` (`C:\msys64\mingw64\bin\g++.exe`):
```powershell
.\build.ps1 -Install
```
This compiles `build\gta6_mod_menu.asi` (x86_64, C++20, `-O3`, static runtime), runs all unit tests and verifies all 194/194 PE signatures against `game_scarlett_master.exe`, and installs the `.asi` into `VODKA\mods\`.
