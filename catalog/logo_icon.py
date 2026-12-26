"""Makes src/UzCatalog.ico from the logo of Uzmi Games: the orange sign alone, without the words, which nobody could read at 16 pixels.

    python Toolbox/catalog/logo_icon.py [LOGO.png]
"""
import sys
from pathlib import Path

from PIL import Image

logo = Image.open(sys.argv[1] if len(sys.argv) > 1 else "G:/UzmiGames/Assets/logo_uzmi_2023.png").convert("RGBA")
pixels = logo.load()
for y in range(logo.height):                      # the words are white: only the orange stays
    for x in range(logo.width):
        r, g, b, a = pixels[x, y]
        if b > 120 or y > 640:
            pixels[x, y] = (r, g, b, 0)
sign = logo.crop(logo.getchannel("A").point(lambda a: 255 * (a > 16)).getbbox())
side = max(sign.size)
square = Image.new("RGBA", (side, side), (0, 0, 0, 0))
square.paste(sign, ((side - sign.width) // 2, (side - sign.height) // 2))
sizes = [256, 128, 64, 48, 32, 24, 20, 16]
pictures = [square.resize((s, s), Image.LANCZOS) for s in sizes]
pictures[0].save(Path(__file__).parent / "src/UzCatalog.ico", sizes=[(s, s) for s in sizes], append_images=pictures[1:])
