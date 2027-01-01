from pkg.service import create_user


def test_create_user():
    u = create_user("ana")
    assert u.name == "ana"
