from pathlib import Path

import pytest


ROOT = Path(__file__).resolve().parents[2]
EMBEDDED = ROOT / "driver_fw/components/ctrl_web/www/index.html"
LOCAL = ROOT / "web_recorder/index.html"
PAGES = [p for p in (EMBEDDED, LOCAL) if p.exists()]


@pytest.mark.parametrize("page", PAGES)
def test_recorders_use_fixed_pcm16_axis_and_block_storage(page: Path) -> None:
    html = page.read_text(encoding="utf-8")

    assert "PCM_BLOCK_BYTES=256*1024" in html.replace(" ", "")
    assert "class PcmStore" in html
    assert "append(bytes)" in html or "append(raw)" in html
    assert "const fullScale = 32768" in html or "const scale=32768" in html
    assert "peak * 1.25" not in html
    assert "peak*1.2" not in html
    assert "new ArrayBuffer(44 +" not in html
    assert "...state.pcm.parts()" in html or "...pcmStore.parts()" in html


@pytest.mark.parametrize("page", PAGES)
def test_recorders_have_heartbeat_and_page_release(page: Path) -> None:
    html = page.read_text(encoding="utf-8")

    assert 'send(\'heartbeat\')' in html or '\"cmd\":\"heartbeat\"' in html
    assert "pagehide" in html
    assert "send('stop')" in html or '\"cmd\":\"stop\"' in html


def test_embedded_page_exposes_whistle_switch_and_busy_state() -> None:
    html = EMBEDDED.read_text(encoding="utf-8")

    assert 'id="whistleToggle"' in html
    assert "'/api/whistle'" in html
    assert "value.whistle_available" in html
    assert "value.recording_active" in html
    assert "event.target.disabled=true" in html
