# Record loading and normalization helpers.
from __future__ import annotations

import csv
import json
from pathlib import Path
from typing import Iterable


# Load records from a CSV file.
def load_records(path: str) -> list[dict[str, str]]:
    # Read rows as dictionaries.
    rows: list[dict[str, str]] = []
    with Path(path).open(newline="", encoding="utf-8") as handle:
        reader = csv.DictReader(handle)
        for row in reader:
            rows.append(dict(row))
    return rows


# Normalize a single record.
def normalize_record(record: dict[str, str]) -> dict[str, str]:
    # Trim whitespace and drop empty keys.
    cleaned: dict[str, str] = {}
    for key, value in record.items():
        name = key.strip()
        if not name:
            continue
        cleaned[name] = value.strip()
    return cleaned


# Normalize a batch of records.
def normalize_records(records: Iterable[dict[str, str]]) -> list[dict[str, str]]:
    # Apply normalization to each record.
    result: list[dict[str, str]] = []
    for record in records:
        result.append(normalize_record(record))
    return result


# Write records to a JSON file.
def write_records_json(path: str, records: list[dict[str, str]]) -> None:
    # Persist with stable formatting.
    payload = {"count": len(records), "records": records}
    with Path(path).open("w", encoding="utf-8") as handle:
        json.dump(payload, handle, indent=2)
        handle.write("\n")
