"""Generate the executable's menu labels with TH06's menu rasterizer."""
from pathlib import Path
from PIL import Image
import sys

sys.path.insert(0, str(Path(sys.argv[1]) / "tools"))
from render_ui_label import render_label
from ui_text_styles import label_settings

atlas = Image.new("RGBA", (256, 128))
for i, text in enumerate(["Check for Updates", "3DS Version", *"0123456789."]):
    style = "menu" if not i else "menu_row"
    tile, _, _ = render_label(text, sys.argv[2], sys.argv[3], **label_settings(style))
    if i < 2:
        atlas.paste(tile, (0, i * 36))
        print(text, tile.size)
    else:
        atlas.paste(tile, ((i - 2) % 8 * 32, 64 + (i - 2) // 8 * 32 + 27 - tile.height))
atlas.save(Path(__file__).with_name("labels.png"))
