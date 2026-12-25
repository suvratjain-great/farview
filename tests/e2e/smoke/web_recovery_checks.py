"""Full-screen capture and unattended recovery checks for web_smoke.py."""

from __future__ import annotations

from typing import Any


def run_capture_and_recovery_checks(cdp: Any, base_url: str, status_state: dict[str, Any], wait_until: Any) -> None:
    """Shortcut-style full screen, the local release chord, and recovery from lock and outage."""
    prev_status = dict(status_state)
    display = {
        "id": "rec-1", "name": "Main", "width": 1280, "height": 800, "pixelWidth": 1280,
        "pixelHeight": 800, "primary": True, "isVirtual": False,
    }
    base = {
        "name": "smoke-host", "platform": "linux", "codecs": ["H264"], "screenRecording": True,
        "sameDevice": False, "displays": [display], "language": "en", "update": None,
    }
    status_state.clear()
    status_state.update(base, sessionLocked=True, canUnlock=True)
    target_id = cdp.call("Target.createTarget", {"url": "about:blank"})["targetId"]
    sid = cdp.call("Target.attachToTarget", {"targetId": target_id, "flatten": True})["sessionId"]

    def js(expression: str) -> Any:
        return cdp.evaluate(expression, sid)

    def wait(expression: str, message: str, timeout: float = 15.0) -> None:
        wait_until(lambda: js(expression), message, timeout)

    try:
        cdp.call("Target.activateTarget", {"targetId": target_id})
        cdp.call("Page.enable", session_id=sid)
        cdp.call("Runtime.enable", session_id=sid)
        cdp.call("Page.navigate", {"url": f"{base_url}/?fullscreen=1"}, session_id=sid)
        locked_form = "document.getElementById('unlockForm')?.hidden === false"
        wait(locked_form, "Locked host did not show the unlock form")

        # Leaving and returning must not reconnect or wipe a half-typed password.
        js("document.getElementById('unlockInput').value = 'half'; document.dispatchEvent(new Event('visibilitychange'))")
        if js("document.getElementById('unlockInput').value") != "half":
            raise RuntimeError("Unlock input was reset while the host was still locked")

        # Unlocked at the host: the viewer notices and leaves the lock screen by itself.
        status_state["sessionLocked"] = False
        wait("document.getElementById('unlockForm').hidden", "Viewer did not recover after the host unlocked")

        # An unreachable host at page load is retried without clicking Reconnect.
        status_state.clear()
        status_state.update(base, displays=[])
        cdp.call("Page.addScriptToEvaluateOnNewDocument", {"source": """
          window.__down = true;
          const realFetch = window.fetch.bind(window);
          window.fetch = (input, init) => window.__down && String(input).startsWith('/api/status')
            ? Promise.reject(new TypeError('host down')) : realFetch(input, init);
        """}, session_id=sid)
        cdp.call("Page.navigate", {"url": f"{base_url}/?fullscreen=1"}, session_id=sid)
        wait("document.getElementById('connection')?.classList.contains('failed')", "Load failure was not shown")
        js("window.__down = false")
        wait("document.getElementById('addVirtualButton').hidden === false", "Failed load was not retried")

        # With a picture on screen, the first click only enters full screen; the chord leaves it.
        js("document.getElementById('connection').hidden = true")
        for kind in ("mousePressed", "mouseReleased"):
            cdp.call("Input.dispatchMouseEvent", {"type": kind, "x": 300, "y": 300, "button": "left", "clickCount": 1}, session_id=sid)
        wait("document.fullscreenElement?.id === 'viewer'", "First click did not enter full screen")
        wait("document.getElementById('transferToast').hidden === false", "No keyboard capture notice")
        for kind in ("rawKeyDown", "keyUp"):
            # modifiers: Alt (1) + Ctrl (2) + Shift (8)
            cdp.call("Input.dispatchKeyEvent", {"type": kind, "code": "KeyQ", "key": "Q", "windowsVirtualKeyCode": 81, "modifiers": 11}, session_id=sid)
        wait("!document.fullscreenElement", "Ctrl+Alt+Shift+Q did not leave full screen")
    finally:
        cdp.call("Target.closeTarget", {"targetId": target_id})
        status_state.clear()
        status_state.update(prev_status)
