from fastapi import APIRouter, Request, Depends
from fastapi.responses import HTMLResponse
from config import templates
from app.dependencies.admin import require_admin, require_admin_or_observer

router = APIRouter(
    prefix="/admin",
    tags=["Admin pages"],
)

@router.get("/", response_class=HTMLResponse)
async def admin_dashboard(
    request: Request,
    current_user: dict = Depends(require_admin_or_observer)
):
    """Jedyny ekran panelu, do którego wchodzi obserwator. Reszta zostaje
    pod require_admin, więc menu poniżej rysuje się dla niego skrócone."""
    return templates.TemplateResponse(
        "admin/dashboard.html",
        {
            "request": request,
            "user": current_user
        }
    )

@router.get("/employees", response_class=HTMLResponse)
async def employees_list(
    request: Request,
    current_user: dict = Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/employees/list.html",
        {"request": request}
    )


@router.get("/employees/create", response_class=HTMLResponse)
async def employee_create_page(
    request: Request,
    current_user: dict = Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/employees/create.html",
        {"request": request}
    )

@router.get("/employees/{employee_id}", response_class=HTMLResponse)
async def employee_detail(
    employee_id: int,
    request: Request,
    current_user: dict = Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/employees/detail.html",
        {
            "request": request,
            "employee_id": employee_id
        }
    )


# ===============================
# KARTY ZASTĘPCZE
# ===============================

@router.get("/borrowed-cards", response_class=HTMLResponse)
async def admin_borrowed_cards(
    request: Request,
    current_user=Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/borrowed_cards.html",
        {"request": request, "user": current_user}
    )


# ===============================
# TEMPORARY EMPLOYEES PAGES
# ===============================

@router.get("/temporary-employees/create", response_class=HTMLResponse)
async def temporary_employee_create_page(
    request: Request,
    current_user: dict = Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/temporary_employees/create.html",
        {"request": request}
    )


# ===============================
# DEVICES PAGES
# ===============================

@router.get("/devices", response_class=HTMLResponse)
async def devices_list(
    request: Request,
    current_user: dict = Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/devices/list.html",
        {"request": request}
    )


@router.get("/devices/create", response_class=HTMLResponse)
async def device_create_page(
    request: Request,
    current_user: dict = Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/devices/create.html",
        {"request": request}
    )


@router.get("/devices/{device_id}", response_class=HTMLResponse)
async def device_detail(
    device_id: int,
    request: Request,
    current_user: dict = Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/devices/detail.html",
        {
            "request": request,
            "device_id": device_id
        }
    )


@router.get("/users", response_class=HTMLResponse)
async def users_list(
    request: Request,
    current_user=Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/users/list.html",
        {"request": request}
    )

@router.get("/users/create", response_class=HTMLResponse)
async def user_create_page(
    request: Request,
    current_user=Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/users/create.html",
        {"request": request}
    )

@router.get("/users/{user_id}", response_class=HTMLResponse)
async def user_detail(
    user_id: int,
    request: Request,
    current_user=Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/users/detail.html",
        {
            "request": request,
            "user_id": user_id
        }
    )

# ===============================
# TRANSACTIONS PAGES
# ===============================

@router.get("/transactions", response_class=HTMLResponse)
async def transactions_list(
    request: Request,
    current_user: dict = Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/transactions/list.html",
        {"request": request}
    )

# ===============================
# DEVICE TRANSACTIONS PAGES
# ===============================

@router.get("/device-transactions", response_class=HTMLResponse)
async def device_transactions_list(
    request: Request,
    current_user: dict = Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/device_transactions/list.html",
        {"request": request}
    )

# DEPARTMENT MANAGERS
@router.get("/department-managers", response_class=HTMLResponse)
async def department_managers_list(request: Request, current_user=Depends(require_admin)):
    return templates.TemplateResponse(
        "admin/department_managers/list.html",
        {"request": request}
    )

@router.get("/department-managers/create", response_class=HTMLResponse)
async def department_manager_create(request: Request, current_user=Depends(require_admin)):
    return templates.TemplateResponse(
        "admin/department_managers/create.html",
        {"request": request}
    )

@router.get("/department-managers/{manager_id}", response_class=HTMLResponse)
async def department_manager_detail(manager_id: int, request: Request, current_user=Depends(require_admin)):
    return templates.TemplateResponse(
        "admin/department_managers/detail.html",
        {"request": request, "manager_id": manager_id}
    )

# ===============================
# GUESTS PAGES
# ===============================

@router.get("/guests", response_class=HTMLResponse)
async def guests_list(request: Request, current_user=Depends(require_admin)):
    return templates.TemplateResponse(
        "admin/guests/list.html",
        {"request": request}
    )

@router.get("/guests/create", response_class=HTMLResponse)
async def guest_create(request: Request, current_user=Depends(require_admin)):
    return templates.TemplateResponse(
        "admin/guests/create.html",
        {"request": request}
    )

@router.get("/guests/{guest_id}", response_class=HTMLResponse)
async def guest_detail(guest_id: int, request: Request, current_user=Depends(require_admin)):
    return templates.TemplateResponse(
        "admin/guests/detail.html",
        {"request": request, "guest_id": guest_id}
    )

# ===============================
# SYSTEM CONFIG PAGE
# ===============================

@router.get("/system-config", response_class=HTMLResponse)
async def system_config_page(
    request: Request,
    current_user: dict = Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/system_config.html",
        {"request": request}
    )


@router.get("/sites", response_class=HTMLResponse)
async def sites_page(
    request: Request,
    current_user=Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/sites/list.html",
        {"request": request}
    )


@router.get("/device-statuses", response_class=HTMLResponse)
async def device_statuses_page(
    request: Request,
    current_user=Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/device_statuses/list.html",
        {"request": request}
    )


# ===============================
# FIRMWARE (OTA) PAGE
# ===============================

@router.get("/firmware", response_class=HTMLResponse)
async def firmware_page(
    request: Request,
    current_user: dict = Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/firmware.html",
        {"request": request}
    )


@router.get("/service-cards", response_class=HTMLResponse)
async def service_cards_page(
    request: Request,
    current_user: dict = Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/service_cards.html",
        {"request": request}
    )

# ===============================
# PROTOKÓŁ USZKODZENIA
# ===============================

@router.get("/damage-reports", response_class=HTMLResponse)
async def admin_damage_reports(
    request: Request,
    current_user: dict = Depends(require_admin)
):
    """Ten sam formularz, co u kierownika — admin też zgłasza uszkodzenia."""
    return templates.TemplateResponse(
        "admin/damage_reports.html",
        {"request": request, "user": current_user}
    )


# ===============================
# REPORTS PAGES
# ===============================

@router.get("/reports", response_class=HTMLResponse)
async def reports_index(
    request: Request,
    current_user: dict = Depends(require_admin)
):
    """Spis raportów — na razie jeden, ale zakładka ma gdzie rosnąć."""
    return templates.TemplateResponse(
        "admin/reports/index.html",
        {"request": request}
    )


@router.get("/reports/usage", response_class=HTMLResponse)
async def usage_report_page(
    request: Request,
    current_user: dict = Depends(require_admin_or_observer)
):
    """Ten sam raport widzi kierownik pod /manager/reports/usage — nikt tu nic
    nie zmienia, więc obserwator też ma po co wejść."""
    return templates.TemplateResponse(
        "admin/reports/usage.html",
        {"request": request, "user": current_user}
    )


@router.get("/reports/wms", response_class=HTMLResponse)
async def wms_report_page(
    request: Request,
    current_user: dict = Depends(require_admin)
):
    """Porównanie ruchów z WMS z naszymi rejestracjami. Plik wgrywa człowiek,
    więc ekran jest ten sam, co u kierownika — tylko w innym menu."""
    return templates.TemplateResponse(
        "admin/reports/wms.html",
        {"request": request, "user": current_user}
    )


@router.get("/reports/registrations", response_class=HTMLResponse)
async def registrations_report_page(
    request: Request,
    current_user: dict = Depends(require_admin)
):
    return templates.TemplateResponse(
        "admin/reports/registrations.html",
        {"request": request}
    )
