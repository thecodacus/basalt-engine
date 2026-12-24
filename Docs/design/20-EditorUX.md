# 20. Editor UI and UX

**Status:** draft for review. Indexed in [DESIGN.md](../../DESIGN.md).

This chapter says how BasaltEditor looks, feels and behaves to the person using it. [10-Editor.md](10-Editor.md) says what each panel *does* (its data, commands and RPC behaviour). This chapter says how it is *presented*, how it *responds*, and how both are *tested*.

**Precedence.** Where this chapter and 10-Editor.md describe the same thing differently, this chapter wins for appearance, layout, wording, feedback and interaction feel. 10-Editor.md keeps everything about data, commands, undo and RPC. §20.14 lists every place where this chapter changes 10-Editor.md; update 10-Editor.md in the same change that implements it.

**What this chapter does not do.** It does not add engine features. Where a panel here shows something the engine cannot provide yet, the panel shows the disabled state of §20.6.6 and says why, as 10-Editor.md already does.

---

## 20.1 Principles

Every rule below follows from one of these. When a case is not covered, choose the option most consistent with them, record it in the PR description, and continue.

1. **The scene is the subject.** The viewport is the largest thing on screen, and the chrome around it is quiet: neutral greys, thin lines, no decoration. Colour in the chrome means *state*, never ornament.
2. **Every action answers.** A click, a drag, a key or a command always produces a visible response within one frame: a state change, a highlight, a message or a progress indicator. Nothing the user does may appear to have been ignored.
3. **Nothing fails silently.** Every refusal, error or no-op the user triggered is explained where they are looking (inline, a tooltip or a toast), in plain words, with what to do next. A log line alone is not an explanation.
4. **One way to look, one way to do.** The same concept looks and behaves the same everywhere: one selection colour, one icon per asset type, one confirmation pattern, one way to rename. Two panels that show the same kind of thing use the same widget.
5. **The keyboard is first-class.** Every frequent action has a shortcut (10-Editor.md §10.3.12), every dialog works with Enter and Escape, and focus is always visible.
6. **What you see is what you get.** The edit viewport shows the scene as the game will show it, unless the user has explicitly chosen a view that does not (a debug view, a locked exposure). When the view differs from the game, the viewport says so.
7. **Safe by default.** Destructive actions are undoable, or confirmed, or both. Nothing is deleted from disk without going to the OS trash.
8. **Same for people and agents.** Everything a person can see, an agent can see through RPC (§20.13), and everything the UI can do goes through the same `EditorCommand` path.

---

## 20.2 Design tokens

The theme is defined once, as the tokens below, and every panel uses the tokens rather than literal values. A literal colour, size or spacing value in panel code is a review finding.

The tokens live in one header, `Editor/Source/Editor/ImGui/EditorTokens.h`, as `Basalt::Editor::Ui::` names with their sRGB hex values, next to `Colour()` and `ColourU32()` which turn a token into the value ImGui takes, and the contrast helpers of §20.2.1's rule. The ImGui theme is built from them (`ImGuiLayer::ApplyTheme`), and `UI: text contrast` plus `Editor: the theme's colours are the tokens` (section 20.13.4) keep the two from drifting apart.

### 20.2.1 Colour

All colours are sRGB hex. The neutral scale extends 10-Editor.md §10.1.5's four greys; those four keep their values and names.

**Neutrals**

| Token | Hex | Use |
|---|---|---|
| `bg.deepest` | `#0E1013` | gaps between panels, scrollbar troughs, the area behind the dockspace |
| `bg.surface` | `#16191D` | a panel's own surface |
| `bg.raised` | `#21252B` | a control on a surface: fields, buttons, combo boxes |
| `bg.lifted` | `#2E333B` | a control under the cursor, a hovered row or header |
| `bg.pressed` | `#383E47` | a control while the mouse button is held on it |
| `line` | `#2E333B` | every border and separator; the only edge anything gets |
| `line.strong` | `#454C57` | the focus ring of a field without focus colour (disabled focus), table header underline |
| `text.primary` | `#E0E3E8` | all ordinary text |
| `text.secondary` | `#A9AFB8` | labels of fields, column headers, metadata (sizes, times, paths) |
| `text.disabled` | `#8B919B` | disabled controls and placeholder text |
| `text.inverse` | `#0E1013` | text drawn on a solid accent or status fill |

**Accent** (one hue; it marks state)

| Token | Hex / alpha | Use |
|---|---|---|
| `accent` | `#E8A33D` | checkmarks, slider grabs, the selected tab's overline, the focus ring, the active gizmo mode glyph, primary buttons |
| `accent.hover` | `#F0B55E` | a primary button under the cursor |
| `accent.wash` | `accent` at 28% | a selected row in any list or tree, selected text background |
| `accent.washHover` | `accent` at 38% | a selected row under the cursor |

**Status**

| Token | Hex | Use |
|---|---|---|
| `status.info` | `#4A90D9` | informational toasts, links, "prefab instance" text (with `prefab` below) |
| `status.success` | `#4CAF50` | success toasts, "Saved", passing tests |
| `status.warning` | `#E6B23C` | warnings, unsaved-change marks, soft limits |
| `status.error` | `#E5484D` | errors, failed imports, faulted scripts, invalid fields |
| `status.playing` | `#E8833D` | the play-mode frame and the status bar's play indicator (10-Editor.md §10.3.1 "orange") |
| `prefab` | `#5DA9E9` | prefab instance names and icons (10-Editor.md §10.3.3) |

**Asset-type tints** (10-Editor.md §10.3.5). One colour per asset type, so a Content Browser icon reads at a glance. The types that render a picture of the asset keep their picture; these are what the rest, and the frames before a thumbnail exists, fall back to.

| Token | Hex | Type |
|---|---|---|
| `type.scene` | `#598CC7` | Scene |
| `type.prefab` | `#966EC7` | Prefab |
| `type.mesh` | `#C7964F` | Mesh, Model |
| `type.material` | `#4FB596` | Material |
| `type.texture` | `#78A159` | Texture 2D |
| `type.environmentMap` | `#C7BF59` | Environment map |
| `type.audioClip` | `#C76E78` | Audio clip |
| `type.font` | `#9696AB` | Font |
| `type.script` | `#6E82C7` | Script |
| `type.other` | `#787878` | anything not named above |

**Axes** (10-Editor.md §10.3.4, unchanged): X `#D64545`, Y `#4CAF50`, Z `#4A90D9`, W `#8B919B`.

**Rules**
- A status colour is never the only signal. It is always paired with an icon or text (colour-blind users; §20.11).
- Text on `bg.surface` and `bg.raised` must reach a contrast ratio of 4.5:1 (primary and secondary) and 3:1 (disabled). The values above satisfy this; a new text colour must be checked. The lowest status colour on the lighter surface is `status.error` at 3.93:1, which clears the 3:1 this chapter asks of a colour that carries meaning.
- Status fills (a toast's strip, a badge) use the status colour at full strength only for a 3 px strip or an icon; a filled background uses the status colour at 18%.

### 20.2.2 Typography

Inter Regular and Inter Bold, as 10-Editor.md §10.1.5. One base size, `EditorSettings.FontSize` (default 15 px, range 10–24). Every other size is derived from it, so changing the base scales the whole editor.

| Token | Size | Weight | Use |
|---|---|---|---|
| `type.body` | base | Regular | all ordinary text, field values, list rows |
| `type.label` | base | Regular, `text.secondary` | field labels, column headers |
| `type.small` | base − 2 | Regular | status bar, metadata, badges, toast details |
| `type.heading` | base | Bold | component section headers, dialog titles, panel empty-state titles |
| `type.title` | base + 5 | Bold | the launcher title, the About window title |
| `type.mono` | base − 1 | the monospace font below | console messages, JSON in Agent Activity, UUIDs, file paths in error details |

**Monospace font:** JetBrains Mono Regular (OFL), added beside Inter under `engine://Resources/Fonts/`. It goes through the dependency checklist of [02-RepoAndBuild.md §2.3](02-RepoAndBuild.md) like any other asset.

**Rules**
- Text is never smaller than `type.small`.
- Sentence case everywhere ("Add component", not "Add Component"), except proper nouns and the names of components, asset types and panels, which keep their registered names ("Add component" button, "Transform" section).
- Truncated text ends with `…` and shows the full text in a tooltip on hover. The font must contain the ellipsis glyph; 10-Editor.md §10.3.9's `...` workaround is removed.
- Numbers in tables and stats are right-aligned and use tabular figures.

### 20.2.3 Spacing and size

A 4 px grid. Every padding, gap and fixed size is a multiple of 4, except borders (1 px) and the focus ring (2 px).

| Token | Value | Use |
|---|---|---|
| `space.1` | 4 px | gap between an icon and its label, inside compact controls |
| `space.2` | 8 px | gap between controls in a row (`ItemSpacing.x`), panel side padding |
| `space.3` | 12 px | gap between groups in a toolbar, padding inside dialogs' sections |
| `space.4` | 16 px | dialog padding, gap between sections of a dialog |
| `space.6` | 24 px | empty-state padding, launcher padding |
| `size.row` | base + 9 px (24 px at base 15) | one row of a list, tree or table; one field |
| `size.toolbar` | base + 17 px (32 px at base 15) | panel toolbars and the viewport toolbar |
| `size.icon` | 16 px | icons in rows, menus and buttons |
| `size.iconLarge` | 20 px | toolbar icons |
| `size.statusBar` | base + 11 px (26 px at base 15) | the status bar |

The ImGui style values of 10-Editor.md §10.1.5 (padding, rounding, spacing) stay as they are; they are already on this grid or are ImGui-internal.

**Rows scale with the font.** Every size marked "base +" is recomputed when `FontSize` changes, so a larger font never clips text inside a fixed row.

### 20.2.4 Shape and depth

- Corner radius: windows and popups 6 px, controls 4 px, badges and toasts 4 px (as 10-Editor.md §10.1.5).
- Borders: 1 px `line` on windows, popups and inputs; none on buttons and tabs.
- Shadows: only on floating windows (launcher, modals, popups, toasts), as 10-Editor.md's panel shadows. Docked panels have none.
- Focus ring: 2 px `accent`, drawn outside the control's frame, on keyboard focus only (not after a mouse click).

### 20.2.5 Motion

Motion explains a change; it is never decoration. All durations below are honoured by `EditorSettings.ReduceMotion` (§20.11), which makes every one of them instant.

| Token | Duration | Curve | Use |
|---|---|---|---|
| `motion.fast` | 100 ms | ease-out | hover and press colour changes |
| `motion.normal` | 200 ms | ease-out `1 − (1 − t)³` | camera transitions (10-Editor.md §10.3.13), popups opening, toasts sliding in |
| `motion.slow` | 300 ms | ease-out | toasts fading out, a row highlight after "Select in hierarchy" |

Nothing flashes, blinks or pulses, with one exception: the "attention" highlight of §20.6.8, which fades once and does not repeat.

---

## 20.3 Iconography

**Decision:** replace the generated 32×32 PNG icons of 10-Editor.md §10.1.5 with **Lucide** (ISC licence), loaded as an icon **font** and merged into the Inter font in ImGui. The font goes through the dependency checklist of 02-RepoAndBuild.md §2.3.

**Why:**
- an icon font is drawn by ImGui's dynamic font atlas, so icons are sharp at every size and every `FontSize`, with no atlas of our own;
- one consistent stroke style across every icon, drawn by a team that does nothing else;
- icons become text, so an icon can sit inside a label, a menu item or a button with no special widget;
- the current icons were drawn by a script and read as placeholders.

**Rules**
- Stroke icons only, drawn in the colour of the text beside them; `text.secondary` when idle, `text.primary` on hover, `accent` when on (§20.5.2).
- `size.icon` (16 px) in rows, menus and buttons; `size.iconLarge` (20 px) in toolbars.
- Every icon-only button has a tooltip naming the action and its shortcut (§20.6.2).
- One concept, one icon, and no icon used for two concepts. The table below is the complete mapping; a new concept adds a row here before it gets an icon.
- Icon names are Lucide's names; check each one against the pinned Lucide version when the font is added, and replace any that does not exist with the closest existing icon, updating this table.

| Concept | Lucide icon |
|---|---|
| Play / Stop / Pause / Step | `play`, `square`, `pause`, `step-forward` |
| Simulate | `atom` |
| Translate / Rotate / Scale / Select (no gizmo) | `move`, `rotate-3d`, `scaling`, `mouse-pointer-2` |
| Local / World space | `axis-3d`, `globe` |
| Snap | `magnet` |
| Grid | `grid-3x3` |
| Camera speed | `gauge` |
| Debug view | `layers` |
| Stats overlay | `activity` |
| Exposure | `sun-medium` |
| Search | `search` |
| Add / Create | `plus` |
| Delete | `trash-2` |
| Duplicate | `copy` |
| Rename | `pencil` |
| Settings / Preferences | `settings` |
| More (overflow menu) | `ellipsis` |
| Expand / Collapse | `chevron-right`, `chevron-down` |
| Close / Clear | `x` |
| Refresh / Reimport | `refresh-cw` |
| Visible / Hidden (active) | `eye`, `eye-off` |
| Locked | `lock` |
| Warning / Error / Info / Success | `triangle-alert`, `circle-x`, `info`, `circle-check` |
| Folder / Open folder | `folder`, `folder-open` |
| Scene | `clapperboard` |
| Prefab | `package` |
| Mesh | `shapes` |
| Material | `palette` |
| Texture | `image` |
| Environment map | `sunrise` |
| Audio clip | `audio-lines` |
| Font | `type` |
| Script | `file-code` |
| Empty entity | `circle-dashed` |
| Camera | `video` |
| Directional / Point / Spot / Sky light | `sun`, `lightbulb`, `flashlight`, `cloud-sun` |
| Audio source | `volume-2` |
| Text entity | `text` |
| Primitive meshes (cube, sphere, plane, capsule, cylinder, cone) | `box`, `circle`, `rectangle-horizontal`, `pill`, `cylinder`, `cone` |
| Save | `save` |
| Asset of an unrecognised type | `file` |
| Browse for a folder | `folder-search` |
| Console | `terminal` |
| Agent activity | `bot` |
| Render stats | `chart-column` |
| Hierarchy | `list-tree` |
| Inspector | `sliders-horizontal` |
| Content browser | `folder-tree` |

**Viewport billboards** (the icons drawn in the 3D view for lights, cameras and audio sources, [06-Renderer.md §6.12.4](06-Renderer.md)) keep their own textures: they are drawn by the renderer, not by ImGui. They use the same Lucide shapes, rasterised at build time, so the hierarchy icon and the billboard of the same entity are the same picture.

**Lucide 1.96.0 is pinned** (`Editor/Resources/Fonts/SOURCES.md`). Both of its files ship unmodified — the font and the release's own `codepoints.json` — and the mapping is resolved against that file at run time, so there is no generated table that can drift from the font. Every name in the table above resolves in the pinned version.

> **NOTE (implementation).** The font is vendored and merged into Inter (`LucideIcons::MergeIconFont`, called from `ImGuiLayer::LoadFonts`) and `EditorIcons::DrawAt` draws a glyph rather than a texture, so an icon takes §20.5.2's colour and the `size.icon` of whatever it sits in. The merge covers the Private Use Area only, and the text fonts are loaded with that range **excluded**: Inter maps a number of the codepoints Lucide uses to outlines of its own, and a merged font serves a codepoint from one source, so without the exclusion nineteen of the fifty icons drew Inter's glyph instead. `UI: every icon the editor names is a glyph the font has` checks all of `UiIcon`'s names against the pinned mapping *and* that the glyph found is Lucide's, which is the failure the exclusion fixes — a name check alone passes while the editor draws the wrong shape. It also checks §20.3's rule that no icon serves two concepts.
>
> The three rows added above (`save`, `file`, `folder-search`) cover concepts the enum had and the table did not name. The viewport billboards keep their textures, as this section requires, and are still drawn from the generated 32×32 PNGs rather than from Lucide's shapes.

---

## 20.4 Layout

### 20.4.1 Window structure

From top to bottom:

1. **Menu bar** (10-Editor.md §10.3, items unchanged).
2. **Main toolbar** (new, `size.toolbar` high, full width). Holds the controls that act on the whole editor, so the viewport toolbar holds only view controls:
   - left: Save scene (`Ctrl+S`), Undo, Redo;
   - centre: Play/Stop, Pause/Resume, Step, then the Simulate toggle. Centred on the window, not on the viewport;
   - right: the project name, then the Agent activity indicator (§20.9.9).
3. **Dockspace** with the panels.
4. **Status bar** (§20.4.3).

The Play, Pause and Step buttons move from the viewport toolbar (10-Editor.md §10.3.1) to the main toolbar. They belong to the editor, not to one view, and must stay visible when the viewport is undocked or closed.

> **NOTE (implementation).** `EditorChrome::DrawMainToolbar` draws the bar as a strip pinned
> above the work area on `bg.surface` with the 1 px `line` of §20.9's panel toolbars under it,
> and `ReserveStatusBarSpace` takes its `size.toolbar` off the top of the work area the way the
> status bar takes its own off the bottom. The transport is the same three buttons the Play menu
> submits, through the same `EditorLayer` calls, so a shortcut and the button that names it
> cannot disagree. Undo and Redo are greyed on `UndoStack::CanUndo`/`CanRedo` exactly as the
> Edit menu's items are. The agent indicator of §20.9.9 is the one part still missing: that
> section is not implemented, and the space is reserved for it.

### 20.4.2 Default dock layout

As 10-Editor.md §10.3, with one change: Inspector and Render Stats share the right column as tabs, Inspector active. Proportions are unchanged (left 20%, right 25%, bottom 28%).

**Minimum sizes.** A panel never becomes narrower than 240 px or shorter than 120 px; ImGui's docking splitter stops there. The viewport's minimum is 320 × 200 px.

**Window size.** On first launch the editor window is 80% of the primary monitor's work area, centred. Afterwards it reopens at its last size, position and maximised state (`EditorState.json`).

**Layout persistence.** The dock layout is saved per project in `EditorState.json` and restored on open. View → Reset layout restores the default.

### 20.4.3 Status bar

`size.statusBar` high, `bg.deepest`, `type.small`. Fields are separated by `space.3` and a 1 px `line` divider. Left to right:

| Field | Shows | Click |
|---|---|---|
| Play state | an icon and `Edit` / `Playing` / `Paused` / `Simulating`; tinted `status.playing` when not `Edit` | — |
| Scene | the scene path; a `status.warning` dot after it when unsaved | opens the scene's folder in the Content Browser |
| Last message | the most recent Warn or Error log line, truncated, with its icon; empty when there is none in the last 60 s | opens the Console filtered to that record |
| Jobs | `n jobs` with a spinner when any job runs; hidden when none | opens the jobs popup (§20.7.3) |
| RPC | `RPC 127.0.0.1:51234`, `RPC paused` or `RPC off` (10-Editor.md §10.3.9) | opens Agent Activity |
| FPS | editor frames per second, right-aligned | opens Render Stats |

### 20.4.4 Panel chrome

Every panel has the same frame:
- **Tab:** the panel's icon (§20.3) then its name. The tab of the focused panel has the accent overline (10-Editor.md §10.1.5); other tabs do not.
- **Toolbar** (optional): `size.toolbar` high, directly under the tab, `bg.surface`, a 1 px `line` under it. Controls are grouped; groups are separated by `space.3`. Search fields go on the left, view options on the right.
- **Content:** padded by `space.2` on the left and right. Lists and trees run edge to edge (rows are full width, so their hover and selection washes reach the panel's sides).
- **Empty state:** §20.6.5.

---

## 20.5 Interaction states

Every interactive element has exactly these states, drawn with these tokens. No control invents its own.

### 20.5.1 Controls (buttons, fields, combos, toggles)

| State | Background | Text / icon | Border |
|---|---|---|---|
| Idle | `bg.raised` | `text.primary` (icons `text.secondary`) | none (fields: 1 px `line`) |
| Hover | `bg.lifted` | `text.primary` | unchanged |
| Pressed | `bg.pressed` | `text.primary` | unchanged |
| Focused (keyboard) | unchanged | unchanged | 2 px `accent` ring outside |
| Editing (a text field with the caret) | `bg.deepest` | `text.primary` | 1 px `accent` |
| Disabled | `bg.raised` at 50% | `text.disabled` | unchanged |
| Invalid (a field whose value is rejected) | unchanged | unchanged | 1 px `status.error`, plus the inline message of §20.6.3 |

**Primary button** (one per dialog, the action Enter triggers): `accent` fill, `text.inverse`, `accent.hover` on hover.
**Destructive button** (Delete, Discard, Don't save): `status.error` text and icon on `bg.raised`; it is never the default button of a dialog.

### 20.5.2 Toggle buttons (icon buttons with an on state)

Gizmo modes, Snap, Grid, Stats, Local/World, Simulate:
- **off:** no fill, icon `text.secondary`;
- **on:** `bg.lifted` fill, icon `accent`;
- **hover:** `bg.lifted` fill, icon `text.primary` (off) or `accent` (on).

This replaces 10-Editor.md §10.1.5's `ButtonState` (`Normal` / `Accent` / `On`) with the same three meanings.

### 20.5.3 Rows (lists, trees, tables, grid items)

| State | Background |
|---|---|
| Idle | none |
| Hover | `bg.lifted` |
| Selected | `accent.wash` |
| Selected + hover | `accent.washHover` |
| Selected, panel not focused | `bg.lifted` (selection is visible, but quieter) |
| Drop target (during a drag) | 1 px `accent` outline around the row; for "insert between", a 2 px `accent` line at the gap |
| Disabled / inactive | text and icon at 50% alpha (10-Editor.md §10.3.3's inactive entity) |

### 20.5.4 Cursor

| Situation | Cursor |
|---|---|
| Hovering text fields | I-beam |
| Hovering a splitter or a panel edge | resize arrows |
| Hovering a draggable number field label | horizontal resize arrows (drag to scrub) |
| During a drag-and-drop that can be dropped here | arrow (the drag preview of §20.6.7 shows what will happen) |
| During a drag-and-drop that cannot be dropped here | not-allowed |
| Flying the camera | hidden and locked (10-Editor.md §10.3.13) |
| Hovering a gizmo handle | hand |

> **NOTE (implementation).** §20.5.1's backgrounds are the style, and `ImGuiLayer::ApplyTheme`
> sets them from the tokens: a button at rest is `bg.raised`, under the cursor `bg.lifted`, held
> down `bg.pressed`, a selected row `accent.wash`, a hovered row and a row at rest `bg.lifted`,
> and a disabled control is drawn at 50 percent -- `ImGuiStyle::DisabledAlpha`, which Dear ImGui
> multiplies into the style's own alpha. `UI: an icon button has the three states of the section`
> pins §20.5.2's glyph colours and `Editor: the theme's colours are the tokens` reads the six
> backgrounds off the style the editor builds, because a section that says "no control invents
> its own" is only true if nothing does.
>
> Three things in this section are **not** implemented, and are recorded here rather than left
> to be discovered. The 2 px `accent` focus ring of §20.5.1 needs a draw call around the focused
> item and Dear ImGui draws none; `accent.washHover` exists as a token but §20.5.3's "selected +
> hover" cannot be expressed as a style colour, because ImGui picks `HeaderActive` or
> `HeaderHovered` and never both, so a selected row under the cursor is drawn as selected; and
> none of §20.5.4's cursors are set, which needs a window-level input-mode call the ImGui layer
> does not make today.

---

## 20.6 Common patterns

### 20.6.1 Selection

- **One selection model.** The editor has one entity selection and one asset selection. The Inspector shows whichever was changed last (10-Editor.md §10.3.4).
- **Selection is synchronised everywhere it is shown:** selecting in the viewport highlights the row in the hierarchy and scrolls it into view (with the `motion.slow` highlight of §20.2.5 if it was off screen); selecting in the hierarchy outlines the entity in the viewport.
- **Viewport selection outline:** selected entities get a 2 px outline in `accent`; the *active* entity (the last one selected) gets the outline plus its gizmo. Hovered entities in the viewport get a 1 px outline in `text.secondary`, so the user sees what a click will pick before clicking.
- **Clearing:** Escape, or a click on empty space in the viewport or the hierarchy, clears the selection.
- **Selection survives** undo/redo of unrelated commands, play mode (restored on Stop), and renames.

### 20.6.2 Tooltips

- Shown after the cursor rests 500 ms on an element; hidden when it moves off. A second tooltip shown within 1 s of the last one appears immediately.
- Content: the action name, then the shortcut in `text.secondary` (e.g. "Translate  W"). For a disabled control, the tooltip says **why** it is disabled and what enables it (e.g. "Step is only available while paused").
- Every icon-only control has a tooltip. Truncated text has a tooltip with the full text.
- Tooltips never contain interactive elements.

**NOTE (implementation):** every tooltip the editor raises for a *control* goes through `EditorTooltips::Open`, which is where the two delays live, because Dear ImGui has no delay of its own. The rest is measured from the item's own ID rather than from the window, so a tooltip that follows the pointer across a toolbar is the one the spec lets appear at once. The three parts are three items -- the name in the text colour, the shortcut and the reason in `text.secondary` -- which is what makes the second colour possible at all; `ImGui::SetTooltip` takes one printf string and cannot do it. A disabled control has to ask for its hover with `ImGuiHoveredFlags_AllowWhenDisabled`, because a greyed item is not hovered by default and so could never say why; the icon button and the menu entries that explain themselves that way are the viewport toolbar, the inspector's prefab overrides and the recent-projects list. A tooltip that reports a *value* rather than naming an action -- a truncated path in the content browser, one row of the render stats -- is not delayed, for the reason recorded as DR-EDT-19 in [19-DecisionsAndRationale.md](19-DecisionsAndRationale.md). Tested by `UI: tooltips name shortcuts`.

### 20.6.3 Validation and inline errors

- A field that rejects a value shows the invalid state (§20.5.1) and a one-line message under it in `status.error`, `type.small`: what is wrong and what is allowed ("Must be between 0.001 and 100").
- The rejected value stays in the field until the user fixes it or presses Escape, which restores the last valid value. The value is never committed while invalid.
- Numeric fields clamp on commit, not while typing; typing "1" on the way to "10" is never rejected.

### 20.6.4 Confirmation and destructive actions

- **Undoable actions do not ask.** Deleting entities, removing components, reparenting, renaming: they happen at once, and a toast (§20.7.1) offers Undo.
- **Actions that cannot be undone ask first:** deleting assets (OS trash), discarding unsaved changes, discarding an autosave, overwriting a file. The modal of §20.7.2 names exactly what will happen and to what.
- **Destructive buttons are never the default** and are never on the right-most (Enter) position.

### 20.6.5 Empty states

A panel with nothing to show is never blank. It shows, centred, `space.6` padding
(`Editor/Source/Editor/ImGui/EmptyState.h` is the one helper every panel draws through, and
its message wraps to the panel's width rather than running off it):
- an icon (`size.iconLarge`, `text.disabled`);
- a title in `type.heading` saying what is empty;
- one line in `text.secondary` saying how to fill it;
- at most one button that does it.

| Panel | Title | Line | Button |
|---|---|---|---|
| Hierarchy, empty scene | "This scene is empty" | "Create an entity, or drag a model or prefab here." | "Create entity" (opens the create menu) |
| Hierarchy, search with no match | "No entities match '<text>'" | "Check the spelling, or clear the search." | "Clear search" |
| Inspector, nothing selected | "Nothing selected" | "Select an entity or an asset to see its properties." | — |
| Content Browser, empty folder | "This folder is empty" | "Drop files here to import them, or right-click to create an asset." | "Import files…" |
| Content Browser, search with no match | "No assets match '<text>'" | "The search covers this folder and its subfolders." | "Clear search" |
| Console, no records | "No messages" | "Log output from the editor and your scripts appears here." | — |
| Console, all filtered out | "No messages match the filters" | "<n> messages are hidden by the current filters." | "Reset filters" |
| Agent Activity, no requests | "No agent requests yet" | "Agents connect to `<endpoint>`. Requests appear here as they arrive." | "Copy endpoint" |
| Game View, no primary camera | "No camera" | "Add a Camera component and set it as primary." | "Create camera" |

### 20.6.6 Disabled and unavailable features

A control whose feature does not exist yet, or does not apply now, is shown **disabled** with a tooltip saying why. It is never hidden in one state and shown in another, because a control that moves around cannot be learned. Example wording: "Colliders can't be shown yet: the debug renderer isn't built", "Export isn't available yet".

### 20.6.7 Drag and drop

- A drag starts after the cursor moves 4 px with the button held.
- **Drag preview:** a small floating label beside the cursor: the dragged item's icon and name (or "<n> items"), and, once over a target, what dropping will do ("Make child of Player", "Move to Materials/", "Assign to Albedo"). Over an invalid target it says why not ("A folder can't be moved into itself").
- **Targets highlight** as in §20.5.3 only when they accept the dragged payload.
- Escape cancels a drag. Dropping on a non-target does nothing and shows nothing.
- Dragging near the top or bottom 24 px of a scrolling list scrolls it.
- Every drop is one undoable command.

### 20.6.8 Attention highlight

When the editor moves the user's attention to an element (selecting an entity from the viewport scrolls the hierarchy to it; "Select asset" in the inspector reveals it in the Content Browser; a toast's "Show" button), the element's row gets an `accent.wash` that fades to its normal state over `motion.slow` × 3 (900 ms), once.

### 20.6.9 Search fields

- A `search` icon inside the field on the left, placeholder text "Search…" in `text.disabled`, an `x` clear button on the right when not empty.
- Filters as the user types (no Enter needed), case-insensitive substring, as 10-Editor.md describes per panel.
- `Ctrl+F` focuses the search field of the focused panel. Escape in a search field clears it; a second Escape leaves the field.
- While a filter is active, the panel's toolbar shows the match count ("12 of 340").

### 20.6.10 Context menus

- Right-click opens the menu of the thing under the cursor and selects it first if it was not selected (except that right-clicking inside a multi-selection keeps the selection).
- Order: create items, then edit items (Rename, Duplicate, Copy, Paste), then structure items (prefab, reparent), then a separator and **Delete last**, in `status.error`.
- Every item shows its icon on the left and its shortcut on the right in `text.secondary`.
- Items that do not apply are disabled with a tooltip, not removed (§20.6.6).

---

## 20.7 Feedback and messaging

### 20.7.1 Toasts

Short, non-blocking messages in the bottom-right corner, above the status bar, stacked upwards, at most 4 at once (older ones are dropped early).

**Anatomy:** 320 px wide, `bg.raised`, 4 px radius, shadow, a 3 px status strip on the left in the status colour, the status icon, a one-line title in `type.body`, an optional detail line in `type.small` `text.secondary`, an optional single action button on the right ("Undo", "Show", "Open log"), and an `x` close button.

**Lifetime:** info and success 4 s; warning 8 s; error stays until closed. Hovering a toast pauses its timer.

**When the editor shows one:**

| Event | Kind | Title | Action |
|---|---|---|---|
| Scene saved | success | "Saved <scene>" | — |
| Save failed | error | "Couldn't save <scene>" + reason | "Retry" |
| Entities deleted | info | "Deleted <name>" / "Deleted <n> entities" | "Undo" |
| Component removed | info | "Removed <component> from <name>" | "Undo" |
| Asset import failed | error | "Couldn't import <file>" + first line of the error | "Show" (selects the asset) |
| Asset moved to trash | info | "Moved <file> to the trash" | — |
| A script faulted during play | error | "<script> stopped with an error" + message | "Open" (external editor at the line) |
| Autosave failed | warning | "Autosave failed" + reason | "Open log" |
| An action was refused (an invalid drop, a rename to an existing name, "Export isn't available yet") | warning | what was refused and why | — |
| An agent changed the scene while the user was editing it | info | "<client> changed <n> entities" | "Show" (opens Agent Activity) |

**Rules:** every error the user caused gets a toast, an inline message (§20.6.3) or a modal; never only a log line. The same toast is not stacked twice: a repeat refreshes the existing one and shows "×n".

> **NOTE (implementation).** `Editor/ImGui/ToastStack.h` owns the stack; `EditorContext`
> owns the one stack, and `EditorLayer` ages and draws it last in the frame, `StatusBarHeight`
> pixels above the bottom edge. `ToastStack::Show` refreshes by `Toast::Id`, and a toast with
> no id never merges. The corner is measured before it is drawn, because the position of every
> toast depends on the heights of all of them; the title and the detail are wrapped rather than
> clipped, so a long message grows the toast instead of running off its right edge.
>
> Of the table above, three rows are wired and the rest are not yet: the stack, the four status
> glyphs (`UiIcon::Info`, `Success`, `Warning`, `Error`, generated by `Tools/generate_editor_icons.py`)
> and the lifetimes. "Saved `<scene>`" is raised by the File menu's Save Scene and by Save Scene
> As. **Every failed `Result` the chrome reports now raises one too**, because `ResultWarnings.h`
> is the single place a failed action is reported: `WarnFailed` and `WarnFailedValue` take the
> `EditorContext`, log as they always did, and show an error toast naming the action with the
> error's own message as its detail. That is the section's rule enforced in one file rather than
> thirty-one times, and it covers Save failed, Export failed, Play failed, New Scene failed and
> the rest without a call site each. The per-row actions ("Retry", "Undo", "Show", "Open log")
> and the four rows that are not failures -- deleted entities, removed component, trashed asset,
> a faulted script -- are still to come; a toast without an action still names what happened,
> which is what the rule asks for.
>
> The `x` is the character `×` rather than an icon: one glyph, no atlas, and it reads as "close"
> everywhere. A toast's own window is named `##Toast<n>`, and `ToastStack::Entry` reports where
> each toast and each of its buttons landed so a test can aim a pointer without guessing at a
> padding the code owns.

### 20.7.2 Modals

Used only when the user must decide before anything else happens: unsaved changes (10-Editor.md §10.6.3), delete assets, recover autosave (10-Editor.md §10.6.2), the import wait before play (10-Editor.md §10.6.4), and errors that stop an action the user started (a failed project open).

**Anatomy:** centred over the editor window, 440 px wide (wider when content needs it, up to 640 px), `bg.surface`, `space.4` padding, shadow, the rest of the window dimmed with `#000000` at 40%.
- Title in `type.heading`: a question or a statement ("Save changes to Level01?").
- Body: what will happen, naming the exact objects. A list of more than 5 items shows 5 and "and <n> more".
- Buttons right-aligned, in this order: secondary actions, destructive action, **primary action last (right-most)**. Enter = primary; Escape = Cancel. The primary is never destructive.

**Wording.** Buttons are verbs that say what happens ("Save", "Don't save", "Move to trash", "Recover"), never "OK"/"Yes"/"No".

### 20.7.3 Progress

- **Long operations** (imports, exports, test runs, thumbnail batches over 10 items, play-start imports): the jobs popup of 10-Editor.md §10.6.4, anchored above the status bar's Jobs field, listing each job with its kind, target, a progress bar (or an indeterminate bar when the job reports no progress), elapsed time and Cancel.
- **Any operation that blocks the main thread for more than 100 ms** must not. If it cannot be moved off the main thread, it shows the modal progress of 10-Editor.md §10.6.4 so the editor never looks frozen.
- **Inline progress:** a thumbnail still rendering shows its type icon with a small spinner in the corner; an asset still importing shows "Importing…" in `text.secondary` in the inspector.

### 20.7.4 Wording

- Plain words, second person, present tense. "Couldn't save Level01: the folder is read-only." Not "Error 5: write failed."
- Say what happened, then what to do. Never blame the user.
- Name things by the names the user sees (entity names, file names relative to `Assets/`), never by UUIDs, except in technical detail lines.
- No exclamation marks. No "please". No "successfully".

---

## 20.8 Viewport

10-Editor.md §10.3.1 and §10.3.13 define the viewport's behaviour. This section changes its toolbar, adds overlays, and defines exposure in the edit view.

### 20.8.1 Toolbar

`size.toolbar` high, overlaid on the top edge of the image (not a separate row above it), with a `bg.surface` background at 85% opacity so the scene shows faintly through. Groups, left to right:

1. **Tool:** Select (`Q`), Translate (`W`), Rotate (`E`), Scale (`R`), as a segmented toggle group (§20.5.2).
2. **Space and snap:** Local/World (`T`, one toggle that switches its icon), Snap (magnet toggle) with a `chevron-down` that opens a popover holding the three snap values (10-Editor.md §10.3.1). The values are no longer inline fields in the toolbar.
3. **View** (right-aligned): Camera speed (a `gauge` button with a popover holding the slider and the current value), Debug view (a combo showing the current view's name; `Lit` by default), Exposure (§20.8.3), Grid toggle, Stats toggle, and a `ellipsis` overflow menu with Show icons, Show colliders and Reset camera.

When the panel is narrower than the toolbar's content, groups collapse from the right into the overflow menu; the tool group never collapses.

> **NOTE (implementation).** `ViewportPanel::DrawToolbar` draws the strip into the viewport
> window's own draw list rather than as a child window: a child pinned to the top edge of a
> *docked* panel is dropped by ImGui's active-and-visible test and never rendered at all, so the
> band is a rectangle of `bg.surface` at 85% and its 1 px `line` rule, and the buttons are placed
> over it with `SetCursorScreenPos`. Anchoring to the image rectangle rather than the window is
> what keeps the strip on the image when the panel is docked. The View group measures itself
> before it draws so the whole group can be pinned against the right edge, and it collapses
> **all at once** into the overflow menu rather than item by item: the panel's width does not
> change by enough to say which of the six to drop first, and a group that disappeared one item
> at a time would be a different toolbar every time the splitter moved.
>
> Two departures from the text above are worth naming. The tool group is four toggle buttons of
> §20.5.2 rather than a visually joined segmented control, because §20.5.2's segmented control is
> defined for the *content* of a panel and no part of the chapter joins the corners of toolbar
> buttons. And the snap values keep their names beside their fields: a pop-up painted in
> `bg.raised` would swallow them, which is why `ImGuiCol_PopupBg` is `bg.surface` like every other
> window (§20.2.1 names no token for a pop-up's own surface, and §20.5.1 fixes a control at rest on
> `bg.raised`, so a pop-up in that colour would leave its fields invisible).

### 20.8.2 Overlays

Drawn over the image, never covering its centre.

| Overlay | Where | When |
|---|---|---|
| Orientation gizmo | top-right (10-Editor.md §10.3.1, unchanged) | always in Edit and Simulate |
| View badge | top-left, under the toolbar | whenever the view differs from the game's: a non-`Lit` debug view, a locked exposure (§20.8.3), or Simulate. A pill in `bg.raised` at 85% with the reason: "Normals", "Exposure locked", "Simulating". Clicking it resets that setting |
| Stats | top-left, under the view badge | when the Stats toggle is on: FPS, frame time, draw calls, triangles, in `type.small` `type.mono` |
| Selection info | bottom-left | while a gizmo drag is active: the delta being applied ("Δ 1.50, 0.00, −0.25 m", "15°", "×1.20"), so the user sees the number, not just the motion |
| Play frame | the image border | 2 px `status.playing` while playing (10-Editor.md §10.3.1) |
| Camera bookmark hint | bottom-right | for 2 s after a camera transition finishes: the view name ("Front", "Perspective") |
| Drop preview | at the drop point | during a drag from the Content Browser: a translucent ghost of the mesh or prefab at the drop point (10-Editor.md §10.3.1's raycast), so the user sees where it will land |

### 20.8.3 Exposure in the edit view

**Problem this solves.** The renderer's auto exposure ([06-Renderer.md §6.10.3](06-Renderer.md)) re-meters every time the camera moves. In the edit view that makes the scene's brightness change while the user is trying to judge lights and materials, and its fixed middle-grey target makes most scenes read as flat and grey.

**Rules**
- The edit view has an **Exposure** control (toolbar group 3) with two modes:
  - **Auto** (default): the scene's `PostProcess` exposure exactly as the game uses it, auto adaptation included. This is "what you see is what you get" (§20.1 principle 6).
  - **Locked**: the exposure is metered once (with the same metering as Auto) when the mode is chosen, when a scene opens, or when the user presses **Re-meter** in the popover, and then held while the camera moves. An **EV offset** slider (−5 to +5 EV, step 0.1, default 0) shifts it.
- While Locked, the view badge (§20.8.2) reads "Exposure locked".
- The mode, the locked value and the EV offset are per project, in `EditorSettings.json`. They never change the scene's `PostProcess` component and never reach the runtime. Play mode always uses the scene's own settings.
**NOTE (implementation):** the control is the viewport toolbar's Exposure combo and popover (`ViewportPanel::DrawExposureControl`), and the lock itself is `ViewportPanel::ApplyExposureView`, which writes the frame's extracted `RenderScene` rather than the scene's `PostProcessComponent` — so the rule below holds by construction. Locked asks the renderer for §6.10.3's `Manual` mode with the compensation zeroed and `ManualExposure` set to `-(log2(held) + EV offset)`, where `held` is the renderer's own exposure read-back of two frames ago, taken three frames after the meter is asked for. The mode and the EV offset persist as `EditorSettings.Viewport` ([10-Editor.md §10.7.1](10-Editor.md)). The view badge is still outstanding (§20.16 step 6, with the rest of the view badges). Tested by `UI: exposure locked holds`.

- **Look target.** With Auto exposure and the scene's default `PostProcess`, a scene lit by `DefaultSky` and one directional light must read as a normally exposed daylight scene: bright surfaces near white without clipping, shadows dark but not black, and colours saturated as authored. If the default renderer settings do not achieve this, it is a renderer defect to fix in 06-Renderer.md (exposure target, limits or tone mapper), not something to hide in the editor. The acceptance check of §20.15 compares the template scene against this target by screenshot.

### 20.8.4 Grid

- An infinite ground grid on y = 0, fading out with distance, lines in `text.disabled` at 30% with every 10th line at 50%; the X axis line in the X colour, the Z axis line in the Z colour.
- The grid spacing follows the translate snap value when snap is on, otherwise 1 m. It adapts by powers of 10 with camera height, so lines never get denser than 8 px on screen.

---

## 20.9 Panels

What changes in each panel of 10-Editor.md §10.3, and the UX rules it must meet. Behaviour not mentioned here is as 10-Editor.md describes.

### 20.9.1 Scene Hierarchy

- **Toolbar:** search field (§20.6.9), then a `plus` button opening the create menu.
- **The create menu creates exactly one entity per click on a menu item**, never while merely open, and selects the new entity, starts rename on it, and scrolls it into view. (This fixes the defect found on 2026-12-20: the menu's body created an entity every frame and each creation failed because the entity data had no ID.)
- New entities are created as children of the active entity when one is selected and the user chose "Create child"; otherwise at the root, after the last root.
- **Rows:** `size.row` high; icon, name, then right-aligned controls that appear on hover: the visibility (active) toggle as an `eye` / `eye-off` icon, replacing the checkbox of 10-Editor.md §10.3.3. An inactive entity shows its `eye-off` icon permanently.
- **Faulted script indicator:** during play, an entity whose script instance faulted shows a `triangle-alert` icon in `status.error` after its name, with the error in the tooltip.
- **Rename** in place: the name becomes a field with the whole name selected; Enter commits, Escape cancels, a click elsewhere commits. An empty name is rejected inline (§20.6.3).
- **Drag-and-drop:** per §20.6.7; the drag preview says "Make child of <name>", "Move above <name>", "Move below <name>" or "Move to root".
- **Keyboard:** Up/Down move the selection, Left/Right collapse/expand (and move to the parent / first child), Enter starts rename, Space toggles active, `F` frames.

### 20.9.2 Inspector

- **Header:** a large name field (`type.heading`), the active toggle (`eye`) on its left, the tag field, and an `ellipsis` menu holding Copy UUID, Select in hierarchy and Reveal prefab asset. The UUID is not shown in the header any more; it is one click away in that menu and in a tooltip on the name.
- **Component sections:** collapsible, header in `type.heading` with the component's icon, a `bg.raised` header bar, and on the right an enabled toggle (for components that can be disabled) and an `ellipsis` menu with the actions of 10-Editor.md §10.3.4.
- **Field layout:** two columns: the label column is 35% of the panel width (minimum 96 px, maximum 180 px), the widget column takes the rest. Labels are `type.label`, right-truncated with a tooltip. Drag on the label to scrub a number (the cursor of §20.5.4).
- **Vectors:** the three axis fields of 10-Editor.md §10.3.4 sit in one row with equal widths; the axis letter sits *inside* the field on its left as a coloured strip, not as a separate label.
- **Reset to default:** a field whose value differs from its default shows a small `rotate-ccw` button on hover, at the end of its row.
- **Add component:** a full-width button at the bottom, opening a searchable popup grouped by category (Rendering, Physics, Audio, Scripting, Other), each with its icon; typing filters; Enter adds the highlighted one.
- **Play mode:** the inspector shows a `status.playing` bar at its top: "Playing: changes are discarded when you stop" (10-Editor.md §10.3.4's note, made visible).
- **Asset inspector:** a header with the asset's type icon, name and path; an import-status line with its icon (`circle-check` "Imported", `refresh-cw` "Importing…", `circle-x` "Import failed" with the error and a "Reimport" button); then the settings.

### 20.9.3 Content Browser

- **Toolbar:** breadcrumb (each segment clickable, the last one `text.primary`), then the search field, then on the right an Import button, a view toggle (grid / list), and the thumbnail size slider (grid only).
- **List view** (new): one row per item with icon, name, type, size and modified date as sortable columns. The view choice is saved per project.
- **Grid items:** a `bg.raised` tile with 4 px radius, the thumbnail centred, and the name under it in up to two lines, then truncated. No type colours: the type is shown by its icon (when there is no thumbnail) and in the tooltip. Selected tiles get `accent.wash`.
- **Import status on items:** an asset that failed to import shows a `circle-x` badge in `status.error` on its tile; one still importing shows a spinner badge.
- **Drop from the OS:** while files are dragged over the browser, the grid shows a dashed `accent` outline and "Drop to import into <folder>".
- **Rename** as in the hierarchy (§20.9.1). A rename to a name that exists is rejected inline with "<name> already exists in this folder".

### 20.9.4 Console

- **Rows:** the level icon in its status colour, the time in `type.mono` `text.secondary`, the tag as a small `bg.lifted` badge, then the message in `type.mono`. Error rows get a 3 px `status.error` strip on the left.
- **Toolbar:** level toggles show their counts ("⚠ 3"), so the user sees a new warning without opening the panel.
- **Detail:** selecting a row shows its full text (and stack trace, for script errors) in a resizable pane under the list, selectable and copyable.
- **Tab badge:** when the Console tab is not visible and a new Error arrives, the tab shows a `status.error` dot until the Console is shown.

### 20.9.5 Game View

- Letterboxed in `bg.deepest`.
- The aspect combo of 10-Editor.md §10.3.2 moves into the panel toolbar, with a resolution readout ("1280 × 720").
- When the game has input focus, a 1 px `status.playing` border and a small hint at the bottom: "Shift+Esc to release the mouse".

### 20.9.6 Project Settings and Editor Preferences

- A two-pane layout: a list of groups on the left (with icons), the selected group's fields on the right, using the inspector's field layout (§20.9.2).
- A search field above the group list filters fields across all groups, showing matches with their group name.
- Editor Preferences gains an **Appearance** group: font size, UI scale (§20.11), reduce motion, and a theme preview strip showing each token's colour.

### 20.9.7 Render Stats

- Numbers right-aligned with tabular figures (§20.2.2), units in `text.secondary`.
- The frame-time graph has a 16.6 ms and a 33.3 ms reference line labelled "60 fps" and "30 fps".
- Pass times as a horizontal bar per pass, sorted by time, longest first.

### 20.9.8 Project launcher

The window shown when no project is open (10-Editor.md §10.3.11).

- **Size and place:** 760 × 480 px, centred, not dockable, not resizable below that. Everything fits inside it at every `FontSize` from 10 to 24 with no scrolling of the window itself; only the recent-projects list scrolls. (The launcher must not position content past its own bounds: the ImGui errors logged on 2026-12-20, "SetCursorPos … extend window boundaries", are a defect this chapter's tests catch, §20.13.3.)
- **Layout:** two columns.
  - **Left (60%):** the title "Basalt" in `type.title`, the engine version in `text.secondary`, then "Recent projects": one row per project with its name in `type.body`, its folder path in `type.small` `text.secondary`, and its last-opened date right-aligned. Double-click or Enter opens. A missing project is greyed with "Missing" and a `x` Remove button on hover.
  - **Right (40%):** two primary actions stacked: **New project** and **Open project…**. New project expands in place into the name field, the location field with Browse…, and a template choice (Empty, 3D Basic), then a primary **Create** button.
- **Empty state:** with no recent projects, the left column shows "No recent projects" and "Create a new project or open an existing one."
- **Errors** (the folder is not empty, the project is already open elsewhere, the file is not a Basalt project) are inline under the field that caused them, never only in the log.

### 20.9.9 Agent Activity

- The **agent indicator** in the main toolbar (§20.4.1): a `bot` icon that is `text.disabled` when no agent has made a request in the last 10 s, `accent` while one is active, with the client name in its tooltip. Clicking it opens Agent Activity.
- While an agent's request is changing the scene, the entities it changes get the attention highlight (§20.6.8) in the hierarchy, so the user sees what the agent touched.
- The status column uses the status icons (`circle-check`, `circle-x`, a spinner for pending) rather than text alone.
- JSON in the detail pane is pretty-printed in `type.mono` with a copy button.

---

## 20.10 Play mode

- **Entering play:** the main toolbar's Play button turns into Stop (`square`, `status.playing`); the status bar's play field turns `status.playing`; the viewport gets its play frame (§20.8.2); the inspector shows its play bar (§20.9.2).
- **The editor stays usable:** panels, selection and the inspector work during play, as 10-Editor.md §10.5 allows.
- **Pause:** the Pause button shows its on state; Step becomes enabled; the status bar reads "Paused".
- **Script errors during play** produce a toast (§20.7.1) and the hierarchy indicator (§20.9.1), and play continues (09-Scripting.md §9.3.7).
- **Stopping** restores the edit scene and the selection, and removes every play-mode indicator in the same frame.
- **Starting play while imports run** shows the modal of 10-Editor.md §10.6.4 with the list of pending imports and a Cancel button that aborts the play start.

---

## 20.11 Accessibility and scaling

- **UI scale:** `EditorSettings.UiScale`, 75%–200% in steps of 25%, default 100%, applied on top of the OS content scale. It scales the font base and every token of §20.2.3 together. (`FontSize` remains for users who want larger text without larger controls.)
- **High-DPI:** text and icons are rendered at the framebuffer scale (10-Editor.md §10.1.5), so they are sharp on Retina and 4K displays.
- **Colour independence:** no information is carried by colour alone (§20.2.1).
- **Contrast:** §20.2.1's ratios are a requirement; the test of §20.13.4 checks them.
- **Keyboard:** every control can be reached with Tab / Shift+Tab inside a panel and Ctrl+Tab between panels, and the focus ring is always visible on the focused control. Every modal can be completed without a mouse.
- **Reduce motion:** `EditorSettings.ReduceMotion` (default false) makes every animation of §20.2.5 instant, including camera transitions.
- **Clickable size:** no clickable target is smaller than 20 × 20 px at 100% scale, even when its icon is 16 px.

New `EditorSettings` fields (10-Editor.md §10.7.1): `UiScale` (int percent, 100, 75–200), `ReduceMotion` (bool, false), `Viewport.ExposureMode` (`Auto`/`Locked`, `Auto`), `Viewport.ExposureEvOffset` (float, 0, −5–5), `ContentBrowser.View` (`Grid`/`List`, `Grid`).

---

## 20.12 Performance budget for the UI

- The editor's own UI (everything except rendering the scene) costs at most **2 ms of CPU per frame** with the default layout and a scene of 1,000 entities.
- Lists longer than one screen are clipped (only visible rows are built), as the Console already is (10-Editor.md §10.3, Console notes). This applies to the hierarchy, the Content Browser grid and list, Agent Activity and every picker popup.
- Nothing in a panel's draw blocks on disk, network or the GPU. Thumbnails, file listings and asset metadata are fetched asynchronously and drawn as placeholders until ready (§20.7.3).
- Typing in a search field filters within the same frame for up to 10,000 items.

---

## 20.13 How the UI is tested

The UI is part of the product and is tested like the rest of it ([13-Testing.md](13-Testing.md)). These rules make that possible, for the test suite and for an agent checking its own work.

### 20.13.1 Whole-window screenshots

- New RPC command **`editor.screenshot`**: captures the editor's final frame **including every panel, menu, popup and toast**, as a PNG. Parameters: `Path` (as `viewport.screenshot`), optional `Panel` (a panel name: crop to that panel's window), optional `Size` (render the editor at that window size first, for reproducible images). It works in windowed mode and in a headless editor with an offscreen window of the requested size.
- `basaltctl screenshot --editor` and the MCP tool of the same name call it.
- An agent changing the UI must look at an `editor.screenshot` of the result before reporting the change done.

### 20.13.2 Driving the UI in tests

- Tests can **simulate input** to the editor UI: move the mouse to a point or to a named item, click, double-click, right-click, drag from one item to another, type text and press keys, then advance frames. This goes through ImGui's input queue (the same path real input takes), not by calling panel functions directly.
- **Every interactive item has a stable ID path** ("Hierarchy/Toolbar/Create", "Hierarchy/Row/<entity name>", "Inspector/Transform/Position/X") that tests and agents use to find it. The ID path is the item's ImGui ID path; panels must not use anonymous IDs (`"##"` with a counter or a pointer) for items a user can interact with.
- **Implementation choice** (record it in 19-DecisionsAndRationale.md): either Dear ImGui Test Engine, which provides exactly this but is not MIT-licensed (check its licence terms against the project before adopting), or an in-house input layer of the same shape. Either way, the test names and ID paths of this section do not change.

### 20.13.3 ImGui errors fail tests

ImGui's error recovery messages (the `[imgui-error]` log lines, such as a window extending its own bounds or a missing `End()`) are routed into the editor log as `Error` under the tag `ImGui`. The test environment's "unexpected error" check ([13-Testing.md](13-Testing.md)) therefore fails any test whose frames produce one. In a debug build they also assert.

### 20.13.4 Required UI tests

Each row is one doctest case in the `Editor` suite. Names are normative.

| Test | Given / when / then |
|---|---|
| `UI: hierarchy create menu creates one entity` | given an open scene, when the test clicks Hierarchy/Toolbar/Create and then the menu item "Create empty", then exactly one entity exists, it is selected, and it is in rename mode; and opening the menu and closing it without choosing creates none |
| `UI: launcher fits its window` | given no open project, at `FontSize` 10, 15 and 24, when the launcher draws for 3 frames, then no ImGui error is logged and every item's rect lies inside the launcher window |
| `UI: every panel draws without ImGui errors` | given the FeatureTest project, when every panel is opened and 10 frames are drawn in Edit, then 10 in Playing, then no ImGui error is logged |
| `UI: empty states` | given an empty scene, an empty folder and nothing selected, when the panels draw, then each shows the empty-state title of §20.6.5 |
| `UI: delete entity offers undo` | when the test selects an entity and presses Delete, then the entity is gone and a toast with an "Undo" action exists; when the test clicks it, the entity is back |
| `UI: rename rejects an empty name` | when the test renames an entity to "", then the name is unchanged and the field shows the inline error |
| `UI: drag reparents with preview` | when the test drags hierarchy row A onto row B, then the drag preview reads "Make child of B" before the drop, and A is B's child after it |
| `UI: tooltips name shortcuts` | for every toolbar button, when the test hovers it for 600 ms, then a tooltip exists and contains the shortcut of 10-Editor.md §10.3.12 when the action has one |
| `UI: exposure locked holds` | given Locked exposure, when the camera turns from the sky to the ground, then the exposure read-back is unchanged; given Auto, it changes |
| `UI: text contrast` | for every text colour token on `bg.surface` and `bg.raised`, the contrast ratio meets §20.2.1 |
| `UI: golden editor` | given the FeatureTest project at 1600 × 900 with the default layout, when the editor draws, then `editor.screenshot` matches the golden image `Editor_Default.png` |
| `UI: golden launcher` | given no project and 3 fake recent projects, then the launcher matches `Editor_Launcher.png` |

Goldens follow 13-Testing.md's rules (generated only in the CI image, shown before and after in the PR).

---

## 20.14 Changes to 10-Editor.md

Apply these in the same change that implements the corresponding part of this chapter.

| 10-Editor.md | Change |
|---|---|
| §10.1.5 Editor icons | replaced by §20.3 (Lucide icon font). `Editor/Resources/Icons/*.png`, `Tools/generate_editor_icons.py` and the icon atlas are removed once every caller uses the font |
| §10.1.5 Theme | extended by §20.2; the four greys and the accent keep their values |
| §10.1.5 `ButtonState` | replaced by the toggle states of §20.5.2 |
| §10.3 Default dock layout | Render Stats docks as a tab beside Inspector (§20.4.2) |
| §10.3 Status bar | replaced by §20.4.3 |
| §10.3 Main menu bar | unchanged; a main toolbar is added under it (§20.4.1) |
| §10.3.1 Viewport toolbar | Play/Pause/Step move to the main toolbar; snap values move into a popover; Exposure is added (§20.8) |
| §10.3.3 Scene Hierarchy | active checkbox → visibility icon; create menu creates only on item click (§20.9.1) |
| §10.3.4 Inspector | header, field layout and play bar of §20.9.2 |
| §10.3.5 Content Browser | list view, import badges and OS-drop overlay (§20.9.3) |
| §10.3.6 Console | detail pane, counts on level toggles, tab badge (§20.9.4) |
| §10.3.9 Agent Activity | the `...` pending workaround is removed (the font has `…`); toolbar indicator (§20.9.9) |
| §10.3.11 Project launcher | replaced by §20.9.8 |
| §10.3.12 Keyboard shortcuts | add `Ctrl+F` (focus the focused panel's search, §20.6.9); in the hierarchy: Up/Down, Left/Right, Enter (rename) and Space (toggle active) (§20.9.1); gizmo `Q` is named "Select" |
| §10.7.1 `EditorSettings` | new fields of §20.11 |
| 11-AgentControl.md | new command `editor.screenshot` (§20.13.1), registered with its schema like every RPC command |
| 13-Testing.md §13.3 | the tests of §20.13.4 |

---

## 20.15 Acceptance

The chapter is implemented when:

1. Every test of §20.13.4 passes on all CI platforms.
2. An `editor.screenshot` of the FeatureTest project shows: the main toolbar, the default layout, Lucide icons everywhere in the chrome, no element using a literal colour outside the tokens, and the empty states where applicable.
3. A person can do each of the following without a mouse: create an entity, rename it, add a component, set a field, save the scene, and enter and leave play mode.
4. The template scene in the edit viewport, with Auto exposure, meets the look target of §20.8.3, judged by the project owner from an `editor.screenshot` and recorded in the PR.
5. `grep` for the ImGui error-recovery messages in a full test run's logs finds none.

---

## 20.16 Order of work

Suggested order, each step shippable on its own:

1. **Testability first:** §20.13.3 (ImGui errors fail tests), §20.13.1 (`editor.screenshot`) and §20.13.2 (input simulation and ID paths). Fix whatever ImGui errors this exposes (the launcher, at least).
2. **Defects:** the hierarchy create menu (§20.9.1) and the launcher bounds (§20.9.8), each with its test.
3. **Tokens and icons:** §20.2 and §20.3, applied to every panel. No behaviour changes; the golden images of §20.13.4 are created at the end of this step.
4. **Feedback:** toasts, modals wording, empty states, tooltips (§20.6, §20.7).
5. **Layout:** main toolbar, status bar, viewport toolbar and overlays (§20.4, §20.8.1, §20.8.2).
6. **Exposure in the edit view** (§20.8.3), together with any renderer fix the look target requires.
7. **Panel refinements** (§20.9), one panel per change.
8. **Accessibility and scaling** (§20.11) and the performance budget check (§20.12).
