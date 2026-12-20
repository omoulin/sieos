#!/usr/bin/env python3
"""The SIEOS t-shirt: the logo (user/atlas/logo-glass.svg) on a sketched
single-board computer, the name and "Boots before you blink.", for dark
and light shirts. Writes sieos-tshirt-{dark,light}.src.svg; Inkscape turns
the text to paths and renders 3600x4200 (12x14 in at 300 dpi):

  cd docs/tshirt && python3 gen.py ../../user/atlas/logo-glass.svg
  inkscape sieos-tshirt-dark.src.svg --export-text-to-path --export-plain-svg \\
      --export-filename=sieos-tshirt-dark.svg
  inkscape sieos-tshirt-dark.svg --export-type=png --export-width=3600 \\
      --export-dpi=300 --export-filename=sieos-tshirt-dark.png

Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
"""
import sys, random
logo = open(sys.argv[1]).read()
inner = logo[logo.index('<defs>'):logo.rindex('</svg>')]

def board():
    """A Pi-4-shaped board, 85 x 56 mm at 11.3 px/mm, in board coordinates."""
    p = []
    p.append('<rect x="0" y="0" width="960" height="632" rx="34"/>')
    for x, y in ((40, 40), (695, 40), (40, 592), (695, 592)):           # mounting holes
        p.append(f'<circle cx="{x}" cy="{y}" r="17"/><circle cx="{x}" cy="{y}" r="7"/>')
    p.append('<rect x="80" y="14" width="575" height="62" rx="6"/>')    # GPIO header, 2 x 20
    for i in range(20):
        for j in range(2):
            p.append(f'<circle cx="{95 + i * 28.6:.1f}" cy="{31 + j * 28}" r="6.5"/>')
    p.append('<rect x="830" y="20" width="175" height="160" rx="6"/>')  # USB 2
    p.append('<path d="M860 70h115M860 130h115"/>')
    p.append('<rect x="830" y="210" width="175" height="160" rx="6"/>') # USB 3
    p.append('<path d="M860 260h115M860 320h115"/>')
    p.append('<rect x="810" y="400" width="195" height="190" rx="6"/>') # Ethernet
    p.append('<path d="M870 470h90v60h-25v20h-40v-20h-25z"/>')
    p.append('<rect x="80" y="590" width="100" height="60" rx="18"/>')  # USB-C
    for x in (255, 405):                                               # micro-HDMI x 2
        p.append(f'<path d="M{x} 588h80v50l-12 14h-56l-12-14z"/>')
    p.append('<rect x="560" y="575" width="80" height="80" rx="10"/><circle cx="600" cy="655" r="24"/>')  # audio
    p.append('<rect x="250" y="210" width="190" height="190" rx="12"/>')  # SoC
    p.append('<rect x="290" y="250" width="110" height="110" rx="6"/>')
    p.append('<rect x="490" y="230" width="150" height="110" rx="8"/>')   # RAM
    p.append('<rect x="60" y="120" width="140" height="190" rx="8"/>')    # Wi-Fi can
    p.append('<path d="M60 120l140 190M200 120 60 310"/>')
    p.append('<rect x="20" y="360" width="40" height="150" rx="6"/>')     # display connector
    p.append('<rect x="640" y="470" width="40" height="110" rx="6"/>')    # camera connector
    p.append('<path d="M450 480c60-30 120 30 180 0M120 470c40 20 80-20 120 0"/>')  # traces
    return "\n      ".join(p)

V = {
 "dark":  dict(word="#ffffff", tag="#ffc93c", small="#a9b6ff", sketch="#c4ccff"),
 "light": dict(word="#1c2647", tag="#3b5bd9", small="#6c7cc8", sketch="#3b5bd9"),
}
for name, c in V.items():
    b = board()
    s = f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1200 1400" width="1200" height="1400">
  <title>SIEOS t-shirt ({name} shirts)</title>
  <defs>
    <filter id="pencil1" x="-10%" y="-10%" width="120%" height="120%">
      <feTurbulence type="fractalNoise" baseFrequency="0.035" numOctaves="2" seed="3"/>
      <feDisplacementMap in="SourceGraphic" scale="7"/>
    </filter>
    <filter id="pencil2" x="-10%" y="-10%" width="120%" height="120%">
      <feTurbulence type="fractalNoise" baseFrequency="0.05" numOctaves="2" seed="11"/>
      <feDisplacementMap in="SourceGraphic" scale="5"/>
    </filter>
  </defs>
  <g transform="translate(600 400) rotate(-7) translate(-505 -330)" fill="none" stroke="{c['sketch']}"
     stroke-linecap="round" stroke-linejoin="round">
    <g filter="url(#pencil1)" stroke-width="5" stroke-opacity=".9">
      {b}
    </g>
    <g filter="url(#pencil2)" stroke-width="2.5" stroke-opacity=".5" transform="translate(4 -3)">
      {b}
    </g>
  </g>
  <g transform="translate(292.8 85) scale(1.2)">
{inner}  </g>
  <text x="600" y="1015" text-anchor="middle" font-family="Inter Display" font-weight="900"
        font-size="250" letter-spacing="28" fill="{c['word']}">SIEOS</text>
  <text x="600" y="1140" text-anchor="middle" font-family="Inter Display" font-weight="800"
        font-size="86" fill="{c['tag']}">Boots before you blink.</text>
  <text x="600" y="1232" text-anchor="middle" font-family="Inter" font-weight="600"
        font-size="38" letter-spacing="6" fill="{c['small']}">56 KB KERNEL · 0.08 S BOOT · EVERY LINE NEW</text>
</svg>
'''
    open(f"sieos-tshirt-{name}.src.svg", "w").write(s)
