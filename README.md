# Parry Visualizer for bbhost

Lock on to an enemy and a small gem floats over its head. **Orange-red:** a shot would not parry it now. **Blue-green:** shoot now, the attack can be parried. A plugin for [bbhost](https://github.com/droogie/bbhost) (Bloodborne on PC), switched on in bbhost's own Plugins list.

**[Download the zip (v1.0.1 beta)](https://github.com/Encryptedprinter/bbhost-parry-visualizer/releases/download/v1.0.1-beta/Parry-Visualizer-for-bbhost-v1.0.1-beta.zip)**

The same visualizer exists for bbport: [Parry Visualizer for bbport](https://github.com/Encryptedprinter/bbport-parry-visualizer).

- Shows the game's own parry window, so it works on everything that can be parried by a shot
- Silent, and it changes nothing about the fight: it only reads the game's memory
- One file, no installer, nothing outside bbhost's plugins folder

This is a **beta**: the visualizer itself has been in use for weeks on bbport, but this bbhost plugin is new. If something looks wrong, please open an issue.

## Install

1. Close bbhost.
2. Put `parry_trainer.dll` in bbhost's `plugins` folder (the one next to `bbhost.exe`, where `iso.dll` is).
3. Start bbhost. In the setup window's **Plugins** tab, switch on **Parry Visualizer**.

To remove it, switch it off or delete `parry_trainer.dll`.

This plugin was called **Parry Trainer** until December 2026. The file and its settings keep the old name, so updating is just replacing `parry_trainer.dll`; your settings stay.

Gem too big, too high, too dark? The plugin's settings (gem size, height above the lock-on point, brightness, and a switch for the gem) are in the Plugins tab and in the in-game plugin menu, and take effect at once.

## Good to know

- Made for bbhost v0.2.35 to v0.2.37 and the game's 1.09 version. On another game version it stays off and says so in bbhost's log.
- The gem only shows while you are locked on.
- bbhost does not ask for a signature by default. If you have switched on "signed plugins only", this plugin will not load.
- bbhost's log has a few lines from `parry_trainer` at every start: whether it found what it needs, and the picture format it draws into.
- Windows or an antivirus may look twice at a small downloaded DLL.

## How it works

The game marks an enemy with an effect ("can be broken by a gunshot") while its attack can be parried by a shot. The plugin hooks the game function that adds effects, through bbhost's plugin interface, and notes who gets that one. Each frame it finds the enemy you are locked on to, works out where its head is on screen, and copies a small gem, drawn once at the start, into the finished picture. No shaders, no files written, no connections.

## How it was made

Idea, design and play-testing: Carver. The code and this page were written by an AI (Claude, by Anthropic) at Carver's direction. Source: `src/parry_trainer.cpp` (build: `src/build.cmd` with MSVC and the Vulkan SDK headers; adjust its paths). Built against bbhost's `bbhost_plugin.h` (plugin interface version 29).

Not affiliated with bbhost, FromSoftware or Sony. Licence: GPL-3.0-or-later (bbhost's plugin interface is GPL-3.0-or-later).
