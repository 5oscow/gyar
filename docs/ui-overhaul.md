# UI overhaul: design direction

Goals: easier to find your way around, easier on the eyes over long sessions, and a lot more to
customise. Aimlabs and Skaar are inspiration only. Nothing here copies their art, branding or
code.

## Principles

1. **One way to get anywhere.** A top bar holds every main page. The command palette
   (Cmd/Ctrl+K) jumps to any scenario, playlist, page or action. The player bar at the bottom
   always shows what Play will start.
2. **Calm surfaces, one accent.** Warm-neutral charcoal, low-contrast hairlines and no pure
   white text. A single accent colour (teal by default, user-selectable) marks what you can act
   on. Amber is kept for personal bests and highlights.
3. **Show, don't list.** Scenarios appear with live or rendered thumbnails. Previews run the
   real scenario code.
4. **Editorial type** (from Skaar). Large light numbers, small uppercase captions with tracked
   spacing, and plenty of space between sections.
5. **Everything is themable.** Interface colours, density, roundness, text size and the
   backdrop pattern can all be changed, along with HUD layout, crosshairs and room themes.

## Tokens

| Token | Default | Notes |
|---|---|---|
| bg | #0F1113 | app background, with a faint dot grid |
| chrome | #121417 | top bar and player bar |
| surface | #171A1D | cards |
| surface-high | #1E2226 | popups, hovered cards |
| hairline | white at 7% | borders and separators |
| text / muted / faint | #E6E8EA / #9AA1A8 / #6B7279 | |
| accent | #3CCFBF | buttons, selection, charts; user-selectable |
| on-accent | #06201D | text on accent-filled buttons |
| highlight | #F2B45A | personal bests and stars |

The background tone presets are Charcoal (default), Midnight, Graphite, OLED and Warm. All
tokens come from `InterfaceSettings` at runtime (`ui::ApplyInterfaceSettings`).

## Shell

- **Top bar:** logo, then the tabs Home, Scenarios, Playlists, Guides, Benchmarks, Insights and
  Create. On the right: a search button that opens the palette, a Customize menu (Crosshairs,
  Themes, Interface, HUD), a Tools menu (Reaction test, Play time, Bundles, Last results),
  Settings and Power.
- **Player bar (bottom):** a thumbnail of the current scenario, its name and playlist progress,
  your best score and runs, Variation, Resume (Esc) and a large Play button.

## Pages

- **Home:** a bento dashboard.
  - A hero card for the current scenario with a live preview.
  - A card to continue the playlist in progress.
  - Benchmark rank, this week's stats with a sparkline, and quick tiles.
  - Rows of recent and starred scenarios.
- **Scenarios:** a grid of cards with thumbnails (rendered once and cached) next to the list.
  Hovering a card plays it live. The detail panel shows the live preview.
- **Create:**
  - A gallery of templates (Static click, Gridshot, Tracking strafe, Reactive, Switching,
    Flick, Pasu-style and others), each with a live preview.
  - Picking a template asks for a name and opens the editor.
  - Also lists "My scenarios", with options to edit, duplicate and delete.
  - The editor shows a live preview of the scenario as you edit it.
- **Results:** three columns.
  - Score and rank.
  - History and insights.
  - What to play next.
- **In game:**
  - A quiet HUD: the timer at top centre, with score and accuracy under it. Which items show,
    their scale and opacity are user settings.
  - The click-to-start card shows the name, tags, your best, a target and key hints.

## Customisation

- **Interface:** accent (presets or any colour), background tone, backdrop pattern (dots, grid
  or none), corner rounding, density, text size, and reduced motion.
- **Crosshairs:**
  - A preset gallery.
  - Layers can be rotated (X shapes), set to T-style or given circle segments.
  - Import codes from Valorant and CS2, plus a portable FpsAimForge code.
  - A hit marker and a change of crosshair colour when on a target.
- **Themes:** a preset gallery, plus target hit flash and target outline/glow.
- **HUD:** pick which items show (timer, score, accuracy, kills, fps), their position and their
  scale.
