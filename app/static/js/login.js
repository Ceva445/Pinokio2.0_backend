// Причина вилогування з ?reason= (напр. авто-вилогування за простій)
(function showLogoutNotice() {
    const el = document.getElementById("loginNotice");
    if (!el) return;
    const reason = new URLSearchParams(location.search).get("reason");
    if (!reason) return;

    // "expired" i "revoked" przychodzą z przekierowania po 401: ktoś miał
    // otwartą stronę, a sesja skończyła się pod ręką. Bez tego wyjaśnienia
    // ekran logowania wygląda, jakby system się zepsuł.
    const notices = {
        idle: "Zostałeś wylogowany z powodu bezczynności.",
        admin: "Administrator zakończył Twoją sesję.",
        expired: "Sesja wygasła — zaloguj się ponownie.",
        revoked: "Sesja została zamknięta — zaloguj się ponownie.",
        inactive: "To konto jest nieaktywne. Skontaktuj się z administratorem.",
        forbidden: "Ta strona nie jest dostępna dla Twojego konta.",
        notfound: "Nie ma takiej strony.",
        error: "Coś poszło nie tak. Spróbuj ponownie.",
    };

    el.textContent = notices[reason] ?? "Zostałeś wylogowany.";
    el.style.display = "block";
})();

// Заповнити список ESP (тільки онлайн); зайняті — disabled з іменем того, хто слідкує
async function loadEsps() {
    const sel = document.getElementById("deviceSelect");
    if (!sel) return;
    try {
        const res = await fetch("/auth/available-esps");
        const list = await res.json();
        for (const d of list) {
            const opt = document.createElement("option");
            if (d.watched_by) {
                opt.disabled = true;
                opt.textContent = `${d.name} — śledzi: ${d.watched_by}`;
            } else {
                opt.value = d.id;
                opt.textContent = d.name;
            }
            sel.appendChild(opt);
        }
    } catch (e) {
        // список недоступний — лишиться лише опція admin
    }
}
loadEsps();

document.getElementById("loginForm").onsubmit = async e => {
    e.preventDefault();
    const formData = new FormData(e.target);

    const res = await fetch("/auth/login", {
        method: "POST",
        body: formData
    });

    if (res.ok) {
        // Pierwsze logowanie: admin ustawił flagę → najpierw własne hasło
        try {
            const me = await (await fetch("/auth/me", { credentials: "include" })).json();
            location.href = me.must_change_password ? "/change-password" : "/";
        } catch (e) {
            location.href = "/";
        }
        return;
    }

    let msg = "Błędne dane logowania";
    try {
        const j = await res.json();
        if (j && j.detail) msg = j.detail;
    } catch (e) {}
    alert(msg);
};

// ===========================================================================
// Вхід карткою NFC
// ===========================================================================
// Прошивка читача не знає про цей режим нічого: він шле звичайний скан, а
// сервер перехоплює його лише тоді, коли саме цей читач чекає на картку.
// Тому вікно очікування треба чесно закривати — поки воно відкрите, читач не
// видає обладнання.
const nfcToggle = document.getElementById("nfcToggle");
const nfcStatus = document.getElementById("nfcStatus");
const nfcDeviceSelect = document.getElementById("deviceSelect");
const nfcUsername = document.getElementById("usernameInput");
const nfcPassword = document.getElementById("passwordInput");
const nfcSubmit = document.getElementById("loginSubmit");

let nfcNonce = null;
let nfcTimer = null;
let nfcDeadline = 0;

// Кнопка має два стани: «почни чекати» і «скасуй». Про те, у якому вона зараз,
// каже єдина ознака — чи живе вікно очікування.
const NFC_LABEL_START = "Zaloguj się kartą NFC";
const NFC_LABEL_CANCEL = "Anuluj logowanie kartą";

function nfcIsWaiting() {
    return nfcNonce !== null;
}

function nfcRefreshButton() {
    if (!nfcToggle) return;
    nfcToggle.textContent = nfcIsWaiting() ? NFC_LABEL_CANCEL : NFC_LABEL_START;
    nfcToggle.classList.toggle("is-waiting", nfcIsWaiting());
}

function nfcShow(text, kind) {
    if (!nfcStatus) return;
    nfcStatus.textContent = text;
    nfcStatus.className = kind ? `login-notice ${kind}` : "login-notice";
    nfcStatus.style.display = text ? "block" : "none";
}

// Поля логіну при вході карткою не потрібні — але required на схованому полі
// не дає відправити форму взагалі, тому знімаємо його разом із приховуванням.
function nfcSetPasswordMode(on) {
    for (const el of [nfcUsername, nfcPassword]) {
        if (!el) continue;
        el.required = on;
        el.style.display = on ? "" : "none";
        if (!on) el.value = "";
    }
    if (nfcSubmit) nfcSubmit.style.display = on ? "" : "none";
}

function nfcStop() {
    if (nfcTimer) clearInterval(nfcTimer);
    nfcTimer = null;
}

async function nfcCancel() {
    nfcStop();
    if (!nfcNonce) return;
    const nonce = nfcNonce;
    nfcNonce = null;
    nfcRefreshButton();
    try {
        const body = new FormData();
        body.append("nonce", nonce);
        await fetch("/auth/nfc-login/cancel", { method: "POST", body, keepalive: true });
    } catch (e) {
        // Сервер і сам закриє вікно за хвилину — це лише ввічливість.
    }
}

async function nfcAfterLogin(data) {
    nfcStop();
    nfcNonce = null;
    nfcRefreshButton();
    nfcShow(`Zalogowano ${data.username || ""} — przechodzę dalej…`, "success");
    location.href = data.must_change_password ? "/change-password" : "/";
}

async function nfcPoll() {
    if (!nfcNonce) return;
    let data;
    try {
        const res = await fetch(`/auth/nfc-login/poll?nonce=${encodeURIComponent(nfcNonce)}`,
                                { credentials: "include" });
        data = await res.json();
    } catch (e) {
        return;   // мережа мигнула — спробуємо на наступному тику
    }

    if (data.status === "waiting") {
        const left = Math.max(0, Math.ceil((nfcDeadline - Date.now()) / 1000));
        nfcShow(`Przyłóż kartę do czytnika ${data.device_id} — pozostało ${left}s`);
        return;
    }

    if (data.status === "ok") {
        await nfcAfterLogin(data);
        return;
    }

    // expired albo error — wracamy do stanu wyjściowego, żeby dało się spróbować
    // jeszcze raz albo zalogować hasłem.
    nfcStop();
    nfcNonce = null;
    nfcRefreshButton();
    nfcShow(data.message || "Czas na przyłożenie karty minął", "error");
    nfcSetPasswordMode(true);
}

async function nfcStart() {
    const deviceId = nfcDeviceSelect ? nfcDeviceSelect.value : "";
    if (!deviceId) {
        nfcShow("Najpierw wybierz urządzenie", "error");
        return;
    }

    try {
        const body = new FormData();
        body.append("device_id", deviceId);
        const res = await fetch("/auth/nfc-login/start", { method: "POST", body });
        const data = await res.json();

        if (!res.ok) {
            nfcShow(data.detail || "Nie udało się włączyć logowania kartą", "error");
            return;
        }

        nfcNonce = data.nonce;
        nfcDeadline = Date.now() + (data.ttl || 60) * 1000;
        nfcRefreshButton();
        nfcSetPasswordMode(false);
        nfcShow(`Przyłóż kartę do czytnika ${data.device_id}…`);
        nfcTimer = setInterval(nfcPoll, 1000);
        nfcPoll();
    } catch (e) {
        nfcShow("Błąd połączenia z serwerem", "error");
    }
}

if (nfcToggle) {
    nfcToggle.addEventListener("click", async () => {
        if (nfcIsWaiting()) {
            await nfcCancel();
            nfcRefreshButton();
            nfcSetPasswordMode(true);
            nfcShow("");
        } else {
            await nfcStart();
        }
    });
}

// Зміна читача під час очікування: старе вікно тримало б чужий читач у режимі
// входу, тож закриваємо його і відкриваємо нове.
if (nfcDeviceSelect) {
    nfcDeviceSelect.addEventListener("change", async () => {
        if (!nfcIsWaiting()) return;
        await nfcCancel();
        await nfcStart();
    });
}

// Пішли зі сторінки — читач має одразу вернутися до видачі.
window.addEventListener("pagehide", () => { nfcCancel(); });
