import json
import struct
import sys


def encode_f64(value):
    # Carry the exact double bits through the guest ABI's four F32 components.
    bits = struct.unpack("<Q", struct.pack("<d", value))[0]
    return [(bits >> (16 * i)) & 0xFFFF for i in range(4)]


def main(template_path, metadata_path, output_path):
    with open(template_path, encoding="utf-8") as f:
        effect = json.load(f)
    with open(metadata_path, encoding="utf-8") as f:
        atlas = json.load(f)

    parameters = effect["parameters"]
    parameters["sprite_core_share"]["default"] = encode_f64(atlas["core_share"])
    for i, frame in enumerate(atlas["frames"]):
        centre_x, centre_y = frame["centre"]
        for name, value in (("centre_x", centre_x), ("centre_y", centre_y),
                            ("core", frame["core"]), ("reach", frame["reach"])):
            parameters[f"sprite_frame_{i}_{name}"]["default"] = encode_f64(value)

    with open(output_path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(effect, f, indent=2)
        f.write("\n")


if __name__ == "__main__":
    main(*sys.argv[1:])
