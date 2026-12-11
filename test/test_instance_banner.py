"""Pasek „kopia testowa" u góry strony.

Testowa kopia stoi pod własnym adresem, ale wygląda tak samo jak produkcja
i ma te same loginy. Bez widocznego znacznika nie da się poznać, gdzie się
jest — a wpisy robione „na próbę" trafiałyby do prawdziwej bazy.
"""
import pytest

from config import templates

pytestmark = pytest.mark.asyncio


def _render(etykieta):
    poprzednia = templates.env.globals.get("instance_label")
    templates.env.globals["instance_label"] = etykieta
    try:
        return templates.get_template("base.html").render()
    finally:
        templates.env.globals["instance_label"] = poprzednia


async def test_etykieta_widac_na_pasku_i_w_tytule():
    strona = _render("TEST")

    assert 'class="instance-banner"' in strona
    assert ">TEST<" in strona
    assert "kopia testowa" in strona
    # Zakładka przeglądarki też, bo paska nie widać w tle wśród innych kart.
    assert "<title>[TEST] " in strona


async def test_produkcja_zostaje_bez_paska():
    """Pusta etykieta (produkcja) nie dodaje ani paska, ani stylu, ani tytułu."""
    strona = _render("")

    assert "instance-banner" not in strona
    assert not strona.count("<title>[")


async def test_etykieta_idzie_z_konfiguracji():
    """Wartość bierze się z INSTANCE_LABEL, a nie jest wpisana w szablonie."""
    import config

    assert "instance_label" in templates.env.globals
    assert templates.env.globals["instance_label"] == config.INSTANCE_LABEL
