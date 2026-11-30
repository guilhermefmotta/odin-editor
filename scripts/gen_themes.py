#!/usr/bin/env python3
"""Generates ui/themes/*.xml from one structure and a palette per theme.

Every theme of the editor shares the same shapes (the macOS-style design of
design/cupertino: hairline borders, 6 px controls, 10-12 px cards and sheets,
pill chips, a filled primary button) and differs only by its colors. Edit the
palettes or the structure here, then run:

    python3 scripts/gen_themes.py
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "ui" / "themes"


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
        text="#1D1D1F", muted="#636366", dim="#8E8E93", placeholder="#A1A1A6", disabled="#B0B0B5",
        accent="#007AFF", accent_hover="#1A88FF", accent_press="#0062CC", on_accent="#FFFFFF",
        secondary="#AF52DE", green="#248A3D", amber="#C93400", red="#D70015", cyan="#007AFF",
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
        text="#E4E1E7", muted="#AEAEB2", dim="#8E8E93", placeholder="#636366", disabled="#48484A",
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
    popup = a(p["elevated"], 1.0)
    lines = [
        '<?xml version="1.0" encoding="UTF-8"?>',
        f'<!-- {p["title"]}: {p["about"]}',
        '     Generated by scripts/gen_themes.py: every theme shares the macOS-style shapes; edit the script, not this file. -->',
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
        f'\t\tTooltip="{p["elevated"] if p["dark"] else "#2C2C2E"}" TooltipText="{p["text"] if p["dark"] else "#F5F5F7"}" Switch="{p["accent"]}"',
        f'\t\tSuccess="{p["green"]}" Warning="{p["amber"]}" Danger="{p["red"]}" Link="{p["accent"]}" Code="{p["text"]}"/>',
        '\t<!-- 4/8 px rhythm, 28 px controls, 24 px rows, 12 px sheets (macOS Sequoia) -->',
        '\t<Metrics FontSize="13" CornerRadius="6" ControlHeight="28" PaddingX="10" PaddingY="5"',
        '\t\tSpacing="6" RowHeight="24" Indent="14" SplitterSize="6" PopupRadius="10" ScrollbarSize="8"/>',
        f'\t<Syntax {syntax}/>',
        '',
        '\t<!-- surfaces: the shell, the sidebar, the canvas card, the bars -->',
        f'\t<Style Class="plate" Background="{p["canvas"]}" Panel="{p["canvas"]}" BorderColor="{p["hair"]}" BorderWidth="1" CornerRadius="10"/>',
        f'\t<Style Class="canvas" Background="{p["canvas"]}" Panel="{p["canvas"]}" BorderColor="{p["hair"]}" BorderWidth="1" CornerRadius="0"/>',
        f'\t<Style Class="bar" Background="{p["window"]}" Panel="{p["window"]}" BorderColor="{p["hair"]}" BorderWidth="1" CornerRadius="0"/>',
        f'\t<Style Class="card" Background="{p["canvas"]}" Panel="{p["canvas"]}" BorderColor="{p["hair"]}" BorderWidth="1" CornerRadius="12"/>',
        f'\t<Style Class="sidebar" Background="{p["sidebar"]}" Panel="{p["sidebar"]}" BorderColor="{p["hair"]}" BorderWidth="1"/>',
        f'\t<Style Class="activitybar" Background="{p["window"]}" Panel="{p["window"]}"/>',
        f'\t<Style Class="statusbar" Background="{p["window"]}" Panel="{p["window"]}" BorderColor="{p["hair"]}" BorderWidth="1"/>',
        '',
        '\t<!-- sheets and popovers: rounded 12, a hairline and a soft deep shadow -->',
        f'\t<Style Class="overlay" Background="{popup}" Panel="{popup}" BorderColor="{p["hair_strong"]}" BorderWidth="1" CornerRadius="12"',
        f'\t\tShadowColor="{p["shadow"]}" ShadowSize="36"/>',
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
        chip("chip-amber", p["amber"], p),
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
        f'\t<Style Widget="Button" Class="active" Background="{a(p["accent"], 0.14)}" BorderColor="{a(p["accent"], 0.40)}" Foreground="{p["accent"]}"/>',
        f'\t<Style Widget="Button" Class="activity" CornerRadius="8" Foreground="{p["muted"]}"/>',
        f'\t<Style Widget="Button" Class="activity active" Background="{a(p["accent"], 0.14)}" BorderColor="{a(p["accent"], 0.35)}" Foreground="{p["accent"]}"/>',
        f'\t<Style Widget="Button" Class="quick" Background="{p["input"] if not p["dark"] else a("#FFFFFF", 0.06)}" BorderColor="{p["hair_strong"]}" Foreground="{p["muted"]}" CornerRadius="8"/>',
        f'\t<Style Widget="Button" Class="quick" State="Hovered" Background="{p["hover"]}" Foreground="{p["text"]}"/>',
        f'\t<Style Widget="Button" Class="ai" Background="{a(p["secondary"], 0.10)}" BorderColor="{a(p["secondary"], 0.40)}" Foreground="{p["secondary"]}"/>',
        f'\t<Style Widget="Button" Class="ai" State="Hovered" Background="{a(p["secondary"], 0.18)}" Foreground="{p["secondary"]}"/>',
        f'\t<Style Widget="Button" Class="danger" Background="{a(p["red"], 0.10)}" BorderColor="{a(p["red"], 0.40)}" Foreground="{p["red"]}"/>',
        '',
        '\t<!-- fields: white (or recessed) with a hairline, the accent ring when focused -->',
        f'\t<Style Widget="TextInput" Background="{p["input"]}" BorderColor="{p["hair_strong"]}" BorderWidth="1" CornerRadius="6"/>',
        f'\t<Style Widget="TextInput" State="Focused" BorderColor="{p["accent"]}"/>',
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
        f'\t<Style Part="ScrollThumb" Background="{p["scroll"]}"/>',
        f'\t<Style Part="Tooltip" CornerRadius="6"/>',
        '</Theme>',
        '',
    ]
    return "\n".join(lines)


def main():
    for p in THEMES:
        (OUT / p["file"]).write_text(theme(p), encoding="utf-8")
        print("wrote", (OUT / p["file"]).relative_to(ROOT))


if __name__ == "__main__":
    main()
