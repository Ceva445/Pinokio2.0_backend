// Керування прошивками (OTA)

// Відомі читачі з останньої відповіді сервера — щоб у редакторі роздачі можна
// було тицяти реальні DEVICE_ID, а не вписувати їх напам'ять.
let knownReaders = [];
let editingFirmware = null;

// Як виглядає роздача конкретної версії в таблиці.
function rolloutLabel(fw) {
    if (!fw.rollout_enabled) return '🚫 wyłączone';
    const devices = (fw.rollout_devices || '').trim();
    if (!devices) return '⏸ nikomu (brak listy)';
    if (devices === '*') return '🌍 wszystkim';
    return '🎯 ' + devices;
}

function fmtSize(bytes) {
    if (bytes == null) return '—';
    if (bytes < 1024) return bytes + ' B';
    if (bytes < 1024 * 1024) return (bytes / 1024).toFixed(1) + ' KB';
    return (bytes / (1024 * 1024)).toFixed(2) + ' MB';
}

function fmtDate(iso) {
    if (!iso) return '—';
    return new Date(iso).toLocaleString('pl-PL', {
        year: 'numeric', month: '2-digit', day: '2-digit',
        hour: '2-digit', minute: '2-digit'
    });
}

function showMessage(message, type) {
    const el = document.getElementById('fwStatusMessage');
    el.textContent = message;
    el.className = `status-message ${type}`;
    if (type === 'success') {
        setTimeout(() => { el.className = ''; el.textContent = ''; }, 3000);
    }
}

async function loadFirmware() {
    try {
        const res = await fetch('/admin/api/firmware', { credentials: 'include' });
        if (!res.ok) throw new Error(`HTTP ${res.status}`);
        const data = await res.json();

        // Активна
        const active = data.active;
        document.getElementById('activeVersion').textContent = active ? active.version : '—';
        document.getElementById('activeMeta').textContent = active
            ? `${active.filename} · ${fmtSize(active.size)} · ${fmtDate(active.uploaded_at)}`
            : 'Brak aktywnej firmware';
        document.getElementById('activeRollout').textContent = active
            ? 'Rozdawanie: ' + rolloutLabel(active)
            : '';

        knownReaders = data.readers || [];

        // Історія
        renderHistory(data.history || []);

        // Редактор міг лишитись відкритим — підтягуємо свіжі дані тієї ж версії.
        if (editingFirmware) {
            const fresh = (data.history || []).find(fw => fw.id === editingFirmware.id);
            if (fresh) renderReaderChips();
        }
    } catch (err) {
        console.error(err);
        showMessage('Błąd ładowania: ' + err.message, 'error');
    }
}

function renderHistory(history) {
    const tbody = document.querySelector('#fwHistoryTable tbody');
    tbody.innerHTML = '';

    if (!history.length) {
        tbody.innerHTML = '<tr><td colspan="8" style="text-align:center;opacity:.6;">Brak wgranych wersji</td></tr>';
        return;
    }

    for (const fw of history) {
        const tr = document.createElement('tr');
        tr.innerHTML = `
            <td><strong>${fw.version}</strong></td>
            <td>${fw.filename}</td>
            <td>${fmtSize(fw.size)}</td>
            <td>${fw.uploaded_by || '—'}</td>
            <td>${fmtDate(fw.uploaded_at)}</td>
            <td>${fw.is_active ? '✅ aktywna' : '—'}</td>
            <td>${rolloutLabel(fw)}</td>
            <td></td>
        `;
        const actions = tr.querySelector('td:last-child');

        const rolloutBtn = document.createElement('button');
        rolloutBtn.className = 'btn';
        rolloutBtn.textContent = '🎯 Rozdawanie';
        rolloutBtn.onclick = () => openRollout(fw);
        actions.appendChild(rolloutBtn);

        if (!fw.is_active) {
            const activateBtn = document.createElement('button');
            activateBtn.className = 'btn btn-primary';
            activateBtn.textContent = 'Aktywuj';
            activateBtn.onclick = () => activateFirmware(fw.id, fw.version);
            actions.appendChild(activateBtn);

            const delBtn = document.createElement('button');
            delBtn.className = 'btn';
            delBtn.textContent = '🗑';
            delBtn.style.marginLeft = '.4rem';
            delBtn.onclick = () => deleteFirmware(fw.id, fw.version);
            actions.appendChild(delBtn);
        }
        tbody.appendChild(tr);
    }
}

// ===== Редактор роздачі =====

function currentDeviceList() {
    return document.getElementById('rolloutDevices').value
        .split(',')
        .map(part => part.trim())
        .filter(Boolean);
}

function renderReaderChips() {
    const box = document.getElementById('rolloutReaders');
    box.innerHTML = '';

    if (!knownReaders.length) {
        box.innerHTML = '<small style="opacity:.6;">Żaden czytnik nie łączył się od restartu serwera</small>';
        return;
    }

    const selected = currentDeviceList().map(d => d.toLowerCase());
    const all = currentDeviceList().includes('*');

    for (const reader of knownReaders) {
        const chip = document.createElement('button');
        chip.type = 'button';
        chip.className = 'btn';
        const on = all || selected.includes(reader.id.toLowerCase());
        chip.textContent = `${on ? '✔ ' : ''}${reader.id}${reader.online ? '' : ' (offline)'}`;
        chip.style.opacity = on ? '1' : '.55';
        chip.onclick = () => toggleReader(reader.id);
        box.appendChild(chip);
    }
}

function toggleReader(id) {
    let list = currentDeviceList().filter(part => part !== '*');
    const at = list.findIndex(part => part.toLowerCase() === id.toLowerCase());
    if (at >= 0) list.splice(at, 1);
    else list.push(id);

    document.getElementById('rolloutDevices').value = list.join(',');
    document.getElementById('rolloutEnabled').checked = list.length > 0;
    renderReaderChips();
}

function openRollout(fw) {
    editingFirmware = fw;
    document.getElementById('rolloutVersion').textContent = fw.version;
    document.getElementById('rolloutEnabled').checked = !!fw.rollout_enabled;
    document.getElementById('rolloutDevices').value = fw.rollout_devices || '';
    document.getElementById('rolloutEditor').style.display = '';
    renderReaderChips();
    document.getElementById('rolloutEditor').scrollIntoView({ behavior: 'smooth', block: 'nearest' });
}

function closeRollout() {
    editingFirmware = null;
    document.getElementById('rolloutEditor').style.display = 'none';
}

async function saveRollout() {
    if (!editingFirmware) return;

    const enabled = document.getElementById('rolloutEnabled').checked;
    const devices = document.getElementById('rolloutDevices').value.trim();

    // Увімкнена роздача з порожнім списком нічого не роздає — краще сказати це
    // одразу, ніж лишити адміна чекати оновлення, якого не буде.
    if (enabled && !devices) {
        showMessage('Rozdawanie włączone, ale lista odbiorców pusta — nikt nic nie pobierze', 'error');
        return;
    }
    if (enabled && devices === '*'
        && !confirm(`Rozdać ${editingFirmware.version} WSZYSTKIM czytnikom? Pobieranie blokuje czytnik na kilka minut.`)) {
        return;
    }

    try {
        const res = await fetch(`/admin/api/firmware/${editingFirmware.id}/rollout`, {
            method: 'PUT',
            credentials: 'include',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ enabled, devices })
        });
        if (!res.ok) {
            const err = await res.json().catch(() => ({}));
            throw new Error(err.detail || `HTTP ${res.status}`);
        }
        showMessage(`✅ Zapisano rozdawanie dla ${editingFirmware.version}`, 'success');
        closeRollout();
        loadFirmware();
    } catch (err) {
        showMessage('❌ ' + err.message, 'error');
    }
}

async function activateFirmware(id, version) {
    if (!confirm(`Aktywować wersję ${version}? Rozdawanie trzeba włączyć osobno.`)) return;
    try {
        const res = await fetch(`/admin/api/firmware/${id}/activate`, {
            method: 'POST', credentials: 'include'
        });
        if (!res.ok) throw new Error(`HTTP ${res.status}`);
        showMessage(`✅ Aktywowano ${version}`, 'success');
        loadFirmware();
    } catch (err) {
        showMessage('❌ ' + err.message, 'error');
    }
}

async function deleteFirmware(id, version) {
    if (!confirm(`Usunąć wersję ${version}?`)) return;
    try {
        const res = await fetch(`/admin/api/firmware/${id}`, {
            method: 'DELETE', credentials: 'include'
        });
        if (!res.ok) throw new Error(`HTTP ${res.status}`);
        showMessage(`🗑 Usunięto ${version}`, 'success');
        loadFirmware();
    } catch (err) {
        showMessage('❌ ' + err.message, 'error');
    }
}

document.getElementById('firmwareForm').addEventListener('submit', async (e) => {
    e.preventDefault();

    const version = document.getElementById('fwVersion').value.trim();
    const fileInput = document.getElementById('fwFile');
    if (!version || !fileInput.files.length) {
        showMessage('Podaj wersję i plik .bin', 'error');
        return;
    }

    const formData = new FormData();
    formData.append('version', version);
    formData.append('file', fileInput.files[0]);

    const submitBtn = e.target.querySelector('button[type="submit"]');
    submitBtn.disabled = true;
    submitBtn.textContent = '⏳ Wgrywanie...';

    try {
        const res = await fetch('/admin/api/firmware', {
            method: 'POST', credentials: 'include', body: formData
        });
        if (!res.ok) {
            const err = await res.json().catch(() => ({}));
            throw new Error(err.detail || `HTTP ${res.status}`);
        }
        showMessage(`✅ Wgrano i aktywowano ${version}`, 'success');
        e.target.reset();
        loadFirmware();
    } catch (err) {
        showMessage('❌ ' + err.message, 'error');
    } finally {
        submitBtn.disabled = false;
        submitBtn.textContent = '⬆️ Wgraj i aktywuj';
    }
});

document.getElementById('rolloutSave').addEventListener('click', saveRollout);
document.getElementById('rolloutCancel').addEventListener('click', closeRollout);
document.getElementById('rolloutDevices').addEventListener('input', renderReaderChips);

document.getElementById('rolloutAll').addEventListener('click', () => {
    document.getElementById('rolloutDevices').value = '*';
    document.getElementById('rolloutEnabled').checked = true;
    renderReaderChips();
});

document.getElementById('rolloutNone').addEventListener('click', () => {
    document.getElementById('rolloutDevices').value = '';
    document.getElementById('rolloutEnabled').checked = false;
    renderReaderChips();
});

document.addEventListener('DOMContentLoaded', loadFirmware);
