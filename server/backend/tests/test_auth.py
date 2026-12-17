from occ_server import auth


def test_password_round_trip() -> None:
    stored = auth.hash_password("una clave larga")
    assert stored.startswith("scrypt$")
    assert auth.verify_password("una clave larga", stored)
    assert not auth.verify_password("otra clave", stored)


def test_same_password_gets_different_salt() -> None:
    assert auth.hash_password("una clave larga") != auth.hash_password("una clave larga")


def test_malformed_hash_is_rejected() -> None:
    assert not auth.verify_password("x", "no-es-un-hash")
    assert not auth.verify_password("x", "bcrypt$1$2$3$00$00")


def test_setup_code_ignores_case_spaces_and_dash() -> None:
    code = auth.new_setup_code()
    assert len(code) == 9 and code[4] == "-"
    stored = auth.hash_code(code)
    assert auth.code_matches(code.lower().replace("-", " "), stored)
    assert not auth.code_matches("AAAA-AAAA", stored)
    assert not auth.code_matches(code, None)
