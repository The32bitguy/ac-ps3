#!/usr/bin/env python3
"""make-xmb-art.py: turn three source images into the PS3's XMB graphics.

    make-xmb-art.py <art folder> <output folder>

The art folder holds (any of; each is optional):
  background.*   any size, scaled and cropped to PIC1.PNG (1920x1080)
  icon.*         any size, fitted into ICON0.PNG (320x176, transparent)
  title.*        any size, fitted into PIC0.PNG (1000x560, transparent)

An opaque white background around the icon (white connected to the image's
edges) is made transparent; white inside the picture is kept.  The title gets
a soft light outline so dark lettering stays readable over a dark background.
Only Pillow is needed.  The art is not part of this repository.
"""
import glob
import os
import sys

from PIL import Image, ImageDraw, ImageFilter


def find(folder, stem):
    for p in sorted(glob.glob(os.path.join(folder, stem + ".*"))):
        return p
    return None


def fit(im, w, h):
    s = min(w / im.width, h / im.height)
    return im.resize((max(1, round(im.width * s)), max(1, round(im.height * s))), Image.LANCZOS)


def cover(im, w, h):
    s = max(w / im.width, h / im.height)
    im = im.resize((round(im.width * s), round(im.height * s)), Image.LANCZOS)
    x, y = (im.width - w) // 2, (im.height - h) // 2
    return im.crop((x, y, x + w, y + h))


def clear_edge_white(im, tol=40):
    """Make near-white pixels connected to the border transparent."""
    im = im.convert("RGBA")
    key = (255, 0, 255, 0)
    rgb = im.convert("RGB")
    for x, y in ((0, 0), (im.width - 1, 0), (0, im.height - 1), (im.width - 1, im.height - 1)):
        r, g, b = rgb.getpixel((x, y))
        if min(r, g, b) >= 255 - tol:
            ImageDraw.floodfill(rgb, (x, y), (255, 0, 255), thresh=tol)
    out = im.copy()
    px, src = out.load(), rgb.load()
    for y in range(im.height):
        for x in range(im.width):
            if src[x, y] == (255, 0, 255):
                px[x, y] = key
    return out


def centred(canvas_size, im):
    c = Image.new("RGBA", canvas_size, (0, 0, 0, 0))
    c.alpha_composite(im, ((canvas_size[0] - im.width) // 2, (canvas_size[1] - im.height) // 2))
    return c


def outlined(im, radius=5, colour=(255, 255, 255), strength=200):
    a = im.getchannel("A").filter(ImageFilter.MaxFilter(radius * 2 + 1)).filter(ImageFilter.GaussianBlur(radius / 2))
    a = a.point(lambda v: min(255, v * strength // 255))
    halo = Image.new("RGBA", im.size, colour + (0,))
    halo.putalpha(a)
    halo.alpha_composite(im)
    return halo


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, dst = sys.argv[1], sys.argv[2]
    made = []
    p = find(src, "background")
    if p:
        cover(Image.open(p).convert("RGB"), 1920, 1080).save(os.path.join(dst, "PIC1.PNG"), optimize=True)
        made.append("PIC1.PNG")
    p = find(src, "icon")
    if p:
        im = clear_edge_white(Image.open(p)).crop(None)
        bbox = im.getchannel("A").getbbox()
        if bbox:
            im = im.crop(bbox)
        centred((320, 176), fit(im, 300, 168)).save(os.path.join(dst, "ICON0.PNG"), optimize=True)
        made.append("ICON0.PNG")
    p = find(src, "title")
    if p:
        im = clear_edge_white(Image.open(p))
        bbox = im.getchannel("A").getbbox()
        if bbox:
            im = im.crop(bbox)
        im = fit(im, 940, 500)
        im = outlined(centred((im.width + 30, im.height + 30), im))
        centred((1000, 560), fit(im, 1000, 560)).save(os.path.join(dst, "PIC0.PNG"), optimize=True)
        made.append("PIC0.PNG")
    print("xmb art: " + (" ".join(made) if made else "none"))


if __name__ == "__main__":
    main()
