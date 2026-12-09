"""Write a standalone copy of the player as a new HTML file."""

import base64
import json
import re
import sys
from pathlib import Path


def embed_tracks(match):
    tracks = json.loads(match[1])
    encoded = []
    for track in tracks:
        data = (Path(__file__).parent / track).read_bytes()
        encoded.append("data:audio/mpeg;base64," + base64.b64encode(data).decode("ascii"))
    return ", songs=" + json.dumps(encoded) + ";</script>"


if __name__ == "__main__":
    import argparse

    parser = argparse.ArgumentParser(description="Build a standalone offline player.")
    parser.add_argument("output", type=Path, help="New HTML file to create")
    destination = parser.parse_args().output
    html = Path(__file__).with_name("index.html").read_text(encoding="utf-8")
    html, count = re.subn(r", songs=(\[[^\]]*\]);</script>", embed_tracks, html)
    if count != 1:
        sys.exit("Expected one demo track list in index.html")
    with destination.open("x", encoding="utf-8") as output:
        output.write(html)
