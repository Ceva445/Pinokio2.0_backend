"""Менеджер пристроїв ESP32"""
import logging
from typing import Any, Dict, Optional
from datetime import datetime, timedelta
from models.device import Device

logger = logging.getLogger(__name__)


class DeviceManager:
    """Керування пристроями ESP32"""
    
    def __init__(self, timeout_minutes: int = 5):
        self.devices: Dict[str, Device] = {}
        self.timeout_minutes = timeout_minutes
    
    def update_timeout(self, timeout_minutes: int):
        """Оновити таймаут для пристроїв"""
        self.timeout_minutes = timeout_minutes
        logger.info(f"Device timeout updated to {timeout_minutes} minutes")
        
    def register_device(
        self, device_id: str, name: Optional[str] = None, connection: Any = None
    ) -> Device:
        """Зареєструвати пристрій і вважати його онлайн — він щойно підʼєднався.

        Device() народжується з is_online=False, і раніше новий рядок так і
        лишався офлайн до першого скану: зчитувач тримав відкритий WS, а
        /auth/available-esps його не показував (бо фільтрує по is_online), тож
        менеджер не міг увійти — «Wybrane urządzenie jest niedostępne». Після
        рестарту сервера це стосувалося ВСІХ зчитувачів: усі в памʼяті нові.
        Підʼєднання саме по собі вже є ознакою життя.

        `connection` — сокет, який став власником пристрою. Хто не власник, той
        не має права гасити статус: інакше старе зʼєднання, що доживає свої
        шістдесят секунд, затирає стан, виставлений новим.
        """
        if device_id not in self.devices:
            device = Device(device_id, name)
            self.devices[device_id] = device
            logger.info("Device registered: %s (%s)", device_id, device.name)
        else:
            device = self.devices[device_id]

        device.is_online = True
        device.connected_at = datetime.now()
        device.last_seen = datetime.now()
        if connection is not None:
            device.connection = connection

        return device

    def owns_connection(self, device_id: str, connection: Any) -> bool:
        """Чи належить пристрій саме цьому зʼєднанню.

        Хендлер, який завершується, питає про це перед тим, як гасити статус.
        Відповідь «ні» означає, що плату вже перехопило свіжіше зʼєднання і
        чіпати її не можна.
        """
        device = self.devices.get(device_id)
        return bool(device is not None and device.connection is connection)
    
    def update_device_data(self, device_id: str, data: dict) -> Device:
        """Оновити дані пристрою"""
        if device_id not in self.devices:
            device = self.register_device(device_id)
        else:
            device = self.devices[device_id]
            
        device.update_data(data)

        # Скан = активність на ESP: скидає таймер авто-вилогування менеджера.
        # Ловимо тут, бо це спільна точка для обох шляхів (/data і /data2 + WS),
        # і тільки для реальних сканів — keepalive та порожній {} не рахуються.
        if isinstance(data, dict) and data.get("rfid"):
            try:
                from app.main import touch_esp_activity
                touch_esp_activity(device_id)
            except Exception:
                pass

        return device
    
    def get_device(self, device_id: str) -> Optional[Device]:
        """Отримати пристрій за ID"""
        return self.devices.get(device_id)
    
    def get_all_devices(self) -> Dict[str, Device]:
        """Отримати всі пристрої"""
        return self.devices
    
    def get_online_devices(self) -> Dict[str, Device]:
        """Отримати тільки онлайн пристрої"""
        return {did: device for did, device in self.devices.items() if device.is_online}
    
    def cleanup_offline_devices(self) -> Dict[str, Device]:
        """Видалити пристрої, які не подавали ознак життя"""
        offline_devices = {}
        cutoff_time = datetime.now() - timedelta(minutes=self.timeout_minutes)
        
        for device_id, device in list(self.devices.items()):
            if device.last_seen and device.last_seen < cutoff_time:
                offline_devices[device_id] = self.devices.pop(device_id)
                logger.info("Device removed (offline): %s", device_id)
                
        return offline_devices
    
    def get_device_status(self, device_id: str) -> Dict[str, Any]:
        """Отримати статус пристрою"""
        device = self.get_device(device_id)
        if device:
            return {
                "status": "online" if device.is_online else "offline",
                "device": device.to_dict()
            }
        return {"status": "not_found"}
    
    def get_all_devices_status(self) -> Dict[str, Any]:
        """Отримати статус всіх пристроїв"""
        online = len(self.get_online_devices())
        total = len(self.devices)
        
        return {
            "total_devices": total,
            "online_devices": online,
            "offline_devices": total - online,
            "devices": {did: device.to_dict() for did, device in self.devices.items()}
        }