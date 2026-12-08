# PC-FX PDG Mednaffe

A fork of AmatCoder's [Mednaffe](https://github.com/AmatCoder/mednaffe) 0.9.3, the GTK 3 front end for Mednafen, kept in the `mednaffe` folder of [PC-FX PDG Mednafen](https://github.com/PaulDanielGaming/pcfx-pdg-mednafen). It adds pages for that build's settings and changes how Mednaffe saves settings, so that what the window shows is what Mednafen uses.

## Added settings

* The shader list on every system's Graphics > Shader page includes `ravu` and the five CRT presets (`crt_guest_ntsc`, `crt_guest`, `crt_guest_hd`, `crt_easymode`, `crt_beans`). Choosing a CRT preset shows a box for its parameter overrides (`<system>.shader.<preset>.params`), with the calibrated values the preset uses when the box is empty.
* The PC-FX page has a Colour page under Graphics for `pcfx.chroma_gain` and `pcfx.gamma`.
* The PC-FX page has an Accuracy tab with the 40 drive, CPU, memory, video and sound timing settings of PC-FX PDG Mednafen, grouped by part. Each tooltip gives Mednafen's full description of the setting and its default.

With any other Mednafen build these settings are absent from mednafen.cfg and their controls stay greyed out.

## How settings are saved

Stock Mednaffe kept each change in its own mednaffe.conf and passed it to Mednafen as a command-line flag at the next launch, and Mednafen then saved it into mednafen.cfg on exit. Until a game was launched, mednafen.cfg and the window disagreed. A hand edit of mednafen.cfg made in between was overridden by the held-back value, and the change was lost if Mednafen crashed or was closed by force.

* A change is written into mednafen.cfg in place 0.4 seconds after the last edit, before each launch and when Mednaffe closes. Only the changed lines are rewritten; comments, order and line endings are kept. Nothing is passed as a setting flag at launch.
* Held-back changes left in mednaffe.conf by an earlier Mednaffe are listed in the log and dropped, so old values cannot override the current mednafen.cfg.
* Reloading mednafen.cfg after a game no longer marks every control as changed.
* Settings named in the Additional Command box are put back to their previous values after the game. Mednafen saves command-line settings into mednafen.cfg on exit, so without this a value meant for one run became permanent.
* Mednafen also applies `<system>.cfg` and `pgconfig/<game>.<system>.cfg` from its folder on top of mednafen.cfg when they exist. After a game that loaded one, Mednaffe names the file and lists the settings in it.
* Spin and slider values are written with a dot as the decimal separator in every locale. Under a locale such as French Canadian, stock Mednaffe passed `0,94`; Mednafen accepted it and saved it as written, and Mednaffe's own reader then stopped at the comma and showed the wrong value.
* A mednafen.cfg with CR+LF line endings no longer leaves a CR on every value it reads.
* A damaged folder entry in mednaffe.conf no longer crashes Mednaffe at start-up.

## Windows build

In the PC-FX PDG Mednafen repository, Actions > Build Mednaffe > Run workflow produces the **Mednaffe (Windows)** artifact: `mednaffe.exe` with the GTK 3 DLLs, image loaders, schemas and icon themes it needs. Put the folder anywhere. If `mednafen.exe` is not in the same folder, Mednaffe asks for the folder that holds it on first start.

## Licence

Mednaffe is by AmatCoder and licensed under the GNU GPL version 3 or later (COPYING). The changes in this fork are under the same licence.

---

## Mednaffe (upstream README)

Mednaffe is a front-end (GUI) for [mednafen emulator](https://mednafen.github.io/ "mednafen emulator")

Its main features are:

 * It is written in C language.
 * Available for Linux and Windows.
 * The only dependency is GTK 3.
 * GPLv3 licensed.

#### Downloads - Version 0.9.3
 * You can download Mednaffe [here](https://github.com/AmatCoder/mednaffe/releases/latest "Downloads").
 * You can read the changelog [here](https://github.com/AmatCoder/mednaffe/blob/master/ChangeLog "ChangeLog").
 * [Flatpak](https://flathub.org/apps/details/com.github.AmatCoder.mednaffe) is available for Linux users.

*Note: Mednaffe only works with 1.22.1 or higher versions of mednafen emulator.*

#### Screenshots

###### Linux/GTK 3

![Mednaffe on Linux/GTK 3](https://github.com/AmatCoder/mednaffe/blob/wiki/mednaffe-0.9.0-linux.png "Mednaffe on Linux/GTK 3")

![Mednaffe on Linux/GTK 3](https://github.com/AmatCoder/mednaffe/blob/wiki/mednaffe-0.9.0-linux2.png "Mednaffe on Linux/GTK 3")

###### Windows

![Mednaffe on Windows 7](https://github.com/AmatCoder/mednaffe/blob/wiki/mednaffe-0.9.0-windows.png "Mednaffe on Windows 7")

![Mednaffe on Windows 7](https://github.com/AmatCoder/mednaffe/blob/wiki/mednaffe-0.9.0-windows2.png "Mednaffe on Windows 7")
