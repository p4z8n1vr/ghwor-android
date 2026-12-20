# Fonts

The fonts of the SDK's dialogs on this branch (RECOMP.md: the quit prompt, the achievement toast and list), embedded
in `rexui` by `src/ui/CMakeLists.txt` (`src/ui/ui_fonts.h`) and drawn with `ui::DialogStyle`.

The look is GXNova's, the games' launcher (RecompLauncher): Manrope for the text, Unbounded for titles, JetBrains Mono
for labels; Barlow Condensed stays for the narrow keys.

| File | Font | License |
|---|---|---|
| `Manrope-Regular.ttf`, `Manrope-SemiBold.ttf`, `Manrope-Bold.ttf` | Manrope (400, 600, 700), Mikhail Sharanda | `OFL-Manrope.txt` |
| `Unbounded-ExtraBold.ttf` | Unbounded ExtraBold (800), The Unbounded Project Authors | `OFL-Unbounded.txt` |
| `JetBrainsMono-Medium.ttf` | JetBrains Mono Medium (500), JetBrains | `OFL-JetBrainsMono.txt` |
| `BarlowCondensed-Bold.ttf` | Barlow Condensed Bold (700) | `OFL.txt` |
| `Barlow-Regular.ttf`, `Barlow-SemiBold.ttf` | Barlow (400, 600): no longer embedded | `OFL.txt` |

Barlow is by Jeremy Tribby (https://github.com/jpt/barlow), taken from Google Fonts (`ofl/barlow`,
`ofl/barlowcondensed`). It is under the SIL Open Font License 1.1 (`OFL.txt`), which allows embedding and
redistributing it with software; a program that ships it carries `OFL.txt` with its other licenses.
