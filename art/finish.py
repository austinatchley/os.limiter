"""Turns art/out into plugin/Resources/panel: adds shadows to the parts, and makes the flat surfaces.

  node render.js && python finish.py        needs numpy, scipy and pillow
"""
import glob
import os

import numpy as np
from PIL import Image
from scipy import ndimage

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "plugin", "Resources", "panel")
WIDTH, HEIGHT = 1172, 860   # the panel with the tuning table open
SCALE = 4                   # pixels per point in the frames that are cut into nine
blur = ndimage.gaussian_filter
random = np.random.default_rng(4)


def save(name, rgb, alpha=None, **options):
    layers = np.clip(rgb, 0, 1) if alpha is None else np.dstack([np.clip(rgb, 0, 1), np.clip(alpha, 0, 1)])
    Image.fromarray((layers * 255 + random.random(layers.shape[:2] + (1,)) * 0.99).astype(np.uint8)).save(
        os.path.join(OUT, name), **options)


def load(name):
    image = np.asarray(Image.open(os.path.join(HERE, "out", name + ".png")), dtype=float) / 255
    return image[..., :3], image[..., 3]


def over(rgb, alpha, shadow):
    """The part over its black shadow."""
    total = alpha + shadow * (1 - alpha)
    return rgb * (alpha / np.maximum(total, 1e-6))[..., None], total


def knobs(kind, size):
    """All turns of the grip side by side."""
    frames = []
    for i in range(len(glob.glob(os.path.join(HERE, "out", kind + "-*.png")))):
        rgb, alpha = load(f"{kind}-{i}")
        n = len(alpha)
        contact = blur(alpha, n * 0.012)
        cast = blur(ndimage.shift(alpha, (n * 0.055, n * 0.012), order=1), n * 0.035)
        rgb, alpha = over(rgb, alpha, np.clip(0.75 * contact + 0.6 * cast, 0, 0.9))
        frame = Image.fromarray((np.dstack([rgb, alpha]) * 255).astype(np.uint8))
        frames.append(frame.resize((size, size), Image.LANCZOS))
    strip = Image.new("RGBA", (size * len(frames), size))
    for i, frame in enumerate(frames):
        strip.paste(frame, (i * size, 0))
    strip.save(os.path.join(OUT, f"knob-{kind}.png"), optimize=True)


def keys():
    for state in ("up", "down", "lit"):
        rgb, alpha = load("key-" + state)
        slot = rounded(alpha.shape, 6, 26)   # the dark gap around the cap
        rgb, alpha = over(rgb, alpha, np.clip(0.95 * np.clip(0.5 - slot, 0, 1), 0, 1))
        picture = Image.fromarray((np.dstack([rgb, alpha]) * 255).astype(np.uint8))
        picture.resize((780, 156), Image.LANCZOS).save(os.path.join(OUT, f"key-{state}.png"), optimize=True)


def rounded(shape, inset, radius):
    """Distance in pixels to the edge of a rounded rectangle, negative inside."""
    h, w = shape
    y, x = np.mgrid[0:h, 0:w] + 0.5
    qx = np.abs(x - w / 2) - (w / 2 - inset - radius)
    qy = np.abs(y - h / 2) - (h / 2 - inset - radius)
    return np.hypot(np.maximum(qx, 0), np.maximum(qy, 0)) + np.minimum(np.maximum(qx, qy), 0) - radius


def slopes(distance):
    gy, gx = np.gradient(distance)
    return gx, gy


def panel():
    """A plate milled into the faceplate: a bright lower lip, a shadow under the upper one."""
    d = rounded((60 * SCALE, 60 * SCALE), 3 * SCALE, 8 * SCALE)
    gx, gy = slopes(d)
    wall = np.exp(-((d - 1.0) / 3.2) ** 2)                      # the slope down to the floor
    lit = np.clip(gy * 0.9 + gx * 0.25, 0, 1) * wall * 0.34     # it faces the light at the bottom right
    dark = np.clip(-gy * 0.9 - gx * 0.25, 0, 1) * wall * 0.85
    inside = np.clip(0.5 - d, 0, 1)
    under = np.exp(np.minimum(d, 0) / 9) * np.clip(-gy + 0.15, 0, 1) * inside * 0.42   # shadow of the upper edge
    alpha = np.clip(inside * 0.36 + dark + under, 0, 0.95)
    total = np.clip(alpha + lit, 0, 1)
    save("panel.png", np.repeat((lit / np.maximum(total, 1e-6))[..., None], 3, 2) * [0.93, 0.98, 1], total, optimize=True)


def display():
    """A deep window with glass over it."""
    d = rounded((40 * SCALE, 40 * SCALE), 3 * SCALE, 5 * SCALE)
    gx, gy = slopes(d)
    inside = np.clip(0.5 - d, 0, 1)
    bezel = np.exp(-((d - 3) / 3.0) ** 2) * (1 - inside)
    light = np.clip(gy * 0.9 + gx * 0.2, 0, 1) * bezel * 0.42
    dark = np.clip(-gy, 0, 1) * bezel * 0.9
    glass = np.array([0.020, 0.026, 0.028])
    edge = np.exp(-((d + 5) / 2.2) ** 2) * np.clip(gy * 0.8 - gx * 0.2, 0, 1) * 0.10   # the rim of the glass
    rgb = glass * inside[..., None] + edge[..., None] + light[..., None] * [0.93, 0.98, 1]
    total = np.clip(inside + dark + light, 0, 1)
    save("display.png", rgb / np.maximum(total, 1e-6)[..., None], total, optimize=True)


def screw():
    n = 256
    y, x = (np.mgrid[0:n, 0:n] + 0.5) / n * 2 - 1
    r, angle = np.hypot(x, y), np.arctan2(y, x)
    head = np.clip((0.72 - r) * n / 2, 0, 1)
    sheen = 0.5 + 0.5 * np.cos(2 * (angle - 0.9))
    metal = 0.40 + 0.34 * sheen ** 3 + 0.025 * blur(random.normal(size=(n, n)), 0.8)
    rim = np.exp(-((r - 0.68) / 0.035) ** 2)
    metal += rim * np.clip(-y * 0.9 - x * 0.4, -0.25, 1) * 0.45
    q = np.radians(24)                                          # the hexagonal socket
    socket = np.max([np.abs(x * np.cos(q + k * np.pi / 3) + y * np.sin(q + k * np.pi / 3)) for k in range(3)], 0) - 0.31
    hole = np.clip(-socket * n / 2, 0, 1)
    metal = metal * (1 - hole) + hole * (0.012 + 0.10 * np.clip((y + 0.1) * 1.6, 0, 1))
    metal += np.exp(-((socket - 0.02) / 0.02) ** 2) * np.clip(y * 1.4, 0, 1) * 0.25
    shadow = np.clip((0.86 - np.hypot(x, y - 0.05)) * 5, 0, 1) * 0.8
    rgb, alpha = over(np.repeat(metal[..., None], 3, 2) * [0.95, 1, 1.03], head, shadow)
    Image.fromarray((np.dstack([np.clip(rgb, 0, 1), alpha]) * 255).astype(np.uint8)).resize(
        (96, 96), Image.LANCZOS).save(os.path.join(OUT, "screw.png"), optimize=True)


def faceplate():
    """Brushed, dark anodised aluminium at 2 pixels per point, under a wide soft light."""
    h, w = 2 * HEIGHT, 2 * WIDTH
    y, x = np.mgrid[0:h, 0:w]
    x, y = x / w, y / (2 * 524)                                 # y is 1 at the bottom of the closed panel
    grain = sum(k * ndimage.gaussian_filter1d(random.normal(size=(h, w)), length, axis=1) * np.sqrt(length)
                for k, length in ((0.5, 6), (0.7, 40), (0.9, 260)))
    grain /= grain.std()
    light = 0.205 - 0.075 * np.clip(y, 0, 1.7) ** 0.8
    light += 0.085 * np.exp(-((x - 0.30 - 0.10 * y) / 0.24) ** 2) * np.exp(-np.maximum(y, 0) * 1.3)
    light += 0.040 * np.exp(-((x - 0.92) / 0.14) ** 2) * np.exp(-y)
    plate = light * (1 + 0.085 * grain)
    save("faceplate.jpg", plate[..., None] * [0.92, 1.0, 1.09], quality=88)


if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    knobs("small", 256)
    knobs("large", 640)
    keys()
    panel()
    display()
    screw()
    faceplate()
    for name in sorted(os.listdir(OUT)):
        print(name, os.path.getsize(os.path.join(OUT, name)) // 1024, "KB")
