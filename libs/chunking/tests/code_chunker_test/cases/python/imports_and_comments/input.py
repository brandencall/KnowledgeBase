# Module comment.
from __future__ import annotations

import os
import sys
from pathlib import Path


# Normalize a name.
def normalize(name: str) -> str:
    # Strip whitespace.
    return name.strip()


@trace
def wrapped(value):
    return value
