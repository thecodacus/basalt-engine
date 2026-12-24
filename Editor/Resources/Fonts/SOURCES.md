# Editor icon font

Lucide, from [lucide-icons/lucide](https://github.com/lucide-icons/lucide) release
**1.96.0**, the `lucide-font-1.96.0.zip` asset of that release. Lucide is ISC
licensed; `LICENSE.txt` in this directory is the release's own licence text.

| File | Source | Bytes | MD5 |
|---|---|---|---|
| `Lucide-Regular.ttf` | Lucide 1.96.0, `lucide-font-1.96.0.zip` → `lucide.ttf` | 1082164 | `265700f1cc73636e58ff2d57347f877b` |
| `LucideCodepoints.json` | Lucide 1.96.0, `lucide-font-1.96.0.zip` → `codepoints.json` | 64376 | `122f8a2a2282d0d3fe99b94dd6d3e4e9` |

The font carries 2557 stroke icons in the Private Use Area, U+E038..U+E8F5.
20-EditorUX.md §20.3's mapping is checked against it at run time by
`UI: every icon the editor names is a glyph the font has`, so an icon name that
Lucide has renamed or dropped fails a test rather than drawing nothing in the
editor. Both files ship unmodified: the mapping is read as Lucide wrote it, so
there is no generated table here that could disagree with the font.

Neither file is edited after the download, and a re-download that changes one of
the MD5s is a change to review rather than to commit blind — a font upgrade can
move a codepoint, and §20.3's table names icons by Lucide's own name.

Like the Inter fonts in `Basalt/Resources/Fonts/`, this is a content asset and
not a library, so it is not on the dependency list of 02-RepoAndBuild.md §2.3:
nothing here is compiled or linked. See `Docs/ThirdParty.md` "Content assets".