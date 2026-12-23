import os
import pytest
import requests

BASE_URL = os.getenv("GAME_BASE_URL", "http://127.0.0.1:8080").rstrip("/")
TIMEOUT = 3


def set_difficulty(payload: dict):
    return requests.post(f"{BASE_URL}/api/difficulty", json=payload, timeout=TIMEOUT)


def pick_slot(slot: int, coin_active: bool = False, coin_target: int = 0):
    payload = {"slot": slot}
    if coin_active:
        payload["coinActive"] = True
        payload["coinTarget"] = coin_target
    return requests.post(f"{BASE_URL}/api/pick", json=payload, timeout=TIMEOUT)


@pytest.fixture(autouse=True)
def reset_game():
    r = set_difficulty({"level": "easy"})
    assert r.status_code == 200
    yield


def _assert_state_shape(data: dict):
    required = {
        "userScore",
        "programScore",
        "userLimit",
        "programLimit",
        "gameOver",
        "gameStarted",
        "useOptimal",
        "suggestPending",
        "difficulty",
        "message",
        "modifiers",
    }
    assert required <= set(data.keys())
    assert set(data["modifiers"].keys()) == {"check", "cooldown", "suggest", "coin"}


def test_initial_state():
    r_state = requests.get(f"{BASE_URL}/api/state", timeout=TIMEOUT)
    assert r_state.status_code == 200
    data = r_state.json()
    _assert_state_shape(data)
    assert data["gameStarted"] is True
    assert data["gameOver"] is False
    assert data["userScore"] == 0
    assert data["programScore"] == 0
    assert data["modifiers"] == {"check": 0, "cooldown": 0, "suggest": 0, "coin": 0}


@pytest.mark.parametrize(
    "level,user_limit,prog_limit,use_optimal,diff_name",
    [
        ("easy", 30, 15, False, "Лёгкий"),
        ("medium", 30, 30, False, "Средний"),
        ("hard", 30, 45, True, "Сложный"),
    ],
)
def test_difficulty_presets(level, user_limit, prog_limit, use_optimal, diff_name):
    r = set_difficulty({"level": level})
    assert r.status_code == 200
    data = r.json()
    _assert_state_shape(data)
    assert data["userLimit"] == user_limit
    assert data["programLimit"] == prog_limit
    assert data["useOptimal"] is use_optimal
    assert data["difficulty"] == diff_name
    assert data["userScore"] == 0
    assert data["programScore"] == 0


def test_custom_difficulty_validation():
    r_ok = set_difficulty({
        "level": "custom",
        "userLimit": 10,
        "programLimit": 25,
        "useOptimal": True,
    })
    assert r_ok.status_code == 200
    data = r_ok.json()
    assert data["userLimit"] == 10
    assert data["programLimit"] == 25
    assert data["useOptimal"] is True
    assert data["difficulty"] == "Пользовательский"

    for bad in [
        {"level": "custom", "userLimit": 9, "programLimit": 20},
        {"level": "custom", "userLimit": 20, "programLimit": 9},
        {"level": "custom", "userLimit": -5, "programLimit": 20},
        {"level": "unknown"},
        {},
    ]:
        r_bad = set_difficulty(bad)
        assert r_bad.status_code == 400
        assert "error" in r_bad.json()


def test_modifiers_fail_when_empty_and_validate_slots():
    for bad_slot in [0, 4, -1]:
        r_chk = requests.post(
            f"{BASE_URL}/api/modifier/check",
            json={"slot": bad_slot},
            timeout=TIMEOUT,
        )
        assert r_chk.status_code == 400

    r_chk_empty = requests.post(
        f"{BASE_URL}/api/modifier/check",
        json={"slot": 1},
        timeout=TIMEOUT,
    )
    assert r_chk_empty.status_code == 400

    r_cd = requests.post(f"{BASE_URL}/api/modifier/cooldown", json={}, timeout=TIMEOUT)
    assert r_cd.status_code == 400

    r_sug = requests.post(f"{BASE_URL}/api/modifier/suggest", json={}, timeout=TIMEOUT)
    assert r_sug.status_code == 400

    r_coin = pick_slot(1, coin_active=True, coin_target=9)
    assert r_coin.status_code == 400


def test_pick_validation_and_scores_non_negative():
    for bad_slot in [0, 4, -1, None]:
        r = requests.post(f"{BASE_URL}/api/pick", json={"slot": bad_slot}, timeout=TIMEOUT)
        assert r.status_code == 400

    r = pick_slot(2)
    assert r.status_code == 200
    data = r.json()
    assert data["userPick"] == 2
    assert data["programPick"] in (1, 2, 3)
    assert data["programPick"] != 2
    assert data["userScore"] >= 0
    assert data["programScore"] >= 0
    assert data["result"] in ("continue", "win", "lose", "draw")


def test_game_loop_until_finish_and_restart_lock():
    finished_data = None
    for _ in range(150):
        r = pick_slot(1)
        assert r.status_code == 200
        data = r.json()
        assert data["userScore"] >= 0
        assert data["programScore"] >= 0
        if data["gameOver"] is True:
            finished_data = data
            break

    assert finished_data is not None, "Партия не завершилась за 150 ходов"
    assert finished_data["result"] in ("win", "lose", "draw")

    assert pick_slot(1).status_code == 400
    assert requests.post(f"{BASE_URL}/api/modifier/check", json={"slot": 1}, timeout=TIMEOUT).status_code == 400
    assert requests.post(f"{BASE_URL}/api/modifier/cooldown", json={}, timeout=TIMEOUT).status_code == 400
    assert requests.post(f"{BASE_URL}/api/modifier/suggest", json={}, timeout=TIMEOUT).status_code == 400

    r_restart = set_difficulty({"level": "medium"})
    assert r_restart.status_code == 200
    restarted = r_restart.json()
    assert restarted["gameOver"] is False
    assert restarted["userScore"] == 0
    assert restarted["programScore"] == 0


def test_farm_and_use_modifiers_when_dropped():
    got_check = got_cooldown = got_suggest = got_coin = False

    for _ in range(120):
        state = requests.get(f"{BASE_URL}/api/state", timeout=TIMEOUT).json()
        if state["gameOver"]:
            state = set_difficulty({"level": "hard"}).json()

        mods = state["modifiers"]
        if mods["check"] > 0 and not got_check:
            r = requests.post(f"{BASE_URL}/api/modifier/check", json={"slot": 2}, timeout=TIMEOUT)
            assert r.status_code == 200
            body = r.json()
            assert body["slot"] == 2
            assert body["modifiers"]["check"] == mods["check"] - 1
            got_check = True

        if mods["cooldown"] > 0 and not got_cooldown:
            prev_limit = state["userLimit"]
            r = requests.post(f"{BASE_URL}/api/modifier/cooldown", json={}, timeout=TIMEOUT)
            assert r.status_code == 200
            body = r.json()
            assert body["userLimit"] == prev_limit - 3
            assert body["modifiers"]["cooldown"] == mods["cooldown"] - 1
            got_cooldown = True
            if body["gameOver"]:
                continue

        if mods["suggest"] > 0 and not state["suggestPending"] and not got_suggest:
            r = requests.post(f"{BASE_URL}/api/modifier/suggest", json={}, timeout=TIMEOUT)
            assert r.status_code == 200
            assert r.json()["suggestPending"] is True
            r_dup = requests.post(f"{BASE_URL}/api/modifier/suggest", json={}, timeout=TIMEOUT)
            assert r_dup.status_code == 400
            got_suggest = True

        if mods["coin"] > 0 and not got_coin:
            r = pick_slot(3, coin_active=True, coin_target=9)
            assert r.status_code == 200
            assert r.json()["modifiers"]["coin"] == mods["coin"] - 1
            got_coin = True
            continue

        r_pick = pick_slot(1)
        assert r_pick.status_code == 200

        if got_check and got_cooldown and got_suggest and got_coin:
            break

    if not (got_check or got_cooldown or got_suggest or got_coin):
        pytest.skip("За 120 ходов ни один модификатор не выпал (вероятностный тест)")
