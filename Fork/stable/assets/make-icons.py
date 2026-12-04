"""Draws Oxide's icons: oxide.ico (the launcher's, with every size Windows asks for), oxide.png (the stable app's
windows) and oxide-private.png (its private windows). A rust-coloured disc with a ring, drawn large and scaled down.

    python Fork/stable/assets/make-icons.py
"""

import pathlib

from PIL import Image, ImageDraw, ImageFilter

HERE = pathlib.Path(__file__).resolve().parent
CANVAS = 1024


def radial_disc(inner, outer):
    """A disc whose colour runs from `inner` at the upper left to `outer` at the rim."""
    disc = Image.new("RGBA", (CANVAS, CANVAS), (0, 0, 0, 0))
    pixels = disc.load()
    centre_x, centre_y, radius = CANVAS * 0.5, CANVAS * 0.5, CANVAS * 0.47
    light_x, light_y = CANVAS * 0.36, CANVAS * 0.32
    for y in range(CANVAS):
        for x in range(CANVAS):
            if (x - centre_x) ** 2 + (y - centre_y) ** 2 > radius**2:
                continue
            distance = ((x - light_x) ** 2 + (y - light_y) ** 2) ** 0.5 / (radius * 1.55)
            t = min(1.0, distance)
            pixels[x, y] = tuple(int(inner[i] + (outer[i] - inner[i]) * t) for i in range(3)) + (255,)
    return disc


def icon(inner, outer, ring, spark):
    image = radial_disc(inner, outer)
    draw = ImageDraw.Draw(image)
    # The ring: an O, slightly above centre, with a gap at the lower right where a spark sits.
    box = [CANVAS * 0.25, CANVAS * 0.23, CANVAS * 0.75, CANVAS * 0.73]
    draw.arc(box, start=-20, end=300, fill=ring, width=int(CANVAS * 0.11))
    spark_centre = (CANVAS * 0.715, CANVAS * 0.655)
    spark_radius = CANVAS * 0.062
    draw.ellipse(
        [spark_centre[0] - spark_radius, spark_centre[1] - spark_radius, spark_centre[0] + spark_radius, spark_centre[1] + spark_radius],
        fill=spark,
    )
    # A soft shadow under the disc, so it reads on light and dark taskbars alike.
    shadow = Image.new("RGBA", (CANVAS, CANVAS), (0, 0, 0, 0))
    ImageDraw.Draw(shadow).ellipse([CANVAS * 0.04, CANVAS * 0.06, CANVAS * 0.96, CANVAS * 0.98], fill=(0, 0, 0, 90))
    shadow = shadow.filter(ImageFilter.GaussianBlur(CANVAS * 0.02))
    return Image.alpha_composite(shadow, image)


def main():
    stable = icon(inner=(240, 134, 74), outer=(150, 48, 18), ring=(255, 250, 244, 255), spark=(255, 214, 140, 255))
    private = icon(inner=(72, 70, 88), outer=(22, 22, 30), ring=(240, 134, 74, 255), spark=(255, 214, 140, 255))
    stable.resize((256, 256), Image.LANCZOS).save(HERE / "oxide.png", optimize=True)
    private.resize((256, 256), Image.LANCZOS).save(HERE / "oxide-private.png", optimize=True)
    sizes = [(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)]
    stable.resize((256, 256), Image.LANCZOS).save(HERE / "oxide.ico", sizes=sizes)


if __name__ == "__main__":
    main()
