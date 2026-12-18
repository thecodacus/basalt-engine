# Engine fonts

Inter, from [rsms/inter](https://github.com/rsms/inter) release **v4.1**, the
`extras/ttf/` static instances of that release's zip. Both files are under the
SIL Open Font License 1.1, which is `LICENSE.txt` in this directory, copied
from the release's own `LICENSE.txt` (the OFL covers the whole family, so the
two TTFs share that one copy).

| File | Source | Bytes | MD5 |
|---|---|---|---|
| `Inter-Regular.ttf` | Inter 4.1, `extras/ttf/Inter-Regular.ttf` | 411640 | `4145168e52304666dee7c976559aa0e4` |
| `Inter-Bold.ttf` | Inter 4.1, `extras/ttf/Inter-Bold.ttf` | 420428 | `c7b5fabc34e7d60044a1dca4ac845774` |

Regular is the built-in font asset `engine://Fonts/DefaultFont` of
04-AssetSystem.md §4.9, and both are the editor UI's fonts: `engine://Fonts/`
paths added to ImGui's font atlas by 10-Editor.md §10.1.5. Bold is loaded
alongside Regular so the editor can show a second weight without a second
import; nothing else in the engine uses it yet.

Neither file is edited after the download, and a re-download that changes one
of the MD5s is a change to review rather than to commit blind — the font
importer's output and ImGui's atlas both depend on the exact glyph outlines.

The licence policy of 02-RepoAndBuild.md §2.3.4 governs *libraries*; OFL 1.1 is
allowed for a font here because §4.9 and §10.1.5 name Inter by name. See
`Docs/ThirdParty.md` "Content assets".
