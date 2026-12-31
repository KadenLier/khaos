"""Build the optional CC0 material array. Python 3 and Pillow 13.0.0."""
from hashlib import sha256
from io import BytesIO
from pathlib import Path
import sys
from PIL import Image

LAYERS = (
    "wood_peeling_paint_weathered",
    "damaged_plaster",
    "wood_floor_worn",
    "rough_wood",
    "rusty_metal_sheet",
    "brick_wall_005",
    "old_wood_floor",
    "worn_tile_floor",
    "rough_plaster_broken",
    "leaves_forest_ground",
    "leafy_grass",
    "gravelly_sand",
)
HERE = Path(__file__).resolve().parent


def load(folder, name, channel):
    with Image.open(folder / f"{name}-{channel}.jpg") as source:
        if source.size != (1024, 1024):
            raise ValueError(f"Expected 1K {name} {channel}")
        return source.convert("RGB")


def mip_chain(image, fmt):
    for level in range(9):
        size = 1024 >> level
        mip = image.resize((size, size), Image.Resampling.LANCZOS)
        stream = BytesIO()
        mip.save(stream, format="DDS", pixel_format=fmt)
        header = 128 if fmt == "DXT5" else 148
        data = stream.getvalue()[header:]
        if len(data) != size * size:
            raise ValueError(f"Unexpected DDS layout for {fmt}")
        yield data


def build(folder):
    blocks = bytearray()
    for fmt in ("DXT5", "BC5"):
        for name in LAYERS:
            if fmt == "DXT5":
                image = load(folder, name, "Diffuse")
                image.putalpha(load(folder, name, "Rough").convert("L"))
            else:
                image = load(folder, name, "nor_dx")
            for data in mip_chain(image, fmt):
                blocks.extend(data)
    return blocks


if __name__ == "__main__":
    payload = build(Path(sys.argv[1]))
    dest = Path(sys.argv[2]) if len(sys.argv) > 2 else HERE / "finishes.bc"
    dest.write_bytes(payload)
    print(len(payload), sha256(payload).hexdigest())
