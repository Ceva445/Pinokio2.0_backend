/*************************************************
 * ADMIN PANEL JS
 * Працює з:
 *  - /admin/employees
 *  - /admin/employees/{id}
 *  - /admin/api/employees
 *  - /admin/devices
 *  - /admin/api/devices
 *  - /admin/users
 *  - /admin/api/users
 *************************************************/

/* ================================
   УТИЛІТИ
================================ */

// Parse API error response and extract readable message
function getErrorMessage(response) {
    try {
        const data = JSON.parse(response);
        if (data.detail) {
            return typeof data.detail === 'object' ? JSON.stringify(data.detail) : data.detail;
        }
        return response;
    } catch (e) {
        return response || "Nieznany błąd";
    }
}

// Show error message to user
function showError(message) {
    const errorDiv = document.createElement('div');
    errorDiv.className = 'error-alert';
    errorDiv.style.cssText = `
        position: fixed;
        top: 20px;
        right: 20px;
        background-color: #f8d7da;
        color: #721c24;
        padding: 15px 20px;
        border: 1px solid #f5c6cb;
        border-radius: 4px;
        max-width: 400px;
        z-index: 9999;
        clip-path: polygon(0 0, calc(100% - 10px) 0, 100% 10px, 100% 100%, 0 100%);
        animation: slideIn 0.3s ease-out;
    `;
    errorDiv.textContent = message;
    document.body.appendChild(errorDiv);
    
    setTimeout(() => {
        errorDiv.style.animation = 'slideOut 0.3s ease-out';
        setTimeout(() => errorDiv.remove(), 300);
    }, 5000);
}

// Show success message to user
function showSuccess(message) {
    const successDiv = document.createElement('div');
    successDiv.className = 'success-alert';
    successDiv.style.cssText = `
        position: fixed;
        top: 20px;
        right: 20px;
        background-color: #d4edda;
        color: #155724;
        padding: 15px 20px;
        border: 1px solid #c3e6cb;
        border-radius: 4px;
        max-width: 400px;
        z-index: 9999;
        animation: slideIn 0.3s ease-out;
    `;
    successDiv.textContent = message;
    document.body.appendChild(successDiv);
    
    setTimeout(() => {
        successDiv.style.animation = 'slideOut 0.3s ease-out';
        setTimeout(() => successDiv.remove(), 300);
    }, 3000);
}

// Add CSS animations
const style = document.createElement('style');
style.textContent = `
    @keyframes slideIn {
        from {
            transform: translateX(420px);
            opacity: 0;
        }
        to {
            transform: translateX(0);
            opacity: 1;
        }
    }
    @keyframes slideOut {
        from {
            transform: translateX(0);
            opacity: 1;
        }
        to {
            transform: translateX(420px);
            opacity: 0;
        }
    }
`;
document.head.appendChild(style);

// Nazwy urządzeń i pracowników wpisuje admin, a rozwinięcia dashboardu
// wstawiają je przez innerHTML — stąd ucieczka znaków.
function esc(value) {
    return String(value ?? "").replace(/[&<>"']/g, (ch) => ({
        "&": "&amp;",
        "<": "&lt;",
        ">": "&gt;",
        '"': "&quot;",
        "'": "&#39;"
    })[ch]);
}

async function api(url, options = {}) {
    const res = await fetch(url, {
        credentials: "include",
        headers: {
            "Content-Type": "application/json"
        },
        ...options
    });

    if (!res.ok) {
        const text = await res.text();
        const errorMessage = getErrorMessage(text);
        throw new Error(errorMessage);
    }

    return res.status === 204 ? null : res.json();
}


/* ================================
   DASHBOARD
================================ */

// Klikalna jest każda niezerowa liczba — przy jednej sztuce też warto wiedzieć,
// kto ją ma. Zero zostaje zwykłym tekstem, bo nie ma czego rozwijać.
const DASHBOARD_DRILL_MIN = 1;

function deviceDrill(label, params) {
    return { kind: "devices", label, params };
}

function employeeDrill(label, params) {
    return { kind: "employees", label, params };
}

function drillQuery(drill) {
    // Puste wartości zostają w zapytaniu: "site=" to u nas pracownicy bez
    // site, a pominięty parametr znaczy "bez filtra".
    return new URLSearchParams(drill.params).toString();
}

// Liczba w komórce; powyżej progu klikalna i rozwijająca szczegóły pod wierszem.
function setDashboardCount(cell, value, drill) {
    if (!cell) return;

    cell.textContent = value;
    if (!drill || value < DASHBOARD_DRILL_MIN) return;

    const link = document.createElement("a");
    link.href = "#";
    link.className = "drill-link";
    link.textContent = value;
    link.title = `Pokaż: ${drill.label}`;
    link.addEventListener("click", (event) => {
        event.preventDefault();
        toggleDashboardDetails(cell, link, drill);
    });

    cell.textContent = "";
    cell.appendChild(link);
}

async function toggleDashboardDetails(cell, link, drill) {
    const row = cell.closest("tr");
    const key = `${drill.kind}?${drillQuery(drill)}`;
    const opened = row.nextElementSibling;

    if (opened && opened.classList.contains("drill-row")) {
        const sameNumber = opened.dataset.drillKey === key;
        opened.remove();
        row.querySelectorAll(".drill-link.is-open").forEach((a) => a.classList.remove("is-open"));
        if (sameNumber) return;   // drugi klik w tę samą liczbę = zwinięcie
    }

    const detail = document.createElement("tr");
    detail.className = "drill-row";
    detail.dataset.drillKey = key;
    detail.innerHTML = `<td colspan="${row.children.length}"></td>`;
    row.after(detail);
    link.classList.add("is-open");

    const holder = detail.firstElementChild;
    holder.innerHTML = `<div class="drill-panel"><div class="drill-empty">Ładowanie…</div></div>`;

    try {
        const rows = await api(`/admin/api/dashboard/${drill.kind}?${drillQuery(drill)}`);
        holder.innerHTML = drill.kind === "employees"
            ? renderEmployeeDrill(rows, drill.label)
            : renderDeviceDrill(rows, drill.label);
    } catch (err) {
        holder.innerHTML = `<div class="drill-panel"><div class="drill-empty">Błąd: ${esc(err.message)}</div></div>`;
    }
}

// Panel kierownika nie ma ekranów szczegółów — /admin/devices/{id} oddaje mu
// 403, więc link prowadziłby w pustą stronę. Dla niego zostaje sam tekst.
let dashboardDetailsAreOpenable = false;

async function checkDashboardLinks() {
    try {
        const resp = await fetch("/auth/me", { credentials: "include" });
        const user = resp.ok ? await resp.json() : null;
        dashboardDetailsAreOpenable = user?.role === "admin";
    } catch (err) {
        dashboardDetailsAreOpenable = false;
    }
}

function drillTarget(href, label) {
    return dashboardDetailsAreOpenable
        ? `<a href="${href}">${esc(label)}</a>`
        : esc(label);
}

function deviceTypeLabel(type) {
    return type === "scanner" ? "📦 Skaner" : "🖨 Drukarka";
}

function employeeName(employee) {
    // Login WMS z przodu, bo po nim listy są sortowane — z imieniem na początku
    // kolejność wyglądałaby z ekranu na przypadkową.
    const name = [employee.first_name, employee.last_name].filter(Boolean).join(" ").trim();
    if (!employee.wms_login) return name || `#${employee.id}`;
    return name ? `${employee.wms_login} — ${name}` : employee.wms_login;
}

function drillPanel(label, count, inner) {
    return `
        <div class="drill-panel">
            <div class="drill-title">${esc(label)} — ${count}</div>
            ${inner}
        </div>`;
}

function renderDeviceDrill(devices, label) {
    if (!devices.length) {
        return drillPanel(label, 0, `<div class="drill-empty">Brak danych</div>`);
    }

    const body = devices.map((d) => `
        <tr>
            <td>${drillTarget(`/admin/devices/${d.id}`, d.name)}</td>
            <td>${deviceTypeLabel(d.type)}</td>
            <td>${esc(d.serial_number)}</td>
            <td>${esc(d.site ?? "—")}</td>
            <td>${esc(d.status_name ?? "—")}</td>
            <td>${d.enabled ? "✅" : "❌"}</td>
            <td>${d.employee
                ? drillTarget(`/admin/employees/${d.employee.id}`, employeeName(d.employee))
                : `<span class="drill-muted">nieprzypisane</span>`}</td>
            <td>${esc(d.employee?.site ?? "—")}</td>
            <td class="drill-muted">${esc(d.last_rental ?? "—")}</td>
        </tr>`).join("");

    return drillPanel(label, devices.length, `
        <table class="drill-table">
            <thead>
                <tr>
                    <th>Nazwa</th>
                    <th>Typ</th>
                    <th>Nr seryjny</th>
                    <th>Site urządzenia</th>
                    <th>Status</th>
                    <th>Aktywne</th>
                    <th>Przypisany do</th>
                    <th>Site osoby</th>
                    <th>Ostatnie wypożyczenie</th>
                </tr>
            </thead>
            <tbody>${body}</tbody>
        </table>`);
}

function renderEmployeeDrill(employees, label) {
    if (!employees.length) {
        return drillPanel(label, 0, `<div class="drill-empty">Brak danych</div>`);
    }

    const body = employees.map((e) => `
        <tr>
            <td>${drillTarget(`/admin/employees/${e.id}`, employeeName(e))}</td>
            <td>${esc(e.site ?? "—")}</td>
            <td>${esc(e.company ?? "—")}</td>
            <td class="drill-muted">${esc(e.last_rental ?? "—")}</td>
            <td>
                ${e.devices.length
                    ? `<ul class="drill-devices">${e.devices.map((d) => `
                        <li>
                            ${deviceTypeLabel(d.type)}
                            ${drillTarget(`/admin/devices/${d.id}`, d.name)}
                            <span class="drill-muted">${esc(d.serial_number)}</span>
                            ${d.enabled ? "" : `<span class="drill-flag">niedostępny</span>`}
                        </li>`).join("")}</ul>`
                    : `<span class="drill-muted">brak</span>`}
            </td>
        </tr>`).join("");

    return drillPanel(label, employees.length, `
        <table class="drill-table">
            <thead>
                <tr>
                    <th>Pracownik</th>
                    <th>Site</th>
                    <th>Kompania</th>
                    <th>Ostatnie wypożyczenie</th>
                    <th>Sprzęt</th>
                </tr>
            </thead>
            <tbody>${body}</tbody>
        </table>`);
}

/**
 * Wiersz RAZEM pod tabelą per site.
 *
 * Sumujemy to, co widać w kolumnach, a nie liczymy od nowa — inaczej dwie
 * liczby na jednym ekranie mogłyby się rozejść. Pracowników wolno dodawać,
 * bo każdy należy do jednego site.
 */
function renderSiteTotals(sites) {
    const tfoot = document.querySelector("#deptTable tfoot");
    if (!tfoot) return;

    if (!sites || !sites.length) {
        tfoot.innerHTML = "";
        return;
    }

    const suma = (klucz) => sites.reduce((acc, s) => acc + (s[klucz] ?? 0), 0);

    tfoot.innerHTML = `
        <tr class="total-row">
            <td>RAZEM</td>
            <td class="text-bold">${suma("employees")}</td>
            <td class="text-bold">${suma("devices")}</td>
            <td class="text-bold">${suma("scanners")}</td>
            <td class="text-bold">${suma("printers")}</td>
        </tr>`;
}


async function loadDashboard() {
    console.log("🚀 Dashboard init");

    const scannerEl = document.getElementById("scannerDevices");
    const printerEl = document.getElementById("printerDevices");
    const disabledScannerEl = document.getElementById("disabledScannerDevices");
    const disabledPrinterEl = document.getElementById("disabledPrinterDevices");
    const totalScannersEl = document.getElementById("totalScanners");
    const totalPrintersEl = document.getElementById("totalPrinters");
    const assignedScannersEl = document.getElementById("assignedScanners");
    const assignedPrintersEl = document.getElementById("assignedPrinters");
    const freeScannersEl = document.getElementById("freeScanners");
    const freePrintersEl = document.getElementById("freePrinters");
    const totalAssignedEl = document.getElementById("totalAssigned");
    const totalFreeEl = document.getElementById("totalFree");
    const totalAvailableEl = document.getElementById("totalAvailable");
    const totalDisabledEl = document.getElementById("totalDisabled");
    const grandTotalEl = document.getElementById("grandTotal");
    const tbody = document.querySelector("#deptTable tbody");

    if (!scannerEl || !printerEl || !disabledScannerEl || !disabledPrinterEl) {
        console.warn("❌ Dashboard elements missing");
        return;
    }

    try {
        const [data] = await Promise.all([
            api("/admin/api/dashboard"),
            checkDashboardLinks()
        ]);
        console.log("📊 DATA:", data);

        // =========================
        // DEVICE COUNTS
        // =========================
        const enabledScanners = data.devices?.by_type?.scanner ?? 0;
        const enabledPrinters = data.devices?.by_type?.printer ?? 0;
        const disabledScanners = data.devices?.disabled_by_type?.scanner ?? 0;
        const disabledPrinters = data.devices?.disabled_by_type?.printer ?? 0;

        // "Wydane" liczy sprzęt z przypisanym loginem — także ten zablokowany,
        // bo fizycznie i tak jest u człowieka. "Wolne" tylko dostępny, bo po
        // zablokowany nikt nie przyjdzie. Suma tych dwóch nie musi więc równać
        // się kolumnie "Dostępne".
        const assignedScanners = data.devices?.assigned_by_type?.scanner ?? 0;
        const assignedPrinters = data.devices?.assigned_by_type?.printer ?? 0;
        const freeScanners = data.devices?.free_by_type?.scanner ?? 0;
        const freePrinters = data.devices?.free_by_type?.printer ?? 0;

        // Populate cells. Każdy filtr powtarza warunek, którym policzono liczbę.
        setDashboardCount(scannerEl, enabledScanners,
            deviceDrill("Skanery dostępne", { type: "scanner", enabled: "true" }));
        setDashboardCount(printerEl, enabledPrinters,
            deviceDrill("Drukarki dostępne", { type: "printer", enabled: "true" }));
        setDashboardCount(disabledScannerEl, disabledScanners,
            deviceDrill("Skanery niedostępne", { type: "scanner", enabled: "false" }));
        setDashboardCount(disabledPrinterEl, disabledPrinters,
            deviceDrill("Drukarki niedostępne", { type: "printer", enabled: "false" }));

        setDashboardCount(assignedScannersEl, assignedScanners,
            deviceDrill("Skanery wydane", { type: "scanner", assigned: "true" }));
        setDashboardCount(assignedPrintersEl, assignedPrinters,
            deviceDrill("Drukarki wydane", { type: "printer", assigned: "true" }));
        setDashboardCount(freeScannersEl, freeScanners,
            deviceDrill("Skanery wolne", { type: "scanner", assigned: "false", enabled: "true" }));
        setDashboardCount(freePrintersEl, freePrinters,
            deviceDrill("Drukarki wolne", { type: "printer", assigned: "false", enabled: "true" }));

        // Calculate totals
        const totalAvailable = enabledScanners + enabledPrinters;
        const totalDisabled = disabledScanners + disabledPrinters;
        const grandTotal = totalAvailable + totalDisabled;

        setDashboardCount(totalScannersEl, enabledScanners + disabledScanners,
            deviceDrill("Skanery razem", { type: "scanner" }));
        setDashboardCount(totalPrintersEl, enabledPrinters + disabledPrinters,
            deviceDrill("Drukarki razem", { type: "printer" }));
        setDashboardCount(totalAvailableEl, totalAvailable,
            deviceDrill("Sprzęt dostępny", { enabled: "true" }));
        setDashboardCount(totalAssignedEl, assignedScanners + assignedPrinters,
            deviceDrill("Sprzęt wydany", { assigned: "true" }));
        setDashboardCount(totalFreeEl, freeScanners + freePrinters,
            deviceDrill("Sprzęt wolny", { assigned: "false", enabled: "true" }));
        setDashboardCount(totalDisabledEl, totalDisabled,
            deviceDrill("Sprzęt niedostępny", { enabled: "false" }));
        setDashboardCount(grandTotalEl, grandTotal,
            deviceDrill("Cały sprzęt", {}));

        // =========================
        // UŻYCIE PER SITE
        // =========================
        if (!tbody) return;

        tbody.innerHTML = "";

        if (!data.sites || data.sites.length === 0) {
            tbody.innerHTML = `<tr><td colspan="5">Brak danych</td></tr>`;
            document.querySelector("#deptTable tfoot").innerHTML = "";
            return;
        }

        for (const d of data.sites) {
            const tr = document.createElement("tr");
            const label = d.site ?? "Brak";

            // Wiersz "Brak" to pracownicy bez site; API rozpoznaje ich po
            // pustym parametrze, nie po etykiecie z tabeli.
            const site = d.site_filter ?? "";

            // Liczby per site dotyczą wyłącznie sprzętu wydanego i dostępnego —
            // dokładnie tak, jak liczy je get_dashboard.
            const scope = { site, enabled: "true", assigned: "true" };

            tr.innerHTML = `<td>${esc(label)}</td><td></td><td></td><td></td><td></td>`;
            const [, employeesCell, devicesCell, scannersCell, printersCell] = tr.children;

            setDashboardCount(employeesCell, d.employees ?? 0,
                employeeDrill(`Pracownicy — ${label}`, { site }));
            setDashboardCount(devicesCell, d.devices ?? 0,
                deviceDrill(`Urządzenia — ${label}`, scope));
            setDashboardCount(scannersCell, d.scanners ?? 0,
                deviceDrill(`Skanery — ${label}`, { ...scope, type: "scanner" }));
            setDashboardCount(printersCell, d.printers ?? 0,
                deviceDrill(`Drukarki — ${label}`, { ...scope, type: "printer" }));

            tbody.appendChild(tr);
        }

        renderSiteTotals(data.sites);

    } catch (err) {
        console.error("❌ Dashboard error:", err);

        if (tbody) {
            tbody.innerHTML = `<tr><td colspan="5">Błąd ładowania</td></tr>`;
        }
    }
}

/* ================================
    DASHBOARD AUTOSTART
================================ */
document.addEventListener("DOMContentLoaded", () => {
    if (document.getElementById("dashboard-cards")) {
        loadDashboard();
    }
});


/* ================================
   СПИСОК ПРАЦІВНИКІВ
================================ */

async function loadEmployees() {
    const tbody = document.querySelector("#employeesTable tbody");
    const searchInput = document.getElementById("search");
    const q = searchInput?.value ?? "";

    if (!tbody) return;

    tbody.innerHTML = "<tr><td colspan='6'>Завантаження...</td></tr>";

    try {
        const url = q
            ? `/admin/api/employees?q=${encodeURIComponent(q)}`
            : "/admin/api/employees";

        const employees = await api(url);
        const siteNames = new Map((await getSites()).map(s => [s.id, s.name]));
        tbody.innerHTML = "";

        for (const e of employees) {
            const tr = document.createElement("tr");
            tr.innerHTML = `
                <td>${e.wms_login ?? ""}</td>
                <td>${e.first_name}</td>
                <td>${e.last_name}</td>
                <td>${e.company}</td>
                <td>${e.rfid ?? "— bez karty"}</td>
                <td>${siteNames.get(e.site_id) ?? ""}</td>
                <td>${e.is_supervisor ? "✅" : ""}</td>
                <td>${e.expired ? "✅" : ""}</td>
                <td><a href="/admin/employees/${e.id}">✏️</a></td>
            `;
            tbody.appendChild(tr);
        }
    } catch (err) {
        tbody.innerHTML = `<tr><td colspan="6">Помилка: ${err.message}</td></tr>`;
    }
}

/* ================================
   ДЕТАЛІ ПРАЦІВНИКА
================================ */

async function loadEmployeeDetail(employeeId) {
    const form = document.getElementById("employeeForm");
    if (!form) return;

    try {
        const employee = await api(`/admin/api/employees/${employeeId}`);

        form.wms_login.value = employee.wms_login ?? "";
        form.first_name.value = employee.first_name ?? "";
        form.last_name.value = employee.last_name ?? "";
        form.company.value = employee.company ?? "";
        form.rfid.value = employee.rfid ?? "";
        form.expired.checked = employee.expired ?? false;
        form.is_supervisor.checked = employee.is_supervisor ?? false;
        await loadSiteOptionsById("employeeSiteSelect", employee.site_id ?? null);
    } catch (err) {
        showError("Nie udało się załadować pracownika: " + err.message);
    }

    form.addEventListener("submit", async (e) => {
        e.preventDefault();

        try {
            await api(`/admin/api/employees/${employeeId}`, {
                method: "PUT",
                body: JSON.stringify({
                    wms_login: form.wms_login.value,
                    first_name: form.first_name.value,
                    last_name: form.last_name.value,
                    company: form.company.value,
                    rfid: form.rfid.value,
                    expired: form.expired.checked,
                    is_supervisor: form.is_supervisor.checked,
                    site_id: form.site_id.value ? parseInt(form.site_id.value) : null
                })
            });

            showSuccess("Pracownik został zaktualizowany ✅");
            setTimeout(() => {
                window.location.href = "/admin/employees";
            }, 1500);
        } catch (err) {
            showError(err.message);
        }
    });
}

async function deleteEmployee(employeeId) {
    if (!confirm("Czy na pewno chcesz usunąć tego pracownika?")) return;
    
    try {
        await api(`/admin/api/employees/${employeeId}`, { method: "DELETE" });
        showSuccess("Pracownik został usunięty ✅");
        setTimeout(() => {
            window.location.href = "/admin/employees";
        }, 1000);
    } catch (err) {
        showError(err.message);
    }
}

/* ================================
   СТВОРЕННЯ ПРАЦІВНИКА
================================ */

document.addEventListener("DOMContentLoaded", () => {
    const form = document.getElementById("employeeCreateForm");
    if (!form) return;
    loadSiteOptionsById("employeeSiteSelect");

    form.addEventListener("submit", async (e) => {
        e.preventDefault();

        try {
            await api("/admin/api/employees", {
                method: "POST",
                body: JSON.stringify({
                    wms_login: form.wms_login.value || null,
                    first_name: form.first_name.value,
                    last_name: form.last_name.value,
                    company: form.company.value,
                    rfid: form.rfid.value,
                    is_supervisor: form.is_supervisor.checked,
                    site_id: form.site_id.value ? parseInt(form.site_id.value) : null
                })
            });

            showSuccess("Pracownik został utworzony ✅");
            setTimeout(() => {
                window.location.href = "/admin/employees";
            }, 1000);
        } catch (err) {
            showError(err.message);
        }
    });
});

/* ================================
   СПИСОК ПРИСТРОЇВ
================================ */

async function loadDevices() {
    const tbody = document.querySelector("#devicesTable tbody");
    const search = document.getElementById("deviceSearch");
    if (!tbody) return;

    const q = search?.value ?? "";

    const statusSelect = document.getElementById("deviceStatusFilter");
    const assignedSelect = document.getElementById("deviceAssignedFilter");

    const selectedStatus = statusSelect?.value || "";
    const selectedAssigned = assignedSelect?.value || "";

    const params = new URLSearchParams();

    if (q) {
        params.append("q", q);
    }

        if (selectedStatus) {
        params.append("status_ids", selectedStatus);
    }

    if (selectedAssigned) {
        params.append("assigned", selectedAssigned);
    }

    const url = `/admin/api/devices?${params.toString()}`;

    try {
        const devices = await api(url);
        tbody.innerHTML = "";

        for (const d of devices) {
            const tr = document.createElement("tr");
            const portsDisplay = d.ports && d.ports.length > 0 
                ? d.ports.map(p => p.port_number).join(", ") 
                : "—";
            tr.innerHTML = `
                <td>${d.name}</td>
                <td>${d.type}</td>
                <td>${d.site}</td>
                <td>${d.serial_number}</td>
                <td>${d.rfid}</td>
                <td>${d.ip ?? "—"}</td>
                <td>${portsDisplay}</td>
                <td>${d.status_name ?? "—"}</td>
                <td>${d.enabled ? "✅" : "❌"}</td>
                <td>${d.employee_wms_login ?? "—"}</td>
                <td class="row-actions">
                    <a href="/admin/devices/${d.id}" title="Edytuj">✏️</a>
                    <a href="/admin/device-transactions?device=${encodeURIComponent(d.name)}" title="Historia zmian">🕘</a>
                    ${d.employee_wms_login
                        ? `<a href="#" title="Odbierz sprzęt od pracownika"
                              onclick="unassignDevice(${d.id}, this); return false;">↩️</a>`
                        : ""}
                </td>
            `;
            tbody.appendChild(tr);
        }
    } catch (err) {
        tbody.innerHTML = `<tr><td colspan="11">Błąd: ${err.message}</td></tr>`;
    }
}

/**
 * Zdjęcie sprzętu z pracownika bez czytnika.
 *
 * Zwrot normalnie robi sam pracownik kartą; ten przycisk jest na resztę
 * przypadków — ktoś odszedł, zgubił kartę, sprzęt wrócił pocztą. W historii
 * rejestracji powstaje zwykłe "Wyrejestrowanie (zwrot)", tylko podpisane
 * administratorem, który je wykonał.
 */
async function unassignDevice(deviceId, link) {
    const row = link.closest("tr");
    const name = row?.cells[0]?.textContent?.trim() ?? `#${deviceId}`;
    const holder = row?.cells[9]?.textContent?.trim() ?? "";

    if (!confirm(`Odebrać ${name} od ${holder}?

W historii rejestracji pojawi się zwrot podpisany Twoim loginem.`)) {
        return;
    }

    // Podwójne kliknięcie zdążyłoby wysłać drugie żądanie, zanim tabela się
    // przeładuje — a to drugi wiersz w historii o niczym.
    link.style.pointerEvents = "none";

    try {
        await api(`/admin/api/devices/${deviceId}/unassign`, { method: "POST" });
        await loadDevices();
    } catch (err) {
        link.style.pointerEvents = "";
        alert(`Nie udało się odebrać urządzenia: ${err.message}`);
    }
}

/* ================================
   DEVICE PORT MANAGEMENT
================================ */

function addPortField() {
    const container = document.getElementById("portsContainer");
    if (!container) return;

    const portDiv = document.createElement("div");
    portDiv.className = "port-field";
    portDiv.style.display = "flex";
    portDiv.style.gap = "10px";
    portDiv.style.marginBottom = "10px";
    portDiv.style.alignItems = "center";
    
    const input = document.createElement("input");
    input.type = "text";
    input.className = "port-input";
    input.placeholder = "np. 8080";
    input.style.flex = "1";
    
    const removeBtn = document.createElement("button");
    removeBtn.type = "button";
    removeBtn.className = "btn btn-danger";
    removeBtn.textContent = "Usuń";
    removeBtn.style.padding = "5px 10px";
    removeBtn.style.fontSize = "0.9em";
    removeBtn.onclick = () => portDiv.remove();
    
    portDiv.appendChild(input);
    portDiv.appendChild(removeBtn);
    container.appendChild(portDiv);
}

function getPortValues() {
    const inputs = document.querySelectorAll(".port-input");
    return Array.from(inputs)
        .map(input => input.value.trim())
        .filter(value => value !== "");
}

function setPortFields(ports) {
    const container = document.getElementById("portsContainer");
    if (!container || !ports || ports.length === 0) return;
    
    container.innerHTML = "";
    for (const port of ports) {
        const portDiv = document.createElement("div");
        portDiv.className = "port-field";
        portDiv.style.display = "flex";
        portDiv.style.gap = "10px";
        portDiv.style.marginBottom = "10px";
        portDiv.style.alignItems = "center";
        
        const input = document.createElement("input");
        input.type = "text";
        input.className = "port-input";
        input.value = port.port_number;
        input.style.flex = "1";
        
        const removeBtn = document.createElement("button");
        removeBtn.type = "button";
        removeBtn.className = "btn btn-danger";
        removeBtn.textContent = "Usuń";
        removeBtn.style.padding = "5px 10px";
        removeBtn.style.fontSize = "0.9em";
        removeBtn.onclick = () => portDiv.remove();
        
        portDiv.appendChild(input);
        portDiv.appendChild(removeBtn);
        container.appendChild(portDiv);
    }
}

/* ================================
   CREATE DEVICE
================================ */

document.addEventListener("DOMContentLoaded", () => {
    const form = document.getElementById("deviceCreateForm");
    if (!form) return;
    loadDeviceStatuses("deviceStatusSelect");
    loadSiteOptions("deviceSiteSelect");

    form.addEventListener("submit", async (e) => {
        e.preventDefault();

        try {
            const portValues = getPortValues();
            const deviceData = {
                name: form.name.value,
                type: form.type.value,
                serial_number: form.serial_number.value,
                rfid: form.rfid.value,
                site: form.site.value,
                ip: form.ip.value || null,
                enabled: form.enabled.checked,
                status_id: form.status_id.value
                    ? parseInt(form.status_id.value)
                    : null
            };

            const deviceResponse = await api("/admin/api/devices", {
                method: "POST",
                body: JSON.stringify(deviceData)
            });

            // Create ports if any
            if (portValues.length > 0) {
                for (const portNumber of portValues) {
                    await api(`/admin/api/devices/${deviceResponse.id}/ports`, {
                        method: "POST",
                        body: JSON.stringify({ port_number: portNumber })
                    });
                }
            }

            showSuccess("Urządzenie zostało utworzone ✅");
            setTimeout(() => {
                window.location.href = "/admin/devices";
            }, 1000);
        } catch (err) {
            showError(err.message);
        }
    });
});

/* ================================
   DEVICE DETAIL
================================ */

async function loadDeviceDetail(deviceId) {
    const form = document.getElementById("deviceForm");
    if (!form) return;

    try {
        const d = await api(`/admin/api/devices/${deviceId}`);

        form.name.value = d.name;
        form.type.value = d.type;
        await loadSiteOptions("deviceSiteSelect", d.site);
        form.serial_number.value = d.serial_number;
        form.rfid.value = d.rfid;
        form.ip.value = d.ip || "";
        form.enabled.checked = d.enabled;
        await loadDeviceStatuses("deviceStatusSelect", d.status_id);
        
        // Populate ports
        setPortFields(d.ports || []);
    } catch (err) {
        showError("Nie udało się załadować urządzenia: " + err.message);
    }

    form.addEventListener("submit", async (e) => {
        e.preventDefault();

        try {
            const portValues = getPortValues();
            
            await api(`/admin/api/devices/${deviceId}`, {
                method: "PUT",
                body: JSON.stringify({
                    name: form.name.value,
                    type: form.type.value,
                    serial_number: form.serial_number.value,
                    rfid: form.rfid.value,
                    site: form.site.value,
                    ip: form.ip.value || null,
                    enabled: form.enabled.checked,
                    status_id: form.status_id.value
                        ? parseInt(form.status_id.value)
                        : null,
                    ports: portValues,
                    notes: form.notes.value
                })
            });

            form.notes.value = "";   // нотатка одноразова — чистимо після збереження
            showSuccess("Urządzenie zostało zaktualizowane ✅");
        } catch (err) {
            showError(err.message);
        }
    });
}

async function deleteDevice(deviceId) {
    if (!confirm("Czy na pewno chcesz usunąć urządzenie?")) return;
    
    try {
        await api(`/admin/api/devices/${deviceId}`, { method: "DELETE" });
        showSuccess("Urządzenie zostało usunięte ✅");
        setTimeout(() => {
            window.location.href = "/admin/devices";
        }, 1000);
    } catch (err) {
        showError(err.message);
    }
}

/* ================================
   USERS
================================ */

async function loadUsers() {
    const tbody = document.querySelector("#usersTable tbody");
    const search = document.getElementById("userSearch");
    if (!tbody) return;

    const q = search?.value ?? "";
    const url = q
        ? `/admin/api/users?q=${encodeURIComponent(q)}`
        : "/admin/api/users";

    try {
        const users = await api(url);
        tbody.innerHTML = "";

        for (const u of users) {
            const tr = document.createElement("tr");
            tr.innerHTML = `
                <td>${u.username}</td>
                <td>${u.first_name}</td>
                <td>${u.last_name}</td>
                <td>${u.role}</td>
                <td>${u.is_active ? "✅" : "❌"}</td>
                <td>${u.is_logged_in
                        ? `🟢 zalogowany${u.bound_device ? ` (${u.bound_device})` : ""}`
                        : "—"}</td>
                <td>
                    <a href="/admin/users/${u.id}" title="Edytuj">✏️</a>
                    ${u.is_logged_in ? `<button type="button" class="btn" style="margin-left:8px" onclick="forceLogout(${u.id}, '${u.username}')" title="Wyloguj z systemu">🚪</button>` : ""}
                </td>
            `;
            tbody.appendChild(tr);
        }
    } catch (err) {
        tbody.innerHTML = `<tr><td colspan="7">Błąd: ${err.message}</td></tr>`;
    }
}

// Примусовий вилог менеджера (адмін)
async function forceLogout(userId, username) {
    if (!confirm(`Wylogować menedżera ${username}? Zwolni to jego ESP.`)) return;
    try {
        await api(`/admin/api/users/${userId}/force-logout`, { method: "POST" });
        showSuccess(`Menedżer ${username} został wylogowany ✅`);
        // Zielona kropka ma zgasnąć od razu, bez odświeżania strony ręcznie.
        await loadUsers();
    } catch (err) {
        showError(err.message);
    }
}

async function loadUserDetail(userId) {
    const form = document.getElementById("userForm");
    if (!form) return;

    try {
        const u = await api(`/admin/api/users/${userId}`);

        form.first_name.value = u.first_name;
        form.last_name.value = u.last_name;
        form.role.value = u.role;
        form.is_active.checked = u.is_active;
        form.must_change_password.checked = u.must_change_password ?? false;
    } catch (err) {
        showError("Nie udało się załadować użytkownika: " + err.message);
    }

    form.addEventListener("submit", async e => {
        e.preventDefault();

        try {
            await api(`/admin/api/users/${userId}`, {
                method: "PUT",
                body: JSON.stringify({
                    first_name: form.first_name.value,
                    last_name: form.last_name.value,
                    password: form.password.value || null,
                    role: form.role.value,
                    is_active: form.is_active.checked,
                    must_change_password: form.must_change_password.checked
                })
            });

            showSuccess("Użytkownik został zaktualizowany ✅");
        } catch (err) {
            showError(err.message);
        }
    });
}

async function deleteUser() {
    if (!confirm("Czy na pewno chcesz usunąć użytkownika?")) return;
    
    try {
        await api(`/admin/api/users/${userId}`, { method: "DELETE" });
        showSuccess("Użytkownik został usunięty ✅");
        setTimeout(() => {
            window.location.href = "/admin/users";
        }, 1000);
    } catch (err) {
        showError(err.message);
    }
}

/* ================================
   CREATE USER
================================ */

document.addEventListener("DOMContentLoaded", () => {
    const form = document.getElementById("userCreateForm");
    if (!form) return;

    form.addEventListener("submit", async e => {
        e.preventDefault();

        try {
            await api("/admin/api/users", {
                method: "POST",
                body: JSON.stringify({
                    username: form.username.value,
                    first_name: form.first_name.value,
                    last_name: form.last_name.value,
                    password: form.password.value,
                    role: form.role.value,
                    must_change_password: form.must_change_password.checked
                })
            });

            showSuccess("Użytkownik został utworzony ✅");
            setTimeout(() => {
                window.location.href = "/admin/users";
            }, 1000);
        } catch (err) {
            showError(err.message);
        }
    });
});

/* ================================
   АВТОЗАПУСК
================================ */

document.addEventListener("DOMContentLoaded", () => {
    if (document.querySelector("#employeesTable")) {
        loadEmployees();
    }

    if (document.querySelector("#devicesTable")) {
        loadDevices();
    }

    if (document.querySelector("#usersTable")) {
        loadUsers();
    }

    const searchInput = document.getElementById("search");
    if (searchInput) {
        let timeout;
        searchInput.addEventListener("input", () => {
            clearTimeout(timeout);
            timeout = setTimeout(loadEmployees, 300);
        });
    }

    const deviceSearch = document.getElementById("deviceSearch");
    if (deviceSearch) {
        let timeout;
        deviceSearch.addEventListener("input", () => {
            clearTimeout(timeout);
            timeout = setTimeout(loadDevices, 300);
        });
    }

    const userSearch = document.getElementById("userSearch");
    if (userSearch) {
        let timeout;
        userSearch.addEventListener("input", () => {
            clearTimeout(timeout);
            timeout = setTimeout(loadUsers, 300);
        });
    }

    if (typeof employeeId !== "undefined") {
        loadEmployeeDetail(employeeId);
    }

    if (typeof deviceId !== "undefined") {
        loadDeviceDetail(deviceId);
    }

    if (typeof userId !== "undefined") {
        loadUserDetail(userId);
    }
});

/* ================================
   TRANSACTIONS 
================================ */

let transactionsPage = 1;

// Nazwy typów operacji: w tabeli i w filtrze mają brzmieć tak samo, żeby
// wybór z listy dało się odnaleźć w wynikach.
const TRANSACTION_TYPE_LABELS = {
    registered: "Rejestracja (wydanie)",
    unregistered: "Wyrejestrowanie (zwrot)"
};

// Szybka zmiana kilku filtrów po kolei wysyła kilka zapytań naraz, a odpowiedzi
// potrafią wrócić w innej kolejności. Bez tego licznika starsza odpowiedź
// nadpisywała nowszą i tabela pokazywała dane sprzed ostatniego filtra.
let transactionsRequestId = 0;

/**
 * Podpis wiersza historii — kto stoi za operacją.
 *
 * Przy zwrocie zdjętym z panelu ta sama osoba idzie też w kolumnę pracownika:
 * karty nikt nie przykładał, a pusty myślnik w tym miejscu niczym nie różniłby
 * takiego wiersza od zwrotu na czytniku.
 */
function transactionSignature(t) {
    if (!t.manager) return "—";
    const name = [t.manager.first_name, t.manager.last_name].filter(Boolean).join(" ").trim();
    if (!t.manager.username) return name || "—";
    return name ? `${name} (${t.manager.username})` : t.manager.username;
}


async function loadTransactions(page = 1) {
    const tbody = document.querySelector("#transactionsTable tbody");
    if (!tbody) return;

    const employeeInput = document.getElementById("transactionEmployeeSearch");
    const deviceInput = document.getElementById("transactionDeviceSearch");
    const dateFromInput = document.getElementById("transactionDateFrom");
    const dateToInput = document.getElementById("transactionDateTo");
    const typeInput = document.getElementById("transactionType");
    const sourceInput = document.getElementById("transactionSource");

    const employee_q = employeeInput?.value ?? "";
    const device_q = deviceInput?.value ?? "";
    const date_from = dateFromInput?.value ?? "";
    const date_to = dateToInput?.value ?? "";
    const tx_type = typeInput?.value ?? "";
    const source = sourceInput?.value ?? "";

    // Rozmiar strony ustala serwer (PAGE_SIZE) — wysyłanie go stąd tylko
    // udawałoby, że klient ma na to wpływ.
    const params = new URLSearchParams({ page: page });

    if (employee_q) params.append("employee_q", employee_q);
    if (device_q) params.append("device_q", device_q);
    if (date_from) params.append("date_from", date_from);
    if (date_to) params.append("date_to", date_to);
    if (tx_type) params.append("tx_type", tx_type);
    if (source) params.append("source", source);

    tbody.innerHTML = `<tr><td colspan="5">Ładowanie danych...</td></tr>`;
    const requestId = ++transactionsRequestId;

    try {
        const data = await api(`/admin/api/transactions?${params.toString()}`);
        if (requestId !== transactionsRequestId) return;   // wyprzedził nas nowszy filtr

        tbody.innerHTML = "";

        if (data.items.length === 0) {
            tbody.innerHTML = `<tr><td colspan="5">Nic nie znaleziono</td></tr>`;
        }

        for (const t of data.items) {
            const tr = document.createElement("tr");
            const signature = transactionSignature(t);
            // Tylko zwrot zdjęty z panelu; przy zwrocie na czytniku myślnik
            // znaczy "pracownik oddał sprzęt" i tak ma zostać.
            const performer = t.source === "panel" ? signature : "—";
            tr.innerHTML = `
                <td>${new Date(t.timestamp).toLocaleString()}</td>
                <td>${TRANSACTION_TYPE_LABELS[t.type] ?? t.type}</td>
                <td>
                    ${t.employee
                        ? `${t.employee.wms_login ?? ""} ${t.employee.first_name} ${t.employee.last_name}`
                        : performer}
                    ${t.source === "borrowed"
                        ? `<span class="tag-borrowed">karta zastępcza</span>`
                        : ""}
                </td>
                <td>${t.device?.name ?? "—"}</td>
                <td>${signature}</td>
            `;
            tbody.appendChild(tr);
        }

        renderTransactionsPagination(data.page, data.pages);

    } catch (err) {
        if (requestId !== transactionsRequestId) return;
        tbody.innerHTML = `<tr><td colspan="5">Błąd: ${err.message}</td></tr>`;
    }
}

function renderTransactionsPagination(page, pages) {
    const container = document.getElementById("transactionsPagination");
    if (!container) return;

    container.innerHTML = "";
    container.style.cssText = `
        display: flex;
        align-items: center;
        justify-content: center;
        gap: 8px;
        flex-wrap: wrap;
        padding: 20px 0;
    `;

    // Info text
    const info = document.createElement("span");
    info.style.cssText = `
        font-size: 14px;
        color: var(--text-secondary, #94a3b8);
        margin-right: 16px;
    `;
    info.textContent = `Strona ${page} z ${pages}`;
    container.appendChild(info);

    // Previous button
    const prevBtn = document.createElement("button");
    prevBtn.textContent = "← Wstecz";
    prevBtn.disabled = page === 1;
    prevBtn.style.cssText = `
        padding: 8px 14px;
        font-size: 13px;
        border-radius: 6px;
        border: 1px solid var(--text-secondary, #94a3b8);
        background: transparent;
        color: var(--text-primary, #f1f5f9);
        cursor: ${page === 1 ? 'not-allowed' : 'pointer'};
        opacity: ${page === 1 ? '0.5' : '1'};
        transition: all 0.2s ease;
    `;
    if (page > 1) {
        prevBtn.addEventListener("mouseover", () => {
            prevBtn.style.background = "rgba(59, 130, 246, 0.15)";
            prevBtn.style.borderColor = "var(--primary, #3b82f6)";
        });
        prevBtn.addEventListener("mouseout", () => {
            prevBtn.style.background = "transparent";
            prevBtn.style.borderColor = "var(--text-secondary, #94a3b8)";
        });
        prevBtn.addEventListener("click", () => loadTransactions(page - 1));
    }
    container.appendChild(prevBtn);

    // Page range calculation
    const maxVisible = 5;
    let start = Math.max(1, page - Math.floor(maxVisible / 2));
    let end = Math.min(pages, start + maxVisible - 1);
    
    if (end - start + 1 < maxVisible) {
        start = Math.max(1, end - maxVisible + 1);
    }

    // Add ellipsis at the beginning
    if (start > 1) {
        const firstBtn = document.createElement("button");
        firstBtn.textContent = "1";
        firstBtn.style.cssText = `
            padding: 8px 12px;
            font-size: 13px;
            border-radius: 6px;
            border: 1px solid var(--text-secondary, #94a3b8);
            background: transparent;
            color: var(--text-primary, #f1f5f9);
            cursor: pointer;
            transition: all 0.2s ease;
        `;
        firstBtn.addEventListener("mouseover", () => {
            firstBtn.style.background = "rgba(59, 130, 246, 0.15)";
            firstBtn.style.borderColor = "var(--primary, #3b82f6)";
        });
        firstBtn.addEventListener("mouseout", () => {
            firstBtn.style.background = "transparent";
            firstBtn.style.borderColor = "var(--text-secondary, #94a3b8)";
        });
        firstBtn.addEventListener("click", () => loadTransactions(1));
        container.appendChild(firstBtn);

        if (start > 2) {
            const ellipsis = document.createElement("span");
            ellipsis.textContent = "...";
            ellipsis.style.cssText = `
                color: var(--text-secondary, #94a3b8);
                padding: 0 4px;
            `;
            container.appendChild(ellipsis);
        }
    }

    // Page buttons in the range
    for (let p = start; p <= end; p++) {
        const btn = document.createElement("button");
        btn.textContent = p;
        const isActive = p === page;
        btn.style.cssText = `
            padding: 8px 12px;
            font-size: 13px;
            border-radius: 6px;
            border: 1px solid ${isActive ? 'var(--primary, #3b82f6)' : 'var(--text-secondary, #94a3b8)'};
            background: ${isActive ? 'var(--primary, #3b82f6)' : 'transparent'};
            color: ${isActive ? 'white' : 'var(--text-primary, #f1f5f9)'};
            cursor: ${isActive ? 'default' : 'pointer'};
            font-weight: ${isActive ? '600' : '400'};
            transition: all 0.2s ease;
        `;
        btn.disabled = isActive;
        
        if (!isActive) {
            btn.addEventListener("mouseover", () => {
                btn.style.background = "rgba(59, 130, 246, 0.15)";
                btn.style.borderColor = "var(--primary, #3b82f6)";
            });
            btn.addEventListener("mouseout", () => {
                btn.style.background = "transparent";
                btn.style.borderColor = "var(--text-secondary, #94a3b8)";
            });
        }
        btn.addEventListener("click", () => loadTransactions(p));
        container.appendChild(btn);
    }

    // Add ellipsis at the end
    if (end < pages) {
        if (end < pages - 1) {
            const ellipsis = document.createElement("span");
            ellipsis.textContent = "...";
            ellipsis.style.cssText = `
                color: var(--text-secondary, #94a3b8);
                padding: 0 4px;
            `;
            container.appendChild(ellipsis);
        }

        const lastBtn = document.createElement("button");
        lastBtn.textContent = pages;
        lastBtn.style.cssText = `
            padding: 8px 12px;
            font-size: 13px;
            border-radius: 6px;
            border: 1px solid var(--text-secondary, #94a3b8);
            background: transparent;
            color: var(--text-primary, #f1f5f9);
            cursor: pointer;
            transition: all 0.2s ease;
        `;
        lastBtn.addEventListener("mouseover", () => {
            lastBtn.style.background = "rgba(59, 130, 246, 0.15)";
            lastBtn.style.borderColor = "var(--primary, #3b82f6)";
        });
        lastBtn.addEventListener("mouseout", () => {
            lastBtn.style.background = "transparent";
            lastBtn.style.borderColor = "var(--text-secondary, #94a3b8)";
        });
        lastBtn.addEventListener("click", () => loadTransactions(pages));
        container.appendChild(lastBtn);
    }

    // Next button
    const nextBtn = document.createElement("button");
    nextBtn.textContent = "Naprzód →";
    nextBtn.disabled = page === pages;
    nextBtn.style.cssText = `
        padding: 8px 14px;
        font-size: 13px;
        border-radius: 6px;
        border: 1px solid var(--text-secondary, #94a3b8);
        background: transparent;
        color: var(--text-primary, #f1f5f9);
        cursor: ${page === pages ? 'not-allowed' : 'pointer'};
        opacity: ${page === pages ? '0.5' : '1'};
        transition: all 0.2s ease;
        margin-left: 16px;
    `;
    if (page < pages) {
        nextBtn.addEventListener("mouseover", () => {
            nextBtn.style.background = "rgba(59, 130, 246, 0.15)";
            nextBtn.style.borderColor = "var(--primary, #3b82f6)";
        });
        nextBtn.addEventListener("mouseout", () => {
            nextBtn.style.background = "transparent";
            nextBtn.style.borderColor = "var(--text-secondary, #94a3b8)";
        });
        nextBtn.addEventListener("click", () => loadTransactions(page + 1));
    }
    container.appendChild(nextBtn);
}

/* ================================
   TRANSACTIONS AUTOSTART
================================ */

/* Pole daty potrafi trzymac to, co czlowiek wpisal, poza swoim `value`:
   gdy data jest niedokonczona (sam rok albo sam miesiac), `value` jest juz
   puste, a na ekranie dalej stoi wpisany fragment. Samo value = "" takiego
   pola nie czysci - dopiero przelaczenie typu kasuje surowy wpis. */
function wyczyscPoleFiltra(input) {
    if (!input) return;
    input.value = "";
    if (input.validity?.badInput) {
        const typ = input.type;
        input.type = "text";
        input.value = "";
        input.type = typ;
    }
}

document.addEventListener("DOMContentLoaded", () => {
    if (!document.querySelector("#transactionsTable")) return;

    loadTransactions();

    const employeeInput = document.getElementById("transactionEmployeeSearch");
    const deviceInput = document.getElementById("transactionDeviceSearch");
    const dateFromInput = document.getElementById("transactionDateFrom");
    const dateToInput = document.getElementById("transactionDateTo");
    const typeInput = document.getElementById("transactionType");
    const sourceInput = document.getElementById("transactionSource");

    let timeout;

    // текстові поля — debounce
    [employeeInput, deviceInput].forEach(input => {
        if (!input) return;
        input.addEventListener("input", () => {
            clearTimeout(timeout);
            timeout = setTimeout(() => loadTransactions(1), 300);
        });
    });

    // date + select — одразу
    [dateFromInput, dateToInput, typeInput, sourceInput].forEach(input => {
        if (!input) return;
        input.addEventListener("change", () => loadTransactions(1));
    });

    const resetButton = document.getElementById("transactionFiltersReset");
    if (resetButton) {
        resetButton.addEventListener("click", () => {
            [employeeInput, deviceInput, dateFromInput, dateToInput,
             typeInput, sourceInput].forEach(wyczyscPoleFiltra);
            loadTransactions(1);
        });
    }
});


let sitesCache = null;

async function getSites() {
    if (!sitesCache) {
        sitesCache = await api("/admin/api/sites");
    }
    return sitesCache;
}

// Селект site, де значенням є ID (працівники) — на відміну від пристроїв,
// які історично шлють назву site.
async function loadSiteOptionsById(selectId, selectedId = null) {
    const select = document.getElementById(selectId);
    if (!select) return;

    try {
        const sites = await getSites();

        select.innerHTML = '<option value="">-- brak site --</option>';

        for (const s of sites) {
            if (!s.enabled && Number(selectedId) !== Number(s.id)) continue;
            const option = document.createElement("option");
            option.value = s.id;
            option.textContent = s.name;
            if (selectedId !== null && Number(selectedId) === Number(s.id)) {
                option.selected = true;
            }
            select.appendChild(option);
        }
    } catch (err) {
        console.error(err);
    }
}


async function loadSiteOptions(selectId, selectedName = null) {
    const select = document.getElementById(selectId);
    if (!select) return;

    try {
        const sites = await api("/admin/api/sites?only_enabled=true");

        select.innerHTML = '<option value="">-- wybierz site --</option>';

        for (const s of sites) {
            const option = document.createElement("option");
            option.value = s.name;
            option.textContent = s.name;
            if (selectedName && selectedName === s.name) {
                option.selected = true;
            }
            select.appendChild(option);
        }
    } catch (err) {
        console.error(err);
    }
}


async function loadDeviceStatuses(selectId, selectedId = null) {
    const select = document.getElementById(selectId);

    if (!select) return;

    try {
        const statuses = await api("/admin/api/device-statuses");

        select.innerHTML = '<option value="">Brak statusu</option>';

        for (const s of statuses) {
            const option = document.createElement("option");

            option.value = s.id;
            option.textContent = s.name;

            if (selectedId !== null && Number(selectedId) === Number(s.id)) {
                option.selected = true;
            }

            select.appendChild(option);
        }

    } catch (err) {
        console.error(err);
    }
}

async function loadStatusFilter() {
    const select = document.getElementById("deviceStatusFilter");

    if (!select) return;

    try {
        const statuses = await api("/admin/api/device-statuses");

        for (const s of statuses) {
            const option = document.createElement("option");

            option.value = s.id;
            option.textContent = s.name;

            select.appendChild(option);
        }

    } catch (err) {
        console.error(err);
    }
}

document.addEventListener("DOMContentLoaded", () => {
    const deviceStatusFilter = document.getElementById("deviceStatusFilter");

    if (deviceStatusFilter) {
        loadStatusFilter();

        deviceStatusFilter.addEventListener("change", () => {
            loadDevices();
        });
    }

    const deviceAssignedFilter = document.getElementById("deviceAssignedFilter");
    if (deviceAssignedFilter) {
        deviceAssignedFilter.addEventListener("change", () => {
            loadDevices();
        });
    }
});