# Прогони ЛР5 на стенді

Усі прогони - 09.12.2026, той самий стенд, UART 115 200. Логи - `docs/metrics/lab5/`, записи аналізатора - `docs/captures/lab5/`.
Канали аналізатора: D0 - B1, D1 - PC9 (кнопка), D2 - PC8 (процесор зайнятий), D3 - PC10 (камера), D4 - PC11 (тік).

Кожен прогін: прошити → Reset → дочекатися `TICK` → дії → зберегти вивід у лог.

## 1. Основні прогони

| Прогін | Прошивка | Що робили | Лог |
|---|---|---|---|
| S3 | lab3, lab4, lab5 | 11 разів B1 (раз на хвилину), посеред кадру ще раз B1; в одному кадрі 20 команд `PING`; у кінці `TASKS`, `STACK`, `QSTAT` | `*_btn.log`, `*_btn.sal` |
| 1 год | lab5 | година без дій, у кінці `TASKS`, `STACK`, `HEAP`, `QSTAT`, `BUSWAIT` | `lab5_long_1h.log` |
| Обрив SDA | lab5 | від'єднати SDA (PB9) на ≈ 17 с і повернути | `lab5_i2c_recovery.log` |
| Старт | lab5 | 3 рази Reset | `lab5_reset.log` |
| Команди ОС | lab5 | `CSWITCH`, 5 разів `INVERT`, `QFLOOD 32`, `JSTAT`, `STARVE 3000`, `TASKS`, `TRACE`, `BUSFAIL 5` | `lab5_os.log` |
| FR | lab5 | охолодити і нагріти MPU6050, рука перед камерою, дочекатися кінця блокування, Reset | `lab5_fr.log` |
| FR-08 | lab5 | рука перед камерою, дивитись на LED (PA5) | `lab5_fr08.log` |

## 2. Тестові збірки

| Прошивка | Що змінено | Що робили | Результат | Лог |
|---|---|---|---|---|
| `lab5_mutex` | Sensor і Camera беруть шину через м'ютекс, а не через Bus | 5 разів `INVERT` | очікування шини до 1,1 с (у звичайній lab5 - 0,54 мс) | `lab5_mutex.log` |
| `lab5_logger_block` | Logger чекає flash через `vTaskDelay(1)` в обробнику | рука перед камерою кілька разів, `QSTAT` | запис у журнал 0,6-1,1 мс, втрат немає | `lab5_logger_block.log` |
| `lab5_bus_delay5` | Bus чекає 5 мс в обробнику | 1 хв, `BUSWAIT` | очікування шини 4,7-5,5 мс | `lab5_bus_delay5.log` |
| `lab5_onestep` | кадр читається одним кроком, таймаут кадру 1 с | B1, чекати 10 с | `ERR frame timeout`, потім `late_capture_done ignored` | `lab5_onestep.log` |
| `lab5_ctrl_busy30` | Controller 30 мс працює в обробнику | 5 разів B1, `LATENCY` | затримка кнопки 17-18 мкс, як у звичайній lab5 | `lab5_ctrl_busy30.log` |
| `lab5_isr_nomargin` | команди з UART кладуться в чергу без запасу | `STARVE 3000` і одразу 100 `PING` | `FATAL Q_onError` і перезапуск | `lab5_isr_nomargin2.log` |
| `lab5` | нічого, звичайна прошивка | для порівняння те саме: `STARVE 3000` і одразу 100 `PING` | без перезапуску, загубилось 72 рядки виводу (`LOST lines=72`) | `lab5_flood_margin.log` |
| `lab5_pool1` | пул подій на 1 блок | просто увімкнути | `FATAL Q_onError` на кожному старті | `lab5_pool1.log` |
| `lab5_tick200` | тік 200 Гц замість 1000 | 3 рази B1, аналізатор на PC11 | тік кожні 4,94 мс | `lab5_tick200.log`, `.sal` |
| `lab5_stackovf` | стек Sensor 48 слів замість 320 | просто увімкнути | `FATAL stack overflow in Sensor` | `lab5_stackovf.log` |

Як зібрати тестові збірки:

```bash
make build EXTRA_CFLAGS="-DLAB5_BUS_MUTEX=1"       # lab5_mutex: м'ютекс замість Bus
make build EXTRA_CFLAGS="-DLAB5_LOGGER_BLOCKING=1" # lab5_logger_block: Logger чекає flash через vTaskDelay(1)
make build EXTRA_CFLAGS="-DLAB5_BUS_DELAY_MS=5"    # lab5_bus_delay5: Bus чекає 5 мс в обробнику
make build EXTRA_CFLAGS="-DLAB5_FRAME_ONE_STEP=1 -DCAPTURE_TIMEOUT_MS=1000"  # lab5_onestep: кадр одним кроком, таймаут 1 с
make build EXTRA_CFLAGS="-DLAB5_CTRL_BUSY_MS=30"   # lab5_ctrl_busy30: 30 мс роботи в Controller
make build EXTRA_CFLAGS="-DLAB5_ISR_NO_MARGIN=1"   # lab5_isr_nomargin: прийом UART без запасу
make build EXTRA_CFLAGS="-DPOOL_SMALL_N=1"         # lab5_pool1: пул на 1 подію
make build EXTRA_CFLAGS="-DSTACK_SENSOR=48"        # lab5_stackovf: замалий стек Sensor
make build EXTRA_CFLAGS="-DBSP_TICKS_PER_SEC=200"  # lab5_tick200: тік 200 Гц
```

## 3. Додаткові логи

* `lab5_i2c_try1.log`, `lab5_i2c_try2.log` - перші спроби обриву SDA: датчик перезапустився і показував 36,53 °C.
* `lab5_isr_nomargin.log` - перша спроба з 50 `PING`: черга встигала, тому падіння не було.
