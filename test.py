import fastavro
import json

for fname in ["/tmp/ml.avro", "/tmp/manifest.avro"]:
    print(f"=== {fname} ===")
    with open(fname, "rb") as f:
        reader = fastavro.reader(f)
        print(json.dumps(reader.writer_schema, indent=2))
    print()
