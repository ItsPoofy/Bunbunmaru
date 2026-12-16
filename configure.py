"""Compile game settings and tiled labels into the executable."""
import json
import sys
import zlib
from pathlib import Path
from PIL import Image

config = json.loads(Path(sys.argv[1]).read_text())
image = Image.open(Path(__file__).with_name("labels.png"))
raw = bytearray()
for y in range(0, 128, 8):
    for x in range(0, 256, 8):
        for i in range(64):
            dx = (i & 1) + ((i >> 1) & 2) + ((i >> 2) & 4)
            dy = ((i >> 1) & 1) + ((i >> 2) & 2) + ((i >> 3) & 4)
            raw.extend(reversed(image.getpixel((x + dx, y + dy))))
with Path(sys.argv[2]).open("w") as output:
    output.write('#pragma once\n#include "bunbunmaru.hpp"\nnamespace Bunbunmaru {\n')
    output.write('inline constexpr const char *assets[] = {' + ','.join(map(json.dumps, config['assets'])) + '};\n')
    output.write('inline constexpr Game settings = {"%(game)s", "%(repository)s", "%(version)s", %(format)d, %(title)sULL, ' % config)
    output.write(sys.argv[3] + ', assets, sizeof(assets)/sizeof(*assets)};\n')
    output.write('inline constexpr unsigned char labels[] = {\n')
    data = zlib.compress(raw, 9)
    for i in range(0, len(data), 32):
        output.write(','.join(map(str, data[i:i + 32])) + ',\n')
    output.write('};\n}\n')
