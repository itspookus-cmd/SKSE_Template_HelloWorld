"""Makes the three glow textures for the seam effect as uncompressed .dds files.

All textures are white; the alpha channel holds the glow shape. The plugin
tints them with each tier's color.
"""
import struct
import sys
from pathlib import Path

import numpy as np


def gauss(x, center, width):
    return np.exp(-((x - center) / width) ** 2)


def band(w=32, h=128):
    # Rows go top (v=0) to bottom (v=1). Bright thin core line + soft halo.
    v = (np.arange(h) + 0.5) / h
    # Softer than before: a gentle core that melts into a wide halo.
    profile = np.clip(0.8 * gauss(v, 0.5, 0.045) + 0.5 * gauss(v, 0.5, 0.13) + 0.22 * gauss(v, 0.5, 0.3), 0, 1)
    return np.tile(profile[:, None], (1, w))


def ray(w=64, h=256):
    # Rays: base at the bottom (v=1), fading out toward the top (v=0).
    u = (np.arange(w) + 0.5) / w
    v = (np.arange(h) + 0.5) / h
    up = 1.0 - v  # 0 at the base, 1 at the top
    across = gauss(u, 0.5, 0.26)
    along = (1.0 - up) ** 1.8 * np.clip(up / 0.05, 0, 1)
    return np.clip(0.45 * along[:, None] * across[None, :], 0, 1)


def flare(w=128, h=32):
    # Horizontal streak: bright at the chest corner (u=0), fading to the tip (u=1).
    u = (np.arange(w) + 0.5) / w
    v = (np.arange(h) + 0.5) / h
    vertical = np.clip(0.8 * gauss(v, 0.5, 0.07) + 0.35 * gauss(v, 0.5, 0.25), 0, 1)
    along = (1.0 - u) ** 2.6
    return np.clip(0.8 * vertical[:, None] * along[None, :], 0, 1)


def streaks(u, seed):
    """Fine vertical streaks that wrap around seamlessly (whole-number frequencies)."""
    rng = np.random.default_rng(seed)
    total = np.zeros_like(u)
    weight = 0.0
    for freq, amp in ((3, 1.0), (5, 0.8), (9, 0.6), (14, 0.5), (23, 0.35), (37, 0.25), (59, 0.15)):
        total += amp * (0.5 + 0.5 * np.sin(2 * np.pi * freq * u + rng.uniform(0, 2 * np.pi)))
        weight += amp
    total /= weight
    return np.clip((total - 0.25) / 0.6, 0, 1) ** 1.6


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0, 1)
    return t * t * (3 - 2 * t)


def aurora(w=256, h=256, seed=1, start=0.0, peak=0.12, reach=0.75, strength=0.75):
    """An aurora curtain: streaks that are brightest near the bottom and fade upward,
    with a wavy top edge. Rows go top (v=0) to bottom (v=1); u wraps around."""
    u = (np.arange(w) + 0.5) / w
    v = (np.arange(h) + 0.5) / h
    up = 1.0 - v[:, None]                          # 0 at the bottom, 1 at the top
    s = streaks(u, seed)[None, :]
    wave = streaks(u, seed + 100)[None, :]          # how high each streak reaches
    top = reach * (0.55 + 0.45 * wave)
    rise = smoothstep(start, start + peak, up)      # soft start at the bottom
    fade = np.exp(-np.maximum(up - start - peak, 0) ** 2 / np.maximum(top, 0.05) ** 2 * 2.2)
    alpha = strength * rise * fade * (0.3 + 0.7 * s)
    return np.clip(alpha, 0, 1)


def pool(size=128):
    """A soft round pool of light for the floor: bright in the middle, fading smoothly out."""
    c = (np.arange(size) + 0.5) / size - 0.5
    r = np.sqrt(c[None, :] ** 2 + c[:, None] ** 2) / 0.5   # 0 in the middle, 1 at the edge
    return np.clip(0.85 * np.exp(-(r / 0.5) ** 2) * (1 - smoothstep(0.75, 1.0, r)), 0, 1)


def mip_chain(alpha):
    levels = [alpha]
    while min(levels[-1].shape) > 1:
        a = levels[-1]
        hh, ww = max(a.shape[0] // 2, 1), max(a.shape[1] // 2, 1)
        a = a[: hh * 2, : ww * 2] if a.shape[0] > 1 and a.shape[1] > 1 else a
        if a.shape[0] >= 2 and a.shape[1] >= 2:
            a = a.reshape(hh, 2, ww, 2).mean(axis=(1, 3))
        elif a.shape[0] >= 2:
            a = a.reshape(hh, 2, a.shape[1]).mean(axis=1)
        else:
            a = a.reshape(a.shape[0], ww, 2).mean(axis=2)
        levels.append(a)
    return levels


def write_dds(path, alpha):
    """Uncompressed 32-bit BGRA .dds (white color, alpha = glow), with mipmaps."""
    levels = mip_chain(alpha)
    h, w = alpha.shape
    DDSD_CAPS, DDSD_HEIGHT, DDSD_WIDTH, DDSD_PITCH, DDSD_PIXELFORMAT, DDSD_MIPMAPCOUNT = 0x1, 0x2, 0x4, 0x8, 0x1000, 0x20000
    flags = DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_MIPMAPCOUNT
    DDPF_ALPHAPIXELS, DDPF_RGB = 0x1, 0x40
    pixel_format = struct.pack("<II4sIIIII", 32, DDPF_RGB | DDPF_ALPHAPIXELS, b"\0\0\0\0", 32,
                               0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000)
    DDSCAPS_COMPLEX, DDSCAPS_TEXTURE, DDSCAPS_MIPMAP = 0x8, 0x1000, 0x400000
    header = struct.pack("<4sIIIIIII", b"DDS ", 124, flags, h, w, w * 4, 0, len(levels))
    header += b"\0" * 44 + pixel_format
    header += struct.pack("<IIIII", DDSCAPS_COMPLEX | DDSCAPS_TEXTURE | DDSCAPS_MIPMAP, 0, 0, 0, 0)
    assert len(header) == 128
    data = bytearray(header)
    for level in levels:
        a = np.round(np.clip(level, 0, 1) * 255).astype(np.uint8)
        bgra = np.empty(a.shape + (4,), np.uint8)
        bgra[..., 0:3] = 255
        bgra[..., 3] = a
        data += bgra.tobytes()
    Path(path).write_bytes(bytes(data))


if __name__ == "__main__":
    out = Path(sys.argv[1] if len(sys.argv) > 1 else ".")
    out.mkdir(parents=True, exist_ok=True)
    # One copy per tier. The game shares one glow material between models whose
    # textures match, which would make every tier take the same color.
    tiers = ["Legendary", "Epic", "Common"]
    for tier in tiers:
        write_dds(out / f"SeamBand{tier}.dds", band())
        write_dds(out / f"SeamRay{tier}.dds", ray())
        write_dds(out / f"SeamFlare{tier}.dds", flare())
        # Aurora: main curtain, and a fainter accent layer that starts higher up.
        write_dds(out / f"AuroraCurtain{tier}.dds", aurora(seed=1))
        write_dds(out / f"AuroraAccent{tier}.dds", aurora(seed=7, start=0.25, peak=0.2, reach=0.6, strength=0.55))
        write_dds(out / f"FloorPool{tier}.dds", pool())
    print(f"Saved {6 * len(tiers)} textures to", out)
