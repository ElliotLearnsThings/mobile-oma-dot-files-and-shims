# file explorer for owl widgets

OWL has no imports, so reuse is a copy: the backend is shared, and the explorer block is pasted in.

1. **Backend**: `owl-fs.py` next to this file (standard-library Python): `ls <dir> [exts]`, `roots`,
   `pick [dir] --out <file>` (Android's picker, in the background).
2. **Block**: in `~/.config/omalauncher/widgets/inkpad.owl`, copy everything between
   `reusable file explorer` and `end of file explorer` into your widget, face or app, and add
   `requires { pacman: ["python"] }`.
3. **Use it**:

```owl
  // show it
  Text { text: "open…"; onTap: { fxExts = "pdf"; fxOpen = true } }
  // react to a pick (a tapped file, or one chosen with "phone…")
  on fxPick { if value != null { opened = value.p; fxOpen = false } }
  // somewhere that covers the view, often the last child of a root Box
  if fxOpen { FileExplorer { title: "open a pdf"; weight: 1 } }
```

States: `fxOpen` (shown), `fxDir` (folder, persisted), `fxExts` (`"pdf,ink.json"`, `""` for every file),
`fxPick` (`{p}`, set on each pick). It follows the theme and home's tile glass (`tileOpacity`, `tileFrost`,
`borderWidth`, `corners`).

Gotcha: inside a Row, wrap a tappable Text in a Box only if the Box has a `width`. Otherwise the Box takes
the whole row. Put `onTap` on the Text itself.
