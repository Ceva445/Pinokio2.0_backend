// Список сервісних карток: ключі, якими технік вводить читач у сервісний режим.

// Остання завантажена версія списку: потрібна, щоб перед вимкненням або
// видаленням запитати інакше, коли це остання діюча картка.
let scCards = [];

function scFmtDate(iso) {
    if (!iso) return '—';
    return new Date(iso).toLocaleString('pl-PL', {
        year: 'numeric', month: '2-digit', day: '2-digit',
        hour: '2-digit', minute: '2-digit'
    });
}

function scShowMessage(message, type) {
    const el = document.getElementById('scStatusMessage');
    el.textContent = message;
    el.className = `status-message ${type}`;
    if (type === 'success') {
        setTimeout(() => { el.className = ''; el.textContent = ''; }, 3000);
    }
}

// Читачі, яким зміна списку вже доїхала. Офлайнові отримають її при
// наступному підключенні — поки що в них діє попередня копія.
function scRenderReaders(readers) {
    const box = document.getElementById('scReaders');
    if (!readers || !readers.length) {
        box.innerHTML = '<h4>Czytniki</h4><p>Żaden czytnik nie jest teraz połączony — '
            + 'zmiany dojadą przy ich następnym połączeniu.</p>';
        return;
    }
    const items = readers.map(r =>
        `<li>${r.id} — ${r.online ? '🟢 online (lista aktualna)' : '🔴 offline (stara lista)'}</li>`
    ).join('');
    box.innerHTML = '<h4>Czytniki</h4><ul>' + items + '</ul>';
}

// Сервісна картка — єдиний ключ від плати. Якщо активна лишилась одна, її
// загубленість означає, що в режим не зайде вже ніхто: плата не має ні кнопки,
// ні іншого входу. Тому про це кажемо вголос, а не тримаємо в документації.
function scRenderRisk(cards) {
    const box = document.getElementById('scRisk');
    const active = cards.filter(c => c.is_active).length;

    if (active === 0) {
        box.className = 'info-box warning';
        box.innerHTML = '<h4>\u26a0\ufe0f Brak czynnej karty serwisowej</h4>'
            + '<p>\u017badna karta nie wprowadzi czytnika w tryb serwisowy. '
            + 'Jedyne wej\u015bcie, jakie zostaje, to wyj\u0119cie karty SD z p\u0142ytki '
            + 'i wpisanie numeru r\u0119cznie w <code>config.txt</code> '
            + '(<code>SERVICE_CARDS=AA:BB:CC:DD</code>).</p>';
        return;
    }
    if (active === 1) {
        box.className = 'info-box warning';
        box.innerHTML = '<h4>\u26a0\ufe0f Tylko jedna czynna karta</h4>'
            + '<p>Zgubienie tej jednej karty odcina tryb serwisowy na wszystkich '
            + 'czytnikach \u2014 p\u0142ytka nie ma \u017cadnego innego wej\u015bcia. '
            + 'Dodaj drug\u0105 kart\u0119 i trzymaj j\u0105 w innym miejscu.</p>';
        return;
    }
    box.className = 'info-box';
    box.innerHTML = '<h4>Zapas kluczy</h4><p>Czynnych kart serwisowych: <strong>'
        + active + '</strong>. Zgubienie jednej nie odcina dost\u0119pu.</p>';
}

function scRenderCards(cards) {
    const tbody = document.querySelector('#scTable tbody');
    if (!cards.length) {
        tbody.innerHTML = '<tr><td colspan="5">Brak kart serwisowych. '
            + 'Dopóki lista jest pusta, żadna karta nie wprowadzi czytnika '
            + 'w tryb serwisowy.</td></tr>';
        return;
    }
    tbody.innerHTML = cards.map(card => `
        <tr>
            <td><code>${card.rfid}</code></td>
            <td>${card.label ? card.label : '—'}</td>
            <td>${card.is_active ? '✅ tak' : '🚫 nie'}</td>
            <td>${scFmtDate(card.created_at)}</td>
            <td>
                <button class="btn btn-small" data-sc-toggle="${card.id}"
                        data-sc-active="${card.is_active ? '1' : '0'}">
                    ${card.is_active ? 'Wyłącz' : 'Włącz'}
                </button>
                <button class="btn btn-small btn-danger" data-sc-delete="${card.id}"
                        data-sc-rfid="${card.rfid}">Usuń</button>
            </td>
        </tr>
    `).join('');
}

async function scLoad() {
    try {
        const res = await fetch('/admin/api/service-cards', { credentials: 'include' });
        if (!res.ok) throw new Error(`HTTP ${res.status}`);
        const data = await res.json();
        scCards = data.cards || [];
        scRenderCards(scCards);
        scRenderRisk(scCards);
        scRenderReaders(data.readers || []);
    } catch (err) {
        scShowMessage('Nie udało się wczytać listy: ' + err.message, 'error');
    }
}

async function scAdd(event) {
    event.preventDefault();
    const rfid = document.getElementById('scRfid').value.trim();
    const label = document.getElementById('scLabel').value.trim();
    if (!rfid) return;

    try {
        const res = await fetch('/admin/api/service-cards', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            credentials: 'include',
            body: JSON.stringify({ rfid, label })
        });
        const data = await res.json().catch(() => ({}));
        if (!res.ok) throw new Error(data.detail || `HTTP ${res.status}`);

        document.getElementById('scRfid').value = '';
        document.getElementById('scLabel').value = '';
        scShowMessage('Karta dodana i rozesłana do czytników', 'success');
        await scLoad();
    } catch (err) {
        scShowMessage('Nie udało się dodać karty: ' + err.message, 'error');
    }
}

function scIsLastActive(cardId) {
    const active = scCards.filter(c => c.is_active);
    return active.length === 1 && String(active[0].id) === String(cardId);
}

async function scToggle(cardId, wasActive) {
    if (wasActive && scIsLastActive(cardId)) {
        const ok = confirm(
            'To ostatnia czynna karta serwisowa. Po wy\u0142\u0105czeniu nikt nie wejdzie '
            + 'w tryb serwisowy \u2014 zostanie tylko wyj\u0119cie karty SD z p\u0142ytki '
            + 'i wpisanie numeru r\u0119cznie w config.txt. Wy\u0142\u0105czy\u0107 mimo to?'
        );
        if (!ok) return;
    }
    try {
        const res = await fetch(`/admin/api/service-cards/${cardId}`, {
            method: 'PATCH',
            headers: { 'Content-Type': 'application/json' },
            credentials: 'include',
            body: JSON.stringify({ is_active: !wasActive })
        });
        const data = await res.json().catch(() => ({}));
        if (!res.ok) throw new Error(data.detail || `HTTP ${res.status}`);
        scShowMessage('Zmiana zapisana', 'success');
        await scLoad();
    } catch (err) {
        scShowMessage('Nie udało się zmienić karty: ' + err.message, 'error');
    }
}

async function scDelete(cardId, rfid) {
    const pytanie = scIsLastActive(cardId)
        ? `To ostatnia czynna karta serwisowa (${rfid}). Po usunięciu nikt nie wejdzie `
          + 'w tryb serwisowy — zostanie tylko wyjęcie karty SD z płytki i wpisanie '
          + 'numeru ręcznie w config.txt. Usunąć mimo to?'
        : `Usunąć kartę serwisową ${rfid}?`;
    if (!confirm(pytanie)) return;
    try {
        const res = await fetch(`/admin/api/service-cards/${cardId}`, {
            method: 'DELETE',
            credentials: 'include'
        });
        const data = await res.json().catch(() => ({}));
        if (!res.ok) throw new Error(data.detail || `HTTP ${res.status}`);
        scShowMessage('Karta usunięta', 'success');
        await scLoad();
    } catch (err) {
        scShowMessage('Nie udało się usunąć karty: ' + err.message, 'error');
    }
}

document.addEventListener('DOMContentLoaded', () => {
    document.getElementById('serviceCardForm').addEventListener('submit', scAdd);

    // Делегування: таблиця перемальовується цілком після кожної зміни.
    document.querySelector('#scTable tbody').addEventListener('click', (event) => {
        const toggle = event.target.closest('[data-sc-toggle]');
        if (toggle) {
            scToggle(toggle.dataset.scToggle, toggle.dataset.scActive === '1');
            return;
        }
        const remove = event.target.closest('[data-sc-delete]');
        if (remove) {
            scDelete(remove.dataset.scDelete, remove.dataset.scRfid);
        }
    });

    scLoad();
});
