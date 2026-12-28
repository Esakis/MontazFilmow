"""Inspect one static NASA astronaut photograph from scikit-image 0.24.0.

Source: https://scikit-image.org/docs/0.24.x/api/skimage.data.html#skimage.data.astronaut
The photograph is in the public domain; this probe does not create video.
"""
import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("mode", choices=("prepare", "inspect"))
    parser.add_argument("image", type=Path)
    parser.add_argument("raw", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    image = Image.open(args.image).convert("RGB")
    if args.mode == "prepare":
        rgb = np.asarray(image.resize((192, 192), Image.Resampling.BILINEAR), dtype=np.float32)
        np.ascontiguousarray(((rgb / 255.0 - 0.5) / 0.5).transpose(2, 0, 1)).tofile(args.raw)
        return
    scores = np.fromfile(args.raw, dtype=np.float32).reshape(2, 192, 192)
    if not np.isfinite(scores).all():
        raise ValueError("non-finite scores")
    mask = (scores[1] > scores[0]).astype(np.uint8)
    image_mask = Image.fromarray(mask * 255).resize(image.size, Image.Resampling.NEAREST)
    image_mask.save(args.output)
    points = {"helmet": (255, 100), "torso": (265, 300), "background_corner": (10, 10),
              "background_right": (495, 250)}
    values = {name: int(image_mask.getpixel(point)) for name, point in points.items()}
    print(json.dumps({"input_size": list(image.size), "mask_shape": list(mask.shape),
                      "foreground_fraction": float(mask.mean()), "samples": values}, ensure_ascii=False))
    if values["helmet"] != 255 or values["torso"] != 255 or values["background_corner"] != 0:
        raise ValueError("unexpected foreground/background")


if __name__ == "__main__":
    main()
