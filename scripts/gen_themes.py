#!/usr/bin/env python3
"""Generates ui/themes/*.xml from one structure and a palette per theme.

Every theme of the editor shares the same shapes (the macOS-style design of
design/cupertino: hairline borders, 6 px controls, 10-12 px cards and sheets,
pill chips, a filled primary button) and differs only by its colors. Edit the
palettes or the structure here, then run:

    python3 scripts/gen_themes.py

VS Code color themes (the bundled ones: scripts/vscode_themes.json, their licenses in
third_party/themes/LICENSES.md) are converted by the editor's own converter (src/core/vscode_theme,
built as tests' odin-theme-convert: cmake --build <tests build> --target odin_theme_convert) and
rendered here with the same structure as every other theme:

    python3 scripts/gen_themes.py --fetch-bundled          # download BUNDLED, check licenses, convert
    python3 scripts/gen_themes.py --import-vscode x.vsix --label "Theme Label" [--title T] [--license MIT] ...
    python3 scripts/gen_themes.py --import-vscode theme.json --title T --author A --license MIT --source URL

Rendering needs no converter: scripts/vscode_themes.json keeps the converted palettes.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "ui" / "themes"
VSCODE_JSON = ROOT / "scripts" / "vscode_themes.json"
LICENSES_MD = ROOT / "third_party" / "themes" / "LICENSES.md"


def a(color, alpha):
    """#RRGGBB + an alpha 0..1 -> #RRGGBBAA"""
    return f"{color[:7]}{round(alpha * 255):02X}"


THEMES = [
    dict(
        file="cupertino_light.xml", name="CupertinoLight", title="Cupertino Light",
        about="macOS light (design/cupertino_native_studio): cool gray shell, white canvas, system blue, AI purple.",
        dark=False, wallpaper="#F5F5F7,#F5F5F7,#F5F5F7",
        window="#F5F5F7", sidebar="#FBFBFD", canvas="#FFFFFF", elevated="#FFFFFF", strip="#EBEBF0",
        input="#FFFFFF", code_bg="#F5F5F7",
        text="#1D1D1F", muted="#58585C", dim="#6C6C71", placeholder="#707075", disabled="#B0B0B5",
        accent="#007AFF", accent_hover="#1A88FF", accent_press="#0062CC", on_accent="#FFFFFF",
        secondary="#AF52DE", green="#248A3D", amber="#C76A00", red="#D70015", cyan="#007AFF", amber_tint="#FF9500",
        hair="#E5E5EA", hair_strong="#D1D1D6", hover="#E8E8ED", row_hover="#ECECEF",
        row_selected="#E5F0FF", selection="#B3D7FF", shadow="#00000024", scroll="#0000002E",
        syntax=dict(Keyword="#AD3DA4", Type="#703DAA", Function="#326D74", Method="#326D74", Property="#3E8087",
                    Variable="#1D1D1F", Parameter="#5D6C79", Constant="#272AD8", Namespace="#3F6E74", Macro="#78492A",
                    String="#C41A16", Number="#1C00CF", Comment="#5D6C79", Punctuation="#1D1D1F", Directive="#78492A",
                    Tag="#AD3DA4", Attribute="#947100", Heading="#0B4F79", Strong="#1D1D1F", Emphasis="#5D6C79",
                    Link="#0E0EFF"),
    ),
    dict(
        file="midnight_cupertino.xml", name="MidnightCupertino", title="Midnight Cupertino",
        about="macOS dark (design/midnight_cupertino_engine): graphite surfaces, hairlines, system blue, agent violet.",
        dark=True, wallpaper="#16161A,#16161A,#16161A",
        window="#16161A", sidebar="#1B1B20", canvas="#1E1E24", elevated="#26262D", strip="#16161A",
        input="#16161ABF", code_bg="#16161A",
        text="#E4E1E7", muted="#AEAEB2", dim="#98989D", placeholder="#8A8A8F", disabled="#5A5A5E",
        accent="#0A84FF", accent_hover="#409CFF", accent_press="#0071E3", on_accent="#FFFFFF",
        secondary="#BF5AF2", green="#30D158", amber="#FFD60A", red="#FF453A", cyan="#64D2FF",
        hair="#FFFFFF14", hair_strong="#FFFFFF24", hover="#FFFFFF14", row_hover="#FFFFFF0D",
        row_selected="#0A84FF29", selection="#0A84FF40", shadow="#000000BF", scroll="#FFFFFF2E",
        syntax=dict(Keyword="#FF7AB2", Type="#DABAFF", Function="#67B7A4", Method="#67B7A4", Property="#4EB0CC",
                    Variable="#E4E1E7", Parameter="#B4C0CC", Constant="#D9C97C", Namespace="#6BDFFF", Macro="#FFA14F",
                    String="#FF8170", Number="#D9C97C", Comment="#7F8C98", Punctuation="#C7C7CC", Directive="#FFA14F",
                    Tag="#FF7AB2", Attribute="#D9C97C", Heading="#6BDFFF", Strong="#F5F5F7", Emphasis="#B4C0CC",
                    Link="#6699FF"),
    ),
    dict(
        file="obsidian_glass.xml", name="ObsidianGlass", title="Obsidian Glass",
        about="Obsidian Glass (layout/obsidian_glass): deep indigo-slate, cyan focus, violet structure, emerald status.",
        dark=True, wallpaper="#090A10,#0F111A,#0B1620",
        window="#0B0C12", sidebar="#0D0E14", canvas="#11131C", elevated="#161A28", strip="#0B0C12",
        input="#090A10C0", code_bg="#0B0C12",
        text="#E3E1EB", muted="#87929A", dim="#6B7280", placeholder="#5B6270", disabled="#3E434E",
        accent="#38BDF8", accent_hover="#7DD3FC", accent_press="#0EA5E9", on_accent="#00354A",
        secondary="#A5B4FC", green="#34D399", amber="#FBBF24", red="#F87171", cyan="#38BDF8",
        hair="#FFFFFF14", hair_strong="#FFFFFF24", hover="#FFFFFF12", row_hover="#FFFFFF0A",
        row_selected="#38BDF81F", selection="#38BDF833", shadow="#000000B3", scroll="#FFFFFF1F",
        syntax=dict(Keyword="#C4B5FD", Type="#A5B4FC", Function="#7DD3FC", Method="#93DCFD", Property="#BAE6FD",
                    Variable="#E3E1EB", Parameter="#FDBA74", Constant="#F9A8D4", Namespace="#94A3B8", Macro="#F0ABFC",
                    String="#86EFAC", Number="#FCD34D", Comment="#64748B", Punctuation="#94A3B8", Directive="#F0ABFC",
                    Tag="#F9A8D4", Attribute="#FDBA74", Heading="#7DD3FC", Strong="#E3E1EB", Emphasis="#BDC8D1",
                    Link="#38BDF8"),
    ),
    dict(
        file="dracula.xml", name="Dracula", title="Dracula",
        about="Dracula (draculatheme.com palette): purple accent, pink keywords, green functions, yellow strings.",
        dark=True, wallpaper="#1E1F29,#282A36,#21222C",
        window="#1E1F29", sidebar="#21222C", canvas="#282A36", elevated="#343746", strip="#1E1F29",
        input="#21222CC0", code_bg="#21222C",
        text="#F8F8F2", muted="#A4AECB", dim="#7D88B0", placeholder="#6272A4", disabled="#4D5675",
        accent="#BD93F9", accent_hover="#D6BCFA", accent_press="#A27CF0", on_accent="#1E1F29",
        secondary="#FF79C6", green="#50FA7B", amber="#FFB86C", red="#FF5555", cyan="#8BE9FD",
        hair="#FFFFFF14", hair_strong="#FFFFFF24", hover="#FFFFFF12", row_hover="#FFFFFF0A",
        row_selected="#BD93F926", selection="#44475A99", shadow="#000000B3", scroll="#FFFFFF1F",
        syntax=dict(Keyword="#FF79C6", Type="#8BE9FD", Function="#50FA7B", Method="#50FA7B", Property="#F8F8F2",
                    Variable="#F8F8F2", Parameter="#FFB86C", Constant="#BD93F9", Namespace="#8BE9FD", Macro="#FF79C6",
                    String="#F1FA8C", Number="#BD93F9", Comment="#6272A4", Punctuation="#F8F8F2", Directive="#FF79C6",
                    Tag="#FF79C6", Attribute="#50FA7B", Heading="#BD93F9", Strong="#FFB86C", Emphasis="#F1FA8C",
                    Link="#8BE9FD"),
    ),
    dict(
        file="gruvbox_dark.xml", name="GruvboxDark", title="Gruvbox Dark",
        about="Gruvbox Dark (medium contrast, morhetz/gruvbox palette): warm retro tones, yellow accent.",
        dark=True, wallpaper="#1D2021,#282828,#32302F",
        window="#1D2021", sidebar="#252423", canvas="#282828", elevated="#3C3836", strip="#1D2021",
        input="#1D2021C0", code_bg="#1D2021",
        text="#EBDBB2", muted="#BDAE93", dim="#A89984", placeholder="#928374", disabled="#665C54",
        accent="#FABD2F", accent_hover="#FCD575", accent_press="#D79921", on_accent="#282828",
        secondary="#D3869B", green="#B8BB26", amber="#FE8019", red="#FB4934", cyan="#83A598",
        hair="#FFFFFF14", hair_strong="#FFFFFF24", hover="#FFFFFF12", row_hover="#FFFFFF0A",
        row_selected="#FABD2F24", selection="#504945B3", shadow="#000000B3", scroll="#FFFFFF1F",
        syntax=dict(Keyword="#FB4934", Type="#FABD2F", Function="#B8BB26", Method="#B8BB26", Property="#83A598",
                    Variable="#EBDBB2", Parameter="#83A598", Constant="#D3869B", Namespace="#8EC07C", Macro="#8EC07C",
                    String="#B8BB26", Number="#D3869B", Comment="#928374", Punctuation="#A89984", Directive="#8EC07C",
                    Tag="#FB4934", Attribute="#FABD2F", Heading="#FABD2F", Strong="#FE8019", Emphasis="#D3869B",
                    Link="#83A598"),
    ),
    dict(
        file="handmade_hero.xml", name="HandmadeHero", title="Handmade Hero",
        about="Handmade Hero (4coder theme-handmade-hero): tan text on near black, olive strings, gold keywords.",
        dark=True, wallpaper="#0C0C0C,#161616,#121212",
        window="#0C0C0C", sidebar="#121212", canvas="#161616", elevated="#232323", strip="#0C0C0C",
        input="#0C0C0CC0", code_bg="#0C0C0C",
        text="#CDAA7D", muted="#A08563", dim="#8A7A66", placeholder="#7D7D7D", disabled="#5B4D3C",
        accent="#CDAA7D", accent_hover="#DAB98F", accent_press="#A08563", on_accent="#161616",
        secondary="#DAB98F", green="#6B8E23", amber="#CD950C", red="#FF4040", cyan="#87CEEB",
        hair="#FFFFFF14", hair_strong="#FFFFFF24", hover="#FFFFFF12", row_hover="#FFFFFF0A",
        row_selected="#CDAA7D24", selection="#703419CC", shadow="#000000B3", scroll="#FFFFFF1F",
        syntax=dict(Keyword="#CD950C", Type="#CD950C", Function="#A08563", Method="#A08563", Property="#A08563",
                    Variable="#A08563", Parameter="#A08563", Constant="#6B8E23", Namespace="#A08563", Macro="#DAB98F",
                    String="#6B8E23", Number="#6B8E23", Comment="#7D7D7D", Punctuation="#A08563", Directive="#DAB98F",
                    Tag="#CD950C", Attribute="#DAB98F", Heading="#CD950C", Strong="#CDAA7D", Emphasis="#DAB98F",
                    Link="#DAB98F"),
    ),
]


def chip(cls, color, p, alpha_bg=None):
    bg = a(color, alpha_bg if alpha_bg is not None else (0.12 if p["dark"] else 0.10))
    border = a(color, 0.32 if p["dark"] else 0.28)
    return (f'\t<Style Class="{cls}" Background="{bg}" Panel="{bg}" BorderColor="{border}" BorderWidth="1" '
            f'CornerRadius="10"/>')


def theme(p):
    look = "RavenDark" if p["dark"] else "RavenLight"
    syntax = " ".join(f'{k}="{v}"' for k, v in p["syntax"].items())
    popup = a(p["elevated"], 0.70 if p["dark"] else 0.74)  # what floats is seen through, blurred
    lines = [
        '<?xml version="1.0" encoding="UTF-8"?>',
        f'<!-- {p["title"]}: {p["about"]}',
        f'     {p.get("generated", "Generated by scripts/gen_themes.py: every theme shares the macOS-style shapes; edit the script, not this file.")} -->',
        f'<Theme Name="{p["name"]}" Look="{look}" Dark="{"true" if p["dark"] else "false"}" Accent="{p["accent"]}" Material="Solid"',
        f'\tWallpaper="{p["wallpaper"]}">',
        '\t<Colors',
        f'\t\tWindow="{p["window"]}" Panel="{p["canvas"]}" Border="{p["hair"]}" Text="{p["text"]}"',
        f'\t\tTextDisabled="{p["disabled"]}" TextPlaceholder="{p["placeholder"]}"',
        f'\t\tAccent="{p["accent"]}" AccentHovered="{p["accent_hover"]}" AccentPressed="{p["accent_press"]}" AccentText="{p["on_accent"]}"',
        f'\t\tControl="{p["canvas"] if not p["dark"] else a("#FFFFFF", 0.04)}" ControlHovered="{p["hover"]}" ControlPressed="{p["hair_strong"]}" ControlBorder="{p["hair_strong"]}"',
        f'\t\tInput="{p["input"]}" Focus="{p["accent"]}" Selection="{p["selection"]}" RowHovered="{p["row_hover"]}"',
        f'\t\tTrack="{p["strip"]}" Handle="{p["hair_strong"]}" HandleHovered="{p["dim"]}" Separator="{p["hair"]}"',
        f'\t\tHeader="{p["window"]}" HeaderHovered="{p["hover"]}" TabActive="{p["canvas"]}"',
        f'\t\tPopup="{popup}" PopupBorder="{p["hair_strong"]}" Shadow="{p["shadow"]}"',
        f'\t\tTooltip="{p["elevated"] if p["dark"] else "#F6F6F8"}" TooltipText="{p["text"]}" Switch="{p["accent"]}"',
        f'\t\tSuccess="{p["green"]}" Warning="{p["amber"]}" Danger="{p["red"]}" Link="{p["accent"]}" Code="{p["text"]}"/>',
        '\t<!-- 4/8 px rhythm, 28 px controls, 24 px rows, 12 px sheets (macOS Sequoia) -->',
        '\t<Metrics FontSize="13" CornerRadius="6" ControlHeight="28" PaddingX="10" PaddingY="5"',
        '\t\tSpacing="6" RowHeight="24" Indent="14" SplitterSize="6" PopupRadius="10" ScrollbarSize="7"/>',
        f'\t<Syntax {syntax}/>',
        '',
        '\t<!-- surfaces: the shell, the sidebar, the canvas card, the bars -->',
        f'\t<Style Class="plate" Background="{p["canvas"]}" Panel="{p["canvas"]}" BorderColor="{p["hair"]}" BorderWidth="1" CornerRadius="10"/>',
        f'\t<Style Class="canvas" Background="{p["canvas"]}" Panel="{p["canvas"]}" BorderColor="None" BorderWidth="0" CornerRadius="0"/>',
        f'\t<Style Class="bar" Background="{p["window"]}" Panel="{p["window"]}" BorderColor="{p["hair"]}" BorderWidth="1" CornerRadius="0"/>',
        f'\t<Style Class="filecard" Background="{p["canvas"] if not p["dark"] else a("#FFFFFF", 0.03)}" Panel="{p["canvas"] if not p["dark"] else a("#FFFFFF", 0.03)}" BorderColor="{p["hair"]}" BorderWidth="1" CornerRadius="8"/>',
        f'\t<Style Class="filecard flagged" Background="{a(p["amber"], 0.08)}" Panel="{a(p["amber"], 0.08)}" BorderColor="{a(p["amber"], 0.45)}" BorderWidth="1" CornerRadius="8"/>',
        f'\t<Style Class="filecard selected" Background="{p["row_selected"]}" Panel="{p["row_selected"]}" BorderColor="{a(p["accent"], 0.45)}" BorderWidth="1" CornerRadius="8"/>',
        f'\t<Style Class="segmented" Background="{a(p["text"], 0.06)}" Panel="{a(p["text"], 0.06)}" BorderColor="{p["hair"]}" BorderWidth="1" CornerRadius="8"/>',
        f'\t<Style Class="vline" Background="{p["hair_strong"]}" Panel="{p["hair_strong"]}"/>',
        '\t<!-- the inspector drawer (changes): a solid full-height sheet over a dimmed, blurred window -->',
        f'\t<Style Class="inspector" Background="{popup}" Panel="{popup}" BorderColor="{p["hair_strong"]}" BorderWidth="1" CornerRadius="0" ShadowColor="{p["shadow"]}" ShadowSize="40" BlurRadius="34"/>',
        f'\t<Style Class="drawer-backdrop" Background="{a("#000000", 0.38 if p["dark"] else 0.22)}" Panel="{a("#000000", 0.38 if p["dark"] else 0.22)}" Material="FrostedGlass"/>',
        f'\t<Style Class="group" Background="{p["canvas"] if not p["dark"] else p["elevated"]}" Panel="{p["canvas"] if not p["dark"] else p["elevated"]}" BorderColor="{p["hair"]}" BorderWidth="1" CornerRadius="12"/>',
        f'\t<Style Class="grouprow" Background="None" Panel="#00000000"/>',
        f'\t<Style Class="grouprow flagged" Background="{a(p.get("amber_tint", p["amber"]), 0.10)}" Panel="{a(p.get("amber_tint", p["amber"]), 0.10)}" CornerRadius="10"/>',
        f'\t<Style Class="kindtile" Background="{a(p["text"], 0.05)}" Panel="{a(p["text"], 0.05)}" BorderColor="{p["hair"]}" BorderWidth="1" CornerRadius="7"/>',
        f'\t<Style Widget="Label" Class="caption" Text="{p["dim"]}" FontSize="10.5"/>',
        f'\t<Style Widget="Label" Class="drawer-title" Text="{p["text"]}" FontSize="19"/>',
        f'\t<Style Widget="Label" Class="group-title" Text="{p["muted"]}" FontSize="11.5"/>',
        f'\t<Style Class="card" Background="{p["canvas"]}" Panel="{p["canvas"]}" BorderColor="{p["hair"]}" BorderWidth="1" CornerRadius="12"/>',
        f'\t<Style Class="card selected" Background="{p["row_selected"]}" Panel="{p["row_selected"]}" BorderColor="{a(p["accent"], 0.45)}" BorderWidth="1" CornerRadius="12"/>',
        f'\t<Style Class="card-dim" Background="{a(p["text"], 0.03)}" Panel="{a(p["text"], 0.03)}" BorderColor="{p["hair"]}" BorderWidth="1" CornerRadius="10"/>',
        f'\t<Style Class="card-unresolved" Background="{p["canvas"]}" Panel="{p["canvas"]}" BorderColor="{a(p["amber"], 0.55)}" BorderWidth="1" CornerRadius="12"/>',
        f'\t<Style Class="hoverbar" Background="{p["canvas"] if not p["dark"] else p["elevated"]}" Panel="{p["canvas"] if not p["dark"] else p["elevated"]}" BorderColor="{p["hair_strong"]}" BorderWidth="1" CornerRadius="7" ShadowColor="{p["shadow"]}" ShadowSize="8"/>',
        f'\t<Style Class="branch" Background="{a(p["accent"], 0.08)}" Panel="{a(p["accent"], 0.08)}" BorderColor="{a(p["accent"], 0.25)}" BorderWidth="1" CornerRadius="6"/>',
        f'\t<Style Widget="Label" Class="branch-text" Text="{p["accent"]}" FontSize="11.5"/>',
        f'\t<Style Widget="Label" Class="name" Text="{p["text"]}" FontSize="12.5"/>',
        f'\t<Style Class="shell" Background="{p["sidebar"]}" Panel="{p["sidebar"]}"/>',
        f'\t<Style Class="sidebar" Background="None" Panel="#00000000" BorderColor="None"/>',
        f'\t<Style Class="activitybar" Background="{p["window"]}" Panel="{p["window"]}"/>',
        f'\t<Style Class="statusbar" Background="{p["window"]}" Panel="{p["window"]}" BorderColor="None"/>',
        '',
        '\t<!-- sheets and popovers: rounded 12, a hairline and a soft deep shadow -->',
        f'\t<Style Class="overlay" Background="{popup}" Panel="{popup}" BorderColor="{p["hair_strong"]}" BorderWidth="1" CornerRadius="12"',
        f'\t\tShadowColor="{p["shadow"]}" ShadowSize="36" BlurRadius="34"/>',
        '\t<!-- the palette: the row chosen -->',
        '\t<Style Class="palrow" Background="None" Panel="#00000000" BorderColor="None" CornerRadius="8"/>',
        f'\t<Style Class="palrow-active" Background="{a(p["accent"], 0.22 if p["dark"] else 0.14)}" Panel="{a(p["accent"], 0.22 if p["dark"] else 0.14)}" CornerRadius="8"/>',
        f'\t<Style Class="backdrop" Background="{a("#000000", 0.28 if p["dark"] else 0.12)}" Panel="{a("#000000", 0.28 if p["dark"] else 0.12)}"/>',
        '',
        '\t<!-- text roles: section headers (11, uppercase in the layout), secondary, tertiary -->',
        f'\t<Style Widget="Label" Class="section" Text="{p["dim"]}" FontSize="11"/>',
        f'\t<Style Widget="Label" Class="muted" Text="{p["muted"]}" FontSize="12"/>',
        f'\t<Style Widget="Label" Class="dim" Text="{p["dim"]}" FontSize="11"/>',
        f'\t<Style Widget="Label" Class="title" Text="{p["text"]}" FontSize="15"/>',
        f'\t<Style Widget="Label" Class="sheet-title" Text="{p["text"]}" FontSize="12.5"/>',
        f'\t<Style Widget="Label" Class="key" Text="{p["muted"]}" FontSize="11"/>',
        f'\t<Style Class="keycap" Background="{a(p["text"], 0.05)}" Panel="{a(p["text"], 0.05)}" BorderColor="{p["hair_strong"]}" BorderWidth="1" CornerRadius="4"/>',
        '',
        '\t<!-- pills: counters, states, branches -->',
        f'\t<Style Class="chip" Background="{a(p["text"], 0.06)}" Panel="{a(p["text"], 0.06)}" BorderColor="{p["hair"]}" BorderWidth="1" CornerRadius="10"/>',
        chip("chip-violet", p["secondary"], p),
        chip("chip-emerald", p["green"], p),
        chip("chip-cyan", p["accent"], p),
        chip("chip-amber", p.get("amber_tint", p["amber"]), p),
        chip("chip-red", p["red"], p),
        f'\t<Style Widget="Label" Class="t-cyan" Text="{p["accent"]}"/>',
        f'\t<Style Widget="Label" Class="t-violet" Text="{p["secondary"]}"/>',
        f'\t<Style Widget="Label" Class="t-emerald" Text="{p["green"]}"/>',
        f'\t<Style Widget="Label" Class="t-amber" Text="{p["amber"]}"/>',
        f'\t<Style Widget="Label" Class="t-red" Text="{p["red"]}"/>',
        '',
        '\t<!-- buttons: ghost tool buttons; primary = filled accent; flat = no chrome until hovered -->',
        f'\t<Style Widget="Button" Background="{p["canvas"] if not p["dark"] else a("#FFFFFF", 0.06)}" Foreground="{p["text"]}" BorderColor="{p["hair_strong"]}" BorderWidth="1" CornerRadius="6"/>',
        f'\t<Style Widget="Button" State="Hovered" Background="{p["hover"]}" Foreground="{p["text"]}"/>',
        f'\t<Style Widget="Button" State="Flat" Background="None" BorderColor="None" Foreground="{p["muted"]}"/>',
        f'\t<Style Widget="Button" State="Flat Hovered" Background="{p["hover"]}" Foreground="{p["text"]}"/>',
        f'\t<Style Widget="Button" State="Primary" Background="{p["accent"]}" BorderColor="{p["accent"]}" Foreground="{p["on_accent"]}"/>',
        f'\t<Style Widget="Button" State="Primary Hovered" Background="{p["accent_hover"]}" BorderColor="{p["accent_hover"]}" Foreground="{p["on_accent"]}"/>',
        f'\t<Style Widget="Button" State="Primary Pressed" Background="{p["accent_press"]}" Foreground="{p["on_accent"]}"/>',
        f'\t<Style Widget="Button" State="Primary Disabled" Background="{a(p["text"], 0.10 if p["dark"] else 0.07)}" BorderColor="{a(p["text"], 0.10)}" Foreground="{p["disabled"]}"/>',
        f'\t<Style Widget="Button" State="Disabled" Foreground="{p["disabled"]}"/>',
        '',
        '\t<!-- menus: the hovered entry filled with the accent, white text, rounded (macOS) -->',
        f'\t<Style Widget="Menu" Part="Item" State="Hovered" Background="{p["accent"]}" Foreground="{p["on_accent"]}" CornerRadius="5"/>',
        f'\t<Style Widget="Button" Class="active" Background="{a(p["accent"], 0.14)}" BorderColor="{a(p["accent"], 0.40)}" Foreground="{p["accent"]}"/>',
        '\t<!-- a group of icon buttons in one capsule (the sidebar\'s navigators, the title bar) -->',
        f'\t<Style Class="capsule" Background="{a(p["text"], 0.07)}" Panel="{a(p["text"], 0.07)}" BorderColor="{a(p["text"], 0.06)}" BorderWidth="1" CornerRadius="15"/>',
        f'\t<Style Widget="Button" Class="nav" CornerRadius="12" Background="None" BorderColor="None" Foreground="{p["muted"]}"/>',
        f'\t<Style Widget="Button" Class="nav-active" CornerRadius="12" Background="{a(p["text"], 0.14)}" BorderColor="None" Foreground="{p["accent"]}"/>',
        f'\t<Style Widget="Button" Class="navrow" CornerRadius="7"/>',
        f'\t<Style Widget="Button" Class="navrow-active" Background="{a(p["text"], 0.10)}" BorderColor="None" Foreground="{p["text"]}" CornerRadius="7"/>',
        f'\t<Style Widget="Button" Class="activity" CornerRadius="8" Foreground="{p["muted"]}"/>',
        f'\t<Style Widget="Button" Class="activity active" Background="{a(p["accent"], 0.14)}" BorderColor="{a(p["accent"], 0.35)}" Foreground="{p["accent"]}"/>',
        f'\t<Style Widget="Button" Class="quick" Background="{p["input"] if not p["dark"] else a("#FFFFFF", 0.06)}" BorderColor="{p["hair_strong"]}" Foreground="{p["muted"]}" CornerRadius="8"/>',
        f'\t<Style Widget="Button" Class="quick" State="Hovered" Background="{p["hover"]}" Foreground="{p["text"]}"/>',
        f'\t<Style Widget="Button" Class="pill" CornerRadius="12"/>',
        f'\t<Style Widget="Button" Class="popup" Background="{p["canvas"] if not p["dark"] else a("#FFFFFF", 0.06)}" BorderColor="{p["hair_strong"]}" Foreground="{p["text"]}" CornerRadius="7"/>',
        f'\t<Style Widget="Button" Class="popup warn" Background="{a(p["amber"], 0.12)}" BorderColor="{a(p["amber"], 0.50)}" Foreground="{p["amber"]}"/>',
        f'\t<Style Widget="Button" Class="seg" CornerRadius="6" Foreground="{p["muted"]}"/>',
        f'\t<Style Widget="Button" Class="seg active" Background="{p["canvas"] if not p["dark"] else a("#FFFFFF", 0.14)}" BorderColor="{p["hair_strong"]}" Foreground="{p["text"]}"/>',
        f'\t<Style Widget="Button" Class="ai" Background="{a(p["secondary"], 0.10)}" BorderColor="{a(p["secondary"], 0.40)}" Foreground="{p["secondary"]}"/>',
        f'\t<Style Widget="Button" Class="ai" State="Hovered" Background="{a(p["secondary"], 0.18)}" Foreground="{p["secondary"]}"/>',
        f'\t<Style Widget="Button" Class="danger" Background="{a(p["red"], 0.10)}" BorderColor="{a(p["red"], 0.40)}" Foreground="{p["red"]}"/>',
        f'\t<Style Widget="Button" Class="t-cyan" Foreground="{p["accent"]}"/>',
        f'\t<Style Widget="Button" Class="t-violet" Foreground="{p["secondary"]}"/>',
        f'\t<Style Widget="Button" Class="t-emerald" Foreground="{p["green"]}"/>',
        f'\t<Style Widget="Button" Class="t-amber" Foreground="{p["amber"]}"/>',
        f'\t<Style Widget="Button" Class="t-red" Foreground="{p["red"]}"/>',
        f'\t<Style Widget="Button" Class="t-cyan" State="Flat" Foreground="{p["accent"]}"/>',
        f'\t<Style Widget="Button" Class="t-violet" State="Flat" Foreground="{p["secondary"]}"/>',
        f'\t<Style Widget="Button" Class="t-emerald" State="Flat" Foreground="{p["green"]}"/>',
        f'\t<Style Widget="Button" Class="t-amber" State="Flat" Foreground="{p["amber"]}"/>',
        f'\t<Style Widget="Button" Class="t-red" State="Flat" Foreground="{p["red"]}"/>',
        '',
        '\t<!-- fields: white (or recessed) with a hairline, the accent ring when focused -->',
        f'\t<Style Widget="TextInput" Background="{p["input"]}" BorderColor="{p["hair_strong"]}" BorderWidth="1" CornerRadius="6"/>',
        f'\t<Style Widget="TextInput" State="Focused" BorderColor="{p["accent"]}"/>',
        '\t<Style Widget="TextInput" Class="bare" Background="None" BorderColor="None" BorderWidth="0"/>',
        '\t<Style Widget="TextInput" Class="bare" State="Focused" BorderColor="None" BorderWidth="0"/>',
        f'\t<Style Widget="TextEditor" Background="{p["canvas"]}"/>',
        f'\t<Style Widget="ComboBox" Background="{p["canvas"] if not p["dark"] else a("#FFFFFF", 0.06)}" BorderColor="{p["hair_strong"]}" BorderWidth="1" CornerRadius="6"/>',
        '',
        '\t<!-- tabs: a strip; the active tab is the canvas, rounded on top, a line of the accent -->',
        f'\t<Style Widget="TabView" Part="Header" Background="{p["strip"]}" BorderColor="{p["hair"]}"/>',
        f'\t<Style Widget="TabView" Part="Tab" State="Selected" Background="{p["canvas"]}" Foreground="{p["text"]}" CornerRadius="6"/>',
        f'\t<Style Widget="TabView" Part="Tab" Foreground="{p["muted"]}"/>',
        f'\t<Style Widget="TabView" Part="Tab" State="Hovered" Background="{p["row_hover"]}" Foreground="{p["text"]}"/>',
        f'\t<Style Widget="TabView" Part="Indicator" Background="{p["accent"]}"/>',
        '',
        '\t<!-- trees and lists: rounded rows, the selection tinted with the accent -->',
        f'\t<Style Part="Indicator" Background="{p["accent"]}"/>',
        f'\t<Style Widget="TreeView" Part="Item" State="Hovered" Background="{p["row_hover"]}" CornerRadius="6"/>',
        f'\t<Style Widget="TreeView" Part="Item" State="Selected" Background="{p["row_selected"]}" BorderColor="None" Foreground="{p["accent"] if not p["dark"] else p["text"]}" CornerRadius="6"/>',
        f'\t<Style Widget="ListView" Part="Item" State="Hovered" Background="{p["row_hover"]}" CornerRadius="6"/>',
        f'\t<Style Widget="ListView" Part="Item" State="Selected" Background="{p["row_selected"]}" BorderColor="None" Foreground="{p["accent"] if not p["dark"] else p["text"]}" CornerRadius="6"/>',
        '\t<!-- thin overlay scrollbars: no track, a rounded thumb -->',
        '\t<Style Part="Scrollbar" Background="None" BorderColor="None"/>',
        f'\t<Style Part="ScrollThumb" Background="{p["scroll"]}" CornerRadius="4"/>',
        f'\t<Style Part="Tooltip" CornerRadius="6"/>',
        '</Theme>',
        '',
    ]
    return "\n".join(lines)


# ---------------------------------------------------------------------------
#  VS Code themes bundled with the editor: MIT / Apache-2.0 / ISC only, each license checked when
#  fetched (package.json's "license" and the LICENSE file in the package), kept in
#  third_party/themes/LICENSES.md and named in each theme file's first comment.
#  (id: an Open VSX namespace.name, or url: a theme JSON with license_url beside it)
# ---------------------------------------------------------------------------
BUNDLED = [
    dict(id="zhuangtongfa.material-theme", author="Binaryify", repo="https://github.com/Binaryify/OneDark-Pro",
         themes=[("One Dark Pro", None), ("One Dark Pro Darker", None)]),
    dict(id="enkia.tokyo-night", author="enkia", repo="https://github.com/enkia/tokyo-night-vscode-theme",
         themes=[("Tokyo Night", None), ("Tokyo Night Storm", None), ("Tokyo Night Light", None)]),
    dict(id="Catppuccin.catppuccin-vsc", author="Catppuccin", repo="https://github.com/catppuccin/vscode",
         themes=[("Catppuccin Latte", None), ("Catppuccin Frapp\u00e9", None), ("Catppuccin Macchiato", None), ("Catppuccin Mocha", None)]),
    dict(id="arcticicestudio.nord-visual-studio-code", author="Arctic Ice Studio & Sven Greb", repo="https://github.com/nordtheme/visual-studio-code",
         themes=[("Nord", None)]),
    dict(id="sdras.night-owl", author="Sarah Drasner", repo="https://github.com/sdras/night-owl-vscode-theme",
         themes=[("Night Owl", None), ("Night Owl Light", None)]),
    dict(id="teabyii.ayu", author="Ike Kurghinyan", repo="https://github.com/ayu-theme/vscode-ayu",
         themes=[("Ayu Dark", None), ("Ayu Mirage", None), ("Ayu Light", None)]),
    dict(id="GitHub.github-vscode-theme", author="GitHub (Primer)", repo="https://github.com/primer/github-vscode-theme",
         themes=[("GitHub Dark Default", "GitHub Dark"), ("GitHub Light Default", "GitHub Light"), ("GitHub Dark Dimmed", None)]),
    dict(id="mvllow.rose-pine", author="Ros\u00e9 Pine", repo="https://github.com/rose-pine/vscode",
         themes=[("Ros\u00e9 Pine", None), ("Ros\u00e9 Pine Moon", None), ("Ros\u00e9 Pine Dawn", None)]),
    dict(id="vscode.theme-solarized-dark", author="Microsoft (palette: Ethan Schoonover)", repo="https://github.com/microsoft/vscode",
         themes=[("Solarized Dark", None)]),
    dict(id="vscode.theme-solarized-light", author="Microsoft (palette: Ethan Schoonover)", repo="https://github.com/microsoft/vscode",
         themes=[("Solarized Light", None)]),
    dict(id="vscode.theme-monokai", author="Microsoft (palette: Wimer Hazenberg)", repo="https://github.com/microsoft/vscode",
         themes=[("Monokai", None)]),
    dict(id="metaphore.kanagawa-vscode-color-theme", author="Pierre-Alain Castella", repo="https://github.com/metapho-re/kanagawa-vscode-theme",
         themes=[("Kanagawa Wave", "Kanagawa"), ("Kanagawa Lotus", None)]),
    dict(id="sainnhe.everforest", author="sainnhe", repo="https://github.com/sainnhe/everforest-vscode",
         themes=[("Everforest Dark", None), ("Everforest Light", None)]),
    dict(url="https://raw.githubusercontent.com/whizkydee/vscode-material-palenight-theme/master/themes/palenight.json",
         license_url="https://raw.githubusercontent.com/whizkydee/vscode-material-palenight-theme/master/license.md",
         license="MIT", author="Olaolu Olawuyi", repo="https://github.com/whizkydee/vscode-material-palenight-theme",
         themes=[("Palenight Theme", "Material Palenight")]),
    dict(id="RobbOwen.synthwave-vscode", author="Robb Owen", repo="https://github.com/robb0wen/synthwave-vscode",
         themes=[("SynthWave '84", None)]),
]
ALLOWED = ("MIT", "Apache-2.0", "ISC")


def file_name(title):
    """"Ros\u00e9 Pine Moon" -> "rose_pine_moon.xml" """
    import unicodedata
    plain = unicodedata.normalize("NFKD", title).encode("ascii", "ignore").decode()
    words = "".join(ch.lower() if ch.isalnum() else " " for ch in plain.replace("'", "")).split()
    return "_".join(words) + ".xml"


def load_vscode():
    if VSCODE_JSON.exists():
        return json.loads(VSCODE_JSON.read_text(encoding="utf-8"))
    return []


def save_vscode(entries):
    entries.sort(key=lambda e: e["title"].lower())
    VSCODE_JSON.write_text(json.dumps(entries, indent=1, ensure_ascii=False) + "\n", encoding="utf-8")
    print("wrote", VSCODE_JSON.relative_to(ROOT))


def find_converter(explicit):
    if explicit:
        return explicit
    if os.environ.get("ODIN_THEME_CONVERT"):
        return os.environ["ODIN_THEME_CONVERT"]
    found = sorted(ROOT.glob("build-tests*/tests/odin-theme-convert*"), key=lambda p: p.stat().st_mtime, reverse=True)
    if not found:
        sys.exit("odin-theme-convert not found: build the tests' odin_theme_convert target or pass --converter")
    return str(found[0])


def convert(converter, input_file, label=None, **meta):
    args = [converter, str(input_file)]
    if label:
        args += ["--label", label]
    for key in ("name", "title", "author", "license", "source"):
        if meta.get(key):
            args += [f"--{key}", meta[key]]
    out = subprocess.run(args, capture_output=True, text=True, encoding="utf-8")
    if out.returncode != 0:
        sys.exit(f"odin-theme-convert failed on {input_file} {label or ''}: {out.stderr.strip()}")
    return json.loads(out.stdout)


def fetch(url, dest):
    req = urllib.request.Request(url, headers={"User-Agent": "odin-gen-themes"})
    with urllib.request.urlopen(req, timeout=60) as r, open(dest, "wb") as f:
        f.write(r.read())


def license_kind(declared, text):
    """The SPDX id of an allowed license, from package.json and the license text; None otherwise."""
    t = " ".join((text or "").split())
    if "Permission is hereby granted, free of charge" in t and "THE SOFTWARE IS PROVIDED \"AS IS\"" in t.upper().replace("\u201c", "\"").replace("\u201d", "\""):
        return "MIT"
    if "Apache License" in t and "Version 2.0" in t:
        return "Apache-2.0"
    if "Permission to use, copy, modify, and/or distribute this software for any purpose" in t:
        return "ISC"
    return None


def fetch_bundled(converter):
    entries = []
    notices = []
    skipped = []
    tmp = Path(tempfile.mkdtemp(prefix="odin-themes-"))
    for b in BUNDLED:
        if "id" in b:
            ns, name = b["id"].split(".", 1)
            meta = json.loads(urllib.request.urlopen(urllib.request.Request(f"https://open-vsx.org/api/{ns}/{name}",
                headers={"User-Agent": "odin-gen-themes"}), timeout=60).read())
            vsix = tmp / f"{b['id']}-{meta['version']}.vsix"
            fetch(meta["files"]["download"], vsix)
            with zipfile.ZipFile(vsix) as z:
                pkg = json.loads(z.read("extension/package.json").decode("utf-8-sig"))
                lic_files = [n for n in z.namelist() if n.lower().startswith("extension/licen")]
                lic_text = z.read(lic_files[0]).decode("utf-8", "replace") if lic_files else ""
            declared = pkg.get("license") or ""
            source_file, source = vsix, f"https://open-vsx.org/extension/{ns}/{name} {meta['version']}"
        else:
            src = tmp / Path(b["url"]).name
            fetch(b["url"], src)
            lic = tmp / "LICENSE-palenight"
            fetch(b["license_url"], lic)
            lic_text = lic.read_text(encoding="utf-8", errors="replace")
            declared = b.get("license", "")
            source_file, source = src, b["repo"]
        kind = license_kind(declared, lic_text)
        if kind not in ALLOWED or (declared and declared not in ALLOWED and not declared.startswith("SEE LICENSE")):
            skipped.append((b.get("id") or b["url"], declared, kind))
            print("SKIPPED (license):", b.get("id") or b["url"], declared, kind)
            continue
        titles = []
        for label, title in b["themes"]:
            p = convert(converter, source_file, label if "id" in b else None, title=title or label, author=b["author"], license=kind,
                        source=b["repo"])
            p["file"] = file_name(p["title"])
            p["vscode"] = dict(label=label, extension=b.get("id", ""), source=source, license=kind, author=b["author"], repo=b["repo"])
            entries.append(p)
            titles.append(p["title"])
            print("converted", p["title"], "->", p["file"])
        notices.append((b, kind, source, titles, lic_text.strip()))
    save_vscode(entries)
    lines = ["# VS Code themes bundled with Odin", "",
             "The themes below were converted from VS Code color themes by `scripts/gen_themes.py --fetch-bundled`",
             "(the converter: `src/core/vscode_theme`). Only their colors are used: every Odin theme keeps the",
             "macOS-style shapes. Each is redistributed under its own license, reproduced here; each generated",
             "theme file in `ui/themes/` names its source and license in its first comment.", ""]
    for b, kind, source, titles, text in notices:
        lines += [f"## {', '.join(titles)}", "", f"- Author: {b['author']}", f"- Source: {b['repo']} ({source})", f"- License: {kind}", "",
                  "```", text, "```", ""]
    LICENSES_MD.parent.mkdir(parents=True, exist_ok=True)
    LICENSES_MD.write_text("\n".join(lines), encoding="utf-8")
    print("wrote", LICENSES_MD.relative_to(ROOT))
    if skipped:
        print("skipped:", skipped)


def render_all():
    for p in THEMES:
        (OUT / p["file"]).write_text(theme(p), encoding="utf-8")
        print("wrote", (OUT / p["file"]).relative_to(ROOT))
    for p in load_vscode():
        (OUT / p["file"]).write_text(theme(p), encoding="utf-8")
        print("wrote", (OUT / p["file"]).relative_to(ROOT))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--fetch-bundled", action="store_true", help="download, check and convert BUNDLED")
    ap.add_argument("--import-vscode", metavar="FILE", help="a VS Code theme (.json, .tmTheme) or extension (.vsix)")
    ap.add_argument("--label"), ap.add_argument("--name"), ap.add_argument("--title"), ap.add_argument("--author")
    ap.add_argument("--license"), ap.add_argument("--source"), ap.add_argument("--file")
    ap.add_argument("--converter", help="odin-theme-convert (default: $ODIN_THEME_CONVERT, else build-tests*/tests/)")
    args = ap.parse_args()
    if args.fetch_bundled:
        fetch_bundled(find_converter(args.converter))
    elif args.import_vscode:
        if not args.license or args.license not in ALLOWED:
            sys.exit(f"--license must be one of {ALLOWED} (checked by you) to bundle a theme")
        p = convert(find_converter(args.converter), args.import_vscode, args.label, name=args.name, title=args.title,
                    author=args.author, license=args.license, source=args.source)
        p["file"] = args.file or file_name(p["title"])
        p["vscode"] = dict(label=args.label or "", source=args.source or "", license=args.license, author=args.author or "")
        entries = [e for e in load_vscode() if e["name"] != p["name"]] + [p]
        save_vscode(entries)
    render_all()


if __name__ == "__main__":
    main()
