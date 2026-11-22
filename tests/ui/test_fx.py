"""FX panel (dock "FX", F3): the "+ Add FX" menu, one card per effect on the active
plate's stack, and each card's power toggle, remove button and parameter editors.

The panel always shows the active plate's stack, so every test here works on plate 0
(the launch default) unless it activates another plate itself. The `app` fixture is
module-scoped: the autouse fixture empties plate 0's stack before each test.
"""
import re
import time

import pytest
from appium.webdriver.common.appiumby import AppiumBy

from jefecheck import locators

BCS_PATH = ("Color", "Brightness, Contrast, Saturation")
BCS_NAME = "Brightness, Contrast, Saturation"
GAMMA_PATH = ("Color", "Gamma")
GAMMA_NAME = "Gamma"

# BCS Brightness: default 1, step 0.001, so the field shows three decimals.
BRIGHTNESS = "Brightness"
BRIGHTNESS_DEFAULT_TEXT = "1.000"


# Helpers ---------------------------------------------------------------

def _text(element) -> str:
    """A QLabel / QLineEdit's text: Mac2 surfaces it as AXValue."""
    return (element.get_attribute("value") or element.text or "").strip()


def _checked(element) -> bool:
    return element.get_attribute("value") in ("1", "true", True)


def _status(app) -> str:
    return _text(app.by_object_name(locators.FXPARAMS_STATUS))


def _wait_for(predicate, what: str, timeout: float = 5.0):
    """Poll `predicate` until it returns a truthy value (the panel rebuilds its cards on
    the next event-loop turn, and the AX cache can lag one more tick behind)."""
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        try:
            last = predicate()
            if last:
                return last
        except AssertionError as e:  # by_object_name's "not found"
            last = e
        time.sleep(0.2)
    raise AssertionError(f"Timed out waiting for {what} (last: {last!r})")


def _wait_status(app, pattern: str, timeout: float = 5.0) -> str:
    return _wait_for(lambda: re.search(pattern, _status(app)) and _status(app),
                     f"FX status matching {pattern!r}", timeout)


def _has(app, name: str) -> bool:
    return app.by_object_name_optional(name) is not None


def _menu_item(app, title: str):
    """A menu item of the open Add FX menu, by title. Qt does not carry a QAction's
    objectName to the AX tree on macOS, so menu items resolve by title."""
    return app.driver.find_element(
        AppiumBy.IOS_PREDICATE, f"elementType == 54 AND title == '{title}'")


def _add_fx(app, path) -> None:
    """Add an effect through "+ Add FX": open the menu, walk its category submenus,
    click the leaf. `path` is the FX's menuName split on '/'."""
    before = _card_count(app)
    app.by_object_name(locators.FXPARAMS_ADD).click()
    for title in path:
        item = _wait_for(lambda t=title: _menu_item(app, t), f"menu item {title!r}")
        item.click()
    _wait_for(lambda: _card_count(app) == before + 1,
              f"card {before} after adding {'/'.join(path)}")


def _card_count(app) -> int:
    n = 0
    while _has(app, locators.fx(n, locators.FX_CARD)):
        n += 1
    return n


def _clear_active_stack(app) -> None:
    """Remove every card on the active plate (no-op when the stack is empty)."""
    deadline = time.monotonic() + 15.0
    while time.monotonic() < deadline:
        remove = app.by_object_name_optional(locators.fx(0, locators.FX_REMOVE))
        if remove is None:
            return
        remove.click()
        time.sleep(0.3)  # the card is rebuilt on the next turn
    raise AssertionError("Could not empty the active plate's FX stack")


def _activate_plate(app, plate_id: int) -> None:
    """Click the plate card's "Track" caption (the plate-activation target; see test_track.py)."""
    app.by_object_name(locators.plate(plate_id, "track.label")).click()
    _wait_status(app, rf"^Plate {plate_id + 1}\b")


def _brightness_field(app, fx_index: int = 0):
    return app.by_object_name(locators.fx_param(fx_index, BRIGHTNESS, "field"))


def _type_into_field(app, field, text: str) -> None:
    """Edit a scrub field by typing: a double-click opens the field for typing with its
    text selected, the keystrokes replace it and Return commits."""
    app.driver.execute_script("macos: doubleClick", {"elementId": field.id})
    for ch in text:
        app.send_keys(ch)
    app.send_keys("\r")


# Fixtures --------------------------------------------------------------

@pytest.fixture(autouse=True)
def _empty_plate0_stack(app):
    app.wait_for_startup_ready()
    _clear_active_stack(app)
    yield


# Startup ---------------------------------------------------------------

def test_startup_status_reaches_terminal_state(app):
    """The LUT + FX autoload reaches Ready or Errors instead of hanging."""
    final = app.wait_for_startup_ready()
    assert final.startswith(("Startup: Ready", "Startup: Errors")), final


def test_startup_loads_all_fxs(app):
    """Every shipped .jfx compiles; a failure means a GLSL shader regressed. LUT load
    failures are tolerated, so this asserts on the FX count only."""
    final = app.wait_for_startup_ready()
    m = re.search(r"\((\d+)/(\d+) FX", final) or re.search(r"\((\d+) FX,\s*(\d+) LUT\)", final)
    assert m, f"Could not parse FX counts from status: {final!r}"
    if final.startswith("Startup: Ready"):
        assert int(m.group(1)) >= 5, f"Expected at least 5 FX loaded: {final!r}"
    else:
        loaded, expected = int(m.group(1)), int(m.group(2))
        assert loaded == expected, f"FX autoload regression: {final!r}"


# Panel -----------------------------------------------------------------

def test_add_button_resolvable(app):
    btn = app.by_object_name(locators.FXPARAMS_ADD)
    assert btn.get_attribute("title") == "Add FX"


def test_empty_stack_shows_hint_and_no_cards(app):
    assert re.search(r"^Plate 1 has no effects", _status(app)), _status(app)
    assert not _has(app, locators.fx(0, locators.FX_CARD))


def test_add_menu_lists_categories(app):
    """The menu is built from each FX's menuName: categories are submenus."""
    app.by_object_name(locators.FXPARAMS_ADD).click()
    try:
        for category in ("Color", "Comp", "Special"):
            assert _wait_for(lambda c=category: _menu_item(app, c), f"category {category!r}")
    finally:
        app.send_keys("\x1b")  # Escape closes the menu without adding anything
    assert not _has(app, locators.fx(0, locators.FX_CARD))


def test_add_fx_from_menu_creates_card(app):
    _add_fx(app, BCS_PATH)
    assert _text(app.by_object_name(locators.fx(0, locators.FX_NAME))) == BCS_NAME
    _wait_status(app, r"^Plate 1 · 1 effect$")
    # The card's header tools and its first parameter row are all addressable.
    for role in (locators.FX_COLLAPSE, locators.FX_HANDLE, locators.FX_ACTIVE, locators.FX_REMOVE):
        assert _has(app, locators.fx(0, role)), role
    assert _text(_brightness_field(app)) == BRIGHTNESS_DEFAULT_TEXT


def test_second_fx_appends_a_second_card(app):
    _add_fx(app, BCS_PATH)
    _add_fx(app, GAMMA_PATH)
    _wait_status(app, r"^Plate 1 · 2 effects$")
    assert _text(app.by_object_name(locators.fx(0, locators.FX_NAME))) == BCS_NAME
    assert _text(app.by_object_name(locators.fx(1, locators.FX_NAME))) == GAMMA_NAME


# Card controls ---------------------------------------------------------

def test_power_toggle_turns_fx_off_and_on(app):
    _add_fx(app, BCS_PATH)
    power = app.by_object_name(locators.fx(0, locators.FX_ACTIVE))
    assert _checked(power), "a newly added FX starts on"
    power.click()
    _wait_for(lambda: not _checked(app.by_object_name(locators.fx(0, locators.FX_ACTIVE))), "FX off")
    app.by_object_name(locators.fx(0, locators.FX_ACTIVE)).click()
    _wait_for(lambda: _checked(app.by_object_name(locators.fx(0, locators.FX_ACTIVE))), "FX on")


def test_edit_float_param_by_typing(app):
    _add_fx(app, BCS_PATH)
    _type_into_field(app, _brightness_field(app), "1.5")
    _wait_for(lambda: _text(_brightness_field(app)) == "1.500", "Brightness = 1.500")


def test_reset_button_restores_default(app):
    _add_fx(app, BCS_PATH)
    _type_into_field(app, _brightness_field(app), "0.25")
    _wait_for(lambda: _text(_brightness_field(app)) == "0.250", "Brightness = 0.250")
    app.by_object_name(locators.fx_param(0, BRIGHTNESS, "reset")).click()
    _wait_for(lambda: _text(_brightness_field(app)) == BRIGHTNESS_DEFAULT_TEXT,
              f"Brightness back to {BRIGHTNESS_DEFAULT_TEXT}")


def test_remove_button_deletes_card(app):
    _add_fx(app, BCS_PATH)
    app.by_object_name(locators.fx(0, locators.FX_REMOVE)).click()
    _wait_for(lambda: not _has(app, locators.fx(0, locators.FX_CARD)), "card removed")
    _wait_status(app, r"^Plate 1 has no effects")


def test_remove_first_of_two_keeps_the_second(app):
    _add_fx(app, BCS_PATH)
    _add_fx(app, GAMMA_PATH)
    app.by_object_name(locators.fx(0, locators.FX_REMOVE)).click()
    _wait_status(app, r"^Plate 1 · 1 effect$")
    _wait_for(lambda: _text(app.by_object_name(locators.fx(0, locators.FX_NAME))) == GAMMA_NAME,
              "Gamma moved to card 0")
    assert not _has(app, locators.fx(1, locators.FX_CARD))


# Per-plate stacks ------------------------------------------------------

def test_each_plate_has_its_own_stack(app):
    """The panel follows the active plate, and an FX added on one plate is not on another."""
    # The Plate Manager shows only the layout's plates; 2x2 brings plate 1's card in.
    app.send_shortcut("cmd+4")
    try:
        _activate_plate(app, 0)
        _add_fx(app, BCS_PATH)

        _activate_plate(app, 1)
        _wait_status(app, r"^Plate 2 has no effects")
        assert not _has(app, locators.fx(0, locators.FX_CARD))
        _add_fx(app, GAMMA_PATH)
        assert _text(app.by_object_name(locators.fx(0, locators.FX_NAME))) == GAMMA_NAME

        _activate_plate(app, 0)
        _wait_status(app, r"^Plate 1 · 1 effect$")
        _wait_for(lambda: _text(app.by_object_name(locators.fx(0, locators.FX_NAME))) == BCS_NAME,
                  "plate 0 still shows BCS")
        assert not _has(app, locators.fx(1, locators.FX_CARD))
    finally:
        _activate_plate(app, 1)
        _clear_active_stack(app)
        _activate_plate(app, 0)
        app.send_shortcut("cmd+1")
