from pkg.models import User, format_name
from . import models


def create_user(name) -> User:
    user = User(name)
    user.save()
    return user


def shout(name):
    return format_name(name).upper()
