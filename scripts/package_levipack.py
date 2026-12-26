import json
import sys
import zipfile

library, output = sys.argv[1], sys.argv[2]
entry = "libVisualsRevamped.so"
manifest = {
    "type": "preload-native",
    "name": "Visuals Revamped",
    "author": "Electrocharge",
    "description": "Depth buffer test build",
    "version": "0.1.0",
    "entry": entry,
    "overwrite_files": [],
    "overwrite_folders": [],
}
with zipfile.ZipFile(output, "w", zipfile.ZIP_DEFLATED) as archive:
    archive.writestr("manifest.json", json.dumps(manifest, indent=2) + "\n")
    archive.write(library, entry)
