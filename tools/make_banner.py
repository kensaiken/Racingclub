"""Racing Club+ v2.9 banner, same family as banner_racing_club_v2.8.png (1600x900)."""
import sys
from PIL import Image, ImageDraw, ImageFont, ImageFilter

LOGO, OUT = sys.argv[1:3]
F = 'C:/Windows/Fonts/'
W, H = 1600, 900
S = 2   # drawn at 2x, scaled down at the end (smooth edges)
def font(n, s): return ImageFont.truetype(F + n, s * S)
def P(*v): return tuple(int(a * S) for a in v)

im = Image.new('RGBA', (W * S, H * S), (246, 249, 255, 255))
d = ImageDraw.Draw(im)
# background: soft diagonal stripes on the right, blue bars top and bottom
st = Image.new('RGBA', im.size, (0, 0, 0, 0))
sd = ImageDraw.Draw(st)
for k in range(9):
    x = 1020 + k * 95
    sd.polygon([P(x, 0), P(x + 46, 0), P(x - 474, 900), P(x - 520, 900)], fill=(170, 200, 255, 60))
im.alpha_composite(st)
d.rectangle(P(0, 0, W, 14), fill=(20, 110, 240))
d.rectangle(P(0, H - 14, W, H), fill=(20, 110, 240))


def text(xy, s, fnt, fill, anchor='la', outline=None, ow=0, shadow=None, off=(0, 0), blur=0):
    if shadow:
        lay = Image.new('RGBA', im.size, (0, 0, 0, 0))
        ImageDraw.Draw(lay).text(P(xy[0] + off[0], xy[1] + off[1]), s, font=fnt, fill=shadow, anchor=anchor, stroke_width=ow * S, stroke_fill=shadow)
        im.alpha_composite(lay.filter(ImageFilter.GaussianBlur(blur * S)) if blur else lay)
    ImageDraw.Draw(im).text(P(*xy), s, font=fnt, fill=fill, anchor=anchor, stroke_width=ow * S, stroke_fill=outline or fill)


def shadowed_round(box, r, fill, sh=(0, 40, 120, 70), off=8, blur=14, outline=None, ow=0):
    lay = Image.new('RGBA', im.size, (0, 0, 0, 0))
    ImageDraw.Draw(lay).rounded_rectangle(P(box[0], box[1] + off, box[2], box[3] + off), r * S, fill=sh)
    im.alpha_composite(lay.filter(ImageFilter.GaussianBlur(blur * S)))
    ImageDraw.Draw(im).rounded_rectangle(P(*box), r * S, fill=fill, outline=outline, width=ow * S)


def vgrad_round(box, r, top, bot, outline=None, ow=0):
    x0, y0, x1, y1 = P(*box)
    g = Image.new('RGBA', (x1 - x0, y1 - y0))
    gd = ImageDraw.Draw(g)
    for y in range(g.height):
        t = y / max(g.height - 1, 1)
        gd.line([(0, y), (g.width, y)], fill=tuple(int(top[i] + (bot[i] - top[i]) * t) for i in range(3)) + (255,))
    m = Image.new('L', g.size, 0)
    ImageDraw.Draw(m).rounded_rectangle((0, 0, g.width - 1, g.height - 1), r * S, fill=255)
    im.paste(g, (x0, y0), m)
    if outline: ImageDraw.Draw(im).rounded_rectangle((x0, y0, x1, y1), r * S, outline=outline, width=ow * S)


# logo card
logo = Image.open(LOGO).convert('RGBA').resize(P(450, 450), Image.LANCZOS)
im.alpha_composite(logo, P(95, 150))

# title
text((600, 255), 'Racing Club+', font('ariblk.ttf', 118), (22, 112, 245), anchor='ls', outline=(10, 40, 120), ow=4,
     shadow=(0, 30, 100, 150), off=(5, 7), blur=3)
# v2.9 key + NEW VERSION
lay = Image.new('RGBA', im.size, (0, 0, 0, 0))
ImageDraw.Draw(lay).rounded_rectangle(P(600, 300 + 9, 905, 455 + 9), 26 * S, fill=(0, 30, 100, 110))
im.alpha_composite(lay.filter(ImageFilter.GaussianBlur(8 * S)))
vgrad_round((600, 300, 905, 455), 26, (70, 160, 255), (0, 70, 205), outline=(10, 40, 120), ow=5)
text((752, 380), 'v2.9', font('ariblk.ttf', 104), (255, 255, 255), anchor='mm', shadow=(0, 25, 90, 160), off=(3, 4), blur=2)
text((945, 372), '¡NUEVA VERSIÓN!', font('seguibl.ttf', 62), (16, 33, 80), anchor='ls')
text((947, 430), 'NEW VERSION OUT NOW', font('segoeuib.ttf', 34), (30, 110, 240), anchor='ls')

# what's new (two short lines, ES / EN)
def mixed(y, parts, size):
    x = 600
    for s, bold in parts:
        f = font('segoeuib.ttf' if bold else 'segoeui.ttf', size)
        text((x, y), s, f, (16, 33, 80) if bold else (75, 85, 105), anchor='ls')
        x += ImageDraw.Draw(im).textlength(s, font=f) / S
mixed(530, [('120 fps ', True), ('estables · ', False), ('-20 % ', True), ('de CPU · ', False), ('Actualizar ', True), ('con un clic', False)], 36)
mixed(580, [('Stable ', False), ('120 fps', True), (' · ', False), ('20 % less ', True), ('CPU · ', False), ('One-click ', True), ('updates', False)], 32)

# bottom pill: free for everyone (green) + what Patreon is for
shadowed_round((270, 680, 1330, 790), 55, (24, 160, 90, 255), sh=(0, 80, 40, 90))
vgrad_round((270, 680, 1330, 790), 55, (46, 196, 112), (16, 140, 76))
text((800, 735), 'GRATIS PARA TODOS  ·  FREE FOR EVERYONE', font('seguibl.ttf', 42), (255, 255, 255), anchor='mm',
     shadow=(0, 70, 30, 140), off=(2, 3), blur=1)
text((800, 838), 'Patreon: mantenimiento de los servidores online  ·  upkeep of the online servers', font('segoeui.ttf', 28),
     (90, 100, 120), anchor='mm')

im.convert('RGB').resize((W, H), Image.LANCZOS).save(OUT, optimize=True)
print('ok')
