"""Data models for the shop."""
import json
from dataclasses import dataclass


class Base:
    def save(self):
        return json.dumps(self.__dict__)


class User(Base):
    """A customer."""

    def __init__(self, name: str):
        self.name = name

    def greet(self) -> str:
        return format_name(self.name)


def format_name(name):
    # NOTE: names are trimmed before display
    return name.strip().title()
