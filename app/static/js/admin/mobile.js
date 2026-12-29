/* PANEL ADMINISTRACYJNY NA TELEFONIE
   ---------------------------------------------------------------
   Dwie rzeczy, obie wyłącznie dla wąskiego ekranu:

   1. Podpisy w komórkach tabel. CSS zamienia wiersz w kartę, ale karta bez
      nazwy pola to zestaw liczb bez znaczenia. Podpisy bierzemy z <thead>
      i wpisujemy jako data-label — dzięki temu ani szablony, ani renderery
      w admin.js nie muszą o niczym wiedzieć, a nowa tabela dostanie to samo
      za darmo.

   2. Menu jako szuflada. Na komputerze pasek stoi z lewej i nic się nie
      zmienia — przycisk jest schowany stylem.

   Na szerokim ekranie ten plik nie rusza wyglądu: dopisuje tylko atrybuty,
   których żadna reguła poza admin_mobile.css nie czyta. */

(function () {
    "use strict";

    /* ---------- 1. Podpisy komórek ---------- */

    function opiszTabele(table) {
        const naglowki = Array.from(table.querySelectorAll("thead th"))
            .map((th) => th.textContent.trim());
        if (!naglowki.length) return;

        for (const wiersz of table.querySelectorAll("tbody tr")) {
            const komorki = wiersz.children;
            for (let i = 0; i < komorki.length; i++) {
                // Wiersz podsumowania potrafi mieć colspan — wtedy podpis
                // zmyliłby bardziej, niż pomógł.
                if (komorki[i].colSpan > 1) {
                    komorki[i].setAttribute("data-label", "");
                    continue;
                }
                komorki[i].setAttribute("data-label", naglowki[i] ?? "");

                // Pusta komórka na karcie to sam podpis bez wartości — a karta
                // pracownika ma ich dziewięć. Chowamy je: brak ptaszka znaczy
                // to samo, co w tabeli na komputerze.
                komorki[i].toggleAttribute(
                    "data-empty", komorki[i].textContent.trim() === ""
                );
            }
        }
    }

    function opiszWszystkie() {
        document.querySelectorAll(".admin-content table").forEach(opiszTabele);
    }

    function pilnujTabel() {
        const tresc = document.querySelector(".admin-content");
        if (!tresc) return;

        opiszWszystkie();

        // Tabele wypełnia JS po odpowiedzi serwera, często kilka razy
        // (wyszukiwarka, stronicowanie). Dlatego obserwator, a nie jedno
        // przejście po załadowaniu strony.
        let zaplanowane = false;
        new MutationObserver(() => {
            if (zaplanowane) return;
            zaplanowane = true;
            requestAnimationFrame(() => {
                zaplanowane = false;
                opiszWszystkie();
            });
        }).observe(tresc, { childList: true, subtree: true });
    }

    /* ---------- 2. Szuflada z menu ---------- */

    function zrobSzuflade() {
        const layout = document.querySelector(".admin-layout");
        const sidebar = document.querySelector(".admin-sidebar");
        if (!layout || !sidebar) return;

        const przycisk = document.createElement("button");
        przycisk.type = "button";
        przycisk.className = "admin-menu-toggle";
        przycisk.innerHTML = "<span>☰</span><span>Menu</span>";

        // Domyślnie schowany atrybutem, a nie tylko arkuszem: gdyby
        // admin_mobile.css kiedyś nie doszedł, przeglądarka i tak go nie
        // pokaże. Bez tego na komputerze stawał przy lewej krawędzi jako
        // nieostylowany biały pasek. Na telefonie odsłania go reguła
        // `display: flex` z media query, która bije atrybut.
        przycisk.hidden = true;

        layout.insertBefore(przycisk, sidebar);

        const zaslona = document.createElement("div");
        zaslona.className = "admin-backdrop";
        zaslona.hidden = true;
        document.body.appendChild(zaslona);

        function pokaz(czy) {
            sidebar.classList.toggle("is-open", czy);
            zaslona.hidden = !czy;
        }

        przycisk.addEventListener("click", () =>
            pokaz(!sidebar.classList.contains("is-open"))
        );
        zaslona.addEventListener("click", () => pokaz(false));

        // Przejście na inny ekran zamyka szufladę samo — ale dopóki strona się
        // ładuje, lepiej żeby nie wisiała otwarta nad treścią.
        sidebar.addEventListener("click", (e) => {
            if (e.target.closest("a")) pokaz(false);
        });
    }

    function start() {
        pilnujTabel();
        zrobSzuflade();
    }

    if (document.readyState === "loading") {
        document.addEventListener("DOMContentLoaded", start);
    } else {
        start();
    }
})();
