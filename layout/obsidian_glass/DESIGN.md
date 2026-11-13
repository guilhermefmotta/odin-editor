---
name: Obsidian Glass
colors:
  surface: '#121319'
  surface-dim: '#121319'
  surface-bright: '#383940'
  surface-container-lowest: '#0d0e14'
  surface-container-low: '#1a1b22'
  surface-container: '#1e1f26'
  surface-container-high: '#292930'
  surface-container-highest: '#34343b'
  on-surface: '#e3e1eb'
  on-surface-variant: '#bdc8d1'
  inverse-surface: '#e3e1eb'
  inverse-on-surface: '#2f3037'
  outline: '#87929a'
  outline-variant: '#3e484f'
  surface-tint: '#7bd0ff'
  primary: '#8ed5ff'
  on-primary: '#00354a'
  primary-container: '#38bdf8'
  on-primary-container: '#004965'
  inverse-primary: '#00668a'
  secondary: '#bdc2ff'
  on-secondary: '#131e8c'
  secondary-container: '#2f3aa3'
  on-secondary-container: '#a8afff'
  tertiary: '#4ee6aa'
  on-tertiary: '#003825'
  tertiary-container: '#22c990'
  on-tertiary-container: '#004e35'
  error: '#ffb4ab'
  on-error: '#690005'
  error-container: '#93000a'
  on-error-container: '#ffdad6'
  primary-fixed: '#c4e7ff'
  primary-fixed-dim: '#7bd0ff'
  on-primary-fixed: '#001e2c'
  on-primary-fixed-variant: '#004c69'
  secondary-fixed: '#e0e0ff'
  secondary-fixed-dim: '#bdc2ff'
  on-secondary-fixed: '#000767'
  on-secondary-fixed-variant: '#2f3aa3'
  tertiary-fixed: '#68fcbf'
  tertiary-fixed-dim: '#45dfa4'
  on-tertiary-fixed: '#002114'
  on-tertiary-fixed-variant: '#005137'
  background: '#121319'
  on-background: '#e3e1eb'
  surface-variant: '#34343b'
typography:
  headline-lg:
    fontFamily: Inter
    fontSize: 32px
    fontWeight: '600'
    lineHeight: 40px
    letterSpacing: -0.025em
  headline-md:
    fontFamily: Inter
    fontSize: 24px
    fontWeight: '600'
    lineHeight: 32px
    letterSpacing: -0.02em
  headline-sm:
    fontFamily: Inter
    fontSize: 18px
    fontWeight: '500'
    lineHeight: 24px
    letterSpacing: -0.015em
  title-md:
    fontFamily: Inter
    fontSize: 15px
    fontWeight: '500'
    lineHeight: 20px
    letterSpacing: -0.01em
  body-lg:
    fontFamily: Inter
    fontSize: 14px
    fontWeight: '400'
    lineHeight: 22px
    letterSpacing: -0.005em
  body-md:
    fontFamily: Inter
    fontSize: 13px
    fontWeight: '400'
    lineHeight: 18px
  body-sm:
    fontFamily: Inter
    fontSize: 11px
    fontWeight: '400'
    lineHeight: 16px
  code-lg:
    fontFamily: JetBrains Mono
    fontSize: 14px
    fontWeight: '400'
    lineHeight: 22px
    letterSpacing: -0.01em
  code-md:
    fontFamily: JetBrains Mono
    fontSize: 12.5px
    fontWeight: '400'
    lineHeight: 18px
  code-sm:
    fontFamily: JetBrains Mono
    fontSize: 11px
    fontWeight: '400'
    lineHeight: 16px
  label-md:
    fontFamily: JetBrains Mono
    fontSize: 11px
    fontWeight: '500'
    lineHeight: 14px
    letterSpacing: 0.02em
  label-sm:
    fontFamily: JetBrains Mono
    fontSize: 10px
    fontWeight: '500'
    lineHeight: 12px
    letterSpacing: 0.04em
rounded:
  sm: 0.125rem
  DEFAULT: 0.25rem
  md: 0.375rem
  lg: 0.5rem
  xl: 0.75rem
  full: 9999px
spacing:
  gutter: 0.75rem
  gutter-dense: 0.5rem
  margin: 1rem
  space-xs: 0.25rem
  space-sm: 0.5rem
  space-md: 0.75rem
  space-lg: 1rem
  space-xl: 1.5rem
---

## Brand & Style

This design system defines a high-precision, atmospheric workspace crafted for native low-level programming and game engineering. The visual language blends the architectural clarity of macOS Sonoma, the keyboard-first efficiency of Zed, and the focused typographic cadence of Linear. 

The aesthetic is grounded in dark frosted glassmorphism: layered obsidian plates floating over an ambient, deep-space field. Translucency communicates spatial priority rather than novelty, allowing visual depth to separate the active code editor, visual frame inspector, profiler feeds, and docking panels without heavy dividers or opaque blocks. The emotional signature is calm, razor-sharp, and unencumbered—instilling confidence during intense compilation and rendering loops.

## Colors

The palette operates in a hyper-tuned dark canvas optimized for prolonged low-light focus:
- **Base Canvas (`neutral`)**: Atmospheric void `#090a10` drifting subtly into `#0f111a`. Surfaces should never use flat grey; all deep neutrals carry faint indigo-slate undertones.
- **Electric Cyan (`primary`)**: `#38bdf8`, reserved for the active execution cursor, breakpoint indicator, focal selections, and high-priority terminal signals.
- **Soft Violet (`secondary`)**: `#818cf8`, orchestrating structural IDE controls, Odin package hierarchies, and active tabs.
- **Glowing Emerald (`tertiary`)**: `#34d399`, designating running frame rates (Raylib loop cycles), successful compilation statuses, and real-time profiler stability.

Layering is achieved through alpha channels over obsidian backing rather than distinct color swatches:
- Surface Substrate: `rgba(15, 17, 26, 0.65)` with backdrop blur.
- Surface Elevated: `rgba(25, 28, 44, 0.55)`.
- Interactive Surface Hover: `rgba(255, 255, 255, 0.04)`.
- Border Strokes: `rgba(255, 255, 255, 0.08)` resting, transitioning to `rgba(56, 189, 248, 0.35)` when focused.

## Typography

Typography relies on a clean dual-engine hierarchy:
1. **Inter** powers UI navigation, panel headers, settings modals, and contextual menus. Its tight tracking and refined letterforms retain crisp legibility against dark translucent grounds.
2. **JetBrains Mono** governs the core code editor, AST inspect trees, memory addresses, terminal outputs, and system metrics (e.g., frame ms, VRAM buffers).

All monospaced labels use tabular digits by default to eliminate jitter across profiling and timeline monitors. Code tokens avoid extreme bold weights, using color luminance instead to prioritize syntactic comprehension.

## Layout & Spacing

The workspace implements an adaptive multi-pane docking grid. Panel splitters rely on compact gutters (`gutter-dense` at 8px) to maximize code canvas and Raylib viewport real estate while maintaining distinct separation.

- **Desktop (Primary Target)**: Multi-column tiling (Left: Project & Symbol Tree; Center: Multi-buffer Editor + Raylib Canvas; Right: Memory/Inspector Dock; Bottom: Collapsible Shell/Profiler). Margins are fixed at `1rem` around the outer window frame to expose a subtle ambient rim.
- **Compact / Laptop Screens**: The inspector collapses into a sliding glass drawer, while the bottom profiler defaults to a single status bar metric cluster.
- **Internal Spacing**: Component padding operates strictly on a base-4 scale (`space-xs` through `space-xl`), ensuring compact density suitable for complex data-dense developer tools.

## Elevation & Depth

Visual hierarchy uses frosted glassmorphism rather than heavy drop shadows:
- **Base Substrate (L0)**: `#090a10` to `#0f111a` linear gradient. Non-interactive backdrop.
- **Tiled Work Panels (L1)**: `rgba(15, 17, 26, 0.65)` with `backdrop-filter: blur(20px)` and a continuous hairline stroke of `1px solid rgba(255, 255, 255, 0.07)`.
- **Floating Modals & Command Palettes (L2)**: `rgba(20, 24, 38, 0.8)` with `backdrop-filter: blur(32px)`, an outer perimeter border of `rgba(255, 255, 255, 0.12)`, and a multi-stage ambient shadow: `0 8px 32px -4px rgba(0, 0, 0, 0.6), 0 0 1px 1px rgba(255, 255, 255, 0.05)`.
- **Hover & Active Highlights**: Panels illuminate their outer borders with subtle cyan or violet field gradients (`rgba(56, 189, 248, 0.25)` to `transparent`) instead of lifting vertically.

## Shapes

The shape system leverages subtle, deliberate rounding (`roundedness: 1`). Controls, buttons, input fields, and tab caps utilize `4px` (`0.25rem`) radii to preserve an architectural, IDE-grade discipline. 

Floating overlays, command bars, and popover panels use `rounded-lg` (`8px`) to distinguish contextual utilities from docked workbench panes. Pill shapes are strictly avoided except for micro status-pill indicators.

## Components

### Buttons
- **Primary**: Translucent electric cyan gradient fill (`rgba(56, 189, 248, 0.15)` resting to `rgba(56, 189, 248, 0.25)` on hover), border `1px solid rgba(56, 189, 248, 0.4)`, text `#38bdf8`, with an ambient micro-glow `0 0 12px rgba(56, 189, 248, 0.2)`.
- **Secondary / Ghost**: Background `rgba(255, 255, 255, 0.03)`, border `1px solid rgba(255, 255, 255, 0.08)`, text `#94a3b8`. On hover, background shifts to `rgba(255, 255, 255, 0.07)` with text `#f8fafc`.

### Editor Tabs & Breadcrumbs
- Tabs act as integrated extensions of the active editor frame. The active tab features a top border accent in `#818cf8`, a translucent fill `rgba(255, 255, 255, 0.05)`, and a bright crisp title in `body-md`. Inactive tabs remain borderless with muted text.

### Chips & Glowing Status Badges
- Built using `label-sm` in JetBrains Mono.
- **Engine Status (Online/Running)**: Emerald aura `rgba(52, 211, 153, 0.15)` fill, `1px solid rgba(52, 211, 153, 0.3)` border, and a glowing green dot (`box-shadow: 0 0 6px #34d399`).
- **Memory / Build Tags**: Violet aura `rgba(129, 140, 248, 0.12)`, border `rgba(129, 140, 248, 0.25)`.

### Inputs & Terminal Shell
- Background `rgba(9, 10, 16, 0.75)`, inset with `1px solid rgba(255, 255, 255, 0.08)`.
- Focus state brings a clean electric cyan ring (`box-shadow: 0 0 0 1px #38bdf8`) with zero offset, paired with an inner backdrop blur.

### Command Palette (Fuzzy Finder)
- Floats centered with `blur(32px)`, `rgba(15, 17, 26, 0.85)` surface, framed by a delicate rim `1px solid rgba(255, 255, 255, 0.14)`. Selected list items receive a continuous gradient background from `rgba(56, 189, 248, 0.1)` to `rgba(129, 140, 248, 0.05)`.