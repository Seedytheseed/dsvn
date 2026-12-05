#!/usr/bin/env python3
"""Generates the ORIGINAL demo story, placeholder art, a tune and a word list into sdcard/vn/."""
import os, sys, math, struct
sys.path.insert(0, os.path.dirname(__file__))
from PIL import Image, ImageDraw
from convert import write_bg, write_spr, W, H

out = os.path.join(os.path.dirname(__file__), "..", "sdcard", "vn")
for d in ("bg", "spr", "mus"): os.makedirs(os.path.join(out, d), exist_ok=True)

def gradient(top, bottom):
    im = Image.new("RGB", (1280, 720)); d = ImageDraw.Draw(im)
    for y in range(720):
        t = y / 719
        d.line([(0, y), (1280, y)], fill=tuple(int(a + (b - a) * t) for a, b in zip(top, bottom)))
    return im, d

im, d = gradient((255, 170, 120), (60, 40, 90))
d.ellipse([950, 100, 1120, 270], fill=(255, 240, 200))
d.rectangle([0, 520, 1280, 720], fill=(30, 25, 50))
for x in range(0, 1280, 220): d.rectangle([x, 330, x + 120, 520], fill=(45, 35, 70))
write_bg(im, os.path.join(out, "bg", "street.bin"))

im, d = gradient((200, 230, 255), (120, 160, 120))
d.rectangle([0, 470, 1280, 720], fill=(90, 130, 80))
d.polygon([(380, 470), (640, 250), (900, 470)], fill=(180, 90, 80))
d.rectangle([460, 380, 820, 470], fill=(235, 220, 190))
write_bg(im, os.path.join(out, "bg", "park.bin"))

def person(hair, shirt, mouth):
    s = Image.new("RGBA", (400, 960), (0, 0, 0, 0)); d = ImageDraw.Draw(s)
    d.polygon([(90, 960), (140, 400), (260, 400), (310, 960)], fill=shirt)
    d.ellipse([110, 100, 290, 330], fill=(255, 225, 200))
    d.pieslice([95, 70, 305, 340], 180, 360, fill=hair)
    d.rectangle([95, 200, 120, 400], fill=hair); d.rectangle([280, 200, 305, 400], fill=hair)
    d.ellipse([150, 210, 175, 240], fill=(40, 30, 30)); d.ellipse([225, 210, 250, 240], fill=(40, 30, 30))
    if mouth == "smile": d.arc([160, 250, 240, 310], 20, 160, fill=(150, 60, 60), width=6)
    else: d.line([(170, 285), (230, 285)], fill=(150, 60, 60), width=6)
    return s
write_spr(person((110, 60, 140), (240, 240, 250), "calm"),  os.path.join(out, "spr", "ren_calm.bin"))
write_spr(person((110, 60, 140), (240, 240, 250), "smile"), os.path.join(out, "spr", "ren_smile.bin"))
write_spr(person((40, 90, 70), (250, 200, 90), "calm"),     os.path.join(out, "spr", "kei_calm.bin"))
write_spr(person((40, 90, 70), (250, 200, 90), "smile"),    os.path.join(out, "spr", "kei_smile.bin"))

# original 8-second loop, 16-bit mono 22050 Hz
notes = [262, 330, 392, 330, 294, 349, 440, 349, 262, 330, 392, 523, 440, 392, 330, 294]
pcm = bytearray()
for n in notes:
    for i in range(int(22050 * 0.5)):
        t = i / 22050; env = max(0.0, 1 - i / 11025) * 0.8 + 0.2
        v = 2 * abs(2 * ((t * n) % 1) - 1) - 1
        pcm += struct.pack("<h", int(v * env * 6000))
open(os.path.join(out, "mus", "calm.raw"), "wb").write(pcm)

words = "lantern,river,whisper,thunder,velvet,ember,orchid,static,paper,sunrise,ocean,shadow,marble,echo,breeze,ribbon,crystal,autumn,candle,harbor,meadow,silver,puzzle,cinder,feather,mirror,garden,comet,drift,lullaby".split(",")
rows = [f"{w},{(i*3)%5+1},{(i*7)%5+1},{(i*5)%5+1}" for i, w in enumerate(words)]
open(os.path.join(out, "poem.txt"), "w").write("\n".join(rows) + "\n")

open(os.path.join(out, "script.vns"), "w").write("""\
# Demo script for the DS VN Engine (original content).
label start
set trust 0
bg street
music calm
say |Evening on Lantern Street. The festival lights are just coming on.
show ren ren_calm 100
say Ren|You're late. I almost left without you.
show kei kei_calm 190
say Kei|Hey, don't be so hard on them. We only just got here ourselves.
choice
opt Sorry, the train was packed. | late_sorry
opt I wanted to see the lights come on. | late_lights
endchoice

label late_sorry
add trust 1
say Ren|Hmph. Fine. Apology accepted.
jump park_scene

label late_lights
add trust 2
show ren ren_smile
say Ren|...That's actually kind of sweet.
jump park_scene

label park_scene
bg park
show ren ren_calm 80
show kei kei_smile 176
say Kei|Before the fireworks: the festival poetry stand! Pick words and we'll see who you click with.
poem 5
shake 20 4
cmp sPoint >= nPoint ren_route
jump kei_route

label ren_route
add trust 1
say Ren|Your words felt a lot like mine, you know.
jump finale

label kei_route
say Kei|Ha! Your words felt a lot like mine.
jump finale

label finale
flash 30
if trust 3 warm_end
cmp trust >= 2 warm_end
jump cool_end

label warm_end
show ren ren_smile
say Ren|Thanks for coming tonight. Really.
say |The first fireworks bloom overhead. GOOD ENDING.
end

label cool_end
say Ren|Well. Maybe next year you'll be on time.
say |The fireworks start without you noticing. NORMAL ENDING.
end
""")
print("demo written")
